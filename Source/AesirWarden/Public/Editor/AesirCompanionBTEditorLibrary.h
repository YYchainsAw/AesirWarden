#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "AesirCompanionBTEditorLibrary.generated.h"

/** Creates the editable scoped-combat wrapper while preserving Alice's authored follow tree. */
UCLASS()
class AESIRWARDEN_API UAesirCompanionBTEditorLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()
public:
	UFUNCTION(BlueprintCallable, Category = "Aesir|Editor", meta = (DevelopmentOnly))
	static bool CreateCompanionCombatTreeAssets();

	/** Read-only structural validation and asset paths. Returns a JSON report, never gameplay evidence. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Editor", meta = (DevelopmentOnly))
	static FString GetCompanionCombatTreeAssetReport();
};
