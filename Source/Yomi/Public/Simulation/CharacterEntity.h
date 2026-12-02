// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "CharacterEntity.generated.h"

UENUM(BlueprintType)
enum class ECharacterSex : uint8
{
	Female,
	Male
};

UENUM(BlueprintType)
enum class ECharacterOrientation : uint8
{
	Heterosexual,
	Homosexual,
	Bisexual,
	Asexual,
	Pansexual
};

/** Common root for leaders, advisors, and other named simulation characters. */
UCLASS(Abstract, BlueprintType, Blueprintable, EditInlineNew, DefaultToInstanced)
class YOMI_API UCharacterEntity : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Character")
	int32 CharacterID = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character", meta = (ClampMin = "0", ClampMax = "120"))
	int32 Age = 30;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character")
	ECharacterSex Sex = ECharacterSex::Male;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character")
	ECharacterOrientation Orientation = ECharacterOrientation::Heterosexual;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Attributes", meta = (ClampMin = "0", ClampMax = "100"))
	int32 Administrative = 50;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Attributes", meta = (ClampMin = "0", ClampMax = "100"))
	int32 Diplomatic = 50;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Attributes", meta = (ClampMin = "0", ClampMax = "100"))
	int32 Military = 50;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character")
	FString FirstName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character")
	FString Surname;

	/** Creates reproducible starter data for map-generated characters. */
	void InitializeGeneratedCharacter(int32 InCharacterID, int32 Seed);
};

UCLASS(BlueprintType, Blueprintable)
class YOMI_API ULeaderCharacter : public UCharacterEntity
{
	GENERATED_BODY()
};

UCLASS(BlueprintType, Blueprintable)
class YOMI_API UAdvisorCharacter : public UCharacterEntity
{
	GENERATED_BODY()
};
