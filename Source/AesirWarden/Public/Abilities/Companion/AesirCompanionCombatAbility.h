#pragma once

#include "CoreMinimal.h"
#include "Abilities/GameplayAbility.h"
#include "GameplayEffect.h"
#include "TimerManager.h"
#include "AesirCompanionCombatAbility.generated.h"

class UAesirCompanionCombatComponent;

/** Shared GAS attack implementation. The component owns the captured target and directive lease. */
UCLASS(Abstract)
class AESIRWARDEN_API UAesirCompanionCombatAbility : public UGameplayAbility
{
	GENERATED_BODY()
public:
	UAesirCompanionCombatAbility();
	virtual bool CanActivateAbility(const FGameplayAbilitySpecHandle Handle,
		const FGameplayAbilityActorInfo* ActorInfo, const FGameplayTagContainer* SourceTags = nullptr,
		const FGameplayTagContainer* TargetTags = nullptr, FGameplayTagContainer* OptionalRelevantTags = nullptr) const override;
	virtual void ActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		const FGameplayAbilityActivationInfo ActivationInfo, const FGameplayEventData* TriggerEventData) override;
	virtual void EndAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		const FGameplayAbilityActivationInfo ActivationInfo, bool bReplicateEndAbility, bool bWasCancelled) override;

	FString GetServiceAbilityId() const { return ServiceAbilityId; }
	float GetResourceCost() const { return ResourceCost; }
	float GetRange() const { return Range; }
	float GetCooldownSeconds() const { return CooldownSeconds; }

protected:
	FString ServiceAbilityId;
	float ResourceCost = 0.0f;
	float Range = 300.0f;
	float CooldownSeconds = 0.5f;
	float WindupSeconds = 0.15f;
	float Damage = 12.0f;

private:
	void ApplyAttack();
	TWeakObjectPtr<UAesirCompanionCombatComponent> Executor;
	FTimerHandle WindupTimer;
	bool bDamageExecuted = false;
	FString FailureReason;
};

UCLASS()
class AESIRWARDEN_API UAesirCompanionBasicAttackAbility : public UAesirCompanionCombatAbility
{
	GENERATED_BODY()
public:
	UAesirCompanionBasicAttackAbility();
};

UCLASS()
class AESIRWARDEN_API UAesirCompanionExplosionAbility : public UAesirCompanionCombatAbility
{
	GENERATED_BODY()
public:
	UAesirCompanionExplosionAbility();
};

/** Reuses the existing game's GAS damage execution and target attribute/death handling. */
UCLASS()
class AESIRWARDEN_API UAesirCompanionDamageEffect : public UGameplayEffect
{
	GENERATED_BODY()
public:
	UAesirCompanionDamageEffect();
};
