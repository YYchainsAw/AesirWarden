#pragma once

#include "CoreMinimal.h"
#include "Services/Companion/CompanionCombatProtocol.h"

class FJsonObject;

/** Read-only recovery facts and receipt archives. These helpers never produce gameplay directives. */
namespace CompanionRecovery
{
struct FState
{
	FString SaveGeneration;
	FString MemoryEpoch;
	FString ServiceInstanceId;
	int64 StateVersion = 0;
};

/** Parse recovery/state for a freshly discovered binding; retain metadata only. */
bool ParseState(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Expected,
	FState& Out, FString& Error);

/** Archive one already captured UE receipt with its original association and timestamp. */
TSharedRef<FJsonObject> BuildReceiptArchive(const CompanionScoped::FBinding& Origin,
	const CompanionCombat::FReceipt& Receipt, const FString& HttpRequestId,
	const FString& SaveGeneration, int64 ExpectedStateVersion);

/** A stored response may be replayed from a prior service instance. Scope/request/run must still match. */
bool ParseReceiptArchive(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Origin,
	const FString& HttpRequestId, int64& OutStateVersion, bool& bOutDuplicate, FString& Error);

/** Validate a historical issued identity before archiving a local receipt; this is not an acknowledgement. */
bool ValidateHistoricalDirective(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Origin,
	const CompanionCombat::FReceipt& Receipt, FString& Error);
}
