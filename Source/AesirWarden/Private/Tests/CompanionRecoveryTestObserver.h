#pragma once

#include "CoreMinimal.h"
#include "Services/Companion/CompanionCombatProtocol.h"
#include "UObject/Object.h"
#include "CompanionRecoveryTestObserver.generated.h"

class UCompanionRecoverySubsystem;

/** Exercises synchronous product status listeners during isolated recovery lifecycle tests. */
UCLASS(Transient)
class UAesirCompanionRecoveryTestObserver : public UObject
{
	GENERATED_BODY()

public:
	TWeakObjectPtr<UCompanionRecoverySubsystem> Recovery;
	CompanionScoped::FBinding Binding;
	CompanionCombat::FReceipt Receipt;
	FString Origin;
	bool bAcknowledge = false;
	bool bHandled = false;
	int32 HandledCount = 0;

	UFUNCTION()
	void HandleStatus();
};
