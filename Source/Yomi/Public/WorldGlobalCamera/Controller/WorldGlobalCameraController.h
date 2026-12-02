// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "InputActionValue.h"
#include "WorldGlobalCameraController.generated.h"

/**
 * 
 */

class UInputMappingContext;
class UInputAction;
class AWorldGlobalCamera;
class AWorldReliefMapActor;
class UY_MainHUDWidget;

UCLASS()
class YOMI_API AWorldGlobalCameraController : public APlayerController
{
	GENERATED_BODY()
	
public:
	AWorldGlobalCameraController();
	virtual void BeginPlay() override;
	virtual void OnPossess(APawn* InPawn) override;
	
	virtual void SetupInputComponent() override;
	
private:
	
	UPROPERTY(EditDefaultsOnly, Category = "Crash|Input")
	TArray<TObjectPtr<UInputMappingContext>> InputMappingContexts;

	UPROPERTY(EditDefaultsOnly, Category = "Yomi|Input")
	TObjectPtr<UInputAction> MoveAction;
	UPROPERTY(EditDefaultsOnly, Category = "Yomi|Input") 
	TObjectPtr<UInputAction> LookAction;
	UPROPERTY(EditDefaultsOnly, Category = "Yomi|Abilities")
	TObjectPtr<UInputAction> LeftClickAction;
	UPROPERTY(EditDefaultsOnly, Category = "Yomi|Abilities")
	TObjectPtr<UInputAction> RightClickAction;
	UPROPERTY(EditDefaultsOnly, Category = "Yomi|Abilities")
	TObjectPtr<UInputAction> ZoomInAction;
	UPROPERTY(EditDefaultsOnly, Category = "Yomi|Abilities")
	TObjectPtr<UInputAction> ZoomOutAction;
	UPROPERTY(EditDefaultsOnly, Category = "World Map|Camera")
	TObjectPtr<AWorldReliefMapActor> WorldMapActor;
	UPROPERTY(EditDefaultsOnly, Category = "World Map|UI")
	TSubclassOf<UY_MainHUDWidget> MainHUDWidgetClass;
	UPROPERTY()
	TObjectPtr<UY_MainHUDWidget> MainHUDWidget;
	UPROPERTY(EditDefaultsOnly, Category = "World Map|Camera", meta = (ClampMin = "0.5", ClampMax = "0.99"))
	float ZoomInFactor = 0.85f;
	UPROPERTY(EditDefaultsOnly, Category = "World Map|Camera", meta = (ClampMin = "0.5", ClampMax = "0.99"))
	float ZoomOutFactor = 0.85f;
	UPROPERTY(EditDefaultsOnly, Category = "World Map|Selection", meta = (ClampMin = "100.0"))
	float LocationSelectionMaxCameraHeightCm = 250000.0f;
	UPROPERTY(EditDefaultsOnly, Category = "World Map|Selection", meta = (ClampMin = "100.0"))
	float ProvinceSelectionMaxCameraHeightCm = 2000000.0f;
	
	void Y_Move(const FInputActionValue& Value);
	void Y_ZoomIn();
	void Y_ZoomOut();
	void Y_LeftClick();
	AWorldReliefMapActor* ResolveWorldMapActor();
	void UpdateWorldMapZoomMaterialParameter();
	void ZoomAtCursor(float ZoomFactor);
};
