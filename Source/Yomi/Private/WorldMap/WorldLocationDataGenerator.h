// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "WorldMap/WorldLocationProfile.h"

namespace WorldLocationDataGenerator
{
	/** Aggregate Orogen raster layers into a light, inspectable per-location CSV. */
	bool Generate(
		const TArray<uint32>& LocationIDs,
		int32 LocationGridWidth,
		int32 LocationGridHeight,
		const FString& DataDirectory,
		const FString& FilePrefix,
		const FString& TerrainSourceDirectory,
		const FString& LandHeightmapFile,
		const FString& HeightmapFile,
		int32 SamplingStep,
		double TargetTotalPopulation,
		double PopulationDensityExponent,
		const FString& OutputCsvPath,
		int32& OutLoadedMapCount,
		FString& OutError);

	bool LoadProfilesCsv(const FString& CsvPath, TArray<FWorldMapLocationProfileCacheEntry>& OutProfilesByID, FString& OutError);
}
