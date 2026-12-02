// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

namespace WorldBorderPipeline
{
	constexpr int32 RuntimeSelectedSDFTileSize = 64;

	struct FLocationBoundarySDFSettings
	{
		float MaxDistancePx = 64.0f;
		int32 TileSize = 2048;
		int32 HaloExtraPx = 2;
		int32 SmoothingIterations = 3;
		float SimplificationTolerancePx = 0.375f;
		float WavinessPx = 2.0f;
		bool bIncludeZeroBoundaries = false;
		bool bUseExactSpatialIndex = true;
		bool bDryRun = false;
	};

	/** Export existing vector/mesh paths and independently smoothed SDF seeds from one shared raw boundary graph. */
	bool Export(
		const TArray<uint32>& RegionIds,
		const TArray<uint8>* LandWaterMask,
		int32 GridWidth,
		int32 GridHeight,
		int32 OutputWidth,
		int32 OutputHeight,
		int32 SmoothingIterations,
		float BorderRadiusPixels,
		float BorderWaviness,
		const FLocationBoundarySDFSettings& SDFSettings,
		const FString& MaskPath,
		const FString& SDFPath,
		const FString& PathsCsvPath,
		FString& OutError,
		TArray<uint32>* OutSmoothedLocationIds = nullptr,
		bool* OutSmoothedIdsTopologyValid = nullptr,
		bool* OutSmoothedIdsCanBeCanonical = nullptr);

	/**
	 * Builds separate 8K and 4K state-border fields from the canonical location-ID raster.
	 * State ownership is reduced to each output resolution for audit; the SDF geometry
	 * comes from saved location-mesh control paths, filtered by state ownership.
	 * State ID zero is represented as owned land value 1; water remains zero and coastlines are excluded.
	 */
	bool BuildStateBorderSDF8K(
		const TArray<uint32>& LocationIds,
		int32 SourceWidth,
		int32 SourceHeight,
		const TArray<int32>& StateByLocation,
		const FString& LocationBorderPathsCsvPath,
		const FString& Output8KPath,
		float MaxDistancePx,
		const FString& Output4KPath,
		FString& OutError);

	/** Builds an unsigned SDF around only the selected entity's exact shared border paths.
	 * EntityByLocation is indexed by LocationID. The path CSV is parsed and cached process-wide
	 * on first use. Pixels farther than MaxDistancePx are saturated to 65535.
	 */
	bool BuildSelectedBoundarySDF(
		const FString& LocationBorderPathsCsvPath,
		const TArray<int32>& EntityByLocation,
		int32 SelectedEntityID,
		int32 OutputWidth,
		int32 OutputHeight,
		float MaxDistancePx,
		TArray<FIntPoint>& OutTileCoordinates,
		TArray<uint16>& OutPackedTileValues,
		FString& OutError,
		const TArray<int32>* DirtyLocationIDs = nullptr,
		TArray<FIntPoint>* OutAllActiveTileCoordinates = nullptr);

	/** Rebuild only the 64x64 tiles touched by changed location borders in the global state SDF. */
	bool BuildIncrementalStateBorderSDF(
		const FString& LocationBorderPathsCsvPath,
		const TArray<int32>& StateByLocation,
		const TArray<int32>& DirtyLocationIDs,
		int32 OutputWidth,
		int32 OutputHeight,
		float MaxDistancePx,
		TArray<FIntPoint>& OutTileCoordinates,
		TArray<uint16>& OutPackedTileValues,
		FString& OutError);
}
