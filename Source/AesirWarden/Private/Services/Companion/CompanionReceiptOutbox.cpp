#include "Services/Companion/CompanionReceiptOutbox.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Internationalization/Regex.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#elif PLATFORM_UNIX
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace CompanionRecovery
{
namespace OutboxDetail
{
constexpr int32 SchemaVersion = 1;
constexpr int32 MaxItems = 256;
constexpr int64 MaxFileBytes = 4 * 1024 * 1024;
constexpr int64 MaxJsonInteger = 9007199254740991LL;

bool Fail(FString& Error, const TCHAR* Code) { Error = Code; return false; }

bool OnlyKeys(const TSharedPtr<FJsonObject>& Object, std::initializer_list<const TCHAR*> Keys)
{
	if (!Object.IsValid()) { return false; }
	for (const auto& Pair : Object->Values)
	{
		bool bKnown = false;
		for (const TCHAR* Key : Keys) { bKnown |= Pair.Key == Key; }
		if (!bKnown) { return false; }
	}
	return true;
}

bool String(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, FString& Out)
{
	const TSharedPtr<FJsonValue> Value = Object.IsValid() ? Object->TryGetField(Key) : nullptr;
	return Value.IsValid() && Value->Type == EJson::String && Value->TryGetString(Out);
}

bool Integer(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, int64& Out, int64 Minimum = 0)
{
	double Value = 0.0;
	const TSharedPtr<FJsonValue> Field = Object.IsValid() ? Object->TryGetField(Key) : nullptr;
	if (!Field.IsValid() || Field->Type != EJson::Number || !Field->TryGetNumber(Value) ||
		!FMath::IsFinite(Value) || Value < static_cast<double>(Minimum) || Value > static_cast<double>(MaxJsonInteger) ||
		Value != FMath::FloorToDouble(Value)) { return false; }
	Out = static_cast<int64>(Value);
	return true;
}

bool Guid(const FString& Value)
{
	FGuid Parsed;
	return FGuid::ParseExact(Value, EGuidFormats::DigitsWithHyphens, Parsed) && Parsed.IsValid() &&
		Value == Parsed.ToString(EGuidFormats::DigitsWithHyphensLower);
}

bool Identifier(const FString& Value)
{
	if (Value.IsEmpty() || Value.Len() > 100 || Value.Contains(TEXT(".."))) { return false; }
	for (TCHAR C : Value)
	{
		if (!((C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') ||
			C == '.' || C == '_' || C == '-')) { return false; }
	}
	return true;
}

bool NormalizeOrigin(const FString& Origin, FString& Out)
{
	static const FRegexPattern Pattern(TEXT("^(https://(?:[A-Za-z0-9.-]+|\\[[0-9A-Fa-f:]+\\])|http://(?:127\\.0\\.0\\.1|localhost|\\[::1\\]))(?::([0-9]{1,5}))?/?$"));
	FRegexMatcher Matcher(Pattern, Origin);
	if (!Matcher.FindNext() || Origin.Contains(TEXT(".."))) { return false; }
	Out = Matcher.GetCaptureGroup(1).ToLower();
	const FString PortText = Matcher.GetCaptureGroup(2);
	if (!PortText.IsEmpty())
	{
		const int32 Port = FCString::Atoi(*PortText);
		if (Port < 1 || Port > 65535) { return false; }
		if (!((Out.StartsWith(TEXT("https://")) && Port == 443) || (Out.StartsWith(TEXT("http://")) && Port == 80)))
		{
			Out += FString::Printf(TEXT(":%d"), Port);
		}
	}
	return true;
}

bool ValidScope(const CompanionScoped::FBinding& Binding)
{
	return Identifier(Binding.GameId) && Guid(Binding.PlayerId) && Guid(Binding.SaveId) && Identifier(Binding.CompanionId);
}

bool SameScope(const CompanionScoped::FBinding& A, const CompanionScoped::FBinding& B)
{
	return A.GameId == B.GameId && A.PlayerId == B.PlayerId && A.SaveId == B.SaveId && A.CompanionId == B.CompanionId;
}

bool ValidBinding(const CompanionScoped::FBinding& Binding)
{
	return ValidScope(Binding) && Guid(Binding.ServiceInstanceId) && Guid(Binding.RunId) &&
		Guid(Binding.RunBindingId) && Guid(Binding.MemoryEpoch) &&
		(Binding.EncounterId.IsEmpty() || Guid(Binding.EncounterId)) &&
		Binding.ControlRevision >= 0 && Binding.ControlRevision <= MaxJsonInteger &&
		Binding.EncounterRevision >= 0 && Binding.EncounterRevision <= MaxJsonInteger;
}

bool SameBinding(const CompanionScoped::FBinding& A, const CompanionScoped::FBinding& B)
{
	return SameScope(A, B) && A.ServiceInstanceId == B.ServiceInstanceId && A.RunId == B.RunId &&
		A.RunBindingId == B.RunBindingId && A.MemoryEpoch == B.MemoryEpoch && A.EncounterId == B.EncounterId &&
		A.ControlRevision == B.ControlRevision && A.EncounterRevision == B.EncounterRevision;
}

bool ValidReceipt(const CompanionCombat::FReceipt& Receipt)
{
	FDateTime Reported;
	return Guid(Receipt.DirectiveId) && Guid(Receipt.RequestId) &&
		static_cast<uint8>(Receipt.Result) <= static_cast<uint8>(CompanionCombat::EReceiptResult::Cancelled) &&
		Receipt.Sequence >= 0 && Receipt.Sequence <= MaxJsonInteger && Receipt.AbilityId.Len() <= 200 &&
		Receipt.ReasonCode.Len() <= 1024 && Receipt.PolicyRevision.Len() <= 1024 &&
		(Receipt.ReportedAt.EndsWith(TEXT("Z")) || Receipt.ReportedAt.EndsWith(TEXT("+00:00"))) &&
		FDateTime::ParseIso8601(*Receipt.ReportedAt, Reported);
}

bool SameReceipt(const CompanionCombat::FReceipt& A, const CompanionCombat::FReceipt& B)
{
	return A.DirectiveId == B.DirectiveId && A.RequestId == B.RequestId && A.AbilityId == B.AbilityId &&
		A.ReasonCode == B.ReasonCode && A.PolicyRevision == B.PolicyRevision && A.ReportedAt == B.ReportedAt &&
		A.Result == B.Result && A.Sequence == B.Sequence;
}

bool SameIdentity(const FOutboxItem& Item, const CompanionScoped::FBinding& Binding, const CompanionCombat::FReceipt& Receipt)
{
	return SameScope(Item.Binding, Binding) && Item.Binding.RunId == Binding.RunId &&
		Item.Binding.EncounterId == Binding.EncounterId && Item.Receipt.DirectiveId == Receipt.DirectiveId &&
		Item.Receipt.Sequence == Receipt.Sequence;
}

TSharedRef<FJsonObject> ScopeJson(const CompanionScoped::FBinding& Binding)
{
	auto Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("game_id"), Binding.GameId);
	Json->SetStringField(TEXT("player_id"), Binding.PlayerId);
	Json->SetStringField(TEXT("save_id"), Binding.SaveId);
	Json->SetStringField(TEXT("companion_id"), Binding.CompanionId);
	return Json;
}

bool ReadScope(const TSharedPtr<FJsonObject>& Json, CompanionScoped::FBinding& Binding)
{
	return OnlyKeys(Json, {TEXT("game_id"), TEXT("player_id"), TEXT("save_id"), TEXT("companion_id")}) &&
		String(Json, TEXT("game_id"), Binding.GameId) && String(Json, TEXT("player_id"), Binding.PlayerId) &&
		String(Json, TEXT("save_id"), Binding.SaveId) && String(Json, TEXT("companion_id"), Binding.CompanionId) && ValidScope(Binding);
}

TSharedRef<FJsonObject> BindingJson(const CompanionScoped::FBinding& Binding)
{
	auto Json = ScopeJson(Binding);
	Json->SetStringField(TEXT("service_instance_id"), Binding.ServiceInstanceId);
	Json->SetStringField(TEXT("run_id"), Binding.RunId);
	Json->SetStringField(TEXT("run_binding_id"), Binding.RunBindingId);
	Json->SetStringField(TEXT("memory_epoch"), Binding.MemoryEpoch);
	Json->SetStringField(TEXT("encounter_id"), Binding.EncounterId);
	Json->SetNumberField(TEXT("control_revision"), Binding.ControlRevision);
	Json->SetNumberField(TEXT("encounter_revision"), Binding.EncounterRevision);
	return Json;
}

bool ReadBinding(const TSharedPtr<FJsonObject>& Json, CompanionScoped::FBinding& Binding)
{
	return OnlyKeys(Json, {TEXT("game_id"), TEXT("player_id"), TEXT("save_id"), TEXT("companion_id"),
		TEXT("service_instance_id"), TEXT("run_id"), TEXT("run_binding_id"), TEXT("memory_epoch"), TEXT("encounter_id"),
		TEXT("control_revision"), TEXT("encounter_revision")}) &&
		String(Json, TEXT("game_id"), Binding.GameId) && String(Json, TEXT("player_id"), Binding.PlayerId) &&
		String(Json, TEXT("save_id"), Binding.SaveId) && String(Json, TEXT("companion_id"), Binding.CompanionId) &&
		String(Json, TEXT("service_instance_id"), Binding.ServiceInstanceId) && String(Json, TEXT("run_id"), Binding.RunId) &&
		String(Json, TEXT("run_binding_id"), Binding.RunBindingId) && String(Json, TEXT("memory_epoch"), Binding.MemoryEpoch) &&
		String(Json, TEXT("encounter_id"), Binding.EncounterId) && Integer(Json, TEXT("control_revision"), Binding.ControlRevision) &&
		Integer(Json, TEXT("encounter_revision"), Binding.EncounterRevision) && ValidBinding(Binding);
}

bool ReadReceipt(const TSharedPtr<FJsonObject>& Json, const CompanionScoped::FBinding& Binding, CompanionCombat::FReceipt& Receipt)
{
	FString Protocol, Agent, Encounter, Result;
	if (!OnlyKeys(Json, {TEXT("protocol_version"), TEXT("order_id"), TEXT("result"), TEXT("encounter_id"), TEXT("request_id"),
		TEXT("agent_id"), TEXT("ability_id"), TEXT("reason_code"), TEXT("policy_revision"), TEXT("reported_at"), TEXT("sequence")}) ||
		!String(Json, TEXT("protocol_version"), Protocol) || Protocol != TEXT("0.4") ||
		!String(Json, TEXT("order_id"), Receipt.DirectiveId) || !String(Json, TEXT("result"), Result) ||
		!String(Json, TEXT("request_id"), Receipt.RequestId) || !String(Json, TEXT("agent_id"), Agent) || Agent != Binding.CompanionId ||
		!String(Json, TEXT("reason_code"), Receipt.ReasonCode) || !String(Json, TEXT("policy_revision"), Receipt.PolicyRevision) ||
		!String(Json, TEXT("reported_at"), Receipt.ReportedAt) || !Integer(Json, TEXT("sequence"), Receipt.Sequence)) { return false; }
	const auto EncounterValue = Json->TryGetField(TEXT("encounter_id"));
	if (!EncounterValue.IsValid() || (Binding.EncounterId.IsEmpty() ? EncounterValue->Type != EJson::Null :
		(!String(Json, TEXT("encounter_id"), Encounter) || Encounter != Binding.EncounterId))) { return false; }
	if (Json->HasField(TEXT("ability_id")) && !String(Json, TEXT("ability_id"), Receipt.AbilityId)) { return false; }
	using CompanionCombat::EReceiptResult;
	if (Result == TEXT("accepted")) { Receipt.Result = EReceiptResult::Accepted; }
	else if (Result == TEXT("executed")) { Receipt.Result = EReceiptResult::Executed; }
	else if (Result == TEXT("rejected")) { Receipt.Result = EReceiptResult::Rejected; }
	else if (Result == TEXT("expired")) { Receipt.Result = EReceiptResult::Expired; }
	else if (Result == TEXT("cancelled")) { Receipt.Result = EReceiptResult::Cancelled; }
	else { return false; }
	return ValidReceipt(Receipt);
}

TSharedRef<FJsonObject> ItemJson(const FOutboxItem& Item)
{
	auto Json = MakeShared<FJsonObject>();
	Json->SetObjectField(TEXT("binding"), BindingJson(Item.Binding));
	Json->SetObjectField(TEXT("receipt"), CompanionCombat::BuildExecutionBody(Item.Binding, Item.LiveRequestId, Item.Receipt)->GetObjectField(TEXT("receipt")));
	Json->SetStringField(TEXT("live_request_id"), Item.LiveRequestId);
	Json->SetStringField(TEXT("save_generation"), Item.SaveGeneration);
	Json->SetStringField(TEXT("archive_request_id"), Item.ArchiveRequestId);
	Json->SetNumberField(TEXT("expected_state_version"), Item.ExpectedStateVersion);
	Json->SetStringField(TEXT("created_at"), Item.CreatedAt.ToIso8601());
	return Json;
}

bool ReadItem(const TSharedPtr<FJsonObject>& Json, FOutboxItem& Item)
{
	const TSharedPtr<FJsonObject>* BindingJsonPtr = nullptr;
	const TSharedPtr<FJsonObject>* ReceiptJsonPtr = nullptr;
	FString Created;
	return OnlyKeys(Json, {TEXT("binding"), TEXT("receipt"), TEXT("live_request_id"), TEXT("save_generation"),
		TEXT("archive_request_id"), TEXT("expected_state_version"), TEXT("created_at")}) &&
		Json->TryGetObjectField(TEXT("binding"), BindingJsonPtr) && ReadBinding(*BindingJsonPtr, Item.Binding) &&
		Json->TryGetObjectField(TEXT("receipt"), ReceiptJsonPtr) && ReadReceipt(*ReceiptJsonPtr, Item.Binding, Item.Receipt) &&
		String(Json, TEXT("live_request_id"), Item.LiveRequestId) && Guid(Item.LiveRequestId) &&
		String(Json, TEXT("save_generation"), Item.SaveGeneration) && (Item.SaveGeneration.IsEmpty() || Guid(Item.SaveGeneration)) &&
		String(Json, TEXT("archive_request_id"), Item.ArchiveRequestId) &&
		Integer(Json, TEXT("expected_state_version"), Item.ExpectedStateVersion, -1) &&
		(Item.ArchiveRequestId.IsEmpty() ? Item.ExpectedStateVersion == -1 :
			(Guid(Item.ArchiveRequestId) && !Item.SaveGeneration.IsEmpty() && Item.ExpectedStateVersion >= 0)) &&
		String(Json, TEXT("created_at"), Created) && Created.EndsWith(TEXT("Z")) &&
		FDateTime::ParseIso8601(*Created, Item.CreatedAt) && Item.CreatedAt.GetTicks() > 0;
}

FString Hash(const TArray<uint8>& Bytes)
{
	return FSHA1::HashBuffer(Bytes.GetData(), static_cast<uint64>(Bytes.Num())).ToString();
}

FString Hash(const FString& Text)
{
	FTCHARToUTF8 Utf8(*Text);
	return FSHA1::HashBuffer(Utf8.Get(), static_cast<uint64>(Utf8.Length())).ToString();
}

bool CurrentHash(const FString& Path, FString& Out)
{
	Out.Empty();
	if (!IFileManager::Get().FileExists(*Path)) { return !IFileManager::Get().DirectoryExists(*Path); }
	const int64 Size = IFileManager::Get().FileSize(*Path);
	if (Size < 0 || Size > MaxFileBytes) { return false; }
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path)) { return false; }
	Out = Hash(Bytes);
	return true;
}

bool AtomicReplace(const FString& Target, const FString& Temporary)
{
#if PLATFORM_WINDOWS
	return ::MoveFileExW(*Temporary, *Target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#elif PLATFORM_UNIX
	FTCHARToUTF8 SourceUtf8(*Temporary), TargetUtf8(*Target);
	return std::rename(SourceUtf8.Get(), TargetUtf8.Get()) == 0;
#else
	// Do not implement replacement by deleting the last confirmed journal first.
	return false;
#endif
}

/** The hash check and replacement must be exclusive across GameInstances and processes. */
class FCommitLock
{
public:
	explicit FCommitLock(const FString& JournalPath)
	{
#if PLATFORM_WINDOWS
		Handle = ::CreateFileW(*(JournalPath + TEXT(".lock")), GENERIC_READ | GENERIC_WRITE,
			0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#elif PLATFORM_UNIX
		FTCHARToUTF8 LockPath(*(JournalPath + TEXT(".lock")));
		Handle = ::open(LockPath.Get(), O_CREAT | O_RDWR, 0600);
		if (Handle >= 0 && ::flock(Handle, LOCK_EX | LOCK_NB) != 0) { ::close(Handle); Handle = -1; }
#endif
	}
	~FCommitLock()
	{
#if PLATFORM_WINDOWS
		if (Handle != INVALID_HANDLE_VALUE) { ::CloseHandle(Handle); }
#elif PLATFORM_UNIX
		if (Handle >= 0) { ::flock(Handle, LOCK_UN); ::close(Handle); }
#endif
	}
	bool IsLocked() const
	{
#if PLATFORM_WINDOWS
		return Handle != INVALID_HANDLE_VALUE;
#elif PLATFORM_UNIX
		return Handle >= 0;
#else
		return false;
#endif
	}
private:
#if PLATFORM_WINDOWS
	HANDLE Handle = INVALID_HANDLE_VALUE;
#elif PLATFORM_UNIX
	int Handle = -1;
#endif
};
}

void FReceiptOutbox::Close()
{
	Items.Empty(); FilePath.Empty(); ServiceOrigin.Empty(); LoadedFileHash.Empty(); Partition = {}; bOpen = false;
}

bool FReceiptOutbox::Open(const FString& Directory, const FString& Origin, const CompanionScoped::FBinding& Scope, FString& Error)
{
	using namespace OutboxDetail;
	Close(); Error.Reset();
	FString NormalizedOrigin;
	if (Directory.IsEmpty() || !NormalizeOrigin(Origin, NormalizedOrigin) || !ValidScope(Scope))
	{
		return Fail(Error, TEXT("OUTBOX_INVALID_PARTITION"));
	}
	FString Root = FPaths::ConvertRelativePathToFull(Directory);
	FPaths::NormalizeDirectoryName(Root);
	if (!FPaths::CollapseRelativeDirectories(Root)) { return Fail(Error, TEXT("OUTBOX_INVALID_DIRECTORY")); }
	// Length-prefixed partition components cannot alias through separator injection.
	FString Key;
	for (const FString& Part : {NormalizedOrigin, Scope.GameId, Scope.PlayerId, Scope.SaveId, Scope.CompanionId})
	{
		Key += FString::Printf(TEXT("%d:"), Part.Len()) + Part;
	}
	const FString CandidatePath = FPaths::Combine(Root, Hash(Key).ToLower() + TEXT(".json"));
	if (!FPaths::IsUnderDirectory(CandidatePath, Root)) { return Fail(Error, TEXT("OUTBOX_INVALID_DIRECTORY")); }
	FString ExistingHash;
	if (!CurrentHash(CandidatePath, ExistingHash)) { return Fail(Error, TEXT("OUTBOX_READ_FAILED")); }
	TArray<FOutboxItem> Loaded;
	if (!ExistingHash.IsEmpty())
	{
		FString Text, StoredOrigin;
		TSharedPtr<FJsonObject> Json;
		const TSharedPtr<FJsonObject>* StoredScope = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
		CompanionScoped::FBinding ParsedScope;
		int64 StoredSchema = 0;
		if (!FFileHelper::LoadFileToString(Text, *CandidatePath) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Json) ||
			!OnlyKeys(Json, {TEXT("schema_version"), TEXT("origin"), TEXT("scope"), TEXT("items")}) ||
			!Integer(Json, TEXT("schema_version"), StoredSchema) || StoredSchema != SchemaVersion ||
			!String(Json, TEXT("origin"), StoredOrigin) || StoredOrigin != NormalizedOrigin ||
			!Json->TryGetObjectField(TEXT("scope"), StoredScope) || !ReadScope(*StoredScope, ParsedScope) || !SameScope(ParsedScope, Scope) ||
			!Json->TryGetArrayField(TEXT("items"), Entries) || Entries->Num() > MaxItems)
		{
			return Fail(Error, TEXT("OUTBOX_CORRUPT"));
		}
		for (const auto& Entry : *Entries)
		{
			FOutboxItem Item;
			if (!Entry.IsValid() || Entry->Type != EJson::Object || !ReadItem(Entry->AsObject(), Item) || !SameScope(Item.Binding, Scope))
			{
				return Fail(Error, TEXT("OUTBOX_CORRUPT"));
			}
			for (const auto& Prior : Loaded)
			{
				if (SameIdentity(Prior, Item.Binding, Item.Receipt)) { return Fail(Error, TEXT("OUTBOX_DUPLICATE_IDENTITY")); }
			}
			Loaded.Add(MoveTemp(Item));
		}
	}
	FilePath = CandidatePath; ServiceOrigin = NormalizedOrigin; Partition = Scope;
	LoadedFileHash = ExistingHash; Items = MoveTemp(Loaded); bOpen = true;
	return true;
}

bool FReceiptOutbox::Commit(const TArray<FOutboxItem>& Candidate, FString& Error)
{
	using namespace OutboxDetail;
	if (!bOpen) { return Fail(Error, TEXT("OUTBOX_NOT_OPEN")); }
	if (Candidate.Num() > MaxItems) { return Fail(Error, TEXT("OUTBOX_FULL")); }
	IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
	if (!Files.CreateDirectoryTree(*FPaths::GetPath(FilePath))) { return Fail(Error, TEXT("OUTBOX_WRITE_FAILED")); }
	FCommitLock Lock(FilePath);
	if (!Lock.IsLocked()) { return Fail(Error, TEXT("OUTBOX_BUSY")); }
	FString ExistingHash;
	if (!CurrentHash(FilePath, ExistingHash) || ExistingHash != LoadedFileHash) { return Fail(Error, TEXT("OUTBOX_CHANGED")); }
	auto Json = MakeShared<FJsonObject>();
	Json->SetNumberField(TEXT("schema_version"), SchemaVersion);
	Json->SetStringField(TEXT("origin"), ServiceOrigin);
	Json->SetObjectField(TEXT("scope"), ScopeJson(Partition));
	TArray<TSharedPtr<FJsonValue>> Entries;
	for (const auto& Item : Candidate) { Entries.Add(MakeShared<FJsonValueObject>(ItemJson(Item))); }
	Json->SetArrayField(TEXT("items"), Entries);
	FString Text;
	if (!FJsonSerializer::Serialize(Json, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text)))
	{
		return Fail(Error, TEXT("OUTBOX_SERIALIZE_FAILED"));
	}
	FTCHARToUTF8 Utf8(*Text);
	if (Utf8.Length() > MaxFileBytes) { return Fail(Error, TEXT("OUTBOX_FULL")); }
	const FString Temporary = FilePath + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
	TUniquePtr<IFileHandle> Writer(Files.OpenWrite(*Temporary));
	if (!Writer) { return Fail(Error, TEXT("OUTBOX_WRITE_FAILED")); }
	const bool bWritten = Writer->Write(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length()) && Writer->Flush(true);
	Writer.Reset();
	if (!bWritten || !CurrentHash(FilePath, ExistingHash) || ExistingHash != LoadedFileHash || !AtomicReplace(FilePath, Temporary))
	{
		Files.DeleteFile(*Temporary);
		return Fail(Error, TEXT("OUTBOX_WRITE_FAILED"));
	}
	LoadedFileHash = FSHA1::HashBuffer(Utf8.Get(), static_cast<uint64>(Utf8.Length())).ToString();
	Items = Candidate;
	return true;
}

bool FReceiptOutbox::Stage(const CompanionScoped::FBinding& Binding, const CompanionCombat::FReceipt& Receipt,
	const FString& LiveRequestId, const FString& SaveGeneration, FString& Error)
{
	using namespace OutboxDetail;
	Error.Reset();
	if (!bOpen || !SameScope(Binding, Partition) || !ValidBinding(Binding) || !ValidReceipt(Receipt) ||
		!Guid(LiveRequestId) || (!SaveGeneration.IsEmpty() && !Guid(SaveGeneration)))
	{
		return Fail(Error, TEXT("OUTBOX_INVALID_RECEIPT"));
	}
	for (const auto& Item : Items)
	{
		if (SameIdentity(Item, Binding, Receipt))
		{
			return (SameBinding(Item.Binding, Binding) && SameReceipt(Item.Receipt, Receipt) &&
				Item.LiveRequestId == LiveRequestId && Item.SaveGeneration == SaveGeneration) || Fail(Error, TEXT("OUTBOX_IDENTITY_CONFLICT"));
		}
	}
	if (Items.Num() >= MaxItems) { return Fail(Error, TEXT("OUTBOX_FULL")); }
	TArray<FOutboxItem> Candidate = Items;
	FOutboxItem& Item = Candidate.AddDefaulted_GetRef();
	Item.Binding = Binding; Item.Receipt = Receipt; Item.LiveRequestId = LiveRequestId;
	Item.SaveGeneration = SaveGeneration; Item.CreatedAt = FDateTime::UtcNow();
	return Commit(Candidate, Error);
}

bool FReceiptOutbox::Acknowledge(const CompanionScoped::FBinding& Binding, const CompanionCombat::FReceipt& Receipt, FString& Error)
{
	using namespace OutboxDetail;
	Error.Reset();
	if (!bOpen || !SameScope(Binding, Partition) || !ValidBinding(Binding) || !ValidReceipt(Receipt))
	{
		return Fail(Error, TEXT("OUTBOX_INVALID_ACKNOWLEDGEMENT"));
	}
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		if (SameIdentity(Items[Index], Binding, Receipt))
		{
			if (!SameBinding(Items[Index].Binding, Binding) || !SameReceipt(Items[Index].Receipt, Receipt))
			{
				return Fail(Error, TEXT("OUTBOX_IDENTITY_CONFLICT"));
			}
			TArray<FOutboxItem> Candidate = Items;
			Candidate.RemoveAt(Index);
			return Commit(Candidate, Error);
		}
	}
	return true;
}

bool FReceiptOutbox::PrepareArchive(int32 Index, int64 StateVersion, FString& Error)
{
	using namespace OutboxDetail;
	Error.Reset();
	if (!bOpen || !Items.IsValidIndex(Index)) { return Fail(Error, TEXT("OUTBOX_INVALID_INDEX")); }
	if (Items[Index].SaveGeneration.IsEmpty()) { return Fail(Error, TEXT("OUTBOX_GENERATION_UNKNOWN")); }
	if (StateVersion < 0 || StateVersion > MaxJsonInteger) { return Fail(Error, TEXT("OUTBOX_INVALID_VERSION")); }
	// An uncertain archive must retain the complete original request, including its old expected version.
	if (!Items[Index].ArchiveRequestId.IsEmpty()) { return true; }
	TArray<FOutboxItem> Candidate = Items;
	Candidate[Index].ArchiveRequestId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);
	Candidate[Index].ExpectedStateVersion = StateVersion;
	return Commit(Candidate, Error);
}

bool FReceiptOutbox::ResetArchive(int32 Index, FString& Error)
{
	using namespace OutboxDetail;
	Error.Reset();
	if (!bOpen || !Items.IsValidIndex(Index)) { return Fail(Error, TEXT("OUTBOX_INVALID_INDEX")); }
	if (Items[Index].ArchiveRequestId.IsEmpty()) { return true; }
	TArray<FOutboxItem> Candidate = Items;
	Candidate[Index].ArchiveRequestId.Empty(); Candidate[Index].ExpectedStateVersion = -1;
	return Commit(Candidate, Error);
}
}
