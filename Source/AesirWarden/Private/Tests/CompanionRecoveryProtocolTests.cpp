#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Services/Companion/CompanionRecoveryProtocol.h"

#include <limits>

namespace CompanionRecoveryTests
{
const FString HttpId = TEXT("11111111-1111-4111-8111-111111111111");
const FString OtherId = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd");
const FString Generation = TEXT("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");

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
	Result.EncounterId = TEXT("88888888-8888-4888-8888-888888888888");
	return Result;
}

CompanionCombat::FReceipt Receipt()
{
	CompanionCombat::FReceipt Result;
	Result.DirectiveId = TEXT("99999999-9999-4999-8999-999999999999");
	Result.RequestId = HttpId;
	Result.AbilityId = TEXT("ability.alice.basic_attack");
	Result.ReasonCode = TEXT("GAS_DAMAGE_APPLIED");
	Result.PolicyRevision = TEXT("combat-test");
	Result.ReportedAt = TEXT("2026-10-29T07:16:26.221Z");
	Result.Result = CompanionCombat::EReceiptResult::Executed;
	Result.Sequence = 2;
	return Result;
}

TSharedPtr<FJsonObject> Json(const FString& Text)
{
	TSharedPtr<FJsonObject> Root;
	FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root);
	return Root;
}

// Embedded service recovery goldens keep these tests independent of ignored service mirrors.
TSharedPtr<FJsonObject> State()
{
	return Json(TEXT(R"json({
  "protocol_version":"0.4",
  "scope":{"game_id":"aesir","player_id":"77777777-7777-4777-8777-777777777777",
    "save_id":"22222222-2222-4222-8222-222222222222","companion_id":"companion.alice"},
  "service_instance_id":"44444444-4444-4444-8444-444444444444","state_version":7,
  "save_generation":"aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa","memory_epoch":"66666666-6666-4666-8666-666666666666",
  "memory":{"short_term":[],"summaries":[],"archive":[],"impressions":[]},"relationship":null
})json"));
}

TSharedPtr<FJsonObject> Archive()
{
	return Json(TEXT(R"json({
  "protocol_version":"0.4",
  "scope":{"game_id":"aesir","player_id":"77777777-7777-4777-8777-777777777777",
    "save_id":"22222222-2222-4222-8222-222222222222","companion_id":"companion.alice"},
  "service_instance_id":"44444444-4444-4444-8444-444444444444","state_version":8,
  "request_id":"11111111-1111-4111-8111-111111111111",
  "origin_run_id":"33333333-3333-4333-8333-333333333333","stored":1,"duplicate":false
})json"));
}

TSharedPtr<FJsonObject> Historical()
{
	return Json(TEXT(R"json({
  "protocol_version":"0.4",
  "scope":{"game_id":"aesir","player_id":"77777777-7777-4777-8777-777777777777",
    "save_id":"22222222-2222-4222-8222-222222222222","companion_id":"companion.alice"},
  "service_instance_id":"44444444-4444-4444-8444-444444444444","state_version":7,
  "directive_id":"99999999-9999-4999-8999-999999999999",
  "origin_request_id":"11111111-1111-4111-8111-111111111111",
  "run_id":"33333333-3333-4333-8333-333333333333","state":"issued","last_result":null,
  "terminal":false,"sequence":null,"receipt_count":0,
  "origin_service_instance_id":"44444444-4444-4444-8444-444444444444",
  "origin_memory_epoch":"66666666-6666-4666-8666-666666666666"
})json"));
}

void SetHistoricalResult(const TSharedPtr<FJsonObject>& Root, const TCHAR* Result, int64 Sequence)
{
	Root->SetStringField(TEXT("state"), Result);
	Root->SetStringField(TEXT("last_result"), Result);
	Root->SetBoolField(TEXT("terminal"), FCString::Strcmp(Result, TEXT("accepted")) != 0);
	Root->SetNumberField(TEXT("sequence"), Sequence);
	Root->SetNumberField(TEXT("receipt_count"), Sequence);
}

bool ParseState(const TSharedPtr<FJsonObject>& Root)
{
	CompanionRecovery::FState Out;
	FString Error;
	return CompanionRecovery::ParseState(Root, Binding(), Out, Error);
}

bool ParseArchive(const TSharedPtr<FJsonObject>& Root)
{
	int64 Version = -1;
	bool bDuplicate = false;
	FString Error;
	return CompanionRecovery::ParseReceiptArchive(Root, Binding(), HttpId, Version, bDuplicate, Error);
}

bool ValidateHistory(const TSharedPtr<FJsonObject>& Root, const CompanionCombat::FReceipt& Local = Receipt())
{
	FString Error;
	return CompanionRecovery::ValidateHistoricalDirective(Root, Binding(), Local, Error);
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryStateMetadataTest,
	"Aesir.Companion.Recovery.Protocol.StateMetadata", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryStateMetadataTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	CompanionRecovery::FState Out;
	FString Error;
	TestTrue(TEXT("Published recovery/state golden parses"), CompanionRecovery::ParseState(State(), Binding(), Out, Error));
	TestEqual(TEXT("Authoritative generation is retained"), Out.SaveGeneration, Generation);
	TestEqual(TEXT("Authoritative epoch is retained"), Out.MemoryEpoch, Binding().MemoryEpoch);
	TestEqual(TEXT("Authoritative version is retained"), Out.StateVersion, static_cast<int64>(7));
	auto Root = State();
	const auto Populated = Json(TEXT(R"json({
  "memory":{"short_term":[{"entry_id":"bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb","content":"A shared experience.",
    "importance":"normal","source":"shared_experience","game_time":"day-1","real_time":"2026-10-29T07:16:26Z","tags":["combat"]}],
    "summaries":[],"archive":[],"impressions":[{"topic":"training","mention_count":2,"salient":true,"salience_boost":2.5,
      "origin":"player","first_seen":"2026-10-29T07:16:26Z","last_seen":"2026-10-29T07:16:26Z","weight":1.5}]},
  "relationship":{"value":23,"stage":"neutral","day":"2026-10-29","daily_net":3,
    "recent_events":[{"event_type":"shared_victory","occurred_at":"2026-10-29T07:16:26Z","delta":3}],
    "last_event_at":{"shared_victory":"2026-10-29T07:16:26Z"}}
})json"));
	Root->SetObjectField(TEXT("memory"), Populated->GetObjectField(TEXT("memory")));
	Root->SetObjectField(TEXT("relationship"), Populated->GetObjectField(TEXT("relationship")));
	TestTrue(TEXT("Populated authoritative snapshots are validated without becoming local score or memory writes"), ParseState(Root));
	Root->GetObjectField(TEXT("memory"))->GetArrayField(TEXT("short_term"))[0]->AsObject()->SetStringField(TEXT("importance"), TEXT("execute"));
	TestFalse(TEXT("Memory entries retain the published enum boundary"), ParseState(Root));
	Root = State();
	Root->SetStringField(TEXT("memory_epoch"), OtherId);
	TestTrue(TEXT("A reset's authoritative epoch is not relabelled as the local old epoch"),
		CompanionRecovery::ParseState(Root, Binding(), Out, Error));
	TestEqual(TEXT("Changed epoch survives as metadata"), Out.MemoryEpoch, OtherId);
	Root->SetStringField(TEXT("save_generation"), OtherId);
	TestTrue(TEXT("A new authoritative generation can be detected by the caller"),
		CompanionRecovery::ParseState(Root, Binding(), Out, Error));
	TestEqual(TEXT("Generation is not copied from a guessed local value"), Out.SaveGeneration, OtherId);
	Root->SetStringField(TEXT("service_instance_id"), OtherId);
	TestFalse(TEXT("A fresh state fetch requires the discovered current instance"),
		CompanionRecovery::ParseState(Root, Binding(), Out, Error));
	TestTrue(TEXT("Failed state parsing clears old metadata"), Out.SaveGeneration.IsEmpty() && Out.MemoryEpoch.IsEmpty() &&
		Out.ServiceInstanceId.IsEmpty() && Out.StateVersion == 0);
	TestFalse(TEXT("Malformed state reports a fixed diagnostic"), Error.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryScopeTest,
	"Aesir.Companion.Recovery.Protocol.ScopeAndIdentity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryScopeTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	for (const TCHAR* Key : {TEXT("game_id"), TEXT("player_id"), TEXT("save_id"), TEXT("companion_id")})
	{
		auto Root = State();
		Root->GetObjectField(TEXT("scope"))->SetStringField(Key, OtherId);
		TestFalse(FString::Printf(TEXT("State rejects another %s"), Key), ParseState(Root));
		Root = Archive();
		Root->GetObjectField(TEXT("scope"))->SetStringField(Key, OtherId);
		TestFalse(FString::Printf(TEXT("Archive rejects another %s"), Key), ParseArchive(Root));
		Root = Historical();
		Root->GetObjectField(TEXT("scope"))->SetStringField(Key, OtherId);
		TestFalse(FString::Printf(TEXT("History rejects another %s"), Key), ValidateHistory(Root));
	}
	for (const TCHAR* Key : {TEXT("save_generation"), TEXT("memory_epoch"), TEXT("service_instance_id")})
	{
		auto Root = State();
		Root->SetStringField(Key, TEXT("not-a-uuid"));
		TestFalse(FString::Printf(TEXT("State requires UUID %s"), Key), ParseState(Root));
	}
	auto Root = State();
	Root->GetObjectField(TEXT("scope"))->SetStringField(TEXT("run_id"), Binding().RunId);
	TestFalse(TEXT("NPC scope cannot contain invented run fields"), ParseState(Root));
	Root = State();
	Root->GetObjectField(TEXT("scope"))->RemoveField(TEXT("companion_id"));
	TestFalse(TEXT("A partial three-part scope is not an NPC scope"), ParseState(Root));
	Root = State();
	Root->SetStringField(TEXT("protocol_version"), TEXT("0.3"));
	TestFalse(TEXT("Legacy state is rejected"), ParseState(Root));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryIntegerTest,
	"Aesir.Companion.Recovery.Protocol.ExactIntegerBounds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryIntegerTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	for (const double Invalid : {-1.0, 1.25, 9007199254740992.0, std::numeric_limits<double>::infinity(),
		std::numeric_limits<double>::quiet_NaN()})
	{
		auto Root = State(); Root->SetNumberField(TEXT("state_version"), Invalid);
		TestFalse(TEXT("State version rejects negative/fractional/unsafe/nonfinite values"), ParseState(Root));
		Root = Archive(); Root->SetNumberField(TEXT("state_version"), Invalid);
		TestFalse(TEXT("Archive version rejects negative/fractional/unsafe/nonfinite values"), ParseArchive(Root));
		Root = Historical(); Root->SetNumberField(TEXT("state_version"), Invalid);
		TestFalse(TEXT("Historical version rejects negative/fractional/unsafe/nonfinite values"), ValidateHistory(Root));
		Root = Archive(); Root->SetNumberField(TEXT("stored"), Invalid);
		TestFalse(TEXT("Archive count rejects malformed integers"), ParseArchive(Root));
		Root = Historical(); Root->SetNumberField(TEXT("receipt_count"), Invalid);
		TestFalse(TEXT("Historical count rejects malformed integers"), ValidateHistory(Root));
	}
	auto Root = State(); Root->SetNumberField(TEXT("state_version"), 9007199254740991.0);
	TestTrue(TEXT("Largest exact JSON integer is supported"), ParseState(Root));
	Root->SetNumberField(TEXT("state_version"), 0);
	TestTrue(TEXT("Version zero is a valid authoritative state"), ParseState(Root));
	Root->SetBoolField(TEXT("state_version"), true);
	TestFalse(TEXT("Boolean is not an integer version"), ParseState(Root));
	Root->SetStringField(TEXT("state_version"), TEXT("7"));
	TestFalse(TEXT("Numeric text is not an integer version"), ParseState(Root));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryArchiveBodyTest,
	"Aesir.Companion.Recovery.Protocol.StableArchiveBody", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryArchiveBodyTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	const auto Origin = Binding();
	auto Local = Receipt();
	Local.RequestId = TEXT("cccccccc-cccc-4ccc-8ccc-cccccccccccc");
	const auto Body = CompanionRecovery::BuildReceiptArchive(Origin, Local, HttpId, Generation, 7);
	TestEqual(TEXT("Archive has only the published request fields"), Body->Values.Num(), 9);
	TestEqual(TEXT("Archive preserves origin run"), Body->GetStringField(TEXT("origin_run_id")), Origin.RunId);
	TestEqual(TEXT("Archive preserves origin epoch after a reset"), Body->GetStringField(TEXT("origin_memory_epoch")), Origin.MemoryEpoch);
	TestEqual(TEXT("Archive uses the authoritative save generation"), Body->GetStringField(TEXT("save_generation")), Generation);
	TestEqual(TEXT("Archive uses the captured HTTP request ID"), Body->GetStringField(TEXT("request_id")), HttpId);
	TestEqual(TEXT("Archive uses a version CAS, not an invented cursor"), Body->GetNumberField(TEXT("expected_state_version")), 7.0);
	const auto& Items = Body->GetArrayField(TEXT("receipts"));
	TestEqual(TEXT("One real receipt is sent"), Items.Num(), 1);
	if (Items.Num() != 1 || !Items[0].IsValid()) { return false; }
	const auto Item = Items[0]->AsObject();
	const auto ExecutionItem = CompanionCombat::BuildExecutionBody(Origin, HttpId, Local)->GetObjectField(TEXT("receipt"));
	FString ActualJson, ExpectedJson;
	FJsonSerializer::Serialize(Item.ToSharedRef(), TJsonWriterFactory<>::Create(&ActualJson));
	FJsonSerializer::Serialize(ExecutionItem.ToSharedRef(), TJsonWriterFactory<>::Create(&ExpectedJson));
	TestEqual(TEXT("Archive reuses the existing receipt schema verbatim"), ActualJson, ExpectedJson);
	TestEqual(TEXT("Stable reported_at is not regenerated"), Item->GetStringField(TEXT("reported_at")), Local.ReportedAt);
	TestEqual(TEXT("Directive is the receipt order identity"), Item->GetStringField(TEXT("order_id")), Local.DirectiveId);
	TestEqual(TEXT("Original player command ID stays separate from archive HTTP ID"), Item->GetStringField(TEXT("request_id")), Local.RequestId);
	TestTrue(TEXT("Fixture exercises distinct original and archive request identities"), Local.RequestId != HttpId);
	TestEqual(TEXT("Original encounter survives archival"), Item->GetStringField(TEXT("encounter_id")), Origin.EncounterId);
	TestEqual(TEXT("Original sequence is preserved"), Item->GetNumberField(TEXT("sequence")), 2.0);
	TestFalse(TEXT("No gameplay fields, binding rotation, instance or cursor is invented"), Body->HasField(TEXT("directive")) ||
		Body->HasField(TEXT("world_context")) || Body->HasField(TEXT("service_instance_id")) || Body->HasField(TEXT("run_binding_id")) ||
		Body->HasField(TEXT("cursor")) || Body->HasField(TEXT("memory")) || Body->HasField(TEXT("relationship")));
	const auto Retry = CompanionRecovery::BuildReceiptArchive(Origin, Local, HttpId, Generation, 7);
	const auto RetryItem = Retry->GetArrayField(TEXT("receipts"))[0]->AsObject();
	TestEqual(TEXT("Retry preserves the reported timestamp"), RetryItem->GetStringField(TEXT("reported_at")), Local.ReportedAt);
	TestEqual(TEXT("Retry preserves archive HTTP identity"), Retry->GetStringField(TEXT("request_id")), HttpId);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryArchiveAckTest,
	"Aesir.Companion.Recovery.Protocol.HistoricalArchiveAcknowledgement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryArchiveAckTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	int64 Version = -1;
	bool bDuplicate = true;
	FString Error;
	TestTrue(TEXT("Published archive ACK golden passes"),
		CompanionRecovery::ParseReceiptArchive(Archive(), Binding(), HttpId, Version, bDuplicate, Error));
	TestEqual(TEXT("ACK returns the committed version"), Version, static_cast<int64>(8));
	TestFalse(TEXT("First archive is not marked duplicate"), bDuplicate);
	auto Root = Archive();
	Root->SetStringField(TEXT("service_instance_id"), OtherId);
	TestTrue(TEXT("Durable acknowledgement can originate from an older or newer service instance"), ParseArchive(Root));
	Root->SetNumberField(TEXT("stored"), 0);
	Root->SetBoolField(TEXT("duplicate"), true);
	TestTrue(TEXT("Stable operation replay may acknowledge zero new records"),
		CompanionRecovery::ParseReceiptArchive(Root, Binding(), HttpId, Version, bDuplicate, Error));
	TestTrue(TEXT("Duplicate flag is returned explicitly"), bDuplicate);
	Root->SetBoolField(TEXT("duplicate"), false);
	TestTrue(TEXT("A late accepted identity can add no terminal record without being a duplicate"), ParseArchive(Root));
	Root->SetNumberField(TEXT("stored"), 2);
	TestFalse(TEXT("Single receipt cannot acknowledge more than one stored record"), ParseArchive(Root));
	for (const TCHAR* Key : {TEXT("request_id"), TEXT("origin_run_id")})
	{
		Root = Archive(); Root->SetStringField(Key, OtherId);
		TestFalse(FString::Printf(TEXT("Archive requires the original %s"), Key), ParseArchive(Root));
	}
	Root = Archive(); Root->SetStringField(TEXT("service_instance_id"), TEXT("malformed"));
	TestFalse(TEXT("Instance replay allowance does not accept invalid UUIDs"), ParseArchive(Root));
	Root = Archive(); Root->SetBoolField(TEXT("duplicate"), true);
	TestFalse(TEXT("A duplicate operation cannot claim newly stored records"),
		CompanionRecovery::ParseReceiptArchive(Root, Binding(), HttpId, Version, bDuplicate, Error));
	TestTrue(TEXT("Failed ACK does not leak a prior success"), Version == 0 && !bDuplicate);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryHistoryIdentityTest,
	"Aesir.Companion.Recovery.Protocol.OriginalDirectiveIdentity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryHistoryIdentityTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	TestTrue(TEXT("Published issued-directive golden authorizes only the existing identity"), ValidateHistory(Historical()));
	auto Root = Historical();
	Root->SetStringField(TEXT("service_instance_id"), OtherId);
	TestTrue(TEXT("Historical lookup can be served by a restarted instance"), ValidateHistory(Root));
	for (const TCHAR* Key : {TEXT("directive_id"), TEXT("origin_request_id"), TEXT("run_id"),
		TEXT("origin_service_instance_id"), TEXT("origin_memory_epoch")})
	{
		Root = Historical(); Root->SetStringField(Key, OtherId);
		TestFalse(FString::Printf(TEXT("History cannot reassign original %s"), Key), ValidateHistory(Root));
	}
	Root = Historical(); Root->SetStringField(TEXT("state"), TEXT("unknown"));
	FString Error;
	TestFalse(TEXT("Unknown remains unresolved and cannot authorize archiving or a new action"),
		CompanionRecovery::ValidateHistoricalDirective(Root, Binding(), Receipt(), Error));
	TestEqual(TEXT("Unknown has a distinct retry/reconciliation diagnostic"), Error, FString(TEXT("RECOVERY_DIRECTIVE_UNKNOWN")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryHistoryStateTest,
	"Aesir.Companion.Recovery.Protocol.ReceiptSequenceAndTerminalState", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryHistoryStateTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	auto Root = Historical();
	SetHistoricalResult(Root, TEXT("accepted"), 1);
	TestTrue(TEXT("Prior accepted permits submitting the actual local terminal result"), ValidateHistory(Root));
	SetHistoricalResult(Root, TEXT("executed"), 2);
	TestTrue(TEXT("Matching terminal query still needs its archive ACK"), ValidateHistory(Root));
	Root->SetBoolField(TEXT("terminal"), false);
	TestFalse(TEXT("Terminal state must match its terminal flag"), ValidateHistory(Root));
	Root = Historical(); SetHistoricalResult(Root, TEXT("executed"), 2);
	Root->SetStringField(TEXT("last_result"), TEXT("rejected"));
	TestFalse(TEXT("Last result cannot contradict the recovered state"), ValidateHistory(Root));
	Root = Historical(); SetHistoricalResult(Root, TEXT("accepted"), 2);
	TestFalse(TEXT("The same receipt sequence cannot change accepted into executed"), ValidateHistory(Root));
	Root = Historical(); SetHistoricalResult(Root, TEXT("rejected"), 1);
	TestFalse(TEXT("An existing terminal rejection cannot become execution"), ValidateHistory(Root));
	auto LateAccepted = Receipt(); LateAccepted.Result = CompanionCombat::EReceiptResult::Accepted; LateAccepted.Sequence = 1;
	Root = Historical(); SetHistoricalResult(Root, TEXT("executed"), 2);
	TestTrue(TEXT("Late accepted may be archived without regressing the known terminal state"), ValidateHistory(Root, LateAccepted));
	Root->SetNumberField(TEXT("sequence"), 2.5);
	TestFalse(TEXT("Historical sequence requires an exact integer"), ValidateHistory(Root));
	Root = Historical(); Root->SetNumberField(TEXT("sequence"), 0);
	TestFalse(TEXT("Issued state has no existing receipt sequence"), ValidateHistory(Root));
	Root = Historical(); Root->SetNumberField(TEXT("receipt_count"), 1);
	TestFalse(TEXT("Issued state cannot already contain receipt records"), ValidateHistory(Root));
	auto InvalidLocal = Receipt(); InvalidLocal.Sequence = -1;
	TestFalse(TEXT("Invalid local sequence cannot authorize history replay"), ValidateHistory(Historical(), InvalidLocal));
	InvalidLocal = Receipt(); InvalidLocal.Result = static_cast<CompanionCombat::EReceiptResult>(255);
	TestFalse(TEXT("Unpublished local result cannot authorize history replay"), ValidateHistory(Historical(), InvalidLocal));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionRecoveryNoActionsTest,
	"Aesir.Companion.Recovery.Protocol.ReadOnlyPayloadBoundary", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionRecoveryNoActionsTest::RunTest(const FString&)
{
	using namespace CompanionRecoveryTests;
	for (const TCHAR* Key : {TEXT("action"), TEXT("directive"), TEXT("payload"), TEXT("cursor"), TEXT("world_context")})
	{
		auto Root = State(); Root->SetStringField(Key, TEXT("attack"));
		TestFalse(FString::Printf(TEXT("State rejects executable/invented outer field %s"), Key), ParseState(Root));
		Root = Archive(); Root->SetStringField(Key, TEXT("attack"));
		TestFalse(FString::Printf(TEXT("Archive ACK rejects executable/invented outer field %s"), Key), ParseArchive(Root));
		Root = Historical(); Root->SetStringField(Key, TEXT("attack"));
		TestFalse(FString::Printf(TEXT("Historical facts reject executable/invented outer field %s"), Key), ValidateHistory(Root));
	}
	auto Root = State();
	Root->GetObjectField(TEXT("memory"))->SetStringField(TEXT("action"), TEXT("attack"));
	TestFalse(TEXT("Recovery memory snapshot also forbids unknown fields"), ParseState(Root));
	Root = State(); Root->RemoveField(TEXT("memory"));
	TestFalse(TEXT("Metadata parsing does not accept a truncated recovery/state schema"), ParseState(Root));
	Root = Historical(); Root->SetStringField(TEXT("state"), TEXT("started"));
	TestFalse(TEXT("Unpublished started/hit/completed results are not recovery states"), ValidateHistory(Root));
	Root = Archive(); Root->SetStringField(TEXT("duplicate"), TEXT("true"));
	TestFalse(TEXT("Acknowledgement boolean cannot be truthy text"), ParseArchive(Root));
	return true;
}

#endif
