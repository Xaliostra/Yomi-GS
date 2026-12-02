#include "WorldGlobalCamera/Controller/WorldGlobalCameraController.h"

#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerInput.h"
#include "UI/Y_HUD.h"
#include "UI/Y_MainHUDWidget.h"
#include "UObject/ConstructorHelpers.h"
#include "WorldGlobalCamera/WorldGlobalCamera.h"
#include "WorldMap/WorldReliefMapActor.h"

AWorldGlobalCameraController::AWorldGlobalCameraController()
{
	static ConstructorHelpers::FClassFinder<UY_MainHUDWidget> MainHudClass(TEXT("/Game/Blueprints/UI/WBP_MainHUD"));
	if (MainHudClass.Succeeded()) MainHUDWidgetClass = MainHudClass.Class;
}

void AWorldGlobalCameraController::BeginPlay()
{
	Super::BeginPlay();
	bShowMouseCursor = true;
	bEnableClickEvents = true;
	bEnableMouseOverEvents = true;
	if (!Cast<AY_HUD>(GetHUD()) && MainHUDWidgetClass)
	{
		MainHUDWidget = CreateWidget<UY_MainHUDWidget>(this, MainHUDWidgetClass);
		if (MainHUDWidget) MainHUDWidget->AddToViewport();
	}
	if (MainHUDWidget) MainHUDWidget->SetWorldMapActor(ResolveWorldMapActor());
	UpdateWorldMapZoomMaterialParameter();
}

void AWorldGlobalCameraController::OnPossess(APawn* InPawn)
{
	Super::OnPossess(InPawn);
	UpdateWorldMapZoomMaterialParameter();
}

void AWorldGlobalCameraController::SetupInputComponent()
{
	Super::SetupInputComponent();

	if (UEnhancedInputComponent* EnhancedInputComponent = Cast<UEnhancedInputComponent>(InputComponent))
	{
		if (MoveAction) EnhancedInputComponent->BindAction(MoveAction, ETriggerEvent::Triggered, this, &ThisClass::Y_Move);
		if (LeftClickAction) EnhancedInputComponent->BindAction(LeftClickAction, ETriggerEvent::Started, this, &ThisClass::Y_LeftClick);
		if (ZoomInAction) EnhancedInputComponent->BindAction(ZoomInAction, ETriggerEvent::Started, this, &ThisClass::Y_ZoomIn);
		if (ZoomOutAction) EnhancedInputComponent->BindAction(ZoomOutAction, ETriggerEvent::Started, this, &ThisClass::Y_ZoomOut);
	}

	if (UEnhancedInputLocalPlayerSubsystem* InputSubsystem = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(GetLocalPlayer()))
	{
		for (UInputMappingContext* Context : InputMappingContexts)
			if (Context) InputSubsystem->AddMappingContext(Context, 0);
	}
}

void AWorldGlobalCameraController::Y_Move(const FInputActionValue& Value)
{
	APawn* ControlledPawn = GetPawn();
	if (!IsValid(ControlledPawn)) return;

	const FVector2D MovementVector = Value.Get<FVector2D>();
	const FRotator YawRotation(0.0f, GetControlRotation().Yaw, 0.0f);
	const FVector ForwardDirection = FRotationMatrix(YawRotation).GetUnitAxis(EAxis::X);
	const FVector RightDirection = FRotationMatrix(YawRotation).GetUnitAxis(EAxis::Y);
	ControlledPawn->AddMovementInput(ForwardDirection, MovementVector.Y);
	ControlledPawn->AddMovementInput(RightDirection, MovementVector.X);
}

void AWorldGlobalCameraController::Y_ZoomIn()
{
	ZoomAtCursor(ZoomInFactor);
}

void AWorldGlobalCameraController::Y_ZoomOut()
{
	ZoomAtCursor(1.0f / FMath::Max(0.5f, ZoomOutFactor));
}

void AWorldGlobalCameraController::Y_LeftClick()
{
	AWorldReliefMapActor* MapActor = ResolveWorldMapActor();
	if (!IsValid(MapActor)) return;

	FVector RayOrigin;
	FVector RayDirection;
	if (!DeprojectMousePositionToWorld(RayOrigin, RayDirection)) return;

	const FTransform MapTransform = MapActor->GetActorTransform();
	const FVector PlaneOrigin = MapTransform.TransformPosition(FVector::ZeroVector);
	const FVector PlaneNormal = MapTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	const APawn* CameraPawn = GetPawn();
	const float CameraHeight = IsValid(CameraPawn)
		? static_cast<float>(FVector::DotProduct(CameraPawn->GetActorLocation() - PlaneOrigin, PlaneNormal))
		: LocationSelectionMaxCameraHeightCm;
	const float LocationLimit = FMath::Max(100.0f, LocationSelectionMaxCameraHeightCm);
	const float ProvinceLimit = FMath::Max(LocationLimit, ProvinceSelectionMaxCameraHeightCm);
	const bool bKingdomScale = CameraHeight > ProvinceLimit;
	const EWorldMapSelectionMode SelectionMode = CameraHeight <= LocationLimit
		? EWorldMapSelectionMode::Location
		: (CameraHeight <= ProvinceLimit ? EWorldMapSelectionMode::Province : MapActor->GetMapSelectionMode());
	MapActor->SelectMapEntityAlongRay(RayOrigin, RayDirection, SelectionMode);
	const int32 SelectedLocationID = MapActor->GetSelectedLocationID();
	const bool bValidCountrySelection = bKingdomScale && SelectedLocationID > 0 && MapActor->GetLocationStateID(SelectedLocationID) > 0;
	if (AY_HUD* MapHUD = Cast<AY_HUD>(GetHUD()))
	{
		if (bValidCountrySelection)
			MapHUD->ShowStateDataMenu(MapActor, SelectedLocationID, SelectionMode);
		else
			MapHUD->HideStateDataMenu();
		if (!bKingdomScale && SelectionMode == EWorldMapSelectionMode::Location && SelectedLocationID > 0)
			MapHUD->ShowLocationMenuForLocation(MapActor, SelectedLocationID);
		else
			MapHUD->HideLocationMenu();
	}
	else if (MainHUDWidget)
	{
		if (bValidCountrySelection)
			MainHUDWidget->ShowStateDataMenu(MapActor, SelectedLocationID, SelectionMode);
		else
			MainHUDWidget->HideStateDataMenu();
		if (!bKingdomScale && SelectionMode == EWorldMapSelectionMode::Location && SelectedLocationID > 0)
		{
			FWorldMapLocationProfile Profile;
			if (MapActor->GetLocationProfileData(SelectedLocationID, Profile)) MainHUDWidget->ShowLocationMenuWidget(Profile);
			else MainHUDWidget->HideLocationMenuWidget();
		}
		else
		{
			MainHUDWidget->HideLocationMenuWidget();
		}
	}
}

AWorldReliefMapActor* AWorldGlobalCameraController::ResolveWorldMapActor()
{
	if (IsValid(WorldMapActor)) return WorldMapActor;
	for (TActorIterator<AWorldReliefMapActor> It(GetWorld()); It; ++It)
	{
		WorldMapActor = *It;
		return WorldMapActor;
	}
	return nullptr;
}

void AWorldGlobalCameraController::UpdateWorldMapZoomMaterialParameter()
{
	const AWorldGlobalCamera* CameraPawn = Cast<AWorldGlobalCamera>(GetPawn());
	AWorldReliefMapActor* MapActor = ResolveWorldMapActor();
	if (!IsValid(CameraPawn) || !IsValid(MapActor)) return;

	const FTransform MapTransform = MapActor->GetActorTransform();
	const FVector PlaneOrigin = MapTransform.TransformPosition(FVector::ZeroVector);
	const FVector PlaneNormal = MapTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	const float CameraHeight = static_cast<float>(FVector::DotProduct(CameraPawn->GetActorLocation() - PlaneOrigin, PlaneNormal));
	const float LocationLimit = FMath::Max(100.0f, LocationSelectionMaxCameraHeightCm);
	const float ProvinceLimit = FMath::Max(LocationLimit, ProvinceSelectionMaxCameraHeightCm);
	const EWorldMapSelectionMode CameraMapLevel = CameraHeight <= LocationLimit
		? EWorldMapSelectionMode::Location
		: (CameraHeight <= ProvinceLimit ? EWorldMapSelectionMode::Province : EWorldMapSelectionMode::State);
	MapActor->SetCameraZoomLevel(static_cast<float>(CameraMapLevel));
}

void AWorldGlobalCameraController::ZoomAtCursor(const float ZoomFactor)
{
	AWorldGlobalCamera* CameraPawn = Cast<AWorldGlobalCamera>(GetPawn());
	if (!IsValid(CameraPawn)) return;

	FVector RayOrigin;
	FVector RayDirection;
	if (!DeprojectMousePositionToWorld(RayOrigin, RayDirection)) return;

	FVector PlaneOrigin = FVector::ZeroVector;
	FVector PlaneNormal = FVector::UpVector;
	if (AWorldReliefMapActor* MapActor = ResolveWorldMapActor())
	{
		const FTransform MapTransform = MapActor->GetActorTransform();
		PlaneOrigin = MapTransform.TransformPosition(FVector::ZeroVector);
		PlaneNormal = MapTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	}

	CameraPawn->ZoomAtCursor(ZoomFactor, RayOrigin, RayDirection, PlaneOrigin, PlaneNormal);
	UpdateWorldMapZoomMaterialParameter();
}
