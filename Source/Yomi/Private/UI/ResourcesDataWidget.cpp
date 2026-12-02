// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/ResourcesDataWidget.h"

#include "Components/Button.h"
#include "Components/ScrollBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "UI/ResourceListStringWidget.h"
#include "UObject/ConstructorHelpers.h"

UResourcesDataWidget::UResourcesDataWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	static ConstructorHelpers::FClassFinder<UResourceListStringWidget> RowClass(TEXT("/Game/Blueprints/UI/LocationDataWidgets/WBP_ResourceRow"));
	if (RowClass.Succeeded()) ResourceListStringWidgetClass = RowClass.Class;
}

void UResourcesDataWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	if (Button_AgriculturesList) Button_AgriculturesList->OnClicked.AddDynamic(this, &ThisClass::ToggleAgricultureList);
	if (Button_ResourcesList) Button_ResourcesList->OnClicked.AddDynamic(this, &ThisClass::ToggleResourcesList);
	ResetListState();
}

void UResourcesDataWidget::ResetListState()
{
	if (ScrollBox_AgriculturesContainer) ScrollBox_AgriculturesContainer->ClearChildren();
	if (ScrollBox_ResourcesContainer) ScrollBox_ResourcesContainer->ClearChildren();
	if (OverlayAgricultureEntry) OverlayAgricultureEntry->RemoveFromParent();
	if (OverlayResourceEntry) OverlayResourceEntry->RemoveFromParent();
	OverlayAgricultureEntry = nullptr;
	OverlayResourceEntry = nullptr;
	if (Overlay_AgriculturesContainer) Overlay_AgriculturesContainer->SetVisibility(ESlateVisibility::Visible);
	if (ScrollBox_AgriculturesContainer) ScrollBox_AgriculturesContainer->SetVisibility(ESlateVisibility::Collapsed);
	if (Overlay_ResourcesContainer) Overlay_ResourcesContainer->SetVisibility(ESlateVisibility::Visible);
	if (ScrollBox_ResourcesContainer) ScrollBox_ResourcesContainer->SetVisibility(ESlateVisibility::Collapsed);
}

UResourceListStringWidget* UResourcesDataWidget::CreateEntry(const FText& Name, const float Potential,
	const float Current, const float Maximum)
{
	if (!ResourceListStringWidgetClass) return nullptr;
	UResourceListStringWidget* Entry = CreateWidget<UResourceListStringWidget>(GetOwningPlayer(), ResourceListStringWidgetClass);
	if (Entry) Entry->SetEntryData(Name, Potential, Current, Maximum);
	return Entry;
}

void UResourcesDataWidget::SetLocationProfile(const FWorldMapLocationProfile& Profile)
{
	ResetListState();
	if (TextBlock_CurrentArable) TextBlock_CurrentArable->SetText(FText::AsNumber(0));
	if (TextBlock_MaxArable) TextBlock_MaxArable->SetText(FText::AsNumber(FMath::Max(0.0f, Profile.MaximumArableHectares)));
	int32 PotentialSiteCount = 0;
	for (const FWorldMapResourceCapacity& Resource : Profile.Resources)
		if (Resource.CoveragePercent > 0.01f && Resource.MaximumExtractionUnits > 0.01f) ++PotentialSiteCount;
	if (TextBlock_CurrentSites) TextBlock_CurrentSites->SetText(FText::AsNumber(0));
	if (TextBlock_MaxSites) TextBlock_MaxSites->SetText(FText::AsNumber(PotentialSiteCount));
	UResourceListStringWidget* FirstFoodEntry = nullptr;
	FWorldMapFoodCapacity FirstFood;
	for (const FWorldMapFoodCapacity& Food : Profile.FoodCategories)
	{
		if (Food.MaximumHectares <= 0.01f || Food.SharePercent <= 0.01f) continue;
		if (UResourceListStringWidget* Entry = CreateEntry(Food.DisplayName, Food.SharePercent, 0.0f,
			Food.MaximumHectares))
		{
			if (ScrollBox_AgriculturesContainer) ScrollBox_AgriculturesContainer->AddChild(Entry);
			if (!FirstFoodEntry) { FirstFoodEntry = Entry; FirstFood = Food; }
		}
	}
	if (FirstFoodEntry && Overlay_AgriculturesContainer)
	{
		if (OverlayAgricultureEntry = CreateEntry(FirstFood.DisplayName, FirstFood.SharePercent, 0.0f,
			FirstFood.MaximumHectares))
		{
			Overlay_AgriculturesContainer->AddChild(OverlayAgricultureEntry);
		}
	}

	UResourceListStringWidget* FirstResourceEntry = nullptr;
	FWorldMapResourceCapacity FirstResource;
	for (const FWorldMapResourceCapacity& Resource : Profile.Resources)
	{
		if (Resource.CoveragePercent <= 0.01f && Resource.MaximumExtractionUnits <= 0.01f) continue;
		if (UResourceListStringWidget* Entry = CreateEntry(Resource.DisplayName, Resource.RichnessPercent,
			0.0f, Resource.MaximumExtractionUnits))
		{
			if (ScrollBox_ResourcesContainer) ScrollBox_ResourcesContainer->AddChild(Entry);
			if (!FirstResourceEntry) { FirstResourceEntry = Entry; FirstResource = Resource; }
		}
	}
	if (FirstResourceEntry && Overlay_ResourcesContainer)
	{
		if (OverlayResourceEntry = CreateEntry(FirstResource.DisplayName, FirstResource.RichnessPercent, 0.0f,
			FirstResource.MaximumExtractionUnits))
		{
			Overlay_ResourcesContainer->AddChild(OverlayResourceEntry);
		}
	}
}

void UResourcesDataWidget::ToggleAgricultureList()
{
	const bool bOpen = ScrollBox_AgriculturesContainer && ScrollBox_AgriculturesContainer->GetVisibility() != ESlateVisibility::Visible;
	if (Overlay_AgriculturesContainer) Overlay_AgriculturesContainer->SetVisibility(bOpen ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
	if (ScrollBox_AgriculturesContainer) ScrollBox_AgriculturesContainer->SetVisibility(bOpen ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
}

void UResourcesDataWidget::ToggleResourcesList()
{
	const bool bOpen = ScrollBox_ResourcesContainer && ScrollBox_ResourcesContainer->GetVisibility() != ESlateVisibility::Visible;
	if (Overlay_ResourcesContainer) Overlay_ResourcesContainer->SetVisibility(bOpen ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
	if (ScrollBox_ResourcesContainer) ScrollBox_ResourcesContainer->SetVisibility(bOpen ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
}
