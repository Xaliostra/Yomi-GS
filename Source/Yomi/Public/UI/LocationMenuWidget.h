// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldLocationProfile.h"
#include "LocationMenuWidget.generated.h"

class UInfrastructureDataWidget;
class UResourcesDataWidget;
class UPopulationDataWidget;
class UButton;
class UTextBlock;
class UWidgetSwitcher;
/**
 * 
 */
UCLASS()
class YOMI_API ULocationMenuWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	ULocationMenuWidget(const FObjectInitializer& ObjectInitializer);
	virtual void NativeOnInitialized() override;
	void SetLocationProfile(const FWorldMapLocationProfile& Profile);
	bool SwitchDataWidget(UUserWidget* Widget);
	
private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_TerrainType;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_Climate;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_Mountainess;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_RiverStrength;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_TransportAccessibility;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_LocationPopulation;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> Text_PopulationAmount;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> TextBlock_LocationName;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> TextBlock_ProvinceName;
	
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> TextBlock_LocationRank;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_Infrastructure;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_Resources;

	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_Population;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_LocationRank;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_LocationStatus;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UWidgetSwitcher> WidgetSwitcher_Data;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UInfrastructureDataWidget> WBP_InfrastructureData;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UResourcesDataWidget> WBP_ResourcesData;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UPopulationDataWidget> WBP_PopulationData;

	UPROPERTY(EditDefaultsOnly, Category = "Location Data")
	TSubclassOf<UPopulationDataWidget> PopulationDataWidgetClass;

	UFUNCTION()
	void ShowResources();

	UFUNCTION()
	void ShowInfrastructure();

	UFUNCTION()
	void ShowPopulation();
};
