// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Y_MainHUDWidget.h"
#include "GameFramework/HUD.h"
#include "Y_HUD.generated.h"

/**
 * 
 */
UCLASS()
class YOMI_API AY_HUD : public AHUD
{
	GENERATED_BODY()
	
public:
	AY_HUD();
	virtual void BeginPlay() override;
	void ShowLocationMenuForLocation(class AWorldReliefMapActor* MapActor, int32 LocationID);
	void ShowStateDataMenu(class AWorldReliefMapActor* MapActor, int32 LocationID, EWorldMapSelectionMode SelectionMode);
	void HideLocationMenu();
	void HideStateDataMenu();
	
	
private:
	
	UPROPERTY(EditAnywhere)
	TSubclassOf<UY_MainHUDWidget> MainHUDWidgetClass;
	
	UPROPERTY()
	TObjectPtr<UY_MainHUDWidget> MainHUDWidget;
};
