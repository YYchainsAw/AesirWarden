// Copyright (c) 2026 YYchainsAw. All rights reserved.

#pragma once

#include "CoreMinimal.h"
#include "Camera/CameraShakeBase.h"
#include "Subsystems/WorldSubsystem.h"
#include "TimerManager.h"
#include "AesirCombatFeedbackSubsystem.generated.h"

class AActor;
class UPointLightComponent;

UENUM(BlueprintType)
enum class EAesirCombatImpactType : uint8
{
	NormalHit,
	HeavyHit,
	UnblockableHit,
	Blocked,
	PerfectGuard,
	GuardBroken,
	PoiseBroken
};

USTRUCT(BlueprintType)
struct AESIRWARDEN_API FAesirCombatImpactEvent
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aesir|Combat|Feedback")
	EAesirCombatImpactType ImpactType = EAesirCombatImpactType::NormalHit;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aesir|Combat|Feedback")
	TWeakObjectPtr<AActor> Attacker;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aesir|Combat|Feedback")
	TWeakObjectPtr<AActor> Target;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aesir|Combat|Feedback")
	FVector ImpactLocation = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aesir|Combat|Feedback")
	FVector ImpactNormal = FVector::UpVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Aesir|Combat|Feedback")
	float Damage = 0.0f;
};

/** Pure C++ damped oscillator camera shake pattern for combat impacts. */
UCLASS()
class AESIRWARDEN_API UAesirCombatCameraShakePattern : public UCameraShakePattern
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "CameraShake")
	float Duration = 0.16f;

	UPROPERTY(EditAnywhere, Category = "CameraShake")
	float PitchAmplitude = 1.0f;

	UPROPERTY(EditAnywhere, Category = "CameraShake")
	float YawAmplitude = 0.65f;

	UPROPERTY(EditAnywhere, Category = "CameraShake")
	float RollAmplitude = 0.45f;

	UPROPERTY(EditAnywhere, Category = "CameraShake")
	float LocationAmplitude = 3.0f;

	UPROPERTY(EditAnywhere, Category = "CameraShake")
	float Frequency = 34.0f;

protected:
	virtual void GetShakePatternInfoImpl(FCameraShakeInfo& OutInfo) const override;
	virtual void StartShakePatternImpl(const FCameraShakePatternStartParams& Params) override;
	virtual void UpdateShakePatternImpl(
		const FCameraShakePatternUpdateParams& Params, FCameraShakePatternUpdateResult& OutResult) override;
	virtual bool IsFinishedImpl() const override;
	virtual void StopShakePatternImpl(const FCameraShakePatternStopParams& Params) override;

private:
	float ElapsedTime = 0.0f;
	float ActiveDuration = 0.16f;
	bool bActive = false;
};

UCLASS()
class AESIRWARDEN_API UAesirLightHitCameraShake : public UCameraShakeBase
{
	GENERATED_BODY()

public:
	explicit UAesirLightHitCameraShake(const FObjectInitializer& ObjectInitializer);
};

UCLASS()
class AESIRWARDEN_API UAesirHeavyHitCameraShake : public UCameraShakeBase
{
	GENERATED_BODY()

public:
	explicit UAesirHeavyHitCameraShake(const FObjectInitializer& ObjectInitializer);
};

UCLASS()
class AESIRWARDEN_API UAesirPerfectGuardCameraShake : public UCameraShakeBase
{
	GENERATED_BODY()

public:
	explicit UAesirPerfectGuardCameraShake(const FObjectInitializer& ObjectInitializer);
};

DECLARE_MULTICAST_DELEGATE_ThreeParams(
	FAesirCombatCalloutSignature,
	const FText& /*CalloutText*/,
	FLinearColor /*Color*/,
	float /*Duration*/);

/** Coordinates per-actor hitstop, camera shakes, impact light flashes, and HUD callouts. */
UCLASS()
class AESIRWARDEN_API UAesirCombatFeedbackSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;

	void TriggerCombatImpact(const FAesirCombatImpactEvent& Event);
	void TriggerPoiseBreakFeedback(AActor* BrokenActor, AActor* Instigator);
	void ClearActorHitStop(AActor* Actor);

	FAesirCombatCalloutSignature OnCombatCallout;

private:
	void ApplyActorHitStop(AActor* Actor, float TimeDilation, float RealDurationSeconds);
	void RestoreActorHitStop(TWeakObjectPtr<AActor> WeakActor);
	void PlayPlayerImpactShake(const FAesirCombatImpactEvent& Event);
	void SpawnImpactFlash(
		const FVector& Location, const FLinearColor& Color, float Intensity, float Radius, float Duration);
	void RemoveFlashLight(TWeakObjectPtr<UPointLightComponent> WeakLight);
	void BroadcastRelevantCallout(const FAesirCombatImpactEvent& Event);
	bool IsPlayerActor(const AActor* Actor) const;

	TMap<TWeakObjectPtr<AActor>, FTimerHandle> ActiveHitStopTimers;
	TWeakObjectPtr<AActor> FlashHostActor;
	TArray<TWeakObjectPtr<UPointLightComponent>> ActiveFlashLights;
	TArray<FTimerHandle> FlashCleanupTimers;
};
