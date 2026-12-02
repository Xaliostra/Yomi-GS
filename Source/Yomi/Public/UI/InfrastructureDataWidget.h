// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldLocationProfile.h"
#include "InfrastructureDataWidget.generated.h"

/**
 * 
 */
UCLASS()
class YOMI_API UInfrastructureDataWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	void SetLocationProfile(const FWorldMapLocationProfile& Profile);

	UFUNCTION(BlueprintImplementableEvent, Category = "Location Data")
	void OnLocationProfileUpdated(const FWorldMapLocationProfile& Profile);
private:
	
};
