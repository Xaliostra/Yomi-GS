// Copyright Epic Games, Inc. All Rights Reserved.

#include "Simulation/CharacterEntity.h"

void UCharacterEntity::InitializeGeneratedCharacter(const int32 InCharacterID, const int32 Seed)
{
	FRandomStream Random(Seed);
	CharacterID = InCharacterID;
	Age = Random.RandRange(18, 75);
	Sex = static_cast<ECharacterSex>(Random.RandRange(0, 1));
	Orientation = static_cast<ECharacterOrientation>(Random.RandRange(0, 4));
	Administrative = Random.RandRange(0, 100);
	Diplomatic = Random.RandRange(0, 100);
	Military = Random.RandRange(0, 100);
	FirstName = FString::Printf(TEXT("Name %d"), CharacterID);
	Surname = FString::Printf(TEXT("Surname %d"), CharacterID);
}
