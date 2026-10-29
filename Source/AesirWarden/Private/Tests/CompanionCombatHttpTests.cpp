#if WITH_DEV_AUTOMATION_TESTS

#include "Services/Companion/CompanionChatSubsystem.h"
#include "Services/Companion/CompanionCombatProtocol.h"
#include "Services/Companion/CompanionScopedProtocol.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
constexpr TCHAR CombatContractSaveId[] = TEXT("27190000-0019-4019-8019-000000000019");
constexpr double CombatHttpDeadline = 10.0;
enum class ECombatHttpStep : uint8
{
	Discover, Bind, Begin, Basic, BasicReplay, Accepted, Executed, ExecutedRetry, ExecutedDuplicate,
	LateAccepted, InspectTerminal, Explosion, EndEncounter, EndRun, Done
};

FString NewCombatContractId() { return FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower); }
bool CombatLoopbackOrigin(const FString& Url)
{
	for (const TCHAR* Prefix : {TEXT("http://127.0.0.1:"), TEXT("http://localhost:"), TEXT("http://[::1]:")})
	{
		if (!Url.StartsWith(Prefix, ESearchCase::IgnoreCase)) { continue; }
		const FString Port = Url.Mid(FCString::Strlen(Prefix));
		if (Port.IsEmpty() || Port.Len() > 5) { return false; }
		for (const TCHAR Character : Port) { if (Character < TEXT('0') || Character > TEXT('9')) { return false; } }
		const int32 Number = FCString::Atoi(*Port);
		return Number > 0 && Number <= 65535;
	}
	return false;
}

struct FCombatHttpState
{
	FAutomationTestBase* Test = nullptr;
	FString Origin;
	ECombatHttpStep Step = ECombatHttpStep::Discover;
	CompanionScoped::FBinding Binding;
	FString RunId = NewCombatContractId();
	FString EncounterId = NewCombatContractId();
	FString RequestId;
	FString SnapshotId;
	FString BasicRequestId;
	FString BasicSnapshotId;
	FString TerminalHttpId;
	CompanionCombat::FDirective BasicDirective;
	CompanionCombat::FReceipt AcceptedReceipt;
	CompanionCombat::FReceipt ExecutedReceipt;
	TSharedPtr<FJsonObject> BasicBody;
	double FirstSentAt = 0.0;
	double BasicFirstSentAt = 0.0;
	double StartedAt = 0.0;
	FHttpRequestPtr Request;
	FHttpResponsePtr Response;
	bool bCompleted = false;
	bool bTransportSucceeded = false;
	bool bBound = false;
	bool bFailed = false;

	void Fail(const FString& Message)
	{
		bFailed = true;
		Test->AddError(FString::Printf(TEXT("Combat HTTP step %d: %s"), static_cast<int32>(Step), *Message));
		if (Request.IsValid()) { Request->OnProcessRequestComplete().Unbind(); Request->CancelRequest(); Request.Reset(); }
		Response.Reset();
		bCompleted = false;
		// The run owner can clear an uncertain encounter without guessing its CAS post-state.
		Step = bBound && Step != ECombatHttpStep::EndRun ? ECombatHttpStep::EndRun : ECombatHttpStep::Done;
	}
};

class FCompanionCombatHttpCommand final : public IAutomationLatentCommand
{
public:
	explicit FCompanionCombatHttpCommand(TSharedRef<FCombatHttpState> InState) : State(InState) {}
	virtual bool Update() override
	{
		if (State->Step == ECombatHttpStep::Done) { return true; }
		if (!State->Request.IsValid()) { Start(); return State->Step == ECombatHttpStep::Done; }
		if (!State->bCompleted)
		{
			if (FPlatformTime::Seconds() - State->StartedAt >= CombatHttpDeadline) { State->Fail(TEXT("Loopback request timed out.")); }
			return State->Step == ECombatHttpStep::Done;
		}
		State->Request->OnProcessRequestComplete().Unbind();
		State->Request.Reset();
		if (!State->bTransportSucceeded || !State->Response.IsValid()) { State->Fail(TEXT("No loopback HTTP response.")); return false; }
		const int32 Status = State->Response->GetResponseCode();
		if (Status != 200 && Status != 202)
		{
			State->Fail(FString::Printf(TEXT("Unexpected HTTP status %d."), Status)); return false;
		}
		TSharedPtr<FJsonObject> Root;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(State->Response->GetContentAsString()), Root) || !Root.IsValid())
		{
			State->Fail(TEXT("Response was not a JSON object.")); return false;
		}
		State->Response.Reset(); State->bCompleted = false;
		Validate(Root);
		return State->Step == ECombatHttpStep::Done;
	}

private:
	TSharedRef<FCombatHttpState> State;

	TSharedRef<FJsonObject> AgentBody(const FString& Text)
	{
		State->RequestId = NewCombatContractId(); State->SnapshotId = NewCombatContractId();
		State->FirstSentAt = FPlatformTime::Seconds();
		auto Body = CompanionScoped::BuildScopedBody(State->Binding, State->RequestId);
		Body->SetStringField(TEXT("text"), Text);
		Body->SetStringField(TEXT("encounter_id"), State->Binding.EncounterId);
		auto Timing = MakeShared<FJsonObject>();
		Timing->SetNumberField(TEXT("capture_age_ms"), 0); Timing->SetNumberField(TEXT("request_age_ms"), 0);
		Timing->SetNumberField(TEXT("max_snapshot_age_ms"), 10000); Timing->SetNumberField(TEXT("max_request_age_ms"), 10000);
		Body->SetObjectField(TEXT("timing"), Timing);
		// Deliberate contract fixture, not gameplay evidence. Real damage is tested in CombatExecution tests.
		auto World = MakeShared<FJsonObject>();
		const FString CapturedAt = FDateTime::UtcNow().ToIso8601();
		World->SetStringField(TEXT("snapshot_id"), State->SnapshotId); World->SetStringField(TEXT("captured_at"), CapturedAt);
		World->SetStringField(TEXT("scene"), TEXT("combat")); World->SetBoolField(TEXT("ui_popup"), false);
		auto Player = MakeShared<FJsonObject>();
		Player->SetStringField(TEXT("id"), TEXT("party.player")); Player->SetNumberField(TEXT("hp_percent"), 100);
		Player->SetBoolField(TEXT("is_downed"), false);
		World->SetObjectField(TEXT("player"), Player);
		auto CombatPlayer = MakeShared<FJsonObject>(*Player);
		CombatPlayer->SetNumberField(TEXT("distance_to_boss_m"), 2);
		auto Companion = MakeShared<FJsonObject>();
		Companion->SetStringField(TEXT("id"), State->Binding.CompanionId); Companion->SetNumberField(TEXT("hp_percent"), 100);
		Companion->SetNumberField(TEXT("mp_percent"), 100); Companion->SetStringField(TEXT("current_behavior"), TEXT("combat"));
		Companion->SetBoolField(TEXT("is_casting"), false); World->SetObjectField(TEXT("companion"), Companion);
		auto CombatCompanion = MakeShared<FJsonObject>(*Companion);
		CombatCompanion->RemoveField(TEXT("is_casting"));
		auto Abilities = MakeShared<FJsonObject>();
		Abilities->SetStringField(TEXT("ability.alice.basic_attack"), TEXT("ready"));
		Abilities->SetStringField(TEXT("ability.alice.explosion"), TEXT("ready"));
		CombatCompanion->SetObjectField(TEXT("ability_states"), Abilities);
		auto Boss = MakeShared<FJsonObject>();
		Boss->SetStringField(TEXT("id"), TEXT("encounter.primary_hostile")); Boss->SetNumberField(TEXT("hp_percent"), 100);
		Boss->SetNumberField(TEXT("stun_percent"), 0); Boss->SetArrayField(TEXT("state_tags"), {});
		Boss->SetField(TEXT("stunned_remaining_seconds"), MakeShared<FJsonValueNull>());
		Boss->SetNumberField(TEXT("phase"), 1); Boss->SetBoolField(TEXT("is_enraged"), false);
		auto Combat = MakeShared<FJsonObject>();
		Combat->SetStringField(TEXT("encounter_id"), State->Binding.EncounterId); Combat->SetStringField(TEXT("snapshot_id"), State->SnapshotId);
		Combat->SetStringField(TEXT("captured_at"), CapturedAt); Combat->SetStringField(TEXT("mode"), TEXT("combat"));
		Combat->SetObjectField(TEXT("player"), CombatPlayer); Combat->SetObjectField(TEXT("companion"), CombatCompanion);
		Combat->SetObjectField(TEXT("boss"), Boss); World->SetObjectField(TEXT("combat"), Combat);
		Body->SetObjectField(TEXT("world_context"), World);
		return Body;
	}

	void Start()
	{
		FString Verb = TEXT("POST"); FString Path; TSharedPtr<FJsonObject> Body;
		switch (State->Step)
		{
		case ECombatHttpStep::Discover:
			Verb = TEXT("GET"); Path = FString::Printf(TEXT("/context?save_id=%s&companion_id=companion.alice"), CombatContractSaveId); break;
		case ECombatHttpStep::Bind:
			State->RequestId = NewCombatContractId(); Body = CompanionScoped::BuildBindBody(State->Binding, State->RequestId, State->RunId);
			Path = TEXT("/runs/bind"); break;
		case ECombatHttpStep::Begin:
		case ECombatHttpStep::EndEncounter:
			State->RequestId = NewCombatContractId();
			Body = CompanionCombat::BuildEncounterBody(State->Binding, State->RequestId,
				State->Step == ECombatHttpStep::Begin ? State->EncounterId : FString()); Path = TEXT("/encounters/control"); break;
		case ECombatHttpStep::Basic:
			Body = AgentBody(TEXT("EIRIN basic attack")); State->BasicBody = Body;
			State->BasicRequestId = State->RequestId; State->BasicSnapshotId = State->SnapshotId; State->BasicFirstSentAt = State->FirstSentAt;
			Path = TEXT("/agent/step"); break;
		case ECombatHttpStep::BasicReplay:
		{
			Body = State->BasicBody; State->RequestId = State->BasicRequestId; State->SnapshotId = State->BasicSnapshotId;
			State->FirstSentAt = State->BasicFirstSentAt;
			const int64 Age = FMath::FloorToInt64((FPlatformTime::Seconds() - State->FirstSentAt) * 1000.0);
			auto Timing = Body->GetObjectField(TEXT("timing"));
			Timing->SetNumberField(TEXT("capture_age_ms"), Age); Timing->SetNumberField(TEXT("request_age_ms"), Age);
			Path = TEXT("/agent/step"); break;
		}
		case ECombatHttpStep::Accepted:
		case ECombatHttpStep::Executed:
		case ECombatHttpStep::ExecutedRetry:
		case ECombatHttpStep::ExecutedDuplicate:
		case ECombatHttpStep::LateAccepted:
		{
			const bool bAccepted = State->Step == ECombatHttpStep::Accepted || State->Step == ECombatHttpStep::LateAccepted;
			CompanionCombat::FReceipt Receipt = bAccepted ? State->AcceptedReceipt : State->ExecutedReceipt;
			if (State->Step == ECombatHttpStep::LateAccepted) { Receipt.Sequence = 3; }
			State->RequestId = State->Step == ECombatHttpStep::ExecutedRetry ? State->TerminalHttpId : NewCombatContractId();
			if (State->Step == ECombatHttpStep::Executed) { State->TerminalHttpId = State->RequestId; }
			Body = CompanionCombat::BuildExecutionBody(State->Binding, State->RequestId, Receipt); Path = TEXT("/tactical/executions"); break;
		}
		case ECombatHttpStep::InspectTerminal:
			Verb = TEXT("GET");
			Path = FString::Printf(TEXT("/directives/%s?save_id=%s&companion_id=%s&run_id=%s&run_binding_id=%s&service_instance_id=%s&memory_epoch=%s&session_id=%s&encounter_id=%s"),
				*State->BasicDirective.DirectiveId, *State->Binding.SaveId, *State->Binding.CompanionId, *State->Binding.RunId,
				*State->Binding.RunBindingId, *State->Binding.ServiceInstanceId, *State->Binding.MemoryEpoch, *State->Binding.RunId,
				*State->Binding.EncounterId); break;
		case ECombatHttpStep::Explosion:
			Body = AgentBody(TEXT("EIRIN burst")); Path = TEXT("/agent/step"); break;
		case ECombatHttpStep::EndRun:
			State->RequestId = NewCombatContractId(); Body = MakeShared<FJsonObject>();
			Body->SetStringField(TEXT("protocol_version"), TEXT("0.4")); Body->SetStringField(TEXT("request_id"), State->RequestId);
			Body->SetStringField(TEXT("save_id"), State->Binding.SaveId); Body->SetStringField(TEXT("service_instance_id"), State->Binding.ServiceInstanceId);
			Body->SetStringField(TEXT("run_id"), State->Binding.RunId); Body->SetStringField(TEXT("run_binding_id"), State->Binding.RunBindingId);
			Body->SetNumberField(TEXT("expected_control_revision"), State->Binding.ControlRevision); Path = TEXT("/runs/end"); break;
		default: State->Step = ECombatHttpStep::Done; return;
		}
		State->Request = FHttpModule::Get().CreateRequest(); State->Request->SetURL(State->Origin + TEXT("/v1/scoped") + Path);
		State->Request->SetVerb(Verb); State->Request->SetHeader(TEXT("Accept"), TEXT("application/json"));
		State->Request->SetTimeout(CombatHttpDeadline);
		if (Body.IsValid())
		{
			FString Json; FJsonSerializer::Serialize(Body.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
			State->Request->SetHeader(TEXT("Content-Type"), TEXT("application/json; charset=utf-8")); State->Request->SetContentAsString(Json);
		}
		State->StartedAt = FPlatformTime::Seconds(); State->bCompleted = false;
		State->Request->OnProcessRequestComplete().BindLambda([Weak = TWeakPtr<FCombatHttpState>(State)](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (const TSharedPtr<FCombatHttpState> Pinned = Weak.Pin())
			{
				Pinned->Response = Response; Pinned->bTransportSucceeded = bSucceeded; Pinned->bCompleted = true;
			}
		});
		if (!State->Request->ProcessRequest()) { State->Fail(TEXT("Could not submit loopback HTTP request.")); }
	}

	void Validate(const TSharedPtr<FJsonObject>& Root)
	{
		FString Error;
		switch (State->Step)
		{
		case ECombatHttpStep::Discover:
			if (!CompanionScoped::ParseContext(Root, CombatContractSaveId, TEXT("companion.alice"), TEXT("aesir"), State->Binding, Error)) { State->Fail(Error); return; }
			if (!State->Binding.RunId.IsEmpty()) { State->Fail(TEXT("Dedicated test save already has a run; refusing to replace it.")); return; }
			break;
		case ECombatHttpStep::Bind:
		{
			CompanionScoped::FBinding Updated;
			if (!CompanionScoped::ParseBoundControl(Root, State->Binding, State->RequestId, State->RunId, Updated, Error)) { State->Fail(Error); return; }
			State->Binding = Updated; State->bBound = true; break;
		}
		case ECombatHttpStep::Begin:
		case ECombatHttpStep::EndEncounter:
		{
			CompanionScoped::FBinding Updated;
			if (!CompanionCombat::ParseEncounterControl(Root, State->Binding, State->RequestId,
				State->Step == ECombatHttpStep::Begin ? State->EncounterId : FString(), Updated, Error)) { State->Fail(Error); return; }
			State->Binding = Updated; break;
		}
		case ECombatHttpStep::Basic:
		case ECombatHttpStep::BasicReplay:
		case ECombatHttpStep::Explosion:
		{
			FCompanionChatReply Reply; CompanionCombat::FDirective Directive; bool bHasDirective = false;
			const TMap<FString, FString> Catalog = {{TEXT("ability.alice.basic_attack"), TEXT("basic_attack")}, {TEXT("ability.alice.explosion"), TEXT("burst")}};
			if (!CompanionCombat::ValidateAgentResponse(Root, State->Binding, State->RequestId, State->SnapshotId,
				State->FirstSentAt, FPlatformTime::Seconds(), Catalog, Reply, Directive, bHasDirective, Error)) { State->Fail(Error); return; }
			const bool bExplosion = State->Step == ECombatHttpStep::Explosion;
			if (!bHasDirective || Directive.ActionType != (bExplosion ? TEXT("burst") : TEXT("basic_attack")) ||
				Directive.AbilityId != (bExplosion ? TEXT("ability.alice.explosion") : TEXT("ability.alice.basic_attack")))
			{
				State->Fail(TEXT("Service did not return the advertised formal combat action and ability.")); return;
			}
			if (State->Step == ECombatHttpStep::Basic)
			{
				State->BasicDirective = Directive;
				auto& Receipt = State->AcceptedReceipt;
				Receipt.DirectiveId = Directive.DirectiveId; Receipt.RequestId = Directive.RequestId;
				Receipt.AbilityId = Directive.AbilityId; Receipt.PolicyRevision = Directive.PolicyRevision;
				Receipt.Result = CompanionCombat::EReceiptResult::Accepted; Receipt.Sequence = 1; Receipt.ReasonCode = TEXT("CONTRACT_FIXTURE_ACCEPTED");
				State->ExecutedReceipt = Receipt; State->ExecutedReceipt.Result = CompanionCombat::EReceiptResult::Executed;
				State->ExecutedReceipt.Sequence = 2; State->ExecutedReceipt.ReasonCode = TEXT("CONTRACT_FIXTURE_EXECUTED");
			}
			if (State->Step == ECombatHttpStep::BasicReplay)
			{
				if (Directive.DirectiveId != State->BasicDirective.DirectiveId ||
					Directive.ValidUntilSeconds > State->BasicDirective.ValidUntilSeconds + 0.001)
				{
					State->Fail(TEXT("Replayed request changed directive identity or extended its original execution deadline.")); return;
				}
				State->Test->TestFalse(TEXT("A cached response cannot execute after its original deadline"),
					CompanionCombat::ValidateAgentResponse(Root, State->Binding, State->RequestId, State->SnapshotId,
						State->BasicFirstSentAt, State->BasicDirective.ValidUntilSeconds + 1.0, Catalog, Reply, Directive, bHasDirective, Error));
			}
			break;
		}
		case ECombatHttpStep::Accepted:
		case ECombatHttpStep::Executed:
		case ECombatHttpStep::ExecutedRetry:
		case ECombatHttpStep::ExecutedDuplicate:
		case ECombatHttpStep::LateAccepted:
		{
			const bool bIgnored = State->Step == ECombatHttpStep::ExecutedDuplicate || State->Step == ECombatHttpStep::LateAccepted;
			if (!CompanionCombat::ValidateExecutionResponse(Root, State->Binding, State->RequestId, bIgnored ? 0 : 1, Error)) { State->Fail(Error); return; }
			if (!bIgnored && Root->GetNumberField(TEXT("stored")) != 1.0) { State->Fail(TEXT("First receipt or identical HTTP replay did not confirm storage.")); return; }
			break;
		}
		case ECombatHttpStep::InspectTerminal:
		{
			FString Result; bool bTerminal = false; double Sequence = -1; double Count = -1;
			FString DirectiveId; FString OriginRequestId; FString RunId; FString EncounterId;
			if (!Root->TryGetStringField(TEXT("state"), Result) || Result != TEXT("executed") ||
				!Root->TryGetBoolField(TEXT("terminal"), bTerminal) || !bTerminal || !Root->TryGetNumberField(TEXT("sequence"), Sequence) || Sequence != 2.0 ||
				!Root->TryGetNumberField(TEXT("receipt_count"), Count) || Count != 2.0 ||
				!Root->TryGetStringField(TEXT("directive_id"), DirectiveId) || DirectiveId != State->BasicDirective.DirectiveId ||
				!Root->TryGetStringField(TEXT("origin_request_id"), OriginRequestId) || OriginRequestId != State->BasicRequestId ||
				!Root->TryGetStringField(TEXT("run_id"), RunId) || RunId != State->Binding.RunId ||
				!Root->TryGetStringField(TEXT("encounter_id"), EncounterId) || EncounterId != State->Binding.EncounterId)
			{
				State->Fail(TEXT("Duplicate or late receipts changed the executed terminal or its sequence.")); return;
			}
			break;
		}
		case ECombatHttpStep::EndRun:
		{
			const auto StringEquals = [](const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, const FString& Expected)
			{
				FString Value; return Object.IsValid() && Object->TryGetStringField(Field, Value) && Value == Expected;
			};
			const TSharedPtr<FJsonObject>* Scope = nullptr; double Revision = -1;
			bool bCleared = true;
			for (const TCHAR* Field : {TEXT("run_id"), TEXT("run_binding_id"), TEXT("encounter_id")})
			{
				const auto Value = Root->TryGetField(Field); bCleared &= Value.IsValid() && Value->Type == EJson::Null;
			}
			if (!StringEquals(Root, TEXT("protocol_version"), TEXT("0.4")) || !StringEquals(Root, TEXT("request_id"), State->RequestId) ||
				!StringEquals(Root, TEXT("service_instance_id"), State->Binding.ServiceInstanceId) || !Root->TryGetObjectField(TEXT("scope"), Scope) ||
				!StringEquals(*Scope, TEXT("game_id"), State->Binding.GameId) || !StringEquals(*Scope, TEXT("player_id"), State->Binding.PlayerId) ||
				!StringEquals(*Scope, TEXT("save_id"), State->Binding.SaveId) || !bCleared || !Root->TryGetNumberField(TEXT("control_revision"), Revision) ||
				Revision != static_cast<double>(State->Binding.ControlRevision + 1)) { State->Fail(TEXT("Run cleanup did not confirm its captured scope, revision and cleared binding.")); return; }
			State->bBound = false; State->Step = ECombatHttpStep::Done;
			State->Test->AddInfo(State->bFailed ? TEXT("Combat contract run cleaned up after an earlier failure.") :
				TEXT("Combat HTTP contract passed: scoped encounter CAS, formal basic attack/explosion, stable replay/deadline, ordered simulated receipts, terminal dedup and cleanup. This fixture does not assert GAS damage."));
			return;
		}
		default: break;
		}
		State->Step = static_cast<ECombatHttpStep>(static_cast<uint8>(State->Step) + 1);
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatHttpContractTest,
	"Aesir.Companion.HttpContract.CombatExecutionReceipts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionCombatHttpContractTest::RunTest(const FString&)
{
	FString Origin = FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_NPC_CONTRACT_URL")).TrimStartAndEnd();
	if (Origin.IsEmpty())
	{
		AddInfo(TEXT("Skipped combat HTTP contract: AESIR_NPC_CONTRACT_URL is unset. Requires a disposable rule/mock service and explicitly authorized dedicated test save.")); return true;
	}
	Origin.RemoveFromEnd(TEXT("/"));
	if (!CombatLoopbackOrigin(Origin))
	{
		AddError(TEXT("AESIR_NPC_CONTRACT_URL must be a plain HTTP loopback origin with an explicit port and no credentials, path or query.")); return false;
	}
	auto State = MakeShared<FCombatHttpState>(); State->Test = this; State->Origin = Origin;
	ADD_LATENT_AUTOMATION_COMMAND(FCompanionCombatHttpCommand(State));
	return true;
}

#endif
