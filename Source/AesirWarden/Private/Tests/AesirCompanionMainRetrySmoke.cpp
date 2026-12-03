// Copyright (c) 2026 YYchainsAw. All rights reserved.

#if !UE_BUILD_SHIPPING && WITH_DEV_AUTOMATION_TESTS

#include "AesirWarden.h"
#include "Abilities/AesirAttributeSet.h"
#include "AbilitySystemComponent.h"
#include "AI/Companion/AesirCompanionAIController.h"
#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Combat/AesirHealthComponent.h"
#include "Components/Button.h"
#include "Components/CapsuleComponent.h"
#include "Components/ChildActorComponent.h"
#include "Containers/Ticker.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/AesirCombatPrototypeGameMode.h"
#include "Framework/AesirCombatPrototypePlayerController.h"
#include "Framework/Flow/AesirCampfireStart.h"
#include "GameFramework/Character.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Services/Companion/CompanionChatSubsystem.h"
#include "Services/Companion/CompanionCombatSubsystem.h"
#include "Services/Companion/CompanionRecoverySubsystem.h"
#include "Tests/AesirCompanionSmokeHelpers.h"
#include "UI/AesirCombatResultWidget.h"
#include "UI/AesirMainMenuWidget.h"
#include "UObject/Package.h"

namespace AesirCompanionMainRetrySmoke
{
namespace
{
using AesirCompanionSmoke::FindNavLocationAround;
using AesirCompanionSmoke::GetHealthAbilitySystem;
using AesirCompanionSmoke::KeepPlayerAlive;

const TCHAR* const AliceId = TEXT("companion.alice");
const TCHAR* const BasicAbility = TEXT("ability.alice.basic_attack");
const TCHAR* const BurstAbility = TEXT("ability.alice.explosion");

bool IsMain(const UWorld* World)
{
	return World && World->WorldType == EWorldType::Game && World->GetNetMode() == NM_Standalone &&
		World->GetOutermost()->GetName() == TEXT("/Game/Main");
}

bool IsIdle(const UAesirCompanionCombatComponent& Combat)
{
	return !Combat.IsExecutingCombatAbility() && !Combat.IsApproachingTarget() && !Combat.HasPendingCombatDirective();
}

bool PlaceOnNavigation(ACharacter& Character, const AActor& Anchor, const FVector& Direction,
	float MinRadius, float MaxRadius, const AActor* OtherFighter = nullptr)
{
	const FVector Origin = Anchor.GetActorLocation();
	const float CapsuleHalfHeight = Character.GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	FVector Location;
	return FindNavLocationAround(Character.GetWorld(), Origin, MinRadius, MaxRadius, Direction, CapsuleHalfHeight,
		{&Character, &Anchor, OtherFighter}, Location) && Character.TeleportTo(Location, (Origin - Location).Rotation());
}

enum class EStage : uint8
{
	Menu, Exploration, AwaitWait, ObserveWait, BindEncounter, VerifyBasic, VerifyBurst,
	Result, Travel, SettleFinalHit, Cleanup
};

bool ExitWithFailure(int32 Round, EStage Stage, const TCHAR* Detail)
{
	UE_LOG(LogAesirWarden, Error, TEXT("COMPANION_RETRY_SMOKE_FAIL: round=%d stage=%d detail=%s"),
		Round, static_cast<int32>(Stage), Detail);
	FPlatformMisc::RequestExitWithStatus(false, 1);
	return false;
}

class FRun;
TSharedPtr<FRun> ActiveRun;

class FRun final : public TSharedFromThis<FRun>
{
public:
	explicit FRun(UWorld* InitialWorld)
		: GameInstance(InitialWorld->GetGameInstance()), World(InitialWorld),
		  StartedAt(FPlatformTime::Seconds()), StageStartedAt(StartedAt)
	{
	}

	void Begin()
	{
		Combat = GameInstance->GetSubsystem<UCompanionCombatSubsystem>();
		if (!Combat.IsValid())
		{
			Finish(TEXT("Missing companion combat subsystem."));
			return;
		}
		BindingHandle = Combat->OnEncounterBindingChanged.AddSP(AsShared(), &FRun::OnEncounterBindingChanged);
		WorldInitializationHandle = FWorldDelegates::OnPostWorldInitialization.AddSP(AsShared(), &FRun::OnWorldInitialized);
		UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_BEGIN"));
		// Results pause gameplay and OpenLevel replaces the world in the same game instance.
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(AsShared(), &FRun::Tick));
	}

private:
	bool IsRetry() const { return Round == 1 || Round == 2; }
	double StageElapsed() const { return FPlatformTime::Seconds() - StageStartedAt; }

	void SetStage(EStage NextStage)
	{
		Stage = NextStage;
		StageStartedAt = FPlatformTime::Seconds();
	}

	bool Finish(const TCHAR* Error = nullptr)
	{
		FWorldDelegates::OnPostWorldInitialization.Remove(WorldInitializationHandle);
		if (Combat.IsValid()) { Combat->OnEncounterBindingChanged.Remove(BindingHandle); }
		ActiveRun.Reset();
		if (Error) { return ExitWithFailure(Round, Stage, Error); }

		UE_LOG(LogAesirWarden, Display,
			TEXT("COMPANION_RETRY_SMOKE_PASS: retries=2 returned_to_menu=true restarted=true unique_encounters=%d basic_hits=%d burst_hits=%d stale_state_leaks=%d pending_receipts=%d"),
			Encounters.Num(), BasicHits, BurstHits, StaleStateLeaks, PendingReceipts);
		FPlatformMisc::RequestExitWithStatus(false, 0);
		return false;
	}

	bool FailStale(const TCHAR* Detail)
	{
		++StaleStateLeaks;
		return Finish(Detail);
	}

	void OnWorldInitialized(UWorld* NewWorld, const UWorld::InitializationValues)
	{
		if (Stage == EStage::Travel && NewWorld != World.Get() && NewWorld->GetGameInstance() == GameInstance.Get())
		{
			InitializedWorld = NewWorld;
		}
	}

	void OnEncounterBindingChanged(const CompanionScoped::FBinding& Binding)
	{
		if (Binding.EncounterId.IsEmpty())
		{
			if (Stage == EStage::Cleanup && !CurrentEncounter.IsEmpty()) { bFinalEncounterClosed = true; }
			return;
		}
		if (Stage != EStage::BindEncounter || !CurrentEncounter.IsEmpty() || Binding.CompanionId != AliceId ||
			Encounters.Contains(Binding.EncounterId))
		{
			bUnexpectedBinding = true;
			return;
		}
		CurrentEncounter = Binding.EncounterId;
		Encounters.Add(CurrentEncounter);
	}

	bool HasOldResult(AAesirCombatPrototypePlayerController& Controller) const
	{
		TArray<UUserWidget*> Results;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), Results, UAesirCombatResultWidget::StaticClass(), true);
		return Controller.GetCombatResultWidget() || !Results.IsEmpty() ||
			(RetiredResult.IsValid() && RetiredResult->IsInViewport());
	}

	bool AwaitMenu(AAesirCombatPrototypePlayerController& Controller)
	{
		const EAesirLevelFlowState Phase = Director->GetFlowState();
		if (Phase == EAesirLevelFlowState::Uninitialized) { return true; }
		if (Phase != EAesirLevelFlowState::MainMenu)
		{
			return Finish(TEXT("Expected the campfire menu before pressing Start."));
		}
		TArray<UUserWidget*> Menus;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), Menus, UAesirMainMenuWidget::StaticClass(), true);
		auto* Start = Menus.Num() == 1 ? Cast<UButton>(Menus[0]->GetWidgetFromName(TEXT("Btn_Start"))) : nullptr;
		if (!Start || !Start->GetIsEnabled() || !Start->IsVisible() || !Start->HasUserFocus(&Controller)) { return true; }

		const auto* Campfire = Cast<AAesirCampfireStart>(Director.Get());
		const AActor* Camera = Campfire && Campfire->MenuCameraChild ? Campfire->MenuCameraChild->GetChildActor() : nullptr;
		if (!Camera || Controller.GetViewTarget() != Camera || !Controller.bShowMouseCursor ||
			!Controller.IsMoveInputIgnored() || !Controller.IsLookInputIgnored() || Controller.IsCompanionChatOpen())
		{
			return FailStale(TEXT("The campfire menu did not own the camera and input."));
		}
		UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_MENU: round=%d start_focused=true"), Round);
		Start->OnClicked.Broadcast();
		SetStage(EStage::Exploration);
		return true;
	}

	bool CheckRetryPresentation(EAesirLevelFlowState Phase)
	{
		TArray<UUserWidget*> Menus;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), Menus, UAesirMainMenuWidget::StaticClass(), true);
		if (Phase == EAesirLevelFlowState::MainMenu || Phase == EAesirLevelFlowState::OpeningCinematic || !Menus.IsEmpty())
		{
			return FailStale(TEXT("Retry displayed the main menu or opening instead of entering exploration directly."));
		}
		return true;
	}

	bool AwaitExploration(AAesirCombatPrototypePlayerController& Controller, UCompanionChatSubsystem& Chat,
		UCompanionRecoverySubsystem& Recovery, ACharacter& Player, AActor& Boss,
		const AAesirCompanionAIController& AliceAI, const UAesirCompanionCombatComponent& AliceCombat)
	{
		const TMap<FString, FString> States = AliceCombat.GetAbilityStates();
		const FString Basic = States.FindRef(BasicAbility);
		const FString Burst = States.FindRef(BurstAbility);
		if (Controller.IsCompanionChatOpen() || Combat->IsEncounterActive() || Chat.IsCombatHandoffActive() ||
			AliceAI.IsWaitingForPlayerCommand() || AliceAI.IsFollowingPlayerCommand() ||
			!AliceAI.GetActiveExplorationDirectiveId().IsEmpty() || !IsIdle(AliceCombat) || AliceCombat.GetCombatTarget() ||
			Basic == TEXT("cooldown") || Basic == TEXT("blocked") || Burst == TEXT("cooldown") || Burst == TEXT("blocked"))
		{
			return FailStale(TEXT("Fresh exploration retained chat, an AI directive, a combat context, or an ability cooldown."));
		}
		if (!AliceCombat.IsBehaviorTreeRoutingEnabled() || Basic != TEXT("ready") || Burst != TEXT("ready")) { return true; }
		if (Controller.bShowMouseCursor || Controller.IsMoveInputIgnored() || Controller.IsLookInputIgnored() ||
			Controller.GetViewTarget() != &Player)
		{
			return FailStale(TEXT("Fresh exploration did not restore the player camera and controls."));
		}
		if (Round == 0) { FreshResource = AliceCombat.GetResourcePercent(); }
		else if (!FMath::IsNearlyEqual(AliceCombat.GetResourcePercent(), FreshResource, 0.5f))
		{
			return FailStale(TEXT("Alice entered exploration with resource spent in an earlier round."));
		}
		if (Round == 3 && Recovery.GetPendingReceiptCount() != 0) { return true; }

		UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_EXPLORATION: round=%d direct_retry=%d bt_routing=true"), Round, IsRetry());
		if (Round != 0) { return BeginEncounter(Player, Boss); }
		if (!Chat.SendChatMessage(TEXT("艾莉，原地等待"))) { return Finish(TEXT("Could not queue Alice's exploration wait command.")); }
		SetStage(EStage::AwaitWait);
		return true;
	}

	bool ObserveWait(ACharacter& Player, AActor& Boss, const AAesirCompanionAIController& AliceAI)
	{
		if (Stage == EStage::AwaitWait)
		{
			if (!AliceAI.IsWaitingForPlayerCommand()) { return true; }
			WaitAnchor = Alice->GetActorLocation();
			if (!PlaceOnNavigation(Player, *Alice.Get(), FVector::ForwardVector, 420.0f, 620.0f))
			{
				return Finish(TEXT("Could not move the player away from Alice on the NavMesh."));
			}
			SetStage(EStage::ObserveWait);
			return true;
		}
		const double Drift = FVector::Dist2D(Alice->GetActorLocation(), WaitAnchor);
		if (!AliceAI.IsWaitingForPlayerCommand() || AliceAI.IsFollowingPlayerCommand() || Drift > 150.0)
		{
			return Finish(TEXT("Alice left her wait state or drifted more than 150 cm."));
		}
		if (StageElapsed() < 2.2) { return true; }
		UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_WAIT_OK: round=%d drift=%.1f"), Round, Drift);
		return BeginEncounter(Player, Boss);
	}

	bool BeginEncounter(ACharacter& Player, AActor& Boss)
	{
		const FVector Forward = Boss.GetActorForwardVector().GetSafeNormal2D();
		if (!PlaceOnNavigation(Player, Boss, Forward, 180.0f, 260.0f, Alice.Get()) ||
			!PlaceOnNavigation(*Alice.Get(), Boss, -Forward, 430.0f, 560.0f, &Player) || !KeepPlayerAlive(&Player))
		{
			return Finish(TEXT("Could not prepare both fighters on the NavMesh near the Boss."));
		}
		SetStage(EStage::BindEncounter);
		if (!Director->BeginBossCombat(&Boss) || Director->GetFlowState() != EAesirLevelFlowState::BossCombat)
		{
			return Finish(TEXT("The director rejected the new Boss encounter."));
		}
		return true;
	}

	bool SendAttack(bool bBurst, UAbilitySystemComponent& BossASC, UCompanionChatSubsystem& Chat,
		const UAesirCompanionCombatComponent& AliceCombat)
	{
		BossHPBeforeAttack = BossASC.GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute());
		ResourceBeforeAttack = AliceCombat.GetResourcePercent();
		ApproachOrigin = Alice->GetActorLocation();
		bObservedApproach = false;
		if (!Chat.SendChatMessage(bBurst ? TEXT("艾莉，爆破") : TEXT("艾莉，普攻")))
		{
			return Finish(TEXT("Could not queue Alice's combat command."));
		}
		SetStage(bBurst ? EStage::VerifyBurst : EStage::VerifyBasic);
		return true;
	}

	bool AwaitEncounter(AActor& Boss, UAbilitySystemComponent& BossASC, UCompanionChatSubsystem& Chat,
		const UCompanionRecoverySubsystem& Recovery, const UAesirCompanionCombatComponent& AliceCombat)
	{
		if (CurrentEncounter.IsEmpty() || !Combat->IsEncounterActive() || !Chat.IsCombatHandoffActive() ||
			AliceCombat.GetCombatTarget() != &Boss || StageElapsed() < 0.8 ||
			(Round == 3 && Recovery.GetPendingReceiptCount() != 0))
		{
			return true;
		}
		const bool bBurst = Round == 2;
		if (!AliceCombat.IsBehaviorTreeRoutingEnabled() ||
			AliceCombat.GetAbilityStates().FindRef(bBurst ? BurstAbility : BasicAbility) != TEXT("ready"))
		{
			return Finish(TEXT("Alice's combat routing or commanded ability was unavailable after binding."));
		}
		UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_ENCOUNTER: round=%d encounter_id=%s"), Round, *CurrentEncounter);
		return SendAttack(bBurst, BossASC, Chat, AliceCombat);
	}

	bool VerifyAttack(AAesirCombatPrototypeGameMode& Mode, AActor& Boss, UAbilitySystemComponent& BossASC,
		UCompanionChatSubsystem& Chat, const UAesirCompanionCombatComponent& AliceCombat)
	{
		const bool bBurst = Stage == EStage::VerifyBurst;
		const float ExpectedDamage = bBurst ? 35.0f : 12.0f;
		const FGameplayAttribute HealthAttribute = UAesirAttributeSet::GetHealthAttribute();
		const float Damage = BossHPBeforeAttack - BossASC.GetNumericAttribute(HealthAttribute);
		if (Round == 0 && !bBurst) { bObservedApproach |= AliceCombat.IsApproachingTarget(); }
		if (Damage < ExpectedDamage - 0.5f || !IsIdle(AliceCombat)) { return true; }
		if (!FMath::IsNearlyEqual(Damage, ExpectedDamage, 0.5f))
		{
			return Finish(TEXT("Alice's attack dealt an unexpected amount of Boss damage."));
		}

		if (bBurst)
		{
			const float Spent = ResourceBeforeAttack - AliceCombat.GetResourcePercent();
			if (Spent < 19.0f) { return Finish(TEXT("Alice's burst spent less than 19 resource points.")); }
			++BurstHits;
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_BURST_OK: round=%d damage=%.1f resource_spent=%.1f"), Round, Damage, Spent);
		}
		else
		{
			const double Approach = FVector::Dist2D(Alice->GetActorLocation(), ApproachOrigin);
			if (Round == 0 && (!bObservedApproach || Approach < 50.0))
			{
				return Finish(TEXT("Alice's basic attack did not include a NavMesh approach of at least 50 cm."));
			}
			++BasicHits;
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_BASIC_OK: round=%d damage=%.1f approach_moved=%.1f"), Round, Damage, Approach);
			if (Round == 0) { return SendAttack(true, BossASC, Chat, AliceCombat); }
		}

		if (Round == 3)
		{
			FinalHitWorldTime = World->GetTimeSeconds();
			SetStage(EStage::SettleFinalHit);
			return true;
		}

		// The normal GAS death delegate adjudicates Victory on the following frame.
		BossASC.SetNumericAttributeBase(HealthAttribute, 0.0f);
		const auto* Health = Boss.FindComponentByClass<UAesirHealthComponent>();
		if (!Health || !Health->IsDead() || BossASC.GetNumericAttribute(HealthAttribute) > 0.0f ||
			Mode.GetMatchResult() != EAesirMatchResult::None)
		{
			return Finish(TEXT("Lethal GAS health did not trigger Boss death and deferred match adjudication."));
		}
		SetStage(EStage::Result);
		return true;
	}

	bool AwaitResult(AAesirCombatPrototypeGameMode& Mode, AAesirCombatPrototypePlayerController& Controller)
	{
		if (Mode.GetMatchResult() == EAesirMatchResult::None) { return true; }
		auto* Widget = Controller.GetCombatResultWidget();
		if (Mode.GetMatchResult() != EAesirMatchResult::Victory || Director->GetFlowState() != EAesirLevelFlowState::Results ||
			!Widget || Widget->GetDisplayedResult() != EAesirMatchResult::Victory || Widget->GetOwningPlayer() != &Controller ||
			!Widget->IsInViewport() || !Widget->IsVisible() || Controller.IsCompanionChatOpen())
		{
			return Finish(TEXT("Boss death did not produce the local Victory results screen with chat closed."));
		}
		const bool bRetry = Round < 2;
		auto* Button = Cast<UButton>(Widget->GetWidgetFromName(bRetry ? TEXT("BTN_Restart") : TEXT("BTN_ReturnToMenu")));
		if (!Button || !Button->GetIsEnabled() || !Button->IsVisible())
		{
			return Finish(TEXT("The Victory screen did not expose its travel action."));
		}
		RetiredResult = Widget;
		SetStage(EStage::Travel);
		UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_RETRY_SMOKE_TRAVEL: round=%d action=%s"),
			Round, bRetry ? TEXT("retry") : TEXT("return_to_menu"));
		Button->OnClicked.Broadcast();
		return true;
	}

	bool AwaitTravel()
	{
		UWorld* NextWorld = InitializedWorld.Get();
		if (!NextWorld || GameInstance->GetWorld() != NextWorld || !NextWorld->HasBegunPlay()) { return true; }
		if (!IsMain(NextWorld)) { return Finish(TEXT("The Results action did not reload standalone /Game/Main.")); }
		World = NextWorld;
		InitializedWorld.Reset();
		Director.Reset();
		Alice.Reset();
		CurrentEncounter.Reset();
		bSkippedOpening = false;
		++Round;
		SetStage(IsRetry() ? EStage::Exploration : EStage::Menu);
		return true;
	}

	bool AwaitCleanup(UCompanionChatSubsystem& Chat, const UCompanionRecoverySubsystem& Recovery)
	{
		if (Director->GetFlowState() != EAesirLevelFlowState::Exploration)
		{
			return Finish(TEXT("The final encounter did not return to exploration."));
		}
		PendingReceipts = Recovery.GetPendingReceiptCount();
		if (PendingReceipts != 0 || Combat->IsEncounterActive() || Chat.IsCombatHandoffActive() || !bFinalEncounterClosed) { return true; }
		if (Encounters.Num() != 4 || BasicHits != 3 || BurstHits != 2 || StaleStateLeaks != 0)
		{
			return Finish(TEXT("The retry scenario did not verify all four encounters and five hits."));
		}
		Chat.ResetConversation();
		return Finish();
	}

	bool Tick(float)
	{
		const double StageLimit = Stage == EStage::Menu || Stage == EStage::Exploration || Stage == EStage::Travel ? 45.0 : 18.0;
		if (FPlatformTime::Seconds() - StartedAt > 180.0 || StageElapsed() > StageLimit)
		{
			return Finish(TEXT("Timed out waiting for the current flow, command, encounter, or receipt to settle."));
		}
		if (!GameInstance.IsValid() || !Combat.IsValid()) { return Finish(TEXT("Lost the game instance or companion combat subsystem.")); }
		if (bUnexpectedBinding) { return FailStale(TEXT("Received a reused or out-of-round companion combat binding.")); }
		if (Stage == EStage::Travel) { return AwaitTravel(); }
		if (!IsMain(World.Get()) || GameInstance->GetWorld() != World.Get())
		{
			return Finish(TEXT("The standalone Main world changed without a Results action."));
		}

		auto* Mode = World->GetAuthGameMode<AAesirCombatPrototypeGameMode>();
		auto* Controller = Cast<AAesirCombatPrototypePlayerController>(World->GetFirstPlayerController());
		auto* Chat = GameInstance->GetSubsystem<UCompanionChatSubsystem>();
		auto* Recovery = GameInstance->GetSubsystem<UCompanionRecoverySubsystem>();
		if (!Chat || !Recovery) { return Finish(TEXT("Missing companion chat or recovery subsystem.")); }
		if (!Mode || !Controller) { return true; }
		if (!Director.IsValid())
		{
			for (TActorIterator<AAesirLevelFlowDirector> It(World.Get()); It; ++It) { Director = *It; break; }
			if (!Director.IsValid()) { return true; }
		}
		if (Stage == EStage::Result) { return AwaitResult(*Mode, *Controller); }
		if (Mode->GetMatchResult() != EAesirMatchResult::None ||
			((Stage == EStage::Menu || Stage == EStage::Exploration) && HasOldResult(*Controller)))
		{
			return FailStale(TEXT("The active round inherited a match result or Results widget."));
		}
		if (Stage == EStage::Menu) { return AwaitMenu(*Controller); }
		if (Stage == EStage::Cleanup) { return AwaitCleanup(*Chat, *Recovery); }

		const EAesirLevelFlowState Phase = Director->GetFlowState();
		if (Stage == EStage::Exploration)
		{
			if (IsRetry() && !CheckRetryPresentation(Phase)) { return false; }
			if (!IsRetry() && Phase == EAesirLevelFlowState::OpeningCinematic && !bSkippedOpening)
			{
				bSkippedOpening = Director->SkipOpeningCinematic();
				return true;
			}
			if (Phase != EAesirLevelFlowState::Exploration) { return true; }
			if (!IsRetry() && !bSkippedOpening) { return Finish(TEXT("Start did not exercise the opening skip path.")); }
		}

		if (!Alice.IsValid())
		{
			for (TActorIterator<AAesirCompanionCharacter> It(World.Get()); It; ++It)
			{
				if (It->GetCompanionId() == FName(AliceId)) { Alice = *It; break; }
			}
		}
		auto* Player = Cast<ACharacter>(Controller->GetPawn());
		auto* Boss = Mode->GetMatchBoss();
		auto* BossASC = GetHealthAbilitySystem(Boss);
		auto* AliceAI = Alice.IsValid() ? Cast<AAesirCompanionAIController>(Alice->GetController()) : nullptr;
		auto* AliceCombat = Alice.IsValid() ? Alice->GetCompanionCombatComponent() : nullptr;
		if (!Player || !IsValid(Boss) || !BossASC || !AliceAI || !AliceCombat) { return true; }
		if (Stage == EStage::Exploration)
		{
			return AwaitExploration(*Controller, *Chat, *Recovery, *Player, *Boss, *AliceAI, *AliceCombat);
		}
		if (Stage == EStage::AwaitWait || Stage == EStage::ObserveWait)
		{
			if (Phase != EAesirLevelFlowState::Exploration) { return Finish(TEXT("Exploration ended during the wait check.")); }
			return ObserveWait(*Player, *Boss, *AliceAI);
		}

		if (Phase != EAesirLevelFlowState::BossCombat || !KeepPlayerAlive(Player))
		{
			return Finish(TEXT("The player or live Boss encounter was lost during Alice's attacks."));
		}
		if (Stage == EStage::BindEncounter) { return AwaitEncounter(*Boss, *BossASC, *Chat, *Recovery, *AliceCombat); }
		if (Stage == EStage::VerifyBasic || Stage == EStage::VerifyBurst)
		{
			return VerifyAttack(*Mode, *Boss, *BossASC, *Chat, *AliceCombat);
		}
		if (Stage == EStage::SettleFinalHit)
		{
			// Let the match mode's 0.2 s monitor record the latest Boss HP while still in combat.
			if (World->GetTimeSeconds() - FinalHitWorldTime < 0.25) { return true; }
			SetStage(EStage::Cleanup);
			Director->EndBossCombat(true);
			Combat->EndCombatEncounter();
			return true;
		}
		return Finish(TEXT("Unexpected companion retry stage."));
	}

	TWeakObjectPtr<UGameInstance> GameInstance;
	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<UWorld> InitializedWorld;
	TWeakObjectPtr<UCompanionCombatSubsystem> Combat;
	TWeakObjectPtr<AAesirLevelFlowDirector> Director;
	TWeakObjectPtr<AAesirCompanionCharacter> Alice;
	TWeakObjectPtr<UAesirCombatResultWidget> RetiredResult;
	FDelegateHandle BindingHandle;
	FDelegateHandle WorldInitializationHandle;
	TSet<FString> Encounters;
	FString CurrentEncounter;
	FVector WaitAnchor = FVector::ZeroVector;
	FVector ApproachOrigin = FVector::ZeroVector;
	const double StartedAt;
	double StageStartedAt;
	double FinalHitWorldTime = 0.0;
	float BossHPBeforeAttack = 0.0f;
	float ResourceBeforeAttack = 0.0f;
	float FreshResource = 0.0f;
	int32 Round = 0;
	int32 BasicHits = 0;
	int32 BurstHits = 0;
	int32 StaleStateLeaks = 0;
	int32 PendingReceipts = -1;
	EStage Stage = EStage::Menu;
	bool bSkippedOpening = false;
	bool bUnexpectedBinding = false;
	bool bFinalEncounterClosed = false;
	bool bObservedApproach = false;
};

FAutoConsoleCommandWithWorld RunCommand(
	TEXT("Aesir.Companion.MainRetrySmoke"),
	TEXT("Verify Alice encounters across two Main retries and a return to the campfire menu."),
	FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
	{
		if (GIsEditor || !IsMain(World) || !World->GetGameInstance())
		{
			ExitWithFailure(0, EStage::Menu, TEXT("Run Aesir.Companion.MainRetrySmoke in standalone /Game/Main."));
			return;
		}
		if (!ActiveRun)
		{
			const TSharedRef<FRun> Run = MakeShared<FRun>(World);
			ActiveRun = Run;
			Run->Begin();
		}
	}));
}
}

#endif
