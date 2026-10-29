#pragma once

#include "CoreMinimal.h"
#include "BehaviorTree/BTTaskNode.h"
#include "AesirBTTask_ExecuteCompanionDirective.generated.h"

class UAesirCompanionCombatComponent;

/** Executes only the current validated directive; all GAS/scope/receipt rules remain in the executor. */
UCLASS()
class AESIRWARDEN_API UAesirBTTask_ExecuteCompanionDirective : public UBTTaskNode
{
	GENERATED_BODY()

public:
	UAesirBTTask_ExecuteCompanionDirective();
	virtual EBTNodeResult::Type ExecuteTask(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory) override;
	virtual FString GetStaticDescription() const override;

protected:
	virtual void TickTask(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory, float DeltaSeconds) override;
	virtual EBTNodeResult::Type AbortTask(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory) override;
	virtual void OnTaskFinished(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory, EBTNodeResult::Type TaskResult) override;

private:
	void ClearCapture();
	void AbortCapturedDirective(const TCHAR* Reason);
	bool ReadTerminalResult(EBTNodeResult::Type& OutResult) const;

	TWeakObjectPtr<UAesirCompanionCombatComponent> CapturedExecutor;
	FString CapturedDirectiveId;
	bool bOwnsExecution = false;
};
