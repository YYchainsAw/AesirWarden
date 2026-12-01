// Copyright © 2026 YYchainsAw. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AI/Boss/AesirBossTelemetryTypes.h"
#include "GameplayTagContainer.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "TimerManager.h"
#include "AesirBossAdaptationSubsystem.generated.h"

class AAesirBossAIController;
class APawn;
class UAbilitySystemComponent;
class UAesirCombatComponent;
class UWorld;

struct FAesirBossStyleSelection
{
	FString StyleId = TEXT("balanced");
	FString Reason = TEXT("insufficient_profile");
};

/** Persists the latest meaningful completed player profile across OpenLevel retries. */
UCLASS()
class AESIRWARDEN_API UAesirBossAdaptationSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;
	FAesirBossStyleSelection SelectStyle() const;
	static FAesirBossStyleSelection SelectStyle(const FAesirBossPlayerProfile& Profile);
	void BeginEncounter(AAesirBossAIController* Boss, APawn* Player);
	TOptional<FAesirBossPlayerProfile> EndEncounter(
		const AAesirBossAIController* Boss, EAesirBossEpisodeResult Result);

private:
	void SampleEncounter();
	void ClearEncounter();
	void OnEvadeStateChanged(const FGameplayTag Tag, int32 NewCount);

	UFUNCTION()
	void OnAttackStateChanged(bool bIsAttacking);

	TOptional<FAesirBossPlayerProfile> LatestProfile;
	TWeakObjectPtr<AAesirBossAIController> EncounterBoss;
	TWeakObjectPtr<APawn> EncounterPlayer;
	TWeakObjectPtr<UWorld> EncounterWorld;
	TWeakObjectPtr<UAbilitySystemComponent> PlayerAbilitySystem;
	TWeakObjectPtr<UAesirCombatComponent> PlayerCombat;
	FTimerHandle SampleTimer;
	FDelegateHandle EvadeDelegate;
	double StartedAt = 0.0;
	double DistanceSumCm = 0.0;
	int32 SampleCount = 0;
	int32 GuardSamples = 0;
	int32 AttackCount = 0;
	int32 EvadeCount = 0;
};
