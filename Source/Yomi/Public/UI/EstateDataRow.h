// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldLocationProfile.h"
#include "EstateDataRow.generated.h"

/**
 * 
 */

class UTextBlock;
class UImage;
class UTexture2D;

UCLASS()
class YOMI_API UEstateDataRow : public UUserWidget
{
	GENERATED_BODY()
	
public:
	void SetEstateData(const FWorldMapEstateDemographic& Data, UTexture2D* Icon);

private:
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> TextBlock_EstateName;

	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UImage> Image_EstateIcon;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_EstateAmount;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_WealthValue;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_InfluenceValue;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_WealthPercentage;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_InfluencePercentage;
};
