#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "CompanionCombatAnimationTestObserver.generated.h"

class UAbilitySystemComponent;
class UAnimInstance;
class UAnimMontage;

/** Receives the engine's synchronous start event in isolated animation regressions. */
UCLASS(Transient)
class UAesirCompanionAnimationTestObserver : public UObject
{
	GENERATED_BODY()
public:
	TWeakObjectPtr<UAnimInstance> Anim;
	TWeakObjectPtr<UAbilitySystemComponent> AbilitySystem;
	bool bReplaceWithSameAsset = false;
	bool bHandled = false;
	int32 ReplacementInstanceId = INDEX_NONE;
	UFUNCTION()
	void HandleStarted(UAnimMontage* Montage);
};
