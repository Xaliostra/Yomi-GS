// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldLocationProfile.h"
#include "WorldMap/WorldReliefMapActor.h"
#include "Y_MainHUDWidget.generated.h"

/**
 * 
 */

class UStateDataWidget;
class ULocationMenuWidget;
class UCanvasPanel;
class UVerticalBox;
class UOverlay;
class UMainTopBarWidget;
class UMapModeBarWidget;
class UButton;
class ULocationLabelWidget;
class UCanvasPanelSlot;

UCLASS()
class YOMI_API UY_MainHUDWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	UY_MainHUDWidget(const FObjectInitializer& ObjectInitializer);
	virtual void NativeOnInitialized() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;
	bool ShowLocationMenuWidget(const FWorldMapLocationProfile& Profile);
	bool HideLocationMenuWidget();
	void UpdateLocationProfile(const FWorldMapLocationProfile& Profile);
	void SetWorldMapActor(AWorldReliefMapActor* MapActor);
	bool ShowStateDataMenu(AWorldReliefMapActor* MapActor, int32 LocationID, EWorldMapSelectionMode SelectionMode);
	void HideStateDataMenu();
	UFUNCTION()
	void HandleTestAnnexationClicked();
	UFUNCTION()
	void HandleLocationOwnershipChanged(int32 LocationID, int32 PreviousStateID, int32 NewStateID);
	void RefreshLocationScreenLabels();
	
private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UCanvasPanel> CanvasPanel;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UVerticalBox> LeftWidgetContainer;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<ULocationMenuWidget> LocationMenuWidget;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UStateDataWidget> StateDataMenu;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UOverlay> Overlay_LeftWidgetContainer;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UMainTopBarWidget> MainTopBar;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UMapModeBarWidget> MapModeBar;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_TestAnnexation;

	UPROPERTY(EditDefaultsOnly, Category = "World Map|UI")
	TSubclassOf<ULocationLabelWidget> LocationLabelWidgetClass;

	UPROPERTY(Transient)
	TMap<int32, TObjectPtr<ULocationLabelWidget>> LocationScreenLabelWidgets;

	TMap<int32, FVector> LocationScreenLabelWorldPositions;
	bool bLocationScreenLabelsDirty = true;
	bool bLocationScreenLabelsAreVisible = false;

	UPROPERTY(Transient)
	TObjectPtr<AWorldReliefMapActor> WorldMapActor;

	int32 LocalPlayerStateID = 0;
};
