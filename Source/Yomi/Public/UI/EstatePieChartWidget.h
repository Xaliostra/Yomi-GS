// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "EstatePieChartWidget.generated.h"

/** Lightweight Slate-rendered donut chart used for estate population, influence, and wealth shares. */
UCLASS()
class YOMI_API UEstatePieChartWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	void SetSegments(const TArray<float>& Values, const TArray<FLinearColor>& Colors);
	virtual int32 NativePaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;

private:
	TArray<float> SegmentValues;
	TArray<FLinearColor> SegmentColors;
};
