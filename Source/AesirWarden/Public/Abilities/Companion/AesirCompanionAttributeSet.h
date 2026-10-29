#pragma once

#include "CoreMinimal.h"
#include "AbilitySystemComponent.h"
#include "AttributeSet.h"
#include "AesirCompanionAttributeSet.generated.h"

/** Combat resource owned by the companion ASC; health keeps using AesirAttributeSet. */
UCLASS()
class AESIRWARDEN_API UAesirCompanionAttributeSet : public UAttributeSet
{
	GENERATED_BODY()
public:
	UAesirCompanionAttributeSet();

	UPROPERTY(BlueprintReadOnly, Category = "Aesir|Companion|Resource")
	FGameplayAttributeData Resource;
	GAMEPLAYATTRIBUTE_PROPERTY_GETTER(UAesirCompanionAttributeSet, Resource)
	GAMEPLAYATTRIBUTE_VALUE_GETTER(Resource)
	GAMEPLAYATTRIBUTE_VALUE_SETTER(Resource)
	GAMEPLAYATTRIBUTE_VALUE_INITTER(Resource)

	UPROPERTY(BlueprintReadOnly, Category = "Aesir|Companion|Resource")
	FGameplayAttributeData MaxResource;
	GAMEPLAYATTRIBUTE_PROPERTY_GETTER(UAesirCompanionAttributeSet, MaxResource)
	GAMEPLAYATTRIBUTE_VALUE_GETTER(MaxResource)
	GAMEPLAYATTRIBUTE_VALUE_SETTER(MaxResource)
	GAMEPLAYATTRIBUTE_VALUE_INITTER(MaxResource)

protected:
	virtual void PreAttributeChange(const FGameplayAttribute& Attribute, float& NewValue) override;
};
