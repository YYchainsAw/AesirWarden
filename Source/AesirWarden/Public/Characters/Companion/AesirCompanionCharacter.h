#pragma once

#include "CoreMinimal.h"
#include "AbilitySystemInterface.h"
#include "GameFramework/Character.h"
#include "AesirCompanionCharacter.generated.h"

class UAesirAbilitySystemComponent;
class UAesirAttributeSet;
class UAesirCompanionAttributeSet;
class UAesirCompanionCombatComponent;
class UAesirHealthComponent;
class UAbilitySystemComponent;
class UAnimMontage;
struct FOnAttributeChangeData;

UCLASS()
class AESIRWARDEN_API AAesirCompanionCharacter : public ACharacter, public IAbilitySystemInterface
{
	GENERATED_BODY()

public:
	AAesirCompanionCharacter();
	virtual UAbilitySystemComponent* GetAbilitySystemComponent() const override;
	UAesirCompanionCombatComponent* GetCompanionCombatComponent() const { return CompanionCombat; }
	bool GetCombatAnimation(const FString& AbilityId, UAnimMontage*& OutMontage, float& OutPlayRate) const;

	UFUNCTION(BlueprintPure, Category = "Aesir|Companion")
	FName GetCompanionId() const
	{
		return CompanionId;
	}
protected:
	virtual void BeginPlay() override;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly,
	Category = "Aesir|Companion",
	meta = (AllowPrivateAccess = "true"))
	FName CompanionId = TEXT("companion.alice");

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Aesir|Companion|Combat Animation")
	TObjectPtr<UAnimMontage> BasicAttackMontage;
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Aesir|Companion|Combat Animation")
	TObjectPtr<UAnimMontage> ExplosionMontage;
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Aesir|Companion|Combat Animation", meta = (ClampMin = "0.1"))
	float BasicAttackPlayRate = 1.0f;
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Aesir|Companion|Combat Animation", meta = (ClampMin = "0.1"))
	float ExplosionPlayRate = 1.0f;
public:	
	virtual void SetupPlayerInputComponent(class UInputComponent* PlayerInputComponent) override;

private:
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Aesir|Companion|Abilities", meta = (AllowPrivateAccess = "true"))
	TObjectPtr<UAesirAbilitySystemComponent> CompanionAbilitySystem;
	UPROPERTY(VisibleAnywhere, Category = "Aesir|Companion|Attributes")
	TObjectPtr<UAesirAttributeSet> CoreAttributes;
	UPROPERTY(VisibleAnywhere, Category = "Aesir|Companion|Attributes")
	TObjectPtr<UAesirCompanionAttributeSet> CompanionAttributes;
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Aesir|Companion|Combat", meta = (AllowPrivateAccess = "true"))
	TObjectPtr<UAesirCompanionCombatComponent> CompanionCombat;
	TWeakObjectPtr<UAesirHealthComponent> LinkedHealth;
	bool bSynchronizingHealth = false;
	void HandleGASHealthChanged(const FOnAttributeChangeData& Data);
	UFUNCTION()
	void HandleLegacyHealthChanged(float CurrentHealth, float MaxHealth, float Delta);
	UFUNCTION()
	void HandleCompanionDeath(AController* InstigatorController, AActor* DamageCauser);
};
