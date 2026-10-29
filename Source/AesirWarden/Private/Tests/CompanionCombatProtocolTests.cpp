#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Services/Companion/CompanionChatSubsystem.h"
#include "Services/Companion/CompanionCombatProtocol.h"

namespace CompanionCombatTests
{
const FString RequestId = TEXT("11111111-1111-4111-8111-111111111111");
const FString HttpRequestId = TEXT("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
const FString SnapshotId = TEXT("88888888-8888-4888-8888-888888888888");
const FString EncounterId = TEXT("99999999-9999-4999-8999-999999999999");
const FString OtherId = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd");

CompanionScoped::FBinding Binding()
{
	CompanionScoped::FBinding Result;
	Result.GameId = TEXT("aesir");
	Result.PlayerId = TEXT("77777777-7777-4777-8777-777777777777");
	Result.SaveId = TEXT("22222222-2222-4222-8222-222222222222");
	Result.CompanionId = TEXT("companion.alice");
	Result.ServiceInstanceId = TEXT("44444444-4444-4444-8444-444444444444");
	Result.RunId = TEXT("33333333-3333-4333-8333-333333333333");
	Result.RunBindingId = TEXT("55555555-5555-4555-8555-555555555555");
	Result.MemoryEpoch = TEXT("66666666-6666-4666-8666-666666666666");
	Result.EncounterId = EncounterId;
	Result.ControlRevision = 1;
	Result.EncounterRevision = 1;
	return Result;
}

TMap<FString, FString> CapabilityActions()
{
	return {{TEXT("ability.alice.basic_attack"), TEXT("basic_attack")}, {TEXT("ability.alice.explosion"), TEXT("burst")}};
}

TSharedPtr<FJsonObject> Child(const TSharedPtr<FJsonObject>& Parent, const TCHAR* Key)
{
	return Parent->GetObjectField(Key);
}

TSharedPtr<FJsonObject> Response()
{
	const FString Json = TEXT(R"json({
  "protocol_version":"0.4","request_id":"11111111-1111-4111-8111-111111111111",
  "service_instance_id":"44444444-4444-4444-8444-444444444444",
  "run_id":"33333333-3333-4333-8333-333333333333",
  "run_binding_id":"55555555-5555-4555-8555-555555555555",
  "memory_epoch":"66666666-6666-4666-8666-666666666666",
  "scope":{"game_id":"aesir","player_id":"77777777-7777-4777-8777-777777777777",
    "save_id":"22222222-2222-4222-8222-222222222222","companion_id":"companion.alice"},
  "session_id":"33333333-3333-4333-8333-333333333333",
  "encounter_id":"99999999-9999-4999-8999-999999999999",
  "used_snapshot_id":"88888888-8888-4888-8888-888888888888",
  "timing":{"valid_for_ms":2000},"action":"directive","reply_text":"Ready.",
  "directive":{"protocol_version":"0.4","directive_id":"bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb",
    "agent_id":"companion.alice","domain":"combat","action_type":"burst","priority":50,
    "expires":{"type":"before_seconds","remaining_seconds":2},"source":"player_command",
    "reason_codes":["EXPLOSION_READY"],"policy_revision":"combat-test",
    "payload":{"ability_id":"ability.alice.explosion","target_id":"encounter.primary_hostile"},"presentation":null},
  "observability":{"source":"rule","reason_codes":["EXPLOSION_READY"],
    "used_snapshot_id":"88888888-8888-4888-8888-888888888888"}
})json");
	TSharedPtr<FJsonObject> Root;
	FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root);
	return Root;
}

bool Validate(const TSharedPtr<FJsonObject>& Root, double Now = 100.5)
{
	FCompanionChatReply Reply;
	CompanionCombat::FDirective Directive;
	bool bHasDirective = false;
	FString Error;
	return CompanionCombat::ValidateAgentResponse(Root, Binding(), RequestId, SnapshotId, 100.0, Now,
		CapabilityActions(), Reply, Directive, bHasDirective, Error);
}

TSharedPtr<FJsonObject> ControlResponse(const FString& NewEncounterId, int64 EncounterRevision)
{
	const auto B = Binding();
	auto Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("protocol_version"), TEXT("0.4"));
	Root->SetStringField(TEXT("request_id"), HttpRequestId);
	Root->SetStringField(TEXT("service_instance_id"), B.ServiceInstanceId);
	Root->SetStringField(TEXT("run_id"), B.RunId);
	Root->SetStringField(TEXT("run_binding_id"), B.RunBindingId);
	Root->SetNumberField(TEXT("control_revision"), B.ControlRevision);
	Root->SetNumberField(TEXT("encounter_revision"), EncounterRevision);
	if (NewEncounterId.IsEmpty()) { Root->SetField(TEXT("encounter_id"), MakeShared<FJsonValueNull>()); }
	else { Root->SetStringField(TEXT("encounter_id"), NewEncounterId); }
	auto Scope = MakeShared<FJsonObject>();
	Scope->SetStringField(TEXT("game_id"), B.GameId);
	Scope->SetStringField(TEXT("player_id"), B.PlayerId);
	Scope->SetStringField(TEXT("save_id"), B.SaveId);
	Root->SetObjectField(TEXT("scope"), Scope);
	return Root;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatScopeTest,
	"Aesir.Companion.CombatProtocol.ScopeAndCapabilities", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionCombatScopeTest::RunTest(const FString&)
{
	using namespace CompanionCombatTests;
	TestTrue(TEXT("Advertised explosion action passes strict combat validation"), Validate(Response()));
	for (const TCHAR* Key : {TEXT("request_id"), TEXT("service_instance_id"), TEXT("run_id"), TEXT("run_binding_id"),
		TEXT("memory_epoch"), TEXT("session_id"), TEXT("encounter_id"), TEXT("used_snapshot_id")})
	{
		auto Root = Response();
		Root->SetStringField(Key, OtherId);
		TestFalse(FString::Printf(TEXT("Reject a stale or unrelated %s"), Key), Validate(Root));
	}
	for (const TCHAR* Key : {TEXT("player_id"), TEXT("save_id")})
	{
		auto Root = Response();
		Child(Root, TEXT("scope"))->SetStringField(Key, OtherId);
		TestFalse(FString::Printf(TEXT("Reject a different %s"), Key), Validate(Root));
	}
	auto Root = Response();
	Child(Root, TEXT("scope"))->SetStringField(TEXT("companion_id"), TEXT("companion.bruno"));
	TestFalse(TEXT("Another companion cannot consume the response"), Validate(Root));
	Root = Response();
	Root->SetField(TEXT("encounter_id"), MakeShared<FJsonValueNull>());
	TestFalse(TEXT("Combat requires an active matching encounter"), Validate(Root));
	Root = Response();
	Child(Child(Root, TEXT("directive")), TEXT("payload"))->SetStringField(TEXT("ability_id"), TEXT("ability.alice.basic_attack"));
	TestFalse(TEXT("A basic attack cannot masquerade as an explosion burst"), Validate(Root));
	Child(Root, TEXT("directive"))->SetStringField(TEXT("action_type"), TEXT("basic_attack"));
	TestTrue(TEXT("The published basic attack matches its advertised ability"), Validate(Root));
	Child(Root, TEXT("directive"))->SetStringField(TEXT("action_type"), TEXT("cast_ability"));
	TestFalse(TEXT("The unpublished generic cast_ability action is rejected"), Validate(Root));
	Root = Response();
	Child(Child(Root, TEXT("directive")), TEXT("payload"))->SetStringField(TEXT("target_id"), TEXT("party.player"));
	TestFalse(TEXT("Offensive ability cannot target the player"), Validate(Root));
	Root = Response();
	Child(Child(Root, TEXT("directive")), TEXT("payload"))->SetStringField(TEXT("x"), TEXT("1000"));
	TestFalse(TEXT("Combat payload cannot smuggle movement or other parameters"), Validate(Root));
	Root = Response();
	Child(Child(Root, TEXT("directive")), TEXT("payload"))->SetStringField(TEXT("ability_id"), TEXT("ability.alice.major_heal"));
	TestFalse(TEXT("Unimplemented abilities are rejected even if the service knows them"), Validate(Root));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatTimingTest,
	"Aesir.Companion.CombatProtocol.FirstSendExpiry", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionCombatTimingTest::RunTest(const FString&)
{
	using namespace CompanionCombatTests;
	using namespace CompanionCombat;
	auto Root = Response();
	FCompanionChatReply Reply;
	FDirective Directive;
	bool bHasDirective = false;
	FString Error;
	TestTrue(TEXT("Valid response produces a captured combat binding"), ValidateAgentResponse(Root, Binding(), RequestId,
		SnapshotId, 100.0, 100.5, CapabilityActions(), Reply, Directive, bHasDirective, Error));
	TestTrue(TEXT("Combat output has an executable identity"), bHasDirective && !Directive.DirectiveId.IsEmpty());
	TestEqual(TEXT("Output captures the encounter instead of borrowing future state"), Directive.Binding.EncounterId, EncounterId);
	TestEqual(TEXT("Deadline starts at first send"), Directive.ValidUntilSeconds, 102.0);
	TestFalse(TEXT("Cached reply cannot execute at the original deadline"), Validate(Root, 102.0));
	TestTrue(TEXT("A fully validated expired directive can reach only the executor expiry gate"),
		ValidateAgentResponse(Root, Binding(), RequestId, SnapshotId, 100.0, 102.0,
			CapabilityActions(), Reply, Directive, bHasDirective, Error, true));
	TestTrue(TEXT("Expiry reporting retains the past deadline without extending it"),
		bHasDirective && Directive.ValidUntilSeconds == 102.0);
	auto WrongScope = Response();
	WrongScope->SetStringField(TEXT("run_binding_id"), OtherId);
	TestFalse(TEXT("Expiry reporting cannot bypass binding validation"),
		ValidateAgentResponse(WrongScope, Binding(), RequestId, SnapshotId, 100.0, 103.0,
			CapabilityActions(), Reply, Directive, bHasDirective, Error, true));
	Child(Child(Root, TEXT("directive")), TEXT("expires"))->SetNumberField(TEXT("remaining_seconds"), 0.1);
	TestTrue(TEXT("Short action can execute before its own deadline"), Validate(Root, 100.05));
	TestFalse(TEXT("Response budget cannot extend a short action deadline"), Validate(Root, 100.15));
	Root = Response();
	auto Expires = MakeShared<FJsonObject>();
	Expires->SetStringField(TEXT("type"), TEXT("encounter_end"));
	Child(Root, TEXT("directive"))->SetObjectField(TEXT("expires"), Expires);
	TestTrue(TEXT("Published encounter_end expiry is understood"), Validate(Root));
	TestFalse(TEXT("Encounter expiry does not erase first-send response freshness"), Validate(Root, 102.0));
	Root->SetStringField(TEXT("action"), TEXT("none"));
	Root->SetField(TEXT("directive"), MakeShared<FJsonValueNull>());
	TestTrue(TEXT("A no-action response is valid without fabricating an execution"), ValidateAgentResponse(Root, Binding(), RequestId,
		SnapshotId, 100.0, 100.5, CapabilityActions(), Reply, Directive, bHasDirective, Error));
	TestFalse(TEXT("No-action output is not executable"), bHasDirective);
	TestFalse(TEXT("Expiry reporting does not revive expired presentation-only responses"),
		ValidateAgentResponse(Root, Binding(), RequestId, SnapshotId, 100.0, 103.0,
			CapabilityActions(), Reply, Directive, bHasDirective, Error, true));
	TestTrue(TEXT("No-action output clears an earlier executable identity"), Directive.DirectiveId.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatControlReceiptTest,
	"Aesir.Companion.CombatProtocol.ControlAndReceipts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionCombatControlReceiptTest::RunTest(const FString&)
{
	using namespace CompanionCombatTests;
	using namespace CompanionCombat;
	auto Before = Binding();
	Before.EncounterId.Reset();
	Before.EncounterRevision = 0;
	auto Body = BuildEncounterBody(Before, HttpRequestId, EncounterId);
	TestEqual(TEXT("Begin requests an encounter operation"), Body->GetStringField(TEXT("op")), FString(TEXT("begin")));
	TestTrue(TEXT("First encounter uses explicit null expected ID"), Body->TryGetField(TEXT("expected_encounter_id"))->Type == EJson::Null);
	TestFalse(TEXT("Control envelope does not invent a memory epoch"), Body->HasField(TEXT("memory_epoch")));
	TestFalse(TEXT("Control envelope does not invent world context or timing"), Body->HasField(TEXT("world_context")) || Body->HasField(TEXT("timing")));
	FString Error;
	CompanionScoped::FBinding After;
	auto Root = ControlResponse(EncounterId, 1);
	TestTrue(TEXT("Begin validates exactly the expected CAS post-state"), ParseEncounterControl(Root, Before, HttpRequestId, EncounterId, After, Error));
	TestEqual(TEXT("Encounter control preserves the run control revision"), After.ControlRevision, Before.ControlRevision);
	Root->SetNumberField(TEXT("encounter_revision"), 2);
	TestFalse(TEXT("Unrelated newer encounter state is not accepted as this operation"), ParseEncounterControl(Root, Before, HttpRequestId, EncounterId, After, Error));
	Root = ControlResponse(FString(), 2);
	TestTrue(TEXT("End reports a null encounter without resetting its revision"), ParseEncounterControl(Root, Binding(), HttpRequestId, FString(), After, Error));
	TestTrue(TEXT("End clears only the active encounter"), After.EncounterId.IsEmpty() && After.EncounterRevision == 2);
	Root->SetStringField(TEXT("run_binding_id"), OtherId);
	TestFalse(TEXT("Control response cannot rotate the run binding"), ParseEncounterControl(Root, Binding(), HttpRequestId, FString(), After, Error));

	FReceipt Receipt;
	Receipt.DirectiveId = TEXT("bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb");
	Receipt.RequestId = RequestId;
	Receipt.AbilityId = TEXT("ability.alice.explosion");
	Receipt.PolicyRevision = TEXT("combat-test");
	Receipt.Result = EReceiptResult::Executed;
	Receipt.Sequence = 1;
	Body = BuildExecutionBody(Binding(), HttpRequestId, Receipt);
	auto Item = Child(Body, TEXT("receipt"));
	TestEqual(TEXT("Receipt order ID is the service directive ID"), Item->GetStringField(TEXT("order_id")), Receipt.DirectiveId);
	TestEqual(TEXT("Receipt preserves the origin request rather than the HTTP request ID"), Item->GetStringField(TEXT("request_id")), RequestId);
	TestEqual(TEXT("Executed is the published UE-reported result"), Item->GetStringField(TEXT("result")), FString(TEXT("executed")));
	TestEqual(TEXT("Both envelope and receipt name the same encounter"), Item->GetStringField(TEXT("encounter_id")), Body->GetStringField(TEXT("encounter_id")));
	TestFalse(TEXT("Receipt envelope has no request timing or snapshot"), Body->HasField(TEXT("timing")) || Body->HasField(TEXT("world_context")));
	TestFalse(TEXT("Client does not invent the server receive timestamp"), Item->HasField(TEXT("received_at")));
	const auto Replayed = BuildExecutionBody(Binding(), HttpRequestId, Receipt);
	TestEqual(TEXT("A retry preserves reported_at and sequence semantics"), Child(Replayed, TEXT("receipt"))->GetStringField(TEXT("reported_at")), Item->GetStringField(TEXT("reported_at")));
	Root = Response();
	for (const TCHAR* Key : {TEXT("timing"), TEXT("action"), TEXT("directive"), TEXT("reply_text"), TEXT("observability")}) { Root->RemoveField(Key); }
	Root->SetStringField(TEXT("request_id"), HttpRequestId);
	Root->SetField(TEXT("used_snapshot_id"), MakeShared<FJsonValueNull>());
	Root->SetNumberField(TEXT("stored"), 1);
	TestTrue(TEXT("A captured execution acknowledgement validates"), ValidateExecutionResponse(Root, Binding(), HttpRequestId, 1, Error));
	Root->SetNumberField(TEXT("stored"), 0);
	TestTrue(TEXT("A duplicate receipt may legitimately store zero new rows"), ValidateExecutionResponse(Root, Binding(), HttpRequestId, 1, Error));
	Root->SetNumberField(TEXT("stored"), 2);
	TestFalse(TEXT("Server cannot acknowledge more receipts than were sent"), ValidateExecutionResponse(Root, Binding(), HttpRequestId, 1, Error));
	for (const EReceiptResult Terminal : {EReceiptResult::Executed, EReceiptResult::Rejected, EReceiptResult::Expired, EReceiptResult::Cancelled})
	{
		TestTrue(TEXT("Accepted can transition to a published terminal result"), CanTransition(EReceiptResult::Accepted, Terminal));
		TestTrue(TEXT("Repeating a terminal result is idempotent"), CanTransition(Terminal, Terminal));
		TestFalse(TEXT("Late accepted cannot regress a terminal result"), CanTransition(Terminal, EReceiptResult::Accepted));
		for (const EReceiptResult OtherTerminal : {EReceiptResult::Executed, EReceiptResult::Rejected, EReceiptResult::Expired, EReceiptResult::Cancelled})
			if (Terminal != OtherTerminal) { TestFalse(TEXT("A conflicting terminal result is rejected"), CanTransition(Terminal, OtherTerminal)); }
	}
	return true;
}

#endif
