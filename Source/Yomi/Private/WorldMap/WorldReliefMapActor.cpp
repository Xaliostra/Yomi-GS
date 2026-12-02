// Copyright Epic Games, Inc. All Rights Reserved.

#include "WorldMap/WorldReliefMapActor.h"
#include "WorldMap/WorldLocationGenerator.h"
#include "WorldMap/WorldLocationDataGenerator.h"
#include "WorldMap/StateLabelPlacementSolver.h"
#include "WorldMap/WorldHierarchyGenerator.h"
#include "WorldMap/WorldBorderPipeline.h"
#include "Simulation/CharacterEntity.h"
#include "Components/SceneComponent.h"
#include "Components/MeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Components/WidgetComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/Font.h"
#include "Algo/Count.h"
#include "Algo/Reverse.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Async/Async.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ProceduralMeshComponent.h"
#include "Serialization/ArchiveCountMem.h"
#include "Modules/ModuleManager.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Components/StaticMeshComponent.h"
#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "MeshDescription.h"
#include "Misc/PackageName.h"
#include "StaticMeshAttributes.h"
#include "UObject/SavePackage.h"
#endif
#include <queue>
#include <vector>

namespace WorldMapPrivate
{
	static constexpr int32 StateLookupTextureSize = 512;
	static constexpr int32 StateLabelPathFormatVersion = 11;
	static constexpr uint32 StateLabelEntityKind = 0;
	static constexpr uint32 DuchyLabelEntityKind = 1;
	static constexpr uint32 CountyLabelEntityKind = 2;

	static FLinearColor MakeDefaultStateMapColor(const int32 StateID)
	{
		const float GoldenRatio = 0.61803398875f;
		const float Hue01 = FMath::Fmod(static_cast<float>(FMath::Max(1, StateID)) * GoldenRatio, 1.0f);
		const uint8 Hue = static_cast<uint8>(FMath::RoundToInt(Hue01 * 255.0f));
		return FLinearColor::MakeFromHSV8(Hue, 190, 230);
	}

	static FColor MakeDefaultFeudalTitleMapColor(const int32 TitleID, const bool bDuchy)
	{
		const double RankHueOffset = bDuchy ? 0.17 : 0.53;
		const double Hue01 = FMath::Fmod(static_cast<double>(FMath::Max(1, TitleID)) * 0.61803398875 + RankHueOffset, 1.0);
		const uint8 Hue = static_cast<uint8>(FMath::RoundToInt(Hue01 * 255.0));
		return FLinearColor::MakeFromHSV8(Hue, bDuchy ? 190 : 165, 225).ToFColor(false);
	}

	static uint64 MakeLabelMeshCacheKey(const int32 EntityID, const uint32 EntityKind)
	{
		return (static_cast<uint64>(EntityKind) << 32) | static_cast<uint32>(EntityID);
	}

	/** Uploads sparse ID-indexed lookup entries without allocating a full texture-sized staging buffer. */
	static bool UploadSparseLookupTexture(UTexture2D* Texture, const int32 TextureSize,
		const TArray<int32>& ChangedIDs, TFunctionRef<FColor(int32)> EncodeID)
	{
		if (!IsValid(Texture) || Texture->GetSizeX() != TextureSize || Texture->GetSizeY() != TextureSize || ChangedIDs.IsEmpty()) return false;
		TArray<int32> SortedIDs = ChangedIDs;
		SortedIDs.Sort();
		TArray<int32> UniqueIDs;
		UniqueIDs.Reserve(SortedIDs.Num());
		for (const int32 ID : SortedIDs)
			if (UniqueIDs.IsEmpty() || UniqueIDs.Last() != ID) UniqueIDs.Add(ID);
		SortedIDs = MoveTemp(UniqueIDs);

		struct FRun { int32 StartID; int32 Count; };
		TArray<FRun> Runs;
		for (int32 Index = 0; Index < SortedIDs.Num();)
		{
			const int32 StartID = SortedIDs[Index];
			if (StartID <= 0 || StartID >= TextureSize * TextureSize) { ++Index; continue; }
			int32 EndIndex = Index + 1;
			while (EndIndex < SortedIDs.Num() && SortedIDs[EndIndex] == SortedIDs[EndIndex - 1] + 1 &&
				SortedIDs[EndIndex] / TextureSize == StartID / TextureSize) ++EndIndex;
			Runs.Add({ StartID, EndIndex - Index });
			Index = EndIndex;
		}
		if (Runs.IsEmpty()) return false;

		int32 MaxRunWidth = 0;
		for (const FRun& Run : Runs) MaxRunWidth = FMath::Max(MaxRunWidth, Run.Count);
		FColor* Staging = static_cast<FColor*>(FMemory::Malloc(static_cast<SIZE_T>(MaxRunWidth) * Runs.Num() * sizeof(FColor)));
		FUpdateTextureRegion2D* Regions = static_cast<FUpdateTextureRegion2D*>(FMemory::Malloc(Runs.Num() * sizeof(FUpdateTextureRegion2D)));
		if (!Staging || !Regions)
		{
			if (Staging) FMemory::Free(Staging);
			if (Regions) FMemory::Free(Regions);
			return false;
		}

		for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
		{
			const FRun& Run = Runs[RunIndex];
			for (int32 Offset = 0; Offset < Run.Count; ++Offset)
				Staging[RunIndex * MaxRunWidth + Offset] = EncodeID(Run.StartID + Offset);
			Regions[RunIndex] = FUpdateTextureRegion2D(Run.StartID % TextureSize, Run.StartID / TextureSize,
				0, RunIndex, Run.Count, 1);
		}
		Texture->UpdateTextureRegions(0, static_cast<uint32>(Runs.Num()), Regions,
			static_cast<uint32>(MaxRunWidth * sizeof(FColor)), sizeof(FColor), reinterpret_cast<uint8*>(Staging),
			[](uint8* SourceData, const FUpdateTextureRegion2D* RegionData)
			{
				FMemory::Free(SourceData);
				FMemory::Free(const_cast<FUpdateTextureRegion2D*>(RegionData));
			});
		return true;
	}

	#if WITH_EDITOR
	static UStaticMesh* BakeNaniteTile(
		const FString& PackageFolder,
		const FString& AssetName,
		const TArray<FVector>& Vertices,
		const TArray<int32>& Triangles,
		const TArray<FVector>& Normals,
		const TArray<FVector2D>& UV0,
		const TArray<FVector2D>& UV1,
		const TArray<FColor>& Colors,
		const TArray<FProcMeshTangent>& Tangents,
		UMaterialInterface* Material,
		FString& OutError)
	{
		const FString CleanFolder = PackageFolder.TrimEnd();
		const FString PackageName = FPaths::Combine(CleanFolder, AssetName).Replace(TEXT("\\"), TEXT("/"));
		if (!FPackageName::IsValidLongPackageName(PackageName))
		{
			OutError = FString::Printf(TEXT("Invalid Nanite asset package path: %s"), *PackageName);
			return nullptr;
		}

		FMeshDescription MeshDescription;
		FStaticMeshAttributes Attributes(MeshDescription);
		Attributes.Register();
		TVertexAttributesRef<FVector3f> VertexPositions = Attributes.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector3f> VertexInstanceNormals = Attributes.GetVertexInstanceNormals();
		TVertexInstanceAttributesRef<FVector3f> VertexInstanceTangents = Attributes.GetVertexInstanceTangents();
		TVertexInstanceAttributesRef<float> BinormalSigns = Attributes.GetVertexInstanceBinormalSigns();
		TVertexInstanceAttributesRef<FVector4f> VertexInstanceColors = Attributes.GetVertexInstanceColors();
		TVertexInstanceAttributesRef<FVector2f> VertexInstanceUVs = Attributes.GetVertexInstanceUVs();
		TPolygonGroupAttributesRef<FName> PolygonGroupNames = Attributes.GetPolygonGroupMaterialSlotNames();
		VertexInstanceUVs.SetNumChannels(4);
		MeshDescription.ReserveNewVertices(Vertices.Num());
		MeshDescription.ReserveNewVertexInstances(Vertices.Num());
		MeshDescription.ReserveNewPolygons(Triangles.Num() / 3);
		MeshDescription.ReserveNewEdges(Triangles.Num());
		TArray<FVertexInstanceID> VertexInstances;
		VertexInstances.SetNumUninitialized(Vertices.Num());
		for (int32 VertexIndex = 0; VertexIndex < Vertices.Num(); ++VertexIndex)
		{
			const FVertexID VertexID = MeshDescription.CreateVertex();
			VertexPositions[VertexID] = FVector3f(Vertices[VertexIndex]);
			const FVertexInstanceID InstanceID = MeshDescription.CreateVertexInstance(VertexID);
			VertexInstances[VertexIndex] = InstanceID;
			VertexInstanceNormals[InstanceID] = FVector3f(Normals[VertexIndex]);
			VertexInstanceTangents[InstanceID] = FVector3f(Tangents[VertexIndex].TangentX);
			BinormalSigns[InstanceID] = Tangents[VertexIndex].bFlipTangentY ? -1.0f : 1.0f;
			VertexInstanceColors[InstanceID] = FVector4f(FLinearColor(Colors[VertexIndex]));
			VertexInstanceUVs.Set(InstanceID, 0, FVector2f(UV0[VertexIndex]));
			VertexInstanceUVs.Set(InstanceID, 1, FVector2f(UV1[VertexIndex]));
			VertexInstanceUVs.Set(InstanceID, 2, FVector2f::ZeroVector);
			VertexInstanceUVs.Set(InstanceID, 3, FVector2f::ZeroVector);
		}
		const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();
		PolygonGroupNames[PolygonGroupID] = Material ? Material->GetFName() : NAME_None;
		TArray<FVertexInstanceID> TriangleInstances;
		TriangleInstances.Reserve(3);
		for (int32 TriangleIndex = 0; TriangleIndex + 2 < Triangles.Num(); TriangleIndex += 3)
		{
			TriangleInstances.Reset(3);
			TriangleInstances.Add(VertexInstances[Triangles[TriangleIndex]]);
			TriangleInstances.Add(VertexInstances[Triangles[TriangleIndex + 1]]);
			TriangleInstances.Add(VertexInstances[Triangles[TriangleIndex + 2]]);
			MeshDescription.CreatePolygon(PolygonGroupID, TriangleInstances);
		}

		UPackage* Package = CreatePackage(*PackageName);
		if (!Package)
		{
			OutError = FString::Printf(TEXT("Could not create package %s"), *PackageName);
			return nullptr;
		}
		Package->FullyLoad();
		UStaticMesh* StaticMesh = FindObject<UStaticMesh>(Package, *AssetName);
		const bool bNewAsset = StaticMesh == nullptr;
		if (bNewAsset)
		{
			StaticMesh = NewObject<UStaticMesh>(Package, *AssetName, RF_Public | RF_Standalone);
		}
		if (!StaticMesh)
		{
			OutError = FString::Printf(TEXT("Could not create Static Mesh asset %s"), *PackageName);
			return nullptr;
		}

		if (Material)
		{
			if (StaticMesh->GetStaticMaterials().Num() == 0)
			{
				StaticMesh->GetStaticMaterials().Add(FStaticMaterial(Material));
			}
			else
			{
				StaticMesh->GetStaticMaterials()[0].MaterialInterface = Material;
			}
		}
		FMeshNaniteSettings NaniteSettings = StaticMesh->GetNaniteSettings();
		NaniteSettings.bEnabled = true;
		NaniteSettings.bLerpUVs = true;
		NaniteSettings.bExplicitTangents = true;
		StaticMesh->SetNaniteSettings(NaniteSettings);

		TArray<const FMeshDescription*> MeshDescriptions;
		MeshDescriptions.Add(&MeshDescription);
		UStaticMesh::FBuildMeshDescriptionsParams BuildParams;
		BuildParams.bMarkPackageDirty = true;
		BuildParams.bUseHashAsGuid = true;
		BuildParams.bBuildSimpleCollision = false;
		BuildParams.bCommitMeshDescription = true;
		BuildParams.bFastBuild = false; // Editor build path generates Nanite data from the committed source mesh.
		BuildParams.bAllowCpuAccess = false;
		if (!StaticMesh->BuildFromMeshDescriptions(MeshDescriptions, BuildParams) || !StaticMesh->HasValidNaniteData())
		{
			OutError = FString::Printf(TEXT("Nanite build failed for %s"), *PackageName);
			return nullptr;
		}
		StaticMesh->SetNaniteSettings(NaniteSettings);
		StaticMesh->MarkPackageDirty();
		if (bNewAsset)
		{
			FAssetRegistryModule::AssetCreated(StaticMesh);
		}

		const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.SaveFlags = SAVE_None;
		if (!UPackage::SavePackage(Package, StaticMesh, *Filename, SaveArgs))
		{
			OutError = FString::Printf(TEXT("Could not save generated Nanite mesh: %s"), *Filename);
			return nullptr;
		}
		return StaticMesh;
	}
	#endif

	struct FByteImage
	{
		int32 Width = 0;
		int32 Height = 0;
		TArray<FColor> Pixels;
	};

	struct FMaskImage
	{
		int32 Width = 0;
		int32 Height = 0;
		TArray<uint8> Pixels;
	};

	struct FHeightImage
	{
		int32 Width = 0;
		int32 Height = 0;
		TArray<uint16> Pixels;
	};

	static bool DecodePng(const FString& Path, const ERGBFormat Format, const int32 BitDepth, TArray64<uint8>& OutRaw, int32& OutWidth, int32& OutHeight, FString& OutError)
	{
		TArray64<uint8> Compressed;
		if (!FFileHelper::LoadFileToArray(Compressed, *Path))
		{
			OutError = FString::Printf(TEXT("Could not read %s"), *Path);
			return false;
		}

		IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
		TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
		if (!Wrapper.IsValid() || !Wrapper->SetCompressed(Compressed.GetData(), Compressed.Num()))
		{
			OutError = FString::Printf(TEXT("Invalid PNG: %s"), *Path);
			return false;
		}

		OutWidth = Wrapper->GetWidth();
		OutHeight = Wrapper->GetHeight();
		if (!Wrapper->GetRaw(Format, BitDepth, OutRaw))
		{
			OutError = FString::Printf(TEXT("Could not decode PNG pixels: %s"), *Path);
			return false;
		}
		return true;
	}

	static bool LoadHeight(const FString& Path, FHeightImage& Out, FString& OutError)
	{
		TArray64<uint8> Raw;
		if (!DecodePng(Path, ERGBFormat::Gray, 16, Raw, Out.Width, Out.Height, OutError)) return false;
		const int64 PixelCount = static_cast<int64>(Out.Width) * Out.Height;
		if (Raw.Num() != PixelCount * sizeof(uint16))
		{
			OutError = FString::Printf(TEXT("Expected 16-bit grayscale heightmap: %s"), *Path);
			return false;
		}
		Out.Pixels.SetNumUninitialized(PixelCount);
		FMemory::Memcpy(Out.Pixels.GetData(), Raw.GetData(), Raw.Num());
		return true;
	}

	static bool LoadColor(const FString& Path, FByteImage& Out, FString& OutError)
	{
		TArray64<uint8> Raw;
		if (!DecodePng(Path, ERGBFormat::RGBA, 8, Raw, Out.Width, Out.Height, OutError)) return false;
		const int64 PixelCount = static_cast<int64>(Out.Width) * Out.Height;
		if (Raw.Num() != PixelCount * 4)
		{
			OutError = FString::Printf(TEXT("Expected 8-bit RGBA image: %s"), *Path);
			return false;
		}
		Out.Pixels.SetNumUninitialized(PixelCount);
		const uint8* Bytes = Raw.GetData();
		for (int64 Index = 0; Index < PixelCount; ++Index)
		{
			Out.Pixels[Index] = FColor(Bytes[Index * 4], Bytes[Index * 4 + 1], Bytes[Index * 4 + 2], Bytes[Index * 4 + 3]);
		}
		return true;
	}

	static bool LoadMask(const FString& Path, FMaskImage& Out, FString& OutError)
	{
		TArray64<uint8> Raw;
		if (!DecodePng(Path, ERGBFormat::Gray, 8, Raw, Out.Width, Out.Height, OutError)) return false;
		const int64 PixelCount = static_cast<int64>(Out.Width) * Out.Height;
		if (Raw.Num() != PixelCount)
		{
			OutError = FString::Printf(TEXT("Expected 8-bit grayscale land mask: %s"), *Path);
			return false;
		}
		Out.Pixels.SetNumUninitialized(static_cast<int32>(PixelCount));
		FMemory::Memcpy(Out.Pixels.GetData(), Raw.GetData(), Raw.Num());
		return true;
	}

	static bool LoadSampledColor(const FString& Path, const int32 ExpectedWidth, const int32 ExpectedHeight,
		const int32 SamplesX, const int32 SamplesY, TArray<FColor>& OutPixels, FString& OutError)
	{
		TArray64<uint8> Raw;
		int32 Width = 0, Height = 0;
		if (!DecodePng(Path, ERGBFormat::RGBA, 8, Raw, Width, Height, OutError)) return false;
		if (Width != ExpectedWidth || Height != ExpectedHeight ||
			Raw.Num() != static_cast<int64>(Width) * Height * 4)
		{
			OutError = FString::Printf(TEXT("Color map dimensions/format do not match the %dx%d source: %s"), ExpectedWidth, ExpectedHeight, *Path);
			return false;
		}
		OutPixels.SetNumUninitialized(SamplesX * SamplesY);
		const uint8* Bytes = Raw.GetData();
		for (int32 Y = 0; Y < SamplesY; ++Y)
		{
			const int32 SourceY = FMath::RoundToInt(static_cast<double>(Y) * (Height - 1) / FMath::Max(1, SamplesY - 1));
			for (int32 X = 0; X < SamplesX; ++X)
			{
				const int32 SourceX = FMath::RoundToInt(static_cast<double>(X) * (Width - 1) / FMath::Max(1, SamplesX - 1));
				const int64 ByteIndex = (static_cast<int64>(SourceY) * Width + SourceX) * 4;
				OutPixels[Y * SamplesX + X] = FColor(Bytes[ByteIndex], Bytes[ByteIndex + 1], Bytes[ByteIndex + 2], Bytes[ByteIndex + 3]);
			}
		}
		return true;
	}

	static bool ParseCsvInteger(const TCHAR*& Cursor, int32& OutValue)
	{
		while (*Cursor == TEXT(' ') || *Cursor == TEXT('\t')) ++Cursor;
		int32 Sign = 1;
		if (*Cursor == TEXT('-')) { Sign = -1; ++Cursor; }
		if (*Cursor < TEXT('0') || *Cursor > TEXT('9')) return false;
		int64 Value = 0;
		while (*Cursor >= TEXT('0') && *Cursor <= TEXT('9'))
		{
			Value = Value * 10 + (*Cursor++ - TEXT('0'));
			if (Value > MAX_int32) return false;
		}
		if (*Cursor != TEXT(',')) return false;
		++Cursor;
		OutValue = static_cast<int32>(Value * Sign);
		return true;
	}

	static bool ParseCsvFloat(const TCHAR*& Cursor, double& OutValue, const bool bExpectComma)
	{
		while (*Cursor == TEXT(' ') || *Cursor == TEXT('\t')) ++Cursor;
		int32 Sign = 1;
		if (*Cursor == TEXT('-')) { Sign = -1; ++Cursor; }
		if (*Cursor < TEXT('0') || *Cursor > TEXT('9')) return false;
		double Value = 0.0;
		while (*Cursor >= TEXT('0') && *Cursor <= TEXT('9')) Value = Value * 10.0 + (*Cursor++ - TEXT('0'));
		if (*Cursor == TEXT('.'))
		{
			++Cursor;
			double Scale = 0.1;
			while (*Cursor >= TEXT('0') && *Cursor <= TEXT('9'))
			{
				Value += (*Cursor++ - TEXT('0')) * Scale;
				Scale *= 0.1;
			}
		}
		if (bExpectComma)
		{
			if (*Cursor != TEXT(',')) return false;
			++Cursor;
		}
		else
		{
			while (*Cursor == TEXT(' ') || *Cursor == TEXT('\t') || *Cursor == TEXT('\r')) ++Cursor;
			if (*Cursor != TEXT('\n') && *Cursor != TEXT('\0')) return false;
		}
		OutValue = Value * Sign;
		return true;
	}

	static FVector2d CatmullRom2D(const FVector2d& P0, const FVector2d& P1, const FVector2d& P2, const FVector2d& P3, const double T)
	{
		const double T2 = T * T;
		const double T3 = T2 * T;
		return (P1 * 2.0 + (P2 - P0) * T + (P0 * 2.0 - P1 * 5.0 + P2 * 4.0 - P3) * T2 + (-P0 + P1 * 3.0 - P2 * 3.0 + P3) * T3) * 0.5;
	}

	static bool SaveHeight16Png(const FString& Path, const TArray<uint16>& Pixels, const int32 Width, const int32 Height, FString& OutError)
	{
		IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
		TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
		const int64 RawSize = static_cast<int64>(Pixels.Num()) * sizeof(uint16);
		if (!Wrapper.IsValid() || !Wrapper->SetRaw(Pixels.GetData(), RawSize, Width, Height, ERGBFormat::Gray, 16))
		{
			OutError = TEXT("ImageWrapper could not encode the 16-bit river heightmap.");
			return false;
		}
		const TArray64<uint8> Compressed = Wrapper->GetCompressed(100);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
		if (!FFileHelper::SaveArrayToFile(Compressed, *Path))
		{
			OutError = FString::Printf(TEXT("Could not write river heightmap: %s"), *Path);
			return false;
		}
		return true;
	}

	static FColor ElevationColor(const float NormalizedHeight)
	{
		if (NormalizedHeight > 0.82f) return FColor(224, 220, 205);
		if (NormalizedHeight > 0.58f) return FColor(161, 146, 119);
		if (NormalizedHeight > 0.28f) return FColor(117, 133, 92);
		return FColor(128, 151, 102);
	}
}

AWorldReliefMapActor::AWorldReliefMapActor()
	: SceneRoot(CreateDefaultSubobject<USceneComponent>(TEXT("SceneRoot")))
{
	PrimaryActorTick.bCanEverTick = false;
	TownEstateDistribution.AristocracyPercent = 0.1f;
	TownEstateDistribution.PatriciatePercent = 0.2f;
	TownEstateDistribution.IntelligentsiaPercent = 0.8f;
	TownEstateDistribution.BurghersPercent = 8.0f;
	TownEstateDistribution.WorkersPercent = 25.0f;
	TownEstateDistribution.PeasantryPercent = 40.9f;
	TownEstateDistribution.SerfsPercent = 24.0f;
	TownEstateDistribution.ClergyPercent = 1.0f;
	CityEstateDistribution.AristocracyPercent = 0.5f;
	CityEstateDistribution.PatriciatePercent = 1.5f;
	CityEstateDistribution.IntelligentsiaPercent = 4.0f;
	CityEstateDistribution.BurghersPercent = 15.0f;
	CityEstateDistribution.WorkersPercent = 43.0f;
	CityEstateDistribution.PeasantryPercent = 10.0f;
	CityEstateDistribution.SerfsPercent = 23.0f;
	CityEstateDistribution.ClergyPercent = 3.0f;
	// Generated terrain and border meshes are static; keep their attachment root
	// static as well. Runtime text labels use their own movable components.
	SceneRoot->SetMobility(EComponentMobility::Static);
	SetRootComponent(SceneRoot);
	StateLabelMeshComponent = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("StateLabelGlyphMesh"));
	StateLabelMeshComponent->SetupAttachment(SceneRoot);
	StateLabelMeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	StateLabelMeshComponent->SetGenerateOverlapEvents(false);
	StateLabelMeshComponent->SetCastShadow(false);
	StateLabelMeshComponent->SetVisibility(true, true);
	StateLabelMeshComponent->SetHiddenInGame(false, true);
	StateLabelMeshComponent->SetRenderInMainPass(true);
	StateLabelMeshComponent->SetRenderInDepthPass(false);
	StateLabelMeshComponent->TranslucencySortPriority = 2002;
	DuchyLabelMeshComponent = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("DuchyLabelGlyphMesh"));
	DuchyLabelMeshComponent->SetupAttachment(SceneRoot);
	DuchyLabelMeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	DuchyLabelMeshComponent->SetGenerateOverlapEvents(false);
	DuchyLabelMeshComponent->SetCastShadow(false);
	DuchyLabelMeshComponent->SetVisibility(false, true);
	DuchyLabelMeshComponent->SetHiddenInGame(true, true);
	DuchyLabelMeshComponent->SetRenderInMainPass(true);
	DuchyLabelMeshComponent->SetRenderInDepthPass(false);
	DuchyLabelMeshComponent->TranslucencySortPriority = 2002;
	CountyLabelMeshComponent = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("CountyLabelGlyphMesh"));
	CountyLabelMeshComponent->SetupAttachment(SceneRoot);
	CountyLabelMeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	CountyLabelMeshComponent->SetGenerateOverlapEvents(false);
	CountyLabelMeshComponent->SetCastShadow(false);
	CountyLabelMeshComponent->SetVisibility(false, true);
	CountyLabelMeshComponent->SetHiddenInGame(true, true);
	CountyLabelMeshComponent->SetRenderInMainPass(true);
	CountyLabelMeshComponent->SetRenderInDepthPass(false);
	CountyLabelMeshComponent->TranslucencySortPriority = 2002;
	StateLabelOutlineMeshComponent = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("StateLabelOutlineGlyphMesh"));
	StateLabelOutlineMeshComponent->SetupAttachment(SceneRoot);
	StateLabelOutlineMeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	StateLabelOutlineMeshComponent->SetGenerateOverlapEvents(false);
	StateLabelOutlineMeshComponent->SetCastShadow(false);
	StateLabelOutlineMeshComponent->SetVisibility(false, true);
	StateLabelOutlineMeshComponent->SetHiddenInGame(true, true);
	StateLabelOutlineMeshComponent->SetRenderInMainPass(false);
	StateLabelOutlineMeshComponent->SetRenderInDepthPass(false);
	StateLabelOutlineMeshComponent->TranslucencySortPriority = 2001;
	SourceDataDirectory.Path = FPaths::Combine(FPaths::ProjectDir(), TEXT("SourceData"), TEXT("WorldMap"));
}

void AWorldReliefMapActor::BeginPlay()
{
	Super::BeginPlay();
	const double BeginPlayStartedAt = FPlatformTime::Seconds();
	double StageStartedAt = BeginPlayStartedAt;
	FString ProfileLoadError;
	if (!LoadLocationProfilesFromCsv(ProfileLoadError) && !ProfileLoadError.IsEmpty())
		UE_LOG(LogTemp, Warning, TEXT("Location profile data is unavailable: %s"), *ProfileLoadError);
	UE_LOG(LogTemp, Display, TEXT("World map startup: location profiles %.2f s (%d locations)."),
		FPlatformTime::Seconds() - StageStartedAt, LocationProfileCacheByID.Num());
	StageStartedAt = FPlatformTime::Seconds();
	// Old saved levels may still carry the former per-widget/per-text label
	// components after the renderer was switched to the batched glyph mesh.
	TArray<UWidgetComponent*> LegacyWidgetComponents;
	GetComponents<UWidgetComponent>(LegacyWidgetComponents);
	for (UWidgetComponent* LegacyWidget : LegacyWidgetComponents)
	{
		if (IsValid(LegacyWidget)) LegacyWidget->DestroyComponent();
	}
	TArray<UTextRenderComponent*> LegacyTextComponents;
	GetComponents<UTextRenderComponent>(LegacyTextComponents);
	for (UTextRenderComponent* LegacyText : LegacyTextComponents)
	{
		if (IsValid(LegacyText)) LegacyText->DestroyComponent();
	}
	if (!StateLabelFont) StateLabelFont = LoadObject<UFont>(nullptr, TEXT("/Engine/EngineFonts/RobotoDistanceField.RobotoDistanceField"));
	// Older saved levels can contain ownership IDs but no serialized per-island
	// paths, or paths from an obsolete renderer. Regenerate once for the new layout.
	if (LocationStateIds.Num() > 1 &&
		(StateLabelPaths.IsEmpty() || StateLabelPathFormatVersion < WorldMapPrivate::StateLabelPathFormatVersion))
	{
		UE_LOG(LogTemp, Display, TEXT("World map startup: rebuilding stale label paths (format %d -> %d)."),
			StateLabelPathFormatVersion, WorldMapPrivate::StateLabelPathFormatVersion);
		RebuildStateLabelData();
	}
	else
	{
		// Serialized label paths are enough to draw the startup mesh. The reverse
		// raster/neighbor indexes are only needed after ownership changes, so build
		// them lazily in that path instead of rescanning the full map on every Play.
		RebuildStateLabelMesh();
	}
	UE_LOG(LogTemp, Display, TEXT("World map startup: label paths/cache/meshes %.2f s (%d paths, %d raster cells)."),
		FPlatformTime::Seconds() - StageStartedAt, StateLabelPaths.Num(), GeneratedLocationIds.Num());
	StageStartedAt = FPlatformTime::Seconds();
	if (LocationStateIds.Num() > 1 || LocationProvinceIds.Num() > 1 || LocationFeudalTitleIds.Num() > 1) RefreshLocationStateLookupTexture();
	UE_LOG(LogTemp, Display, TEXT("World map startup: ownership lookup %.2f s."), FPlatformTime::Seconds() - StageStartedAt);
	StageStartedAt = FPlatformTime::Seconds();
	RefreshLocationBorderStateLookupTextures();
	UE_LOG(LogTemp, Display, TEXT("World map startup: border lookup textures %.2f s."), FPlatformTime::Seconds() - StageStartedAt);
	StageStartedAt = FPlatformTime::Seconds();
	SurfaceMaterialInstances.Reset();
	BorderMaterialInstances.Reset();
	TArray<UMeshComponent*> MeshComponents;
	GetComponents<UMeshComponent>(MeshComponents);
	for (UMeshComponent* Mesh : MeshComponents)
	{
		if (!IsValid(Mesh)) continue;
		if (Mesh == StateLabelMeshComponent || Mesh == DuchyLabelMeshComponent || Mesh == CountyLabelMeshComponent || Mesh == StateLabelOutlineMeshComponent) continue;
		UMaterialInterface* CurrentMaterial = Mesh->GetMaterial(0);
		if (!CurrentMaterial) continue;
		// Border and surface builders already create MIDs and bind the transient
		// lookup textures. Reuse those instances at BeginPlay instead of wrapping
		// them in another MID (MID_MID_...), which can break the material setup.
		UMaterialInstanceDynamic* MaterialInstance = Cast<UMaterialInstanceDynamic>(CurrentMaterial);
		if (!MaterialInstance)
		{
			MaterialInstance = UMaterialInstanceDynamic::Create(CurrentMaterial, Mesh);
			if (!MaterialInstance) continue;
			Mesh->SetMaterial(0, MaterialInstance);
		}
		ApplySelectionParameters(MaterialInstance);
		if (Mesh->GetFName().ToString().StartsWith(TEXT("LocationBorderMesh_")))
		{
			Mesh->SetRenderCustomDepth(true);
			Mesh->SetRenderInDepthPass(false);
			Mesh->TranslucencySortPriority = LocationBorderTranslucencySortPriority;
			Mesh->SetCustomDepthStencilValue(FMath::Clamp(LocationBorderStencilValue, 1, 255));
			BorderMaterialInstances.Add(MaterialInstance);
		}
		else
		{
			SurfaceMaterialInstances.Add(MaterialInstance);
		}
	}
	UpdateStateLabelVisibility();
	UE_LOG(LogTemp, Display, TEXT("World map startup: material setup %.2f s; actor BeginPlay total %.2f s."),
		FPlatformTime::Seconds() - StageStartedAt, FPlatformTime::Seconds() - BeginPlayStartedAt);
}

#if WITH_EDITOR
void AWorldReliefMapActor::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	Super::PostEditChangeChainProperty(PropertyChangedEvent);
	const FName MemberPropertyName = PropertyChangedEvent.GetMemberPropertyName();
	if (MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, StateEntities) ||
		MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, UnownedTerritoryColor))
	{
		RefreshLocationStateLookupTexture();
	}
	if (MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, StateEntities) ||
		MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, StateLabelFont) ||
		MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, bShowStateLabelDebugOverlay) ||
		MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, StateLabelTextColor) ||
		MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, StateLabelOutlineColor) ||
		MemberPropertyName == GET_MEMBER_NAME_CHECKED(AWorldReliefMapActor, StateLabelOutlineThickness))
	{
		RebuildStateLabelMesh();
	}
}
#endif

void AWorldReliefMapActor::ApplySelectionParameters(UMaterialInstanceDynamic* MaterialInstance) const
{
	if (!IsValid(MaterialInstance)) return;
	float MaterialSelectionMode = static_cast<float>(SelectedMapEntityMode);
	int32 MaterialSelectedProvinceID = SelectedProvinceID > 0 ? SelectedProvinceID : -1;
	int32 MaterialSelectedStateID = SelectedStateID > 0 ? SelectedStateID : -1;
	UTexture2D* ProvinceLookup = LocationProvinceLookupTexture;
	UTexture2D* StateLookup = LocationStateLookupTexture;
	if (SelectedMapEntityMode == EWorldMapSelectionMode::Duchy)
	{
		// Reuse the existing state-level material branch with a duchy lookup.
		MaterialSelectionMode = static_cast<float>(EWorldMapSelectionMode::State);
		MaterialSelectedStateID = SelectedDuchyID > 0 ? SelectedDuchyID : -1;
		StateLookup = LocationDuchyLookupTexture;
	}
	else if (SelectedMapEntityMode == EWorldMapSelectionMode::County)
	{
		// Reuse the existing province-level branch with a county lookup.
		MaterialSelectionMode = static_cast<float>(EWorldMapSelectionMode::Province);
		MaterialSelectedProvinceID = SelectedCountyID > 0 ? SelectedCountyID : -1;
		ProvinceLookup = LocationCountyLookupTexture;
	}
	MaterialInstance->SetScalarParameterValue(TEXT("SelectedLocationID"), static_cast<float>(SelectedLocationID > 0 ? SelectedLocationID : -1));
	MaterialInstance->SetScalarParameterValue(TEXT("SelectedProvinceID"), static_cast<float>(MaterialSelectedProvinceID));
	MaterialInstance->SetScalarParameterValue(TEXT("SelectedStateID"), static_cast<float>(MaterialSelectedStateID));
	MaterialInstance->SetScalarParameterValue(TEXT("SelectionMode"), MaterialSelectionMode);
	MaterialInstance->SetScalarParameterValue(TEXT("MapMode"), static_cast<float>(MapModeSelection));
	MaterialInstance->SetScalarParameterValue(TEXT("TerrainOverlayMode"), static_cast<float>(TerrainOverlayMode));
	MaterialInstance->SetTextureParameterValue(TEXT("LocationTerrainDataMap"), LocationTerrainDataLookupTexture);
	MaterialInstance->SetScalarParameterValue(TEXT("CameraZoom"), CameraZoomLevel);
	MaterialInstance->SetTextureParameterValue(TEXT("SelectedBoundarySDF"), SelectedBoundarySDFTexture);
	MaterialInstance->SetScalarParameterValue(TEXT("SelectedBoundarySDFMaxDistancePx"), FMath::Clamp(SelectedBoundarySDFMaxDistancePx, 1.0f, 512.0f));
	MaterialInstance->SetScalarParameterValue(TEXT("SelectedBoundarySDFBorderWidthPx"), FMath::Clamp(SelectedBoundarySDFBorderWidthPx, 0.0f, 32.0f));
	MaterialInstance->SetScalarParameterValue(TEXT("SelectedBoundarySDFEdgeSoftnessPx"), FMath::Clamp(SelectedBoundarySDFEdgeSoftnessPx, 0.0f, 8.0f));
	MaterialInstance->SetScalarParameterValue(TEXT("SelectedBoundarySDFEnabled"), bSelectedBoundarySDFReady ? 1.0f : 0.0f);
	MaterialInstance->SetVectorParameterValue(TEXT("LocationSelectionColor"), LocationSelectionColor);
	MaterialInstance->SetScalarParameterValue(TEXT("LocationSelectionOpacity"), FMath::Clamp(LocationSelectionOpacity, 0.0f, 1.0f));
	MaterialInstance->SetVectorParameterValue(TEXT("LocationBorderColor"), LocationBorderColor);
	MaterialInstance->SetVectorParameterValue(TEXT("SelectedLocationBorderColor"), SelectedLocationBorderColor);
	const float MapPixelSizeCm = WorldWidthCm / 16383.0f;
	MaterialInstance->SetScalarParameterValue(TEXT("MapPixelSizeCm"), MapPixelSizeCm);
	MaterialInstance->SetScalarParameterValue(TEXT("BorderMeshHalfWidthCm"), MapPixelSizeCm * FMath::Clamp(LocationBorderMeshWidthPixels, 0.5f, 1.5f) * 0.5f);
	MaterialInstance->SetScalarParameterValue(TEXT("ProvinceBorderHalfWidthCm"), MapPixelSizeCm * FMath::Max(LocationBorderMeshWidthPixels, ProvinceBorderWidthPixels) * 0.5f);
	MaterialInstance->SetScalarParameterValue(TEXT("StateBorderHalfWidthCm"), MapPixelSizeCm * FMath::Max(ProvinceBorderWidthPixels, StateBorderWidthPixels) * 0.5f);
	UTexture2D* IdMapTexture = LocationIdMapTexture;
	if (bSmoothedLocationIdsCanonical)
	{
		UTexture2D* SmoothedTexture = SmoothedLocationIdMapTexture;
		if (!SmoothedTexture)
			SmoothedTexture = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Materials/Textures/SmoothedLocationIds.SmoothedLocationIds"));
		if (SmoothedTexture) IdMapTexture = SmoothedTexture;
		else UE_LOG(LogTemp, Warning, TEXT("SmoothedLocationsID passed topology validation but its texture asset is not imported; selection fill will use the original ID texture until reimport."));
	}
	if (!IdMapTexture)
		IdMapTexture = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Materials/Textures/LocationIds.LocationIds"));
	if (IdMapTexture)
		MaterialInstance->SetTextureParameterValue(TEXT("LocationIdMap"), IdMapTexture);
	UTexture2D* BorderSDFTexture = LocationBorderSDFTexture;
	if (!BorderSDFTexture)
		BorderSDFTexture = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Materials/Textures/LocationBorderSDF.LocationBorderSDF"));
	MaterialInstance->SetTextureParameterValue(TEXT("LocationBorderSDF"), BorderSDFTexture);
	UTexture2D* StateBorderSDF8K = RuntimeStateBorderSDF8KTexture;
	if (!StateBorderSDF8K) StateBorderSDF8K = StateBorderSDF8KTexture;
	if (!StateBorderSDF8K)
		StateBorderSDF8K = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Materials/Textures/StateBorderSDF8K.StateBorderSDF8K"));
	MaterialInstance->SetTextureParameterValue(TEXT("StateBorderSDF8K"), StateBorderSDF8K);
	MaterialInstance->SetScalarParameterValue(TEXT("StateBorderSDF8KMaxDistancePx"), FMath::Clamp(StateBorderSDF8KMaxDistancePx, 1.0f, 256.0f));
	UTexture2D* AdjacentIdsTexture = LocationBorderAdjacentIdsTexture;
	if (!AdjacentIdsTexture)
		AdjacentIdsTexture = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Materials/Textures/LocationBorderAdjacentIds.LocationBorderAdjacentIds"));
	MaterialInstance->SetTextureParameterValue(TEXT("LocationBorderAdjacentIdsMap"), AdjacentIdsTexture);
	UTexture2D* CoastlineSDFTexture = LocationCoastlineSDFTexture;
	if (!CoastlineSDFTexture)
		CoastlineSDFTexture = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Materials/Textures/CoastlineSDF.CoastlineSDF"));
	MaterialInstance->SetTextureParameterValue(TEXT("LocationCoastlineSDF"), CoastlineSDFTexture);
	MaterialInstance->SetScalarParameterValue(TEXT("LocationBorderSDFMaxDistancePx"), FMath::Clamp(LocationBorderSDFMaxDistancePx, 1.0f, 512.0f));
	MaterialInstance->SetScalarParameterValue(TEXT("LocationBorderScreenWidthPx"), FMath::Clamp(LocationBorderScreenWidthPixels, 0.5f, 12.0f));
	MaterialInstance->SetScalarParameterValue(TEXT("LocationBorderWidthPx"), FMath::Clamp(LocationBorderWidthPx, 0.0f, 32.0f));
	MaterialInstance->SetScalarParameterValue(TEXT("LocationBorderEdgeSoftnessPx"), FMath::Clamp(LocationBorderEdgeSoftnessPx, 0.0f, 8.0f));
	MaterialInstance->SetTextureParameterValue(TEXT("LocationProvinceMap"), ProvinceLookup);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationStateMap"), StateLookup);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationDuchyMap"), LocationDuchyLookupTexture);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationCountyMap"), LocationCountyLookupTexture);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationStateColorMap"), LocationStateColorLookupTexture);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationDuchyColorMap"), LocationDuchyColorLookupTexture);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationCountyColorMap"), LocationCountyColorLookupTexture);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationBorderStateAMap"), LocationBorderStateAMap);
	MaterialInstance->SetTextureParameterValue(TEXT("LocationBorderStateBMap"), LocationBorderStateBMap);
}

void AWorldReliefMapActor::RefreshLocationStateLookupTexture(const TArray<int32>* ChangedLocationIDs)
{
	const double LookupStartSeconds = FPlatformTime::Seconds();
	if (LocationStateIds.IsEmpty() && LocationProvinceIds.IsEmpty() && LocationFeudalTitleIds.IsEmpty()) return;
	constexpr int32 TextureSize = WorldMapPrivate::StateLookupTextureSize;
	constexpr int32 MaxLookupID = TextureSize * TextureSize;
	bool bCreatedTexture = false;
	auto EnsureTexture = [&bCreatedTexture](TObjectPtr<UTexture2D>& Texture)
	{
		if (Texture) return true;
		Texture = UTexture2D::CreateTransient(TextureSize, TextureSize, PF_B8G8R8A8);
		if (!Texture) return false;
		Texture->SRGB = false;
		Texture->NeverStream = true;
		Texture->Filter = TF_Nearest;
		Texture->MipGenSettings = TMGS_NoMipmaps;
		bCreatedTexture = true;
		return true;
	};
	auto UploadFull = [MaxLookupID](UTexture2D* Texture, TFunctionRef<FColor(int32)> EncodeID)
	{
		if (!Texture) return;
		TArray<FColor> Pixels;
		Pixels.SetNumUninitialized(MaxLookupID);
		for (int32 ID = 0; ID < MaxLookupID; ++ID) Pixels[ID] = EncodeID(ID);
		FTexturePlatformData* PlatformData = Texture->GetPlatformData();
		if (!PlatformData || PlatformData->Mips.IsEmpty()) return;
		FTexture2DMipMap& Mip = PlatformData->Mips[0];
		void* BulkData = Mip.BulkData.Lock(LOCK_READ_WRITE);
		if (!BulkData) return;
		FMemory::Memcpy(BulkData, Pixels.GetData(), Pixels.Num() * sizeof(FColor));
		Mip.BulkData.Unlock();
		Texture->UpdateResource();
	};
	auto UpdateLookup = [&](const TArray<int32>& IDs, TObjectPtr<UTexture2D>& Texture, TFunctionRef<FColor(int32)> EncodeID)
	{
		if (IDs.IsEmpty() || !EnsureTexture(Texture)) return;
		if (ChangedLocationIDs && !bCreatedTexture && WorldMapPrivate::UploadSparseLookupTexture(Texture, TextureSize, *ChangedLocationIDs, EncodeID)) return;
		UploadFull(Texture, EncodeID);
	};
	auto EncodeID = [](const TArray<int32>& IDs, const int32 LocationID)
	{
		const uint32 Value = IDs.IsValidIndex(LocationID) ? static_cast<uint32>(FMath::Max(0, IDs[LocationID])) : 0;
		return FColor(static_cast<uint8>(Value & 0xff), static_cast<uint8>((Value >> 8) & 0xff),
			static_cast<uint8>((Value >> 16) & 0xff), 255);
	};
	UpdateLookup(LocationStateIds, LocationStateLookupTexture, [&EncodeID, this](const int32 ID) { return EncodeID(LocationStateIds, ID); });
	UpdateLookup(LocationProvinceIds, LocationProvinceLookupTexture, [&EncodeID, this](const int32 ID) { return EncodeID(LocationProvinceIds, ID); });
	UpdateLookup(LocationDuchyTitleIds, LocationDuchyLookupTexture, [&EncodeID, this](const int32 ID) { return EncodeID(LocationDuchyTitleIds, ID); });
	UpdateLookup(LocationCountyTitleIds, LocationCountyLookupTexture, [&EncodeID, this](const int32 ID) { return EncodeID(LocationCountyTitleIds, ID); });

	TMap<int32, FColor> ColorsByStateID;
	for (const FWorldMapStateEntity& StateEntity : StateEntities)
	{
		if (StateEntity.StateID <= 0) continue;
		FColor& Color = ColorsByStateID.FindOrAdd(StateEntity.StateID);
		Color = StateEntity.MapColor.ToFColor(false);
		Color.A = 255;
	}
	UpdateLookup(LocationStateIds, LocationStateColorLookupTexture, [this, &ColorsByStateID](const int32 ID)
	{
		const int32 StateID = LocationStateIds.IsValidIndex(ID) ? LocationStateIds[ID] : 0;
		const FColor* Color = StateID > 0 ? ColorsByStateID.Find(StateID) : nullptr;
		FColor Result = Color ? *Color : UnownedTerritoryColor.ToFColor(false);
		Result.A = 255;
		return Result;
	});
	UpdateLookup(LocationDuchyTitleIds, LocationDuchyColorLookupTexture, [this](const int32 ID)
	{
		const int32 TitleID = LocationDuchyTitleIds.IsValidIndex(ID) ? LocationDuchyTitleIds[ID] : 0;
		return TitleID > 0 ? WorldMapPrivate::MakeDefaultFeudalTitleMapColor(TitleID, true) : UnownedTerritoryColor.ToFColor(false);
	});
	UpdateLookup(LocationCountyTitleIds, LocationCountyColorLookupTexture, [this](const int32 ID)
	{
		const int32 TitleID = LocationCountyTitleIds.IsValidIndex(ID) ? LocationCountyTitleIds[ID] : 0;
		return TitleID > 0 ? WorldMapPrivate::MakeDefaultFeudalTitleMapColor(TitleID, false) : UnownedTerritoryColor.ToFColor(false);
	});

	// The textures retain identity during sparse edits, so existing MIDs need no rebinding.
	if (bCreatedTexture)
	{
		for (UMaterialInstanceDynamic* MID : SurfaceMaterialInstances) if (IsValid(MID)) ApplySelectionParameters(MID);
		for (UMaterialInstanceDynamic* MID : BorderMaterialInstances) if (IsValid(MID)) ApplySelectionParameters(MID);
	}
	UE_LOG(LogTemp, Display, TEXT("Location ownership lookups: %s update for %d locations in %.2f ms."),
		ChangedLocationIDs && !bCreatedTexture ? TEXT("sparse") : TEXT("full"),
		ChangedLocationIDs ? ChangedLocationIDs->Num() : FMath::Max(LocationStateIds.Num(), FMath::Max(LocationDuchyTitleIds.Num(), LocationCountyTitleIds.Num())),
		(FPlatformTime::Seconds() - LookupStartSeconds) * 1000.0);
}

void AWorldReliefMapActor::RefreshLocationBorderStateLookupTextures(const TArray<int32>* ChangedLocationIDs)
{
	const double BorderLookupStartSeconds = FPlatformTime::Seconds();
	if (CachedBorderPathLocationPairs.IsEmpty())
	{
		FString CsvPath = LocationBorderPathsOutputPath;
		if (FPaths::IsRelative(CsvPath)) CsvPath = FPaths::Combine(FPaths::ProjectDir(), CsvPath);
		FString Csv;
		if (!FFileHelper::LoadFileToString(Csv, *CsvPath))
		{
			LocationBorderStateAMap = nullptr;
			LocationBorderStateBMap = nullptr;
			UE_LOG(LogTemp, Warning, TEXT("Could not load border paths for the state-pair lookup: %s"), *CsvPath);
			return;
		}

		const TCHAR* Scan = *Csv;
		while (*Scan && *Scan != TEXT('\n')) ++Scan;
		if (*Scan == TEXT('\n')) ++Scan;
		int32 MaxPathID = 0;
		while (*Scan)
		{
			while (*Scan == TEXT('\r') || *Scan == TEXT('\n')) ++Scan;
			if (!*Scan) break;
			int32 PathID = 0, LocationA = 0, LocationB = 0;
			if (!WorldMapPrivate::ParseCsvInteger(Scan, PathID) || !WorldMapPrivate::ParseCsvInteger(Scan, LocationA) || !WorldMapPrivate::ParseCsvInteger(Scan, LocationB)) break;
			if (PathID > 0)
			{
				if (CachedBorderPathLocationPairs.Num() <= PathID) CachedBorderPathLocationPairs.SetNum(PathID + 1);
				CachedBorderPathLocationPairs[PathID] = FIntPoint(LocationA, LocationB);
				MaxPathID = FMath::Max(MaxPathID, PathID);
			}
			while (*Scan && *Scan != TEXT('\n')) ++Scan;
		}
		if (MaxPathID == 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("Border-path CSV contains no path records: %s"), *CsvPath);
			return;
		}
	}
	if (CachedBorderPathIDsByLocation.IsEmpty())
	{
		int32 MaxLocationID = LocationStateIds.Num() - 1;
		for (int32 PathID = 1; PathID < CachedBorderPathLocationPairs.Num(); ++PathID)
			MaxLocationID = FMath::Max(MaxLocationID, FMath::Max(CachedBorderPathLocationPairs[PathID].X, CachedBorderPathLocationPairs[PathID].Y));
		CachedBorderPathIDsByLocation.SetNum(MaxLocationID + 1);
		for (int32 PathID = 1; PathID < CachedBorderPathLocationPairs.Num(); ++PathID)
		{
			const FIntPoint& Pair = CachedBorderPathLocationPairs[PathID];
			if (CachedBorderPathIDsByLocation.IsValidIndex(Pair.X)) CachedBorderPathIDsByLocation[Pair.X].Add(PathID);
			if (CachedBorderPathIDsByLocation.IsValidIndex(Pair.Y) && Pair.Y != Pair.X) CachedBorderPathIDsByLocation[Pair.Y].Add(PathID);
		}
	}

	constexpr int32 MaxTextureAxis = 4096;
	constexpr int32 LookupCellSize = 3;
	LocationBorderStateLookupWidth = MaxTextureAxis;
	const int32 CellsPerRow = LocationBorderStateLookupWidth / LookupCellSize;
	const int64 RequiredEntries = CachedBorderPathLocationPairs.Num();
	const int64 RequiredRows = FMath::DivideAndRoundUp(RequiredEntries, static_cast<int64>(CellsPerRow));
	LocationBorderStateLookupHeight = static_cast<int32>(RequiredRows * LookupCellSize);
	if (LocationBorderStateLookupHeight > MaxTextureAxis)
	{
		UE_LOG(LogTemp, Error, TEXT("Border path count %d exceeds the 3x3 state-pair lookup texture capacity."), RequiredEntries - 1);
		return;
	}

	const bool bNeedFullUpload = !ChangedLocationIDs || !LocationBorderStateAMap || !LocationBorderStateBMap ||
		LocationBorderStateAMap->GetSizeX() != LocationBorderStateLookupWidth || LocationBorderStateAMap->GetSizeY() != LocationBorderStateLookupHeight ||
		LocationBorderStateBMap->GetSizeX() != LocationBorderStateLookupWidth || LocationBorderStateBMap->GetSizeY() != LocationBorderStateLookupHeight;
	TArray<int32> DirtyPathIDs;
	if (bNeedFullUpload)
	{
		DirtyPathIDs.Reserve(CachedBorderPathLocationPairs.Num());
		for (int32 PathID = 1; PathID < CachedBorderPathLocationPairs.Num(); ++PathID) DirtyPathIDs.Add(PathID);
	}
	else
	{
		TSet<int32> UniquePathIDs;
		for (const int32 LocationID : *ChangedLocationIDs)
			if (CachedBorderPathIDsByLocation.IsValidIndex(LocationID))
				for (const int32 PathID : CachedBorderPathIDsByLocation[LocationID]) UniquePathIDs.Add(PathID);
		DirtyPathIDs = UniquePathIDs.Array();
		DirtyPathIDs.Sort();
	}
	if (DirtyPathIDs.IsEmpty()) return;

	bool bCreatedTexture = false;
	auto UploadStateMap = [&](TObjectPtr<UTexture2D>& Texture, const bool bUseSideA)
	{
		if (!Texture || Texture->GetSizeX() != LocationBorderStateLookupWidth || Texture->GetSizeY() != LocationBorderStateLookupHeight)
		{
			Texture = UTexture2D::CreateTransient(LocationBorderStateLookupWidth, LocationBorderStateLookupHeight, PF_B8G8R8A8);
			if (!Texture) return;
			Texture->SRGB = false;
			Texture->NeverStream = true;
			Texture->Filter = TF_Nearest;
			Texture->MipGenSettings = TMGS_NoMipmaps;
			Texture->AddressX = TA_Clamp;
			Texture->AddressY = TA_Clamp;
			Texture->UpdateResource();
			bCreatedTexture = true;
		}
		Texture->SRGB = false;
		Texture->NeverStream = true;
		Texture->Filter = TF_Nearest;
		Texture->MipGenSettings = TMGS_NoMipmaps;
		Texture->AddressX = TA_Clamp;
		Texture->AddressY = TA_Clamp;

		struct FPathRun { int32 FirstPath; int32 Count; };
		TArray<FPathRun> Runs;
		if (bNeedFullUpload)
		{
			const int32 PixelCount = LocationBorderStateLookupWidth * LocationBorderStateLookupHeight;
			FColor* Pixels = static_cast<FColor*>(FMemory::Malloc(static_cast<SIZE_T>(PixelCount) * sizeof(FColor)));
			if (!Pixels) return;
			FMemory::Memset(Pixels, 0, static_cast<SIZE_T>(PixelCount) * sizeof(FColor));
			for (const int32 PathID : DirtyPathIDs)
			{
				if (!CachedBorderPathLocationPairs.IsValidIndex(PathID)) continue;
				const FIntPoint& Pair = CachedBorderPathLocationPairs[PathID];
				const int32 LocationID = bUseSideA ? Pair.X : Pair.Y;
				const int32 StateID = LocationStateIds.IsValidIndex(LocationID) ? FMath::Clamp(LocationStateIds[LocationID], 0, 0x00ffffff) : 0;
				const FColor EncodedState(static_cast<uint8>(StateID & 0xff), static_cast<uint8>((StateID >> 8) & 0xff), static_cast<uint8>((StateID >> 16) & 0xff), 255);
				const int32 CellX = PathID % CellsPerRow;
				const int32 CellY = PathID / CellsPerRow;
				for (int32 Y = 0; Y < LookupCellSize; ++Y)
					for (int32 X = 0; X < LookupCellSize; ++X)
						Pixels[(CellY * LookupCellSize + Y) * LocationBorderStateLookupWidth + CellX * LookupCellSize + X] = EncodedState;
			}
			FUpdateTextureRegion2D* Region = static_cast<FUpdateTextureRegion2D*>(FMemory::Malloc(sizeof(FUpdateTextureRegion2D)));
			if (!Region) { FMemory::Free(Pixels); return; }
			*Region = FUpdateTextureRegion2D(0, 0, 0, 0, LocationBorderStateLookupWidth, LocationBorderStateLookupHeight);
			Texture->UpdateTextureRegions(0, 1, Region, static_cast<uint32>(LocationBorderStateLookupWidth * sizeof(FColor)), sizeof(FColor),
				reinterpret_cast<uint8*>(Pixels), [](uint8* SourceData, const FUpdateTextureRegion2D* CompletedRegions)
				{
					FMemory::Free(SourceData);
					FMemory::Free(const_cast<FUpdateTextureRegion2D*>(CompletedRegions));
				});
			return;
		}

		for (int32 Index = 0; Index < DirtyPathIDs.Num();)
		{
			const int32 FirstPath = DirtyPathIDs[Index];
			const int32 Row = FirstPath / CellsPerRow;
			int32 RunEnd = Index + 1;
			while (RunEnd < DirtyPathIDs.Num() && DirtyPathIDs[RunEnd] == DirtyPathIDs[RunEnd - 1] + 1 && DirtyPathIDs[RunEnd] / CellsPerRow == Row) ++RunEnd;
			Runs.Add({ FirstPath, RunEnd - Index });
			Index = RunEnd;
		}
		if (Runs.IsEmpty()) return;
		int32 MaxRunPixelWidth = 0;
		for (const FPathRun& Run : Runs) MaxRunPixelWidth = FMath::Max(MaxRunPixelWidth, Run.Count * LookupCellSize);
		FColor* Staging = static_cast<FColor*>(FMemory::Malloc(static_cast<SIZE_T>(MaxRunPixelWidth) * Runs.Num() * LookupCellSize * sizeof(FColor)));
		FUpdateTextureRegion2D* Regions = static_cast<FUpdateTextureRegion2D*>(FMemory::Malloc(Runs.Num() * sizeof(FUpdateTextureRegion2D)));
		if (!Staging || !Regions)
		{
			if (Staging) FMemory::Free(Staging);
			if (Regions) FMemory::Free(Regions);
			return;
		}
		for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
		{
			const FPathRun& Run = Runs[RunIndex];
			const int32 FirstColumn = Run.FirstPath % CellsPerRow;
			const int32 Row = Run.FirstPath / CellsPerRow;
			const int32 RunWidth = Run.Count * LookupCellSize;
			Regions[RunIndex] = FUpdateTextureRegion2D(FirstColumn * LookupCellSize, Row * LookupCellSize, 0,
				RunIndex * LookupCellSize, RunWidth, LookupCellSize);
			for (int32 PathOffset = 0; PathOffset < Run.Count; ++PathOffset)
			{
				const int32 PathID = Run.FirstPath + PathOffset;
				if (!CachedBorderPathLocationPairs.IsValidIndex(PathID)) continue;
				const FIntPoint& Pair = CachedBorderPathLocationPairs[PathID];
				const int32 LocationID = bUseSideA ? Pair.X : Pair.Y;
				const int32 StateID = LocationStateIds.IsValidIndex(LocationID) ? FMath::Clamp(LocationStateIds[LocationID], 0, 0x00ffffff) : 0;
				const FColor EncodedState(static_cast<uint8>(StateID & 0xff), static_cast<uint8>((StateID >> 8) & 0xff), static_cast<uint8>((StateID >> 16) & 0xff), 255);
				for (int32 Y = 0; Y < LookupCellSize; ++Y)
					for (int32 X = 0; X < LookupCellSize; ++X)
						Staging[(RunIndex * LookupCellSize + Y) * MaxRunPixelWidth + PathOffset * LookupCellSize + X] = EncodedState;
			}
		}
		Texture->UpdateTextureRegions(0, static_cast<uint32>(Runs.Num()), Regions,
			static_cast<uint32>(MaxRunPixelWidth * sizeof(FColor)), sizeof(FColor), reinterpret_cast<uint8*>(Staging),
			[](uint8* SourceData, const FUpdateTextureRegion2D* CompletedRegions)
			{
				FMemory::Free(SourceData);
				FMemory::Free(const_cast<FUpdateTextureRegion2D*>(CompletedRegions));
			});
	};
	UploadStateMap(LocationBorderStateAMap, true);
	UploadStateMap(LocationBorderStateBMap, false);
	if (bCreatedTexture)
		for (UMaterialInstanceDynamic* MaterialInstance : BorderMaterialInstances)
			if (IsValid(MaterialInstance)) ApplySelectionParameters(MaterialInstance);
	UE_LOG(LogTemp, Display, TEXT("Border owner lookup: %s update for %d paths in %.2f ms."),
		bNeedFullUpload ? TEXT("full") : TEXT("sparse"), DirtyPathIDs.Num(),
		(FPlatformTime::Seconds() - BorderLookupStartSeconds) * 1000.0);
}

void AWorldReliefMapActor::ClearWorldMap()
{
	++StateLabelCurveGenerationSerial;
	PendingStateLabelCurveIDs.Reset();
	++SelectedBoundarySDFRequestSerial;
	bSelectedBoundarySDFReady = false;
	SelectedBoundarySDFTexture = nullptr;
	SelectedBoundarySDFActiveTiles.Reset();
	bSelectedBoundarySDFTextureInitialized = false;
	SelectedBoundarySDFBuiltMaxDistancePx = 0.0f;
	SurfaceMaterialInstances.Reset();
	BorderMaterialInstances.Reset();
	CachedTerrainHeights.Reset();
	CachedTerrainSamplesX = 0;
	CachedTerrainSamplesY = 0;
	CachedTerrainMapHeightCm = 0.0f;
	TArray<UProceduralMeshComponent*> Components;
	GetComponents<UProceduralMeshComponent>(Components);
	for (UProceduralMeshComponent* Component : Components)
	{
		if (!IsValid(Component)) continue;
		if (Component == StateLabelMeshComponent || Component == DuchyLabelMeshComponent || Component == CountyLabelMeshComponent || Component == StateLabelOutlineMeshComponent)
		{
			Component->ClearAllMeshSections();
			continue;
		}
		RemoveInstanceComponent(Component);
		Component->DestroyComponent();
	}
	TArray<UStaticMeshComponent*> StaticMeshComponents;
	GetComponents<UStaticMeshComponent>(StaticMeshComponents);
	for (UStaticMeshComponent* Component : StaticMeshComponents)
	{
		if (IsValid(Component) && Component->GetFName().ToString().StartsWith(TEXT("ReliefTile_")))
		{
			RemoveInstanceComponent(Component);
			Component->DestroyComponent();
		}
	}
	LastBuildMessage = TEXT("Generated terrain tiles cleared.");
}

void AWorldReliefMapActor::ClearLocationBorderMesh()
{
	Modify();
	TArray<UProceduralMeshComponent*> Components;
	GetComponents<UProceduralMeshComponent>(Components);
	for (UProceduralMeshComponent* Component : Components)
	{
		if (IsValid(Component) && Component->GetFName().ToString().StartsWith(TEXT("LocationBorderMesh_")))
		{
			RemoveInstanceComponent(Component);
			Component->DestroyComponent();
		}
	}
	BorderMaterialInstances.Reset();
	MarkPackageDirty();
}

void AWorldReliefMapActor::BuildLocationBorderMesh()
{
	if (CachedTerrainSamplesX < 2 || CachedTerrainSamplesY < 2 || CachedTerrainHeights.Num() != CachedTerrainSamplesX * CachedTerrainSamplesY)
	{
		LastBuildMessage = TEXT("Build the world map first so border splines can sample the generated terrain height.");
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}

	FString CsvPath = LocationBorderPathsOutputPath;
	if (FPaths::IsRelative(CsvPath)) CsvPath = FPaths::Combine(FPaths::ProjectDir(), CsvPath);
	FString Csv;
	if (!FFileHelper::LoadFileToString(Csv, *CsvPath))
	{
		LastBuildMessage = FString::Printf(TEXT("Could not read border spline paths: %s. Generate world locations first."), *CsvPath);
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}

	RefreshLocationBorderStateLookupTextures();
	Modify();
	ClearLocationBorderMesh();
	UMaterialInterface* BorderMaterial = LocationBorderMaterial;
	if (!BorderMaterial) BorderMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/Scene/M_LocationBorders.M_LocationBorders"));
	if (!BorderMaterial) BorderMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/Textures/M_LocationBorders.M_LocationBorders"));
	if (!BorderMaterial) BorderMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/Scene/M_Locations.M_Locations"));
	if (!BorderMaterial) BorderMaterial = SurfaceMaterial;
	if (!BorderMaterial)
		UE_LOG(LogTemp, Warning, TEXT("No location border material assigned; generated ribbons will use the engine default material."));

	struct FBorderSample
	{
		FVector Position = FVector::ZeroVector;
		FVector Normal = FVector::UpVector;
		FVector Tangent = FVector::ForwardVector;
		FVector2D UV = FVector2D::ZeroVector;
	};

	TArray<FVector> Vertices;
	TArray<int32> Triangles;
	TArray<FVector> Normals;
	TArray<FVector2D> UV0;
	TArray<FVector2D> UV1;
	TArray<FVector2D> UV2;
	TArray<FVector2D> UV3;
	TArray<FVector2D> EmptyUVs;
	TArray<FColor> Colors;
	TArray<FProcMeshTangent> Tangents;
	constexpr int32 MaxVerticesPerComponent = 60000;
	int32 ComponentCount = 0;
	int32 PathCount = 0;
	int64 CurveSampleCount = 0;
	TMap<FIntPoint, FVector2d> JunctionUVs;
	TMap<FIntPoint, int32> JunctionStateLookupPathIDs;
	TMap<FIntPoint, float> JunctionProvinceFlags;
	const float HalfWidthCm = WorldWidthCm / 16383.0f * FMath::Clamp(LocationBorderMeshWidthPixels, 0.5f, 1.5f) * 0.5f;
	// Keep a small but reliable clearance above the new land-heightmap relief,
	// even for maps that still carry the old serialized 2 cm setting.
	const float LiftCm = FMath::Max(20.0f, FMath::Clamp(LocationBorderLiftCm, 0.0f, 5000.0f));
	const double SampleSpacing = FMath::Max(100.0f, LocationBorderSampleSpacingCm);
	const double MapHeightCm = CachedTerrainMapHeightCm;

	auto FlushMeshChunk = [&]()
	{
		if (Triangles.IsEmpty()) return;
		const FString ComponentNameString = FString::Printf(TEXT("LocationBorderMesh_%03d"), ComponentCount);
		const FName UniqueName = MakeUniqueObjectName(this, UProceduralMeshComponent::StaticClass(), FName(*ComponentNameString));
		UProceduralMeshComponent* Mesh = NewObject<UProceduralMeshComponent>(this, UniqueName, RF_Transactional);
		if (!Mesh) return;
		AddInstanceComponent(Mesh);
		Mesh->SetupAttachment(SceneRoot);
		Mesh->SetMobility(EComponentMobility::Static);
		Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Mesh->SetCastShadow(false);
		Mesh->SetRenderCustomDepth(true);
		Mesh->SetRenderInDepthPass(false);
		Mesh->TranslucencySortPriority = LocationBorderTranslucencySortPriority;
		Mesh->SetCustomDepthStencilValue(FMath::Clamp(LocationBorderStencilValue, 1, 255));
		Mesh->bUseAsyncCooking = false;
		Mesh->RegisterComponent();
		Mesh->CreateMeshSection(0, Vertices, Triangles, Normals, UV0, UV1, UV2, UV3, Colors, Tangents, false);
		if (BorderMaterial)
		{
			UMaterialInstanceDynamic* MaterialInstance = UMaterialInstanceDynamic::Create(BorderMaterial, Mesh);
			ApplySelectionParameters(MaterialInstance);
			Mesh->SetMaterial(0, MaterialInstance);
			BorderMaterialInstances.Add(MaterialInstance);
		}
		++ComponentCount;
		Vertices.Reset(); Triangles.Reset(); Normals.Reset(); UV0.Reset(); UV1.Reset(); UV2.Reset(); UV3.Reset(); Colors.Reset(); Tangents.Reset();
	};

	auto SampleHeightAtUV = [&](const double U, const double V)
	{
		const double X = FMath::Clamp(U, 0.0, 1.0) * (CachedTerrainSamplesX - 1);
		const double Y = FMath::Clamp(V, 0.0, 1.0) * (CachedTerrainSamplesY - 1);
		const int32 X0 = FMath::FloorToInt(X), Y0 = FMath::FloorToInt(Y);
		const int32 X1 = FMath::Min(X0 + 1, CachedTerrainSamplesX - 1), Y1 = FMath::Min(Y0 + 1, CachedTerrainSamplesY - 1);
		const double TX = X - X0, TY = Y - Y0;
		const float H00 = CachedTerrainHeights[Y0 * CachedTerrainSamplesX + X0];
		const float H10 = CachedTerrainHeights[Y0 * CachedTerrainSamplesX + X1];
		const float H01 = CachedTerrainHeights[Y1 * CachedTerrainSamplesX + X0];
		const float H11 = CachedTerrainHeights[Y1 * CachedTerrainSamplesX + X1];
		// Match the terrain's actual A-B-C / B-D-C triangle split instead of
		// bilinear interpolation, which places the ribbon slightly above/below the
		// rendered facets and causes depth flicker along long border runs.
		if (TX + TY <= 1.0)
			return static_cast<float>(H00 + TX * (H10 - H00) + TY * (H01 - H00));
		return static_cast<float>(H10 * (1.0 - TY) + H11 * (TX + TY - 1.0) + H01 * (1.0 - TX));
	};

	auto MakeBorderSample = [&](const FVector2d& InUV, const FVector2d& InTangent)
	{
		FBorderSample Sample;
		const double U = FMath::Clamp(InUV.X, 0.0, 1.0);
		const double V = FMath::Clamp(InUV.Y, 0.0, 1.0);
		const double DU = 1.0 / (CachedTerrainSamplesX - 1);
		const double DV = 1.0 / (CachedTerrainSamplesY - 1);
		const double Dhdx = (SampleHeightAtUV(U + DU, V) - SampleHeightAtUV(U - DU, V)) / FMath::Max(1.0, 2.0 * DU * WorldWidthCm);
		const double Dhdy = (SampleHeightAtUV(U, V - DV) - SampleHeightAtUV(U, V + DV)) / FMath::Max(1.0, 2.0 * DV * MapHeightCm);
		const FVector SurfaceNormal = FVector(-Dhdx, -Dhdy, 1.0).GetSafeNormal();
		Sample.Normal = -SurfaceNormal;
		Sample.Tangent = FVector(InTangent.X * WorldWidthCm, -InTangent.Y * MapHeightCm, 0.0).GetSafeNormal();
		if (Sample.Tangent.IsNearlyZero()) Sample.Tangent = FVector::ForwardVector;
		Sample.Position = FVector((U - 0.5) * WorldWidthCm, (0.5 - V) * MapHeightCm, SampleHeightAtUV(U, V)) + SurfaceNormal * LiftCm;
		Sample.UV = FVector2D(U, V);
		return Sample;
	};

	auto ResolveStateID = [&](const int32 LocationID)
	{
		return LocationStateIds.IsValidIndex(LocationID) ? LocationStateIds[LocationID] : 0;
	};
	auto ResolveProvinceID = [&](const int32 LocationID)
	{
		return LocationProvinceIds.IsValidIndex(LocationID) ? LocationProvinceIds[LocationID] : 0;
	};
	auto IsProvinceBoundary = [&](const int32 LocationA, const int32 LocationB)
	{
		const int32 ProvinceA = ResolveProvinceID(LocationA);
		const int32 ProvinceB = ResolveProvinceID(LocationB);
		return ProvinceA > 0 && ProvinceB > 0 && ProvinceA != ProvinceB;
	};

	auto GetStatePairLookupUV = [&](const int32 PathID)
	{
		constexpr int32 LookupCellSize = 3;
		const int32 CellsPerRow = LocationBorderStateLookupWidth / LookupCellSize;
		const int32 CellX = PathID % CellsPerRow;
		const int32 CellY = PathID / CellsPerRow;
		return FVector2D(
			(CellX * LookupCellSize + 1.5) / LocationBorderStateLookupWidth,
			(CellY * LookupCellSize + 1.5) / LocationBorderStateLookupHeight);
	};

	auto AddPair = [&](const FBorderSample& Sample, const int32 RegionA, const int32 RegionB, const int32 PathID)
	{
		const FVector Side(-Sample.Tangent.Y, Sample.Tangent.X, 0.0f);
		const FVector2d SideUV(Side.X * HalfWidthCm / WorldWidthCm, -Side.Y * HalfWidthCm / MapHeightCm);
		// Each ribbon edge gets its own terrain sample. Offsetting only X/Y from
		// the center sample made the downhill edge cut through steeper new relief.
		const FVector2d LeftUV = Sample.UV + SideUV;
		const FVector2d RightUV = Sample.UV - SideUV;
		FVector LeftPosition = Sample.Position + Side * HalfWidthCm;
		FVector RightPosition = Sample.Position - Side * HalfWidthCm;
		LeftPosition.Z = SampleHeightAtUV(LeftUV.X, LeftUV.Y) + LiftCm;
		RightPosition.Z = SampleHeightAtUV(RightUV.X, RightUV.Y) + LiftCm;
		Vertices.Add(LeftPosition);
		Vertices.Add(RightPosition);
		Normals.Add(Sample.Normal); Normals.Add(Sample.Normal);
		UV0.Add(LeftUV); UV0.Add(RightUV);
		// UV1.x carries the ribbon side; UV1.y is a static province-boundary flag.
		// A flag of 1 means the adjacent locations belong to different provinces.
		// Keep vertex alpha opaque so translucent materials do not cut the ribbon.
		const float ProvinceBoundaryFlag = IsProvinceBoundary(RegionA, RegionB) ? 1.0f : 0.0f;
		UV1.Add(FVector2D(-1.0, ProvinceBoundaryFlag)); UV1.Add(FVector2D(1.0, ProvinceBoundaryFlag));
		// All four vertices of each ribbon quad receive one exact, non-interpolated ID pair.
		UV2.Add(FVector2D(static_cast<float>(RegionA), static_cast<float>(RegionB)));
		UV2.Add(FVector2D(static_cast<float>(RegionA), static_cast<float>(RegionB)));
		// Each path's UV3 points to the center texel of its replicated 3x3 state-pair cell.
		const FVector2D StatePairLookupUV = GetStatePairLookupUV(PathID);
		UV3.Add(StatePairLookupUV); UV3.Add(StatePairLookupUV);
		Colors.Add(FColor(12, 16, 20, 255)); Colors.Add(FColor(12, 16, 20, 255));
		Tangents.Emplace(Sample.Tangent, false); Tangents.Emplace(Sample.Tangent, false);
	};

	auto EmitPath = [&](const TArray<FVector2d>& ControlUVs, const int32 RegionA, const int32 RegionB, const int32 PathID)
	{
		if (ControlUVs.Num() < 2) return;
		TArray<FVector2d> CurveUVs;
		CurveUVs.Reserve(ControlUVs.Num() * 2);
		for (int32 Segment = 0; Segment + 1 < ControlUVs.Num(); ++Segment)
		{
			const FVector2d& P1 = ControlUVs[Segment];
			const FVector2d& P2 = ControlUVs[Segment + 1];
			const double WorldSegmentLength = FVector2d((P2.X - P1.X) * WorldWidthCm, (P2.Y - P1.Y) * MapHeightCm).Size();
			const int32 Steps = FMath::Clamp(FMath::CeilToInt(WorldSegmentLength / SampleSpacing), 1, 2048);
			const FVector2d& P0 = ControlUVs[FMath::Max(0, Segment - 1)];
			const FVector2d& P3 = ControlUVs[FMath::Min(Segment + 2, ControlUVs.Num() - 1)];
			for (int32 Step = Segment == 0 ? 0 : 1; Step <= Steps; ++Step)
			{
				const double T = static_cast<double>(Step) / Steps;
				CurveUVs.Add(WorldMapPrivate::CatmullRom2D(P0, P1, P2, P3, T));
			}
		}
		if (CurveUVs.Num() < 2) return;

		TArray<FBorderSample> Samples;
		Samples.SetNum(CurveUVs.Num());
		for (int32 Index = 0; Index < CurveUVs.Num(); ++Index)
		{
			const FVector2d Direction = CurveUVs[FMath::Min(Index + 1, CurveUVs.Num() - 1)] - CurveUVs[FMath::Max(Index - 1, 0)];
			Samples[Index] = MakeBorderSample(CurveUVs[Index], Direction.GetSafeNormal());
		}
		const FVector2d StartUV = ControlUVs[0];
		const FVector2d EndUV = ControlUVs.Last();
		const FIntPoint StartKey(FMath::RoundToInt(StartUV.X * 16383.0 * 100000.0), FMath::RoundToInt(StartUV.Y * 8191.0 * 100000.0));
		const FIntPoint EndKey(FMath::RoundToInt(EndUV.X * 16383.0 * 100000.0), FMath::RoundToInt(EndUV.Y * 8191.0 * 100000.0));
		JunctionUVs.FindOrAdd(StartKey, StartUV);
		JunctionUVs.FindOrAdd(EndKey, EndUV);
		const float ProvinceBoundaryFlag = IsProvinceBoundary(RegionA, RegionB) ? 1.0f : 0.0f;
		JunctionProvinceFlags.FindOrAdd(StartKey) = FMath::Max(JunctionProvinceFlags.FindRef(StartKey), ProvinceBoundaryFlag);
		JunctionProvinceFlags.FindOrAdd(EndKey) = FMath::Max(JunctionProvinceFlags.FindRef(EndKey), ProvinceBoundaryFlag);
		const int32 StateA = ResolveStateID(RegionA);
		const int32 StateB = ResolveStateID(RegionB);
		const bool bStateBoundary = StateA <= 0 || StateB <= 0 || StateA != StateB;
		auto RegisterJunctionPath = [&](const FIntPoint& Key)
		{
			int32* ExistingPathID = JunctionStateLookupPathIDs.Find(Key);
			if (!ExistingPathID || bStateBoundary) JunctionStateLookupPathIDs.Add(Key, PathID);
		};
		RegisterJunctionPath(StartKey);
		RegisterJunctionPath(EndKey);

		// Trim butt ends back to a shared node center. A single round patch added
		// below closes the junction without overlapping multiple ribbon quads.
		const double EndTrimCm = HalfWidthCm * 1.08;
		const FVector StartTangent = Samples[0].Tangent;
		const FVector EndTangent = Samples.Last().Tangent;
		const FVector2d StartTrimUV(StartTangent.X * EndTrimCm / WorldWidthCm, -StartTangent.Y * EndTrimCm / MapHeightCm);
		const FVector2d EndTrimUV(EndTangent.X * EndTrimCm / WorldWidthCm, -EndTangent.Y * EndTrimCm / MapHeightCm);
		Samples[0] = MakeBorderSample(ControlUVs[0] + StartTrimUV, CurveUVs[1] - CurveUVs[0]);
		Samples.Last() = MakeBorderSample(ControlUVs.Last() - EndTrimUV, CurveUVs.Last() - CurveUVs[CurveUVs.Num() - 2]);

		AddPair(Samples[0], RegionA, RegionB, PathID);
		for (int32 Index = 1; Index < Samples.Num(); ++Index)
		{
			if (Vertices.Num() + 2 > MaxVerticesPerComponent)
			{
				FlushMeshChunk();
				AddPair(Samples[Index - 1], RegionA, RegionB, PathID);
			}
			const int32 PreviousPair = Vertices.Num() - 2;
			AddPair(Samples[Index], RegionA, RegionB, PathID);
			Triangles.Add(PreviousPair); Triangles.Add(PreviousPair + 1); Triangles.Add(PreviousPair + 2);
			Triangles.Add(PreviousPair + 1); Triangles.Add(PreviousPair + 3); Triangles.Add(PreviousPair + 2);
			++CurveSampleCount;
		}
		++PathCount;
	};

	auto EmitJunctionPatch = [&](const FVector2d& UV, const float ProvinceBoundaryFlag, const int32 LookupPathID)
	{
		constexpr int32 RingSegments = 8;
		const float RadiusCm = HalfWidthCm * 1.12f;
		if (Vertices.Num() + RingSegments + 1 > MaxVerticesPerComponent) FlushMeshChunk();
		const FBorderSample Center = MakeBorderSample(UV, FVector2d(1.0, 0.0));
		const int32 CenterIndex = Vertices.Num();
		Vertices.Add(Center.Position - Center.Normal * 0.25f);
		Normals.Add(Center.Normal);
		UV0.Add(Center.UV);
		UV1.Add(FVector2D(0.0, ProvinceBoundaryFlag));
		UV2.Add(FVector2D::ZeroVector);
		UV3.Add(GetStatePairLookupUV(LookupPathID));
		Colors.Add(FColor(12, 16, 20, 255));
		Tangents.Emplace(Center.Tangent, false);
		for (int32 RingIndex = 0; RingIndex < RingSegments; ++RingIndex)
		{
			const double Angle = 2.0 * PI * RingIndex / RingSegments;
			const double DX = FMath::Cos(Angle) * RadiusCm;
			const double DY = FMath::Sin(Angle) * RadiusCm;
			const FVector2d RingUV(UV.X + DX / WorldWidthCm, UV.Y - DY / MapHeightCm);
			const FBorderSample Ring = MakeBorderSample(RingUV, FVector2d(-FMath::Sin(Angle), FMath::Cos(Angle)));
			Vertices.Add(Ring.Position - Ring.Normal * 0.25f);
			Normals.Add(Ring.Normal);
			UV0.Add(Ring.UV);
			UV1.Add(FVector2D(0.0, ProvinceBoundaryFlag));
			UV2.Add(FVector2D::ZeroVector);
			UV3.Add(GetStatePairLookupUV(LookupPathID));
			Colors.Add(FColor(12, 16, 20, 255));
			Tangents.Emplace(Ring.Tangent, false);
			Triangles.Add(CenterIndex);
			Triangles.Add(CenterIndex + 1 + RingIndex);
			Triangles.Add(CenterIndex + 1 + ((RingIndex + 1) % RingSegments));
		}
	};

	const TCHAR* Cursor = *Csv;
	while (*Cursor && *Cursor != TEXT('\n')) ++Cursor;
	if (*Cursor == TEXT('\n')) ++Cursor;
	int32 CurrentPathID = INDEX_NONE;
	int32 CurrentRegionA = 0;
	int32 CurrentRegionB = 0;
	TArray<FVector2d> CurrentPath;
	while (*Cursor)
	{
		while (*Cursor == TEXT('\r') || *Cursor == TEXT('\n')) ++Cursor;
		if (!*Cursor) break;
		int32 PathID = 0, RegionA = 0, RegionB = 0, PointIndex = 0;
		double U = 0.0, V = 0.0;
		if (!WorldMapPrivate::ParseCsvInteger(Cursor, PathID) || !WorldMapPrivate::ParseCsvInteger(Cursor, RegionA) ||
			!WorldMapPrivate::ParseCsvInteger(Cursor, RegionB) || !WorldMapPrivate::ParseCsvInteger(Cursor, PointIndex) ||
			!WorldMapPrivate::ParseCsvFloat(Cursor, U, true) || !WorldMapPrivate::ParseCsvFloat(Cursor, V, false))
		{
			ClearLocationBorderMesh();
			LastBuildMessage = TEXT("The border paths CSV contains a malformed row; regenerate world locations and retry.");
			UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
			return;
		}
		(void)PointIndex;
		if (CurrentPathID != INDEX_NONE && PathID != CurrentPathID)
		{
			EmitPath(CurrentPath, CurrentRegionA, CurrentRegionB, CurrentPathID);
			CurrentPath.Reset();
			CurrentPathID = INDEX_NONE;
		}
		if (CurrentPathID == INDEX_NONE)
		{
			CurrentPathID = PathID;
			CurrentRegionA = RegionA;
			CurrentRegionB = RegionB;
		}
		else if (RegionA != CurrentRegionA || RegionB != CurrentRegionB)
		{
			ClearLocationBorderMesh();
			LastBuildMessage = TEXT("A border path contains inconsistent adjacent location IDs.");
			UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
			return;
		}
		CurrentPath.Add(FVector2d(U, V));
	}
	if (CurrentPath.Num() >= 2) EmitPath(CurrentPath, CurrentRegionA, CurrentRegionB, CurrentPathID);
	for (const TPair<FIntPoint, FVector2d>& Junction : JunctionUVs) EmitJunctionPatch(Junction.Value, JunctionProvinceFlags.FindRef(Junction.Key), JunctionStateLookupPathIDs.FindRef(Junction.Key));
	FlushMeshChunk();

	if (ComponentCount == 0)
	{
		LastBuildMessage = TEXT("No valid border spline paths were found in the CSV.");
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}
	LastBuildMessage = FString::Printf(TEXT("Built %d batched location border mesh components from %d spline paths (%lld curve samples)."), ComponentCount, PathCount, CurveSampleCount);
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
	MarkPackageDirty();
}

void AWorldReliefMapActor::BuildWorldMap()
{
	Modify();
	if (!BuildFromImages())
	{
		UE_LOG(LogTemp, Error, TEXT("World map build failed: %s"), *LastBuildMessage);
	}
}

void AWorldReliefMapActor::LogSavePayloadDiagnostics()
{
	auto LogArray = [](const TCHAR* Name, const int64 Num, const int64 BytesPerElement)
	{
		UE_LOG(LogTemp, Warning, TEXT("SaveDiag: %s num=%lld approx=%lld bytes"), Name, Num, Num * BytesPerElement);
	};
	LogArray(TEXT("GeneratedLocationIds"), GeneratedLocationIds.Num(), sizeof(uint32));
	LogArray(TEXT("LocationProvinceIds"), LocationProvinceIds.Num(), sizeof(int32));
	LogArray(TEXT("LocationRegionIds"), LocationRegionIds.Num(), sizeof(int32));
	LogArray(TEXT("LocationStateIds"), LocationStateIds.Num(), sizeof(int32));
	LogArray(TEXT("LocationCenterUVByID"), LocationCenterUVByID.Num(), sizeof(FVector2D));
	LogArray(TEXT("LocationAreaByID"), LocationAreaByID.Num(), sizeof(int64));
	LogArray(TEXT("LocationAdjacencyEdges"), LocationAdjacencyEdges.Num(), sizeof(FIntPoint));
	LogArray(TEXT("StateLabelData"), StateLabelData.Num(), sizeof(FWorldMapStateLabelData));
	LogArray(TEXT("StateLabelPaths"), StateLabelPaths.Num(), sizeof(FWorldMapStateLabelPath));
	LogArray(TEXT("CachedTerrainHeights"), CachedTerrainHeights.Num(), sizeof(float));

	TArray<UProceduralMeshComponent*> MeshComponents;
	GetComponents<UProceduralMeshComponent>(MeshComponents);
	int64 TotalVertexCount = 0;
	int64 TotalIndexCount = 0;
	int64 TotalMeshArrayBytes = 0;
	for (UProceduralMeshComponent* Mesh : MeshComponents)
	{
		if (!IsValid(Mesh)) continue;
		int64 VertexCount = 0;
		int64 IndexCount = 0;
		for (int32 SectionIndex = 0; SectionIndex < Mesh->GetNumSections(); ++SectionIndex)
		{
			const FProcMeshSection* Section = Mesh->GetProcMeshSection(SectionIndex);
			if (!Section) continue;
			VertexCount += Section->ProcVertexBuffer.Num();
			IndexCount += Section->ProcIndexBuffer.Num();
		}
		const int64 ApproxBytes = VertexCount * sizeof(FProcMeshVertex) + IndexCount * sizeof(uint32);
		FArchiveCountMem CountArchive(Mesh, true);
		UE_LOG(LogTemp, Warning,
			TEXT("SaveDiag: component=%s sections=%d vertices=%lld indices=%lld meshArrays~%lld countedObject=%llu bytes"),
			*Mesh->GetPathName(), Mesh->GetNumSections(), VertexCount, IndexCount, ApproxBytes,
			static_cast<uint64>(CountArchive.GetNum()));
		TotalVertexCount += VertexCount;
		TotalIndexCount += IndexCount;
		TotalMeshArrayBytes += ApproxBytes;
	}
	UE_LOG(LogTemp, Warning,
		TEXT("SaveDiag: proceduralComponents=%d vertices=%lld indices=%lld meshArrays~%lld bytes"),
		MeshComponents.Num(), TotalVertexCount, TotalIndexCount, TotalMeshArrayBytes);
	FArchiveCountMem ActorCountArchive(this, true);
	UE_LOG(LogTemp, Warning, TEXT("SaveDiag: actorCountedObject=%llu bytes; no package save was performed"),
		static_cast<uint64>(ActorCountArchive.GetNum()));
}

void AWorldReliefMapActor::GenerateWorldLocations()
{
	const FString Folder = FPaths::ConvertRelativePathToFull(SourceDataDirectory.Path);
	WorldMapPrivate::FByteImage LandMask;
	WorldMapPrivate::FHeightImage Height;
	FString Error;
	if (!WorldMapPrivate::LoadColor(FPaths::Combine(Folder, LandMaskFile), LandMask, Error) ||
		!WorldMapPrivate::LoadHeight(FPaths::Combine(Folder, HeightmapFile), Height, Error))
	{
		LastBuildMessage = Error;
		UE_LOG(LogTemp, Error, TEXT("Location generation failed: %s"), *Error);
		return;
	}
	if (LandMask.Width != Height.Width || LandMask.Height != Height.Height)
	{
		LastBuildMessage = TEXT("Land mask and heightmap dimensions do not match for location generation.");
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}

	FString IdMapPath = LocationIdMapOutputPath;
	FString SmoothedIdMapPath = SmoothedLocationIdMapOutputPath;
	FString CsvPath = LocationDataOutputPath;
	FString BorderMaskPath = LocationBorderMaskOutputPath;
	FString BorderSDFPath = LocationBorderSDFOutputPath;
	FString BorderPathsCsvPath = LocationBorderPathsOutputPath;
	if (FPaths::IsRelative(IdMapPath)) IdMapPath = FPaths::Combine(FPaths::ProjectDir(), IdMapPath);
	if (FPaths::IsRelative(SmoothedIdMapPath)) SmoothedIdMapPath = FPaths::Combine(FPaths::ProjectDir(), SmoothedIdMapPath);
	if (FPaths::IsRelative(CsvPath)) CsvPath = FPaths::Combine(FPaths::ProjectDir(), CsvPath);
	if (FPaths::IsRelative(BorderMaskPath)) BorderMaskPath = FPaths::Combine(FPaths::ProjectDir(), BorderMaskPath);
	if (FPaths::IsRelative(BorderSDFPath)) BorderSDFPath = FPaths::Combine(FPaths::ProjectDir(), BorderSDFPath);
	if (FPaths::IsRelative(BorderPathsCsvPath)) BorderPathsCsvPath = FPaths::Combine(FPaths::ProjectDir(), BorderPathsCsvPath);
	int32 NewGridWidth = 0, NewGridHeight = 0;
	bool bNewSmoothedIdsTopologyValid = false;
	bool bNewSmoothedIdsCanBeCanonical = false;
	TArray<uint32> NewLocationIds;
	WorldBorderPipeline::FLocationBoundarySDFSettings SDFSettings;
	SDFSettings.MaxDistancePx = LocationBorderSDFMaxDistancePx;
	SDFSettings.TileSize = LocationBorderSDFTileSize;
	SDFSettings.bUseExactSpatialIndex = bLocationBorderSDFUseExactSpatialIndex;
	SDFSettings.SimplificationTolerancePx = LocationBorderSDFSimplificationTolerancePx;
	SDFSettings.SmoothingIterations = LocationBorderSDFSmoothingIterations;
	SDFSettings.WavinessPx = LocationBorderSDFWavinessPx;
	SDFSettings.bIncludeZeroBoundaries = bLocationBorderSDFIncludeZeroBoundaries;
	SDFSettings.bDryRun = bLocationBorderSDFDryRun;
	if (!WorldLocationGenerator::Generate(
		LandMask.Pixels, Height.Pixels, Height.Width, Height.Height,
		LocationSolverPixelStep, TargetLocationCount, LocationGenerationSeed,
		IdMapPath, SmoothedIdMapPath, CsvPath, BorderMaskPath, BorderSDFPath, BorderPathsCsvPath,
		LocationBorderSmoothingIterations, LocationBorderRadiusPixels, LocationBorderWaviness,
		SDFSettings,
		NewLocationIds, NewGridWidth, NewGridHeight, bNewSmoothedIdsTopologyValid, bNewSmoothedIdsCanBeCanonical, Error))
	{
		LastBuildMessage = Error;
		UE_LOG(LogTemp, Error, TEXT("Location generation failed: %s"), *Error);
		return;
	}
	GeneratedLocationIds = MoveTemp(NewLocationIds);
	LocationGridWidth = NewGridWidth;
	LocationGridHeight = NewGridHeight;
	bSmoothedLocationIdsTopologyValid = bNewSmoothedIdsTopologyValid;
	bSmoothedLocationIdsCanonical = bNewSmoothedIdsCanBeCanonical;
	SourceMapWidth = FMath::Max(Height.Width, 16384);
	SourceMapHeight = FMath::Max(Height.Height, 8192);
	LocationProvinceIds.Reset();
	LocationRegionIds.Reset();
	LocationStateIds.Reset();
	LocationFeudalTitleIds.Reset();
	LocationDuchyTitleIds.Reset();
	LocationCountyTitleIds.Reset();
	LocationRankByID.Reset();
	LocationProvinceCenterByID.Reset();
	LocationStateCapitalByID.Reset();
	LocationCenterUVByID.Reset();
	LocationAreaByID.Reset();
	StateLabelData.Reset();
	StateLabelPaths.Reset();
	StateEntities.Reset();
	FeudalTitles.Reset();
	LocationStateLookupTexture = nullptr;
	LocationStateColorLookupTexture = nullptr;
	LocationProvinceLookupTexture = nullptr;
	CachedBorderPathLocationPairs.Reset();
	CachedBorderPathIDsByLocation.Reset();
	RefreshLocationBorderStateLookupTextures();
	SelectedLocationID = 0;
	SelectedProvinceID = 0;
	SelectedStateID = 0;
	SelectedMapEntityMode = EWorldMapSelectionMode::Location;
	MapModeSelection = EWorldMapSelectionMode::State;
	for (UMaterialInstanceDynamic* MaterialInstance : SurfaceMaterialInstances) ApplySelectionParameters(MaterialInstance);
	for (UMaterialInstanceDynamic* MaterialInstance : BorderMaterialInstances) ApplySelectionParameters(MaterialInstance);
	LastBuildMessage = FString::Printf(
		TEXT("Generated %d static land locations from a 16K %d x %d Voronoi microcell partition with stochastic merging (%d x %d picking grid). Smoothed ID topology: %s; canonical selector/data map: %s. ID texture: %s; smoothed ID texture: %s; metadata: %s; border mask: %s; full-resolution uint16 boundary SDF: %s."),
		FMath::Clamp(TargetLocationCount, 1000, 80000), SourceMapWidth, SourceMapHeight, LocationGridWidth, LocationGridHeight,
		bSmoothedLocationIdsTopologyValid ? TEXT("PASS") : TEXT("FAIL (source topology changed)"),
		bSmoothedLocationIdsCanonical ? TEXT("uses smoothed map and rebuilt location metadata") : TEXT("uses original map"),
		*IdMapPath, *SmoothedIdMapPath, *CsvPath, *BorderMaskPath, *BorderSDFPath);
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
	Modify();
	MarkPackageDirty();
}

void AWorldReliefMapActor::GenerateLocationProfiles()
{
	if (GeneratedLocationIds.IsEmpty() || LocationGridWidth < 2 || LocationGridHeight < 2 ||
		GeneratedLocationIds.Num() != LocationGridWidth * LocationGridHeight)
	{
		LastBuildMessage = TEXT("Generate world locations first so location IDs are available for profile aggregation.");
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}

	const FString DataDirectoryPath = LocationDataDirectory.Path.IsEmpty()
		? FPaths::ConvertRelativePathToFull(SourceDataDirectory.Path)
		: FPaths::ConvertRelativePathToFull(LocationDataDirectory.Path);
	FString OutputPath = LocationProfilesOutputPath;
	if (FPaths::IsRelative(OutputPath)) OutputPath = FPaths::Combine(FPaths::ProjectDir(), OutputPath);
	OutputPath = FPaths::ConvertRelativePathToFull(OutputPath);

	int32 LoadedMapCount = 0;
	FString Error;
	const FString TerrainSourceDirectoryPath = SourceDataDirectory.Path.IsEmpty()
		? FPaths::Combine(FPaths::ProjectDir(), TEXT("SourceData/WorldMap"))
		: FPaths::ConvertRelativePathToFull(SourceDataDirectory.Path);
	if (!WorldLocationDataGenerator::Generate(
		GeneratedLocationIds, LocationGridWidth, LocationGridHeight,
		DataDirectoryPath, LocationDataFilePrefix, TerrainSourceDirectoryPath,
		LandHeightmapFile, HeightmapFile, LocationDataSamplingStep,
		TargetWorldPopulation, FMath::Clamp(PopulationDensityExponent, 0.25, 1.0),
		OutputPath, LoadedMapCount, Error))
	{
		LastBuildMessage = Error;
		UE_LOG(LogTemp, Error, TEXT("Location profile generation failed: %s"), *Error);
		return;
	}
	if (!LoadLocationProfilesFromCsv(Error))
	{
		LastBuildMessage = FString::Printf(TEXT("Profiles were written, but could not be loaded for gameplay: %s"), *Error);
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}

	LastBuildMessage = FString::Printf(
		TEXT("Generated per-location climate, terrain, mountain and river tags, transport accessibility, food, population, resource, and building-material data from %d available rasters (sampling step %d; population target %.0f; density exponent %.2f): %s. Missing individual optional layers were left at zero."),
		LoadedMapCount, FMath::Clamp(LocationDataSamplingStep, 1, 16), TargetWorldPopulation, FMath::Clamp(PopulationDensityExponent, 0.25, 1.0), *OutputPath);
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
}

bool AWorldReliefMapActor::LoadLocationProfilesFromCsv(FString& OutError)
{
	FString CsvPath = LocationProfilesOutputPath;
	if (FPaths::IsRelative(CsvPath)) CsvPath = FPaths::Combine(FPaths::ProjectDir(), CsvPath);
	CsvPath = FPaths::ConvertRelativePathToFull(CsvPath);
	TArray<FWorldMapLocationProfileCacheEntry> LoadedProfiles;
	if (!WorldLocationDataGenerator::LoadProfilesCsv(CsvPath, LoadedProfiles, OutError)) return false;
	LocationProfileCacheByID = MoveTemp(LoadedProfiles);
	RefreshLocationTerrainDataLookupTexture();
	return true;
}

void AWorldReliefMapActor::RefreshLocationTerrainDataLookupTexture()
{
	constexpr int32 TextureSize = WorldMapPrivate::StateLookupTextureSize;
	constexpr int32 PixelCount = TextureSize * TextureSize;
	if (!LocationTerrainDataLookupTexture)
	{
		LocationTerrainDataLookupTexture = UTexture2D::CreateTransient(TextureSize, TextureSize, PF_B8G8R8A8);
		if (!LocationTerrainDataLookupTexture) return;
		LocationTerrainDataLookupTexture->SRGB = false;
		LocationTerrainDataLookupTexture->NeverStream = true;
		LocationTerrainDataLookupTexture->Filter = TF_Nearest;
		LocationTerrainDataLookupTexture->MipGenSettings = TMGS_NoMipmaps;
	}

	FTexturePlatformData* PlatformData = LocationTerrainDataLookupTexture->GetPlatformData();
	if (!PlatformData || PlatformData->Mips.IsEmpty()) return;
	TArray<FColor> Pixels;
	Pixels.SetNumUninitialized(PixelCount);
	for (int32 LocationID = 0; LocationID < PixelCount; ++LocationID)
	{
		FColor Encoded(0, 0, 0, 0);
		if (LocationProfileCacheByID.IsValidIndex(LocationID))
		{
			const FWorldMapLocationProfileCacheEntry& Profile = LocationProfileCacheByID[LocationID];
			Encoded.R = FMath::RoundToInt(FMath::Clamp(Profile.Mountainousness, 0.0f, 1.0f) * 255.0f);
			Encoded.G = FMath::RoundToInt(FMath::Clamp(Profile.RiverStrength, 0.0f, 1.0f) * 255.0f);
			Encoded.B = FMath::RoundToInt(FMath::Clamp(Profile.TransportAccessibility / 100.0f, 0.0f, 1.0f) * 255.0f);
			Encoded.A = Profile.bHasRiver ? 255 : 0;
		}
		Pixels[LocationID] = Encoded;
	}

	FTexture2DMipMap& Mip = PlatformData->Mips[0];
	void* BulkData = Mip.BulkData.Lock(LOCK_READ_WRITE);
	if (!BulkData) return;
	FMemory::Memcpy(BulkData, Pixels.GetData(), Pixels.Num() * sizeof(FColor));
	Mip.BulkData.Unlock();
	LocationTerrainDataLookupTexture->UpdateResource();
	for (UMaterialInstanceDynamic* MID : SurfaceMaterialInstances) if (IsValid(MID)) ApplySelectionParameters(MID);
	for (UMaterialInstanceDynamic* MID : BorderMaterialInstances) if (IsValid(MID)) ApplySelectionParameters(MID);
}

bool AWorldReliefMapActor::GetLocationProfileData(const int32 LocationID, FWorldMapLocationProfile& OutProfile) const
{
	OutProfile = FWorldMapLocationProfile();
	if (LocationID <= 0 || !LocationProfileCacheByID.IsValidIndex(LocationID)) return false;
	const FWorldMapLocationProfileCacheEntry& Cache = LocationProfileCacheByID[LocationID];
	OutProfile.LocationID = LocationID;
	OutProfile.ProvinceID = GetLocationProvinceID(LocationID);
	OutProfile.RegionID = GetLocationRegionID(LocationID);
	OutProfile.StateID = GetLocationStateID(LocationID);
	OutProfile.LocationRank = LocationRankByID.IsValidIndex(LocationID)
		? static_cast<EWorldMapLocationRank>(LocationRankByID[LocationID]) : EWorldMapLocationRank::Settlement;
	OutProfile.LocationStatus = LocationStateCapitalByID.IsValidIndex(LocationID) && LocationStateCapitalByID[LocationID]
		? EWorldMapLocationStatus::StateCapital
		: (LocationProvinceCenterByID.IsValidIndex(LocationID) && LocationProvinceCenterByID[LocationID]
			? EWorldMapLocationStatus::ProvinceCenter : EWorldMapLocationStatus::Regular);
	OutProfile.AreaSquareKilometers = Cache.AreaSquareKilometers;
	OutProfile.TerrainType = Cache.TerrainType;
	OutProfile.DominantKoppenCode = Cache.DominantKoppenCode;
	OutProfile.Mountainousness = Cache.Mountainousness;
	OutProfile.bIsMountainous = Cache.bIsMountainous;
	OutProfile.RiverStrength = Cache.RiverStrength;
	OutProfile.bHasRiver = Cache.bHasRiver;
	OutProfile.TransportAccessibility = Cache.TransportAccessibility;
	OutProfile.EstimatedPopulation = Cache.EstimatedPopulation;
	OutProfile.MaximumArableHectares = Cache.MaximumArableHectares;
	static const FText EstateNames[] =
	{
		NSLOCTEXT("LocationEstates", "Aristocracy", "Aristocracy"), NSLOCTEXT("LocationEstates", "Patriciate", "Patriciate"),
		NSLOCTEXT("LocationEstates", "Intelligentsia", "Intelligentsia"), NSLOCTEXT("LocationEstates", "Burghers", "Burghers"),
		NSLOCTEXT("LocationEstates", "Workers", "Workers"), NSLOCTEXT("LocationEstates", "Peasantry", "Peasantry"),
		NSLOCTEXT("LocationEstates", "Serfs", "Serfs"), NSLOCTEXT("LocationEstates", "Clergy", "Clergy")
	};
	const int32 RankIndex = FMath::Clamp(static_cast<int32>(OutProfile.LocationRank), 0, 2);
	const FWorldMapEstatePopulationDistribution& Distribution = RankIndex == 2 ? CityEstateDistribution :
		(RankIndex == 1 ? TownEstateDistribution : SettlementEstateDistribution);
	double EstateShares[8] =
	{
		Distribution.AristocracyPercent, Distribution.PatriciatePercent, Distribution.IntelligentsiaPercent, Distribution.BurghersPercent,
		Distribution.WorkersPercent, Distribution.PeasantryPercent, Distribution.SerfsPercent, Distribution.ClergyPercent
	};
	double ShareTotal = 0.0;
	for (double& Share : EstateShares) { Share = FMath::Max(0.0, Share); ShareTotal += Share; }
	if (ShareTotal <= UE_SMALL_NUMBER) { EstateShares[5] = 100.0; ShareTotal = 100.0; }
	for (double& Share : EstateShares) Share = Share / ShareTotal * 100.0;
	const double BaseAristocracyShare = EstateShares[0];
	if (RankIndex == 0 && OutProfile.LocationStatus == EWorldMapLocationStatus::ProvinceCenter) EstateShares[0] = FMath::Max(EstateShares[0], 0.1);
	if (RankIndex == 0 && OutProfile.LocationStatus == EWorldMapLocationStatus::StateCapital) EstateShares[0] = FMath::Max(EstateShares[0], 0.25);
	const double AristocracyIncrease = EstateShares[0] - BaseAristocracyShare;
	if (RankIndex == 0 && AristocracyIncrease > 0.0) EstateShares[5] = FMath::Max(0.0, EstateShares[5] - AristocracyIncrease);
	OutProfile.EstateDemographics.Reset();
	OutProfile.EstateDemographics.Reserve(8);
	int64 AssignedPopulation = 0;
	double EstateRemainders[8] = {};
	for (int32 Index = 0; Index < 8; ++Index)
	{
		FWorldMapEstateDemographic& Estate = OutProfile.EstateDemographics.AddDefaulted_GetRef();
		Estate.Estate = static_cast<EWorldMapEstate>(Index);
		Estate.DisplayName = EstateNames[Index];
		const double ExactPopulation = static_cast<double>(Cache.EstimatedPopulation) * EstateShares[Index] / 100.0;
		Estate.Population = FMath::FloorToInt64(ExactPopulation);
		EstateRemainders[Index] = ExactPopulation - Estate.Population;
		AssignedPopulation += Estate.Population;
		Estate.Influence = 0.0f;
		Estate.InfluencePercent = 0.0f;
		Estate.Wealth = 0.0f;
		Estate.WealthPercent = 0.0f;
	}
	for (int64 Remainder = FMath::Max<int64>(0, Cache.EstimatedPopulation - AssignedPopulation); Remainder > 0; --Remainder)
	{
		int32 BestIndex = 0;
		for (int32 Index = 1; Index < 8; ++Index)
			if (EstateRemainders[Index] > EstateRemainders[BestIndex]) BestIndex = Index;
		++OutProfile.EstateDemographics[BestIndex].Population;
		EstateRemainders[BestIndex] = -1.0;
	}
	if (Cache.EstimatedPopulation > 0)
	{
		bool ProtectedEstate[8] = {};
		auto EnsurePresence = [&](const int32 EstateIndex)
		{
			if (OutProfile.EstateDemographics[EstateIndex].Population <= 0 && Cache.EstimatedPopulation >= 2)
			{
				int32 DonorIndex = INDEX_NONE;
				for (int32 Candidate = 0; Candidate < 8; ++Candidate)
					if (Candidate != EstateIndex && !ProtectedEstate[Candidate] && OutProfile.EstateDemographics[Candidate].Population > 0 &&
						(DonorIndex == INDEX_NONE || OutProfile.EstateDemographics[Candidate].Population > OutProfile.EstateDemographics[DonorIndex].Population)) DonorIndex = Candidate;
				if (DonorIndex != INDEX_NONE && OutProfile.EstateDemographics[DonorIndex].Population > 0)
				{
					--OutProfile.EstateDemographics[DonorIndex].Population;
					++OutProfile.EstateDemographics[EstateIndex].Population;
				}
			}
			if (OutProfile.EstateDemographics[EstateIndex].Population > 0) ProtectedEstate[EstateIndex] = true;
		};
		if ((RankIndex > 0 || OutProfile.LocationStatus != EWorldMapLocationStatus::Regular) && Cache.EstimatedPopulation >= 2) EnsurePresence(0);
		EnsurePresence(7);
	}
	static const TCHAR* FoodKeys[] = { TEXT("PaddyGrains"), TEXT("CoolSeasonGrains"), TEXT("WarmSeasonGrains"), TEXT("RootsTubers"), TEXT("Livestock"), TEXT("Fish"), TEXT("WildFoods") };
	static const TCHAR* FoodLabels[] = { TEXT("Paddy grains"), TEXT("Cool-season grains"), TEXT("Warm-season grains"), TEXT("Roots and tubers"), TEXT("Livestock"), TEXT("Fish"), TEXT("Wild foods") };
	OutProfile.FoodCategories.Reserve(UE_ARRAY_COUNT(FoodKeys));
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(FoodKeys); ++Index)
	{
		FWorldMapFoodCapacity& Food = OutProfile.FoodCategories.AddDefaulted_GetRef();
		Food.Key = FName(FoodKeys[Index]);
		Food.DisplayName = FText::FromString(FoodLabels[Index]);
		Food.SharePercent = Cache.FoodSharePercent[Index];
		if (Index < UE_ARRAY_COUNT(Cache.FoodMaximumHectares)) Food.MaximumHectares = Cache.FoodMaximumHectares[Index];
	}
	static const TCHAR* ResourceKeys[] = { TEXT("Iron"), TEXT("Copper"), TEXT("Gold"), TEXT("Silver"), TEXT("Tin"), TEXT("LeadZinc"), TEXT("Aluminium"), TEXT("Nickel"), TEXT("PlatinumChromium"), TEXT("Diamonds"), TEXT("Salt"), TEXT("Coal"), TEXT("OilGas"), TEXT("Peat"), TEXT("Wood") };
	static const TCHAR* ResourceLabels[] = { TEXT("Iron"), TEXT("Copper"), TEXT("Gold"), TEXT("Silver"), TEXT("Tin"), TEXT("Lead and zinc"), TEXT("Aluminium"), TEXT("Nickel"), TEXT("Platinum and chromium"), TEXT("Diamonds"), TEXT("Salt"), TEXT("Coal"), TEXT("Oil and gas"), TEXT("Peat"), TEXT("Wood") };
	OutProfile.Resources.Reserve(UE_ARRAY_COUNT(ResourceKeys) + 7);
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(ResourceKeys); ++Index)
	{
		FWorldMapResourceCapacity& Resource = OutProfile.Resources.AddDefaulted_GetRef();
		Resource.Key = FName(ResourceKeys[Index]);
		Resource.DisplayName = FText::FromString(ResourceLabels[Index]);
		Resource.RichnessPercent = Cache.ResourceRichnessPercent[Index];
		Resource.CoveragePercent = Cache.ResourceCoveragePercent[Index];
		Resource.MaximumExtractionUnits = Cache.ResourceMaximumUnits[Index];
	}
	static const TCHAR* MaterialKeys[] = { TEXT("Limestone"), TEXT("Sandstone"), TEXT("Granite"), TEXT("VolcanicStone"), TEXT("Marble"), TEXT("Slate"), TEXT("Clay") };
	static const TCHAR* MaterialLabels[] = { TEXT("Limestone"), TEXT("Sandstone"), TEXT("Granite and gneiss"), TEXT("Basalt and tuff"), TEXT("Marble"), TEXT("Slate"), TEXT("Clay") };
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(MaterialKeys); ++Index)
	{
		FWorldMapResourceCapacity& Resource = OutProfile.Resources.AddDefaulted_GetRef();
		Resource.Key = FName(MaterialKeys[Index]);
		Resource.DisplayName = FText::FromString(MaterialLabels[Index]);
		Resource.RichnessPercent = Cache.BuildingRichnessPercent[Index];
		Resource.CoveragePercent = Cache.BuildingCoveragePercent[Index];
		Resource.MaximumExtractionUnits = Cache.BuildingMaximumUnits[Index];
		Resource.bIsBuildingMaterial = true;
	}
	return true;
}

void AWorldReliefMapActor::GenerateWorldHierarchy()
{
	auto ResolvePath = [](const FString& Path)
	{
		return FPaths::IsRelative(Path) ? FPaths::Combine(FPaths::ProjectDir(), Path) : Path;
	};
	WorldHierarchyGenerator::FGeneratedHierarchy Generated;
	FString Error;
	if (!WorldHierarchyGenerator::Generate(
		ResolvePath(LocationDataOutputPath),
		ResolvePath(LocationProfilesOutputPath),
		ResolvePath(LocationHierarchyOutputPath),
		ResolvePath(ProvinceDataOutputPath),
		ResolvePath(RegionDataOutputPath),
		ResolvePath(StateDataOutputPath),
		ResolvePath(FeudalTitlesDataOutputPath),
		TargetProvinceCount, TargetRegionCount, InitialStateCount,
		InitialStateLandShare, InitialTownShare, InitialCityShare, HierarchyGenerationSeed, Generated, Error))
	{
		LastBuildMessage = Error;
		UE_LOG(LogTemp, Error, TEXT("World hierarchy generation failed: %s"), *Error);
		return;
	}
	Modify();
	LocationProvinceIds = MoveTemp(Generated.ProvinceByLocation);
	LocationRegionIds = MoveTemp(Generated.RegionByLocation);
	LocationStateIds = MoveTemp(Generated.StateByLocation);
	LocationRankByID = MoveTemp(Generated.RankByLocation);
	LocationProvinceCenterByID = MoveTemp(Generated.ProvinceCenterByLocation);
	LocationStateCapitalByID = MoveTemp(Generated.StateCapitalByLocation);
	LocationFeudalTitleIds = MoveTemp(Generated.FeudalTitleByLocation);
	LocationDuchyTitleIds = MoveTemp(Generated.DuchyByLocation);
	LocationCountyTitleIds = MoveTemp(Generated.CountyByLocation);
	SelectedLocationID = 0;
	SelectedProvinceID = 0;
	SelectedStateID = 0;
	SelectedDuchyID = 0;
	SelectedCountyID = 0;
	SelectedMapEntityMode = EWorldMapSelectionMode::Location;
	MapModeSelection = EWorldMapSelectionMode::State;
	StateEntities.Reset();
	FeudalTitles = MoveTemp(Generated.FeudalTitles);
	StateLabelData.Reset();
	StateLabelPaths.Reset();
	FRandomStream CharacterRandom(HierarchyGenerationSeed ^ 0x6C8E9CF5);
	for (int32 StateID = 1; StateID <= Generated.StateCount; ++StateID)
	{
		FWorldMapStateEntity& StateEntity = StateEntities.AddDefaulted_GetRef();
		StateEntity.StateID = StateID;
		StateEntity.Name = FString::Printf(TEXT("State %d"), StateID);
		StateEntity.MapColor = WorldMapPrivate::MakeDefaultStateMapColor(StateID);
		StateEntity.Leader = NewObject<ULeaderCharacter>(this, NAME_None, RF_Transactional);
		if (StateEntity.Leader) StateEntity.Leader->InitializeGeneratedCharacter(StateID, CharacterRandom.RandHelper(INT32_MAX));
	}
	for (FWorldMapFeudalTitleEntity& Title : FeudalTitles)
	{
		Title.Leader = NewObject<ULeaderCharacter>(this, NAME_None, RF_Transactional);
		if (Title.Leader)
			Title.Leader->InitializeGeneratedCharacter(Generated.StateCount + Title.TitleID,
				CharacterRandom.RandHelper(INT32_MAX));
	}
	RebuildStateLabelData();
	RefreshLocationStateLookupTexture();
	RefreshLocationBorderStateLookupTextures();
	RebuildStateLabelRuntimeCaches();
	LastBuildMessage = FString::Printf(
		TEXT("Generated %d connected provinces, %d connected regions, and %d initial states from %d land locations. Society ranks: %d towns, %d cities; province centers: %d; state capitals: %d; feudal titles: %d duchies, %d counties. Hierarchy: %s; titles: %s"),
		Generated.ProvinceCount, Generated.RegionCount, Generated.StateCount,
		FMath::Max(0, LocationProvinceIds.Num() - 1),
		Algo::CountIf(LocationRankByID, [](const uint8 Rank) { return Rank == static_cast<uint8>(EWorldMapLocationRank::Town); }),
		Algo::CountIf(LocationRankByID, [](const uint8 Rank) { return Rank == static_cast<uint8>(EWorldMapLocationRank::City); }),
		Algo::CountIf(LocationProvinceCenterByID, [](const uint8 IsCenter) { return IsCenter != 0; }),
		Algo::CountIf(LocationStateCapitalByID, [](const uint8 IsCapital) { return IsCapital != 0; }),
		Algo::CountIf(FeudalTitles, [](const FWorldMapFeudalTitleEntity& Title) { return Title.Rank == EWorldMapFeudalRank::Duchy; }),
		Algo::CountIf(FeudalTitles, [](const FWorldMapFeudalTitleEntity& Title) { return Title.Rank == EWorldMapFeudalRank::County; }),
		*ResolvePath(LocationHierarchyOutputPath), *ResolvePath(FeudalTitlesDataOutputPath));
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
	MarkPackageDirty();
}

void AWorldReliefMapActor::GenerateStateBorderSDF8K()
{
	if (LocationStateIds.IsEmpty() || GeneratedLocationIds.IsEmpty() ||
		LocationGridWidth <= 0 || LocationGridHeight <= 0 ||
		GeneratedLocationIds.Num() != LocationGridWidth * LocationGridHeight)
	{
		LastBuildMessage = TEXT("Generate World Locations and Generate World Hierarchy first; the 8K state SDF needs both the canonical location raster and ownership table.");
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}

	FString OutputPath = StateBorderSDF8KOutputPath;
	if (FPaths::IsRelative(OutputPath)) OutputPath = FPaths::Combine(FPaths::ProjectDir(), OutputPath);
	FString Output4KPath = StateBorderSDF4KOutputPath;
	if (FPaths::IsRelative(Output4KPath)) Output4KPath = FPaths::Combine(FPaths::ProjectDir(), Output4KPath);
	FString BorderPathsCsvPath = LocationBorderPathsOutputPath;
	if (FPaths::IsRelative(BorderPathsCsvPath)) BorderPathsCsvPath = FPaths::Combine(FPaths::ProjectDir(), BorderPathsCsvPath);
	const double StartedAt = FPlatformTime::Seconds();
	FString Error;
	if (!WorldBorderPipeline::BuildStateBorderSDF8K(
		GeneratedLocationIds, LocationGridWidth, LocationGridHeight, LocationStateIds,
		BorderPathsCsvPath, OutputPath, StateBorderSDF8KMaxDistancePx, Output4KPath, Error))
	{
		LastBuildMessage = Error;
		UE_LOG(LogTemp, Error, TEXT("8K state-border SDF generation failed: %s"), *Error);
		return;
	}

	LastBuildMessage = FString::Printf(TEXT("Generated separate state-border SDFs at 8192x4096 and 4096x2048: %s and %s (%.2f s). Existing LocationBorderSDF was not modified."),
		*OutputPath, *Output4KPath, FPlatformTime::Seconds() - StartedAt);
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
}

void AWorldReliefMapActor::GenerateLocationSocietyData()
{
	const int32 LocationCount = FMath::Max(LocationProvinceIds.Num(), LocationStateIds.Num()) - 1;
	if (LocationCount <= 0 || LocationProvinceIds.Num() <= LocationCount || LocationStateIds.Num() <= LocationCount)
	{
		LastBuildMessage = TEXT("Generate World Hierarchy first; society ranks and capitals require current province/state assignments.");
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}
	{
		FString ProfileError;
		if (!LoadLocationProfilesFromCsv(ProfileError))
		{
			LastBuildMessage = FString::Printf(TEXT("Generate Location Profiles first so capitals can be weighted by population: %s"), *ProfileError);
			UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
			return;
		}
	}

	int32 MaxProvinceID = 0;
	int32 MaxStateID = 0;
	for (int32 LocationID = 1; LocationID <= LocationCount; ++LocationID)
	{
		MaxProvinceID = FMath::Max(MaxProvinceID, LocationProvinceIds[LocationID]);
		MaxStateID = FMath::Max(MaxStateID, LocationStateIds[LocationID]);
	}
	TArray<TArray<int32>> LocationsByProvince;
	TArray<TArray<int32>> LocationsByState;
	LocationsByProvince.SetNum(MaxProvinceID + 1);
	LocationsByState.SetNum(MaxStateID + 1);
	LocationRankByID.Init(static_cast<uint8>(EWorldMapLocationRank::Settlement), LocationCount + 1);
	LocationProvinceCenterByID.Init(0, LocationCount + 1);
	LocationStateCapitalByID.Init(0, LocationCount + 1);

	FRandomStream Random(HierarchyGenerationSeed ^ 0x72A41);
	const float CityChance = FMath::Clamp(InitialCityShare, 0.0f, 1.0f);
	const float TownChance = FMath::Clamp(InitialTownShare, 0.0f, 1.0f - CityChance);
	for (int32 LocationID = 1; LocationID <= LocationCount; ++LocationID)
	{
		const int32 ProvinceID = LocationProvinceIds[LocationID];
		const int32 StateID = LocationStateIds[LocationID];
		if (LocationsByProvince.IsValidIndex(ProvinceID) && ProvinceID > 0) LocationsByProvince[ProvinceID].Add(LocationID);
		if (LocationsByState.IsValidIndex(StateID) && StateID > 0) LocationsByState[StateID].Add(LocationID);
		const int64 Population = LocationProfileCacheByID.IsValidIndex(LocationID) ? LocationProfileCacheByID[LocationID].EstimatedPopulation : 0;
		if (Population <= 0) continue;
		const float Roll = Random.FRand();
		if (Roll < CityChance) LocationRankByID[LocationID] = static_cast<uint8>(EWorldMapLocationRank::City);
		else if (Roll < CityChance + TownChance) LocationRankByID[LocationID] = static_cast<uint8>(EWorldMapLocationRank::Town);
	}

	auto SelectByPopulation = [&](const TArray<int32>& Candidates) -> int32
	{
		double TotalWeight = 0.0;
		for (const int32 CandidateID : Candidates)
		{
			const double Population = LocationProfileCacheByID.IsValidIndex(CandidateID)
				? static_cast<double>(LocationProfileCacheByID[CandidateID].EstimatedPopulation) : 0.0;
			TotalWeight += FMath::Sqrt(FMath::Max(0.0, Population)) + 1.0;
		}
		if (Candidates.IsEmpty() || TotalWeight <= 0.0) return INDEX_NONE;
		double Roll = Random.FRand() * TotalWeight;
		for (const int32 CandidateID : Candidates)
		{
			const double Population = LocationProfileCacheByID.IsValidIndex(CandidateID)
				? static_cast<double>(LocationProfileCacheByID[CandidateID].EstimatedPopulation) : 0.0;
			Roll -= FMath::Sqrt(FMath::Max(0.0, Population)) + 1.0;
			if (Roll <= 0.0) return CandidateID;
		}
		return Candidates.Last();
	};
	for (int32 ProvinceID = 1; ProvinceID < LocationsByProvince.Num(); ++ProvinceID)
	{
		const int32 CenterID = SelectByPopulation(LocationsByProvince[ProvinceID]);
		if (LocationProvinceCenterByID.IsValidIndex(CenterID)) LocationProvinceCenterByID[CenterID] = 1;
	}
	for (int32 StateID = 1; StateID < LocationsByState.Num(); ++StateID)
	{
		const int32 CapitalID = SelectByPopulation(LocationsByState[StateID]);
		if (LocationStateCapitalByID.IsValidIndex(CapitalID)) LocationStateCapitalByID[CapitalID] = 1;
	}

	FString OutputPath = LocationSocietyOutputPath;
	if (FPaths::IsRelative(OutputPath)) OutputPath = FPaths::Combine(FPaths::ProjectDir(), OutputPath);
	OutputPath = FPaths::ConvertRelativePathToFull(OutputPath);
	FString Csv = TEXT("LocationID,ProvinceID,StateID,FeudalTitleID,DuchyTitleID,CountyTitleID,LocationRank,IsProvinceCenter,IsStateCapital\n");
	Csv.Reserve((LocationCount + 1) * 24);
	for (int32 LocationID = 1; LocationID <= LocationCount; ++LocationID)
		Csv += FString::Printf(TEXT("%d,%d,%d,%d,%d,%d,%d,%d,%d\n"), LocationID, LocationProvinceIds[LocationID], LocationStateIds[LocationID],
			LocationFeudalTitleIds.IsValidIndex(LocationID) ? LocationFeudalTitleIds[LocationID] : 0,
			LocationDuchyTitleIds.IsValidIndex(LocationID) ? LocationDuchyTitleIds[LocationID] : 0,
			LocationCountyTitleIds.IsValidIndex(LocationID) ? LocationCountyTitleIds[LocationID] : 0,
			LocationRankByID[LocationID], LocationProvinceCenterByID[LocationID], LocationStateCapitalByID[LocationID]);
	FString HierarchyOutputPath = LocationHierarchyOutputPath;
	if (FPaths::IsRelative(HierarchyOutputPath)) HierarchyOutputPath = FPaths::Combine(FPaths::ProjectDir(), HierarchyOutputPath);
	HierarchyOutputPath = FPaths::ConvertRelativePathToFull(HierarchyOutputPath);
	FString HierarchyCsv = TEXT("LocationID,ProvinceID,RegionID,StateID,FeudalTitleID,DuchyTitleID,CountyTitleID,LocationRank,IsProvinceCenter,IsStateCapital\n");
	HierarchyCsv.Reserve((LocationCount + 1) * 32);
	for (int32 LocationID = 1; LocationID <= LocationCount; ++LocationID)
		HierarchyCsv += FString::Printf(TEXT("%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n"), LocationID, LocationProvinceIds[LocationID],
			LocationRegionIds.IsValidIndex(LocationID) ? LocationRegionIds[LocationID] : 0, LocationStateIds[LocationID],
			LocationFeudalTitleIds.IsValidIndex(LocationID) ? LocationFeudalTitleIds[LocationID] : 0,
			LocationDuchyTitleIds.IsValidIndex(LocationID) ? LocationDuchyTitleIds[LocationID] : 0,
			LocationCountyTitleIds.IsValidIndex(LocationID) ? LocationCountyTitleIds[LocationID] : 0,
			LocationRankByID[LocationID], LocationProvinceCenterByID[LocationID], LocationStateCapitalByID[LocationID]);
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutputPath), true);
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(HierarchyOutputPath), true);
	if (!FFileHelper::SaveStringToFile(Csv, *OutputPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
		!FFileHelper::SaveStringToFile(HierarchyCsv, *HierarchyOutputPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		LastBuildMessage = FString::Printf(TEXT("Could not save location society data to '%s' and/or '%s'."), *OutputPath, *HierarchyOutputPath);
		UE_LOG(LogTemp, Error, TEXT("%s"), *LastBuildMessage);
		return;
	}
	Modify();
	MarkPackageDirty();
	LastBuildMessage = FString::Printf(TEXT("Generated %d town ranks, %d city ranks, %d province centers, and %d state capitals. Data: %s"),
		Algo::CountIf(LocationRankByID, [](const uint8 Rank) { return Rank == static_cast<uint8>(EWorldMapLocationRank::Town); }),
		Algo::CountIf(LocationRankByID, [](const uint8 Rank) { return Rank == static_cast<uint8>(EWorldMapLocationRank::City); }),
		Algo::CountIf(LocationProvinceCenterByID, [](const uint8 Value) { return Value != 0; }),
		Algo::CountIf(LocationStateCapitalByID, [](const uint8 Value) { return Value != 0; }), *OutputPath);
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
}

int32 AWorldReliefMapActor::GetLocationIDAtMapUV(const FVector2D MapUV) const
{
	if (LocationGridWidth <= 0 || LocationGridHeight <= 0 || GeneratedLocationIds.IsEmpty()) return 0;
	if (MapUV.X < 0.0 || MapUV.X > 1.0 || MapUV.Y < 0.0 || MapUV.Y > 1.0) return 0;
	const int32 X = FMath::Clamp(FMath::RoundToInt(FMath::Clamp(MapUV.X, 0.0, 1.0) * (LocationGridWidth - 1)), 0, LocationGridWidth - 1);
	const int32 Y = FMath::Clamp(FMath::RoundToInt(FMath::Clamp(MapUV.Y, 0.0, 1.0) * (LocationGridHeight - 1)), 0, LocationGridHeight - 1);
	const int32 Index = Y * LocationGridWidth + X;
	return GeneratedLocationIds.IsValidIndex(Index) ? static_cast<int32>(GeneratedLocationIds[Index]) : 0;
}

void AWorldReliefMapActor::GetImportantLocationScreenLabels(TArray<FWorldMapLocationScreenLabelData>& OutLabels) const
{
	OutLabels.Reset();
	const int32 Count = FMath::Min(LocationCenterUVByID.Num(), FMath::Min(LocationProvinceCenterByID.Num(), LocationStateCapitalByID.Num()));
	for (int32 LocationID = 1; LocationID < Count; ++LocationID)
	{
		const bool bStateCapital = LocationStateCapitalByID[LocationID] != 0;
		const bool bProvinceCenter = LocationProvinceCenterByID[LocationID] != 0;
		if (!bStateCapital && !bProvinceCenter) continue;
		if (!LocationAreaByID.IsValidIndex(LocationID) || LocationAreaByID[LocationID] <= 0) continue;

		FWorldMapLocationScreenLabelData& Label = OutLabels.AddDefaulted_GetRef();
		Label.LocationID = LocationID;
		Label.MapUV = LocationCenterUVByID[LocationID];
		Label.Rank = LocationRankByID.IsValidIndex(LocationID)
			? static_cast<EWorldMapLocationRank>(LocationRankByID[LocationID]) : EWorldMapLocationRank::Settlement;
		Label.Status = bStateCapital ? EWorldMapLocationStatus::StateCapital : EWorldMapLocationStatus::ProvinceCenter;
	}
}

FVector AWorldReliefMapActor::GetLocationLabelWorldPosition(const int32 LocationID) const
{
	if (!LocationCenterUVByID.IsValidIndex(LocationID)) return GetActorLocation();
	const FVector2D UV = LocationCenterUVByID[LocationID];
	float SurfaceHeight = 0.0f;
	if (CachedTerrainSamplesX > 1 && CachedTerrainSamplesY > 1 &&
		CachedTerrainHeights.Num() == CachedTerrainSamplesX * CachedTerrainSamplesY)
	{
		const double X = FMath::Clamp(UV.X, 0.0, 1.0) * (CachedTerrainSamplesX - 1);
		const double Y = FMath::Clamp(UV.Y, 0.0, 1.0) * (CachedTerrainSamplesY - 1);
		const int32 X0 = FMath::FloorToInt(X), Y0 = FMath::FloorToInt(Y);
		const int32 X1 = FMath::Min(X0 + 1, CachedTerrainSamplesX - 1);
		const int32 Y1 = FMath::Min(Y0 + 1, CachedTerrainSamplesY - 1);
		const double TX = X - X0, TY = Y - Y0;
		const float H00 = CachedTerrainHeights[Y0 * CachedTerrainSamplesX + X0];
		const float H10 = CachedTerrainHeights[Y0 * CachedTerrainSamplesX + X1];
		const float H01 = CachedTerrainHeights[Y1 * CachedTerrainSamplesX + X0];
		const float H11 = CachedTerrainHeights[Y1 * CachedTerrainSamplesX + X1];
		SurfaceHeight = FMath::Lerp(FMath::Lerp(H00, H10, TX), FMath::Lerp(H01, H11, TX), TY);
	}
	return GetWorldPositionAtMapUV(UV, SurfaceHeight + 20.0f);
}

int32 AWorldReliefMapActor::GetLocationIDAtWorldPosition(const FVector WorldPosition) const
{
	if (SourceMapWidth < 2 || SourceMapHeight < 2) return 0;
	const FVector LocalPosition = GetActorTransform().InverseTransformPosition(WorldPosition);
	const float MapHeightCm = WorldWidthCm * static_cast<float>(SourceMapHeight - 1) / static_cast<float>(SourceMapWidth - 1);
	const FVector2D MapUV(
		LocalPosition.X / FMath::Max(1.0f, WorldWidthCm) + 0.5f,
		0.5f - LocalPosition.Y / FMath::Max(1.0f, MapHeightCm));
	return GetLocationIDAtMapUV(MapUV);
}

FVector AWorldReliefMapActor::GetWorldPositionAtMapUV(const FVector2D MapUV, const float HeightOffsetCm) const
{
	const FVector LocalPosition(
		(MapUV.X - 0.5) * WorldWidthCm,
		(0.5 - MapUV.Y) * GetMapHeightCm(),
		HeightOffsetCm);
	return GetActorTransform().TransformPosition(LocalPosition);
}

void AWorldReliefMapActor::SetSelectedLocationID(const int32 LocationID)
{
	SetSelectedMapEntity(LocationID, EWorldMapSelectionMode::Location);
}

void AWorldReliefMapActor::SetSelectedMapEntity(const int32 LocationID, const EWorldMapSelectionMode SelectionMode)
{
	const int32 PreviousLocationID = SelectedLocationID;
	const int32 PreviousProvinceID = SelectedProvinceID;
	const int32 PreviousStateID = SelectedStateID;
	const int32 PreviousDuchyID = SelectedDuchyID;
	const int32 PreviousCountyID = SelectedCountyID;
	const EWorldMapSelectionMode PreviousMode = SelectedMapEntityMode;
	int32 PreviousEntityID = 0;
	switch (PreviousMode)
	{
	case EWorldMapSelectionMode::Location: PreviousEntityID = PreviousLocationID; break;
	case EWorldMapSelectionMode::Province: PreviousEntityID = PreviousProvinceID; break;
	case EWorldMapSelectionMode::State: PreviousEntityID = PreviousStateID; break;
	case EWorldMapSelectionMode::Duchy: PreviousEntityID = PreviousDuchyID; break;
	case EWorldMapSelectionMode::County: PreviousEntityID = PreviousCountyID; break;
	default: break;
	}
	SelectedLocationID = FMath::Clamp(LocationID, 0, FMath::Clamp(TargetLocationCount, 1000, 80000));
	SelectedProvinceID = GetLocationProvinceID(SelectedLocationID);
	SelectedStateID = GetLocationStateID(SelectedLocationID);
	SelectedDuchyID = GetLocationDuchyID(SelectedLocationID);
	SelectedCountyID = GetLocationCountyID(SelectedLocationID);
	SelectedMapEntityMode = SelectionMode;
	const int32 SelectedEntityID = GetSelectedEntityID();
	if (PreviousLocationID == SelectedLocationID && PreviousProvinceID == SelectedProvinceID && PreviousStateID == SelectedStateID &&
		PreviousDuchyID == SelectedDuchyID && PreviousCountyID == SelectedCountyID && PreviousMode == SelectedMapEntityMode) return;
	for (UMaterialInstanceDynamic* MaterialInstance : SurfaceMaterialInstances)
		ApplySelectionParameters(MaterialInstance);
	for (UMaterialInstanceDynamic* MaterialInstance : BorderMaterialInstances)
		ApplySelectionParameters(MaterialInstance);
	if (PreviousMode != SelectedMapEntityMode || PreviousEntityID != SelectedEntityID)
		RequestSelectedBoundarySDFRebuild();
	if (PreviousLocationID != SelectedLocationID)
		OnLocationSelectionChanged.Broadcast(PreviousLocationID, SelectedLocationID);
	OnMapEntitySelectionChanged.Broadcast(SelectedLocationID, SelectedProvinceID, SelectedStateID, SelectedMapEntityMode, SelectedEntityID);
}

void AWorldReliefMapActor::RequestSelectedBoundarySDFRebuild(const TArray<int32>* DirtyLocationIDs)
{
	const uint64 RequestSerial = ++SelectedBoundarySDFRequestSerial;
	const double RequestStartSeconds = FPlatformTime::Seconds();
	const int32 SelectedEntityID = GetSelectedEntityID();
	if (SelectedLocationID <= 0 || SelectedEntityID <= 0)
	{
		bSelectedBoundarySDFReady = false;
		for (UMaterialInstanceDynamic* MID : SurfaceMaterialInstances) ApplySelectionParameters(MID);
		for (UMaterialInstanceDynamic* MID : BorderMaterialInstances) ApplySelectionParameters(MID);
		return;
	}

	TArray<int32> EntityByLocation;
	switch (SelectedMapEntityMode)
	{
	case EWorldMapSelectionMode::Location:
		EntityByLocation.SetNumUninitialized(LocationStateIds.Num());
		for (int32 LocationID = 0; LocationID < EntityByLocation.Num(); ++LocationID) EntityByLocation[LocationID] = LocationID;
		break;
	case EWorldMapSelectionMode::Province: EntityByLocation = LocationProvinceIds; break;
	case EWorldMapSelectionMode::State: EntityByLocation = LocationStateIds; break;
	case EWorldMapSelectionMode::Duchy: EntityByLocation = LocationDuchyTitleIds; break;
	case EWorldMapSelectionMode::County: EntityByLocation = LocationCountyTitleIds; break;
	default: return;
	}
	if (EntityByLocation.IsEmpty()) return;

	FString CsvPath = LocationBorderPathsOutputPath;
	if (FPaths::IsRelative(CsvPath)) CsvPath = FPaths::Combine(FPaths::ProjectDir(), CsvPath);
	const int32 Width = FMath::Clamp(SelectedBoundarySDFWidth, 512, 8192);
	const int32 Height = FMath::Clamp(SelectedBoundarySDFHeight, 256, 4096);
	const float MaxDistancePx = FMath::Clamp(SelectedBoundarySDFMaxDistancePx, 1.0f, 512.0f);
	const bool bCanPartialRefresh = DirtyLocationIDs && !DirtyLocationIDs->IsEmpty() &&
		bSelectedBoundarySDFTextureInitialized && bSelectedBoundarySDFReady && IsValid(SelectedBoundarySDFTexture) &&
		SelectedBoundarySDFTexture->GetSizeX() == Width && SelectedBoundarySDFTexture->GetSizeY() == Height &&
		FMath::IsNearlyEqual(SelectedBoundarySDFBuiltMaxDistancePx, MaxDistancePx);
	TArray<int32> DirtyLocationCopy;
	if (bCanPartialRefresh) DirtyLocationCopy = *DirtyLocationIDs;
	bSelectedBoundarySDFReady = false;
	for (UMaterialInstanceDynamic* MID : SurfaceMaterialInstances) ApplySelectionParameters(MID);
	for (UMaterialInstanceDynamic* MID : BorderMaterialInstances) ApplySelectionParameters(MID);

	const TWeakObjectPtr<AWorldReliefMapActor> WeakThis(this);
	Async(EAsyncExecution::ThreadPool, [WeakThis, RequestSerial, RequestStartSeconds, CsvPath, EntityByLocation = MoveTemp(EntityByLocation),
		DirtyLocationCopy = MoveTemp(DirtyLocationCopy), bCanPartialRefresh, SelectedEntityID, Width, Height, MaxDistancePx]() mutable
	{
		TArray<uint16> PackedTileValues;
		TArray<FIntPoint> TileCoordinates;
		TArray<FIntPoint> AllActiveTileCoordinates;
		FString Error;
		const bool bSuccess = WorldBorderPipeline::BuildSelectedBoundarySDF(CsvPath, EntityByLocation, SelectedEntityID,
			Width, Height, MaxDistancePx, TileCoordinates, PackedTileValues, Error,
			bCanPartialRefresh ? &DirtyLocationCopy : nullptr, &AllActiveTileCoordinates);
		AsyncTask(ENamedThreads::GameThread, [WeakThis, RequestSerial, RequestStartSeconds, bSuccess, Error = MoveTemp(Error),
			bCanPartialRefresh, PackedTileValues = MoveTemp(PackedTileValues), TileCoordinates = MoveTemp(TileCoordinates),
			AllActiveTileCoordinates = MoveTemp(AllActiveTileCoordinates)]() mutable
		{
			AWorldReliefMapActor* Actor = WeakThis.Get();
			if (!IsValid(Actor) || Actor->SelectedBoundarySDFRequestSerial != RequestSerial) return;
			if (!bSuccess)
			{
				UE_LOG(LogTemp, Warning, TEXT("Selected-boundary SDF rebuild failed: %s"), *Error);
				return;
			}
			Actor->UploadSelectedBoundarySDF(MoveTemp(PackedTileValues), MoveTemp(TileCoordinates),
				MoveTemp(AllActiveTileCoordinates), bCanPartialRefresh, RequestSerial, RequestStartSeconds);
		});
	});
}

void AWorldReliefMapActor::UploadSelectedBoundarySDF(TArray<uint16>&& PackedTileValues, TArray<FIntPoint>&& TileCoordinates,
	TArray<FIntPoint>&& AllActiveTileCoordinates, const bool bPartialRefresh, const uint64 RequestSerial, const double RequestStartSeconds)
{
	const double UploadStartSeconds = FPlatformTime::Seconds();
	if (RequestSerial != SelectedBoundarySDFRequestSerial) return;
	const int32 Width = FMath::Clamp(SelectedBoundarySDFWidth, 512, 8192);
	const int32 Height = FMath::Clamp(SelectedBoundarySDFHeight, 256, 4096);
	const int32 TileSize = WorldBorderPipeline::RuntimeSelectedSDFTileSize;
	const int32 TilePixelCount = TileSize * TileSize;
	if (PackedTileValues.Num() != TileCoordinates.Num() * TilePixelCount) return;

	bool bCreatedTexture = false;
	if (!SelectedBoundarySDFTexture || SelectedBoundarySDFTexture->GetSizeX() != Width || SelectedBoundarySDFTexture->GetSizeY() != Height)
	{
		SelectedBoundarySDFTexture = UTexture2D::CreateTransient(Width, Height, PF_G16);
		if (!SelectedBoundarySDFTexture) return;
		SelectedBoundarySDFTexture->SRGB = false;
		SelectedBoundarySDFTexture->NeverStream = true;
		SelectedBoundarySDFTexture->Filter = TF_Bilinear;
		SelectedBoundarySDFTexture->MipGenSettings = TMGS_NoMipmaps;
		SelectedBoundarySDFTexture->AddressX = TA_Wrap;
		SelectedBoundarySDFTexture->AddressY = TA_Clamp;
		SelectedBoundarySDFTexture->UpdateResource();
		bSelectedBoundarySDFTextureInitialized = false;
		bCreatedTexture = true;
	}

	const int32 TilesX = FMath::DivideAndRoundUp(Width, TileSize);
	const int32 TilesY = FMath::DivideAndRoundUp(Height, TileSize);
	const bool bFullUpload = bCreatedTexture || !bSelectedBoundarySDFTextureInitialized;
	TArray<int32> TileIndexByMapCoordinate;
	TileIndexByMapCoordinate.Init(INDEX_NONE, TilesX * TilesY);
	for (int32 TileIndex = 0; TileIndex < TileCoordinates.Num(); ++TileIndex)
	{
		const FIntPoint& Coordinate = TileCoordinates[TileIndex];
		if (Coordinate.X < 0 || Coordinate.X >= TilesX || Coordinate.Y < 0 || Coordinate.Y >= TilesY) continue;
		TileIndexByMapCoordinate[Coordinate.Y * TilesX + Coordinate.X] = TileIndex;
	}
	TArray<FIntPoint> NewActiveTiles;
	NewActiveTiles.Reserve(AllActiveTileCoordinates.Num());
	for (const FIntPoint& Coordinate : AllActiveTileCoordinates)
		if (Coordinate.X >= 0 && Coordinate.X < TilesX && Coordinate.Y >= 0 && Coordinate.Y < TilesY)
			NewActiveTiles.Add(Coordinate);

	TArray<FUpdateTextureRegion2D> Regions;
	TArray<uint16> StagingValues;
	int32 StagingWidth = Width;
	if (bFullUpload)
	{
		StagingValues.Init(MAX_uint16, Width * Height);
		for (int32 TileIndex = 0; TileIndex < NewActiveTiles.Num(); ++TileIndex)
		{
			const FIntPoint& Tile = NewActiveTiles[TileIndex];
			const int32 CopyWidth = FMath::Min(TileSize, Width - Tile.X * TileSize);
			const int32 CopyHeight = FMath::Min(TileSize, Height - Tile.Y * TileSize);
			const uint16* TileSource = PackedTileValues.GetData() + TileIndex * TilePixelCount;
			for (int32 Row = 0; Row < CopyHeight; ++Row)
				FMemory::Memcpy(StagingValues.GetData() + (Tile.Y * TileSize + Row) * Width + Tile.X * TileSize,
					TileSource + Row * TileSize, CopyWidth * sizeof(uint16));
		}
		Regions.Emplace(0, 0, 0, 0, Width, Height);
	}
	else
	{
		TArray<uint8> DirtyTiles;
		DirtyTiles.Init(0, TilesX * TilesY);
		auto MarkTiles = [&DirtyTiles, TilesX, TilesY](const TArray<FIntPoint>& Tiles)
		{
			for (const FIntPoint& Tile : Tiles)
				if (Tile.X >= 0 && Tile.X < TilesX && Tile.Y >= 0 && Tile.Y < TilesY)
					DirtyTiles[Tile.Y * TilesX + Tile.X] = 1;
		};
		if (bPartialRefresh)
			MarkTiles(TileCoordinates);
		else
		{
			MarkTiles(SelectedBoundarySDFActiveTiles);
			MarkTiles(NewActiveTiles);
		}
		struct FTileRun { int32 TileY; int32 FirstTileX; int32 TileCount; };
		TArray<FTileRun> Runs;
		int32 MaxRunWidth = 0;
		for (int32 TileY = 0; TileY < TilesY; ++TileY)
		{
			int32 TileX = 0;
			while (TileX < TilesX)
			{
				while (TileX < TilesX && DirtyTiles[TileY * TilesX + TileX] == 0) ++TileX;
				if (TileX >= TilesX) break;
				const int32 FirstTileX = TileX;
				while (TileX < TilesX && DirtyTiles[TileY * TilesX + TileX] != 0) ++TileX;
				const int32 RunWidth = TileX - FirstTileX;
				Runs.Add({TileY, FirstTileX, RunWidth});
				MaxRunWidth = FMath::Max(MaxRunWidth, RunWidth);
			}
		}
		StagingWidth = MaxRunWidth * TileSize;
		if (!Runs.IsEmpty()) StagingValues.Init(MAX_uint16, StagingWidth * TileSize * Runs.Num());
		for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
		{
			const FTileRun& Run = Runs[RunIndex];
			const int32 SrcY = RunIndex * TileSize;
			for (int32 OffsetX = 0; OffsetX < Run.TileCount; ++OffsetX)
			{
				const int32 TileMapIndex = Run.TileY * TilesX + Run.FirstTileX + OffsetX;
				const int32* TileDataIndex = TileIndexByMapCoordinate.IsValidIndex(TileMapIndex) ? &TileIndexByMapCoordinate[TileMapIndex] : nullptr;
				if (!TileDataIndex || *TileDataIndex == INDEX_NONE) continue; // Previous selection: leave this staging tile saturated to clear it.
				const uint16* TileSource = PackedTileValues.GetData() + *TileDataIndex * TilePixelCount;
				const int32 CopyWidth = FMath::Min(TileSize, Width - (Run.FirstTileX + OffsetX) * TileSize);
				const int32 CopyHeight = FMath::Min(TileSize, Height - Run.TileY * TileSize);
				for (int32 Row = 0; Row < CopyHeight; ++Row)
					FMemory::Memcpy(StagingValues.GetData() + (SrcY + Row) * StagingWidth + OffsetX * TileSize,
						TileSource + Row * TileSize, CopyWidth * sizeof(uint16));
			}
			const int32 DestX = Run.FirstTileX * TileSize;
			const int32 DestY = Run.TileY * TileSize;
			const int32 RegionWidth = FMath::Min(Width - DestX, Run.TileCount * TileSize);
			const int32 RegionHeight = FMath::Min(TileSize, Height - DestY);
			Regions.Emplace(DestX, DestY, 0, SrcY, RegionWidth, RegionHeight);
		}
	}

	if (!Regions.IsEmpty())
	{
		const SIZE_T DataBytes = static_cast<SIZE_T>(StagingValues.Num()) * sizeof(uint16);
		uint8* UploadData = static_cast<uint8*>(FMemory::Malloc(DataBytes));
		FUpdateTextureRegion2D* RegionData = static_cast<FUpdateTextureRegion2D*>(FMemory::Malloc(Regions.Num() * sizeof(FUpdateTextureRegion2D)));
		if (!UploadData || !RegionData)
		{
			if (UploadData) FMemory::Free(UploadData);
			if (RegionData) FMemory::Free(RegionData);
			return;
		}
		FMemory::Memcpy(UploadData, StagingValues.GetData(), DataBytes);
		FMemory::Memcpy(RegionData, Regions.GetData(), Regions.Num() * sizeof(FUpdateTextureRegion2D));
		SelectedBoundarySDFTexture->UpdateTextureRegions(0, static_cast<uint32>(Regions.Num()), RegionData, StagingWidth * sizeof(uint16), sizeof(uint16), UploadData,
			[](uint8* SourceData, const FUpdateTextureRegion2D* CompletedRegions)
			{
				FMemory::Free(SourceData);
				FMemory::Free(const_cast<FUpdateTextureRegion2D*>(CompletedRegions));
			});
		bSelectedBoundarySDFTextureInitialized = true;
	}
	uint64 UpdatedGPUBytes = 0;
	for (const FUpdateTextureRegion2D& Region : Regions)
		UpdatedGPUBytes += static_cast<uint64>(Region.Width) * Region.Height * sizeof(uint16);
	SelectedBoundarySDFActiveTiles = MoveTemp(NewActiveTiles);
	SelectedBoundarySDFBuiltMaxDistancePx = FMath::Clamp(SelectedBoundarySDFMaxDistancePx, 1.0f, 512.0f);
	bSelectedBoundarySDFReady = true;
	for (UMaterialInstanceDynamic* MID : SurfaceMaterialInstances) ApplySelectionParameters(MID);
	for (UMaterialInstanceDynamic* MID : BorderMaterialInstances) ApplySelectionParameters(MID);
	UE_LOG(LogTemp, Display, TEXT("Selected SDF upload entity %d: request-to-upload-queue %.1f ms, sparse upload preparation %.1f ms, %d regions / %llu GPU bytes / %.2f MiB staging, %d active tiles."),
		GetSelectedEntityID(), (FPlatformTime::Seconds() - RequestStartSeconds) * 1000.0,
		(FPlatformTime::Seconds() - UploadStartSeconds) * 1000.0, Regions.Num(), UpdatedGPUBytes,
		static_cast<double>(StagingValues.Num() * sizeof(uint16)) / (1024.0 * 1024.0), SelectedBoundarySDFActiveTiles.Num());
}

void AWorldReliefMapActor::RequestRuntimeStateBorderSDFUpdate(const TArray<int32>& DirtyLocationIDs)
{
	if (DirtyLocationIDs.IsEmpty()) return;
	if (!RuntimeStateBorderSDF8KTexture)
	{
		UTexture2D* SourceTexture = StateBorderSDF8KTexture;
		if (!SourceTexture)
			SourceTexture = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Materials/Textures/StateBorderSDF8K.StateBorderSDF8K"));
		if (!SourceTexture || SourceTexture->GetSizeX() != 8192 || SourceTexture->GetSizeY() != 4096 ||
			!SourceTexture->GetPlatformData() || SourceTexture->GetPlatformData()->PixelFormat != PF_G16)
		{
			UE_LOG(LogTemp, Warning, TEXT("Runtime state-border SDF update skipped: StateBorderSDF8K must be an 8192x4096, uncompressed R16/G16 texture."));
			return;
		}
		// Update the loaded texture resource in place. This is a runtime RHI update;
		// it does not modify or save the imported content asset.
		RuntimeStateBorderSDF8KTexture = SourceTexture;
		for (UMaterialInstanceDynamic* MID : SurfaceMaterialInstances) if (IsValid(MID)) ApplySelectionParameters(MID);
		for (UMaterialInstanceDynamic* MID : BorderMaterialInstances) if (IsValid(MID)) ApplySelectionParameters(MID);
	}
	for (const int32 LocationID : DirtyLocationIDs)
		if (LocationID > 0) PendingStateBorderSDFDirtyLocationIDs.Add(LocationID);
	ScheduleRuntimeStateBorderSDFUpdate();
}

void AWorldReliefMapActor::ScheduleRuntimeStateBorderSDFUpdate()
{
	if (bStateBorderSDFUpdateInFlight || PendingStateBorderSDFDirtyLocationIDs.IsEmpty() || !RuntimeStateBorderSDF8KTexture) return;
	bStateBorderSDFUpdateInFlight = true;
	TArray<int32> DirtyLocationIDs = PendingStateBorderSDFDirtyLocationIDs.Array();
	PendingStateBorderSDFDirtyLocationIDs.Reset();
	DirtyLocationIDs.Sort();
	const TArray<int32> StateSnapshot = LocationStateIds;
	FString CsvPath = LocationBorderPathsOutputPath;
	if (FPaths::IsRelative(CsvPath)) CsvPath = FPaths::Combine(FPaths::ProjectDir(), CsvPath);
	const float MaxDistancePx = FMath::Clamp(StateBorderSDF8KMaxDistancePx, 1.0f, 256.0f);
	const TWeakObjectPtr<AWorldReliefMapActor> WeakThis(this);
	Async(EAsyncExecution::ThreadPool, [WeakThis, CsvPath, DirtyLocationIDs = MoveTemp(DirtyLocationIDs), StateSnapshot, MaxDistancePx]() mutable
	{
		TArray<FIntPoint> TileCoordinates;
		TArray<uint16> PackedTileValues;
		FString Error;
		const bool bSuccess = WorldBorderPipeline::BuildIncrementalStateBorderSDF(
			CsvPath, StateSnapshot, DirtyLocationIDs, 8192, 4096, MaxDistancePx,
			TileCoordinates, PackedTileValues, Error);
		AsyncTask(ENamedThreads::GameThread, [WeakThis, bSuccess, Error = MoveTemp(Error), RetryLocationIDs = DirtyLocationIDs,
			TileCoordinates = MoveTemp(TileCoordinates), PackedTileValues = MoveTemp(PackedTileValues)]() mutable
		{
			AWorldReliefMapActor* Actor = WeakThis.Get();
			if (!IsValid(Actor)) return;
			Actor->bStateBorderSDFUpdateInFlight = false;
			if (bSuccess)
				Actor->UploadRuntimeStateBorderSDFTiles(MoveTemp(TileCoordinates), MoveTemp(PackedTileValues));
			else
			{
				UE_LOG(LogTemp, Warning, TEXT("Runtime state-border SDF update failed: %s"), *Error);
				for (const int32 LocationID : RetryLocationIDs) Actor->PendingStateBorderSDFDirtyLocationIDs.Add(LocationID);
			}
			// Changes received while the worker was busy are queued and computed
			// against the newest ownership snapshot in the next pass. A failed pass
			// stays queued and will retry on the next ownership change.
			if (bSuccess) Actor->ScheduleRuntimeStateBorderSDFUpdate();
		});
	});
}

void AWorldReliefMapActor::UploadRuntimeStateBorderSDFTiles(TArray<FIntPoint>&& TileCoordinates, TArray<uint16>&& PackedTileValues)
{
	UTexture2D* Texture = RuntimeStateBorderSDF8KTexture;
	constexpr int32 TileSize = WorldBorderPipeline::RuntimeSelectedSDFTileSize;
	const int32 TilePixelCount = TileSize * TileSize;
	if (!IsValid(Texture) || TileCoordinates.IsEmpty() || PackedTileValues.Num() != TileCoordinates.Num() * TilePixelCount) return;

	TArray<FUpdateTextureRegion2D> Regions;
	Regions.Reserve(TileCoordinates.Num());
	for (int32 TileIndex = 0; TileIndex < TileCoordinates.Num(); ++TileIndex)
	{
		const FIntPoint& Tile = TileCoordinates[TileIndex];
		if (Tile.X < 0 || Tile.X >= 8192 / TileSize || Tile.Y < 0 || Tile.Y >= 4096 / TileSize) continue;
		Regions.Emplace(Tile.X * TileSize, Tile.Y * TileSize, 0, TileIndex * TileSize, TileSize, TileSize);
	}
	if (Regions.IsEmpty()) return;
	const SIZE_T DataBytes = static_cast<SIZE_T>(PackedTileValues.Num()) * sizeof(uint16);
	uint8* UploadData = static_cast<uint8*>(FMemory::Malloc(DataBytes));
	FUpdateTextureRegion2D* RegionData = static_cast<FUpdateTextureRegion2D*>(FMemory::Malloc(Regions.Num() * sizeof(FUpdateTextureRegion2D)));
	if (!UploadData || !RegionData)
	{
		if (UploadData) FMemory::Free(UploadData);
		if (RegionData) FMemory::Free(RegionData);
		return;
	}
	FMemory::Memcpy(UploadData, PackedTileValues.GetData(), DataBytes);
	FMemory::Memcpy(RegionData, Regions.GetData(), Regions.Num() * sizeof(FUpdateTextureRegion2D));
	Texture->UpdateTextureRegions(0, static_cast<uint32>(Regions.Num()), RegionData,
		TileSize * sizeof(uint16), sizeof(uint16), UploadData,
		[](uint8* SourceData, const FUpdateTextureRegion2D* CompletedRegions)
		{
			FMemory::Free(SourceData);
			FMemory::Free(const_cast<FUpdateTextureRegion2D*>(CompletedRegions));
		});
	uint64 UpdatedBytes = 0;
	for (const FUpdateTextureRegion2D& Region : Regions)
		UpdatedBytes += static_cast<uint64>(Region.Width) * Region.Height * sizeof(uint16);
	UE_LOG(LogTemp, Display, TEXT("Runtime StateBorderSDF8K texture updated: %d tiles / %d regions / %llu GPU bytes / %.2f MiB staging."),
		TileCoordinates.Num(), Regions.Num(), UpdatedBytes, static_cast<double>(DataBytes) / (1024.0 * 1024.0));
}

void AWorldReliefMapActor::SetMapSelectionMode(const EWorldMapSelectionMode SelectionMode)
{
	if (SelectionMode != EWorldMapSelectionMode::State && SelectionMode != EWorldMapSelectionMode::Duchy && SelectionMode != EWorldMapSelectionMode::County) return;
	MapModeSelection = SelectionMode;
	TerrainOverlayMode = EWorldMapTerrainOverlayMode::None;
	UpdateStateLabelVisibility();
	if (CameraZoomLevel >= 2.0f)
		SetSelectedMapEntity(SelectedLocationID, SelectionMode);
	else
	{
		for (UMaterialInstanceDynamic* MaterialInstance : SurfaceMaterialInstances) ApplySelectionParameters(MaterialInstance);
		for (UMaterialInstanceDynamic* MaterialInstance : BorderMaterialInstances) ApplySelectionParameters(MaterialInstance);
	}
}

void AWorldReliefMapActor::SetTerrainOverlayMode(const EWorldMapTerrainOverlayMode OverlayMode)
{
	TerrainOverlayMode = TerrainOverlayMode == OverlayMode ? EWorldMapTerrainOverlayMode::None : OverlayMode;
	for (UMaterialInstanceDynamic* MaterialInstance : SurfaceMaterialInstances)
		if (IsValid(MaterialInstance)) ApplySelectionParameters(MaterialInstance);
	for (UMaterialInstanceDynamic* MaterialInstance : BorderMaterialInstances)
		if (IsValid(MaterialInstance)) ApplySelectionParameters(MaterialInstance);
}

void AWorldReliefMapActor::UpdateStateLabelVisibility()
{
	const bool bAtKingdomScale = CameraZoomLevel >= 2.0f;
	const bool bShowStates = bAtKingdomScale && MapModeSelection == EWorldMapSelectionMode::State;
	const bool bShowDuchies = bAtKingdomScale && MapModeSelection == EWorldMapSelectionMode::Duchy;
	const bool bShowCounties = bAtKingdomScale && MapModeSelection == EWorldMapSelectionMode::County;
	auto SetLabelVisibility = [](UProceduralMeshComponent* Component, const bool bVisible)
	{
		if (!IsValid(Component)) return;
		Component->SetVisibility(bVisible, true);
		Component->SetHiddenInGame(!bVisible, true);
	};
	SetLabelVisibility(StateLabelMeshComponent, bShowStates);
	SetLabelVisibility(DuchyLabelMeshComponent, bShowDuchies);
	SetLabelVisibility(CountyLabelMeshComponent, bShowCounties);
}

int32 AWorldReliefMapActor::SelectLocationAtMapUV(const FVector2D MapUV)
{
	const int32 LocationID = GetLocationIDAtMapUV(MapUV);
	SetSelectedLocationID(LocationID);
	return LocationID;
}

int32 AWorldReliefMapActor::SelectLocationAtWorldPosition(const FVector WorldPosition)
{
	const int32 LocationID = GetLocationIDAtWorldPosition(WorldPosition);
	SetSelectedLocationID(LocationID);
	return LocationID;
}

int32 AWorldReliefMapActor::SelectLocationAlongRay(const FVector RayOrigin, const FVector RayDirection)
{
	return SelectMapEntityAlongRay(RayOrigin, RayDirection, EWorldMapSelectionMode::Location);
}

int32 AWorldReliefMapActor::SelectMapEntityAlongRay(const FVector RayOrigin, const FVector RayDirection, const EWorldMapSelectionMode SelectionMode)
{
	const FVector Direction = RayDirection.GetSafeNormal();
	if (Direction.IsNearlyZero()) return 0;
	const FTransform MapTransform = GetActorTransform();
	const FVector PlaneOrigin = MapTransform.TransformPosition(FVector::ZeroVector);
	const FVector PlaneNormal = MapTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	const double Denominator = FVector::DotProduct(Direction, PlaneNormal);
	if (FMath::IsNearlyZero(Denominator)) return 0;
	const double Distance = FVector::DotProduct(PlaneOrigin - RayOrigin, PlaneNormal) / Denominator;
	if (Distance < 0.0) return 0;
	const int32 LocationID = GetLocationIDAtWorldPosition(RayOrigin + Direction * Distance);
	SetSelectedMapEntity(LocationID, SelectionMode);
	return GetSelectedEntityID();
}

int32 AWorldReliefMapActor::GetLocationProvinceID(const int32 LocationID) const
{
	return LocationProvinceIds.IsValidIndex(LocationID) ? LocationProvinceIds[LocationID] : 0;
}

int32 AWorldReliefMapActor::GetLocationRegionID(const int32 LocationID) const
{
	return LocationRegionIds.IsValidIndex(LocationID) ? LocationRegionIds[LocationID] : 0;
}

int32 AWorldReliefMapActor::GetLocationStateID(const int32 LocationID) const
{
	return LocationStateIds.IsValidIndex(LocationID) ? LocationStateIds[LocationID] : 0;
}

int32 AWorldReliefMapActor::GetLocationFeudalTitleID(const int32 LocationID) const
{
	return LocationFeudalTitleIds.IsValidIndex(LocationID) ? LocationFeudalTitleIds[LocationID] : 0;
}

int32 AWorldReliefMapActor::GetLocationDuchyID(const int32 LocationID) const
{
	return LocationDuchyTitleIds.IsValidIndex(LocationID) ? LocationDuchyTitleIds[LocationID] : 0;
}

int32 AWorldReliefMapActor::GetLocationCountyID(const int32 LocationID) const
{
	return LocationCountyTitleIds.IsValidIndex(LocationID) ? LocationCountyTitleIds[LocationID] : 0;
}

EWorldMapOwnershipScope AWorldReliefMapActor::GetLocationTitleOwnershipScope(const int32 LocationID, const int32 TitleID) const
{
	if (TitleID <= 0 || !LocationFeudalTitleIds.IsValidIndex(LocationID)) return EWorldMapOwnershipScope::None;
	int32 CursorTitleID = LocationFeudalTitleIds[LocationID];
	if (CursorTitleID <= 0) return EWorldMapOwnershipScope::None;
	if (CursorTitleID == TitleID) return EWorldMapOwnershipScope::Direct;
	TSet<int32> VisitedTitles;
	for (int32 Depth = 1; Depth <= FeudalTitles.Num(); ++Depth)
	{
		if (VisitedTitles.Contains(CursorTitleID)) return EWorldMapOwnershipScope::None;
		VisitedTitles.Add(CursorTitleID);
		const FWorldMapFeudalTitleEntity* Cursor = FeudalTitles.FindByPredicate([CursorTitleID](const FWorldMapFeudalTitleEntity& Entry)
			{ return Entry.TitleID == CursorTitleID; });
		if (!Cursor || Cursor->LiegeTitleID <= 0) return EWorldMapOwnershipScope::None;
		CursorTitleID = Cursor->LiegeTitleID;
		if (CursorTitleID == TitleID)
			return Depth == 1 ? EWorldMapOwnershipScope::Vassal : EWorldMapOwnershipScope::TransitiveVassal;
	}
	return EWorldMapOwnershipScope::None;
}

EWorldMapOwnershipScope AWorldReliefMapActor::GetLocationStateOwnershipScope(const int32 LocationID, const int32 StateID) const
{
	if (StateID <= 0 || !LocationStateIds.IsValidIndex(LocationID)) return EWorldMapOwnershipScope::None;
	int32 OwnershipDepth = 0;
	if (LocationFeudalTitleIds.IsValidIndex(LocationID) && LocationFeudalTitleIds[LocationID] > 0)
	{
		int32 CursorTitleID = LocationFeudalTitleIds[LocationID];
		TSet<int32> VisitedTitles;
		for (int32 Depth = 0; CursorTitleID > 0 && Depth <= FeudalTitles.Num(); ++Depth)
		{
			if (VisitedTitles.Contains(CursorTitleID)) return EWorldMapOwnershipScope::None;
			VisitedTitles.Add(CursorTitleID);
			const FWorldMapFeudalTitleEntity* CursorTitle = FeudalTitles.FindByPredicate([CursorTitleID](const FWorldMapFeudalTitleEntity& Entry)
				{ return Entry.TitleID == CursorTitleID; });
			if (!CursorTitle) return EWorldMapOwnershipScope::None;
			++OwnershipDepth; // each title is held by its liege, and ultimately by its sovereign state
			CursorTitleID = CursorTitle->LiegeTitleID;
		}
	}
	int32 CursorStateID = LocationStateIds[LocationID];
	if (CursorStateID <= 0) return EWorldMapOwnershipScope::None;
	if (CursorStateID == StateID)
		return OwnershipDepth == 0 ? EWorldMapOwnershipScope::Direct :
			(OwnershipDepth == 1 ? EWorldMapOwnershipScope::Vassal : EWorldMapOwnershipScope::TransitiveVassal);
	TSet<int32> VisitedStates;
	for (int32 Depth = 1; Depth <= StateEntities.Num(); ++Depth)
	{
		if (VisitedStates.Contains(CursorStateID)) return EWorldMapOwnershipScope::None;
		VisitedStates.Add(CursorStateID);
		const FWorldMapStateEntity* Cursor = StateEntities.FindByPredicate([CursorStateID](const FWorldMapStateEntity& Entry)
			{ return Entry.StateID == CursorStateID; });
		if (!Cursor || Cursor->SovereignStateID <= 0) return EWorldMapOwnershipScope::None;
		CursorStateID = Cursor->SovereignStateID;
		if (CursorStateID == StateID)
		{
			const int32 TotalDepth = OwnershipDepth + Depth;
			return TotalDepth == 1 ? EWorldMapOwnershipScope::Vassal : EWorldMapOwnershipScope::TransitiveVassal;
		}
	}
	return EWorldMapOwnershipScope::None;
}

int32 AWorldReliefMapActor::GetSelectedEntityID() const
{
	switch (SelectedMapEntityMode)
	{
	case EWorldMapSelectionMode::Province: return SelectedProvinceID;
	case EWorldMapSelectionMode::State: return SelectedStateID;
	case EWorldMapSelectionMode::Duchy: return SelectedDuchyID;
	case EWorldMapSelectionMode::County: return SelectedCountyID;
	default: return SelectedLocationID;
	}
}

int64 AWorldReliefMapActor::GetStatePopulation(const int32 StateID) const
{
	if (StateID <= 0) return 0;
	int64 Population = 0;
	const int32 MaxLocationID = FMath::Min(LocationStateIds.Num(), LocationProfileCacheByID.Num()) - 1;
	for (int32 LocationID = 1; LocationID <= MaxLocationID; ++LocationID)
		if (LocationStateIds[LocationID] == StateID) Population += LocationProfileCacheByID[LocationID].EstimatedPopulation;
	return Population;
}

int32 AWorldReliefMapActor::GetStateLocationCount(const int32 StateID) const
{
	if (StateID <= 0) return 0;
	int32 Count = 0;
	for (int32 LocationID = 1; LocationID < LocationStateIds.Num(); ++LocationID)
		if (LocationStateIds[LocationID] == StateID) ++Count;
	return Count;
}

bool AWorldReliefMapActor::AnnexAnyAdjacentDuchyOrState(const int32 StateID)
{
	const double TotalStartedAt = FPlatformTime::Seconds();
	if (StateID <= 0 || !StateEntities.ContainsByPredicate([StateID](const FWorldMapStateEntity& Entry) { return Entry.StateID == StateID; }))
	{
		UE_LOG(LogTemp, Warning, TEXT("Test annexation aborted: invalid player StateID %d."), StateID);
		return false;
	}

	const double CacheStartedAt = FPlatformTime::Seconds();
	if (CachedLocationNeighbors.Num() != LocationStateIds.Num() || CachedLocationIDsByState.Num() <= StateID)
		RebuildStateLabelRuntimeCaches();
	const double CacheBuildMs = (FPlatformTime::Seconds() - CacheStartedAt) * 1000.0;

	TSet<int32> RealmStateIDs;
	TArray<int32> PendingRealmStates{ StateID };
	while (!PendingRealmStates.IsEmpty())
	{
		const int32 CurrentStateID = PendingRealmStates.Pop(EAllowShrinking::No);
		if (CurrentStateID <= 0 || RealmStateIDs.Contains(CurrentStateID)) continue;
		RealmStateIDs.Add(CurrentStateID);
		const FWorldMapStateEntity* CurrentState = StateEntities.FindByPredicate([CurrentStateID](const FWorldMapStateEntity& Entry)
			{ return Entry.StateID == CurrentStateID; });
		if (CurrentState)
			for (const int32 VassalStateID : CurrentState->VassalStateIDs) PendingRealmStates.Add(VassalStateID);
	}

	struct FAnnexCandidate
	{
		int32 EntityID = 0;
		int32 SovereignStateID = 0;
		bool bDuchy = false;
	};
	TArray<FAnnexCandidate> Candidates;
	TSet<int32> SeenStateIDs;
	TSet<int32> SeenDuchyIDs;
	const double SearchStartedAt = FPlatformTime::Seconds();
	int32 RealmLocationCount = 0;
	for (const int32 RealmStateID : RealmStateIDs)
	{
		if (!CachedLocationIDsByState.IsValidIndex(RealmStateID)) continue;
		for (const int32 LocationID : CachedLocationIDsByState[RealmStateID])
		{
			++RealmLocationCount;
			if (!CachedLocationNeighbors.IsValidIndex(LocationID)) continue;
			for (const int32 NeighborID : CachedLocationNeighbors[LocationID])
			{
				const int32 NeighborStateID = GetLocationStateID(NeighborID);
				if (NeighborStateID <= 0 || RealmStateIDs.Contains(NeighborStateID)) continue;

				if (!SeenStateIDs.Contains(NeighborStateID))
				{
					SeenStateIDs.Add(NeighborStateID);
					Candidates.Add({ NeighborStateID, NeighborStateID, false });
				}

				const int32 DuchyID = GetLocationDuchyID(NeighborID);
				if (DuchyID > 0 && !SeenDuchyIDs.Contains(DuchyID))
				{
					const FWorldMapFeudalTitleEntity* Duchy = FeudalTitles.FindByPredicate([DuchyID](const FWorldMapFeudalTitleEntity& Entry)
						{ return Entry.TitleID == DuchyID && Entry.Rank == EWorldMapFeudalRank::Duchy; });
					if (Duchy && !RealmStateIDs.Contains(Duchy->SovereignStateID))
					{
						SeenDuchyIDs.Add(DuchyID);
						Candidates.Add({ DuchyID, NeighborStateID, true });
					}
				}
			}
		}
	}
	const double CandidateSearchMs = (FPlatformTime::Seconds() - SearchStartedAt) * 1000.0;
	if (Candidates.IsEmpty())
	{
		UE_LOG(LogTemp, Display, TEXT("Test annexation: no adjacent foreign duchy/state for State %d (realm states=%d, locations=%d, cache %.2f ms, search %.2f ms, total %.2f ms)."),
			StateID, RealmStateIDs.Num(), RealmLocationCount, CacheBuildMs, CandidateSearchMs,
			(FPlatformTime::Seconds() - TotalStartedAt) * 1000.0);
		return false;
	}

	const FAnnexCandidate Target = Candidates[FMath::RandRange(0, Candidates.Num() - 1)];
	TArray<int32> TargetLocationIDs;
	TargetLocationIDs.Reserve(Target.bDuchy ? 128 : GetStateLocationCount(Target.EntityID));
	const double CollectionStartedAt = FPlatformTime::Seconds();
	for (int32 LocationID = 1; LocationID < LocationStateIds.Num(); ++LocationID)
	{
		if (Target.bDuchy)
		{
			if (GetLocationDuchyID(LocationID) == Target.EntityID && !RealmStateIDs.Contains(GetLocationStateID(LocationID)))
				TargetLocationIDs.Add(LocationID);
		}
		else if (LocationStateIds[LocationID] == Target.EntityID)
		{
			TargetLocationIDs.Add(LocationID);
		}
	}
	const double LocationCollectionMs = (FPlatformTime::Seconds() - CollectionStartedAt) * 1000.0;
	if (TargetLocationIDs.IsEmpty())
	{
		UE_LOG(LogTemp, Warning, TEXT("Test annexation found target %s %d but no transferable locations (candidate search %.2f ms, collection %.2f ms, total %.2f ms)."),
			Target.bDuchy ? TEXT("Duchy") : TEXT("State"), Target.EntityID, CandidateSearchMs, LocationCollectionMs,
			(FPlatformTime::Seconds() - TotalStartedAt) * 1000.0);
		return false;
	}

	UE_LOG(LogTemp, Display, TEXT("Test annexation target: %s %d (former State %d), %d locations; candidates=%d, realm=%d states/%d locations; cache %.2f ms, search %.2f ms, collect %.2f ms."),
		Target.bDuchy ? TEXT("Duchy") : TEXT("State"), Target.EntityID, Target.SovereignStateID,
		TargetLocationIDs.Num(), Candidates.Num(), RealmStateIDs.Num(), RealmLocationCount,
		CacheBuildMs, CandidateSearchMs, LocationCollectionMs);

	const double OwnershipStartedAt = FPlatformTime::Seconds();
	SetLocationsStateOwner(TargetLocationIDs, StateID);
	const double OwnershipUpdateMs = (FPlatformTime::Seconds() - OwnershipStartedAt) * 1000.0;
	UE_LOG(LogTemp, Display, TEXT("Test annexation completed: %s %d -> State %d, %d locations; owner update call %.2f ms, total %.2f ms. Detailed lookup/SDF timings are logged by the ownership update."),
		Target.bDuchy ? TEXT("Duchy") : TEXT("State"), Target.EntityID, StateID, TargetLocationIDs.Num(),
		OwnershipUpdateMs, (FPlatformTime::Seconds() - TotalStartedAt) * 1000.0);
	return true;
}

int64 AWorldReliefMapActor::GetFeudalTitlePopulation(const int32 TitleID, const bool bIncludeVassals) const
{
	TSet<int32> LocationIDs;
	TSet<int32> VisitedTitles;
	TArray<int32> PendingTitles{ TitleID };
	while (!PendingTitles.IsEmpty())
	{
		const int32 CurrentTitleID = PendingTitles.Pop(EAllowShrinking::No);
		if (CurrentTitleID <= 0 || VisitedTitles.Contains(CurrentTitleID)) continue;
	VisitedTitles.Add(CurrentTitleID);
		const FWorldMapFeudalTitleEntity* Title = FeudalTitles.FindByPredicate([CurrentTitleID](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == CurrentTitleID; });
		if (!Title) continue;
		for (const int32 LocationID : Title->DirectLocationIDs) LocationIDs.Add(LocationID);
		if (bIncludeVassals)
			for (const int32 VassalID : Title->VassalTitleIDs) PendingTitles.Add(VassalID);
	}
	int64 Population = 0;
	for (const int32 LocationID : LocationIDs)
		if (LocationProfileCacheByID.IsValidIndex(LocationID)) Population += LocationProfileCacheByID[LocationID].EstimatedPopulation;
	return Population;
}

int32 AWorldReliefMapActor::GetFeudalTitleLocationCount(const int32 TitleID, const bool bIncludeVassals) const
{
	TSet<int32> LocationIDs;
	TSet<int32> VisitedTitles;
	TArray<int32> PendingTitles{ TitleID };
	while (!PendingTitles.IsEmpty())
	{
		const int32 CurrentTitleID = PendingTitles.Pop(EAllowShrinking::No);
		if (CurrentTitleID <= 0 || VisitedTitles.Contains(CurrentTitleID)) continue;
		VisitedTitles.Add(CurrentTitleID);
		const FWorldMapFeudalTitleEntity* Title = FeudalTitles.FindByPredicate([CurrentTitleID](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == CurrentTitleID; });
		if (!Title) continue;
		for (const int32 LocationID : Title->DirectLocationIDs) LocationIDs.Add(LocationID);
		if (bIncludeVassals)
			for (const int32 VassalID : Title->VassalTitleIDs) PendingTitles.Add(VassalID);
	}
	return LocationIDs.Num();
}

void AWorldReliefMapActor::SetLocationStateOwner(const int32 LocationID, const int32 StateID)
{
	SetLocationsStateOwner(TArray<int32>{LocationID}, StateID);
}

bool AWorldReliefMapActor::SetStateSovereign(const int32 StateID, const int32 SovereignStateID)
{
	if (StateID <= 0 || StateID == SovereignStateID || SovereignStateID < 0) return false;
	FWorldMapStateEntity* State = StateEntities.FindByPredicate([StateID](const FWorldMapStateEntity& Entry) { return Entry.StateID == StateID; });
	if (!State) return false;

	FWorldMapStateEntity* NewSovereign = nullptr;
	if (SovereignStateID > 0)
	{
		NewSovereign = StateEntities.FindByPredicate([SovereignStateID](const FWorldMapStateEntity& Entry) { return Entry.StateID == SovereignStateID; });
		if (!NewSovereign) return false;

		// Prevent self/indirect cycles in the sovereign chain.
		int32 CursorStateID = SovereignStateID;
		for (int32 Depth = 0; CursorStateID > 0 && Depth <= StateEntities.Num(); ++Depth)
		{
			if (CursorStateID == StateID) return false;
			const FWorldMapStateEntity* Cursor = StateEntities.FindByPredicate([CursorStateID](const FWorldMapStateEntity& Entry) { return Entry.StateID == CursorStateID; });
			if (!Cursor) return false;
			CursorStateID = Cursor->SovereignStateID;
			if (Depth == StateEntities.Num() && CursorStateID > 0) return false;
		}
	}

	if (State->SovereignStateID == SovereignStateID && State->bIsIndependent == (SovereignStateID == 0)) return true;
	Modify();
	if (State->SovereignStateID > 0)
	{
		if (FWorldMapStateEntity* PreviousSovereign = StateEntities.FindByPredicate([State](const FWorldMapStateEntity& Entry) { return Entry.StateID == State->SovereignStateID; }))
			PreviousSovereign->VassalStateIDs.Remove(StateID);
	}
	State->SovereignStateID = SovereignStateID;
	State->bIsIndependent = SovereignStateID == 0;
	if (NewSovereign) NewSovereign->VassalStateIDs.AddUnique(StateID);
	MarkPackageDirty();
	return true;
}

void AWorldReliefMapActor::SetLocationsStateOwner(const TArray<int32>& LocationIDs, const int32 StateID)
{
	ApplyLocationOwnershipChanges(LocationIDs, StateID, 0, false);
}

void AWorldReliefMapActor::SetLocationsFeudalOwner(const TArray<int32>& LocationIDs, const int32 TitleID)
{
	if (TitleID <= 0) return;
	const FWorldMapFeudalTitleEntity* Title = FeudalTitles.FindByPredicate([TitleID](const FWorldMapFeudalTitleEntity& Entry)
		{ return Entry.TitleID == TitleID; });
	if (!Title || Title->SovereignStateID <= 0) return;
	ApplyLocationOwnershipChanges(LocationIDs, Title->SovereignStateID, TitleID, true);
}

void AWorldReliefMapActor::ApplyLocationOwnershipChanges(const TArray<int32>& LocationIDs, const int32 StateID,
	const int32 DirectTitleID, const bool bAssignFeudalTitle)
{
	const double OwnershipUpdateStartSeconds = FPlatformTime::Seconds();
	if (StateID < 0 || StateID > 0x00ffffff || LocationStateIds.IsEmpty()) return;
	if (CachedLocationNeighbors.Num() != LocationStateIds.Num()) RebuildStateLabelRuntimeCaches();
	FWorldMapFeudalTitleEntity* NewDirectTitle = nullptr;
	int32 NewDuchyTitleID = 0;
	int32 NewCountyTitleID = 0;
	if (bAssignFeudalTitle)
	{
		NewDirectTitle = FeudalTitles.FindByPredicate([DirectTitleID](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == DirectTitleID; });
		if (!NewDirectTitle || NewDirectTitle->SovereignStateID != StateID) return;
		int32 CursorTitleID = DirectTitleID;
		TSet<int32> VisitedTitles;
		for (int32 Depth = 0; CursorTitleID > 0 && Depth <= FeudalTitles.Num(); ++Depth)
		{
			if (VisitedTitles.Contains(CursorTitleID)) return;
			VisitedTitles.Add(CursorTitleID);
			const FWorldMapFeudalTitleEntity* Cursor = FeudalTitles.FindByPredicate([CursorTitleID](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == CursorTitleID; });
			if (!Cursor) return;
			if (Cursor->Rank == EWorldMapFeudalRank::Duchy && NewDuchyTitleID == 0) NewDuchyTitleID = Cursor->TitleID;
			if (Cursor->Rank == EWorldMapFeudalRank::County && NewCountyTitleID == 0) NewCountyTitleID = Cursor->TitleID;
			CursorTitleID = Cursor->LiegeTitleID;
		}
		if (CursorTitleID > 0) return;
	}
	struct FLocationOwnerChange
	{
		int32 LocationID = 0;
		int32 PreviousStateID = 0;
		int32 PreviousDirectTitleID = 0;
		int32 PreviousDuchyTitleID = 0;
		int32 PreviousCountyTitleID = 0;
		bool bStateChanged = false;
		bool bTitleChanged = false;
	};
	TArray<FLocationOwnerChange> OwnershipChanges;
	OwnershipChanges.Reserve(LocationIDs.Num());
	TArray<TPair<int32, int32>> ChangedLocations;
	TArray<TPair<int32, int32>> ChangedTitleOwners;
	TArray<int32> ChangedLocationIDs;
	TMap<int32, TSet<int32>> LocationsToRemoveByTitle;
	TSet<int32> LocationsToAddToTitle;
	TSet<int32> DirtyDuchyTitleIDs;
	TSet<int32> DirtyCountyTitleIDs;
	bool bSelectedSDFEntityChangedByOwnership = false;
	ChangedLocationIDs.Reserve(LocationIDs.Num());
	for (const int32 LocationID : LocationIDs)
	{
		if (LocationID <= 0 || !LocationStateIds.IsValidIndex(LocationID)) continue;
		const int32 PreviousStateID = LocationStateIds[LocationID];
		const int32 PreviousDirectTitleID = LocationFeudalTitleIds.IsValidIndex(LocationID) ? LocationFeudalTitleIds[LocationID] : 0;
		const int32 PreviousDuchyTitleID = LocationDuchyTitleIds.IsValidIndex(LocationID) ? LocationDuchyTitleIds[LocationID] : 0;
		const int32 PreviousCountyTitleID = LocationCountyTitleIds.IsValidIndex(LocationID) ? LocationCountyTitleIds[LocationID] : 0;
		const int32 NewOwnerTitleID = bAssignFeudalTitle ? DirectTitleID : 0;
		const int32 TargetDuchyTitleID = bAssignFeudalTitle ? NewDuchyTitleID : 0;
		const int32 TargetCountyTitleID = bAssignFeudalTitle ? NewCountyTitleID : 0;
		const bool bStateChanged = PreviousStateID != StateID;
		const bool bTitleChanged = PreviousDirectTitleID != NewOwnerTitleID || PreviousDuchyTitleID != TargetDuchyTitleID || PreviousCountyTitleID != TargetCountyTitleID;
		if (!bStateChanged && !bTitleChanged) continue;
		if (bTitleChanged)
		{
			if (PreviousDuchyTitleID > 0) DirtyDuchyTitleIDs.Add(PreviousDuchyTitleID);
			if (TargetDuchyTitleID > 0) DirtyDuchyTitleIDs.Add(TargetDuchyTitleID);
			if (PreviousCountyTitleID > 0) DirtyCountyTitleIDs.Add(PreviousCountyTitleID);
			if (TargetCountyTitleID > 0) DirtyCountyTitleIDs.Add(TargetCountyTitleID);
		}
		OwnershipChanges.Add(FLocationOwnerChange{ LocationID, PreviousStateID, PreviousDirectTitleID,
			PreviousDuchyTitleID, PreviousCountyTitleID, bStateChanged, bTitleChanged });
		ChangedLocationIDs.Add(LocationID);
		if ((SelectedMapEntityMode == EWorldMapSelectionMode::State && bStateChanged &&
			(PreviousStateID == SelectedStateID || StateID == SelectedStateID)) ||
			(SelectedMapEntityMode == EWorldMapSelectionMode::Duchy && PreviousDuchyTitleID != TargetDuchyTitleID &&
				(PreviousDuchyTitleID == SelectedDuchyID || TargetDuchyTitleID == SelectedDuchyID)) ||
			(SelectedMapEntityMode == EWorldMapSelectionMode::County && PreviousCountyTitleID != TargetCountyTitleID &&
				(PreviousCountyTitleID == SelectedCountyID || TargetCountyTitleID == SelectedCountyID)))
			bSelectedSDFEntityChangedByOwnership = true;
	}
	if (ChangedLocationIDs.IsEmpty()) return;
	Modify();
	if (StateID > 0 && !StateEntities.ContainsByPredicate([StateID](const FWorldMapStateEntity& State) { return State.StateID == StateID; }))
	{
		FWorldMapStateEntity& NewState = StateEntities.AddDefaulted_GetRef();
		NewState.StateID = StateID;
		NewState.Name = FString::Printf(TEXT("State %d"), StateID);
		NewState.MapColor = WorldMapPrivate::MakeDefaultStateMapColor(StateID);
		NewState.Leader = NewObject<ULeaderCharacter>(this, NAME_None, RF_Transactional);
		if (NewState.Leader) NewState.Leader->InitializeGeneratedCharacter(StateID, HierarchyGenerationSeed ^ StateID);
	}
	TSet<int32> CapitalStatesToRefresh;
	bool bAnyTitleOwnershipChanged = false;
	for (const FLocationOwnerChange& Change : OwnershipChanges)
	{
		const int32 LocationID = Change.LocationID;
		if (Change.bStateChanged)
		{
			if (Change.PreviousStateID > 0) CapitalStatesToRefresh.Add(Change.PreviousStateID);
			if (StateID > 0) CapitalStatesToRefresh.Add(StateID);
			if (LocationStateCapitalByID.IsValidIndex(LocationID)) LocationStateCapitalByID[LocationID] = 0;
			LocationStateIds[LocationID] = StateID;
			ChangedLocations.Emplace(LocationID, Change.PreviousStateID);
		}
		if (Change.bTitleChanged)
		{
			bAnyTitleOwnershipChanged = true;
			if (Change.PreviousDirectTitleID != (bAssignFeudalTitle ? DirectTitleID : 0))
				ChangedTitleOwners.Emplace(LocationID, Change.PreviousDirectTitleID);
			if (Change.PreviousDirectTitleID > 0) LocationsToRemoveByTitle.FindOrAdd(Change.PreviousDirectTitleID).Add(LocationID);
			if (bAssignFeudalTitle) LocationsToAddToTitle.Add(LocationID);
			if (LocationFeudalTitleIds.IsValidIndex(LocationID)) LocationFeudalTitleIds[LocationID] = bAssignFeudalTitle ? DirectTitleID : 0;
			if (LocationDuchyTitleIds.IsValidIndex(LocationID)) LocationDuchyTitleIds[LocationID] = bAssignFeudalTitle ? NewDuchyTitleID : 0;
			if (LocationCountyTitleIds.IsValidIndex(LocationID)) LocationCountyTitleIds[LocationID] = bAssignFeudalTitle ? NewCountyTitleID : 0;
		}
	}
	for (const TPair<int32, TSet<int32>>& Entry : LocationsToRemoveByTitle)
	{
		if (FWorldMapFeudalTitleEntity* PreviousTitle = FeudalTitles.FindByPredicate([TitleID = Entry.Key](const FWorldMapFeudalTitleEntity& Title) { return Title.TitleID == TitleID; }))
			PreviousTitle->DirectLocationIDs.RemoveAll([&Entry](const int32 LocationID) { return Entry.Value.Contains(LocationID); });
	}
	if (NewDirectTitle)
		for (const int32 LocationID : LocationsToAddToTitle) NewDirectTitle->DirectLocationIDs.AddUnique(LocationID);
	const double LookupRefreshStartedAt = FPlatformTime::Seconds();
	RefreshLocationStateLookupTexture(&ChangedLocationIDs);
	// Border path owners are derived from the two adjacent locations. Refresh
	// their compact lookup so state frontiers follow ownership changes too.
	if (!ChangedLocations.IsEmpty())
	{
		TArray<int32> StateChangedLocationIDs;
		StateChangedLocationIDs.Reserve(ChangedLocations.Num());
		for (const TPair<int32, int32>& Changed : ChangedLocations) StateChangedLocationIDs.Add(Changed.Key);
		RefreshLocationBorderStateLookupTextures(&StateChangedLocationIDs);
		RequestRuntimeStateBorderSDFUpdate(StateChangedLocationIDs);
	}
	const double LookupRefreshMs = (FPlatformTime::Seconds() - LookupRefreshStartedAt) * 1000.0;
	MarkPackageDirty();
	const double StateLabelDataStartedAt = FPlatformTime::Seconds();
	TSet<int32> DirtyStateIDs;
	for (const TPair<int32, int32>& Changed : ChangedLocations)
	{
		const int32 LocationID = Changed.Key;
		const double Area = LocationAreaByID.IsValidIndex(LocationID) ? static_cast<double>(LocationAreaByID[LocationID]) : 0.0;
		const FVector2D CenterUV = LocationCenterUVByID.IsValidIndex(LocationID) ? LocationCenterUVByID[LocationID] : FVector2D::ZeroVector;
		if (Changed.Value > 0 && CachedLocationIDsByState.IsValidIndex(Changed.Value)) CachedLocationIDsByState[Changed.Value].Remove(LocationID);
		if (StateID > 0)
		{
			if (CachedLocationIDsByState.Num() <= StateID) CachedLocationIDsByState.SetNum(StateID + 1);
			CachedLocationIDsByState[StateID].Add(LocationID);
			DirtyStateIDs.Add(StateID);
		}
		if (Changed.Value > 0 && StateLabelData.IsValidIndex(Changed.Value))
		{
			FWorldMapStateLabelData& PreviousLabel = StateLabelData[Changed.Value];
			PreviousLabel.LandArea = FMath::Max<int64>(0, PreviousLabel.LandArea - static_cast<int64>(Area));
			PreviousLabel.WeightedCenterSumUV -= CenterUV * Area;
			UpdateStateLabelAnchor(Changed.Value);
			DirtyStateIDs.Add(Changed.Value);
		}
		if (StateID > 0)
		{
			if (StateLabelData.Num() <= StateID) StateLabelData.SetNum(StateID + 1);
			FWorldMapStateLabelData& NewLabel = StateLabelData[StateID];
			NewLabel.StateID = StateID;
			NewLabel.LandArea += static_cast<int64>(Area);
			NewLabel.WeightedCenterSumUV += CenterUV * Area;
			UpdateStateLabelAnchor(StateID);
			DirtyStateIDs.Add(StateID);
		}
	}
	const double StateLabelDataUpdateMs = (FPlatformTime::Seconds() - StateLabelDataStartedAt) * 1000.0;
	const double StateLabelCurveRequestStartedAt = FPlatformTime::Seconds();
	RequestAsyncStateLabelCurveRebuild(DirtyStateIDs);
	const double StateLabelCurvesMs = (FPlatformTime::Seconds() - StateLabelCurveRequestStartedAt) * 1000.0;
	double FeudalLabelPathsMs = 0.0;
	if (bAnyTitleOwnershipChanged)
	{
		const double FeudalPathsStartedAt = FPlatformTime::Seconds();
		RebuildFeudalTitleLabelPaths(&DirtyDuchyTitleIDs, &DirtyCountyTitleIDs);
		FeudalLabelPathsMs = (FPlatformTime::Seconds() - FeudalPathsStartedAt) * 1000.0;
	}
	const double CapitalRefreshStartedAt = FPlatformTime::Seconds();
	for (const int32 CapitalStateID : CapitalStatesToRefresh)
	{
		bool bAlreadyHasCapital = false;
		TArray<int32> Candidates;
		if (!CachedLocationIDsByState.IsValidIndex(CapitalStateID)) continue;
		for (const int32 CandidateID : CachedLocationIDsByState[CapitalStateID])
		{
			Candidates.Add(CandidateID);
			if (LocationStateCapitalByID.IsValidIndex(CandidateID) && LocationStateCapitalByID[CandidateID]) bAlreadyHasCapital = true;
		}
		if (bAlreadyHasCapital || Candidates.IsEmpty()) continue;
		double TotalWeight = 0.0;
		for (const int32 CandidateID : Candidates)
		{
			const double Population = LocationProfileCacheByID.IsValidIndex(CandidateID) ? static_cast<double>(LocationProfileCacheByID[CandidateID].EstimatedPopulation) : 0.0;
			TotalWeight += FMath::Sqrt(FMath::Max(0.0, Population)) + 1.0;
		}
		const uint32 CapitalSeed = static_cast<uint32>(HierarchyGenerationSeed) ^ (static_cast<uint32>(CapitalStateID) * 0x45D9F3Bu);
		FRandomStream CapitalRandom(static_cast<int32>(CapitalSeed));
		double Roll = CapitalRandom.FRand() * TotalWeight;
		int32 ChosenCapital = Candidates.Last();
		for (const int32 CandidateID : Candidates)
		{
			const double Population = LocationProfileCacheByID.IsValidIndex(CandidateID) ? static_cast<double>(LocationProfileCacheByID[CandidateID].EstimatedPopulation) : 0.0;
			Roll -= FMath::Sqrt(FMath::Max(0.0, Population)) + 1.0;
			if (Roll <= 0.0) { ChosenCapital = CandidateID; break; }
		}
		if (LocationStateCapitalByID.IsValidIndex(ChosenCapital)) LocationStateCapitalByID[ChosenCapital] = 1;
	}
	const double CapitalRefreshMs = (FPlatformTime::Seconds() - CapitalRefreshStartedAt) * 1000.0;
	const double LabelMeshStartedAt = FPlatformTime::Seconds();
	TSet<uint64> DirtyLabelMeshKeys;
	for (const int32 DirtyDuchyID : DirtyDuchyTitleIDs)
		DirtyLabelMeshKeys.Add(WorldMapPrivate::MakeLabelMeshCacheKey(DirtyDuchyID, WorldMapPrivate::DuchyLabelEntityKind));
	for (const int32 DirtyCountyID : DirtyCountyTitleIDs)
		DirtyLabelMeshKeys.Add(WorldMapPrivate::MakeLabelMeshCacheKey(DirtyCountyID, WorldMapPrivate::CountyLabelEntityKind));
	if (!DirtyLabelMeshKeys.IsEmpty()) RebuildStateLabelMesh(&DirtyLabelMeshKeys);
	const double LabelMeshMs = (FPlatformTime::Seconds() - LabelMeshStartedAt) * 1000.0;
	const double SelectionRefreshStartedAt = FPlatformTime::Seconds();
	if (ChangedLocationIDs.Contains(SelectedLocationID))
		SetSelectedMapEntity(SelectedLocationID, SelectedMapEntityMode);
	else if (bSelectedSDFEntityChangedByOwnership)
		RequestSelectedBoundarySDFRebuild(&ChangedLocationIDs);
	const double SelectionRefreshMs = (FPlatformTime::Seconds() - SelectionRefreshStartedAt) * 1000.0;
	const double BroadcastStartedAt = FPlatformTime::Seconds();
	for (const TPair<int32, int32>& Changed : ChangedLocations)
		OnLocationStateChanged.Broadcast(Changed.Key, Changed.Value, StateID);
	for (const TPair<int32, int32>& Changed : ChangedTitleOwners)
		OnLocationFeudalOwnerChanged.Broadcast(Changed.Key, Changed.Value, bAssignFeudalTitle ? DirectTitleID : 0);
	const double BroadcastMs = (FPlatformTime::Seconds() - BroadcastStartedAt) * 1000.0;
	UE_LOG(LogTemp, Display, TEXT("Ownership profiling: lookups %.2f ms; label data %.2f ms; state-label snapshot/queue %.2f ms; feudal paths %.2f ms; capitals %.2f ms; immediate title mesh %.2f ms; selection/SDF request %.2f ms; broadcasts %.2f ms."),
		LookupRefreshMs, StateLabelDataUpdateMs, StateLabelCurvesMs, FeudalLabelPathsMs, CapitalRefreshMs,
		LabelMeshMs, SelectionRefreshMs, BroadcastMs);
	UE_LOG(LogTemp, Display, TEXT("Location ownership transaction: %d locations, %d state transfers, %d direct-title transfers, %.2f ms total."),
		ChangedLocationIDs.Num(), ChangedLocations.Num(), ChangedTitleOwners.Num(),
		(FPlatformTime::Seconds() - OwnershipUpdateStartSeconds) * 1000.0);
}

void AWorldReliefMapActor::UpdateStateLabelAnchor(const int32 StateID)
{
	if (!StateLabelData.IsValidIndex(StateID)) return;
	FWorldMapStateLabelData& Label = StateLabelData[StateID];
	Label.StateID = StateID;
	if (Label.LandArea > 0)
		Label.AnchorUV = Label.WeightedCenterSumUV / static_cast<double>(Label.LandArea);
}

void AWorldReliefMapActor::RebuildStateLabelRuntimeCaches()
{
	const double CacheBuildStartedAt = FPlatformTime::Seconds();
	// Build a compact reverse index so label regeneration can work from the exact
	// ownership raster without rescanning the whole world per state.
	GridCellOffsetsByLocation.Init(0, LocationStateIds.Num() + 1);
	GridCellIndicesByLocation.Reset();
	if (LocationGridWidth > 0 && LocationGridHeight > 0 &&
		GeneratedLocationIds.Num() == LocationGridWidth * LocationGridHeight)
	{
		for (const uint32 LocationID : GeneratedLocationIds)
			if (LocationID > 0 && LocationStateIds.IsValidIndex(LocationID))
				++GridCellOffsetsByLocation[LocationID + 1];
		for (int32 Index = 1; Index < GridCellOffsetsByLocation.Num(); ++Index)
			GridCellOffsetsByLocation[Index] += GridCellOffsetsByLocation[Index - 1];
		GridCellIndicesByLocation.SetNumUninitialized(GridCellOffsetsByLocation.Last());
		TArray<int32> WriteOffsets = GridCellOffsetsByLocation;
		for (int32 GridIndex = 0; GridIndex < GeneratedLocationIds.Num(); ++GridIndex)
		{
			const uint32 LocationID = GeneratedLocationIds[GridIndex];
			if (LocationID > 0 && LocationStateIds.IsValidIndex(LocationID))
				GridCellIndicesByLocation[WriteOffsets[LocationID]++] = GridIndex;
		}
	}

	CachedLocationNeighbors.Reset();
	CachedLocationNeighbors.SetNum(LocationStateIds.Num());
	for (const FIntPoint& Edge : LocationAdjacencyEdges)
	{
		if (Edge.X <= 0 || Edge.Y <= 0 || !CachedLocationNeighbors.IsValidIndex(Edge.X) || !CachedLocationNeighbors.IsValidIndex(Edge.Y)) continue;
		CachedLocationNeighbors[Edge.X].AddUnique(Edge.Y);
		CachedLocationNeighbors[Edge.Y].AddUnique(Edge.X);
	}

	int32 MaxStateID = StateLabelData.Num() - 1;
	for (const int32 StateID : LocationStateIds) MaxStateID = FMath::Max(MaxStateID, StateID);
	CachedLocationIDsByState.Reset();
	CachedLocationIDsByState.SetNum(MaxStateID + 1);
	for (int32 LocationID = 1; LocationID < LocationStateIds.Num(); ++LocationID)
	{
		const int32 StateID = LocationStateIds[LocationID];
		if (StateID > 0 && CachedLocationIDsByState.IsValidIndex(StateID)) CachedLocationIDsByState[StateID].Add(LocationID);
	}
	UE_LOG(LogTemp, Display, TEXT("State label runtime caches built in %.2f s (%d raster cells, %d locations, %d adjacency edges)."),
		FPlatformTime::Seconds() - CacheBuildStartedAt, GeneratedLocationIds.Num(), LocationStateIds.Num(), LocationAdjacencyEdges.Num());
}

void AWorldReliefMapActor::RebuildStateLabelCurve(const int32 StateID)
{
	if (!StateLabelData.IsValidIndex(StateID)) return;
	const double CurveTotalStartedAt = FPlatformTime::Seconds();
	FWorldMapStateLabelData& Label = StateLabelData[StateID];
	Label.CurveUV.Reset();
	const double RemoveStartedAt = FPlatformTime::Seconds();
	StateLabelPaths.RemoveAll([StateID](const FWorldMapStateLabelPath& Path) { return Path.FeudalTitleID == 0 && Path.StateID == StateID; });
	const double RemoveMs = (FPlatformTime::Seconds() - RemoveStartedAt) * 1000.0;
	TArray<int32> OwnedCellIndices;
	if (CachedLocationIDsByState.IsValidIndex(StateID))
	{
		int64 EstimatedCellCount = 0;
		for (const int32 LocationID : CachedLocationIDsByState[StateID])
			if (GridCellOffsetsByLocation.IsValidIndex(LocationID + 1))
				EstimatedCellCount += GridCellOffsetsByLocation[LocationID + 1] - GridCellOffsetsByLocation[LocationID];
		if (EstimatedCellCount > 0 && EstimatedCellCount <= MAX_int32) OwnedCellIndices.Reserve(static_cast<int32>(EstimatedCellCount));
		for (const int32 LocationID : CachedLocationIDsByState[StateID])
		{
			if (!GridCellOffsetsByLocation.IsValidIndex(LocationID + 1)) continue;
			const int32 Start = GridCellOffsetsByLocation[LocationID];
			const int32 Count = GridCellOffsetsByLocation[LocationID + 1] - Start;
			if (Count > 0 && GridCellIndicesByLocation.IsValidIndex(Start + Count - 1))
				OwnedCellIndices.Append(GridCellIndicesByLocation.GetData() + Start, Count);
		}
	}
	const double BuildStartedAt = FPlatformTime::Seconds();
	FStateLabelPlacementSolver::BuildStatePaths(StateID, OwnedCellIndices,
		LocationGridWidth, LocationGridHeight, WorldWidthCm, GetMapHeightCm(), StateLabelPaths);
	const double BuildMs = (FPlatformTime::Seconds() - BuildStartedAt) * 1000.0;
	const double SortStartedAt = FPlatformTime::Seconds();
	StateLabelPaths.Sort([](const FWorldMapStateLabelPath& A, const FWorldMapStateLabelPath& B) { return A.LandArea > B.LandArea; });
	const double SortMs = (FPlatformTime::Seconds() - SortStartedAt) * 1000.0;
	if (const FWorldMapStateLabelPath* Largest = StateLabelPaths.FindByPredicate([StateID](const FWorldMapStateLabelPath& Path) { return Path.StateID == StateID; }))
		Label.CurveUV = Largest->CurveUV;
	else
		UE_LOG(LogTemp, Warning, TEXT("State label %d has no land component path; verify its ownership raster."), StateID);
	UE_LOG(LogTemp, Display, TEXT("State label curve profiling State %d: remove %.2f ms, path solver %.2f ms, global sort %.2f ms, total %.2f ms; path points=%d, total stored paths=%d."),
		StateID, RemoveMs, BuildMs, SortMs, (FPlatformTime::Seconds() - CurveTotalStartedAt) * 1000.0,
		Label.CurveUV.Num(), StateLabelPaths.Num());
}

void AWorldReliefMapActor::RequestAsyncStateLabelCurveRebuild(const TSet<int32>& DirtyStateIDs)
{
	for (const int32 StateID : DirtyStateIDs)
		if (StateID > 0) PendingStateLabelCurveIDs.Add(StateID);
	ScheduleAsyncStateLabelCurveRebuild();
}

void AWorldReliefMapActor::ScheduleAsyncStateLabelCurveRebuild()
{
	if (bStateLabelCurveBuildInFlight || PendingStateLabelCurveIDs.IsEmpty()) return;
	const double SnapshotStartedAt = FPlatformTime::Seconds();
	TArray<int32> DirtyStateIDs = PendingStateLabelCurveIDs.Array();
	PendingStateLabelCurveIDs.Reset();
	DirtyStateIDs.Sort();
	TArray<TPair<int32, TArray<int32>>> StateInputs;
	StateInputs.Reserve(DirtyStateIDs.Num());
	for (const int32 StateID : DirtyStateIDs)
	{
		if (!CachedLocationIDsByState.IsValidIndex(StateID)) continue;
		int64 EstimatedCellCount = 0;
		for (const int32 LocationID : CachedLocationIDsByState[StateID])
			if (GridCellOffsetsByLocation.IsValidIndex(LocationID + 1))
				EstimatedCellCount += GridCellOffsetsByLocation[LocationID + 1] - GridCellOffsetsByLocation[LocationID];
		if (EstimatedCellCount < 0 || EstimatedCellCount > MAX_int32) continue;
		TPair<int32, TArray<int32>>& Input = StateInputs.Emplace_GetRef(StateID, TArray<int32>());
		if (EstimatedCellCount > 0) Input.Value.Reserve(static_cast<int32>(EstimatedCellCount));
		for (const int32 LocationID : CachedLocationIDsByState[StateID])
		{
			if (!GridCellOffsetsByLocation.IsValidIndex(LocationID + 1)) continue;
			const int32 Start = GridCellOffsetsByLocation[LocationID];
			const int32 Count = GridCellOffsetsByLocation[LocationID + 1] - Start;
			if (Count > 0 && GridCellIndicesByLocation.IsValidIndex(Start + Count - 1))
				Input.Value.Append(GridCellIndicesByLocation.GetData() + Start, Count);
		}
	}
	const double SnapshotMs = (FPlatformTime::Seconds() - SnapshotStartedAt) * 1000.0;
	if (StateInputs.IsEmpty()) return;
	const int32 QueuedStateCount = StateInputs.Num();
	bStateLabelCurveBuildInFlight = true;
	const uint64 GenerationSerial = StateLabelCurveGenerationSerial;
	const int32 GridWidth = LocationGridWidth;
	const int32 GridHeight = LocationGridHeight;
	const double SnapshotWorldWidthCm = WorldWidthCm;
	const double SnapshotMapHeightCm = GetMapHeightCm();
	const TWeakObjectPtr<AWorldReliefMapActor> WeakThis(this);
	Async(EAsyncExecution::ThreadPool, [WeakThis, GenerationSerial, StateInputs = MoveTemp(StateInputs), GridWidth, GridHeight,
		SnapshotWorldWidthCm, SnapshotMapHeightCm, SnapshotMs]() mutable
	{
		const double WorkerStartedAt = FPlatformTime::Seconds();
		TArray<FWorldMapStateLabelCurveBuildResult> Results;
		Results.Reserve(StateInputs.Num());
		for (TPair<int32, TArray<int32>>& Input : StateInputs)
		{
			FWorldMapStateLabelCurveBuildResult& Result = Results.Emplace_GetRef();
			Result.StateID = Input.Key;
			Result.OwnedCellCount = Input.Value.Num();
			const double SolverStartedAt = FPlatformTime::Seconds();
			FStateLabelPlacementSolver::BuildStatePaths(Input.Key, Input.Value, GridWidth, GridHeight,
				SnapshotWorldWidthCm, SnapshotMapHeightCm, Result.Paths);
			Result.SolverMs = (FPlatformTime::Seconds() - SolverStartedAt) * 1000.0;
		}
		const double WorkerMs = (FPlatformTime::Seconds() - WorkerStartedAt) * 1000.0;
		AsyncTask(ENamedThreads::GameThread, [WeakThis, GenerationSerial, SnapshotMs, WorkerMs, Results = MoveTemp(Results)]() mutable
		{
			AWorldReliefMapActor* Actor = WeakThis.Get();
			if (!IsValid(Actor)) return;
			Actor->bStateLabelCurveBuildInFlight = false;
			if (Actor->StateLabelCurveGenerationSerial != GenerationSerial)
			{
				Actor->ScheduleAsyncStateLabelCurveRebuild();
				return;
			}
			Actor->ApplyAsyncStateLabelCurveResults(MoveTemp(Results));
			UE_LOG(LogTemp, Display, TEXT("Async state-label rebuild complete: snapshot %.2f ms on game thread; worker %.2f ms; any queued states will be rebuilt from the latest ownership."),
				SnapshotMs, WorkerMs);
			Actor->ScheduleAsyncStateLabelCurveRebuild();
		});
	});
	UE_LOG(LogTemp, Display, TEXT("Async state-label rebuild queued: %d states; snapshot %.2f ms on game thread."), QueuedStateCount, SnapshotMs);
}

void AWorldReliefMapActor::ApplyAsyncStateLabelCurveResults(TArray<FWorldMapStateLabelCurveBuildResult>&& Results)
{
	const double ApplyStartedAt = FPlatformTime::Seconds();
	TSet<uint64> DirtyLabelKeys;
	for (FWorldMapStateLabelCurveBuildResult& Result : Results)
	{
		if (Result.StateID <= 0 || !StateLabelData.IsValidIndex(Result.StateID)) continue;
		const int32 PathCount = Result.Paths.Num();
		StateLabelPaths.RemoveAll([StateID = Result.StateID](const FWorldMapStateLabelPath& Path)
			{ return Path.FeudalTitleID == 0 && Path.StateID == StateID; });
		FWorldMapStateLabelPath* LargestPath = nullptr;
		for (FWorldMapStateLabelPath& Path : Result.Paths)
		{
			if (!LargestPath || Path.LandArea > LargestPath->LandArea) LargestPath = &Path;
		}
		if (LargestPath)
			StateLabelData[Result.StateID].CurveUV = LargestPath->CurveUV;
		else
		{
			StateLabelData[Result.StateID].CurveUV.Reset();
			UE_LOG(LogTemp, Warning, TEXT("Async state-label solver found no land component for State %d."), Result.StateID);
		}
		for (FWorldMapStateLabelPath& Path : Result.Paths) StateLabelPaths.Add(MoveTemp(Path));
		DirtyLabelKeys.Add(WorldMapPrivate::MakeLabelMeshCacheKey(Result.StateID, WorldMapPrivate::StateLabelEntityKind));
		UE_LOG(LogTemp, Display, TEXT("Async state-label solver State %d: %.2f ms, %d owned raster cells, %d component paths."),
			Result.StateID, Result.SolverMs, Result.OwnedCellCount, PathCount);
	}
	StateLabelPaths.Sort([](const FWorldMapStateLabelPath& A, const FWorldMapStateLabelPath& B) { return A.LandArea > B.LandArea; });
	if (!DirtyLabelKeys.IsEmpty()) RebuildStateLabelMesh(&DirtyLabelKeys);
	UE_LOG(LogTemp, Display, TEXT("Async state-label result application and mesh refresh: %.2f ms for %d states."),
		(FPlatformTime::Seconds() - ApplyStartedAt) * 1000.0, DirtyLabelKeys.Num());
}

void AWorldReliefMapActor::RebuildFeudalTitleLabelPaths(const TSet<int32>* DirtyDuchyTitleIDs, const TSet<int32>* DirtyCountyTitleIDs)
{
	const double TotalStartedAt = FPlatformTime::Seconds();
	const bool bFullRebuild = DirtyDuchyTitleIDs == nullptr && DirtyCountyTitleIDs == nullptr;
	const double RemoveStartedAt = FPlatformTime::Seconds();
	StateLabelPaths.RemoveAll([bFullRebuild, DirtyDuchyTitleIDs, DirtyCountyTitleIDs](const FWorldMapStateLabelPath& Path)
	{
		if (Path.FeudalTitleID <= 0) return false;
		if (bFullRebuild) return true;
		return Path.bDuchyTitle
			? (DirtyDuchyTitleIDs && DirtyDuchyTitleIDs->Contains(Path.FeudalTitleID))
			: (DirtyCountyTitleIDs && DirtyCountyTitleIDs->Contains(Path.FeudalTitleID));
	});
	const double RemoveMs = (FPlatformTime::Seconds() - RemoveStartedAt) * 1000.0;
	if (FeudalTitles.IsEmpty() || LocationGridWidth < 3 || LocationGridHeight < 3 ||
		GeneratedLocationIds.Num() != LocationGridWidth * LocationGridHeight || GridCellOffsetsByLocation.Num() != LocationStateIds.Num() + 1) return;
	int32 MaxTitleID = 0;
	for (const FWorldMapFeudalTitleEntity& Title : FeudalTitles) MaxTitleID = FMath::Max(MaxTitleID, Title.TitleID);
	if (MaxTitleID <= 0) return;

	auto BuildTitlePaths = [this, MaxTitleID](const bool bDuchies, const TSet<int32>* DirtyIDs)
	{
		const double RankStartedAt = FPlatformTime::Seconds();
		TSet<int32> TitleIDsToBuild;
		if (DirtyIDs)
		{
			for (const int32 TitleID : *DirtyIDs)
			{
				if (TitleID <= 0 || TitleID > MaxTitleID) continue;
				const FWorldMapFeudalTitleEntity* Title = FeudalTitles.FindByPredicate([TitleID](const FWorldMapFeudalTitleEntity& Entry)
					{ return Entry.TitleID == TitleID; });
				if (Title && ((Title->Rank == EWorldMapFeudalRank::Duchy) == bDuchies)) TitleIDsToBuild.Add(TitleID);
			}
		}
		else
		{
			for (const FWorldMapFeudalTitleEntity& Title : FeudalTitles)
				if ((Title.Rank == EWorldMapFeudalRank::Duchy) == bDuchies) TitleIDsToBuild.Add(Title.TitleID);
		}
		if (TitleIDsToBuild.IsEmpty()) return;

		const double PreparationStartedAt = FPlatformTime::Seconds();
		TArray<int32> OwnerByLocation;
		OwnerByLocation.Init(0, LocationStateIds.Num());
		TArray<TSet<int32>> LocationsByTitle;
		LocationsByTitle.SetNum(MaxTitleID + 1);
		TArray<FWorldMapStateLabelData> TitleLabelData;
		TitleLabelData.SetNum(MaxTitleID + 1);
		const TArray<int32>& TitleByLocation = bDuchies ? LocationDuchyTitleIds : LocationCountyTitleIds;
		for (int32 LocationID = 1; LocationID < TitleByLocation.Num(); ++LocationID)
		{
			const int32 TitleID = TitleByLocation[LocationID];
			if (TitleID <= 0 || !LocationsByTitle.IsValidIndex(TitleID)) continue;
			OwnerByLocation[LocationID] = TitleID;
			if (TitleIDsToBuild.Contains(TitleID)) LocationsByTitle[TitleID].Add(LocationID);
		}
		const double PreparationMs = (FPlatformTime::Seconds() - PreparationStartedAt) * 1000.0;

		const double LabelCentersStartedAt = FPlatformTime::Seconds();
		int32 TitlesWithLand = 0;
		for (const int32 TitleID : TitleIDsToBuild)
		{
			FWorldMapStateLabelData& Label = TitleLabelData[TitleID];
			Label.StateID = TitleID;
			for (const int32 LocationID : LocationsByTitle[TitleID])
			{
				const int64 Area = LocationAreaByID.IsValidIndex(LocationID) ? LocationAreaByID[LocationID] : 1;
				const FVector2D Center = LocationCenterUVByID.IsValidIndex(LocationID) ? LocationCenterUVByID[LocationID] : FVector2D::ZeroVector;
				Label.LandArea += Area;
				Label.WeightedCenterSumUV += Center * static_cast<double>(Area);
			}
			if (Label.LandArea > 0)
			{
				Label.AnchorUV = Label.WeightedCenterSumUV / static_cast<double>(Label.LandArea);
				++TitlesWithLand;
			}
		}
		const double LabelCentersMs = (FPlatformTime::Seconds() - LabelCentersStartedAt) * 1000.0;

		double PathSolverMs = 0.0;
		double SlowestTitleMs = 0.0;
		int32 SlowestTitleID = 0;
		int32 PathsGenerated = 0;
		for (const int32 TitleID : TitleIDsToBuild)
		{
			if (LocationsByTitle[TitleID].IsEmpty()) continue;
			TArray<FWorldMapStateLabelPath> NewPaths;
			const double SolverStartedAt = FPlatformTime::Seconds();
			FStateLabelPlacementSolver::BuildStatePaths(TitleID, TitleLabelData, LocationsByTitle,
				GridCellOffsetsByLocation, GridCellIndicesByLocation, GeneratedLocationIds, OwnerByLocation,
				LocationGridWidth, LocationGridHeight, WorldWidthCm, GetMapHeightCm(), NewPaths);
			const double SolverMs = (FPlatformTime::Seconds() - SolverStartedAt) * 1000.0;
			PathSolverMs += SolverMs;
			if (SolverMs > SlowestTitleMs)
			{
				SlowestTitleMs = SolverMs;
				SlowestTitleID = TitleID;
			}
			PathsGenerated += NewPaths.Num();
			for (FWorldMapStateLabelPath& Path : NewPaths)
			{
				Path.FeudalTitleID = TitleID;
				Path.bDuchyTitle = bDuchies;
				StateLabelPaths.Add(MoveTemp(Path));
			}
		}
		UE_LOG(LogTemp, Display, TEXT("Feudal label profiling %s: incremental=%s, requested=%d, with land=%d, paths=%d; prep %.2f ms, centers %.2f ms, path solvers %.2f ms; slowest title %d %.2f ms; rank total %.2f ms."),
			bDuchies ? TEXT("Duchy") : TEXT("County"), DirtyIDs ? TEXT("yes") : TEXT("no"),
			TitleIDsToBuild.Num(), TitlesWithLand, PathsGenerated, PreparationMs, LabelCentersMs,
			PathSolverMs, SlowestTitleID, SlowestTitleMs, (FPlatformTime::Seconds() - RankStartedAt) * 1000.0);
	};
	BuildTitlePaths(true, DirtyDuchyTitleIDs);
	BuildTitlePaths(false, DirtyCountyTitleIDs);
	const double SortStartedAt = FPlatformTime::Seconds();
	StateLabelPaths.Sort([](const FWorldMapStateLabelPath& A, const FWorldMapStateLabelPath& B) { return A.LandArea > B.LandArea; });
	UE_LOG(LogTemp, Display, TEXT("Feudal label paths total: incremental=%s, remove %.2f ms, global sort %.2f ms, total %.2f ms; output paths=%d."),
		bFullRebuild ? TEXT("no") : TEXT("yes"), RemoveMs, (FPlatformTime::Seconds() - SortStartedAt) * 1000.0,
		(FPlatformTime::Seconds() - TotalStartedAt) * 1000.0, StateLabelPaths.Num());
}

void AWorldReliefMapActor::RebuildStateLabelMesh(const TSet<uint64>* DirtyLabelKeys)
{
	if (!IsValid(StateLabelMeshComponent) || !IsValid(DuchyLabelMeshComponent) || !IsValid(CountyLabelMeshComponent)) return;
	const double LabelMeshStartedAt = FPlatformTime::Seconds();
	const bool bIncrementalRebuild = DirtyLabelKeys && bLabelMeshGeometryCacheValid;
	if (bIncrementalRebuild)
	{
		for (const uint64 DirtyKey : *DirtyLabelKeys) LabelMeshGeometryCache.Remove(DirtyKey);
	}
	else
	{
		LabelMeshGeometryCache.Reset();
		bLabelMeshGeometryCacheValid = false;
	}
	// A small number of shared sections batch every curved glyph; no label work is
	// performed per frame, so camera movement does not affect CPU cost.
	StateLabelMeshComponent->ClearAllMeshSections();
	DuchyLabelMeshComponent->ClearAllMeshSections();
	CountyLabelMeshComponent->ClearAllMeshSections();
	UpdateStateLabelVisibility();
	if (IsValid(StateLabelOutlineMeshComponent))
	{
		StateLabelOutlineMeshComponent->SetVisibility(false, true);
		StateLabelOutlineMeshComponent->SetHiddenInGame(true, true);
		StateLabelOutlineMeshComponent->SetRenderInMainPass(false);
		StateLabelOutlineMeshComponent->ClearAllMeshSections();
	}
	StateLabelMaterialInstances.Reset();
	TArray<UTextRenderComponent*> ExistingTextComponents;
	GetComponents<UTextRenderComponent>(ExistingTextComponents);
	for (UTextRenderComponent* ExistingText : ExistingTextComponents)
	{
		if (!IsValid(ExistingText)) continue;
		RemoveInstanceComponent(ExistingText);
		ExistingText->DestroyComponent();
	}
	UFont* RenderFont = StateLabelFont;
	if (!RenderFont) RenderFont = LoadObject<UFont>(nullptr, TEXT("/Engine/EngineFonts/RobotoDistanceField.RobotoDistanceField"));
	// Runtime-only fonts do not expose stable UFont glyph metrics used by the
	// territory-fit solver, so use the matching engine SDF font/material pair.
	const bool bUsingLegacyBitmapSmallFont = RenderFont && RenderFont->GetPathName() == TEXT("/Engine/EngineFonts/SmallFont.SmallFont");
	if (RenderFont && (RenderFont->FontCacheType == EFontCacheType::Runtime || bUsingLegacyBitmapSmallFont))
	{
		UE_LOG(LogTemp, Warning, TEXT("State label font '%s' is not compatible with the SDF TextRender material; using engine Roboto Distance Field."),
			*RenderFont->GetPathName());
		RenderFont = LoadObject<UFont>(nullptr, TEXT("/Engine/EngineFonts/RobotoDistanceField.RobotoDistanceField"));
	}
	if (!RenderFont || RenderFont->FontCacheType == EFontCacheType::Runtime || RenderFont->Characters.IsEmpty() || RenderFont->Textures.IsEmpty())
	{
		UE_LOG(LogTemp, Error, TEXT("State labels were not generated: no usable offline glyph atlas is available."));
		return;
	}
	UMaterialInterface* LabelMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/WorldMap/Materials/M_WorldMapLabelsMesh.M_WorldMapLabelsMesh"));
	if (!LabelMaterial) LabelMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineMaterials/DefaultTextMaterialTranslucent"));
	if (!LabelMaterial)
	{
		UE_LOG(LogTemp, Error, TEXT("State labels were not generated: no font-sample material is available."));
		return;
	}
	TArray<FMaterialParameterInfo> FontParameters;
	TArray<FGuid> FontParameterIds;
	LabelMaterial->GetAllFontParameterInfo(FontParameters, FontParameterIds);
	if (FontParameters.IsEmpty())
	{
		UE_LOG(LogTemp, Error, TEXT("State label material '%s' has no FontSampleParameter; cannot build the curved batch."), *LabelMaterial->GetPathName());
		return;
	}
	using FPageMesh = FWorldMapLabelMeshPageCache;
	const int32 PageCount = RenderFont->Textures.Num();
	TArray<FPageMesh> StateFacePages, DuchyFacePages, CountyFacePages;
	StateFacePages.SetNum(PageCount);
	DuchyFacePages.SetNum(PageCount);
	CountyFacePages.SetNum(PageCount);
	UE_LOG(LogTemp, Display, TEXT("Building %s label mesh update with offline font '%s' (%d glyphs, %d atlas pages; dirty labels=%d, cached labels=%d)."),
		bIncrementalRebuild ? TEXT("incremental") : TEXT("full"), *RenderFont->GetPathName(), RenderFont->Characters.Num(),
		RenderFont->Textures.Num(), DirtyLabelKeys ? DirtyLabelKeys->Num() : 0, LabelMeshGeometryCache.Num());

	int32 LabelPathsDrawn = 0;
	int32 GlyphsDrawn = 0;
	double MinFinalGlyphHeightCm = TNumericLimits<double>::Max();
	double MaxFinalGlyphHeightCm = 0.0;
	const float MaxTextHeightCm = WorldWidthCm * 0.045f;
	const float MapHeight = GetMapHeightCm();

	auto SamplePath = [](const TArray<FVector2D>& Points, const TArray<double>& Distances, const double Target, FVector2D& OutPosition, FVector2D& OutTangent)
	{
		if (Points.Num() < 2 || Distances.Num() != Points.Num()) return false;
		const double Clamped = FMath::Clamp(Target, 0.0, Distances.Last());
		int32 Low = 0;
		int32 High = Distances.Num() - 1;
		while (Low + 1 < High)
		{
			const int32 Mid = Low + (High - Low) / 2;
			if (Distances[Mid] < Clamped) Low = Mid;
			else High = Mid;
		}
		int32 Segment = Low;
		if (Segment + 1 >= Points.Num()) Segment = Points.Num() - 2;
		const FVector2D Delta = Points[Segment + 1] - Points[Segment];
		const double Length = FMath::Max(1.0, Delta.Size());
		const double Alpha = FMath::Clamp((Clamped - Distances[Segment]) / Length, 0.0, 1.0);
		OutPosition = FMath::Lerp(Points[Segment], Points[Segment + 1], Alpha);
		OutTangent = Delta / Length;
		return true;
	};
	// Keep all glyph vertices on the same flat datum regardless of terrain relief.
	// Depth test is disabled by the label material, so a tiny offset is enough to
	// keep the batch stable without lifting it above hills.
	const float LabelPlaneZ = FMath::Max(0.0f, LandBaseHeightCm) + 2.0f;

	auto AppendGlyphQuad = [&](FPageMesh& Page, const FVector2D& Center, const FVector2D& Tangent,
		const FVector2D& Up, const double HalfWidth, const double HalfHeight,
		const double U0, const double V0, const double U1, const double V1,
		const FColor& Color)
	{
		const FVector2D Left = Center - Tangent * HalfWidth;
		const FVector2D Right = Center + Tangent * HalfWidth;
		const FVector2D P0 = Left - Up * HalfHeight;
		const FVector2D P1 = Right - Up * HalfHeight;
		const FVector2D P2 = Right + Up * HalfHeight;
		const FVector2D P3 = Left + Up * HalfHeight;
		const int32 Base = Page.Vertices.Num();
		const FVector Points[4] = {
			FVector(P0.X, P0.Y, LabelPlaneZ),
			FVector(P1.X, P1.Y, LabelPlaneZ),
			FVector(P2.X, P2.Y, LabelPlaneZ),
			FVector(P3.X, P3.Y, LabelPlaneZ)
		};
		// Glyph atlas V is top-down; mesh UVs are bottom-up. This explicit mapping
		// keeps the glyph readable while its baseline follows the path tangent.
		// The label batch is viewed from the opposite horizontal basis used by the
		// font atlas material; reverse U to undo the mirrored glyphs.
		const FVector2D UVs[4] = { FVector2D(U1, V1), FVector2D(U0, V1), FVector2D(U0, V0), FVector2D(U1, V0) };
		for (int32 Corner = 0; Corner < 4; ++Corner)
		{
			Page.Vertices.Add(Points[Corner]);
			Page.UVs.Add(UVs[Corner]);
			Page.Normals.Add(FVector::UpVector);
			Page.Colors.Add(Color);
			Page.Tangents.Add(FProcMeshTangent(FVector::ForwardVector, false));
		}
		Page.Triangles.Add(Base);
		Page.Triangles.Add(Base + 1);
		Page.Triangles.Add(Base + 2);
		Page.Triangles.Add(Base);
		Page.Triangles.Add(Base + 2);
		Page.Triangles.Add(Base + 3);
	};

	for (const FWorldMapStateLabelPath& Label : StateLabelPaths)
	{
		if (Label.StateID <= 0 || Label.CurveUV.Num() < 2) continue;
		const uint32 EntityKind = Label.FeudalTitleID <= 0 ? WorldMapPrivate::StateLabelEntityKind
			: (Label.bDuchyTitle ? WorldMapPrivate::DuchyLabelEntityKind : WorldMapPrivate::CountyLabelEntityKind);
		const int32 EntityID = Label.FeudalTitleID <= 0 ? Label.StateID : Label.FeudalTitleID;
		const uint64 LabelCacheKey = WorldMapPrivate::MakeLabelMeshCacheKey(EntityID, EntityKind);
		if (bIncrementalRebuild && !DirtyLabelKeys->Contains(LabelCacheKey)) continue;
		FWorldMapLabelMeshEntityCache& EntityGeometry = LabelMeshGeometryCache.FindOrAdd(LabelCacheKey);
		if (EntityGeometry.Pages.IsEmpty()) EntityGeometry.Pages.SetNum(PageCount);
		TArray<FPageMesh>* LabelFacePages = &EntityGeometry.Pages;
		const FWorldMapFeudalTitleEntity* FeudalTitle = Label.FeudalTitleID > 0
			? FeudalTitles.FindByPredicate([&Label](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == Label.FeudalTitleID; })
			: nullptr;
		const FWorldMapStateEntity* State = Label.FeudalTitleID == 0
			? StateEntities.FindByPredicate([&Label](const FWorldMapStateEntity& Entry) { return Entry.StateID == Label.StateID; })
			: nullptr;
		const FString LabelText = FeudalTitle ? FeudalTitle->Name : (State ? State->Name : FString());
		if (LabelText.IsEmpty())
		{
			UE_LOG(LogTemp, Warning, TEXT("Map label path %d has no entity name."), Label.FeudalTitleID > 0 ? Label.FeudalTitleID : Label.StateID);
			continue;
		}

		TArray<FVector2D> Path;
		Path.Reserve(Label.CurveUV.Num());
		for (const FVector2D& UV : Label.CurveUV)
			Path.Emplace((UV.X - 0.5f) * WorldWidthCm, (0.5f - UV.Y) * MapHeight);
		TArray<double> Cumulative;
		Cumulative.Init(0.0, Path.Num());
		for (int32 Index = 1; Index < Path.Num(); ++Index)
			Cumulative[Index] = Cumulative[Index - 1] + FVector2D::Distance(Path[Index - 1], Path[Index]);
		// Give every state name a stable reading direction. The graph diameter can be
		// discovered from either end, which otherwise made neighboring labels flip.
		if (Path.Last().X < Path[0].X || (FMath::IsNearlyEqual(Path.Last().X, Path[0].X) && Path.Last().Y < Path[0].Y))
		{
			Algo::Reverse(Path);
			Cumulative.Init(0.0, Path.Num());
			for (int32 Index = 1; Index < Path.Num(); ++Index)
				Cumulative[Index] = Cumulative[Index - 1] + FVector2D::Distance(Path[Index - 1], Path[Index]);
		}
		const double PathLength = Cumulative.Last();

		FVector2D CenterLocal((Label.OpenCenterUV.X - 0.5f) * WorldWidthCm, (0.5f - Label.OpenCenterUV.Y) * MapHeight);
		if (PathLength < 10.0) continue;
		double CenterDistance = PathLength * 0.5;
		double BestCenterError = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index < Path.Num(); ++Index)
		{
			const double Error = FVector2D::DistSquared(Path[Index], CenterLocal);
			if (Error < BestCenterError) { BestCenterError = Error; CenterDistance = Cumulative[Index]; }
		}

		struct FGlyphRunEntry { int32 Character = 0; double Advance = 0.0; };
		TArray<FGlyphRunEntry> Glyphs;
		double TotalAdvance = 0.0;
		const double FontHeight = FMath::Max(1.0f, RenderFont->GetMaxCharHeight());
		const double Tracking = FontHeight * 0.06;
		bool bHasEveryGlyph = true;
		for (int32 CharIndex = 0; CharIndex < LabelText.Len(); ++CharIndex)
		{
			const bool bWhitespace = FChar::IsWhitespace(LabelText[CharIndex]);
			const TCHAR Character = bWhitespace ? TEXT(' ') : RenderFont->RemapChar(LabelText[CharIndex]);
			if ((!bWhitespace && Character == UFont::NULLCHARACTER) || !RenderFont->Characters.IsValidIndex(Character))
			{
				UE_LOG(LogTemp, Warning, TEXT("State label font '%s' has no glyph for character U+%04X in state %d."),
					*RenderFont->GetPathName(), static_cast<uint32>(LabelText[CharIndex]), Label.FeudalTitleID > 0 ? Label.FeudalTitleID : Label.StateID);
				bHasEveryGlyph = false;
				break;
			}
			const FFontCharacter& Glyph = RenderFont->Characters[Character];
			const double GlyphWidth = bWhitespace ? 0.0 : FMath::Max(0, Glyph.USize);
			const double Advance = bWhitespace
				? FontHeight * 0.38
				: FMath::Max(1.0, GlyphWidth) + FMath::Max(0, RenderFont->Kerning) + Tracking;
			Glyphs.Add({ Character, Advance });
			TotalAdvance += Advance;
		}
		if (!bHasEveryGlyph || Glyphs.IsEmpty() || TotalAdvance <= 0.0) continue;
		// This mesh basis runs opposite to TextRender's baseline; reverse the run too
		// so reading order stays left-to-right after the horizontal correction.
		Algo::Reverse(Glyphs);

		const double CenteredPathCapacity = 2.0 * FMath::Min(CenterDistance, PathLength - CenterDistance);
		const double ShapeHeightCap = FMath::Max(1.0, static_cast<double>(Label.LineClearanceCm) * 0.60);
		const double TargetWidth = FMath::Min(FMath::Min(PathLength * 0.98, CenteredPathCapacity * 0.99),
			FMath::Min(static_cast<double>(MaxTextHeightCm), ShapeHeightCap) * TotalAdvance / FontHeight);
		if (TargetWidth <= 0.0) continue;
		const double InitialScale = TargetWidth / TotalAdvance;
		struct FGlyphPlacement
		{
			int32 Character = 0;
			int32 Page = 0;
			FVector2D Center = FVector2D::ZeroVector;
			FVector2D Tangent = FVector2D(1.0, 0.0);
			FVector2D Up = FVector2D(0.0, 1.0);
			double HalfWidth = 0.0;
			double HalfHeight = 0.0;
			double U0 = 0.0, V0 = 0.0, U1 = 0.0, V1 = 0.0;
		};
		auto BuildPlacements = [&](const double CandidateScale, TArray<FGlyphPlacement>& OutPlacements)
		{
			OutPlacements.Reset();
			const double StartDistance = CenterDistance - TotalAdvance * CandidateScale * 0.5;
			if (StartDistance < 0.0 || StartDistance + TotalAdvance * CandidateScale > PathLength) return false;
			double Cursor = StartDistance;
			for (const FGlyphRunEntry& Entry : Glyphs)
			{
				const double Advance = Entry.Advance * CandidateScale;
				if (FChar::IsWhitespace(static_cast<TCHAR>(Entry.Character))) { Cursor += Advance; continue; }
				const FFontCharacter& Glyph = RenderFont->Characters[Entry.Character];
				if (!RenderFont->Textures.IsValidIndex(Glyph.TextureIndex)) return false;
				const double GlyphWidth = FMath::Max(1, Glyph.USize) * CandidateScale;
				const double GlyphHeight = FMath::Max(1, Glyph.VSize) * CandidateScale;
				const double CenterDistanceForGlyph = Cursor + Advance * 0.5;
				FVector2D Center, Tangent;
				const double TangentSpan = FMath::Max(20.0, GlyphWidth * 0.65);
				FVector2D Before, BeforeTangent, After, AfterTangent;
				if (!SamplePath(Path, Cumulative, CenterDistanceForGlyph, Center, Tangent) ||
					!SamplePath(Path, Cumulative, CenterDistanceForGlyph - TangentSpan, Before, BeforeTangent) ||
					!SamplePath(Path, Cumulative, CenterDistanceForGlyph + TangentSpan, After, AfterTangent)) return false;
				Tangent = After - Before;
				if (!Tangent.Normalize()) Tangent = BeforeTangent;
				// The path was globally normalized above; keep every local tangent aligned
				// with path progression so glyphs do not mirror independently at bends.
				const FVector2D Up(-Tangent.Y, Tangent.X);
				const double BaselineOffset = (FontHeight * 0.32 - Glyph.VerticalOffset - Glyph.VSize * 0.5) * CandidateScale;
				Center += Up * BaselineOffset;
				FGlyphPlacement Placement;
				Placement.Character = Entry.Character;
				Placement.Page = Glyph.TextureIndex;
				Placement.Center = Center;
				Placement.Tangent = Tangent;
				Placement.Up = Up;
				Placement.HalfWidth = GlyphWidth * 0.5;
				Placement.HalfHeight = GlyphHeight * 0.5;
				const UTexture* Atlas = RenderFont->Textures[Glyph.TextureIndex];
				if (!Atlas) return false;
				const double AtlasWidth = FMath::Max(1.0f, Atlas->GetSurfaceWidth());
				const double AtlasHeight = FMath::Max(1.0f, Atlas->GetSurfaceHeight());
				Placement.U0 = Glyph.StartU / AtlasWidth;
				Placement.V0 = Glyph.StartV / AtlasHeight;
				Placement.U1 = (Glyph.StartU + Glyph.USize) / AtlasWidth;
				Placement.V1 = (Glyph.StartV + Glyph.VSize) / AtlasHeight;
				OutPlacements.Add(Placement);
				Cursor += Advance;
			}
			return true;
		};
		TArray<FGlyphPlacement> Placements;
		if (!BuildPlacements(InitialScale, Placements)) continue;
		bool bFoundValidScale = false;
		double LowScale = 0.0, HighScale = InitialScale;
		TArray<FGlyphPlacement> BestPlacements;
		for (int32 Attempt = 0; Attempt < 12; ++Attempt)
		{
			const double CandidateScale = (LowScale + HighScale) * 0.5;
			TArray<FGlyphPlacement> CandidatePlacements;
			if (BuildPlacements(CandidateScale, CandidatePlacements))
			{
				LowScale = CandidateScale;
				bFoundValidScale = true;
				BestPlacements = MoveTemp(CandidatePlacements);
			}
			else
			{
				HighScale = CandidateScale;
			}
		}
		if (bFoundValidScale)
		{
		}
		if (!bFoundValidScale)
		{
			// Tiny islands and very narrow states still get a label. Use a conservative
			// minimum scale and clip no geometry; the path solver places it in owned land.
			const double TinyScale = FMath::Max(0.001, InitialScale * 0.75);
			if (!BuildPlacements(TinyScale, BestPlacements)) continue;
			LowScale = TinyScale;
			UE_LOG(LogTemp, Warning, TEXT("State label %d required minimum scale %.4f to remain visible."), Label.StateID, TinyScale);
		}
		else if (!BuildPlacements(LowScale, BestPlacements))
		{
			continue;
		}
		++LabelPathsDrawn;
		const double FinalScale = LowScale;
		MinFinalGlyphHeightCm = FMath::Min(MinFinalGlyphHeightCm, FontHeight * FinalScale);
		MaxFinalGlyphHeightCm = FMath::Max(MaxFinalGlyphHeightCm, FontHeight * FinalScale);
		for (const FGlyphPlacement& Placement : BestPlacements)
		{
			if (!LabelFacePages->IsValidIndex(Placement.Page)) continue;
			AppendGlyphQuad((*LabelFacePages)[Placement.Page], Placement.Center, Placement.Tangent, Placement.Up,
				Placement.HalfWidth, Placement.HalfHeight,
				Placement.U0, Placement.V0, Placement.U1, Placement.V1, StateLabelTextColor.ToFColor(true));
			++GlyphsDrawn;
		}
	}
	const double CacheMergeStartedAt = FPlatformTime::Seconds();
	auto MergePageGeometry = [](TArray<FPageMesh>& DestinationPages, const TArray<FPageMesh>& SourcePages)
	{
		for (int32 PageIndex = 0; PageIndex < FMath::Min(DestinationPages.Num(), SourcePages.Num()); ++PageIndex)
		{
			FPageMesh& Destination = DestinationPages[PageIndex];
			const FPageMesh& Source = SourcePages[PageIndex];
			const int32 VertexBase = Destination.Vertices.Num();
			Destination.Vertices.Append(Source.Vertices);
			Destination.UVs.Append(Source.UVs);
			Destination.Normals.Append(Source.Normals);
			Destination.Colors.Append(Source.Colors);
			Destination.Tangents.Append(Source.Tangents);
			Destination.Triangles.Reserve(Destination.Triangles.Num() + Source.Triangles.Num());
			for (const int32 TriangleIndex : Source.Triangles) Destination.Triangles.Add(VertexBase + TriangleIndex);
		}
	};
	for (const TPair<uint64, FWorldMapLabelMeshEntityCache>& CachedLabel : LabelMeshGeometryCache)
	{
		const uint32 EntityKind = static_cast<uint32>(CachedLabel.Key >> 32);
		TArray<FPageMesh>* DestinationPages = EntityKind == WorldMapPrivate::StateLabelEntityKind ? &StateFacePages
			: (EntityKind == WorldMapPrivate::DuchyLabelEntityKind ? &DuchyFacePages : &CountyFacePages);
		MergePageGeometry(*DestinationPages, CachedLabel.Value.Pages);
	}
	bLabelMeshGeometryCacheValid = true;
	const double CacheMergeMs = (FPlatformTime::Seconds() - CacheMergeStartedAt) * 1000.0;
	for (int32 PageIndex = 0; PageIndex < PageCount; ++PageIndex)
	{
		UTexture* FontAtlas = RenderFont->Textures[PageIndex];
		if (!FontAtlas) continue;
		const bool bHasPageGeometry = !StateFacePages[PageIndex].Vertices.IsEmpty()
			|| !DuchyFacePages[PageIndex].Vertices.IsEmpty() || !CountyFacePages[PageIndex].Vertices.IsEmpty();
		if (!bHasPageGeometry) continue;
		UMaterialInstanceDynamic* FaceMID = UMaterialInstanceDynamic::Create(LabelMaterial, this);
		if (!FaceMID) continue;
		for (const FMaterialParameterInfo& FontParameter : FontParameters)
		{
			FaceMID->SetFontParameterValue(FontParameter, RenderFont, PageIndex);
		}
		FaceMID->SetScalarParameterValue(TEXT("LabelOutlineExpand"), 0.0f);
		auto AddPageSection = [PageIndex, FaceMID](UProceduralMeshComponent* Component, TArray<FPageMesh>& Pages)
		{
			FPageMesh& Page = Pages[PageIndex];
			if (Page.Vertices.IsEmpty()) return;
			Component->CreateMeshSection(PageIndex, Page.Vertices, Page.Triangles, Page.Normals, Page.UVs, Page.Colors, Page.Tangents, false);
			Component->SetMaterial(PageIndex, FaceMID);
		};
		AddPageSection(StateLabelMeshComponent, StateFacePages);
		AddPageSection(DuchyLabelMeshComponent, DuchyFacePages);
		AddPageSection(CountyLabelMeshComponent, CountyFacePages);
		StateLabelMaterialInstances.Add(FaceMID);
	}
	UpdateStateLabelVisibility();
	const double SafeMinGlyphHeightCm = LabelPathsDrawn > 0 ? MinFinalGlyphHeightCm : 0.0;
	UE_LOG(LogTemp, Display, TEXT("Curved state-label batch: %d labels, %d glyphs, %d font pages/draw layers; font '%s'; glyph height %.2f..%.2f cm."),
		LabelPathsDrawn, GlyphsDrawn, PageCount, *RenderFont->GetPathName(), SafeMinGlyphHeightCm, MaxFinalGlyphHeightCm);
	UE_LOG(LogTemp, Display, TEXT("Curved state-label mesh %s update took %.2f ms (generated %d paths/%d glyphs; merged %d cached labels in %.2f ms)."),
		bIncrementalRebuild ? TEXT("incremental") : TEXT("full"), (FPlatformTime::Seconds() - LabelMeshStartedAt) * 1000.0,
		LabelPathsDrawn, GlyphsDrawn, LabelMeshGeometryCache.Num(), CacheMergeMs);
}

void AWorldReliefMapActor::RebuildStateLabelData()
{
	++StateLabelCurveGenerationSerial;
	PendingStateLabelCurveIDs.Reset();
	if (LocationStateIds.IsEmpty())
	{
		LastBuildMessage = TEXT("Cannot build state labels: hierarchy ownership data is empty. Generate or load the world hierarchy first.");
		UE_LOG(LogTemp, Warning, TEXT("%s"), *LastBuildMessage);
		return;
	}
	const FString CsvPath = FPaths::IsRelative(LocationDataOutputPath)
		? FPaths::Combine(FPaths::ProjectDir(), LocationDataOutputPath)
		: LocationDataOutputPath;
	FString Csv;
	if (!FFileHelper::LoadFileToString(Csv, *CsvPath))
	{
		LastBuildMessage = FString::Printf(TEXT("Could not load location label metadata: %s"), *CsvPath);
		UE_LOG(LogTemp, Warning, TEXT("%s"), *LastBuildMessage);
		return;
	}

	TArray<FString> Lines;
	Csv.ParseIntoArrayLines(Lines, false);
	if (Lines.Num() < 2)
	{
		LastBuildMessage = TEXT("Location metadata CSV has no location rows.");
		UE_LOG(LogTemp, Warning, TEXT("%s"), *LastBuildMessage);
		return;
	}
	int32 MaxStateID = 0;
	for (const int32 OwnerID : LocationStateIds) MaxStateID = FMath::Max(MaxStateID, OwnerID);
	StateLabelData.Reset();
	StateLabelData.SetNum(MaxStateID + 1);
	StateLabelPaths.Reset();
	for (int32 StateID = 0; StateID <= MaxStateID; ++StateID) StateLabelData[StateID].StateID = StateID;
	LocationCenterUVByID.Init(FVector2D::ZeroVector, LocationStateIds.Num());
	LocationAreaByID.Init(0, LocationStateIds.Num());
	LocationAdjacencyEdges.Reset();
	int32 LoadedCount = 0;
	for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
	{
		TArray<FString> Fields;
		Lines[LineIndex].ParseIntoArray(Fields, TEXT(","), false);
		if (Fields.Num() < 7) continue;
		const int32 LocationID = FCString::Atoi(*Fields[0]);
		if (LocationID <= 0 || !LocationCenterUVByID.IsValidIndex(LocationID)) continue;
		const FVector2D LabelUV(FCString::Atod(*Fields[4]), FCString::Atod(*Fields[5]));
		const int64 Area = FMath::Max<int64>(0, FCString::Atoi64(*Fields[6]));
		LocationCenterUVByID[LocationID] = LabelUV;
		LocationAreaByID[LocationID] = Area;
		if (Fields.Num() > 8)
		{
			TArray<FString> NeighborFields;
			Fields[8].ParseIntoArray(NeighborFields, TEXT(";"), true);
			for (const FString& NeighborField : NeighborFields)
			{
				const int32 NeighborID = FCString::Atoi(*NeighborField);
				if (NeighborID > LocationID && LocationStateIds.IsValidIndex(NeighborID))
					LocationAdjacencyEdges.Emplace(LocationID, NeighborID);
			}
		}
		const int32 StateID = LocationStateIds.IsValidIndex(LocationID) ? LocationStateIds[LocationID] : 0;
		if (StateID > 0 && StateLabelData.IsValidIndex(StateID))
		{
			StateLabelData[StateID].LandArea += Area;
			StateLabelData[StateID].WeightedCenterSumUV += LabelUV * static_cast<double>(Area);
		}
		++LoadedCount;
	}
	for (int32 StateID = 1; StateID < StateLabelData.Num(); ++StateID) UpdateStateLabelAnchor(StateID);
	RebuildStateLabelRuntimeCaches();
	for (int32 StateID = 1; StateID < StateLabelData.Num(); ++StateID) RebuildStateLabelCurve(StateID);
	RebuildFeudalTitleLabelPaths();
	StateLabelPathFormatVersion = WorldMapPrivate::StateLabelPathFormatVersion;
	LastBuildMessage = FString::Printf(TEXT("Built curved state-label paths for %d locations and %d owned states from %s."), LoadedCount, StateLabelData.Num() - 1, *CsvPath);
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
	Modify();
	MarkPackageDirty();
	RebuildStateLabelMesh();
}

void AWorldReliefMapActor::SetStateMapColor(const int32 StateID, const FLinearColor NewColor)
{
	if (StateID <= 0) return;
	FWorldMapStateEntity* StateEntity = StateEntities.FindByPredicate([StateID](const FWorldMapStateEntity& State) { return State.StateID == StateID; });
	if (!StateEntity)
	{
		StateEntity = &StateEntities.AddDefaulted_GetRef();
		StateEntity->StateID = StateID;
		StateEntity->Name = FString::Printf(TEXT("State %d"), StateID);
		StateEntity->Leader = NewObject<ULeaderCharacter>(this, NAME_None, RF_Transactional);
		if (StateEntity->Leader)
			StateEntity->Leader->InitializeGeneratedCharacter(StateID, HierarchyGenerationSeed ^ StateID);
	}
	StateEntity->MapColor = FLinearColor(NewColor.R, NewColor.G, NewColor.B, 1.0f);
	RefreshLocationStateLookupTexture();
	Modify();
	MarkPackageDirty();
}

void AWorldReliefMapActor::SetCameraZoomLevel(const float MapLevel)
{
	const float NewZoom = static_cast<float>(FMath::RoundToInt(FMath::Clamp(FMath::IsFinite(MapLevel) ? MapLevel : 0.0f, 0.0f, 2.0f)));
	const bool bZoomChanged = !FMath::IsNearlyEqual(CameraZoomLevel, NewZoom);
	CameraZoomLevel = NewZoom;
	const EWorldMapSelectionMode DesiredMode = NewZoom <= 0.0f ? EWorldMapSelectionMode::Location
		: (NewZoom < 2.0f ? EWorldMapSelectionMode::Province : MapModeSelection);
	UpdateStateLabelVisibility();
	if (SelectedMapEntityMode != DesiredMode)
	{
		SetSelectedMapEntity(SelectedLocationID, DesiredMode);
		return;
	}
	if (!bZoomChanged) return;
	for (UMaterialInstanceDynamic* MaterialInstance : SurfaceMaterialInstances) ApplySelectionParameters(MaterialInstance);
	for (UMaterialInstanceDynamic* MaterialInstance : BorderMaterialInstances) ApplySelectionParameters(MaterialInstance);
}

bool AWorldReliefMapActor::BuildFromImages()
{
	using namespace WorldMapPrivate;
	LastBuildMessage.Reset();
	const FString Folder = FPaths::ConvertRelativePathToFull(SourceDataDirectory.Path);
	FHeightImage Heights, LandHeights;
	FMaskImage LandMask;
	FString Error;
	if (!LoadHeight(FPaths::Combine(Folder, HeightmapFile), Heights, Error) ||
		!LoadHeight(FPaths::Combine(Folder, LandHeightmapFile), LandHeights, Error) ||
		!LoadMask(FPaths::Combine(Folder, LandMaskFile), LandMask, Error))
	{
		LastBuildMessage = Error;
		return false;
	}
	if (Heights.Width != LandHeights.Width || Heights.Height != LandHeights.Height ||
		Heights.Width != LandMask.Width || Heights.Height != LandMask.Height)
	{
		LastBuildMessage = TEXT("Source PNG dimensions do not match.");
		return false;
	}

	// Step 4 halves vertex density on each axis compared with step 2.
	const int32 Step = FMath::Clamp(SourcePixelStep, 4, 32);
	const int32 SamplesX = (Heights.Width - 1) / Step + 1;
	const int32 SamplesY = (Heights.Height - 1) / Step + 1;
	TArray<FColor> ClimateSamples;
	TArray<FColor> SatelliteSamples;
	if (!LoadSampledColor(FPaths::Combine(Folder, ClimateFile), Heights.Width, Heights.Height, SamplesX, SamplesY, ClimateSamples, Error) ||
		!LoadSampledColor(FPaths::Combine(Folder, SatelliteFile), Heights.Width, Heights.Height, SamplesX, SamplesY, SatelliteSamples, Error))
	{
		LastBuildMessage = Error;
		return false;
	}
	const int32 CellsX = SamplesX - 1;
	const int32 CellsY = SamplesY - 1;
	constexpr int32 TilesX = 8;
	constexpr int32 TilesY = 4;
	const float MapHeightCm = WorldWidthCm * static_cast<float>(Heights.Height - 1) / static_cast<float>(Heights.Width - 1);
	const float CellX = WorldWidthCm / CellsX;
	const float CellY = MapHeightCm / CellsY;

	TArray<float> SampleHeights;
	TArray<FColor> SampleColors;
	TArray<uint8> SampleLand;
	const int64 SampleCount = static_cast<int64>(SamplesX) * SamplesY;
	SampleHeights.SetNumUninitialized(static_cast<int32>(SampleCount));
	SampleColors.SetNumUninitialized(static_cast<int32>(SampleCount));
	SampleLand.SetNumUninitialized(static_cast<int32>(SampleCount));
	const float CurveExponent = FMath::Clamp(ElevationCurveExponent, 0.25f, 2.0f);
	const float MountainThreshold = FMath::Clamp(MountainCoreThreshold, 0.5f, 0.98f);
	const float MountainExponent = FMath::Max(1.0f, MountainCoreExponent);
	const float PeakThreshold = FMath::Clamp(MountainPeakThreshold, MountainThreshold + 0.01f, 0.99f);
	const float PeakExponent = FMath::Max(1.0f, MountainPeakExponent);

	for (int32 Y = 0; Y < SamplesY; ++Y)
	{
		const int32 SourceY = FMath::RoundToInt(static_cast<float>(Y) * (Heights.Height - 1) / FMath::Max(1, SamplesY - 1));
		for (int32 X = 0; X < SamplesX; ++X)
		{
			const int32 SourceX = FMath::RoundToInt(static_cast<float>(X) * (Heights.Width - 1) / FMath::Max(1, SamplesX - 1));
			const int64 SourceIndex = static_cast<int64>(SourceY) * Heights.Width + SourceX;
			const int64 SampleIndex = static_cast<int64>(Y) * SamplesX + X;
			const bool bLand = LandMask.Pixels[SourceIndex] >= 128;
			SampleLand[SampleIndex] = bLand ? 1 : 0;

			const float RawElevation = bUseLandHeightmapForElevation
				? static_cast<float>(LandHeights.Pixels[SourceIndex]) / 65535.0f
				: FMath::Clamp((static_cast<float>(Heights.Pixels[SourceIndex]) - 29789.0f) / (65535.0f - 29789.0f), 0.0f, 1.0f);
			const float Height01 = bLand
				? FMath::Pow(FMath::Clamp(RawElevation, 0.0f, 1.0f), CurveExponent)
				: 0.0f;
			SampleHeights[SampleIndex] = bLand ? FMath::Clamp(RawElevation, 0.0f, 1.0f) : 0.0f;

			if (ColorSource == EWorldMapColorSource::Koppen)
				SampleColors[SampleIndex] = ClimateSamples[SampleIndex];
			else if (ColorSource == EWorldMapColorSource::Elevation)
				SampleColors[SampleIndex] = ElevationColor(Height01);
			else
				SampleColors[SampleIndex] = SatelliteSamples[SampleIndex];
		}
	}

	// A small land-only blur removes sampling teeth without pulling the coastline into the sea.
	TArray<float> FilteredHeights = SampleHeights;
	const float Smoothing = FMath::Clamp(HeightSmoothing, 0.0f, 1.0f);
	for (int32 Y = 0; Y < SamplesY; ++Y)
	{
		for (int32 X = 0; X < SamplesX; ++X)
		{
			const int64 SampleIndex = static_cast<int64>(Y) * SamplesX + X;
			if (SampleLand[SampleIndex] == 0 || Smoothing <= 0.0f)
				continue;

			float WeightedHeight = 0.0f;
			float WeightSum = 0.0f;
			for (int32 OffsetY = -1; OffsetY <= 1; ++OffsetY)
			{
				for (int32 OffsetX = -1; OffsetX <= 1; ++OffsetX)
				{
					const int32 NeighborX = X + OffsetX;
					const int32 NeighborY = Y + OffsetY;
					if (NeighborX < 0 || NeighborX >= SamplesX || NeighborY < 0 || NeighborY >= SamplesY)
						continue;

					const int64 NeighborIndex = static_cast<int64>(NeighborY) * SamplesX + NeighborX;
					if (SampleLand[NeighborIndex] == 0)
						continue;

					const float WeightX = OffsetX == 0 ? 2.0f : 1.0f;
					const float WeightY = OffsetY == 0 ? 2.0f : 1.0f;
					const float Weight = WeightX * WeightY;
					WeightedHeight += SampleHeights[NeighborIndex] * Weight;
					WeightSum += Weight;
				}
			}

			if (WeightSum > 0.0f)
				FilteredHeights[SampleIndex] = FMath::Lerp(SampleHeights[SampleIndex], WeightedHeight / WeightSum, Smoothing);
		}
	}

	// Chamfer distance field from the binary shoreline, measured in world centimeters.
	const float UnreachedDistance = 1.0e20f;
	const float DiagonalStep = FMath::Sqrt(CellX * CellX + CellY * CellY);
	TArray<float> CoastDistance;
	CoastDistance.Init(UnreachedDistance, static_cast<int32>(SampleCount));
	for (int64 Index = 0; Index < SampleCount; ++Index)
	{
		if (SampleLand[Index] == 0)
			CoastDistance[Index] = 0.0f;
	}

	for (int32 Y = 0; Y < SamplesY; ++Y)
	{
		for (int32 X = 0; X < SamplesX; ++X)
		{
			const int64 Index = static_cast<int64>(Y) * SamplesX + X;
			if (SampleLand[Index] == 0)
				continue;
			float Distance = CoastDistance[Index];
			if (X > 0) Distance = FMath::Min(Distance, CoastDistance[Index - 1] + CellX);
			if (Y > 0) Distance = FMath::Min(Distance, CoastDistance[Index - SamplesX] + CellY);
			if (Y > 0 && X > 0) Distance = FMath::Min(Distance, CoastDistance[Index - SamplesX - 1] + DiagonalStep);
			if (Y > 0 && X + 1 < SamplesX) Distance = FMath::Min(Distance, CoastDistance[Index - SamplesX + 1] + DiagonalStep);
			CoastDistance[Index] = Distance;
		}
	}

	for (int32 Y = SamplesY - 1; Y >= 0; --Y)
	{
		for (int32 X = SamplesX - 1; X >= 0; --X)
		{
			const int64 Index = static_cast<int64>(Y) * SamplesX + X;
			if (SampleLand[Index] == 0)
				continue;
			float Distance = CoastDistance[Index];
			if (X + 1 < SamplesX) Distance = FMath::Min(Distance, CoastDistance[Index + 1] + CellX);
			if (Y + 1 < SamplesY) Distance = FMath::Min(Distance, CoastDistance[Index + SamplesX] + CellY);
			if (Y + 1 < SamplesY && X + 1 < SamplesX) Distance = FMath::Min(Distance, CoastDistance[Index + SamplesX + 1] + DiagonalStep);
			if (Y + 1 < SamplesY && X > 0) Distance = FMath::Min(Distance, CoastDistance[Index + SamplesX - 1] + DiagonalStep);
			CoastDistance[Index] = Distance;
		}
	}

	const float RampWidthCm = FMath::Max(CoastalRampWidthCm, FMath::Max(CellX, CellY));
	const float BaseLandHeightCm = FMath::Max(0.0f, LandBaseHeightCm);
	const float ReliefCm = FMath::Max(0.0f, MaximumReliefCm);
	const float UVTileSizeCm = FMath::Max(100.0f, TextureUVTileSizeCm);
	for (int64 Index = 0; Index < SampleCount; ++Index)
	{
		if (SampleLand[Index] == 0)
		{
			SampleHeights[Index] = 0.0f;
			SampleColors[Index].A = 0;
			continue;
		}

		const float RampT = FMath::Clamp(CoastDistance[Index] / RampWidthCm, 0.0f, 1.0f);
		const float CoastBlend = RampT * RampT * (3.0f - 2.0f * RampT);
		float Height01 = FMath::Pow(FMath::Clamp(FilteredHeights[Index], 0.0f, 1.0f), CurveExponent);
		if (Height01 > PeakThreshold)
		{
			const float PeakT = (Height01 - PeakThreshold) / (1.0f - PeakThreshold);
			Height01 = PeakThreshold + (1.0f - PeakThreshold) * FMath::Pow(PeakT, PeakExponent);
		}
		else if (Height01 > MountainThreshold)
		{
			const float ShoulderT = (Height01 - MountainThreshold) / (PeakThreshold - MountainThreshold);
			Height01 = MountainThreshold + (PeakThreshold - MountainThreshold) * FMath::Pow(ShoulderT, MountainExponent);
		}
		// Keep the whole land mask above sea level; only the source relief eases in at the coast.
		SampleHeights[Index] = BaseLandHeightCm + Height01 * ReliefCm * CoastBlend;

		// Vertex alpha is reserved for the future shoreline/rim material.
		SampleColors[Index].A = static_cast<uint8>(FMath::RoundToInt(CoastBlend * 255.0f));
	}

	TArray<FVector> WaterVertices;
	TArray<int32> WaterTriangles;
	TArray<FVector> WaterNormals;
	TArray<FVector2D> WaterUVs;
	TArray<FColor> WaterColors;
	TArray<FProcMeshTangent> WaterTangents;
	TArray<uint16> RiverHeightMap;
	int32 RiverSegmentCount = 0;
	int32 LakeCellCount = 0;
	int32 LakeCount = 0;
	if (bGenerateWaterBodies)
	{
		if (bExportRiverHeightmap || bCarveRiversIntoTerrain)
		{
			RiverHeightMap.Init(32768, Heights.Width * Heights.Height);
		}
		const int32 HydroStep = FMath::Clamp(HydrologyPixelStep, 4, 32);
		const int32 HydroX = (Heights.Width - 1) / HydroStep + 1;
		const int32 HydroY = (Heights.Height - 1) / HydroStep + 1;
		const int32 HydroCount = HydroX * HydroY;
		const float HydroCellX = WorldWidthCm / FMath::Max(1, HydroX - 1);
		const float HydroCellY = MapHeightCm / FMath::Max(1, HydroY - 1);
		const float HydroReliefCm = FMath::Max(1.0f, ReliefCm);
		TArray<float> RawHydroHeight;
		TArray<float> FilledHydroHeight;
		TArray<uint8> HydroLand;
		TArray<uint8> Visited;
		TArray<int32> Parent;
		TArray<int32> PopOrder;
		RawHydroHeight.SetNumUninitialized(HydroCount);
		FilledHydroHeight.SetNumUninitialized(HydroCount);
		HydroLand.SetNumUninitialized(HydroCount);
		Visited.Init(0, HydroCount);
		Parent.Init(INDEX_NONE, HydroCount);
		PopOrder.Reserve(HydroCount);

		auto TransformHeight = [CurveExponent, MountainThreshold, MountainExponent, PeakThreshold, PeakExponent](const float Raw)
		{
			float H = FMath::Pow(FMath::Clamp(Raw, 0.0f, 1.0f), CurveExponent);
			if (H > PeakThreshold)
			{
				const float T = (H - PeakThreshold) / (1.0f - PeakThreshold);
				H = PeakThreshold + (1.0f - PeakThreshold) * FMath::Pow(T, PeakExponent);
			}
			else if (H > MountainThreshold)
			{
				const float T = (H - MountainThreshold) / (PeakThreshold - MountainThreshold);
				H = MountainThreshold + (PeakThreshold - MountainThreshold) * FMath::Pow(T, MountainExponent);
			}
			return H;
		};

		for (int32 Y = 0; Y < HydroY; ++Y)
		{
			const int32 SourceY = FMath::RoundToInt(static_cast<float>(Y) * (Heights.Height - 1) / FMath::Max(1, HydroY - 1));
			for (int32 X = 0; X < HydroX; ++X)
			{
				const int32 SourceX = FMath::RoundToInt(static_cast<float>(X) * (Heights.Width - 1) / FMath::Max(1, HydroX - 1));
				const int32 SourceIndex = SourceY * Heights.Width + SourceX;
				const int32 Index = Y * HydroX + X;
				HydroLand[Index] = LandMask.Pixels[SourceIndex] >= 128 ? 1 : 0;
				// The land-only texture suppresses most lowland relief; use the full elevation map for drainage.
				RawHydroHeight[Index] = HydroLand[Index]
					? FMath::Clamp((static_cast<float>(Heights.Pixels[SourceIndex]) - 29789.0f) / (65535.0f - 29789.0f), 0.0f, 1.0f)
					: 0.0f;
				FilledHydroHeight[Index] = RawHydroHeight[Index];
			}
		}

		struct FFloodNode { float Height; int32 Index; };
		struct FMinFloodNode
		{
			bool operator()(const FFloodNode& A, const FFloodNode& B) const { return A.Height > B.Height; }
		};
		std::priority_queue<FFloodNode, std::vector<FFloodNode>, FMinFloodNode> FloodQueue;
		for (int32 Y = 0; Y < HydroY; ++Y)
		{
			for (int32 X = 0; X < HydroX; ++X)
			{
				const int32 Index = Y * HydroX + X;
				const bool bMapEdge = X == 0 || Y == 0 || X == HydroX - 1 || Y == HydroY - 1;
				if (HydroLand[Index] == 0 || bMapEdge)
				{
					Visited[Index] = 1;
					FloodQueue.push({FilledHydroHeight[Index], Index});
				}
			}
		}

		const int32 NeighborX[8] = { -1, 0, 1, -1, 1, -1, 0, 1 };
		const int32 NeighborY[8] = { -1, -1, -1, 0, 0, 1, 1, 1 };
		while (!FloodQueue.empty())
		{
			const FFloodNode Current = FloodQueue.top();
			FloodQueue.pop();
			PopOrder.Add(Current.Index);
			const int32 X = Current.Index % HydroX;
			const int32 Y = Current.Index / HydroX;
			for (int32 N = 0; N < 8; ++N)
			{
				const int32 NX = X + NeighborX[N];
				const int32 NY = Y + NeighborY[N];
				if (NX < 0 || NX >= HydroX || NY < 0 || NY >= HydroY) continue;
				const int32 NextIndex = NY * HydroX + NX;
				if (Visited[NextIndex]) continue;
				Visited[NextIndex] = 1;
				Parent[NextIndex] = Current.Index;
				FilledHydroHeight[NextIndex] = HydroLand[NextIndex]
					? FMath::Max(RawHydroHeight[NextIndex], Current.Height)
					: 0.0f;
				FloodQueue.push({FilledHydroHeight[NextIndex], NextIndex});
			}
		}

		TArray<uint8> LakeCandidate;
		TArray<uint8> LakeCell;
		LakeCandidate.Init(0, HydroCount);
		LakeCell.Init(0, HydroCount);
		for (int32 Index = 0; Index < HydroCount; ++Index)
		{
			const float DepressionCm = (FilledHydroHeight[Index] - RawHydroHeight[Index]) * HydroReliefCm;
			if (HydroLand[Index] && DepressionCm >= FMath::Max(1.0f, MinimumLakeDepthCm)) LakeCandidate[Index] = 1;
		}
		TArray<int32> Basin;
		for (int32 Seed = 0; Seed < HydroCount; ++Seed)
		{
			if (!LakeCandidate[Seed] || LakeCell[Seed]) continue;
			Basin.Reset();
			Basin.Add(Seed);
			LakeCell[Seed] = 1;
			for (int32 Cursor = 0; Cursor < Basin.Num(); ++Cursor)
			{
				const int32 Index = Basin[Cursor];
				const int32 X = Index % HydroX;
				const int32 Y = Index / HydroX;
				for (int32 N = 0; N < 8; ++N)
				{
					const int32 NX = X + NeighborX[N], NY = Y + NeighborY[N];
					if (NX < 0 || NX >= HydroX || NY < 0 || NY >= HydroY) continue;
					const int32 NextIndex = NY * HydroX + NX;
					if (!LakeCandidate[NextIndex] || LakeCell[NextIndex]) continue;
					LakeCell[NextIndex] = 1;
					Basin.Add(NextIndex);
				}
			}
			if (Basin.Num() < FMath::Max(4, MinimumLakeCells))
			{
				for (const int32 Index : Basin) LakeCell[Index] = 0;
			}
		}
		bool bUsedLakeFallback = false;
		bool bAnyLakeCell = false;
		for (const uint8 IsLake : LakeCell) bAnyLakeCell |= IsLake != 0;
		// Some generated worlds have no closed depressions. In that case, derive small
		// endorheic pools from separated inland local minima instead of silently producing none.
		if (!bAnyLakeCell)
		{
			TArray<TPair<float, int32>> LocalMinima;
			for (int32 Y = 1; Y < HydroY - 1; ++Y)
			{
				for (int32 X = 1; X < HydroX - 1; ++X)
				{
					const int32 Index = Y * HydroX + X;
					if (!HydroLand[Index]) continue;
					bool bIsMinimum = true;
					for (int32 N = 0; N < 8; ++N)
					{
						const int32 Neighbor = (Y + NeighborY[N]) * HydroX + X + NeighborX[N];
						if (!HydroLand[Neighbor] || RawHydroHeight[Neighbor] < RawHydroHeight[Index]) { bIsMinimum = false; break; }
					}
					if (bIsMinimum) LocalMinima.Emplace(RawHydroHeight[Index], Index);
				}
			}
			LocalMinima.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key < B.Key; });
			TArray<FIntPoint> LakeCenters;
			const int32 MinLakeSize = FMath::Max(4, MinimumLakeCells / 2);
			for (const TPair<float, int32>& Minimum : LocalMinima)
			{
			if (LakeCenters.Num() >= 96) break;
				const int32 CenterX = Minimum.Value % HydroX, CenterY = Minimum.Value / HydroX;
			const int32 Spacing = FMath::Max(8, FMath::Min(HydroX, HydroY) / 48);
				bool bTooClose = false;
				for (const FIntPoint& Existing : LakeCenters)
					if (FMath::Abs(Existing.X - CenterX) < Spacing && FMath::Abs(Existing.Y - CenterY) < Spacing) { bTooClose = true; break; }
				if (bTooClose) continue;

				for (const float FillRange : { 0.02f, 0.04f, 0.08f, 0.12f })
				{
					const float LakeLevel = FMath::Min(1.0f, Minimum.Key + FillRange);
					TArray<int32> Pool;
					for (int32 DY = -4; DY <= 4; ++DY)
					{
						for (int32 DX = -4; DX <= 4; ++DX)
						{
							if (DX * DX + DY * DY > 16) continue;
							const int32 X = CenterX + DX, Y = CenterY + DY;
						if (X < 0 || X >= HydroX || Y < 0 || Y >= HydroY) continue;
						const int32 Index = Y * HydroX + X;
						if (HydroLand[Index] && RawHydroHeight[Index] <= LakeLevel) Pool.Add(Index);
						}
					}
					if (Pool.Num() < MinLakeSize) continue;
					for (const int32 Index : Pool)
					{
						LakeCell[Index] = 1;
						FilledHydroHeight[Index] = LakeLevel;
					}
					LakeCenters.Emplace(CenterX, CenterY);
					bUsedLakeFallback = true;
					break;
				}
			}
		}
		// A single conservative majority pass rounds the coarse, cell-shaped shorelines.
		TArray<uint8> SmoothedLakeCell = LakeCell;
		for (int32 Y = 1; Y < HydroY - 1; ++Y)
		{
			for (int32 X = 1; X < HydroX - 1; ++X)
			{
				const int32 Index = Y * HydroX + X;
				if (!HydroLand[Index]) continue;
				int32 NeighborLakes = 0;
				for (int32 N = 0; N < 8; ++N) NeighborLakes += LakeCell[(Y + NeighborY[N]) * HydroX + X + NeighborX[N]];
				if (LakeCell[Index] && NeighborLakes < 3) SmoothedLakeCell[Index] = 0;
			}
		}
		LakeCell = MoveTemp(SmoothedLakeCell);
		// Build a fractional lake mask so both the displacement map and visible shore
		// use a softened contour instead of square hydrology cells.
		TArray<float> LakeCoverage;
		LakeCoverage.SetNumUninitialized(HydroCount);
		TArray<float> LakeCoverageTemp;
		LakeCoverageTemp.SetNumUninitialized(HydroCount);
		for (int32 Index = 0; Index < HydroCount; ++Index) LakeCoverage[Index] = LakeCell[Index] ? 1.0f : 0.0f;
		for (int32 Y = 0; Y < HydroY; ++Y)
		{
			for (int32 X = 0; X < HydroX; ++X)
			{
				const float Left = LakeCoverage[Y * HydroX + FMath::Max(0, X - 1)];
				const float Center = LakeCoverage[Y * HydroX + X];
				const float Right = LakeCoverage[Y * HydroX + FMath::Min(HydroX - 1, X + 1)];
				LakeCoverageTemp[Y * HydroX + X] = (Left + 2.0f * Center + Right) * 0.25f;
			}
		}
		for (int32 Y = 0; Y < HydroY; ++Y)
		{
			for (int32 X = 0; X < HydroX; ++X)
			{
				const float Top = LakeCoverageTemp[FMath::Max(0, Y - 1) * HydroX + X];
				const float Center = LakeCoverageTemp[Y * HydroX + X];
				const float Bottom = LakeCoverageTemp[FMath::Min(HydroY - 1, Y + 1) * HydroX + X];
				LakeCoverage[Y * HydroX + X] = (Top + 2.0f * Center + Bottom) * 0.25f;
			}
		}
		auto SampleLakeCoverage = [&](const float X, const float Y)
		{
			const float ClampedX = FMath::Clamp(X, 0.0f, static_cast<float>(HydroX - 1));
			const float ClampedY = FMath::Clamp(Y, 0.0f, static_cast<float>(HydroY - 1));
			const int32 X0 = FMath::FloorToInt(ClampedX), Y0 = FMath::FloorToInt(ClampedY);
			const int32 X1 = FMath::Min(HydroX - 1, X0 + 1), Y1 = FMath::Min(HydroY - 1, Y0 + 1);
			const float TX = ClampedX - X0, TY = ClampedY - Y0;
			const float A = FMath::Lerp(LakeCoverage[Y0 * HydroX + X0], LakeCoverage[Y0 * HydroX + X1], TX);
			const float B = FMath::Lerp(LakeCoverage[Y1 * HydroX + X0], LakeCoverage[Y1 * HydroX + X1], TX);
			return FMath::Lerp(A, B, TY);
		};
		TArray<uint8> CountedLakeCell;
		CountedLakeCell.Init(0, HydroCount);
		for (int32 Index = 0; Index < HydroCount; ++Index)
		{
			if (!LakeCell[Index]) continue;
			++LakeCellCount;
			if (CountedLakeCell[Index]) continue;
			++LakeCount;
			Basin.Reset();
			Basin.Add(Index);
			CountedLakeCell[Index] = 1;
			for (int32 Cursor = 0; Cursor < Basin.Num(); ++Cursor)
			{
				const int32 CurrentIndex = Basin[Cursor];
				const int32 X = CurrentIndex % HydroX, Y = CurrentIndex / HydroX;
				for (int32 N = 0; N < 8; ++N)
				{
					const int32 NX = X + NeighborX[N], NY = Y + NeighborY[N];
					if (NX < 0 || NX >= HydroX || NY < 0 || NY >= HydroY) continue;
					const int32 NextIndex = NY * HydroX + NX;
					if (!LakeCell[NextIndex] || CountedLakeCell[NextIndex]) continue;
					CountedLakeCell[NextIndex] = 1;
					Basin.Add(NextIndex);
				}
			}
		}
		if (bUsedLakeFallback)
		{
			UE_LOG(LogTemp, Display, TEXT("Hydrology: no closed depressions passed the lake filter; seeded topology-based lakes at separated inland local minima."));
		}
		else if (LakeCount == 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("Hydrology: no lake basins found. Try lowering MinimumLakeDepthCm / MinimumLakeCells or inspect the input heightmap."));
		}

		TArray<int32> Receiver;
		TArray<float> FlowAccumulation;
		Receiver.Init(INDEX_NONE, HydroCount);
		FlowAccumulation.Init(1.0f, HydroCount);
		const int32 CurveSteps = FMath::Clamp(RiverCurveSubdivisions, 1, 8);
		for (int32 Index = 0; Index < HydroCount; ++Index)
		{
			if (!HydroLand[Index] || LakeCell[Index]) continue;
			const int32 X = Index % HydroX, Y = Index / HydroX;
			float BestSlope = 0.0f;
			for (int32 N = 0; N < 8; ++N)
			{
				const int32 NX = X + NeighborX[N], NY = Y + NeighborY[N];
				if (NX < 0 || NX >= HydroX || NY < 0 || NY >= HydroY) continue;
				const int32 NextIndex = NY * HydroX + NX;
				const float Drop = FilledHydroHeight[Index] - FilledHydroHeight[NextIndex];
				if (Drop <= 1.0e-6f) continue;
				const float Distance = (NeighborX[N] != 0 && NeighborY[N] != 0)
					? FMath::Sqrt(HydroCellX * HydroCellX + HydroCellY * HydroCellY)
					: (NeighborX[N] != 0 ? HydroCellX : HydroCellY);
				const float Slope = Drop / FMath::Max(1.0f, Distance);
				if (Slope > BestSlope) { BestSlope = Slope; Receiver[Index] = NextIndex; }
			}
			if (Receiver[Index] == INDEX_NONE) Receiver[Index] = Parent[Index];
		}
		for (int32 I = PopOrder.Num() - 1; I >= 0; --I)
		{
			const int32 Index = PopOrder[I];
			const int32 NextIndex = Receiver[Index];
			if (NextIndex != INDEX_NONE && HydroLand[NextIndex] && !LakeCell[NextIndex])
				FlowAccumulation[NextIndex] += FlowAccumulation[Index];
		}

		WaterVertices.Reserve((LakeCellCount + HydroCount / 20) * 4);
		WaterTriangles.Reserve((LakeCellCount + HydroCount / 20) * 6);
		WaterColors.Reserve((LakeCellCount + HydroCount / 20) * 4);
		WaterNormals.Reserve((LakeCellCount + HydroCount / 20) * 4);
		WaterUVs.Reserve((LakeCellCount + HydroCount / 20) * 4);
		WaterTangents.Reserve((LakeCellCount + HydroCount / 20) * 4);
		auto AddWaterQuad = [&](const FVector& A, const FVector& B, const FVector& C, const FVector& D, const FColor Color)
		{
			const int32 Base = WaterVertices.Num();
			WaterVertices.Add(A);
			WaterVertices.Add(B);
			WaterVertices.Add(C);
			WaterVertices.Add(D);
			WaterTriangles.Add(Base);
			WaterTriangles.Add(Base + 2);
			WaterTriangles.Add(Base + 1);
			WaterTriangles.Add(Base + 1);
			WaterTriangles.Add(Base + 2);
			WaterTriangles.Add(Base + 3);
			for (int32 V = 0; V < 4; ++V)
			{
				WaterNormals.Add(FVector::UpVector);
				WaterUVs.Add(FVector2D(V & 1, V >> 1));
				WaterColors.Add(Color);
				WaterTangents.Emplace(FVector::ForwardVector, false);
			}
		};
		const FColor LakeColor(82, 151, 181, 255);
		const FColor RiverColor(64, 139, 180, 255);
		const float WaterLiftCm = 18.0f;
		const int32 LakeSubdivisions = 4;
		const float LakeDepthCm = RiverMaxCarveDepthCm > 0.0f ? FMath::Min(RiverMaxCarveDepthCm * 0.65f, 180.0f) : 0.0f;
		for (int32 Y = 0; Y < HydroY - 1; ++Y)
		{
			for (int32 X = 0; X < HydroX - 1; ++X)
			{
				const int32 Index = Y * HydroX + X;
				if (LakeCoverage[Index] < 0.02f) continue;
				float LakeLevel = 0.0f;
				for (int32 DY = -2; DY <= 2; ++DY)
				{
					for (int32 DX = -2; DX <= 2; ++DX)
					{
						const int32 NX = X + DX, NY = Y + DY;
						if (NX < 0 || NX >= HydroX || NY < 0 || NY >= HydroY) continue;
						const int32 Neighbor = NY * HydroX + NX;
						if (LakeCell[Neighbor]) LakeLevel = FMath::Max(LakeLevel, FilledHydroHeight[Neighbor]);
					}
				}
				if (LakeLevel <= 0.0f) continue;
				const float SurfaceZ = BaseLandHeightCm + TransformHeight(LakeLevel) * ReliefCm + WaterLiftCm;
				for (int32 SubY = 0; SubY < LakeSubdivisions; ++SubY)
				{
					for (int32 SubX = 0; SubX < LakeSubdivisions; ++SubX)
					{
						const float Coverage = SampleLakeCoverage(X + (SubX + 0.5f) / LakeSubdivisions, Y + (SubY + 0.5f) / LakeSubdivisions);
						if (Coverage < 0.22f) continue;
						const float X0 = -WorldWidthCm * 0.5f + (X + static_cast<float>(SubX) / LakeSubdivisions) * HydroCellX;
						const float X1 = -WorldWidthCm * 0.5f + (X + static_cast<float>(SubX + 1) / LakeSubdivisions) * HydroCellX;
						const float Y1 = MapHeightCm * 0.5f - (Y + static_cast<float>(SubY) / LakeSubdivisions) * HydroCellY;
						const float Y0 = MapHeightCm * 0.5f - (Y + static_cast<float>(SubY + 1) / LakeSubdivisions) * HydroCellY;
						AddWaterQuad(FVector(X0, Y1, SurfaceZ), FVector(X1, Y1, SurfaceZ), FVector(X0, Y0, SurfaceZ), FVector(X1, Y0, SurfaceZ), LakeColor);
					}
				}

				// Rasterize a feathered lake bed; the coarse binary cell edge never reaches the 16-bit map.
				if (!RiverHeightMap.IsEmpty() && LakeDepthCm > 0.0f)
				{
					const int32 SourceX0 = FMath::Clamp(FMath::RoundToInt(static_cast<float>(X) * (Heights.Width - 1) / FMath::Max(1, HydroX - 1)), 0, Heights.Width - 1);
					const int32 SourceX1 = FMath::Clamp(FMath::RoundToInt(static_cast<float>(X + 1) * (Heights.Width - 1) / FMath::Max(1, HydroX - 1)), 0, Heights.Width - 1);
					const int32 SourceY0 = FMath::Clamp(FMath::RoundToInt(static_cast<float>(Y) * (Heights.Height - 1) / FMath::Max(1, HydroY - 1)), 0, Heights.Height - 1);
					const int32 SourceY1 = FMath::Clamp(FMath::RoundToInt(static_cast<float>(Y + 1) * (Heights.Height - 1) / FMath::Max(1, HydroY - 1)), 0, Heights.Height - 1);
					for (int32 SourceY = SourceY0; SourceY <= SourceY1; ++SourceY)
					{
						for (int32 SourceX = SourceX0; SourceX <= SourceX1; ++SourceX)
						{
							const int32 MapIndex = SourceY * Heights.Width + SourceX;
							if (LandMask.Pixels[MapIndex] < 128) continue;
							const float HydroCoordX = static_cast<float>(SourceX) * (HydroX - 1) / FMath::Max(1, Heights.Width - 1);
							const float HydroCoordY = static_cast<float>(SourceY) * (HydroY - 1) / FMath::Max(1, Heights.Height - 1);
							const float Coverage = FMath::SmoothStep(0.08f, 0.65f, SampleLakeCoverage(HydroCoordX, HydroCoordY));
							if (Coverage <= 0.0f) continue;
							const uint16 BedValue = static_cast<uint16>(FMath::Clamp(FMath::RoundToInt(32768.0f - LakeDepthCm * Coverage / RiverMaxCarveDepthCm * 32768.0f), 0, 32768));
							RiverHeightMap[MapIndex] = FMath::Min(RiverHeightMap[MapIndex], BedValue);
						}
					}
				}
			}
		}

		const float StepScale = 8.0f / static_cast<float>(HydroStep);
		const float RiverThreshold = FMath::Max(8.0f, RiverFlowThreshold) * StepScale * StepScale;
		const float MinRiverHalfWidth = FMath::Max(100.0f, FMath::Min(HydroCellX, HydroCellY) * 0.025f);
		const float MaxRiverHalfWidth = FMath::Max(MinRiverHalfWidth, FMath::Min(HydroCellX, HydroCellY) * 0.35f);
		for (int32 Index = 0; Index < HydroCount; ++Index)
		{
			const int32 NextIndex = Receiver[Index];
			if (!HydroLand[Index] || LakeCell[Index] || NextIndex == INDEX_NONE || FlowAccumulation[Index] < RiverThreshold) continue;
			const int32 X = Index % HydroX, Y = Index / HydroX;
			const int32 NX = NextIndex % HydroX, NY = NextIndex / HydroX;
			const float HalfWidth = FMath::Clamp(MinRiverHalfWidth * FMath::Sqrt(FlowAccumulation[Index] / RiverThreshold), MinRiverHalfWidth, MaxRiverHalfWidth);
			int32 Upstream = INDEX_NONE;
			for (int32 N = 0; N < 8; ++N)
			{
				const int32 UX = X + NeighborX[N], UY = Y + NeighborY[N];
				if (UX < 0 || UX >= HydroX || UY < 0 || UY >= HydroY) continue;
				const int32 Candidate = UY * HydroX + UX;
				if (Receiver[Candidate] == Index && (Upstream == INDEX_NONE || FlowAccumulation[Candidate] > FlowAccumulation[Upstream])) Upstream = Candidate;
			}
			const int32 Downstream = Receiver[NextIndex];
			const FVector2D P0(Upstream != INDEX_NONE ? Upstream % HydroX : X - (NX - X), Upstream != INDEX_NONE ? Upstream / HydroX : Y - (NY - Y));
			const FVector2D P1(X, Y), P2(NX, NY);
			const FVector2D P3(Downstream != INDEX_NONE ? Downstream % HydroX : NX + (NX - X), Downstream != INDEX_NONE ? Downstream / HydroX : NY + (NY - Y));
			const float PixelSizeX = WorldWidthCm / FMath::Max(1, Heights.Width - 1);
			const float PixelSizeY = MapHeightCm / FMath::Max(1, Heights.Height - 1);
			const float RadiusPixelsX = HalfWidth / PixelSizeX + 1.0f;
			const float RadiusPixelsY = HalfWidth / PixelSizeY + 1.0f;
			const float FlowScale = FMath::Sqrt(FMath::Max(1.0f, FlowAccumulation[Index] / RiverThreshold));
			const float RiverDepthCm = RiverMaxCarveDepthCm * FMath::Clamp(0.15f + 0.20f * FlowScale, 0.15f, 1.0f);
			const float BankWidthCm = FMath::Max(FMath::Min(PixelSizeX, PixelSizeY), HalfWidth * 0.35f);
			auto CatmullRom = [](const FVector2D& A, const FVector2D& B, const FVector2D& C, const FVector2D& D, const float T)
			{
				const float T2 = T * T, T3 = T2 * T;
				return 0.5f * ((2.0f * B) + (-A + C) * T + (2.0f * A - 5.0f * B + 4.0f * C - D) * T2 + (-A + 3.0f * B - 3.0f * C + D) * T3);
			};
			FVector2D Previous = CatmullRom(P0, P1, P2, P3, 0.0f);
			for (int32 CurveStep = 1; CurveStep <= CurveSteps; ++CurveStep)
			{
				const FVector2D Current = CatmullRom(P0, P1, P2, P3, static_cast<float>(CurveStep) / CurveSteps);
				const float AX = -WorldWidthCm * 0.5f + Previous.X * HydroCellX;
				const float AY = MapHeightCm * 0.5f - Previous.Y * HydroCellY;
				const float BX = -WorldWidthCm * 0.5f + Current.X * HydroCellX;
				const float BY = MapHeightCm * 0.5f - Current.Y * HydroCellY;
				const float DX = BX - AX, DY = BY - AY;
				const float Length = FMath::Sqrt(DX * DX + DY * DY);
				if (Length > KINDA_SMALL_NUMBER)
				{
					const float PX = -DY / Length * HalfWidth, PY = DX / Length * HalfWidth;
					const int32 TerrainX = FMath::Clamp(FMath::RoundToInt(FMath::Lerp(Previous.X, Current.X, 0.5f) * CellsX / FMath::Max(1, HydroX - 1)), 0, CellsX);
					const int32 TerrainY = FMath::Clamp(FMath::RoundToInt(FMath::Lerp(Previous.Y, Current.Y, 0.5f) * CellsY / FMath::Max(1, HydroY - 1)), 0, CellsY);
					const float Z = SampleHeights[static_cast<int64>(TerrainY) * SamplesX + TerrainX] + WaterLiftCm;
					AddWaterQuad(FVector(AX + PX, AY + PY, Z), FVector(BX + PX, BY + PY, Z), FVector(AX - PX, AY - PY, Z), FVector(BX - PX, BY - PY, Z), RiverColor);
				}
				if (!RiverHeightMap.IsEmpty() && RiverMaxCarveDepthCm > 0.0f)
				{
					const float SourceAX = Previous.X * (Heights.Width - 1) / FMath::Max(1, HydroX - 1);
					const float SourceAY = Previous.Y * (Heights.Height - 1) / FMath::Max(1, HydroY - 1);
					const float SourceBX = Current.X * (Heights.Width - 1) / FMath::Max(1, HydroX - 1);
					const float SourceBY = Current.Y * (Heights.Height - 1) / FMath::Max(1, HydroY - 1);
					const int32 MinX = FMath::Clamp(FMath::FloorToInt(FMath::Min(SourceAX, SourceBX) - RadiusPixelsX), 0, Heights.Width - 1);
					const int32 MaxX = FMath::Clamp(FMath::CeilToInt(FMath::Max(SourceAX, SourceBX) + RadiusPixelsX), 0, Heights.Width - 1);
					const int32 MinY = FMath::Clamp(FMath::FloorToInt(FMath::Min(SourceAY, SourceBY) - RadiusPixelsY), 0, Heights.Height - 1);
					const int32 MaxY = FMath::Clamp(FMath::CeilToInt(FMath::Max(SourceAY, SourceBY) + RadiusPixelsY), 0, Heights.Height - 1);
					const float SegmentDX = (SourceBX - SourceAX) * PixelSizeX;
					const float SegmentDY = (SourceBY - SourceAY) * PixelSizeY;
					const float SegmentLengthSq = SegmentDX * SegmentDX + SegmentDY * SegmentDY;
					for (int32 PixelY = MinY; PixelY <= MaxY; ++PixelY)
					{
						for (int32 PixelX = MinX; PixelX <= MaxX; ++PixelX)
						{
							const int32 MapIndex = PixelY * Heights.Width + PixelX;
							if (LandMask.Pixels[MapIndex] < 128) continue;
							const float PixelDX = (static_cast<float>(PixelX) - SourceAX) * PixelSizeX;
							const float PixelDY = (static_cast<float>(PixelY) - SourceAY) * PixelSizeY;
							const float T = SegmentLengthSq > UE_SMALL_NUMBER ? FMath::Clamp((PixelDX * SegmentDX + PixelDY * SegmentDY) / SegmentLengthSq, 0.0f, 1.0f) : 0.0f;
							const float DistanceX = PixelDX - SegmentDX * T, DistanceY = PixelDY - SegmentDY * T;
							const float Distance = FMath::Sqrt(DistanceX * DistanceX + DistanceY * DistanceY);
							if (Distance >= HalfWidth) continue;
							const float BankT = FMath::Clamp((HalfWidth - Distance) / BankWidthCm, 0.0f, 1.0f);
							const float Profile = BankT * BankT * (3.0f - 2.0f * BankT);
							const uint16 EncodedHeight = static_cast<uint16>(FMath::Clamp(FMath::RoundToInt(32768.0f - RiverDepthCm * Profile / RiverMaxCarveDepthCm * 32768.0f), 0, 32768));
							RiverHeightMap[MapIndex] = FMath::Min(RiverHeightMap[MapIndex], EncodedHeight);
						}
					}
				}
				Previous = Current;
			}
			++RiverSegmentCount;
		}
	}
	if (!RiverHeightMap.IsEmpty())
	{
		// Smooth the full-resolution displacement field as well as the centerline path.
		// A separable binomial filter rounds D8 stair-steps without shifting the river.
		TArray<uint16> CurrentHeightMap = MoveTemp(RiverHeightMap);
		TArray<uint16> HorizontalSmooth;
		HorizontalSmooth.SetNumUninitialized(CurrentHeightMap.Num());
		TArray<uint16> FilteredHeightMap;
		FilteredHeightMap.SetNumUninitialized(CurrentHeightMap.Num());
		const int32 MapWidth = Heights.Width;
		const int32 MapHeight = Heights.Height;
		for (int32 Pass = 0; Pass < FMath::Clamp(HydrologyHeightmapSmoothingPasses, 0, 4); ++Pass)
		{
			for (int32 Y = 0; Y < MapHeight; ++Y)
			{
				for (int32 X = 0; X < MapWidth; ++X)
				{
					const int32 Left = Y * MapWidth + FMath::Max(0, X - 2);
					const int32 LeftNear = Y * MapWidth + FMath::Max(0, X - 1);
					const int32 Center = Y * MapWidth + X;
					const int32 RightNear = Y * MapWidth + FMath::Min(MapWidth - 1, X + 1);
					const int32 Right = Y * MapWidth + FMath::Min(MapWidth - 1, X + 2);
					HorizontalSmooth[Center] = static_cast<uint16>((CurrentHeightMap[Left] + 4u * CurrentHeightMap[LeftNear] + 6u * CurrentHeightMap[Center] + 4u * CurrentHeightMap[RightNear] + CurrentHeightMap[Right] + 8u) / 16u);
				}
			}
		for (int32 Y = 0; Y < MapHeight; ++Y)
		{
			for (int32 X = 0; X < MapWidth; ++X)
			{
				const int32 Top = FMath::Max(0, Y - 2) * MapWidth + X;
				const int32 TopNear = FMath::Max(0, Y - 1) * MapWidth + X;
				const int32 Center = Y * MapWidth + X;
				const int32 BottomNear = FMath::Min(MapHeight - 1, Y + 1) * MapWidth + X;
				const int32 Bottom = FMath::Min(MapHeight - 1, Y + 2) * MapWidth + X;
				FilteredHeightMap[Center] = static_cast<uint16>((HorizontalSmooth[Top] + 4u * HorizontalSmooth[TopNear] + 6u * HorizontalSmooth[Center] + 4u * HorizontalSmooth[BottomNear] + HorizontalSmooth[Bottom] + 8u) / 16u);
			}
		}
			Swap(CurrentHeightMap, FilteredHeightMap);
		}
		RiverHeightMap = MoveTemp(CurrentHeightMap);
		if (bCarveRiversIntoTerrain && RiverMaxCarveDepthCm > 0.0f)
		{
			for (int32 Y = 0; Y < SamplesY; ++Y)
			{
				const int32 SourceY = FMath::RoundToInt(static_cast<float>(Y) * (Heights.Height - 1) / FMath::Max(1, SamplesY - 1));
				for (int32 X = 0; X < SamplesX; ++X)
				{
					const int64 SampleIndex = static_cast<int64>(Y) * SamplesX + X;
					if (!SampleLand[SampleIndex]) continue;
					const int32 SourceX = FMath::RoundToInt(static_cast<float>(X) * (Heights.Width - 1) / FMath::Max(1, SamplesX - 1));
					const uint16 EncodedHeight = RiverHeightMap[SourceY * Heights.Width + SourceX];
					const float DepthCm = (32768.0f - static_cast<float>(EncodedHeight)) / 32768.0f * RiverMaxCarveDepthCm;
					SampleHeights[SampleIndex] = FMath::Max(BaseLandHeightCm, SampleHeights[SampleIndex] - DepthCm);
				}
			}
		}
		if (bExportRiverHeightmap)
		{
			FString OutputPath = RiverHeightmapOutputPath;
			if (FPaths::IsRelative(OutputPath)) OutputPath = FPaths::Combine(FPaths::ProjectDir(), OutputPath);
			OutputPath = FPaths::ConvertRelativePathToFull(OutputPath);
			FString SaveError;
			if (!SaveHeight16Png(OutputPath, RiverHeightMap, Heights.Width, Heights.Height, SaveError))
			{
				UE_LOG(LogTemp, Warning, TEXT("%s"), *SaveError);
			}
			else
			{
				UE_LOG(LogTemp, Display, TEXT("Saved river displacement heightmap (%dx%d): %s"), Heights.Width, Heights.Height, *OutputPath);
			}
		}
		RiverHeightMap.Empty();
	}
	Heights.Pixels.Empty();
	LandHeights.Pixels.Empty();
	LandMask.Pixels.Empty();
	ClimateSamples.Empty();
	SatelliteSamples.Empty();

	ClearWorldMap();
	const FString MaterialPath = TEXT("/Game/WorldMap/Materials/M_WorldMapSurfaceProcedural.M_WorldMapSurfaceProcedural");
	if (!SurfaceMaterial) SurfaceMaterial = LoadObject<UMaterialInterface>(nullptr, *MaterialPath);

	int32 TileCount = 0;
	int32 NaniteTileCount = 0;
	for (int32 TileY = 0; TileY < TilesY; ++TileY)
	{
		const int32 StartY = TileY * CellsY / TilesY;
		const int32 EndY = (TileY + 1) * CellsY / TilesY;
		for (int32 TileX = 0; TileX < TilesX; ++TileX)
		{
			const int32 StartX = TileX * CellsX / TilesX;
			const int32 EndX = (TileX + 1) * CellsX / TilesX;
			const int32 TileSamplesX = EndX - StartX + 1;
			const int32 TileSamplesY = EndY - StartY + 1;
			TArray<FVector> Vertices;
			TArray<int32> Triangles;
			TArray<FVector> Normals;
			TArray<FVector2D> MapUVs;
			TArray<FVector2D> TileUVs;
			TArray<FVector2D> EmptyUVs;
			TArray<FColor> Colors;
			TArray<FProcMeshTangent> Tangents;
			const int32 VertexCount = TileSamplesX * TileSamplesY;
			Vertices.Reserve(VertexCount);
			Normals.Reserve(VertexCount);
			MapUVs.Reserve(VertexCount);
			TileUVs.Reserve(VertexCount);
			Colors.Reserve(VertexCount);
			Tangents.Reserve(VertexCount);
			Triangles.Reserve((TileSamplesX - 1) * (TileSamplesY - 1) * 6);

			for (int32 LocalY = 0; LocalY < TileSamplesY; ++LocalY)
			{
				const int32 Y = StartY + LocalY;
				for (int32 LocalX = 0; LocalX < TileSamplesX; ++LocalX)
				{
					const int32 X = StartX + LocalX;
					const int32 LeftX = FMath::Max(X - 1, 0), RightX = FMath::Min(X + 1, SamplesX - 1);
					const int32 AboveY = FMath::Max(Y - 1, 0), BelowY = FMath::Min(Y + 1, SamplesY - 1);
					const float H = SampleHeights[static_cast<int64>(Y) * SamplesX + X];
					const float Dhdx = (SampleHeights[static_cast<int64>(Y) * SamplesX + RightX] - SampleHeights[static_cast<int64>(Y) * SamplesX + LeftX]) / (FMath::Max(1, RightX - LeftX) * CellX);
					const float Dhdy = (SampleHeights[static_cast<int64>(AboveY) * SamplesX + X] - SampleHeights[static_cast<int64>(BelowY) * SamplesX + X]) / (FMath::Max(1, BelowY - AboveY) * CellY);
					const float MapU = static_cast<float>(X) / CellsX;
					const float MapV = static_cast<float>(Y) / CellsY;
					Vertices.Emplace(-WorldWidthCm * 0.5f + MapU * WorldWidthCm, MapHeightCm * 0.5f - MapV * MapHeightCm, H);
					Normals.Add(FVector(-Dhdx, -Dhdy, 1.0f).GetSafeNormal());
					// UV0 spans the complete source map, so map-wide masks and heightmaps
					// line up across all generated mesh tiles.
					MapUVs.Emplace(MapU, MapV);
					// UV1 repeats surface textures at a fixed world-space scale.
					TileUVs.Emplace(
						(static_cast<float>(X) * CellX) / UVTileSizeCm,
						(static_cast<float>(Y) * CellY) / UVTileSizeCm);
					Colors.Add(SampleColors[static_cast<int64>(Y) * SamplesX + X]);
					Tangents.Emplace(FVector(1.0f, 0.0f, Dhdx).GetSafeNormal(), false);
				}
			}

			for (int32 Y = 0; Y < TileSamplesY - 1; ++Y)
			{
				for (int32 X = 0; X < TileSamplesX - 1; ++X)
				{
					const int32 A = Y * TileSamplesX + X;
					const int32 B = A + 1;
					const int32 C = A + TileSamplesX;
					const int32 D = C + 1;
					// Keep the rendered front face on the upper (+Z) side of the map.
					Triangles.Add(A);
					Triangles.Add(B);
					Triangles.Add(C);
					Triangles.Add(B);
					Triangles.Add(D);
					Triangles.Add(C);
				}
			}

			const FString TileName = FString::Printf(TEXT("ReliefTile_%02d_%02d"), TileX, TileY);
			const FName ComponentName(*TileName);
			UStaticMesh* NaniteMesh = nullptr;
			if (bUseNaniteStaticMeshOutput)
			{
				const FString PackageName = FPaths::Combine(NaniteAssetPath, TileName).Replace(TEXT("\\"), TEXT("/"));
#if WITH_EDITOR
				FString BakeError;
				NaniteMesh = BakeNaniteTile(NaniteAssetPath, TileName, Vertices, Triangles, Normals, MapUVs, TileUVs, Colors, Tangents, SurfaceMaterial, BakeError);
				if (!NaniteMesh)
				{
					UE_LOG(LogTemp, Error, TEXT("%s; using Procedural Mesh fallback for this tile."), *BakeError);
				}
#else
				NaniteMesh = LoadObject<UStaticMesh>(nullptr, *(PackageName + TEXT(".") + TileName));
#endif
			}
		if (NaniteMesh)
		{
			const FName UniqueComponentName = MakeUniqueObjectName(this, UStaticMeshComponent::StaticClass(), ComponentName);
			UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(this, UniqueComponentName);
			AddInstanceComponent(Mesh);
			Mesh->SetupAttachment(SceneRoot);
			Mesh->SetMobility(EComponentMobility::Static);
			Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Mesh->SetCastShadow(true);
			Mesh->SetStaticMesh(NaniteMesh);
			if (SurfaceMaterial)
			{
				UMaterialInstanceDynamic* MaterialInstance = UMaterialInstanceDynamic::Create(SurfaceMaterial, Mesh);
				ApplySelectionParameters(MaterialInstance);
				Mesh->SetMaterial(0, MaterialInstance);
				SurfaceMaterialInstances.Add(MaterialInstance);
			}
			Mesh->RegisterComponent();
			++NaniteTileCount;
		}
		else
		{
			const FName UniqueComponentName = MakeUniqueObjectName(this, UProceduralMeshComponent::StaticClass(), ComponentName);
			UProceduralMeshComponent* Mesh = NewObject<UProceduralMeshComponent>(this, UniqueComponentName);
			AddInstanceComponent(Mesh);
			Mesh->SetupAttachment(SceneRoot);
			Mesh->SetMobility(EComponentMobility::Static);
			Mesh->bUseAsyncCooking = true;
			Mesh->bUseComplexAsSimpleCollision = false;
			Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Mesh->SetCastShadow(true);
			Mesh->RegisterComponent();
			Mesh->CreateMeshSection(0, Vertices, Triangles, Normals, MapUVs, TileUVs, EmptyUVs, EmptyUVs, Colors, Tangents, false);
			if (SurfaceMaterial)
			{
				UMaterialInstanceDynamic* MaterialInstance = UMaterialInstanceDynamic::Create(SurfaceMaterial, Mesh);
				ApplySelectionParameters(MaterialInstance);
				Mesh->SetMaterial(0, MaterialInstance);
				SurfaceMaterialInstances.Add(MaterialInstance);
			}
		}
			++TileCount;
		}
	}
	if (!WaterVertices.IsEmpty())
	{
		if (!WaterMaterial)
			WaterMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/WorldMap/Materials/M_WorldMapWaterLit.M_WorldMapWaterLit"));
		UProceduralMeshComponent* WaterMesh = NewObject<UProceduralMeshComponent>(this, TEXT("HydrologySurface"));
		AddInstanceComponent(WaterMesh);
		WaterMesh->SetupAttachment(SceneRoot);
		WaterMesh->SetMobility(EComponentMobility::Static);
		WaterMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		WaterMesh->SetCastShadow(false);
		WaterMesh->RegisterComponent();
		WaterMesh->CreateMeshSection(0, WaterVertices, WaterTriangles, WaterNormals, WaterUVs, WaterColors, WaterTangents, false);
		if (WaterMaterial) WaterMesh->SetMaterial(0, WaterMaterial);
	}

	LastBuildMessage = FString::Printf(TEXT("Built %d terrain tiles (%d Nanite Static Meshes; source %d x %d, mesh %d x %d at %d px step), %.0f km wide; %d river segments, %d lakes (%d water cells); land lift %.0f m + relief %.0f m; coastal ramp %.0f m."),
		TileCount, NaniteTileCount, Heights.Width, Heights.Height, SamplesX, SamplesY, Step, WorldWidthCm / 100000.0f,
		RiverSegmentCount, LakeCount, LakeCellCount, BaseLandHeightCm / 100.0f, ReliefCm / 100.0f, RampWidthCm / 100.0f);
	CachedTerrainHeights = MoveTemp(SampleHeights);
	CachedTerrainSamplesX = SamplesX;
	CachedTerrainSamplesY = SamplesY;
	CachedTerrainMapHeightCm = MapHeightCm;
	UE_LOG(LogTemp, Display, TEXT("%s"), *LastBuildMessage);
	MarkPackageDirty();
	return true;
}




