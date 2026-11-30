#include "AI/Companion/BehaviorTree/AesirBTTask_ExecuteCompanionDirective.h"

#include "AesirWarden.h"
#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "AIController.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "GameFramework/Pawn.h"

UAesirBTTask_ExecuteCompanionDirective::UAesirBTTask_ExecuteCompanionDirective()
{
	NodeName = TEXT("Execute Scoped Companion Directive");
	bCreateNodeInstance = true;
	bIgnoreRestartSelf = true;
	bNotifyTick = true;
	bNotifyTaskFinished = true;
}

EBTNodeResult::Type UAesirBTTask_ExecuteCompanionDirective::ExecuteTask(UBehaviorTreeComponent& OwnerComp, uint8*)
{
	// Instanced nodes can be reused after a prior finish. Never carry another execution's capture forward.
	ClearCapture();
	const AAIController* Controller = OwnerComp.GetAIOwner();
	APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
	UAesirCompanionCombatComponent* Executor = Pawn ? Pawn->FindComponentByClass<UAesirCompanionCombatComponent>() : nullptr;
	if (!IsValid(Executor) || !Executor->HasPendingCombatDirective()) { return EBTNodeResult::Failed; }
	const FString DirectiveId = Executor->GetPendingCombatDirectiveId();
	if (DirectiveId.IsEmpty()) { return EBTNodeResult::Failed; }
	CapturedExecutor = Executor;
	CapturedDirectiveId = DirectiveId;
	// Starting may synchronously report a terminal result or trigger a branch abort.
	bOwnsExecution = true;
	UE_LOG(LogAesirWarden, Display, TEXT("Companion BT task entered: directive=%s"), *DirectiveId);
	const bool bStarted = Executor->StartPendingDirectiveFromBehaviorTree(DirectiveId);
	if (CapturedExecutor.Get() != Executor || CapturedDirectiveId != DirectiveId) { return EBTNodeResult::Failed; }
	if (!bStarted) { bOwnsExecution = false; }
	EBTNodeResult::Type Terminal;
	if (ReadTerminalResult(Terminal)) { return Terminal; }
	if (!bStarted || !Executor->HasPendingCombatDirective() || Executor->GetPendingCombatDirectiveId() != DirectiveId)
	{
		return EBTNodeResult::Failed;
	}
	return EBTNodeResult::InProgress;
}

void UAesirBTTask_ExecuteCompanionDirective::TickTask(UBehaviorTreeComponent& OwnerComp, uint8*, float)
{
	UAesirCompanionCombatComponent* Executor = CapturedExecutor.Get();
	const AAIController* Controller = OwnerComp.GetAIOwner();
	if (!IsValid(Executor) || CapturedDirectiveId.IsEmpty() || !Controller || Controller->GetPawn() != Executor->GetOwner())
	{
		AbortCapturedDirective(TEXT("BT_OWNER_CHANGED"));
		FinishLatentTask(OwnerComp, EBTNodeResult::Failed);
		return;
	}
	EBTNodeResult::Type Terminal;
	if (ReadTerminalResult(Terminal))
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Companion BT task finished: directive=%s result=%s"),
			*CapturedDirectiveId, Terminal == EBTNodeResult::Succeeded ? TEXT("executed") : TEXT("not_executed"));
		const FString ReplacementId = Executor->HasPendingCombatDirective() &&
			Executor->GetPendingCombatDirectiveId() != CapturedDirectiveId
			? Executor->GetPendingCombatDirectiveId() : FString();
		const UBehaviorTree* RunningRoot = OwnerComp.GetRootTree();
		ClearCapture();
		FinishLatentTask(OwnerComp, Terminal);
		// A cancel and replacement can publish false/true before this old task
		// finishes. Its real failure must still be reported, but the selector's
		// usual continuation would enter fallback without another key change.
		// Queue one root search for that captured replacement; this mode does not
		// stop/reinitialize the tree or start the new directive outside BT.
		if (!ReplacementId.IsEmpty() && IsValid(Executor) && Executor->IsBehaviorTreeRoutingEnabled() &&
			Executor->GetPendingCombatDirectiveId() == ReplacementId && OwnerComp.IsRunning() &&
			!OwnerComp.IsPaused() && OwnerComp.GetRootTree() == RunningRoot)
		{
			UE_LOG(LogAesirWarden, Display, TEXT("Companion BT replacement rescheduled: directive=%s"), *ReplacementId);
			OwnerComp.RestartTree(EBTRestartMode::ForceReevaluateRootNode);
		}
		return;
	}
	if (!Executor->HasPendingCombatDirective() || Executor->GetPendingCombatDirectiveId() != CapturedDirectiveId)
	{
		AbortCapturedDirective(TEXT("BT_CONTEXT_CHANGED"));
		FinishLatentTask(OwnerComp, EBTNodeResult::Failed);
	}
}

EBTNodeResult::Type UAesirBTTask_ExecuteCompanionDirective::AbortTask(UBehaviorTreeComponent&, uint8*)
{
	AbortCapturedDirective(TEXT("BT_TASK_ABORTED"));
	return EBTNodeResult::Aborted;
}

void UAesirBTTask_ExecuteCompanionDirective::OnTaskFinished(
	UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory, EBTNodeResult::Type TaskResult)
{
	// Explicit tree stops can skip the usual latent completion. Only our captured identity may be cancelled.
	AbortCapturedDirective(TEXT("BT_TASK_FINISHED"));
	Super::OnTaskFinished(OwnerComp, NodeMemory, TaskResult);
}

bool UAesirBTTask_ExecuteCompanionDirective::ReadTerminalResult(EBTNodeResult::Type& OutResult) const
{
	const UAesirCompanionCombatComponent* Executor = CapturedExecutor.Get();
	FString Result;
	if (!Executor || CapturedDirectiveId.IsEmpty() || !Executor->GetCombatDirectiveResult(CapturedDirectiveId, Result) ||
		Result == TEXT("accepted")) { return false; }
	OutResult = Result == TEXT("executed") ? EBTNodeResult::Succeeded : EBTNodeResult::Failed;
	return true;
}

void UAesirBTTask_ExecuteCompanionDirective::ClearCapture()
{
	CapturedExecutor.Reset();
	CapturedDirectiveId.Reset();
	bOwnsExecution = false;
}

void UAesirBTTask_ExecuteCompanionDirective::AbortCapturedDirective(const TCHAR* Reason)
{
	UAesirCompanionCombatComponent* Executor = CapturedExecutor.Get();
	const FString DirectiveId = CapturedDirectiveId;
	const bool bShouldAbort = bOwnsExecution;
	// Cancel can synchronously update the blackboard and finish this task again.
	ClearCapture();
	if (bShouldAbort && IsValid(Executor) && !DirectiveId.IsEmpty())
	{
		Executor->AbortBehaviorTreeDirective(DirectiveId, Reason);
	}
}

FString UAesirBTTask_ExecuteCompanionDirective::GetStaticDescription() const
{
	return TEXT("Consume the current scoped combat directive, wait for its actual execution result, and cancel only that directive when aborted.");
}
