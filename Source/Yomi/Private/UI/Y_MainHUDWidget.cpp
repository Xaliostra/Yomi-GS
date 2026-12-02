// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/Y_MainHUDWidget.h"

#include "UI/LocationMenuWidget.h"
#include "UI/MapModeBarWidget.h"
#include "UI/MainTopBarWidget.h"
#include "UI/StateDataWidget.h"
#include "UI/LocationLabelWidget.h"
#include "Simulation/YomiPlayerState.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/Button.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"
#include "UObject/ConstructorHelpers.h"

DEFINE_LOG_CATEGORY_STATIC(LogYomiTestAnnexation, Log, All);

UY_MainHUDWidget::UY_MainHUDWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	static ConstructorHelpers::FClassFinder<ULocationLabelWidget> LabelWidgetClass(
		TEXT("/Game/Blueprints/UI/LocationDataWidgets/WBP_LocaitonLabel"));
	if (LabelWidgetClass.Succeeded()) LocationLabelWidgetClass = LabelWidgetClass.Class;
}

void UY_MainHUDWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	if (LocationMenuWidget) LocationMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
	if (StateDataMenu) StateDataMenu->SetVisibility(ESlateVisibility::Collapsed);
	if (MainTopBar) MainTopBar->SetVisibility(ESlateVisibility::Collapsed);
	if (Button_TestAnnexation)
		Button_TestAnnexation->OnClicked.AddDynamic(this, &UY_MainHUDWidget::HandleTestAnnexationClicked);
	RefreshLocationScreenLabels();
}

void UY_MainHUDWidget::NativeTick(const FGeometry& MyGeometry, const float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);
	if (bLocationScreenLabelsDirty) RefreshLocationScreenLabels();
	APlayerController* PlayerController = GetOwningPlayer();
	const bool bShouldShow = IsValid(WorldMapActor) && IsValid(PlayerController) &&
		FMath::IsNearlyZero(WorldMapActor->GetCameraZoomLevel());
	if (bShouldShow != bLocationScreenLabelsAreVisible)
	{
		for (TPair<int32, TObjectPtr<ULocationLabelWidget>>& Entry : LocationScreenLabelWidgets)
			if (IsValid(Entry.Value)) Entry.Value->SetVisibility(bShouldShow ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
		bLocationScreenLabelsAreVisible = bShouldShow;
	}
	if (!bShouldShow) return;

	const FVector2D ViewSize = MyGeometry.GetLocalSize();
	for (const TPair<int32, TObjectPtr<ULocationLabelWidget>>& Entry : LocationScreenLabelWidgets)
	{
		ULocationLabelWidget* LabelWidget = Entry.Value;
		if (!IsValid(LabelWidget)) continue;
		FVector2D ScreenPosition = FVector2D::ZeroVector;
		const FVector* WorldPosition = LocationScreenLabelWorldPositions.Find(Entry.Key);
		const bool bProjected = WorldPosition && UWidgetLayoutLibrary::ProjectWorldLocationToWidgetPosition(PlayerController, *WorldPosition, ScreenPosition, true);
		const bool bOnScreen = bProjected && ScreenPosition.X >= 0.0 && ScreenPosition.Y >= 0.0 &&
			ScreenPosition.X <= ViewSize.X && ScreenPosition.Y <= ViewSize.Y;
		if (!bOnScreen)
		{
			if (LabelWidget->GetVisibility() != ESlateVisibility::Collapsed) LabelWidget->SetVisibility(ESlateVisibility::Collapsed);
			continue;
		}
		if (LabelWidget->GetVisibility() != ESlateVisibility::SelfHitTestInvisible)
			LabelWidget->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
		if (UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(LabelWidget->Slot)) CanvasSlot->SetPosition(ScreenPosition);
	}
}

bool UY_MainHUDWidget::ShowLocationMenuWidget(const FWorldMapLocationProfile& Profile)
{
	if (!LocationMenuWidget) return false;
	LocationMenuWidget->SetLocationProfile(Profile);
	LocationMenuWidget->SetVisibility(ESlateVisibility::Visible);
	return true;
}

bool UY_MainHUDWidget::HideLocationMenuWidget()
{
	if (!LocationMenuWidget) return false;
	
	LocationMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
	return true;
}

void UY_MainHUDWidget::UpdateLocationProfile(const FWorldMapLocationProfile& Profile)
{
	if (LocationMenuWidget) LocationMenuWidget->SetLocationProfile(Profile);
}

void UY_MainHUDWidget::SetWorldMapActor(AWorldReliefMapActor* MapActor)
{
	if (IsValid(WorldMapActor) && WorldMapActor != MapActor)
		WorldMapActor->OnLocationStateChanged.RemoveDynamic(this, &UY_MainHUDWidget::HandleLocationOwnershipChanged);
	WorldMapActor = MapActor;
	if (IsValid(WorldMapActor)) WorldMapActor->OnLocationStateChanged.AddUniqueDynamic(this, &UY_MainHUDWidget::HandleLocationOwnershipChanged);
	bLocationScreenLabelsDirty = true;
	RefreshLocationScreenLabels();
	if (MapModeBar) MapModeBar->SetWorldMapActor(MapActor);
}

void UY_MainHUDWidget::HandleLocationOwnershipChanged(const int32 LocationID, const int32 PreviousStateID, const int32 NewStateID)
{
	// Ownership changes can move state capitals. Defer the list rebuild to the next HUD tick,
	// so a bulk annexation only rebuilds the marker set once after all per-location events.
	bLocationScreenLabelsDirty = true;
}

void UY_MainHUDWidget::RefreshLocationScreenLabels()
{
	bLocationScreenLabelsDirty = false;
	if (!IsValid(WorldMapActor) || !CanvasPanel || !LocationLabelWidgetClass)
	{
		for (TPair<int32, TObjectPtr<ULocationLabelWidget>>& Entry : LocationScreenLabelWidgets)
			if (IsValid(Entry.Value)) Entry.Value->RemoveFromParent();
		LocationScreenLabelWidgets.Reset();
		LocationScreenLabelWorldPositions.Reset();
		if (IsValid(WorldMapActor) && !LocationLabelWidgetClass)
			UE_LOG(LogTemp, Warning, TEXT("Location screen labels disabled: WBP_LocaitonLabel class was not found or assigned."));
		return;
	}

	TArray<FWorldMapLocationScreenLabelData> LabelData;
	WorldMapActor->GetImportantLocationScreenLabels(LabelData);
	TSet<int32> RequiredLocationIDs;
	RequiredLocationIDs.Reserve(LabelData.Num());
	for (const FWorldMapLocationScreenLabelData& Data : LabelData)
	{
		RequiredLocationIDs.Add(Data.LocationID);
		ULocationLabelWidget* LabelWidget = LocationScreenLabelWidgets.FindRef(Data.LocationID);
		if (!IsValid(LabelWidget))
		{
			LabelWidget = CreateWidget<ULocationLabelWidget>(GetOwningPlayer(), LocationLabelWidgetClass);
			if (!LabelWidget) continue;
			if (UCanvasPanelSlot* CanvasSlot = CanvasPanel->AddChildToCanvas(LabelWidget))
			{
				CanvasSlot->SetAlignment(FVector2D(0.5, 0.5));
				CanvasSlot->SetAutoSize(true);
				CanvasSlot->SetZOrder(1);
			}
			LocationScreenLabelWidgets.Add(Data.LocationID, LabelWidget);
		}
		LabelWidget->SetLocationLabelData(Data.LocationID, Data.Rank, Data.Status);
		LabelWidget->SetVisibility(bLocationScreenLabelsAreVisible ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
		LocationScreenLabelWorldPositions.Add(Data.LocationID, WorldMapActor->GetLocationLabelWorldPosition(Data.LocationID));
	}

	TArray<int32> RemovedIDs;
	for (const TPair<int32, TObjectPtr<ULocationLabelWidget>>& Entry : LocationScreenLabelWidgets)
		if (!RequiredLocationIDs.Contains(Entry.Key)) RemovedIDs.Add(Entry.Key);
	for (const int32 LocationID : RemovedIDs)
	{
		if (TObjectPtr<ULocationLabelWidget>* Widget = LocationScreenLabelWidgets.Find(LocationID))
			if (IsValid(*Widget)) (*Widget)->RemoveFromParent();
		LocationScreenLabelWidgets.Remove(LocationID);
		LocationScreenLabelWorldPositions.Remove(LocationID);
	}
}

void UY_MainHUDWidget::HandleTestAnnexationClicked()
{
	const double ClickStartedAt = FPlatformTime::Seconds();
	if (!IsValid(WorldMapActor))
	{
		UE_LOG(LogYomiTestAnnexation, Warning, TEXT("Test annexation aborted: WorldReliefMapActor is not set."));
		return;
	}

	int32 PlayerStateID = 0;
	if (APlayerController* PlayerController = GetOwningPlayer())
		if (const AYomiPlayerState* PlayerState = Cast<AYomiPlayerState>(PlayerController->PlayerState))
			PlayerStateID = PlayerState->GetControlledStateID();
	if (PlayerStateID <= 0) PlayerStateID = LocalPlayerStateID;
	if (PlayerStateID <= 0)
	{
		UE_LOG(LogYomiTestAnnexation, Warning, TEXT("Test annexation aborted: select a player state on the map first."));
		return;
	}

	UE_LOG(LogYomiTestAnnexation, Display, TEXT("Test annexation started for player State %d."), PlayerStateID);
	const bool bTransferred = WorldMapActor->AnnexAnyAdjacentDuchyOrState(PlayerStateID);
	UE_LOG(LogYomiTestAnnexation, Display, TEXT("Test annexation click finished: success=%s, total %.2f ms."),
		bTransferred ? TEXT("true") : TEXT("false"), (FPlatformTime::Seconds() - ClickStartedAt) * 1000.0);
}

bool UY_MainHUDWidget::ShowStateDataMenu(AWorldReliefMapActor* MapActor, const int32 LocationID, const EWorldMapSelectionMode SelectionMode)
{
	if (!IsValid(MapActor) || LocationID <= 0 || !StateDataMenu) return false;
	const int32 StateID = MapActor->GetLocationStateID(LocationID);
	if (StateID <= 0) return false;

	AYomiPlayerState* PlayerState = GetOwningPlayer() ? Cast<AYomiPlayerState>(GetOwningPlayer()->PlayerState) : nullptr;
	if (PlayerState)
	{
		if (PlayerState->GetControlledStateID() <= 0) PlayerState->SetControlledStateID(StateID);
		LocalPlayerStateID = PlayerState->GetControlledStateID();
		if (LocalPlayerStateID <= 0) LocalPlayerStateID = StateID;
	}
	else if (LocalPlayerStateID <= 0)
	{
		// Allows local preview while BP_GMMain still uses the engine default PlayerState.
		LocalPlayerStateID = StateID;
	}

	const FWorldMapStateEntity* PlayerStateEntity = MapActor->GetStateEntities().FindByPredicate([this](const FWorldMapStateEntity& Entry)
	{
		return Entry.StateID == LocalPlayerStateID;
	});
	if (MainTopBar && PlayerStateEntity)
	{
		MainTopBar->SetStateData(*PlayerStateEntity, MapActor->GetStatePopulation(LocalPlayerStateID));
		MainTopBar->SetVisibility(ESlateVisibility::Visible);
	}
	StateDataMenu->SetPoliticalSelection(MapActor, LocationID, SelectionMode, LocalPlayerStateID);
	StateDataMenu->SetVisibility(ESlateVisibility::Visible);
	return true;
}

void UY_MainHUDWidget::HideStateDataMenu()
{
	if (StateDataMenu) StateDataMenu->SetVisibility(ESlateVisibility::Collapsed);
}
