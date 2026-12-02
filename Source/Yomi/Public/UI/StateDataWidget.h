// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "WorldMap/WorldReliefMapActor.h"
#include "StateDataWidget.generated.h"

class UHorizontalBox;
class UTextBlock;
class UButton;
class USubjectDataRowWidget;
class UHorizontalBox;
class UScrollBox;
class UImage;

/**
 * 
 */
UCLASS()
class YOMI_API UStateDataWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	UStateDataWidget(const FObjectInitializer& ObjectInitializer);
	virtual void NativeOnInitialized() override;
	void SetPoliticalSelection(AWorldReliefMapActor* MapActor, int32 LocationID, EWorldMapSelectionMode SelectionMode, int32 PlayerStateID);
	
private:
	
	UPROPERTY(EditAnywhere)
	TSubclassOf<USubjectDataRowWidget> SubjectDataRowClass;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_StateName;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_TitleName;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_HeadName;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_HeadDynasty;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_HeadAge;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_OverlordName;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_SubjectsAmount;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_Population;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_TotalIncome;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_LocationAmount;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UHorizontalBox> HorizontalBox_OverlordData;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UButton> Button_ToggleSubjectsList;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UScrollBox> ScrollBox_SubjectsContainer;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UImage> Image_StateFlag;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UImage> Image_DynastyCOA;

	UFUNCTION()
	void ToggleSubjectsList();
};
