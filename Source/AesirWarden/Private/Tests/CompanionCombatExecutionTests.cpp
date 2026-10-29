#if WITH_DEV_AUTOMATION_TESTS

#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "Abilities/AesirAttributeSet.h"
#include "Abilities/Companion/AesirCompanionAttributeSet.h"
#include "AbilitySystemComponent.h"
#include "AIController.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Characters/Enemy/AesirEnemyCharacter.h"
#include "Combat/AesirHealthComponent.h"
#include "Combat/AesirCombatStateComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Framework/Flow/AesirLevelFlowDirector.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "TimerManager.h"
#include "UObject/UnrealType.h"

namespace CompanionCombatExecutionTests
{
struct FFixture
{
	UGameInstance* Instance = nullptr;
	UWorld* World = nullptr;
	AAesirCompanionCharacter* Companion = nullptr;
	AAesirEnemyCharacter* Enemy = nullptr;
	UAesirCompanionCombatComponent* Executor = nullptr;
	CompanionScoped::FBinding Binding;
	TArray<FString> Results;
	TArray<FString> Reasons;
	bool bReady = false;

	FFixture()
	{
		Instance = NewObject<UGameInstance>(GEngine);
		Instance->AddToRoot();
		Instance->InitializeStandalone(MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("CompanionCombatTest")));
		World = Instance->GetWorld();
		if (!World) { return; }
		World->CreateAISystem();
		World->InitializeActorsForPlay(FURL());
		FActorSpawnParameters Spawn;
		Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Companion = World->SpawnActor<AAesirCompanionCharacter>(FVector(0, 0, 100), FRotator::ZeroRotator, Spawn);
		AAIController* Controller = World->SpawnActor<AAIController>(Spawn);
		FActorSpawnParameters EnemySpawn = Spawn;
		EnemySpawn.bDeferConstruction = true;
		Enemy = World->SpawnActor<AAesirEnemyCharacter>(AAesirEnemyCharacter::StaticClass(), FVector(200, 0, 100), FRotator::ZeroRotator, EnemySpawn);
		if (!Companion || !Controller || !Enemy) { return; }
		Enemy->AutoPossessAI = EAutoPossessAI::Disabled;
		Enemy->FinishSpawning(Enemy->GetActorTransform());
		Controller->Possess(Companion);
		Companion->DispatchBeginPlay();
		Enemy->DispatchBeginPlay();
		Companion->GetCharacterMovement()->DisableMovement();
		Enemy->GetCharacterMovement()->DisableMovement();
		Executor = Companion->GetCompanionCombatComponent();
		Binding.GameId = TEXT("aesir");
		Binding.PlayerId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Binding.SaveId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Binding.CompanionId = TEXT("companion.alice");
		Binding.ServiceInstanceId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Binding.RunId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Binding.RunBindingId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Binding.MemoryEpoch = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Binding.EncounterId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Binding.ControlRevision = 2;
		Binding.EncounterRevision = 1;
		Executor->SetCombatContext(Binding, Enemy, 7);
		Executor->OnExecutionReported.AddLambda([this](const CompanionCombat::FDirective&, const FString& Result, const FString& Reason)
		{
			Results.Add(Result);
			Reasons.Add(Reason);
		});
		bReady = true;
	}

	~FFixture()
	{
		if (Executor) { Executor->OnExecutionReported.Clear(); }
		if (World)
		{
			for (AActor* Actor : FActorRange(World)) { Actor->RouteEndPlay(EEndPlayReason::LevelTransition); }
		}
		Instance->Shutdown();
		if (World) { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); }
		Instance->RemoveFromRoot();
	}

	CompanionCombat::FDirective Directive(const FString& Source = TEXT("player_command"), bool bExplosion = false) const
	{
		CompanionCombat::FDirective Value;
		Value.Binding = Binding;
		Value.RequestId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Value.SnapshotId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Value.DirectiveId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
		Value.AgentId = TEXT("companion.alice");
		Value.Domain = TEXT("combat");
		Value.ActionType = bExplosion ? TEXT("burst") : TEXT("basic_attack");
		Value.AbilityId = bExplosion ? TEXT("ability.alice.explosion") : TEXT("ability.alice.basic_attack");
		Value.TargetId = TEXT("encounter.primary_hostile");
		Value.Source = Source;
		Value.PolicyRevision = TEXT("test-policy");
		Value.ValidUntilSeconds = FPlatformTime::Seconds() + 30.0;
		Value.ContextGeneration = 7;
		return Value;
	}

	float Health() const { return Enemy->GetAbilitySystemComponent()->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()); }
	float Resource() const { return Companion->GetAbilitySystemComponent()->GetNumericAttribute(UAesirCompanionAttributeSet::GetResourceAttribute()); }
};

struct FAttackCase
{
	TSharedPtr<FFixture> Fixture;
	CompanionCombat::FDirective Directive;
	FAutomationTestBase* Test = nullptr;
	float ExpectedHealth = 88.0f;
	float ExpectedResource = 100.0f;
	int32 Frames = 0;
	bool bCancelled = false;
	bool bContextEnded = false;
};
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FCheckCompanionCombatDamage, TSharedPtr<CompanionCombatExecutionTests::FAttackCase>, Case);
bool FCheckCompanionCombatDamage::Update()
{
	using namespace CompanionCombatExecutionTests;
	FFixture& Fixture = *Case->Fixture;
	Fixture.World->GetTimerManager().Tick(0.1f);
	if (++Case->Frames < 8) { return false; }
	Case->Test->TestEqual(TEXT("The actual GAS target health matches applied damage"), Fixture.Health(), Case->ExpectedHealth);
	Case->Test->TestEqual(TEXT("The companion resource pays its actual ability cost once"), Fixture.Resource(), Case->ExpectedResource);
	Case->Test->TestEqual(TEXT("Exactly one accepted and one terminal execution are reported"), Fixture.Results.Num(), 2);
	if (Fixture.Results.Num() == 2)
	{
		Case->Test->TestEqual(TEXT("Receipt begins with received, before damage"), Fixture.Results[0], FString(TEXT("accepted")));
		Case->Test->TestEqual(TEXT("The terminal result reflects real execution or cancellation"), Fixture.Results[1], FString(Case->bCancelled ? TEXT("cancelled") : TEXT("executed")));
	}
	if (!Case->bCancelled && !Case->bContextEnded)
	{
		Case->Test->TestTrue(TEXT("Replaying the completed directive remains idempotent"), Fixture.Executor->ExecuteDirective(Case->Directive));
		Case->Test->TestEqual(TEXT("A completed replay causes no additional damage"), Fixture.Health(), Case->ExpectedHealth);
		Case->Test->TestEqual(TEXT("A completed replay creates no extra terminal receipt"), Fixture.Results.Num(), 2);
		CompanionCombat::FDirective Cooldown = Fixture.Directive(Case->Directive.Source,
			Case->Directive.AbilityId == TEXT("ability.alice.explosion"));
		Case->Test->TestFalse(TEXT("A different directive cannot bypass the actual ability cooldown"), Fixture.Executor->ExecuteDirective(Cooldown));
		Case->Test->TestEqual(TEXT("Cooldown rejection is explicit"), Fixture.Reasons.Last(), FString(TEXT("ABILITY_COOLDOWN")));
		Case->Test->TestEqual(TEXT("Cooldown rejection adds no damage"), Fixture.Health(), Case->ExpectedHealth);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatRealDamageTest,
	"Aesir.Companion.Combat.Execution.RealDamageAndDedup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCompanionCombatRealDamageTest::RunTest(const FString&)
{
	using namespace CompanionCombatExecutionTests;
	for (const FString Source : {TEXT("player_command"), TEXT("autonomy"), TEXT("event"), TEXT("fallback")})
	{
		TSharedPtr<FAttackCase> Case = MakeShared<FAttackCase>();
		Case->Fixture = MakeShared<FFixture>();
		Case->Test = this;
		if (!TestTrue(TEXT("GAS world fixture initializes"), Case->Fixture->bReady)) { return false; }
		const bool bExplosion = Source == TEXT("event");
		Case->Directive = Case->Fixture->Directive(Source, bExplosion);
		Case->ExpectedHealth = bExplosion ? 65.0f : 88.0f;
		Case->ExpectedResource = bExplosion ? 80.0f : 100.0f;
		TestTrue(TEXT("Every published combat source can activate a supported real ability"), Case->Fixture->Executor->ExecuteDirective(Case->Directive));
		TestTrue(TEXT("Duplicate while winding up is consumed without another ability activation"), Case->Fixture->Executor->ExecuteDirective(Case->Directive));
		TestEqual(TEXT("Accepted alone never claims damage before the GAS timer"), Case->Fixture->Health(), 100.0f);
		ADD_LATENT_AUTOMATION_COMMAND(FCheckCompanionCombatDamage(Case));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatCancelTest,
	"Aesir.Companion.Combat.Execution.CancelBeforeHit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCompanionCombatCancelTest::RunTest(const FString&)
{
	using namespace CompanionCombatExecutionTests;
	TSharedPtr<FAttackCase> Case = MakeShared<FAttackCase>();
	Case->Fixture = MakeShared<FFixture>();
	Case->Test = this;
	if (!TestTrue(TEXT("GAS world fixture initializes"), Case->Fixture->bReady)) { return false; }
	Case->Directive = Case->Fixture->Directive(TEXT("player_command"), true);
	Case->ExpectedHealth = 100.0f;
	Case->ExpectedResource = 80.0f;
	Case->bCancelled = true;
	TestTrue(TEXT("Explosion is accepted before encounter ends"), Case->Fixture->Executor->ExecuteDirective(Case->Directive));
	Case->Fixture->Executor->ResetCombatContext(TEXT("ENCOUNTER_ENDED"));
	Case->Fixture->Executor->ResetCombatContext(TEXT("WORLD_ENDED"));
	ADD_LATENT_AUTOMATION_COMMAND(FCheckCompanionCombatDamage(Case));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatGateTest,
	"Aesir.Companion.Combat.Execution.RejectUnsafeDirectives",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCompanionCombatGateTest::RunTest(const FString&)
{
	using namespace CompanionCombatExecutionTests;
	FFixture Fixture;
	if (!TestTrue(TEXT("GAS world fixture initializes"), Fixture.bReady)) { return false; }
	auto Reject = [this, &Fixture](CompanionCombat::FDirective Directive, const TCHAR* Reason)
	{
		TestFalse(TEXT("Unsafe directive cannot activate a GAS ability"), Fixture.Executor->ExecuteDirective(Directive));
		TestEqual(TEXT("Rejection has an explicit reason"), Fixture.Reasons.Last(), FString(Reason));
		TestEqual(TEXT("Rejected directive never damages the target"), Fixture.Health(), 100.0f);
		TestEqual(TEXT("Rejected directive never spends resource"), Fixture.Resource(), 100.0f);
	};
	auto Directive = Fixture.Directive();
	Directive.AbilityId = TEXT("ability.alice.shield");
	Reject(Directive, TEXT("ABILITY_NOT_SUPPORTED"));
	Directive = Fixture.Directive(); Directive.Source = TEXT("untrusted");
	Reject(Directive, TEXT("ABILITY_NOT_SUPPORTED"));
	Directive = Fixture.Directive(); Directive.Binding.RunBindingId = TEXT("old-binding");
	Reject(Directive, TEXT("CONTEXT_STALE"));
	Directive = Fixture.Directive(); Directive.ContextGeneration--;
	Reject(Directive, TEXT("CONTEXT_STALE"));
	Directive = Fixture.Directive(); Directive.ValidUntilSeconds = FPlatformTime::Seconds() - 1;
	Reject(Directive, TEXT("DIRECTIVE_EXPIRED"));
	Directive = Fixture.Directive(); Directive.TargetId = TEXT("party.player");
	Reject(Directive, TEXT("TARGET_UNAVAILABLE"));
	Fixture.Enemy->SetActorLocation(FVector(2000, 0, 100));
	Reject(Fixture.Directive(), TEXT("APPROACH_MOVEMENT_UNAVAILABLE"));
	Fixture.Enemy->SetActorLocation(FVector(200, 0, 100));
	Fixture.Enemy->FindComponentByClass<UAesirHealthComponent>()->SetInvulnerable(true);
	Reject(Fixture.Directive(), TEXT("TARGET_NOT_DAMAGEABLE"));
	Fixture.Enemy->FindComponentByClass<UAesirHealthComponent>()->SetInvulnerable(false);
	UAesirCombatStateComponent* State = NewObject<UAesirCombatStateComponent>(Fixture.Companion);
	Fixture.Companion->AddInstanceComponent(State);
	State->RegisterComponent();
	State->SetCombatState(EAesirCombatState::Stunned);
	Reject(Fixture.Directive(), TEXT("COMPANION_UNINTERRUPTIBLE"));
	State->SetCombatState(EAesirCombatState::Idle);
	Fixture.Companion->GetAbilitySystemComponent()->SetNumericAttributeBase(UAesirCompanionAttributeSet::GetResourceAttribute(), 0.0f);
	TestFalse(TEXT("An explosion cannot activate without enough resource"), Fixture.Executor->ExecuteDirective(Fixture.Directive(TEXT("player_command"), true)));
	TestEqual(TEXT("Resource rejection is explicit"), Fixture.Reasons.Last(), FString(TEXT("INSUFFICIENT_RESOURCE")));
	TestEqual(TEXT("Resource rejection never creates damage"), Fixture.Health(), 100.0f);
	// A delayed combat response must stay inert after the authored flow has returned to exploration.
	AAesirLevelFlowDirector* Flow = Fixture.World->SpawnActor<AAesirLevelFlowDirector>();
	FEnumProperty* Phase = FindFProperty<FEnumProperty>(AAesirLevelFlowDirector::StaticClass(), TEXT("CurrentState"));
	if (TestNotNull(TEXT("Authored flow phase property exists"), Phase))
	{
		Phase->GetUnderlyingProperty()->SetIntPropertyValue(Phase->ContainerPtrToValuePtr<void>(Flow),
			static_cast<int64>(EAesirLevelFlowState::Exploration));
		TestFalse(TEXT("A late combat directive cannot execute during exploration"), Fixture.Executor->ExecuteDirective(Fixture.Directive()));
		TestEqual(TEXT("The late phase rejection is explicit"), Fixture.Reasons.Last(), FString(TEXT("ENCOUNTER_NOT_ACTIVE")));
		TestEqual(TEXT("Phase rejection never damages a target"), Fixture.Health(), 100.0f);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompanionCombatLethalTest,
	"Aesir.Companion.Combat.Execution.LethalHitClosesEncounter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCompanionCombatLethalTest::RunTest(const FString&)
{
	using namespace CompanionCombatExecutionTests;
	TSharedPtr<FAttackCase> Case = MakeShared<FAttackCase>();
	Case->Fixture = MakeShared<FFixture>();
	Case->Test = this;
	if (!TestTrue(TEXT("GAS world fixture initializes"), Case->Fixture->bReady)) { return false; }
	Case->Directive = Case->Fixture->Directive(TEXT("event"), true);
	Case->ExpectedHealth = 0.0f;
	Case->ExpectedResource = 80.0f;
	Case->bContextEnded = true;
	UAbilitySystemComponent* TargetASC = Case->Fixture->Enemy->GetAbilitySystemComponent();
	TargetASC->SetNumericAttributeBase(UAesirAttributeSet::GetHealthAttribute(), 20.0f);
	// Mirrors the flow director ending an encounter synchronously in the target death callback.
	const TWeakObjectPtr<UAesirCompanionCombatComponent> Executor = Case->Fixture->Executor;
	TargetASC->GetGameplayAttributeValueChangeDelegate(UAesirAttributeSet::GetHealthAttribute())
		.AddLambda([Executor](const FOnAttributeChangeData& Change)
		{
			if (Change.NewValue <= 0.0f && Executor.IsValid()) { Executor->ResetCombatContext(TEXT("ENCOUNTER_ENDED")); }
		});
	TestTrue(TEXT("Lethal explosion activates"), Case->Fixture->Executor->ExecuteDirective(Case->Directive));
	ADD_LATENT_AUTOMATION_COMMAND(FCheckCompanionCombatDamage(Case));
	return true;
}

#endif
