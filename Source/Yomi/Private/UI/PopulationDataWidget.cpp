// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/PopulationDataWidget.h"

#include "Components/Button.h"
#include "Components/SizeBox.h"
#include "Components/VerticalBox.h"
#include "UI/EstateDataRow.h"
#include "UI/EstatePieChartWidget.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
	static const FLinearColor EstateColors[] =
	{
		// Aristocracy (blue), patriciate/intelligentsia/burghers (yellow), workers (dark green),
		// peasantry/serfs (green), clergy (white).
		FLinearColor(0.28f, 0.47f, 0.70f), FLinearColor(0.76f, 0.56f, 0.18f),
		FLinearColor(0.94f, 0.77f, 0.28f), FLinearColor(1.00f, 0.86f, 0.38f),
		FLinearColor(0.12f, 0.43f, 0.24f), FLinearColor(0.39f, 0.68f, 0.34f),
		FLinearColor(0.22f, 0.53f, 0.30f), FLinearColor(0.92f, 0.91f, 0.84f)
	};

	static UTexture2D* FindEstateIcon(const TArray<FWorldMapEstateIcon>& Icons, const EWorldMapEstate Estate)
	{
		const FWorldMapEstateIcon* Match = Icons.FindByPredicate([Estate](const FWorldMapEstateIcon& Entry) { return Entry.Estate == Estate; });
		return Match ? Match->Icon.Get() : nullptr;
	}

	static UEstatePieChartWidget* GetOrCreateChart(UPopulationDataWidget* Owner, USizeBox* ChartBox)
	{
		if (!Owner || !ChartBox) return nullptr;
		if (UEstatePieChartWidget* ExistingChart = Cast<UEstatePieChartWidget>(ChartBox->GetContent())) return ExistingChart;
		if (ChartBox->GetContent()) return nullptr;

		UEstatePieChartWidget* Chart = CreateWidget<UEstatePieChartWidget>(Owner->GetOwningPlayer(), UEstatePieChartWidget::StaticClass());
		if (Chart) ChartBox->SetContent(Chart);
		return Chart;
	}
}

UPopulationDataWidget::UPopulationDataWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	static ConstructorHelpers::FClassFinder<UEstateDataRow> EstateRowClass(TEXT("/Game/Blueprints/UI/LocationDataWidgets/WBP_EstateDataRow"));
	if (EstateRowClass.Succeeded()) EstateDataRowClass = EstateRowClass.Class;
}

void UPopulationDataWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	if (Button_Estates) Button_Estates->OnClicked.AddDynamic(this, &ThisClass::ToggleEstateRows);
	if (VerticalBox_EstateDataContainer) VerticalBox_EstateDataContainer->SetVisibility(ESlateVisibility::Visible);
	WealthChart = GetOrCreateChart(this, SizeBox_WealthChart);
	InfluenceChart = GetOrCreateChart(this, SizeBox_InfluenceChart);
	PopulationChart = GetOrCreateChart(this, SizeBox_PopulationChart);
}

void UPopulationDataWidget::SetLocationProfile(const FWorldMapLocationProfile& Profile)
{
	if (VerticalBox_EstateDataContainer) VerticalBox_EstateDataContainer->ClearChildren();
	TArray<float> InfluenceValues;
	TArray<float> WealthValues;
	TArray<float> PopulationValues;
	TArray<FLinearColor> Colors;
	InfluenceValues.Reserve(Profile.EstateDemographics.Num());
	WealthValues.Reserve(Profile.EstateDemographics.Num());
	PopulationValues.Reserve(Profile.EstateDemographics.Num());
	Colors.Reserve(Profile.EstateDemographics.Num());
	for (const FWorldMapEstateDemographic& Data : Profile.EstateDemographics)
	{
		const int32 Index = FMath::Clamp(static_cast<int32>(Data.Estate), 0, UE_ARRAY_COUNT(EstateColors) - 1);
		InfluenceValues.Add(Data.Influence);
		WealthValues.Add(Data.Wealth);
		PopulationValues.Add(static_cast<float>(FMath::Max<int64>(0, Data.Population)));
		Colors.Add(EstateColors[Index]);
		if (EstateDataRowClass && VerticalBox_EstateDataContainer)
		{
			if (UEstateDataRow* Row = CreateWidget<UEstateDataRow>(GetOwningPlayer(), EstateDataRowClass))
			{
				Row->SetEstateData(Data, FindEstateIcon(EstateIcons, Data.Estate));
				VerticalBox_EstateDataContainer->AddChild(Row);
			}
		}
	}
	if (InfluenceChart) InfluenceChart->SetSegments(InfluenceValues, Colors);
	if (WealthChart) WealthChart->SetSegments(WealthValues, Colors);
	if (PopulationChart) PopulationChart->SetSegments(PopulationValues, Colors);
	OnLocationProfileUpdated(Profile);
}

void UPopulationDataWidget::ToggleEstateRows()
{
	if (!VerticalBox_EstateDataContainer) return;
	const bool bShow = VerticalBox_EstateDataContainer->GetVisibility() != ESlateVisibility::Visible;
	VerticalBox_EstateDataContainer->SetVisibility(bShow ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
}
