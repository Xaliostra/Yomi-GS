// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/SubjectDataRowWidget.h"
#include "Components/Image.h"
#include "Components/TextBlock.h"

void USubjectDataRowWidget::SetSubjectData(const FText& Rank, const FText& Name, const FLinearColor& Tint)
{
	if (TextBlock_SubjectRank) TextBlock_SubjectRank->SetText(Rank);
	if (TextBlock_SubjectName) TextBlock_SubjectName->SetText(Name);
	if (Image_SubjectType)
	{
		Image_SubjectType->SetColorAndOpacity(Tint);
		Image_SubjectType->SetVisibility(ESlateVisibility::Visible);
	}
}
