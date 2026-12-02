// Fill out your copyright notice in the Description page of Project Settings.


#include "UI/InfrastructureDataWidget.h"

void UInfrastructureDataWidget::SetLocationProfile(const FWorldMapLocationProfile& Profile)
{
	OnLocationProfileUpdated(Profile);
}
