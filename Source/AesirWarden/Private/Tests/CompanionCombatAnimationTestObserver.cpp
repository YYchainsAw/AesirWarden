#include "Tests/CompanionCombatAnimationTestObserver.h"

#include "AbilitySystemComponent.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"

void UAesirCompanionAnimationTestObserver::HandleStarted(UAnimMontage* Montage)
{
	if (bHandled || !Anim.IsValid() || !AbilitySystem.IsValid()) { return; }
	bHandled = true;
	AbilitySystem->CancelAllAbilities();
	if (bReplaceWithSameAsset)
	{
		Anim->Montage_Play(Montage, 1.0f, EMontagePlayReturnType::Duration, 0.0f, true);
		if (const FAnimMontageInstance* Replacement = Anim->GetActiveInstanceForMontage(Montage))
		{
			ReplacementInstanceId = Replacement->GetInstanceID();
		}
	}
}
