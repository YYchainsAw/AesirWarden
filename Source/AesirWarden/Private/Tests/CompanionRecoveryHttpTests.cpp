#if WITH_DEV_AUTOMATION_TESTS

#include "Services/Companion/CompanionRecoverySubsystem.h"
#include "Services/Companion/CompanionChatSubsystem.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/GameInstance.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

/** Narrow test access: production HTTP/state-machine/disk paths remain unchanged. */
struct FCompanionRecoveryHttpAccess
{
	static void SetDirectory(UCompanionRecoverySubsystem* Recovery, const FString& Directory) { Recovery->StorageRoot = Directory; }
	static bool Ready(const UCompanionRecoverySubsystem* Recovery) { return Recovery->bHasState && !Recovery->CaptureSaveGeneration.IsEmpty(); }
	static bool Blocked(const UCompanionRecoverySubsystem* Recovery) { return Recovery->bStorageFailure || Recovery->bUnavailable; }
	static void Tick(UCompanionRecoverySubsystem* Recovery) { Recovery->TickRecovery(0.25f); }
	static const TArray<CompanionRecovery::FOutboxItem>& Items(const UCompanionRecoverySubsystem* Recovery) { return Recovery->Outbox.GetItems(); }
	static FString Path(const UCompanionRecoverySubsystem* Recovery) { return Recovery->Outbox.GetFilePath(); }
	static bool PrepareStale(UCompanionRecoverySubsystem* Recovery, FString& Error) { return Recovery->Outbox.PrepareArchive(0, 0, Error); }
	static int64 Version(const UCompanionRecoverySubsystem* Recovery) { return Recovery->State.StateVersion; }
};

namespace
{
constexpr TCHAR RecoverySaveId[] = TEXT("27190000-0019-4019-8019-000000000019");
constexpr TCHAR RecoveryPlayerId[] = TEXT("27190000-0019-4019-8019-000000000001");
constexpr double RecoveryRequestDeadline = 10.0;
constexpr double RecoveryPhaseDeadline = 35.0;
enum class ERecoveryHttpPhase : uint8 { Discover, Bind, Begin, Issue, AwaitAuthority, EndEncounter, Recover, InspectDirective, InspectState, EndRun, Done };

FString RecoveryId() { return FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower); }
bool RecoveryLoopback(const FString& Origin)
{
	for (const TCHAR* Prefix : {TEXT("http://127.0.0.1:"), TEXT("http://localhost:"), TEXT("http://[::1]:")})
	{
		if (!Origin.StartsWith(Prefix, ESearchCase::IgnoreCase)) { continue; }
		const FString Port = Origin.Mid(FCString::Strlen(Prefix));
		if (Port.IsEmpty() || Port.Len() > 5) { return false; }
		for (TCHAR C : Port) { if (C < '0' || C > '9') { return false; } }
		const int32 Number = FCString::Atoi(*Port);
		return Number > 0 && Number <= 65535;
	}
	return false;
}

FString RecoveryQuery(const CompanionScoped::FBinding& Binding)
{
	return FString::Printf(TEXT("save_id=%s&companion_id=%s"),
		*FGenericPlatformHttp::UrlEncode(Binding.SaveId), *FGenericPlatformHttp::UrlEncode(Binding.CompanionId));
}

struct FRecoveryHttpState
{
	FAutomationTestBase* Test = nullptr;
	FString Origin, Directory;
	ERecoveryHttpPhase Phase = ERecoveryHttpPhase::Discover;
	CompanionScoped::FBinding Binding, ReceiptBinding;
	CompanionCombat::FDirective Directive;
	CompanionCombat::FReceipt Accepted, Executed;
	FString RunId = RecoveryId(), EncounterId = RecoveryId(), HttpId, SnapshotId;
	FString StaleBatchId, ReplacementBatchId, CapturedFile, CapturedBytes;
	FString AcceptedLiveId = RecoveryId(), ExecutedLiveId = RecoveryId();
	UGameInstance* Instance = nullptr;
	UCompanionRecoverySubsystem* Recovery = nullptr;
	FHttpRequestPtr Request;
	FHttpResponsePtr Response;
	double StartedAt = 0.0, PhaseStartedAt = 0.0, FirstSentAt = 0.0;
	bool bCompleted = false, bTransportSucceeded = false, bBound = false, bFailed = false, bSawConflict = false;

	~FRecoveryHttpState() { StopRecovery(); CancelRequest(); }
	void CancelRequest()
	{
		if (Request.IsValid()) { Request->OnProcessRequestComplete().Unbind(); Request->CancelRequest(); Request.Reset(); }
		Response.Reset(); bCompleted = false;
	}
	void StopRecovery()
	{
		if (Recovery) { Recovery->SuspendSession(); Recovery->RemoveFromRoot(); Recovery = nullptr; }
		if (Instance) { Instance->RemoveFromRoot(); Instance = nullptr; }
	}
	void StartRecovery()
	{
		Instance = NewObject<UGameInstance>(); Instance->AddToRoot();
		// No Initialize: no ambient world/ticker/config. TickRecovery is driven explicitly below.
		Recovery = NewObject<UCompanionRecoverySubsystem>(Instance); Recovery->AddToRoot();
		FCompanionRecoveryHttpAccess::SetDirectory(Recovery, Directory);
		Recovery->ObserveBinding(Binding, Origin);
		PhaseStartedAt = FPlatformTime::Seconds();
	}
	void Fail(const FString& Message)
	{
		bFailed = true;
		Test->AddError(FString::Printf(TEXT("Recovery HTTP phase %d: %s"), static_cast<int32>(Phase), *Message));
		StopRecovery(); CancelRequest();
		Phase = bBound && Phase != ERecoveryHttpPhase::EndRun ? ERecoveryHttpPhase::EndRun : ERecoveryHttpPhase::Done;
	}
	bool Require(bool bCondition, const TCHAR* Message)
	{
		if (!bCondition) { Fail(Message); }
		return bCondition;
	}
};

class FCompanionRecoveryHttpCommand final : public IAutomationLatentCommand
{
public:
	explicit FCompanionRecoveryHttpCommand(TSharedRef<FRecoveryHttpState> InState) : State(InState) {}
	virtual bool Update() override
	{
		if (State->Phase == ERecoveryHttpPhase::Done) { return true; }
		if (State->Phase == ERecoveryHttpPhase::AwaitAuthority || State->Phase == ERecoveryHttpPhase::Recover)
		{
			AdvanceRecovery();
			return State->Phase == ERecoveryHttpPhase::Done;
		}
		if (!State->Request.IsValid()) { StartRequest(); return State->Phase == ERecoveryHttpPhase::Done; }
		if (!State->bCompleted)
		{
			if (FPlatformTime::Seconds() - State->StartedAt > RecoveryRequestDeadline) { State->Fail(TEXT("Loopback request exceeded its deadline.")); }
			return State->Phase == ERecoveryHttpPhase::Done;
		}
		State->Request->OnProcessRequestComplete().Unbind(); State->Request.Reset();
		if (!State->bTransportSucceeded || !State->Response.IsValid()) { State->Fail(TEXT("Loopback response unavailable.")); return false; }
		const int32 Status = State->Response->GetResponseCode();
		if (Status != 200 && Status != 202) { State->Fail(FString::Printf(TEXT("Unexpected HTTP %d."), Status)); return false; }
		TSharedPtr<FJsonObject> Root;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(State->Response->GetContentAsString()), Root) || !Root.IsValid())
		{
			State->Fail(TEXT("Loopback response is not a JSON object.")); return false;
		}
		State->Response.Reset(); State->bCompleted = false;
		Validate(Root);
		return State->Phase == ERecoveryHttpPhase::Done;
	}

private:
	TSharedRef<FRecoveryHttpState> State;

	TSharedRef<FJsonObject> CommandBody()
	{
		State->HttpId = RecoveryId(); State->SnapshotId = RecoveryId(); State->FirstSentAt = FPlatformTime::Seconds();
		auto Body = CompanionScoped::BuildScopedBody(State->Binding, State->HttpId);
		Body->SetStringField(TEXT("encounter_id"), State->Binding.EncounterId);
		Body->SetStringField(TEXT("text"), TEXT("EIRIN basic attack"));
		auto Timing = MakeShared<FJsonObject>();
		Timing->SetNumberField(TEXT("capture_age_ms"), 0); Timing->SetNumberField(TEXT("request_age_ms"), 0);
		Timing->SetNumberField(TEXT("max_snapshot_age_ms"), 10000); Timing->SetNumberField(TEXT("max_request_age_ms"), 10000);
		Body->SetObjectField(TEXT("timing"), Timing);
		auto World = MakeShared<FJsonObject>();
		const FString Captured = FDateTime::UtcNow().ToIso8601();
		World->SetStringField(TEXT("snapshot_id"), State->SnapshotId); World->SetStringField(TEXT("captured_at"), Captured);
		World->SetStringField(TEXT("scene"), TEXT("combat")); World->SetBoolField(TEXT("ui_popup"), false);
		auto Player = MakeShared<FJsonObject>(); Player->SetStringField(TEXT("id"), TEXT("party.player"));
		Player->SetNumberField(TEXT("hp_percent"), 100); Player->SetBoolField(TEXT("is_downed"), false);
		World->SetObjectField(TEXT("player"), Player);
		auto CombatPlayer = MakeShared<FJsonObject>(*Player); CombatPlayer->SetNumberField(TEXT("distance_to_boss_m"), 2);
		auto Companion = MakeShared<FJsonObject>(); Companion->SetStringField(TEXT("id"), TEXT("companion.alice"));
		Companion->SetNumberField(TEXT("hp_percent"), 100); Companion->SetNumberField(TEXT("mp_percent"), 100);
		Companion->SetStringField(TEXT("current_behavior"), TEXT("combat")); Companion->SetBoolField(TEXT("is_casting"), false);
		World->SetObjectField(TEXT("companion"), Companion);
		auto CombatCompanion = MakeShared<FJsonObject>(*Companion); CombatCompanion->RemoveField(TEXT("is_casting"));
		auto Abilities = MakeShared<FJsonObject>(); Abilities->SetStringField(TEXT("ability.alice.basic_attack"), TEXT("ready"));
		Abilities->SetStringField(TEXT("ability.alice.explosion"), TEXT("ready")); CombatCompanion->SetObjectField(TEXT("ability_states"), Abilities);
		auto Boss = MakeShared<FJsonObject>(); Boss->SetStringField(TEXT("id"), TEXT("encounter.primary_hostile"));
		Boss->SetNumberField(TEXT("hp_percent"), 100); Boss->SetNumberField(TEXT("stun_percent"), 0); Boss->SetArrayField(TEXT("state_tags"), {});
		Boss->SetField(TEXT("stunned_remaining_seconds"), MakeShared<FJsonValueNull>()); Boss->SetNumberField(TEXT("phase"), 1);
		Boss->SetBoolField(TEXT("is_enraged"), false);
		auto Combat = MakeShared<FJsonObject>(); Combat->SetStringField(TEXT("encounter_id"), State->Binding.EncounterId);
		Combat->SetStringField(TEXT("snapshot_id"), State->SnapshotId); Combat->SetStringField(TEXT("captured_at"), Captured);
		Combat->SetStringField(TEXT("mode"), TEXT("combat")); Combat->SetObjectField(TEXT("player"), CombatPlayer);
		Combat->SetObjectField(TEXT("companion"), CombatCompanion); Combat->SetObjectField(TEXT("boss"), Boss);
		World->SetObjectField(TEXT("combat"), Combat); Body->SetObjectField(TEXT("world_context"), World);
		return Body;
	}

	void StartRequest()
	{
		FString Path; TSharedPtr<FJsonObject> Body;
		switch (State->Phase)
		{
		case ERecoveryHttpPhase::Discover:
			Path = FString::Printf(TEXT("/context?save_id=%s&companion_id=companion.alice"), RecoverySaveId); break;
		case ERecoveryHttpPhase::Bind:
			State->HttpId = RecoveryId(); Body = CompanionScoped::BuildBindBody(State->Binding, State->HttpId, State->RunId); Path = TEXT("/runs/bind"); break;
		case ERecoveryHttpPhase::Begin:
		case ERecoveryHttpPhase::EndEncounter:
			State->HttpId = RecoveryId(); Body = CompanionCombat::BuildEncounterBody(State->Binding, State->HttpId,
				State->Phase == ERecoveryHttpPhase::Begin ? State->EncounterId : FString()); Path = TEXT("/encounters/control"); break;
		case ERecoveryHttpPhase::Issue:
			Body = CommandBody(); Path = TEXT("/agent/step"); break;
		case ERecoveryHttpPhase::InspectDirective:
			Path = FString::Printf(TEXT("/recovery/directives/%s?%s&run_id=%s"), *State->Directive.DirectiveId,
				*RecoveryQuery(State->ReceiptBinding), *State->ReceiptBinding.RunId); break;
		case ERecoveryHttpPhase::InspectState:
			Path = TEXT("/recovery/state?") + RecoveryQuery(State->Binding); break;
		case ERecoveryHttpPhase::EndRun:
			State->HttpId = RecoveryId(); Body = MakeShared<FJsonObject>();
			Body->SetStringField(TEXT("protocol_version"), TEXT("0.4")); Body->SetStringField(TEXT("request_id"), State->HttpId);
			Body->SetStringField(TEXT("save_id"), State->Binding.SaveId); Body->SetStringField(TEXT("service_instance_id"), State->Binding.ServiceInstanceId);
			Body->SetStringField(TEXT("run_id"), State->Binding.RunId); Body->SetStringField(TEXT("run_binding_id"), State->Binding.RunBindingId);
			Body->SetNumberField(TEXT("expected_control_revision"), State->Binding.ControlRevision); Path = TEXT("/runs/end"); break;
		default: State->Fail(TEXT("Invalid HTTP phase.")); return;
		}
		State->Request = FHttpModule::Get().CreateRequest();
		State->Request->SetURL(State->Origin + TEXT("/v1/scoped") + Path);
		State->Request->SetVerb(Body.IsValid() ? TEXT("POST") : TEXT("GET")); State->Request->SetTimeout(RecoveryRequestDeadline);
		State->Request->SetHeader(TEXT("Accept"), TEXT("application/json"));
		if (Body.IsValid())
		{
			FString Json; FJsonSerializer::Serialize(Body.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
			State->Request->SetHeader(TEXT("Content-Type"), TEXT("application/json; charset=utf-8")); State->Request->SetContentAsString(Json);
		}
		State->StartedAt = FPlatformTime::Seconds(); State->bCompleted = false;
		State->Request->OnProcessRequestComplete().BindLambda([Weak = TWeakPtr<FRecoveryHttpState>(State)](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (const TSharedPtr<FRecoveryHttpState> Pinned = Weak.Pin())
			{
				Pinned->Response = Response; Pinned->bTransportSucceeded = bSucceeded; Pinned->bCompleted = true;
			}
		});
		if (!State->Request->ProcessRequest()) { State->Fail(TEXT("Could not start the loopback fixture request.")); }
	}

	void AdvanceRecovery()
	{
		if (!State->Recovery || FCompanionRecoveryHttpAccess::Blocked(State->Recovery))
		{
			State->Fail(TEXT("The native recovery client could not open its journal or obtain SQL authority.")); return;
		}
		if (FPlatformTime::Seconds() - State->PhaseStartedAt > RecoveryPhaseDeadline)
		{
			State->Fail(TEXT("Native recovery/disk confirmation exceeded its phase deadline.")); return;
		}
		if (State->Phase == ERecoveryHttpPhase::AwaitAuthority)
		{
			if (!FCompanionRecoveryHttpAccess::Ready(State->Recovery)) { FCompanionRecoveryHttpAccess::Tick(State->Recovery); return; }
			if (!State->Require(FCompanionRecoveryHttpAccess::Version(State->Recovery) > 0, TEXT("Fixture needs a nonzero authority version for the conflict case."))) { return; }
			if (!State->Require(State->Recovery->CaptureExecution(State->ReceiptBinding, State->Origin, State->Accepted, State->AcceptedLiveId), TEXT("Accepted fixture receipt did not persist.")) ||
				!State->Require(State->Recovery->CaptureExecution(State->ReceiptBinding, State->Origin, State->Executed, State->ExecutedLiveId), TEXT("Executed fixture receipt did not persist."))) { return; }
			FString Error;
			if (!State->Require(FCompanionRecoveryHttpAccess::PrepareStale(State->Recovery, Error), TEXT("Could not persist the deliberately stale archive operation."))) { return; }
			const auto& Items = FCompanionRecoveryHttpAccess::Items(State->Recovery);
			if (!State->Require(Items.Num() == 2, TEXT("Both actual captured feedback records must be journalled before shutdown."))) { return; }
			State->StaleBatchId = Items[0].ArchiveRequestId;
			State->CapturedFile = FCompanionRecoveryHttpAccess::Path(State->Recovery);
			if (!State->Require(FFileHelper::LoadFileToString(State->CapturedBytes, *State->CapturedFile), TEXT("The captured receipt journal does not exist on disk."))) { return; }
			State->Test->TestTrue(TEXT("Journal contains its original directive identity"), State->CapturedBytes.Contains(State->Directive.DirectiveId));
			State->Test->TestFalse(TEXT("Journal contains no bearer credential field"), State->CapturedBytes.Contains(TEXT("Bearer")));
			State->Test->TestFalse(TEXT("Journal contains no original attack command"), State->CapturedBytes.Contains(TEXT("EIRIN basic attack")));
			State->StopRecovery();
			FString After; FFileHelper::LoadFileToString(After, *State->CapturedFile);
			if (!State->Require(After == State->CapturedBytes, TEXT("Client shutdown modified or lost the durable journal."))) { return; }
			State->Phase = ERecoveryHttpPhase::EndEncounter;
			return;
		}
		const auto& Items = FCompanionRecoveryHttpAccess::Items(State->Recovery);
		if (State->Recovery->GetLastErrorCode() == TEXT("STATE_VERSION_CONFLICT"))
		{
			State->bSawConflict = true;
			if (!Items.IsEmpty())
			{
				State->Test->TestEqual(TEXT("Conflict retains original directive"), Items[0].Receipt.DirectiveId, State->Accepted.DirectiveId);
				State->Test->TestEqual(TEXT("Conflict retains original report timestamp"), Items[0].Receipt.ReportedAt, State->Accepted.ReportedAt);
				State->Test->TestEqual(TEXT("Conflict retains original sequence"), Items[0].Receipt.Sequence, int64(1));
			}
		}
		ObserveArchiveIdentity();
		if (Items.IsEmpty())
		{
			if (!State->Require(State->bSawConflict && !State->ReplacementBatchId.IsEmpty(), TEXT("Native client did not demonstrate stale-version refresh with a new batch identity."))) { return; }
			State->StopRecovery();
			CompanionRecovery::FReceiptOutbox Reloaded;
			FString Error;
			if (!State->Require(Reloaded.Open(State->Directory, State->Origin, State->Binding, Error) && Reloaded.GetItems().IsEmpty(), TEXT("Durable archive acknowledgements did not remove both receipts after disk reload."))) { return; }
			State->Phase = ERecoveryHttpPhase::InspectDirective;
			return;
		}
		FCompanionRecoveryHttpAccess::Tick(State->Recovery);
		// Tick may durably prepare and post the new batch. Capture its identity now,
		// before the next HTTP-manager tick can acknowledge and remove the item.
		ObserveArchiveIdentity();
	}

	void ObserveArchiveIdentity()
	{
		if (!State->Recovery) { return; }
		for (const auto& Item : FCompanionRecoveryHttpAccess::Items(State->Recovery))
		{
			if (Item.Receipt.Sequence == 1 && !Item.ArchiveRequestId.IsEmpty() && Item.ArchiveRequestId != State->StaleBatchId)
			{
				State->ReplacementBatchId = Item.ArchiveRequestId;
				State->Test->TestTrue(TEXT("Replacement batch uses refreshed authority version"), Item.ExpectedStateVersion > 0);
			}
		}
	}

	void Validate(const TSharedPtr<FJsonObject>& Root)
	{
		FString Error;
		switch (State->Phase)
		{
		case ERecoveryHttpPhase::Discover:
			if (!CompanionScoped::ParseContext(Root, RecoverySaveId, TEXT("companion.alice"), TEXT("aesir"), State->Binding, Error)) { State->Fail(Error); return; }
			if (!State->Require(State->Binding.PlayerId == RecoveryPlayerId && State->Binding.RunId.IsEmpty(), TEXT("Dedicated SQL fixture save is not clean or has a different owner; refusing replacement."))) { return; }
			State->Phase = ERecoveryHttpPhase::Bind; return;
		case ERecoveryHttpPhase::Bind:
		{
			CompanionScoped::FBinding Bound;
			if (!CompanionScoped::ParseBoundControl(Root, State->Binding, State->HttpId, State->RunId, Bound, Error)) { State->Fail(Error); return; }
			State->Binding = Bound; State->bBound = true; State->Phase = ERecoveryHttpPhase::Begin; return;
		}
		case ERecoveryHttpPhase::Begin:
		case ERecoveryHttpPhase::EndEncounter:
		{
			CompanionScoped::FBinding Bound;
			const bool bBegin = State->Phase == ERecoveryHttpPhase::Begin;
			if (!CompanionCombat::ParseEncounterControl(Root, State->Binding, State->HttpId, bBegin ? State->EncounterId : FString(), Bound, Error)) { State->Fail(Error); return; }
			State->Binding = Bound;
			if (bBegin) { State->ReceiptBinding = Bound; State->Phase = ERecoveryHttpPhase::Issue; }
			else
			{
				State->StartRecovery();
				if (!State->Require(State->Recovery->GetPendingReceiptCount() == 2, TEXT("A fresh native client did not reload both persisted receipts."))) { return; }
				State->Recovery->ReleaseEncounter(State->ReceiptBinding);
				State->Phase = ERecoveryHttpPhase::Recover;
			}
			return;
		}
		case ERecoveryHttpPhase::Issue:
		{
			FCompanionChatReply Reply; bool bHasDirective = false;
			const TMap<FString, FString> Catalog = {{TEXT("ability.alice.basic_attack"), TEXT("basic_attack")}};
			if (!CompanionCombat::ValidateAgentResponse(Root, State->Binding, State->HttpId, State->SnapshotId, State->FirstSentAt,
				FPlatformTime::Seconds(), Catalog, Reply, State->Directive, bHasDirective, Error)) { State->Fail(Error); return; }
			if (!State->Require(bHasDirective && State->Directive.AbilityId == TEXT("ability.alice.basic_attack"), TEXT("SQL fixture did not publish the original basic attack directive."))) { return; }
			State->Accepted.DirectiveId = State->Directive.DirectiveId; State->Accepted.RequestId = State->Directive.RequestId;
			State->Accepted.AbilityId = State->Directive.AbilityId; State->Accepted.PolicyRevision = State->Directive.PolicyRevision;
			State->Accepted.Result = CompanionCombat::EReceiptResult::Accepted; State->Accepted.Sequence = 1;
			State->Accepted.ReasonCode = TEXT("UE_RECOVERY_CONTRACT_FIXTURE_ACCEPTED");
			State->Executed = State->Accepted; State->Executed.Result = CompanionCombat::EReceiptResult::Executed; State->Executed.Sequence = 2;
			State->Executed.ReasonCode = TEXT("UE_RECOVERY_CONTRACT_FIXTURE_EXECUTED");
			State->StartRecovery(); State->Phase = ERecoveryHttpPhase::AwaitAuthority; return;
		}
		case ERecoveryHttpPhase::InspectDirective:
		{
			if (!CompanionRecovery::ValidateHistoricalDirective(Root, State->ReceiptBinding, State->Executed, Error)) { State->Fail(Error); return; }
			FString Result; double Count = -1, Sequence = -1; bool bTerminal = false;
			if (!State->Require(Root->TryGetStringField(TEXT("state"), Result) && Result == TEXT("executed") &&
				Root->TryGetBoolField(TEXT("terminal"), bTerminal) && bTerminal &&
				Root->TryGetNumberField(TEXT("sequence"), Sequence) && Sequence == 2 &&
				Root->TryGetNumberField(TEXT("receipt_count"), Count) && Count == 2,
				TEXT("Historical confirmation must contain exactly accepted and executed, without duplicate settlement."))) { return; }
			State->Test->TestFalse(TEXT("Historical confirmation provides no executable payload"), Root->HasField(TEXT("payload")) || Root->HasField(TEXT("directive")) || Root->HasField(TEXT("action")));
			State->Phase = ERecoveryHttpPhase::InspectState; return;
		}
		case ERecoveryHttpPhase::InspectState:
		{
			CompanionRecovery::FState Parsed;
			if (!CompanionRecovery::ParseState(Root, State->Binding, Parsed, Error)) { State->Fail(Error); return; }
			State->Test->TestEqual(TEXT("Receipt recovery retains the authoritative memory epoch"), Parsed.MemoryEpoch, State->ReceiptBinding.MemoryEpoch);
			State->Phase = ERecoveryHttpPhase::EndRun; return;
		}
		case ERecoveryHttpPhase::EndRun:
		{
			FString RequestId; bool bCleared = true;
			for (const TCHAR* Key : {TEXT("run_id"), TEXT("run_binding_id"), TEXT("encounter_id")})
			{
				const auto Value = Root->TryGetField(Key); bCleared &= Value.IsValid() && Value->Type == EJson::Null;
			}
			if (!State->Require(Root->TryGetStringField(TEXT("request_id"), RequestId) && RequestId == State->HttpId && bCleared,
				TEXT("SQL fixture run cleanup did not confirm cleared binding."))) { return; }
			State->bBound = false; State->Phase = ERecoveryHttpPhase::Done;
			if (!State->bFailed)
			{
				State->Test->AddInfo(TEXT("Native UE recovery HTTP contract passed: authoritative generation, actual disk capture/reload, historical identity lookup, stale-version refresh with a new batch, original receipt IDs/timestamps/sequences, SQL confirmation, durable removal, and run cleanup. Receipts are explicit fixtures; this test does not assert GAS damage or restart the server process."));
			}
			return;
		}
		default: State->Fail(TEXT("Unexpected validation phase.")); return;
		}
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryHttpContractTest,
	"Aesir.Companion.Recovery.HttpContract.DiskReloadAndVersionConflict",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryHttpContractTest::RunTest(const FString&)
{
	FString Origin = FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_NPC_RECOVERY_CONTRACT_URL")).TrimStartAndEnd();
	if (Origin.IsEmpty())
	{
		AddWarning(TEXT("Skipped native recovery HTTP contract: AESIR_NPC_RECOVERY_CONTRACT_URL is unset. Requires the disposable SQL recovery fixture; this is not a transport pass.")); return true;
	}
	Origin.RemoveFromEnd(TEXT("/"));
	if (!RecoveryLoopback(Origin))
	{
		AddError(TEXT("AESIR_NPC_RECOVERY_CONTRACT_URL must be an explicit-port HTTP loopback origin without a path, query or credentials.")); return false;
	}
	if (!FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_NPC_BEARER_TOKEN")).IsEmpty())
	{
		AddError(TEXT("Native recovery fixture refuses to run while a bearer credential is present in the process environment.")); return false;
	}
	auto State = MakeShared<FRecoveryHttpState>(); State->Test = this; State->Origin = Origin;
	State->Directory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation/CompanionRecoveryHttp"), RecoveryId()));
	ADD_LATENT_AUTOMATION_COMMAND(FCompanionRecoveryHttpCommand(State));
	return true;
}

#endif
