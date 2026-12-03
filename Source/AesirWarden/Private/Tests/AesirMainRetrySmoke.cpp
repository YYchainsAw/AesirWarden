// Copyright (c) 2026 YYchainsAw. All rights reserved.

#if !UE_BUILD_SHIPPING && WITH_DEV_AUTOMATION_TESTS

#include "AesirWarden.h"
#include "Abilities/AesirAttributeSet.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "AI/Boss/AesirBossAIController.h"
#include "AI/Boss/AesirBossPolicyClientComponent.h"
#include "AI/Boss/AesirBossTelemetryComponent.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "BrainComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Characters/Player/AesirPlayerCharacter.h"
#include "Combat/AesirHealthComponent.h"
#include "Components/Button.h"
#include "Components/ChildActorComponent.h"
#include "Containers/Ticker.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/AesirCombatPrototypeGameMode.h"
#include "Framework/AesirCombatPrototypePlayerController.h"
#include "Framework/Flow/AesirCampfireStart.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameplayEffect.h"
#include "GameplayEffectComponents/TargetTagsGameplayEffectComponent.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Services/Boss/AesirBossProcessSubsystem.h"
#include "Tags/AesirGameplayTags.h"
#include "Tests/AesirMainSparringPlayer.h"
#include "Tests/AesirSmokeFrameTimes.h"
#include "UI/AesirCombatHUDWidget.h"
#include "UI/AesirCombatResultWidget.h"
#include "UI/AesirMainMenuWidget.h"
#include "UObject/Package.h"
#include "UnrealClient.h"

namespace AesirMainRetrySmoke
{
struct FSparRound
{
	FString Profile;
	int32 Seed;
};

bool ParseSparSequence(TArray<FSparRound>& Rounds)
{
	FString RawSequence;
	if (!FParse::Value(FCommandLine::Get(), TEXT("AesirSparSequence="), RawSequence, false))
		return false;

	TArray<FString> Entries;
	RawSequence.ParseIntoArray(Entries, TEXT(","), false);
	if (Entries.Num() < 2 || Entries.Num() > 12)
		return false;

	for (const FString& Entry : Entries)
	{
		FString Profile, SeedText;
		if (!Entry.Split(TEXT(":"), &Profile, &SeedText) || !AesirMainSparring::IsProfile(Profile))
			return false;

		const TCHAR* SeedStart = *SeedText;
		TCHAR* SeedEnd = nullptr;
		const int64 Seed = FCString::Strtoi64(SeedStart, &SeedEnd, 10);
		if (SeedEnd == SeedStart || *SeedEnd != 0 || Seed < MIN_int32 || Seed > MAX_int32)
			return false;

		Rounds.Add(FSparRound{ MoveTemp(Profile), static_cast<int32>(Seed) });
	}
	return true;
}

class FRun final : public TSharedFromThis<FRun>
{
public:
	FRun(UWorld* InitialWorld, bool bInAdaptation, TArray<FSparRound> InSparRounds)
		: GameInstance(InitialWorld->GetGameInstance()), World(InitialWorld), StartedAt(FPlatformTime::Seconds()),
		  SparRounds(MoveTemp(InSparRounds)), RoundStartedAt(StartedAt),
		  bSparUsesBehaviorTree(HasBehaviorTreeOverride()), bAdaptation(bInAdaptation)
	{
	}

	void Begin()
	{
		ScreenshotDirectory = FPaths::ConvertRelativePathToFull(
			FPaths::ProjectSavedDir() / TEXT("Verification/Retry") / FGuid::NewGuid().ToString(EGuidFormats::Digits));
		IFileManager::Get().MakeDirectory(*ScreenshotDirectory, true);
		CleanupHandle = FWorldDelegates::OnWorldCleanup.AddSP(AsShared(), &FRun::OnWorldCleanup);
		if (IsSparSequence())
		{
			UE_LOG(LogAesirWarden, Display, TEXT("MATCH_SPAR_SEQUENCE_BEGIN: planned=%d round_limit_seconds=180"), SparRounds.Num());
		}
		else
		{
			UE_LOG(LogAesirWarden, Display, TEXT("MATCH_RETRY_SMOKE_BEGIN: %s"),
				bAdaptation ? TEXT("Main, guard-profile adaptation across retry") : TEXT("Main, two retries and one return to menu"));
		}
		// The core ticker stays alive while the result screen pauses gameplay and
		// when OpenLevel replaces the world in the same game instance.
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(AsShared(), &FRun::Tick));
	}

private:
	enum class EStage : uint8 { Menu, Exploration, BossCombat, Result, Travel };
	static constexpr double SparRoundLimitSeconds = 180.0;

	bool IsSparSequence() const { return !SparRounds.IsEmpty(); }

	static bool IsMain(const UWorld* InWorld)
	{
		return InWorld && InWorld->WorldType == EWorldType::Game &&
			InWorld->GetOutermost()->GetName() == TEXT("/Game/Main");
	}

	static FString GetBossPolicyOverride()
	{
		FString PolicyOverride;
		FParse::Value(FCommandLine::Get(), TEXT("AesirBossPolicy="), PolicyOverride);
		PolicyOverride.TrimStartAndEndInline();
		return PolicyOverride;
	}

	static bool ExpectsRLPolicy()
	{
		const FString PolicyOverride = GetBossPolicyOverride();
		return PolicyOverride.Equals(TEXT("RL"), ESearchCase::IgnoreCase) ||
			PolicyOverride.Equals(TEXT("ReinforcementLearning"), ESearchCase::IgnoreCase);
	}

	static bool HasBehaviorTreeOverride()
	{
		const FString PolicyOverride = GetBossPolicyOverride();
		return PolicyOverride.Equals(TEXT("BT"), ESearchCase::IgnoreCase) ||
			PolicyOverride.Equals(TEXT("BehaviorTree"), ESearchCase::IgnoreCase);
	}

	void ReportCombatPerformance()
	{
		const auto Perf = CombatFrameTimes.Summarize();
		UE_LOG(LogAesirWarden, Display,
			TEXT("MATCH_RETRY_SMOKE_PERF: round=%d frames=%d avg_fps=%.1f avg_frame_ms=%.2f p95_frame_ms=%.2f max_frame_ms=%.2f"),
			Round, Perf.Frames, Perf.AverageFps, Perf.AverageMs, Perf.P95Ms, Perf.MaxMs);
	}

	void ReportEpisode(const FAesirBossEpisodeSummary& Summary) const
	{
		UE_LOG(LogAesirWarden, Display, TEXT("MATCH_RETRY_SMOKE_EPISODE: round=%d episode=%s policy=%s style=%s"),
			Round, *Summary.EpisodeId, *Summary.PolicyIdentifier, *Summary.StyleId);
	}

	static UAbilitySystemComponent* AbilitySystem(AActor* Actor)
	{
		return UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Actor);
	}

	static bool HasFreshHealth(const AActor* Actor, const UAbilitySystemComponent* ASC)
	{
		const auto* Health = Actor ? Actor->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		return Health && ASC && !Health->IsDead() && !Health->IsInvulnerable() &&
			FMath::IsNearlyEqual(Health->GetCurrentHealth(), Health->GetMaxHealth()) &&
			FMath::IsNearlyEqual(ASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()),
				ASC->GetNumericAttribute(UAesirAttributeSet::GetMaxHealthAttribute())) &&
			!ASC->HasMatchingGameplayTag(AesirGameplayTags::State_Dead);
	}

	bool Finish(const TCHAR* Error = nullptr)
	{
		SparringPlayer.ReleaseGuard();
		FWorldDelegates::OnWorldCleanup.Remove(CleanupHandle);
		if (Mode.IsValid())
		{
			Mode->OnMatchFinished.Remove(MatchFinishedHandle);
		}
		if (Error)
		{
			UE_LOG(LogAesirWarden, Error, TEXT("MATCH_RETRY_SMOKE_FAIL: round=%d stage=%d detail=%s"),
				Round, static_cast<int32>(Stage), Error);
		}
		else if (IsSparSequence())
		{
			UE_LOG(LogAesirWarden, Display,
				TEXT("MATCH_SPAR_SEQUENCE_END: status=%s attempted=%d terminal=%d"),
				bSparCensored ? TEXT("censored") : TEXT("complete"), TerminalSparRounds + (bSparCensored ? 1 : 0),
				TerminalSparRounds);
		}
		else
		{
			UE_LOG(LogAesirWarden, Display,
				TEXT("MATCH_RETRY_SMOKE_PASS: retries=%d returned_to_menu=%s restarted=%s defeats=%d unique_episodes=%d retired_worlds_checked=%d stale_delegates_replayed=%d adaptation=%s"),
				bAdaptation ? 1 : 2, bAdaptation ? TEXT("false") : TEXT("true"), bAdaptation ? TEXT("false") : TEXT("true"),
				Defeats, Episodes.Num(), RetiredWorldsChecked, StaleDelegatesReplayed, bAdaptation ? TEXT("true") : TEXT("false"));
		}
		FPlatformMisc::RequestExitWithStatus(false, Error ? 1 : 0);
		return false;
	}

	void OnMatchFinished(EAesirMatchResult Result)
	{
		++ResultEvents;
		EventResult = Result;
	}

	void OnWorldCleanup(UWorld* RetiringWorld, bool, bool)
	{
		if (Stage != EStage::Travel || RetiringWorld != World.Get())
		{
			return;
		}
		const auto* OldMode = RetiredMode.Get(true);
		const auto* OldPlayer = RetiredPlayerHealth.Get(true);
		const auto* OldBoss = RetiredBossHealth.Get(true);
		const bool bPlayerBound = OldMode && OldPlayer && OldPlayer->OnDeath.Contains(OldMode, TEXT("HandlePlayerDeath"));
		const bool bBossBound = OldMode && OldBoss && OldBoss->OnDeath.Contains(OldMode, TEXT("HandleEnemyDeath"));
		bRetiredWorldStillBound |= bPlayerBound || bBossBound;
		if (LastRetiredRound != Round)
		{
			LastRetiredRound = Round;
			++RetiredWorldsChecked;
		}
		UE_LOG(LogAesirWarden, Display, TEXT("MATCH_RETRY_SMOKE_CLEANUP: round=%d count=%d player_bound=%d boss_bound=%d"),
			Round, RetiredWorldsChecked, bPlayerBound, bBossBound);
	}

	bool CaptureCheckpoint(const TCHAR* Name)
	{
		const FString Filename = ScreenshotDirectory / (FString(Name) + TEXT(".png"));
		if (IFileManager::Get().FileSize(*Filename) > 0)
		{
			UE_LOG(LogAesirWarden, Display, TEXT("MATCH_RETRY_SMOKE_SCREENSHOT: %s"), *Filename);
			return true;
		}
		if (PendingScreenshot != Filename)
		{
			PendingScreenshot = Filename;
			FScreenshotRequest::RequestScreenshot(Filename, true, false);
		}
		return false;
	}

	bool HasOldResult(AAesirCombatPrototypePlayerController* Controller) const
	{
		TArray<UUserWidget*> Results;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), Results, UAesirCombatResultWidget::StaticClass(), true);
		return Controller->GetCombatResultWidget() || Results.Num() != 0;
	}

	bool AwaitMenu(AAesirCombatPrototypePlayerController* Controller)
	{
		const EAesirLevelFlowState Phase = Director->GetFlowState();
		if (Phase == EAesirLevelFlowState::Uninitialized) return true;
		if (Phase != EAesirLevelFlowState::MainMenu)
		{
			return Finish(TEXT("A round entered gameplay before the start button was pressed."));
		}

		TArray<UUserWidget*> Menus;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), Menus, UAesirMainMenuWidget::StaticClass(), true);
		auto* Start = Menus.Num() == 1 ? Cast<UButton>(Menus[0]->GetWidgetFromName(TEXT("Btn_Start"))) : nullptr;
		if (!Start || !Start->GetIsEnabled() || !Start->IsVisible() || !Start->HasUserFocus(Controller)) return true;

		const auto* Campfire = Cast<AAesirCampfireStart>(Director.Get());
		const AActor* Camera = Campfire && Campfire->MenuCameraChild ? Campfire->MenuCameraChild->GetChildActor() : nullptr;
		if (!Camera || Controller->GetViewTarget() != Camera || !Controller->bShowMouseCursor ||
			!Controller->IsMoveInputIgnored() || !Controller->IsLookInputIgnored() ||
			Mode->GetMatchResult() != EAesirMatchResult::None || HasOldResult(Controller))
		{
			return Finish(TEXT("The campfire menu did not reclaim camera, focus and input from the previous game."));
		}
		if (!IsSparSequence() && Round == 3 && !CaptureCheckpoint(TEXT("ReturnToMenu"))) return true;

		if (ExpectsRLPolicy())
		{
			const auto* Host = GameInstance->GetSubsystem<UAesirBossProcessSubsystem>();
			if (Host && Host->IsEnabled() && !Host->IsReady())
			{
				if (Host->GetState() == EAesirBossProcessState::Starting) return true;
				const FString Error = TEXT("Managed Boss service is unavailable: ") + Host->GetFailureReason();
				return Finish(*Error);
			}
		}

		UE_LOG(LogAesirWarden, Display, TEXT("MATCH_RETRY_SMOKE_MENU: round=%d start_focused=true camera=%s"),
			Round, *Camera->GetName());
		Start->OnClicked.Broadcast();
		Stage = EStage::Exploration;
		return true;
	}

	bool AwaitExploration(AAesirCombatPrototypePlayerController* Controller)
	{
		const EAesirLevelFlowState Phase = Director->GetFlowState();
		const bool bIsRetry = IsSparSequence() ? Round > 0 : Round == 1 || Round == 2;
		if (bIsRetry && (Phase == EAesirLevelFlowState::MainMenu || Phase == EAesirLevelFlowState::OpeningCinematic))
		{
			return Finish(TEXT("Retry exposed a menu or opening cinematic instead of proceeding directly to exploration."));
		}
		if (!bIsRetry && Phase == EAesirLevelFlowState::OpeningCinematic && !bSkippedOpening)
		{
			bSkippedOpening = Director->SkipOpeningCinematic();
		}
		if (Phase != EAesirLevelFlowState::Exploration) return true;

		auto* Player = Cast<ACharacter>(Controller->GetPawn());
		auto* Boss = Cast<APawn>(Mode->GetMatchBoss());
		auto* BossController = Boss ? Cast<AAesirBossAIController>(Boss->GetController()) : nullptr;
		if (!Player || !BossController) return true;
		if (Boss == RetiredBoss.Get())
		{
			return Finish(TEXT("Exploration retained the previous round's Boss actor."));
		}
		auto* PlayerASC = AbilitySystem(Player);
		auto* BossASC = AbilitySystem(Boss);
		auto* Telemetry = BossController->GetBossTelemetryComponent();
		auto* Brain = BossController->GetBrainComponent();
		const auto* PolicyClient = BossController->GetBossPolicyClientComponent();
		if (!HasFreshHealth(Player, PlayerASC) || !HasFreshHealth(Boss, BossASC) ||
			PlayerASC->HasMatchingGameplayTag(CooldownTag) || Player->GetCharacterMovement()->MovementMode == MOVE_None ||
			HasOldResult(Controller) || Controller->IsCompanionChatOpen() ||
			Controller->IsMoveInputIgnored() || Controller->IsLookInputIgnored() ||
			Controller->bShowMouseCursor || Controller->GetViewTarget() != Player ||
			Mode->GetMatchResult() != EAesirMatchResult::None || ResultEvents != 0)
		{
			return Finish(TEXT("Fresh exploration retained combat state, a cooldown, result UI, or locked player controls."));
		}
		if (!Telemetry || Telemetry->IsEpisodeActive() || (Brain && Brain->IsRunning()) ||
			(PolicyClient && PolicyClient->IsRunning()))
		{
			return Finish(TEXT("Boss AI or an Episode started before the new encounter."));
		}
		TArray<UUserWidget*> HUD;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), HUD, UAesirCombatHUDWidget::StaticClass(), true);
		if (HUD.Num() != 1 || !HUD[0]->IsVisible() || HUD[0]->GetOwningPlayer() != Controller)
		{
			return Finish(TEXT("Exploration did not restore the player's combat HUD."));
		}

		const FVector PlayerLocation = Player->GetActorLocation();
		if (Round == 0)
		{
			FirstCampfireSpawn = PlayerLocation;
		}
		else if (FVector::Dist2D(PlayerLocation, FirstCampfireSpawn) > 150.0 ||
			FMath::Abs(PlayerLocation.Z - FirstCampfireSpawn.Z) > 300.0)
		{
			return Finish(TEXT("The new player did not start at the original campfire."));
		}
		if (bIsRetry)
		{
			if (const auto* Camera = Controller->PlayerCameraManager.Get(); Camera && Camera->bEnableFading)
			{
				return true;
			}
			if (!CaptureCheckpoint(*FString::Printf(TEXT("Retry%d"), Round))) return true;
		}

		UE_LOG(LogAesirWarden, Display,
			TEXT("MATCH_RETRY_SMOKE_FRESH: round=%d spawn=%s player_hp=%.1f boss_hp=%.1f old_cooldowns=0 old_results=0"),
			Round, *PlayerLocation.ToCompactString(),
			PlayerASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()),
			BossASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()));
		if (IsSparSequence())
		{
			auto* SparPlayer = Cast<AAesirPlayerCharacter>(Player);
			const auto* BossCharacter = Cast<ACharacter>(Boss);
			float PlacementDistance = 0.0f;
			if (!SparPlayer || !BossCharacter || !AesirMainSparring::PlacePlayer(SparPlayer, BossCharacter, PlacementDistance))
				return Finish(TEXT("Collision prevented sparring test placement."));

			Controller->SetControlRotation((-Boss->GetActorForwardVector().GetSafeNormal2D()).Rotation());
			const FGameplayAttribute HealthAttribute = UAesirAttributeSet::GetHealthAttribute();
			const float PlayerHP = PlayerASC->GetNumericAttribute(HealthAttribute);
			const float BossHP = BossASC->GetNumericAttribute(HealthAttribute);
			if (!FMath::IsNearlyEqual(PlayerHP, 150.0f) || !FMath::IsNearlyEqual(BossHP, 500.0f))
				return Finish(TEXT("Sparring requires the expected fresh 150 HP player and 500 HP Boss."));

			SparStartedAt = FPlatformTime::Seconds();
			LastSparProgressAt = SparStartedAt;
			const FSparRound& Spec = SparRounds[Round];
			SparringPlayer.Begin(Spec.Profile, Spec.Seed, SparStartedAt);
			UE_LOG(LogAesirWarden, Display,
				TEXT("MATCH_SPAR_SEQUENCE_SETUP: round=%d profile=%s seed=%d player=%s boss=%s distance=%.1f player_hp=%.1f boss_hp=%.1f"),
				Round, *Spec.Profile, Spec.Seed, *Player->GetActorLocation().ToCompactString(),
				*Boss->GetActorLocation().ToCompactString(), PlacementDistance, PlayerHP, BossHP);
		}
		if (!Director->BeginBossCombat(Boss) || Director->GetFlowState() != EAesirLevelFlowState::BossCombat ||
			Director->BeginBossCombat(Boss))
		{
			return Finish(TEXT("The Boss encounter could not be entered exactly once."));
		}
		CombatFrameTimes.Reset();
		CombatFrameTimes.Add(FApp::GetDeltaTime());
		CurrentBoss = Boss;
		CurrentBossController = BossController;
		if (IsSparSequence())
		{
			const auto Summary = Telemetry->GetEpisodeSummary();
			const EAesirBossPolicySource ExpectedPolicy = bSparUsesBehaviorTree
				? EAesirBossPolicySource::BehaviorTree : EAesirBossPolicySource::ReinforcementLearning;
			if (!Telemetry->IsEpisodeActive() || Summary.EpisodeId.IsEmpty() || Episodes.Contains(Summary.EpisodeId) ||
				Summary.PolicySource != ExpectedPolicy)
			{
				return Finish(bSparUsesBehaviorTree ? TEXT("Spar sequence needs a fresh BT episode on encounter entry.")
					: TEXT("Spar sequence needs a fresh RL episode on encounter entry."));
			}
			CurrentEpisode = Summary.EpisodeId;
			Episodes.Add(CurrentEpisode);
			UE_LOG(LogAesirWarden, Display, TEXT("MATCH_SPAR_SEQUENCE_START: round=%d episode=%s"),
				Round, *CurrentEpisode);
		}
		RlPolicyWaitStartedAt = 0.0;
		Stage = EStage::BossCombat;
		return true;
	}

	void ReportSparRound(const FAesirBossEpisodeSummary& Summary, const TCHAR* Status) const
	{
		const FSparRound& Spec = SparRounds[Round];
		UE_LOG(LogAesirWarden, Display,
			TEXT("MATCH_SPAR_SEQUENCE_ROUND: round=%d profile=%s seed=%d episode=%s initial_episode=%s status=%s result=%s duration_seconds=%.3f elapsed_seconds=%.3f policy_source=%s policy=%s style=%s requested_style=%s reason=%s player_attacks=%d player_guards=%d player_evades=%d"),
			Round, *Spec.Profile, Spec.Seed, *Summary.EpisodeId, *CurrentEpisode, Status,
			*StaticEnum<EAesirBossEpisodeResult>()->GetNameStringByValue(static_cast<int64>(Summary.Result)),
			Summary.DurationSeconds, FPlatformTime::Seconds() - SparStartedAt,
			*StaticEnum<EAesirBossPolicySource>()->GetNameStringByValue(static_cast<int64>(Summary.PolicySource)),
			Summary.PolicyIdentifier.IsEmpty() ? TEXT("none") : *Summary.PolicyIdentifier,
			Summary.StyleId.IsEmpty() ? TEXT("none") : *Summary.StyleId,
			Summary.RequestedStyleId.IsEmpty() ? TEXT("none") : *Summary.RequestedStyleId,
			Summary.StyleSelectionReason.IsEmpty() ? TEXT("none") : *Summary.StyleSelectionReason,
			SparringPlayer.GetAttacks(), SparringPlayer.GetGuards(), SparringPlayer.GetEvades());
	}

	bool ObserveSparCombat(AAesirCombatPrototypePlayerController* Controller)
	{
		if (Mode->GetMatchResult() != EAesirMatchResult::None)
		{
			SparringPlayer.ReleaseGuard();
			Stage = EStage::Result;
			return AwaitResult(Controller);
		}

		auto* BossController = CurrentBossController.Get();
		const auto* Telemetry = BossController ? BossController->GetBossTelemetryComponent() : nullptr;
		const auto* PolicyClient = BossController ? BossController->GetBossPolicyClientComponent() : nullptr;
		const auto* Brain = BossController ? BossController->GetBrainComponent() : nullptr;
		const APawn* Player = Controller->GetPawn();
		const APawn* Boss = CurrentBoss.Get();
		const auto* PlayerHealth = Player ? Player->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		const auto* BossHealth = Boss ? Boss->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		if (!Telemetry || !Telemetry->IsEpisodeActive() || !PolicyClient || !PlayerHealth || !BossHealth ||
			Director->GetFlowState() != EAesirLevelFlowState::BossCombat)
		{
			return Finish(TEXT("The spar round lost a fighter, telemetry, or the live combat phase."));
		}
		const auto Summary = Telemetry->GetEpisodeSummary();
		const bool bRL = Summary.PolicySource == EAesirBossPolicySource::ReinforcementLearning &&
			Summary.EpisodeId == CurrentEpisode && PolicyClient->IsRunning();
		const bool bFallback = Summary.PolicySource == EAesirBossPolicySource::Fallback &&
			Summary.EpisodeId != CurrentEpisode && Summary.PolicyIdentifier == TEXT("bt_baseline_v1") &&
			!PolicyClient->IsRunning() && Brain && Brain->IsRunning();
		const bool bBT = Summary.PolicySource == EAesirBossPolicySource::BehaviorTree &&
			Summary.EpisodeId == CurrentEpisode && !PolicyClient->IsRunning() && Brain && Brain->IsRunning();
		if (bSparUsesBehaviorTree ? !bBT : (!bRL && !bFallback))
		{
			if (bSparUsesBehaviorTree)
				return Finish(TEXT("The spar round lost its authored Behavior Tree."));
			return Finish(TEXT("The spar round lost its RL policy or valid BT fallback."));
		}

		const double Now = FPlatformTime::Seconds();
		const double Elapsed = Now - SparStartedAt;
		if (Elapsed >= SparRoundLimitSeconds)
		{
			// A lethal GAS effect is resolved on the next frame. Keep a natural result already in flight.
			if ((PlayerHealth->IsDead() || BossHealth->IsDead()) && Elapsed < SparRoundLimitSeconds + 1.0)
				return true;

			SparringPlayer.ReleaseGuard();
			BossController->StopBossForMatchResult(EAesirBossEpisodeResult::Timeout);
			bSparCensored = true;
			ReportSparRound(Telemetry->GetEpisodeSummary(), TEXT("censored"));
			return Finish();
		}

		SparringPlayer.Tick(CurrentBoss.Get(), Controller);
		if (Now - LastSparProgressAt >= 10.0)
		{
			LastSparProgressAt = Now;
			UE_LOG(LogAesirWarden, Display,
				TEXT("MATCH_SPAR_SEQUENCE_PROGRESS: round=%d elapsed=%.1f player_hp=%.1f boss_hp=%.1f distance=%.1f decisions=%d"),
				Round, Elapsed, PlayerHealth->GetCurrentHealth(), BossHealth->GetCurrentHealth(),
				Boss->GetDistanceTo(Player), Summary.DecisionCount);
		}
		return true;
	}

	bool AwaitBossCombat(AAesirCombatPrototypePlayerController* Controller)
	{
		if (IsSparSequence())
			return ObserveSparCombat(Controller);

		auto* BossController = CurrentBossController.Get();
		auto* Telemetry = BossController ? BossController->GetBossTelemetryComponent() : nullptr;
		if (!Telemetry || !Telemetry->IsEpisodeActive()) return true;
		const FAesirBossEpisodeSummary Summary = Telemetry->GetEpisodeSummary();
		const auto* Brain = BossController->GetBrainComponent();
		const auto* PolicyClient = BossController->GetBossPolicyClientComponent();
		if (Summary.Result != EAesirBossEpisodeResult::InProgress || Summary.EpisodeId.IsEmpty() ||
			Mode->GetMatchResult() != EAesirMatchResult::None)
		{
			return Finish(TEXT("Encounter did not start a valid active Boss Episode."));
		}
		if (ExpectsRLPolicy())
		{
			if (!PolicyClient || !PolicyClient->IsRunning() || (Brain && Brain->IsRunning()) ||
				Summary.PolicySource != EAesirBossPolicySource::ReinforcementLearning)
			{
				return Finish(TEXT("Encounter did not start a fresh running RL Boss Episode."));
			}
			if (Summary.PolicyIdentifier.IsEmpty() || Summary.PolicyIdentifier == TEXT("bt_baseline_v1"))
			{
				const double Now = FPlatformTime::Seconds();
				if (RlPolicyWaitStartedAt <= 0.0)
				{
					RlPolicyWaitStartedAt = Now;
				}
				if (Now - RlPolicyWaitStartedAt > 3.0)
				{
					return Finish(TEXT("Timed out waiting for a live RL policy response in the retry round."));
				}
				return true;
			}
		}
		else if (!Brain || !Brain->IsRunning() || Summary.PolicySource != EAesirBossPolicySource::BehaviorTree)
		{
			return Finish(TEXT("Encounter did not start a fresh running Behavior Tree Episode."));
		}
		if (bAdaptation)
		{
			const TCHAR* ExpectedStyle = Round == 0 ? TEXT("balanced") : TEXT("aggressive");
			const TCHAR* ExpectedReason = Round == 0 ? TEXT("insufficient_profile") : TEXT("guard_pressure");
			if (Summary.RequestedStyleId != ExpectedStyle || Summary.StyleId != ExpectedStyle ||
				Summary.StyleSelectionReason != ExpectedReason)
			{
				return Finish(TEXT("Expected balanced on the first fight and aggressive against the recorded guard profile after Retry."));
			}
		}
		if (EpisodeRecordedForRound != Round)
		{
			if (Episodes.Contains(Summary.EpisodeId))
			{
				return Finish(TEXT("Encounter reused an EpisodeId from a previous round."));
			}
			EpisodeRecordedForRound = Round;
			Episodes.Add(Summary.EpisodeId);
			CurrentEpisode = Summary.EpisodeId;
			ReportEpisode(Summary);
		}

		// After Return to Menu, Start must reach a playable fourth encounter.
		if (Round == 3)
		{
			return Defeats == 3 && Episodes.Num() == 4
				? Finish() : Finish(TEXT("Expected three defeats and four unique encounters."));
		}

		APawn* Player = Controller->GetPawn();
		auto* PlayerASC = AbilitySystem(Player);
		auto* BossASC = AbilitySystem(CurrentBoss.Get());
		auto* Health = Player ? Player->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		if (!PlayerASC || !BossASC || !Health || Health->IsDead())
		{
			return Finish(TEXT("The fight needs two live GAS fighters before injecting defeat."));
		}
		if (bAdaptation && Round == 0)
		{
			const double Now = World->GetTimeSeconds();
			if (GuardProfileStartedAt < 0.0)
				GuardProfileStartedAt = Now;
			if (Now - GuardProfileStartedAt < 3.0)
			{
				if (Now >= NextGuardAttemptAt && !PlayerASC->HasMatchingGameplayTag(AesirGameplayTags::State_Blocking))
				{
					const FGameplayTag GuardTag = FGameplayTag::RequestGameplayTag(TEXT("Ability.Player.Guard"), false);
					if (!GuardTag.IsValid())
						return Finish(TEXT("Missing player guard ability tag."));
					PlayerASC->TryActivateAbilitiesByTag(FGameplayTagContainer(GuardTag));
					NextGuardAttemptAt = Now + 0.25;
				}
				return true;
			}
			const FGameplayTag ReleaseTag = FGameplayTag::RequestGameplayTag(TEXT("Event.Player.Guard.Release"), false);
			if (ReleaseTag.IsValid())
				UAbilitySystemBlueprintLibrary::SendGameplayEventToActor(Player, ReleaseTag, FGameplayEventData());
		}

		// Leave persistent per-run state to prove world replacement removes it.
		auto* Cooldown = NewObject<UGameplayEffect>();
		Cooldown->DurationPolicy = EGameplayEffectDurationType::Infinite;
		FInheritedTagContainer GrantedTags;
		GrantedTags.Added.AddTag(CooldownTag);
		Cooldown->AddComponent<UTargetTagsGameplayEffectComponent>().SetAndApplyTargetTagChanges(GrantedTags);
		const FActiveGameplayEffectHandle Handle =
			PlayerASC->ApplyGameplayEffectToSelf(Cooldown, 1.0f, PlayerASC->MakeEffectContext());
		if (!Handle.IsValid() || !PlayerASC->HasMatchingGameplayTag(CooldownTag))
		{
			return Finish(TEXT("GAS refused the persistent cooldown test fixture."));
		}
		const FGameplayAttribute HealthAttribute = UAesirAttributeSet::GetHealthAttribute();
		BossASC->SetNumericAttributeBase(HealthAttribute,
			FMath::Max(1.0f, BossASC->GetNumericAttribute(HealthAttribute) - 25.0f));

		// Force a different defeat location. A reset in place cannot pass the
		// next world's distance check. This is not a traversal test.
		Player->SetActorLocation(FirstCampfireSpawn + FVector(500.0, 0.0, 0.0), false, nullptr, ETeleportType::TeleportPhysics);
		if (FVector::Dist2D(Player->GetActorLocation(), FirstCampfireSpawn) < 300.0)
		{
			return Finish(TEXT("Cannot set a defeat location outside the campfire start area."));
		}

		PlayerASC->SetNumericAttributeBase(HealthAttribute, 0.0f);
		if (!Health->IsDead() || Mode->GetMatchResult() != EAesirMatchResult::None)
		{
			return Finish(TEXT("The lethal GAS change did not reach the death delegate and deferred match adjudication."));
		}
		Stage = EStage::Result;
		return true;
	}

	bool VerifySparResult(AAesirCombatPrototypePlayerController* Controller)
	{
		const EAesirMatchResult Result = Mode->GetMatchResult();
		if (Result == EAesirMatchResult::None)
			return true;

		const auto* BossController = CurrentBossController.Get();
		const auto* Telemetry = BossController ? BossController->GetBossTelemetryComponent() : nullptr;
		auto* Widget = Controller->GetCombatResultWidget();
		auto* Button = Widget ? Cast<UButton>(Widget->GetWidgetFromName(TEXT("BTN_Restart"))) : nullptr;
		if (!Telemetry || Telemetry->IsEpisodeActive() || ResultEvents != 1 || EventResult != Result ||
			Director->GetFlowState() != EAesirLevelFlowState::Results ||
			!Widget || Widget->GetDisplayedResult() != Result || !Widget->IsInViewport() ||
			!Button || !Button->IsVisible() || !Button->GetIsEnabled())
		{
			return Finish(TEXT("The natural spar result did not finalize its episode and show the Retry button."));
		}

		const bool bBossWon = Result == EAesirMatchResult::Defeat;
		const AActor* Loser = bBossWon ? static_cast<AActor*>(Controller->GetPawn()) : CurrentBoss.Get();
		const auto* LoserHealth = Loser ? Loser->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		const auto Summary = Telemetry->GetEpisodeSummary();
		if (!LoserHealth || !LoserHealth->IsDead() ||
			Summary.Result != (bBossWon ? EAesirBossEpisodeResult::BossVictory : EAesirBossEpisodeResult::BossDefeat) ||
			(bBossWon ? Summary.DamageDealt : Summary.DamageReceived) <= 0.0f)
		{
			return Finish(TEXT("The spar terminal result lacks corroborating GAS death and damage telemetry."));
		}

		ReportSparRound(Summary, TEXT("terminal"));
		ReportEpisode(Summary);
		ReportCombatPerformance();
		++TerminalSparRounds;
		if (TerminalSparRounds == SparRounds.Num())
			return Finish();
		return ClickResultButton(Controller, Widget, Button, true);
	}

	bool AwaitResult(AAesirCombatPrototypePlayerController* Controller)
	{
		if (IsSparSequence())
			return VerifySparResult(Controller);

		if (Mode->GetMatchResult() == EAesirMatchResult::None) return true;
		const auto* BossController = CurrentBossController.Get();
		const auto* Telemetry = BossController ? BossController->GetBossTelemetryComponent() : nullptr;
		auto* Widget = Controller->GetCombatResultWidget();
		auto* Button = Widget ? Cast<UButton>(Widget->GetWidgetFromName(Round < 2
			? TEXT("BTN_Restart") : TEXT("BTN_ReturnToMenu"))) : nullptr;
		if (Mode->GetMatchResult() != EAesirMatchResult::Defeat || ResultEvents != 1 ||
			EventResult != EAesirMatchResult::Defeat || Director->GetFlowState() != EAesirLevelFlowState::Results ||
			!Widget || Widget->GetDisplayedResult() != EAesirMatchResult::Defeat || !Widget->IsInViewport() ||
			!Button || !Button->IsVisible() || !Button->GetIsEnabled() || !Telemetry || Telemetry->IsEpisodeActive() ||
			Telemetry->GetEpisodeSummary().EpisodeId != CurrentEpisode ||
			Telemetry->GetEpisodeSummary().Result != EAesirBossEpisodeResult::BossVictory)
		{
			return Finish(TEXT("Defeat did not present exactly one result and finalize the Boss Episode."));
		}
		if (bAdaptation && Round == 0)
		{
			const FAesirBossPlayerProfile Profile = Telemetry->GetEpisodeSummary().PlayerProfile;
			if (Profile.Result != EAesirBossEpisodeResult::BossVictory ||
				Profile.SampleCount < 8 || Profile.GuardFraction < 0.45f)
			{
				UE_LOG(LogAesirWarden, Error, TEXT("Guard profile had %d samples, guard fraction %.3f."),
					Profile.SampleCount, Profile.GuardFraction);
				return Finish(TEXT("The first fight did not record a sufficient guard profile."));
			}
		}
		if (bAdaptation && Round == 1)
		{
			ReportCombatPerformance();
			++Defeats;
			return Defeats == 2 && Episodes.Num() == 2 ? Finish()
				: Finish(TEXT("Expected two terminal fights linked by one Retry."));
		}

		ReportCombatPerformance();
		++Defeats;
		return ClickResultButton(Controller, Widget, Button, Round < 2);
	}

	bool ClickResultButton(AAesirCombatPrototypePlayerController* Controller, UAesirCombatResultWidget* Widget,
		UButton* Button, bool bRetry)
	{
		RetiredMode = Mode;
		RetiredController = Controller;
		RetiredPlayer = Controller->GetPawn();
		RetiredBoss = CurrentBoss;
		RetiredWidget = Widget;
		RetiredPlayerHealth = Controller->GetPawn()->FindComponentByClass<UAesirHealthComponent>();
		RetiredBossHealth = CurrentBoss->FindComponentByClass<UAesirHealthComponent>();

		// Click the actual UMG button wiring. A repeated same-frame request
		// and a competing route must not replace the accepted travel.
		Button->OnClicked.Broadcast();
		Button->OnClicked.Broadcast();
		if (bRetry ? Mode->RequestReturnToMenu() : Mode->RequestRetryMatch())
		{
			return Finish(TEXT("A competing travel action was accepted after the result button click."));
		}
		Stage = EStage::Travel;
		UE_LOG(LogAesirWarden, Display, TEXT("MATCH_RETRY_SMOKE_TRAVEL: round=%d action=%s"),
			Round, bRetry ? TEXT("retry") : TEXT("return_to_menu"));
		return true;
	}

	bool AwaitTravel(UWorld* NextWorld)
	{
		if (!NextWorld || NextWorld == World.Get() || !NextWorld->HasBegunPlay()) return true;
		if (!IsMain(NextWorld))
		{
			return Finish(TEXT("Result action opened a different map instead of reloading Main."));
		}
		if (bRetiredWorldStillBound || RetiredWorldsChecked != Round + 1)
		{
			UE_LOG(LogAesirWarden, Error, TEXT("Retry smoke expected %d cleanup(s), saw %d; death bindings remain: %d."),
				Round + 1, RetiredWorldsChecked, bRetiredWorldStillBound);
			return Finish(TEXT("The retired world did not clear its match death bindings."));
		}
		auto* NextMode = NextWorld->GetAuthGameMode<AAesirCombatPrototypeGameMode>();
		auto* NextController = Cast<AAesirCombatPrototypePlayerController>(NextWorld->GetFirstPlayerController());
		if (!NextMode || !NextController || !NextController->GetPawn()) return true;
		if (NextMode == RetiredMode.Get() || NextController == RetiredController.Get() ||
			NextController->GetPawn() == RetiredPlayer.Get() ||
			(RetiredBoss.IsValid() && NextMode->GetMatchBoss() == RetiredBoss.Get()) ||
			(RetiredWidget.IsValid() && RetiredWidget->IsInViewport()))
		{
			return Finish(TEXT("The old game mode, controller, player, Boss or viewport widget survived reload."));
		}
		const int32 PreviousResultEvents = ResultEvents;
		for (UAesirHealthComponent* Health : {RetiredPlayerHealth.Get(), RetiredBossHealth.Get()})
		{
			// Old UObject instances may legitimately have been collected.
			if (Health && IsValid(Health->GetOwner()))
			{
				Health->OnDeath.Broadcast(nullptr, nullptr);
				++StaleDelegatesReplayed;
			}
		}
		if (NextMode->GetMatchResult() != EAesirMatchResult::None || ResultEvents != PreviousResultEvents)
		{
			return Finish(TEXT("A new world inherited the previous match result."));
		}
		World = NextWorld;
		Mode.Reset();
		Director.Reset();
		CurrentBoss.Reset();
		CurrentBossController.Reset();
		bSkippedOpening = false;
		ResultEvents = 0;
		RlPolicyWaitStartedAt = 0.0;
		EventResult = EAesirMatchResult::None;
		++Round;
		RoundStartedAt = FPlatformTime::Seconds();
		Stage = !IsSparSequence() && Round == 3 ? EStage::Menu : EStage::Exploration;
		return true;
	}

	bool Tick(float)
	{
		const double Now = FPlatformTime::Seconds();
		const auto* ManagedHost = GameInstance.IsValid()
			? GameInstance->GetSubsystem<UAesirBossProcessSubsystem>() : nullptr;
		const bool bManagedHost = ManagedHost && ManagedHost->IsEnabled();
		const bool bTimedOut = IsSparSequence()
			? Now - RoundStartedAt > SparRoundLimitSeconds + 150.0
			: Now - StartedAt > (bManagedHost ? 360.0 : 150.0);
		if (!GameInstance.IsValid() || bTimedOut)
		{
			return Finish(TEXT("Timed out waiting for the new world, restored controls, or the result action."));
		}
		UWorld* CurrentWorld = GameInstance->GetWorld();
		if (Stage == EStage::Travel) return AwaitTravel(CurrentWorld);
		if (!IsMain(CurrentWorld) || CurrentWorld != World.Get())
		{
			return Finish(TEXT("The game world changed while no result action was pending."));
		}

		auto* GameMode = CurrentWorld->GetAuthGameMode<AAesirCombatPrototypeGameMode>();
		auto* Controller = Cast<AAesirCombatPrototypePlayerController>(CurrentWorld->GetFirstPlayerController());
		if (!GameMode || !Controller || !Controller->GetPawn()) return true;
		if (!Mode.IsValid())
		{
			Mode = GameMode;
			MatchFinishedHandle = Mode->OnMatchFinished.AddSP(AsShared(), &FRun::OnMatchFinished);
		}
		if (!Director.IsValid())
		{
			for (TActorIterator<AAesirLevelFlowDirector> It(CurrentWorld); It; ++It) { Director = *It; break; }
			if (!Director.IsValid()) return true;
		}
		if (!CooldownTag.IsValid()) return Finish(TEXT("Missing Cooldown.Player.TestHeal gameplay tag."));
		switch (Stage)
		{
		case EStage::Menu: return AwaitMenu(Controller);
		case EStage::Exploration: return AwaitExploration(Controller);
		case EStage::BossCombat:
			if (Director->GetFlowState() == EAesirLevelFlowState::BossCombat)
			{
				CombatFrameTimes.Add(FApp::GetDeltaTime());
			}
			return AwaitBossCombat(Controller);
		case EStage::Result: return AwaitResult(Controller);
		default: return Finish(TEXT("Unexpected smoke test stage."));
		}
	}

	TWeakObjectPtr<UGameInstance> GameInstance;
	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<AAesirCombatPrototypeGameMode> Mode;
	TWeakObjectPtr<AAesirLevelFlowDirector> Director;
	TWeakObjectPtr<APawn> CurrentBoss;
	TWeakObjectPtr<AAesirBossAIController> CurrentBossController;
	TWeakObjectPtr<AAesirCombatPrototypeGameMode> RetiredMode;
	TWeakObjectPtr<AAesirCombatPrototypePlayerController> RetiredController;
	TWeakObjectPtr<APawn> RetiredPlayer;
	TWeakObjectPtr<APawn> RetiredBoss;
	TWeakObjectPtr<UAesirCombatResultWidget> RetiredWidget;
	TWeakObjectPtr<UAesirHealthComponent> RetiredPlayerHealth;
	TWeakObjectPtr<UAesirHealthComponent> RetiredBossHealth;
	FDelegateHandle MatchFinishedHandle;
	FDelegateHandle CleanupHandle;
	const double StartedAt;
	const TArray<FSparRound> SparRounds;
	AesirMainSparring::FPlayer SparringPlayer;
	FAesirSmokeFrameTimes CombatFrameTimes;
	double RoundStartedAt;
	double SparStartedAt = 0.0;
	double LastSparProgressAt = 0.0;
	int32 TerminalSparRounds = 0;
	bool bSparCensored = false;
	const FGameplayTag CooldownTag = FGameplayTag::RequestGameplayTag(TEXT("Cooldown.Player.TestHeal"), false);
	TSet<FString> Episodes;
	FString CurrentEpisode;
	FString ScreenshotDirectory;
	FString PendingScreenshot;
	FVector FirstCampfireSpawn = FVector::ZeroVector;
	int32 Round = 0;
	int32 EpisodeRecordedForRound = INDEX_NONE;
	int32 Defeats = 0;
	int32 ResultEvents = 0;
	int32 StaleDelegatesReplayed = 0;
	int32 RetiredWorldsChecked = 0;
	int32 LastRetiredRound = INDEX_NONE;
	double RlPolicyWaitStartedAt = 0.0;
	double GuardProfileStartedAt = -1.0;
	double NextGuardAttemptAt = 0.0;
	const bool bSparUsesBehaviorTree;
	bool bAdaptation = false;
	bool bRetiredWorldStillBound = false;
	bool bSkippedOpening = false;
	EAesirMatchResult EventResult = EAesirMatchResult::None;
	EStage Stage = EStage::Menu;
};

TSharedPtr<FRun> ActiveRun;

FAutoConsoleCommandWithWorldAndArgs RunCommand(
	TEXT("Aesir.Match.RetrySmoke"),
	TEXT("Verify retries, or pass Adaptation or SparSequence to verify cross-Retry Boss style selection."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		const bool bAdaptation = Args.Num() == 1 && Args[0] == TEXT("Adaptation");
		const bool bSparSequence = Args.Num() == 1 && Args[0] == TEXT("SparSequence");
		if (GIsEditor || !World || World->WorldType != EWorldType::Game ||
			World->GetOutermost()->GetName() != TEXT("/Game/Main") || !World->GetGameInstance() ||
			(!Args.IsEmpty() && !bAdaptation && !bSparSequence))
		{
			UE_LOG(LogAesirWarden, Error, TEXT("MATCH_RETRY_SMOKE_FAIL: run Aesir.Match.RetrySmoke in standalone /Game/Main."));
			FPlatformMisc::RequestExitWithStatus(false, 1);
			return;
		}
		if (!ActiveRun)
		{
			TArray<FSparRound> Rounds;
			if (bSparSequence && !ParseSparSequence(Rounds))
			{
				UE_LOG(LogAesirWarden, Error, TEXT("MATCH_RETRY_SMOKE_FAIL: SparSequence expects 2 to 12 profile:seed entries in -AesirSparSequence."));
				FPlatformMisc::RequestExitWithStatus(false, 1);
				return;
			}
			ActiveRun = MakeShared<FRun>(World, bAdaptation, MoveTemp(Rounds));
			ActiveRun->Begin();
		}
	}));
}

#endif
