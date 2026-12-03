#include "Services/Companion/CompanionCombatSubsystem.h"
#include "Services/Companion/CompanionRecoverySubsystem.h"

#include "AesirWarden.h"
#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Characters/Player/AesirPlayerCharacter.h"
#include "Combat/AesirCombatStateComponent.h"
#include "Combat/AesirHealthComponent.h"
#include "Combat/AesirPoiseComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/AesirCombatPrototypeGameMode.h"
#include "Framework/Flow/AesirLevelFlowDirector.h"
#include "Framework/AesirCombatPrototypePlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Internationalization/Regex.h"
#include "Kismet/GameplayStatics.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
constexpr int32 MaxQueuedSteps = 8;
constexpr int32 MaxExecutions = 4096;
constexpr int32 MaxPendingReceipts = 256;
constexpr double RequestBudgetSeconds = 8.0;
constexpr double HeartbeatSeconds = 3.0;

FString NewCombatId() { return FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower); }
bool IsGuid(const FString& Value) { FGuid Guid; return FGuid::Parse(Value, Guid); }
bool IsServiceOrigin(const FString& Value)
{
	static const FRegexPattern Pattern(TEXT("^(https://([A-Za-z0-9.-]+|\\[[0-9A-Fa-f:]+\\])(:[0-9]{1,5})?|http://(127\\.0\\.0\\.1|localhost|\\[::1\\])(:[0-9]{1,5})?)/?$"));
	FRegexMatcher Matcher(Pattern, Value);
	return Matcher.FindNext();
}
bool SameLease(const CompanionScoped::FBinding& A, const CompanionScoped::FBinding& B)
{
	return A.GameId == B.GameId && A.PlayerId == B.PlayerId && A.SaveId == B.SaveId &&
		A.CompanionId == B.CompanionId && A.ServiceInstanceId == B.ServiceInstanceId &&
		A.RunId == B.RunId && A.RunBindingId == B.RunBindingId && A.MemoryEpoch == B.MemoryEpoch &&
		A.ControlRevision == B.ControlRevision && A.EncounterId == B.EncounterId && A.EncounterRevision == B.EncounterRevision;
}
bool SameDirective(const CompanionCombat::FDirective& A, const CompanionCombat::FDirective& B)
{
	return SameLease(A.Binding, B.Binding) && A.RequestId == B.RequestId && A.SnapshotId == B.SnapshotId &&
		A.DirectiveId == B.DirectiveId && A.AgentId == B.AgentId && A.ActionType == B.ActionType &&
		A.AbilityId == B.AbilityId && A.TargetId == B.TargetId && A.Source == B.Source &&
		A.Domain == B.Domain && A.PolicyRevision == B.PolicyRevision && A.Priority == B.Priority;
}
bool ParseResult(const FString& Value, CompanionCombat::EReceiptResult& Out)
{
	using CompanionCombat::EReceiptResult;
	if (Value == TEXT("accepted")) { Out = EReceiptResult::Accepted; }
	else if (Value == TEXT("executed")) { Out = EReceiptResult::Executed; }
	else if (Value == TEXT("rejected")) { Out = EReceiptResult::Rejected; }
	else if (Value == TEXT("expired")) { Out = EReceiptResult::Expired; }
	else if (Value == TEXT("cancelled")) { Out = EReceiptResult::Cancelled; }
	else { return false; }
	return true;
}
bool BindingRejected(const FHttpResponsePtr& Response)
{
	if (!Response.IsValid()) { return false; }
	switch (Response->GetResponseCode())
	{
	case 401: case 403: case 404: case 409: case 410: case 412: case 422: return true;
	default: return false;
	}
}
float Percent(const UAesirHealthComponent* Health)
{
	return Health && Health->GetMaxHealth() > 0.0f ?
		FMath::Clamp(100.0f * Health->GetCurrentHealth() / Health->GetMaxHealth(), 0.0f, 100.0f) : 0.0f;
}

// A bounded shutdown flush has no world/subsystem references. Travel invalidates execution immediately,
// while already captured receipts retain their identity and order before the best-effort encounter end.
struct FDetachedCombatClose : TSharedFromThis<FDetachedCombatClose>
{
	FString Origin;
	FString Token;
	TArray<TPair<FString, TSharedPtr<FJsonObject>>> Operations;
	int32 Next = 0;
	FHttpRequestPtr Request;
	FHttpRequestPtr RunEndRequest;

	void Pump()
	{
		if (Next >= Operations.Num())
		{
			if (RunEndRequest.IsValid()) { RunEndRequest->ProcessRequest(); RunEndRequest.Reset(); }
			return;
		}
		const auto& Operation = Operations[Next++];
		Request = FHttpModule::Get().CreateRequest();
		Request->SetURL(Origin + TEXT("/v1/scoped") + Operation.Key);
		Request->SetVerb(TEXT("POST"));
		Request->SetHeader(TEXT("Content-Type"), TEXT("application/json; charset=utf-8"));
		if (!Token.IsEmpty()) { Request->SetHeader(TEXT("Authorization"), TEXT("Bearer ") + Token); }
		Request->SetTimeout(RequestBudgetSeconds);
		FString Json;
		FJsonSerializer::Serialize(Operation.Value.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
		Request->SetContentAsString(Json);
		Request->OnProcessRequestComplete().BindLambda(
			[Self = AsShared()](FHttpRequestPtr, FHttpResponsePtr, bool)
			{
				Self->Request.Reset();
				Self->Pump();
			});
		if (!Request->ProcessRequest())
		{
			Request->OnProcessRequestComplete().Unbind();
			Request.Reset();
			Pump();
		}
	}
};
}

void UCompanionCombatSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Collection.InitializeDependency<UCompanionRecoverySubsystem>();
	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UCompanionCombatSubsystem::TickCombat), 0.1f);
	WorldTearDownHandle = FWorldDelegates::OnWorldBeginTearDown.AddUObject(this, &UCompanionCombatSubsystem::HandleWorldBeginTearDown);
}

void UCompanionCombatSubsystem::Deinitialize()
{
	bDeinitializing = true;
	AbortCombatEncounter(TEXT("SESSION_SHUTDOWN"));
	FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
	FWorldDelegates::OnWorldBeginTearDown.Remove(WorldTearDownHandle);
	Super::Deinitialize();
}

bool UCompanionCombatSubsystem::BeginCombatEncounter(const CompanionScoped::FBinding& ExistingBinding,
	const FString& BaseUrl, AAesirCompanionCharacter* Companion, AActor* PrimaryHostile)
{
	UWorld* World = GetWorld();
	if (bHasLease || bAborting || !IsValid(World) || World->bIsTearingDown ||
		!IsServiceOrigin(BaseUrl) || !IsValid(Companion) || !IsValid(PrimaryHostile) ||
		Companion == PrimaryHostile || Companion->GetWorld() != World || PrimaryHostile->GetWorld() != World ||
		!IsGuid(ExistingBinding.PlayerId) || ExistingBinding.GameId.IsEmpty() ||
		ExistingBinding.ControlRevision < 0 || ExistingBinding.EncounterRevision < 0 ||
		!ExistingBinding.EncounterId.IsEmpty() || !IsGuid(ExistingBinding.RunId) ||
		!IsGuid(ExistingBinding.RunBindingId) || !IsGuid(ExistingBinding.ServiceInstanceId) ||
		!IsGuid(ExistingBinding.MemoryEpoch) || !IsGuid(ExistingBinding.SaveId) ||
		ExistingBinding.CompanionId != Companion->GetCompanionId().ToString())
	{
		ReportFailure(TEXT("无法开始队友战斗：需要已绑定的当前存档和有效目标。"));
		return false;
	}
	UAesirCompanionCombatComponent* Executor = Companion->FindComponentByClass<UAesirCompanionCombatComponent>();
	if (!IsValid(Executor))
	{
		ReportFailure(TEXT("当前队友没有战斗执行组件。"));
		return false;
	}
	++SessionGeneration;
	++ContextGeneration;
	Binding = ExistingBinding;
	ServiceBaseUrl = BaseUrl;
	ServiceBaseUrl.RemoveFromEnd(TEXT("/"));
	BearerToken = FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_NPC_BEARER_TOKEN"));
	CompanionActor = Companion;
	HostileActor = PrimaryHostile;
	CombatComponent = Executor;
	SessionWorld = World;
	ExecutionDelegateHandle = Executor->OnExecutionReported.AddUObject(this, &UCompanionCombatSubsystem::HandleExecutionReported);
	bHasLease = true;
	bBeginning = true;
	bEnding = false;
	EndingDeadlineAt = 0.0;
	PendingControl = MakeShared<FControl>();
	PendingControl->Previous = Binding;
	PendingControl->RequestId = NewCombatId();
	PendingControl->ExpectedEncounterId = NewCombatId();
	PendingControl->FirstSentAt = FPlatformTime::Seconds();
	SendControl();
	return true;
}

FHttpRequestPtr UCompanionCombatSubsystem::MakeRequest(const FString& Path, const TSharedPtr<FJsonObject>& Body) const
{
	FHttpRequestPtr Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(ServiceBaseUrl + TEXT("/v1/scoped") + Path);
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("Accept"), TEXT("application/json"));
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json; charset=utf-8"));
	if (!BearerToken.IsEmpty()) { Request->SetHeader(TEXT("Authorization"), TEXT("Bearer ") + BearerToken); }
	Request->SetTimeout(RequestBudgetSeconds);
	FString Json;
	FJsonSerializer::Serialize(Body.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
	Request->SetContentAsString(Json);
	return Request;
}

bool UCompanionCombatSubsystem::ReadResponse(FHttpResponsePtr Response, bool bSucceeded,
	TSharedPtr<FJsonObject>& OutRoot, FString& Error) const
{
	if (!bSucceeded || !Response.IsValid())
	{
		Error = TEXT("队友战斗服务连接中断；原请求结果未确认。 ");
		return false;
	}
	if (Response->GetResponseCode() < 200 || Response->GetResponseCode() >= 300)
	{
		// Do not echo a provider/body that could contain credentials or player text.
		Error = FString::Printf(TEXT("队友战斗服务 HTTP %d；请重试原请求或结束当前遭遇。"), Response->GetResponseCode());
		return false;
	}
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Response->GetContentAsString()), OutRoot) || !OutRoot.IsValid())
	{
		Error = TEXT("队友战斗服务返回了无效 JSON。 ");
		return false;
	}
	return true;
}

bool UCompanionCombatSubsystem::SendControl()
{
	if (!bHasLease || !PendingControl.IsValid() || ControlRequest.IsValid()) { return false; }
	const TSharedPtr<FControl> Operation = PendingControl;
	const int64 Generation = SessionGeneration;
	ControlRequest = MakeRequest(TEXT("/encounters/control"), CompanionCombat::BuildEncounterBody(
		Operation->Previous, Operation->RequestId, Operation->ExpectedEncounterId));
	ControlRequest->OnProcessRequestComplete().BindWeakLambda(this,
		[this, Operation, Generation](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (Generation != SessionGeneration || PendingControl != Operation) { return; }
			ControlRequest.Reset();
			TSharedPtr<FJsonObject> Root;
			FString Error;
			CompanionScoped::FBinding Updated;
			if (!ReadResponse(Response, bSucceeded, Root, Error) || !CompanionCombat::ParseEncounterControl(
				Root, Operation->Previous, Operation->RequestId, Operation->ExpectedEncounterId, Updated, Error))
			{
				if (BindingRejected(Response))
				{
					AbortCombatEncounter(TEXT("BINDING_REJECTED")); ReportFailure(Error); return;
				}
				bControlUncertain = true;
				ReportFailure(Error);
				return;
			}
			bControlUncertain = false;
			PendingControl.Reset();
			if (Operation->ExpectedEncounterId.IsEmpty())
			{
				if (UCompanionRecoverySubsystem* Recovery = GetGameInstance()->GetSubsystem<UCompanionRecoverySubsystem>())
				{
					Recovery->ReleaseEncounter(Operation->Previous);
				}
			}
			Binding = Updated;
			OnEncounterBindingChanged.Broadcast(Updated);
			if (Generation != SessionGeneration || !bHasLease) { return; }
			if (Operation->ExpectedEncounterId.IsEmpty())
			{
				CloseLocal();
				return;
			}
			bBeginning = false;
			if (UAesirCompanionCombatComponent* Executor = CombatComponent.Get())
			{
				Executor->SetCombatContext(Binding, HostileActor.Get(), ContextGeneration);
			}
			UE_LOG(LogAesirWarden, Display, TEXT("Companion encounter bound: run=%s encounter=%s revision=%lld"),
				*Binding.RunId, *Binding.EncounterId, Binding.EncounterRevision);
			if (bEnding) { CompleteEndWhenReady(); }
			else { NextHeartbeatAt = FPlatformTime::Seconds() + HeartbeatSeconds; PumpSteps(); }
		});
	if (!ControlRequest->ProcessRequest())
	{
		ControlRequest.Reset();
		bControlUncertain = true;
		ReportFailure(TEXT("无法提交遭遇控制请求；重试将保留原请求身份。"));
		return false;
	}
	return true;
}

bool UCompanionCombatSubsystem::IsLocalContextUsable() const
{
	UWorld* World = SessionWorld.Get();
	const AAesirCompanionCharacter* Companion = CompanionActor.Get();
	const AActor* Hostile = HostileActor.Get();
	if (!IsValid(World) || World->bIsTearingDown || !World->IsGameWorld() || World != GetWorld() ||
		!IsValid(Companion) || !IsValid(Hostile)) { return false; }
	const APawn* Player = UGameplayStatics::GetPlayerPawn(World, 0);
	const UAesirHealthComponent* CompanionHealth = Companion->FindComponentByClass<UAesirHealthComponent>();
	const UAesirHealthComponent* HostileHealth = Hostile->FindComponentByClass<UAesirHealthComponent>();
	if (!IsValid(Player) || !CompanionHealth || CompanionHealth->IsDead() || !HostileHealth || HostileHealth->IsDead()) { return false; }
	if (const AAesirPlayerCharacter* Character = Cast<AAesirPlayerCharacter>(Player); Character && Character->GetGASHealth() <= 0.0f) { return false; }
	if (const AAesirCombatPrototypeGameMode* Mode = World->GetAuthGameMode<AAesirCombatPrototypeGameMode>();
		Mode && Mode->GetMatchResult() != EAesirMatchResult::None) { return false; }
	for (TActorIterator<AAesirLevelFlowDirector> It(World); It; ++It)
	{
		if (It->GetFlowState() != EAesirLevelFlowState::BossCombat) { return false; }
	}
	return true;
}

bool UCompanionCombatSubsystem::TickCombat(float)
{
	if (!bHasLease) { return true; }
	const UWorld* World = SessionWorld.Get();
	if (!World || World != GetWorld() || World->bIsTearingDown)
	{
		AbortCombatEncounter(TEXT("WORLD_CHANGED"));
		return true;
	}
	if (!bEnding && FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_NPC_BEARER_TOKEN")) != BearerToken)
	{
		AbortCombatEncounter(TEXT("CREDENTIAL_CHANGED"));
		ReportFailure(TEXT("队友战斗凭据已变化，当前遭遇已停止。"));
		return true;
	}
	// Death reaches this ticker before the match arbiter resolves the result on the next frame.
	if (!bEnding && !IsLocalContextUsable()) { EndCombatEncounter(); return true; }
	if (bEnding && FPlatformTime::Seconds() >= EndingDeadlineAt)
	{
		AbortCombatEncounter(TEXT("ENCOUNTER_END_TIMEOUT"));
		return true;
	}
	PumpReceipts();
	if (bEnding) { CompleteEndWhenReady(); return true; }
	PumpSteps();
	const double Now = FPlatformTime::Seconds();
	if (!bBeginning && Now >= NextHeartbeatAt && !ActiveStep.IsValid() && !UncertainStep.IsValid() && PendingSteps.IsEmpty() &&
		PendingReceipts.IsEmpty() && !ReceiptRequest.IsValid() && !bReceiptBlocked && Executions.Num() < MaxExecutions)
	{
		auto Step = MakeShared<FStep>();
		Step->RequestId = NewCombatId();
		PendingSteps.Add(Step);
		NextHeartbeatAt = Now + HeartbeatSeconds;
		PumpSteps();
	}
	return true;
}

bool UCompanionCombatSubsystem::BuildWorldContext(TSharedRef<FJsonObject>& OutWorld, FString& OutSnapshotId) const
{
	if (!IsLocalContextUsable() || Binding.EncounterId.IsEmpty()) { return false; }
	const AAesirCompanionCharacter* Companion = CompanionActor.Get();
	const AActor* Hostile = HostileActor.Get();
	const APawn* Player = UGameplayStatics::GetPlayerPawn(SessionWorld.Get(), 0);
	const AAesirPlayerCharacter* PlayerCharacter = Cast<AAesirPlayerCharacter>(Player);
	const UAesirCompanionCombatComponent* Executor = CombatComponent.Get();
	if (!PlayerCharacter || PlayerCharacter->GetGASMaxHealth() <= 0.0f || !Executor) { return false; }
	OutSnapshotId = NewCombatId();
	const FString CapturedAt = FDateTime::UtcNow().ToIso8601();
	const float PlayerHealth = FMath::Clamp(100.0f * PlayerCharacter->GetGASHealth() / PlayerCharacter->GetGASMaxHealth(), 0.0f, 100.0f);
	const float CompanionHealth = Percent(Companion->FindComponentByClass<UAesirHealthComponent>());
	const float HostileHealth = Percent(Hostile->FindComponentByClass<UAesirHealthComponent>());
	auto PlayerJson = MakeShared<FJsonObject>();
	PlayerJson->SetStringField(TEXT("id"), TEXT("party.player"));
	PlayerJson->SetNumberField(TEXT("hp_percent"), PlayerHealth);
	PlayerJson->SetBoolField(TEXT("is_downed"), PlayerHealth <= 0.0f);
	auto CompanionJson = MakeShared<FJsonObject>();
	CompanionJson->SetStringField(TEXT("id"), Binding.CompanionId);
	CompanionJson->SetNumberField(TEXT("hp_percent"), CompanionHealth);
	CompanionJson->SetNumberField(TEXT("mp_percent"), Executor->GetResourcePercent());
	const FString Behavior = Executor->IsApproachingTarget() ? TEXT("approaching") :
		(Executor->IsExecutingCombatAbility() ? TEXT("casting") : TEXT("combat"));
	CompanionJson->SetStringField(TEXT("current_behavior"), Behavior);
	CompanionJson->SetBoolField(TEXT("is_casting"), Executor->IsExecutingCombatAbility());
	OutWorld->SetStringField(TEXT("snapshot_id"), OutSnapshotId);
	OutWorld->SetStringField(TEXT("captured_at"), CapturedAt);
	OutWorld->SetStringField(TEXT("scene"), TEXT("combat"));
	OutWorld->SetObjectField(TEXT("player"), PlayerJson);
	OutWorld->SetObjectField(TEXT("companion"), CompanionJson);
	OutWorld->SetArrayField(TEXT("interactables"), {});
	const AAesirCombatPrototypePlayerController* Controller = Cast<AAesirCombatPrototypePlayerController>(Player->GetController());
	OutWorld->SetBoolField(TEXT("ui_popup"), IsValid(Controller) && Controller->IsCompanionChatOpen());
	auto CombatPlayer = MakeShared<FJsonObject>(*PlayerJson);
	CombatPlayer->SetNumberField(TEXT("distance_to_boss_m"), FVector::Distance(Player->GetActorLocation(), Hostile->GetActorLocation()) / 100.0f);
	auto CombatCompanion = MakeShared<FJsonObject>();
	CombatCompanion->SetStringField(TEXT("id"), Binding.CompanionId);
	CombatCompanion->SetNumberField(TEXT("hp_percent"), CompanionHealth);
	CombatCompanion->SetNumberField(TEXT("mp_percent"), Executor->GetResourcePercent());
	CombatCompanion->SetStringField(TEXT("current_behavior"), Behavior);
	auto Availability = MakeShared<FJsonObject>();
	for (const TPair<FString, FString>& State : Executor->GetAbilityStates()) { Availability->SetStringField(State.Key, State.Value); }
	CombatCompanion->SetObjectField(TEXT("ability_states"), Availability);
	auto Boss = MakeShared<FJsonObject>();
	Boss->SetStringField(TEXT("id"), TEXT("encounter.primary_hostile"));
	Boss->SetNumberField(TEXT("hp_percent"), HostileHealth);
	const UAesirPoiseComponent* Poise = Hostile->FindComponentByClass<UAesirPoiseComponent>();
	Boss->SetNumberField(TEXT("stun_percent"), Poise && Poise->GetMaxPoise() > 0.0f ?
		FMath::Clamp(100.0f * (1.0f - Poise->GetCurrentPoise() / Poise->GetMaxPoise()), 0.0f, 100.0f) : 0.0f);
	TArray<TSharedPtr<FJsonValue>> StateTags;
	if (const UAesirCombatStateComponent* State = Hostile->FindComponentByClass<UAesirCombatStateComponent>())
	{
		if (State->GetCombatState() == EAesirCombatState::Stunned) { StateTags.Add(MakeShared<FJsonValueString>(TEXT("state.stunned"))); }
		if (State->GetCombatState() == EAesirCombatState::Attacking) { StateTags.Add(MakeShared<FJsonValueString>(TEXT("state.attacking"))); }
	}
	Boss->SetArrayField(TEXT("state_tags"), StateTags);
	Boss->SetField(TEXT("stunned_remaining_seconds"), MakeShared<FJsonValueNull>());
	Boss->SetNumberField(TEXT("phase"), 1);
	Boss->SetBoolField(TEXT("is_enraged"), false);
	auto Combat = MakeShared<FJsonObject>();
	Combat->SetStringField(TEXT("encounter_id"), Binding.EncounterId);
	Combat->SetStringField(TEXT("snapshot_id"), OutSnapshotId);
	Combat->SetStringField(TEXT("captured_at"), CapturedAt);
	Combat->SetStringField(TEXT("mode"), TEXT("combat"));
	Combat->SetObjectField(TEXT("player"), CombatPlayer);
	Combat->SetObjectField(TEXT("companion"), CombatCompanion);
	Combat->SetObjectField(TEXT("boss"), Boss);
	OutWorld->SetObjectField(TEXT("combat"), Combat);
	return true;
}

bool UCompanionCombatSubsystem::SendCombatMessage(const FString& Text)
{
	const FString Trimmed = Text.TrimStartAndEnd();
	auto Reject = [this, &Trimmed](const TCHAR* Reason, const TCHAR* Message)
	{
		// This boundary is logged before broadcasting UI callbacks. Never include
		// message text, credentials or an upstream response body in diagnostics.
		UE_LOG(LogAesirWarden, Display, TEXT("Companion combat submit rejected: origin=player_command reason=%s chars=%d lease=%d beginning=%d ending=%d"),
			Reason, Trimmed.Len(), bHasLease, bBeginning, bEnding);
		ReportFailure(Message);
		return false;
	};
	if (!bHasLease || bEnding || Trimmed.IsEmpty() || Trimmed.Len() > 500)
	{
		const TCHAR* Reason = !bHasLease ? TEXT("NO_ACTIVE_ENCOUNTER") : (bEnding ? TEXT("ENCOUNTER_ENDING") :
			(Trimmed.IsEmpty() ? TEXT("EMPTY_MESSAGE") : TEXT("MESSAGE_TOO_LONG")));
		return Reject(Reason, TEXT("当前无法发送战斗指令；需要活动遭遇及 1 到 500 个字符。"));
	}
	if (UncertainStep.IsValid()) { return Reject(TEXT("REQUEST_UNCERTAIN"), TEXT("上一条战斗请求结果未确认，请重试原请求或取消。")); }
	if (PendingSteps.Num() >= MaxQueuedSteps) { return Reject(TEXT("QUEUE_FULL"), TEXT("战斗指令队列已满，请等待当前请求完成。")); }
	auto Step = MakeShared<FStep>();
	Step->RequestId = NewCombatId();
	Step->Text = Trimmed;
	Step->bPlayerCommand = true;
	PendingSteps.Add(Step);
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat submit queued: request=%s origin=player_command chars=%d queued=%d beginning=%d"),
		*Step->RequestId, Trimmed.Len(), PendingSteps.Num(), bBeginning);
	PumpSteps();
	// Preserve the draft if pumping synchronously rejected the scene before any
	// transport. A transport failure keeps its existing uncertain retry identity.
	return !Step->bRejectedBeforeTransport;
}

void UCompanionCombatSubsystem::PumpSteps()
{
	if (!bHasLease || bBeginning || bEnding || PendingControl.IsValid() || ActiveStep.IsValid() || UncertainStep.IsValid() ||
		PendingSteps.IsEmpty() || !PendingReceipts.IsEmpty() || bReceiptBlocked || Executions.Num() >= MaxExecutions) { return; }
	ActiveStep = PendingSteps[0];
	PendingSteps.RemoveAt(0);
	SendStep(ActiveStep);
}

void UCompanionCombatSubsystem::SendStep(TSharedPtr<FStep> Step)
{
	if (!Step->WorldContext.IsValid())
	{
		Step->CapturedAt = FPlatformTime::Seconds();
		auto World = MakeShared<FJsonObject>();
		if (!BuildWorldContext(World, Step->SnapshotId))
		{
			Step->bRejectedBeforeTransport = true;
			UE_LOG(LogAesirWarden, Display, TEXT("Companion combat request rejected: request=%s origin=%s reason=CONTEXT_UNAVAILABLE"),
				*Step->RequestId, Step->bPlayerCommand ? TEXT("player_command") : TEXT("heartbeat"));
			ReportFailure(TEXT("无法读取当前战斗场景，指令没有发送。")); CompleteStep(Step); return;
		}
		Step->WorldContext = World;
		Step->FirstSentAt = FPlatformTime::Seconds();
		Step->Generation = ContextGeneration;
		Step->Binding = Binding;
	}
	const double Now = FPlatformTime::Seconds();
	if (Step->Generation != ContextGeneration || Now - Step->FirstSentAt >= RequestBudgetSeconds ||
		Now - Step->CapturedAt >= RequestBudgetSeconds || !SameLease(Step->Binding, Binding))
	{
		Step->bRejectedBeforeTransport = true;
		UE_LOG(LogAesirWarden, Display, TEXT("Companion combat request rejected: request=%s origin=%s reason=STALE_REQUEST"),
			*Step->RequestId, Step->bPlayerCommand ? TEXT("player_command") : TEXT("heartbeat"));
		ReportFailure(TEXT("战斗请求已过期，旧请求不会重新执行。")); CompleteStep(Step); return;
	}
	auto Body = CompanionScoped::BuildScopedBody(Step->Binding, Step->RequestId);
	Body->SetStringField(TEXT("encounter_id"), Step->Binding.EncounterId);
	Body->SetObjectField(TEXT("world_context"), Step->WorldContext);
	if (Step->bPlayerCommand) { Body->SetStringField(TEXT("text"), Step->Text); }
	auto Timing = MakeShared<FJsonObject>();
	Timing->SetNumberField(TEXT("capture_age_ms"), FMath::FloorToInt((Now - Step->CapturedAt) * 1000.0));
	Timing->SetNumberField(TEXT("request_age_ms"), FMath::FloorToInt((Now - Step->FirstSentAt) * 1000.0));
	Timing->SetNumberField(TEXT("max_snapshot_age_ms"), RequestBudgetSeconds * 1000.0);
	Timing->SetNumberField(TEXT("max_request_age_ms"), RequestBudgetSeconds * 1000.0);
	Body->SetObjectField(TEXT("timing"), Timing);
	const int64 Generation = SessionGeneration;
	StepRequest = MakeRequest(TEXT("/agent/step"), Body);
	StepRequest->OnProcessRequestComplete().BindWeakLambda(this,
		[this, Step, Generation](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (Generation != SessionGeneration || Step != ActiveStep || Step->Generation != ContextGeneration) { return; }
			StepRequest.Reset();
			TSharedPtr<FJsonObject> Root;
			FString Error;
			if (!ReadResponse(Response, bSucceeded, Root, Error))
			{
				if (BindingRejected(Response))
				{
					AbortCombatEncounter(TEXT("BINDING_REJECTED")); ReportFailure(Error); return;
				}
				ActiveStep.Reset();
				UncertainStep = Step;
				ReportFailure(Error);
				return;
			}
			FCompanionChatReply Reply;
			CompanionCombat::FDirective Directive;
			bool bHasDirective = false;
			UAesirCompanionCombatComponent* Executor = CombatComponent.Get();
			const double ReceivedAt = FPlatformTime::Seconds();
			if (!Executor || !IsLocalContextUsable() ||
				!CompanionCombat::ValidateAgentResponse(Root, Step->Binding, Step->RequestId, Step->SnapshotId,
					Step->FirstSentAt, ReceivedAt, Executor->GetAbilityActionCatalog(), Reply, Directive, bHasDirective, Error, true) ||
				(!bHasDirective && ReceivedAt - Step->CapturedAt >= RequestBudgetSeconds))
			{
				ReportFailure(Error.IsEmpty() ? TEXT("战斗响应已过期或当前角色状态失效。") : Error);
				CompleteStep(Step); return;
			}
			if (bHasDirective)
			{
				Directive.ValidUntilSeconds = FMath::Min(Directive.ValidUntilSeconds, Step->CapturedAt + RequestBudgetSeconds);
				Directive.ContextGeneration = ContextGeneration;
				FExecutionState* Existing = Executions.Find(Directive.DirectiveId);
				if (Existing && !SameDirective(Existing->Directive, Directive))
				{
					ReportFailure(TEXT("同一战斗指令身份对应不同内容，已拒绝执行。")); CompleteStep(Step); return;
				}
				if (!Existing)
				{
					FExecutionState& State = Executions.Add(Directive.DirectiveId);
					State.Directive = Directive;
					Executor->ExecuteDirective(Directive);
					if (FExecutionState* Final = Executions.Find(Directive.DirectiveId); Final && !Final->bHasResult)
					{
						StageExecution(Directive, CompanionCombat::EReceiptResult::Rejected, TEXT("EXECUTOR_REJECTED"));
					}
				}
			}
			if (Generation != SessionGeneration || Step->Generation != ContextGeneration || !bHasLease) { return; }
			UE_LOG(LogAesirWarden, Display, TEXT("Companion combat response: request=%s encounter=%s directive=%s elapsed_ms=%.1f origin=%s"),
				*Step->RequestId, *Binding.EncounterId, bHasDirective ? *Directive.DirectiveId : TEXT("none"),
				(ReceivedAt - Step->FirstSentAt) * 1000.0, Step->bPlayerCommand ? TEXT("player_command") : TEXT("heartbeat"));
			if (Step->bPlayerCommand) { OnReplyReceived.Broadcast(Reply); }
			if (Generation != SessionGeneration || Step->Generation != ContextGeneration || !bHasLease) { return; }
			CompleteStep(Step);
			PumpReceipts();
		});
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat request: request=%s encounter=%s snapshot=%s origin=%s chars=%d"),
		*Step->RequestId, *Binding.EncounterId, *Step->SnapshotId,
		Step->bPlayerCommand ? TEXT("player_command") : TEXT("heartbeat"), Step->Text.Len());
	if (!StepRequest->ProcessRequest())
	{
		StepRequest.Reset(); ActiveStep.Reset(); UncertainStep = Step;
		ReportFailure(TEXT("战斗请求未能发送；可以重试原请求或取消。"));
	}
}

void UCompanionCombatSubsystem::CompleteStep(const TSharedPtr<FStep>& Step)
{
	if (ActiveStep != Step && UncertainStep != Step) { return; }
	if (ActiveStep == Step) { ActiveStep.Reset(); }
	if (UncertainStep == Step) { UncertainStep.Reset(); }
	NextHeartbeatAt = FPlatformTime::Seconds() + HeartbeatSeconds;
	PumpSteps();
}

bool UCompanionCombatSubsystem::RetryLastCombatRequest()
{
	if (bControlUncertain && PendingControl.IsValid()) { return SendControl(); }
	if (bReceiptBlocked && !PendingReceipts.IsEmpty()) { bReceiptBlocked = false; PumpReceipts(); return true; }
	if (!bHasLease || bEnding || ActiveStep.IsValid() || !UncertainStep.IsValid()) { return false; }
	ActiveStep = UncertainStep;
	UncertainStep.Reset();
	SendStep(ActiveStep);
	return true;
}

void UCompanionCombatSubsystem::SendCancellation(const TSharedPtr<FStep>& Step, const FString& Reason)
{
	if (!Step.IsValid() || !Step->WorldContext.IsValid()) { return; }
	auto Body = CompanionScoped::BuildScopedBody(Step->Binding, NewCombatId());
	Body->SetStringField(TEXT("encounter_id"), Step->Binding.EncounterId);
	Body->SetStringField(TEXT("target_request_id"), Step->RequestId);
	Body->SetStringField(TEXT("operation"), TEXT("agent-step"));
	Body->SetStringField(TEXT("reason_code"), Reason);
	MakeRequest(TEXT("/requests/cancel"), Body)->ProcessRequest();
}

void UCompanionCombatSubsystem::CancelPendingRequests()
{
	CancelPendingWithReason(TEXT("USER_CANCELLED"));
}

void UCompanionCombatSubsystem::CancelPendingWithReason(const FString& Reason)
{
	if (!bHasLease) { return; }
	++ContextGeneration;
	if (StepRequest.IsValid()) { StepRequest->OnProcessRequestComplete().Unbind(); StepRequest->CancelRequest(); StepRequest.Reset(); }
	SendCancellation(ActiveStep, Reason);
	SendCancellation(UncertainStep, Reason);
	ActiveStep.Reset(); UncertainStep.Reset(); PendingSteps.Empty();
	if (UAesirCompanionCombatComponent* Executor = CombatComponent.Get())
	{
		Executor->ResetCombatContext(Reason);
		if (!bEnding && !bBeginning) { Executor->SetCombatContext(Binding, HostileActor.Get(), ContextGeneration); }
	}
	NextHeartbeatAt = FPlatformTime::Seconds() + HeartbeatSeconds;
	PumpReceipts();
}

bool UCompanionCombatSubsystem::StageExecution(const CompanionCombat::FDirective& Directive,
	CompanionCombat::EReceiptResult Result, const FString& Reason)
{
	if (!bHasLease || !SameLease(Directive.Binding, Binding) || Directive.DirectiveId.IsEmpty() ||
		PendingReceipts.Num() >= MaxPendingReceipts) { return false; }
	FExecutionState* State = Executions.Find(Directive.DirectiveId);
	if (!State)
	{
		if (Executions.Num() >= MaxExecutions) { return false; }
		State = &Executions.Add(Directive.DirectiveId);
		State->Directive = Directive;
	}
	if (!SameDirective(State->Directive, Directive) ||
		(State->bHasResult && (State->LastResult == Result || !CompanionCombat::CanTransition(State->LastResult, Result)))) { return false; }
	auto Pending = MakeShared<FPendingReceipt>();
	Pending->Binding = Directive.Binding;
	Pending->HttpRequestId = NewCombatId();
	Pending->Receipt.DirectiveId = Directive.DirectiveId;
	Pending->Receipt.RequestId = Directive.RequestId;
	Pending->Receipt.AbilityId = Directive.AbilityId;
	Pending->Receipt.PolicyRevision = Directive.PolicyRevision;
	Pending->Receipt.Result = Result;
	Pending->Receipt.ReasonCode = Reason;
	Pending->Receipt.Sequence = ++State->Sequence;
	State->LastResult = Result;
	State->bHasResult = true;
	PendingReceipts.Add(Pending);
	if (UCompanionRecoverySubsystem* Recovery = GetGameInstance()->GetSubsystem<UCompanionRecoverySubsystem>())
	{
		Recovery->CaptureExecution(Pending->Binding, ServiceBaseUrl, Pending->Receipt, Pending->HttpRequestId);
	}
	UE_LOG(LogAesirWarden, Display, TEXT("Companion combat receipt queued: request=%s directive=%s encounter=%s result=%s sequence=%lld reason=%s"),
		*Directive.RequestId, *Directive.DirectiveId, *Directive.Binding.EncounterId, CompanionCombat::ReceiptResultName(Result),
		Pending->Receipt.Sequence, *Reason);
	return true;
}

void UCompanionCombatSubsystem::HandleExecutionReported(const CompanionCombat::FDirective& Directive,
	const FString& Result, const FString& Reason)
{
	CompanionCombat::EReceiptResult Parsed;
	if (!ParseResult(Result, Parsed) || !StageExecution(Directive, Parsed, Reason)) { return; }
	PumpReceipts();
}

void UCompanionCombatSubsystem::PumpReceipts()
{
	if (!bHasLease || bBeginning || bAborting || PendingReceipts.IsEmpty() || ReceiptRequest.IsValid() ||
		bReceiptBlocked || !IsServiceOrigin(ServiceBaseUrl)) { return; }
	const TSharedPtr<FPendingReceipt> Pending = PendingReceipts[0];
	const int64 Generation = SessionGeneration;
	ReceiptRequest = MakeRequest(TEXT("/tactical/executions"), CompanionCombat::BuildExecutionBody(
		Pending->Binding, Pending->HttpRequestId, Pending->Receipt));
	ReceiptRequest->OnProcessRequestComplete().BindWeakLambda(this,
		[this, Pending, Generation](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			if (Generation != SessionGeneration || PendingReceipts.IsEmpty() || PendingReceipts[0] != Pending) { return; }
			ReceiptRequest.Reset();
			TSharedPtr<FJsonObject> Root;
			FString Error;
			if (!ReadResponse(Response, bSucceeded, Root, Error) || !CompanionCombat::ValidateExecutionResponse(
				Root, Pending->Binding, Pending->HttpRequestId, 1, Error))
			{
				if (BindingRejected(Response))
				{
					AbortCombatEncounter(TEXT("BINDING_REJECTED")); ReportFailure(Error); return;
				}
				bReceiptBlocked = true;
				ReportFailure(Error.IsEmpty() ? TEXT("战斗执行回执未确认；重试会保留原身份和序号。") : Error);
				return;
			}
			UE_LOG(LogAesirWarden, Display, TEXT("Companion combat receipt acknowledged: directive=%s result=%s sequence=%lld"),
				*Pending->Receipt.DirectiveId, CompanionCombat::ReceiptResultName(Pending->Receipt.Result), Pending->Receipt.Sequence);
			if (UCompanionRecoverySubsystem* Recovery = GetGameInstance()->GetSubsystem<UCompanionRecoverySubsystem>())
			{
				Recovery->ConfirmExecution(Pending->Binding, ServiceBaseUrl, Pending->Receipt);
			}
			if (Generation != SessionGeneration || PendingReceipts.IsEmpty() || PendingReceipts[0] != Pending) { return; }
			PendingReceipts.RemoveAt(0);
			PumpReceipts();
			if (bEnding) { CompleteEndWhenReady(); }
			else { PumpSteps(); }
		});
	if (!ReceiptRequest->ProcessRequest())
	{
		ReceiptRequest.Reset(); bReceiptBlocked = true;
		ReportFailure(TEXT("执行回执发送失败；重试将保留原指令身份和序号。"));
	}
}

void UCompanionCombatSubsystem::EndCombatEncounter()
{
	if (!bHasLease || bEnding) { return; }
	if (bBeginning) { AbortCombatEncounter(TEXT("ENCOUNTER_ENDED")); return; }
	bEnding = true;
	EndingDeadlineAt = FPlatformTime::Seconds() + RequestBudgetSeconds;
	CancelPendingWithReason(TEXT("ENCOUNTER_ENDED"));
	CompleteEndWhenReady();
}

void UCompanionCombatSubsystem::AbortCombatEncounter(const FString& Reason)
{
	AbortCombatEncounter(Reason, nullptr);
}

void UCompanionCombatSubsystem::AbortCombatEncounter(const FString& Reason, FHttpRequestPtr RunEndRequest)
{
	if (!bHasLease || bAborting) { return; }
	TGuardValue<bool> AbortGuard(bAborting, true);
	UCompanionChatSubsystem* Chat = GetGameInstance()->GetSubsystem<UCompanionChatSubsystem>();
	if (!RunEndRequest.IsValid() && Chat && Chat->IsCombatHandoffActive())
	{
		RunEndRequest = Chat->MakeRunEndRequest();
	}
	bEnding = true;
	CancelPendingWithReason(Reason);
	auto Flush = MakeShared<FDetachedCombatClose>();
	Flush->Origin = ServiceBaseUrl;
	Flush->Token = BearerToken;
	for (const TSharedPtr<FPendingReceipt>& Pending : PendingReceipts)
	{
		Flush->Operations.Emplace(TEXT("/tactical/executions"), CompanionCombat::BuildExecutionBody(
			Pending->Binding, Pending->HttpRequestId, Pending->Receipt));
	}
	if (!bBeginning && !Binding.EncounterId.IsEmpty())
	{
		const bool bRetryEnd = PendingControl.IsValid() && PendingControl->ExpectedEncounterId.IsEmpty();
		Flush->Operations.Emplace(TEXT("/encounters/control"), CompanionCombat::BuildEncounterBody(
			bRetryEnd ? PendingControl->Previous : Binding,
			bRetryEnd ? PendingControl->RequestId : NewCombatId(), FString()));
	}
	if (Chat) { Chat->RetireAbortedCombatRun(); }
	// Ending the run also fences its live receipts. Send the captured facts first.
	Flush->RunEndRequest = MoveTemp(RunEndRequest);
	CloseLocal();
	if (!IsServiceOrigin(Flush->Origin)) { Flush->Operations.Empty(); }
	Flush->Pump();
}

void UCompanionCombatSubsystem::CompleteEndWhenReady()
{
	if (!bHasLease || !bEnding || bBeginning || PendingControl.IsValid() || ReceiptRequest.IsValid() || !PendingReceipts.IsEmpty()) { return; }
	if (Binding.EncounterId.IsEmpty()) { CloseLocal(); return; }
	PendingControl = MakeShared<FControl>();
	PendingControl->Previous = Binding;
	PendingControl->RequestId = NewCombatId();
	PendingControl->FirstSentAt = FPlatformTime::Seconds();
	SendControl();
}

void UCompanionCombatSubsystem::CloseLocal()
{
	const bool bWasActive = bHasLease;
	if (bWasActive)
	{
		if (UCompanionRecoverySubsystem* Recovery = GetGameInstance()->GetSubsystem<UCompanionRecoverySubsystem>())
		{
			Recovery->ReleaseEncounter(Binding);
		}
	}
	++SessionGeneration;
	++ContextGeneration;
	for (FHttpRequestPtr* Request : {&ControlRequest, &StepRequest, &ReceiptRequest})
	{
		if (Request->IsValid()) { (*Request)->OnProcessRequestComplete().Unbind(); (*Request)->CancelRequest(); Request->Reset(); }
	}
	if (UAesirCompanionCombatComponent* Executor = CombatComponent.Get())
	{
		Executor->OnExecutionReported.Remove(ExecutionDelegateHandle);
		Executor->ResetCombatContext(TEXT("ENCOUNTER_ENDED"));
	}
	CompanionActor.Reset(); HostileActor.Reset(); CombatComponent.Reset(); SessionWorld.Reset();
	Binding = CompanionScoped::FBinding();
	ServiceBaseUrl.Empty();
	ExecutionDelegateHandle.Reset();
	PendingControl.Reset(); PendingSteps.Empty(); ActiveStep.Reset(); UncertainStep.Reset();
	PendingReceipts.Empty(); Executions.Empty();
	bHasLease = false; bBeginning = false; bEnding = false; bControlUncertain = false; bReceiptBlocked = false;
	EndingDeadlineAt = 0.0;
	BearerToken.Empty();
	if (bWasActive && !bDeinitializing) { OnEncounterClosed.Broadcast(); }
}

void UCompanionCombatSubsystem::HandleWorldBeginTearDown(UWorld* World)
{
	if (World == SessionWorld.Get()) { AbortCombatEncounter(TEXT("WORLD_CHANGED")); }
}

void UCompanionCombatSubsystem::ReportFailure(const FString& Error)
{
	UE_LOG(LogAesirWarden, Warning, TEXT("%s"), *Error);
	OnRequestFailed.Broadcast(Error);
}
