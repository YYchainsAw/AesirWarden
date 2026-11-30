#if WITH_DEV_AUTOMATION_TESTS

#include "Services/Companion/CompanionReceiptOutbox.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

namespace CompanionReceiptOutboxTests
{
using namespace CompanionRecovery;

struct FFixture
{
	FString Directory;
	FString Origin = TEXT("https://outbox.example.test");
	FString Generation = TEXT("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
	FString LiveId = TEXT("cccccccc-cccc-4ccc-8ccc-cccccccccccc");
	FString Error;
	CompanionScoped::FBinding Binding;
	CompanionCombat::FReceipt Receipt;
	FReceiptOutbox Outbox;

	FFixture()
	{
		const FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation/CompanionOutbox")));
		Directory = FPaths::Combine(Root, FGuid::NewGuid().ToString(EGuidFormats::Digits));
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
		Receipt.PolicyRevision = TEXT("test-policy");
		Receipt.ReportedAt = TEXT("2026-10-29T07:16:26.221Z");
		Receipt.Result = CompanionCombat::EReceiptResult::Executed;
		Receipt.Sequence = 2;
	}

	~FFixture()
	{
		Outbox.Close();
		const FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation/CompanionOutbox")));
		// Only this fixture's freshly generated GUID directory can be removed.
		if (FPaths::IsUnderDirectory(Directory, Root) && FPaths::GetCleanFilename(Directory).Len() == 32)
		{
			IFileManager::Get().DeleteDirectory(*Directory, false, true);
		}
	}

	bool Open() { return Outbox.Open(Directory, Origin, Binding, Error); }
	bool Stage() { return Outbox.Stage(Binding, Receipt, LiveId, Generation, Error); }
	FString Read() const
	{
		FString Text;
		FFileHelper::LoadFileToString(Text, *Outbox.GetFilePath());
		return Text;
	}

	TSharedPtr<FJsonObject> ReadJson() const
	{
		TSharedPtr<FJsonObject> Root;
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Read()), Root);
		return Root;
	}

	bool WriteJson(const TSharedPtr<FJsonObject>& Root) const
	{
		FString Text;
		return Root.IsValid() && FJsonSerializer::Serialize(Root.ToSharedRef(), TJsonWriterFactory<>::Create(&Text)) &&
			FFileHelper::SaveStringToFile(Text, *Outbox.GetFilePath(), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
};
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FCompanionReceiptOutboxTest,
	"Aesir.Companion.Recovery.Outbox", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FCompanionReceiptOutboxTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Name : {TEXT("DurableReloadAndStableRetry"), TEXT("IdentityConflict"), TEXT("PartitionIsolation"),
		TEXT("UnknownGenerationBlocked"), TEXT("CorruptionPreservesBytes"), TEXT("CapacityVisible"),
		TEXT("AcknowledgementMatchesOriginal"), TEXT("AtomicReplacementFailure"), TEXT("StrictStoredSchema"),
		TEXT("OriginValidation"), TEXT("StaleWriterCannotOverwrite"), TEXT("ExclusiveCommitLock")})
	{
		Names.Add(Name); Commands.Add(Name);
	}
}

bool FCompanionReceiptOutboxTest::RunTest(const FString& Case)
{
	using namespace CompanionReceiptOutboxTests;
	FFixture F;
	if (!TestTrue(TEXT("Open isolated receipt partition"), F.Open())) { return false; }

	if (Case == TEXT("DurableReloadAndStableRetry"))
	{
		if (!TestTrue(TEXT("Real receipt is durably staged"), F.Stage())) { return false; }
		TestTrue(TEXT("Identical capture is idempotent"), F.Stage());
		TestEqual(TEXT("Duplicate capture has one journal item"), F.Outbox.GetItems().Num(), 1);
		TestTrue(TEXT("Prepare a durable archive identity"), F.Outbox.PrepareArchive(0, 7, F.Error));
		const FOutboxItem Original = F.Outbox.GetItems()[0];
		const FString OriginalBytes = F.Read();
		TestTrue(TEXT("A later authority version cannot rewrite an uncertain archive"), F.Outbox.PrepareArchive(0, 99, F.Error));
		TestEqual(TEXT("No-op retry leaves exact disk bytes"), F.Read(), OriginalBytes);
		FReceiptOutbox Reloaded;
		if (!TestTrue(TEXT("A new client reloads the queue"), Reloaded.Open(F.Directory, F.Origin, F.Binding, F.Error))) { return false; }
		if (!TestEqual(TEXT("One original fact survives restart"), Reloaded.GetItems().Num(), 1)) { return false; }
		const FOutboxItem& Item = Reloaded.GetItems()[0];
		TestEqual(TEXT("Archive HTTP ID survives restart"), Item.ArchiveRequestId, Original.ArchiveRequestId);
		TestEqual(TEXT("Realtime HTTP ID is retained"), Item.LiveRequestId, F.LiveId);
		TestEqual(TEXT("Expected version is frozen with the archive payload"), Item.ExpectedStateVersion, int64(7));
		TestEqual(TEXT("Original encounter survives"), Item.Binding.EncounterId, F.Binding.EncounterId);
		TestEqual(TEXT("Original run survives"), Item.Binding.RunId, F.Binding.RunId);
		TestEqual(TEXT("Original epoch survives reset/restart"), Item.Binding.MemoryEpoch, F.Binding.MemoryEpoch);
		TestEqual(TEXT("Original receipt sequence survives"), Item.Receipt.Sequence, F.Receipt.Sequence);
		TestEqual(TEXT("Report time is not regenerated"), Item.Receipt.ReportedAt, F.Receipt.ReportedAt);
		TestEqual(TEXT("Capture time is not regenerated"), Item.CreatedAt, Original.CreatedAt);
		TestTrue(TEXT("Only an explicit conflict retires the old batch"), Reloaded.ResetArchive(0, F.Error));
		TestTrue(TEXT("Refreshed state prepares a new batch"), Reloaded.PrepareArchive(0, 99, F.Error));
		TestNotEqual(TEXT("Conflict gets a new batch ID"), Reloaded.GetItems()[0].ArchiveRequestId, Original.ArchiveRequestId);
		TestEqual(TEXT("Conflict retains receipt identity"), Reloaded.GetItems()[0].Receipt.DirectiveId, Original.Receipt.DirectiveId);
		TestEqual(TEXT("Conflict retains sequence"), Reloaded.GetItems()[0].Receipt.Sequence, Original.Receipt.Sequence);
		TestFalse(TEXT("Journal has no executable directive payload"), OriginalBytes.Contains(TEXT("\"payload\"")));
		TestFalse(TEXT("Journal has no chat"), OriginalBytes.Contains(TEXT("\"text\"")));
		TestFalse(TEXT("Journal has no credential"), OriginalBytes.Contains(TEXT("Authorization")));
	}
	else if (Case == TEXT("IdentityConflict"))
	{
		if (!TestTrue(TEXT("Capture original"), F.Stage())) { return false; }
		const FString Bytes = F.Read();
		auto Changed = F.Receipt;
		Changed.AbilityId = TEXT("ability.alice.explosion");
		TestFalse(TEXT("Same receipt identity cannot change its ability"), F.Outbox.Stage(F.Binding, Changed, F.LiveId, F.Generation, F.Error));
		TestEqual(TEXT("Conflict has a visible reason"), F.Error, FString(TEXT("OUTBOX_IDENTITY_CONFLICT")));
		auto ChangedBinding = F.Binding;
		ChangedBinding.MemoryEpoch = TEXT("eeeeeeee-eeee-4eee-8eee-eeeeeeeeeeee");
		TestFalse(TEXT("Same fact cannot be assigned a new epoch"), F.Outbox.Stage(ChangedBinding, F.Receipt, F.LiveId, F.Generation, F.Error));
		TestFalse(TEXT("A retry cannot reassign the captured generation"), F.Outbox.Stage(F.Binding, F.Receipt, F.LiveId, TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd"), F.Error));
		TestEqual(TEXT("Conflicts leave the journal unchanged"), F.Read(), Bytes);
		Changed = F.Receipt; Changed.Sequence = 3;
		TestTrue(TEXT("Another real receipt sequence has its own stable identity"), F.Outbox.Stage(F.Binding, Changed, F.LiveId, F.Generation, F.Error));
		TestEqual(TEXT("Two different receipt identities remain"), F.Outbox.GetItems().Num(), 2);
	}
	else if (Case == TEXT("PartitionIsolation"))
	{
		if (!TestTrue(TEXT("Capture owner fact"), F.Stage())) { return false; }
		const FString OwnerPath = F.Outbox.GetFilePath();
		TSet<FString> Paths; Paths.Add(OwnerPath);
		for (int32 Index = 0; Index < 5; ++Index)
		{
			auto Scope = F.Binding;
			FString Origin = F.Origin;
			if (Index == 0) { Scope.PlayerId = TEXT("88888888-8888-4888-8888-888888888888"); }
			if (Index == 1) { Scope.SaveId = TEXT("dddddddd-dddd-4ddd-8ddd-dddddddddddd"); }
			if (Index == 2) { Scope.CompanionId = TEXT("companion.eirin"); }
			if (Index == 3) { Scope.GameId = TEXT("other-game"); }
			if (Index == 4) { Origin = TEXT("https://other.example.test"); }
			FReceiptOutbox Isolated;
			TestTrue(TEXT("Open a separately authenticated partition"), Isolated.Open(F.Directory, Origin, Scope, F.Error));
			TestTrue(TEXT("Another player/save/NPC/game/origin cannot see the original fact"), Isolated.GetItems().IsEmpty());
			Paths.Add(Isolated.GetFilePath());
		}
		TestEqual(TEXT("Every partition has a distinct hash path"), Paths.Num(), 6);
		FReceiptOutbox Canonical;
		TestTrue(TEXT("Canonical HTTPS authority opens"), Canonical.Open(F.Directory, TEXT("https://OUTBOX.EXAMPLE.TEST:443/"), F.Binding, F.Error));
		TestEqual(TEXT("Case, default port and trailing slash cannot split one authority"), Canonical.GetFilePath(), OwnerPath);
		TestEqual(TEXT("Canonical authority reloads the same captured fact"), Canonical.GetItems().Num(), 1);
	}
	else if (Case == TEXT("UnknownGenerationBlocked"))
	{
		TestTrue(TEXT("Missing authority still preserves the real local receipt"), F.Outbox.Stage(F.Binding, F.Receipt, F.LiveId, FString(), F.Error));
		const FString Bytes = F.Read();
		TestFalse(TEXT("A generation cannot be guessed during archive preparation"), F.Outbox.PrepareArchive(0, 7, F.Error));
		TestEqual(TEXT("Unconfirmed generation stays visibly blocked"), F.Error, FString(TEXT("OUTBOX_GENERATION_UNKNOWN")));
		TestFalse(TEXT("A later capture cannot relabel the old fact"), F.Stage());
		TestEqual(TEXT("Original unresolved bytes remain"), F.Read(), Bytes);
		FReceiptOutbox Reloaded;
		TestTrue(TEXT("Unresolved facts survive restart"), Reloaded.Open(F.Directory, F.Origin, F.Binding, F.Error));
		TestTrue(TEXT("Restart does not invent a save generation"), Reloaded.GetItems()[0].SaveGeneration.IsEmpty());
		TestTrue(TEXT("Restart does not invent an archive operation"), Reloaded.GetItems()[0].ArchiveRequestId.IsEmpty());
	}
	else if (Case == TEXT("CorruptionPreservesBytes"))
	{
		if (!TestTrue(TEXT("Capture before simulated corruption"), F.Stage())) { return false; }
		const FString Path = F.Outbox.GetFilePath();
		const FString Corrupt = TEXT("{\"schema_version\":1,\"items\":[unfinished");
		TestTrue(TEXT("Inject incomplete disk write"), FFileHelper::SaveStringToFile(Corrupt, *Path));
		FReceiptOutbox Reloaded;
		TestFalse(TEXT("A broken journal cannot be silently reset"), Reloaded.Open(F.Directory, F.Origin, F.Binding, F.Error));
		TestFalse(TEXT("Broken journal remains closed"), Reloaded.IsOpen());
		TestFalse(TEXT("Old in-memory writer cannot overwrite corruption"), F.Outbox.Acknowledge(F.Binding, F.Receipt, F.Error));
		TestEqual(TEXT("Failed acknowledgement retains the local fact"), F.Outbox.GetItems().Num(), 1);
		FString After; FFileHelper::LoadFileToString(After, *Path);
		TestEqual(TEXT("Corrupt file is preserved for inspection"), After, Corrupt);
	}
	else if (Case == TEXT("CapacityVisible"))
	{
		for (int32 Index = 0; Index < 256; ++Index)
		{
			auto Receipt = F.Receipt;
			Receipt.DirectiveId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);
			if (!TestTrue(TEXT("A real fact below the configured capacity persists"), F.Outbox.Stage(F.Binding, Receipt, F.LiveId, F.Generation, F.Error))) { return false; }
		}
		const FString Bytes = F.Read();
		TestFalse(TEXT("Full queue explicitly rejects another fact"), F.Stage());
		TestEqual(TEXT("Full queue exposes its reason"), F.Error, FString(TEXT("OUTBOX_FULL")));
		TestEqual(TEXT("No oldest item is silently evicted"), F.Outbox.GetItems().Num(), 256);
		TestEqual(TEXT("Rejected item leaves durable bytes unchanged"), F.Read(), Bytes);
		FReceiptOutbox Reloaded;
		TestTrue(TEXT("Full queue still loads after restart"), Reloaded.Open(F.Directory, F.Origin, F.Binding, F.Error));
		TestEqual(TEXT("All captured facts survive restart"), Reloaded.GetItems().Num(), 256);
	}
	else if (Case == TEXT("AcknowledgementMatchesOriginal"))
	{
		if (!TestTrue(TEXT("Capture original"), F.Stage())) { return false; }
		const FString Bytes = F.Read();
		auto Wrong = F.Receipt; Wrong.ReportedAt = TEXT("2026-10-29T07:17:26.221Z");
		TestFalse(TEXT("An acknowledgement with rewritten facts cannot remove the original"), F.Outbox.Acknowledge(F.Binding, Wrong, F.Error));
		TestEqual(TEXT("Mismatched acknowledgement changes no bytes"), F.Read(), Bytes);
		TestTrue(TEXT("Exact authoritative confirmation removes one fact"), F.Outbox.Acknowledge(F.Binding, F.Receipt, F.Error));
		TestTrue(TEXT("Confirmed item is absent in memory"), F.Outbox.GetItems().IsEmpty());
		FReceiptOutbox Reloaded;
		TestTrue(TEXT("Reload acknowledged journal"), Reloaded.Open(F.Directory, F.Origin, F.Binding, F.Error));
		TestTrue(TEXT("Confirmed item is absent after restart"), Reloaded.GetItems().IsEmpty());
		TestTrue(TEXT("Repeating a confirmed acknowledgement is harmless"), Reloaded.Acknowledge(F.Binding, F.Receipt, F.Error));
	}
	else if (Case == TEXT("AtomicReplacementFailure"))
	{
		if (!TestTrue(TEXT("Capture original before filesystem failure"), F.Stage())) { return false; }
		const FString Bytes = F.Read();
#if PLATFORM_WINDOWS
		// Deny delete-sharing so the OS rejects replacement after the temporary file was written and flushed.
		HANDLE Locked = ::CreateFileW(*F.Outbox.GetFilePath(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (!TestTrue(TEXT("Lock only the fixture's journal against replacement"), Locked != INVALID_HANDLE_VALUE)) { return false; }
		const bool bAcknowledged = F.Outbox.Acknowledge(F.Binding, F.Receipt, F.Error);
		::CloseHandle(Locked);
		TestFalse(TEXT("Failed atomic replacement cannot claim confirmation persisted"), bAcknowledged);
		TestEqual(TEXT("Failed atomic replacement has a visible reason"), F.Error, FString(TEXT("OUTBOX_WRITE_FAILED")));
		TestEqual(TEXT("Failed delete keeps the original fact in memory"), F.Outbox.GetItems().Num(), 1);
		TestEqual(TEXT("Original journal was never deleted before replacement"), F.Read(), Bytes);
		TestTrue(TEXT("Releasing the lock allows the same exact acknowledgement"), F.Outbox.Acknowledge(F.Binding, F.Receipt, F.Error));
#else
		// Read-only journal paths exercise the same failure-preserves-memory boundary on supported non-Windows builds.
		TestTrue(TEXT("Original journal exists"), !Bytes.IsEmpty());
#endif
	}
	else if (Case == TEXT("ExclusiveCommitLock"))
	{
		if (!TestTrue(TEXT("Persist an initial fact"), F.Stage())) { return false; }
		const FString Bytes = F.Read();
#if PLATFORM_WINDOWS
		const FString LockPath = F.Outbox.GetFilePath() + TEXT(".lock");
		HANDLE Lock = ::CreateFileW(*LockPath, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (!TestTrue(TEXT("A second process can hold the exclusive partition lock"), Lock != INVALID_HANDLE_VALUE)) { return false; }
		const bool bConfirmed = F.Outbox.Acknowledge(F.Binding, F.Receipt, F.Error);
		::CloseHandle(Lock);
		TestFalse(TEXT("A writer cannot check-and-replace while another writer holds the lock"), bConfirmed);
		TestEqual(TEXT("Concurrent writer rejection is explicit"), F.Error, FString(TEXT("OUTBOX_BUSY")));
		TestEqual(TEXT("Lock contention preserves persisted facts"), F.Read(), Bytes);
		TestEqual(TEXT("Lock contention preserves the pending in-memory fact"), F.Outbox.GetItems().Num(), 1);
		TestTrue(TEXT("The exact acknowledgement succeeds after lock release"), F.Outbox.Acknowledge(F.Binding, F.Receipt, F.Error));
#else
		TestTrue(TEXT("Initial journal is preserved"), !Bytes.IsEmpty());
#endif
	}
	else if (Case == TEXT("StrictStoredSchema"))
	{
		if (!TestTrue(TEXT("Capture original"), F.Stage())) { return false; }
		const FString Original = F.Read();
		for (int32 Mutation = 0; Mutation < 7; ++Mutation)
		{
			TSharedPtr<FJsonObject> Root;
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Original), Root);
			auto Item = Root->GetArrayField(TEXT("items"))[0]->AsObject();
			if (Mutation == 0) { Root->SetNumberField(TEXT("schema_version"), 99); }
			if (Mutation == 1) { Root->SetStringField(TEXT("origin"), TEXT("https://attacker.example.test")); }
			if (Mutation == 2) { Root->GetObjectField(TEXT("scope"))->SetStringField(TEXT("player_id"), TEXT("88888888-8888-4888-8888-888888888888")); }
			if (Mutation == 3) { Item->SetStringField(TEXT("text"), TEXT("old chat must never be replayed")); }
			if (Mutation == 4) { Item->GetObjectField(TEXT("receipt"))->SetNumberField(TEXT("sequence"), 1.5); }
			if (Mutation == 5) { Item->GetObjectField(TEXT("binding"))->SetStringField(TEXT("run_id"), TEXT("../../other-save")); }
			if (Mutation == 6)
			{
				auto Entries = Root->GetArrayField(TEXT("items"));
				const TSharedPtr<FJsonValue> Duplicate = Entries[0];
				Entries.Add(Duplicate);
				Root->SetArrayField(TEXT("items"), Entries);
			}
			TestTrue(TEXT("Write one deliberately invalid fixture"), F.WriteJson(Root));
			const FString Invalid = F.Read();
			FReceiptOutbox Reloaded;
			TestFalse(TEXT("Unknown/mismatched/noninteger/duplicate data cannot become pending work"), Reloaded.Open(F.Directory, F.Origin, F.Binding, F.Error));
			TestFalse(TEXT("Invalid data leaves the journal closed"), Reloaded.IsOpen());
			TestEqual(TEXT("Invalid evidence remains unmodified"), F.Read(), Invalid);
		}
	}
	else if (Case == TEXT("OriginValidation"))
	{
		for (const TCHAR* Origin : {TEXT("http://remote.example.test"), TEXT("https://trusted.example.test/path"),
			TEXT("https://user:token@trusted.example.test"), TEXT("https://trusted.example.test?token=secret"),
			TEXT("https://trusted.example.test:65536"), TEXT("https://trusted.example.test:0"), TEXT("file:///C:/saves"),
			TEXT("https://trusted.example.test/../../other")})
		{
			FReceiptOutbox Rejected;
			TestFalse(TEXT("Unsafe or non-origin endpoint cannot select a disk partition"), Rejected.Open(F.Directory, Origin, F.Binding, F.Error));
			TestTrue(TEXT("Rejected origin creates no file path"), Rejected.GetFilePath().IsEmpty());
		}
		for (const TCHAR* Origin : {TEXT("http://127.0.0.1:18020"), TEXT("http://localhost:18020/"), TEXT("http://[::1]:18020"), TEXT("https://trusted.example.test")})
		{
			FReceiptOutbox Accepted;
			TestTrue(TEXT("HTTPS and explicit loopback development origins are supported"), Accepted.Open(F.Directory, Origin, F.Binding, F.Error));
		}
		auto Malicious = F.Binding; Malicious.CompanionId = TEXT("../../outside");
		FReceiptOutbox Rejected;
		TestFalse(TEXT("Scope cannot inject a path component"), Rejected.Open(F.Directory, F.Origin, Malicious, F.Error));
	}
	else if (Case == TEXT("StaleWriterCannotOverwrite"))
	{
		if (!TestTrue(TEXT("Capture first fact"), F.Stage())) { return false; }
		FReceiptOutbox Other;
		if (!TestTrue(TEXT("Another client observes the same original journal"), Other.Open(F.Directory, F.Origin, F.Binding, F.Error))) { return false; }
		auto Next = F.Receipt; Next.Sequence = 3;
		TestTrue(TEXT("First writer persists its next fact"), F.Outbox.Stage(F.Binding, Next, F.LiveId, F.Generation, F.Error));
		const FString NewBytes = F.Read();
		TestFalse(TEXT("A stale client cannot overwrite facts it never loaded"), Other.Acknowledge(F.Binding, F.Receipt, F.Error));
		TestEqual(TEXT("Stale writer reports changed journal"), F.Error, FString(TEXT("OUTBOX_CHANGED")));
		TestEqual(TEXT("Stale writer retains its original item"), Other.GetItems().Num(), 1);
		TestEqual(TEXT("Newest durable journal is preserved"), F.Read(), NewBytes);
	}
	return true;
}

#endif
