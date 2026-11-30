#pragma once

#include "CoreMinimal.h"
#include "Services/Companion/CompanionCombatProtocol.h"

/** A receipt journal only. It never stores chat, credentials, suggestions or executable payloads. */
namespace CompanionRecovery
{
struct FOutboxItem
{
	CompanionScoped::FBinding Binding;
	CompanionCombat::FReceipt Receipt;
	FString LiveRequestId;
	// Empty means the authority was unavailable when captured. Never infer a later generation.
	FString SaveGeneration;
	FString ArchiveRequestId;
	int64 ExpectedStateVersion = -1;
	FDateTime CreatedAt;
};

/** Synchronous game-thread journal; changes become visible only after an atomic durable replacement. */
class AESIRWARDEN_API FReceiptOutbox
{
public:
	bool Open(const FString& Directory, const FString& Origin, const CompanionScoped::FBinding& Scope, FString& Error);
	void Close();
	bool Stage(const CompanionScoped::FBinding& Binding, const CompanionCombat::FReceipt& Receipt,
		const FString& LiveRequestId, const FString& SaveGeneration, FString& Error);
	bool Acknowledge(const CompanionScoped::FBinding& Binding, const CompanionCombat::FReceipt& Receipt, FString& Error);
	bool PrepareArchive(int32 Index, int64 StateVersion, FString& Error);
	/** Call only after a definitive STATE_VERSION_CONFLICT, never after an uncertain transport result. */
	bool ResetArchive(int32 Index, FString& Error);
	const TArray<FOutboxItem>& GetItems() const { return Items; }
	FString GetFilePath() const { return FilePath; }
	bool IsOpen() const { return bOpen; }

private:
	bool Commit(const TArray<FOutboxItem>& Candidate, FString& Error);
	FString FilePath;
	FString ServiceOrigin;
	FString LoadedFileHash;
	CompanionScoped::FBinding Partition;
	TArray<FOutboxItem> Items;
	bool bOpen = false;
};
}
