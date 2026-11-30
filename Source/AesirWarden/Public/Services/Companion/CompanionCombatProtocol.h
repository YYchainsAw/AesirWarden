#pragma once

#include "CoreMinimal.h"
#include "Services/Companion/CompanionScopedProtocol.h"

class FJsonObject;
struct FCompanionChatReply;

/** Pure scoped combat wire helpers. They never start abilities or perform HTTP. */
namespace CompanionCombat
{
enum class EReceiptResult : uint8 { Accepted, Executed, Rejected, Expired, Cancelled };

struct FDirective
{
	CompanionScoped::FBinding Binding;
	FString RequestId;
	FString SnapshotId;
	FString DirectiveId;
	FString AgentId;
	FString Domain;
	FString ActionType;
	FString AbilityId;
	FString TargetId;
	FString Source;
	FString PolicyRevision;
	int32 Priority = 0;
	double ValidUntilSeconds = 0.0;
	int64 ContextGeneration = 0;
};

struct FReceipt
{
	FString DirectiveId;
	FString RequestId;
	FString AbilityId;
	FString ReasonCode;
	FString PolicyRevision;
	// Captured once and copied on retry; never regenerate a receipt's semantics.
	FString ReportedAt = FDateTime::UtcNow().ToIso8601();
	EReceiptResult Result = EReceiptResult::Accepted;
	int64 Sequence = 0;
};

const TCHAR* ReceiptResultName(EReceiptResult Result);
bool IsTerminal(EReceiptResult Result);
bool CanTransition(EReceiptResult Previous, EReceiptResult Next);

/** SupportedAbilityActions maps a real, advertised ability ID to its published wire action. */
bool ValidateAgentResponse(
	const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Binding,
	const FString& RequestId, const FString& SnapshotId, double FirstSentAt, double Now,
	const TMap<FString, FString>& SupportedAbilityActions, FCompanionChatReply& OutReply,
	FDirective& OutDirective, bool& bOutHasDirective, FString& Error,
	bool bAllowExpiredDirective = false);

/** Empty NewEncounterId ends the binding's current encounter; nonempty begins a new one. */
TSharedRef<FJsonObject> BuildEncounterBody(
	const CompanionScoped::FBinding& Binding, const FString& HttpRequestId, const FString& NewEncounterId);
bool ParseEncounterControl(
	const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& PreviousBinding,
	const FString& HttpRequestId, const FString& ExpectedEncounterId,
	CompanionScoped::FBinding& OutBinding, FString& Error);

TSharedRef<FJsonObject> BuildExecutionBody(
	const CompanionScoped::FBinding& Binding, const FString& HttpRequestId, const FReceipt& Receipt);
bool ValidateExecutionResponse(
	const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Binding,
	const FString& HttpRequestId, int32 ExpectedStored, FString& Error);
}
