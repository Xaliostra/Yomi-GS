// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldLocationProfile.h"
#include "ResourcesDataWidget.generated.h"

/**
 * 
 */
class UButton;
class UOverlay;
class UScrollBox;
class UResourceListStringWidget;
class UTextBlock;
class UVerticalBox;

UCLASS()
class YOMI_API UResourcesDataWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	UResourcesDataWidget(const FObjectInitializer& ObjectInitializer);
	void SetLocationProfile(const FWorldMapLocationProfile& Profile);
	virtual void NativeOnInitialized() override;
private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_AgriculturesList;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_ResourcesList;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UVerticalBox> Overlay_AgriculturesContainer;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UVerticalBox> Overlay_ResourcesContainer;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UScrollBox> ScrollBox_AgriculturesContainer;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UScrollBox> ScrollBox_ResourcesContainer;

	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_CurrentArable;

	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_MaxArable;

	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_CurrentSites;

	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_MaxSites;

	UPROPERTY(EditDefaultsOnly, Category = "Location Data")
	TSubclassOf<UResourceListStringWidget> ResourceListStringWidgetClass;

	UPROPERTY(Transient)
	TObjectPtr<UResourceListStringWidget> OverlayAgricultureEntry;

	UPROPERTY(Transient)
	TObjectPtr<UResourceListStringWidget> OverlayResourceEntry;

	UFUNCTION()
	void ToggleAgricultureList();

	UFUNCTION()
	void ToggleResourcesList();

	UResourceListStringWidget* CreateEntry(const FText& Name, float Potential, float Current, float Maximum);
	void ResetListState();
	
};
