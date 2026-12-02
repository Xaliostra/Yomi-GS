// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Simulation/CharacterEntity.h"
#include "WorldPoliticalEntities.generated.h"

UENUM(BlueprintType)
enum class EWorldMapFeudalRank : uint8
{
	County,
	Duchy
};

/** How a state or title holds a location through the feudal hierarchy. */
UENUM(BlueprintType)
enum class EWorldMapOwnershipScope : uint8
{
	None UMETA(DisplayName = "No ownership"),
	Direct UMETA(DisplayName = "Direct"),
	Vassal UMETA(DisplayName = "Vassal"),
	TransitiveVassal UMETA(DisplayName = "Transitive vassal")
};

namespace WorldMapPoliticalRules
{
	constexpr int32 CountyMinimumLocations = 10;
	constexpr int32 CountyAdministrationSoftLimit = 20;
	constexpr int32 DuchyMinimumPersonalLocations = 12;
	constexpr int32 DuchyMaximumPersonalLocations = 35;
	constexpr int32 DuchyMinimumVassals = 3;
	constexpr int32 DuchyVassalSoftLimit = 5;
	constexpr int32 CountyMaximumLocationsForInitialDistribution = CountyAdministrationSoftLimit;
}

/** Political country shown on the map; its feudal titles are stored separately. */
USTRUCT(BlueprintType)
struct FWorldMapStateEntity
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State")
	int32 StateID = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State")
	FString Name;

	/** StateID of the direct liege. Zero means this state has no liege. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State|Vassalage", meta = (EditCondition = "!bIsIndependent", EditConditionHides))
	int32 SovereignStateID = 0;

	/** Direct vassal states; this does not include indirect vassals. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State|Vassalage")
	TArray<int32> VassalStateIDs;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State|Vassalage")
	bool bIsIndependent = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "State")
	FLinearColor MapColor = FLinearColor::White;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "State|Economy", meta = (ClampMin = "0.0"))
	double Treasury = 0.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "State|Economy")
	double MonthlyIncome = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Instanced, Category = "State|Leadership")
	TObjectPtr<ULeaderCharacter> Leader = nullptr;
};

/** Direct demesne and vassal relationship for an initial county or duchy. */
USTRUCT(BlueprintType)
struct FWorldMapFeudalTitleEntity
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title")
	int32 TitleID = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title")
	int32 SovereignStateID = 0;

	/** Zero means the title is directly under its sovereign state. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title")
	int32 LiegeTitleID = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title")
	EWorldMapFeudalRank Rank = EWorldMapFeudalRank::County;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title")
	FString Name;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title|Demesne")
	TArray<int32> DirectLocationIDs;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title|Administration")
	int32 DirectLocationLimitBeforePenalties = 20;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title|Administration")
	int32 MinimumDirectLocations = 10;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title|Vassals")
	int32 MinimumVassals = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title|Vassals")
	int32 VassalLimitBeforePenalties = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Feudal Title|Vassals")
	TArray<int32> VassalTitleIDs;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Instanced, Category = "Feudal Title|Leadership")
	TObjectPtr<ULeaderCharacter> Leader = nullptr;
};

