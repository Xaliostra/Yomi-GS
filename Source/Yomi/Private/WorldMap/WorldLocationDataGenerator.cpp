// Copyright Epic Games, Inc. All Rights Reserved.

#include "WorldLocationDataGenerator.h"

#include "HAL/FileManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

#include <cmath>

namespace WorldLocationDataGenerator
{
	namespace
	{
		constexpr int32 ClimateClassCount = 31;
		constexpr int32 FoodClassCount = 8;
		constexpr int32 LifestyleClassCount = 4;
		constexpr int32 ResourceCount = 15;
		constexpr int32 BuildingMaterialCount = 7;
		constexpr double PlanetRadiusKm = 6371.0;
		constexpr double ResourceUnitsPerRichnessSquareKm = 1000.0;

		static const TCHAR* FoodNames[FoodClassCount] =
		{
			TEXT("Nothing"), TEXT("PaddyGrains"), TEXT("CoolSeasonGrains"), TEXT("WarmSeasonGrains"),
			TEXT("RootsTubers"), TEXT("Livestock"), TEXT("Fish"), TEXT("WildFoods")
		};

		static const TCHAR* LifestyleNames[LifestyleClassCount] =
		{
			TEXT("Uninhabited"), TEXT("Farming"), TEXT("Herding"), TEXT("Gathering")
		};

		static const TCHAR* ResourceNames[ResourceCount] =
		{
			TEXT("Iron"), TEXT("Copper"), TEXT("Gold"), TEXT("Silver"), TEXT("Tin"), TEXT("LeadZinc"),
			TEXT("Aluminium"), TEXT("Nickel"), TEXT("PlatinumChromium"), TEXT("Diamonds"), TEXT("Salt"),
			TEXT("Coal"), TEXT("OilGas"), TEXT("Peat"), TEXT("Wood")
		};

		static const TCHAR* BuildingMaterialNames[BuildingMaterialCount] =
		{
			TEXT("Limestone"), TEXT("Sandstone"), TEXT("Granite"), TEXT("VolcanicStone"),
			TEXT("Marble"), TEXT("Slate"), TEXT("Clay")
		};

		static const TCHAR* ResourceSuffixes[ResourceCount] =
		{
			TEXT("iron"), TEXT("copper"), TEXT("gold"), TEXT("silver"), TEXT("tin"), TEXT("lead-zinc"),
			TEXT("aluminium"), TEXT("nickel"), TEXT("platinum"), TEXT("diamonds"), TEXT("salt"),
			TEXT("coal"), TEXT("oil-gas"), TEXT("peat"), TEXT("wood")
		};

		static const TCHAR* BuildingMaterialSuffixes[BuildingMaterialCount] =
		{
			TEXT("limestone"), TEXT("sandstone"), TEXT("granite"), TEXT("volcanic"),
			TEXT("marble"), TEXT("slate"), TEXT("clay")
		};

		struct FLocationAccumulator
		{
			double LandAreaWeight = 0.0;
			double Population = 0.0;
			double TemperatureSum = 0.0;
			double PrecipitationSum = 0.0;
			double AriditySum = 0.0;
			double AridityWeight = 0.0;
			double SoilFertilitySum = 0.0;
			double MountainousnessSum = 0.0;
			double MountainousnessWeight = 0.0;
			double MinimumElevationKm = TNumericLimits<double>::Max();
			double MaximumElevationKm = -TNumericLimits<double>::Max();
			double RiverStrengthSum = 0.0;
			double RiverPixelWeight = 0.0;
			double RiverStrengthPeak = 0.0;
			double FarmlandRainSum = 0.0;
			double FarmlandWateredSum = 0.0;
			double GrowingSeasonRainSum = 0.0;
			double GrowingSeasonWateredSum = 0.0;
			double Climate[ClimateClassCount] = {};
			double Food[FoodClassCount] = {};
			double Lifestyle[LifestyleClassCount] = {};
			double ResourceRichness[ResourceCount] = {};
			double ResourcePresence[ResourceCount] = {};
			double BuildingRichness[BuildingMaterialCount] = {};
			double BuildingPresence[BuildingMaterialCount] = {};
		};

		static FString MakeMapPath(const FString& Directory, const FString& Prefix, const FString& Suffix)
		{
			return FPaths::Combine(Directory, Prefix + Suffix);
		}

		static bool DecodeGrayscale(const FString& Path, const int32 BitDepth, TArray64<uint8>& OutRaw, int32& OutWidth, int32& OutHeight, FString& OutError)
		{
			TArray64<uint8> Compressed;
			if (!FFileHelper::LoadFileToArray(Compressed, *Path))
			{
				OutError = FString::Printf(TEXT("Could not read %s"), *Path);
				return false;
			}

			IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
			const TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
			if (!Wrapper.IsValid() || !Wrapper->SetCompressed(Compressed.GetData(), Compressed.Num()))
			{
				OutError = FString::Printf(TEXT("Invalid PNG: %s"), *Path);
				return false;
			}

			OutWidth = Wrapper->GetWidth();
			OutHeight = Wrapper->GetHeight();
			if (!Wrapper->GetRaw(ERGBFormat::Gray, BitDepth, OutRaw))
			{
				OutError = FString::Printf(TEXT("Could not decode %d-bit grayscale PNG: %s"), BitDepth, *Path);
				return false;
			}
			const int64 BytesPerPixel = BitDepth / 8;
			if (OutRaw.Num() != static_cast<int64>(OutWidth) * OutHeight * BytesPerPixel)
			{
				OutError = FString::Printf(TEXT("Unexpected PNG dimensions or bit depth: %s"), *Path);
				return false;
			}
			return true;
		}

		static bool DecodeRgba8(const FString& Path, TArray64<uint8>& OutRaw, int32& OutWidth, int32& OutHeight, FString& OutError)
		{
			TArray64<uint8> Compressed;
			if (!FFileHelper::LoadFileToArray(Compressed, *Path))
			{
				OutError = FString::Printf(TEXT("Could not read %s"), *Path);
				return false;
			}
			IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
			const TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
			if (!Wrapper.IsValid() || !Wrapper->SetCompressed(Compressed.GetData(), Compressed.Num()))
			{
				OutError = FString::Printf(TEXT("Invalid PNG: %s"), *Path);
				return false;
			}
			OutWidth = Wrapper->GetWidth();
			OutHeight = Wrapper->GetHeight();
			if (!Wrapper->GetRaw(ERGBFormat::RGBA, 8, OutRaw) || OutRaw.Num() != static_cast<int64>(OutWidth) * OutHeight * 4)
			{
				OutError = FString::Printf(TEXT("Could not decode RGBA8 PNG: %s"), *Path);
				return false;
			}
			return true;
		}

		static int32 MapToGrid(const int32 Coordinate, const int32 MapSize, const int32 GridSize)
		{
			return FMath::Clamp(static_cast<int32>((static_cast<int64>(2 * Coordinate + 1) * GridSize) / (2ll * MapSize)), 0, GridSize - 1);
		}

		static bool AccumulateTerrainAndRivers(const TArray<uint32>& LocationIDs, const int32 GridWidth, const int32 GridHeight,
			const FString& PreferredHeightmapPath, const FString& FallbackHeightmapPath, const FString& RiverPath,
			const int32 SamplingStep, TArray<FLocationAccumulator>& Accumulators, int32& OutLoadedMapCount, FString& OutError)
		{
			const FString HeightmapPath = FPaths::FileExists(PreferredHeightmapPath) ? PreferredHeightmapPath : FallbackHeightmapPath;
			if (FPaths::FileExists(HeightmapPath))
			{
				TArray64<uint8> RawHeight;
				int32 Width = 0, Height = 0;
				if (!DecodeGrayscale(HeightmapPath, 16, RawHeight, Width, Height, OutError)) return false;
				if (Width < 2 || Height < 2) { OutError = FString::Printf(TEXT("Heightmap is too small: %s"), *HeightmapPath); return false; }
				const uint16* Heights = reinterpret_cast<const uint16*>(RawHeight.GetData());
				const bool bIsLandHeightmap = HeightmapPath == PreferredHeightmapPath;
				auto ReadHeightKm = [Heights, Width, bIsLandHeightmap](const int32 X, const int32 Y)
				{
					const double Encoded = static_cast<double>(Heights[static_cast<int64>(Y) * Width + X]) / 65535.0;
					return bIsLandHeightmap ? Encoded * 9.0 : -11.0 + Encoded * 20.0;
				};
				for (int32 Y = 0; Y < Height; Y += SamplingStep)
				{
					const int32 GridY = MapToGrid(Y, Height, GridHeight);
					const double Latitude = PI * (0.5 - (static_cast<double>(Y) + 0.5) / Height);
					const double DX = PlanetRadiusKm * (2.0 * PI / Width) * FMath::Max(0.05, FMath::Cos(Latitude));
					const double DY = PlanetRadiusKm * (PI / Height);
					for (int32 X = 0; X < Width; X += SamplingStep)
					{
						const int32 GridX = MapToGrid(X, Width, GridWidth);
						const uint32 ID = LocationIDs[static_cast<int64>(GridY) * GridWidth + GridX];
						if (ID == 0 || ID >= static_cast<uint32>(Accumulators.Num())) continue;
						const double Weight = FMath::Cos(Latitude);
						const double CenterHeight = ReadHeightKm(X, Y);
						const int32 XL = (X + Width - 1) % Width, XR = (X + 1) % Width;
						const int32 YU = FMath::Max(0, Y - 1), YD = FMath::Min(Height - 1, Y + 1);
						const int32 IdLeft = LocationIDs[static_cast<int64>(GridY) * GridWidth + MapToGrid(XL, Width, GridWidth)];
						const int32 IdRight = LocationIDs[static_cast<int64>(GridY) * GridWidth + MapToGrid(XR, Width, GridWidth)];
						const int32 IdUp = LocationIDs[static_cast<int64>(MapToGrid(YU, Height, GridHeight)) * GridWidth + GridX];
						const int32 IdDown = LocationIDs[static_cast<int64>(MapToGrid(YD, Height, GridHeight)) * GridWidth + GridX];
						const double Left = IdLeft > 0 ? ReadHeightKm(XL, Y) : CenterHeight;
						const double Right = IdRight > 0 ? ReadHeightKm(XR, Y) : CenterHeight;
						const double Up = IdUp > 0 ? ReadHeightKm(X, YU) : CenterHeight;
						const double Down = IdDown > 0 ? ReadHeightKm(X, YD) : CenterHeight;
						const double SlopeX = (Right - Left) / (2.0 * DX);
						const double SlopeY = (Down - Up) / (2.0 * DY);
						const double SlopeDegrees = FMath::RadiansToDegrees(FMath::Atan(FMath::Sqrt(SlopeX * SlopeX + SlopeY * SlopeY)));
						FLocationAccumulator& Acc = Accumulators[ID];
						Acc.MountainousnessSum += FMath::Clamp(SlopeDegrees / 35.0, 0.0, 1.0) * Weight;
						Acc.MountainousnessWeight += Weight;
						Acc.MinimumElevationKm = FMath::Min(Acc.MinimumElevationKm, CenterHeight);
						Acc.MaximumElevationKm = FMath::Max(Acc.MaximumElevationKm, CenterHeight);
					}
				}
				++OutLoadedMapCount;
			}

			if (FPaths::FileExists(RiverPath))
			{
				TArray64<uint8> RawRiver;
				int32 Width = 0, Height = 0;
				if (!DecodeRgba8(RiverPath, RawRiver, Width, Height, OutError)) return false;
				TArray<int32> GridXByX, GridYByY;
				GridXByX.SetNumUninitialized(Width);
				GridYByY.SetNumUninitialized(Height);
				for (int32 X = 0; X < Width; ++X) GridXByX[X] = MapToGrid(X, Width, GridWidth);
				for (int32 Y = 0; Y < Height; ++Y) GridYByY[Y] = MapToGrid(Y, Height, GridHeight);
				for (int32 Y = 0; Y < Height; ++Y)
				{
					const int32 GridY = GridYByY[Y];
					const double Latitude = PI * (0.5 - (static_cast<double>(Y) + 0.5) / Height);
					const double RowWeight = FMath::Cos(Latitude);
					for (int32 X = 0; X < Width; ++X)
					{
						const int32 GridX = GridXByX[X];
						const uint32 ID = LocationIDs[static_cast<int64>(GridY) * GridWidth + GridX];
						if (ID == 0 || ID >= static_cast<uint32>(Accumulators.Num())) continue;
						const int64 Pixel = (static_cast<int64>(Y) * Width + X) * 4;
						const uint8 Alpha = RawRiver[Pixel + 3];
						// Alpha is the river-flow signal. Transparent pixels are not rivers;
						// RGB is only the visualization color and must not affect strength.
						if (Alpha == 0) continue;
						const double Strength = static_cast<double>(Alpha) / 255.0;
						FLocationAccumulator& Acc = Accumulators[ID];
						Acc.RiverStrengthSum += Strength * RowWeight;
						Acc.RiverPixelWeight += RowWeight;
						Acc.RiverStrengthPeak = FMath::Max(Acc.RiverStrengthPeak, Strength);
					}
				}
				++OutLoadedMapCount;
			}
			return true;
		}

		template <typename TPixel, typename TCallback>
		static bool ProcessMap(const FString& Path, const int32 BitDepth, const TArray<uint32>& LocationIDs,
			const int32 GridWidth, const int32 GridHeight, const int32 SamplingStep,
			TCallback&& Callback, int32& OutLoadedMapCount, FString& OutError)
		{
			if (!FPaths::FileExists(Path)) return true;
			TArray64<uint8> Raw;
			int32 MapWidth = 0, MapHeight = 0;
			if (!DecodeGrayscale(Path, BitDepth, Raw, MapWidth, MapHeight, OutError)) return false;
			const TPixel* Pixels = reinterpret_cast<const TPixel*>(Raw.GetData());
			const double PixelAreaBaseKm2 = PlanetRadiusKm * PlanetRadiusKm * (2.0 * PI / MapWidth) * (PI / MapHeight);
			TArray<double> RowAreaWeights;
			RowAreaWeights.SetNumUninitialized(MapHeight);
			for (int32 Y = 0; Y < MapHeight; ++Y)
			{
				const double LatitudeRadians = PI * (0.5 - (static_cast<double>(Y) + 0.5) / MapHeight);
				RowAreaWeights[Y] = FMath::Max(0.0, FMath::Cos(LatitudeRadians));
			}
			for (int32 Y = 0; Y < MapHeight; Y += SamplingStep)
			{
				const int32 GridY = FMath::Min(GridHeight - 1, static_cast<int32>((static_cast<int64>(2 * Y + 1) * GridHeight) / (2ll * MapHeight)));
				const double RowWeight = RowAreaWeights[Y] * FMath::Min(SamplingStep, MapHeight - Y);
				for (int32 X = 0; X < MapWidth; X += SamplingStep)
				{
					const int32 GridX = FMath::Min(GridWidth - 1, static_cast<int32>((static_cast<int64>(2 * X + 1) * GridWidth) / (2ll * MapWidth)));
					const uint32 ID = LocationIDs[static_cast<int64>(GridY) * GridWidth + GridX];
					if (ID == 0) continue;
					const double RawAreaWeight = RowWeight * FMath::Min(SamplingStep, MapWidth - X);
					const double NormalizedAreaWeight = RawAreaWeight / (static_cast<double>(MapWidth) * MapHeight);
					Callback(ID, Pixels[static_cast<int64>(Y) * MapWidth + X], NormalizedAreaWeight, PixelAreaBaseKm2 * RawAreaWeight);
				}
			}
			++OutLoadedMapCount;
			return true;
		}

	}

	bool Generate(const TArray<uint32>& LocationIDs, const int32 GridWidth, const int32 GridHeight,
		const FString& DataDirectory, const FString& FilePrefix, const FString& TerrainSourceDirectory,
		const FString& LandHeightmapFile, const FString& HeightmapFile, const int32 SamplingStep,
		const double TargetTotalPopulation, const double PopulationDensityExponent,
		const FString& OutputCsvPath, int32& OutLoadedMapCount, FString& OutError)
	{
		OutError.Reset();
		OutLoadedMapCount = 0;
		const int64 PixelCount = static_cast<int64>(GridWidth) * GridHeight;
		if (GridWidth <= 0 || GridHeight <= 0 || LocationIDs.Num() != PixelCount)
		{
			OutError = TEXT("Location ID grid dimensions are invalid.");
			return false;
		}
		if (DataDirectory.IsEmpty())
		{
			OutError = TEXT("Set Location Data Directory to the folder containing the Orogen data maps.");
			return false;
		}
		const TCHAR* RequiredSuffixes[] =
		{
			TEXT("koppen-index-data.png"), TEXT("farmPeople-data.png"),
			TEXT("farmStaple-index-data.png"), TEXT("farmLife-index-data.png")
		};
		for (const TCHAR* Suffix : RequiredSuffixes)
		{
			const FString RequiredPath = MakeMapPath(DataDirectory, FilePrefix, Suffix);
			if (!FPaths::FileExists(RequiredPath))
			{
				OutError = FString::Printf(TEXT("Required location-data layer is missing: %s"), *RequiredPath);
				return false;
			}
		}
		int32 AvailableResourceMaps = 0;
		int32 AvailableBuildingMaps = 0;
		for (const TCHAR* Suffix : ResourceSuffixes)
			if (FPaths::FileExists(MakeMapPath(DataDirectory, FilePrefix, FString::Printf(TEXT("deposits-%s-data.png"), Suffix)))) ++AvailableResourceMaps;
		for (const TCHAR* Suffix : BuildingMaterialSuffixes)
			if (FPaths::FileExists(MakeMapPath(DataDirectory, FilePrefix, FString::Printf(TEXT("age-building-%s-data.png"), Suffix)))) ++AvailableBuildingMaps;
		if (AvailableResourceMaps == 0)
		{
			OutError = FString::Printf(TEXT("No deposits-*-data.png resource maps found in '%s' (prefix '%s'). Copy the Orogen export's -data maps into this folder or set Location Data Directory to the complete export folder."), *DataDirectory, *FilePrefix);
			return false;
		}
		if (AvailableBuildingMaps == 0)
		{
			OutError = FString::Printf(TEXT("No age-building-*-data.png material maps found in '%s' (prefix '%s'). Copy the Orogen export's -data maps into this folder or set Location Data Directory to the complete export folder."), *DataDirectory, *FilePrefix);
			return false;
		}

		const int32 Step = FMath::Clamp(SamplingStep, 1, 16);
		uint32 MaxLocationID = 0;
		for (const uint32 ID : LocationIDs) MaxLocationID = FMath::Max(MaxLocationID, ID);
		if (MaxLocationID == 0 || MaxLocationID > 80000)
		{
			OutError = FString::Printf(TEXT("Location ID raster has an invalid maximum ID (%u)."), MaxLocationID);
			return false;
		}

		TArray<FLocationAccumulator> Accumulators;
		Accumulators.SetNum(static_cast<int32>(MaxLocationID) + 1);
		auto Process8 = [&](const FString& Suffix, auto&& OnPixel)
		{
			const FString Path = MakeMapPath(DataDirectory, FilePrefix, Suffix);
			return ProcessMap<uint8>(Path, 8, LocationIDs, GridWidth, GridHeight, Step,
				[&](const uint32 ID, const uint8 Value, const double PixelWeight, const double)
			{
				if (ID < static_cast<uint32>(Accumulators.Num())) OnPixel(Accumulators[ID], Value, PixelWeight);
				}, OutLoadedMapCount, OutError);
		};

		auto Process16 = [&](const FString& Suffix, auto&& OnPixel)
		{
			const FString Path = MakeMapPath(DataDirectory, FilePrefix, Suffix);
			return ProcessMap<uint16>(Path, 16, LocationIDs, GridWidth, GridHeight, Step,
				[&](const uint32 ID, const uint16 Value, const double PixelWeight, const double PixelAreaBaseKm2)
			{
				if (ID < static_cast<uint32>(Accumulators.Num())) OnPixel(Accumulators[ID], Value, PixelWeight, PixelAreaBaseKm2);
				}, OutLoadedMapCount, OutError);
		};

		if (!Process8(TEXT("koppen-index-data.png"), [](FLocationAccumulator& Acc, const uint8 Value, const double Weight)
		{
			Acc.LandAreaWeight += Weight;
			if (Value < ClimateClassCount) Acc.Climate[Value] += Weight;
		})) return false;
		if (!Process16(TEXT("farmPeople-data.png"), [PopulationDensityExponent](FLocationAccumulator& Acc, const uint16 Value, const double AreaWeight, const double PixelAreaBaseKm2)
		{
			const double DensityPeoplePerKm2 = static_cast<double>(Value) / 65535.0 * 1000.0;
			Acc.Population += FMath::Pow(DensityPeoplePerKm2, PopulationDensityExponent) * PixelAreaBaseKm2;
		})) return false;
		if (!Process16(TEXT("temperature-year-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.TemperatureSum += (-60.0 + static_cast<double>(Value) / 65535.0 * 120.0) * Weight;
		})) return false;
		if (!Process16(TEXT("precip-year-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.PrecipitationSum += static_cast<double>(Value) / 65535.0 * 1000.0 * Weight;
		})) return false;
		if (!Process16(TEXT("aridity-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.AriditySum += static_cast<double>(Value) / 65535.0 * 5.0 * Weight;
			Acc.AridityWeight += Weight;
		})) return false;
		if (!Process16(TEXT("farmSoil-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.SoilFertilitySum += static_cast<double>(Value) / 65535.0 * Weight;
		})) return false;
		if (!Process16(TEXT("farmLand-rain-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.FarmlandRainSum += static_cast<double>(Value) / 65535.0 * Weight;
		})) return false;
		if (!Process16(TEXT("farmLand-watered-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.FarmlandWateredSum += static_cast<double>(Value) / 65535.0 * Weight;
		})) return false;
		if (!Process16(TEXT("farmSeason-rain-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.GrowingSeasonRainSum += static_cast<double>(Value) / 65535.0 * 12.0 * Weight;
		})) return false;
		if (!Process16(TEXT("farmSeason-watered-data.png"), [](FLocationAccumulator& Acc, const uint16 Value, const double Weight, const double)
		{
			Acc.GrowingSeasonWateredSum += static_cast<double>(Value) / 65535.0 * 12.0 * Weight;
		})) return false;
		if (!Process8(TEXT("farmStaple-index-data.png"), [](FLocationAccumulator& Acc, const uint8 Value, const double Weight)
		{
			if (Value < FoodClassCount) Acc.Food[Value] += Weight;
		})) return false;
		if (!Process8(TEXT("farmLife-index-data.png"), [](FLocationAccumulator& Acc, const uint8 Value, const double Weight)
		{
			if (Value < LifestyleClassCount) Acc.Lifestyle[Value] += Weight;
		})) return false;

		for (int32 ResourceIndex = 0; ResourceIndex < ResourceCount; ++ResourceIndex)
		{
			const FString Suffix = FString::Printf(TEXT("deposits-%s-data.png"), ResourceSuffixes[ResourceIndex]);
			if (!Process8(Suffix, [ResourceIndex](FLocationAccumulator& Acc, const uint8 Value, const double Weight)
			{
				const double Richness = static_cast<double>(Value) / 255.0;
				Acc.ResourceRichness[ResourceIndex] += Richness * Weight;
				if (Value >= 26) Acc.ResourcePresence[ResourceIndex] += Weight;
			})) return false;
		}

		for (int32 MaterialIndex = 0; MaterialIndex < BuildingMaterialCount; ++MaterialIndex)
		{
			const FString Suffix = FString::Printf(TEXT("age-building-%s-data.png"), BuildingMaterialSuffixes[MaterialIndex]);
			if (!Process8(Suffix, [MaterialIndex](FLocationAccumulator& Acc, const uint8 Value, const double Weight)
			{
				const double Richness = static_cast<double>(Value) / 255.0;
				Acc.BuildingRichness[MaterialIndex] += Richness * Weight;
				if (Value >= 26) Acc.BuildingPresence[MaterialIndex] += Weight;
			})) return false;
		}

		const FString PreferredHeightmapPath = FPaths::Combine(TerrainSourceDirectory, LandHeightmapFile);
		const FString FallbackHeightmapPath = FPaths::Combine(TerrainSourceDirectory, HeightmapFile);
		const FString RiverPath = MakeMapPath(DataDirectory, FilePrefix, TEXT("rivers.png"));
		if (!AccumulateTerrainAndRivers(LocationIDs, GridWidth, GridHeight, PreferredHeightmapPath,
			FallbackHeightmapPath, RiverPath, Step, Accumulators, OutLoadedMapCount, OutError)) return false;

		if (OutLoadedMapCount == 0)
		{
			OutError = FString::Printf(TEXT("No Orogen layers found in %s with prefix '%s'."), *DataDirectory, *FilePrefix);
			return false;
		}
		double UnnormalizedTotalPopulation = 0.0;
		for (int32 ID = 1; ID < Accumulators.Num(); ++ID) UnnormalizedTotalPopulation += Accumulators[ID].Population;
		const double PopulationNormalization = (TargetTotalPopulation > 0.0 && UnnormalizedTotalPopulation > 0.0)
			? TargetTotalPopulation / UnnormalizedTotalPopulation : 1.0;

		FString Csv = TEXT("ID,Area_km2,EstimatedPopulation_Preindustrial,DominantKoppenCode,TerrainTypeIndex,Mountainousness,IsMountainous,RiverStrength,HasRiver,TransportAccessibility,Temperature_C,Precipitation_mm_month,AridityIndex,SoilFertility,FarmPotential_Rain,FarmPotential_Watered,GrowingSeason_Rain_Months,GrowingSeason_Watered_Months,MaximumArableHectares");
		for (int32 Index = 1; Index < FoodClassCount; ++Index) Csv += FString::Printf(TEXT(",FoodShare_%s_pct"), FoodNames[Index]);
		for (int32 Index = 1; Index <= 4; ++Index) Csv += FString::Printf(TEXT(",MaximumCultivableHectares_%s"), FoodNames[Index]);
		for (int32 Index = 1; Index < LifestyleClassCount; ++Index) Csv += FString::Printf(TEXT(",LifestyleShare_%s_pct"), LifestyleNames[Index]);
		for (int32 Index = 0; Index < ResourceCount; ++Index)
		{
			Csv += FString::Printf(TEXT(",Resource_%s_Richness_pct,Resource_%s_Coverage_pct,Resource_%s_MaxExtractionUnits"), ResourceNames[Index], ResourceNames[Index], ResourceNames[Index]);
		}
		for (int32 Index = 0; Index < BuildingMaterialCount; ++Index)
		{
			Csv += FString::Printf(TEXT(",Building_%s_Richness_pct,Building_%s_Coverage_pct,Building_%s_MaxExtractionUnits"), BuildingMaterialNames[Index], BuildingMaterialNames[Index], BuildingMaterialNames[Index]);
		}
		Csv += TEXT("\n");
		Csv.Reserve(static_cast<int32>(FMath::Min<int64>(static_cast<int64>(Accumulators.Num()) * 900, MAX_int32)));

		for (int32 ID = 1; ID < Accumulators.Num(); ++ID)
		{
			const FLocationAccumulator& Acc = Accumulators[ID];
			int32 DominantClimate = 0;
			for (int32 ClimateCode = 1; ClimateCode < ClimateClassCount; ++ClimateCode)
				if (Acc.Climate[ClimateCode] > Acc.Climate[DominantClimate]) DominantClimate = ClimateCode;
			const double Denominator = Acc.LandAreaWeight;
			const double MeanSlopeScore = Acc.MountainousnessWeight > 0.0
				? FMath::Clamp(Acc.MountainousnessSum / Acc.MountainousnessWeight, 0.0, 1.0) : 0.0;
			const double ReliefScore = Acc.MaximumElevationKm > Acc.MinimumElevationKm
				? FMath::Clamp((Acc.MaximumElevationKm - Acc.MinimumElevationKm) / 2.5, 0.0, 1.0) : 0.0;
			const double Mountainousness = FMath::Clamp(MeanSlopeScore * 0.70 + ReliefScore * 0.30, 0.0, 1.0);
			const bool bIsMountainous = Mountainousness >= 0.35;
			const double MeanAridity = Acc.AridityWeight > 0.0 ? Acc.AriditySum / Acc.AridityWeight : 0.0;
			const double RiverMeanStrength = Acc.RiverPixelWeight > 0.0
				? FMath::Clamp(Acc.RiverStrengthSum / Acc.RiverPixelWeight, 0.0, 1.0) : 0.0;
			// Keep the representative level of the river network while retaining the
			// strongest channel crossing the location; a plain mean washed both classes out.
			const double RiverStrength = Acc.RiverPixelWeight > 0.0
				? FMath::Clamp(RiverMeanStrength * 0.25 + Acc.RiverStrengthPeak * 0.75, 0.0, 1.0) : 0.0;
			const bool bHasRiver = Acc.RiverPixelWeight > 0.0;
			EWorldMapTerrainType TerrainType = EWorldMapTerrainType::Plains;
			if (bIsMountainous) TerrainType = EWorldMapTerrainType::Mountains;
			else if (Mountainousness >= 0.12) TerrainType = EWorldMapTerrainType::Hills;
			else if (DominantClimate == 30) TerrainType = EWorldMapTerrainType::IceCap;
			else if (DominantClimate == 29) TerrainType = EWorldMapTerrainType::Tundra;
			else if (DominantClimate == 4 || DominantClimate == 5 || (Acc.AridityWeight > 0.0 && MeanAridity < 0.20)) TerrainType = EWorldMapTerrainType::Desert;
			// Raw mountainousness is intentionally a conservative 0..1 relief estimate;
			// remap it to make foothills and mountain belts materially affect travel.
			const double MountainPenalty = 30.0 * FMath::Pow(
				FMath::Clamp(Mountainousness / 0.35, 0.0, 1.0), 0.80);
			double TerrainAdjustment = 0.0;
			switch (TerrainType)
			{
			case EWorldMapTerrainType::Plains: TerrainAdjustment = 18.0; break;
			case EWorldMapTerrainType::Hills: TerrainAdjustment = 7.0; break;
			case EWorldMapTerrainType::Mountains: TerrainAdjustment = -8.0; break;
			case EWorldMapTerrainType::Desert: TerrainAdjustment = -8.0; break;
			case EWorldMapTerrainType::Tundra: TerrainAdjustment = -10.0; break;
			case EWorldMapTerrainType::IceCap: TerrainAdjustment = -22.0; break;
			default: break;
			}
			double ClimateAdjustment = 0.0;
			double ClimatePenalty = 0.0;
			if (DominantClimate >= 8 && DominantClimate <= 16) ClimateAdjustment = 7.0; // temperate C climates
			else if (DominantClimate >= 1 && DominantClimate <= 3) ClimateAdjustment = -3.0; // dense tropical vegetation/rain
			if (DominantClimate == 4 || DominantClimate == 5) ClimatePenalty = 12.0; // deserts
			else if (DominantClimate == 6 || DominantClimate == 7) ClimatePenalty = 6.0; // steppes
			if (Acc.AridityWeight > 0.0)
			{
				ClimatePenalty = FMath::Max(ClimatePenalty,
					FMath::Clamp((0.45 - MeanAridity) / 0.45, 0.0, 1.0) * 15.0);
			}
			if (DominantClimate >= 19 && DominantClimate <= 28) ClimatePenalty += 5.0; // cold continental/subarctic
			else if (DominantClimate == 29) ClimatePenalty += 15.0; // tundra
			else if (DominantClimate == 30) ClimatePenalty += 30.0; // ice cap

			// Rivers improve access as trade/navigation corridors. This is a scalar
			// location bonus; it does not yet account for crossing direction or bridges.
			const double RiverBonus = 24.0 * RiverStrength;
			const double TransportAccessibility = FMath::Clamp(
				50.0 + TerrainAdjustment + ClimateAdjustment - MountainPenalty - ClimatePenalty + RiverBonus, 0.0, 100.0);
			const double Population = FMath::Max(0.0, Acc.Population * PopulationNormalization);
			const double AreaSquareKm = Denominator * (4.0 * PI * PlanetRadiusKm * PlanetRadiusKm);
			const double RainFarmPotential = Denominator > 0.0 ? Acc.FarmlandRainSum / Denominator : 0.0;
			const double WateredFarmPotential = Denominator > 0.0 ? Acc.FarmlandWateredSum / Denominator : 0.0;
			const double MaxArableHectares = AreaSquareKm * 100.0 * FMath::Clamp(FMath::Max(RainFarmPotential, WateredFarmPotential), 0.0, 1.0);
			Csv += FString::Printf(TEXT("%d,%.3f,%.0f,%d,%d,%.4f,%d,%.4f,%d,%.2f,%.3f,%.3f,%.4f,%.4f,%.4f,%.4f,%.3f,%.3f,%.2f"),
			ID, AreaSquareKm, Population, DominantClimate, static_cast<int32>(TerrainType), Mountainousness,
			bIsMountainous ? 1 : 0, RiverStrength, bHasRiver ? 1 : 0, TransportAccessibility,
				Denominator > 0.0 ? Acc.TemperatureSum / Denominator : 0.0,
				Denominator > 0.0 ? Acc.PrecipitationSum / Denominator : 0.0,
				Denominator > 0.0 ? Acc.AriditySum / Denominator : 0.0,
				Denominator > 0.0 ? Acc.SoilFertilitySum / Denominator : 0.0,
				RainFarmPotential, WateredFarmPotential,
				Denominator > 0.0 ? Acc.GrowingSeasonRainSum / Denominator : 0.0,
				Denominator > 0.0 ? Acc.GrowingSeasonWateredSum / Denominator : 0.0,
				MaxArableHectares);
			for (int32 FoodIndex = 1; FoodIndex < FoodClassCount; ++FoodIndex)
				Csv += FString::Printf(TEXT(",%.3f"), Denominator > 0.0 ? Acc.Food[FoodIndex] / Denominator * 100.0 : 0.0);
			for (int32 FoodIndex = 1; FoodIndex <= 4; ++FoodIndex)
				Csv += FString::Printf(TEXT(",%.2f"), Denominator > 0.0 ? MaxArableHectares * Acc.Food[FoodIndex] / Denominator : 0.0);
			for (int32 LifestyleIndex = 1; LifestyleIndex < LifestyleClassCount; ++LifestyleIndex)
				Csv += FString::Printf(TEXT(",%.3f"), Denominator > 0.0 ? Acc.Lifestyle[LifestyleIndex] / Denominator * 100.0 : 0.0);
			for (int32 ResourceIndex = 0; ResourceIndex < ResourceCount; ++ResourceIndex)
			{
				const double MeanRichness = Denominator > 0.0 ? Acc.ResourceRichness[ResourceIndex] / Denominator : 0.0;
				Csv += FString::Printf(TEXT(",%.3f,%.3f,%.2f"), MeanRichness * 100.0,
					Denominator > 0.0 ? Acc.ResourcePresence[ResourceIndex] / Denominator * 100.0 : 0.0,
					AreaSquareKm * MeanRichness * ResourceUnitsPerRichnessSquareKm);
			}
			for (int32 MaterialIndex = 0; MaterialIndex < BuildingMaterialCount; ++MaterialIndex)
			{
				const double MeanRichness = Denominator > 0.0 ? Acc.BuildingRichness[MaterialIndex] / Denominator : 0.0;
				Csv += FString::Printf(TEXT(",%.3f,%.3f,%.2f"), MeanRichness * 100.0,
					Denominator > 0.0 ? Acc.BuildingPresence[MaterialIndex] / Denominator * 100.0 : 0.0,
					AreaSquareKm * MeanRichness * ResourceUnitsPerRichnessSquareKm);
			}
			Csv += TEXT("\n");
		}

		IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutputCsvPath), true);
		if (!FFileHelper::SaveStringToFile(Csv, *OutputCsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutError = FString::Printf(TEXT("Could not write per-location data CSV: %s"), *OutputCsvPath);
			return false;
		}
		return true;
	}

	bool LoadProfilesCsv(const FString& CsvPath, TArray<FWorldMapLocationProfileCacheEntry>& OutProfilesByID, FString& OutError)
	{
		OutError.Reset();
		OutProfilesByID.Reset();
		FString Csv;
		if (!FFileHelper::LoadFileToString(Csv, *CsvPath))
		{
			OutError = FString::Printf(TEXT("Could not read location profiles: %s"), *CsvPath);
			return false;
		}
		TArray<FString> Lines;
		Csv.ParseIntoArrayLines(Lines, false);
		if (Lines.Num() < 2)
		{
			OutError = TEXT("Location profiles CSV has no data rows. Generate Location Profiles again.");
			return false;
		}
		TArray<FString> Header;
		Lines[0].ParseIntoArray(Header, TEXT(","), false);
		TMap<FString, int32> ColumnByName;
		for (int32 Column = 0; Column < Header.Num(); ++Column) ColumnByName.Add(Header[Column], Column);
		auto ColumnIndex = [&](const FString& Name)
		{
			const int32* FoundIndex = ColumnByName.Find(Name);
			return FoundIndex ? *FoundIndex : INDEX_NONE;
		};
		const int32 IdColumn = ColumnIndex(TEXT("ID"));
		const int32 AreaColumn = ColumnIndex(TEXT("Area_km2"));
		const int32 PopulationColumn = ColumnIndex(TEXT("EstimatedPopulation_Preindustrial"));
		const int32 ArableColumn = ColumnIndex(TEXT("MaximumArableHectares"));
		const int32 TransportColumn = ColumnIndex(TEXT("TransportAccessibility"));
		if (IdColumn < 0 || AreaColumn < 0 || PopulationColumn < 0 || ArableColumn < 0)
		{
			OutError = TEXT("Location profiles CSV is from an older format. Run Generate Location Profiles again.");
			return false;
		}
		int32 MaxID = 0;
		for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
		{
			TArray<FString> Fields;
			Lines[LineIndex].ParseIntoArray(Fields, TEXT(","), false);
			if (Fields.IsValidIndex(IdColumn)) MaxID = FMath::Max(MaxID, FCString::Atoi(*Fields[IdColumn]));
		}
		if (MaxID <= 0 || MaxID > 80000)
		{
			OutError = TEXT("Location profiles CSV contains an invalid maximum location ID.");
			return false;
		}
		OutProfilesByID.SetNum(MaxID + 1);
		auto ReadFloat = [](const TArray<FString>& Fields, const int32 Index) -> float
		{
			return Fields.IsValidIndex(Index) ? FCString::Atof(*Fields[Index]) : 0.0f;
		};
		auto ReadInt = [](const TArray<FString>& Fields, const int32 Index) -> int32
		{
			return Fields.IsValidIndex(Index) ? FCString::Atoi(*Fields[Index]) : 0;
		};
		for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
		{
			TArray<FString> Fields;
			Lines[LineIndex].ParseIntoArray(Fields, TEXT(","), false);
			if (!Fields.IsValidIndex(IdColumn)) continue;
			const int32 ID = FCString::Atoi(*Fields[IdColumn]);
			if (ID <= 0 || !OutProfilesByID.IsValidIndex(ID)) continue;
			FWorldMapLocationProfileCacheEntry& Profile = OutProfilesByID[ID];
			Profile.AreaSquareKilometers = ReadFloat(Fields, AreaColumn);
			Profile.EstimatedPopulation = Fields.IsValidIndex(PopulationColumn) ? FCString::Atoi64(*Fields[PopulationColumn]) : 0;
			Profile.MaximumArableHectares = ReadFloat(Fields, ArableColumn);
			Profile.DominantKoppenCode = ReadInt(Fields, ColumnIndex(TEXT("DominantKoppenCode")));
			Profile.TerrainType = static_cast<EWorldMapTerrainType>(FMath::Clamp(
				ReadInt(Fields, ColumnIndex(TEXT("TerrainTypeIndex"))), 0, static_cast<int32>(EWorldMapTerrainType::IceCap)));
			Profile.Mountainousness = FMath::Clamp(ReadFloat(Fields, ColumnIndex(TEXT("Mountainousness"))), 0.0f, 1.0f);
			Profile.bIsMountainous = ReadInt(Fields, ColumnIndex(TEXT("IsMountainous"))) != 0;
			Profile.RiverStrength = FMath::Clamp(ReadFloat(Fields, ColumnIndex(TEXT("RiverStrength"))), 0.0f, 1.0f);
			Profile.bHasRiver = ReadInt(Fields, ColumnIndex(TEXT("HasRiver"))) != 0;
			Profile.TransportAccessibility = TransportColumn >= 0
				? FMath::Clamp(ReadFloat(Fields, TransportColumn), 0.0f, 100.0f) : 100.0f;
			for (int32 FoodIndex = 0; FoodIndex < 7; ++FoodIndex)
			{
				const int32 CategoryIndex = FoodIndex + 1;
				Profile.FoodSharePercent[FoodIndex] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("FoodShare_%s_pct"), FoodNames[CategoryIndex])));
				if (CategoryIndex <= 4)
					Profile.FoodMaximumHectares[CategoryIndex - 1] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("MaximumCultivableHectares_%s"), FoodNames[CategoryIndex])));
			}
			for (int32 ResourceIndex = 0; ResourceIndex < ResourceCount; ++ResourceIndex)
			{
				const FString Name = ResourceNames[ResourceIndex];
				Profile.ResourceRichnessPercent[ResourceIndex] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("Resource_%s_Richness_pct"), *Name)));
				Profile.ResourceCoveragePercent[ResourceIndex] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("Resource_%s_Coverage_pct"), *Name)));
				Profile.ResourceMaximumUnits[ResourceIndex] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("Resource_%s_MaxExtractionUnits"), *Name)));
			}
			for (int32 MaterialIndex = 0; MaterialIndex < BuildingMaterialCount; ++MaterialIndex)
			{
				const FString Name = BuildingMaterialNames[MaterialIndex];
				Profile.BuildingRichnessPercent[MaterialIndex] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("Building_%s_Richness_pct"), *Name)));
				Profile.BuildingCoveragePercent[MaterialIndex] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("Building_%s_Coverage_pct"), *Name)));
				Profile.BuildingMaximumUnits[MaterialIndex] = ReadFloat(Fields, ColumnIndex(FString::Printf(TEXT("Building_%s_MaxExtractionUnits"), *Name)));
			}
		}
		return true;
	}
}
