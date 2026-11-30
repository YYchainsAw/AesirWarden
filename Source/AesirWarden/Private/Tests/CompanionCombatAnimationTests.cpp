#if WITH_DEV_AUTOMATION_TESTS

#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "Abilities/AesirAttributeSet.h"
#include "Abilities/Companion/AesirCompanionAttributeSet.h"
#include "Abilities/Companion/AesirCompanionCombatAbility.h"
#include "AbilitySystemComponent.h"
#include "AIController.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Animation/AnimNotifies/AnimNotify.h"
#include "AnimNotifies/AnimNotify_PlayMontageNotify.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Characters/Enemy/AesirEnemyCharacter.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "TimerManager.h"
#include "UObject/UnrealType.h"
#include "UObject/StrongObjectPtr.h"
#include "Tests/CompanionCombatAnimationTestObserver.h"
#if WITH_EDITOR
#include "AssetCompilingManager.h"
#endif

namespace CompanionCombatAnimationTests
{
constexpr float StepSeconds = 0.02f;
const FName HitNotifyName(TEXT("CompanionCombatHit"));

struct FFixture
{
	UGameInstance* Instance = nullptr;
	UWorld* World = nullptr;
	AAesirCompanionCharacter* Companion = nullptr;
	AAesirEnemyCharacter* Enemy = nullptr;
	UAesirCompanionCombatComponent* Executor = nullptr;
	UAnimInstance* Anim = nullptr;
	UAnimMontage* Montage = nullptr;
	UAnimMontage* OtherMontage = nullptr;
	float PlayRate = 1.0f;
	float HitTime = -1.0f;
	CompanionScoped::FBinding Binding;
	TArray<FString> Results;
	TArray<FString> Reasons;
	TArray<CompanionCombat::FDirective> ReportedDirectives;
	bool bReady = false;
	TStrongObjectPtr<UAesirCompanionAnimationTestObserver> StartObserver;

	explicit FFixture(bool bExplosion)
	{
		// Load real authored presentation, but attach it to a native pawn in a private
		// world. No player, Main map, production save, HTTP lease or LLM is created.
		UClass* AliceClass = LoadClass<AAesirCompanionCharacter>(nullptr,
			TEXT("/Game/Aesir/Characters/Companions/BP_AliceCompanion.BP_AliceCompanion_C"));
		const AAesirCompanionCharacter* Defaults = AliceClass ? AliceClass->GetDefaultObject<AAesirCompanionCharacter>() : nullptr;
		USkeletalMeshComponent* DefaultMesh = Defaults ? Defaults->GetMesh() : nullptr;
		if (!DefaultMesh || !DefaultMesh->GetSkeletalMeshAsset() || !DefaultMesh->GetAnimClass()) { return; }
#if WITH_EDITOR
		FAssetCompilingManager::Get().FinishAllCompilation();
#endif
		Instance = NewObject<UGameInstance>(GEngine);
		Instance->AddToRoot();
		Instance->InitializeStandalone(MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("CompanionAnimationTest")));
		World = Instance->GetWorld();
		if (!World) { return; }
		World->CreateAISystem();
		World->InitializeActorsForPlay(FURL());
		FActorSpawnParameters Spawn;
		Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Companion = World->SpawnActor<AAesirCompanionCharacter>(FVector(0, 0, 100), FRotator::ZeroRotator, Spawn);
		AAIController* Controller = World->SpawnActor<AAIController>(Spawn);
		Spawn.bDeferConstruction = true;
		Enemy = World->SpawnActor<AAesirEnemyCharacter>(AAesirEnemyCharacter::StaticClass(), FVector(200, 0, 100), FRotator::ZeroRotator, Spawn);
		if (!Companion || !Controller || !Enemy) { return; }
		Enemy->AutoPossessAI = EAutoPossessAI::Disabled;
		Enemy->FinishSpawning(Enemy->GetActorTransform());
		Controller->Possess(Companion);
		USkeletalMeshComponent* Mesh = Companion->GetMesh();
		Mesh->SetSkeletalMesh(DefaultMesh->GetSkeletalMeshAsset());
		Mesh->SetRelativeTransform(DefaultMesh->GetRelativeTransform());
		Mesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		Mesh->bEnableUpdateRateOptimizations = false;
		Mesh->SetAnimInstanceClass(DefaultMesh->GetAnimClass());
		Mesh->InitAnim(true);
		Anim = Mesh->GetAnimInstance();
		if (!Anim) { return; }
		Anim->bUseMultiThreadedAnimationUpdate = false;
		Anim->RootMotionMode = ERootMotionMode::IgnoreRootMotion;
		for (const TCHAR* PropertyName : {TEXT("BasicAttackMontage"), TEXT("ExplosionMontage")})
		{
			FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(AAesirCompanionCharacter::StaticClass(), PropertyName);
			if (!Property) { return; }
			Property->SetObjectPropertyValue_InContainer(Companion, Property->GetObjectPropertyValue_InContainer(Defaults));
		}
		for (const TCHAR* PropertyName : {TEXT("BasicAttackPlayRate"), TEXT("ExplosionPlayRate")})
		{
			FFloatProperty* Property = FindFProperty<FFloatProperty>(AAesirCompanionCharacter::StaticClass(), PropertyName);
			if (!Property) { return; }
			Property->SetPropertyValue_InContainer(Companion, Property->GetPropertyValue_InContainer(Defaults));
		}
		Companion->DispatchBeginPlay();
		Enemy->DispatchBeginPlay();
		Companion->GetCharacterMovement()->DisableMovement();
		Enemy->GetCharacterMovement()->DisableMovement();
		Executor = Companion->GetCompanionCombatComponent();
		Binding.GameId = TEXT("aesir"); Binding.CompanionId = TEXT("companion.alice");
		Binding.PlayerId = NewId(); Binding.SaveId = NewId(); Binding.ServiceInstanceId = NewId();
		Binding.MemoryEpoch = NewId(); Binding.RunId = NewId(); Binding.RunBindingId = NewId(); Binding.EncounterId = NewId();
		Binding.ControlRevision = 2; Binding.EncounterRevision = 1;
		Executor->SetCombatContext(Binding, Enemy, 7);
		Executor->OnExecutionReported.AddLambda([this](const CompanionCombat::FDirective& Directive, const FString& Result, const FString& Reason)
		{
			ReportedDirectives.Add(Directive); Results.Add(Result); Reasons.Add(Reason);
		});
		const FString Id = bExplosion ? TEXT("ability.alice.explosion") : TEXT("ability.alice.basic_attack");
		float OtherRate = 1.0f;
		if (!Companion->GetCombatAnimation(Id, Montage, PlayRate) || !Companion->GetCombatAnimation(
			bExplosion ? TEXT("ability.alice.basic_attack") : TEXT("ability.alice.explosion"), OtherMontage, OtherRate)) { return; }
		for (const FAnimNotifyEvent& Notify : Montage->Notifies)
		{
			if (Notify.Notify && Notify.Notify->IsA<UAnimNotify_PlayMontageNotify>() && Notify.Notify->GetNotifyName() == HitNotifyName.ToString())
			{
				HitTime = Notify.GetTriggerTime(); break;
			}
		}
		bReady = Montage->GetPlayLength() > 0.0f && HitTime > 0.0f && PlayRate > 0.0f;
	}

	~FFixture()
	{
		if (Executor) { Executor->OnExecutionReported.Clear(); }
		if (World) { for (AActor* Actor : FActorRange(World)) { Actor->RouteEndPlay(EEndPlayReason::LevelTransition); } }
		if (Instance) { Instance->Shutdown(); }
		if (World) { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); }
		if (Instance) { Instance->RemoveFromRoot(); }
	}

	static FString NewId() { return FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens); }
	CompanionCombat::FDirective Directive(bool bExplosion) const
	{
		CompanionCombat::FDirective Value;
		Value.Binding = Binding; Value.RequestId = NewId(); Value.SnapshotId = NewId(); Value.DirectiveId = NewId();
		Value.AgentId = Binding.CompanionId; Value.Domain = TEXT("combat"); Value.Source = TEXT("player_command");
		Value.ActionType = bExplosion ? TEXT("burst") : TEXT("basic_attack");
		Value.AbilityId = bExplosion ? TEXT("ability.alice.explosion") : TEXT("ability.alice.basic_attack");
		Value.TargetId = TEXT("encounter.primary_hostile"); Value.PolicyRevision = TEXT("animation-test-policy");
		Value.ContextGeneration = 7; Value.ValidUntilSeconds = FPlatformTime::Seconds() + 15.0;
		return Value;
	}
	void Tick()
	{
		// Called once per latent engine frame. These are the actual skeletal/AnimBP
		// update and notify dispatch paths, not a manually supplied successful hit.
		USkeletalMeshComponent* Mesh = Companion->GetMesh();
		Mesh->TickAnimation(StepSeconds, false);
		Mesh->RefreshBoneTransforms();
		Mesh->ConditionallyDispatchQueuedAnimEvents();
		World->GetTimerManager().Tick(StepSeconds);
	}
	float Health() const { return Enemy->GetAbilitySystemComponent()->GetNumericAttribute(UAesirAttributeSet::GetHealthAttribute()); }
	float Resource() const { return Companion->GetAbilitySystemComponent()->GetNumericAttribute(UAesirCompanionAttributeSet::GetResourceAttribute()); }
	void SetMontage(bool bExplosion, UAnimMontage* Value)
	{
		FindFProperty<FObjectPropertyBase>(AAesirCompanionCharacter::StaticClass(), bExplosion ? TEXT("ExplosionMontage") : TEXT("BasicAttackMontage"))
			->SetObjectPropertyValue_InContainer(Companion, Value);
		Montage = Value;
	}
};

struct FCase
{
	TSharedPtr<FFixture> Fixture;
	FAutomationTestBase* Test = nullptr;
	CompanionCombat::FDirective Directive;
	FString Name;
	FString ExpectedTerminal = TEXT("executed");
	float ExpectedHealth = 88.0f;
	float ExpectedResource = 100.0f;
	bool bExpectActualHit = true;
	bool bRequireRecovery = true;
	bool bSawHit = false;
	int32 Frames = 0;
	int32 TerminalFrame = INDEX_NONE;
	int32 MaxFrames = 600;
	int32 ForeignMontageId = INDEX_NONE;
};
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FVerifyCompanionAnimation, TSharedPtr<CompanionCombatAnimationTests::FCase>, Case);
bool FVerifyCompanionAnimation::Update()
{
	using namespace CompanionCombatAnimationTests;
	FFixture& Fixture = *Case->Fixture;
	const float Before = Fixture.Health();
	Fixture.Tick();
	++Case->Frames;
	if (!Case->bSawHit && Fixture.Health() < Before)
	{
		Case->bSawHit = true;
		Case->Test->TestEqual(TEXT("The real montage notification applies the configured GAS damage"), Fixture.Health(), Case->ExpectedHealth);
		if (Case->bRequireRecovery)
		{
			Case->Test->TestTrue(TEXT("GAS remains busy while the montage recovery is still playing"), Fixture.Executor->IsExecutingCombatAbility());
			Case->Test->TestEqual(TEXT("Hit alone is not a completed montage receipt"), Fixture.Results.Num(), 1);
		}
		// Real notify already supplied the only valid hit. A replay cannot charge/damage again.
		if (FAnimMontageInstance* Active = Fixture.Anim->GetActiveInstanceForMontage(Fixture.Montage))
		{
			FBranchingPointNotifyPayload Duplicate(Fixture.Companion->GetMesh(), Fixture.Montage, nullptr, Active->GetInstanceID());
			Fixture.Anim->OnPlayMontageNotifyBegin.Broadcast(HitNotifyName, Duplicate);
		}
		Case->Test->TestEqual(TEXT("Duplicate hit notification cannot settle damage twice"), Fixture.Health(), Case->ExpectedHealth);
		if (Case->Name == TEXT("InterruptAfterHit")) { Fixture.Anim->Montage_Stop(0.0f, Fixture.Montage); }
	}
	if (!Case->bSawHit && Case->bExpectActualHit && Fixture.Executor->IsExecutingCombatAbility() &&
		Fixture.Anim->Montage_GetPosition(Fixture.Montage) + 0.001f < Fixture.HitTime)
	{
		Case->Test->TestEqual(TEXT("A real animated actor cannot use the old windup timer to deal early damage"), Fixture.Health(), 100.0f);
	}
	if (Fixture.Results.Num() >= 2 && Case->TerminalFrame == INDEX_NONE)
	{
		Case->TerminalFrame = Case->Frames;
		if (Case->ForeignMontageId != INDEX_NONE)
		{
			const FAnimMontageInstance* Foreign = Fixture.Anim->GetMontageInstanceForID(Case->ForeignMontageId);
			Case->Test->TestTrue(TEXT("Ending the old ability does not stop another montage instance"), Foreign && Foreign->IsActive());
		}
	}
	if (Case->TerminalFrame == INDEX_NONE && Case->Frames < Case->MaxFrames) { return false; }
	if (Case->TerminalFrame != INDEX_NONE && Case->Frames - Case->TerminalFrame < 12) { return false; }
	Case->Test->TestEqual(TEXT("Only accepted and one terminal result are emitted"), Fixture.Results.Num(), 2);
	if (Fixture.Results.Num() >= 2)
	{
		Case->Test->TestEqual(TEXT("The initial acknowledgement is accepted"), Fixture.Results[0], FString(TEXT("accepted")));
		Case->Test->TestEqual(TEXT("The terminal reflects actual animation/GAS behavior"), Fixture.Results[1], Case->ExpectedTerminal);
	}
	Case->Test->TestEqual(TEXT("Final target health matches actual animation execution"), Fixture.Health(), Case->ExpectedHealth);
	Case->Test->TestEqual(TEXT("The ability resource is charged at most once"), Fixture.Resource(), Case->ExpectedResource);
	Case->Test->TestEqual(TEXT("Expected hit evidence comes from real montage advancement"), Case->bSawHit, Case->bExpectActualHit);
	Case->Test->TestFalse(TEXT("Animation completion leaves no busy ability"), Fixture.Executor->IsExecutingCombatAbility());
	if (Case->Name == TEXT("MissingNotifyRejects"))
	{
		Case->Test->TestTrue(TEXT("Completing without the authored hit notify rejects rather than inventing damage"),
			Fixture.Reasons.Contains(TEXT("ANIMATION_HIT_NOTIFY_MISSING")));
	}
	for (const auto& Reported : Fixture.ReportedDirectives)
	{
		Case->Test->TestEqual(TEXT("Animation feedback retains its original request identity"), Reported.RequestId, Case->Directive.RequestId);
		Case->Test->TestEqual(TEXT("Animation feedback retains its original directive identity"), Reported.DirectiveId, Case->Directive.DirectiveId);
	}
	if (Case->ExpectedTerminal == TEXT("executed"))
	{
		Case->Test->TestTrue(TEXT("Replaying the completed directive is idempotent"), Fixture.Executor->ExecuteDirective(Case->Directive));
		Case->Test->TestEqual(TEXT("Completed replay never restarts montage damage"), Fixture.Health(), Case->ExpectedHealth);
		Case->Test->TestEqual(TEXT("Completed replay produces no extra receipt"), Fixture.Results.Num(), 2);
	}
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FCompanionCombatAnimationTest,
	"Aesir.Companion.Combat.Animation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FCompanionCombatAnimationTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Name : {TEXT("BasicAttackNotify"), TEXT("ExplosionNotify"), TEXT("CancelBeforeNotify"), TEXT("InterruptAfterHit"),
		TEXT("IgnoreForeignNotifyAndCompletion"), TEXT("MissingMontageRejects"), TEXT("ForeignMontageOwnership"),
		TEXT("MissingNotifyRejects"), TEXT("DamageCallbackCancelsAll"), TEXT("CancelOnMontageStarted"),
		TEXT("CancelOnMontageStartedPreservesReplacement")})
	{
		Names.Add(Name); Commands.Add(Name);
	}
}

bool FCompanionCombatAnimationTest::RunTest(const FString& Parameters)
{
	using namespace CompanionCombatAnimationTests;
	const bool bExplosion = Parameters == TEXT("ExplosionNotify") || Parameters == TEXT("MissingMontageRejects");
	auto Case = MakeShared<FCase>();
	Case->Fixture = MakeShared<FFixture>(bExplosion); Case->Test = this; Case->Name = Parameters;
	FFixture& Fixture = *Case->Fixture;
	if (!TestTrue(TEXT("Real Alice mesh, AnimBP and configured montage fixture initializes; run animation setup first"), Fixture.bReady)) { return false; }
	Case->Directive = Fixture.Directive(bExplosion);
	Case->ExpectedHealth = bExplosion ? 65.0f : 88.0f; Case->ExpectedResource = bExplosion ? 80.0f : 100.0f;
	Case->MaxFrames = FMath::CeilToInt((Fixture.Montage->GetPlayLength() / Fixture.PlayRate + 2.0f) / StepSeconds);
	if (Parameters == TEXT("MissingMontageRejects"))
	{
		Fixture.SetMontage(true, nullptr);
		Fixture.Executor->ExecuteDirective(Case->Directive);
		TestFalse(TEXT("A visible pawn without animation cannot run an invisible attack"), Fixture.Executor->IsExecutingCombatAbility());
		TestEqual(TEXT("Missing montage is rejected without spending explosion resource"), Fixture.Resource(), 100.0f);
		TestTrue(TEXT("Missing montage has an explicit reason"), Fixture.Reasons.Contains(TEXT("ANIMATION_NOT_CONFIGURED")));
		TestEqual(TEXT("Animation preflight does not damage the target"), Fixture.Health(), 100.0f);
		TestEqual(TEXT("Animation preflight keeps one accepted and one rejected result"), Fixture.Results.Num(), 2);
		TestTrue(TEXT("Animation preflight emits a rejected terminal"), Fixture.Results.Contains(TEXT("rejected")));
		return true;
	}
	if (Parameters == TEXT("MissingNotifyRejects"))
	{
		UAnimMontage* WithoutNotify = DuplicateObject<UAnimMontage>(Fixture.Montage, GetTransientPackage(),
			MakeUniqueObjectName(GetTransientPackage(), UAnimMontage::StaticClass(), TEXT("NoCombatHitNotify")));
		WithoutNotify->Notifies.Empty(); WithoutNotify->RefreshCacheData();
		Fixture.SetMontage(false, WithoutNotify);
		Case->ExpectedHealth = 100.0f; Case->ExpectedTerminal = TEXT("rejected"); Case->bExpectActualHit = false;
	}
	if (Parameters == TEXT("DamageCallbackCancelsAll"))
	{
		Fixture.Enemy->GetAbilitySystemComponent()->GetGameplayAttributeValueChangeDelegate(UAesirAttributeSet::GetHealthAttribute()).AddLambda(
			[CompanionASC = TWeakObjectPtr<UAbilitySystemComponent>(Fixture.Companion->GetAbilitySystemComponent())](const FOnAttributeChangeData& Data)
			{
				if (Data.NewValue < Data.OldValue && CompanionASC.IsValid()) { CompanionASC->CancelAllAbilities(); }
			});
		Case->bRequireRecovery = false;
	}
	if (Parameters.StartsWith(TEXT("CancelOnMontageStarted")))
	{
		Fixture.StartObserver.Reset(NewObject<UAesirCompanionAnimationTestObserver>());
		Fixture.StartObserver->Anim = Fixture.Anim;
		Fixture.StartObserver->AbilitySystem = Fixture.Companion->GetAbilitySystemComponent();
		Fixture.StartObserver->bReplaceWithSameAsset = Parameters == TEXT("CancelOnMontageStartedPreservesReplacement");
		Fixture.Anim->OnMontageStarted.AddDynamic(Fixture.StartObserver.Get(), &UAesirCompanionAnimationTestObserver::HandleStarted);
		Case->ExpectedHealth = 100.0f; Case->ExpectedTerminal = TEXT("cancelled"); Case->bExpectActualHit = false;
	}
	TestTrue(TEXT("The supported animated combat directive is consumed"), Fixture.Executor->ExecuteDirective(Case->Directive));
	TestEqual(TEXT("No damage occurs at animation startup"), Fixture.Health(), 100.0f);
	if (Fixture.StartObserver.IsValid())
	{
		Fixture.Anim->OnMontageStarted.RemoveDynamic(Fixture.StartObserver.Get(), &UAesirCompanionAnimationTestObserver::HandleStarted);
		TestTrue(TEXT("Cancellation ran inside the real engine start broadcast"), Fixture.StartObserver->bHandled);
		TestFalse(TEXT("Startup cancellation ends the GAS ability synchronously"), Fixture.Executor->IsExecutingCombatAbility());
		Case->ForeignMontageId = Fixture.StartObserver->ReplacementInstanceId;
		if (Fixture.StartObserver->bReplaceWithSameAsset)
		{
			const FAnimMontageInstance* Replacement = Fixture.Anim->GetMontageInstanceForID(Case->ForeignMontageId);
			TestTrue(TEXT("Cancelling startup preserves the listener's newer instance of the same montage asset"), Replacement && Replacement->IsActive());
		}
		else
		{
			TestNull(TEXT("Startup cancellation leaves no active orphan montage"), Fixture.Anim->GetCurrentActiveMontage());
		}
		ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionAnimation(Case));
		return true;
	}
	TestTrue(TEXT("The real GAS ability is active while its montage winds up"), Fixture.Executor->IsExecutingCombatAbility());
	FAnimMontageInstance* Active = Fixture.Anim->GetActiveInstanceForMontage(Fixture.Montage);
	if (!TestNotNull(TEXT("The selected real montage has an active instance"), Active)) { return false; }
	const int32 InstanceId = Active->GetInstanceID();
	TestTrue(TEXT("Duplicate during the montage preserves the same logical execution"), Fixture.Executor->ExecuteDirective(Case->Directive));
	TestEqual(TEXT("A duplicate does not restart the animation instance"), Fixture.Anim->GetActiveInstanceForMontage(Fixture.Montage)->GetInstanceID(), InstanceId);
	TestEqual(TEXT("A duplicate does not charge resource twice"), Fixture.Resource(), Case->ExpectedResource);
	if (Parameters == TEXT("CancelBeforeNotify"))
	{
		Fixture.Executor->ResetCombatContext(TEXT("USER_CANCELLED"));
		FBranchingPointNotifyPayload Late(Fixture.Companion->GetMesh(), Fixture.Montage, nullptr, InstanceId);
		Fixture.Anim->OnPlayMontageNotifyBegin.Broadcast(HitNotifyName, Late);
		Case->ExpectedHealth = 100.0f; Case->ExpectedTerminal = TEXT("cancelled"); Case->bExpectActualHit = false;
	}
	else if (Parameters == TEXT("IgnoreForeignNotifyAndCompletion"))
	{
		FBranchingPointNotifyPayload WrongInstance(Fixture.Companion->GetMesh(), Fixture.Montage, nullptr, InstanceId + 1000);
		Fixture.Anim->OnPlayMontageNotifyBegin.Broadcast(HitNotifyName, WrongInstance);
		FBranchingPointNotifyPayload WrongMontage(Fixture.Companion->GetMesh(), Fixture.OtherMontage, nullptr, InstanceId);
		Fixture.Anim->OnPlayMontageNotifyBegin.Broadcast(HitNotifyName, WrongMontage);
		FBranchingPointNotifyPayload WrongMesh(Fixture.Enemy->GetMesh(), Fixture.Montage, nullptr, InstanceId);
		Fixture.Anim->OnPlayMontageNotifyBegin.Broadcast(HitNotifyName, WrongMesh);
		FGameplayAbilitySpec* Spec = Fixture.Companion->GetAbilitySystemComponent()->FindAbilitySpecFromClass(UAesirCompanionBasicAttackAbility::StaticClass());
		UAesirCompanionCombatAbility* Ability = Spec ? Cast<UAesirCompanionCombatAbility>(Spec->GetPrimaryInstance()) : nullptr;
		if (TestNotNull(TEXT("The real instanced GAS ability is available"), Ability))
		{
			Ability->HandleMontageEnded(Fixture.Montage, false, InstanceId + 1000);
		}
		TestEqual(TEXT("Wrong instance, montage and mesh notifies cannot cause damage"), Fixture.Health(), 100.0f);
		TestTrue(TEXT("A stale montage completion cannot end the current ability"), Fixture.Executor->IsExecutingCombatAbility());
	}
	else if (Parameters == TEXT("ForeignMontageOwnership"))
	{
		Fixture.Anim->Montage_Play(Fixture.OtherMontage, 1.0f, EMontagePlayReturnType::Duration, 0.0f, true);
		FAnimMontageInstance* Foreign = Fixture.Anim->GetActiveInstanceForMontage(Fixture.OtherMontage);
		if (TestNotNull(TEXT("An external animation starts its own montage instance"), Foreign)) { Case->ForeignMontageId = Foreign->GetInstanceID(); }
		Case->ExpectedHealth = 100.0f; Case->ExpectedTerminal = TEXT("cancelled"); Case->bExpectActualHit = false;
	}
	ADD_LATENT_AUTOMATION_COMMAND(FVerifyCompanionAnimation(Case));
	return true;
}

#endif
