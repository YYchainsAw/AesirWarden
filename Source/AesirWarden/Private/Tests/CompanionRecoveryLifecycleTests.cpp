#if WITH_DEV_AUTOMATION_TESTS

#include "Services/Companion/CompanionRecoverySubsystem.h"
#include "Tests/CompanionRecoveryTestObserver.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/GameInstance.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/StrongObjectPtr.h"

namespace CompanionRecoveryLifecycleTests
{
struct FFixture
{
	TStrongObjectPtr<UGameInstance> Instance{NewObject<UGameInstance>()};
	TStrongObjectPtr<UCompanionRecoverySubsystem> Recovery{NewObject<UCompanionRecoverySubsystem>(Instance.Get())};
	FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation/CompanionRecoveryLifecycle")));
	FString Directory = FPaths::Combine(Root, FGuid::NewGuid().ToString(EGuidFormats::Digits));
	FString Origin = TEXT("https://lifecycle.example.test");
	FString Generation = TEXT("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
	FString LiveId = TEXT("cccccccc-cccc-4ccc-8ccc-cccccccccccc");
	CompanionScoped::FBinding Binding;
	CompanionCombat::FReceipt Receipt;

	FFixture()
	{
		Binding.GameId = TEXT("aesir");
		Binding.PlayerId = TEXT("77777777-7777-4777-8777-777777777777");
		Binding.SaveId = TEXT("22222222-2222-4222-8222-222222222222");
		Binding.CompanionId = TEXT("companion.alice");
		Binding.ServiceInstanceId = TEXT("44444444-4444-4444-8444-444444444444");
		Binding.RunId = TEXT("33333333-3333-4333-8333-333333333333");
		Binding.RunBindingId = TEXT("55555555-5555-4555-8555-555555555555");
		Binding.MemoryEpoch = TEXT("66666666-6666-4666-8666-666666666666");
		Binding.EncounterId = TEXT("99999999-9999-4999-8999-999999999999");
		Binding.ControlRevision = 2;
		Binding.EncounterRevision = 3;
		Receipt.DirectiveId = TEXT("bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb");
		Receipt.RequestId = TEXT("11111111-1111-4111-8111-111111111111");
		Receipt.AbilityId = TEXT("ability.alice.basic_attack");
		Receipt.ReasonCode = TEXT("GAS_DAMAGE_APPLIED");
		Receipt.PolicyRevision = TEXT("lifecycle-fixture-policy");
		Receipt.ReportedAt = FDateTime::UtcNow().ToIso8601();
		Receipt.Result = CompanionCombat::EReceiptResult::Executed;
		Receipt.Sequence = 2;
	}

	~FFixture()
	{
		Recovery->SuspendSession();
		FGuid OwnedDirectory;
		if (FPaths::IsUnderDirectory(Directory, Root) &&
			FGuid::ParseExact(FPaths::GetCleanFilename(Directory), EGuidFormats::Digits, OwnedDirectory))
		{
			IFileManager::Get().DeleteDirectory(*Directory, false, true);
		}
	}

	bool Capture() const { return Recovery->CaptureExecution(Binding, Origin, Receipt, LiveId); }
	FString Read(const FString& Path) const
	{
		FString Bytes;
		FFileHelper::LoadFileToString(Bytes, *Path);
		return Bytes;
	}
	bool ChangeCaptureTime(const FString& Path, const FDateTime& CreatedAt) const
	{
		TSharedPtr<FJsonObject> Json;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Read(Path)), Json) || !Json.IsValid()) { return false; }
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		if (!Json->TryGetArrayField(TEXT("items"), Items) || !Items || Items->Num() != 1) { return false; }
		(*Items)[0]->AsObject()->SetStringField(TEXT("created_at"), CreatedAt.ToIso8601());
		FString Bytes;
		return FJsonSerializer::Serialize(Json.ToSharedRef(), TJsonWriterFactory<>::Create(&Bytes)) &&
			FFileHelper::SaveStringToFile(Bytes, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
};
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FCompanionRecoveryLifecycleTest,
	"Aesir.Companion.Recovery.Lifecycle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FCompanionRecoveryLifecycleTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Name : {TEXT("LiveAcknowledgementPersistsRemoval"), TEXT("SuspendCancelsTransportAndPreservesFacts"),
		TEXT("UnknownGenerationCannotBeUpgraded"), TEXT("ForeignScopeCannotCaptureOrAcknowledge"),
		TEXT("CurrentEncounterDefersHistoricalArchive"), TEXT("StaleGenerationHeld"),
		TEXT("RetentionLimitPreservesEvidence"), TEXT("FutureClockPreservesEvidence"),
		TEXT("NewInstanceCannotRelabelOldReceipt"), TEXT("StorageFailureRemainsVisible"),
		TEXT("BackoffPreservesUncertainBatch"), TEXT("CapacityFailureDoesNotFreezeExistingQueue"),
		TEXT("StatusCallbackCanSuspend"), TEXT("StatusCallbackCanAcknowledge")})
	{
		Names.Add(Name);
		Commands.Add(Name);
	}
}

bool FCompanionRecoveryLifecycleTest::RunTest(const FString& Case)
{
	using namespace CompanionRecoveryLifecycleTests;
	FFixture F;
	UCompanionRecoverySubsystem* Recovery = F.Recovery.Get();
	// Do not Initialize/ObserveBinding: no ticker, environment credentials or HTTP request is started.
	Recovery->StorageRoot = F.Directory;
	Recovery->CurrentBinding = F.Binding;
	Recovery->ServiceOrigin = F.Origin;
	Recovery->CaptureSaveGeneration = F.Generation;
	Recovery->State.SaveGeneration = F.Generation;
	Recovery->State.MemoryEpoch = F.Binding.MemoryEpoch;
	Recovery->State.ServiceInstanceId = F.Binding.ServiceInstanceId;
	Recovery->State.StateVersion = 7;
	Recovery->bHasState = true;
	FString Error;
	if (!TestTrue(TEXT("Open a dedicated on-disk lifecycle partition"), Recovery->Outbox.Open(F.Directory, F.Origin, F.Binding, Error))) { return false; }
	Recovery->bSessionActive = true;

	if (Case == TEXT("LiveAcknowledgementPersistsRemoval"))
	{
		if (!TestTrue(TEXT("Subsystem captures actual feedback before transport"), F.Capture())) { return false; }
		const FString Path = Recovery->Outbox.GetFilePath();
		TestTrue(TEXT("Capture creates a durable journal"), IFileManager::Get().FileExists(*Path));
		TestEqual(TEXT("Unconfirmed receipt is exposed"), Recovery->GetPendingReceiptCount(), 1);
		TestFalse(TEXT("Unconfirmed feedback has a visible status"), Recovery->GetStatusMessage().IsEmpty());
		Recovery->ConfirmExecution(F.Binding, F.Origin + TEXT("/"), F.Receipt);
		TestEqual(TEXT("A validated live acknowledgement removes one original receipt"), Recovery->GetPendingReceiptCount(), 0);
		TestTrue(TEXT("No pending status remains after confirmation"), Recovery->GetStatusMessage().IsEmpty());
		Recovery->SuspendSession();
		CompanionRecovery::FReceiptOutbox Restarted;
		TestTrue(TEXT("A fresh client opens the same journal"), Restarted.Open(F.Directory, F.Origin, F.Binding, Error));
		TestTrue(TEXT("Confirmed removal survives a client restart"), Restarted.GetItems().IsEmpty());
	}
	else if (Case == TEXT("SuspendCancelsTransportAndPreservesFacts"))
	{
		if (!TestTrue(TEXT("Capture the receipt before shutdown"), F.Capture())) { return false; }
		TestTrue(TEXT("Capture a stable archive operation before a possible transport loss"), Recovery->Outbox.PrepareArchive(0, 7, Error));
		const CompanionRecovery::FOutboxItem Original = Recovery->Outbox.GetItems()[0];
		const FString Path = Recovery->Outbox.GetFilePath();
		const FString Bytes = F.Read(Path);
		const int64 OldGeneration = Recovery->ContextGeneration;
		FHttpRequestPtr UnsentRequest = FHttpModule::Get().CreateRequest();
		int32 CallbackCount = 0;
		UnsentRequest->OnProcessRequestComplete().BindLambda([&CallbackCount](FHttpRequestPtr, FHttpResponsePtr, bool) { ++CallbackCount; });
		Recovery->ActiveRequest = UnsentRequest;
		Recovery->BearerToken = TEXT("fixture-only-in-memory");
		Recovery->SuspendSession();
		TestFalse(TEXT("Suspension releases the active transport"), Recovery->ActiveRequest.IsValid());
		TestFalse(TEXT("The obsolete callback is unbound before cancellation"), UnsentRequest->OnProcessRequestComplete().IsBound());
		TestEqual(TEXT("Shutdown did not invoke a transport callback"), CallbackCount, 0);
		TestTrue(TEXT("Suspension advances the callback generation"), Recovery->ContextGeneration > OldGeneration);
		TestFalse(TEXT("Suspension cannot continue recovering the old session"), Recovery->bSessionActive);
		TestTrue(TEXT("Shutdown clears its in-memory credential"), Recovery->BearerToken.IsEmpty());
		TestEqual(TEXT("Shutdown performs no destructive journal rewrite"), F.Read(Path), Bytes);
		CompanionRecovery::FReceiptOutbox Restarted;
		if (!TestTrue(TEXT("A fresh client reads the saved feedback"), Restarted.Open(F.Directory, F.Origin, F.Binding, Error)) ||
			!TestEqual(TEXT("One unconfirmed receipt survives"), Restarted.GetItems().Num(), 1)) { return false; }
		const auto& Item = Restarted.GetItems()[0];
		TestEqual(TEXT("Unknown transport outcome retains its archive identity"), Item.ArchiveRequestId, Original.ArchiveRequestId);
		TestEqual(TEXT("Original report time survives shutdown"), Item.Receipt.ReportedAt, Original.Receipt.ReportedAt);
		TestEqual(TEXT("Original sequence survives shutdown"), Item.Receipt.Sequence, Original.Receipt.Sequence);
		TestEqual(TEXT("Original binding survives shutdown"), Item.Binding.RunBindingId, Original.Binding.RunBindingId);
	}
	else if (Case == TEXT("UnknownGenerationCannotBeUpgraded"))
	{
		Recovery->CaptureSaveGeneration.Empty();
		if (!TestTrue(TEXT("Unavailable authority still preserves real feedback"), F.Capture())) { return false; }
		const FString Path = Recovery->Outbox.GetFilePath();
		const FString Bytes = F.Read(Path);
		Recovery->CaptureSaveGeneration = F.Generation;
		Recovery->ReleaseEncounter(F.Binding);
		Recovery->TickRecovery(0.25f);
		TestFalse(TEXT("Unknown-origin generation never starts HTTP"), Recovery->ActiveRequest.IsValid());
		TestEqual(TEXT("Unresolved generation remains explicitly visible"), Recovery->GetLastErrorCode(), FString(TEXT("ORIGIN_GENERATION_UNCONFIRMED")));
		TestEqual(TEXT("The original real feedback is retained"), Recovery->GetPendingReceiptCount(), 1);
		TestTrue(TEXT("A later authoritative snapshot cannot relabel the original fact"), Recovery->Outbox.GetItems()[0].SaveGeneration.IsEmpty());
		TestTrue(TEXT("No archive identity is fabricated"), Recovery->Outbox.GetItems()[0].ArchiveRequestId.IsEmpty());
		TestEqual(TEXT("Holding a fact does not rewrite its captured bytes"), F.Read(Path), Bytes);
		TestFalse(TEXT("Blocked feedback remains visible to the player"), Recovery->GetStatusMessage().IsEmpty());
		Recovery->SuspendSession();
		CompanionRecovery::FReceiptOutbox Restarted;
		TestTrue(TEXT("Unresolved fact survives another client start"), Restarted.Open(F.Directory, F.Origin, F.Binding, Error));
		TestTrue(TEXT("Reload still does not guess the origin generation"), Restarted.GetItems()[0].SaveGeneration.IsEmpty());
	}
	else if (Case == TEXT("ForeignScopeCannotCaptureOrAcknowledge"))
	{
		if (!TestTrue(TEXT("Capture the owner receipt"), F.Capture())) { return false; }
		const FString Path = Recovery->Outbox.GetFilePath();
		const FString Bytes = F.Read(Path);
		for (int32 Index = 0; Index < 5; ++Index)
		{
			auto Other = F.Binding;
			FString Origin = F.Origin;
			if (Index == 0) { Other.PlayerId = TEXT("88888888-8888-4888-8888-888888888888"); }
			if (Index == 1) { Other.SaveId = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd"); }
			if (Index == 2) { Other.GameId = TEXT("other-game"); }
			if (Index == 3) { Other.CompanionId = TEXT("companion.eirin"); }
			if (Index == 4) { Origin = TEXT("https://other.example.test"); }
			TestFalse(TEXT("Another identity or authority cannot capture into the owner's journal"), Recovery->CaptureExecution(Other, Origin, F.Receipt, F.LiveId));
			Recovery->ConfirmExecution(Other, Origin, F.Receipt);
			TestEqual(TEXT("A foreign confirmation cannot delete owner feedback"), Recovery->GetPendingReceiptCount(), 1);
			TestEqual(TEXT("A rejected foreign operation leaves durable bytes unchanged"), F.Read(Path), Bytes);
		}
		TestEqual(TEXT("Rejected capture exposes a fixed diagnostic"), Recovery->GetLastErrorCode(), FString(TEXT("OUTBOX_CONTEXT_UNAVAILABLE")));
		TestFalse(TEXT("Failure is visible without exposing a credential"), Recovery->GetStatusMessage().IsEmpty());
	}
	else if (Case == TEXT("CurrentEncounterDefersHistoricalArchive"))
	{
		if (!TestTrue(TEXT("Capture live-encounter feedback"), F.Capture())) { return false; }
		const auto Item = Recovery->Outbox.GetItems()[0];
		TestFalse(TEXT("Recovery does not race the current encounter's live feedback sender"), Recovery->CanArchive(Item));
		Recovery->TickRecovery(0.25f);
		TestFalse(TEXT("An active encounter does not start a historical request"), Recovery->ActiveRequest.IsValid());
		auto Other = F.Binding;
		Other.EncounterId = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd");
		Recovery->ReleaseEncounter(Other);
		TestFalse(TEXT("Closing another encounter does not release this one"), Recovery->CanArchive(Item));
		Other = F.Binding;
		Other.PlayerId = TEXT("88888888-8888-4888-8888-888888888888");
		Recovery->ReleaseEncounter(Other);
		TestFalse(TEXT("Another player cannot release this encounter"), Recovery->CanArchive(Item));
		Recovery->ReleaseEncounter(F.Binding);
		TestTrue(TEXT("The actual closed encounter becomes eligible for read-only verification"), Recovery->CanArchive(Item));
		// Deliberately do not Tick this eligible branch: HTTP is covered by an isolated service test.
		TestFalse(TEXT("Releasing an encounter by itself performs no HTTP"), Recovery->ActiveRequest.IsValid());
	}
	else if (Case == TEXT("StaleGenerationHeld"))
	{
		if (!TestTrue(TEXT("Capture feedback under its authoritative generation"), F.Capture())) { return false; }
		const FString Path = Recovery->Outbox.GetFilePath();
		const FString Bytes = F.Read(Path);
		Recovery->State.SaveGeneration = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd");
		Recovery->ReleaseEncounter(F.Binding);
		Recovery->TickRecovery(0.25f);
		TestEqual(TEXT("A save branch change is held for reconciliation"), Recovery->GetLastErrorCode(), FString(TEXT("SAVE_GENERATION_STALE")));
		TestFalse(TEXT("Stale-generation feedback cannot start a request"), Recovery->ActiveRequest.IsValid());
		TestEqual(TEXT("The original generation is not overwritten"), Recovery->Outbox.GetItems()[0].SaveGeneration, F.Generation);
		TestEqual(TEXT("Stale evidence remains durably unchanged"), F.Read(Path), Bytes);
	}
	else if (Case == TEXT("RetentionLimitPreservesEvidence") || Case == TEXT("FutureClockPreservesEvidence"))
	{
		if (!TestTrue(TEXT("Capture before a simulated wall-clock change"), F.Capture())) { return false; }
		const FString Path = Recovery->Outbox.GetFilePath();
		Recovery->Outbox.Close();
		const FDateTime Created = Case == TEXT("RetentionLimitPreservesEvidence") ?
			FDateTime::UtcNow() - FTimespan::FromDays(8) : FDateTime::UtcNow() + FTimespan::FromMinutes(10);
		if (!TestTrue(TEXT("Change only this fixture's persisted capture clock"), F.ChangeCaptureTime(Path, Created)) ||
			!TestTrue(TEXT("Reload the captured clock as a fresh process would"), Recovery->Outbox.Open(F.Directory, F.Origin, F.Binding, Error))) { return false; }
		const FString Bytes = F.Read(Path);
		Recovery->ReleaseEncounter(F.Binding);
		Recovery->TickRecovery(0.25f);
		TestEqual(TEXT("Expired or implausibly future evidence is explicitly held"), Recovery->GetLastErrorCode(), FString(TEXT("RECEIPT_RETENTION_OR_CLOCK_LIMIT")));
		TestEqual(TEXT("Retention does not silently discard real feedback"), Recovery->GetPendingReceiptCount(), 1);
		TestFalse(TEXT("Held evidence cannot trigger HTTP"), Recovery->ActiveRequest.IsValid());
		TestEqual(TEXT("The captured fact is preserved for inspection"), F.Read(Path), Bytes);
	}
	else if (Case == TEXT("NewInstanceCannotRelabelOldReceipt"))
	{
		Recovery->CurrentBinding.ServiceInstanceId = TEXT("eeeeeeee-eeee-4eee-8eee-eeeeeeeeeeee");
		Recovery->CurrentBinding.MemoryEpoch = TEXT("ffffffff-ffff-4fff-8fff-ffffffffffff");
		Recovery->CaptureSaveGeneration = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd");
		if (!TestTrue(TEXT("An actual old execution can still be preserved as unresolved evidence"), F.Capture())) { return false; }
		const auto Item = Recovery->Outbox.GetItems()[0];
		TestEqual(TEXT("Original instance identity is not rewritten to the new service"), Item.Binding.ServiceInstanceId, F.Binding.ServiceInstanceId);
		TestEqual(TEXT("Original epoch remains attached to the feedback"), Item.Binding.MemoryEpoch, F.Binding.MemoryEpoch);
		TestTrue(TEXT("The new session's authority cannot label an old execution's generation"), Item.SaveGeneration.IsEmpty());
		Recovery->ReleaseEncounter(F.Binding);
		Recovery->TickRecovery(0.25f);
		TestFalse(TEXT("An unconfirmed old-generation receipt cannot be posted"), Recovery->ActiveRequest.IsValid());
		TestEqual(TEXT("Old association remains unresolved rather than becoming a new action"), Recovery->GetPendingReceiptCount(), 1);
	}
	else if (Case == TEXT("StorageFailureRemainsVisible"))
	{
		if (!TestTrue(TEXT("Capture before a journal failure"), F.Capture())) { return false; }
		const FString Path = Recovery->Outbox.GetFilePath();
		const FString Corrupt = TEXT("{\"schema_version\":1,\"items\":[incomplete");
		if (!TestTrue(TEXT("Inject damage only into the isolated fixture's file"), FFileHelper::SaveStringToFile(Corrupt, *Path))) { return false; }
		Recovery->ConfirmExecution(F.Binding, F.Origin, F.Receipt);
		TestEqual(TEXT("A failed durable acknowledgement retains the in-memory fact"), Recovery->GetPendingReceiptCount(), 1);
		TestEqual(TEXT("Persistence failure exposes a fixed diagnostic"), Recovery->GetLastErrorCode(), FString(TEXT("OUTBOX_ACK_WRITE_FAILED")));
		TestFalse(TEXT("Failure is visible in the product status"), Recovery->GetStatusMessage().IsEmpty());
		TestEqual(TEXT("Damaged bytes are preserved rather than being replaced with an empty queue"), F.Read(Path), Corrupt);
		Recovery->TickRecovery(0.25f);
		TestFalse(TEXT("Disk failure stops background recovery instead of claiming success"), Recovery->ActiveRequest.IsValid());
	}
	else if (Case == TEXT("BackoffPreservesUncertainBatch"))
	{
		if (!TestTrue(TEXT("Capture real feedback"), F.Capture()) ||
			!TestTrue(TEXT("Freeze the first archive attempt on disk"), Recovery->Outbox.PrepareArchive(0, 7, Error))) { return false; }
		const auto Original = Recovery->Outbox.GetItems()[0];
		const FString Path = Recovery->Outbox.GetFilePath();
		const FString Bytes = F.Read(Path);
		Recovery->ReleaseEncounter(F.Binding);
		const double BeforeFailure = FPlatformTime::Seconds();
		Recovery->Failed(TEXT("TRANSPORT_UNCONFIRMED"));
		TestTrue(TEXT("Uncertain outcome schedules a bounded future retry"), Recovery->NextAttemptAt > BeforeFailure);
		TestTrue(TEXT("Initial retry delay is below the sixty-second maximum"), Recovery->NextAttemptAt - BeforeFailure <= 60.1);
		Recovery->TickRecovery(0.25f);
		TestFalse(TEXT("Backoff prevents an immediate network retry"), Recovery->ActiveRequest.IsValid());
		TestEqual(TEXT("Backoff keeps the original archive request ID"), Recovery->Outbox.GetItems()[0].ArchiveRequestId, Original.ArchiveRequestId);
		TestEqual(TEXT("Backoff keeps the original expected version"), Recovery->Outbox.GetItems()[0].ExpectedStateVersion, Original.ExpectedStateVersion);
		TestEqual(TEXT("An uncertain result does not create another receipt sequence"), Recovery->Outbox.GetItems()[0].Receipt.Sequence, Original.Receipt.Sequence);
		TestEqual(TEXT("Backoff does not rewrite the original durable operation"), F.Read(Path), Bytes);
	}
	else if (Case == TEXT("CapacityFailureDoesNotFreezeExistingQueue"))
	{
		// Populate through the journal to avoid redundant UI status callbacks, then exercise
		// the actual subsystem's capacity failure and its subsequent real live acknowledgement.
		for (int32 Index = 0; Index < 256; ++Index)
		{
			auto Receipt = F.Receipt;
			Receipt.DirectiveId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);
			if (!TestTrue(TEXT("Fill the dedicated fixture journal"), Recovery->Outbox.Stage(F.Binding, Receipt, F.LiveId, F.Generation, Error))) { return false; }
		}
		const auto First = Recovery->Outbox.GetItems()[0];
		TestFalse(TEXT("A full subsystem explicitly rejects the next capture"), F.Capture());
		TestEqual(TEXT("Capacity is reported distinctly from a broken filesystem"), Recovery->GetLastErrorCode(), FString(TEXT("OUTBOX_FULL")));
		TestTrue(TEXT("Unsaved feedback remains visibly marked"), Recovery->bCaptureFailure);
		TestFalse(TEXT("Capacity does not freeze recovery of already saved facts"), Recovery->bStorageFailure);
		TestEqual(TEXT("No original feedback was evicted to make room"), Recovery->GetPendingReceiptCount(), 256);
		Recovery->ConfirmExecution(First.Binding, F.Origin, First.Receipt);
		TestEqual(TEXT("A real confirmation continues draining the full journal"), Recovery->GetPendingReceiptCount(), 255);
		TestFalse(TEXT("A successful drain does not require a new session"), Recovery->bStorageFailure);
		TestFalse(TEXT("The unsaved overflow is not falsely presented as synchronized"), Recovery->GetStatusMessage().IsEmpty());
		CompanionRecovery::FReceiptOutbox Restarted;
		TestTrue(TEXT("Drain is durable for a new process"), Restarted.Open(F.Directory, F.Origin, F.Binding, Error));
		TestEqual(TEXT("Confirmed removal persisted while all other facts remain"), Restarted.GetItems().Num(), 255);
	}
	else if (Case == TEXT("StatusCallbackCanSuspend") || Case == TEXT("StatusCallbackCanAcknowledge"))
	{
		Recovery->CaptureSaveGeneration.Empty();
		if (!TestTrue(TEXT("Capture a fact which needs origin reconciliation"), F.Capture())) { return false; }
		const FString Path = Recovery->Outbox.GetFilePath();
		const FString Bytes = F.Read(Path);
		Recovery->ReleaseEncounter(F.Binding);
		TStrongObjectPtr<UAesirCompanionRecoveryTestObserver> Observer{NewObject<UAesirCompanionRecoveryTestObserver>()};
		Observer->Recovery = Recovery;
		Observer->Binding = F.Binding;
		Observer->Receipt = F.Receipt;
		Observer->Origin = F.Origin;
		Observer->bAcknowledge = Case == TEXT("StatusCallbackCanAcknowledge");
		Recovery->OnStatusChanged.AddUniqueDynamic(Observer.Get(), &UAesirCompanionRecoveryTestObserver::HandleStatus);
		// The held-item status broadcasts synchronously while TickRecovery is examining
		// the journal. A product listener may close that journal or remove the item.
		Recovery->TickRecovery(0.25f);
		TestTrue(TEXT("The synchronous listener ran"), Observer->bHandled);
		TestEqual(TEXT("Nested status changes do not repeat the listener's side effect"), Observer->HandledCount, 1);
		TestFalse(TEXT("The obsolete iteration does not start recovery HTTP"), Recovery->ActiveRequest.IsValid());
		CompanionRecovery::FReceiptOutbox Restarted;
		if (!TestTrue(TEXT("Read durable state after a synchronous status listener"), Restarted.Open(F.Directory, F.Origin, F.Binding, Error))) { return false; }
		if (Observer->bAcknowledge)
		{
			TestEqual(TEXT("A real synchronous acknowledgement removed exactly the examined item"), Recovery->GetPendingReceiptCount(), 0);
			TestTrue(TEXT("Synchronous removal is durable"), Restarted.GetItems().IsEmpty());
		}
		else
		{
			TestFalse(TEXT("A session switch is respected before continuing the old iteration"), Recovery->bSessionActive);
			TestEqual(TEXT("Suspension leaves captured evidence intact"), F.Read(Path), Bytes);
			TestEqual(TEXT("One unconfirmed fact remains durable"), Restarted.GetItems().Num(), 1);
		}
		Recovery->OnStatusChanged.RemoveDynamic(Observer.Get(), &UAesirCompanionRecoveryTestObserver::HandleStatus);
	}
	else
	{
		AddError(TEXT("Unknown recovery lifecycle case"));
		return false;
	}
	TestFalse(TEXT("The lifecycle fixture never sent HTTP"), Recovery->ActiveRequest.IsValid());
	return true;
}

#endif
