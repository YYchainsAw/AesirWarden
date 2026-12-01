// Copyright (c) 2026 YYchainsAw. All rights reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "AI/Boss/AesirBossAIController.h"
#include "AI/Boss/AesirBossAdaptationSubsystem.h"
#include "AI/Boss/AesirBossPolicyClientComponent.h"
#include "AI/Boss/AesirBossTelemetryComponent.h"
#include "BehaviorTree/BehaviorTree.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "BehaviorTree/Composites/BTComposite_Sequence.h"
#include "BehaviorTree/Tasks/BTTask_Wait.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonSerializer.h"
#include "TimerManager.h"
#include "UObject/UnrealType.h"

// Exercise the real response callback without starting HTTP requests. No public
// gameplay API is added to expose private transport state.
struct FBossPolicyClientTestAccess
{
	static int32 Failures(const UAesirBossPolicyClientComponent* Client)
	{
		return Client->ConsecutiveFailures;
	}

	static void ConfigureHttp(UAesirBossPolicyClientComponent* Client, const FString& BaseUrl)
	{
		Client->ServiceBaseUrl = BaseUrl;
		Client->DecisionIntervalSeconds = 0.05f;
		Client->RequestTimeoutSeconds = 0.10f;
	}

	static void SetActive(UAesirBossPolicyClientComponent* Client, const FHttpRequestPtr& Request)
	{
		Client->ActiveRequest = Request;
		Client->PendingObservation = FAesirBossObservation();
		Client->PendingObservation.Sequence = 13;
		Client->PendingObservation.bValid = true;
	}

	static void Respond(UAesirBossPolicyClientComponent* Client, const FHttpRequestPtr& Request,
		const FHttpResponsePtr& Response, bool bSucceeded = true)
	{
		Client->HandleDecisionResponse(Request, Response, bSucceeded,
			TEXT("policy-test-request"), 13, FPlatformTime::Seconds());
	}

	static void RespondToHealth(UAesirBossPolicyClientComponent* Client, const FHttpResponsePtr& Response)
	{
		const FHttpRequestPtr Request = FHttpModule::Get().CreateRequest();
		Client->ActiveRequest = Request;
		Client->HandleStyleHealth(Request, Response, true);
	}
};

namespace BossPolicyClientTests
{
class FResponse final : public IHttpResponse
{
public:
	explicit FResponse(FString InBody, int32 InCode = 200)
		: Body(MoveTemp(InBody)), Code(InCode)
	{
		const FTCHARToUTF8 Utf8(*Body);
		Content.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}

	virtual const FString& GetURL() const override { return Url; }
	virtual const FString& GetEffectiveURL() const override { return Url; }
	virtual EHttpRequestStatus::Type GetStatus() const override { return EHttpRequestStatus::Succeeded; }
	virtual EHttpFailureReason GetFailureReason() const override { return EHttpFailureReason::None; }
	virtual FString GetURLParameter(const FString&) const override { return FString(); }
	virtual FString GetHeader(const FString&) const override { return FString(); }
	virtual TArray<FString> GetAllHeaders() const override { return {}; }
	virtual FString GetContentType() const override { return TEXT("application/json"); }
	virtual uint64 GetContentLength() const override { return Content.Num(); }
	virtual const TArray<uint8>& GetContent() const override { return Content; }
	virtual TArray<uint8> TakeContent() override { return MoveTemp(Content); }
	virtual int32 GetResponseCode() const override { return Code; }
	virtual FString GetContentAsString() const override { return Body; }
	virtual FUtf8StringView GetContentAsUtf8StringView() const override
	{
		return FUtf8StringView(reinterpret_cast<const UTF8CHAR*>(Content.GetData()), Content.Num());
	}

private:
	FString Url = TEXT("http://127.0.0.1:1/v1/boss/policy/decide");
	FString Body;
	TArray<uint8> Content;
	int32 Code;
};

TSharedRef<FJsonObject> ValidResponse(bool bActionable = true)
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("protocol_version"), TEXT("1.0"));
	Root->SetStringField(TEXT("request_id"), TEXT("policy-test-request"));
	Root->SetNumberField(TEXT("schema_version"), 4);
	Root->SetNumberField(TEXT("sequence"), 13);
	Root->SetStringField(TEXT("model_id"), TEXT("validated-test-model"));
	Root->SetBoolField(TEXT("actionable"), bActionable);
	Root->SetStringField(TEXT("reason"), bActionable ? TEXT("policy_selected") : TEXT("state_locked"));
	Root->SetNumberField(TEXT("inference_milliseconds"), 0.0);
	if (bActionable) { Root->SetNumberField(TEXT("action_id"), 0); }
	else { Root->SetField(TEXT("action_id"), MakeShared<FJsonValueNull>()); }
	return Root;
}

FString Serialize(const TSharedRef<FJsonObject>& Root)
{
	FString Body;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Body));
	return Body;
}

FString MissingAction()
{
	auto Root = ValidResponse();
	Root->RemoveField(TEXT("action_id"));
	return Serialize(Root);
}

FString InvalidAction(double Value)
{
	auto Root = ValidResponse();
	Root->SetNumberField(TEXT("action_id"), Value);
	return Serialize(Root);
}

struct FFixture
{
	UGameInstance* Instance = nullptr;
	UWorld* World = nullptr;
	AAesirBossAIController* Controller = nullptr;
	APawn* Avatar = nullptr;
	APawn* Target = nullptr;
	UAesirBossPolicyClientComponent* Client = nullptr;
	UAesirBossTelemetryComponent* Telemetry = nullptr;
	UBehaviorTree* Tree = nullptr;
	bool bReady = false;

	FFixture()
	{
		Instance = NewObject<UGameInstance>(GEngine);
		Instance->AddToRoot();
		Instance->InitializeStandalone(MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("BossPolicyTest")));
		World = Instance->GetWorld();
		if (!World) { return; }
		World->CreateAISystem();
		World->InitializeActorsForPlay(FURL());
		FActorSpawnParameters Spawn;
		Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Controller = World->SpawnActor<AAesirBossAIController>(Spawn);
		Avatar = World->SpawnActor<APawn>(Spawn);
		Target = World->SpawnActor<APawn>(Spawn);
		if (!Controller || !Avatar || !Target) { return; }
		Client = Controller->GetBossPolicyClientComponent();
		Telemetry = Controller->GetBossTelemetryComponent();
		FBoolProperty* Export = FindFProperty<FBoolProperty>(UAesirBossTelemetryComponent::StaticClass(), TEXT("bExportCompletedEpisodes"));
		FBoolProperty* UseRL = FindFProperty<FBoolProperty>(AAesirBossAIController::StaticClass(), TEXT("bUseReinforcementLearningPolicy"));
		FObjectPropertyBase* Behavior = FindFProperty<FObjectPropertyBase>(AAesirBossAIController::StaticClass(), TEXT("BossBehaviorTree"));
		if (!Client || !Telemetry || !Export || !UseRL || !Behavior) { return; }
		Export->SetPropertyValue_InContainer(Telemetry, false);
		UseRL->SetPropertyValue_InContainer(Controller, true);
		Controller->Possess(Avatar);
		Tree = NewObject<UBehaviorTree>(Controller);
		Tree->RootNode = NewObject<UBTComposite_Sequence>(Tree);
		Tree->RootNode->Children.AddDefaulted_GetRef().ChildTask = NewObject<UBTTask_Wait>(Tree);
		Behavior->SetObjectPropertyValue_InContainer(Controller, Tree);
		Client->Start(Target);
		Telemetry->SetPolicyIdentifier(TEXT("original-test-model"));
		bReady = true;
	}

	~FFixture()
	{
		if (Client) { Client->Stop(); }
		if (World)
		{
			for (AActor* Actor : FActorRange(World)) { Actor->RouteEndPlay(EEndPlayReason::LevelTransition); }
		}
		Instance->Shutdown();
		if (World) { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); }
		Instance->RemoveFromRoot();
	}

	FHttpRequestPtr Inject(const FString& Body, bool bSucceeded = true, int32 StatusCode = 200)
	{
		FHttpRequestPtr Request = FHttpModule::Get().CreateRequest();
		FBossPolicyClientTestAccess::SetActive(Client, Request);
		FBossPolicyClientTestAccess::Respond(Client, Request,
			MakeShared<FResponse, ESPMode::ThreadSafe>(Body, StatusCode), bSucceeded);
		return Request;
	}

	int32 Failures() const { return FBossPolicyClientTestAccess::Failures(Client); }

	bool IsFallbackRunning() const
	{
		UBehaviorTreeComponent* Brain = Cast<UBehaviorTreeComponent>(Controller->GetBrainComponent());
		return !Client->IsRunning() && Brain && Brain->TreeHasBeenStarted() && Brain->IsRunning() &&
			Telemetry->GetEpisodeSummary().PolicySource == EAesirBossPolicySource::Fallback;
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAesirBossStyleSelectionTest,
	"Aesir.Boss.Adaptation.StyleSelection", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAesirBossStyleSelectionTest::RunTest(const FString& Parameters)
{
	FAesirBossPlayerProfile Profile;
	const auto Select = [&Profile] { return UAesirBossAdaptationSubsystem::SelectStyle(Profile); };
	TestEqual(TEXT("An empty first profile selects balanced"), Select().StyleId, FString(TEXT("balanced")));
	Profile.Result = EAesirBossEpisodeResult::BossVictory;
	Profile.SampleCount = 7;
	Profile.GuardFraction = 0.80f;
	TestEqual(TEXT("Insufficient combat samples select balanced"), Select().StyleId, FString(TEXT("balanced")));
	Profile.SampleCount = 20;
	TestEqual(TEXT("Sustained guard selects aggressive"), Select().StyleId, FString(TEXT("aggressive")));
	TestEqual(TEXT("The sustained guard decision is explained"), Select().Reason, FString(TEXT("guard_pressure")));
	Profile.GuardFraction = 0.14f;
	Profile.AttackRate = 0.08f;
	Profile.MeanDistanceCm = 440.0f;
	TestEqual(TEXT("Measured passive guard selects aggressive"), Select().StyleId, FString(TEXT("aggressive")));
	TestEqual(TEXT("Measured passive guard reports guard_pressure"), Select().Reason, FString(TEXT("guard_pressure")));
	Profile.GuardFraction = 0.03f;
	Profile.AttackRate = 0.35f;
	Profile.EvadeRate = 0.08f;
	Profile.MeanDistanceCm = 410.0f;
	TestEqual(TEXT("Frequent player attacks select defensive"), Select().StyleId, FString(TEXT("defensive")));
	TestEqual(TEXT("Frequent player attacks report attack_pressure"), Select().Reason, FString(TEXT("attack_pressure")));
	Profile.GuardFraction = 0.05f;
	Profile.AttackRate = 0.08f;
	Profile.EvadeRate = 0.28f;
	Profile.MeanDistanceCm = 440.0f;
	TestEqual(TEXT("Evasive spacing selects aggressive"), Select().StyleId, FString(TEXT("aggressive")));
	TestEqual(TEXT("Evasive spacing reports evasive_spacing"), Select().Reason, FString(TEXT("evasive_spacing")));
	Profile.GuardFraction = 0.12f;
	Profile.AttackRate = 0.22f;
	Profile.EvadeRate = 0.15f;
	Profile.MeanDistanceCm = 300.0f;
	TestEqual(TEXT("A mixed completed fight stays balanced"), Select().Reason, FString(TEXT("mixed_profile")));
	Profile.GuardFraction = 0.80f;
	Profile.Result = EAesirBossEpisodeResult::Aborted;
	TestEqual(TEXT("An aborted match cannot influence the next style"), Select().Reason, FString(TEXT("insufficient_profile")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAesirBossStyleModeTest,
	"Aesir.Boss.Adaptation.StyleModes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAesirBossStyleModeTest::RunTest(const FString& Parameters)
{
	BossPolicyClientTests::FFixture Fixture;
	BossPolicyClientTests::FFixture Replay;
	if (!TestTrue(TEXT("Two isolated game instances are ready"), Fixture.bReady && Replay.bReady))
		return false;
	UAesirBossAdaptationSubsystem* Selector = Fixture.Instance->GetSubsystem<UAesirBossAdaptationSubsystem>();
	UAesirBossAdaptationSubsystem* ReplaySelector = Replay.Instance->GetSubsystem<UAesirBossAdaptationSubsystem>();
	if (!TestNotNull(TEXT("First selector"), Selector) || !TestNotNull(TEXT("Replay selector"), ReplaySelector))
		return false;

	FAesirBossPlayerProfile GuardProfile;
	GuardProfile.Result = EAesirBossEpisodeResult::BossVictory;
	GuardProfile.SampleCount = 20;
	GuardProfile.GuardFraction = 0.80f;
	Selector->LatestProfile = GuardProfile;
	Selector->ConfigureStyleSelection(TEXT(""));
	const auto DefaultChoice = Selector->BeginEncounter(Fixture.Controller, Fixture.Target, true);
	TestEqual(TEXT("No mode override uses the rule"), DefaultChoice.Reason, FString(TEXT("guard_pressure")));
	Selector->EndEncounter(Fixture.Controller, EAesirBossEpisodeResult::Aborted);

	Selector->ConfigureStyleSelection(TEXT("-AesirBossStyleSelection=FixedBalanced"));
	const auto FixedChoice = Selector->BeginEncounter(Fixture.Controller, Fixture.Target, true);
	TestEqual(TEXT("Fixed mode uses balanced against a guard profile"), FixedChoice.StyleId, FString(TEXT("balanced")));
	TestEqual(TEXT("Fixed decision records its mode"), FixedChoice.Reason, FString(TEXT("fixed_balanced")));
	Selector->EndEncounter(Fixture.Controller, EAesirBossEpisodeResult::Aborted);

	Selector->ConfigureStyleSelection(TEXT("-AesirBossStyleSelection=RuleAdaptive"));
	TestEqual(TEXT("Explicit RuleAdaptive uses the same profile rule"),
		Selector->BeginEncounter(Fixture.Controller, Fixture.Target, true).StyleId, DefaultChoice.StyleId);
	Selector->EndEncounter(Fixture.Controller, EAesirBossEpisodeResult::Aborted);

	const TCHAR* RandomOptions = TEXT("-AesirBossStyleSelection=RandomStyle -AesirBossStyleSeed=893");
	Selector->ConfigureStyleSelection(RandomOptions);
	ReplaySelector->ConfigureStyleSelection(RandomOptions);
	Selector->BeginEncounter(Fixture.Controller, Fixture.Target, false);
	Selector->EndEncounter(Fixture.Controller, EAesirBossEpisodeResult::Aborted);
	FRandomStream ExpectedSequence(893);
	const TCHAR* Styles[] = {TEXT("balanced"), TEXT("aggressive"), TEXT("defensive")};
	TSet<FString> ObservedStyles;
	for (int32 Round = 0; Round < 16; ++Round)
	{
		const auto Choice = Selector->BeginEncounter(Fixture.Controller, Fixture.Target, true);
		const auto Repeated = Selector->BeginEncounter(Fixture.Controller, Fixture.Target, true);
		const auto Replayed = ReplaySelector->BeginEncounter(Replay.Controller, Replay.Target, true);
		TestEqual(TEXT("Random mode follows its seeded sequence"), Choice.StyleId,
			FString(Styles[ExpectedSequence.RandRange(0, UE_ARRAY_COUNT(Styles) - 1)]));
		TestEqual(TEXT("Repeated start reuses the encounter style"), Repeated.StyleId, Choice.StyleId);
		TestEqual(TEXT("Another game instance replays the same seed"), Replayed.StyleId, Choice.StyleId);
		TestEqual(TEXT("Random decision records its mode"), Choice.Reason, FString(TEXT("random_style")));
		ObservedStyles.Add(Choice.StyleId);
		Selector->EndEncounter(Fixture.Controller, EAesirBossEpisodeResult::Aborted);
		ReplaySelector->EndEncounter(Replay.Controller, EAesirBossEpisodeResult::Aborted);
	}
	TestEqual(TEXT("The random sequence covers the three archive styles"), ObservedStyles.Num(), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAesirBossStyleProtocolTest,
	"Aesir.Boss.Adaptation.StyleProtocol", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAesirBossStyleProtocolTest::RunTest(const FString& Parameters)
{
	using namespace BossPolicyClientTests;
	AddExpectedMessage(TEXT("Boss policy request failed: reason=style_mismatch"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 2, false);
	AddExpectedMessage(TEXT("Boss policy request failed: reason=http_failure"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 3, false);
	AddExpectedMessage(TEXT("Boss RL policy unavailable; activating BT fallback:"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 1, false);

	FFixture Fixture;
	if (!TestTrue(TEXT("An isolated policy runtime initializes"), Fixture.bReady))
		return false;
	Fixture.Client->Start(Fixture.Target, TEXT("defensive"));
	FBossPolicyClientTestAccess::RespondToHealth(Fixture.Client, MakeShared<FResponse, ESPMode::ThreadSafe>(TEXT("{}")));
	Fixture.Inject(Serialize(ValidResponse(false)));
	TestEqual(TEXT("A legacy endpoint uses the balanced model"), Fixture.Telemetry->GetEpisodeSummary().StyleId,
		FString(TEXT("balanced")));

	Fixture.Client->Start(Fixture.Target, TEXT("aggressive"));
	Fixture.Telemetry->SetRequestedStyle(TEXT("aggressive"), TEXT("guard_pressure"));
	FBossPolicyClientTestAccess::RespondToHealth(Fixture.Client, MakeShared<FResponse, ESPMode::ThreadSafe>(
		TEXT("{\"styles\":{\"aggressive\":{\"loaded\":true}}}")));
	Fixture.Inject(Serialize(ValidResponse(false)));
	auto WrongStyle = ValidResponse();
	WrongStyle->SetStringField(TEXT("style_id"), TEXT("defensive"));
	Fixture.Inject(Serialize(WrongStyle));
	TestEqual(TEXT("Omitted and wrong styles cannot satisfy an aggressive request"), Fixture.Failures(), 2);
	TestEqual(TEXT("Rejected styles do not reach the action executor"), Fixture.Telemetry->GetDecisionRecords().Num(), 0);
	TestEqual(TEXT("Rejected styles preserve the last validated telemetry"), Fixture.Telemetry->GetEpisodeSummary().StyleId,
		FString(TEXT("balanced")));

	auto Aggressive = ValidResponse(false);
	Aggressive->SetStringField(TEXT("style_id"), TEXT("aggressive"));
	Fixture.Inject(Serialize(Aggressive));
	TestEqual(TEXT("The requested aggressive style clears the failure streak"), Fixture.Failures(), 0);
	TestEqual(TEXT("The telemetry records the service's actual style"), Fixture.Telemetry->GetEpisodeSummary().StyleId,
		FString(TEXT("aggressive")));

	for (int32 Attempt = 0; Attempt < 3; ++Attempt)
		Fixture.Inject(TEXT("{}"), false, 503);
	TestTrue(TEXT("A switched policy still falls back to the behavior tree on disconnect"), Fixture.IsFallbackRunning());
	const auto Fallback = Fixture.Telemetry->GetEpisodeSummary();
	TestEqual(TEXT("The fallback segment keeps the style selection that led to it"), Fallback.RequestedStyleId,
		FString(TEXT("aggressive")));
	TestTrue(TEXT("The fallback segment has no RL model style"), Fallback.StyleId.IsEmpty());
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FAesirBossPolicyClientTest,
	"Aesir.Boss.PolicyClient", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FAesirBossPolicyClientTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Name : {TEXT("MissingActionsFallback"), TEXT("InvalidActionsFallback"),
		TEXT("MixedFailuresFallback"), TEXT("ValidActionClearsFailures"), TEXT("StateLockedClearsFailures"),
		TEXT("MalformedEnvelopeRejected"), TEXT("CancelledAndUnrelatedResponsesIgnored"),
		TEXT("FallbackRemainsUntilEpisodeEnd")})
	{
		Names.Add(Name);
		Commands.Add(Name);
	}
}

bool FAesirBossPolicyClientTest::RunTest(const FString& Parameters)
{
	using namespace BossPolicyClientTests;
	FFixture Fixture;
	if (!TestTrue(TEXT("An isolated native Boss controller and fallback tree initialize"), Fixture.bReady)) { return false; }

	// These warnings are the deliberately injected faults. Unexpected warnings
	// still appear in the automation report.
	if (Parameters != TEXT("CancelledAndUnrelatedResponsesIgnored"))
	{
		AddExpectedMessage(TEXT("Boss policy request failed:"), ELogVerbosity::Warning,
			EAutomationExpectedMessageFlags::Contains, 0, false);
	}
	if (Parameters == TEXT("MissingActionsFallback") || Parameters == TEXT("InvalidActionsFallback") ||
		Parameters == TEXT("MixedFailuresFallback") || Parameters == TEXT("FallbackRemainsUntilEpisodeEnd"))
	{
		AddExpectedMessage(TEXT("Boss RL policy unavailable; activating BT fallback:"), ELogVerbosity::Warning,
			EAutomationExpectedMessageFlags::Contains, 1, false);
	}

	if (Parameters == TEXT("MissingActionsFallback") || Parameters == TEXT("FallbackRemainsUntilEpisodeEnd"))
	{
		FHttpRequestPtr LastRequest;
		for (int32 Index = 1; Index <= 3; ++Index)
		{
			LastRequest = Fixture.Inject(MissingAction());
			TestEqual(TEXT("Every missing action contributes one consecutive failure"), Fixture.Failures(), Index);
			TestEqual(TEXT("Only the third consecutive error stops policy polling"), Fixture.Client->IsRunning(), Index < 3);
		}
		TestTrue(TEXT("The third error starts the actual behavior tree and fallback telemetry"), Fixture.IsFallbackRunning());
		TestEqual(TEXT("The fallback segment uses the BT identifier"), Fixture.Telemetry->GetEpisodeSummary().PolicyIdentifier, FString(TEXT("bt_baseline_v1")));
		if (Parameters == TEXT("FallbackRemainsUntilEpisodeEnd"))
		{
			const FString FallbackEpisode = Fixture.Telemetry->GetEpisodeSummary().EpisodeId;
			FBossPolicyClientTestAccess::Respond(Fixture.Client, LastRequest,
				MakeShared<FResponse, ESPMode::ThreadSafe>(Serialize(ValidResponse())));
			TestTrue(TEXT("Service recovery cannot restart the stopped policy or replace BT"), Fixture.IsFallbackRunning());
			TestEqual(TEXT("A late success preserves the fallback segment"), Fixture.Telemetry->GetEpisodeSummary().EpisodeId, FallbackEpisode);
			const FAesirBossEpisodeSummary Result = Fixture.Controller->EndBossEpisode(EAesirBossEpisodeResult::BossDefeat);
			TestEqual(TEXT("The fallback segment can still receive an explicit terminal result"), Result.Result, EAesirBossEpisodeResult::BossDefeat);
			TestEqual(TEXT("The terminal summary remains identified as fallback"), Result.PolicySource, EAesirBossPolicySource::Fallback);
		}
	}
	else if (Parameters == TEXT("InvalidActionsFallback"))
	{
		for (double Value : {-1.0, 6.0, 9.0, 0.25, 1e300, 0.00000001})
		{
			Fixture.Client->Start(Fixture.Target);
			Fixture.Inject(InvalidAction(Value));
			TestEqual(TEXT("Reserved, out-of-range and fractional values count as errors"), Fixture.Failures(), 1);
			TestEqual(TEXT("Invalid actions never enter the shared executor"), Fixture.Telemetry->GetDecisionRecords().Num(), 0);
			TestEqual(TEXT("An invalid action cannot change the telemetry model identity"), Fixture.Telemetry->GetEpisodeSummary().PolicyIdentifier, FString(TEXT("original-test-model")));
		}
		Fixture.Client->Start(Fixture.Target);
		Fixture.Inject(InvalidAction(-1.0));
		Fixture.Inject(InvalidAction(9.0));
		Fixture.Inject(InvalidAction(0.5));
		TestEqual(TEXT("Mixed invalid actions preserve the full consecutive count"), Fixture.Failures(), 3);
		TestTrue(TEXT("Three invalid actions reach actual BT fallback"), Fixture.IsFallbackRunning());
	}
	else if (Parameters == TEXT("MixedFailuresFallback"))
	{
		Fixture.Inject(TEXT("not-json"));
		TestEqual(TEXT("Malformed JSON counts once"), Fixture.Failures(), 1);
		Fixture.Inject(Serialize(ValidResponse()), false, 503);
		TestEqual(TEXT("Transport failure extends the same streak"), Fixture.Failures(), 2);
		Fixture.Inject(MissingAction());
		TestEqual(TEXT("Action validation extends the protocol/transport error streak"), Fixture.Failures(), 3);
		TestTrue(TEXT("The mixed failure streak starts the actual fallback tree"), Fixture.IsFallbackRunning());
	}
	else if (Parameters == TEXT("ValidActionClearsFailures"))
	{
		Fixture.Inject(MissingAction());
		Fixture.Inject(InvalidAction(9));
		Fixture.Inject(Serialize(ValidResponse()));
		TestEqual(TEXT("A fully valid action resets the error streak"), Fixture.Failures(), 0);
		TestEqual(TEXT("The valid suggestion reaches the shared execution path once"), Fixture.Telemetry->GetDecisionRecords().Num(), 1);
		TestEqual(TEXT("A validated response updates the model identity"), Fixture.Telemetry->GetEpisodeSummary().PolicyIdentifier, FString(TEXT("validated-test-model")));
		Fixture.Inject(MissingAction());
		Fixture.Inject(InvalidAction(-1));
		TestEqual(TEXT("The next errors begin a new streak"), Fixture.Failures(), 2);
		TestTrue(TEXT("Two errors after a genuine success do not trigger fallback"), Fixture.Client->IsRunning());
	}
	else if (Parameters == TEXT("StateLockedClearsFailures"))
	{
		for (bool bOmitAction : {false, true})
		{
			Fixture.Inject(MissingAction());
			Fixture.Inject(InvalidAction(9));
			auto Locked = ValidResponse(false);
			if (bOmitAction) { Locked->RemoveField(TEXT("action_id")); }
			Fixture.Inject(Serialize(Locked));
			TestEqual(TEXT("A complete state_locked response clears errors with null or omitted action"), Fixture.Failures(), 0);
			TestEqual(TEXT("State locking never produces an execution request"), Fixture.Telemetry->GetDecisionRecords().Num(), 0);
		}
		Fixture.Inject(MissingAction());
		TestEqual(TEXT("An error after state_locked starts at one"), Fixture.Failures(), 1);
		TestTrue(TEXT("Normal state locking never forces fallback"), Fixture.Client->IsRunning());
	}
	else if (Parameters == TEXT("MalformedEnvelopeRejected"))
	{
		TArray<FString> Bodies;
		for (const TCHAR* Field : {TEXT("protocol_version"), TEXT("request_id"), TEXT("schema_version"),
			TEXT("sequence"), TEXT("model_id"), TEXT("actionable"), TEXT("reason"), TEXT("inference_milliseconds")})
		{
			auto Root = ValidResponse(); Root->RemoveField(Field); Bodies.Add(Serialize(Root));
		}
		for (const TCHAR* Field : {TEXT("schema_version"), TEXT("sequence"), TEXT("action_id"), TEXT("inference_milliseconds")})
		{
			auto Root = ValidResponse(); Root->SetStringField(Field, TEXT("4")); Bodies.Add(Serialize(Root));
		}
		for (const TCHAR* Field : {TEXT("protocol_version"), TEXT("request_id"), TEXT("model_id"), TEXT("reason")})
		{
			auto Root = ValidResponse(); Root->SetNumberField(Field, 1); Bodies.Add(Serialize(Root));
		}
		for (const TCHAR* Field : {TEXT("protocol_version"), TEXT("request_id"), TEXT("model_id"), TEXT("reason")})
		{
			auto Root = ValidResponse(); Root->SetStringField(Field, TEXT("")); Bodies.Add(Serialize(Root));
		}
		for (const TCHAR* Field : {TEXT("schema_version"), TEXT("sequence")})
		{
			auto Root = ValidResponse(); Root->SetNumberField(Field, FString(Field) == TEXT("sequence") ? 13.25 : 4.25); Bodies.Add(Serialize(Root));
		}
		{
			auto Root = ValidResponse(); Root->SetStringField(TEXT("actionable"), TEXT("true")); Bodies.Add(Serialize(Root));
			Root = ValidResponse(); Root->SetNumberField(TEXT("action_id"), 9); Bodies.Add(Serialize(Root));
			Root = ValidResponse(); Root->SetBoolField(TEXT("action_id"), true); Bodies.Add(Serialize(Root));
			Root = ValidResponse(); Root->SetNumberField(TEXT("inference_milliseconds"), -1); Bodies.Add(Serialize(Root));
			Root = ValidResponse(); Root->SetStringField(TEXT("request_id"), TEXT("different-request")); Bodies.Add(Serialize(Root));
			Root = ValidResponse(); Root->SetNumberField(TEXT("sequence"), 12); Bodies.Add(Serialize(Root));
			Root = ValidResponse(); Root->SetNumberField(TEXT("schema_version"), 5); Bodies.Add(Serialize(Root));
			Root = ValidResponse(); Root->SetStringField(TEXT("protocol_version"), TEXT("2.0")); Bodies.Add(Serialize(Root));
			Root = ValidResponse(false); Root->SetNumberField(TEXT("action_id"), 0); Bodies.Add(Serialize(Root));
		}
		// Inject overflow literals independently of JSON writer formatting, and
		// check every numeric field before any conversion or success reset.
		for (const TCHAR* Field : {TEXT("sequence"), TEXT("schema_version"), TEXT("action_id"), TEXT("inference_milliseconds")})
		{
			auto Root = ValidResponse();
			Root->SetStringField(Field, TEXT("overflow-fixture"));
			Bodies.Add(Serialize(Root).Replace(TEXT("\"overflow-fixture\""), TEXT("1e309")));
		}
		for (int32 Index = 0; Index < Bodies.Num(); ++Index)
		{
			Fixture.Client->Start(Fixture.Target);
			Fixture.Inject(Bodies[Index]);
			TestEqual(FString::Printf(TEXT("Malformed response %d contributes exactly one fault"), Index), Fixture.Failures(), 1);
			TestEqual(TEXT("Malformed responses never reach execution"), Fixture.Telemetry->GetDecisionRecords().Num(), 0);
			TestEqual(TEXT("Malformed responses preserve the prior model identity"), Fixture.Telemetry->GetEpisodeSummary().PolicyIdentifier, FString(TEXT("original-test-model")));
		}
	}
	else if (Parameters == TEXT("CancelledAndUnrelatedResponsesIgnored"))
	{
		FHttpRequestPtr Active = FHttpModule::Get().CreateRequest();
		FHttpRequestPtr Unrelated = FHttpModule::Get().CreateRequest();
		FBossPolicyClientTestAccess::SetActive(Fixture.Client, Active);
		FBossPolicyClientTestAccess::Respond(Fixture.Client, Unrelated,
			MakeShared<FResponse, ESPMode::ThreadSafe>(MissingAction()));
		TestEqual(TEXT("An unrelated callback cannot increment current failures"), Fixture.Failures(), 0);
		Fixture.Client->Stop();
		Fixture.Client->Start(Fixture.Target);
		FHttpRequestPtr NewActive = FHttpModule::Get().CreateRequest();
		FBossPolicyClientTestAccess::SetActive(Fixture.Client, NewActive);
		FBossPolicyClientTestAccess::Respond(Fixture.Client, Active,
			MakeShared<FResponse, ESPMode::ThreadSafe>(Serialize(ValidResponse())));
		TestEqual(TEXT("A cancelled callback cannot execute in a replacement run"), Fixture.Telemetry->GetDecisionRecords().Num(), 0);
		TestEqual(TEXT("Old callbacks preserve the new run's failure count"), Fixture.Failures(), 0);
		TestEqual(TEXT("Old callbacks cannot replace the model identifier"), Fixture.Telemetry->GetEpisodeSummary().PolicyIdentifier, FString(TEXT("original-test-model")));
		FBossPolicyClientTestAccess::Respond(Fixture.Client, NewActive,
			MakeShared<FResponse, ESPMode::ThreadSafe>(Serialize(ValidResponse(false))));
		TestTrue(TEXT("The new active request remains valid after unrelated callbacks"), Fixture.Client->IsRunning());
		TestEqual(TEXT("The new active response is actually consumed after old callbacks"),
			Fixture.Telemetry->GetEpisodeSummary().PolicyIdentifier, FString(TEXT("validated-test-model")));
	}
	return true;
}

namespace BossPolicyClientTests
{
bool IsDisposableLoopbackOrigin(const FString& Url)
{
	const FString Prefix(TEXT("http://127.0.0.1:"));
	if (!Url.StartsWith(Prefix)) { return false; }
	const FString Port = Url.Mid(Prefix.Len());
	if (Port.IsEmpty() || Port.Len() > 5) { return false; }
	for (TCHAR Character : Port)
	{
		if (Character < TEXT('0') || Character > TEXT('9')) { return false; }
	}
	const int32 Number = FCString::Atoi(*Port);
	return Number > 0 && Number <= 65535;
}

class FHttpFallbackCommand final : public IAutomationLatentCommand
{
public:
	FHttpFallbackCommand(FAutomationTestBase* InTest, TSharedRef<FFixture> InFixture)
		: Test(InTest), Fixture(MoveTemp(InFixture)), StartedAt(FPlatformTime::Seconds())
	{
	}

	virtual bool Update() override
	{
		const double Now = FPlatformTime::Seconds();
		// Tick only this isolated world's decision timer. Unreal's normal HTTP
		// manager dispatches real responses during the surrounding editor frames.
		Fixture->World->GetTimerManager().Tick(0.05f);
		if (!Fixture->Client->IsRunning())
		{
			if (FallbackAt == 0.0)
			{
				FallbackAt = Now;
				FallbackEpisode = Fixture->Telemetry->GetEpisodeSummary().EpisodeId;
				Test->TestEqual(TEXT("Three real HTTP faults reach the configured threshold"), Fixture->Failures(), 3);
				Test->TestTrue(TEXT("Actual HTTP failures start the real native fallback tree"), Fixture->IsFallbackRunning());
			}
			if (Now - FallbackAt < 0.25) { return false; }
			Test->TestEqual(TEXT("Stopped policy polling cannot keep adding failures"), Fixture->Failures(), 3);
			Test->TestEqual(TEXT("Late network work cannot replace the fallback episode"), Fixture->Telemetry->GetEpisodeSummary().EpisodeId, FallbackEpisode);
			Test->TestEqual(TEXT("Faulty HTTP responses never become executable decisions"), Fixture->Telemetry->GetDecisionRecords().Num(), 0);
			Test->TestTrue(TEXT("BT remains active after multiple additional decision intervals"), Fixture->IsFallbackRunning());
			const FAesirBossEpisodeSummary Terminal = Fixture->Controller->EndBossEpisode(EAesirBossEpisodeResult::BossDefeat);
			Test->TestEqual(TEXT("The HTTP fallback segment accepts terminal telemetry"), Terminal.Result, EAesirBossEpisodeResult::BossDefeat);
			Test->TestEqual(TEXT("Its terminal result preserves the fallback policy label"), Terminal.PolicySource, EAesirBossPolicySource::Fallback);
			return true;
		}
		if (Now - StartedAt > 15.0)
		{
			Test->AddError(TEXT("Loopback HTTP fault test did not reach fallback within 15 seconds."));
			Fixture->Client->Stop();
			return true;
		}
		return false;
	}

private:
	FAutomationTestBase* Test;
	TSharedRef<FFixture> Fixture;
	double StartedAt;
	double FallbackAt = 0.0;
	FString FallbackEpisode;
};
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FAesirBossPolicyHttpTest,
	"Aesir.Boss.Policy.Http", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FAesirBossPolicyHttpTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Name : {TEXT("missing_action"), TEXT("invalid_action"), TEXT("mixed_errors"),
		TEXT("invalid_json"), TEXT("schema_mismatch"), TEXT("http_failure"), TEXT("disconnect"), TEXT("timeout")})
	{
		Names.Add(Name);
		Commands.Add(Name);
	}
}

bool FAesirBossPolicyHttpTest::RunTest(const FString& Parameters)
{
	using namespace BossPolicyClientTests;
	const FString Origin = FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_BOSS_POLICY_TEST_URL"));
	if (Origin.IsEmpty())
	{
		AddInfo(TEXT("SKIPPED: disposable Boss policy fixture is absent; run Scripts/Boss/verify_policy_fallback.py."));
		return true;
	}
	if (!IsDisposableLoopbackOrigin(Origin))
	{
		AddError(TEXT("Boss policy HTTP tests require an explicit http://127.0.0.1:<port> fixture origin."));
		return false;
	}
	AddExpectedMessage(TEXT("Boss policy request failed:"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 3, false);
	AddExpectedMessage(TEXT("Boss RL policy unavailable; activating BT fallback:"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 1, false);
	TSharedRef<FFixture> Fixture = MakeShared<FFixture>();
	if (!TestTrue(TEXT("A native isolated Boss controller initializes for real HTTP"), Fixture->bReady)) { return false; }
	Fixture->Client->Stop();
	FBossPolicyClientTestAccess::ConfigureHttp(Fixture->Client, Origin + TEXT("/") + Parameters);
	Fixture->Client->Start(Fixture->Target);
	ADD_LATENT_AUTOMATION_COMMAND(FHttpFallbackCommand(this, Fixture));
	return true;
}

#endif
