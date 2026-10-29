#if WITH_DEV_AUTOMATION_TESTS

#include "Services/Companion/CompanionCombatSubsystem.h"

#include "Dom/JsonObject.h"
#include "Engine/GameInstance.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatTransportTest,
	"Aesir.Companion.Combat.TransportReceiptLifecycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompanionCombatTransportTest::RunTest(const FString&)
{
	using namespace CompanionCombat;
	// No Initialize: no world, ticker, credentials or network. Exercise the real receipt staging boundary.
	UGameInstance* Instance = NewObject<UGameInstance>();
	UCompanionCombatSubsystem* Combat = NewObject<UCompanionCombatSubsystem>(Instance);
	FDirective Directive;
	Directive.Binding.GameId = TEXT("aesir");
	Directive.Binding.PlayerId = TEXT("77777777-7777-4777-8777-777777777777");
	Directive.Binding.SaveId = TEXT("22222222-2222-4222-8222-222222222222");
	Directive.Binding.CompanionId = TEXT("companion.alice");
	Directive.Binding.ServiceInstanceId = TEXT("44444444-4444-4444-8444-444444444444");
	Directive.Binding.RunId = TEXT("33333333-3333-4333-8333-333333333333");
	Directive.Binding.RunBindingId = TEXT("55555555-5555-4555-8555-555555555555");
	Directive.Binding.MemoryEpoch = TEXT("66666666-6666-4666-8666-666666666666");
	Directive.Binding.EncounterId = TEXT("99999999-9999-4999-8999-999999999999");
	Directive.Binding.EncounterRevision = 1;
	Directive.RequestId = TEXT("11111111-1111-4111-8111-111111111111");
	Directive.SnapshotId = TEXT("88888888-8888-4888-8888-888888888888");
	Directive.DirectiveId = TEXT("bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb");
	Directive.AgentId = TEXT("companion.alice");
	Directive.AbilityId = TEXT("ability.alice.basic_attack");
	Directive.ActionType = TEXT("basic_attack");
	Directive.Domain = TEXT("combat");
	Directive.TargetId = TEXT("encounter.primary_hostile");
	Directive.Source = TEXT("player_command");
	Directive.PolicyRevision = TEXT("test-policy");
	Combat->Binding = Directive.Binding;
	Combat->bHasLease = true;
	TestTrue(TEXT("Accepted is queued only after the executor reports it"),
		Combat->StageExecution(Directive, EReceiptResult::Accepted, TEXT("ABILITY_ACCEPTED")));
	TestEqual(TEXT("Accepted starts at stable sequence one"), Combat->PendingReceipts[0]->Receipt.Sequence, int64(1));
	const FString AcceptedHttpId = Combat->PendingReceipts[0]->HttpRequestId;
	const FString AcceptedAt = Combat->PendingReceipts[0]->Receipt.ReportedAt;
	TestFalse(TEXT("Duplicate accepted does not generate another receipt or sequence"),
		Combat->StageExecution(Directive, EReceiptResult::Accepted, TEXT("ABILITY_ACCEPTED")));
	TestEqual(TEXT("Duplicate accepted preserves the original HTTP retry identity"),
		Combat->PendingReceipts[0]->HttpRequestId, AcceptedHttpId);
	TestEqual(TEXT("Duplicate accepted preserves its original report timestamp"),
		Combat->PendingReceipts[0]->Receipt.ReportedAt, AcceptedAt);
	TestTrue(TEXT("An actual executed result may follow accepted"),
		Combat->StageExecution(Directive, EReceiptResult::Executed, TEXT("DAMAGE_APPLIED")));
	TestEqual(TEXT("Terminal result advances sequence once"), Combat->PendingReceipts[1]->Receipt.Sequence, int64(2));
	TestFalse(TEXT("Terminal replay cannot append duplicate execution"),
		Combat->StageExecution(Directive, EReceiptResult::Executed, TEXT("DAMAGE_APPLIED")));
	TestFalse(TEXT("A late accepted cannot downgrade an executed result"),
		Combat->StageExecution(Directive, EReceiptResult::Accepted, TEXT("LATE_CALLBACK")));
	TestFalse(TEXT("Cancellation cannot overwrite already executed facts"),
		Combat->StageExecution(Directive, EReceiptResult::Cancelled, TEXT("LATE_CANCEL")));
	FDirective Conflict = Directive;
	Conflict.AbilityId = TEXT("ability.alice.explosion");
	TestFalse(TEXT("Same directive identity cannot be relabelled to another ability"),
		Combat->StageExecution(Conflict, EReceiptResult::Rejected, TEXT("ID_CONFLICT")));
	Conflict = Directive;
	++Conflict.Binding.ControlRevision;
	TestFalse(TEXT("A changed run control revision cannot stage feedback for the old lease"),
		Combat->StageExecution(Conflict, EReceiptResult::Rejected, TEXT("OLD_CONTROL_REVISION")));
	Conflict = Directive;
	Conflict.Binding.EncounterId = TEXT("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
	TestFalse(TEXT("An old or different encounter cannot stage a receipt"),
		Combat->StageExecution(Conflict, EReceiptResult::Rejected, TEXT("OLD_ENCOUNTER")));
	TestEqual(TEXT("All refused transitions leave exactly accepted and terminal"), Combat->PendingReceipts.Num(), 2);

	const TSharedRef<FJsonObject> Wire = BuildExecutionBody(
		Combat->PendingReceipts[1]->Binding, Combat->PendingReceipts[1]->HttpRequestId, Combat->PendingReceipts[1]->Receipt);
	const TSharedPtr<FJsonObject> Receipt = Wire->GetObjectField(TEXT("receipt"));
	TestEqual(TEXT("Wire receipt points back to the service directive identity"), Receipt->GetStringField(TEXT("order_id")), Directive.DirectiveId);
	TestEqual(TEXT("Wire result is a published result, not started/hit/completed"), Receipt->GetStringField(TEXT("result")), FString(TEXT("executed")));
	TestEqual(TEXT("Receipt belongs to the captured encounter"), Receipt->GetStringField(TEXT("encounter_id")), Directive.Binding.EncounterId);
	TestFalse(TEXT("Execution feedback does not invent a fresh world snapshot"), Wire->HasField(TEXT("world_context")));
	TestFalse(TEXT("Execution feedback does not invent realtime timing fields"), Wire->HasField(TEXT("timing")));

	FDirective Rejected = Directive;
	Rejected.DirectiveId = TEXT("cccccccc-cccc-4ccc-8ccc-cccccccccccc");
	TestTrue(TEXT("An unavailable ability may have a direct rejected terminal without accepted"),
		Combat->StageExecution(Rejected, EReceiptResult::Rejected, TEXT("OUT_OF_RANGE")));
	TestEqual(TEXT("A direct rejection uses its own first sequence"), Combat->PendingReceipts.Last()->Receipt.Sequence, int64(1));
	TestFalse(TEXT("No requests were created by receipt staging"), Combat->ReceiptRequest.IsValid());
	FDirective Expired = Directive;
	Expired.DirectiveId = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd");
	TestTrue(TEXT("A late validated directive may report expired before GAS acceptance"),
		Combat->StageExecution(Expired, EReceiptResult::Expired, TEXT("DIRECTIVE_EXPIRED")));
	TestFalse(TEXT("A late success callback cannot overwrite an expired fact"),
		Combat->StageExecution(Expired, EReceiptResult::Executed, TEXT("LATE_CALLBACK")));
	Combat->bReceiptBlocked = true;
	TestTrue(TEXT("Manual feedback retry can resume the original queued operation"), Combat->RetryLastCombatRequest());
	TestEqual(TEXT("Retry retains the original sequence"), Combat->PendingReceipts[0]->Receipt.Sequence, int64(1));
	TestEqual(TEXT("Retry retains the original HTTP identity"), Combat->PendingReceipts[0]->HttpRequestId, AcceptedHttpId);
	TestEqual(TEXT("Retry retains the original reported time"), Combat->PendingReceipts[0]->Receipt.ReportedAt, AcceptedAt);
	Combat->bDeinitializing = true;
	Combat->CloseLocal();
	TestTrue(TEXT("Closing a lease drops only its bounded local transport state"), Combat->PendingReceipts.IsEmpty() && Combat->Executions.IsEmpty());
	TestFalse(TEXT("A closed encounter is not reusable"), Combat->IsEncounterActive());
	Combat->bHasLease = true;
	Combat->bBeginning = true;
	Combat->PendingControl = MakeShared<UCompanionCombatSubsystem::FControl>();
	Combat->PendingControl->ExpectedEncounterId = Directive.Binding.EncounterId;
	const int64 GenerationBeforeAbort = Combat->SessionGeneration;
	Combat->EndCombatEncounter();
	TestFalse(TEXT("Ending during an uncertain begin releases the local lease immediately"), Combat->IsEncounterActive());
	TestFalse(TEXT("Ending during begin drops the obsolete callback operation"), Combat->PendingControl.IsValid());
	TestTrue(TEXT("Abort invalidates all callbacks with a new local generation"), Combat->SessionGeneration > GenerationBeforeAbort);
	Combat->AbortCombatEncounter(TEXT("REPEATED_WORLD_CLEANUP"));
	TestFalse(TEXT("Repeated abort is safe and cannot resurrect a lease"), Combat->IsEncounterActive());
	return true;
}

#endif
