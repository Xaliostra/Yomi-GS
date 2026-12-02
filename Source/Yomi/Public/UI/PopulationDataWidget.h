// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldLocationProfile.h"
#include "PopulationDataWidget.generated.h"

/**
 * 
 */

class UEstateDataRow;
class UVerticalBox;
class UButton;
class USizeBox;
class UEstatePieChartWidget;

UCLASS()
class YOMI_API UPopulationDataWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	UPopulationDataWidget(const FObjectInitializer& ObjectInitializer);
	virtual void NativeOnInitialized() override;
	void SetLocationProfile(const FWorldMapLocationProfile& Profile);

	UFUNCTION(BlueprintImplementableEvent, Category = "Location Data")
	void OnLocationProfileUpdated(const FWorldMapLocationProfile& Profile);
	
private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<USizeBox> SizeBox_WealthChart;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<USizeBox> SizeBox_InfluenceChart;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<USizeBox> SizeBox_PopulationChart;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_Estates;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UVerticalBox> VerticalBox_EstateDataContainer;
	
	UPROPERTY(EditDefaultsOnly, Category = "Estate Data")
	TSubclassOf<UEstateDataRow> EstateDataRowClass;

	UPROPERTY(EditDefaultsOnly, Category = "Estate Data")
	TArray<FWorldMapEstateIcon> EstateIcons;

	UPROPERTY(Transient)
	TObjectPtr<UEstatePieChartWidget> WealthChart;

	UPROPERTY(Transient)
	TObjectPtr<UEstatePieChartWidget> InfluenceChart;

	UPROPERTY(Transient)
	TObjectPtr<UEstatePieChartWidget> PopulationChart;

	UFUNCTION()
	void ToggleEstateRows();
	
};
