#include "Abilities/Companion/AesirCompanionAttributeSet.h"

UAesirCompanionAttributeSet::UAesirCompanionAttributeSet()
{
	InitMaxResource(100.0f);
	InitResource(100.0f);
}

void UAesirCompanionAttributeSet::PreAttributeChange(const FGameplayAttribute& Attribute, float& NewValue)
{
	Super::PreAttributeChange(Attribute, NewValue);
	if (Attribute == GetMaxResourceAttribute()) { NewValue = FMath::Max(1.0f, NewValue); }
	else if (Attribute == GetResourceAttribute()) { NewValue = FMath::Clamp(NewValue, 0.0f, GetMaxResource()); }
}
