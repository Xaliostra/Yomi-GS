// Fill out your copyright notice in the Description page of Project Settings.

#include "WorldGlobalCamera/WorldGlobalCamera.h"
#include "GameFramework/CharacterMovementComponent.h"

AWorldGlobalCamera::AWorldGlobalCamera()
{
	PrimaryActorTick.bCanEverTick = true;
	if (UCharacterMovementComponent* Movement = GetCharacterMovement())
	{
		Movement->GravityScale = 0.0f;
	}
}

void AWorldGlobalCamera::BeginPlay()
{
	Super::BeginPlay();
	LockedCameraZ = GetActorLocation().Z;
	if (UCharacterMovementComponent* Movement = GetCharacterMovement())
	{
		Movement->GravityScale = 0.0f;
		Movement->SetPlaneConstraintNormal(FVector::UpVector);
		Movement->SetPlaneConstraintOrigin(FVector(0.0f, 0.0f, LockedCameraZ));
		Movement->bConstrainToPlane = true;
		Movement->bSnapToPlaneAtStart = true;
		Movement->SetMovementMode(MOVE_Flying);
		FVector Velocity = Movement->Velocity;
		Velocity.Z = 0.0f;
		Movement->Velocity = Velocity;
	}
}

void AWorldGlobalCamera::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	FVector Location = GetActorLocation();
	if (!FMath::IsNearlyEqual(Location.Z, LockedCameraZ, 1.0f))
	{
		Location.Z = LockedCameraZ;
		SetActorLocation(Location, false, nullptr, ETeleportType::TeleportPhysics);
	}
	if (UCharacterMovementComponent* Movement = GetCharacterMovement())
	{
		Movement->GravityScale = 0.0f;
		FVector Velocity = Movement->Velocity;
		if (!FMath::IsNearlyZero(Velocity.Z))
		{
			Velocity.Z = 0.0f;
			Movement->Velocity = Velocity;
			Movement->UpdateComponentVelocity();
		}
	}
}

void AWorldGlobalCamera::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);
}

void AWorldGlobalCamera::ZoomAtCursor(const float ZoomFactor, const FVector RayOrigin, const FVector RayDirection, const FVector PlaneOrigin, const FVector PlaneNormal)
{
	if (!FMath::IsFinite(ZoomFactor) || ZoomFactor <= 0.0f) return;
	const FVector Direction = RayDirection.GetSafeNormal();
	const FVector Normal = PlaneNormal.GetSafeNormal();
	const double Denominator = FVector::DotProduct(Direction, Normal);
	bool bCanAnchor = !Direction.IsNearlyZero() && !Normal.IsNearlyZero() && !FMath::IsNearlyZero(Denominator);

	FVector CursorAnchor = FVector::ZeroVector;
	if (bCanAnchor)
	{
		const double Distance = FVector::DotProduct(PlaneOrigin - RayOrigin, Normal) / Denominator;
		if (Distance >= 0.0) CursorAnchor = RayOrigin + Direction * Distance;
		else bCanAnchor = false;
	}

	const float CurrentHeight = GetActorLocation().Z - PlaneOrigin.Z;
	const float MinHeight = FMath::Max(100.0f, MinimumCameraHeightCm);
	const float MaxHeight = FMath::Max(MinHeight, MaximumCameraHeightCm);
	const float NewHeight = FMath::Clamp(CurrentHeight * ZoomFactor, MinHeight, MaxHeight);
	const float DeltaZ = NewHeight - CurrentHeight;
	FVector NewLocation = GetActorLocation() + FVector(0.0f, 0.0f, DeltaZ);

	if (bCanAnchor && FMath::Abs(DeltaZ) > KINDA_SMALL_NUMBER)
	{
		const FVector ShiftedRayOrigin = RayOrigin + FVector(0.0f, 0.0f, DeltaZ);
		const double NewDistance = FVector::DotProduct(PlaneOrigin - ShiftedRayOrigin, Normal) / Denominator;
		if (NewDistance >= 0.0)
		{
			const FVector NewCursorPoint = ShiftedRayOrigin + Direction * NewDistance;
			const FVector CursorCorrection = CursorAnchor - NewCursorPoint;
			NewLocation.X += CursorCorrection.X;
			NewLocation.Y += CursorCorrection.Y;
		}
	}

	SetActorLocation(NewLocation, false, nullptr, ETeleportType::TeleportPhysics);
	LockedCameraZ = NewLocation.Z;
	if (UCharacterMovementComponent* Movement = GetCharacterMovement())
	{
		Movement->GravityScale = 0.0f;
		Movement->SetMovementMode(MOVE_Flying);
		Movement->SetPlaneConstraintNormal(FVector::UpVector);
		Movement->SetPlaneConstraintOrigin(FVector(0.0f, 0.0f, LockedCameraZ));
		Movement->bConstrainToPlane = true;
		FVector Velocity = Movement->Velocity;
		Velocity.Z = 0.0f;
		Movement->Velocity = Velocity;
		Movement->UpdateComponentVelocity();
	}
}
