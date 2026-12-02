// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/ResourceListStringWidget.h"

#include "Components/Image.h"
#include "Components/TextBlock.h"

void UResourceListStringWidget::SetEntryData(const FText& DisplayName, const float EfficiencyPercent,
	const float CurrentAmount, const float MaximumAmount, UTexture2D* Icon)
{
	if (Text_ResourceName) Text_ResourceName->SetText(DisplayName);
	if (Image_ResourceIcon && Icon) Image_ResourceIcon->SetBrushFromTexture(Icon, true);
	if (Text_ProductionEfficiency)
		Text_ProductionEfficiency->SetText(FText::Format(NSLOCTEXT("LocationResources", "MetricValue", "{0}%"), FText::AsNumber(FMath::RoundToInt(EfficiencyPercent))));
	if (Text_SellingValue) Text_SellingValue->SetText(NSLOCTEXT("LocationResources", "NoPriceYet", "—"));
	if (Text_ProductionValue)
		Text_ProductionValue->SetText(FText::AsNumber(FMath::Max(0.0f, CurrentAmount)));
	if (Text_ProductionAmount)
		Text_ProductionAmount->SetText(FText::AsNumber(FMath::Max(0.0f, MaximumAmount)));
}
