#include "Services/Companion/CompanionRecoveryProtocol.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#include <initializer_list>

namespace CompanionRecovery
{
namespace ProtocolDetail
{
constexpr double MaxExactJsonInteger = 9007199254740991.0;

bool Fail(FString& Error, const TCHAR* Code)
{
	Error = Code;
	return false;
}

bool String(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, FString& Out)
{
	const auto Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	return Value.IsValid() && Value->Type == EJson::String && Value->TryGetString(Out);
}

bool Object(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, TSharedPtr<FJsonObject>& Out)
{
	const TSharedPtr<FJsonObject>* Value = nullptr;
	if (!Root.IsValid() || !Root->TryGetObjectField(Key, Value) || !Value || !Value->IsValid()) { return false; }
	Out = *Value;
	return true;
}

bool OnlyKeys(const TSharedPtr<FJsonObject>& Root, std::initializer_list<const TCHAR*> Allowed)
{
	if (!Root.IsValid()) { return false; }
	for (const auto& Pair : Root->Values)
	{
		bool bKnown = false;
		for (const TCHAR* Key : Allowed) { bKnown |= Pair.Key == Key; }
		if (!bKnown) { return false; }
	}
	return true;
}

bool Guid(const FString& Value)
{
	FGuid Parsed;
	return FGuid::ParseExact(Value, EGuidFormats::DigitsWithHyphens, Parsed);
}

bool SameGuid(const FString& A, const FString& B)
{
	FGuid ParsedA;
	FGuid ParsedB;
	return FGuid::ParseExact(A, EGuidFormats::DigitsWithHyphens, ParsedA) &&
		FGuid::ParseExact(B, EGuidFormats::DigitsWithHyphens, ParsedB) && ParsedA == ParsedB;
}

bool MatchGuid(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, const FString& Expected)
{
	FString Actual;
	return String(Root, Key, Actual) && SameGuid(Actual, Expected);
}

bool MatchString(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, const FString& Expected)
{
	FString Actual;
	return String(Root, Key, Actual) && Actual == Expected;
}

bool Null(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key)
{
	const auto Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	return Value.IsValid() && Value->Type == EJson::Null;
}

bool Integer(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, int64& Out, bool bSigned = false)
{
	const auto Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	double Number = 0.0;
	if (!Value.IsValid() || Value->Type != EJson::Number || !Value->TryGetNumber(Number) ||
		!FMath::IsFinite(Number) || Number < (bSigned ? -MaxExactJsonInteger : 0.0) ||
		Number > MaxExactJsonInteger || FMath::FloorToDouble(Number) != Number) { return false; }
	Out = static_cast<int64>(Number);
	return true;
}

bool Bool(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, bool& Out)
{
	const auto Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	return Value.IsValid() && Value->Type == EJson::Boolean && Value->TryGetBool(Out);
}

bool Scope(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Expected)
{
	TSharedPtr<FJsonObject> Value;
	return Object(Root, TEXT("scope"), Value) &&
		OnlyKeys(Value, {TEXT("game_id"), TEXT("player_id"), TEXT("save_id"), TEXT("companion_id")}) &&
		!Expected.GameId.IsEmpty() && !Expected.CompanionId.IsEmpty() &&
		MatchString(Value, TEXT("game_id"), Expected.GameId) &&
		MatchGuid(Value, TEXT("player_id"), Expected.PlayerId) &&
		MatchGuid(Value, TEXT("save_id"), Expected.SaveId) &&
		MatchString(Value, TEXT("companion_id"), Expected.CompanionId);
}

bool Base(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Expected,
	FString& OutInstance, int64& OutVersion)
{
	return MatchString(Root, TEXT("protocol_version"), TEXT("0.4")) && Scope(Root, Expected) &&
		String(Root, TEXT("service_instance_id"), OutInstance) && Guid(OutInstance) &&
		Integer(Root, TEXT("state_version"), OutVersion);
}

bool StringField(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key)
{
	FString Ignored;
	return String(Root, Key, Ignored);
}

bool Enum(const FString& Value, std::initializer_list<const TCHAR*> Choices)
{
	for (const TCHAR* Choice : Choices) { if (Value == Choice) { return true; } }
	return false;
}

bool StringArray(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key)
{
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (!Root.IsValid() || !Root->TryGetArrayField(Key, Values) || !Values) { return false; }
	for (const auto& Value : *Values) { if (!Value.IsValid() || Value->Type != EJson::String) { return false; } }
	return true;
}

bool MemoryEntry(const TSharedPtr<FJsonObject>& Entry)
{
	FString Id, Content, Importance, Source;
	return OnlyKeys(Entry, {TEXT("entry_id"), TEXT("content"), TEXT("importance"), TEXT("source"),
		TEXT("game_time"), TEXT("real_time"), TEXT("tags")}) &&
		String(Entry, TEXT("entry_id"), Id) && Guid(Id) && String(Entry, TEXT("content"), Content) &&
		!Content.IsEmpty() && Content.Len() <= 2000 && String(Entry, TEXT("importance"), Importance) &&
		Enum(Importance, {TEXT("low"), TEXT("normal"), TEXT("high"), TEXT("critical")}) &&
		String(Entry, TEXT("source"), Source) && Enum(Source, {TEXT("player_statement"), TEXT("shared_experience"),
			TEXT("promise"), TEXT("observation"), TEXT("summary")}) &&
		StringField(Entry, TEXT("game_time")) && StringField(Entry, TEXT("real_time")) && StringArray(Entry, TEXT("tags"));
}

bool NonnegativeNumber(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key)
{
	const auto Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	double Number = 0.0;
	return Value.IsValid() && Value->Type == EJson::Number && Value->TryGetNumber(Number) &&
		FMath::IsFinite(Number) && Number >= 0.0;
}

bool Impression(const TSharedPtr<FJsonObject>& Entry)
{
	FString Topic, Origin;
	int64 Count = 0;
	bool bSalient = false;
	return OnlyKeys(Entry, {TEXT("topic"), TEXT("mention_count"), TEXT("salient"), TEXT("salience_boost"),
		TEXT("origin"), TEXT("first_seen"), TEXT("last_seen"), TEXT("weight")}) &&
		String(Entry, TEXT("topic"), Topic) && !Topic.IsEmpty() && Topic.Len() <= 32 &&
		Integer(Entry, TEXT("mention_count"), Count) && Count >= 1 && Bool(Entry, TEXT("salient"), bSalient) &&
		(Null(Entry, TEXT("salience_boost")) || NonnegativeNumber(Entry, TEXT("salience_boost"))) &&
		String(Entry, TEXT("origin"), Origin) && Enum(Origin, {TEXT("player"), TEXT("companion")}) &&
		StringField(Entry, TEXT("first_seen")) && StringField(Entry, TEXT("last_seen")) &&
		NonnegativeNumber(Entry, TEXT("weight"));
}

bool Memory(const TSharedPtr<FJsonObject>& Root)
{
	TSharedPtr<FJsonObject> Value;
	if (!Object(Root, TEXT("memory"), Value) || !OnlyKeys(Value,
		{TEXT("short_term"), TEXT("summaries"), TEXT("archive"), TEXT("impressions")})) { return false; }
	for (const TCHAR* Key : {TEXT("short_term"), TEXT("summaries"), TEXT("archive"), TEXT("impressions")})
	{
		const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
		if (!Value->TryGetArrayField(Key, Entries) || !Entries) { return false; }
		for (const auto& Entry : *Entries)
		{
			if (!Entry.IsValid() || Entry->Type != EJson::Object ||
				!(FCString::Strcmp(Key, TEXT("impressions")) == 0 ? Impression(Entry->AsObject()) : MemoryEntry(Entry->AsObject())))
				{ return false; }
		}
	}
	return true;
}

bool Relationship(const TSharedPtr<FJsonObject>& Root)
{
	if (Null(Root, TEXT("relationship"))) { return true; }
	TSharedPtr<FJsonObject> Value, LastEvents;
	int64 Score = 0, Daily = 0;
	const TArray<TSharedPtr<FJsonValue>>* Events = nullptr;
	if (!Object(Root, TEXT("relationship"), Value) ||
		!OnlyKeys(Value, {TEXT("value"), TEXT("stage"), TEXT("day"), TEXT("daily_net"), TEXT("recent_events"), TEXT("last_event_at")}) ||
		!Integer(Value, TEXT("value"), Score) || Score > 100 || !Integer(Value, TEXT("daily_net"), Daily, true) ||
		!StringField(Value, TEXT("stage")) || !StringField(Value, TEXT("day")) ||
		!Object(Value, TEXT("last_event_at"), LastEvents) || !Value->TryGetArrayField(TEXT("recent_events"), Events) || !Events)
		{ return false; }
	for (const auto& Pair : LastEvents->Values)
		{ if (!Pair.Value.IsValid() || Pair.Value->Type != EJson::String) { return false; } }
	for (const auto& Event : *Events)
	{
		int64 Delta = 0;
		if (!Event.IsValid() || Event->Type != EJson::Object) { return false; }
		const auto Entry = Event->AsObject();
		if (!OnlyKeys(Entry, {TEXT("event_type"), TEXT("occurred_at"), TEXT("delta")}) ||
			!StringField(Entry, TEXT("event_type")) || !StringField(Entry, TEXT("occurred_at")) ||
			!Integer(Entry, TEXT("delta"), Delta, true)) { return false; }
	}
	return true;
}
}

bool ParseState(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Expected,
	FState& Out, FString& Error)
{
	using namespace ProtocolDetail;
	Out = FState{};
	Error.Reset();
	FState Parsed;
	if (!OnlyKeys(Root, {TEXT("protocol_version"), TEXT("scope"), TEXT("service_instance_id"), TEXT("state_version"),
		TEXT("save_generation"), TEXT("memory_epoch"), TEXT("memory"), TEXT("relationship")}) ||
		!Base(Root, Expected, Parsed.ServiceInstanceId, Parsed.StateVersion) ||
		!SameGuid(Parsed.ServiceInstanceId, Expected.ServiceInstanceId) ||
		!String(Root, TEXT("save_generation"), Parsed.SaveGeneration) || !Guid(Parsed.SaveGeneration) ||
		!String(Root, TEXT("memory_epoch"), Parsed.MemoryEpoch) || !Guid(Parsed.MemoryEpoch) ||
		!Memory(Root) || !Relationship(Root))
		{ return Fail(Error, TEXT("RECOVERY_STATE_INVALID")); }
	Out = MoveTemp(Parsed);
	return true;
}

TSharedRef<FJsonObject> BuildReceiptArchive(const CompanionScoped::FBinding& Origin,
	const CompanionCombat::FReceipt& Receipt, const FString& HttpRequestId,
	const FString& SaveGeneration, int64 ExpectedStateVersion)
{
	const auto Execution = CompanionCombat::BuildExecutionBody(Origin, HttpRequestId, Receipt);
	auto Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("protocol_version"), TEXT("0.4"));
	Body->SetStringField(TEXT("request_id"), HttpRequestId);
	Body->SetStringField(TEXT("save_id"), Origin.SaveId);
	Body->SetStringField(TEXT("companion_id"), Origin.CompanionId);
	Body->SetStringField(TEXT("origin_run_id"), Origin.RunId);
	Body->SetStringField(TEXT("origin_memory_epoch"), Origin.MemoryEpoch);
	Body->SetStringField(TEXT("save_generation"), SaveGeneration);
	Body->SetNumberField(TEXT("expected_state_version"), ExpectedStateVersion);
	Body->SetArrayField(TEXT("receipts"), {MakeShared<FJsonValueObject>(Execution->GetObjectField(TEXT("receipt")))});
	return Body;
}

bool ParseReceiptArchive(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Origin,
	const FString& HttpRequestId, int64& OutStateVersion, bool& bOutDuplicate, FString& Error)
{
	using namespace ProtocolDetail;
	OutStateVersion = 0;
	bOutDuplicate = false;
	Error.Reset();
	FString Instance;
	int64 Version = 0, Stored = 0;
	bool bDuplicate = false;
	if (!OnlyKeys(Root, {TEXT("protocol_version"), TEXT("scope"), TEXT("service_instance_id"), TEXT("state_version"),
		TEXT("request_id"), TEXT("origin_run_id"), TEXT("stored"), TEXT("duplicate")}) ||
		!Base(Root, Origin, Instance, Version) || !MatchGuid(Root, TEXT("request_id"), HttpRequestId) ||
		!MatchGuid(Root, TEXT("origin_run_id"), Origin.RunId) || !Integer(Root, TEXT("stored"), Stored) ||
		Stored > 1 || !Bool(Root, TEXT("duplicate"), bDuplicate) || (bDuplicate && Stored != 0))
		{ return Fail(Error, TEXT("RECOVERY_RECEIPT_ACK_INVALID")); }
	// Durable replay may return the instance which originally committed this HTTP operation.
	OutStateVersion = Version;
	bOutDuplicate = bDuplicate;
	return true;
}

bool ValidateHistoricalDirective(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Origin,
	const CompanionCombat::FReceipt& Receipt, FString& Error)
{
	using namespace ProtocolDetail;
	Error.Reset();
	FString Instance, State;
	int64 Version = 0, Count = 0, Sequence = 0;
	bool bTerminal = false;
	if (!OnlyKeys(Root, {TEXT("protocol_version"), TEXT("scope"), TEXT("service_instance_id"), TEXT("state_version"),
		TEXT("directive_id"), TEXT("origin_request_id"), TEXT("run_id"), TEXT("origin_service_instance_id"),
		TEXT("origin_memory_epoch"), TEXT("state"), TEXT("last_result"), TEXT("terminal"), TEXT("sequence"), TEXT("receipt_count")}) ||
		!Base(Root, Origin, Instance, Version) || !MatchGuid(Root, TEXT("directive_id"), Receipt.DirectiveId) ||
		!MatchGuid(Root, TEXT("origin_request_id"), Receipt.RequestId) || !MatchGuid(Root, TEXT("run_id"), Origin.RunId) ||
		!MatchGuid(Root, TEXT("origin_service_instance_id"), Origin.ServiceInstanceId) ||
		!MatchGuid(Root, TEXT("origin_memory_epoch"), Origin.MemoryEpoch) || !String(Root, TEXT("state"), State) ||
		!Enum(State, {TEXT("issued"), TEXT("accepted"), TEXT("executed"), TEXT("rejected"), TEXT("expired"), TEXT("cancelled"), TEXT("unknown")}) ||
		!Bool(Root, TEXT("terminal"), bTerminal) || !Integer(Root, TEXT("receipt_count"), Count) ||
		(!Null(Root, TEXT("sequence")) && !Integer(Root, TEXT("sequence"), Sequence)) ||
		Receipt.Sequence < 0 || Receipt.Sequence > static_cast<int64>(MaxExactJsonInteger) ||
		!*CompanionCombat::ReceiptResultName(Receipt.Result))
		{ return Fail(Error, TEXT("RECOVERY_DIRECTIVE_INVALID")); }
	if (State == TEXT("unknown")) { return Fail(Error, TEXT("RECOVERY_DIRECTIVE_UNKNOWN")); }
	if (State == TEXT("issued"))
	{
		return !bTerminal && Count == 0 && Null(Root, TEXT("sequence")) && Null(Root, TEXT("last_result"))
			? true : Fail(Error, TEXT("RECOVERY_DIRECTIVE_STATE_INVALID"));
	}
	const bool bExpectedTerminal = State != TEXT("accepted");
	if (bTerminal != bExpectedTerminal || Count == 0 || !MatchString(Root, TEXT("last_result"), State))
		{ return Fail(Error, TEXT("RECOVERY_DIRECTIVE_STATE_INVALID")); }
	const FString LocalResult = CompanionCombat::ReceiptResultName(Receipt.Result);
	if ((!Null(Root, TEXT("sequence")) && Sequence == Receipt.Sequence && State != LocalResult) ||
		(bTerminal && Receipt.Result != CompanionCombat::EReceiptResult::Accepted && State != LocalResult))
		{ return Fail(Error, TEXT("RECOVERY_DIRECTIVE_RESULT_CONFLICT")); }
	// This validates the historical association only. The archive's own durable ACK is still required.
	return true;
}
}
