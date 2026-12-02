// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerState.h"
#include "YomiPlayerState.generated.h"

/** One human player controls one sovereign state. */
UCLASS(BlueprintType)
class YOMI_API AYomiPlayerState : public APlayerState
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintPure, Category = "Player|State")
	int32 GetControlledStateID() const { return ControlledStateID; }

	UFUNCTION(BlueprintCallable, Category = "Player|State")
	void SetControlledStateID(int32 StateID);

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

private:
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Player|State", meta = (AllowPrivateAccess = "true"))
	int32 ControlledStateID = 0;
};
