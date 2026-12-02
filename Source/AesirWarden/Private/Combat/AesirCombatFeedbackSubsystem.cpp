// Copyright (c) 2026 YYchainsAw. All rights reserved.

#include "Combat/AesirCombatFeedbackSubsystem.h"

#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "Components/PointLightComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Misc/App.h"
#include "Tags/AesirGameplayTags.h"

#define LOCTEXT_NAMESPACE "AesirCombatFeedback"

namespace
{
	void ConfigureCombatShakePattern(
		UAesirCombatCameraShakePattern* Pattern,
		float Duration,
		float Pitch,
		float Yaw,
		float Roll,
		float Location,
		float Frequency)
	{
		if (!Pattern)
		{
			return;
		}
		Pattern->Duration = Duration;
		Pattern->PitchAmplitude = Pitch;
		Pattern->YawAmplitude = Yaw;
		Pattern->RollAmplitude = Roll;
		Pattern->LocationAmplitude = Location;
		Pattern->Frequency = Frequency;
	}
}

void UAesirCombatCameraShakePattern::GetShakePatternInfoImpl(FCameraShakeInfo& OutInfo) const
{
	OutInfo.Duration = FCameraShakeDuration(Duration);
	OutInfo.BlendIn = 0.0f;
	OutInfo.BlendOut = Duration * 0.55f;
}

void UAesirCombatCameraShakePattern::StartShakePatternImpl(const FCameraShakePatternStartParams& Params)
{
	ElapsedTime = 0.0f;
	ActiveDuration = Params.bOverrideDuration ? FMath::Max(Params.DurationOverride, 0.01f) : FMath::Max(Duration, 0.01f);
	bActive = true;
}

void UAesirCombatCameraShakePattern::UpdateShakePatternImpl(
	const FCameraShakePatternUpdateParams& Params, FCameraShakePatternUpdateResult& OutResult)
{
	if (!bActive)
	{
		return;
	}

	ElapsedTime += Params.DeltaTime;
	if (ElapsedTime >= ActiveDuration)
	{
		bActive = false;
		return;
	}

	const float Progress = FMath::Clamp(ElapsedTime / ActiveDuration, 0.0f, 1.0f);
	const float Decay = FMath::Pow(1.0f - Progress, 2.0f);
	const float Omega = Frequency;
	const float WaveA = FMath::Sin(ElapsedTime * Omega);
	const float WaveB = FMath::Cos(ElapsedTime * Omega * 1.37f);
	const float WaveC = FMath::Sin(ElapsedTime * Omega * 0.73f);

	OutResult.Rotation = FRotator(
		PitchAmplitude * WaveA * Decay,
		YawAmplitude * WaveB * Decay,
		RollAmplitude * WaveC * Decay);
	OutResult.Location = FVector(
		LocationAmplitude * 0.5f * WaveB * Decay,
		LocationAmplitude * WaveA * Decay,
		LocationAmplitude * 0.65f * WaveC * Decay);
}

bool UAesirCombatCameraShakePattern::IsFinishedImpl() const
{
	return !bActive;
}

void UAesirCombatCameraShakePattern::StopShakePatternImpl(const FCameraShakePatternStopParams& Params)
{
	bActive = false;
}

UAesirLightHitCameraShake::UAesirLightHitCameraShake(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bSingleInstance = false;
	UAesirCombatCameraShakePattern* Pattern =
		CreateDefaultSubobject<UAesirCombatCameraShakePattern>(TEXT("LightHitShakePattern"));
	ConfigureCombatShakePattern(Pattern, 0.14f, 0.9f, 0.6f, 0.4f, 2.5f, 34.0f);
	SetRootShakePattern(Pattern);
}

UAesirHeavyHitCameraShake::UAesirHeavyHitCameraShake(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bSingleInstance = false;
	UAesirCombatCameraShakePattern* Pattern =
		CreateDefaultSubobject<UAesirCombatCameraShakePattern>(TEXT("HeavyHitShakePattern"));
	ConfigureCombatShakePattern(Pattern, 0.26f, 2.4f, 1.6f, 1.2f, 6.5f, 26.0f);
	SetRootShakePattern(Pattern);
}

UAesirPerfectGuardCameraShake::UAesirPerfectGuardCameraShake(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bSingleInstance = false;
	UAesirCombatCameraShakePattern* Pattern =
		CreateDefaultSubobject<UAesirCombatCameraShakePattern>(TEXT("PerfectGuardShakePattern"));
	ConfigureCombatShakePattern(Pattern, 0.18f, 1.5f, 1.1f, 0.9f, 4.0f, 44.0f);
	SetRootShakePattern(Pattern);
}

void UAesirCombatFeedbackSubsystem::Deinitialize()
{
	if (UWorld* World = GetWorld())
	{
		FTimerManager& TimerManager = World->GetTimerManager();
		for (TPair<TWeakObjectPtr<AActor>, FTimerHandle>& Entry : ActiveHitStopTimers)
		{
			TimerManager.ClearTimer(Entry.Value);
			if (AActor* Actor = Entry.Key.Get())
			{
				Actor->CustomTimeDilation = 1.0f;
			}
		}
		for (FTimerHandle& Handle : FlashCleanupTimers)
		{
			TimerManager.ClearTimer(Handle);
		}
	}

	ActiveHitStopTimers.Reset();
	FlashCleanupTimers.Reset();

	for (const TWeakObjectPtr<UPointLightComponent>& WeakLight : ActiveFlashLights)
	{
		if (UPointLightComponent* Light = WeakLight.Get())
		{
			Light->DestroyComponent();
		}
	}
	ActiveFlashLights.Reset();

	if (AActor* Host = FlashHostActor.Get())
	{
		Host->Destroy();
	}
	FlashHostActor.Reset();

	Super::Deinitialize();
}

void UAesirCombatFeedbackSubsystem::TriggerCombatImpact(const FAesirCombatImpactEvent& Event)
{
	AActor* Attacker = Event.Attacker.Get();
	AActor* Target = Event.Target.Get();
	FVector FlashLocation = Event.ImpactLocation;
	if (FlashLocation.IsNearlyZero() && IsValid(Target))
	{
		FlashLocation = Target->GetActorLocation() + FVector(0.0f, 0.0f, 85.0f);
	}

	switch (Event.ImpactType)
	{
	case EAesirCombatImpactType::PerfectGuard:
		ApplyActorHitStop(Attacker, 0.08f, 0.085f);
		ApplyActorHitStop(Target, 0.15f, 0.07f);
		SpawnImpactFlash(FlashLocation, FLinearColor(1.0f, 0.85f, 0.25f), 14000.0f, 360.0f, 0.12f);
		break;

	case EAesirCombatImpactType::GuardBroken:
		ApplyActorHitStop(Attacker, 0.12f, 0.09f);
		ApplyActorHitStop(Target, 0.08f, 0.10f);
		SpawnImpactFlash(FlashLocation, FLinearColor(1.0f, 0.22f, 0.15f), 16000.0f, 400.0f, 0.14f);
		break;

	case EAesirCombatImpactType::PoiseBroken:
		ApplyActorHitStop(Target, 0.08f, 0.11f);
		SpawnImpactFlash(FlashLocation, FLinearColor(1.0f, 0.80f, 0.22f), 18000.0f, 480.0f, 0.16f);
		break;

	case EAesirCombatImpactType::UnblockableHit:
		ApplyActorHitStop(Attacker, 0.12f, 0.075f);
		ApplyActorHitStop(Target, 0.12f, 0.075f);
		SpawnImpactFlash(FlashLocation, FLinearColor(1.0f, 0.18f, 0.10f), 15000.0f, 420.0f, 0.12f);
		break;

	case EAesirCombatImpactType::HeavyHit:
		ApplyActorHitStop(Attacker, 0.14f, 0.065f);
		ApplyActorHitStop(Target, 0.14f, 0.065f);
		SpawnImpactFlash(FlashLocation, FLinearColor(1.0f, 0.72f, 0.38f), 10000.0f, 320.0f, 0.09f);
		break;

	case EAesirCombatImpactType::Blocked:
		ApplyActorHitStop(Attacker, 0.25f, 0.04f);
		SpawnImpactFlash(FlashLocation, FLinearColor(0.75f, 0.88f, 1.0f), 7500.0f, 260.0f, 0.08f);
		break;

	case EAesirCombatImpactType::NormalHit:
	default:
		ApplyActorHitStop(Attacker, 0.22f, 0.04f);
		ApplyActorHitStop(Target, 0.22f, 0.04f);
		SpawnImpactFlash(FlashLocation, FLinearColor(1.0f, 0.82f, 0.55f), 6500.0f, 240.0f, 0.07f);
		break;
	}

	PlayPlayerImpactShake(Event);
	BroadcastRelevantCallout(Event);
}

void UAesirCombatFeedbackSubsystem::TriggerPoiseBreakFeedback(AActor* BrokenActor, AActor* Instigator)
{
	if (!IsValid(BrokenActor))
	{
		return;
	}

	FAesirCombatImpactEvent Event;
	Event.ImpactType = EAesirCombatImpactType::PoiseBroken;
	Event.Attacker = Instigator;
	Event.Target = BrokenActor;
	Event.ImpactLocation = BrokenActor->GetActorLocation() + FVector(0.0f, 0.0f, 90.0f);
	TriggerCombatImpact(Event);
}

void UAesirCombatFeedbackSubsystem::ClearActorHitStop(AActor* Actor)
{
	if (!Actor)
	{
		return;
	}

	const TWeakObjectPtr<AActor> Key(Actor);
	if (FTimerHandle* ExistingHandle = ActiveHitStopTimers.Find(Key))
	{
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(*ExistingHandle);
		}
		ActiveHitStopTimers.Remove(Key);
	}

	if (IsValid(Actor))
	{
		Actor->CustomTimeDilation = 1.0f;
	}
}

void UAesirCombatFeedbackSubsystem::ApplyActorHitStop(AActor* Actor, float TimeDilation, float RealDurationSeconds)
{
	UWorld* World = GetWorld();
	if (!World || !IsValid(Actor) || Actor->IsActorBeingDestroyed() || RealDurationSeconds <= 0.0f)
	{
		return;
	}

	if (const UAbilitySystemComponent* ASC = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Actor))
	{
		if (ASC->HasMatchingGameplayTag(AesirGameplayTags::State_Dead))
		{
			return;
		}
	}

	const TWeakObjectPtr<AActor> Key(Actor);
	if (FTimerHandle* ExistingHandle = ActiveHitStopTimers.Find(Key))
	{
		World->GetTimerManager().ClearTimer(*ExistingHandle);
	}

	Actor->CustomTimeDilation = FMath::Clamp(TimeDilation, 0.02f, 1.0f);

	FTimerHandle& Handle = ActiveHitStopTimers.FindOrAdd(Key);
	const TWeakObjectPtr<UAesirCombatFeedbackSubsystem> WeakSelf(this);
	World->GetTimerManager().SetTimer(
		Handle,
		[WeakSelf, Key]()
		{
			if (UAesirCombatFeedbackSubsystem* Self = WeakSelf.Get())
			{
				Self->RestoreActorHitStop(Key);
			}
		},
		RealDurationSeconds,
		false);
}

void UAesirCombatFeedbackSubsystem::RestoreActorHitStop(TWeakObjectPtr<AActor> WeakActor)
{
	ActiveHitStopTimers.Remove(WeakActor);
	if (AActor* Actor = WeakActor.Get(); IsValid(Actor))
	{
		Actor->CustomTimeDilation = 1.0f;
	}
}

void UAesirCombatFeedbackSubsystem::PlayPlayerImpactShake(const FAesirCombatImpactEvent& Event)
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	APawn* PlayerPawn = PC ? PC->GetPawn() : nullptr;
	if (!IsValid(PC) || !IsValid(PlayerPawn))
	{
		return;
	}

	const bool bInvolvesPlayer = IsPlayerActor(Event.Attacker.Get()) || IsPlayerActor(Event.Target.Get());
	const bool bNearbyPoiseBreak = Event.ImpactType == EAesirCombatImpactType::PoiseBroken &&
		IsValid(Event.Target.Get()) &&
		FVector::DistSquared(PlayerPawn->GetActorLocation(), Event.Target->GetActorLocation()) <= FMath::Square(2500.0f);
	if (!bInvolvesPlayer && !bNearbyPoiseBreak)
	{
		return;
	}

	TSubclassOf<UCameraShakeBase> ShakeClass = UAesirLightHitCameraShake::StaticClass();
	float Scale = 1.0f;

	switch (Event.ImpactType)
	{
	case EAesirCombatImpactType::PerfectGuard:
		ShakeClass = UAesirPerfectGuardCameraShake::StaticClass();
		Scale = 1.0f;
		break;

	case EAesirCombatImpactType::GuardBroken:
	case EAesirCombatImpactType::PoiseBroken:
		ShakeClass = UAesirHeavyHitCameraShake::StaticClass();
		Scale = 1.25f;
		break;

	case EAesirCombatImpactType::UnblockableHit:
		ShakeClass = UAesirHeavyHitCameraShake::StaticClass();
		Scale = 1.15f;
		break;

	case EAesirCombatImpactType::HeavyHit:
		ShakeClass = UAesirHeavyHitCameraShake::StaticClass();
		Scale = 0.95f;
		break;

	case EAesirCombatImpactType::Blocked:
		ShakeClass = UAesirLightHitCameraShake::StaticClass();
		Scale = 0.7f;
		break;

	case EAesirCombatImpactType::NormalHit:
	default:
		ShakeClass = UAesirLightHitCameraShake::StaticClass();
		Scale = 0.9f;
		break;
	}

	PC->ClientStartCameraShake(ShakeClass, Scale);
}

void UAesirCombatFeedbackSubsystem::SpawnImpactFlash(
	const FVector& Location, const FLinearColor& Color, float Intensity, float Radius, float Duration)
{
	UWorld* World = GetWorld();
	if (!World || !FApp::CanEverRender() || Location.IsNearlyZero() || Duration <= 0.0f)
	{
		return;
	}

	AActor* Host = FlashHostActor.Get();
	if (!IsValid(Host))
	{
		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Host = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
		if (!IsValid(Host))
		{
			return;
		}
		USceneComponent* Root = NewObject<USceneComponent>(Host, TEXT("CombatFeedbackFlashRoot"));
		Root->RegisterComponent();
		Host->SetRootComponent(Root);
		FlashHostActor = Host;
	}

	UPointLightComponent* Light = NewObject<UPointLightComponent>(Host);
	Light->SetMobility(EComponentMobility::Movable);
	Light->SetCastShadows(false);
	Light->SetIntensity(Intensity);
	Light->SetAttenuationRadius(Radius);
	Light->SetLightColor(Color);
	Light->SetWorldLocation(Location);
	Light->RegisterComponent();

	const TWeakObjectPtr<UPointLightComponent> WeakLight(Light);
	ActiveFlashLights.Add(WeakLight);

	FTimerHandle Handle;
	const TWeakObjectPtr<UAesirCombatFeedbackSubsystem> WeakSelf(this);
	World->GetTimerManager().SetTimer(
		Handle,
		[WeakSelf, WeakLight]()
		{
			if (UAesirCombatFeedbackSubsystem* Self = WeakSelf.Get())
			{
				Self->RemoveFlashLight(WeakLight);
			}
		},
		Duration,
		false);
	FlashCleanupTimers.Add(Handle);
}

void UAesirCombatFeedbackSubsystem::RemoveFlashLight(TWeakObjectPtr<UPointLightComponent> WeakLight)
{
	ActiveFlashLights.Remove(WeakLight);
	if (UPointLightComponent* Light = WeakLight.Get(); IsValid(Light))
	{
		Light->DestroyComponent();
	}
}

void UAesirCombatFeedbackSubsystem::BroadcastRelevantCallout(const FAesirCombatImpactEvent& Event)
{
	switch (Event.ImpactType)
	{
	case EAesirCombatImpactType::PerfectGuard:
		if (IsPlayerActor(Event.Target.Get()) || IsPlayerActor(Event.Attacker.Get()))
		{
			OnCombatCallout.Broadcast(
				LOCTEXT("PerfectGuardCallout", "完美格挡"),
				FLinearColor(1.0f, 0.84f, 0.28f, 1.0f),
				0.85f);
		}
		break;

	case EAesirCombatImpactType::GuardBroken:
		if (IsPlayerActor(Event.Target.Get()))
		{
			OnCombatCallout.Broadcast(
				LOCTEXT("GuardBrokenCallout", "破防！"),
				FLinearColor(1.0f, 0.22f, 0.16f, 1.0f),
				1.10f);
		}
		break;

	case EAesirCombatImpactType::PoiseBroken:
		OnCombatCallout.Broadcast(
			LOCTEXT("PoiseBrokenCallout", "Boss 破韧！"),
			FLinearColor(1.0f, 0.80f, 0.22f, 1.0f),
			1.20f);
		break;

	case EAesirCombatImpactType::Blocked:
		if (IsPlayerActor(Event.Target.Get()))
		{
			OnCombatCallout.Broadcast(
				LOCTEXT("BlockedCallout", "格挡"),
				FLinearColor(0.76f, 0.88f, 1.0f, 1.0f),
				0.55f);
		}
		break;

	default:
		break;
	}
}

bool UAesirCombatFeedbackSubsystem::IsPlayerActor(const AActor* Actor) const
{
	const UWorld* World = GetWorld();
	const APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	return IsValid(Actor) && PC && Actor == PC->GetPawn();
}

#undef LOCTEXT_NAMESPACE
