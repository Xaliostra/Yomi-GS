#pragma once

#include "WorldMap/WorldReliefMapActor.h"

/** Deterministic placement search over the ownership raster. Keeps geometry solving independent from mesh rendering. */
class FStateLabelPlacementSolver
{
public:
	static void BuildStatePaths(
		int32 StateID,
		const TArray<int32>& OwnedCellIndices,
		int32 GridWidth,
		int32 GridHeight,
		double WorldWidthCm,
		double MapHeightCm,
		TArray<FWorldMapStateLabelPath>& OutPaths);

	/** Convenience wrapper used by title-path generation; runtime state-label updates use the owned-cell snapshot overload above. */
	static void BuildStatePaths(
		int32 StateID,
		const TArray<FWorldMapStateLabelData>& LabelData,
		const TArray<TSet<int32>>& CachedLocationIDsByState,
		const TArray<int32>& GridCellOffsetsByLocation,
		const TArray<int32>& GridCellIndicesByLocation,
		const TArray<uint32>& GeneratedLocationIds,
		const TArray<int32>& LocationStateIds,
		int32 GridWidth,
		int32 GridHeight,
		double WorldWidthCm,
		double MapHeightCm,
		TArray<FWorldMapStateLabelPath>& OutPaths);
};
