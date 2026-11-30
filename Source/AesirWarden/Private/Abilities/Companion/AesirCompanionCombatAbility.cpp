#include "Abilities/Companion/AesirCompanionCombatAbility.h"

#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "AesirWarden.h"
#include "Abilities/Executions/AesirDamageExecutionCalculation.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Animation/AnimNotifies/AnimNotify.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "Engine/SkeletalMesh.h"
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
	bHitNotifyConsumed = false;
	bUsingHeadlessTimer = false;
	bApplyingHit = false;
	bStartingAnimation = false;
	MontageStartEvents = 0;
	bDeferredEnd = false;
	bDeferredCancelled = false;
	bDeferredReplicateEnd = false;
	ActiveMontageInstanceId = INDEX_NONE;
	ActiveMontage = nullptr;
	ActiveAnimInstance.Reset();
	FailureReason.Empty();
	AActor* Avatar = ActorInfo ? ActorInfo->AvatarActor.Get() : nullptr;
	Executor = Avatar ? Avatar->FindComponentByClass<UAesirCompanionCombatComponent>() : nullptr;
	CapturedDirectiveId = Executor.IsValid() ? Executor->GetPendingCombatDirectiveId() : FString();
	if (!Executor.IsValid() || !PrepareAnimation(Cast<AAesirCompanionCharacter>(Avatar)) ||
		!CommitAbility(Handle, ActorInfo, ActivationInfo) ||
		!Executor->BeginCapturedAbility(this, FailureReason))
	{
		if (FailureReason.IsEmpty()) { FailureReason = TEXT("GAS_COMMIT_REJECTED"); }
		EndAbility(Handle, ActorInfo, ActivationInfo, true, false);
		return;
	}
	if (!IsActive()) { return; }
	if (!Executor.IsValid() || Executor->GetPendingCombatDirectiveId() != CapturedDirectiveId)
	{
		FailureReason = TEXT("CONTEXT_STALE");
		EndAbility(Handle, ActorInfo, ActivationInfo, true, true);
		return;
	}
	if (const AActor* Target = Executor->GetCombatTarget())
	{
		const FVector Facing = Target->GetActorLocation() - Avatar->GetActorLocation();
		if (!Facing.IsNearlyZero()) { Avatar->SetActorRotation(FRotator(0.0f, Facing.Rotation().Yaw, 0.0f)); }
	}
	if (bUsingHeadlessTimer)
	{
		GetWorld()->GetTimerManager().SetTimer(WindupTimer, this,
			&UAesirCompanionCombatAbility::ApplyAttack, WindupSeconds, false);
	}
	else if (!PlayCapturedAnimation() && IsActive())
	{
		if (FailureReason.IsEmpty()) { FailureReason = TEXT("ANIMATION_PLAY_FAILED"); }
		EndAbility(Handle, ActorInfo, ActivationInfo, true, false);
	}
}

bool UAesirCompanionCombatAbility::PrepareAnimation(AAesirCompanionCharacter* Companion)
{
	USkeletalMeshComponent* Mesh = Companion ? Companion->GetMesh() : nullptr;
	// Existing native GAS fixtures intentionally have no visual asset. A real Blueprint
	// with a missing mesh/AnimBP must fail instead of silently dealing invisible damage.
	if (Companion && Companion->GetClass() == AAesirCompanionCharacter::StaticClass() && Mesh &&
		!Mesh->GetSkeletalMeshAsset() && !Mesh->GetAnimInstance())
	{
		bUsingHeadlessTimer = true;
		return true;
	}
	if (!Companion || !Mesh || !Mesh->GetSkeletalMeshAsset() || !Mesh->GetAnimInstance())
	{
		FailureReason = TEXT("ANIMATION_INSTANCE_UNAVAILABLE"); return false;
	}
	UAnimMontage* Montage = nullptr;
	if (!Companion->GetCombatAnimation(ServiceAbilityId, Montage, ActivePlayRate) || !IsValid(Montage) ||
		!FMath::IsFinite(ActivePlayRate) || ActivePlayRate <= 0.0f ||
		!FMath::IsFinite(Montage->GetPlayLength()) || Montage->GetPlayLength() <= 0.0f)
	{
		FailureReason = TEXT("ANIMATION_NOT_CONFIGURED"); return false;
	}
	if (!Montage->GetSkeleton() || Montage->GetSkeleton() != Mesh->GetSkeletalMeshAsset()->GetSkeleton())
	{
		FailureReason = TEXT("ANIMATION_SKELETON_MISMATCH"); return false;
	}
	UAnimInstance* Anim = Mesh->GetAnimInstance();
	if (Anim->GetCurrentActiveMontage())
	{
		FailureReason = TEXT("COMPANION_ANIMATION_BUSY"); return false;
	}
	ActiveAnimInstance = Anim;
	ActiveMontage = Montage;
	return true;
}

bool UAesirCompanionCombatAbility::PlayCapturedAnimation()
{
	UAnimInstance* Anim = ActiveAnimInstance.Get();
	UAnimMontage* Montage = ActiveMontage;
	if (!Anim || !Montage) { FailureReason = TEXT("ANIMATION_INSTANCE_UNAVAILABLE"); return false; }
	TSet<int32> PreviousInstances;
	for (const FAnimMontageInstance* Previous : Anim->MontageInstances)
	{
		if (Previous) { PreviousInstances.Add(Previous->GetInstanceID()); }
	}
	float Duration = 0.0f;
	MontageStartEvents = 0;
	{
		// Montage_Play broadcasts into game code before returning its new instance.
		// Defer cancellation until that instance can be captured and released safely.
		TGuardValue<bool> Starting(bStartingAnimation, true);
		Anim->OnMontageStarted.AddUniqueDynamic(this, &UAesirCompanionCombatAbility::HandleMontageStarted);
		Duration = Anim->Montage_Play(Montage, ActivePlayRate, EMontagePlayReturnType::Duration, 0.0f, false);
		Anim->OnMontageStarted.RemoveDynamic(this, &UAesirCompanionCombatAbility::HandleMontageStarted);
	}
	TArray<FAnimMontageInstance*> NewInstances;
	for (FAnimMontageInstance* Candidate : Anim->MontageInstances)
	{
		if (Candidate && Candidate->Montage == Montage && !PreviousInstances.Contains(Candidate->GetInstanceID()))
		{
			NewInstances.Add(Candidate);
		}
	}
	// Engine appends our instance before broadcasting. A same-asset replacement
	// started by a listener is a later entry, even when our entry is blending out.
	// If a listener flushed one of those entries, identity is ambiguous: preserve
	// remaining foreign instances instead of adopting the asset's newest instance.
	FAnimMontageInstance* Instance = MontageStartEvents > 0 && NewInstances.Num() >= MontageStartEvents ? NewInstances[0] : nullptr;
	if (Instance) { ActiveMontageInstanceId = Instance->GetInstanceID(); }
	if (bDeferredEnd)
	{
		const bool bCancelled = bDeferredCancelled;
		const bool bReplicate = bDeferredReplicateEnd;
		bDeferredEnd = false;
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, bReplicate, bCancelled);
		return false;
	}
	if (!IsActive() || !Executor.IsValid() || Executor->GetPendingCombatDirectiveId() != CapturedDirectiveId)
	{
		FailureReason = TEXT("CONTEXT_STALE"); return false;
	}
	if (Duration <= 0.0f || !Instance) { FailureReason = TEXT("ANIMATION_PLAY_FAILED"); return false; }
	if (!Instance->IsActive())
	{
		FailureReason = TEXT("ANIMATION_INTERRUPTED");
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
		return false;
	}
	Anim->OnPlayMontageNotifyBegin.AddUniqueDynamic(this, &UAesirCompanionCombatAbility::HandleMontageNotifyBegin);
	Instance->OnMontageEnded.BindUObject(this, &UAesirCompanionCombatAbility::HandleMontageEnded, ActiveMontageInstanceId);
	Instance->OnMontageBlendingOutStarted.BindUObject(this, &UAesirCompanionCombatAbility::HandleMontageBlendingOut, ActiveMontageInstanceId);
	// The watchdog only ends a stalled animation. It never supplies a missing hit.
	GetWorld()->GetTimerManager().SetTimer(AnimationWatchdog, this,
		&UAesirCompanionCombatAbility::HandleAnimationTimeout, Duration + 1.0f, false);
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat montage started: directive=%s ability=%s montage=%s instance=%d duration=%.3f"),
		*CapturedDirectiveId, *ServiceAbilityId, *GetNameSafe(Montage), ActiveMontageInstanceId, Duration);
	return true;
}

void UAesirCompanionCombatAbility::HandleMontageStarted(UAnimMontage* Montage)
{
	if (bStartingAnimation && Montage == ActiveMontage) { ++MontageStartEvents; }
}

void UAesirCompanionCombatAbility::HandleMontageNotifyBegin(FName NotifyName, const FBranchingPointNotifyPayload& Payload)
{
	if (!IsActive() || bEndingAbility || bHitNotifyConsumed || bUsingHeadlessTimer ||
		NotifyName != TEXT("CompanionCombatHit") || Payload.MontageInstanceID != ActiveMontageInstanceId ||
		Payload.SequenceAsset != ActiveMontage || !ActiveAnimInstance.IsValid() ||
		Payload.SkelMeshComponent != ActiveAnimInstance->GetSkelMeshComponent()) { return; }
	const FAnimMontageInstance* Instance = ActiveAnimInstance->GetMontageInstanceForID(ActiveMontageInstanceId);
	if (!Instance || Instance->Montage != ActiveMontage) { return; }
	bHitNotifyConsumed = true;
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat montage hit notify: directive=%s ability=%s montage=%s instance=%d"),
		*CapturedDirectiveId, *ServiceAbilityId, *GetNameSafe(ActiveMontage), ActiveMontageInstanceId);
	ApplyAttack();
}

void UAesirCompanionCombatAbility::HandleMontageBlendingOut(UAnimMontage* Montage, bool bInterrupted, int32 ExpectedInstanceId)
{
	if (!IsActive() || bEndingAbility || ExpectedInstanceId != ActiveMontageInstanceId || Montage != ActiveMontage) { return; }
	if (bInterrupted)
	{
		FailureReason = TEXT("ANIMATION_INTERRUPTED");
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
}

void UAesirCompanionCombatAbility::HandleMontageEnded(UAnimMontage* Montage, bool bInterrupted, int32 ExpectedInstanceId)
{
	if (!IsActive() || bEndingAbility || ExpectedInstanceId != ActiveMontageInstanceId || Montage != ActiveMontage) { return; }
	if (!bDamageExecuted && FailureReason.IsEmpty())
	{
		FailureReason = bInterrupted ? TEXT("ANIMATION_INTERRUPTED") : TEXT("ANIMATION_HIT_NOTIFY_MISSING");
	}
	EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, bInterrupted);
}

void UAesirCompanionCombatAbility::HandleAnimationTimeout()
{
	if (!IsActive() || bEndingAbility) { return; }
	FailureReason = TEXT("ANIMATION_TIMEOUT");
	EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, false);
}

void UAesirCompanionCombatAbility::ReleaseAnimation()
{
	UAnimInstance* Anim = ActiveAnimInstance.Get();
	const int32 InstanceId = ActiveMontageInstanceId;
	UAnimMontage* Montage = ActiveMontage;
	ActiveMontageInstanceId = INDEX_NONE;
	ActiveMontage = nullptr;
	ActiveAnimInstance.Reset();
	if (!Anim) { return; }
	Anim->OnPlayMontageNotifyBegin.RemoveDynamic(this, &UAesirCompanionCombatAbility::HandleMontageNotifyBegin);
	if (FAnimMontageInstance* Instance = Anim->GetMontageInstanceForID(InstanceId); Instance && Instance->Montage == Montage)
	{
		if (Instance->OnMontageEnded.IsBoundToObject(this)) { Instance->OnMontageEnded.Unbind(); }
		if (Instance->OnMontageBlendingOutStarted.IsBoundToObject(this)) { Instance->OnMontageBlendingOutStarted.Unbind(); }
		if (Instance->IsActive()) { Instance->Stop(FAlphaBlend(0.1f), true); }
	}
}

void UAesirCompanionCombatAbility::ApplyAttack()
{
	if (!IsActive() || bDamageExecuted) { return; }
	bApplyingHit = true;
	bDamageExecuted = Executor.IsValid() && Executor->ApplyCapturedDamage(this, Damage, FailureReason);
	bApplyingHit = false;
	if (!bDamageExecuted && FailureReason.IsEmpty()) { FailureReason = TEXT("EXECUTOR_UNAVAILABLE"); }
	if (bDeferredEnd)
	{
		const bool bCancelled = bDeferredCancelled;
		const bool bReplicate = bDeferredReplicateEnd;
		bDeferredEnd = false;
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, bReplicate, bCancelled);
		return;
	}
	// Real montages keep GAS/BT busy until recovery finishes. A failed hit, native
	// fixture timer, or synchronously ended encounter can finish immediately.
	if (!bDamageExecuted || bUsingHeadlessTimer || !Executor.IsValid() ||
		Executor->GetPendingCombatDirectiveId() != CapturedDirectiveId)
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, false);
	}
}

void UAesirCompanionCombatAbility::EndAbility(const FGameplayAbilitySpecHandle Handle,
	const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo,
	bool bReplicateEndAbility, bool bWasCancelled)
{
	if (bEndingAbility || !IsActive()) { return; }
	// Health/death delegates inside a real damage effect can cancel the ASC. Wait
	// until the effect returns its factual damage before selecting the terminal.
	if (bApplyingHit || bStartingAnimation)
	{
		bDeferredEnd = true;
		bDeferredCancelled |= bWasCancelled;
		bDeferredReplicateEnd |= bReplicateEndAbility;
		return;
	}
	TGuardValue<bool> Guard(bEndingAbility, true);
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(WindupTimer);
		World->GetTimerManager().ClearTimer(AnimationWatchdog);
	}
	ReleaseAnimation();
	if (Executor.IsValid()) { Executor->FinishCapturedAbility(this, bDamageExecuted, bWasCancelled, FailureReason); }
	Executor.Reset();
	CapturedDirectiveId.Empty();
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
