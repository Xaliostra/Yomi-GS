// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldLocationProfile.h"
#include "LocationLabelWidget.generated.h"

/**
 * 
 */

class UImage;
class UTextBlock;


UCLASS()
class YOMI_API ULocationLabelWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	void SetLocationLabelData(int32 LocationID, EWorldMapLocationRank Rank, EWorldMapLocationStatus Status);

private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UImage> Image_LocationRank;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_LocationName;
};
