// Copyright Epic Games, Inc. All Rights Reserved.

#include "WorldMap/WorldLocationGenerator.h"
#include "WorldMap/WorldBorderPipeline.h"

#include "HAL/FileManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

#include <queue>
#include <vector>

namespace WorldLocationGenerator
{
	namespace
	{
		struct FLocationQueueNode
		{
			float Distance;
			int32 Cell;
			uint32 LocationId;
		};

		struct FLocationQueueCompare
		{
			bool operator()(const FLocationQueueNode& A, const FLocationQueueNode& B) const
			{
				return A.Distance > B.Distance;
			}
		};

		struct FLocationAccumulator
		{
			double SumX = 0.0;
			double SumY = 0.0;
			int64 CellCount = 0;
			int32 LabelAnchorCell = INDEX_NONE;
			double LabelAnchorDistance = TNumericLimits<double>::Max();
			TArray<uint32> Neighbors;
		};

		static float BoundaryWarp(const int32 X, const int32 Y, const int32 Seed)
		{
			auto Noise = [Seed](const float PX, const float PY, const int32 Salt)
			{
				const int32 IX = FMath::FloorToInt(PX), IY = FMath::FloorToInt(PY);
				const float FX = FMath::SmoothStep(0.0f, 1.0f, PX - IX);
				const float FY = FMath::SmoothStep(0.0f, 1.0f, PY - IY);
				auto Value = [Seed, Salt](const int32 VX, const int32 VY)
				{
					uint32 H = static_cast<uint32>(VX) * 0x8da6b343u ^ static_cast<uint32>(VY) * 0xd8163841u ^ static_cast<uint32>(Seed + Salt) * 0xcb1ab31fu;
					H ^= H >> 13; H *= 0x85ebca6bu; H ^= H >> 16;
					return static_cast<float>(H & 0xffffu) / 32767.5f - 1.0f;
				};
				const float A = FMath::Lerp(Value(IX, IY), Value(IX + 1, IY), FX);
				const float B = FMath::Lerp(Value(IX, IY + 1), Value(IX + 1, IY + 1), FX);
				return FMath::Lerp(A, B, FY);
			};
			const float FX = static_cast<float>(X), FY = static_cast<float>(Y);
			// Mix broad meanders with shorter wavelength variation. A broad-only
			// field left long axis-aligned runs in the cell graph.
			return Noise(FX / 700.0f, FY / 650.0f, 11) * 0.30f
				+ Noise(FX / 220.0f, FY / 190.0f, 37) * 0.25f
				+ Noise(FX / 64.0f, FY / 52.0f, 71) * 0.20f
				+ Noise(FX / 18.0f, FY / 15.0f, 103) * 0.16f
				+ Noise(FX / 5.0f, FY / 4.0f, 149) * 0.09f;
		}

		static bool SaveIdMap(const FString& Path, const TArray<uint32>& SourceLocationIds, const int32 SourceWidth, const int32 SourceHeight, FString& OutError)
		{
			const int64 SourceCount = static_cast<int64>(SourceWidth) * SourceHeight;
			if (SourceLocationIds.Num() != SourceCount)
			{
				OutError = TEXT("Location ID image buffers do not match the source map dimensions.");
				return false;
			}
			TArray64<uint8> Raw;
			Raw.SetNumUninitialized(SourceCount * 4);
			for (int32 Y = 0; Y < SourceHeight; ++Y)
			{
				for (int32 X = 0; X < SourceWidth; ++X)
				{
					const int32 SourceIndex = Y * SourceWidth + X;
					const uint32 Id = SourceLocationIds[Y * SourceWidth + X];
					const int64 OutputIndex = (static_cast<int64>(Y) * SourceWidth + X) * 4;
					Raw[OutputIndex] = static_cast<uint8>(Id & 0xff);
					Raw[OutputIndex + 1] = static_cast<uint8>((Id >> 8) & 0xff);
					Raw[OutputIndex + 2] = static_cast<uint8>((Id >> 16) & 0xff);
					Raw[OutputIndex + 3] = 255;
				}
			}

			IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
			TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
			if (!Wrapper.IsValid() || !Wrapper->SetRaw(Raw.GetData(), Raw.Num(), SourceWidth, SourceHeight, ERGBFormat::RGBA, 8))
			{
				OutError = TEXT("Could not encode the RGB24 location ID map.");
				return false;
			}
			const TArray64<uint8> Compressed = Wrapper->GetCompressed(100);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			if (!FFileHelper::SaveArrayToFile(Compressed, *Path))
			{
				OutError = FString::Printf(TEXT("Could not save location ID map: %s"), *Path);
				return false;
			}
			return true;
		}

		static bool RebuildLocationMetadataFromIds(const TArray<uint32>& LocationIds, const int32 Width, const int32 Height,
			const int32 LocationCount, const FString& CsvPath, FString& OutError)
		{
			if (Width < 2 || Height < 2 || LocationIds.Num() != static_cast<int64>(Width) * Height)
			{
				OutError = TEXT("Cannot rebuild location metadata: the canonical ID map dimensions are invalid.");
				return false;
			}
			TArray<FLocationAccumulator> Accumulators;
			Accumulators.SetNum(LocationCount + 1);
			TArray<uint64> AdjacencyPairs;
			AdjacencyPairs.Reserve(static_cast<int64>(Width) * Height / 20);
			for (int32 Y = 0; Y < Height; ++Y)
			{
				for (int32 X = 0; X < Width; ++X)
				{
					const int32 Index = Y * Width + X;
					const uint32 Id = LocationIds[Index];
					if (Id == 0) continue;
					if (Id > static_cast<uint32>(LocationCount))
					{
						OutError = FString::Printf(TEXT("Canonical ID map contains out-of-range ID %u (maximum %d)."), Id, LocationCount);
						return false;
					}
					FLocationAccumulator& Acc = Accumulators[Id];
					Acc.SumX += X;
					Acc.SumY += Y;
					++Acc.CellCount;
					if (X + 1 < Width)
					{
						const uint32 Other = LocationIds[Index + 1];
						if (Other != 0 && Other != Id) AdjacencyPairs.Add((static_cast<uint64>(FMath::Min(Id, Other)) << 32) | FMath::Max(Id, Other));
					}
					if (Y + 1 < Height)
					{
						const uint32 Other = LocationIds[Index + Width];
						if (Other != 0 && Other != Id) AdjacencyPairs.Add((static_cast<uint64>(FMath::Min(Id, Other)) << 32) | FMath::Max(Id, Other));
					}
				}
			}
			for (int32 Index = 0; Index < LocationIds.Num(); ++Index)
			{
				const uint32 Id = LocationIds[Index];
				if (Id == 0) continue;
				const FLocationAccumulator& Acc = Accumulators[Id];
				if (!Acc.CellCount) continue;
				const double CenterX = Acc.SumX / Acc.CellCount;
				const double CenterY = Acc.SumY / Acc.CellCount;
				const double DX = static_cast<double>(Index % Width) - CenterX;
				const double DY = static_cast<double>(Index / Width) - CenterY;
				const double Distance = DX * DX + DY * DY;
				FLocationAccumulator& MutableAcc = Accumulators[Id];
				if (Distance < MutableAcc.LabelAnchorDistance)
				{
					MutableAcc.LabelAnchorDistance = Distance;
					MutableAcc.LabelAnchorCell = Index;
				}
			}
			AdjacencyPairs.Sort();
			uint64 PreviousPair = TNumericLimits<uint64>::Max();
			for (const uint64 Pair : AdjacencyPairs)
			{
				if (Pair == PreviousPair) continue;
				PreviousPair = Pair;
				const uint32 A = static_cast<uint32>(Pair >> 32), B = static_cast<uint32>(Pair);
				Accumulators[A].Neighbors.Add(B);
				Accumulators[B].Neighbors.Add(A);
			}

			FString Csv = TEXT("ID,Name,CenterU,CenterV,LabelU,LabelV,LandPixels,TerrainType,Neighbors\n");
		Csv.Reserve(LocationCount * 56);
			for (int32 Id = 1; Id <= LocationCount; ++Id)
			{
				const FLocationAccumulator& Acc = Accumulators[Id];
				if (Acc.CellCount == 0)
				{
					OutError = FString::Printf(TEXT("Canonical location ID %d has no pixels; refusing to rebuild location metadata."), Id);
					return false;
				}
				const double CenterU = Acc.SumX / Acc.CellCount / FMath::Max(1, Width - 1);
				const double CenterV = Acc.SumY / Acc.CellCount / FMath::Max(1, Height - 1);
				const int32 AnchorCell = Acc.LabelAnchorCell;
				const double LabelU = AnchorCell != INDEX_NONE ? static_cast<double>(AnchorCell % Width) / FMath::Max(1, Width - 1) : CenterU;
				const double LabelV = AnchorCell != INDEX_NONE ? static_cast<double>(AnchorCell / Width) / FMath::Max(1, Height - 1) : CenterV;
				Csv += FString::Printf(TEXT("%d,Location %05d,%.8f,%.8f,%.8f,%.8f,%lld,Unknown,"), Id, Id, CenterU, CenterV, LabelU, LabelV, Acc.CellCount);
				for (int32 NeighborIndex = 0; NeighborIndex < Acc.Neighbors.Num(); ++NeighborIndex)
				{
					if (NeighborIndex) Csv += TEXT(";");
					Csv += FString::FromInt(static_cast<int32>(Acc.Neighbors[NeighborIndex]));
				}
				Csv += TEXT("\n");
			}
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(CsvPath), true);
			if (!FFileHelper::SaveStringToFile(Csv, *CsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutError = FString::Printf(TEXT("Could not save canonical location metadata: %s"), *CsvPath);
				return false;
			}
			return true;
		}

		struct FMicroEdge
		{
			int32 Neighbor = INDEX_NONE;
			float Cost = 1.0f;
		};

		static uint32 HashPair(const uint64 Pair, const int32 Seed)
		{
			uint32 Hash = static_cast<uint32>(Pair) ^ static_cast<uint32>(Pair >> 32) ^ static_cast<uint32>(Seed);
			Hash ^= Hash >> 16;
			Hash *= 0x7feb352du;
			Hash ^= Hash >> 15;
			Hash *= 0x846ca68bu;
			return Hash ^ (Hash >> 16);
		}

		static bool BuildMicroVoronoi(const int32 Width, const int32 Height, const TArray<FIntPoint>& Sites, TArray<uint32>& OutLabels, FString& OutError)
		{
			if (Sites.IsEmpty()) { OutError = TEXT("No micro-cell centers were generated."); return false; }
			const int64 PixelCount = static_cast<int64>(Width) * Height;
			OutLabels.Init(0, PixelCount);
			TArray<int32> CenterX, CenterY;
			CenterX.SetNumUninitialized(Sites.Num());
			CenterY.SetNumUninitialized(Sites.Num());
			TArray<TArray<int32>> SitesByRow;
			SitesByRow.SetNum(Height);
			for (int32 SiteIndex = 0; SiteIndex < Sites.Num(); ++SiteIndex)
			{
				const int32 X = FMath::Clamp(Sites[SiteIndex].X, 0, Width - 1);
				const int32 Y = FMath::Clamp(Sites[SiteIndex].Y, 0, Height - 1);
				CenterX[SiteIndex] = X;
				CenterY[SiteIndex] = Y;
				SitesByRow[Y].Add(SiteIndex);
			}

			// Horizontal 1D nearest-site pass. At most a few dozen centers occur in each row.
			TArray<int32> RowSites;
			for (int32 Y = 0; Y < Height; ++Y)
			{
				RowSites = SitesByRow[Y];
				if (RowSites.IsEmpty()) continue;
				RowSites.Sort([&CenterX](const int32 A, const int32 B) { return CenterX[A] < CenterX[B]; });
				int32 Right = 0;
				for (int32 X = 0; X < Width; ++X)
				{
					while (Right + 1 < RowSites.Num() && CenterX[RowSites[Right + 1]] <= X) ++Right;
					int32 Best = RowSites[Right];
					if (Right + 1 < RowSites.Num())
					{
						const int32 LeftDistance = FMath::Abs(X - CenterX[Best]);
						const int32 RightDistance = FMath::Abs(X - CenterX[RowSites[Right + 1]]);
						if (RightDistance < LeftDistance) Best = RowSites[Right + 1];
					}
					OutLabels[Y * Width + X] = static_cast<uint32>(Best + 1);
				}
			}

			// Vertical lower-envelope pass gives an exact Euclidean Voronoi assignment in O(width*height).
			std::vector<int32> EnvelopeRows;
			std::vector<uint32> EnvelopeIds;
			std::vector<double> EnvelopeValues;
			std::vector<int32> V;
			std::vector<double> Z;
			EnvelopeRows.reserve(Height); EnvelopeIds.reserve(Height); EnvelopeValues.reserve(Height);
			V.reserve(Height); Z.reserve(Height + 1);
			for (int32 X = 0; X < Width; ++X)
			{
				EnvelopeRows.clear(); EnvelopeIds.clear(); EnvelopeValues.clear(); V.clear(); Z.clear();
				for (int32 Y = 0; Y < Height; ++Y)
				{
					const uint32 Id = OutLabels[Y * Width + X];
					if (!Id) continue;
					const int32 SiteIndex = static_cast<int32>(Id - 1);
					const double DX = X - CenterX[SiteIndex];
					const double F = DX * DX;
					EnvelopeRows.push_back(Y);
					EnvelopeIds.push_back(Id);
					EnvelopeValues.push_back(F);
				}
				if (EnvelopeRows.empty()) { OutError = TEXT("Micro-cell Voronoi transform found an empty column."); return false; }
				V.resize(EnvelopeRows.size());
				Z.resize(EnvelopeRows.size() + 1);
				int32 K = 0;
				V[0] = 0;
				Z[0] = -TNumericLimits<double>::Max();
				Z[1] = TNumericLimits<double>::Max();
				for (int32 Q = 1; Q < static_cast<int32>(EnvelopeRows.size()); ++Q)
				{
					double Intersection = 0.0;
					for (;;)
					{
						const int32 Previous = V[K];
						const double QRow = EnvelopeRows[Q], PreviousRow = EnvelopeRows[Previous];
						Intersection = ((EnvelopeValues[Q] + QRow * QRow) - (EnvelopeValues[Previous] + PreviousRow * PreviousRow)) / (2.0 * (QRow - PreviousRow));
						if (Intersection > Z[K] || K == 0) break;
						--K;
					}
					if (K == 0 && Intersection <= Z[K])
					{
						V[0] = Q;
						Z[1] = TNumericLimits<double>::Max();
						continue;
					}
					++K;
					V[K] = Q;
					Z[K] = Intersection;
					Z[K + 1] = TNumericLimits<double>::Max();
				}
				int32 EnvelopeIndex = 0;
				for (int32 Y = 0; Y < Height; ++Y)
				{
					while (EnvelopeIndex < K && Z[EnvelopeIndex + 1] < Y) ++EnvelopeIndex;
					OutLabels[Y * Width + X] = EnvelopeIds[V[EnvelopeIndex]];
				}
			}
			return true;
		}

		static bool MergeMicroCellsToLocations(
			const TArray<uint32>& MicroIds,
			const TArray<uint8>& LandMask,
			const int32 Width,
			const int32 Height,
			const int32 MicroCellCount,
			const TArray<FIntPoint>& MicroCellCenters,
			const TArray<int32>& LocationSeedMicroIds,
			const int32 LocationCount,
			const int32 Seed,
			TArray<uint32>& OutLocationByMicroId,
			FString& OutError)
		{
			const int64 PixelCount = static_cast<int64>(Width) * Height;
			if (MicroIds.Num() != PixelCount || LandMask.Num() != PixelCount || MicroCellCenters.Num() != MicroCellCount || MicroCellCount <= 0 || LocationSeedMicroIds.Num() != LocationCount)
			{
				OutError = TEXT("Micro-cell graph inputs have incompatible dimensions.");
				return false;
			}

			TArray<uint64> AdjacencyPairs;
			AdjacencyPairs.Reserve(MicroCellCount * 10);
			auto AddPair = [&AdjacencyPairs](const uint32 A, const uint32 B)
			{
				if (A == 0 || B == 0 || A == B) return;
				AdjacencyPairs.Add((static_cast<uint64>(FMath::Min(A, B)) << 32) | FMath::Max(A, B));
			};
			for (int32 Y = 0; Y < Height; ++Y)
			{
				const int32 Row = Y * Width;
				for (int32 X = 0; X < Width; ++X)
				{
					const int32 Index = Row + X;
					if (!LandMask[Index]) continue;
					const uint32 Id = MicroIds[Index];
					if (X + 1 < Width && LandMask[Index + 1]) AddPair(Id, MicroIds[Index + 1]);
					if (Y + 1 < Height && LandMask[Index + Width]) AddPair(Id, MicroIds[Index + Width]);
				}
			}
			AdjacencyPairs.Sort();
			int32 UniqueCount = 0;
			for (int32 Index = 0; Index < AdjacencyPairs.Num(); ++Index)
				if (Index == 0 || AdjacencyPairs[Index] != AdjacencyPairs[Index - 1]) AdjacencyPairs[UniqueCount++] = AdjacencyPairs[Index];
			AdjacencyPairs.SetNum(UniqueCount, EAllowShrinking::No);

			TArray<int32> Offsets;
			Offsets.Init(0, MicroCellCount + 2);
			for (const uint64 Pair : AdjacencyPairs)
			{
				const uint32 A = static_cast<uint32>(Pair >> 32), B = static_cast<uint32>(Pair);
				if (A > 0 && A <= static_cast<uint32>(MicroCellCount)) ++Offsets[A + 1];
				if (B > 0 && B <= static_cast<uint32>(MicroCellCount)) ++Offsets[B + 1];
			}
			for (int32 Index = 1; Index < Offsets.Num(); ++Index) Offsets[Index] += Offsets[Index - 1];
			TArray<int32> Neighbors;
			Neighbors.SetNumUninitialized(Offsets.Last());
			TArray<int32> WriteCursor = Offsets;
			for (const uint64 Pair : AdjacencyPairs)
			{
				const int32 A = static_cast<int32>(Pair >> 32), B = static_cast<int32>(Pair);
				Neighbors[WriteCursor[A]++] = B;
				Neighbors[WriteCursor[B]++] = A;
			}

			OutLocationByMicroId.Init(0, MicroCellCount + 1);
			TArray<float> Distances;
			Distances.Init(TNumericLimits<float>::Max(), MicroCellCount + 1);
			std::priority_queue<FLocationQueueNode, std::vector<FLocationQueueNode>, FLocationQueueCompare> Frontier;
			for (int32 LocationIndex = 0; LocationIndex < LocationCount; ++LocationIndex)
			{
				const int32 MicroId = LocationSeedMicroIds[LocationIndex];
				if (MicroId <= 0 || MicroId > MicroCellCount || Distances[MicroId] == 0.0f) continue;
				const uint32 LocationId = static_cast<uint32>(LocationIndex + 1);
				Distances[MicroId] = 0.0f;
				OutLocationByMicroId[MicroId] = LocationId;
				Frontier.push({ 0.0f, MicroId, LocationId });
			}
			while (!Frontier.empty())
			{
				const FLocationQueueNode Node = Frontier.top();
				Frontier.pop();
				if (Node.Distance > Distances[Node.Cell] + 1.0e-4f || OutLocationByMicroId[Node.Cell] != Node.LocationId) continue;
				for (int32 EdgeIndex = Offsets[Node.Cell]; EdgeIndex < Offsets[Node.Cell + 1]; ++EdgeIndex)
				{
					const int32 Neighbor = Neighbors[EdgeIndex];
					const uint32 A = static_cast<uint32>(FMath::Min(Node.Cell, Neighbor));
					const uint32 B = static_cast<uint32>(FMath::Max(Node.Cell, Neighbor));
					const uint64 Pair = (static_cast<uint64>(A) << 32) | B;
					const FIntPoint& ACenter = MicroCellCenters[Node.Cell - 1];
					const FIntPoint& BCenter = MicroCellCenters[Neighbor - 1];
					const int32 MidX = (ACenter.X + BCenter.X) / 2;
					const int32 MidY = (ACenter.Y + BCenter.Y) / 2;
					const uint32 EdgeHash = HashPair(Pair, Seed);
					const float TinyVariation = static_cast<float>(EdgeHash & 0xffffu) / 65535.0f - 0.5f;
					const float Latitude = (static_cast<float>(MidY) / FMath::Max(1, Height - 1) - 0.5f) * PI;
					const float LongitudeScale = FMath::Max(0.08f, FMath::Cos(Latitude));
					const float DX = static_cast<float>(BCenter.X - ACenter.X) * LongitudeScale;
					const float DY = static_cast<float>(BCenter.Y - ACenter.Y);
					const float CenterDistance = FMath::Max(1.0f, FMath::Sqrt(DX * DX + DY * DY));
					// Equal cost per graph hop approximated Manhattan distance and formed boxes.
					const float EdgeCost = CenterDistance * FMath::Max(0.35f, 1.0f + BoundaryWarp(MidX, MidY, Seed) * 0.55f + TinyVariation * 0.12f);
					const float NewDistance = Node.Distance + EdgeCost;
					if (NewDistance + 1.0e-4f >= Distances[Neighbor]) continue;
					Distances[Neighbor] = NewDistance;
					OutLocationByMicroId[Neighbor] = Node.LocationId;
					Frontier.push({ NewDistance, Neighbor, Node.LocationId });
				}
			}
			// A Voronoi micro-cell can intersect multiple disconnected landmasses.
			// If its seed-bearing component is on another island, the land-only graph
			// cannot reach it. Assign such a fragment to the geographically nearest
			// location seed instead of aborting the whole world build.
			int32 UnassignedCount = 0;
			for (int32 MicroId = 1; MicroId <= MicroCellCount; ++MicroId)
				if (OutLocationByMicroId[MicroId] == 0) ++UnassignedCount;
			if (UnassignedCount > 0)
			{
				constexpr int32 BinSize = 256;
				const int32 BinsX = (Width + BinSize - 1) / BinSize;
				const int32 BinsY = (Height + BinSize - 1) / BinSize;
				TArray<TArray<FIntPoint>> SeedBins;
				SeedBins.SetNum(BinsX * BinsY);
				for (int32 LocationIndex = 0; LocationIndex < LocationCount; ++LocationIndex)
				{
					const int32 SeedMicroId = LocationSeedMicroIds[LocationIndex];
					if (SeedMicroId <= 0 || SeedMicroId > MicroCellCount) continue;
					const FIntPoint& Center = MicroCellCenters[SeedMicroId - 1];
					const int32 BinX = FMath::Clamp(Center.X / BinSize, 0, BinsX - 1);
					const int32 BinY = FMath::Clamp(Center.Y / BinSize, 0, BinsY - 1);
					SeedBins[BinY * BinsX + BinX].Add(FIntPoint(SeedMicroId, LocationIndex + 1));
				}

				for (int32 MicroId = 1; MicroId <= MicroCellCount; ++MicroId)
				{
					if (OutLocationByMicroId[MicroId] != 0) continue;
					const FIntPoint& Query = MicroCellCenters[MicroId - 1];
					const int32 QueryBinX = FMath::Clamp(Query.X / BinSize, 0, BinsX - 1);
					const int32 QueryBinY = FMath::Clamp(Query.Y / BinSize, 0, BinsY - 1);
					float BestDistanceSquared = TNumericLimits<float>::Max();
					uint32 BestLocationId = 0;
					const int32 MaxRing = FMath::Max(BinsX, BinsY);
					for (int32 Ring = 0; Ring <= MaxRing; ++Ring)
					{
						const int32 MinBinX = FMath::Max(0, QueryBinX - Ring);
						const int32 MaxBinX = FMath::Min(BinsX - 1, QueryBinX + Ring);
						const int32 MinBinY = FMath::Max(0, QueryBinY - Ring);
						const int32 MaxBinY = FMath::Min(BinsY - 1, QueryBinY + Ring);
						for (int32 BinY = MinBinY; BinY <= MaxBinY; ++BinY)
						{
							for (int32 BinX = MinBinX; BinX <= MaxBinX; ++BinX)
							{
								if (Ring > 0 && BinX != MinBinX && BinX != MaxBinX && BinY != MinBinY && BinY != MaxBinY) continue;
								for (const FIntPoint& Entry : SeedBins[BinY * BinsX + BinX])
								{
									const FIntPoint& Center = MicroCellCenters[Entry.X - 1];
									const float DX = static_cast<float>(Center.X - Query.X);
									const float DY = static_cast<float>(Center.Y - Query.Y);
									const float DistanceSquared = DX * DX + DY * DY;
									if (DistanceSquared < BestDistanceSquared)
									{
										BestDistanceSquared = DistanceSquared;
										BestLocationId = static_cast<uint32>(Entry.Y);
									}
								}
							}
						}
						if (BestLocationId == 0) continue;

						float MinOutsideDistance = TNumericLimits<float>::Max();
						const int32 Left = (QueryBinX - Ring) * BinSize;
						const int32 Right = (QueryBinX + Ring + 1) * BinSize;
						const int32 Top = (QueryBinY - Ring) * BinSize;
						const int32 Bottom = (QueryBinY + Ring + 1) * BinSize;
						if (Left > 0) MinOutsideDistance = FMath::Min(MinOutsideDistance, static_cast<float>(Query.X - Left));
						if (Right < Width) MinOutsideDistance = FMath::Min(MinOutsideDistance, static_cast<float>(Right - Query.X));
						if (Top > 0) MinOutsideDistance = FMath::Min(MinOutsideDistance, static_cast<float>(Query.Y - Top));
						if (Bottom < Height) MinOutsideDistance = FMath::Min(MinOutsideDistance, static_cast<float>(Bottom - Query.Y));
						if (BestDistanceSquared <= MinOutsideDistance * MinOutsideDistance) break;
					}
					OutLocationByMicroId[MicroId] = BestLocationId;
				}
			}
			return true;
		}
	}

	bool Generate(
		const TArray<FColor>& LandMask,
		const TArray<uint16>& FullHeight,
		const int32 SourceWidth,
		const int32 SourceHeight,
		const int32 SolverStep,
		const int32 RequestedLocationCount,
		const int32 Seed,
		const FString& IdMapPath,
		const FString& SmoothedIdMapPath,
		const FString& CsvPath,
		const FString& BorderMaskPath,
		const FString& BorderSDFPath,
		const FString& BorderPathsCsvPath,
		const int32 BorderSmoothingIterations,
		const float BorderRadiusPixels,
		const float BorderWaviness,
		const WorldBorderPipeline::FLocationBoundarySDFSettings& SDFSettings,
		TArray<uint32>& OutSolverIds,
		int32& OutSolverWidth,
		int32& OutSolverHeight,
		bool& OutSmoothedIdsTopologyValid,
		bool& OutSmoothedIdsCanBeCanonical,
		FString& OutError)
	{
		OutError.Reset();
		OutSmoothedIdsTopologyValid = false;
		OutSmoothedIdsCanBeCanonical = false;
		const int32 PartitionWidth = FMath::Max(SourceWidth, 16384);
		const int32 PartitionHeight = FMath::Max(SourceHeight, 8192);
		const int32 Step = FMath::Clamp(SolverStep, 1, 16);
		OutSolverWidth = (PartitionWidth - 1) / Step + 1;
		OutSolverHeight = (PartitionHeight - 1) / Step + 1;
		const int32 CellCount = OutSolverWidth * OutSolverHeight;
		const int32 TargetCount = FMath::Clamp(RequestedLocationCount, 1000, 80000);
		const int32 MicroCellCount = TargetCount * 4;
		if (LandMask.Num() != static_cast<int64>(SourceWidth) * SourceHeight || FullHeight.Num() != LandMask.Num())
		{
			OutError = TEXT("Location generator received mismatched source image buffers.");
			return false;
		}
		if (TargetCount > 0x00ffffff)
		{
			OutError = TEXT("Location IDs exceed the RGB24 encoding capacity.");
			return false;
		}

		const int64 PartitionPixelCount = static_cast<int64>(PartitionWidth) * PartitionHeight;
		TArray<uint8> PartitionLandMask;
		PartitionLandMask.SetNumUninitialized(PartitionPixelCount);
		for (int32 Y = 0; Y < PartitionHeight; ++Y)
		{
			const int32 InputY = FMath::RoundToInt(static_cast<double>(Y) * (SourceHeight - 1) / FMath::Max(1, PartitionHeight - 1));
			for (int32 X = 0; X < PartitionWidth; ++X)
			{
				const int32 InputX = FMath::RoundToInt(static_cast<double>(X) * (SourceWidth - 1) / FMath::Max(1, PartitionWidth - 1));
			PartitionLandMask[Y * PartitionWidth + X] = LandMask[InputY * SourceWidth + InputX].R >= 128 ? 255 : 0;
			}
		}
		TArray<uint8> Land;
		TArray<uint16> Height;
		Land.SetNumUninitialized(CellCount);
		Height.SetNumUninitialized(CellCount);
		TArray<int32> LandCells;
		LandCells.Reserve(CellCount / 2);
		double ApproximateSurfaceArea = 0.0;
		for (int32 Y = 0; Y < OutSolverHeight; ++Y)
		{
			const int32 PartitionY = FMath::RoundToInt(static_cast<float>(Y) * (PartitionHeight - 1) / FMath::Max(1, OutSolverHeight - 1));
			const int32 SourceY = FMath::RoundToInt(static_cast<double>(PartitionY) * (SourceHeight - 1) / FMath::Max(1, PartitionHeight - 1));
			for (int32 X = 0; X < OutSolverWidth; ++X)
			{
				const int32 PartitionX = FMath::RoundToInt(static_cast<float>(X) * (PartitionWidth - 1) / FMath::Max(1, OutSolverWidth - 1));
				const int32 SourceX = FMath::RoundToInt(static_cast<double>(PartitionX) * (SourceWidth - 1) / FMath::Max(1, PartitionWidth - 1));
				const int32 Index = Y * OutSolverWidth + X;
				const int32 SourceIndex = SourceY * SourceWidth + SourceX;
				Land[Index] = LandMask[SourceIndex].R >= 128 ? 1 : 0;
				Height[Index] = FullHeight[SourceIndex];
				if (Land[Index])
				{
					LandCells.Add(Index);
					const float Latitude = (static_cast<float>(Y) / FMath::Max(1, OutSolverHeight - 1) - 0.5f) * PI;
					ApproximateSurfaceArea += FMath::Max(0.08f, FMath::Cos(Latitude));
				}
			}
		}
		if (LandCells.IsEmpty())
		{
			OutError = TEXT("No land pixels were found while generating locations.");
			return false;
		}

		// Identify disconnected land components first, so even small islands receive a seed.
		TArray<int32> ComponentIds;
		ComponentIds.Init(INDEX_NONE, CellCount);
		TArray<int32> ComponentSeeds;
		TArray<int32> ComponentSizes;
		TArray<int32> Queue;
		Queue.Reserve(4096);
		const int32 NeighborX[4] = { -1, 1, 0, 0 };
		const int32 NeighborY[4] = { 0, 0, -1, 1 };
		for (const int32 Start : LandCells)
		{
			if (ComponentIds[Start] != INDEX_NONE) continue;
			const int32 ComponentId = ComponentSeeds.Num();
			Queue.Reset();
			Queue.Add(Start);
			ComponentIds[Start] = ComponentId;
			double SumX = 0.0, SumY = 0.0;
			for (int32 Cursor = 0; Cursor < Queue.Num(); ++Cursor)
			{
				const int32 Current = Queue[Cursor];
				const int32 X = Current % OutSolverWidth, Y = Current / OutSolverWidth;
				SumX += X; SumY += Y;
				for (int32 N = 0; N < 4; ++N)
				{
					const int32 NX = X + NeighborX[N], NY = Y + NeighborY[N];
					if (NX < 0 || NX >= OutSolverWidth || NY < 0 || NY >= OutSolverHeight) continue;
					const int32 Next = NY * OutSolverWidth + NX;
					if (!Land[Next] || ComponentIds[Next] != INDEX_NONE) continue;
					ComponentIds[Next] = ComponentId;
					Queue.Add(Next);
				}
			}
			const double CenterX = SumX / Queue.Num(), CenterY = SumY / Queue.Num();
			int32 BestSeed = Queue[0];
			double BestDistance = TNumericLimits<double>::Max();
			for (const int32 Cell : Queue)
			{
				const double DX = Cell % OutSolverWidth - CenterX, DY = Cell / OutSolverWidth - CenterY;
				const double Distance = DX * DX + DY * DY;
				if (Distance < BestDistance) { BestDistance = Distance; BestSeed = Cell; }
			}
			ComponentSeeds.Add(BestSeed);
			ComponentSizes.Add(Queue.Num());
		}
		if (ComponentSeeds.Num() > TargetCount)
		{
			OutError = FString::Printf(TEXT("Found %d disconnected land fragments but target is only %d locations. Increase Location Solver Pixel Step or raise Target Location Count."), ComponentSeeds.Num(), TargetCount);
			return false;
		}

		TArray<uint8> IsSeed;
		IsSeed.Init(0, CellCount);
		TArray<int32> Seeds;
		Seeds.Reserve(MicroCellCount);
		for (const int32 ComponentSeed : ComponentSeeds)
		{
			if (!IsSeed[ComponentSeed]) { IsSeed[ComponentSeed] = 1; Seeds.Add(ComponentSeed); }
		}
		FRandomStream Random(Seed);
		TArray<int32> Candidates = LandCells;
		for (int32 Index = Candidates.Num() - 1; Index > 0; --Index)
		{
			const int32 SwapIndex = Random.RandRange(0, Index);
			Candidates.Swap(Index, SwapIndex);
		}
		const float IdealSpacing = FMath::Sqrt(static_cast<float>(ApproximateSurfaceArea) / MicroCellCount) * 0.45f;
		for (int32 Attempt = 0; Attempt < 7 && Seeds.Num() < MicroCellCount; ++Attempt)
		{
			const float MinSpacing = IdealSpacing * FMath::Pow(0.72f, Attempt);
			TMap<int64, TArray<FIntPoint>> SeedBuckets;
			const int32 BucketSize = FMath::Max(1, FMath::CeilToInt(MinSpacing));
			auto AddToBucket = [&](const int32 Cell)
			{
				const int32 X = Cell % OutSolverWidth, Y = Cell / OutSolverWidth;
				const int32 BX = X / BucketSize, BY = Y / BucketSize;
				const int64 Key = (static_cast<int64>(BY) << 32) | static_cast<uint32>(BX);
				SeedBuckets.FindOrAdd(Key).Add(FIntPoint(X, Y));
			};
			for (const int32 Existing : Seeds) AddToBucket(Existing);
			for (const int32 Candidate : Candidates)
			{
				if (Seeds.Num() >= MicroCellCount) break;
				if (IsSeed[Candidate]) continue;
				const int32 X = Candidate % OutSolverWidth, Y = Candidate / OutSolverWidth;
				const float Latitude = (static_cast<float>(Y) / FMath::Max(1, OutSolverHeight - 1) - 0.5f) * PI;
				const float LongitudeScale = FMath::Max(0.08f, FMath::Cos(Latitude));
				const int32 BX = X / BucketSize, BY = Y / BucketSize;
				bool bCrowded = false;
				const int32 SearchX = FMath::Clamp(FMath::CeilToInt(MinSpacing / (LongitudeScale * BucketSize)), 1, 32);
				const int32 SearchY = FMath::Clamp(FMath::CeilToInt(MinSpacing / BucketSize), 1, 32);
				for (int32 DY = -SearchY; DY <= SearchY && !bCrowded; ++DY)
				{
					for (int32 DX = -SearchX; DX <= SearchX && !bCrowded; ++DX)
					{
						const int32 NBX = BX + DX, NBY = BY + DY;
						if (NBX < 0 || NBY < 0) continue;
						const int64 Key = (static_cast<int64>(NBY) << 32) | static_cast<uint32>(NBX);
						if (const TArray<FIntPoint>* Points = SeedBuckets.Find(Key))
						{
							for (const FIntPoint& Point : *Points)
							{
								const int32 DX2 = Point.X - X, DY2 = Point.Y - Y;
								const float SurfaceDX = DX2 * LongitudeScale;
								if (SurfaceDX * SurfaceDX + DY2 * DY2 < MinSpacing * MinSpacing) { bCrowded = true; break; }
							}
						}
					}
				}
				if (bCrowded) continue;
				IsSeed[Candidate] = 1;
				Seeds.Add(Candidate);
				AddToBucket(Candidate);
			}
		}
		if (Seeds.Num() < MicroCellCount)
		{
			for (const int32 Candidate : Candidates)
			{
				if (Seeds.Num() >= MicroCellCount) break;
				if (IsSeed[Candidate]) continue;
				IsSeed[Candidate] = 1;
				Seeds.Add(Candidate);
			}
		}
		if (Seeds.Num() < MicroCellCount)
		{
			OutError = FString::Printf(TEXT("Only %d distinct land seed cells exist for %d requested micro-cells. Lower target count or solver step."), Seeds.Num(), MicroCellCount);
			return false;
		}

		// Keep the editor-side picking grid compact, but calculate the actual partition
		// and exported ID texture at the full source resolution. Each sampled land seed
		// is the center of a true-resolution Voronoi microcell; their irregular spacing
		// comes from the stochastic seed placement above.
		TArray<FIntPoint> SourceSites;
		SourceSites.Reserve(MicroCellCount);
		for (const int32 Cell : Seeds)
		{
			const int32 X = Cell % OutSolverWidth, Y = Cell / OutSolverWidth;
			const int32 PartitionX = FMath::RoundToInt(static_cast<double>(X) * (PartitionWidth - 1) / FMath::Max(1, OutSolverWidth - 1));
			const int32 PartitionY = FMath::RoundToInt(static_cast<double>(Y) * (PartitionHeight - 1) / FMath::Max(1, OutSolverHeight - 1));
			SourceSites.Add(FIntPoint(PartitionX, PartitionY));
		}
		TArray<uint32> MicroResolutionIds;
		if (!BuildMicroVoronoi(PartitionWidth, PartitionHeight, SourceSites, MicroResolutionIds, OutError)) return false;
		TArray<uint8> IsLocationSeedMicroCell;
		IsLocationSeedMicroCell.Init(0, MicroCellCount + 1);
		TArray<int32> LocationSeedMicroIds;
		LocationSeedMicroIds.Reserve(TargetCount);
		auto AddLocationSeedMicroCell = [&IsLocationSeedMicroCell, &LocationSeedMicroIds](const int32 MicroId)
		{
			if (MicroId > 0 && MicroId < IsLocationSeedMicroCell.Num() && !IsLocationSeedMicroCell[MicroId])
			{
				IsLocationSeedMicroCell[MicroId] = 1;
				LocationSeedMicroIds.Add(MicroId);
			}
		};
		// Preserve at least one destination on every disconnected land component.
		for (const int32 ComponentSeed : ComponentSeeds)
		{
			const int32 X = ComponentSeed % OutSolverWidth, Y = ComponentSeed / OutSolverWidth;
			const int32 PartitionX = FMath::RoundToInt(static_cast<double>(X) * (PartitionWidth - 1) / FMath::Max(1, OutSolverWidth - 1));
			const int32 PartitionY = FMath::RoundToInt(static_cast<double>(Y) * (PartitionHeight - 1) / FMath::Max(1, OutSolverHeight - 1));
			AddLocationSeedMicroCell(static_cast<int32>(MicroResolutionIds[PartitionY * PartitionWidth + PartitionX]));
		}
		TArray<int32> MicroSeedOrder;
		MicroSeedOrder.SetNumUninitialized(MicroCellCount);
		for (int32 Index = 0; Index < MicroCellCount; ++Index) MicroSeedOrder[Index] = Index + 1;
		for (int32 Index = MicroSeedOrder.Num() - 1; Index > 0; --Index) MicroSeedOrder.Swap(Index, Random.RandRange(0, Index));
		// Pick location centers with Poisson spacing over the physical map surface.
		// The old uniform random subset included near-duplicate centers and left
		// other areas under-seeded, producing very uneven location sizes.
		const float IdealLocationSpacing = FMath::Sqrt(static_cast<float>(ApproximateSurfaceArea) / TargetCount) * 0.82f;
		for (int32 Attempt = 0; Attempt < 7 && LocationSeedMicroIds.Num() < TargetCount; ++Attempt)
		{
			const float MinSpacing = IdealLocationSpacing * FMath::Pow(0.78f, Attempt);
			const int32 BucketSize = FMath::Max(1, FMath::CeilToInt(MinSpacing));
			TMap<int64, TArray<FIntPoint>> SeedBuckets;
			auto CompactCenter = [&Seeds, OutSolverWidth](const int32 MicroId)
			{
				const int32 Cell = Seeds[MicroId - 1];
				return FIntPoint(Cell % OutSolverWidth, Cell / OutSolverWidth);
			};
			auto AddToBucket = [&SeedBuckets, BucketSize](const FIntPoint& Point)
			{
				const int32 BX = Point.X / BucketSize, BY = Point.Y / BucketSize;
				const int64 Key = (static_cast<int64>(BY) << 32) | static_cast<uint32>(BX);
				SeedBuckets.FindOrAdd(Key).Add(Point);
			};
			for (const int32 ExistingMicroId : LocationSeedMicroIds) AddToBucket(CompactCenter(ExistingMicroId));
			for (const int32 MicroId : MicroSeedOrder)
			{
				if (LocationSeedMicroIds.Num() >= TargetCount) break;
				if (IsLocationSeedMicroCell[MicroId]) continue;
				const FIntPoint Candidate = CompactCenter(MicroId);
				const float Latitude = (static_cast<float>(Candidate.Y) / FMath::Max(1, OutSolverHeight - 1) - 0.5f) * PI;
				const float LongitudeScale = FMath::Max(0.08f, FMath::Cos(Latitude));
				const int32 BX = Candidate.X / BucketSize, BY = Candidate.Y / BucketSize;
				const int32 SearchX = FMath::Clamp(FMath::CeilToInt(MinSpacing / (LongitudeScale * BucketSize)), 1, 64);
				const int32 SearchY = FMath::Clamp(FMath::CeilToInt(MinSpacing / BucketSize), 1, 64);
				bool bCrowded = false;
				for (int32 DY = -SearchY; DY <= SearchY && !bCrowded; ++DY)
				{
					for (int32 DX = -SearchX; DX <= SearchX && !bCrowded; ++DX)
					{
						const int32 NBX = BX + DX, NBY = BY + DY;
						if (NBX < 0 || NBY < 0) continue;
						const int64 Key = (static_cast<int64>(NBY) << 32) | static_cast<uint32>(NBX);
						if (const TArray<FIntPoint>* Points = SeedBuckets.Find(Key))
						{
							for (const FIntPoint& Point : *Points)
							{
								const float DX2 = static_cast<float>(Point.X - Candidate.X) * LongitudeScale;
								const float DY2 = static_cast<float>(Point.Y - Candidate.Y);
								if (DX2 * DX2 + DY2 * DY2 < MinSpacing * MinSpacing) { bCrowded = true; break; }
							}
						}
					}
				}
				if (bCrowded) continue;
				AddLocationSeedMicroCell(MicroId);
				AddToBucket(Candidate);
			}
		}
		for (const int32 MicroId : MicroSeedOrder)
		{
			if (LocationSeedMicroIds.Num() >= TargetCount) break;
			AddLocationSeedMicroCell(MicroId);
		}
		if (LocationSeedMicroIds.Num() != TargetCount)
		{
			OutError = FString::Printf(TEXT("Could not choose %d distinct micro-cells as location centers; found %d."), TargetCount, LocationSeedMicroIds.Num());
			return false;
		}
		TArray<uint32> LocationByMicroId;
		if (!MergeMicroCellsToLocations(MicroResolutionIds, PartitionLandMask, PartitionWidth, PartitionHeight, MicroCellCount, SourceSites, LocationSeedMicroIds, TargetCount, Seed, LocationByMicroId, OutError)) return false;
		TArray<uint32> FullResolutionIds;
		FullResolutionIds.SetNumUninitialized(PartitionPixelCount);
		for (int32 Index = 0; Index < FullResolutionIds.Num(); ++Index)
		{
			const uint32 MicroId = PartitionLandMask[Index] ? MicroResolutionIds[Index] : 0;
			FullResolutionIds[Index] = MicroId < static_cast<uint32>(LocationByMicroId.Num()) ? LocationByMicroId[MicroId] : 0;
		}
		OutSolverIds.SetNumUninitialized(CellCount);
		for (int32 Y = 0; Y < OutSolverHeight; ++Y)
		{
			const int32 PartitionY = FMath::RoundToInt(static_cast<double>(Y) * (PartitionHeight - 1) / FMath::Max(1, OutSolverHeight - 1));
			for (int32 X = 0; X < OutSolverWidth; ++X)
			{
				const int32 PartitionX = FMath::RoundToInt(static_cast<double>(X) * (PartitionWidth - 1) / FMath::Max(1, OutSolverWidth - 1));
				OutSolverIds[Y * OutSolverWidth + X] = FullResolutionIds[PartitionY * PartitionWidth + PartitionX];
			}
		}

		TArray<FLocationAccumulator> Accumulators;
		Accumulators.SetNum(TargetCount + 1);
		TArray<uint64> AdjacencyPairs;
		AdjacencyPairs.Reserve(static_cast<int64>(PartitionWidth) * PartitionHeight / 20);
		for (int32 Y = 0; Y < PartitionHeight; ++Y)
		{
			for (int32 X = 0; X < PartitionWidth; ++X)
			{
				const int32 Cell = Y * PartitionWidth + X;
				if (!PartitionLandMask[Cell]) continue;
				const uint32 Id = FullResolutionIds[Cell];
				if (Id == 0) continue;
				FLocationAccumulator& Acc = Accumulators[Id];
				Acc.SumX += X; Acc.SumY += Y; ++Acc.CellCount;
				if (X + 1 < PartitionWidth)
				{
					const uint32 Other = FullResolutionIds[Cell + 1];
					if (Other && Other != Id) AdjacencyPairs.Add((static_cast<uint64>(FMath::Min(Id, Other)) << 32) | FMath::Max(Id, Other));
				}
				if (Y + 1 < PartitionHeight)
				{
					const uint32 Other = FullResolutionIds[Cell + PartitionWidth];
					if (Other && Other != Id) AdjacencyPairs.Add((static_cast<uint64>(FMath::Min(Id, Other)) << 32) | FMath::Max(Id, Other));
				}
			}
		}
		for (int32 Y = 0; Y < OutSolverHeight; ++Y)
		{
			for (int32 X = 0; X < OutSolverWidth; ++X)
			{
				const int32 Cell = Y * OutSolverWidth + X;
				const uint32 Id = OutSolverIds[Cell];
				if (!Id) continue;
				const FLocationAccumulator& Acc = Accumulators[Id];
				const double CenterX = Acc.SumX / Acc.CellCount;
				const double CenterY = Acc.SumY / Acc.CellCount;
				const double PixelX = static_cast<double>(X) * (PartitionWidth - 1) / FMath::Max(1, OutSolverWidth - 1);
				const double PixelY = static_cast<double>(Y) * (PartitionHeight - 1) / FMath::Max(1, OutSolverHeight - 1);
				const double DX = PixelX - CenterX, DY = PixelY - CenterY;
				const double Distance = DX * DX + DY * DY;
				FLocationAccumulator& MutableAcc = Accumulators[Id];
				if (Distance < MutableAcc.LabelAnchorDistance)
				{
					MutableAcc.LabelAnchorDistance = Distance;
					MutableAcc.LabelAnchorCell = Cell;
				}
			}
		}
		AdjacencyPairs.Sort();
		uint64 PreviousPair = TNumericLimits<uint64>::Max();
		for (const uint64 Pair : AdjacencyPairs)
		{
			if (Pair == PreviousPair) continue;
			PreviousPair = Pair;
			const uint32 A = static_cast<uint32>(Pair >> 32), B = static_cast<uint32>(Pair & 0xffffffffu);
			Accumulators[A].Neighbors.Add(B);
			Accumulators[B].Neighbors.Add(A);
		}

		FString Csv = TEXT("ID,Name,CenterU,CenterV,LabelU,LabelV,LandPixels,TerrainType,Neighbors\n");
		Csv.Reserve(TargetCount * 56);
		for (int32 Id = 1; Id <= TargetCount; ++Id)
		{
			const FLocationAccumulator& Acc = Accumulators[Id];
			const double CenterU = Acc.CellCount ? Acc.SumX / Acc.CellCount / FMath::Max(1, PartitionWidth - 1) : 0.0;
			const double CenterV = Acc.CellCount ? Acc.SumY / Acc.CellCount / FMath::Max(1, PartitionHeight - 1) : 0.0;
			const int32 AnchorCell = Acc.LabelAnchorCell;
			const double LabelU = AnchorCell != INDEX_NONE ? static_cast<double>(AnchorCell % OutSolverWidth) / FMath::Max(1, OutSolverWidth - 1) : CenterU;
			const double LabelV = AnchorCell != INDEX_NONE ? static_cast<double>(AnchorCell / OutSolverWidth) / FMath::Max(1, OutSolverHeight - 1) : CenterV;
			Csv += FString::Printf(TEXT("%d,Location %05d,%.8f,%.8f,%.8f,%.8f,%lld,Unknown,"), Id, Id, CenterU, CenterV, LabelU, LabelV, Acc.CellCount);
			for (int32 NeighborIndex = 0; NeighborIndex < Acc.Neighbors.Num(); ++NeighborIndex)
			{
				if (NeighborIndex) Csv += TEXT(";");
				Csv += FString::FromInt(static_cast<int32>(Acc.Neighbors[NeighborIndex]));
			}
			Csv += TEXT("\n");
		}
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(CsvPath), true);
		if (!FFileHelper::SaveStringToFile(Csv, *CsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutError = FString::Printf(TEXT("Could not save location CSV: %s"), *CsvPath);
			return false;
		}
		if (!SaveIdMap(IdMapPath, FullResolutionIds, PartitionWidth, PartitionHeight, OutError)) return false;
		TArray<uint32> SmoothedLocationIds;
		if (!WorldBorderPipeline::Export(FullResolutionIds, &PartitionLandMask, PartitionWidth, PartitionHeight, PartitionWidth, PartitionHeight,
			BorderSmoothingIterations, BorderRadiusPixels, BorderWaviness, SDFSettings, BorderMaskPath, BorderSDFPath, BorderPathsCsvPath, OutError,
			SDFSettings.bDryRun ? nullptr : &SmoothedLocationIds, &OutSmoothedIdsTopologyValid, &OutSmoothedIdsCanBeCanonical)) return false;
		if (!SDFSettings.bDryRun)
		{
			if (SmoothedLocationIds.Num() != FullResolutionIds.Num())
			{
				OutError = TEXT("SmoothedLocationsID raster was not produced at the full location-map resolution.");
				return false;
			}
			if (!SaveIdMap(SmoothedIdMapPath, SmoothedLocationIds, PartitionWidth, PartitionHeight, OutError)) return false;
			if (OutSmoothedIdsCanBeCanonical)
			{
				if (!RebuildLocationMetadataFromIds(SmoothedLocationIds, PartitionWidth, PartitionHeight, TargetCount, CsvPath, OutError)) return false;
				OutSolverIds = MoveTemp(SmoothedLocationIds);
				OutSolverWidth = PartitionWidth;
				OutSolverHeight = PartitionHeight;
			}
		}
		return true;
	}
}
