// Copyright (c) 2026 YYchainsAw. All rights reserved.

#if !UE_BUILD_SHIPPING && WITH_DEV_AUTOMATION_TESTS

#include "AesirWarden.h"
#include "Abilities/AesirAttributeSet.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "AI/Companion/AesirCompanionAIController.h"
#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Characters/Enemy/AesirEnemyCharacter.h"
#include "Combat/AesirHealthComponent.h"
#include "Components/Button.h"
#include "Components/CapsuleComponent.h"
#include "Containers/Ticker.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/AesirCombatPrototypeGameMode.h"
#include "Framework/AesirCombatPrototypePlayerController.h"
#include "Framework/Flow/AesirLevelFlowDirector.h"
#include "GameFramework/Character.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "NavigationSystem.h"
#include "Services/Companion/CompanionChatSubsystem.h"
#include "Services/Companion/CompanionCombatSubsystem.h"
#include "Services/Companion/CompanionRecoverySubsystem.h"
#include "Tags/AesirGameplayTags.h"
#include "UI/AesirMainMenuWidget.h"
#include "UObject/Package.h"

namespace AesirCompanionMainSmoke
{
class FRun final : public TSharedFromThis<FRun>
{
public:
	explicit FRun(UWorld* InWorld)
		: World(InWorld), StartedAt(FPlatformTime::Seconds()), StageStartedAt(StartedAt)
	{
	}

	void Begin()
	{
		if (!World.IsValid() || World->GetOutermost()->GetName() != TEXT("/Game/Main"))
		{
			Finish(TEXT("Load /Game/Main for companion main verification."));
			return;
		}
		UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_BEGIN"));
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(AsShared(), &FRun::Tick));
	}

private:
	enum class EStage : uint8
	{
		Menu,
		ExplorationSetup,
		WaitCommand,
		WaitObserve,
		FollowObserve,
		CombatSetup,
		BasicAttack,
		Burst,
		CooldownReject,
		Cleanup
	};

	void SetStage(EStage NextStage)
	{
		Stage = NextStage;
		StageStartedAt = FPlatformTime::Seconds();
	}

	bool Finish(const TCHAR* Error = nullptr)
	{
		if (bFinished) { return false; }
		bFinished = true;
		if (Error)
		{
			UE_LOG(LogAesirWarden, Error, TEXT("COMPANION_MAIN_SMOKE_FAIL: stage=%d detail=%s"),
				static_cast<int32>(Stage), Error);
		}
		else
		{
			UE_LOG(LogAesirWarden, Display,
				TEXT("COMPANION_MAIN_SMOKE_PASS: wait_drift=%.1f follow_moved=%.1f approach_moved=%.1f basic_damage=%.1f burst_damage=%.1f resource_spent=%.1f pending_receipts=%d"),
				WaitDriftCm, FollowMovedCm, ApproachMovedCm, BasicDamageDealt, BurstDamageDealt, BurstResourceSpent, PendingReceiptsAtEnd);
		}
		FPlatformMisc::RequestExitWithStatus(false, Error ? 1 : 0);
		return false;
	}

	static float ReadActorGasHealth(AActor* Actor)
	{
		const UAbilitySystemComponent* ASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Actor);
		if (ASC && ASC->HasAttributeSetForAttribute(UAesirAttributeSet::GetHealthAttribute()))
		{
			return ASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute());
		}
		const UAesirHealthComponent* Health = Actor ? Actor->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		return Health ? Health->GetCurrentHealth() : -1.0f;
	}

	bool FindNavLocationAround(const FVector& Origin, float MinRadius, float MaxRadius,
		const FVector& PreferredDir, float CapsuleHalfHeight, const TArray<const AActor*>& IgnoreActors, FVector& OutLocation) const
	{
		UNavigationSystemV1* Nav = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World.Get());
		if (!Nav) { return false; }

		FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(AesirCompanionSmokeLoS), false);
		for (const AActor* Actor : IgnoreActors)
		{
			if (Actor) { TraceParams.AddIgnoredActor(Actor); }
		}

		for (float Radius : { MaxRadius, (MinRadius + MaxRadius) * 0.5f, MinRadius })
		{
			for (float YawDeg : { 0.0f, 30.0f, -30.0f, 60.0f, -60.0f, 90.0f, -90.0f, 135.0f, -135.0f, 180.0f })
			{
				const FVector Dir = PreferredDir.RotateAngleAxis(YawDeg, FVector::UpVector).GetSafeNormal2D();
				const FVector Probe = Origin + Dir * Radius;
				FNavLocation Projected;
				if (!Nav->ProjectPointToNavigation(Probe, Projected, FVector(120.0f, 120.0f, 400.0f)))
				{
					continue;
				}
				const FVector Candidate = Projected.Location + FVector(0.0f, 0.0f, CapsuleHalfHeight + 4.0f);
				const float Dist2D = FVector::Dist2D(Origin, Candidate);
				if (Dist2D < MinRadius * 0.85f || Dist2D > MaxRadius * 1.15f)
				{
					continue;
				}
				FHitResult Hit;
				const bool bBlocked = World->LineTraceSingleByChannel(
					Hit,
					Candidate + FVector(0.0f, 0.0f, 45.0f),
					Origin + FVector(0.0f, 0.0f, 45.0f),
					ECC_Visibility,
					TraceParams);
				if (!bBlocked || IgnoreActors.Contains(Hit.GetActor()))
				{
					OutLocation = Candidate;
					return true;
				}
			}
		}
		return false;
	}

	void KeepPlayerAlive(ACharacter* Player) const
	{
		if (UAesirHealthComponent* Health = Player ? Player->FindComponentByClass<UAesirHealthComponent>() : nullptr)
		{
			Health->SetInvulnerable(true);
		}
		if (UAbilitySystemComponent* ASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Player))
		{
			if (ASC->HasAttributeSetForAttribute(UAesirAttributeSet::GetMaxHealthAttribute()))
			{
				const float MaxHp = ASC->GetNumericAttribute(UAesirAttributeSet::GetMaxHealthAttribute());
				if (MaxHp > 0.0f && ASC->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()) < MaxHp)
				{
					ASC->SetNumericAttributeBase(UAesirAttributeSet::GetHealthAttribute(), MaxHp);
				}
			}
		}
	}

	bool Tick(float)
	{
		const double Now = FPlatformTime::Seconds();
		if (!World.IsValid() || Now - StartedAt > 180.0)
		{
			return Finish(TEXT("Timed out waiting for Alice main smoke scenario."));
		}

		UGameInstance* GI = World->GetGameInstance();
		auto* Mode = World->GetAuthGameMode<AAesirCombatPrototypeGameMode>();
		auto* Controller = Cast<AAesirCombatPrototypePlayerController>(World->GetFirstPlayerController());
		auto* Chat = GI ? GI->GetSubsystem<UCompanionChatSubsystem>() : nullptr;
		auto* Combat = GI ? GI->GetSubsystem<UCompanionCombatSubsystem>() : nullptr;
		auto* Recovery = GI ? GI->GetSubsystem<UCompanionRecoverySubsystem>() : nullptr;
		if (!GI || !Mode || !Controller || !Chat || !Combat || !Recovery) { return true; }

		if (!Director.IsValid())
		{
			for (TActorIterator<AAesirLevelFlowDirector> It(World.Get()); It; ++It)
			{
				Director = *It;
				break;
			}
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
			if (!Director->RequestStartGame())
			{
				return Finish(TEXT("Main menu rejected RequestStartGame."));
			}
			SetStage(EStage::ExplorationSetup);
			return true;
		}

		if (Phase == EAesirLevelFlowState::OpeningCinematic && !bSkippedOpening)
		{
			bSkippedOpening = Director->SkipOpeningCinematic();
			return true;
		}

		auto* Player = Cast<ACharacter>(Controller->GetPawn());
		if (!Alice.IsValid())
		{
			for (TActorIterator<AAesirCompanionCharacter> It(World.Get()); It; ++It)
			{
				if (IsValid(*It) && It->GetCompanionId() == FName(TEXT("companion.alice")))
				{
					Alice = *It;
					break;
				}
			}
		}
		AActor* Boss = Mode->GetMatchBoss();
		AAesirCompanionAIController* AliceAI = Alice.IsValid() ? Cast<AAesirCompanionAIController>(Alice->GetController()) : nullptr;
		UAesirCompanionCombatComponent* AliceCombat = Alice.IsValid() ? Alice->GetCompanionCombatComponent() : nullptr;

		if (!Player || !Alice.IsValid() || !AliceAI || !AliceCombat || !IsValid(Boss))
		{
			return true;
		}

		if (Stage >= EStage::CombatSetup)
		{
			KeepPlayerAlive(Player);
		}

		switch (Stage)
		{
		case EStage::ExplorationSetup:
		{
			if (Phase != EAesirLevelFlowState::Exploration) { return true; }
			if (!AliceCombat->IsBehaviorTreeRoutingEnabled())
			{
				if (Now - StageStartedAt > 10.0)
				{
					return Finish(TEXT("Alice BT_AliceScoped combat routing never became ready."));
				}
				return true;
			}
			// Issue wait command to validate scoped text -> exploration directive.
			if (!Chat->SendChatMessage(TEXT("艾莉，原地等待")))
			{
				if (Now - StageStartedAt > 10.0)
				{
					return Finish(TEXT("Failed to queue exploration wait message."));
				}
				return true;
			}
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_WAIT_SENT"));
			SetStage(EStage::WaitCommand);
			return true;
		}
		case EStage::WaitCommand:
		{
			if (Now - StageStartedAt > 15.0)
			{
				return Finish(TEXT("Alice did not enter waiting state after '艾莉，原地等待'."));
			}
			if (!AliceAI->IsWaitingForPlayerCommand()) { return true; }

			WaitAnchor = Alice->GetActorLocation();
			const float PlayerHalfH = Player->GetCapsuleComponent() ? Player->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 88.0f;
			FVector AwayLoc;
			if (!FindNavLocationAround(WaitAnchor, 420.0f, 620.0f, FVector::ForwardVector, PlayerHalfH, { Player, Alice.Get() }, AwayLoc) ||
				!Player->TeleportTo(AwayLoc, (WaitAnchor - AwayLoc).Rotation()))
			{
				return Finish(TEXT("Could not relocate player on NavMesh to verify Alice wait."));
			}
			SetStage(EStage::WaitObserve);
			return true;
		}
		case EStage::WaitObserve:
		{
			if (Now - StageStartedAt < 2.2) { return true; }
			WaitDriftCm = static_cast<float>(FVector::Dist2D(Alice->GetActorLocation(), WaitAnchor));
			if (WaitDriftCm > 150.0f)
			{
				return Finish(TEXT("Alice drifted while under exploration wait command."));
			}
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_WAIT_OK: drift=%.1f"), WaitDriftCm);
			FollowStartLoc = Alice->GetActorLocation();
			FollowStartDist = static_cast<float>(FVector::Dist2D(FollowStartLoc, Player->GetActorLocation()));
			if (!Chat->SendChatMessage(TEXT("艾莉，跟紧我")))
			{
				return Finish(TEXT("Failed to queue exploration follow message ('艾莉，跟紧我')."));
			}
			SetStage(EStage::FollowObserve);
			return true;
		}
		case EStage::FollowObserve:
		{
			if (Now - StageStartedAt > 15.0)
			{
				return Finish(TEXT("Alice did not follow player closer on NavMesh after '艾莉，跟紧我'."));
			}
			const float Moved = static_cast<float>(FVector::Dist2D(Alice->GetActorLocation(), FollowStartLoc));
			const float DistNow = static_cast<float>(FVector::Dist2D(Alice->GetActorLocation(), Player->GetActorLocation()));
			if (!AliceAI->IsFollowingPlayerCommand() || Moved < 120.0f || DistNow > FollowStartDist - 100.0f)
			{
				return true;
			}
			FollowMovedCm = Moved;
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_FOLLOW_OK: moved=%.1f dist_before=%.1f dist_after=%.1f"),
				FollowMovedCm, FollowStartDist, DistNow);

			// Place Player ~220cm in front of Boss and Alice ~460-540cm on opposite NavMesh side
			// so Alice begins out of 300cm basic_attack range (exercising NavMesh approach) and inside 1200cm burst range.
			const FVector BossLoc = Boss->GetActorLocation();
			const FVector BossForward = Boss->GetActorForwardVector().GetSafeNormal2D();
			const float PlayerHalfH = Player->GetCapsuleComponent() ? Player->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 88.0f;
			const float AliceHalfH = Alice->GetCapsuleComponent() ? Alice->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 88.0f;
			FVector PlayerCombatLoc, AliceCombatLoc;
			if (!FindNavLocationAround(BossLoc, 180.0f, 260.0f, BossForward, PlayerHalfH, { Boss, Player, Alice.Get() }, PlayerCombatLoc) ||
				!FindNavLocationAround(BossLoc, 430.0f, 560.0f, -BossForward, AliceHalfH, { Boss, Player, Alice.Get() }, AliceCombatLoc))
			{
				return Finish(TEXT("Could not find valid NavMesh combat test positions around Boss."));
			}
			Player->TeleportTo(PlayerCombatLoc, (BossLoc - PlayerCombatLoc).Rotation());
			Alice->TeleportTo(AliceCombatLoc, (BossLoc - AliceCombatLoc).Rotation());
			KeepPlayerAlive(Player);

			if (!Director->BeginBossCombat(Boss) || Director->GetFlowState() != EAesirLevelFlowState::BossCombat)
			{
				return Finish(TEXT("Director->BeginBossCombat failed."));
			}
			AliceApproachOrigin = Alice->GetActorLocation();
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_COMBAT_BEGUN: alice_dist=%.1f"),
				FVector::Dist2D(AliceApproachOrigin, Boss->GetActorLocation()));
			SetStage(EStage::CombatSetup);
			return true;
		}
		case EStage::CombatSetup:
		{
			if (Now - StageStartedAt > 12.0)
			{
				return Finish(TEXT("Timed out waiting for companion combat encounter binding."));
			}
			const TMap<FString, FString> States = AliceCombat->GetAbilityStates();
			if (!Combat->IsEncounterActive() || States.FindRef(TEXT("ability.alice.basic_attack")) != TEXT("ready") || Now - StageStartedAt < 0.8)
			{
				return true;
			}
			BossHpBeforeStep = ReadActorGasHealth(Boss);
			if (!Chat->SendChatMessage(TEXT("艾莉，普攻")))
			{
				return Finish(TEXT("Failed to send combat basic attack ('艾莉，普攻')."));
			}
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_BASIC_SENT: boss_hp=%.1f"), BossHpBeforeStep);
			SetStage(EStage::BasicAttack);
			return true;
		}
		case EStage::BasicAttack:
		{
			if (Now - StageStartedAt > 18.0)
			{
				return Finish(TEXT("Alice basic_attack ('艾莉，普攻') did not complete damage within 18s."));
			}
			const float BossHpNow = ReadActorGasHealth(Boss);
			const float Dealt = BossHpBeforeStep - BossHpNow;
			if (Dealt < 11.5f || AliceCombat->IsExecutingCombatAbility() || AliceCombat->IsApproachingTarget())
			{
				return true;
			}
			BasicDamageDealt = Dealt;
			ApproachMovedCm = static_cast<float>(FVector::Dist2D(Alice->GetActorLocation(), AliceApproachOrigin));
			if (!FMath::IsNearlyEqual(BasicDamageDealt, 12.0f, 0.5f) || ApproachMovedCm < 50.0f)
			{
				return Finish(TEXT("BasicAttack completed with unexpected damage or without NavMesh approach."));
			}
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_BASIC_OK: damage=%.1f approach_moved=%.1f"),
				BasicDamageDealt, ApproachMovedCm);

			BossHpBeforeStep = BossHpNow;
			ResourceBeforeBurst = AliceCombat->GetResourcePercent();
			if (!Chat->SendChatMessage(TEXT("艾莉，爆破")))
			{
				return Finish(TEXT("Failed to send combat burst ('艾莉，爆破')."));
			}
			SetStage(EStage::Burst);
			return true;
		}
		case EStage::Burst:
		{
			if (Now - StageStartedAt > 18.0)
			{
				return Finish(TEXT("Alice burst ('艾莉，爆破') did not complete damage within 18s."));
			}
			const float BossHpNow = ReadActorGasHealth(Boss);
			const float Dealt = BossHpBeforeStep - BossHpNow;
			if (Dealt < 34.5f || AliceCombat->IsExecutingCombatAbility())
			{
				return true;
			}
			BurstDamageDealt = Dealt;
			BurstResourceSpent = ResourceBeforeBurst - AliceCombat->GetResourcePercent();
			if (!FMath::IsNearlyEqual(BurstDamageDealt, 35.0f, 0.5f) || BurstResourceSpent < 19.0f)
			{
				return Finish(TEXT("Burst completed with unexpected damage or resource cost."));
			}
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_BURST_OK: damage=%.1f resource_spent=%.1f"),
				BurstDamageDealt, BurstResourceSpent);

			BossHpBeforeStep = BossHpNow;
			ResourceBeforeCooldown = AliceCombat->GetResourcePercent();
			if (!Chat->SendChatMessage(TEXT("艾莉，爆破")))
			{
				return Finish(TEXT("Failed to send burst cooldown check ('艾莉，爆破')."));
			}
			SetStage(EStage::CooldownReject);
			return true;
		}
		case EStage::CooldownReject:
		{
			if (Now - StageStartedAt < 2.5) { return true; }
			const float BossHpNow = ReadActorGasHealth(Boss);
			const float ResNow = AliceCombat->GetResourcePercent();
			if (BossHpNow < BossHpBeforeStep - 0.1f || ResNow < ResourceBeforeCooldown - 0.1f)
			{
				return Finish(TEXT("Cooldown check unexpectedly dealt damage or spent resource."));
			}
			UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_MAIN_SMOKE_COOLDOWN_OK"));
			Director->EndBossCombat(true);
			Combat->EndCombatEncounter();
			SetStage(EStage::Cleanup);
			return true;
		}
		case EStage::Cleanup:
		{
			PendingReceiptsAtEnd = Recovery->GetPendingReceiptCount();
			if (PendingReceiptsAtEnd > 0 && Now - StageStartedAt < 10.0)
			{
				return true;
			}
			if (PendingReceiptsAtEnd != 0)
			{
				return Finish(TEXT("Recovery outbox still had unconfirmed receipts after 10s."));
			}
			Chat->ResetConversation();
			return Finish();
		}
		}
		return true;
	}

	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<AAesirLevelFlowDirector> Director;
	TWeakObjectPtr<AAesirCompanionCharacter> Alice;
	const double StartedAt;
	double StageStartedAt;
	EStage Stage = EStage::Menu;
	FVector WaitAnchor = FVector::ZeroVector;
	FVector FollowStartLoc = FVector::ZeroVector;
	FVector AliceApproachOrigin = FVector::ZeroVector;
	float FollowStartDist = 0.0f;
	float WaitDriftCm = 0.0f;
	float FollowMovedCm = 0.0f;
	float ApproachMovedCm = 0.0f;
	float BossHpBeforeStep = 0.0f;
	float ResourceBeforeBurst = 0.0f;
	float ResourceBeforeCooldown = 0.0f;
	float BasicDamageDealt = 0.0f;
	float BurstDamageDealt = 0.0f;
	float BurstResourceSpent = 0.0f;
	int32 PendingReceiptsAtEnd = -1;
	bool bSkippedOpening = false;
	bool bFinished = false;
};

TSharedPtr<FRun> ActiveRun;

FAutoConsoleCommandWithWorld RunCommand(
	TEXT("Aesir.Companion.MainSmoke"),
	TEXT("Verify Alice exploration wait/follow, NavMesh basic_attack approach, burst, cooldown, and SQL receipts on /Game/Main."),
	FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
	{
		if (GIsEditor || !World || World->WorldType != EWorldType::Game ||
			World->GetOutermost()->GetName() != TEXT("/Game/Main") || !World->GetGameInstance())
		{
			UE_LOG(LogAesirWarden, Error, TEXT("COMPANION_MAIN_SMOKE_FAIL: run Aesir.Companion.MainSmoke in standalone /Game/Main."));
			FPlatformMisc::RequestExitWithStatus(false, 1);
			return;
		}
		if (!ActiveRun)
		{
			ActiveRun = MakeShared<FRun>(World);
			ActiveRun->Begin();
		}
	}));
}

#endif
