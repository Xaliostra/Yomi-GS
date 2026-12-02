// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/LocationLabelWidget.h"

#include "Components/Image.h"
#include "Components/TextBlock.h"

void ULocationLabelWidget::SetLocationLabelData(const int32 LocationID, const EWorldMapLocationRank Rank, const EWorldMapLocationStatus Status)
{
	if (TextBlock_LocationName)
		TextBlock_LocationName->SetText(FText::Format(
			NSLOCTEXT("LocationLabel", "LocationName", "Location {0}"), FText::AsNumber(LocationID)));

	FLinearColor RankColor(0.80f, 0.48f, 0.20f, 1.0f);
	if (Rank == EWorldMapLocationRank::Town) RankColor = FLinearColor(0.76f, 0.78f, 0.80f, 1.0f);
	else if (Rank == EWorldMapLocationRank::City) RankColor = FLinearColor(1.0f, 0.80f, 0.12f, 1.0f);
	if (Status == EWorldMapLocationStatus::ProvinceCenter) RankColor = FLinearColor(0.76f, 0.78f, 0.80f, 1.0f);
	else if (Status == EWorldMapLocationStatus::StateCapital) RankColor = FLinearColor(1.0f, 0.80f, 0.12f, 1.0f);
	if (Image_LocationRank) Image_LocationRank->SetColorAndOpacity(RankColor);
}
