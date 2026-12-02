#pragma once

#include "CoreMinimal.h"
#include "WorldMap/WorldPoliticalEntities.h"

namespace WorldHierarchyGenerator
{
	struct FGeneratedHierarchy
	{
		TArray<int32> ProvinceByLocation;
		TArray<int32> RegionByLocation;
		TArray<int32> StateByLocation;
		TArray<int32> FeudalTitleByLocation;
		TArray<int32> DuchyByLocation;
		TArray<int32> CountyByLocation;
		TArray<FWorldMapFeudalTitleEntity> FeudalTitles;
		TArray<uint8> RankByLocation;
		TArray<uint8> ProvinceCenterByLocation;
		TArray<uint8> StateCapitalByLocation;
		int32 ProvinceCount = 0;
		int32 RegionCount = 0;
		int32 StateCount = 0;
	};

	bool Generate(
		const FString& LocationsCsvPath,
		const FString& LocationProfilesCsvPath,
		const FString& LocationHierarchyCsvPath,
		const FString& ProvincesCsvPath,
		const FString& RegionsCsvPath,
		const FString& StatesCsvPath,
		const FString& FeudalTitlesCsvPath,
		int32 RequestedProvinceCount,
		int32 RequestedRegionCount,
		int32 InitialStateCount,
		float InitialStateLandShare,
		float InitialTownShare,
		float InitialCityShare,
		int32 Seed,
		FGeneratedHierarchy& OutHierarchy,
		FString& OutError);
}
