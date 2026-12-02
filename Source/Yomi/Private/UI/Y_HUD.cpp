// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/Y_HUD.h"
#include "UI/Y_MainHUDWidget.h"
#include "WorldMap/WorldReliefMapActor.h"

#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "UObject/ConstructorHelpers.h"

AY_HUD::AY_HUD()
{
	static ConstructorHelpers::FClassFinder<UY_MainHUDWidget> DefaultMainHudClass(TEXT("/Game/Blueprints/UI/WBP_MainHUD"));
	if (DefaultMainHudClass.Succeeded()) MainHUDWidgetClass = DefaultMainHudClass.Class;
}

void AY_HUD::BeginPlay()
{
	Super::BeginPlay();
	
	if (MainHUDWidgetClass)
	{
		MainHUDWidget = CreateWidget<UY_MainHUDWidget>(GetOwningPlayerController(), MainHUDWidgetClass);
		if (MainHUDWidget) MainHUDWidget->AddToViewport();
	}
	if (MainHUDWidget && GetWorld())
		for (TActorIterator<AWorldReliefMapActor> It(GetWorld()); It; ++It)
		{
			MainHUDWidget->SetWorldMapActor(*It);
			break;
		}
}

void AY_HUD::ShowLocationMenuForLocation(AWorldReliefMapActor* MapActor, const int32 LocationID)
{
	if (!MainHUDWidget || !IsValid(MapActor) || LocationID <= 0)
	{
		HideLocationMenu();
		return;
	}
	FWorldMapLocationProfile Profile;
	if (!MapActor->GetLocationProfileData(LocationID, Profile))
	{
		UE_LOG(LogTemp, Warning, TEXT("No profile found for clicked location %d. Generate Location Profiles before play."), LocationID);
		HideLocationMenu();
		return;
	}
	MainHUDWidget->ShowLocationMenuWidget(Profile);
}

void AY_HUD::ShowStateDataMenu(AWorldReliefMapActor* MapActor, const int32 LocationID, const EWorldMapSelectionMode SelectionMode)
{
	if (MainHUDWidget)
	{
		MainHUDWidget->SetWorldMapActor(MapActor);
		MainHUDWidget->ShowStateDataMenu(MapActor, LocationID, SelectionMode);
	}
}

void AY_HUD::HideLocationMenu()
{
	if (MainHUDWidget) MainHUDWidget->HideLocationMenuWidget();
}

void AY_HUD::HideStateDataMenu()
{
	if (MainHUDWidget) MainHUDWidget->HideStateDataMenu();
}
