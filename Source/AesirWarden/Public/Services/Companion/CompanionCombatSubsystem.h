#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "HttpFwd.h"
#include "Services/Companion/CompanionChatSubsystem.h"
#include "Services/Companion/CompanionCombatProtocol.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "CompanionCombatSubsystem.generated.h"

class AAesirCompanionCharacter;
class UAesirCompanionCombatComponent;

DECLARE_MULTICAST_DELEGATE_OneParam(FOnCompanionEncounterBindingChanged, const CompanionScoped::FBinding&);
DECLARE_MULTICAST_DELEGATE(FOnCompanionEncounterClosed);

/** Combat owns only an encounter lease; the chat subsystem remains the save/run owner. */
UCLASS()
class AESIRWARDEN_API UCompanionCombatSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	bool BeginCombatEncounter(const CompanionScoped::FBinding& ExistingBinding, const FString& BaseUrl,
		AAesirCompanionCharacter* Companion, AActor* PrimaryHostile);

	UFUNCTION(BlueprintCallable, Category = "Aesir|Companion Combat")
	void EndCombatEncounter();

	/** Invalidates execution immediately; detached best-effort feedback never delays travel or a new save. */
	void AbortCombatEncounter(const FString& Reason = TEXT("CONTEXT_INVALIDATED"));

	UFUNCTION(BlueprintCallable, Category = "Aesir|Companion Combat")
	bool SendCombatMessage(const FString& Text);

	/** Retries the exact pending control/request/receipt, never a new logical operation. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Companion Combat")
	bool RetryLastCombatRequest();

	UFUNCTION(BlueprintCallable, Category = "Aesir|Companion Combat")
	void CancelPendingRequests();

	UFUNCTION(BlueprintPure, Category = "Aesir|Companion Combat")
	bool IsEncounterActive() const { return bHasLease; }

	UPROPERTY(BlueprintAssignable, Category = "Aesir|Companion Combat")
	FOnCompanionChatReply OnReplyReceived;

	UPROPERTY(BlueprintAssignable, Category = "Aesir|Companion Combat")
	FOnCompanionChatError OnRequestFailed;

	FOnCompanionEncounterBindingChanged OnEncounterBindingChanged;
	FOnCompanionEncounterClosed OnEncounterClosed;

private:
	friend class FCompanionCombatTransportTest;
	friend class FCompanionChatInputTest;
	friend class UCompanionChatSubsystem;

	struct FStep
	{
		FString RequestId;
		FString Text;
		FString SnapshotId;
		TSharedPtr<FJsonObject> WorldContext;
		CompanionScoped::FBinding Binding;
		double CapturedAt = 0.0;
		double FirstSentAt = 0.0;
		int64 Generation = 0;
		bool bPlayerCommand = false;
		bool bRejectedBeforeTransport = false;
	};
	struct FControl
	{
		CompanionScoped::FBinding Previous;
		FString RequestId;
		FString ExpectedEncounterId;
		double FirstSentAt = 0.0;
	};
	struct FExecutionState
	{
		CompanionCombat::FDirective Directive;
		CompanionCombat::EReceiptResult LastResult = CompanionCombat::EReceiptResult::Accepted;
		int64 Sequence = 0;
		bool bHasResult = false;
	};
	struct FPendingReceipt
	{
		CompanionScoped::FBinding Binding;
		CompanionCombat::FReceipt Receipt;
		FString HttpRequestId;
	};

	bool TickCombat(float DeltaTime);
	bool IsLocalContextUsable() const;
	bool BuildWorldContext(TSharedRef<FJsonObject>& OutWorld, FString& OutSnapshotId) const;
	FHttpRequestPtr MakeRequest(const FString& Path, const TSharedPtr<FJsonObject>& Body) const;
	bool ReadResponse(FHttpResponsePtr Response, bool bSucceeded, TSharedPtr<FJsonObject>& OutRoot, FString& Error) const;
	bool SendControl();
	void PumpSteps();
	void SendStep(TSharedPtr<FStep> Step);
	void CompleteStep(const TSharedPtr<FStep>& Step);
	void SendCancellation(const TSharedPtr<FStep>& Step, const FString& Reason);
	void CancelPendingWithReason(const FString& Reason);
	void HandleExecutionReported(const CompanionCombat::FDirective& Directive, const FString& Result, const FString& Reason);
	bool StageExecution(const CompanionCombat::FDirective& Directive, CompanionCombat::EReceiptResult Result, const FString& Reason);
	void PumpReceipts();
	void CompleteEndWhenReady();
	void AbortCombatEncounter(const FString& Reason, FHttpRequestPtr RunEndRequest);
	void CloseLocal();
	void HandleWorldBeginTearDown(UWorld* World);
	void ReportFailure(const FString& Error);

	CompanionScoped::FBinding Binding;
	FString ServiceBaseUrl;
	FString BearerToken;
	TWeakObjectPtr<AAesirCompanionCharacter> CompanionActor;
	TWeakObjectPtr<AActor> HostileActor;
	TWeakObjectPtr<UAesirCompanionCombatComponent> CombatComponent;
	TWeakObjectPtr<UWorld> SessionWorld;
	TSharedPtr<FControl> PendingControl;
	TArray<TSharedPtr<FStep>> PendingSteps;
	TSharedPtr<FStep> ActiveStep;
	TSharedPtr<FStep> UncertainStep;
	TMap<FString, FExecutionState> Executions;
	TArray<TSharedPtr<FPendingReceipt>> PendingReceipts;
	FHttpRequestPtr ControlRequest;
	FHttpRequestPtr StepRequest;
	FHttpRequestPtr ReceiptRequest;
	FDelegateHandle ExecutionDelegateHandle;
	FDelegateHandle WorldTearDownHandle;
	FTSTicker::FDelegateHandle TickerHandle;
	int64 SessionGeneration = 0;
	int64 ContextGeneration = 0;
	double NextHeartbeatAt = 0.0;
	double EndingDeadlineAt = 0.0;
	bool bHasLease = false;
	bool bBeginning = false;
	bool bEnding = false;
	bool bAborting = false;
	bool bControlUncertain = false;
	bool bReceiptBlocked = false;
	bool bDeinitializing = false;
};
