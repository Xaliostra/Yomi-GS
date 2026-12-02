// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "WorldLocationProfile.generated.h"

UENUM(BlueprintType)
enum class EWorldMapLocationRank : uint8
{
	Settlement UMETA(DisplayName = "Settlement"),
	Town UMETA(DisplayName = "Town"),
	City UMETA(DisplayName = "City")
};

UENUM(BlueprintType)
enum class EWorldMapLocationStatus : uint8
{
	Regular UMETA(DisplayName = "Regular"),
	ProvinceCenter UMETA(DisplayName = "Province Center"),
	StateCapital UMETA(DisplayName = "State Capital")
};

/** Coarse physical terrain class derived from relief and the available climate rasters. */
UENUM(BlueprintType)
enum class EWorldMapTerrainType : uint8
{
	Unknown,
	Plains,
	Hills,
	Mountains,
	Desert,
	Tundra,
	IceCap
};

UENUM(BlueprintType)
enum class EWorldMapEstate : uint8
{
	Aristocracy,
	Patriciate,
	Intelligentsia,
	Burghers,
	Workers,
	Peasantry,
	Serfs,
	Clergy,
	Count UMETA(Hidden)
};

USTRUCT(BlueprintType)
struct YOMI_API FWorldMapEstateDemographic
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	EWorldMapEstate Estate = EWorldMapEstate::Peasantry;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	FText DisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	int64 Population = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	float Influence = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	float InfluencePercent = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	float Wealth = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	float WealthPercent = 0.0f;
};

USTRUCT(BlueprintType)
struct YOMI_API FWorldMapEstatePopulationDistribution
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float AristocracyPercent = 0.0f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float PatriciatePercent = 0.0f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float IntelligentsiaPercent = 0.0f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float BurghersPercent = 0.0f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float WorkersPercent = 3.0f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float PeasantryPercent = 69.5f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float SerfsPercent = 27.0f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Society", meta = (ClampMin = "0.0", ClampMax = "100.0")) float ClergyPercent = 0.5f;
};

USTRUCT(BlueprintType)
struct YOMI_API FWorldMapEstateIcon
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Estate")
	EWorldMapEstate Estate = EWorldMapEstate::Peasantry;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Estate")
	TObjectPtr<UTexture2D> Icon = nullptr;
};

/** Compact transient cache row; kept out of the map package and expanded only for the selected location. */
struct FWorldMapLocationProfileCacheEntry
{
	float AreaSquareKilometers = 0.0f;
	int64 EstimatedPopulation = 0;
	float MaximumArableHectares = 0.0f;
	int32 DominantKoppenCode = 0;
	EWorldMapTerrainType TerrainType = EWorldMapTerrainType::Unknown;
	float Mountainousness = 0.0f;
	bool bIsMountainous = false;
	float RiverStrength = 0.0f;
	bool bHasRiver = false;
	float TransportAccessibility = 100.0f;
	float FoodSharePercent[7] = {};
	float FoodMaximumHectares[4] = {};
	float ResourceRichnessPercent[15] = {};
	float ResourceCoveragePercent[15] = {};
	float ResourceMaximumUnits[15] = {};
	float BuildingRichnessPercent[7] = {};
	float BuildingCoveragePercent[7] = {};
	float BuildingMaximumUnits[7] = {};
};

USTRUCT(BlueprintType)
struct YOMI_API FWorldMapFoodCapacity
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Location|Food")
	FName Key;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Food")
	FText DisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Food")
	float SharePercent = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Food")
	float MaximumHectares = 0.0f;
};

USTRUCT(BlueprintType)
struct YOMI_API FWorldMapResourceCapacity
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Location|Resources")
	FName Key;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Resources")
	FText DisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Resources")
	float RichnessPercent = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Resources")
	float CoveragePercent = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Resources")
	float MaximumExtractionUnits = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Resources")
	bool bIsBuildingMaterial = false;
};

USTRUCT(BlueprintType)
struct YOMI_API FWorldMapLocationProfile
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Location")
	int32 LocationID = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Location")
	int32 ProvinceID = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Location")
	int32 RegionID = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Location")
	int32 StateID = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Settlement")
	EWorldMapLocationRank LocationRank = EWorldMapLocationRank::Settlement;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Settlement")
	EWorldMapLocationStatus LocationStatus = EWorldMapLocationStatus::Regular;

	UPROPERTY(BlueprintReadOnly, Category = "Location")
	float AreaSquareKilometers = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Terrain")
	EWorldMapTerrainType TerrainType = EWorldMapTerrainType::Unknown;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Climate")
	int32 DominantKoppenCode = 0;

	/** Normalized 0..1 aggregate of sampled terrain slope; a heuristic, not a categorical map value. */
	UPROPERTY(BlueprintReadOnly, Category = "Location|Terrain", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Mountainousness = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Terrain")
	bool bIsMountainous = false;

	/** Normalized 0..1 strength estimate from river colour brightness in rivers.png. */
	UPROPERTY(BlueprintReadOnly, Category = "Location|Terrain", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float RiverStrength = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Terrain")
	bool bHasRiver = false;

	/** Provisional land travel accessibility, 0 = difficult, 100 = easy. */
	UPROPERTY(BlueprintReadOnly, Category = "Location|Infrastructure", meta = (ClampMin = "0.0", ClampMax = "100.0"))
	float TransportAccessibility = 100.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	int64 EstimatedPopulation = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Infrastructure")
	float MaximumArableHectares = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Food")
	TArray<FWorldMapFoodCapacity> FoodCategories;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Resources")
	TArray<FWorldMapResourceCapacity> Resources;

	UPROPERTY(BlueprintReadOnly, Category = "Location|Population")
	TArray<FWorldMapEstateDemographic> EstateDemographics;
};
