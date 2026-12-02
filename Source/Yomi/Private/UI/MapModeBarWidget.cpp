// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/MapModeBarWidget.h"
#include "Components/Button.h"
#include "WorldMap/WorldReliefMapActor.h"

void UMapModeBarWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	if (Button_KingdomMode) Button_KingdomMode->OnClicked.AddDynamic(this, &ThisClass::SelectKingdomMode);
	if (Button_DuchyMode) Button_DuchyMode->OnClicked.AddDynamic(this, &ThisClass::SelectDuchyMode);
	if (Button_CountyMode) Button_CountyMode->OnClicked.AddDynamic(this, &ThisClass::SelectCountyMode);
	if (Button_RiversMode) Button_RiversMode->OnClicked.AddDynamic(this, &ThisClass::SelectRiverMode);
	if (Button_MountainsMode) Button_MountainsMode->OnClicked.AddDynamic(this, &ThisClass::SelectMountainMode);
	if (Button_TransportMode) Button_TransportMode->OnClicked.AddDynamic(this, &ThisClass::SelectTransportMode);
}

void UMapModeBarWidget::SetWorldMapActor(AWorldReliefMapActor* MapActor)
{
	WorldMapActor = MapActor;
}

void UMapModeBarWidget::SelectKingdomMode()
{
	if (WorldMapActor) WorldMapActor->SetMapSelectionMode(EWorldMapSelectionMode::State);
}

void UMapModeBarWidget::SelectDuchyMode()
{
	if (WorldMapActor) WorldMapActor->SetMapSelectionMode(EWorldMapSelectionMode::Duchy);
}

void UMapModeBarWidget::SelectCountyMode()
{
	if (WorldMapActor) WorldMapActor->SetMapSelectionMode(EWorldMapSelectionMode::County);
}

void UMapModeBarWidget::SelectRiverMode()
{
	if (WorldMapActor) WorldMapActor->SetTerrainOverlayMode(EWorldMapTerrainOverlayMode::RiverStrength);
}

void UMapModeBarWidget::SelectMountainMode()
{
	if (WorldMapActor) WorldMapActor->SetTerrainOverlayMode(EWorldMapTerrainOverlayMode::Mountainousness);
}

void UMapModeBarWidget::SelectTransportMode()
{
	if (WorldMapActor) WorldMapActor->SetTerrainOverlayMode(EWorldMapTerrainOverlayMode::TransportAccessibility);
}
