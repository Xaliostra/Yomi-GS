#include "WorldMap/StateLabelPlacementSolver.h"

void FStateLabelPlacementSolver::BuildStatePaths(
	const int32 StateID,
	const TArray<int32>& OwnedCellIndices,
	const int32 GridWidth,
	const int32 GridHeight,
	const double WorldWidthCm,
	const double MapHeightCm,
	TArray<FWorldMapStateLabelPath>& OutPaths)
{
	if (StateID <= 0 || OwnedCellIndices.IsEmpty() || GridWidth < 3 || GridHeight < 3) return;
	const int32 GridCellCount = GridWidth * GridHeight;
	if (GridCellCount <= 0) return;
	const double MapHeight = MapHeightCm;
	const double StepX = WorldWidthCm / static_cast<double>(GridWidth - 1);
	const double StepY = MapHeight / static_cast<double>(GridHeight - 1);
	const double CellArea = StepX * StepY;
	auto CellPosition = [GridWidth, GridHeight, StepX, StepY](const int32 Cell)
	{
		const int32 X = Cell % GridWidth;
		const int32 Y = Cell / GridWidth;
		return FVector2D((X - (GridWidth - 1) * 0.5) * StepX,
			((GridHeight - 1) * 0.5 - Y) * StepY);
	};
	auto PositionCell = [GridWidth, GridHeight, StepX, StepY](const FVector2D& P) -> int32
	{
		const int32 X = FMath::RoundToInt(P.X / StepX + (GridWidth - 1) * 0.5);
		const int32 Y = FMath::RoundToInt((GridHeight - 1) * 0.5 - P.Y / StepY);
		if (X < 0 || X >= GridWidth || Y < 0 || Y >= GridHeight) return INDEX_NONE;
		return Y * GridWidth + X;
	};

	TSet<int32> RemainingCells;
	RemainingCells.Reserve(OwnedCellIndices.Num());
	for (const int32 CellIndex : OwnedCellIndices)
		if (CellIndex >= 0 && CellIndex < GridCellCount) RemainingCells.Add(CellIndex);
	if (RemainingCells.IsEmpty()) return;
	TArray<int32> SortedComponentSeeds = RemainingCells.Array();
	SortedComponentSeeds.Sort();
	int32 NextComponentSeed = 0;

	constexpr int32 ShapeBins = 16;
	constexpr int32 CurveSamples = 48;
	constexpr double ThinThreshold = 0.35;
	constexpr double CapHeight = 0.60;
	constexpr double NameAspect = 5.0;
	constexpr double LevelPreference = 0.5;
	constexpr double MaxBendCosine = -0.9;

	struct FNameCandidate
	{
		FVector2D Start = FVector2D::ZeroVector;
		FVector2D Control = FVector2D::ZeroVector;
		FVector2D End = FVector2D::ZeroVector;
		FVector2D Center = FVector2D::ZeroVector;
		FVector2D Axis = FVector2D(1.0, 0.0);
		double Length = 0.0;
		double Thickness = 0.0;
		double Score = -1.0;
	};
	struct FNamePart { int32 From = 0; int32 To = 0; double Area = 0.0; };

	while (!RemainingCells.IsEmpty())
	{
		// Keep component order stable so paths don't jump after reloads or ownership edits.
		while (SortedComponentSeeds.IsValidIndex(NextComponentSeed) && !RemainingCells.Contains(SortedComponentSeeds[NextComponentSeed]))
			++NextComponentSeed;
		if (!SortedComponentSeeds.IsValidIndex(NextComponentSeed)) break;
		const int32 Seed = SortedComponentSeeds[NextComponentSeed++];
		TArray<int32> ComponentCells;
		TArray<int32> Queue;
		Queue.Add(Seed);
		RemainingCells.Remove(Seed);
		for (int32 Cursor = 0; Cursor < Queue.Num(); ++Cursor)
		{
			const int32 Cell = Queue[Cursor];
			ComponentCells.Add(Cell);
			const int32 X = Cell % GridWidth;
			const int32 Y = Cell / GridWidth;
			const int32 Neighbors[4] = { X > 0 ? Cell - 1 : INDEX_NONE, X + 1 < GridWidth ? Cell + 1 : INDEX_NONE,
				Y > 0 ? Cell - GridWidth : INDEX_NONE, Y + 1 < GridHeight ? Cell + GridWidth : INDEX_NONE };
			for (const int32 Neighbor : Neighbors)
				if (Neighbor != INDEX_NONE && RemainingCells.Remove(Neighbor) > 0) Queue.Add(Neighbor);
		}

		TMap<int32, int32> LocalIndexByCell;
		LocalIndexByCell.Reserve(ComponentCells.Num());
		FVector2D Centroid = FVector2D::ZeroVector;
		for (int32 Local = 0; Local < ComponentCells.Num(); ++Local)
		{
			LocalIndexByCell.Add(ComponentCells[Local], Local);
			Centroid += CellPosition(ComponentCells[Local]);
		}
	Centroid /= static_cast<double>(ComponentCells.Num());

		double CovXX = 0.0, CovYY = 0.0, CovXY = 0.0;
		for (const int32 Cell : ComponentCells)
		{
			const FVector2D D = CellPosition(Cell) - Centroid;
			CovXX += D.X * D.X;
			CovYY += D.Y * D.Y;
			CovXY += D.X * D.Y;
		}
		const double PrincipalAngle = 0.5 * FMath::Atan2(2.0 * CovXY, CovXX - CovYY);
		// As in the reference renderer, test the major axis, two intermediate axes,
		// and horizontal. The shape score, rather than longest chord alone, picks the path.
		const double Angles[4] = { PrincipalAngle, PrincipalAngle * (2.0 / 3.0), PrincipalAngle / 3.0, 0.0 };
		FNameCandidate Best;
		TArray<FNameCandidate> BestAdditional;

		for (double Angle : Angles)
		{
			FVector2D Axis(FMath::Cos(Angle), FMath::Sin(Angle));
			if (Axis.X < 0.0 || (FMath::IsNearlyZero(Axis.X) && Axis.Y < 0.0)) Axis *= -1.0;
			const FVector2D Normal(-Axis.Y, Axis.X);
			double MinT = TNumericLimits<double>::Max();
			double MaxT = -TNumericLimits<double>::Max();
			for (const int32 Cell : ComponentCells)
			{
				const double T = FVector2D::DotProduct(CellPosition(Cell) - Centroid, Axis);
				MinT = FMath::Min(MinT, T);
				MaxT = FMath::Max(MaxT, T);
			}
			const double BinStep = (MaxT - MinT) / ShapeBins;
			if (BinStep < FMath::Min(StepX, StepY) * 0.25) continue;

			double BinArea[ShapeBins] = {};
			double BinAcross[ShapeBins] = {};
			for (const int32 Cell : ComponentCells)
			{
				const FVector2D Relative = CellPosition(Cell) - Centroid;
				const double T = FVector2D::DotProduct(Relative, Axis);
				const double S = FVector2D::DotProduct(Relative, Normal);
				const int32 Bin = FMath::Clamp(FMath::FloorToInt((T - MinT) / BinStep), 0, ShapeBins - 1);
				BinArea[Bin] += 1.0;
				BinAcross[Bin] += S;
			}
			double Thickness[ShapeBins] = {};
			double MaxThickness = 0.0;
			for (int32 Bin = 0; Bin < ShapeBins; ++Bin)
			{
				Thickness[Bin] = BinArea[Bin] / BinStep * CellArea;
				MaxThickness = FMath::Max(MaxThickness, Thickness[Bin]);
			}
			if (MaxThickness <= UE_SMALL_NUMBER) continue;

			// A blob may contain two broad lobes connected by a narrow neck. Keep up to
			// two substantial runs, like the reference renderer, instead of forcing one
			// label to shrink to the narrowest part of a horseshoe.
			TArray<FNamePart> Parts;
			for (int32 Bin = 0; Bin < ShapeBins;)
			{
				if (Thickness[Bin] < MaxThickness * ThinThreshold) { ++Bin; continue; }
				const int32 From = Bin;
				double PartArea = 0.0;
				while (Bin < ShapeBins && Thickness[Bin] >= MaxThickness * ThinThreshold)
					PartArea += BinArea[Bin++];
				Parts.Add({ From, Bin, PartArea });
			}
			Parts.Sort([](const FNamePart& A, const FNamePart& B) { return A.Area > B.Area; });
			TArray<FNameCandidate> AngleCandidates;
			for (int32 PartIndex = 0; PartIndex < Parts.Num() && PartIndex < 2; ++PartIndex)
			{
				const FNamePart& Part = Parts[PartIndex];
				if (PartIndex > 0 && Part.Area < ComponentCells.Num() * 0.20) continue;
				if (Part.To - Part.From < 2) continue;
				const double RawStartT = MinT + Part.From * BinStep;
				const double RawEndT = MinT + Part.To * BinStep;
				const double PartCenterT = (RawStartT + RawEndT) * 0.5;
				const double HalfSpan = (RawEndT - RawStartT) * 0.47;
				if (HalfSpan < FMath::Min(StepX, StepY) * 0.5) continue;

				TArray<double> ThicknessSamples;
				ThicknessSamples.Reserve(Part.To - Part.From);
				double Matrix[3][4] = {};
				int32 FitSamples = 0;
				for (int32 Bin = Part.From; Bin < Part.To; ++Bin)
				{
					if (BinArea[Bin] <= 0.0) continue;
					ThicknessSamples.Add(Thickness[Bin]);
					const double BinCenterT = MinT + (Bin + 0.5) * BinStep;
					const double X = (BinCenterT - PartCenterT) / HalfSpan;
					const double S = BinAcross[Bin] / BinArea[Bin];
					const double Weight = BinArea[Bin];
					const double Powers[3] = { 1.0, X, X * X };
					for (int32 Row = 0; Row < 3; ++Row)
					{
						for (int32 Column = 0; Column < 3; ++Column) Matrix[Row][Column] += Weight * Powers[Row] * Powers[Column];
						Matrix[Row][3] += Weight * Powers[Row] * S;
					}
					++FitSamples;
				}
				if (ThicknessSamples.IsEmpty()) continue;
				ThicknessSamples.Sort();
				const double MedianThickness = ThicknessSamples[ThicknessSamples.Num() / 2];
				double OffsetCurve[3] = {};
				bool bFitSucceeded = FitSamples >= 3;
				for (int32 Column = 0; bFitSucceeded && Column < 3; ++Column)
				{
					int32 Pivot = Column;
					for (int32 Row = Column + 1; Row < 3; ++Row)
						if (FMath::Abs(Matrix[Row][Column]) > FMath::Abs(Matrix[Pivot][Column])) Pivot = Row;
					for (int32 Entry = Column; Entry < 4; ++Entry) Swap(Matrix[Column][Entry], Matrix[Pivot][Entry]);
					if (FMath::Abs(Matrix[Column][Column]) <= UE_SMALL_NUMBER) { bFitSucceeded = false; break; }
					const double Divisor = Matrix[Column][Column];
					for (int32 Entry = Column; Entry < 4; ++Entry) Matrix[Column][Entry] /= Divisor;
					for (int32 Row = 0; Row < 3; ++Row)
					{
						if (Row == Column) continue;
						const double Factor = Matrix[Row][Column];
						for (int32 Entry = Column; Entry < 4; ++Entry) Matrix[Row][Entry] -= Factor * Matrix[Column][Entry];
					}
				}
				if (bFitSucceeded)
					for (int32 Coefficient = 0; Coefficient < 3; ++Coefficient) OffsetCurve[Coefficient] = Matrix[Coefficient][3];
				auto OffsetAt = [&OffsetCurve, bFitSucceeded](const double X)
				{
					return bFitSucceeded ? OffsetCurve[0] + OffsetCurve[1] * X + OffsetCurve[2] * X * X : 0.0;
				};
				const FVector2D Start = Centroid + Axis * (PartCenterT - HalfSpan) + Normal * OffsetAt(-1.0);
				const FVector2D End = Centroid + Axis * (PartCenterT + HalfSpan) + Normal * OffsetAt(1.0);
				const double ControlOffset = (OffsetAt(-1.0) + OffsetAt(1.0)) * 0.5 - (bFitSucceeded ? 2.0 * OffsetCurve[2] : 0.0);
				FVector2D Control = Centroid + Axis * PartCenterT + Normal * ControlOffset;
				const FVector2D ChordMid = (Start + End) * 0.5;
			auto BendCosine = [&Start, &End](const FVector2D& P)
				{
					const FVector2D A = Start - P, B = End - P;
					return A.SizeSquared() <= UE_SMALL_NUMBER || B.SizeSquared() <= UE_SMALL_NUMBER ? -1.0 : FVector2D::DotProduct(A, B) / (A.Size() * B.Size());
				};
				for (int32 Pull = 0; Pull < 30 && BendCosine(Control) > MaxBendCosine; ++Pull) Control = ChordMid + (Control - ChordMid) * 0.8;

				const FVector2D CurveNormal = FVector2D(-(End - Start).Y, (End - Start).X).GetSafeNormal();
				const double EdgeOffset = MedianThickness * CapHeight * 0.5;
				int32 InsideSamples = 0, TotalSamples = 0;
				for (int32 Sample = 0; Sample <= 12; ++Sample)
				{
					const double T = static_cast<double>(Sample) / 12.0, U = 1.0 - T;
					const FVector2D P = U * U * Start + 2.0 * U * T * Control + T * T * End;
					for (const double Side : { -1.0, 0.0, 1.0 })
					{
						++TotalSamples;
						if (LocalIndexByCell.Contains(PositionCell(P + CurveNormal * (EdgeOffset * Side)))) ++InsideSamples;
					}
				}
				const double InsideShare = TotalSamples > 0 ? static_cast<double>(InsideSamples) / TotalSamples : 0.0;
				FNameCandidate Candidate;
				Candidate.Start = Start; Candidate.Control = Control; Candidate.End = End;
				Candidate.Center = Centroid + Axis * PartCenterT + Normal * OffsetAt(0.0);
				Candidate.Axis = Axis; Candidate.Length = HalfSpan * 2.0; Candidate.Thickness = MedianThickness;
				Candidate.Score = FMath::Min(Candidate.Length / NameAspect, MedianThickness) * InsideShare * InsideShare *
					(1.0 - LevelPreference * FMath::Abs(FMath::Sin(Angle)));
				AngleCandidates.Add(Candidate);
			}
			if (!AngleCandidates.IsEmpty() && AngleCandidates[0].Score > Best.Score)
			{
				Best = AngleCandidates[0];
				BestAdditional.Reset();
				for (int32 CandidateIndex = 1; CandidateIndex < AngleCandidates.Num(); ++CandidateIndex)
					BestAdditional.Add(AngleCandidates[CandidateIndex]);
			}
		}

		if (Best.Score < 0.0)
		{
			// Keep a deterministic fallback for tiny islands that cannot fill three bins.
			Best.Center = Centroid;
			Best.Axis = FVector2D(FMath::Cos(PrincipalAngle), FMath::Sin(PrincipalAngle));
			if (Best.Axis.X < 0.0 || (FMath::IsNearlyZero(Best.Axis.X) && Best.Axis.Y < 0.0)) Best.Axis *= -1.0;
			Best.Length = FMath::Min(StepX, StepY) * 0.9;
			Best.Thickness = FMath::Min(StepX, StepY);
			Best.Start = Best.Center - Best.Axis * (Best.Length * 0.5);
			Best.End = Best.Center + Best.Axis * (Best.Length * 0.5);
			Best.Control = Best.Center;
		}

		auto AppendPath = [&](const FNameCandidate& Candidate)
		{
			FWorldMapStateLabelPath& LabelPath = OutPaths.AddDefaulted_GetRef();
			LabelPath.StateID = StateID;
			LabelPath.LandArea = ComponentCells.Num();
			LabelPath.OpenCenterUV = FVector2D(Candidate.Center.X / WorldWidthCm + 0.5,
				0.5 - Candidate.Center.Y / MapHeight);
			LabelPath.OpenRadiusCm = static_cast<float>(Candidate.Thickness * 0.5);
			LabelPath.LineClearanceCm = static_cast<float>(Candidate.Thickness);
			LabelPath.CurveUV.Reserve(CurveSamples + 1);
			for (int32 Sample = 0; Sample <= CurveSamples; ++Sample)
			{
				const double T = static_cast<double>(Sample) / CurveSamples;
				const double OneMinusT = 1.0 - T;
				const FVector2D P = OneMinusT * OneMinusT * Candidate.Start + 2.0 * OneMinusT * T * Candidate.Control + T * T * Candidate.End;
				LabelPath.CurveUV.Emplace(P.X / WorldWidthCm + 0.5, 0.5 - P.Y / MapHeight);
			}
		};
		AppendPath(Best);
		for (const FNameCandidate& Candidate : BestAdditional) AppendPath(Candidate);
	}
}

void FStateLabelPlacementSolver::BuildStatePaths(
	const int32 StateID,
	const TArray<FWorldMapStateLabelData>& LabelData,
	const TArray<TSet<int32>>& CachedLocationIDsByState,
	const TArray<int32>& GridCellOffsetsByLocation,
	const TArray<int32>& GridCellIndicesByLocation,
	const TArray<uint32>& GeneratedLocationIds,
	const TArray<int32>& LocationStateIds,
	const int32 GridWidth,
	const int32 GridHeight,
	const double WorldWidthCm,
	const double MapHeightCm,
	TArray<FWorldMapStateLabelPath>& OutPaths)
{
	if (!LabelData.IsValidIndex(StateID) || !CachedLocationIDsByState.IsValidIndex(StateID) ||
		CachedLocationIDsByState[StateID].IsEmpty() || GridWidth < 3 || GridHeight < 3 ||
		GridCellOffsetsByLocation.Num() != LocationStateIds.Num() + 1 ||
		GeneratedLocationIds.Num() != GridWidth * GridHeight) return;

	TArray<int32> OwnedCellIndices;
	int64 EstimatedCellCount = 0;
	for (const int32 LocationID : CachedLocationIDsByState[StateID])
		if (GridCellOffsetsByLocation.IsValidIndex(LocationID + 1))
			EstimatedCellCount += GridCellOffsetsByLocation[LocationID + 1] - GridCellOffsetsByLocation[LocationID];
	if (EstimatedCellCount <= 0 || EstimatedCellCount > MAX_int32) return;
	OwnedCellIndices.Reserve(static_cast<int32>(EstimatedCellCount));
	for (const int32 LocationID : CachedLocationIDsByState[StateID])
	{
		if (!GridCellOffsetsByLocation.IsValidIndex(LocationID + 1)) continue;
		const int32 Start = GridCellOffsetsByLocation[LocationID];
		const int32 Count = GridCellOffsetsByLocation[LocationID + 1] - Start;
		if (Count > 0 && GridCellIndicesByLocation.IsValidIndex(Start + Count - 1))
			OwnedCellIndices.Append(GridCellIndicesByLocation.GetData() + Start, Count);
	}
	BuildStatePaths(StateID, OwnedCellIndices, GridWidth, GridHeight, WorldWidthCm, MapHeightCm, OutPaths);
}
