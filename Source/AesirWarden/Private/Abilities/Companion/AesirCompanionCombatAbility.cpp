#include "Abilities/Companion/AesirCompanionCombatAbility.h"

#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "Abilities/Executions/AesirDamageExecutionCalculation.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Tags/AesirGameplayTags.h"

UAesirCompanionCombatAbility::UAesirCompanionCombatAbility()
{
	InstancingPolicy = EGameplayAbilityInstancingPolicy::InstancedPerActor;
	NetExecutionPolicy = EGameplayAbilityNetExecutionPolicy::ServerOnly;
	ActivationBlockedTags.AddTag(AesirGameplayTags::State_Dead);
	ActivationBlockedTags.AddTag(AesirGameplayTags::State_Stunned);
}

bool UAesirCompanionCombatAbility::CanActivateAbility(const FGameplayAbilitySpecHandle Handle,
	const FGameplayAbilityActorInfo* ActorInfo, const FGameplayTagContainer* SourceTags,
	const FGameplayTagContainer* TargetTags, FGameplayTagContainer* OptionalRelevantTags) const
{
	if (!Super::CanActivateAbility(Handle, ActorInfo, SourceTags, TargetTags, OptionalRelevantTags)) { return false; }
	const AActor* Avatar = ActorInfo ? ActorInfo->AvatarActor.Get() : nullptr;
	const UAesirCompanionCombatComponent* Combat = Avatar ? Avatar->FindComponentByClass<UAesirCompanionCombatComponent>() : nullptr;
	FString Failure;
	return Combat && Combat->CanActivateCapturedAbility(ServiceAbilityId, Failure);
}

void UAesirCompanionCombatAbility::ActivateAbility(const FGameplayAbilitySpecHandle Handle,
	const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo,
	const FGameplayEventData* TriggerEventData)
{
	Super::ActivateAbility(Handle, ActorInfo, ActivationInfo, TriggerEventData);
	bDamageExecuted = false;
	FailureReason.Empty();
	AActor* Avatar = ActorInfo ? ActorInfo->AvatarActor.Get() : nullptr;
	Executor = Avatar ? Avatar->FindComponentByClass<UAesirCompanionCombatComponent>() : nullptr;
	if (!Executor.IsValid() || !CommitAbility(Handle, ActorInfo, ActivationInfo) ||
		!Executor->BeginCapturedAbility(this, FailureReason))
	{
		if (FailureReason.IsEmpty()) { FailureReason = TEXT("GAS_COMMIT_REJECTED"); }
		EndAbility(Handle, ActorInfo, ActivationInfo, true, false);
		return;
	}
	GetWorld()->GetTimerManager().SetTimer(WindupTimer, this,
		&UAesirCompanionCombatAbility::ApplyAttack, WindupSeconds, false);
}

void UAesirCompanionCombatAbility::ApplyAttack()
{
	if (!IsActive()) { return; }
	bDamageExecuted = Executor.IsValid() && Executor->ApplyCapturedDamage(this, Damage, FailureReason);
	if (!bDamageExecuted && FailureReason.IsEmpty()) { FailureReason = TEXT("EXECUTOR_UNAVAILABLE"); }
	EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, false);
}

void UAesirCompanionCombatAbility::EndAbility(const FGameplayAbilitySpecHandle Handle,
	const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo,
	bool bReplicateEndAbility, bool bWasCancelled)
{
	if (UWorld* World = GetWorld()) { World->GetTimerManager().ClearTimer(WindupTimer); }
	if (Executor.IsValid()) { Executor->FinishCapturedAbility(this, bDamageExecuted, bWasCancelled, FailureReason); }
	Executor.Reset();
	Super::EndAbility(Handle, ActorInfo, ActivationInfo, bReplicateEndAbility, bWasCancelled);
}

UAesirCompanionBasicAttackAbility::UAesirCompanionBasicAttackAbility()
{
	ServiceAbilityId = TEXT("ability.alice.basic_attack");
	Damage = 12.0f;
	Range = 300.0f;
	CooldownSeconds = 0.5f;
	WindupSeconds = 0.15f;
}

UAesirCompanionExplosionAbility::UAesirCompanionExplosionAbility()
{
	ServiceAbilityId = TEXT("ability.alice.explosion");
	Damage = 35.0f;
	Range = 1200.0f;
	ResourceCost = 20.0f;
	CooldownSeconds = 4.0f;
	WindupSeconds = 0.35f;
}

UAesirCompanionDamageEffect::UAesirCompanionDamageEffect()
{
	DurationPolicy = EGameplayEffectDurationType::Instant;
	FGameplayEffectExecutionDefinition Execution;
	Execution.CalculationClass = UAesirDamageExecutionCalculation::StaticClass();
	Executions.Add(Execution);
}
