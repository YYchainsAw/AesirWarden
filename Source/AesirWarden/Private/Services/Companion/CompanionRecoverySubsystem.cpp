#include "Services/Companion/CompanionRecoverySubsystem.h"

#include "AesirWarden.h"
#include "Dom/JsonObject.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
FString QueryScope(const CompanionScoped::FBinding& Binding)
{
	return FString::Printf(TEXT("save_id=%s&companion_id=%s"),
		*FGenericPlatformHttp::UrlEncode(Binding.SaveId), *FGenericPlatformHttp::UrlEncode(Binding.CompanionId));
}
FString EncounterKey(const CompanionScoped::FBinding& Binding)
{
	return Binding.RunId + TEXT("/") + Binding.EncounterId;
}
}

void UCompanionRecoverySubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	GConfig->GetBool(TEXT("Aesir.Companion"), TEXT("RecoveryEnabled"), bEnabled, GGameIni);
	StorageRoot = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Companion/Recovery/Outbox"));
	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateUObject(this, &UCompanionRecoverySubsystem::TickRecovery), 0.25f);
}

void UCompanionRecoverySubsystem::Deinitialize()
{
	SuspendSession();
	FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
	Super::Deinitialize();
}

bool UCompanionRecoverySubsystem::SameScope(const CompanionScoped::FBinding& A, const CompanionScoped::FBinding& B)
{
	return A.GameId == B.GameId && A.PlayerId == B.PlayerId && A.SaveId == B.SaveId && A.CompanionId == B.CompanionId;
}

FString UCompanionRecoverySubsystem::ItemKey(const CompanionRecovery::FOutboxItem& Item)
{
	return EncounterKey(Item.Binding) + TEXT("/") + Item.Receipt.DirectiveId + TEXT("/") + LexToString(Item.Receipt.Sequence);
}

void UCompanionRecoverySubsystem::CancelTransport()
{
	if (ActiveRequest.IsValid())
	{
		ActiveRequest->OnProcessRequestComplete().Unbind();
		ActiveRequest->CancelRequest();
		ActiveRequest.Reset();
	}
}

void UCompanionRecoverySubsystem::SuspendSession()
{
	ResetSession();
	PublishStatus();
}

void UCompanionRecoverySubsystem::ResetSession()
{
	++ContextGeneration;
	CancelTransport();
	CurrentBinding = CompanionScoped::FBinding();
	ServiceOrigin.Empty();
	State = CompanionRecovery::FState();
	bSessionActive = false;
	bHasState = false;
	bUnavailable = false;
	bStorageFailure = false;
	bCaptureFailure = false;
	Failures = 0;
	NextAttemptAt = 0.0;
	LastErrorCode.Empty();
	CaptureSaveGeneration.Empty();
	BearerToken.Empty();
	// Every mutation was persisted before it became visible. No shutdown network wait.
	Outbox.Close();
	VerifiedDirectives.Empty();
	HeldItems.Empty();
	ReleasedEncounters.Empty();
}

void UCompanionRecoverySubsystem::ObserveBinding(const CompanionScoped::FBinding& Binding, const FString& Origin)
{
	if (!bEnabled) { return; }
	FString NormalizedOrigin = Origin;
	NormalizedOrigin.RemoveFromEnd(TEXT("/"));
	const bool bSamePartition = bSessionActive && SameScope(CurrentBinding, Binding) && ServiceOrigin == NormalizedOrigin;
	if (bSamePartition && CurrentBinding.ServiceInstanceId == Binding.ServiceInstanceId)
	{
		CurrentBinding = Binding;
		return;
	}
	ResetSession();
	CurrentBinding = Binding;
	ServiceOrigin = NormalizedOrigin;
	BearerToken = FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_NPC_BEARER_TOKEN"));
	FString Error;
	if (StorageRoot.IsEmpty() || !Outbox.Open(StorageRoot, ServiceOrigin, Binding, Error))
	{
		bStorageFailure = true;
		LastErrorCode = TEXT("OUTBOX_OPEN_FAILED");
		PublishStatus();
		return;
	}
	bSessionActive = true;
	const int64 Generation = ContextGeneration;
	PublishStatus();
	if (Generation == ContextGeneration) { FetchState(); }
}

bool UCompanionRecoverySubsystem::CaptureExecution(const CompanionScoped::FBinding& Binding, const FString& Origin,
	const CompanionCombat::FReceipt& Receipt, const FString& LiveRequestId)
{
	if (!bEnabled) { return true; }
	FString NormalizedOrigin = Origin;
	NormalizedOrigin.RemoveFromEnd(TEXT("/"));
	if (!bSessionActive || !SameScope(CurrentBinding, Binding) || NormalizedOrigin != ServiceOrigin || !Outbox.IsOpen())
	{
		bStorageFailure = true;
		LastErrorCode = TEXT("OUTBOX_CONTEXT_UNAVAILABLE");
		PublishStatus();
		return false;
	}
	// Never attach a new generation to an old/unresolved item after a reset or restart.
	const FString Generation = Binding.ServiceInstanceId == CurrentBinding.ServiceInstanceId &&
		Binding.MemoryEpoch == CurrentBinding.MemoryEpoch ? CaptureSaveGeneration : FString();
	FString Error;
	if (!Outbox.Stage(Binding, Receipt, LiveRequestId, Generation, Error))
	{
		// Capacity rejection must leave recovery of the existing items running.
		bCaptureFailure = true;
		bStorageFailure = Error != TEXT("OUTBOX_FULL");
		LastErrorCode = Error == TEXT("OUTBOX_FULL") ? TEXT("OUTBOX_FULL") : TEXT("OUTBOX_WRITE_FAILED");
		PublishStatus();
		return false;
	}
	PublishStatus();
	return true;
}

void UCompanionRecoverySubsystem::ConfirmExecution(const CompanionScoped::FBinding& Binding, const FString& Origin,
	const CompanionCombat::FReceipt& Receipt)
{
	FString NormalizedOrigin = Origin;
	NormalizedOrigin.RemoveFromEnd(TEXT("/"));
	if (!bSessionActive || !SameScope(CurrentBinding, Binding) || ServiceOrigin != NormalizedOrigin) { return; }
	FString Error;
	if (!Outbox.Acknowledge(Binding, Receipt, Error))
	{
		bStorageFailure = true;
		LastErrorCode = TEXT("OUTBOX_ACK_WRITE_FAILED");
	}
	PublishStatus();
}

void UCompanionRecoverySubsystem::ReleaseEncounter(const CompanionScoped::FBinding& Binding)
{
	if (bSessionActive && SameScope(CurrentBinding, Binding)) { ReleasedEncounters.Add(EncounterKey(Binding)); }
}

FString UCompanionRecoverySubsystem::GetStatusMessage() const
{
	if (bStorageFailure) { return TEXT("队友执行记录未能保存或更新，请检查本机存储；未确认记录不会标为已同步。"); }
	if (bCaptureFailure) { return TEXT("部分队友执行记录尚未保存；已有记录会继续同步，未保存记录不会标为已同步。"); }
	const int32 Pending = GetPendingReceiptCount();
	if (bUnavailable)
	{
		return Pending > 0 ? FString::Printf(TEXT("队友离线恢复尚未启用，已保留 %d 条待确认记录。"), Pending) : TEXT("队友离线恢复尚未启用，当前对话仍可使用。");
	}
	if (Pending > 0)
	{
		return HeldItems.Num() > 0 ?
			FString::Printf(TEXT("还有 %d 条执行记录待确认；部分记录需要核对，原记录已保留。"), Pending) :
			FString::Printf(TEXT("还有 %d 条执行记录待确认。"), Pending);
	}
	return FString();
}

void UCompanionRecoverySubsystem::PublishStatus()
{
	const FString Message = GetStatusMessage();
	if (LastPublishedCount == GetPendingReceiptCount() && LastPublishedStatus == Message && LastPublishedCode == LastErrorCode) { return; }
	LastPublishedCount = GetPendingReceiptCount();
	LastPublishedStatus = Message;
	LastPublishedCode = LastErrorCode;
	UE_LOG(LogAesirWarden, Display, TEXT("Companion recovery status: pending=%d ready=%d code=%s"),
		LastPublishedCount, bHasState ? 1 : 0, LastErrorCode.IsEmpty() ? TEXT("NONE") : *LastErrorCode);
	OnStatusChanged.Broadcast();
}

void UCompanionRecoverySubsystem::RetrySynchronization()
{
	if (!bEnabled) { return; }
	if (!bSessionActive)
	{
		if (bStorageFailure && !ServiceOrigin.IsEmpty())
		{
			const CompanionScoped::FBinding Binding = CurrentBinding;
			const FString Origin = ServiceOrigin;
			ObserveBinding(Binding, Origin);
		}
		return;
	}
	if (bStorageFailure)
	{
		CompanionRecovery::FReceiptOutbox Reopened;
		FString Error;
		if (!Reopened.Open(StorageRoot, ServiceOrigin, CurrentBinding, Error))
		{
			Failed(TEXT("OUTBOX_REOPEN_FAILED"));
			return;
		}
		Outbox = MoveTemp(Reopened);
		bStorageFailure = false;
	}
	bUnavailable = false;
	HeldItems.Empty();
	Failures = 0;
	NextAttemptAt = 0.0;
	if (!ActiveRequest.IsValid()) { FetchState(); }
}

FHttpRequestPtr UCompanionRecoverySubsystem::MakeRequest(const FString& Path, const TSharedPtr<FJsonObject>& Body) const
{
	FHttpRequestPtr Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(ServiceOrigin + TEXT("/v1/scoped") + Path);
	Request->SetVerb(Body.IsValid() ? TEXT("POST") : TEXT("GET"));
	Request->SetTimeout(8.0f);
	Request->SetHeader(TEXT("Accept"), TEXT("application/json"));
	if (!BearerToken.IsEmpty()) { Request->SetHeader(TEXT("Authorization"), TEXT("Bearer ") + BearerToken); }
	if (Body.IsValid())
	{
		FString Json;
		FJsonSerializer::Serialize(Body.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
		Request->SetHeader(TEXT("Content-Type"), TEXT("application/json; charset=utf-8"));
		Request->SetContentAsString(Json);
	}
	return Request;
}

bool UCompanionRecoverySubsystem::ReadResponse(FHttpResponsePtr Response, bool bSucceeded,
	TSharedPtr<FJsonObject>& Root, FString& Code) const
{
	Code = TEXT("TRANSPORT_UNCONFIRMED");
	if (!bSucceeded || !Response.IsValid()) { return false; }
	const FString Body = Response->GetContentAsString();
	if (Body.Len() > 1024 * 1024 || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Body), Root) || !Root.IsValid())
	{
		Code = TEXT("INVALID_RECOVERY_RESPONSE");
		return false;
	}
	if (Response->GetResponseCode() >= 200 && Response->GetResponseCode() < 300) { Code.Empty(); return true; }
	Code = FString::Printf(TEXT("HTTP_%d"), Response->GetResponseCode());
	const TSharedPtr<FJsonObject>* Detail = nullptr;
	FString Candidate;
	if (Root->TryGetObjectField(TEXT("detail"), Detail) && (*Detail)->TryGetStringField(TEXT("code"), Candidate) && !Candidate.IsEmpty() && Candidate.Len() <= 80)
	{
		bool bSafe = true;
		for (TCHAR C : Candidate) { bSafe &= (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '_'; }
		if (bSafe) { Code = Candidate; }
	}
	return false;
}

void UCompanionRecoverySubsystem::Failed(const FString& Code, bool bPermanent)
{
	LastErrorCode = Code;
	Failures = FMath::Min(Failures + 1, 6);
	NextAttemptAt = FPlatformTime::Seconds() + FMath::Min(60.0, FMath::Pow(2.0, static_cast<double>(Failures)));
	if (bPermanent) { bUnavailable = true; }
	PublishStatus();
}

void UCompanionRecoverySubsystem::FetchState()
{
	if (!bSessionActive || ActiveRequest.IsValid() || bUnavailable || bStorageFailure) { return; }
	const int64 Generation = ContextGeneration;
	const CompanionScoped::FBinding Expected = CurrentBinding;
	ActiveRequest = MakeRequest(TEXT("/recovery/state?") + QueryScope(Expected));
	ActiveRequest->OnProcessRequestComplete().BindWeakLambda(this,
		[this, Generation, Expected](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (Generation != ContextGeneration || !bSessionActive) { return; }
			ActiveRequest.Reset();
			TSharedPtr<FJsonObject> Root;
			FString Code;
			CompanionRecovery::FState Parsed;
			if (!ReadResponse(Response, bSucceeded, Root, Code))
			{
				Failed(Code, Code == TEXT("RECOVERY_UNAVAILABLE") || Code == TEXT("PERSISTENCE_REQUIRED") ||
					(Response.IsValid() && (Response->GetResponseCode() == 401 || Response->GetResponseCode() == 403)));
				return;
			}
			if (!CompanionRecovery::ParseState(Root, Expected, Parsed, Code)) { Failed(TEXT("RECOVERY_STATE_MISMATCH"), true); return; }
			if (bHasState && State.SaveGeneration == Parsed.SaveGeneration && Parsed.StateVersion < State.StateVersion)
			{
				Failed(TEXT("RECOVERY_STATE_REGRESSED"), true); return;
			}
			State = Parsed;
			bHasState = true;
			if (CurrentBinding.MemoryEpoch == State.MemoryEpoch && CurrentBinding.ServiceInstanceId == State.ServiceInstanceId)
			{
				CaptureSaveGeneration = State.SaveGeneration;
			}
			else { CaptureSaveGeneration.Empty(); }
			Failures = 0;
			LastErrorCode.Empty();
			NextAttemptAt = FPlatformTime::Seconds() + 0.25;
			PublishStatus();
		});
	if (!ActiveRequest->ProcessRequest()) { ActiveRequest.Reset(); Failed(TEXT("TRANSPORT_UNCONFIRMED")); }
}

int32 UCompanionRecoverySubsystem::FindItem(const CompanionRecovery::FOutboxItem& Item) const
{
	const FString Key = ItemKey(Item);
	return Outbox.GetItems().IndexOfByPredicate([&Key](const CompanionRecovery::FOutboxItem& Candidate) { return ItemKey(Candidate) == Key; });
}

bool UCompanionRecoverySubsystem::CanArchive(const CompanionRecovery::FOutboxItem& Item) const
{
	return !HeldItems.Contains(ItemKey(Item)) &&
		(Item.Binding.RunId != CurrentBinding.RunId || ReleasedEncounters.Contains(EncounterKey(Item.Binding)));
}

bool UCompanionRecoverySubsystem::TickRecovery(float)
{
	if (!bSessionActive || bUnavailable || bStorageFailure || ActiveRequest.IsValid() || FPlatformTime::Seconds() < NextAttemptAt) { return true; }
	if (!bHasState) { FetchState(); return true; }
	for (const CompanionRecovery::FOutboxItem& Candidate : Outbox.GetItems())
	{
		if (!CanArchive(Candidate)) { continue; }
		const FTimespan Age = FDateTime::UtcNow() - Candidate.CreatedAt;
		if (Candidate.SaveGeneration.IsEmpty() || Candidate.SaveGeneration != State.SaveGeneration ||
			Age.GetTotalDays() > 7.0 || Age.GetTotalMinutes() < -5.0)
		{
			HeldItems.Add(ItemKey(Candidate));
			LastErrorCode = Candidate.SaveGeneration.IsEmpty() ? TEXT("ORIGIN_GENERATION_UNCONFIRMED") :
				Candidate.SaveGeneration != State.SaveGeneration ? TEXT("SAVE_GENERATION_STALE") : TEXT("RECEIPT_RETENTION_OR_CLOCK_LIMIT");
			PublishStatus();
			// Status listeners can switch accounts or acknowledge/remove items synchronously.
			return true;
		}
		// Copy before async work: a concurrent live acknowledgement may remove the array element.
		const CompanionRecovery::FOutboxItem Item = Candidate;
		if (!VerifiedDirectives.Contains(ItemKey(Item))) { CheckDirective(Item); }
		else { ArchiveReceipt(Item); }
		break;
	}
	return true;
}

void UCompanionRecoverySubsystem::CheckDirective(const CompanionRecovery::FOutboxItem& Item)
{
	const int64 Generation = ContextGeneration;
	const FString Path = FString::Printf(TEXT("/recovery/directives/%s?%s&run_id=%s"),
		*FGenericPlatformHttp::UrlEncode(Item.Receipt.DirectiveId), *QueryScope(Item.Binding), *FGenericPlatformHttp::UrlEncode(Item.Binding.RunId));
	ActiveRequest = MakeRequest(Path);
	ActiveRequest->OnProcessRequestComplete().BindWeakLambda(this,
		[this, Generation, Item](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (Generation != ContextGeneration || !bSessionActive) { return; }
			ActiveRequest.Reset();
			if (FindItem(Item) == INDEX_NONE) { return; }
			TSharedPtr<FJsonObject> Root;
			FString Code;
			if (!ReadResponse(Response, bSucceeded, Root, Code))
			{
				if (Response.IsValid() && Response->GetResponseCode() >= 400 && Response->GetResponseCode() < 500 && Response->GetResponseCode() != 429)
				{
					HeldItems.Add(ItemKey(Item));
				}
				Failed(Code);
				return;
			}
			if (!CompanionRecovery::ValidateHistoricalDirective(Root, Item.Binding, Item.Receipt, Code))
			{
				HeldItems.Add(ItemKey(Item));
				Failed(TEXT("HISTORICAL_DIRECTIVE_UNCONFIRMED"));
				return;
			}
			VerifiedDirectives.Add(ItemKey(Item));
			ArchiveReceipt(Item);
		});
	if (!ActiveRequest->ProcessRequest()) { ActiveRequest.Reset(); Failed(TEXT("TRANSPORT_UNCONFIRMED")); }
}

void UCompanionRecoverySubsystem::ArchiveReceipt(const CompanionRecovery::FOutboxItem& Item)
{
	const int32 Index = FindItem(Item);
	if (Index == INDEX_NONE || !bHasState || ActiveRequest.IsValid()) { return; }
	FString Error;
	if (!Outbox.PrepareArchive(Index, State.StateVersion, Error))
	{
		bStorageFailure = true;
		Failed(TEXT("OUTBOX_ARCHIVE_WRITE_FAILED"));
		return;
	}
	const CompanionRecovery::FOutboxItem Captured = Outbox.GetItems()[Index];
	const int64 Generation = ContextGeneration;
	ActiveRequest = MakeRequest(TEXT("/recovery/receipts"), CompanionRecovery::BuildReceiptArchive(
		Captured.Binding, Captured.Receipt, Captured.ArchiveRequestId, Captured.SaveGeneration, Captured.ExpectedStateVersion));
	ActiveRequest->OnProcessRequestComplete().BindWeakLambda(this,
		[this, Captured, Generation](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (Generation != ContextGeneration || !bSessionActive) { return; }
			ActiveRequest.Reset();
			const int32 CurrentIndex = FindItem(Captured);
			if (CurrentIndex == INDEX_NONE) { return; }
			TSharedPtr<FJsonObject> Root;
			FString Code;
			if (!ReadResponse(Response, bSucceeded, Root, Code))
			{
				if (Response.IsValid() && Response->GetResponseCode() == 409 && Code == TEXT("STATE_VERSION_CONFLICT"))
				{
					FString DiskError;
					if (!Outbox.ResetArchive(CurrentIndex, DiskError)) { bStorageFailure = true; Failed(TEXT("OUTBOX_ARCHIVE_WRITE_FAILED")); return; }
					bHasState = false;
				}
				else if ((Response.IsValid() && Response->GetResponseCode() >= 400 && Response->GetResponseCode() < 500 && Response->GetResponseCode() != 429) ||
					Code == TEXT("REQUEST_OUTCOME_UNKNOWN")) { HeldItems.Add(ItemKey(Captured)); }
				// Transport loss preserves the original archive ID, version, timestamp and receipt.
				Failed(Code);
				return;
			}
			int64 ConfirmedVersion = 0;
			bool bDuplicate = false;
			if (!CompanionRecovery::ParseReceiptArchive(Root, Captured.Binding, Captured.ArchiveRequestId, ConfirmedVersion, bDuplicate, Code))
			{
				HeldItems.Add(ItemKey(Captured));
				Failed(TEXT("RECOVERY_ACK_MISMATCH"));
				return;
			}
			FString DiskError;
			if (!Outbox.Acknowledge(Captured.Binding, Captured.Receipt, DiskError))
			{
				bStorageFailure = true;
				Failed(TEXT("OUTBOX_ACK_WRITE_FAILED"));
				return;
			}
			State.StateVersion = FMath::Max(State.StateVersion, ConfirmedVersion);
			Failures = 0;
			LastErrorCode.Empty();
			NextAttemptAt = FPlatformTime::Seconds() + 0.25;
			UE_LOG(LogAesirWarden, Display, TEXT("Companion recovery receipt acknowledged: directive=%s sequence=%lld duplicate=%d remaining=%d"),
				*Captured.Receipt.DirectiveId, Captured.Receipt.Sequence, bDuplicate ? 1 : 0, GetPendingReceiptCount());
			PublishStatus();
		});
	if (!ActiveRequest->ProcessRequest()) { ActiveRequest.Reset(); Failed(TEXT("TRANSPORT_UNCONFIRMED")); }
}
