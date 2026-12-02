// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "MainTopBarWidget.generated.h"

/**
 * 
 */
class UTextBlock;
class UImage;
struct FWorldMapStateEntity;

UCLASS()
class YOMI_API UMainTopBarWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	void SetStateData(const FWorldMapStateEntity& State, int64 Population);
	
private:
	
	//Positive Green = 1FC13BFF Hex sRGB
	//Negative Red = CE0B19FF Hex sRGB
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_StateName;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_DynastyName;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_HeadName;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_GoldStockpile;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_GoldIncome;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_Population;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_PopulationIncome;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UImage> Image_StateFlag;
};
