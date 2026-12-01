// Copyright (c) 2026 YYchainsAw. All rights reserved.

#pragma once

#if !UE_BUILD_SHIPPING && WITH_DEV_AUTOMATION_TESTS

#include "CoreMinimal.h"
#include "Math/RandomStream.h"

class AActor;
class ACharacter;
class AAesirCombatPrototypePlayerController;
class AAesirPlayerCharacter;
class UAbilitySystemComponent;

namespace AesirMainSparring
{
bool IsProfile(const FString& Profile);
bool PlacePlayer(AAesirPlayerCharacter* Player, const ACharacter* Boss, float& PlacementDistance);

class FPlayer
{
public:
	void Begin(const FString& InProfile, int32 Seed, double CombatStartedAt);
	void Tick(AActor* Boss, AAesirCombatPrototypePlayerController* Controller);
	void ReleaseGuard();

	int32 GetAttacks() const { return SparAttacks; }
	int32 GetGuards() const { return SparGuards; }
	int32 GetEvades() const { return SparEvades; }

private:
	FString Profile;
	FRandomStream SparRng;
	TWeakObjectPtr<UAbilitySystemComponent> GuardAbilitySystem;
	double StartedAt = 0.0;
	double NextSparDecisionAt = 0.0;
	double SparGuardReleaseAt = 0.0;
	int32 SparAttacks = 0;
	int32 SparGuards = 0;
	int32 SparEvades = 0;
	bool bSparGuardHeld = false;
};
}

#endif
