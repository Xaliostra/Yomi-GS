// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/LocationMenuWidget.h"

#include "Components/Button.h"
#include "Components/TextBlock.h"
#include "Components/WidgetSwitcher.h"
#include "UI/InfrastructureDataWidget.h"
#include "UI/PopulationDataWidget.h"
#include "UI/ResourcesDataWidget.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
	FText GetTerrainTypeLabel(const EWorldMapTerrainType TerrainType)
	{
		switch (TerrainType)
		{
		case EWorldMapTerrainType::Plains: return NSLOCTEXT("LocationMenu", "TerrainPlains", "Plains");
		case EWorldMapTerrainType::Hills: return NSLOCTEXT("LocationMenu", "TerrainHills", "Hills");
		case EWorldMapTerrainType::Mountains: return NSLOCTEXT("LocationMenu", "TerrainMountains", "Mountains");
		case EWorldMapTerrainType::Desert: return NSLOCTEXT("LocationMenu", "TerrainDesert", "Desert");
		case EWorldMapTerrainType::Tundra: return NSLOCTEXT("LocationMenu", "TerrainTundra", "Tundra");
		case EWorldMapTerrainType::IceCap: return NSLOCTEXT("LocationMenu", "TerrainIceCap", "Ice cap");
		default: return NSLOCTEXT("LocationMenu", "TerrainUnknown", "Unknown");
		}
	}

	FText GetKoppenLabel(const int32 Code)
	{
		static const TCHAR* ClimateNames[] = {
			TEXT("Ocean"), TEXT("Tropical rainforest"), TEXT("Tropical monsoon"), TEXT("Tropical savanna"),
			TEXT("Hot desert"), TEXT("Cold desert"), TEXT("Hot steppe"), TEXT("Cold steppe"),
			TEXT("Humid subtropical"), TEXT("Oceanic"), TEXT("Subpolar oceanic"), TEXT("Hot-summer Mediterranean"),
			TEXT("Warm-summer Mediterranean"), TEXT("Cold-summer Mediterranean"), TEXT("Humid subtropical monsoon"),
			TEXT("Subtropical highland"), TEXT("Cold subtropical highland"), TEXT("Hot-summer continental"),
			TEXT("Warm-summer continental"), TEXT("Subarctic"), TEXT("Extremely cold subarctic"),
			TEXT("Hot-summer continental, dry summer"), TEXT("Warm-summer continental, dry summer"),
			TEXT("Subarctic, dry summer"), TEXT("Extremely cold subarctic, dry summer"),
			TEXT("Hot-summer continental monsoon"), TEXT("Warm-summer continental monsoon"),
			TEXT("Subarctic monsoon"), TEXT("Extremely cold subarctic monsoon"), TEXT("Tundra"), TEXT("Ice cap")
		};
		static const TCHAR* ClimateCodes[] = {
			TEXT("Ocean"), TEXT("Af"), TEXT("Am"), TEXT("Aw"), TEXT("BWh"), TEXT("BWk"), TEXT("BSh"), TEXT("BSk"),
			TEXT("Cfa"), TEXT("Cfb"), TEXT("Cfc"), TEXT("Csa"), TEXT("Csb"), TEXT("Csc"), TEXT("Cwa"), TEXT("Cwb"), TEXT("Cwc"),
			TEXT("Dfa"), TEXT("Dfb"), TEXT("Dfc"), TEXT("Dfd"), TEXT("Dsa"), TEXT("Dsb"), TEXT("Dsc"), TEXT("Dsd"),
			TEXT("Dwa"), TEXT("Dwb"), TEXT("Dwc"), TEXT("Dwd"), TEXT("ET"), TEXT("EF")
		};
		if (Code < 0 || Code >= UE_ARRAY_COUNT(ClimateNames))
			return NSLOCTEXT("LocationMenu", "ClimateUnknown", "Unknown");
		return FText::FromString(FString::Printf(TEXT("%s — %s"), ClimateCodes[Code], ClimateNames[Code]));
	}
}

ULocationMenuWidget::ULocationMenuWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	static ConstructorHelpers::FClassFinder<UPopulationDataWidget> PopulationClass(TEXT("/Game/Blueprints/UI/LocationDataWidgets/WBP_PopulationData"));
	if (PopulationClass.Succeeded()) PopulationDataWidgetClass = PopulationClass.Class;
}

void ULocationMenuWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	if (!WBP_PopulationData && PopulationDataWidgetClass && WidgetSwitcher_Data)
	{
		WBP_PopulationData = CreateWidget<UPopulationDataWidget>(GetOwningPlayer(), PopulationDataWidgetClass);
		if (WBP_PopulationData) WidgetSwitcher_Data->AddChild(WBP_PopulationData);
	}
	if (Button_LocationPopulation) Button_LocationPopulation->OnClicked.AddDynamic(this, &ThisClass::ShowPopulation);
	if (Button_Resources) Button_Resources->OnClicked.AddDynamic(this, &ThisClass::ShowResources);
	if (Button_Infrastructure) Button_Infrastructure->OnClicked.AddDynamic(this, &ThisClass::ShowInfrastructure);
	if (Button_Population) Button_Population->OnClicked.AddDynamic(this, &ThisClass::ShowPopulation);
	if (WBP_ResourcesData) SwitchDataWidget(WBP_ResourcesData);
}

void ULocationMenuWidget::SetLocationProfile(const FWorldMapLocationProfile& Profile)
{
	if (TextBlock_TerrainType) TextBlock_TerrainType->SetText(GetTerrainTypeLabel(Profile.TerrainType));
	if (TextBlock_Climate) TextBlock_Climate->SetText(GetKoppenLabel(Profile.DominantKoppenCode));
	if (Text_Mountainess) Text_Mountainess->SetText(FText::AsPercent(FMath::Clamp(Profile.Mountainousness, 0.0f, 1.0f), 0));
	if (Text_RiverStrength)
		Text_RiverStrength->SetText(Profile.bHasRiver
			? FText::AsPercent(FMath::Clamp(Profile.RiverStrength, 0.0f, 1.0f), 0)
			: NSLOCTEXT("LocationMenu", "NoRiver", "None"));
	if (Text_TransportAccessibility)
		Text_TransportAccessibility->SetText(FText::AsPercent(FMath::Clamp(Profile.TransportAccessibility / 100.0f, 0.0f, 1.0f), 0));

	FLinearColor RankColor(0.80f, 0.48f, 0.20f, 1.0f);
	FText RankLabel = NSLOCTEXT("LocationMenu", "SettlementRank", "R");
	if (Profile.LocationRank == EWorldMapLocationRank::Town)
	{
		RankColor = FLinearColor(0.76f, 0.78f, 0.80f, 1.0f);
		RankLabel = NSLOCTEXT("LocationMenu", "TownRank", "V");
	}
	else if (Profile.LocationRank == EWorldMapLocationRank::City)
	{
		RankColor = FLinearColor(1.0f, 0.80f, 0.12f, 1.0f);
		RankLabel = NSLOCTEXT("LocationMenu", "CityRank", "C");
	}
	if (Button_LocationRank) Button_LocationRank->SetBackgroundColor(RankColor);
	if (TextBlock_LocationRank) TextBlock_LocationRank->SetText(RankLabel);
	FLinearColor StatusColor(0.80f, 0.48f, 0.20f, 1.0f);
	if (Profile.LocationStatus == EWorldMapLocationStatus::ProvinceCenter) StatusColor = FLinearColor(0.76f, 0.78f, 0.80f, 1.0f);
	else if (Profile.LocationStatus == EWorldMapLocationStatus::StateCapital) StatusColor = FLinearColor(1.0f, 0.80f, 0.12f, 1.0f);
	if (Button_LocationStatus) Button_LocationStatus->SetBackgroundColor(StatusColor);
	if (Text_PopulationAmount)
		Text_PopulationAmount->SetText(FText::AsNumber(Profile.EstimatedPopulation));
	if (TextBlock_LocationName)
		TextBlock_LocationName->SetText(FText::Format(NSLOCTEXT("LocationMenu", "LocationName", "Location {0}"), FText::AsNumber(Profile.LocationID)));
	if (TextBlock_ProvinceName)
		TextBlock_ProvinceName->SetText(FText::Format(NSLOCTEXT("LocationMenu", "ProvinceName", "Province {0}"), FText::AsNumber(Profile.ProvinceID)));
	if (WBP_ResourcesData) WBP_ResourcesData->SetLocationProfile(Profile);
	if (WBP_InfrastructureData) WBP_InfrastructureData->SetLocationProfile(Profile);
	if (WBP_PopulationData) WBP_PopulationData->SetLocationProfile(Profile);
}

bool ULocationMenuWidget::SwitchDataWidget(UUserWidget* Widget)
{
	if (!Widget) return false;
	if (!IsValid(WidgetSwitcher_Data)) return false;
	WidgetSwitcher_Data->SetActiveWidget(Widget);
	return true;
}

void ULocationMenuWidget::ShowResources() { SwitchDataWidget(WBP_ResourcesData); }
void ULocationMenuWidget::ShowInfrastructure() { SwitchDataWidget(WBP_InfrastructureData); }
void ULocationMenuWidget::ShowPopulation() { SwitchDataWidget(WBP_PopulationData); }
