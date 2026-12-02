// Copyright Epic Games, Inc. All Rights Reserved.

#include "Simulation/YomiPlayerState.h"

#include "Net/UnrealNetwork.h"

void AYomiPlayerState::SetControlledStateID(const int32 StateID)
{
	if (!HasAuthority() || StateID < 0 || ControlledStateID == StateID) return;
	ControlledStateID = StateID;
	ForceNetUpdate();
}

void AYomiPlayerState::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AYomiPlayerState, ControlledStateID);
}
