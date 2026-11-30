#pragma once

#include "CoreMinimal.h"
#include "AITypes.h"
#include "Components/ActorComponent.h"
#include "GameplayAbilitySpecHandle.h"
#include "TimerManager.h"
#include "Services/Companion/CompanionCombatProtocol.h"
#include "AesirCompanionCombatComponent.generated.h"

class UAbilitySystemComponent;
class UGameplayAbility;
class UBrainComponent;
class UAesirCompanionCombatAbility;
class UAesirCombatStateComponent;
class AAIController;
class UPathFollowingComponent;
struct FPathFollowingResult;

DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnCompanionCombatExecution,
	const CompanionCombat::FDirective&, const FString&, const FString&);
DECLARE_MULTICAST_DELEGATE(FOnCompanionCombatPendingChanged);

/** Authoritative, bounded execution boundary for scoped companion combat directives. */
UCLASS(ClassGroup=(Aesir), meta=(BlueprintSpawnableComponent))
class AESIRWARDEN_API UAesirCompanionCombatComponent : public UActorComponent
{
	GENERATED_BODY()
public:
	UAesirCompanionCombatComponent();
	void InitializeAbilities();
	void SetCombatContext(const CompanionScoped::FBinding& Binding, AActor* PrimaryHostile, int64 LocalGeneration = 0);
	void ConfigureEncounter(const CompanionScoped::FBinding& Binding, AActor* PrimaryHostile, int64 LocalGeneration)
	{
		SetCombatContext(Binding, PrimaryHostile, LocalGeneration);
	}
	void ResetCombatContext(const FString& Reason = TEXT("CONTEXT_ENDED"));
	void EndEncounter(const FString& Reason = TEXT("ENCOUNTER_ENDED")) { ResetCombatContext(Reason); }
	bool ExecuteDirective(const CompanionCombat::FDirective& Directive);
	TMap<FString, FString> GetAbilityActionCatalog() const;
	TMap<FString, FString> GetAbilityStates() const;
	float GetResourcePercent() const;
	bool IsExecutingCombatAbility() const { return bAbilityStarted; }
	bool IsApproachingTarget() const { return bApproachingTarget; }
	FOnCompanionCombatExecution OnExecutionReported;
	FOnCompanionCombatPendingChanged OnPendingDirectiveChanged;
	void SetBehaviorTreeRoutingEnabled(bool bEnabled);
	bool IsBehaviorTreeRoutingEnabled() const { return bBehaviorTreeRoutingEnabled; }
	bool HasPendingCombatDirective() const { return PendingDirective.IsSet(); }
	FString GetPendingCombatDirectiveId() const { return PendingDirective.IsSet() ? PendingDirective->DirectiveId : FString(); }
	AActor* GetCombatTarget() const { return Hostile.Get(); }
	bool StartPendingDirectiveFromBehaviorTree(const FString& DirectiveId);
	void AbortBehaviorTreeDirective(const FString& DirectiveId, const FString& Reason);
	bool GetCombatDirectiveResult(const FString& DirectiveId, FString& OutResult) const;

	// Called by the native GAS abilities, never by a remote payload or Blueprint event.
	bool CanActivateCapturedAbility(const FString& AbilityId, FString& Failure) const;
	bool BeginCapturedAbility(UAesirCompanionCombatAbility* Ability, FString& Failure);
	bool ApplyCapturedDamage(UAesirCompanionCombatAbility* Ability, float Damage, FString& Failure);
	void FinishCapturedAbility(UAesirCompanionCombatAbility* Ability, bool bExecuted, bool bWasCancelled, const FString& Failure);

protected:
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	friend class FCompanionCombatApproachTest;
	friend class FCompanionCombatBehaviorTreeTest;
	struct FRecord
	{
		CompanionCombat::FDirective Directive;
		FString Result;
		FString Reason;
	};
	UAbilitySystemComponent* GetASC() const;
	const UAesirCompanionCombatAbility* GetAbility(const FString& AbilityId) const;
	bool IsContextCurrent(const CompanionCombat::FDirective& Directive) const;
	bool ValidateOwnerAndTarget(const CompanionCombat::FDirective& Directive, FString& Failure, bool bRequireReach = true) const;
	bool ValidateCapturedAbility(const FString& AbilityId, FString& Failure, bool bRequireReach) const;
	bool ActivatePendingAbility();
	bool StartPendingExecution();
	void UpdateQueuedDirective();
	void ClearBehaviorTreeExecution();
	bool BeginApproach(FString& Failure);
	void UpdateApproach();
	void HandleApproachFinished(FAIRequestID RequestId, const FPathFollowingResult& Result);
	void StopApproach();
	void FinishPendingDirective(const FString& Result, const FString& Reason);
	void PauseDefaultBehavior();
	void Report(const CompanionCombat::FDirective& Directive, const FString& Result, const FString& Reason);
	void RestoreBehavior();
	static bool SameDirective(const CompanionCombat::FDirective& Left, const CompanionCombat::FDirective& Right);

	CompanionScoped::FBinding CurrentBinding;
	TWeakObjectPtr<AActor> Hostile;
	int64 Generation = 0;
	bool bHasContext = false;
	bool bResetting = false;
	bool bAbilityStarted = false;
	bool bApplyingDamage = false;
	FString DeferredResetReason;
	FString DeferredBehaviorTreeAbortReason;
	bool bBehaviorTreeRoutingEnabled = false;
	bool bWaitingForBehaviorTree = false;
	bool bBehaviorTreeExecution = false;
	FTimerHandle QueuedDirectiveTimer;
	TOptional<CompanionCombat::FDirective> PendingDirective;
	TWeakObjectPtr<UAesirCompanionCombatAbility> ActiveAbility;
	TMap<FString, FGameplayAbilitySpecHandle> AbilityHandles;
	TMap<FString, double> Cooldowns;
	TMap<FString, FRecord> Records;
	TWeakObjectPtr<UBrainComponent> PausedBrain;
	bool bOwnsBrainPause = false;
	bool bOwnsAttackState = false;
	uint8 PreviousCombatState = 0;
	FString CancellationReason;
	TWeakObjectPtr<AAIController> ApproachController;
	TWeakObjectPtr<UPathFollowingComponent> ApproachPathFollowing;
	FAIRequestID ApproachRequestId = FAIRequestID::InvalidRequest;
	FDelegateHandle ApproachFinishedHandle;
	FTimerHandle ApproachTimer;
	double ApproachStartedAt = 0.0;
	bool bApproachingTarget = false;
	UPROPERTY(EditDefaultsOnly, Category = "Aesir|Companion|Combat", meta = (ClampMin = "0.1", Units = "s"))
	float MaxApproachDuration = 4.0f;
};
