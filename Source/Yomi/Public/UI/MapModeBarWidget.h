// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "MapModeBarWidget.generated.h"


class UButton;
class AWorldReliefMapActor;

UCLASS()
class YOMI_API UMapModeBarWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	virtual void NativeOnInitialized() override;
	void SetWorldMapActor(AWorldReliefMapActor* MapActor);
	
private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_KingdomMode;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_DuchyMode;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_CountyMode;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_RiversMode;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_MountainsMode;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_TransportMode;

	UPROPERTY()
	TObjectPtr<AWorldReliefMapActor> WorldMapActor;

	UFUNCTION()
	void SelectKingdomMode();
	UFUNCTION()
	void SelectDuchyMode();
	UFUNCTION()
	void SelectCountyMode();
	UFUNCTION()
	void SelectRiverMode();
	UFUNCTION()
	void SelectMountainMode();
	UFUNCTION()
	void SelectTransportMode();
	
};
