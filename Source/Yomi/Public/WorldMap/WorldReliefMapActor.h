// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ProceduralMeshComponent.h"
#include "WorldMap/WorldLocationProfile.h"
#include "WorldMap/WorldPoliticalEntities.h"
#include "WorldReliefMapActor.generated.h"

class UMaterialInstanceDynamic;
class UTexture2D;
class UProceduralMeshComponent;
class UFont;

UENUM(BlueprintType)
enum class EWorldMapColorSource : uint8
{
	Satellite UMETA(DisplayName = "Satellite preview"),
	Koppen UMETA(DisplayName = "Koppen climate classes"),
	Elevation UMETA(DisplayName = "Elevation tint")
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FWorldMapLocationSelectionChanged, int32, PreviousLocationID, int32, SelectedLocationID);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FWorldMapLocationStateChanged, int32, LocationID, int32, PreviousStateID, int32, NewStateID);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FWorldMapLocationFeudalOwnerChanged, int32, LocationID, int32, PreviousTitleID, int32, NewTitleID);

UENUM(BlueprintType)
enum class EWorldMapSelectionMode : uint8
{
	Location UMETA(DisplayName = "Location"),
	Province UMETA(DisplayName = "Province"),
	State UMETA(DisplayName = "Kingdom / State"),
	Duchy UMETA(DisplayName = "Duchy"),
	County UMETA(DisplayName = "County")
};

UENUM(BlueprintType)
enum class EWorldMapTerrainOverlayMode : uint8
{
	None UMETA(DisplayName = "Political map"),
	Mountainousness UMETA(DisplayName = "Mountainousness"),
	RiverStrength UMETA(DisplayName = "River strength"),
	TransportAccessibility UMETA(DisplayName = "Transport accessibility")
};

/** Screen-label placement metadata. Center is area-weighted and follows ownership changes. */
USTRUCT(BlueprintType)
struct FWorldMapStateLabelData
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels")
	int32 StateID = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels")
	FVector2D AnchorUV = FVector2D(0.5, 0.5);

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels")
	TArray<FVector2D> CurveUV;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels")
	int64 LandArea = 0;

	UPROPERTY()
	FVector2D WeightedCenterSumUV = FVector2D::ZeroVector;
};

USTRUCT(BlueprintType)
struct FWorldMapStateLabelPath
{
	GENERATED_BODY()
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") int32 StateID = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") int32 FeudalTitleID = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") bool bDuchyTitle = false;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") TArray<FVector2D> CurveUV;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") int64 LandArea = 0;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") FVector2D OpenCenterUV = FVector2D(0.5, 0.5);
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") float OpenRadiusCm = 0.0f;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "State Labels") float LineClearanceCm = 0.0f;
};

/** Location marker data exposed to the HUD for screen-space labels. */
struct FWorldMapLocationScreenLabelData
{
	int32 LocationID = 0;
	FVector2D MapUV = FVector2D::ZeroVector;
	EWorldMapLocationRank Rank = EWorldMapLocationRank::Settlement;
	EWorldMapLocationStatus Status = EWorldMapLocationStatus::Regular;
};

/** Plain-data result returned by the background state-label placement worker. */
struct FWorldMapStateLabelCurveBuildResult
{
	int32 StateID = 0;
	int32 OwnedCellCount = 0;
	double SolverMs = 0.0;
	TArray<FWorldMapStateLabelPath> Paths;
};

/** Cached glyph geometry for one map label, grouped by font-atlas page. */
struct FWorldMapLabelMeshPageCache
{
	TArray<FVector> Vertices;
	TArray<int32> Triangles;
	TArray<FVector2D> UVs;
	TArray<FVector> Normals;
	TArray<FColor> Colors;
	TArray<FProcMeshTangent> Tangents;
};

struct FWorldMapLabelMeshEntityCache
{
	TArray<FWorldMapLabelMeshPageCache> Pages;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_FiveParams(FWorldMapEntitySelectionChanged, int32, LocationID, int32, ProvinceID, int32, StateID, EWorldMapSelectionMode, SelectionMode, int32, SelectedEntityID);

UCLASS(BlueprintType)
class YOMI_API AWorldReliefMapActor : public AActor
{
	GENERATED_BODY()

public:
	AWorldReliefMapActor();
	virtual void BeginPlay() override;
#if WITH_EDITOR
	virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
#endif

	/** Rebuilds the saved, tiled mesh from the five Orogen Worlds source PNGs. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "World Map")
	void BuildWorldMap();

	/** Logs generated map payload sizes without saving the level. */
	UFUNCTION(CallInEditor, Category = "World Map|Diagnostics")
	void LogSavePayloadDiagnostics();

	/** Generates the static land-location partition, ID texture, and CSV metadata once per world. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "World Map|Locations")
	void GenerateWorldLocations();

	/** Aggregates climate, food, population, resource, and building-material maps into per-location CSV rows. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "World Map|Locations|Data")
	void GenerateLocationProfiles();

	/** Partitions generated locations into static provinces and regions and creates initial random state ownership. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "World Map|Hierarchy")
	void GenerateWorldHierarchy();

	/** Builds a separate 8192x4096 state-border SDF for visual comparison; leaves the location SDF untouched. */
	UFUNCTION(CallInEditor, Category = "World Map|Locations|SDF")
	void GenerateStateBorderSDF8K();

	/** Randomizes town/city ranks and population-weighted province/state capitals without changing hierarchy ownership. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "World Map|Society")
	void GenerateLocationSocietyData();

	/** Returns the generated land-location ID at normalized UV coordinates (0..1). Zero means water/invalid. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Locations")
	int32 GetLocationIDAtMapUV(FVector2D MapUV) const;

	/** Returns the generated heuristic/resource profile for a location ID. */
	UFUNCTION(BlueprintPure, Category = "World Map|Locations")
	bool GetLocationProfileData(int32 LocationID, FWorldMapLocationProfile& OutProfile) const;
	/** Returns province-center and state-capital locations with their map-space anchor and rank. */
	void GetImportantLocationScreenLabels(TArray<FWorldMapLocationScreenLabelData>& OutLabels) const;
	/** Gets the world-space surface position for a location label, including cached terrain relief. */
	FVector GetLocationLabelWorldPosition(int32 LocationID) const;

	/** Converts a point on the map's local XY plane to a location ID. */
	UFUNCTION(BlueprintPure, Category = "World Map|Locations")
	int32 GetLocationIDAtWorldPosition(FVector WorldPosition) const;

	/** Updates the SelectedLocationID scalar on generated terrain material instances. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Locations")
	void SetSelectedLocationID(int32 LocationID);
	UFUNCTION(BlueprintCallable, Category = "World Map|Selection")
	void SetMapSelectionMode(EWorldMapSelectionMode SelectionMode);

	UFUNCTION(BlueprintCallable, Category = "World Map|Display")
	void SetTerrainOverlayMode(EWorldMapTerrainOverlayMode OverlayMode);

	/** Convenience for a map click handler: look up and select the location at UV. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Locations")
	int32 SelectLocationAtMapUV(FVector2D MapUV);

	UFUNCTION(BlueprintCallable, Category = "World Map|Locations")
	int32 SelectLocationAtWorldPosition(FVector WorldPosition);

	/** Intersects a world-space cursor ray with this map's plane and selects the location under it. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Locations")
	int32 SelectLocationAlongRay(FVector RayOrigin, FVector RayDirection);

	UFUNCTION(BlueprintCallable, Category = "World Map|Selection")
	int32 SelectMapEntityAlongRay(FVector RayOrigin, FVector RayDirection, EWorldMapSelectionMode SelectionMode);

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetLocationProvinceID(int32 LocationID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetLocationRegionID(int32 LocationID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetLocationStateID(int32 LocationID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetLocationFeudalTitleID(int32 LocationID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetLocationDuchyID(int32 LocationID) const;
	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetLocationCountyID(int32 LocationID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	EWorldMapOwnershipScope GetLocationTitleOwnershipScope(int32 LocationID, int32 TitleID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	EWorldMapOwnershipScope GetLocationStateOwnershipScope(int32 LocationID, int32 StateID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Selection")
	int32 GetSelectedLocationID() const { return SelectedLocationID; }

	UFUNCTION(BlueprintPure, Category = "World Map|Selection")
	int32 GetSelectedEntityID() const;

	UFUNCTION(BlueprintPure, Category = "World Map|Selection")
	EWorldMapSelectionMode GetMapSelectionMode() const { return MapModeSelection; }

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int64 GetStatePopulation(int32 StateID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetStateLocationCount(int32 StateID) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int64 GetFeudalTitlePopulation(int32 TitleID, bool bIncludeVassals) const;

	UFUNCTION(BlueprintPure, Category = "World Map|Hierarchy")
	int32 GetFeudalTitleLocationCount(int32 TitleID, bool bIncludeVassals) const;

	/** State label layout generated from location centers and incrementally updated with ownership. */
	const TArray<FWorldMapStateLabelData>& GetStateLabelData() const { return StateLabelData; }
	const TArray<FWorldMapStateLabelPath>& GetStateLabelPaths() const { return StateLabelPaths; }
	UFont* GetStateLabelFont() const { return StateLabelFont; }
	const TArray<FWorldMapStateEntity>& GetStateEntities() const { return StateEntities; }
	float GetCameraZoomLevel() const { return CameraZoomLevel; }
	float GetWorldWidthCm() const { return WorldWidthCm; }
	float GetMapHeightCm() const { return WorldWidthCm * static_cast<float>(FMath::Max(1, SourceMapHeight - 1)) / static_cast<float>(FMath::Max(1, SourceMapWidth - 1)); }
	FVector GetWorldPositionAtMapUV(FVector2D MapUV, float HeightOffsetCm = 0.0f) const;

	/** Makes the state the direct land owner and clears any feudal title owner; StateID 0 makes the location unowned. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Hierarchy")
	void SetLocationStateOwner(int32 LocationID, int32 StateID);

	/** Assigns a state's direct sovereign. Pass 0 to make it independent. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Hierarchy")
	bool SetStateSovereign(int32 StateID, int32 SovereignStateID);

	UFUNCTION(BlueprintCallable, Category = "World Map|Hierarchy")
	void SetLocationsStateOwner(const TArray<int32>& LocationIDs, int32 StateID);

	/** Transfers direct location ownership to a feudal title; parent title and state ownership are derived from its liege chain. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Hierarchy")
	void SetLocationsFeudalOwner(const TArray<int32>& LocationIDs, int32 TitleID);

	/** Test helper: transfers one randomly chosen neighboring duchy or state to the given state. */
	bool AnnexAnyAdjacentDuchyOrState(int32 StateID);

	/** Changes a state's political map color. ID 0 is reserved for unowned land. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Hierarchy")
	void SetStateMapColor(int32 StateID, FLinearColor NewColor);

	/** Set camera map level for border materials: 0 = location, 1 = province, 2 = kingdom-scale map mode. */
	UFUNCTION(BlueprintCallable, Category = "World Map|Display")
	void SetCameraZoomLevel(float MapLevel);

	/** Rebuilds only state-label anchors from saved location metadata; preserves state ownership and names. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "World Map|Labels")
	void RebuildStateLabelData();

	UPROPERTY(BlueprintAssignable, Category = "World Map|Hierarchy")
	FWorldMapLocationStateChanged OnLocationStateChanged;

	UPROPERTY(BlueprintAssignable, Category = "World Map|Hierarchy")
	FWorldMapLocationFeudalOwnerChanged OnLocationFeudalOwnerChanged;

	/** Broadcast whenever selection changes; ID 0 means selection cleared or clicked on water. */
	UPROPERTY(BlueprintAssignable, Category = "World Map|Locations")
	FWorldMapLocationSelectionChanged OnLocationSelectionChanged;

	UPROPERTY(BlueprintAssignable, Category = "World Map|Selection")
	FWorldMapEntitySelectionChanged OnMapEntitySelectionChanged;

	/** Removes generated mesh tiles. */
	UFUNCTION(CallInEditor, Category = "World Map")
	void ClearWorldMap();

	/** Builds the location boundary spline paths into a batched render mesh. Build the terrain and locations first. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "World Map|Locations")
	void BuildLocationBorderMesh();

	/** Removes the generated location boundary render mesh. */
	UFUNCTION(CallInEditor, Category = "World Map|Locations")
	void ClearLocationBorderMesh();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Source")
	FDirectoryPath SourceDataDirectory;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Source")
	FString HeightmapFile = TEXT("heightmap.png");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Source")
	FString LandHeightmapFile = TEXT("land-heightmap.png");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Source")
	FString LandMaskFile = TEXT("landmask.png");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Source")
	FString ClimateFile = TEXT("climate.png");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Source")
	FString SatelliteFile = TEXT("satellite.png");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "100000.0"))
	float WorldWidthCm = 2000000.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "100.0"))
	float MaximumReliefCm = 4000.0f;

	/** World-space size of one UV tile for repeating surface textures. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "100.0"))
	float TextureUVTileSizeCm = 100.0f;

	/** Curves the source heights before mountain shaping; values above 1 keep low hills restrained. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "0.25", ClampMax = "2.0"))
	float ElevationCurveExponent = 1.0f;

	/** Start of the mountain shoulder range. The shoulder curve narrows broad highland blobs. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "0.5", ClampMax = "0.98"))
	float MountainCoreThreshold = 0.62f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "1.0", ClampMax = "4.0"))
	float MountainCoreExponent = 1.6f;

	/** Above this height, a convex curve keeps only the highest source values as narrow summits. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "0.55", ClampMax = "0.99"))
	float MountainPeakThreshold = 0.84f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "1.0", ClampMax = "4.0"))
	float MountainPeakExponent = 1.8f;

	/** Source-image pixel spacing for terrain vertices. 4 gives half the prior density on each axis. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "4", ClampMax = "32"))
	int32 SourcePixelStep = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "0.0"))
	float LandBaseHeightCm = 500.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "1.0"))
	float CoastalRampWidthCm = 8000.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float HeightSmoothing = 0.16f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology")
	bool bGenerateWaterBodies = true;

	/** Coarse source-pixel spacing used by the drainage and lake solver. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology", meta = (ClampMin = "4", ClampMax = "32"))
	int32 HydrologyPixelStep = 4;

	/** Upstream catchment cells required before a channel is drawn. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology", meta = (ClampMin = "8.0"))
	float RiverFlowThreshold = 24.0f;

	/** Maximum river incision in cm; the channel depth scales down with flow accumulation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology", meta = (ClampMin = "0.0"))
	float RiverMaxCarveDepthCm = 250.0f;

	/** Subdivisions used to round the coarse drainage paths before drawing and carving them. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology", meta = (ClampMin = "1", ClampMax = "8"))
	int32 RiverCurveSubdivisions = 8;

	/** Gaussian smoothing passes over the exported river/lake displacement field. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology", meta = (ClampMin = "0", ClampMax = "4"))
	int32 HydrologyHeightmapSmoothingPasses = 3;

	/** Apply the generated river channel profile to the terrain mesh vertices. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology")
	bool bCarveRiversIntoTerrain = true;

	/** Export a full-resolution, 16-bit displacement map with mid-gray as zero displacement. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology")
	bool bExportRiverHeightmap = true;

	/** Output path; relative paths are resolved from the project folder. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology")
	FString RiverHeightmapOutputPath = TEXT("Saved/WorldMap/RiverHeightmap.png");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology", meta = (ClampMin = "1.0"))
	float MinimumLakeDepthCm = 10.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hydrology", meta = (ClampMin = "4"))
	int32 MinimumLakeCells = 8;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Scale")
	bool bUseLandHeightmapForElevation = true;

	/** Bake the generated terrain tiles to Nanite-enabled Static Mesh assets in the editor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Nanite")
	bool bUseNaniteStaticMeshOutput = true;

	/** Content Browser package path where generated Nanite tile assets are stored. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Nanite")
	FString NaniteAssetPath = TEXT("/Game/WorldMap/GeneratedNanite");

	/** Number of static land locations generated for this world. Reserve ID 0 for water. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "1000", ClampMax = "80000"))
	int32 TargetLocationCount = 65000;

	/** Minimum pixel spacing for center placement. The 16K partition itself is always calculated at full resolution. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "1", ClampMax = "16"))
	int32 LocationSolverPixelStep = 1;

	/** Stable seed so rebuilding the same source produces the same location layout. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	int32 LocationGenerationSeed = 381947;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FString LocationIdMapOutputPath = TEXT("Saved/WorldMap/LocationIds.png");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FString LocationDataOutputPath = TEXT("Saved/WorldMap/Locations.csv");

	/** Full-resolution categorical raster derived from the smoothed SDF boundary graph. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FString SmoothedLocationIdMapOutputPath = TEXT("Saved/WorldMap/SmoothedLocationIds.png");

	/** Folder containing Orogen location-data rasters; defaults to Source Data Directory when empty. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|Data")
	FDirectoryPath LocationDataDirectory;

	/** Common filename stem of the Orogen export, including the trailing dash. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|Data")
	FString LocationDataFilePrefix = TEXT("orogen-vn7szxfqgb0x5fjivcnmcr-");

	/** Sampling stride for raster aggregation. 2 is a good accuracy/performance balance for the 16K maps. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|Data", meta = (ClampMin = "1", ClampMax = "16"))
	int32 LocationDataSamplingStep = 2;

	/** Calibrates the aggregate estimate to a plausible medieval world population; set to 0 to disable total calibration. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|Data|Population", meta = (ClampMin = "0", ClampMax = "2000000000", ToolTip = "Target total population across mapped land. 375 million is a reasonable default for a 14th–15th century world. Set to 0 to disable total calibration; also set density exponent to 1 to preserve the input raster's absolute values."))
	double TargetWorldPopulation = 375000000.0;

	/** Compresses the raster's density extremes before total-population calibration. 1 preserves ratios; lower values narrow the spread. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|Data|Population", meta = (ClampMin = "0.25", ClampMax = "1.0", ToolTip = "Population-density curve exponent. 0.8 reduces extreme differences between neighboring locations; 1 preserves raster density ratios."))
	double PopulationDensityExponent = 0.8;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|Data")
	FString LocationProfilesOutputPath = TEXT("Saved/WorldMap/LocationProfiles.csv");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy", meta = (ClampMin = "1", ClampMax = "10000"))
	int32 TargetProvinceCount = 8600;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy", meta = (ClampMin = "1", ClampMax = "2000"))
	int32 TargetRegionCount = 200;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy", meta = (ClampMin = "50", ClampMax = "200"))
	int32 InitialStateCount = 75;

	/** Legacy tuning value retained for serialized maps; initial states now fill the two largest landmasses. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy", meta = (ClampMin = "0.0", ClampMax = "0.8"))
	float InitialStateLandShare = 0.1f;

	/** Initial fraction of inhabited locations randomly assigned the Town rank. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Society", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float InitialTownShare = 0.06f;

	/** Initial fraction of inhabited locations randomly assigned the City rank. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Society", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float InitialCityShare = 0.01f;

	/** Starting headcount shares by settlement rank; each row is normalized if its values do not sum to 100. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Society|Population")
	FWorldMapEstatePopulationDistribution SettlementEstateDistribution;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Society|Population")
	FWorldMapEstatePopulationDistribution TownEstateDistribution;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Society|Population")
	FWorldMapEstatePopulationDistribution CityEstateDistribution;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy")
	int32 HierarchyGenerationSeed = 41291;

	/** State entities and their political map colors, indexed by StateID. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "World Map|Hierarchy")
	TArray<FWorldMapStateEntity> StateEntities;

	/** County and duchy titles generated within sovereign states. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "World Map|Hierarchy")
	TArray<FWorldMapFeudalTitleEntity> FeudalTitles;

	const TArray<FWorldMapFeudalTitleEntity>& GetFeudalTitles() const { return FeudalTitles; }

	/** Offline UFont asset used by the batched curved label mesh. If unset, engine Roboto Distance Field is used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Labels", meta = (ToolTip = "Offline UFont asset for curved labels. Leave empty to use the built-in Roboto Distance Field font."))
	TObjectPtr<UFont> StateLabelFont = nullptr;
	/** Temporary non-font overlay for checking generated paths and glyph positions in PIE. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Labels|Debug")
	bool bShowStateLabelDebugOverlay = false;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Labels")
	FLinearColor StateLabelTextColor = FLinearColor(0.015f, 0.02f, 0.025f, 1.0f);
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Labels")
	FLinearColor StateLabelOutlineColor = FLinearColor::White;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Labels", meta = (ClampMin = "0.0", ClampMax = "3.0"))
	float StateLabelOutlineThickness = 1.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy")
	FString LocationHierarchyOutputPath = TEXT("Saved/WorldMap/LocationHierarchy.csv");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Society")
	FString LocationSocietyOutputPath = TEXT("Saved/WorldMap/LocationSociety.csv");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy")
	FString ProvinceDataOutputPath = TEXT("Saved/WorldMap/Provinces.csv");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy")
	FString RegionDataOutputPath = TEXT("Saved/WorldMap/Regions.csv");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy")
	FString StateDataOutputPath = TEXT("Saved/WorldMap/States.csv");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Hierarchy")
	FString FeudalTitlesDataOutputPath = TEXT("Saved/WorldMap/FeudalTitles.csv");

	/** 16K antialiased land-location border mask for material rendering. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FString LocationBorderMaskOutputPath = TEXT("Saved/WorldMap/LocationBorders.png");

	/** Full-resolution 16-bit unsigned distance field for location borders. Import this output and assign the texture below. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FString LocationBorderSDFOutputPath = TEXT("Saved/WorldMap/LocationBorderSDF.png");

	/** 8192x4096 state-only SDF output. Generated together with the 4K comparison after hierarchy ownership exists. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF")
	FString StateBorderSDF8KOutputPath = TEXT("Saved/WorldMap/StateBorderSDF8K.png");

	/** Additional 4096x2048 state-only SDF output for resolution comparison. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF")
	FString StateBorderSDF4KOutputPath = TEXT("Saved/WorldMap/StateBorderSDF4K.png");

	/** Maximum distance stored in the 8K state SDF, in 8K texels. The generated 4K comparison uses half this value. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF", meta = (ClampMin = "1.0", ClampMax = "256.0"))
	float StateBorderSDF8KMaxDistancePx = 32.0f;

	/** Maximum stored boundary distance in source-map texels. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "1.0", ClampMax = "512.0"))
	float LocationBorderSDFMaxDistancePx = 64.0f;

	/** Per-axis tile size used by the bounded-memory distance transform. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "256", ClampMax = "4096"))
	int32 LocationBorderSDFTileSize = 2048;

	/** Find exact nearest distances to the final smoothed curves using a spatial index; disable to use the EDT baseline. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	bool bLocationBorderSDFUseExactSpatialIndex = true;

	/** SDF-only path simplification tolerance in source-map pixels; does not affect border meshes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.0", ClampMax = "8.0"))
	float LocationBorderSDFSimplificationTolerancePx = 0.375f;

	/** SDF-only spline smoothing passes; does not affect border meshes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0", ClampMax = "4"))
	int32 LocationBorderSDFSmoothingIterations = 3;

	/** SDF-only path waviness in source-map pixels; set to zero for a cleaner contour. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.0", ClampMax = "4.0"))
	float LocationBorderSDFWavinessPx = 2.0f;

	/** SDF only: when enabled, include explicit coast seeds in LocationBorderSDF and emit a separate CoastlineSDF.png. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	bool bLocationBorderSDFIncludeZeroBoundaries = false;

	/** Validate and report SDF inputs without generating the field. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	bool bLocationBorderSDFDryRun = false;

	/** Shared smoothed spline control paths keyed by adjacent region IDs; reusable for hierarchical borders. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FString LocationBorderPathsOutputPath = TEXT("Saved/WorldMap/LocationBorderPaths.csv");

	/** Smoothing passes for exported spline control points; shared junction endpoints remain fixed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0", ClampMax = "4"))
	int32 LocationBorderSmoothingIterations = 3;

	/** Strength of natural spline waviness in output pixels; zero disables it. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.0", ClampMax = "4.0"))
	float LocationBorderWaviness = 2.0f;

	/** Antialiased stroke radius in output pixels. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.5", ClampMax = "8.0"))
	float LocationBorderRadiusPixels = 1.5f;

	/** Exact packed RGB24 location-ID map. Assign the imported Saved/WorldMap/LocationIds.png data texture here. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	TObjectPtr<UTexture2D> LocationIdMapTexture;

	/** Imported full-resolution 16-bit LocationBorderSDF.png; supplied to surface material parameter LocationBorderSDF. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	TObjectPtr<UTexture2D> LocationBorderSDFTexture;

	/** Optional imported 8192x4096 experimental state-only SDF; exposed as material parameter StateBorderSDF8K. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF")
	TObjectPtr<UTexture2D> StateBorderSDF8KTexture;

	/** Runtime selected-entity boundary SDF dimensions. 4K (4096x2048) is the default test target. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF", meta = (ClampMin = "512", ClampMax = "8192"))
	int32 SelectedBoundarySDFWidth = 4096;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF", meta = (ClampMin = "256", ClampMax = "4096"))
	int32 SelectedBoundarySDFHeight = 2048;

	/** Saturation distance, in texels of the selected-boundary map. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF", meta = (ClampMin = "1.0", ClampMax = "512.0"))
	float SelectedBoundarySDFMaxDistancePx = 32.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF", meta = (ClampMin = "0.0", ClampMax = "32.0"))
	float SelectedBoundarySDFBorderWidthPx = 1.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations|SDF", meta = (ClampMin = "0.0", ClampMax = "8.0"))
	float SelectedBoundarySDFEdgeSoftnessPx = 0.5f;

	/** RGBA8 sidecar generated with the SDF; RG/BA store the adjacent LocationIDs as two little-endian uint16 values. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	TObjectPtr<UTexture2D> LocationBorderAdjacentIdsTexture;

	/** Imported lossless RGB24 SmoothedLocationIds.png used for selection fill after topology validation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	TObjectPtr<UTexture2D> SmoothedLocationIdMapTexture;

	/** Optional imported full-resolution 16-bit CoastlineSDF.png; supplied to surface material parameter LocationCoastlineSDF. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	TObjectPtr<UTexture2D> LocationCoastlineSDFTexture;

	/** Screen-space border width passed to the SDF material parameter LocationBorderScreenWidthPx. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.5", ClampMax = "12.0"))
	float LocationBorderScreenWidthPixels = 2.0f;

	/** Base outline width in source-map texels for the unsigned SDF material decoder. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.0", ClampMax = "32.0"))
	float LocationBorderWidthPx = 1.0f;

	/** Minimum material antialias/softness width in source-map texels. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.0", ClampMax = "8.0"))
	float LocationBorderEdgeSoftnessPx = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FLinearColor LocationSelectionColor = FLinearColor(0.95f, 0.50f, 0.08f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float LocationSelectionOpacity = 0.32f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FLinearColor LocationBorderColor = FLinearColor(0.055f, 0.065f, 0.085f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	FLinearColor SelectedLocationBorderColor = FLinearColor(1.0f, 0.68f, 0.12f, 1.0f);

	/** Material UVs: UV0=map, UV1.x=side and UV1.y=province-boundary flag, UV2=(adjacent LocationIDs), UV3=per-path 3x3 state lookup-cell center. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations")
	TObjectPtr<UMaterialInterface> LocationBorderMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "1", ClampMax = "255"))
	int32 LocationBorderStencilValue = 1;

	/** Extra lift above sampled terrain; border ribbon edges are sampled independently to follow slopes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.0", ClampMax = "5000.0"))
	float LocationBorderLiftCm = 20.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0", ClampMax = "10000"))
	int32 LocationBorderTranslucencySortPriority = 1000;

	/** Spline mesh sample spacing in centimeters. Smaller values follow curves more closely and use more memory. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "100.0", ClampMax = "10000.0"))
	float LocationBorderSampleSpacingCm = 1000.0f;

	/** Ribbon width in map pixels. Capped at 1.5 px to keep boundaries visually fine. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "0.5", ClampMax = "1.5"))
	float LocationBorderMeshWidthPixels = 1.5f;

	/** Visual width targets for hierarchy borders. The mesh ribbon remains at LocationBorderMeshWidthPixels; the material expands it with World Position Offset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "1.5", ClampMax = "8.0"))
	float ProvinceBorderWidthPixels = 2.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Locations", meta = (ClampMin = "1.5", ClampMax = "12.0"))
	float StateBorderWidthPixels = 4.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Display")
	EWorldMapColorSource ColorSource = EWorldMapColorSource::Satellite;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Display")
	TObjectPtr<UMaterialInterface> SurfaceMaterial;

	/** Which per-location numeric layer is sent to TerrainOverlayMode on the ground material. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "World Map|Display")
	EWorldMapTerrainOverlayMode TerrainOverlayMode = EWorldMapTerrainOverlayMode::None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Display")
	TObjectPtr<UMaterialInterface> WaterMaterial;

	/** Fill color for land whose StateID is 0. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Map|Display")
	FLinearColor UnownedTerritoryColor = FLinearColor(0.32f, 0.32f, 0.32f, 1.0f);

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "World Map")
	FString LastBuildMessage;

private:
	bool LoadLocationProfilesFromCsv(FString& OutError);

	TArray<FWorldMapLocationProfileCacheEntry> LocationProfileCacheByID;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationTerrainDataLookupTexture;

	UPROPERTY(VisibleAnywhere, Category = "World Map")
	TObjectPtr<USceneComponent> SceneRoot;

	UPROPERTY(VisibleAnywhere, Category = "World Map|Locations")
	int32 LocationGridWidth = 0;

	UPROPERTY(VisibleAnywhere, Category = "World Map|Locations")
	int32 LocationGridHeight = 0;

	UPROPERTY(VisibleAnywhere, Category = "World Map|Locations")
	int32 SourceMapWidth = 0;

	UPROPERTY(VisibleAnywhere, Category = "World Map|Locations")
	int32 SourceMapHeight = 0;

	/** True only if the generated SmoothedLocationsID preserves every ID and source adjacency. */
	UPROPERTY(VisibleAnywhere, Category = "World Map|Locations")
	bool bSmoothedLocationIdsTopologyValid = false;

	/** True when SmoothedLocationsID preserves all IDs and the land/water mask and is the active canonical location map. */
	UPROPERTY(VisibleAnywhere, Category = "World Map|Locations")
	bool bSmoothedLocationIdsCanonical = false;

	UPROPERTY()
	TArray<uint32> GeneratedLocationIds;

	UPROPERTY()
	TArray<int32> LocationProvinceIds;

	UPROPERTY()
	TArray<int32> LocationRegionIds;

	UPROPERTY()
	TArray<int32> LocationStateIds;

	/** Direct feudal owner of each location (a county or duchy demesne); zero means no title-level direct owner. */
	UPROPERTY()
	TArray<int32> LocationFeudalTitleIds;

	/** Duchy owner along the direct owner's liege chain; zero means no duchy-level owner. */
	UPROPERTY()
	TArray<int32> LocationDuchyTitleIds;

	/** County owner along the direct owner's liege chain; zero means no county-level owner. */
	UPROPERTY()
	TArray<int32> LocationCountyTitleIds;

	/** Generated settlement rank per location. Values match EWorldMapLocationRank. */
	UPROPERTY()
	TArray<uint8> LocationRankByID;

	/** One generated center per province. */
	UPROPERTY()
	TArray<uint8> LocationProvinceCenterByID;

	/** One generated capital per currently owned state. */
	UPROPERTY()
	TArray<uint8> LocationStateCapitalByID;
	UPROPERTY()
	TArray<FVector2D> LocationCenterUVByID;
	UPROPERTY()
	TArray<int64> LocationAreaByID;
	/** Packed static location-neighbor graph used to recompute state label paths after ownership changes. */
	UPROPERTY()
	TArray<FIntPoint> LocationAdjacencyEdges;
	/** Runtime reverse index from location IDs to their cells in the ownership raster. */
	UPROPERTY(Transient)
	TArray<int32> GridCellOffsetsByLocation;
	UPROPERTY(Transient)
	TArray<int32> GridCellIndicesByLocation;
	UPROPERTY()
	TArray<FWorldMapStateLabelData> StateLabelData;
	UPROPERTY()
	TArray<FWorldMapStateLabelPath> StateLabelPaths;
	/** Bumped when serialized label paths need regeneration using a new layout algorithm. */
	UPROPERTY()
	int32 StateLabelPathFormatVersion = 0;
	UPROPERTY(VisibleAnywhere, Category = "World Map|Labels")
	TObjectPtr<UProceduralMeshComponent> StateLabelMeshComponent;
	UPROPERTY(VisibleAnywhere, Category = "World Map|Labels")
	TObjectPtr<UProceduralMeshComponent> DuchyLabelMeshComponent;
	UPROPERTY(VisibleAnywhere, Category = "World Map|Labels")
	TObjectPtr<UProceduralMeshComponent> CountyLabelMeshComponent;
	UPROPERTY(VisibleAnywhere, Category = "World Map|Labels")
	TObjectPtr<UProceduralMeshComponent> StateLabelOutlineMeshComponent;
	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> StateLabelMaterialInstances;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationStateLookupTexture;

	/** Transient per-selection unsigned distance field; bound to material parameter SelectedBoundarySDF. */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> SelectedBoundarySDFTexture;
	TArray<FIntPoint> SelectedBoundarySDFActiveTiles;
	uint64 SelectedBoundarySDFRequestSerial = 0;
	bool bSelectedBoundarySDFReady = false;
	bool bSelectedBoundarySDFTextureInitialized = false;
	float SelectedBoundarySDFBuiltMaxDistancePx = 0.0f;

	/** Runtime-updated 16-bit global state-border SDF. The imported asset supplies the initial image. */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> RuntimeStateBorderSDF8KTexture;
	TSet<int32> PendingStateBorderSDFDirtyLocationIDs;
	bool bStateBorderSDFUpdateInFlight = false;

	/** Per-location owner color lookup. Sample by LocationID using the same 512x512 UV mapping. */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationStateColorLookupTexture;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationProvinceLookupTexture;
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationDuchyLookupTexture;
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationCountyLookupTexture;
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationDuchyColorLookupTexture;
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationCountyColorLookupTexture;

	/** Per-border-path owners. UV3.xy points at the path's state A/B pair. */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationBorderStateAMap;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LocationBorderStateBMap;

	int32 LocationBorderStateLookupWidth = 4096;
	int32 LocationBorderStateLookupHeight = 1;
	// Cached once from the border-path CSV; indexed by PathID, values are adjacent LocationIDs.
	TArray<FIntPoint> CachedBorderPathLocationPairs;
	/** Path IDs incident to each location, built once from the border-path CSV. */
	TArray<TArray<int32>> CachedBorderPathIDsByLocation;
	TArray<TArray<int32>> CachedLocationNeighbors;
	TArray<TSet<int32>> CachedLocationIDsByState;
	TSet<int32> PendingStateLabelCurveIDs;
	bool bStateLabelCurveBuildInFlight = false;
	uint64 StateLabelCurveGenerationSerial = 0;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> SurfaceMaterialInstances;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> BorderMaterialInstances;
	/** Discrete camera/map level sent as CameraZoom to border MIDs (0 Location, 1 Province, 2 State). */
	float CameraZoomLevel = 0.0f;

	// Persist the generated terrain height samples so runtime label geometry can
	// follow the same relief after loading a saved map (without rebuilding terrain).
	UPROPERTY()
	TArray<float> CachedTerrainHeights;

	UPROPERTY()
	int32 CachedTerrainSamplesX = 0;

	UPROPERTY()
	int32 CachedTerrainSamplesY = 0;

	UPROPERTY()
	float CachedTerrainMapHeightCm = 0.0f;

	UPROPERTY(VisibleAnywhere, Category = "World Map|Locations")
	int32 SelectedLocationID = 0;
	int32 SelectedProvinceID = 0;
	int32 SelectedStateID = 0;
	int32 SelectedDuchyID = 0;
	int32 SelectedCountyID = 0;
	EWorldMapSelectionMode SelectedMapEntityMode = EWorldMapSelectionMode::Location;
	EWorldMapSelectionMode MapModeSelection = EWorldMapSelectionMode::State;

	void ApplySelectionParameters(UMaterialInstanceDynamic* MaterialInstance) const;
	void RefreshLocationTerrainDataLookupTexture();
	void SetSelectedMapEntity(int32 LocationID, EWorldMapSelectionMode SelectionMode);
	void ApplyLocationOwnershipChanges(const TArray<int32>& LocationIDs, int32 StateID, int32 DirectTitleID, bool bAssignFeudalTitle);
	void RequestSelectedBoundarySDFRebuild(const TArray<int32>* DirtyLocationIDs = nullptr);
	void RequestRuntimeStateBorderSDFUpdate(const TArray<int32>& DirtyLocationIDs);
	void ScheduleRuntimeStateBorderSDFUpdate();
	void UploadRuntimeStateBorderSDFTiles(TArray<FIntPoint>&& TileCoordinates, TArray<uint16>&& PackedTileValues);
	void UploadSelectedBoundarySDF(TArray<uint16>&& PackedTileValues, TArray<FIntPoint>&& TileCoordinates,
		TArray<FIntPoint>&& AllActiveTileCoordinates, bool bPartialRefresh, uint64 RequestSerial, double RequestStartSeconds);
	void RefreshLocationStateLookupTexture(const TArray<int32>* ChangedLocationIDs = nullptr);
	void UpdateStateLabelAnchor(int32 StateID);
	void RequestAsyncStateLabelCurveRebuild(const TSet<int32>& DirtyStateIDs);
	void ScheduleAsyncStateLabelCurveRebuild();
	void ApplyAsyncStateLabelCurveResults(TArray<FWorldMapStateLabelCurveBuildResult>&& Results);
	void RebuildStateLabelRuntimeCaches();
	void RebuildStateLabelCurve(int32 StateID);
	void RebuildFeudalTitleLabelPaths(const TSet<int32>* DirtyDuchyTitleIDs = nullptr, const TSet<int32>* DirtyCountyTitleIDs = nullptr);
	void RebuildStateLabelMesh(const TSet<uint64>* DirtyLabelKeys = nullptr);
	TMap<uint64, FWorldMapLabelMeshEntityCache> LabelMeshGeometryCache;
	bool bLabelMeshGeometryCacheValid = false;
	void UpdateStateLabelVisibility();
	void RefreshLocationBorderStateLookupTextures(const TArray<int32>* ChangedLocationIDs = nullptr);
	bool BuildFromImages();
};



