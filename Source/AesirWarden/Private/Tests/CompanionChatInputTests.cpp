#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

#include "Blueprint/WidgetTree.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Combat/AesirHealthComponent.h"
#include "Components/Button.h"
#include "Components/EditableTextBox.h"
#include "Components/TextBlock.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/ScopeExit.h"
#include "Services/Companion/CompanionChatSubsystem.h"
#include "Services/Companion/CompanionCombatSubsystem.h"
#include "Slate/SceneViewport.h"
#include "UI/AesirCompanionChatWidget.h"
#include "Widgets/SViewport.h"

namespace CompanionChatInputTests
{
// A real native widget and offscreen Slate viewport exercise the same button,
// text-commit and subsystem delegate bindings used by the game's fallback chat.
// No Main map, player save, encounter HTTP operation or model call is created.
struct FFixture
{
	UGameInstance* Instance = nullptr;
	UWorld* World = nullptr;
	UGameViewportClient* Viewport = nullptr;
	APlayerController* Controller = nullptr;
	UAesirCompanionChatWidget* Widget = nullptr;
	TSharedPtr<SViewport> SlateViewport;
	TSharedPtr<FSceneViewport> SceneViewport;

	FFixture()
	{
		Instance = NewObject<UGameInstance>(GEngine);
		Instance->AddToRoot();
		Instance->InitializeStandalone(MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("CompanionChatInputTest")));
		World = Instance->GetWorld();
		if (!World) { return; }
		FWorldContext& Context = *Instance->GetWorldContext();
		Viewport = NewObject<UGameViewportClient>(GEngine);
		Context.GameViewport = Viewport;
		Viewport->Init(Context, Instance, false);
		SlateViewport = SNew(SViewport);
		SceneViewport = Viewport->CreateViewport(SlateViewport);
		World->InitializeActorsForPlay(FURL());
		FString PlayerError;
		ULocalPlayer* Player = Instance->CreateLocalPlayer(0, PlayerError, false);
		if (!Player) { return; }
		Controller = World->SpawnActor<APlayerController>();
		if (!Controller) { return; }
		Controller->SetPlayer(Player);
		Widget = CreateWidget<UAesirCompanionChatWidget>(Controller);
		if (Widget)
		{
			Widget->AddToViewport(10);
			Widget->TakeWidget();
			Widget->ActivateChat();
		}
	}

	~FFixture()
	{
		if (Widget)
		{
			Widget->DeactivateChat();
			Widget->RemoveFromParent();
		}
		if (World) { for (AActor* Actor : FActorRange(World)) { Actor->RouteEndPlay(EEndPlayReason::LevelTransition); } }
		if (Viewport) { Viewport->DetachViewportClient(); }
		SceneViewport.Reset();
		SlateViewport.Reset();
		if (Instance) { Instance->Shutdown(); }
		if (World) { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); }
		if (Instance) { Instance->RemoveFromRoot(); }
	}

	UButton* FindSendButton() const
	{
		TArray<UWidget*> Controls;
		if (Widget && Widget->WidgetTree) { Widget->WidgetTree->GetAllWidgets(Controls); }
		const FText SendLabel = NSLOCTEXT("CompanionChat", "Send", "发送");
		for (UWidget* Control : Controls)
		{
			UButton* Button = Cast<UButton>(Control);
			const UTextBlock* Label = Button ? Cast<UTextBlock>(Button->GetContent()) : nullptr;
			if (Label && Label->GetText().EqualTo(SendLabel)) { return Button; }
		}
		return nullptr;
	}
};
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FCompanionChatInputTest,
	"Aesir.Companion.ChatInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FCompanionChatInputTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Name : {TEXT("HandoffPreservesDraftAndHistory"), TEXT("RejectedButtonPreservesDraft"),
		TEXT("RejectedCombatCommandPreservesDraft"), TEXT("EnterUsesCommittedText"),
		TEXT("AcceptedButtonQueuesOnce"), TEXT("InvalidatingSessionPreservesDraft"),
		TEXT("BeginCombatHandoffPreservesDraft"), TEXT("ContextUnavailablePreservesDraft")})
	{
		Names.Add(Name);
		Commands.Add(Name);
	}
}

bool FCompanionChatInputTest::RunTest(const FString& Parameters)
{
	using namespace CompanionChatInputTests;
	FFixture Fixture;
	if (!TestNotNull(TEXT("The isolated game instance is constructed"), Fixture.Instance) ||
		!TestNotNull(TEXT("The real native chat widget initializes"), Fixture.Widget)) { return false; }
	UCompanionChatSubsystem* Chat = Fixture.Instance->GetSubsystem<UCompanionChatSubsystem>();
	UCompanionCombatSubsystem* Combat = Fixture.Instance->GetSubsystem<UCompanionCombatSubsystem>();
	if (!TestNotNull(TEXT("The real chat subsystem is available"), Chat) ||
		!TestNotNull(TEXT("The real combat subsystem is available"), Combat)) { return false; }

	// All scenarios are synchronous. Disable both polling paths before exercising
	// input, discard inherited configuration and block pumping at encounter setup.
	FTSTicker::GetCoreTicker().RemoveTicker(Chat->HeartbeatTickerHandle);
	FTSTicker::GetCoreTicker().RemoveTicker(Combat->TickerHandle);
	Chat->BearerToken.Empty();
	Chat->ServiceBaseUrl.Empty();
	Chat->Binding = CompanionScoped::FBinding();
	Chat->DesiredRunId.Empty();
	Chat->bContextActive = false;
	Chat->bBindingReady = false;
	Chat->bConnecting = false;
	Chat->bInvalidating = false;
	Chat->bCombatHandoff = true;
	Chat->CurrentSaveId = TEXT("27190000-0019-4019-8019-000000000019");
	Combat->BearerToken.Empty();
	Combat->ServiceBaseUrl.Empty();
	Combat->Binding = CompanionScoped::FBinding();
	Combat->bHasLease = true;
	Combat->bBeginning = true;
	Combat->bEnding = false;
	ON_SCOPE_EXIT
	{
		// Retire synthetic queue/lease state before ordinary subsystem shutdown,
		// which otherwise correctly sends best-effort cancellations for real runs.
		Combat->PendingSteps.Empty();
		Combat->ActiveStep.Reset();
		Combat->UncertainStep.Reset();
		Combat->bHasLease = false;
		Combat->bBeginning = false;
		Combat->Binding = CompanionScoped::FBinding();
		Chat->bInvalidating = false;
		Chat->bCombatHandoff = false;
		Chat->BearerToken.Empty();
		Chat->Binding = CompanionScoped::FBinding();
		Chat->PendingSteps.Empty();
		Chat->ActiveStep.Reset();
		Chat->UncertainStep.Reset();
	};

	UAesirCompanionChatWidget* Widget = Fixture.Widget;
	UEditableTextBox* Input = Widget->ChatInput;
	UButton* SendButton = Fixture.FindSendButton();
	if (!TestNotNull(TEXT("The native input field is present"), Input) ||
		!TestNotNull(TEXT("The real send button is present"), SendButton)) { return false; }
	TestTrue(TEXT("The widget subscribes to this world's chat subsystem"), Widget->BoundChat.Get() == Chat);
	const FString Command(TEXT("艾莉，普攻"));
	const FString Draft = TEXT("  ") + Command + TEXT("  ");
	Input->SetText(FText::FromString(Draft));

	if (Parameters == TEXT("HandoffPreservesDraftAndHistory"))
	{
		Widget->AppendLine(TEXT("你"), TEXT("上一条已经发送的消息"));
		const FString OriginalLine = Widget->TranscriptLines.Last();
		Chat->OnCombatHandoffStarted.Broadcast();
		TestEqual(TEXT("Entering combat preserves the exact unsent draft"), Input->GetText().ToString(), Draft);
		TestTrue(TEXT("Entering combat retains existing conversation history"), Widget->TranscriptLines.Contains(OriginalLine));
		TestTrue(TEXT("Entering combat keeps the live chat binding"), Widget->BoundChat.Get() == Chat);
		TestTrue(TEXT("A mode transition does not send the unsent draft"), Combat->PendingSteps.IsEmpty());
		Chat->OnConversationReset.Broadcast();
		TestTrue(TEXT("An explicit conversation reset still clears the draft"), Input->GetText().IsEmpty());
		TestTrue(TEXT("An explicit conversation reset still clears history"), Widget->TranscriptLines.IsEmpty());
	}
	else if (Parameters == TEXT("BeginCombatHandoffPreservesDraft"))
	{
		// Exercise the production handoff entry point, not just a manually emitted
		// presentation event. Establish the live actor context before assigning a
		// synthetic lease, so even fixture setup failure has nothing remote to end.
		FActorSpawnParameters Spawn;
		Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		APawn* PlayerPawn = Fixture.World->SpawnActor<APawn>(Spawn);
		AAesirCompanionCharacter* Companion = Fixture.World->SpawnActor<AAesirCompanionCharacter>(Spawn);
		if (!TestNotNull(TEXT("The handoff has an isolated native player pawn"), PlayerPawn) ||
			!TestNotNull(TEXT("The handoff has a real native companion"), Companion)) { return false; }
		Fixture.Controller->Possess(PlayerPawn);
		Companion->DispatchBeginPlay();
		const UAesirHealthComponent* Health = Companion->FindComponentByClass<UAesirHealthComponent>();
		if (!TestTrue(TEXT("The current companion's real health component is alive"), Health && Health->GetCurrentHealth() > 0.0f) ||
			!TestTrue(TEXT("The live player lookup resolves to the isolated pawn"), UGameplayStatics::GetPlayerPawn(Fixture.World, 0) == PlayerPawn)) { return false; }
		Chat->bCombatHandoff = false;
		// RefreshLocalContext compares credentials to the process value. Keep that
		// value only in memory; this test never configures or starts HTTP.
		Chat->BearerToken = FPlatformMisc::GetEnvironmentVariable(TEXT("AESIR_NPC_BEARER_TOKEN"));
		if (!TestTrue(TEXT("The actual handoff context can refresh without starting a run"), Chat->RefreshLocalContext())) { return false; }
		Chat->Binding.GameId = TEXT("aesir");
		Chat->Binding.SaveId = Chat->CurrentSaveId;
		Chat->Binding.PlayerId = TEXT("27190000-0019-4019-8019-000000000001");
		Chat->Binding.CompanionId = Companion->GetCompanionId().ToString();
		Chat->Binding.RunId = Chat->DesiredRunId;
		Chat->Binding.RunBindingId = TEXT("55555555-5555-4555-8555-555555555555");
		Chat->Binding.ServiceInstanceId = TEXT("44444444-4444-4444-8444-444444444444");
		Chat->Binding.MemoryEpoch = TEXT("66666666-6666-4666-8666-666666666666");
		Chat->Binding.ControlRevision = 4;
		Chat->Binding.EncounterRevision = 2;
		Chat->bBindingReady = true;
		const CompanionScoped::FBinding OriginalBinding = Chat->Binding;
		Widget->AppendLine(TEXT("你"), TEXT("交接前已发送的消息"));
		const FString OriginalLine = Widget->TranscriptLines.Last();
		CompanionScoped::FBinding HandoffBinding;
		FString HandoffBaseUrl;
		AAesirCompanionCharacter* HandoffCompanion = nullptr;
		if (TestTrue(TEXT("The real BeginCombatHandoff entry point succeeds"),
			Chat->BeginCombatHandoff(HandoffBinding, HandoffBaseUrl, HandoffCompanion)))
		{
			TestTrue(TEXT("The handoff takes ownership of the same local session"), Chat->IsCombatHandoffActive());
			TestEqual(TEXT("The production handoff keeps the exact unsent draft"), Input->GetText().ToString(), Draft);
			TestTrue(TEXT("The production handoff preserves existing chat history"), Widget->TranscriptLines.Contains(OriginalLine));
			TestTrue(TEXT("The real handoff delivers its presentation notification"), Widget->TranscriptLines.Num() > 1);
			TestTrue(TEXT("The handoff returns the captured live companion"), HandoffCompanion == Companion);
			TestEqual(TEXT("Combat receives the original run identity"), HandoffBinding.RunId, OriginalBinding.RunId);
			TestEqual(TEXT("Combat receives the original binding identity"), HandoffBinding.RunBindingId, OriginalBinding.RunBindingId);
			TestEqual(TEXT("Combat retains the NPC memory epoch"), HandoffBinding.MemoryEpoch, OriginalBinding.MemoryEpoch);
			TestTrue(TEXT("Switching modes does not automatically submit the draft"), Combat->PendingSteps.IsEmpty());
		}
	}
	else if (Parameters == TEXT("RejectedButtonPreservesDraft"))
	{
		Chat->CurrentSaveId.Empty();
		SendButton->OnClicked.Broadcast();
		TestEqual(TEXT("A locally rejected button send keeps the exact draft"), Input->GetText().ToString(), Draft);
		TestTrue(TEXT("A rejected send creates no combat queue item"), Combat->PendingSteps.IsEmpty());
		TestTrue(TEXT("The rejection is visible in the chat transcript"), Widget->TranscriptLines.ContainsByPredicate(
			[](const FString& Line) { return Line.Contains(TEXT("尚未关联当前存档")); }));
	}
	else if (Parameters == TEXT("RejectedCombatCommandPreservesDraft"))
	{
		auto Uncertain = MakeShared<UCompanionCombatSubsystem::FStep>();
		Uncertain->RequestId = TEXT("11111111-1111-4111-8111-111111111111");
		Combat->UncertainStep = Uncertain;
		SendButton->OnClicked.Broadcast();
		TestEqual(TEXT("An uncertain prior combat request does not consume the new draft"), Input->GetText().ToString(), Draft);
		TestTrue(TEXT("A rejected replacement preserves the original uncertain operation"), Combat->UncertainStep == Uncertain);
		TestTrue(TEXT("A rejected replacement does not enqueue another logical request"), Combat->PendingSteps.IsEmpty());
		TestTrue(TEXT("The player can see why the draft was not sent"), Widget->TranscriptLines.ContainsByPredicate(
			[](const FString& Line) { return Line.Contains(TEXT("上一条战斗请求结果未确认")); }));
	}
	else if (Parameters == TEXT("InvalidatingSessionPreservesDraft"))
	{
		Chat->bInvalidating = true;
		SendButton->OnClicked.Broadcast();
		TestEqual(TEXT("A send during invalidation cannot discard the player's text"), Input->GetText().ToString(), Draft);
		TestTrue(TEXT("Invalidation cannot accept a new combat command"), Combat->PendingSteps.IsEmpty());
	}
	else if (Parameters == TEXT("ContextUnavailablePreservesDraft"))
	{
		// The command passes admission, but its immediate world capture is known
		// to fail before any transport. This differs from an uncertain HTTP send.
		Combat->bBeginning = false;
		Combat->SessionWorld.Reset();
		SendButton->OnClicked.Broadcast();
		TestEqual(TEXT("A synchronous pre-transport context rejection preserves the exact draft"), Input->GetText().ToString(), Draft);
		TestTrue(TEXT("The rejected context leaves no queued command"), Combat->PendingSteps.IsEmpty());
		TestFalse(TEXT("The rejected context leaves no active operation"), Combat->ActiveStep.IsValid());
		TestFalse(TEXT("A definite pre-transport rejection is not an uncertain send"), Combat->UncertainStep.IsValid());
		TestTrue(TEXT("The capture failure is visible to the player"), Widget->TranscriptLines.ContainsByPredicate(
			[](const FString& Line) { return Line.Contains(TEXT("无法读取当前战斗场景")); }));
	}
	else
	{
		if (Parameters == TEXT("EnterUsesCommittedText"))
		{
			// Deliberately use a different field value to verify that the UMG
			// commit's captured text, rather than a later mutable read, is submitted.
			Input->SetText(FText::FromString(TEXT("旧的输入框内容")));
			Input->OnTextCommitted.Broadcast(FText::FromString(Draft), ETextCommit::OnEnter);
		}
		else { SendButton->OnClicked.Broadcast(); }
		if (TestEqual(TEXT("The accepted UI action creates one logical combat request"), Combat->PendingSteps.Num(), 1))
		{
			const TSharedPtr<UCompanionCombatSubsystem::FStep> Step = Combat->PendingSteps[0];
			TestEqual(TEXT("The exact committed player command survives UI routing"), Step->Text, Command);
			TestTrue(TEXT("The command is marked as player input rather than a heartbeat"), Step->bPlayerCommand);
			FGuid RequestGuid;
			TestTrue(TEXT("The accepted command receives a stable logical request UUID"), FGuid::Parse(Step->RequestId, RequestGuid));
			TestTrue(TEXT("No snapshot is captured before the encounter is ready"), Step->SnapshotId.IsEmpty() && !Step->WorldContext.IsValid());
			TestEqual(TEXT("Queuing does not start or renew the request's first-send budget"), Step->FirstSentAt, 0.0);
			TestTrue(TEXT("Accepted input is cleared only after queue acceptance"), Input->GetText().IsEmpty());
			const FString OriginalId = Step->RequestId;
			SendButton->OnClicked.Broadcast();
			Input->OnTextCommitted.Broadcast(FText::GetEmpty(), ETextCommit::OnEnter);
			TestEqual(TEXT("A second click/Enter on cleared input cannot duplicate the request"), Combat->PendingSteps.Num(), 1);
			TestEqual(TEXT("Empty follow-up UI events preserve the accepted request identity"), Step->RequestId, OriginalId);
		}
	}
	TestFalse(TEXT("These UI regressions never send combat HTTP"), Combat->StepRequest.IsValid());
	TestFalse(TEXT("These UI regressions never start encounter-control HTTP"), Combat->ControlRequest.IsValid());
	TestFalse(TEXT("These UI regressions never send exploration HTTP"), Chat->ActiveHttpRequest.IsValid());
	return true;
}

#endif
