#if WITH_DEV_AUTOMATION_TESTS

#include "AI/Companion/AesirCompanionAIController.h"
#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "AI/Companion/BehaviorTree/AesirBTTask_ExecuteCompanionDirective.h"
#include "Abilities/AesirAttributeSet.h"
#include "AbilitySystemComponent.h"
#include "AIController.h"
#include "BehaviorTree/BehaviorTree.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "BehaviorTree/BlackboardComponent.h"
#include "BehaviorTree/BlackboardData.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Bool.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Object.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_String.h"
#include "BehaviorTree/Composites/BTComposite_Selector.h"
#include "BehaviorTree/Composites/BTComposite_Sequence.h"
#include "BehaviorTree/Decorators/BTDecorator_Blackboard.h"
#include "BehaviorTree/Tasks/BTTask_RunBehavior.h"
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
#include "TimerManager.h"
#include "UObject/UnrealType.h"

namespace CompanionBehaviorTreeTests
{
const FName PendingKey(TEXT("ScopedCombatHasDirective"));
const FName DirectiveKey(TEXT("ScopedCombatDirectiveId"));
const FName TargetKey(TEXT("ScopedCombatTarget"));

struct FFixture
{
	UGameInstance* Instance = nullptr;
	UWorld* World = nullptr;
	AAesirCompanionCharacter* Companion = nullptr;
	AAesirEnemyCharacter* Enemy = nullptr;
	AAIController* Controller = nullptr;
	UAesirCompanionCombatComponent* Executor = nullptr;
	UBehaviorTree* Tree = nullptr;
	UBehaviorTree* Fallback = nullptr;
	UBehaviorTreeComponent* Brain = nullptr;
	CompanionScoped::FBinding Binding;
	TArray<FString> Results;
	TArray<FString> Reasons;
	TArray<FString> ReportedIds;
	FDelegateHandle PendingHandle;
	bool bReady = false;

	explicit FFixture(bool bNativeController)
	{
		Instance = NewObject<UGameInstance>(GEngine);
		Instance->AddToRoot();
		Instance->InitializeStandalone(MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("CompanionBTTest")));
		World = Instance->GetWorld();
		if (!World) { return; }
		World->CreateAISystem();
		World->InitializeActorsForPlay(FURL());
		FActorSpawnParameters Spawn;
		Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Companion = World->SpawnActor<AAesirCompanionCharacter>(FVector(0, 0, 100), FRotator::ZeroRotator, Spawn);
		Controller = bNativeController ? World->SpawnActor<AAesirCompanionAIController>(Spawn) : World->SpawnActor<AAIController>(Spawn);
		Spawn.bDeferConstruction = true;
		Enemy = World->SpawnActor<AAesirEnemyCharacter>(AAesirEnemyCharacter::StaticClass(), FVector(200, 0, 100), FRotator::ZeroRotator, Spawn);
		if (!Companion || !Controller || !Enemy) { return; }
		Enemy->AutoPossessAI = EAutoPossessAI::Disabled;
		Enemy->FinishSpawning(Enemy->GetActorTransform());
		Companion->DispatchBeginPlay();
		Enemy->DispatchBeginPlay();
		Controller->Possess(Companion);
		Companion->GetCharacterMovement()->DisableMovement();
		Enemy->GetCharacterMovement()->DisableMovement();
		Executor = Companion->GetCompanionCombatComponent();
		Binding.GameId = TEXT("aesir"); Binding.CompanionId = TEXT("companion.alice");
		Binding.PlayerId = NewId(); Binding.SaveId = NewId(); Binding.ServiceInstanceId = NewId(); Binding.MemoryEpoch = NewId();
		Binding.RunId = NewId(); Binding.RunBindingId = NewId(); Binding.EncounterId = NewId();
		Binding.ControlRevision = 2; Binding.EncounterRevision = 1;
		Executor->SetCombatContext(Binding, Enemy, 7);
		Executor->OnExecutionReported.AddLambda([this](const CompanionCombat::FDirective& Directive, const FString& Result, const FString& Reason)
		{
			ReportedIds.Add(Directive.DirectiveId); Results.Add(Result); Reasons.Add(Reason);
		});
		Tree = MakeTree();
		bReady = Tree != nullptr;
	}

	~FFixture()
	{
		if (Executor)
		{
			Executor->OnPendingDirectiveChanged.Remove(PendingHandle);
			Executor->OnExecutionReported.Clear();
		}
		if (World) { for (AActor* Actor : FActorRange(World)) { Actor->RouteEndPlay(EEndPlayReason::LevelTransition); } }
		Instance->Shutdown();
		if (World) { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); }
		Instance->RemoveFromRoot();
	}

	static FString NewId() { return FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens); }
	CompanionCombat::FDirective Directive(bool bExplosion = false) const
	{
		CompanionCombat::FDirective Value;
		Value.Binding = Binding; Value.RequestId = NewId(); Value.SnapshotId = NewId(); Value.DirectiveId = NewId();
		Value.AgentId = Binding.CompanionId; Value.Domain = TEXT("combat");
		Value.ActionType = bExplosion ? TEXT("burst") : TEXT("basic_attack");
		Value.AbilityId = bExplosion ? TEXT("ability.alice.explosion") : TEXT("ability.alice.basic_attack");
		Value.TargetId = TEXT("encounter.primary_hostile"); Value.Source = TEXT("player_command");
		Value.PolicyRevision = TEXT("bt-test-policy"); Value.ContextGeneration = 7;
		Value.ValidUntilSeconds = FPlatformTime::Seconds() + 8.0;
		return Value;
	}

	UBehaviorTree* MakeTree()
	{
		// No project assets, player controller, real save or network. This is a real
		// runtime selector and RunBehavior subtree, not a direct invocation of Task code.
		UBehaviorTree* Wrapper = NewObject<UBehaviorTree>(Controller);
		UBlackboardData* Parent = NewObject<UBlackboardData>(Wrapper);
		FBlackboardEntry& Legacy = Parent->Keys.AddDefaulted_GetRef();
		Legacy.EntryName = TEXT("LegacyFollowFlag"); Legacy.KeyType = NewObject<UBlackboardKeyType_Bool>(Parent);
		Parent->UpdateKeyIDs();
		UBlackboardData* Blackboard = NewObject<UBlackboardData>(Wrapper);
		Blackboard->Parent = Parent;
		FBlackboardEntry& Has = Blackboard->Keys.AddDefaulted_GetRef();
		Has.EntryName = PendingKey; Has.KeyType = NewObject<UBlackboardKeyType_Bool>(Blackboard);
		FBlackboardEntry& Id = Blackboard->Keys.AddDefaulted_GetRef();
		Id.EntryName = DirectiveKey; Id.KeyType = NewObject<UBlackboardKeyType_String>(Blackboard);
		FBlackboardEntry& Target = Blackboard->Keys.AddDefaulted_GetRef();
		Target.EntryName = TargetKey;
		UBlackboardKeyType_Object* ObjectType = NewObject<UBlackboardKeyType_Object>(Blackboard);
		ObjectType->BaseClass = AActor::StaticClass(); Target.KeyType = ObjectType;
		Blackboard->UpdateParentKeys(); Blackboard->UpdateKeyIDs();
		Wrapper->BlackboardAsset = Blackboard;
		Wrapper->RootNode = NewObject<UBTComposite_Selector>(Wrapper);
		UBTComposite_Sequence* Combat = NewObject<UBTComposite_Sequence>(Wrapper);
		FBTCompositeChild& CombatChild = Wrapper->RootNode->Children.AddDefaulted_GetRef();
		CombatChild.ChildComposite = Combat;
		UBTDecorator_Blackboard* Condition = NewObject<UBTDecorator_Blackboard>(Wrapper);
		FStructProperty* KeyProperty = FindFProperty<FStructProperty>(UBTDecorator_Blackboard::StaticClass(), TEXT("BlackboardKey"));
		FByteProperty* AbortProperty = FindFProperty<FByteProperty>(UBTDecorator::StaticClass(), TEXT("FlowAbortMode"));
		FByteProperty* Operation = FindFProperty<FByteProperty>(UBTDecorator_Blackboard::StaticClass(), TEXT("OperationType"));
		if (!KeyProperty || !AbortProperty || !Operation) { return nullptr; }
		FBlackboardKeySelector* Selector = KeyProperty->ContainerPtrToValuePtr<FBlackboardKeySelector>(Condition);
		Selector->SelectedKeyName = PendingKey; Selector->ResolveSelectedKey(*Blackboard);
		AbortProperty->SetPropertyValue_InContainer(Condition, static_cast<uint8>(EBTFlowAbortMode::Both));
		Operation->SetPropertyValue_InContainer(Condition, static_cast<uint8>(EBasicKeyOperation::Set));
		CombatChild.Decorators.Add(Condition);
		Combat->Children.AddDefaulted_GetRef().ChildTask = NewObject<UAesirBTTask_ExecuteCompanionDirective>(Wrapper);
		Fallback = NewObject<UBehaviorTree>(Wrapper);
		Fallback->BlackboardAsset = Parent;
		Fallback->RootNode = NewObject<UBTComposite_Sequence>(Fallback);
		Fallback->RootNode->Children.AddDefaulted_GetRef().ChildTask = NewObject<UBTTask_Wait>(Fallback);
		UBTTask_RunBehavior* RunFallback = NewObject<UBTTask_RunBehavior>(Wrapper);
		FObjectPropertyBase* SubtreeProperty = FindFProperty<FObjectPropertyBase>(UBTTask_RunBehavior::StaticClass(), TEXT("BehaviorAsset"));
		if (!SubtreeProperty) { return nullptr; }
		SubtreeProperty->SetObjectPropertyValue_InContainer(RunFallback, Fallback);
		Wrapper->RootNode->Children.AddDefaulted_GetRef().ChildTask = RunFallback;
		return Wrapper;
	}

	bool StartGenericTree()
	{
		if (!Controller->RunBehaviorTree(Tree)) { return false; }
		Brain = Cast<UBehaviorTreeComponent>(Controller->GetBrainComponent());
		Executor->SetBehaviorTreeRoutingEnabled(true);
		PendingHandle = Executor->OnPendingDirectiveChanged.AddLambda([this]() { PublishPending(); });
		PublishPending();
		Pump(3, false);
		return Brain && Brain->TreeHasBeenStarted();
	}

	void PublishPending()
	{
		UBlackboardComponent* Blackboard = Controller->GetBlackboardComponent();
		if (!Blackboard) { return; }
		if (Executor->HasPendingCombatDirective())
		{
			Blackboard->SetValueAsString(DirectiveKey, Executor->GetPendingCombatDirectiveId());
			Blackboard->SetValueAsObject(TargetKey, Executor->GetCombatTarget());
			Blackboard->SetValueAsBool(PendingKey, true);
		}
		else
		{
			Blackboard->SetValueAsBool(PendingKey, false);
			Blackboard->ClearValue(DirectiveKey); Blackboard->ClearValue(TargetKey);
		}
	}

	void Pump(int32 Frames, bool bTimers = true)
	{
		for (int32 Index = 0; Index < Frames; ++Index)
		{
			if (Brain && Brain->TreeHasBeenStarted()) { Brain->TickComponent(0.05f, LEVELTICK_All, nullptr); }
			if (bTimers) { World->GetTimerManager().Tick(0.05f); }
		}
	}
	float Health() const { return Enemy->GetAbilitySystemComponent()->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()); }
};

struct FCase
{
	TSharedPtr<FFixture> Fixture;
	FAutomationTestBase* Test = nullptr;
	FString ExpectedId;
	FString ExpectedResult;
	float ExpectedHealth = 88.0f;
	double WaitUntil = 0.0;
	bool bExpectFallback = true;
	int32 Frames = 0;
};
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FVerifyCompanionBehaviorTree, TSharedPtr<CompanionBehaviorTreeTests::FCase>, Case);
bool FVerifyCompanionBehaviorTree::Update()
{
	if (FPlatformTime::Seconds() < Case->WaitUntil) { return false; }
	auto& Fixture = *Case->Fixture;
	// TimerManager ticks at most once per engine frame. Advance the isolated
	// world across latent updates so GAS windups and queued watchdogs really run.
	Fixture.Pump(1);
	if (++Case->Frames < 16) { return false; }
	FString Result;
	Case->Test->TestTrue(TEXT("The original directive has an execution record"), Fixture.Executor->GetCombatDirectiveResult(Case->ExpectedId, Result));
	Case->Test->TestEqual(TEXT("The final result reflects actual BT/GAS execution"), Result, Case->ExpectedResult);
	Case->Test->TestEqual(TEXT("Only real GAS execution changes enemy health"), Fixture.Health(), Case->ExpectedHealth);
	Case->Test->TestFalse(TEXT("A terminal BT task has no pending directive"), Fixture.Executor->HasPendingCombatDirective());
	if (Case->bExpectFallback)
	{
		Case->Test->TestFalse(TEXT("The task never pauses its owning behavior tree"), Fixture.Brain->IsPaused());
		Case->Test->TestTrue(TEXT("The original fallback subtree is active again"), Fixture.Brain->GetCurrentTree() == Fixture.Fallback);
	}
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FCompanionCombatBehaviorTreeTest,
	"Aesir.Companion.Combat.BehaviorTree", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FCompanionCombatBehaviorTreeTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Case : {TEXT("DispatchAndFallback"), TEXT("ReplayWhileQueued"), TEXT("DecoratorAbortCancels"),
		TEXT("TreeStopCancels"), TEXT("QueueDeadlineWithoutTask"), TEXT("OldTaskCannotCancelReplacement"),
		TEXT("NativeControllerBridge"), TEXT("LethalHitSurvivesSynchronousAbort"), TEXT("AcceptedListenerDisablesRouting"),
		TEXT("AcceptedListenerReplacesDirective")})
	{
		Names.Add(Case); Commands.Add(Case);
	}
}

bool FCompanionCombatBehaviorTreeTest::RunTest(const FString& Parameters)
{
	using namespace CompanionBehaviorTreeTests;
	const bool bNative = Parameters == TEXT("NativeControllerBridge");
	auto Case = MakeShared<FCase>();
	Case->Fixture = MakeShared<FFixture>(bNative); Case->Test = this;
	FFixture& Fixture = *Case->Fixture;
	if (!TestTrue(TEXT("The isolated real behavior-tree fixture initializes"), Fixture.bReady)) { return false; }
	if (Parameters == TEXT("QueueDeadlineWithoutTask"))
	{
		Fixture.Executor->SetBehaviorTreeRoutingEnabled(true);
		auto Directive = Fixture.Directive(); Directive.ValidUntilSeconds = FPlatformTime::Seconds() + 0.05;
		TestTrue(TEXT("A valid directive is accepted before a tree can tick"), Fixture.Executor->ExecuteDirective(Directive));
		TestFalse(TEXT("Accepting a queued directive does not start GAS"), Fixture.Executor->IsExecutingCombatAbility());
		Case->ExpectedId = Directive.DirectiveId; Case->ExpectedResult = TEXT("expired"); Case->ExpectedHealth = 100.0f;
		Case->WaitUntil = Directive.ValidUntilSeconds + 0.001; Case->bExpectFallback = false;
		ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionBehaviorTree(Case)); return true;
	}
	if (bNative)
	{
		AAesirCompanionAIController* Native = CastChecked<AAesirCompanionAIController>(Fixture.Controller);
		Native->BehaviorTreeAsset = Fixture.Tree;
		Native->StartDefaultBehavior();
		Fixture.Brain = Cast<UBehaviorTreeComponent>(Native->GetBrainComponent());
		if (!TestTrue(TEXT("The actual companion controller starts its configured tree"), Fixture.Brain && Fixture.Brain->TreeHasBeenStarted())) { return false; }
		Fixture.Pump(3, false);
	}
	else if (!TestTrue(TEXT("The real selector/fallback tree starts"), Fixture.StartGenericTree())) { return false; }
	TestTrue(TEXT("Derived blackboard remains compatible with the original fallback"),
		Fixture.Controller->GetBlackboardComponent()->IsCompatibleWith(Fixture.Fallback->BlackboardAsset));
	TestTrue(TEXT("Without a directive the original RunBehavior fallback runs"), Fixture.Brain->GetCurrentTree() == Fixture.Fallback);
	auto Directive = Fixture.Directive(Parameters == TEXT("OldTaskCannotCancelReplacement"));
	Case->ExpectedId = Directive.DirectiveId; Case->ExpectedResult = TEXT("executed");
	if (Parameters == TEXT("AcceptedListenerReplacesDirective"))
	{
		const auto Replacement = Fixture.Directive();
		const TSharedRef<bool> bReplacementAccepted = MakeShared<bool>(false);
		Fixture.Executor->OnExecutionReported.AddLambda(
			[Executor = TWeakObjectPtr<UAesirCompanionCombatComponent>(Fixture.Executor),
				OriginalId = Directive.DirectiveId, Replacement, bReplacementAccepted](
				const CompanionCombat::FDirective& Reported, const FString& Result, const FString&)
			{
				if (Reported.DirectiveId == OriginalId && Result == TEXT("accepted") && Executor.IsValid())
				{
					// Retiring the routed original synchronously reports its cancellation.
					// A different native caller then submits a new directive with direct
					// execution enabled, before the original ExecuteDirective returns.
					Executor->SetBehaviorTreeRoutingEnabled(false);
					*bReplacementAccepted = Executor->ExecuteDirective(Replacement);
				}
			});
		TestFalse(TEXT("The retired original cannot claim that it was dispatched"), Fixture.Executor->ExecuteDirective(Directive));
		TestTrue(TEXT("The accepted listener can submit a different valid directive"), *bReplacementAccepted);
		TestEqual(TEXT("The original stack cannot cancel the replacement identity"),
			Fixture.Executor->GetPendingCombatDirectiveId(), Replacement.DirectiveId);
		TestTrue(TEXT("The replacement retains its own active GAS execution"), Fixture.Executor->IsExecutingCombatAbility());
		FString OriginalResult;
		TestTrue(TEXT("The original retains its cancellation record"), Fixture.Executor->GetCombatDirectiveResult(Directive.DirectiveId, OriginalResult));
		TestEqual(TEXT("The original result stays cancelled"), OriginalResult, FString(TEXT("cancelled")));
		TestEqual(TEXT("Original accepted/cancelled and replacement accepted are reported once"), Fixture.Results.Num(), 3);
		Case->ExpectedId = Replacement.DirectiveId;
		// This reentrant compatibility case deliberately disabled the BT route;
		// direct execution may pause the fallback while its own GAS ability runs.
		Case->bExpectFallback = false;
		ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionBehaviorTree(Case)); return true;
	}
	if (Parameters == TEXT("AcceptedListenerDisablesRouting"))
	{
		Fixture.Executor->OnExecutionReported.AddLambda(
			[Executor = TWeakObjectPtr<UAesirCompanionCombatComponent>(Fixture.Executor)](
				const CompanionCombat::FDirective&, const FString& Result, const FString&)
			{
				if (Result == TEXT("accepted") && Executor.IsValid()) { Executor->SetBehaviorTreeRoutingEnabled(false); }
			});
		TestFalse(TEXT("An accepted listener can retire BT routing before dispatch"), Fixture.Executor->ExecuteDirective(Directive));
		TestFalse(TEXT("Retiring the route cannot fall through to direct GAS execution"), Fixture.Executor->IsExecutingCombatAbility());
		TestFalse(TEXT("Route retirement releases the captured pending directive"), Fixture.Executor->HasPendingCombatDirective());
		TestEqual(TEXT("The accepted directive gets exactly one cancelled terminal"), Fixture.Results.Num(), 2);
		TestTrue(TEXT("The route retirement reason is explicit"), Fixture.Reasons.Contains(TEXT("BT_ROUTE_DISABLED")));
		FString RetiredResult;
		TestTrue(TEXT("The route retirement preserves its authoritative execution record"),
			Fixture.Executor->GetCombatDirectiveResult(Directive.DirectiveId, RetiredResult));
		TestEqual(TEXT("The route retirement terminal cannot regress to accepted"), RetiredResult, FString(TEXT("cancelled")));
		Case->ExpectedResult = TEXT("cancelled"); Case->ExpectedHealth = 100.0f;
		ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionBehaviorTree(Case)); return true;
	}
	if (Parameters == TEXT("LethalHitSurvivesSynchronousAbort"))
	{
		UAbilitySystemComponent* EnemyASC = Fixture.Enemy->GetAbilitySystemComponent();
		EnemyASC->SetNumericAttributeBase(UAesirAttributeSet::GetHealthAttribute(), 5.0f);
		EnemyASC->GetGameplayAttributeValueChangeDelegate(UAesirAttributeSet::GetHealthAttribute()).AddLambda(
			[Executor = TWeakObjectPtr<UAesirCompanionCombatComponent>(Fixture.Executor), Id = Directive.DirectiveId](const FOnAttributeChangeData& Data)
			{
				if (Data.NewValue <= 0.0f && Executor.IsValid())
				{
					Executor->AbortBehaviorTreeDirective(Id, TEXT("TARGET_DIED_DURING_DAMAGE"));
				}
			});
		Case->ExpectedHealth = 0.0f;
	}
	TestTrue(TEXT("The routed directive is accepted"), Fixture.Executor->ExecuteDirective(Directive));
	TestFalse(TEXT("Acceptance queues the directive rather than bypassing BT"), Fixture.Executor->IsExecutingCombatAbility());
	TestEqual(TEXT("Acceptance alone causes no damage"), Fixture.Health(),
		Parameters == TEXT("LethalHitSurvivesSynchronousAbort") ? 5.0f : 100.0f);
	TestTrue(TEXT("The bridge publishes the same directive identity"),
		Fixture.Controller->GetBlackboardComponent()->GetValueAsString(DirectiveKey) == Directive.DirectiveId);
	if (Parameters == TEXT("ReplayWhileQueued"))
	{
		TestTrue(TEXT("A queued replay is idempotently consumed"), Fixture.Executor->ExecuteDirective(Directive));
		TestEqual(TEXT("A queued replay does not add acceptance"), Fixture.Results.Num(), 1);
		TestEqual(TEXT("A queued replay keeps the same pending identity"), Fixture.Executor->GetPendingCombatDirectiveId(), Directive.DirectiveId);
		TestFalse(TEXT("A queued replay cannot bypass the tree"), Fixture.Executor->IsExecutingCombatAbility());
	}
	Fixture.Pump(5, false);
	TestTrue(TEXT("BT arbitration starts the actual supported GAS ability"), Fixture.Executor->IsExecutingCombatAbility());
	TestFalse(TEXT("The active combat branch does not pause itself"), Fixture.Brain->IsPaused());
	if (Parameters == TEXT("DecoratorAbortCancels"))
	{
		Fixture.Controller->GetBlackboardComponent()->SetValueAsBool(PendingKey, false);
		Fixture.Pump(5, false);
		Case->ExpectedResult = TEXT("cancelled"); Case->ExpectedHealth = 100.0f;
	}
	else if (Parameters == TEXT("TreeStopCancels"))
	{
		Fixture.Brain->StopTree(EBTStopMode::Forced);
		Case->ExpectedResult = TEXT("cancelled"); Case->ExpectedHealth = 100.0f; Case->bExpectFallback = false;
	}
	else if (Parameters == TEXT("OldTaskCannotCancelReplacement"))
	{
		Fixture.Executor->AbortBehaviorTreeDirective(Directive.DirectiveId, TEXT("TEST_REPLACED"));
		auto Replacement = Fixture.Directive();
		TestTrue(TEXT("A new logical directive can be queued after cancellation"), Fixture.Executor->ExecuteDirective(Replacement));
		Fixture.Executor->AbortBehaviorTreeDirective(Directive.DirectiveId, TEXT("LATE_OLD_TASK_ABORT"));
		TestEqual(TEXT("An old task cannot cancel a replacement directive"), Fixture.Executor->GetPendingCombatDirectiveId(), Replacement.DirectiveId);
		Case->ExpectedId = Replacement.DirectiveId;
	}
	ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionBehaviorTree(Case));
	return true;
}

#endif
