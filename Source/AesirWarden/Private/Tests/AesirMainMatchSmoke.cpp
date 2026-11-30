// Copyright (c) 2026 YYchainsAw. All rights reserved.

#if !UE_BUILD_SHIPPING && WITH_DEV_AUTOMATION_TESTS

#include "AesirWarden.h"
#include "Abilities/AesirAttributeSet.h"
#include "Abilities/AesirPlayerAttributeSet.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "AI/Boss/AesirBossAIController.h"
#include "AI/Boss/AesirBossPolicyClientComponent.h"
#include "AI/Boss/AesirBossTelemetryComponent.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "BrainComponent.h"
#include "Characters/Enemy/AesirEnemyCharacter.h"
#include "Characters/Player/AesirPlayerCharacter.h"
#include "Combat/AesirCombatComponent.h"
#include "Combat/AesirCombatStateComponent.h"
#include "Combat/AesirHealthComponent.h"
#include "Combat/AesirTargetingComponent.h"
#include "Components/Button.h"
#include "Components/CapsuleComponent.h"
#include "Components/TextBlock.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/AesirCombatPrototypeGameMode.h"
#include "Framework/AesirCombatPrototypePlayerController.h"
#include "Framework/Flow/AesirLevelFlowDirector.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Character.h"
#include "GameplayEffect.h"
#include "GameplayEffectExtension.h"
#include "GameplayTagContainer.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Math/RandomStream.h"
#include "Misc/CommandLine.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Tags/AesirGameplayTags.h"
#include "UI/AesirCombatResultWidget.h"
#include "UI/AesirMainMenuWidget.h"
#include "UObject/Package.h"
#include "UnrealClient.h"

namespace AesirMainMatchSmoke
{
class FRun final : public TSharedFromThis<FRun>
{
public:
	FRun(UWorld* InWorld, EAesirMatchResult InExpected, const FString& InCase)
		: World(InWorld), RunCase(InCase), Expected(InExpected), StartedAt(FPlatformTime::Seconds())
	{
	}

	void Begin()
	{
		if (World->GetOutermost()->GetName() != TEXT("/Game/Main"))
		{
			Finish(TEXT("Load /Game/Main for this verification."));
			return;
		}

		const FString RunName = FString::Printf(TEXT("%s-%s"), CaseName(),
			*FGuid::NewGuid().ToString(EGuidFormats::Digits));
		const FString Directory = FPaths::ConvertRelativePathToFull(
			FPaths::ProjectSavedDir() / TEXT("Verification/MainMatch") / RunName);
		if (!IFileManager::Get().MakeDirectory(*Directory, true))
		{
			Finish(TEXT("Cannot create a verification screenshot directory."));
			return;
		}
		Screenshot = Directory / TEXT("Result.png");
		UE_LOG(LogAesirWarden, Display, TEXT("MATCH_MAIN_SMOKE_BEGIN: case=%s screenshot=%s"), CaseName(), *Screenshot);

		// Match presentation can pause the world. Core ticker still runs and
		// lets us verify the Slate frame and screenshot after the transition.
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(AsShared(), &FRun::Tick));
	}

	bool IsFinished() const { return bFinished; }

private:
	enum class EStage : uint8
	{
		Menu,
		Exploration,
		Combat,
		Result,
		Screenshot
	};

	const TCHAR* CaseName() const { return *RunCase; }

	bool IsSparRun() const
	{
		return RunCase == TEXT("SparAggressive") ||
			RunCase == TEXT("SparBalanced") ||
			RunCase == TEXT("SparDefensive");
	}

	bool IsCombatRun() const
	{
		return RunCase == TEXT("BTCombat") ||
			RunCase == TEXT("RLCombat") ||
			RunCase == TEXT("RLFallback") ||
			IsSparRun();
	}

	static FString TelemetryEpisodeFile(const FString& InEpisodeId)
	{
		return FPaths::ConvertRelativePathToFull(
			FPaths::ProjectSavedDir() / TEXT("AesirTelemetry/BossEpisodes") /
			(FPaths::MakeValidFileName(InEpisodeId) + TEXT(".json")));
	}

	bool DispatchQuit(UButton* Button, AAesirCombatPrototypeGameMode* GameMode)
	{
		const FWorldContext* Context = GEngine->GetWorldContextFromWorld(World.Get());
		if (IsEngineExitRequested() || !Context || !Context->TravelURL.IsEmpty())
		{
			return Finish(TEXT("Quit verification needs a running game without pending travel."));
		}
		const EAesirLevelFlowState PhaseBefore = Director->GetFlowState();
		const int32 EventsBefore = ResultEvents;
		UE_LOG(LogAesirWarden, Display, TEXT("MATCH_MAIN_SMOKE_QUIT_CLICK: case=%s button=%s"),
			CaseName(), *Button->GetName());
		Button->OnClicked.Broadcast();
		if (!IsEngineExitRequested() || !Context->TravelURL.IsEmpty() ||
			Director->GetFlowState() != PhaseBefore || GameMode->GetMatchResult() != Expected ||
			ResultEvents != EventsBefore)
		{
			return Finish(TEXT("The Quit button did not request engine exit without travel or another result."));
		}
		UE_LOG(LogAesirWarden, Display,
			TEXT("MATCH_MAIN_SMOKE_QUIT: case=%s button=%s result_events=%d engine_exit_requested=true screenshot=%s"),
			CaseName(), *Button->GetName(), ResultEvents, *Screenshot);
		bFinished = true;
		GameMode->OnMatchFinished.Remove(MatchFinishedHandle);
		// The button's production handler owns shutdown. Returning stops only our ticker.
		return false;
	}

	bool Finish(const TCHAR* Error = nullptr)
	{
		bFinished = true;
		ReleaseSparGuard();
		if (UAbilitySystemComponent* ASC = ObservedPlayerASC.Get())
		{
			ASC->GetGameplayAttributeValueChangeDelegate(UAesirAttributeSet::GetDamageAttribute()).Remove(DamageSourceHandle);
			ASC->GetGameplayAttributeValueChangeDelegate(UAesirAttributeSet::GetHealthAttribute()).Remove(HealthSourceHandle);
			ASC->OnGameplayEffectAppliedDelegateToSelf.Remove(EffectAppliedHandle);
		}
		ObservedPlayerASC.Reset();
		if (AAesirCombatPrototypeGameMode* GameMode = Mode.Get())
		{
			GameMode->OnMatchFinished.Remove(MatchFinishedHandle);
		}
		if (Error)
		{
			UE_LOG(LogAesirWarden, Error, TEXT("MATCH_MAIN_SMOKE_FAIL: case=%s stage=%d detail=%s"),
				CaseName(), static_cast<int32>(Stage), Error);
		}
		else
		{
			UE_LOG(LogAesirWarden, Display,
				TEXT("MATCH_MAIN_SMOKE_PASS: case=%s boss=%s episode=%s viewport_count=1 result_events=%d retry_focused=true screenshot=%s"),
				CaseName(), *BossName, *EpisodeId, ResultEvents, *Screenshot);
		}
		FPlatformMisc::RequestExitWithStatus(false, Error ? 1 : 0);
		return false;
	}

	void ReleaseSparGuard()
	{
		if (!bSparGuardHeld)
		{
			return;
		}
		bSparGuardHeld = false;
		if (UAbilitySystemComponent* ASC = ObservedPlayerASC.Get())
		{
			if (AActor* Avatar = ASC->GetAvatarActor())
			{
				const FGameplayTag ReleaseTag = FGameplayTag::RequestGameplayTag(TEXT("Event.Player.Guard.Release"), false);
				if (ReleaseTag.IsValid())
				{
					UAbilitySystemBlueprintLibrary::SendGameplayEventToActor(Avatar, ReleaseTag, FGameplayEventData());
				}
			}
		}
	}

	void TickSparringPlayer(AAesirCombatPrototypeGameMode* GameMode, AAesirCombatPrototypePlayerController* Controller)
	{
		if (!IsSparRun() || !GameMode || !Controller || GameMode->GetMatchResult() != EAesirMatchResult::None)
		{
			ReleaseSparGuard();
			return;
		}

		auto* Player = Cast<AAesirPlayerCharacter>(Controller->GetPawn());
		AActor* Boss = GameMode->GetMatchBoss();
		const auto* BossEnemy = Cast<AAesirEnemyCharacter>(Boss);
		UAbilitySystemComponent* PlayerASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Player);
		const auto* PlayerHealth = Player ? Player->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		if (!Player || !Boss || !BossEnemy || !PlayerASC || !PlayerHealth || PlayerHealth->IsDead())
		{
			ReleaseSparGuard();
			return;
		}

		const FVector ToBoss = Boss->GetActorLocation() - Player->GetActorLocation();
		const FRotator AimRotation = ToBoss.Rotation();
		if (UAesirTargetingComponent* Targeting = Player->FindComponentByClass<UAesirTargetingComponent>())
		{
			if (!Targeting->IsLockedOn())
			{
				Controller->SetControlRotation(AimRotation);
				if (ToBoss.Size2D() <= 1450.0f)
				{
					Targeting->ToggleLockOn();
				}
			}
		}
		else
		{
			Controller->SetControlRotation(AimRotation);
		}

		if (bSparGuardHeld && !PlayerASC->HasMatchingGameplayTag(AesirGameplayTags::State_Blocking))
		{
			bSparGuardHeld = false;
		}

		float GuardPressureRatio = 0.0f;
		if (const UAesirPlayerAttributeSet* PlayerAttrs = PlayerASC->GetSet<UAesirPlayerAttributeSet>())
		{
			if (PlayerAttrs->GetMaxGuardPressure() > 0.0f)
			{
				GuardPressureRatio = PlayerAttrs->GetGuardPressure() / PlayerAttrs->GetMaxGuardPressure();
			}
		}

		const double Now = FPlatformTime::Seconds();
		const bool bBossAttacking = BossEnemy->IsAttacking();
		const bool bBossStunned = BossEnemy->IsStunned();
		if (bSparGuardHeld && (Now >= SparGuardReleaseAt || GuardPressureRatio >= 0.75f || bBossStunned))
		{
			ReleaseSparGuard();
		}

		const float Dist = Boss->GetDistanceTo(Player);
		const float StrafeSign = (FMath::FloorToInt(static_cast<float>(Now - CombatStartedAt) / 2.2f) % 2 == 0)
			? 1.0f : -1.0f;

		float ForwardInput = 0.0f;
		float RightInput = 0.0f;
		if (RunCase == TEXT("SparAggressive"))
		{
			if (Dist > 190.0f)
			{
				ForwardInput = 1.0f;
				RightInput = 0.15f * StrafeSign;
			}
			else
			{
				RightInput = 0.45f * StrafeSign;
			}
		}
		else if (RunCase == TEXT("SparBalanced"))
		{
			if (Dist > 235.0f)
			{
				ForwardInput = 0.85f;
				RightInput = 0.35f * StrafeSign;
			}
			else if (Dist < 150.0f)
			{
				ForwardInput = -0.50f;
				RightInput = 0.60f * StrafeSign;
			}
			else
			{
				RightInput = 0.65f * StrafeSign;
			}
		}
		else
		{
			if (bBossStunned)
			{
				ForwardInput = Dist > 185.0f ? 0.90f : 0.0f;
				RightInput = 0.20f * StrafeSign;
			}
			else if (Dist > 310.0f)
			{
				ForwardInput = 0.70f;
				RightInput = 0.45f * StrafeSign;
			}
			else if (Dist < 220.0f)
			{
				ForwardInput = -0.75f;
				RightInput = 0.65f * StrafeSign;
			}
			else
			{
				RightInput = 0.75f * StrafeSign;
			}
		}

		const UAesirCombatComponent* PlayerCombat = Player->FindComponentByClass<UAesirCombatComponent>();
		const UAesirCombatStateComponent* PlayerState = Player->FindComponentByClass<UAesirCombatStateComponent>();
		const bool bInHitReact = PlayerState && PlayerState->IsInCombatState(EAesirCombatState::HitReact);
		const bool bPlayerBusy = bInHitReact || Player->IsEvading() || (PlayerCombat && PlayerCombat->IsAttacking());

		if (!bSparGuardHeld && !bPlayerBusy && (ForwardInput != 0.0f || RightInput != 0.0f))
		{
			Player->DoMove(RightInput, ForwardInput);
		}

		if (Now < NextSparDecisionAt)
		{
			return;
		}
		NextSparDecisionAt = Now + 0.25;
		if (bPlayerBusy)
		{
			return;
		}

		auto StartGuard = [this, PlayerASC, Now, GuardPressureRatio](double HoldSeconds)
		{
			if (bSparGuardHeld || GuardPressureRatio >= 0.70f)
			{
				return;
			}
			const FGameplayTag GuardTag = FGameplayTag::RequestGameplayTag(TEXT("Ability.Player.Guard"), false);
			if (GuardTag.IsValid() && PlayerASC->TryActivateAbilitiesByTag(FGameplayTagContainer(GuardTag)))
			{
				bSparGuardHeld = true;
				SparGuardReleaseAt = Now + HoldSeconds;
				++SparGuards;
			}
		};

		auto StartEvade = [this, Player, StrafeSign](float EvadeForward)
		{
			ReleaseSparGuard();
			Player->DoMove(0.55f * StrafeSign, EvadeForward);
			Player->DoEvade();
			if (Player->IsEvading())
			{
				++SparEvades;
			}
		};

		auto StartAttack = [this, Player, PlayerCombat](float HeavyChance)
		{
			ReleaseSparGuard();
			if (SparRng.FRand() < HeavyChance)
			{
				Player->DoHeavyAttack();
			}
			else
			{
				Player->DoLightAttack();
			}
			if (PlayerCombat && PlayerCombat->IsAttacking())
			{
				++SparAttacks;
			}
		};

		const float Roll = SparRng.FRand();
		if (RunCase == TEXT("SparAggressive"))
		{
			if (bBossAttacking && Dist < 300.0f)
			{
				if (Roll < 0.30f)
				{
					StartEvade(-1.0f);
				}
				else if (Roll < 0.45f)
				{
					StartGuard(0.55);
				}
				else if (Dist <= 235.0f)
				{
					StartAttack(0.35f);
				}
			}
			else if (Dist <= 235.0f)
			{
				StartAttack(0.35f);
			}
		}
		else if (RunCase == TEXT("SparBalanced"))
		{
			if (bBossAttacking && Dist < 340.0f)
			{
				if (Roll < 0.40f)
				{
					StartEvade(-1.0f);
				}
				else if (Roll < 0.80f)
				{
					StartGuard(0.75);
				}
			}
			else if (Dist <= 235.0f && (bBossStunned || Roll < 0.90f))
			{
				StartAttack(0.33f);
			}
		}
		else
		{
			if (bBossAttacking && Dist < 380.0f)
			{
				if (Roll < 0.45f)
				{
					StartGuard(0.95);
				}
				else if (Roll < 0.90f)
				{
					StartEvade(-1.0f);
				}
			}
			else if (bBossStunned && Dist <= 235.0f)
			{
				StartAttack(0.45f);
			}
			else if (Dist <= 235.0f)
			{
				if (Roll < 0.55f)
				{
					StartAttack(0.25f);
				}
				else
				{
					StartGuard(0.65);
				}
			}
		}
	}

	void OnMatchFinished(EAesirMatchResult Result)
	{
		++ResultEvents;
		ReportedResult = Result;
	}

	void ObserveDamageSource(const FOnAttributeChangeData& Data)
	{
		if (Data.NewValue <= Data.OldValue || Data.NewValue <= 0.0f) return;
		PendingDamage = Data.NewValue;
		PendingDamageContext = Data.GEModData ? Data.GEModData->EffectSpec.GetContext() : FGameplayEffectContextHandle();
		PendingEffect = Data.GEModData ? GetNameSafe(Data.GEModData->EffectSpec.Def.Get()) : TEXT("None");
	}

	void ObserveHealthSource(const FOnAttributeChangeData& Data)
	{
		if (Data.NewValue >= Data.OldValue) return;
		AActor* Boss = Mode.IsValid() ? Mode->GetMatchBoss() : nullptr;
		const float LostHealth = Data.OldValue - Data.NewValue;
		const bool bFromBoss = Boss && PendingDamageContext.GetInstigator() == Boss && PendingDamageContext.GetEffectCauser() == Boss;
		const bool bAttributed = bFromBoss && PendingDamage > 0.0f && FMath::IsNearlyEqual(LostHealth, FMath::Min(PendingDamage, Data.OldValue));
		bDamageSourceFailed |= !bAttributed;
		if (bAttributed) VerifiedBossDamage += LostHealth;
		UE_LOG(LogAesirWarden, Display,
			TEXT("MATCH_MAIN_SMOKE_DAMAGE_SOURCE: before=%.1f after=%.1f raw_damage=%.1f instigator=%s causer=%s effect=%s attributed=%s verified_total=%.1f"),
			Data.OldValue, Data.NewValue, PendingDamage, *GetPathNameSafe(PendingDamageContext.GetInstigator()),
			*GetPathNameSafe(PendingDamageContext.GetEffectCauser()), *PendingEffect, bAttributed ? TEXT("true") : TEXT("false"), VerifiedBossDamage);
		PendingDamage = 0.0f;
	}

	void ClearPendingDamage(UAbilitySystemComponent*, const FGameplayEffectSpec& Spec, FActiveGameplayEffectHandle)
	{
		if (Spec.GetContext() == PendingDamageContext && GetNameSafe(Spec.Def.Get()) == PendingEffect) PendingDamage = 0.0f;
	}

	bool BeginMatch(AAesirCombatPrototypeGameMode* GameMode, AAesirCombatPrototypePlayerController* Controller)
	{
		AActor* Boss = GameMode->GetMatchBoss();
		if (!IsValid(Boss)) { return true; }
		APawn* BossPawn = Cast<APawn>(Boss);
		AAesirBossAIController* BossAI = BossPawn ? Cast<AAesirBossAIController>(BossPawn->GetController()) : nullptr;
		if (!IsValid(BossAI)) { return true; }
		const UAesirBossTelemetryComponent* Telemetry = BossAI->GetBossTelemetryComponent();
		if (!Telemetry || Telemetry->IsEpisodeActive())
		{
			return Finish(TEXT("Boss telemetry must remain dormant until the encounter starts."));
		}

		AActor* Loser = Expected == EAesirMatchResult::Victory ? Boss : static_cast<AActor*>(Controller->GetPawn());
		UAbilitySystemComponent* ASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Loser);
		const FGameplayAttribute HealthAttribute = UAesirAttributeSet::GetHealthAttribute();
		const UAesirHealthComponent* Health = Loser ? Loser->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		if (!ASC || !ASC->HasAttributeSetForAttribute(HealthAttribute) || !Health ||
			Health->IsDead() || ASC->GetNumericAttribute(HealthAttribute) <= 0.0f)
		{
			return Finish(TEXT("The selected actor needs a living initialized GAS health component."));
		}
		if (IsCombatRun())
		{
			auto* Player = Cast<AAesirPlayerCharacter>(Controller->GetPawn());
			const auto* BossCharacter = Cast<ACharacter>(Boss);
			const auto* BossHealth = Boss->FindComponentByClass<UAesirHealthComponent>();
			const UAbilitySystemComponent* BossASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Boss);
			if (!Player || !BossCharacter || !BossHealth || BossHealth->IsDead() ||
				!BossASC || !BossASC->HasAttributeSetForAttribute(HealthAttribute) ||
				!FMath::IsNearlyEqual(ASC->GetNumericAttribute(HealthAttribute), 150.0f))
			{
				return Finish(TEXT("Combat smoke requires live Player (150 HP) and Boss GAS health components."));
			}
			const FVector Forward = Boss->GetActorForwardVector().GetSafeNormal2D();
			bool bPlaced = false;
			float PlacementDistance = 180.0f;
			if (IsSparRun())
			{
				int32 ParsedSeed = 1001;
				FParse::Value(FCommandLine::Get(), TEXT("AesirSparSeed="), ParsedSeed);
				SparRng.Initialize(ParsedSeed);
				for (const float CandidateDistance : { 340.0f, 260.0f, 180.0f })
				{
					FVector Candidate = Boss->GetActorLocation() + Forward * CandidateDistance;
					Candidate.Z += Player->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()
						- BossCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
					if (Player->TeleportTo(Candidate, (-Forward).Rotation()))
					{
						bPlaced = true;
						PlacementDistance = CandidateDistance;
						break;
					}
				}
			}
			else
			{
				FVector CombatStart = Boss->GetActorLocation() + Forward * PlacementDistance;
				CombatStart.Z += Player->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()
					- BossCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
				bPlaced = Player->TeleportTo(CombatStart, (-Forward).Rotation());
			}
			if (!bPlaced)
			{
				return Finish(TEXT("Collision prevented placement at the Boss encounter test position."));
			}
			Controller->SetControlRotation((-Forward).Rotation());
			InitialPlayerHealth = ASC->GetNumericAttribute(HealthAttribute);
			InitialBossHealth = BossASC->GetNumericAttribute(HealthAttribute);
			if (!FMath::IsNearlyEqual(InitialPlayerHealth, 150.0f) || InitialBossHealth <= 0.0f)
			{
				return Finish(TEXT("The combat placement changed the fighters' initial GAS health."));
			}
			ObservedPlayerASC = ASC;
			DamageSourceHandle = ASC->GetGameplayAttributeValueChangeDelegate(UAesirAttributeSet::GetDamageAttribute())
				.AddSP(AsShared(), &FRun::ObserveDamageSource);
			HealthSourceHandle = ASC->GetGameplayAttributeValueChangeDelegate(HealthAttribute)
				.AddSP(AsShared(), &FRun::ObserveHealthSource);
			EffectAppliedHandle = ASC->OnGameplayEffectAppliedDelegateToSelf.AddSP(AsShared(), &FRun::ClearPendingDamage);
			UE_LOG(LogAesirWarden, Display,
				TEXT("MATCH_MAIN_SMOKE_COMBAT_SETUP: case=%s player=%s boss=%s distance=%.1f player_hp=%.1f boss_hp=%.1f test_placement=true"),
				CaseName(), *Player->GetActorLocation().ToCompactString(), *Boss->GetActorLocation().ToCompactString(),
				PlacementDistance, ASC->GetNumericAttribute(HealthAttribute), BossHealth->GetCurrentHealth());
		}
		if (!Director->BeginBossCombat(Boss) || Director->GetFlowState() != EAesirLevelFlowState::BossCombat)
		{
			return Finish(TEXT("Main cannot begin the designated Boss encounter."));
		}

		BossController = BossAI;
		BossName = Boss->GetPathName();
		EpisodeId = Telemetry->GetEpisodeSummary().EpisodeId;
		InitialEpisodeId = EpisodeId;
		if (!Telemetry->IsEpisodeActive() || EpisodeId.IsEmpty())
		{
			return Finish(TEXT("The active Boss episode has no identity."));
		}
		UE_LOG(LogAesirWarden, Display, TEXT("MATCH_MAIN_SMOKE_ENCOUNTER: case=%s boss=%s loser=%s episode=%s"),
			CaseName(), *BossName, *Loser->GetPathName(), *EpisodeId);
		if (IsCombatRun())
		{
			const EAesirBossPolicySource StartedSource = Telemetry->GetEpisodeSummary().PolicySource;
			const UBrainComponent* Brain = BossAI->GetBrainComponent();
			const UAesirBossPolicyClientComponent* Policy = BossAI->GetBossPolicyClientComponent();
			if (RunCase == TEXT("BTCombat"))
			{
				if (StartedSource != EAesirBossPolicySource::BehaviorTree || !Brain || !Brain->IsRunning())
				{
					return Finish(TEXT("BTCombat requires the authored Behavior Tree policy."));
				}
			}
			else if (RunCase == TEXT("RLCombat") || RunCase == TEXT("RLFallback"))
			{
				if (StartedSource != EAesirBossPolicySource::ReinforcementLearning || !Policy || !Policy->IsRunning())
				{
					return Finish(TEXT("RL smoke requires an active Reinforcement Learning Boss policy client."));
				}
			}
			else
			{
				const bool bValidSparPolicy =
					(StartedSource == EAesirBossPolicySource::BehaviorTree && Brain && Brain->IsRunning()) ||
					(StartedSource == EAesirBossPolicySource::ReinforcementLearning && Policy && Policy->IsRunning());
				if (!bValidSparPolicy)
				{
					return Finish(TEXT("Spar combat requires either a running Behavior Tree or RL policy client."));
				}
			}
			InitialPolicySource = StartedSource;
			CombatStartedAt = FPlatformTime::Seconds();
			NextSparDecisionAt = CombatStartedAt + 0.15;
			DeathFrame = GFrameCounter;
			Stage = EStage::Combat;
			return true;
		}

		// Exercise the actual character GAS delegate and match adjudication. A
		// direct match/Flow setter would bypass the death path being verified.
		DeathFrame = GFrameCounter;
		ASC->SetNumericAttributeBase(HealthAttribute, 0.0f);
		if (!Health->IsDead() || ASC->GetNumericAttribute(HealthAttribute) > 0.0f)
		{
			return Finish(TEXT("The GAS health change did not reach the character health component."));
		}
		if (GameMode->GetMatchResult() != EAesirMatchResult::None || ResultEvents != 0)
		{
			return Finish(TEXT("The result was published before the death frame ended."));
		}
		Stage = EStage::Result;
		return true;
	}

	bool ObserveCombat(AAesirCombatPrototypeGameMode* GameMode, AAesirCombatPrototypePlayerController* Controller)
	{
		if (GameMode->GetMatchResult() != EAesirMatchResult::None)
		{
			ReleaseSparGuard();
			Stage = EStage::Result;
			return VerifyResult(GameMode, Controller);
		}
		const auto* BossAI = BossController.Get();
		const auto* Telemetry = BossAI ? BossAI->GetBossTelemetryComponent() : nullptr;
		const auto* Policy = BossAI ? BossAI->GetBossPolicyClientComponent() : nullptr;
		const APawn* Player = Controller->GetPawn();
		const auto* PlayerHealth = Player ? Player->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		const auto* Boss = GameMode->GetMatchBoss();
		const auto* BossHealth = Boss ? Boss->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		if (!Telemetry || !Telemetry->IsEpisodeActive() || !Policy || !PlayerHealth || !BossHealth ||
			Director->GetFlowState() != EAesirLevelFlowState::BossCombat)
		{
			return Finish(TEXT("The live encounter lost a fighter, telemetry or its combat phase."));
		}
		const FAesirBossEpisodeSummary Summary = Telemetry->GetEpisodeSummary();
		const bool bBrainRunning = BossAI->GetBrainComponent() && BossAI->GetBrainComponent()->IsRunning();
		if (RunCase == TEXT("RLFallback"))
		{
			if (Summary.PolicySource == EAesirBossPolicySource::Fallback)
			{
				if (!bObservedFallback)
				{
					if (Summary.EpisodeId.IsEmpty() || Summary.EpisodeId == InitialEpisodeId || !bBrainRunning || Policy->IsRunning())
					{
						return Finish(TEXT("RLFallback transitioned without a fresh BT fallback episode or still left RL polling running."));
					}
					bObservedFallback = true;
					EpisodeId = Summary.EpisodeId;
					UE_LOG(LogAesirWarden, Display, TEXT("MATCH_MAIN_SMOKE_FALLBACK: initial_episode=%s fallback_episode=%s"),
						*InitialEpisodeId, *EpisodeId);
				}
			}
			else if (bObservedFallback || Summary.PolicySource != EAesirBossPolicySource::ReinforcementLearning)
			{
				return Finish(TEXT("RLFallback observed an invalid policy source transition."));
			}
		}
		else if (InitialPolicySource == EAesirBossPolicySource::ReinforcementLearning)
		{
			if (Summary.PolicySource != EAesirBossPolicySource::ReinforcementLearning || !Policy->IsRunning())
			{
				return Finish(TEXT("Unexpected fallback or policy stop occurred while verifying live RL combat."));
			}
		}
		else if (Summary.PolicySource != EAesirBossPolicySource::BehaviorTree || !bBrainRunning)
		{
			return Finish(TEXT("Behavior Tree stopped unexpectedly during live BT combat."));
		}

		TickSparringPlayer(GameMode, Controller);

		const double Now = FPlatformTime::Seconds();
		if (Now - LastCombatReportAt >= 10.0)
		{
			LastCombatReportAt = Now;
			UE_LOG(LogAesirWarden, Display,
				TEXT("MATCH_MAIN_SMOKE_COMBAT: case=%s elapsed=%.1f player_hp=%.1f boss_hp=%.1f distance=%.1f decisions=%d accepted=%d rejected=%d damage_dealt=%.1f damage_received=%.1f policy_source=%d brain_running=%d policy_running=%d"),
				CaseName(), Now - CombatStartedAt, PlayerHealth->GetCurrentHealth(), BossHealth->GetCurrentHealth(),
				Boss->GetDistanceTo(Player), Summary.DecisionCount, Summary.AcceptedActionCount,
				Summary.RejectedActionCount, Summary.DamageDealt, Summary.DamageReceived,
				static_cast<int32>(Summary.PolicySource), bBrainRunning ? 1 : 0, Policy->IsRunning() ? 1 : 0);
		}
		return Now - CombatStartedAt > 180.0
			? Finish(TEXT("Combat smoke did not reach a natural terminal result within 180 seconds; inspect combat progress and telemetry."))
			: true;
	}

	bool VerifyResult(AAesirCombatPrototypeGameMode* GameMode, AAesirCombatPrototypePlayerController* Controller)
	{
		if (GameMode->GetMatchResult() == EAesirMatchResult::None) { return true; }
		ReleaseSparGuard();
		if (IsSparRun() && Expected == EAesirMatchResult::None)
		{
			Expected = GameMode->GetMatchResult();
		}
		if (GameMode->GetMatchResult() != Expected || ReportedResult != Expected || ResultEvents != 1 ||
			GFrameCounter <= DeathFrame || Director->GetFlowState() != EAesirLevelFlowState::Results)
		{
			return Finish(TEXT("The expected result, one finish event and the Results phase must agree after the death frame."));
		}

		UAesirCombatResultWidget* Widget = Controller->GetCombatResultWidget();
		if (!Widget || Widget->GetClass()->GetPathName() != TEXT("/Game/Aesir/UI/Results/WBP_CombatResult.WBP_CombatResult_C") ||
			Widget->GetDisplayedResult() != Expected || Widget->GetOwningPlayer() != Controller ||
			!Widget->IsInViewport() || !Widget->IsVisible())
		{
			return Finish(TEXT("The local controller must display the authored WBP_CombatResult with the matching result."));
		}
		TArray<UUserWidget*> Widgets;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), Widgets, UAesirCombatResultWidget::StaticClass(), true);
		if (Widgets.Num() != 1 || Widgets[0] != Widget)
		{
			return Finish(TEXT("Expected exactly one result page in the viewport."));
		}
		if (!Controller->IsMoveInputIgnored() || !Controller->IsLookInputIgnored() ||
			!Controller->bShowMouseCursor || Controller->IsCompanionChatOpen())
		{
			return Finish(TEXT("Results must lock gameplay input, close chat and show the UI cursor."));
		}
		const UButton* Retry = Cast<UButton>(Widget->GetWidgetFromName(TEXT("BTN_Restart")));
		const UButton* Return = Cast<UButton>(Widget->GetWidgetFromName(TEXT("BTN_ReturnToMenu")));
		UButton* Quit = Cast<UButton>(Widget->GetWidgetFromName(TEXT("BTN_Quit")));
		const UTextBlock* Label = Cast<UTextBlock>(Widget->GetWidgetFromName(TEXT("TXT_Result")));
		const FText ExpectedLabel = Expected == EAesirMatchResult::Victory
			? NSLOCTEXT("AesirResult", "Victory", "VICTORY") : NSLOCTEXT("AesirResult", "Defeat", "DEFEAT");
		if (!Retry || !Retry->IsVisible() || !Retry->GetIsEnabled() ||
			!Return || !Return->IsVisible() || !Return->GetIsEnabled() || Return->GetParent() != Retry->GetParent() ||
			!Quit || !Quit->IsVisible() || !Quit->GetIsEnabled() || Quit->GetParent() != Retry->GetParent() || !Label ||
			!Label->IsVisible() || !Label->GetText().EqualTo(ExpectedLabel))
		{
			return Finish(TEXT("The result treatment or default action is unavailable."));
		}

		const AAesirBossAIController* BossAI = BossController.Get();
		if (!BossAI) { return Finish(TEXT("The designated Boss controller disappeared before its result was verified.")); }
		const UBrainComponent* Brain = BossAI->GetBrainComponent();
		const UAesirBossTelemetryComponent* Telemetry = BossAI->GetBossTelemetryComponent();
		const UAesirBossPolicyClientComponent* Policy = BossAI->GetBossPolicyClientComponent();
		const EAesirBossEpisodeResult EpisodeResult = Expected == EAesirMatchResult::Victory
			? EAesirBossEpisodeResult::BossDefeat : EAesirBossEpisodeResult::BossVictory;
		if (RunCase == TEXT("RLFallback") && !bObservedFallback && Telemetry && !Telemetry->IsEpisodeActive() &&
			Telemetry->GetEpisodeSummary().PolicySource == EAesirBossPolicySource::Fallback &&
			!Telemetry->GetEpisodeSummary().EpisodeId.IsEmpty() &&
			Telemetry->GetEpisodeSummary().EpisodeId != InitialEpisodeId)
		{
			bObservedFallback = true;
			EpisodeId = Telemetry->GetEpisodeSummary().EpisodeId;
			UE_LOG(LogAesirWarden, Display, TEXT("MATCH_MAIN_SMOKE_FALLBACK: initial_episode=%s fallback_episode=%s"),
				*InitialEpisodeId, *EpisodeId);
		}
		if ((Brain && Brain->IsRunning()) || !Policy || Policy->IsRunning() ||
			!Telemetry || Telemetry->IsEpisodeActive() || Telemetry->GetEpisodeSummary().Result != EpisodeResult ||
			Telemetry->GetEpisodeSummary().EpisodeId != EpisodeId)
		{
			return Finish(TEXT("Boss decisions must stop and the original episode must record the correct terminal result."));
		}

		// Let Slate consume the focus request after the result page is attached.
		if (!Retry->HasUserFocus(Controller)) { return true; }
		if (Stage == EStage::Result)
		{
			if (IsCombatRun())
			{
				const FAesirBossEpisodeSummary Summary = Telemetry->GetEpisodeSummary();
				const FString EpisodeFile = TelemetryEpisodeFile(EpisodeId);
				if (Summary.DecisionCount <= 0 || Summary.AcceptedActionCount <= 0 ||
					bDamageSourceFailed || IFileManager::Get().FileSize(*EpisodeFile) <= 0)
				{
					return Finish(TEXT("The completed combat Episode needs accepted decisions, valid Boss damage attribution and exported telemetry."));
				}
				if (Expected == EAesirMatchResult::Defeat &&
					(Summary.DamageDealt <= 0.0f || !FMath::IsNearlyEqual(VerifiedBossDamage, InitialPlayerHealth, 0.5f)))
				{
					return Finish(TEXT("Defeat combat smoke requires all original player HP attributed to Boss damage."));
				}
				if (RunCase == TEXT("BTCombat"))
				{
					if (Summary.PolicySource != EAesirBossPolicySource::BehaviorTree)
					{
						return Finish(TEXT("BTCombat requires PolicySource == BehaviorTree."));
					}
				}
				else if (RunCase == TEXT("RLCombat"))
				{
					if (Summary.PolicySource != EAesirBossPolicySource::ReinforcementLearning ||
						Summary.PolicyIdentifier.IsEmpty() ||
						Summary.PolicyIdentifier == TEXT("bt_baseline_v1"))
					{
						return Finish(TEXT("RLCombat requires a non-BT PolicyIdentifier and ReinforcementLearning policy source."));
					}
				}
				else if (RunCase == TEXT("RLFallback"))
				{
					const FString InitialEpisodeFile = TelemetryEpisodeFile(InitialEpisodeId);
					if (!bObservedFallback || EpisodeId == InitialEpisodeId ||
						Summary.PolicySource != EAesirBossPolicySource::Fallback ||
						Summary.PolicyIdentifier != TEXT("bt_baseline_v1") ||
						IFileManager::Get().FileSize(*InitialEpisodeFile) <= 0)
					{
						return Finish(TEXT("RLFallback requires an exported aborted RL episode followed by an exported BT fallback episode."));
					}
				}
				else
				{
					if (Summary.PolicySource != InitialPolicySource)
					{
						return Finish(TEXT("Spar run experienced an unexpected policy source change or fallback."));
					}
					if (InitialPolicySource == EAesirBossPolicySource::ReinforcementLearning &&
						(Summary.PolicyIdentifier.IsEmpty() || Summary.PolicyIdentifier == TEXT("bt_baseline_v1")))
					{
						return Finish(TEXT("RL Spar run must record its non-BT PolicyIdentifier."));
					}
					if (Expected == EAesirMatchResult::Victory)
					{
						const auto* BossHealth = GameMode->GetMatchBoss()
							? GameMode->GetMatchBoss()->FindComponentByClass<UAesirHealthComponent>() : nullptr;
						if (!BossHealth || !BossHealth->IsDead() || Summary.DamageReceived <= 0.0f)
						{
							return Finish(TEXT("Spar Victory must confirm Boss death and recorded damage received."));
						}
					}
					UE_LOG(LogAesirWarden, Display,
						TEXT("MATCH_MAIN_SMOKE_SPAR_END: case=%s policy_source=%d policy_id=%s match_result=%s episode=%s duration=%.2f decisions=%d accepted=%d rejected=%d boss_damage_dealt=%.1f boss_damage_received=%.1f player_attacks=%d player_guards=%d player_evades=%d telemetry=%s"),
						CaseName(), static_cast<int32>(Summary.PolicySource), *Summary.PolicyIdentifier,
						Expected == EAesirMatchResult::Victory ? TEXT("Victory") : TEXT("Defeat"),
						*EpisodeId, Summary.DurationSeconds, Summary.DecisionCount, Summary.AcceptedActionCount,
						Summary.RejectedActionCount, Summary.DamageDealt, Summary.DamageReceived,
						SparAttacks, SparGuards, SparEvades, *EpisodeFile);
				}
				UE_LOG(LogAesirWarden, Display,
					TEXT("MATCH_MAIN_SMOKE_COMBAT_END: case=%s episode=%s policy_source=%d policy_id=%s decisions=%d accepted=%d rejected=%d damage_dealt=%.1f damage_received=%.1f verified_boss_damage=%.1f telemetry=%s"),
					CaseName(), *EpisodeId, static_cast<int32>(Summary.PolicySource), *Summary.PolicyIdentifier,
					Summary.DecisionCount, Summary.AcceptedActionCount, Summary.RejectedActionCount,
					Summary.DamageDealt, Summary.DamageReceived, VerifiedBossDamage, *EpisodeFile);
			}
			else
			{
				AActor* Survivor = Expected == EAesirMatchResult::Victory
					? static_cast<AActor*>(Controller->GetPawn()) : GameMode->GetMatchBoss();
				auto* ASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Survivor);
				if (!ASC) { return Finish(TEXT("Cannot verify late damage on the surviving fighter.")); }
				const FGameplayAttribute Health = UAesirAttributeSet::GetHealthAttribute();
				const float Before = ASC->GetNumericAttribute(Health);
				auto* LateDamage = NewObject<UGameplayEffect>();
				LateDamage->DurationPolicy = EGameplayEffectDurationType::Instant;
				FGameplayModifierInfo& Modifier = LateDamage->Modifiers.AddDefaulted_GetRef();
				Modifier.Attribute = UAesirAttributeSet::GetDamageAttribute();
				Modifier.ModifierOp = EGameplayModOp::Additive;
				Modifier.ModifierMagnitude = FScalableFloat(25.0f);
				ASC->ApplyGameplayEffectToSelf(LateDamage, 1.0f, ASC->MakeEffectContext());
				if (Before <= 0.0f || ASC->GetNumericAttribute(Health) != Before || ResultEvents != 1)
				{
					return Finish(TEXT("A late GAS damage effect changed health or duplicated the terminal result."));
				}
			}
			FScreenshotRequest::RequestScreenshot(Screenshot, true, false);
			Stage = EStage::Screenshot;
			return true;
		}
		if (IFileManager::Get().FileSize(*Screenshot) <= 0) { return true; }
		return RunCase.EndsWith(TEXT("Quit")) ? DispatchQuit(Quit, GameMode) : Finish();
	}

	bool Tick(float)
	{
		if (bDamageSourceFailed) return Finish(TEXT("Player health loss was not fully attributed to the designated Boss Damage effect."));
		if (!World.IsValid() || FPlatformTime::Seconds() - StartedAt > (IsCombatRun() ? 270.0 : 90.0))
		{
			return Finish(TEXT("Timed out waiting for Main, the result page/default focus or a rendered screenshot."));
		}
		AAesirCombatPrototypeGameMode* GameMode = World->GetAuthGameMode<AAesirCombatPrototypeGameMode>();
		auto* Controller = Cast<AAesirCombatPrototypePlayerController>(World->GetFirstPlayerController());
		if (!GameMode || !Controller) { return true; }
		if (!Director.IsValid())
		{
			for (TActorIterator<AAesirLevelFlowDirector> It(World.Get()); It; ++It) { Director = *It; break; }
			if (!Director.IsValid()) { return true; }
		}

		const EAesirLevelFlowState Phase = Director->GetFlowState();
		if (Stage == EStage::Menu)
		{
			if (Phase != EAesirLevelFlowState::MainMenu) { return true; }
			TArray<UUserWidget*> Menus;
			UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World.Get(), Menus, UAesirMainMenuWidget::StaticClass(), true);
			const UWidget* Start = Menus.Num() == 1 ? Menus[0]->GetWidgetFromName(TEXT("Btn_Start")) : nullptr;
			if (!Start || !Start->GetIsEnabled()) { return true; }
			Mode = GameMode;
			MatchFinishedHandle = GameMode->OnMatchFinished.AddSP(AsShared(), &FRun::OnMatchFinished);
			if (RunCase == TEXT("MenuQuit"))
			{
				UButton* Quit = Cast<UButton>(Menus[0]->GetWidgetFromName(TEXT("Btn_Quit")));
				if (!Menus[0]->IsInViewport() || !Menus[0]->IsVisible() || !Quit ||
					!Quit->IsVisible() || !Quit->GetIsEnabled() || !Controller->bShowMouseCursor ||
					!Controller->IsMoveInputIgnored() || !Controller->IsLookInputIgnored() ||
					GameMode->GetMatchResult() != EAesirMatchResult::None || ResultEvents != 0)
				{
					return Finish(TEXT("The prepared Main menu must expose Quit with gameplay input locked."));
				}
				return DispatchQuit(Quit, GameMode);
			}
			if (!Director->RequestStartGame()) { return Finish(TEXT("The prepared Main menu rejected Start.")); }
			Stage = EStage::Exploration;
			return true;
		}

		if (Stage == EStage::Exploration)
		{
			if (Phase == EAesirLevelFlowState::OpeningCinematic && !bSkippedOpening)
			{
				bSkippedOpening = Director->SkipOpeningCinematic();
			}
			return Phase == EAesirLevelFlowState::Exploration && Controller->GetPawn()
				? BeginMatch(GameMode, Controller) : true;
		}
		if (Stage == EStage::Combat) { return ObserveCombat(GameMode, Controller); }
		return VerifyResult(GameMode, Controller);
	}

	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<AAesirCombatPrototypeGameMode> Mode;
	TWeakObjectPtr<AAesirLevelFlowDirector> Director;
	TWeakObjectPtr<AAesirBossAIController> BossController;
	TWeakObjectPtr<UAbilitySystemComponent> ObservedPlayerASC;
	FDelegateHandle MatchFinishedHandle;
	FDelegateHandle DamageSourceHandle;
	FDelegateHandle HealthSourceHandle;
	FDelegateHandle EffectAppliedHandle;
	FGameplayEffectContextHandle PendingDamageContext;
	FString PendingEffect;
	float PendingDamage = 0.0f;
	float InitialPlayerHealth = 0.0f;
	float InitialBossHealth = 0.0f;
	float VerifiedBossDamage = 0.0f;
	bool bDamageSourceFailed = false;
	bool bObservedFallback = false;
	bool bSparGuardHeld = false;
	FString Screenshot;
	FString BossName;
	FString EpisodeId;
	FString InitialEpisodeId;
	FString RunCase;
	EAesirMatchResult Expected;
	EAesirMatchResult ReportedResult = EAesirMatchResult::None;
	EAesirBossPolicySource InitialPolicySource = EAesirBossPolicySource::BehaviorTree;
	EStage Stage = EStage::Menu;
	FRandomStream SparRng;
	double StartedAt;
	double CombatStartedAt = 0.0;
	double LastCombatReportAt = 0.0;
	double NextSparDecisionAt = 0.0;
	double SparGuardReleaseAt = 0.0;
	int32 SparAttacks = 0;
	int32 SparGuards = 0;
	int32 SparEvades = 0;
	uint64 DeathFrame = 0;
	int32 ResultEvents = 0;
	bool bSkippedOpening = false;
	bool bFinished = false;
};

TSharedPtr<FRun> ActiveRun;

FAutoConsoleCommandWithWorldAndArgs RunCommand(
	TEXT("Aesir.Match.Smoke"),
	TEXT("Aesir.Match.Smoke Victory|Defeat|MenuQuit|VictoryQuit|DefeatQuit|BTCombat|RLCombat|RLFallback|SparAggressive|SparBalanced|SparDefensive. Verify Main results, Quit buttons or Boss combat."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (GIsEditor || !World || World->WorldType != EWorldType::Game)
		{
			UE_LOG(LogAesirWarden, Error, TEXT("MATCH_MAIN_SMOKE_FAIL: use standalone Main in an Editor -game process or a Development package."));
			return;
		}
		if (ActiveRun && !ActiveRun->IsFinished())
		{
			UE_LOG(LogAesirWarden, Warning, TEXT("A Main match smoke test is already running."));
			return;
		}
		const TArray<FString> Cases = {
			TEXT("Victory"), TEXT("Defeat"), TEXT("MenuQuit"), TEXT("VictoryQuit"), TEXT("DefeatQuit"),
			TEXT("BTCombat"), TEXT("RLCombat"), TEXT("RLFallback"),
			TEXT("SparAggressive"), TEXT("SparBalanced"), TEXT("SparDefensive")
		};
		const FString* RunCase = Args.Num() == 1 ? Cases.FindByPredicate([&Args](const FString& Candidate)
		{
			return Candidate.Equals(Args[0], ESearchCase::IgnoreCase);
		}) : nullptr;
		if (!RunCase)
		{
			UE_LOG(LogAesirWarden, Error, TEXT("MATCH_MAIN_SMOKE_FAIL: expected Victory, Defeat, MenuQuit, VictoryQuit, DefeatQuit, BTCombat, RLCombat, RLFallback, SparAggressive, SparBalanced or SparDefensive."));
			FPlatformMisc::RequestExitWithStatus(false, 1);
			return;
		}
		EAesirMatchResult Expected = EAesirMatchResult::None;
		if (RunCase->StartsWith(TEXT("Victory")))
		{
			Expected = EAesirMatchResult::Victory;
		}
		else if (RunCase->StartsWith(TEXT("Defeat")) || *RunCase == TEXT("BTCombat") ||
			*RunCase == TEXT("RLCombat") || *RunCase == TEXT("RLFallback"))
		{
			Expected = EAesirMatchResult::Defeat;
		}
		ActiveRun = MakeShared<FRun>(World, Expected, *RunCase);
		ActiveRun->Begin();
	}));
}

#endif
