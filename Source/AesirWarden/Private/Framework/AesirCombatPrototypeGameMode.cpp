// Copyright Epic Games, Inc. All Rights Reserved.

#include "Framework/AesirCombatPrototypeGameMode.h"
#include "Characters/Enemy/AesirEnemyCharacter.h"
#include "Combat/AesirHealthComponent.h"
#include "Kismet/GameplayStatics.h"
#include "EngineUtils.h"
#include "Framework/Flow/AesirLevelFlowDirector.h"
#include "Services/Companion/CompanionChatSubsystem.h"
#include "TimerManager.h"

AAesirCombatPrototypeGameMode::AAesirCombatPrototypeGameMode()
{
}

void AAesirCombatPrototypeGameMode::BeginPlay()
{
	Super::BeginPlay(); //NOTE: 不同 Actor 的 BeginPlay 顺序不应被依赖
	
	if (APawn* PlayerPawn = UGameplayStatics::GetPlayerPawn(this, 0))
	{
		if (UAesirHealthComponent* PlayerHealth =
			PlayerPawn->FindComponentByClass<UAesirHealthComponent>())
		{
			PlayerHealth->OnDeath.AddUniqueDynamic(
				this,
				&AAesirCombatPrototypeGameMode::HandlePlayerDeath);
			LastPlayerHealth = PlayerHealth->GetCurrentHealth();
		}
	}
	
	TArray<AActor*> FoundEnemies;

	UGameplayStatics::GetAllActorsOfClass(
		this,
		AAesirEnemyCharacter::StaticClass(),
		FoundEnemies);

	RemainingEnemies = 0;

	for (AActor* EnemyActor : FoundEnemies)
	{
		if (!IsValid(EnemyActor))
			continue;

		UAesirHealthComponent* EnemyHealth =
			EnemyActor->FindComponentByClass<UAesirHealthComponent>();

		if (!IsValid(EnemyHealth))
			continue;

		EnemyHealth->OnDeath.AddUniqueDynamic(
			this,
			&AAesirCombatPrototypeGameMode::HandleEnemyDeath);

		++RemainingEnemies;
		LastEnemyHealth.Add(EnemyActor, EnemyHealth->GetCurrentHealth());
	}
	GetWorldTimerManager().SetTimer(CompanionEncounterTimer, this,
		&AAesirCombatPrototypeGameMode::MonitorCompanionEncounter, 0.2f, true);
}

void AAesirCombatPrototypeGameMode::MonitorCompanionEncounter()
{
	if (MatchResult != EAesirMatchResult::None) { return; }
	AAesirLevelFlowDirector* Flow = nullptr;
	for (TActorIterator<AAesirLevelFlowDirector> It(GetWorld()); It; ++It) { Flow = *It; break; }
	if (!Flow) { return; }
	APawn* Player = UGameplayStatics::GetPlayerPawn(this, 0);
	const UAesirHealthComponent* PlayerHealth = Player ? Player->FindComponentByClass<UAesirHealthComponent>() : nullptr;
	const float CurrentPlayerHealth = PlayerHealth ? PlayerHealth->GetCurrentHealth() : 0.0f;
	const bool bPlayerDamaged = CurrentPlayerHealth > 0.0f && CurrentPlayerHealth < LastPlayerHealth;
	LastPlayerHealth = CurrentPlayerHealth;
	AActor* NearestLivingEnemy = nullptr;
	float NearestDistanceSquared = FMath::Square(2300.0f);
	for (auto& Entry : LastEnemyHealth)
	{
		AActor* Enemy = Entry.Key.Get();
		const UAesirHealthComponent* Health = Enemy ? Enemy->FindComponentByClass<UAesirHealthComponent>() : nullptr;
		if (!Health) { continue; }
		const float CurrentHealth = Health->GetCurrentHealth();
		if (Flow->GetFlowState() == EAesirLevelFlowState::Exploration && CurrentHealth > 0.0f &&
			CurrentHealth < Entry.Value) { PendingEncounterBoss = Enemy; }
		Entry.Value = CurrentHealth;
		if (Player && CurrentHealth > 0.0f)
		{
			const float DistanceSquared = FVector::DistSquared(Player->GetActorLocation(), Enemy->GetActorLocation());
			if (DistanceSquared < NearestDistanceSquared)
			{
				NearestDistanceSquared = DistanceSquared;
				NearestLivingEnemy = Enemy;
			}
		}
	}
	if (Flow->GetFlowState() != EAesirLevelFlowState::Exploration) { return; }
	if (bPlayerDamaged && !PendingEncounterBoss.IsValid()) { PendingEncounterBoss = NearestLivingEnemy; }
	if (PendingEncounterBoss.IsValid() && Flow->BeginBossCombat(PendingEncounterBoss.Get()))
	{
		PendingEncounterBoss.Reset();
	}
}

void AAesirCombatPrototypeGameMode::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	GetWorldTimerManager().ClearTimer(CompanionEncounterTimer);
	Super::EndPlay(EndPlayReason);
}

void AAesirCombatPrototypeGameMode::HandlePlayerDeath(AController* InstigatedBy, AActor* DamageCauser)
{
	FinishCombat(EAesirMatchResult::Defeat);
}

void AAesirCombatPrototypeGameMode::HandleEnemyDeath(AController* InstigatedBy, AActor* DamageCauser)
{
	if (MatchResult != EAesirMatchResult::None)
		return;

	RemainingEnemies = FMath::Max(RemainingEnemies - 1, 0);

	if (RemainingEnemies == 0)
		FinishCombat(EAesirMatchResult::Victory);
}

void AAesirCombatPrototypeGameMode::FinishCombat(EAesirMatchResult NewResult)
{
	if (MatchResult != EAesirMatchResult::None ||
		NewResult == EAesirMatchResult::None)
		return;

	MatchResult = NewResult;
	for (TActorIterator<AAesirLevelFlowDirector> It(GetWorld()); It; ++It) { It->EndBossCombat(false); break; }
	OnCombatEnded(MatchResult);
}
