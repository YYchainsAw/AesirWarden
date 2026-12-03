#include "AI/Companion/AesirCompanionCombatComponent.h"

#include "AesirWarden.h"
#include "AIController.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "Abilities/AesirAttributeSet.h"
#include "Abilities/Companion/AesirCompanionAttributeSet.h"
#include "Abilities/Companion/AesirCompanionCombatAbility.h"
#include "BrainComponent.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Characters/Enemy/AesirEnemyCharacter.h"
#include "Combat/AesirCombatComponent.h"
#include "Combat/AesirCombatStateComponent.h"
#include "Combat/AesirHealthComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/AesirCombatPrototypeGameMode.h"
#include "Framework/Flow/AesirLevelFlowDirector.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/PlatformTime.h"
#include "Navigation/PathFollowingComponent.h"
#include "Tags/AesirGameplayTags.h"

namespace
{
constexpr int32 MaxDirectiveRecords = 4096;
bool SameBinding(const CompanionScoped::FBinding& A, const CompanionScoped::FBinding& B)
{
	return A.GameId == B.GameId && A.PlayerId == B.PlayerId && A.SaveId == B.SaveId &&
		A.CompanionId == B.CompanionId && A.ServiceInstanceId == B.ServiceInstanceId &&
		A.RunId == B.RunId && A.RunBindingId == B.RunBindingId && A.MemoryEpoch == B.MemoryEpoch &&
		A.EncounterId == B.EncounterId && A.EncounterRevision == B.EncounterRevision &&
		A.ControlRevision == B.ControlRevision;
}
bool IsTerminalResult(const FString& Result)
{
	return Result == TEXT("executed") || Result == TEXT("rejected") || Result == TEXT("expired") || Result == TEXT("cancelled");
}
}

UAesirCompanionCombatComponent::UAesirCompanionCombatComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
}

UAbilitySystemComponent* UAesirCompanionCombatComponent::GetASC() const
{
	return UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(GetOwner());
}

void UAesirCompanionCombatComponent::InitializeAbilities()
{
	UAbilitySystemComponent* ASC = GetASC();
	if (!ASC || !GetOwner()->HasAuthority()) { return; }
	for (const TSubclassOf<UAesirCompanionCombatAbility> Class :
		{TSubclassOf<UAesirCompanionCombatAbility>(UAesirCompanionBasicAttackAbility::StaticClass()),
		 TSubclassOf<UAesirCompanionCombatAbility>(UAesirCompanionExplosionAbility::StaticClass())})
	{
		const FString Id = Class.GetDefaultObject()->GetServiceAbilityId();
		if (!AbilityHandles.Contains(Id)) { AbilityHandles.Add(Id, ASC->GiveAbility(FGameplayAbilitySpec(Class, 1, INDEX_NONE, this))); }
	}
}

const UAesirCompanionCombatAbility* UAesirCompanionCombatComponent::GetAbility(const FString& AbilityId) const
{
	if (AbilityId == TEXT("ability.alice.basic_attack")) { return GetDefault<UAesirCompanionBasicAttackAbility>(); }
	if (AbilityId == TEXT("ability.alice.explosion")) { return GetDefault<UAesirCompanionExplosionAbility>(); }
	return nullptr;
}

TMap<FString, FString> UAesirCompanionCombatComponent::GetAbilityActionCatalog() const
{
	const AAesirCompanionCharacter* Companion = Cast<AAesirCompanionCharacter>(GetOwner());
	if (!Companion || Companion->GetCompanionId() != FName(TEXT("companion.alice"))) { return {}; }
	return {{TEXT("ability.alice.basic_attack"), TEXT("basic_attack")},
		{TEXT("ability.alice.explosion"), TEXT("burst")}};
}

TMap<FString, FString> UAesirCompanionCombatComponent::GetAbilityStates() const
{
	TMap<FString, FString> States;
	const UAbilitySystemComponent* ASC = GetASC();
	const UAesirHealthComponent* Health = GetOwner()->FindComponentByClass<UAesirHealthComponent>();
	const AAesirCompanionCharacter* Companion = Cast<AAesirCompanionCharacter>(GetOwner());
	const USkeletalMeshComponent* Mesh = Companion ? Companion->GetMesh() : nullptr;
	const bool bHeadlessFixture = Companion && Companion->GetClass() == AAesirCompanionCharacter::StaticClass() &&
		Mesh && !Mesh->GetSkeletalMeshAsset() && !Mesh->GetAnimInstance();
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	for (const auto& Pair : GetAbilityActionCatalog())
	{
		const UAesirCompanionCombatAbility* Ability = GetAbility(Pair.Key);
		const double* ReadyAt = Cooldowns.Find(Pair.Key);
		FString State = TEXT("ready");
		UAnimMontage* Montage = nullptr;
		float PlayRate = 1.0f;
		const bool bAnimationReady = bHeadlessFixture || (Companion && Mesh && Mesh->GetAnimInstance() &&
			Companion->GetCombatAnimation(Pair.Key, Montage, PlayRate));
		if (!ASC || !Health || Health->IsDead() || !AbilityHandles.Contains(Pair.Key) || !bAnimationReady) { State = TEXT("unavailable"); }
		else if (ReadyAt && Now < *ReadyAt) { State = TEXT("cooldown"); }
		else if (PendingDirective.IsSet() || ASC->GetNumericAttribute(UAesirCompanionAttributeSet::GetResourceAttribute()) < Ability->GetResourceCost()) { State = TEXT("blocked"); }
		States.Add(Pair.Key, State);
	}
	return States;
}

float UAesirCompanionCombatComponent::GetResourcePercent() const
{
	const UAbilitySystemComponent* ASC = GetASC();
	if (!ASC) { return 0.0f; }
	const float Maximum = ASC->GetNumericAttribute(UAesirCompanionAttributeSet::GetMaxResourceAttribute());
	return Maximum > 0.0f ? FMath::Clamp(100.0f * ASC->GetNumericAttribute(UAesirCompanionAttributeSet::GetResourceAttribute()) / Maximum, 0.0f, 100.0f) : 0.0f;
}

void UAesirCompanionCombatComponent::SetCombatContext(const CompanionScoped::FBinding& Binding,
	AActor* PrimaryHostile, int64 LocalGeneration)
{
	if (bHasContext && (!SameBinding(CurrentBinding, Binding) || Hostile.Get() != PrimaryHostile || Generation != LocalGeneration))
	{
		ResetCombatContext(TEXT("CONTEXT_REPLACED"));
	}
	CurrentBinding = Binding;
	Hostile = PrimaryHostile;
	Generation = LocalGeneration;
	bHasContext = !Binding.EncounterId.IsEmpty() && !Binding.RunBindingId.IsEmpty() && IsValid(PrimaryHostile);
	InitializeAbilities();
}

void UAesirCompanionCombatComponent::ResetCombatContext(const FString& Reason)
{
	if (bResetting) { return; }
	// A target death can synchronously close its encounter inside ApplyGameplayEffect.
	// Record that already-applied damage before cancelling/clearing the captured directive.
	if (bApplyingDamage) { DeferredResetReason = Reason; return; }
	TGuardValue<bool> Guard(bResetting, true);
	CancellationReason = Reason;
	StopApproach();
	if (ActiveAbility.IsValid())
	{
		if (UAbilitySystemComponent* ASC = GetASC())
		{
			if (const FGameplayAbilitySpecHandle* Handle = AbilityHandles.Find(ActiveAbility->GetServiceAbilityId())) { ASC->CancelAbilityHandle(*Handle); }
		}
	}
	if (PendingDirective.IsSet()) { Report(PendingDirective.GetValue(), TEXT("cancelled"), Reason); }
	PendingDirective.Reset();
	ActiveAbility.Reset();
	bAbilityStarted = false;
	ClearBehaviorTreeExecution();
	RestoreBehavior();
	bHasContext = false;
	Hostile.Reset();
	Records.Empty();
	CurrentBinding = CompanionScoped::FBinding();
	CancellationReason.Empty();
	OnPendingDirectiveChanged.Broadcast();
}

void UAesirCompanionCombatComponent::SetBehaviorTreeRoutingEnabled(bool bEnabled)
{
	if (bBehaviorTreeRoutingEnabled == bEnabled) { return; }
	bBehaviorTreeRoutingEnabled = bEnabled;
	if (!bEnabled && PendingDirective.IsSet() && (bWaitingForBehaviorTree || bBehaviorTreeExecution))
	{
		const FString RetiredId = PendingDirective->DirectiveId;
		AbortBehaviorTreeDirective(RetiredId, TEXT("BT_ROUTE_DISABLED"));
	}
}

bool UAesirCompanionCombatComponent::GetCombatDirectiveResult(const FString& DirectiveId, FString& OutResult) const
{
	const FRecord* Record = Records.Find(DirectiveId);
	if (!Record) { return false; }
	OutResult = Record->Result;
	return true;
}

void UAesirCompanionCombatComponent::ClearBehaviorTreeExecution()
{
	if (UWorld* World = GetWorld()) { World->GetTimerManager().ClearTimer(QueuedDirectiveTimer); }
	bWaitingForBehaviorTree = false;
	bBehaviorTreeExecution = false;
}

bool UAesirCompanionCombatComponent::StartPendingDirectiveFromBehaviorTree(const FString& DirectiveId)
{
	if (!bBehaviorTreeRoutingEnabled || !PendingDirective.IsSet() || PendingDirective->DirectiveId != DirectiveId || bResetting) { return false; }
	if (bBehaviorTreeExecution) { return true; }
	if (!bWaitingForBehaviorTree) { return false; }
	ClearBehaviorTreeExecution();
	bBehaviorTreeExecution = true;
	return StartPendingExecution();
}

void UAesirCompanionCombatComponent::AbortBehaviorTreeDirective(const FString& DirectiveId, const FString& Reason)
{
	if (bResetting || !PendingDirective.IsSet() || PendingDirective->DirectiveId != DirectiveId ||
		(!bWaitingForBehaviorTree && !bBehaviorTreeExecution)) { return; }
	// A BT abort may be raised by the target's death while its damage effect is applying.
	if (bApplyingDamage) { DeferredBehaviorTreeAbortReason = Reason; return; }
	CancellationReason = Reason;
	if (ActiveAbility.IsValid())
	{
		if (UAbilitySystemComponent* ASC = GetASC())
		{
			if (const FGameplayAbilitySpecHandle* Handle = AbilityHandles.Find(ActiveAbility->GetServiceAbilityId()))
			{
				ASC->CancelAbilityHandle(*Handle);
			}
		}
	}
	if (PendingDirective.IsSet() && PendingDirective->DirectiveId == DirectiveId)
	{
		FinishPendingDirective(TEXT("cancelled"), Reason);
	}
	CancellationReason.Empty();
}

void UAesirCompanionCombatComponent::UpdateQueuedDirective()
{
	if (!bWaitingForBehaviorTree || !PendingDirective.IsSet()) { return; }
	FString Failure;
	if (!ValidateCapturedAbility(PendingDirective->AbilityId, Failure, false))
	{
		FinishPendingDirective(Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure);
	}
}

bool UAesirCompanionCombatComponent::IsContextCurrent(const CompanionCombat::FDirective& Directive) const
{
	return bHasContext && SameBinding(CurrentBinding, Directive.Binding) && Directive.ContextGeneration == Generation;
}

bool UAesirCompanionCombatComponent::SameDirective(const CompanionCombat::FDirective& A, const CompanionCombat::FDirective& B)
{
	return SameBinding(A.Binding, B.Binding) && A.ContextGeneration == B.ContextGeneration &&
		A.RequestId == B.RequestId && A.SnapshotId == B.SnapshotId && A.DirectiveId == B.DirectiveId &&
		A.AgentId == B.AgentId && A.Domain == B.Domain && A.ActionType == B.ActionType &&
		A.AbilityId == B.AbilityId && A.TargetId == B.TargetId && A.Source == B.Source && A.PolicyRevision == B.PolicyRevision &&
		A.Priority == B.Priority && A.ValidUntilSeconds == B.ValidUntilSeconds;
}

bool UAesirCompanionCombatComponent::ValidateOwnerAndTarget(const CompanionCombat::FDirective& Directive, FString& Failure, bool bRequireReach) const
{
	const AAesirCompanionCharacter* Companion = Cast<AAesirCompanionCharacter>(GetOwner());
	if (!Companion || !Companion->HasAuthority() || !IsValid(Companion->GetController())) { Failure = TEXT("COMPANION_UNCONTROLLABLE"); return false; }
	UWorld* World = GetWorld();
	if (!World || World->bIsTearingDown || !IsContextCurrent(Directive) ||
		Directive.AgentId != Companion->GetCompanionId().ToString()) { Failure = TEXT("CONTEXT_STALE"); return false; }
	if (const AAesirCombatPrototypeGameMode* Mode = World->GetAuthGameMode<AAesirCombatPrototypeGameMode>();
		Mode && Mode->GetMatchResult() != EAesirMatchResult::None)
	{
		Failure = TEXT("ENCOUNTER_NOT_ACTIVE"); return false;
	}
	for (TActorIterator<AAesirLevelFlowDirector> It(World); It; ++It)
	{
		if (IsValid(*It) && It->GetFlowState() != EAesirLevelFlowState::BossCombat)
		{
			Failure = TEXT("ENCOUNTER_NOT_ACTIVE"); return false;
		}
	}
	if (!FMath::IsFinite(Directive.ValidUntilSeconds) || FPlatformTime::Seconds() >= Directive.ValidUntilSeconds) { Failure = TEXT("DIRECTIVE_EXPIRED"); return false; }
	const UAesirHealthComponent* Health = Companion->FindComponentByClass<UAesirHealthComponent>();
	const UAbilitySystemComponent* ASC = GetASC();
	if (!Health || Health->IsDead() || !ASC || ASC->HasMatchingGameplayTag(AesirGameplayTags::State_Dead)) { Failure = TEXT("COMPANION_DEAD"); return false; }
	const UAesirCombatStateComponent* State = Companion->FindComponentByClass<UAesirCombatStateComponent>();
	if (ASC->HasMatchingGameplayTag(AesirGameplayTags::State_Stunned) || (State &&
		(State->GetCombatState() == EAesirCombatState::Stunned || State->GetCombatState() == EAesirCombatState::HitReact ||
		 State->GetCombatState() == EAesirCombatState::Evading || State->GetCombatState() == EAesirCombatState::AttackRecoiled)))
	{
		Failure = TEXT("COMPANION_UNINTERRUPTIBLE"); return false;
	}
	AActor* Target = Hostile.Get();
	if (!IsValid(Target) || !Target->IsA<AAesirEnemyCharacter>() || Target == Companion ||
		Target->GetWorld() != World || Directive.TargetId != TEXT("encounter.primary_hostile")) { Failure = TEXT("TARGET_UNAVAILABLE"); return false; }
	const UAesirHealthComponent* TargetHealth = Target->FindComponentByClass<UAesirHealthComponent>();
	UAbilitySystemComponent* TargetASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Target);
	if (!TargetHealth || TargetHealth->IsDead() || !TargetASC || !TargetASC->HasAttributeSetForAttribute(UAesirAttributeSet::GetHealthAttribute())) { Failure = TEXT("TARGET_UNAVAILABLE"); return false; }
	if (TargetHealth->IsInvulnerable()) { Failure = TEXT("TARGET_NOT_DAMAGEABLE"); return false; }
	if (TargetASC->HasMatchingGameplayTag(AesirGameplayTags::State_Dead) || TargetASC->HasMatchingGameplayTag(AesirGameplayTags::State_Invulnerable) || TargetASC->HasMatchingGameplayTag(AesirGameplayTags::State_Dodging)) { Failure = TEXT("TARGET_NOT_DAMAGEABLE"); return false; }
	const UAesirCompanionCombatAbility* Ability = GetAbility(Directive.AbilityId);
	if (!Ability) { Failure = TEXT("ABILITY_NOT_SUPPORTED"); return false; }
	if (!bRequireReach) { return true; }
	if (FVector::DistSquared(Companion->GetActorLocation(), Target->GetActorLocation()) > FMath::Square(Ability->GetRange())) { Failure = TEXT("TARGET_OUT_OF_RANGE"); return false; }
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CompanionCombatVisibility), false, Companion);
	if (World->LineTraceSingleByChannel(Hit, Companion->GetActorLocation() + FVector(0, 0, 50),
		Target->GetActorLocation() + FVector(0, 0, 50), ECC_Visibility, Params) && Hit.GetActor() != Target)
	{
		Failure = TEXT("TARGET_OCCLUDED"); return false;
	}
	return true;
}

bool UAesirCompanionCombatComponent::CanActivateCapturedAbility(const FString& AbilityId, FString& Failure) const
{
	return ValidateCapturedAbility(AbilityId, Failure, true);
}

bool UAesirCompanionCombatComponent::ValidateCapturedAbility(const FString& AbilityId, FString& Failure, bool bRequireReach) const
{
	if (!PendingDirective.IsSet() || PendingDirective->AbilityId != AbilityId || bAbilityStarted || bResetting) { Failure = TEXT("COMPANION_BUSY"); return false; }
	if (!ValidateOwnerAndTarget(PendingDirective.GetValue(), Failure, bRequireReach)) { return false; }
	const UAesirCompanionCombatAbility* Ability = GetAbility(AbilityId);
	const UAbilitySystemComponent* ASC = GetASC();
	const double* ReadyAt = Cooldowns.Find(AbilityId);
	if (ReadyAt && GetWorld()->GetTimeSeconds() < *ReadyAt) { Failure = TEXT("ABILITY_COOLDOWN"); return false; }
	if (!Ability || !ASC || ASC->GetNumericAttribute(UAesirCompanionAttributeSet::GetResourceAttribute()) < Ability->GetResourceCost()) { Failure = TEXT("INSUFFICIENT_RESOURCE"); return false; }
	const UAesirCombatStateComponent* State = GetOwner()->FindComponentByClass<UAesirCombatStateComponent>();
	const UAesirCombatComponent* Combat = GetOwner()->FindComponentByClass<UAesirCombatComponent>();
	if ((State && State->GetCombatState() == EAesirCombatState::Attacking) || (Combat && Combat->IsAttacking())) { Failure = TEXT("COMPANION_BUSY"); return false; }
	return true;
}

bool UAesirCompanionCombatComponent::ExecuteDirective(const CompanionCombat::FDirective& Directive)
{
	if (bResetting) { return false; }
	if (const FRecord* Existing = Records.Find(Directive.DirectiveId))
	{
		if (SameDirective(Existing->Directive, Directive)) { return true; }
		UE_LOG(LogAesirWarden, Warning, TEXT("Companion combat duplicate conflict: directive=%s"), *Directive.DirectiveId);
		return false;
	}
	if (Records.Num() >= MaxDirectiveRecords) { OnExecutionReported.Broadcast(Directive, TEXT("rejected"), TEXT("DIRECTIVE_CAPACITY")); return false; }
	const TMap<FString, FString> Catalog = GetAbilityActionCatalog();
	const FString* Action = Catalog.Find(Directive.AbilityId);
	FString Failure;
	const bool bKnownSource = Directive.Source == TEXT("player_command") || Directive.Source == TEXT("autonomy") ||
		Directive.Source == TEXT("event") || Directive.Source == TEXT("fallback");
	if (Directive.DirectiveId.IsEmpty() || Directive.RequestId.IsEmpty() || !bKnownSource ||
		Directive.Domain != TEXT("combat") || !Action || *Action != Directive.ActionType)
	{
		Report(Directive, TEXT("rejected"), TEXT("ABILITY_NOT_SUPPORTED")); return false;
	}
	if (!ValidateOwnerAndTarget(Directive, Failure, false)) { Report(Directive, Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure); return false; }
	if (PendingDirective.IsSet()) { Report(Directive, TEXT("rejected"), TEXT("COMPANION_BUSY")); return false; }
	InitializeAbilities();
	PendingDirective = Directive;
	if (!ValidateCapturedAbility(Directive.AbilityId, Failure, false))
	{
		PendingDirective.Reset();
		Report(Directive, Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure);
		return false;
	}
	const bool bCanReach = ValidateOwnerAndTarget(Directive, Failure);
	const bool bNeedsApproach = !bCanReach && Failure == TEXT("TARGET_OUT_OF_RANGE") &&
		Directive.AbilityId == TEXT("ability.alice.basic_attack");
	if (!bCanReach && !bNeedsApproach)
	{
		PendingDirective.Reset();
		Report(Directive, Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure);
		return false;
	}
	const bool bRouteViaBehaviorTree = bBehaviorTreeRoutingEnabled;
	// Mark ownership before accepted listeners can synchronously retire the route.
	bWaitingForBehaviorTree = bRouteViaBehaviorTree;
	Report(Directive, TEXT("accepted"), TEXT("DIRECTIVE_RECEIVED"));
	// Delegates may synchronously end the encounter. Never activate after that reset.
	if (!PendingDirective.IsSet() || PendingDirective->DirectiveId != Directive.DirectiveId ||
		!IsContextCurrent(Directive)) { return false; }
	if (bRouteViaBehaviorTree)
	{
		if (!bBehaviorTreeRoutingEnabled)
		{
			FinishPendingDirective(TEXT("cancelled"), TEXT("BT_ROUTE_DISABLED")); return false;
		}
		if (bBehaviorTreeExecution) { return true; }
		GetWorld()->GetTimerManager().SetTimer(QueuedDirectiveTimer, this,
			&UAesirCompanionCombatComponent::UpdateQueuedDirective, 0.05f, true);
		UE_LOG(LogAesirWarden, Display, TEXT("Companion combat queued for BT: request=%s directive=%s ability=%s"),
			*Directive.RequestId, *Directive.DirectiveId, *Directive.AbilityId);
		OnPendingDirectiveChanged.Broadcast();
		return true;
	}
	return StartPendingExecution();
}

bool UAesirCompanionCombatComponent::StartPendingExecution()
{
	if (!PendingDirective.IsSet()) { return false; }
	FString Failure;
	if (!ValidateCapturedAbility(PendingDirective->AbilityId, Failure, false))
	{
		FinishPendingDirective(Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure); return false;
	}
	const bool bCanReach = ValidateOwnerAndTarget(PendingDirective.GetValue(), Failure);
	const bool bNeedsApproach = !bCanReach && Failure == TEXT("TARGET_OUT_OF_RANGE") &&
		PendingDirective->AbilityId == TEXT("ability.alice.basic_attack");
	if (!bCanReach && !bNeedsApproach)
	{
		FinishPendingDirective(Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure); return false;
	}
	if (bNeedsApproach)
	{
		if (BeginApproach(Failure)) { return true; }
		if (PendingDirective.IsSet())
		{
			FinishPendingDirective(Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure);
		}
		return false;
	}
	return ActivatePendingAbility();
}

bool UAesirCompanionCombatComponent::ActivatePendingAbility()
{
	if (!PendingDirective.IsSet()) { return false; }
	FString Failure;
	if (!CanActivateCapturedAbility(PendingDirective->AbilityId, Failure))
	{
		FinishPendingDirective(Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected"), Failure);
		return false;
	}
	const CompanionCombat::FDirective Directive = PendingDirective.GetValue();
	UAbilitySystemComponent* ASC = GetASC();
	const FGameplayAbilitySpecHandle* Handle = AbilityHandles.Find(Directive.AbilityId);
	if (!ASC || !Handle || !ASC->TryActivateAbility(*Handle))
	{
		FinishPendingDirective(TEXT("rejected"), TEXT("GAS_ACTIVATION_REJECTED")); return false;
	}
	return true;
}

void UAesirCompanionCombatComponent::PauseDefaultBehavior()
{
	// The active BT task owns this execution; pausing that tree would deadlock it.
	if (bBehaviorTreeExecution) { return; }
	const APawn* Pawn = Cast<APawn>(GetOwner());
	AAIController* Controller = Pawn ? Cast<AAIController>(Pawn->GetController()) : nullptr;
	if (Controller)
	{
		if (UBrainComponent* Brain = Controller->GetBrainComponent(); Brain && Brain->IsRunning() && !Brain->IsPaused())
		{
			Brain->PauseLogic(TEXT("Scoped companion combat directive"));
			PausedBrain = Brain;
			bOwnsBrainPause = true;
		}
	}
}

bool UAesirCompanionCombatComponent::BeginApproach(FString& Failure)
{
	AAesirCompanionCharacter* Companion = Cast<AAesirCompanionCharacter>(GetOwner());
	AAIController* Controller = Companion ? Cast<AAIController>(Companion->GetController()) : nullptr;
	UPathFollowingComponent* Following = Controller ? Controller->GetPathFollowingComponent() : nullptr;
	const UCharacterMovementComponent* Movement = Companion ? Companion->GetCharacterMovement() : nullptr;
	if (!Controller || !Following) { Failure = TEXT("APPROACH_CONTROLLER_UNAVAILABLE"); return false; }
	if (!Movement || Movement->MovementMode == MOVE_None || Movement->MaxWalkSpeed <= 0.0f)
	{
		Failure = TEXT("APPROACH_MOVEMENT_UNAVAILABLE"); return false;
	}
	if (!PendingDirective.IsSet() || !ValidateCapturedAbility(PendingDirective->AbilityId, Failure, false)) { return false; }
	const UAesirCompanionCombatAbility* Ability = GetAbility(PendingDirective->AbilityId);
	PauseDefaultBehavior();
	Controller->StopMovement();
	if (!PendingDirective.IsSet() || !IsContextCurrent(PendingDirective.GetValue())) { return false; }
	ApproachController = Controller;
	ApproachPathFollowing = Following;
	ApproachStartedAt = FPlatformTime::Seconds();
	bApproachingTarget = true;
	FAIMoveRequest Move;
	Move.SetGoalActor(Hostile.Get());
	Move.SetUsePathfinding(true);
	Move.SetAllowPartialPath(false);
	Move.SetAcceptanceRadius(FMath::Max(50.0f, Ability->GetRange() - 40.0f));
	Move.SetReachTestIncludesAgentRadius(false);
	Move.SetReachTestIncludesGoalRadius(false);
	const FPathFollowingRequestResult Requested = Controller->MoveTo(Move);
	// MoveTo can synchronously notify other listeners and invalidate this context.
	if (!bApproachingTarget || !PendingDirective.IsSet() || Controller->GetPawn() != Companion)
	{
		if (Requested.MoveId.IsValid() && Following->GetCurrentRequestId() == Requested.MoveId)
		{
			Following->AbortMove(*this, FPathFollowingResultFlags::ForcedScript, Requested.MoveId);
		}
		Failure = TEXT("CONTEXT_STALE"); return false;
	}
	if (Requested.Code == EPathFollowingRequestResult::Failed)
	{
		Failure = TEXT("APPROACH_NO_PATH"); StopApproach(); return false;
	}
	if (Requested.Code == EPathFollowingRequestResult::AlreadyAtGoal)
	{
		StopApproach();
		return ActivatePendingAbility();
	}
	ApproachRequestId = Requested.MoveId;
	ApproachFinishedHandle = Following->OnRequestFinished.AddUObject(this, &UAesirCompanionCombatComponent::HandleApproachFinished);
	GetWorld()->GetTimerManager().SetTimer(ApproachTimer, this, &UAesirCompanionCombatComponent::UpdateApproach, 0.05f, true);
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat approach started: request=%s directive=%s target=%s move=%u remaining_ms=%.1f"),
		*PendingDirective->RequestId, *PendingDirective->DirectiveId, *GetNameSafe(Hostile.Get()),
		static_cast<uint32>(ApproachRequestId), (PendingDirective->ValidUntilSeconds - FPlatformTime::Seconds()) * 1000.0);
	return true;
}

void UAesirCompanionCombatComponent::UpdateApproach()
{
	if (!bApproachingTarget || !PendingDirective.IsSet()) { return; }
	const APawn* Pawn = Cast<APawn>(GetOwner());
	AAIController* Controller = ApproachController.Get();
	UPathFollowingComponent* Following = ApproachPathFollowing.Get();
	if (!Pawn || !Controller || Pawn->GetController() != Controller || !Following ||
		Following->GetCurrentRequestId() != ApproachRequestId)
	{
		FinishPendingDirective(TEXT("cancelled"), TEXT("APPROACH_REPLACED")); return;
	}
	FString Failure;
	if (!ValidateCapturedAbility(PendingDirective->AbilityId, Failure, false))
	{
		const FString Result = Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") :
			(Failure == TEXT("TARGET_UNAVAILABLE") || Failure == TEXT("CONTEXT_STALE") || Failure == TEXT("ENCOUNTER_NOT_ACTIVE") ? TEXT("cancelled") : TEXT("rejected"));
		FinishPendingDirective(Result, Failure); return;
	}
	if (FPlatformTime::Seconds() - ApproachStartedAt >= MaxApproachDuration)
	{
		FinishPendingDirective(TEXT("rejected"), TEXT("APPROACH_TIMEOUT")); return;
	}
	if (ValidateOwnerAndTarget(PendingDirective.GetValue(), Failure))
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Companion combat approach reached: request=%s directive=%s"),
			*PendingDirective->RequestId, *PendingDirective->DirectiveId);
		StopApproach();
		ActivatePendingAbility();
	}
}

void UAesirCompanionCombatComponent::HandleApproachFinished(FAIRequestID RequestId, const FPathFollowingResult& Result)
{
	if (!bApproachingTarget || !PendingDirective.IsSet() || RequestId != ApproachRequestId) { return; }
	const APawn* Pawn = Cast<APawn>(GetOwner());
	const UPathFollowingComponent* Following = ApproachPathFollowing.Get();
	if (!Pawn || !ApproachController.IsValid() || Pawn->GetController() != ApproachController.Get() || !Following ||
		(Following->GetCurrentRequestId().IsValid() && Following->GetCurrentRequestId() != ApproachRequestId))
	{
		FinishPendingDirective(TEXT("cancelled"), TEXT("APPROACH_REPLACED")); return;
	}
	if (FPlatformTime::Seconds() >= PendingDirective->ValidUntilSeconds)
	{
		FinishPendingDirective(TEXT("expired"), TEXT("DIRECTIVE_EXPIRED")); return;
	}
	if (FPlatformTime::Seconds() - ApproachStartedAt >= MaxApproachDuration)
	{
		FinishPendingDirective(TEXT("rejected"), TEXT("APPROACH_TIMEOUT")); return;
	}
	StopApproach();
	if (Result.Code == EPathFollowingResult::Success) { ActivatePendingAbility(); }
	else
	{
		const TCHAR* Reason = Result.Code == EPathFollowingResult::Aborted ? TEXT("APPROACH_REPLACED") :
			(Result.Code == EPathFollowingResult::Blocked ? TEXT("APPROACH_BLOCKED") :
				(Result.Code == EPathFollowingResult::OffPath ? TEXT("APPROACH_OFF_PATH") : TEXT("APPROACH_NO_PATH")));
		FinishPendingDirective(Result.Code == EPathFollowingResult::Aborted ? TEXT("cancelled") : TEXT("rejected"), Reason);
	}
}

void UAesirCompanionCombatComponent::StopApproach()
{
	if (UWorld* World = GetWorld()) { World->GetTimerManager().ClearTimer(ApproachTimer); }
	UPathFollowingComponent* Following = ApproachPathFollowing.Get();
	const FAIRequestID CapturedId = ApproachRequestId;
	if (Following) { Following->OnRequestFinished.Remove(ApproachFinishedHandle); }
	ApproachFinishedHandle.Reset();
	ApproachRequestId = FAIRequestID::InvalidRequest;
	ApproachController.Reset();
	ApproachPathFollowing.Reset();
	bApproachingTarget = false;
	if (Following && CapturedId.IsValid() && Following->GetCurrentRequestId() == CapturedId)
	{
		Following->AbortMove(*this, FPathFollowingResultFlags::ForcedScript, CapturedId);
	}
}

void UAesirCompanionCombatComponent::FinishPendingDirective(const FString& Result, const FString& Reason)
{
	if (!PendingDirective.IsSet()) { return; }
	const CompanionCombat::FDirective Directive = PendingDirective.GetValue();
	PendingDirective.Reset();
	ClearBehaviorTreeExecution();
	StopApproach();
	RestoreBehavior();
	Report(Directive, Result, Reason);
	OnPendingDirectiveChanged.Broadcast();
}

bool UAesirCompanionCombatComponent::BeginCapturedAbility(UAesirCompanionCombatAbility* Ability, FString& Failure)
{
	if (!Ability || !CanActivateCapturedAbility(Ability->GetServiceAbilityId(), Failure)) { return false; }
	UAbilitySystemComponent* ASC = GetASC();
	ASC->ApplyModToAttribute(UAesirCompanionAttributeSet::GetResourceAttribute(), EGameplayModOp::Additive, -Ability->GetResourceCost());
	Cooldowns.Add(Ability->GetServiceAbilityId(), GetWorld()->GetTimeSeconds() + Ability->GetCooldownSeconds());
	ActiveAbility = Ability;
	bAbilityStarted = true;
	PauseDefaultBehavior();
	if (APawn* Pawn = Cast<APawn>(GetOwner()))
	{
		if (AAIController* Controller = Cast<AAIController>(Pawn->GetController()))
		{
			Controller->StopMovement();
		}
	}
	// Movement completion listeners can synchronously cancel this GAS activation.
	if (!PendingDirective.IsSet() || ActiveAbility.Get() != Ability || !bAbilityStarted)
	{
		Failure = TEXT("CONTEXT_STALE"); return false;
	}
	if (UAesirCombatStateComponent* State = GetOwner()->FindComponentByClass<UAesirCombatStateComponent>())
	{
		PreviousCombatState = static_cast<uint8>(State->GetCombatState());
		bOwnsAttackState = State->SetCombatState(EAesirCombatState::Attacking);
	}
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat GAS started: request=%s directive=%s ability=%s target=%s"),
		*PendingDirective->RequestId, *PendingDirective->DirectiveId, *Ability->GetServiceAbilityId(), *GetNameSafe(Hostile.Get()));
	return true;
}

bool UAesirCompanionCombatComponent::ApplyCapturedDamage(UAesirCompanionCombatAbility* Ability, float Damage, FString& Failure)
{
	if (!PendingDirective.IsSet() || ActiveAbility.Get() != Ability || !ValidateOwnerAndTarget(PendingDirective.GetValue(), Failure)) { return false; }
	UAbilitySystemComponent* ASC = GetASC();
	UAbilitySystemComponent* TargetASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Hostile.Get());
	if (!ASC || !TargetASC || Damage <= 0.0f) { Failure = TEXT("DAMAGE_UNAVAILABLE"); return false; }
	const float Before = TargetASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute());
	FGameplayEffectContextHandle Context = ASC->MakeEffectContext();
	Context.AddSourceObject(GetOwner());
	const FGameplayEffectSpecHandle Spec = ASC->MakeOutgoingSpec(UAesirCompanionDamageEffect::StaticClass(), 1.0f, Context);
	if (!Spec.IsValid()) { Failure = TEXT("DAMAGE_SPEC_REJECTED"); return false; }
	Spec.Data->SetSetByCallerMagnitude(AesirGameplayTags::Data_Damage, Damage);
	const CompanionCombat::FDirective CapturedDirective = PendingDirective.GetValue();
	const TWeakObjectPtr<AActor> CapturedTarget = Hostile;
	bApplyingDamage = true;
	ASC->ApplyGameplayEffectSpecToTarget(*Spec.Data.Get(), TargetASC);
	bApplyingDamage = false;
	const float Applied = Before - TargetASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute());
	if (Applied <= 0.0f) { Failure = TEXT("DAMAGE_NOT_APPLIED"); }
	else
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Companion combat GAS hit: request=%s directive=%s ability=%s target=%s damage=%.1f"),
			*CapturedDirective.RequestId, *CapturedDirective.DirectiveId, *Ability->GetServiceAbilityId(), *GetNameSafe(CapturedTarget.Get()), Applied);
	}
	if (!DeferredResetReason.IsEmpty() || !DeferredBehaviorTreeAbortReason.IsEmpty())
	{
		const bool bResetContext = !DeferredResetReason.IsEmpty();
		const FString Reason = bResetContext ? MoveTemp(DeferredResetReason) : MoveTemp(DeferredBehaviorTreeAbortReason);
		DeferredResetReason.Empty();
		DeferredBehaviorTreeAbortReason.Empty();
		FinishCapturedAbility(Ability, Applied > 0.0f, false, Failure);
		if (bResetContext) { ResetCombatContext(Reason); }
	}
	return Applied > 0.0f;
}

void UAesirCompanionCombatComponent::FinishCapturedAbility(UAesirCompanionCombatAbility* Ability,
	bool bExecuted, bool bWasCancelled, const FString& Failure)
{
	if (!PendingDirective.IsSet() || (ActiveAbility.IsValid() && ActiveAbility.Get() != Ability)) { return; }
	const CompanionCombat::FDirective Directive = PendingDirective.GetValue();
	PendingDirective.Reset();
	ActiveAbility.Reset();
	bAbilityStarted = false;
	ClearBehaviorTreeExecution();
	RestoreBehavior();
	const FString Reason = bExecuted ? TEXT("GAS_DAMAGE_APPLIED") :
		(bWasCancelled ? (CancellationReason.IsEmpty() ? TEXT("GAS_CANCELLED") : CancellationReason) : Failure);
	const FString Result = bExecuted ? TEXT("executed") :
		(bWasCancelled ? TEXT("cancelled") : (Failure == TEXT("DIRECTIVE_EXPIRED") ? TEXT("expired") : TEXT("rejected")));
	Report(Directive, Result, Reason.IsEmpty() ? TEXT("GAS_EXECUTION_FAILED") : Reason);
	OnPendingDirectiveChanged.Broadcast();
	CancellationReason.Empty();
}

void UAesirCompanionCombatComponent::Report(const CompanionCombat::FDirective& Directive,
	const FString& Result, const FString& Reason)
{
	FRecord* Existing = Records.Find(Directive.DirectiveId);
	if (Existing && IsTerminalResult(Existing->Result)) { return; }
	if (!Existing) { Existing = &Records.Add(Directive.DirectiveId, FRecord{Directive, {}, {}}); }
	Existing->Result = Result;
	Existing->Reason = Reason;
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat execution: request=%s directive=%s ability=%s result=%s reason=%s"),
		*Directive.RequestId, *Directive.DirectiveId, *Directive.AbilityId, *Result, *Reason);
	OnExecutionReported.Broadcast(Directive, Result, Reason);
}

void UAesirCompanionCombatComponent::RestoreBehavior()
{
	const AAesirCompanionCharacter* Companion = Cast<AAesirCompanionCharacter>(GetOwner());
	const AAIController* Controller = Companion ? Cast<AAIController>(Companion->GetController()) : nullptr;
	const UAesirHealthComponent* Health = Companion ? Companion->FindComponentByClass<UAesirHealthComponent>() : nullptr;
	UWorld* World = GetWorld();
	bool bCanResume = World && !World->bIsTearingDown && Controller && Health && !Health->IsDead();
	if (const AAesirCombatPrototypeGameMode* Mode = World ? World->GetAuthGameMode<AAesirCombatPrototypeGameMode>() : nullptr;
		Mode && Mode->GetMatchResult() != EAesirMatchResult::None) { bCanResume = false; }
	if (World)
	{
		for (TActorIterator<AAesirLevelFlowDirector> It(World); It; ++It)
		{
			bCanResume &= It->GetFlowState() == EAesirLevelFlowState::Exploration || It->GetFlowState() == EAesirLevelFlowState::BossCombat;
		}
	}
	const UBehaviorTreeComponent* BehaviorTree = Cast<UBehaviorTreeComponent>(PausedBrain.Get());
	// A paused behavior tree deliberately reports IsRunning()==false.
	const bool bTreeStillStarted = !BehaviorTree || BehaviorTree->TreeHasBeenStarted();
	if (bOwnsBrainPause && bCanResume && bTreeStillStarted && PausedBrain.IsValid() &&
		Controller->GetBrainComponent() == PausedBrain.Get() && PausedBrain->IsPaused())
	{
		PausedBrain->ResumeLogic(TEXT("Scoped companion combat ability ended"));
	}
	bOwnsBrainPause = false;
	PausedBrain.Reset();
	if (bOwnsAttackState)
	{
		if (UAesirCombatStateComponent* State = GetOwner()->FindComponentByClass<UAesirCombatStateComponent>();
			State && State->GetCombatState() == EAesirCombatState::Attacking)
		{
			State->SetCombatState(static_cast<EAesirCombatState>(PreviousCombatState));
		}
	}
	bOwnsAttackState = false;
}

void UAesirCompanionCombatComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ResetCombatContext(TEXT("WORLD_ENDED"));
	Super::EndPlay(EndPlayReason);
}
