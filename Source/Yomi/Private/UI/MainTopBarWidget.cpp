// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/MainTopBarWidget.h"
#include "Components/Image.h"
#include "Components/TextBlock.h"
#include "WorldMap/WorldPoliticalEntities.h"

void UMainTopBarWidget::SetStateData(const FWorldMapStateEntity& State, const int64 Population)
{
	if (TextBlock_StateName) TextBlock_StateName->SetText(FText::FromString(State.Name));
	if (TextBlock_HeadName)
	{
		const FString HeadName = State.Leader
			? FString::Printf(TEXT("%s %s"), *State.Leader->FirstName, *State.Leader->Surname)
			: TEXT("—");
		TextBlock_HeadName->SetText(FText::FromString(HeadName));
	}
	if (TextBlock_GoldStockpile) TextBlock_GoldStockpile->SetText(FText::AsNumber(State.Treasury));
	if (TextBlock_GoldIncome)
	{
		TextBlock_GoldIncome->SetText(FText::AsNumber(State.MonthlyIncome));
		const FLinearColor IncomeColor = State.MonthlyIncome >= 0.0
			? FLinearColor::FromSRGBColor(FColor(0x1F, 0xC1, 0x3B, 0xFF))
			: FLinearColor::FromSRGBColor(FColor(0xCE, 0x0B, 0x19, 0xFF));
		TextBlock_GoldIncome->SetColorAndOpacity(FSlateColor(IncomeColor));
	}
	if (TextBlock_Population) TextBlock_Population->SetText(FText::AsNumber(Population));
	if (TextBlock_DynastyName) TextBlock_DynastyName->SetVisibility(ESlateVisibility::Collapsed);
	if (TextBlock_PopulationIncome)
	{
		TextBlock_PopulationIncome->SetText(FText::FromString(TEXT("—")));
		TextBlock_PopulationIncome->SetToolTipText(FText::FromString(TEXT("Population change is not simulated yet.")));
	}
	if (Image_StateFlag) Image_StateFlag->SetVisibility(ESlateVisibility::Collapsed);
}
