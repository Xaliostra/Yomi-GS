// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/EstateDataRow.h"

#include "Components/Image.h"
#include "Components/TextBlock.h"

void UEstateDataRow::SetEstateData(const FWorldMapEstateDemographic& Data, UTexture2D* Icon)
{
	if (TextBlock_EstateName) TextBlock_EstateName->SetText(Data.DisplayName);
	if (TextBlock_EstateAmount) TextBlock_EstateAmount->SetText(FText::AsNumber(Data.Population));
	if (TextBlock_InfluenceValue) TextBlock_InfluenceValue->SetText(FText::AsNumber(Data.Influence));
	if (TextBlock_InfluencePercentage) TextBlock_InfluencePercentage->SetText(FText::AsPercent(Data.InfluencePercent / 100.0f));
	if (TextBlock_WealthValue) TextBlock_WealthValue->SetText(FText::AsNumber(Data.Wealth));
	if (TextBlock_WealthPercentage) TextBlock_WealthPercentage->SetText(FText::AsPercent(Data.WealthPercent / 100.0f));
	if (Image_EstateIcon)
	{
		if (Icon) Image_EstateIcon->SetBrushFromTexture(Icon, true);
		Image_EstateIcon->SetVisibility(Icon ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	}
}
