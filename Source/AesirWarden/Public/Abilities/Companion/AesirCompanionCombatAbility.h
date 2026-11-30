#pragma once

#include "CoreMinimal.h"
#include "Abilities/GameplayAbility.h"
#include "GameplayEffect.h"
#include "TimerManager.h"
#include "AesirCompanionCombatAbility.generated.h"

class UAesirCompanionCombatComponent;
class AAesirCompanionCharacter;
class UAnimInstance;
class UAnimMontage;
struct FBranchingPointNotifyPayload;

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
	friend class FCompanionCombatAnimationTest;
	bool PrepareAnimation(AAesirCompanionCharacter* Companion);
	bool PlayCapturedAnimation();
	void ReleaseAnimation();
	void ApplyAttack();
	void HandleAnimationTimeout();
	UFUNCTION()
	void HandleMontageStarted(UAnimMontage* Montage);
	UFUNCTION()
	void HandleMontageNotifyBegin(FName NotifyName, const FBranchingPointNotifyPayload& Payload);
	void HandleMontageBlendingOut(UAnimMontage* Montage, bool bInterrupted, int32 ExpectedInstanceId);
	void HandleMontageEnded(UAnimMontage* Montage, bool bInterrupted, int32 ExpectedInstanceId);
	TWeakObjectPtr<UAesirCompanionCombatComponent> Executor;
	TWeakObjectPtr<UAnimInstance> ActiveAnimInstance;
	UPROPERTY(Transient)
	TObjectPtr<UAnimMontage> ActiveMontage;
	FTimerHandle WindupTimer;
	FTimerHandle AnimationWatchdog;
	FString CapturedDirectiveId;
	int32 ActiveMontageInstanceId = INDEX_NONE;
	float ActivePlayRate = 1.0f;
	bool bDamageExecuted = false;
	bool bHitNotifyConsumed = false;
	bool bUsingHeadlessTimer = false;
	bool bEndingAbility = false;
	bool bApplyingHit = false;
	bool bStartingAnimation = false;
	int32 MontageStartEvents = 0;
	bool bDeferredEnd = false;
	bool bDeferredCancelled = false;
	bool bDeferredReplicateEnd = false;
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
