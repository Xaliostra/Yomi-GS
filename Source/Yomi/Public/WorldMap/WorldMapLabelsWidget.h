#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMapLabelsWidget.generated.h"

class AWorldReliefMapActor;

/** Single screen-space painter for strategic map labels. Keeps the map free of per-label actors/components. */
UCLASS()
class YOMI_API UWorldMapLabelsWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	void SetWorldMapActor(AWorldReliefMapActor* InMapActor) { WorldMapActor = InMapActor; }

protected:
	virtual int32 NativePaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle,
		bool bParentEnabled) const override;

private:
	UPROPERTY(Transient)
	TObjectPtr<AWorldReliefMapActor> WorldMapActor;
};
