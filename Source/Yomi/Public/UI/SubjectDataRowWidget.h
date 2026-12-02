// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "SubjectDataRowWidget.generated.h"


class UImage;
class UTextBlock;


UCLASS()
class YOMI_API USubjectDataRowWidget : public UUserWidget
{
	GENERATED_BODY()
	
public:
	void SetSubjectData(const FText& Rank, const FText& Name, const FLinearColor& Tint);
	
private:
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UImage> Image_SubjectType;
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_SubjectRank; //Kingdom, Duchy or County
	
	UPROPERTY(meta = (BindWidget))
	TObjectPtr<UTextBlock> TextBlock_SubjectName;
};
