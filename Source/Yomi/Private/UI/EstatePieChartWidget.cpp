// Copyright Epic Games, Inc. All Rights Reserved.

#include "UI/EstatePieChartWidget.h"

#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"
#include "Framework/Application/SlateApplication.h"

void UEstatePieChartWidget::SetSegments(const TArray<float>& Values, const TArray<FLinearColor>& Colors)
{
	SegmentValues = Values;
	SegmentColors = Colors;
	Invalidate(EInvalidateWidgetReason::Paint);
}

int32 UEstatePieChartWidget::NativePaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements, const int32 LayerId, const FWidgetStyle& InWidgetStyle, const bool bParentEnabled) const
{
	const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
	const float OuterRadius = static_cast<float>(FMath::Min(LocalSize.X, LocalSize.Y) * 0.47);
	if (OuterRadius <= 2.0f || !FSlateApplication::IsInitialized()) return LayerId;

	double Total = 0.0;
	for (const float Value : SegmentValues) Total += FMath::Max(0.0f, Value);
	const bool bHasData = Total > 0.0;
	const int32 SegmentCount = bHasData ? SegmentValues.Num() : 1;
	if (SegmentCount <= 0) return LayerId;

	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));
	FSlateRenderer* Renderer = FSlateApplication::Get().GetRenderer();
	if (!WhiteBrush || !Renderer) return LayerId;
	const FSlateResourceHandle ResourceHandle = Renderer->GetResourceHandle(*WhiteBrush);
	TArray<FSlateVertex> Vertices;
	TArray<SlateIndex> Indices;
	const FVector2D Center(LocalSize.X * 0.5, LocalSize.Y * 0.5);
	const float InnerRadius = OuterRadius * 0.56f;
	constexpr float EdgeFeather = 1.0f;
	const double FullCircle = 2.0 * PI;
	double StartAngle = -PI * 0.5;

	auto AddVertex = [&](const FVector2D& Position, const FColor Color, const float Coverage)
	{
		FColor VertexColor = Color;
		VertexColor.A = static_cast<uint8>(FMath::RoundToInt(static_cast<float>(Color.A) * FMath::Clamp(Coverage, 0.0f, 1.0f)));
		Vertices.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(AllottedGeometry.GetAccumulatedRenderTransform(),
			FVector2f(static_cast<float>(Position.X), static_cast<float>(Position.Y)), FVector2f(0.5f, 0.5f), VertexColor));
	};

	for (int32 SegmentIndex = 0; SegmentIndex < SegmentCount; ++SegmentIndex)
	{
		const double Value = bHasData ? FMath::Max(0.0f, SegmentValues[SegmentIndex]) : 1.0;
		if (Value <= 0.0) continue;
		const double Fraction = bHasData ? Value / Total : 1.0;
		const double EndAngle = StartAngle + FullCircle * Fraction;
		const float AngularFeather = static_cast<float>(FMath::Min(1.0 / FMath::Max(OuterRadius, 1.0f), (EndAngle - StartAngle) * 0.25));
		const double MeshStartAngle = StartAngle - AngularFeather;
		const double MeshEndAngle = EndAngle + AngularFeather;
		const int32 AngleSteps = FMath::Clamp(FMath::CeilToInt(static_cast<float>((MeshEndAngle - MeshStartAngle) * OuterRadius * 1.25)), 2, 2048);
		const FColor Color = bHasData && SegmentColors.IsValidIndex(SegmentIndex)
			? SegmentColors[SegmentIndex].ToFColor(true)
			: FColor(112, 116, 124, 220);
		const float RadialRadii[] = { InnerRadius - EdgeFeather, InnerRadius, OuterRadius, OuterRadius + EdgeFeather };
		const int32 FirstVertex = Vertices.Num();

		for (int32 Ring = 0; Ring < UE_ARRAY_COUNT(RadialRadii); ++Ring)
		{
			const float RingRadius = RadialRadii[Ring];
			const float RadialCoverage = Ring == 0 || Ring == 3 ? 0.0f : 1.0f;
			for (int32 Step = 0; Step <= AngleSteps; ++Step)
			{
				const double Angle = FMath::Lerp(MeshStartAngle, MeshEndAngle, static_cast<double>(Step) / AngleSteps);
				float AngularCoverage = 1.0f;
				if (Angle < StartAngle)
				{
					const float T = static_cast<float>(FMath::Clamp((Angle - MeshStartAngle) / FMath::Max(AngularFeather, 1.e-8f), 0.0, 1.0));
					AngularCoverage = T * T * (3.0f - 2.0f * T);
				}
				else if (Angle > EndAngle)
				{
					const float T = static_cast<float>(FMath::Clamp((MeshEndAngle - Angle) / FMath::Max(AngularFeather, 1.e-8f), 0.0, 1.0));
					AngularCoverage = T * T * (3.0f - 2.0f * T);
				}
				const float Coverage = RadialCoverage * AngularCoverage;
				const FVector2D Position = Center + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * RingRadius;
				AddVertex(Position, Color, Coverage);
			}
		}

		const int32 VerticesPerRing = AngleSteps + 1;
		for (int32 Ring = 0; Ring < UE_ARRAY_COUNT(RadialRadii) - 1; ++Ring)
		{
			for (int32 Step = 0; Step < AngleSteps; ++Step)
			{
				const SlateIndex InnerCurrent = static_cast<SlateIndex>(FirstVertex + Ring * VerticesPerRing + Step);
				const SlateIndex OuterCurrent = InnerCurrent + VerticesPerRing;
				const SlateIndex InnerNext = InnerCurrent + 1;
				const SlateIndex OuterNext = OuterCurrent + 1;
				Indices.Add(InnerCurrent);
				Indices.Add(OuterCurrent);
				Indices.Add(OuterNext);
				Indices.Add(InnerCurrent);
				Indices.Add(OuterNext);
				Indices.Add(InnerNext);
			}
		}
		StartAngle = EndAngle;
	}

	if (!Indices.IsEmpty())
	{
		FSlateDrawElement::MakeCustomVerts(OutDrawElements, LayerId, ResourceHandle, Vertices, Indices, nullptr, 0, 0);
	}
	return LayerId + 1;
}
