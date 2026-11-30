#include "Characters/Companion/AesirCompanionCharacter.h"

#include "Abilities/AesirAbilitySystemComponent.h"
#include "Abilities/AesirAttributeSet.h"
#include "Abilities/Companion/AesirCompanionAttributeSet.h"
#include "AI/Companion/AesirCompanionCombatComponent.h"
#include "Animation/AnimMontage.h"
#include "Combat/AesirHealthComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Tags/AesirGameplayTags.h"

AAesirCompanionCharacter::AAesirCompanionCharacter()
{
	PrimaryActorTick.bCanEverTick = false;
	CompanionAbilitySystem = CreateDefaultSubobject<UAesirAbilitySystemComponent>(TEXT("CompanionAbilitySystem"));
	CoreAttributes = CreateDefaultSubobject<UAesirAttributeSet>(TEXT("CompanionCoreAttributes"));
	CompanionAttributes = CreateDefaultSubobject<UAesirCompanionAttributeSet>(TEXT("CompanionResourceAttributes"));
	CompanionCombat = CreateDefaultSubobject<UAesirCompanionCombatComponent>(TEXT("ScopedCompanionCombat"));
}

UAbilitySystemComponent* AAesirCompanionCharacter::GetAbilitySystemComponent() const
{
	return CompanionAbilitySystem;
}

bool AAesirCompanionCharacter::GetCombatAnimation(const FString& AbilityId, UAnimMontage*& OutMontage, float& OutPlayRate) const
{
	OutMontage = nullptr;
	OutPlayRate = 1.0f;
	if (AbilityId == TEXT("ability.alice.basic_attack"))
	{
		OutMontage = BasicAttackMontage;
		OutPlayRate = BasicAttackPlayRate;
	}
	else if (AbilityId == TEXT("ability.alice.explosion"))
	{
		OutMontage = ExplosionMontage;
		OutPlayRate = ExplosionPlayRate;
	}
	return IsValid(OutMontage) && FMath::IsFinite(OutPlayRate) && OutPlayRate > 0.0f;
}

void AAesirCompanionCharacter::BeginPlay()
{
	Super::BeginPlay();
	// Preserve the existing Blueprint health component rather than introducing a duplicate native one.
	LinkedHealth = FindComponentByClass<UAesirHealthComponent>();
	if (!LinkedHealth.IsValid())
	{
		UAesirHealthComponent* Health = NewObject<UAesirHealthComponent>(this, TEXT("CompanionHealthRuntime"));
		AddInstanceComponent(Health);
		Health->RegisterComponent();
		Health->SynchronizeHealthFromGAS(Health->GetMaxHealth(), Health->GetMaxHealth());
		LinkedHealth = Health;
	}
	CompanionAbilitySystem->InitAbilityActorInfo(this, this);
	CoreAttributes->SetMaxHealth(LinkedHealth->GetMaxHealth());
	CoreAttributes->SetHealth(LinkedHealth->GetCurrentHealth());
	CompanionAbilitySystem->GetGameplayAttributeValueChangeDelegate(UAesirAttributeSet::GetHealthAttribute())
		.AddUObject(this, &AAesirCompanionCharacter::HandleGASHealthChanged);
	LinkedHealth->OnHealthChanged.AddUniqueDynamic(this, &AAesirCompanionCharacter::HandleLegacyHealthChanged);
	LinkedHealth->OnDeath.AddUniqueDynamic(this, &AAesirCompanionCharacter::HandleCompanionDeath);
	CompanionCombat->InitializeAbilities();

	TInlineComponentArray<UPrimitiveComponent*> PrimitiveComponents;
	GetComponents(PrimitiveComponents);
	for (UPrimitiveComponent* PrimitiveComponent : PrimitiveComponents)
	{
		if (IsValid(PrimitiveComponent))
		{
			PrimitiveComponent->SetCollisionResponseToChannel(
				ECC_Camera,
				ECR_Ignore);
		}
	}
	
}

void AAesirCompanionCharacter::HandleGASHealthChanged(const FOnAttributeChangeData& Data)
{
	if (bSynchronizingHealth || !LinkedHealth.IsValid()) { return; }
	TGuardValue<bool> Guard(bSynchronizingHealth, true);
	LinkedHealth->SynchronizeHealthFromGAS(Data.NewValue, CoreAttributes->GetMaxHealth());
}

void AAesirCompanionCharacter::HandleLegacyHealthChanged(float CurrentHealth, float MaxHealth, float)
{
	if (bSynchronizingHealth) { return; }
	TGuardValue<bool> Guard(bSynchronizingHealth, true);
	CompanionAbilitySystem->SetNumericAttributeBase(UAesirAttributeSet::GetMaxHealthAttribute(), MaxHealth);
	CompanionAbilitySystem->SetNumericAttributeBase(UAesirAttributeSet::GetHealthAttribute(), CurrentHealth);
}

void AAesirCompanionCharacter::HandleCompanionDeath(AController*, AActor*)
{
	CompanionAbilitySystem->AddLooseGameplayTag(AesirGameplayTags::State_Dead);
	CompanionCombat->ResetCombatContext(TEXT("COMPANION_DEAD"));
	CompanionAbilitySystem->CancelAllAbilities();
}

void AAesirCompanionCharacter::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);

}

