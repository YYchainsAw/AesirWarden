// Copyright (c) 2026 YYchainsAw. All rights reserved. Third-party assets belong to their respective owners.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Framework/Flow/AesirLevelFlowTypes.h"
#include "Components/SlateWrapperTypes.h"
#include "TimerManager.h"
#include "AesirLevelFlowDirector.generated.h"

class ACameraActor;
class ALevelSequenceActor;
class APawn;
class APlayerController;
class ULevelSequencePlayer;
class UUserWidget;
class UWorldPartitionStreamingSourceComponent;

/** One placed actor owns the first-level menu, opening and gameplay handoff. */
UCLASS(Blueprintable)
class AESIRWARDEN_API AAesirLevelFlowDirector : public AActor
{
	GENERATED_BODY()

public:
	AAesirLevelFlowDirector();

	/** Enter the startup menu once initialization has completed. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Level Flow")
	bool EnterMainMenu();

	/** Called by the menu's Start button. Repeated requests are rejected. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Level Flow")
	bool RequestStartGame();

	/** Exit from the menu without waiting for any external service. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Level Flow")
	bool RequestQuitGame();

	UFUNCTION(BlueprintPure, Category = "Aesir|Level Flow")
	EAesirLevelFlowState GetFlowState() const { return CurrentState; }

	/** Complete the opening and restore gameplay control. Rejected while pawn presentation is pending. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Level Flow")
	bool EnterExploration();

	/** Cancel pawn presentation, evaluate any active sequence's end, and use the normal camera handoff. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Level Flow")
	bool SkipOpeningCinematic();

	/** Enter local combat with the registered match objective and start companion handoff when configured. */
	UFUNCTION(BlueprintCallable, Category = "Aesir|Level Flow|Combat")
	bool BeginBossCombat(AActor* PrimaryHostile);

	UFUNCTION(BlueprintCallable, Category = "Aesir|Level Flow|Combat")
	void EndBossCombat(bool bReturnToExploration = true);

	UPROPERTY(BlueprintAssignable, Category = "Aesir|Level Flow")
	FAesirLevelFlowStateChanged OnFlowStateChanged;

	/** Pins the start area while the menu and opening camera are active. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Aesir|Level Flow|Streaming")
	TObjectPtr<UWorldPartitionStreamingSourceComponent> StartupStreamingSource;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** Native presentation hooks run on the possessed pawn without replacing its AnimInstance. */
	virtual void PrepareMainMenuPresentation();
	virtual bool BeginOpeningPresentation();
	virtual void FinishOpeningPresentation(bool bSkipped);
	virtual bool TrySkipOpeningPresentation();
	virtual bool IsGameplayCameraReady() const;
	virtual float GetGameplayCameraBlendTime() const;
	bool IsOpeningPresentationPending() const { return bOpeningPresentationPending; }
	void CompleteOpeningPresentation();
	/** Restore the locked menu after presentation validation fails; never fall through into combat. */
	void AbortOpeningPresentation(FText FailureStatus);

	/** Bind the menu's Blueprint dispatcher here, before the widget is added to the viewport. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Aesir|Level Flow")
	void OnMainMenuCreated(UUserWidget* MenuWidget);

	/** Use this for authored presentation, e.g. hiding/showing the existing combat HUD. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Aesir|Level Flow")
	void OnPhaseChanged(EAesirLevelFlowState PreviousState, EAesirLevelFlowState NewState);

	UPROPERTY(EditInstanceOnly, BlueprintReadOnly, Category = "Aesir|Level Flow|Scene")
	TObjectPtr<ACameraActor> MenuCamera;

	/** First-level objective, independent of companion service availability. */
	UPROPERTY(EditInstanceOnly, BlueprintReadOnly, Category = "Aesir|Level Flow|Combat")
	TObjectPtr<AActor> PrimaryMatchBoss;

	/** Optional placed Sequence actor. Keep its Auto Play disabled in the level. */
	UPROPERTY(EditInstanceOnly, BlueprintReadOnly, Category = "Aesir|Level Flow|Scene")
	TObjectPtr<ALevelSequenceActor> OpeningSequenceActor;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Aesir|Level Flow|UI")
	TSubclassOf<UUserWidget> MainMenuWidgetClass;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Aesir|Level Flow|UI")
	int32 MainMenuZOrder = 100;

	/** Only these configured HUD classes are hidden; unrelated UI is left under its owner's control. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Aesir|Level Flow|UI")
	TArray<TSubclassOf<UUserWidget>> GameplayHUDWidgetClasses;

	/** Camera blend duration after the opening, or directly from the menu when no sequence is set. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Aesir|Level Flow|Camera", meta = (ClampMin = "0.0", Units = "s"))
	float OpeningBlendTime = 0.6f;

	UPROPERTY(EditDefaultsOnly, Category = "Aesir|Level Flow|Initialization", meta = (ClampMin = "0.1", Units = "s"))
	float InitializationTimeout = 10.0f;

	UPROPERTY(EditDefaultsOnly, Category = "Aesir|Level Flow|Streaming", meta = (ClampMin = "1.0", Units = "s"))
	float GameplayStreamingTimeout = 30.0f;

	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "Aesir|Level Flow|Runtime")
	bool bStartupStreamingReady = false;

	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "Aesir|Level Flow|Runtime")
	EAesirLevelFlowState CurrentState = EAesirLevelFlowState::Uninitialized;

	UPROPERTY(Transient, BlueprintReadOnly, Category = "Aesir|Level Flow|Runtime")
	TObjectPtr<APlayerController> PlayerControllerRef;

	UPROPERTY(Transient, BlueprintReadOnly, Category = "Aesir|Level Flow|Runtime")
	TObjectPtr<APawn> PlayerPawnRef;

	UPROPERTY(Transient, BlueprintReadOnly, Category = "Aesir|Level Flow|Runtime")
	TObjectPtr<UUserWidget> MainMenuRef;

private:
	friend class UAesirStartMenuEditorLibrary;

	void TryInitializeFlow();
	void RecoverMainMenuAfterOpeningFailure();
	void RefreshMenuStreamingState();
	void TryCompleteRetry();
	bool IsStartupStreamingReady() const;
	void PresentMainMenu();
	void HideGameplayHUD();
	void RestoreGameplayHUD();
	bool RefreshPlayerReferences();
	void SetFlowState(EAesirLevelFlowState NewState);
	void AcquireInputLocks();
	void ReleaseInputLocks();
	void BeginGameplayCameraHandoff();
	void PlayOpeningSequenceOrHandoff();
	void CompleteGameplayCameraHandoff();
	void UnbindOpeningSequence();
	void HandleCompanionEncounterClosed();
	void TryBeginCompanionEncounter();

	UFUNCTION()
	void HandleEncounterBossDeath(AController* InstigatedBy, AActor* DamageCauser);

	UFUNCTION()
	void HandleOpeningSequenceFinished();

	UFUNCTION()
	void HandleStartRequested();

	UFUNCTION()
	void HandleQuitRequested();

	UPROPERTY(Transient)
	TObjectPtr<ULevelSequencePlayer> ActiveOpeningPlayer;

	// Release locks on the same controller that received them, even if possession changes.
	TWeakObjectPtr<APlayerController> InputLockController;
	FTimerHandle InitializationTimerHandle;
	FTimerHandle CameraHandoffTimerHandle;
	FTimerHandle MenuStreamingTimerHandle;
	FTimerHandle CompanionHandoffTimer;
	FTimerHandle RetryStreamingTimerHandle;
	TWeakObjectPtr<AActor> EncounterBoss;
	double InitializationStartedAt = 0.0;
	double GameplayStreamingStartedAt = 0.0;
	bool bInitialized = false;
	bool bOwnsLevelFlow = false;
	bool bOwnsInputLocks = false;
	bool bCameraHandoffStarted = false;
	bool bOpeningPresentationPending = false;
	bool bWaitingForGameplayStreaming = false;
	bool bMenuFocusInitialized = false;
	bool bRetryPending = false;
	FText OpeningFailureStatus;
	TMap<TWeakObjectPtr<UUserWidget>, ESlateVisibility> HiddenGameplayHUD;
};
