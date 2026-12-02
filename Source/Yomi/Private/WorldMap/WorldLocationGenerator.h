// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "WorldMap/WorldBorderPipeline.h"

namespace WorldLocationGenerator
{
	/** Generate a deterministic, land-only region partition and export the data used by runtime picking/materials. */
	bool Generate(
		const TArray<FColor>& LandMask,
		const TArray<uint16>& FullHeight,
		int32 SourceWidth,
		int32 SourceHeight,
		int32 SolverStep,
		int32 RequestedLocationCount,
		int32 Seed,
		const FString& IdMapPath,
		const FString& SmoothedIdMapPath,
		const FString& CsvPath,
		const FString& BorderMaskPath,
		const FString& BorderSDFPath,
		const FString& BorderPathsCsvPath,
		int32 BorderSmoothingIterations,
		float BorderRadiusPixels,
		float BorderWaviness,
		const WorldBorderPipeline::FLocationBoundarySDFSettings& SDFSettings,
		TArray<uint32>& OutSolverIds,
		int32& OutSolverWidth,
		int32& OutSolverHeight,
		bool& OutSmoothedIdsTopologyValid,
		bool& OutSmoothedIdsCanBeCanonical,
		FString& OutError);
}
