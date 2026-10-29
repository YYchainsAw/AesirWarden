#if WITH_DEV_AUTOMATION_TESTS

#include "AI/Companion/AesirCompanionCombatComponent.h"

#include "Abilities/AesirAttributeSet.h"
#include "Abilities/Companion/AesirCompanionAttributeSet.h"
#include "AbilitySystemComponent.h"
#include "AIController.h"
#include "BehaviorTree/BehaviorTree.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "BehaviorTree/BlackboardData.h"
#include "BehaviorTree/Composites/BTComposite_Sequence.h"
#include "BehaviorTree/Tasks/BTTask_Wait.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Characters/Enemy/AesirEnemyCharacter.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Navigation/PathFollowingComponent.h"
#include "NavigationData.h"
#include "TimerManager.h"

namespace CompanionCombatApproachTests
{
struct FFixture
{
	UGameInstance* Instance = nullptr;
	UWorld* World = nullptr;
	AAesirCompanionCharacter* Companion = nullptr;
	AAesirEnemyCharacter* Enemy = nullptr;
	AAIController* Controller = nullptr;
	UAesirCompanionCombatComponent* Executor = nullptr;
	UPathFollowingComponent* Following = nullptr;
	CompanionScoped::FBinding Binding;
	TArray<FString> Results;
	TArray<FString> Reasons;
	TArray<CompanionCombat::FDirective> ReportedDirectives;
	bool bReady = false;

	FFixture()
	{
		Instance = NewObject<UGameInstance>(GEngine);
		Instance->AddToRoot();
		Instance->InitializeStandalone(MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("CompanionApproachTest")));
		World = Instance->GetWorld();
		if (!World) { return; }
		World->CreateAISystem();
		World->InitializeActorsForPlay(FURL());
		FActorSpawnParameters Spawn;
		Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Companion = World->SpawnActor<AAesirCompanionCharacter>(FVector(0, 0, 100), FRotator::ZeroRotator, Spawn);
		Controller = World->SpawnActor<AAIController>(Spawn);
		Spawn.bDeferConstruction = true;
		Enemy = World->SpawnActor<AAesirEnemyCharacter>(AAesirEnemyCharacter::StaticClass(), FVector(1000, 0, 100), FRotator::ZeroRotator, Spawn);
		if (!Companion || !Controller || !Enemy) { return; }
		Enemy->AutoPossessAI = EAutoPossessAI::Disabled;
		Enemy->FinishSpawning(Enemy->GetActorTransform());
		Controller->Possess(Companion);
		Companion->DispatchBeginPlay();
		Enemy->DispatchBeginPlay();
		Companion->GetCharacterMovement()->SetMovementMode(MOVE_Walking);
		Enemy->GetCharacterMovement()->DisableMovement();
		Executor = Companion->GetCompanionCombatComponent();
		Following = Controller->GetPathFollowingComponent();
		Binding.GameId = TEXT("aesir");
		Binding.CompanionId = TEXT("companion.alice");
		Binding.PlayerId = NewId(); Binding.SaveId = NewId();
		Binding.ServiceInstanceId = NewId(); Binding.MemoryEpoch = NewId();
		Binding.RunId = NewId(); Binding.RunBindingId = NewId(); Binding.EncounterId = NewId();
		Binding.ControlRevision = 2; Binding.EncounterRevision = 1;
		Executor->SetCombatContext(Binding, Enemy, 7);
		Executor->OnExecutionReported.AddLambda([this](const CompanionCombat::FDirective& Directive, const FString& Result, const FString& Reason)
		{
			ReportedDirectives.Add(Directive); Results.Add(Result); Reasons.Add(Reason);
		});
		bReady = Executor && Following;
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

	static FString NewId() { return FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens); }
	CompanionCombat::FDirective Directive() const
	{
		CompanionCombat::FDirective Value;
		Value.Binding = Binding;
		Value.RequestId = NewId(); Value.SnapshotId = NewId(); Value.DirectiveId = NewId();
		Value.AgentId = TEXT("companion.alice"); Value.Domain = TEXT("combat");
		Value.ActionType = TEXT("basic_attack"); Value.AbilityId = TEXT("ability.alice.basic_attack");
		Value.TargetId = TEXT("encounter.primary_hostile"); Value.Source = TEXT("player_command");
		Value.PolicyRevision = TEXT("approach-test-policy"); Value.ContextGeneration = 7;
		Value.ValidUntilSeconds = FPlatformTime::Seconds() + 8.0;
		return Value;
	}

	FAIRequestID ScriptedMove(const FVector& Goal)
	{
		// A real engine path-following request, using a synthetic path rather than a NavMesh.
		// These tests prove request ownership and combat transitions, not route generation.
		const TArray<FVector> Points = {Companion->GetActorLocation(), Goal};
		FNavPathSharedPtr Path = MakeShared<FNavigationPath, ESPMode::ThreadSafe>(Points);
		FAIMoveRequest Move;
		Move.SetGoalLocation(Goal); Move.SetUsePathfinding(false);
		Move.SetAcceptanceRadius(40.0f);
		Move.SetReachTestIncludesAgentRadius(false); Move.SetReachTestIncludesGoalRadius(false);
		return Following->RequestMove(Move, Path);
	}

	float Health() const { return Enemy->GetAbilitySystemComponent()->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()); }
	float Resource() const { return Companion->GetAbilitySystemComponent()->GetNumericAttribute(UAesirCompanionAttributeSet::GetResourceAttribute()); }
};

struct FVerification
{
	TSharedPtr<FFixture> Fixture;
	FAutomationTestBase* Test = nullptr;
	CompanionCombat::FDirective Directive;
	TFunction<void()> BeforeTimers;
	double WaitUntil = 0.0;
	float ExpectedHealth = 100.0f;
	FString ExpectedTerminal;
	int32 Frames = 0;
};
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FVerifyCompanionApproachResult, TSharedPtr<CompanionCombatApproachTests::FVerification>, Case);
bool FVerifyCompanionApproachResult::Update()
{
	if (FPlatformTime::Seconds() < Case->WaitUntil) { return false; }
	if (Case->BeforeTimers) { Case->BeforeTimers(); Case->BeforeTimers = nullptr; }
	Case->Fixture->World->GetTimerManager().Tick(0.1f);
	if (++Case->Frames < 8) { return false; }
	const auto& Fixture = *Case->Fixture;
	Case->Test->TestEqual(TEXT("Only a successful arrival causes actual GAS health loss"), Fixture.Health(), Case->ExpectedHealth);
	Case->Test->TestEqual(TEXT("Basic attack does not consume companion resource"), Fixture.Resource(), 100.0f);
	Case->Test->TestEqual(TEXT("Accepted is followed by exactly one terminal result"), Fixture.Results.Num(), 2);
	if (Fixture.Results.Num() == 2)
	{
		Case->Test->TestEqual(TEXT("Acceptance is not execution"), Fixture.Results[0], FString(TEXT("accepted")));
		Case->Test->TestEqual(TEXT("The actual terminal result matches the transition"), Fixture.Results[1], Case->ExpectedTerminal);
	}
	for (const auto& Reported : Fixture.ReportedDirectives)
	{
		Case->Test->TestEqual(TEXT("Movement and terminal feedback retain the original request"), Reported.RequestId, Case->Directive.RequestId);
		Case->Test->TestEqual(TEXT("Movement and terminal feedback retain the original directive"), Reported.DirectiveId, Case->Directive.DirectiveId);
		Case->Test->TestEqual(TEXT("Approach never extends the first-send deadline"), Reported.ValidUntilSeconds, Case->Directive.ValidUntilSeconds);
	}
	Case->Test->TestFalse(TEXT("The approach owns no movement after its terminal result"), Fixture.Executor->IsApproachingTarget());
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FCompanionCombatApproachTest,
	"Aesir.Companion.Combat.Approach", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FCompanionCombatApproachTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Case : {TEXT("ArriveAndExecute"), TEXT("CancelBeforeArrival"), TEXT("OriginalDeadlineExpiry"),
		TEXT("TargetLost"), TEXT("ForeignCallbackIgnored"), TEXT("ReplacementMoveOwnership"),
		TEXT("NoNavigationFailure"), TEXT("PathFailure"), TEXT("ApproachTimeout"), TEXT("BehaviorTreePauseOwnership"),
		TEXT("LateSuccessAfterReplacement"), TEXT("CompletionAfterDeadline"), TEXT("CompletionAfterTimeout")})
	{
		Names.Add(Case); Commands.Add(Case);
	}
}

bool FCompanionCombatApproachTest::RunTest(const FString& Parameters)
{
	using namespace CompanionCombatApproachTests;
	TSharedPtr<FVerification> Case = MakeShared<FVerification>();
	Case->Fixture = MakeShared<FFixture>(); Case->Test = this;
	if (!TestTrue(TEXT("Isolated approach/GAS fixture initializes"), Case->Fixture->bReady)) { return false; }
	FFixture& Fixture = *Case->Fixture;
	UAesirCompanionCombatComponent* Executor = Fixture.Executor;
	Case->Directive = Fixture.Directive();
	Case->ExpectedTerminal = TEXT("rejected");
	if (Parameters == TEXT("OriginalDeadlineExpiry") || Parameters == TEXT("CompletionAfterDeadline"))
	{
		Case->Directive.ValidUntilSeconds = FPlatformTime::Seconds() + 0.05;
	}

	if (Parameters == TEXT("BehaviorTreePauseOwnership"))
	{
		UBehaviorTree* Tree = NewObject<UBehaviorTree>(Fixture.Controller);
		Tree->BlackboardAsset = NewObject<UBlackboardData>(Tree);
		Tree->RootNode = NewObject<UBTComposite_Sequence>(Tree);
		FBTCompositeChild& Child = Tree->RootNode->Children.AddDefaulted_GetRef();
		Child.ChildTask = NewObject<UBTTask_Wait>(Tree);
		if (!TestTrue(TEXT("The runtime fixture starts a real behavior tree"), Fixture.Controller->RunBehaviorTree(Tree))) { return false; }
		UBehaviorTreeComponent* Brain = Cast<UBehaviorTreeComponent>(Fixture.Controller->GetBrainComponent());
		if (!TestTrue(TEXT("The real behavior tree has started"), Brain && Brain->TreeHasBeenStarted())) { return false; }
		Executor->PauseDefaultBehavior();
		TestTrue(TEXT("Combat owns the pause it created"), Executor->bOwnsBrainPause);
		TestTrue(TEXT("The actual behavior tree reports paused"), Brain->IsPaused());
		TestFalse(TEXT("UE behavior trees report not running while paused"), Brain->IsRunning());
		Executor->RestoreBehavior();
		TestFalse(TEXT("Combat restores a behavior tree that it paused"), Brain->IsPaused());
		TestTrue(TEXT("Restoration keeps the same tree started"), Brain->TreeHasBeenStarted());
		Brain->PauseLogic(TEXT("External test owner"));
		Executor->PauseDefaultBehavior();
		Executor->RestoreBehavior();
		TestTrue(TEXT("Combat cannot resume another owner's prior pause"), Brain->IsPaused());
		Brain->ResumeLogic(TEXT("External test owner done"));
		Executor->PauseDefaultBehavior();
		Brain->StopTree(EBTStopMode::Forced);
		Executor->RestoreBehavior();
		TestFalse(TEXT("Restoration cannot restart a behavior tree stopped by another owner"), Brain->TreeHasBeenStarted());
		return true;
	}

	if (Parameters == TEXT("NoNavigationFailure"))
	{
		TestFalse(TEXT("A real navigation request cannot invent a route without NavMesh"), Executor->ExecuteDirective(Case->Directive));
		TestEqual(TEXT("Missing route is reported explicitly"), Fixture.Reasons.Last(), FString(TEXT("APPROACH_NO_PATH")));
		TestFalse(TEXT("Failed navigation leaves no pending ability"), Executor->PendingDirective.IsSet());
		ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionApproachResult(Case));
		return true;
	}

	const FAIRequestID MoveId = Fixture.ScriptedMove(Fixture.Enemy->GetActorLocation());
	if (!TestTrue(TEXT("Real path-following request accepts the scripted route"), MoveId.IsValid())) { return false; }
	// Inject the captured, already-accepted approach boundary. Arrival is simulated by
	// moving the enemy; all activation, windup, damage and terminal reporting are real.
	Executor->PendingDirective = Case->Directive;
	Executor->ApproachController = Fixture.Controller; Executor->ApproachPathFollowing = Fixture.Following;
	Executor->ApproachRequestId = MoveId; Executor->ApproachStartedAt = FPlatformTime::Seconds();
	Executor->bApproachingTarget = true;
	if (Parameters != TEXT("ReplacementMoveOwnership") && Parameters != TEXT("LateSuccessAfterReplacement"))
	{
		Executor->ApproachFinishedHandle = Fixture.Following->OnRequestFinished.AddUObject(
			Executor, &UAesirCompanionCombatComponent::HandleApproachFinished);
	}
	Executor->Report(Case->Directive, TEXT("accepted"), TEXT("DIRECTIVE_RECEIVED"));
	TestEqual(TEXT("Accepting an out-of-range instruction causes no damage"), Fixture.Health(), 100.0f);
	TestEqual(TEXT("Moving does not spend ability resources"), Fixture.Resource(), 100.0f);
	TestFalse(TEXT("GAS has not started while approaching"), Executor->IsExecutingCombatAbility());
	TestEqual(TEXT("The ability is blocked while its directive is approaching"),
		Executor->GetAbilityStates().FindRef(TEXT("ability.alice.basic_attack")), FString(TEXT("blocked")));
	TestTrue(TEXT("Duplicate directive during movement is consumed idempotently"), Executor->ExecuteDirective(Case->Directive));
	TestEqual(TEXT("Duplicate does not replace the owned move"), Fixture.Following->GetCurrentRequestId().GetID(), MoveId.GetID());
	TestEqual(TEXT("Duplicate creates no additional accepted receipt"), Fixture.Results.Num(), 1);
	TestEqual(TEXT("Duplicate preserves the original deadline"), Executor->PendingDirective->ValidUntilSeconds, Case->Directive.ValidUntilSeconds);

	if (Parameters == TEXT("ArriveAndExecute"))
	{
		Fixture.Enemy->SetActorLocation(FVector(200, 0, 100));
		Executor->UpdateApproach();
		TestTrue(TEXT("Entering actual range starts the real GAS ability"), Executor->IsExecutingCombatAbility());
		TestEqual(TEXT("GAS startup still does not claim damage before windup"), Fixture.Health(), 100.0f);
		Case->ExpectedHealth = 88.0f; Case->ExpectedTerminal = TEXT("executed");
	}
	else if (Parameters == TEXT("CancelBeforeArrival"))
	{
		Executor->ResetCombatContext(TEXT("USER_CANCELLED"));
		TestEqual(TEXT("Cancellation keeps its explicit reason"), Fixture.Reasons.Last(), FString(TEXT("USER_CANCELLED")));
		TestTrue(TEXT("Only the owned path is stopped on cancellation"), Fixture.Following->GetStatus() == EPathFollowingStatus::Idle);
		Fixture.Enemy->SetActorLocation(FVector(200, 0, 100));
		Executor->HandleApproachFinished(MoveId, FPathFollowingResult(EPathFollowingResult::Success, FPathFollowingResultFlags::None));
		Executor->UpdateApproach();
		Case->ExpectedTerminal = TEXT("cancelled");
	}
	else if (Parameters == TEXT("OriginalDeadlineExpiry") || Parameters == TEXT("CompletionAfterDeadline"))
	{
		// Allow the original accepted deadline to elapse without replacing any identity.
		Case->WaitUntil = Case->Directive.ValidUntilSeconds + 0.001;
		Case->BeforeTimers = [this, Case, MoveId, bCompletion = Parameters == TEXT("CompletionAfterDeadline")]()
		{
			if (bCompletion)
			{
				Case->Fixture->Enemy->SetActorLocation(FVector(200, 0, 100));
				Case->Fixture->Executor->HandleApproachFinished(MoveId,
					FPathFollowingResult(EPathFollowingResult::Success, FPathFollowingResultFlags::None));
			}
			else { Case->Fixture->Executor->UpdateApproach(); }
			TestEqual(TEXT("Original deadline expiry has a published expired result"), Case->Fixture->Reasons.Last(), FString(TEXT("DIRECTIVE_EXPIRED")));
		};
		Case->ExpectedTerminal = TEXT("expired");
	}
	else if (Parameters == TEXT("TargetLost"))
	{
		// Invalidate only the captured weak target; keep the fixture actor alive for
		// later no-damage assertions across GC and timer frames.
		Executor->Hostile.Reset();
		Executor->UpdateApproach();
		TestEqual(TEXT("Lost target has an explicit reason"), Fixture.Reasons.Last(), FString(TEXT("TARGET_UNAVAILABLE")));
		Case->ExpectedTerminal = TEXT("cancelled");
	}
	else if (Parameters == TEXT("ForeignCallbackIgnored"))
	{
		Fixture.Enemy->SetActorLocation(FVector(200, 0, 100));
		Executor->HandleApproachFinished(FAIRequestID(MoveId.GetID() + 1), FPathFollowingResult(EPathFollowingResult::Success, FPathFollowingResultFlags::None));
		TestTrue(TEXT("Unrelated completion cannot end the owned approach"), Executor->IsApproachingTarget());
		TestFalse(TEXT("Unrelated completion cannot start GAS"), Executor->IsExecutingCombatAbility());
		TestEqual(TEXT("Unrelated completion cannot emit a terminal receipt"), Fixture.Results.Num(), 1);
		Executor->ResetCombatContext(TEXT("TEST_CLEANUP")); Case->ExpectedTerminal = TEXT("cancelled");
	}
	else if (Parameters == TEXT("ReplacementMoveOwnership") || Parameters == TEXT("LateSuccessAfterReplacement"))
	{
		const FAIRequestID Replacement = Fixture.ScriptedMove(FVector(0, 800, 100));
		TestTrue(TEXT("A replacement movement gets a different real request ID"), Replacement.IsValid() && Replacement != MoveId);
		if (Parameters == TEXT("LateSuccessAfterReplacement"))
		{
			Fixture.Enemy->SetActorLocation(FVector(200, 0, 100));
			Executor->HandleApproachFinished(MoveId,
				FPathFollowingResult(EPathFollowingResult::Success, FPathFollowingResultFlags::None));
		}
		else { Executor->UpdateApproach(); }
		TestEqual(TEXT("Replacement ends the directive with an explicit reason"), Fixture.Reasons.Last(), FString(TEXT("APPROACH_REPLACED")));
		TestEqual(TEXT("Combat cleanup cannot abort a different movement owner"), Fixture.Following->GetCurrentRequestId().GetID(), Replacement.GetID());
		TestTrue(TEXT("The replacement movement remains active"), Fixture.Following->GetStatus() == EPathFollowingStatus::Moving);
		Case->ExpectedTerminal = TEXT("cancelled");
	}
	else if (Parameters == TEXT("PathFailure"))
	{
		Executor->HandleApproachFinished(MoveId, FPathFollowingResult(EPathFollowingResult::Blocked, FPathFollowingResultFlags::None));
		TestEqual(TEXT("A blocked route has an explicit rejection reason"), Fixture.Reasons.Last(), FString(TEXT("APPROACH_BLOCKED")));
		Executor->HandleApproachFinished(MoveId, FPathFollowingResult(EPathFollowingResult::Success, FPathFollowingResultFlags::None));
		TestFalse(TEXT("Late success cannot resurrect a failed route"), Executor->IsExecutingCombatAbility());
	}
	else if (Parameters == TEXT("ApproachTimeout") || Parameters == TEXT("CompletionAfterTimeout"))
	{
		Executor->ApproachStartedAt = FPlatformTime::Seconds() - Executor->MaxApproachDuration - 0.01;
		if (Parameters == TEXT("CompletionAfterTimeout"))
		{
			Fixture.Enemy->SetActorLocation(FVector(200, 0, 100));
			Executor->HandleApproachFinished(MoveId,
				FPathFollowingResult(EPathFollowingResult::Success, FPathFollowingResultFlags::None));
		}
		else { Executor->UpdateApproach(); }
		TestEqual(TEXT("The local bounded movement timeout is explicit"), Fixture.Reasons.Last(), FString(TEXT("APPROACH_TIMEOUT")));
	}
	else { AddError(TEXT("Unknown approach test case")); return false; }
	ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionApproachResult(Case));
	return true;
}

#endif
