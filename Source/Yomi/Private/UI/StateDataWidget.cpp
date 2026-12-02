// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/StateDataWidget.h"
#include "Components/Button.h"
#include "Components/HorizontalBox.h"
#include "Components/Image.h"
#include "Components/ScrollBox.h"
#include "Components/TextBlock.h"
#include "Simulation/CharacterEntity.h"
#include "UI/SubjectDataRowWidget.h"
#include "UObject/ConstructorHelpers.h"

UStateDataWidget::UStateDataWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	static ConstructorHelpers::FClassFinder<USubjectDataRowWidget> RowClass(TEXT("/Game/Blueprints/UI/StateDataWidgets/WBP_SubjectDataRow"));
	if (RowClass.Succeeded()) SubjectDataRowClass = RowClass.Class;
}

void UStateDataWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	if (Button_ToggleSubjectsList) Button_ToggleSubjectsList->OnClicked.AddDynamic(this, &ThisClass::ToggleSubjectsList);
	if (ScrollBox_SubjectsContainer) ScrollBox_SubjectsContainer->SetVisibility(ESlateVisibility::Collapsed);
}

void UStateDataWidget::ToggleSubjectsList()
{
	if (!ScrollBox_SubjectsContainer) return;
	ScrollBox_SubjectsContainer->SetVisibility(ScrollBox_SubjectsContainer->GetVisibility() == ESlateVisibility::Visible
		? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
}

void UStateDataWidget::SetPoliticalSelection(AWorldReliefMapActor* MapActor, const int32 LocationID,
	const EWorldMapSelectionMode SelectionMode, const int32 PlayerStateID)
{
	if (!IsValid(MapActor) || LocationID <= 0) return;
	const int32 StateID = MapActor->GetLocationStateID(LocationID);
	const FWorldMapStateEntity* State = MapActor->GetStateEntities().FindByPredicate([StateID](const FWorldMapStateEntity& Entry) { return Entry.StateID == StateID; });
	if (!State) return;

	const int32 SelectedEntityID = MapActor->GetSelectedEntityID();
	const FWorldMapFeudalTitleEntity* SelectedTitle = nullptr;
	if (SelectionMode == EWorldMapSelectionMode::Duchy || SelectionMode == EWorldMapSelectionMode::County)
		SelectedTitle = MapActor->GetFeudalTitles().FindByPredicate([SelectedEntityID](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == SelectedEntityID; });

	const bool bIsStateSelection = SelectedTitle == nullptr;
	const UCharacterEntity* Head = SelectedTitle && SelectedTitle->Leader ? SelectedTitle->Leader.Get() : State->Leader.Get();
	const FString HeadName = Head ? FString::Printf(TEXT("%s %s"), *Head->FirstName, *Head->Surname) : TEXT("—");
	const FString TitleLabel = SelectedTitle
		? SelectedTitle->Name
		: FString::Printf(TEXT("Kingdom %d"), StateID);
	if (TextBlock_StateName) TextBlock_StateName->SetText(FText::FromString(State->Name));
	if (TextBlock_TitleName) TextBlock_TitleName->SetText(FText::FromString(TitleLabel));
	if (TextBlock_HeadName) TextBlock_HeadName->SetText(FText::FromString(HeadName));
	if (TextBlock_HeadAge) TextBlock_HeadAge->SetText(Head ? FText::AsNumber(Head->Age) : FText::FromString(TEXT("—")));
	if (TextBlock_HeadDynasty) TextBlock_HeadDynasty->SetVisibility(ESlateVisibility::Collapsed);
	if (Image_StateFlag) Image_StateFlag->SetVisibility(ESlateVisibility::Collapsed);
	if (Image_DynastyCOA) Image_DynastyCOA->SetVisibility(ESlateVisibility::Collapsed);

	int32 LocationCount = 0;
	int64 Population = 0;
	double MonthlyIncome = 0.0;
	if (bIsStateSelection)
	{
		LocationCount = MapActor->GetStateLocationCount(StateID);
		Population = MapActor->GetStatePopulation(StateID);
		MonthlyIncome = State->MonthlyIncome;
	}
	else if (SelectedTitle)
	{
		const bool bIncludeVassals = SelectedTitle->Rank == EWorldMapFeudalRank::Duchy;
		LocationCount = MapActor->GetFeudalTitleLocationCount(SelectedTitle->TitleID, bIncludeVassals);
		Population = MapActor->GetFeudalTitlePopulation(SelectedTitle->TitleID, bIncludeVassals);
	}
	if (TextBlock_Population) TextBlock_Population->SetText(FText::AsNumber(Population));
	if (TextBlock_LocationAmount) TextBlock_LocationAmount->SetText(FText::AsNumber(LocationCount));
	if (TextBlock_TotalIncome) TextBlock_TotalIncome->SetText(bIsStateSelection ? FText::AsNumber(MonthlyIncome) : FText::FromString(TEXT("—")));

	const FWorldMapStateEntity* OverlordState = nullptr;
	const FWorldMapFeudalTitleEntity* OverlordTitle = nullptr;
	if (SelectedTitle)
	{
		if (SelectedTitle->LiegeTitleID > 0)
			OverlordTitle = MapActor->GetFeudalTitles().FindByPredicate([SelectedTitle](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == SelectedTitle->LiegeTitleID; });
		else if (SelectedTitle->SovereignStateID > 0)
			OverlordState = MapActor->GetStateEntities().FindByPredicate([SelectedTitle](const FWorldMapStateEntity& Entry) { return Entry.StateID == SelectedTitle->SovereignStateID; });
	}
	else if (!State->bIsIndependent && State->SovereignStateID > 0)
	{
		OverlordState = MapActor->GetStateEntities().FindByPredicate([State](const FWorldMapStateEntity& Entry) { return Entry.StateID == State->SovereignStateID; });
	}
	const bool bHasOverlord = OverlordState || OverlordTitle;
	if (HorizontalBox_OverlordData) HorizontalBox_OverlordData->SetVisibility(bHasOverlord ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	if (TextBlock_OverlordName)
		TextBlock_OverlordName->SetText(FText::FromString(OverlordState ? OverlordState->Name : (OverlordTitle ? OverlordTitle->Name : FString())));

	TArray<TPair<FString, FString>> Subjects;
	if (!SelectedTitle)
	{
		for (const int32 SubjectStateID : State->VassalStateIDs)
		{
			const FWorldMapStateEntity* Subject = MapActor->GetStateEntities().FindByPredicate([SubjectStateID](const FWorldMapStateEntity& Entry) { return Entry.StateID == SubjectStateID; });
			if (Subject) Subjects.Emplace(TEXT("Kingdom"), Subject->Name);
		}
		for (const FWorldMapFeudalTitleEntity& Subject : MapActor->GetFeudalTitles())
			if (Subject.Rank == EWorldMapFeudalRank::Duchy && Subject.SovereignStateID == StateID && Subject.LiegeTitleID == 0)
				Subjects.Emplace(TEXT("Duchy"), Subject.Name);
	}
	else
	{
		for (const int32 SubjectTitleID : SelectedTitle->VassalTitleIDs)
		{
			const FWorldMapFeudalTitleEntity* Subject = MapActor->GetFeudalTitles().FindByPredicate([SubjectTitleID](const FWorldMapFeudalTitleEntity& Entry) { return Entry.TitleID == SubjectTitleID; });
			if (Subject) Subjects.Emplace(Subject->Rank == EWorldMapFeudalRank::Duchy ? TEXT("Duchy") : TEXT("County"), Subject->Name);
		}
	}
	if (TextBlock_SubjectsAmount) TextBlock_SubjectsAmount->SetText(FText::AsNumber(Subjects.Num()));
	if (ScrollBox_SubjectsContainer)
	{
		ScrollBox_SubjectsContainer->ClearChildren();
		ScrollBox_SubjectsContainer->SetVisibility(ESlateVisibility::Collapsed);
		for (const TPair<FString, FString>& Subject : Subjects)
		{
			if (!SubjectDataRowClass) continue;
			USubjectDataRowWidget* Row = CreateWidget<USubjectDataRowWidget>(GetOwningPlayer(), SubjectDataRowClass);
			if (!Row) continue;
			const FLinearColor Tint = Subject.Key == TEXT("Kingdom") ? FLinearColor(0.38f, 0.58f, 0.85f, 1.0f)
				: (Subject.Key == TEXT("Duchy") ? FLinearColor(0.78f, 0.62f, 0.30f, 1.0f) : FLinearColor(0.72f, 0.72f, 0.76f, 1.0f));
			Row->SetSubjectData(FText::FromString(Subject.Key), FText::FromString(Subject.Value), Tint);
			ScrollBox_SubjectsContainer->AddChild(Row);
		}
	}
	if (Button_ToggleSubjectsList)
		Button_ToggleSubjectsList->SetVisibility(StateID == PlayerStateID ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
}
