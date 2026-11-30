#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "AesirCompanionAnimationEditorLibrary.generated.h"

/** Local restoration and project montage authoring, with no edits to source packs or maps. */
UCLASS()
class AESIRWARDEN_API UAesirCompanionAnimationEditorLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()
public:
	UFUNCTION(BlueprintCallable, Category="Aesir|Editor", meta=(DevelopmentOnly))
	static bool CreateCompanionCombatAnimationAssets(const FString& SourceProjectDirectory);

	UFUNCTION(BlueprintCallable, Category="Aesir|Editor", meta=(DevelopmentOnly))
	static FString GetCompanionCombatAnimationAssetReport();
};
