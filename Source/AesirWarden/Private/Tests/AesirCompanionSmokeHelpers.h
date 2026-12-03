// Copyright (c) 2026 YYchainsAw. All rights reserved.

#pragma once

#include "Abilities/AesirAttributeSet.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "Combat/AesirHealthComponent.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "NavigationSystem.h"

namespace AesirCompanionSmoke
{
inline UAbilitySystemComponent* GetHealthAbilitySystem(AActor* Actor)
{
	auto* ASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Actor);
	return ASC && ASC->HasAttributeSetForAttribute(UAesirAttributeSet::GetHealthAttribute()) ? ASC : nullptr;
}

inline float ReadActorGasHealth(AActor* Actor)
{
	if (const auto* ASC = GetHealthAbilitySystem(Actor))
	{
		return ASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute());
	}
	const auto* Health = Actor ? Actor->FindComponentByClass<UAesirHealthComponent>() : nullptr;
	return Health ? Health->GetCurrentHealth() : -1.0f;
}

inline bool FindNavLocationAround(UWorld* World, const FVector& Origin, float MinRadius, float MaxRadius,
	const FVector& PreferredDir, float CapsuleHalfHeight, const TArray<const AActor*>& IgnoreActors, FVector& OutLocation)
{
	auto* Nav = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World);
	if (!Nav) { return false; }

	FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(AesirCompanionSmokeLoS), false);
	for (const AActor* Actor : IgnoreActors)
	{
		if (Actor) { TraceParams.AddIgnoredActor(Actor); }
	}

	for (float Radius : {MaxRadius, (MinRadius + MaxRadius) * 0.5f, MinRadius})
	{
		for (float YawDeg : {0.0f, 30.0f, -30.0f, 60.0f, -60.0f, 90.0f, -90.0f, 135.0f, -135.0f, 180.0f})
		{
			const FVector Direction = PreferredDir.RotateAngleAxis(YawDeg, FVector::UpVector).GetSafeNormal2D();
			FNavLocation Projected;
			if (!Nav->ProjectPointToNavigation(Origin + Direction * Radius, Projected, FVector(120.0, 120.0, 400.0)))
			{
				continue;
			}
			const FVector Candidate = Projected.Location + FVector(0.0, 0.0, CapsuleHalfHeight + 4.0f);
			const float Distance = FVector::Dist2D(Origin, Candidate);
			if (Distance < MinRadius * 0.85f || Distance > MaxRadius * 1.15f) { continue; }

			FHitResult Hit;
			const FVector SightOffset(0.0, 0.0, 45.0);
			if (!World->LineTraceSingleByChannel(Hit, Candidate + SightOffset, Origin + SightOffset, ECC_Visibility, TraceParams) ||
				IgnoreActors.Contains(Hit.GetActor()))
			{
				OutLocation = Candidate;
				return true;
			}
		}
	}
	return false;
}

inline bool KeepPlayerAlive(ACharacter* Player)
{
	auto* Health = Player ? Player->FindComponentByClass<UAesirHealthComponent>() : nullptr;
	const bool bWasAlive = Health && !Health->IsDead();
	if (Health) { Health->SetInvulnerable(true); }
	auto* ASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Player);
	if (!ASC || !ASC->HasAttributeSetForAttribute(UAesirAttributeSet::GetMaxHealthAttribute())) { return false; }

	const float MaxHP = ASC->GetNumericAttribute(UAesirAttributeSet::GetMaxHealthAttribute());
	if (MaxHP > 0.0f && ASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()) < MaxHP)
	{
		ASC->SetNumericAttributeBase(UAesirAttributeSet::GetHealthAttribute(), MaxHP);
	}
	return bWasAlive;
}
}
