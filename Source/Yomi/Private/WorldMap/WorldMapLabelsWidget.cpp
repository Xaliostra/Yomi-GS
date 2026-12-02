#include "WorldMap/WorldMapLabelsWidget.h"

#include "Engine/Font.h"
#include "Framework/Application/SlateApplication.h"
#include "Fonts/FontMeasure.h"
#include "Algo/Reverse.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderTransform.h"
#include "Styling/CoreStyle.h"
#include "WorldMap/WorldReliefMapActor.h"

namespace
{
	struct FLabelCandidate
	{
		FString Text;
		TArray<FVector2D> CurveScreen;
		TArray<float> CumulativeLength;
		float CurveLength = 0.0f;
		FVector2D Center = FVector2D::ZeroVector;
		float FontSize = 18.0f;
		float Width = 0.0f;
		float Height = 0.0f;
		float CenterDistance = 0.0f;
		int64 Area = 0;
	TArray<float> GlyphAdvances;
	};

	static bool SampleCurve(const FLabelCandidate& Candidate, const float Distance, FVector2D& OutPosition, FVector2D& OutTangent)
	{
		if (Candidate.CurveScreen.Num() < 2 || Candidate.CumulativeLength.Num() != Candidate.CurveScreen.Num()) return false;
		const float Target = FMath::Clamp(Distance, 0.0f, Candidate.CurveLength);
		int32 Segment = 0;
		while (Segment + 1 < Candidate.CumulativeLength.Num() && Candidate.CumulativeLength[Segment + 1] < Target) ++Segment;
		if (Segment + 1 >= Candidate.CurveScreen.Num()) Segment = Candidate.CurveScreen.Num() - 2;
		const FVector2D Delta = Candidate.CurveScreen[Segment + 1] - Candidate.CurveScreen[Segment];
		const float SegmentLength = FMath::Max(KINDA_SMALL_NUMBER, Delta.Size());
		const float Alpha = FMath::Clamp((Target - Candidate.CumulativeLength[Segment]) / SegmentLength, 0.0f, 1.0f);
		OutPosition = FMath::Lerp(Candidate.CurveScreen[Segment], Candidate.CurveScreen[Segment + 1], Alpha);
		OutTangent = Delta / SegmentLength;
		return true;
	}

	static bool IsHeavyOverlap(const FLabelCandidate& A, const FLabelCandidate& B)
	{
		const float OverlapX = FMath::Max(0.0f, FMath::Min(A.Center.X + A.Width * 0.5f, B.Center.X + B.Width * 0.5f) - FMath::Max(A.Center.X - A.Width * 0.5f, B.Center.X - B.Width * 0.5f));
		const float OverlapY = FMath::Max(0.0f, FMath::Min(A.Center.Y + A.Height * 0.5f, B.Center.Y + B.Height * 0.5f) - FMath::Max(A.Center.Y - A.Height * 0.5f, B.Center.Y - B.Height * 0.5f));
		const float SmallerArea = FMath::Min(A.Width * A.Height, B.Width * B.Height);
		return SmallerArea > 1.0f && (OverlapX * OverlapY) / SmallerArea > 0.24f;
	}
}

int32 UWorldMapLabelsWidget::NativePaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements, const int32 LayerId, const FWidgetStyle& InWidgetStyle, const bool bParentEnabled) const
{
	const int32 BaseLayer = Super::NativePaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);
	if (!IsValid(WorldMapActor)) return BaseLayer;
	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
	const FSlateFontInfo MeasureFont = WorldMapActor->GetStateLabelFont()
		? FSlateFontInfo(static_cast<const UObject*>(WorldMapActor->GetStateLabelFont()), 100.0f)
		: FCoreStyle::GetDefaultFontStyle("Bold", 100);

	TArray<FLabelCandidate> Candidates;
	const FVector2D CanvasSize = AllottedGeometry.GetLocalSize();
	const TArray<FWorldMapStateLabelPath>& Labels = WorldMapActor->GetStateLabelPaths();
	const TArray<FWorldMapStateEntity>& States = WorldMapActor->GetStateEntities();
	Candidates.Reserve(States.Num());
	for (const FWorldMapStateLabelPath& Label : Labels)
	{
		if (Label.StateID <= 0 || Label.LandArea <= 0) continue;
		const FWorldMapStateEntity* State = States.FindByPredicate([&Label](const FWorldMapStateEntity& Entry) { return Entry.StateID == Label.StateID; });
		if (!State || State->Name.IsEmpty()) continue;

		FLabelCandidate& Candidate = Candidates.AddDefaulted_GetRef();
		Candidate.Text = State->Name;
		Candidate.Area = Label.LandArea;
		if (Label.CurveUV.Num() < 2) { Candidates.Pop(); continue; }
		Candidate.CurveScreen.Reserve(Label.CurveUV.Num());
		for (const FVector2D& PointUV : Label.CurveUV)
		{
			// The WidgetComponent quad's U axis runs from its pivot toward -local-Y.
			// Its world transform reverses map X, so mirror canvas U to keep text readable.
			FVector2D ScreenPoint((1.0f - PointUV.X) * CanvasSize.X, PointUV.Y * CanvasSize.Y);
			// Half-pixel snapping removes subpixel crawl while the camera pans.
			ScreenPoint.X = FMath::RoundToFloat(ScreenPoint.X * 2.0f) * 0.5f;
			ScreenPoint.Y = FMath::RoundToFloat(ScreenPoint.Y * 2.0f) * 0.5f;
			Candidate.CurveScreen.Add(ScreenPoint);
		}
		if (Candidate.CurveScreen.Num() < 2) { Candidates.Pop(); continue; }
		if (Candidate.CurveScreen.Last().X < Candidate.CurveScreen[0].X) Algo::Reverse(Candidate.CurveScreen);
		// The location-center graph path is intentionally only a guide. Fit one
		// stable quadratic arc to its ends and midpoint so local cell-boundary
		// kinks cannot make adjacent letters rotate independently.
		TArray<FVector2D> Guide = MoveTemp(Candidate.CurveScreen);
		TArray<float> GuideLengths;
		GuideLengths.Init(0.0f, Guide.Num());
		for (int32 PointIndex = 1; PointIndex < Guide.Num(); ++PointIndex)
			GuideLengths[PointIndex] = GuideLengths[PointIndex - 1] + (Guide[PointIndex] - Guide[PointIndex - 1]).Size();
		const float GuideLength = GuideLengths.Last();
		if (GuideLength < 8.0f) { Candidates.Pop(); continue; }
		const FVector2D ArcStart = Guide[0];
		const FVector2D ArcEnd = Guide.Last();
		const FVector2D Chord = ArcEnd - ArcStart;
		const FVector2D ChordDirection = Chord.GetSafeNormal();
		const FVector2D ChordNormal(-ChordDirection.Y, ChordDirection.X);
		double SagittaNumerator = 0.0;
		double SagittaDenominator = 0.0;
		for (int32 PointIndex = 1; PointIndex + 1 < Guide.Num(); ++PointIndex)
		{
			const float T = FMath::Clamp(FVector2D::DotProduct(Guide[PointIndex] - ArcStart, ChordDirection) / FMath::Max(1.0f, Chord.Size()), 0.0f, 1.0f);
			const float Basis = 4.0f * T * (1.0f - T);
			const float Residual = FVector2D::DotProduct(Guide[PointIndex] - FMath::Lerp(ArcStart, ArcEnd, T), ChordNormal);
			SagittaNumerator += Basis * Residual;
			SagittaDenominator += Basis * Basis;
		}
		// Fit the broad bend with a least-squares sagitta, then limit it so the
		// fitted arc cannot aggressively cut across concave state boundaries.
		const float Sagitta = SagittaDenominator > 1.0 ? FMath::Clamp(static_cast<float>(SagittaNumerator / SagittaDenominator), -Chord.Size() * 0.12f, Chord.Size() * 0.12f) : 0.0f;
		const FVector2D ArcControl = (ArcStart + ArcEnd) * 0.5f + ChordNormal * (Sagitta * 2.0f);
		Candidate.CurveScreen.Reset();
		constexpr int32 ArcSamples = 64;
		Candidate.CurveScreen.Reserve(ArcSamples + 1);
		for (int32 Sample = 0; Sample <= ArcSamples; ++Sample)
		{
			const float T = static_cast<float>(Sample) / ArcSamples;
			const float OneMinusT = 1.0f - T;
			Candidate.CurveScreen.Add(ArcStart * (OneMinusT * OneMinusT) + ArcControl * (2.0f * OneMinusT * T) + ArcEnd * (T * T));
		}
		Candidate.CumulativeLength.Init(0.0f, Candidate.CurveScreen.Num());
		for (int32 PointIndex = 1; PointIndex < Candidate.CurveScreen.Num(); ++PointIndex)
		{
			Candidate.CurveLength += (Candidate.CurveScreen[PointIndex] - Candidate.CurveScreen[PointIndex - 1]).Size();
			Candidate.CumulativeLength[PointIndex] = Candidate.CurveLength;
		}
		if (Candidate.CurveLength < 8.0f) { Candidates.Pop(); continue; }
		const FVector2D OpenCenterCanvas((1.0f - Label.OpenCenterUV.X) * CanvasSize.X, Label.OpenCenterUV.Y * CanvasSize.Y);
		float BestCenterErrorSq = TNumericLimits<float>::Max();
		for (int32 PointIndex = 0; PointIndex < Candidate.CurveScreen.Num(); ++PointIndex)
		{
			const float ErrorSq = FVector2D::DistSquared(Candidate.CurveScreen[PointIndex], OpenCenterCanvas);
			if (ErrorSq < BestCenterErrorSq)
			{
				BestCenterErrorSq = ErrorSq;
				Candidate.CenterDistance = Candidate.CumulativeLength[PointIndex];
			}
		}
		FVector2D MidTangent;
		if (!SampleCurve(Candidate, Candidate.CurveLength * 0.5f, Candidate.Center, MidTangent)) { Candidates.Pop(); continue; }

		float TextAdvanceAt100 = 0.0f;
		Candidate.GlyphAdvances.Reset();
		Candidate.GlyphAdvances.Reserve(Candidate.Text.Len());
		for (const TCHAR Character : Candidate.Text)
		{
			const FString GlyphText(1, &Character);
			const float GlyphWidthAt100 = FMath::Max(1.0f, FontMeasure->Measure(GlyphText, MeasureFont).X);
			Candidate.GlyphAdvances.Add(GlyphWidthAt100);
			TextAdvanceAt100 += GlyphWidthAt100;
		}
		if (TextAdvanceAt100 <= 0.0f) { Candidates.Pop(); continue; }
		const float MapPixelSizeCm = WorldMapActor->GetWorldWidthCm() / 8192.0f;
		const float InteriorRadiusPx = Label.OpenRadiusCm / FMath::Max(1.0f, MapPixelSizeCm);
		const float TextHeightAt100 = FontMeasure->Measure(Candidate.Text, MeasureFont).Y;
		const float FreeSpaceFontCap = Label.OpenRadiusCm > 0.0f
			? InteriorRadiusPx * 1.45f * 100.0f / FMath::Max(1.0f, TextHeightAt100)
			: 20.0f;
		Candidate.FontSize = FMath::Min(20.0f, FMath::Min(FreeSpaceFontCap, Candidate.CurveLength * 0.72f * 100.0f / TextAdvanceAt100));
		if (Candidate.FontSize < 3.5f) { Candidates.Pop(); continue; }
		Candidate.Width = TextAdvanceAt100 * Candidate.FontSize / 100.0f;
		Candidate.Height = FontMeasure->Measure(Candidate.Text, MeasureFont).Y * Candidate.FontSize / 100.0f * 1.2f;
		if (Candidate.Width > Candidate.CurveLength * 0.80f) { Candidates.Pop(); continue; }
	}

	Candidates.Sort([](const FLabelCandidate& A, const FLabelCandidate& B) { return A.Area > B.Area; });
	TArray<FLabelCandidate> Accepted;
	Accepted.Reserve(Candidates.Num());
	for (const FLabelCandidate& Candidate : Candidates)
	{
		FLabelCandidate Fitted = Candidate;
		for (;;)
		{
			bool bCrowded = false;
			for (const FLabelCandidate& Existing : Accepted)
				if (IsHeavyOverlap(Fitted, Existing)) { bCrowded = true; break; }
			if (!bCrowded) { Accepted.Add(MoveTemp(Fitted)); break; }
			if (Fitted.FontSize <= 3.5f) break;
			const float PreviousSize = Fitted.FontSize;
			Fitted.FontSize = FMath::Max(3.5f, PreviousSize * 0.82f);
			Fitted.Width *= Fitted.FontSize / PreviousSize;
			Fitted.Height *= Fitted.FontSize / PreviousSize;
		}
	}

	// Candidates are area-sorted largest first for layout. Paint in reverse so
	// small labels sit underneath larger, more important state names.
	for (int32 CandidateIndex = Accepted.Num() - 1; CandidateIndex >= 0; --CandidateIndex)
	{
		const FLabelCandidate& Candidate = Accepted[CandidateIndex];
		const int32 FontPixels = FMath::RoundToInt(Candidate.FontSize);
		FSlateFontInfo Font = WorldMapActor->GetStateLabelFont()
			? FSlateFontInfo(static_cast<const UObject*>(WorldMapActor->GetStateLabelFont()), FontPixels)
			: FCoreStyle::GetDefaultFontStyle("Bold", FontPixels);
		Font.OutlineSettings = FFontOutlineSettings(
			WorldMapActor->StateLabelOutlineThickness > 0.0f ? 1 : 0,
			WorldMapActor->StateLabelOutlineColor);
		float PenDistance = FMath::Clamp(Candidate.CenterDistance - Candidate.Width * 0.5f, 0.0f, FMath::Max(0.0f, Candidate.CurveLength - Candidate.Width));
		for (int32 CharacterIndex = 0; CharacterIndex < Candidate.Text.Len(); ++CharacterIndex)
		{
			const TCHAR Character = Candidate.Text[CharacterIndex];
			const float Advance = Candidate.GlyphAdvances[CharacterIndex] * Candidate.FontSize / 100.0f;
			FVector2D GlyphCenter, Tangent;
			if (!SampleCurve(Candidate, PenDistance + Advance * 0.5f, GlyphCenter, Tangent)) break;
			float Angle = FMath::Atan2(Tangent.Y, Tangent.X);
			if (Angle > HALF_PI) Angle -= PI;
			else if (Angle < -HALF_PI) Angle += PI;
			const float GlyphWidth = FMath::Max(2.0f, Advance * 0.96f);
			const FVector2D GlyphSize(GlyphWidth, Candidate.Height);
			const FVector2D Position(GlyphCenter.X - GlyphWidth * 0.5f, GlyphCenter.Y - Candidate.Height * 0.5f);
			const FSlateRenderTransform Rotation{ FQuat2D(Angle) };
		const FPaintGeometry FaceGeometry = AllottedGeometry.ToPaintGeometry(GlyphSize, FSlateLayoutTransform(Position), Rotation, FVector2D(0.5f, 0.5f));
		FSlateDrawElement::MakeText(OutDrawElements, BaseLayer + 2, FaceGeometry, FString(1, &Character), Font,
			ESlateDrawEffect::None, WorldMapActor->StateLabelTextColor);
			PenDistance += Advance;
		}
	}
	return BaseLayer + 2;
}
