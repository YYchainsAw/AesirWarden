#include "Services/Companion/CompanionCombatProtocol.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Services/Companion/CompanionChatSubsystem.h"

#include <initializer_list>

namespace CompanionCombat
{
namespace
{
constexpr double MaxExactJsonInteger = 9007199254740991.0;

bool Fail(FString& Error, const TCHAR* Message)
{
	Error = Message;
	return false;
}

bool String(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, FString& Out)
{
	const TSharedPtr<FJsonValue> Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	return Value.IsValid() && Value->Type == EJson::String && Value->TryGetString(Out);
}

bool Object(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, TSharedPtr<FJsonObject>& Out)
{
	const TSharedPtr<FJsonObject>* Value = nullptr;
	if (!Root.IsValid() || !Root->TryGetObjectField(Key, Value) || !Value || !Value->IsValid()) { return false; }
	Out = *Value;
	return true;
}

bool SameGuid(const FString& Actual, const FString& Expected)
{
	FGuid A;
	FGuid B;
	return FGuid::ParseExact(Actual, EGuidFormats::DigitsWithHyphens, A) &&
		FGuid::ParseExact(Expected, EGuidFormats::DigitsWithHyphens, B) && A == B;
}

bool Guid(const FString& Value)
{
	FGuid Parsed;
	return FGuid::ParseExact(Value, EGuidFormats::DigitsWithHyphens, Parsed);
}

bool MatchString(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, const FString& Expected)
{
	FString Actual;
	return String(Root, Key, Actual) && Actual == Expected;
}

bool MatchGuid(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, const FString& Expected)
{
	FString Actual;
	return String(Root, Key, Actual) && SameGuid(Actual, Expected);
}

bool Null(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key)
{
	const TSharedPtr<FJsonValue> Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	return Value.IsValid() && Value->Type == EJson::Null;
}

bool NullableGuid(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, const FString& Expected)
{
	return Expected.IsEmpty() ? Null(Root, Key) : MatchGuid(Root, Key, Expected);
}

void SetNullableGuid(const TSharedRef<FJsonObject>& Root, const TCHAR* Key, const FString& Value)
{
	if (Value.IsEmpty()) { Root->SetField(Key, MakeShared<FJsonValueNull>()); }
	else { Root->SetStringField(Key, Value); }
}

bool Integer(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key, int64& Out)
{
	const TSharedPtr<FJsonValue> Value = Root.IsValid() ? Root->TryGetField(Key) : nullptr;
	double Number = -1.0;
	if (!Value.IsValid() || Value->Type != EJson::Number || !Value->TryGetNumber(Number) ||
		!FMath::IsFinite(Number) || Number < 0.0 || Number > MaxExactJsonInteger || FMath::FloorToDouble(Number) != Number)
		return false;
	Out = static_cast<int64>(Number);
	return true;
}

bool StringArray(const TSharedPtr<FJsonObject>& Root, const TCHAR* Key)
{
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (!Root.IsValid() || !Root->TryGetArrayField(Key, Values) || !Values) { return false; }
	for (const auto& Value : *Values)
		if (!Value.IsValid() || Value->Type != EJson::String) { return false; }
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

bool ScopeMatches(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Binding, bool bNpc)
{
	TSharedPtr<FJsonObject> Scope;
	if (!Object(Root, TEXT("scope"), Scope) ||
		!MatchString(Scope, TEXT("game_id"), Binding.GameId) || Binding.GameId.IsEmpty() ||
		!MatchGuid(Scope, TEXT("player_id"), Binding.PlayerId) || !MatchGuid(Scope, TEXT("save_id"), Binding.SaveId))
		return false;
	return bNpc
		? OnlyKeys(Scope, {TEXT("game_id"), TEXT("player_id"), TEXT("save_id"), TEXT("companion_id")}) &&
			!Binding.CompanionId.IsEmpty() && MatchString(Scope, TEXT("companion_id"), Binding.CompanionId)
		: OnlyKeys(Scope, {TEXT("game_id"), TEXT("player_id"), TEXT("save_id")});
}

bool ResponseBinding(const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Binding, const FString& RequestId)
{
	return MatchString(Root, TEXT("protocol_version"), TEXT("0.4")) &&
		MatchGuid(Root, TEXT("request_id"), RequestId) && ScopeMatches(Root, Binding, true) &&
		MatchGuid(Root, TEXT("service_instance_id"), Binding.ServiceInstanceId) &&
		MatchGuid(Root, TEXT("run_id"), Binding.RunId) && MatchGuid(Root, TEXT("run_binding_id"), Binding.RunBindingId) &&
		MatchGuid(Root, TEXT("memory_epoch"), Binding.MemoryEpoch) && MatchGuid(Root, TEXT("session_id"), Binding.RunId) &&
		Guid(Binding.EncounterId) && MatchGuid(Root, TEXT("encounter_id"), Binding.EncounterId);
}

bool Presentation(const TSharedPtr<FJsonObject>& Directive, const CompanionScoped::FBinding& Binding, FCompanionChatReply& Reply)
{
	if (Null(Directive, TEXT("presentation"))) { return true; }
	TSharedPtr<FJsonObject> Value;
	if (!Object(Directive, TEXT("presentation"), Value) ||
		!OnlyKeys(Value, {TEXT("reply_text"), TEXT("emotion_id"), TEXT("gesture_id"), TEXT("facial_expression_id"),
			TEXT("interruptible"), TEXT("gaze_target_id")}) ||
		!String(Value, TEXT("reply_text"), Reply.ReplyText) || Reply.ReplyText.IsEmpty() || Reply.ReplyText.Len() > 500 ||
		!String(Value, TEXT("emotion_id"), Reply.EmotionId) || !String(Value, TEXT("gesture_id"), Reply.GestureId) ||
		!String(Value, TEXT("facial_expression_id"), Reply.FacialExpressionId) ||
		!Value->TryGetBoolField(TEXT("interruptible"), Reply.bInterruptible))
		return false;
	if (!Null(Value, TEXT("gaze_target_id")))
	{
		FString Target;
		if (!String(Value, TEXT("gaze_target_id"), Target) ||
			(Target != TEXT("party.player") && Target != TEXT("encounter.primary_hostile") && Target != Binding.CompanionId))
			return false;
	}
	return true;
}
}

const TCHAR* ReceiptResultName(EReceiptResult Result)
{
	switch (Result)
	{
	case EReceiptResult::Accepted: return TEXT("accepted");
	case EReceiptResult::Executed: return TEXT("executed");
	case EReceiptResult::Rejected: return TEXT("rejected");
	case EReceiptResult::Expired: return TEXT("expired");
	case EReceiptResult::Cancelled: return TEXT("cancelled");
	default: return TEXT("");
	}
}

bool IsTerminal(EReceiptResult Result)
{
	return Result == EReceiptResult::Executed || Result == EReceiptResult::Rejected ||
		Result == EReceiptResult::Expired || Result == EReceiptResult::Cancelled;
}

bool CanTransition(EReceiptResult Previous, EReceiptResult Next)
{
	return *ReceiptResultName(Previous) && *ReceiptResultName(Next) &&
		(Previous == Next || Previous == EReceiptResult::Accepted);
}

bool ValidateAgentResponse(
	const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Binding,
	const FString& RequestId, const FString& SnapshotId, double FirstSentAt, double Now,
	const TMap<FString, FString>& SupportedAbilityActions, FCompanionChatReply& OutReply,
	FDirective& OutDirective, bool& bOutHasDirective, FString& Error, bool bAllowExpiredDirective)
{
	bOutHasDirective = false;
	OutDirective = FDirective{};
	Error.Reset();
	TSharedPtr<FJsonObject> Timing;
	TSharedPtr<FJsonObject> Observability;
	FString Source;
	int64 ValidForMs = 0;
	if (!OnlyKeys(Root, {TEXT("protocol_version"), TEXT("request_id"), TEXT("scope"), TEXT("service_instance_id"),
		TEXT("run_id"), TEXT("run_binding_id"), TEXT("memory_epoch"), TEXT("session_id"), TEXT("encounter_id"),
		TEXT("used_snapshot_id"), TEXT("timing"), TEXT("action"), TEXT("directive"), TEXT("reply_text"), TEXT("observability")}) ||
		!ResponseBinding(Root, Binding, RequestId) || !MatchGuid(Root, TEXT("used_snapshot_id"), SnapshotId) ||
		!Object(Root, TEXT("timing"), Timing) || !OnlyKeys(Timing, {TEXT("valid_for_ms")}) ||
		!Integer(Timing, TEXT("valid_for_ms"), ValidForMs) ||
		!Object(Root, TEXT("observability"), Observability) || !MatchGuid(Observability, TEXT("used_snapshot_id"), SnapshotId) ||
		!String(Observability, TEXT("source"), Source) ||
		(Source != TEXT("rule") && Source != TEXT("llm") && Source != TEXT("rule_fallback")) ||
		!StringArray(Observability, TEXT("reason_codes")))
		return Fail(Error, TEXT("战斗响应的作用域、绑定、遭遇或快照不匹配。"));
	if (!FMath::IsFinite(FirstSentAt) || !FMath::IsFinite(Now) || FirstSentAt <= 0.0 || Now < FirstSentAt ||
		ValidForMs <= 0 || ValidForMs > 120000)
		return Fail(Error, TEXT("战斗响应已过期或首次发送计时无效。"));
	const bool bResponseExpired = (Now - FirstSentAt) * 1000.0 >= static_cast<double>(ValidForMs);
	FCompanionChatReply Reply;
	Reply.ProtocolVersion = TEXT("0.4");
	Reply.CompanionId = Binding.CompanionId;
	Reply.Source = Source;
	FString Action;
	if (!String(Root, TEXT("reply_text"), Reply.ReplyText) || !String(Root, TEXT("action"), Action))
		return Fail(Error, TEXT("战斗响应缺少有效动作或回复文本。"));
	if (Action == TEXT("none"))
	{
		if (bResponseExpired) { return Fail(Error, TEXT("战斗响应已过期。")); }
		if (!Null(Root, TEXT("directive"))) { return Fail(Error, TEXT("空动作不能携带战斗指令。")); }
		OutReply = MoveTemp(Reply);
		return true;
	}
	TSharedPtr<FJsonObject> Directive;
	TSharedPtr<FJsonObject> Payload;
	TSharedPtr<FJsonObject> Expires;
	FDirective Parsed;
	FString ExpiresType;
	int64 Priority = 0;
	if (Action != TEXT("directive") || !Object(Root, TEXT("directive"), Directive) ||
		!OnlyKeys(Directive, {TEXT("protocol_version"), TEXT("directive_id"), TEXT("agent_id"), TEXT("domain"),
			TEXT("action_type"), TEXT("priority"), TEXT("expires"), TEXT("source"), TEXT("reason_codes"),
			TEXT("policy_revision"), TEXT("payload"), TEXT("presentation")}) ||
		!MatchString(Directive, TEXT("protocol_version"), TEXT("0.4")) ||
		!String(Directive, TEXT("directive_id"), Parsed.DirectiveId) || !Guid(Parsed.DirectiveId) ||
		!String(Directive, TEXT("agent_id"), Parsed.AgentId) || Parsed.AgentId != Binding.CompanionId ||
		!String(Directive, TEXT("domain"), Parsed.Domain) || Parsed.Domain != TEXT("combat") ||
		!String(Directive, TEXT("action_type"), Parsed.ActionType) ||
		!String(Directive, TEXT("source"), Parsed.Source) ||
		(Parsed.Source != TEXT("player_command") && Parsed.Source != TEXT("autonomy") && Parsed.Source != TEXT("event") && Parsed.Source != TEXT("fallback")) ||
		!Integer(Directive, TEXT("priority"), Priority) || Priority > 100 ||
		!StringArray(Directive, TEXT("reason_codes")) || !String(Directive, TEXT("policy_revision"), Parsed.PolicyRevision) ||
		!Object(Directive, TEXT("payload"), Payload) || !OnlyKeys(Payload, {TEXT("ability_id"), TEXT("target_id")}) || Payload->Values.Num() != 2 ||
		!String(Payload, TEXT("ability_id"), Parsed.AbilityId) || !String(Payload, TEXT("target_id"), Parsed.TargetId) ||
		Parsed.TargetId != TEXT("encounter.primary_hostile") ||
		!Object(Directive, TEXT("expires"), Expires) || !String(Expires, TEXT("type"), ExpiresType))
		return Fail(Error, TEXT("战斗指令身份、能力、目标或执行参数无效。"));
	const FString* SupportedAction = SupportedAbilityActions.Find(Parsed.AbilityId);
	if (!SupportedAction || *SupportedAction != Parsed.ActionType || Parsed.ActionType == TEXT("cast_ability"))
		return Fail(Error, TEXT("战斗指令不属于当前实际能力目录。"));
	Parsed.ValidUntilSeconds = FirstSentAt + static_cast<double>(ValidForMs) / 1000.0;
	if (ExpiresType == TEXT("immediate") || ExpiresType == TEXT("encounter_end"))
	{
		if (!OnlyKeys(Expires, {TEXT("type")})) { return Fail(Error, TEXT("战斗指令有效期包含未知参数。")); }
	}
	else if (ExpiresType == TEXT("before_seconds"))
	{
		double Seconds = 0.0;
		const TSharedPtr<FJsonValue> Value = Expires->TryGetField(TEXT("remaining_seconds"));
		if (!OnlyKeys(Expires, {TEXT("type"), TEXT("remaining_seconds")}) || !Value.IsValid() || Value->Type != EJson::Number ||
			!Value->TryGetNumber(Seconds) || !FMath::IsFinite(Seconds) || Seconds <= 0.0)
			return Fail(Error, TEXT("战斗指令的短有效期无效。"));
		Parsed.ValidUntilSeconds = FMath::Min(Parsed.ValidUntilSeconds, FirstSentAt + Seconds);
	}
	else { return Fail(Error, TEXT("战斗指令有效期类型未知。")); }
	// An expired but otherwise fully authenticated directive can be handed only to
	// the executor's expiry gate, so it can report an expired terminal receipt.
	if (!bAllowExpiredDirective && Now >= Parsed.ValidUntilSeconds)
	{
		return Fail(Error, TEXT("战斗指令的执行时限已过。"));
	}
	if (!Presentation(Directive, Binding, Reply)) { return Fail(Error, TEXT("战斗指令表现或注视目标无效。")); }
	Parsed.Binding = Binding;
	Parsed.RequestId = RequestId;
	Parsed.SnapshotId = SnapshotId;
	Parsed.Priority = static_cast<int32>(Priority);
	OutReply = MoveTemp(Reply);
	OutDirective = MoveTemp(Parsed);
	bOutHasDirective = true;
	return true;
}

TSharedRef<FJsonObject> BuildEncounterBody(
	const CompanionScoped::FBinding& Binding, const FString& HttpRequestId, const FString& NewEncounterId)
{
	auto Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("protocol_version"), TEXT("0.4"));
	Body->SetStringField(TEXT("request_id"), HttpRequestId);
	Body->SetStringField(TEXT("save_id"), Binding.SaveId);
	Body->SetStringField(TEXT("service_instance_id"), Binding.ServiceInstanceId);
	Body->SetStringField(TEXT("run_id"), Binding.RunId);
	Body->SetStringField(TEXT("run_binding_id"), Binding.RunBindingId);
	Body->SetStringField(TEXT("op"), NewEncounterId.IsEmpty() ? TEXT("end") : TEXT("begin"));
	Body->SetNumberField(TEXT("expected_encounter_revision"), Binding.EncounterRevision);
	SetNullableGuid(Body, TEXT("expected_encounter_id"), Binding.EncounterId);
	SetNullableGuid(Body, TEXT("encounter_id"), NewEncounterId);
	return Body;
}

bool ParseEncounterControl(
	const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& PreviousBinding,
	const FString& HttpRequestId, const FString& ExpectedEncounterId, CompanionScoped::FBinding& OutBinding, FString& Error)
{
	Error.Reset();
	int64 ControlRevision = -1;
	int64 EncounterRevision = -1;
	if (!OnlyKeys(Root, {TEXT("protocol_version"), TEXT("request_id"), TEXT("scope"), TEXT("service_instance_id"),
		TEXT("control_revision"), TEXT("run_id"), TEXT("run_binding_id"), TEXT("encounter_revision"), TEXT("encounter_id")}) ||
		!MatchString(Root, TEXT("protocol_version"), TEXT("0.4")) || !MatchGuid(Root, TEXT("request_id"), HttpRequestId) ||
		!ScopeMatches(Root, PreviousBinding, false) || !MatchGuid(Root, TEXT("service_instance_id"), PreviousBinding.ServiceInstanceId) ||
		!MatchGuid(Root, TEXT("run_id"), PreviousBinding.RunId) || !MatchGuid(Root, TEXT("run_binding_id"), PreviousBinding.RunBindingId) ||
		!Integer(Root, TEXT("control_revision"), ControlRevision) || ControlRevision != PreviousBinding.ControlRevision ||
		!Integer(Root, TEXT("encounter_revision"), EncounterRevision) || PreviousBinding.EncounterRevision < 0 ||
		PreviousBinding.EncounterRevision >= static_cast<int64>(MaxExactJsonInteger) || EncounterRevision != PreviousBinding.EncounterRevision + 1 ||
		!NullableGuid(Root, TEXT("encounter_id"), ExpectedEncounterId) ||
		(ExpectedEncounterId.IsEmpty() && !Guid(PreviousBinding.EncounterId)))
		return Fail(Error, TEXT("遭遇控制响应不匹配原绑定、预期遭遇或 CAS 后态。"));
	OutBinding = PreviousBinding;
	OutBinding.EncounterId = ExpectedEncounterId;
	OutBinding.EncounterRevision = EncounterRevision;
	return true;
}

TSharedRef<FJsonObject> BuildExecutionBody(
	const CompanionScoped::FBinding& Binding, const FString& HttpRequestId, const FReceipt& Receipt)
{
	auto Body = CompanionScoped::BuildScopedBody(Binding, HttpRequestId);
	SetNullableGuid(Body, TEXT("encounter_id"), Binding.EncounterId);
	auto Item = MakeShared<FJsonObject>();
	Item->SetStringField(TEXT("protocol_version"), TEXT("0.4"));
	Item->SetStringField(TEXT("order_id"), Receipt.DirectiveId);
	Item->SetStringField(TEXT("result"), ReceiptResultName(Receipt.Result));
	SetNullableGuid(Item, TEXT("encounter_id"), Binding.EncounterId);
	Item->SetStringField(TEXT("request_id"), Receipt.RequestId);
	Item->SetStringField(TEXT("agent_id"), Binding.CompanionId);
	if (!Receipt.AbilityId.IsEmpty()) { Item->SetStringField(TEXT("ability_id"), Receipt.AbilityId); }
	Item->SetStringField(TEXT("reason_code"), Receipt.ReasonCode);
	Item->SetStringField(TEXT("policy_revision"), Receipt.PolicyRevision);
	Item->SetStringField(TEXT("reported_at"), Receipt.ReportedAt);
	Item->SetNumberField(TEXT("sequence"), Receipt.Sequence);
	Body->SetObjectField(TEXT("receipt"), Item);
	return Body;
}

bool ValidateExecutionResponse(
	const TSharedPtr<FJsonObject>& Root, const CompanionScoped::FBinding& Binding,
	const FString& HttpRequestId, int32 ExpectedStored, FString& Error)
{
	Error.Reset();
	int64 Stored = -1;
	if (!OnlyKeys(Root, {TEXT("protocol_version"), TEXT("request_id"), TEXT("scope"), TEXT("service_instance_id"),
		TEXT("run_id"), TEXT("run_binding_id"), TEXT("memory_epoch"), TEXT("session_id"), TEXT("encounter_id"),
		TEXT("used_snapshot_id"), TEXT("stored")}) ||
		!ResponseBinding(Root, Binding, HttpRequestId) || !Null(Root, TEXT("used_snapshot_id")) ||
		!Integer(Root, TEXT("stored"), Stored) || ExpectedStored < 0 || Stored > ExpectedStored)
		return Fail(Error, TEXT("战斗回执确认不匹配原身份、绑定、遭遇或存储数量。"));
	return true;
}
}
