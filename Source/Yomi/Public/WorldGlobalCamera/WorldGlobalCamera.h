// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Character.h"
#include "WorldGlobalCamera.generated.h"

class AWorldReliefMapActor;

UCLASS()
class YOMI_API AWorldGlobalCamera : public ACharacter
{
	GENERATED_BODY()

public:
	// Sets default values for this character's properties
	AWorldGlobalCamera();

protected:
	// Called when the game starts or when spawned
	virtual void BeginPlay() override;

public:	
	// Called every frame
	virtual void Tick(float DeltaTime) override;

	// Called to bind functionality to input
	virtual void SetupPlayerInputComponent(class UInputComponent* PlayerInputComponent) override;

	/** Zooms along world Z while keeping the map point under the cursor anchored on screen. */
	void ZoomAtCursor(float ZoomFactor, FVector RayOrigin, FVector RayDirection, FVector PlaneOrigin, FVector PlaneNormal);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Camera", meta = (ClampMin = "100.0"))
	float MinimumCameraHeightCm = 1000.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Camera", meta = (ClampMin = "1000.0"))
	float MaximumCameraHeightCm = 100000000.0f;

protected:
	float LockedCameraZ = 0.0f;

};
