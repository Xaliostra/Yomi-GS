// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "ResourceListStringWidget.generated.h"

/**
 * 
 */

class UImage;
class UTextBlock;
class UTexture2D;

UCLASS()
class YOMI_API UResourceListStringWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	void SetEntryData(const FText& DisplayName, float EfficiencyPercent, float CurrentAmount, float MaximumAmount, UTexture2D* Icon = nullptr);
	
private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UImage> Image_ResourceIcon;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_ProductionEfficiency;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_SellingValue;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_ProductionValue;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_ProductionAmount;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> Text_ResourceName;
};
