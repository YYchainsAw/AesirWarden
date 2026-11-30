#include "Editor/AesirCompanionAnimationEditorLibrary.h"

#include "AesirWarden.h"

#if WITH_EDITOR
#include "AnimGraphNode_Root.h"
#include "AnimGraphNode_Slot.h"
#include "Animation/AnimBlueprint.h"
#include "Animation/AnimMontage.h"
#include "Animation/AnimSequence.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/Skeleton.h"
#include "AnimNotifies/AnimNotify_PlayMontageNotify.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Characters/Companion/AesirCompanionCharacter.h"
#include "Components/SkeletalMeshComponent.h"
#include "ControlRig.h"
#include "ControlRigObjectBinding.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "EdGraph/EdGraphPin.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/MetaData.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"

namespace AesirCompanionAnimationEditor
{
constexpr TCHAR CompanionPath[] = TEXT("/Game/Aesir/Characters/Companions/BP_AliceCompanion.BP_AliceCompanion");
constexpr TCHAR AnimBlueprintPath[] = TEXT("/Game/Aesir/Animations/Companions/Alice/ABP_Alice.ABP_Alice");
constexpr TCHAR SkeletonPath[] = TEXT("/Game/ThirdParty/Epic/ParagonSparrow/Characters/Heroes/Sparrow/Meshes/Sparrow_Skeleton.Sparrow_Skeleton");
constexpr TCHAR MeshPath[] = TEXT("/Game/ThirdParty/Epic/ParagonSparrow/Characters/Heroes/Sparrow/Meshes/Sparrow.Sparrow");
constexpr TCHAR ClipPackagePrefix[] = TEXT("/Game/ThirdParty/Epic/ParagonSparrow/Characters/Heroes/Sparrow/Animations/");
constexpr TCHAR SourcePrefix[] = TEXT("/Game/ParagonSparrow/Characters/Heroes/Sparrow/Animations/");
constexpr TCHAR MontagePrefix[] = TEXT("/Game/Aesir/Animations/Companions/Alice/Montages/");
const FName HitName(TEXT("CompanionCombatHit"));
const FName SlotName(TEXT("DefaultSlot"));
TArray<TSharedPtr<FJsonValue>> SourceNotificationObservations;

struct FAnimationSpec
{
	const TCHAR* Sequence;
	const TCHAR* Montage;
	const TCHAR* Property;
	const TCHAR* RateProperty;
	float HitFraction;
};
const FAnimationSpec Specs[] = {
	{TEXT("Primary_Fire_Med"), TEXT("AM_Alice_BasicAttack"), TEXT("BasicAttackMontage"), TEXT("BasicAttackPlayRate"), 0.32f},
	{TEXT("Q_Ability"), TEXT("AM_Alice_Explosion"), TEXT("ExplosionMontage"), TEXT("ExplosionPlayRate"), 0.45f},
};

float HitTimeFor(const UAnimSequence* Sequence, const FAnimationSpec& Spec)
{
	float Time = 0.0f;
	const FString& Metadata = Sequence->GetOutermost()->GetMetaData().GetValue(Sequence, TEXT("AesirCompanionHitTime"));
	if (LexTryParseString(Time, *Metadata) && Time > 0.0f && Time < Sequence->GetPlayLength()) { return Time; }
	return Sequence->GetPlayLength() * Spec.HitFraction;
}

bool Fail(const TCHAR* Message)
{
	UE_LOG(LogAesirWarden, Error, TEXT("Companion animation setup: %s"), Message);
	return false;
}

FString ObjectPath(const FString& Package) { return Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Package); }

template<class T> T* Load(const FString& Path) { return LoadObject<T>(nullptr, *Path, nullptr, LOAD_NoWarn); }

bool Save(UObject* Asset)
{
	const FString Filename = FPackageName::LongPackageNameToFilename(Asset->GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	Asset->MarkPackageDirty();
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	Args.SaveFlags = SAVE_NoError;
	return UPackage::SavePackage(Asset->GetOutermost(), Asset, *Filename, Args);
}

bool SameRawBones(const USkeleton* Source, const USkeleton* Target)
{
	if (!Source || !Target) { return false; }
	const FReferenceSkeleton& A = Source->GetReferenceSkeleton();
	const FReferenceSkeleton& B = Target->GetReferenceSkeleton();
	if (A.GetRawBoneNum() != B.GetRawBoneNum()) { return false; }
	for (int32 Index = 0; Index < A.GetRawBoneNum(); ++Index)
	{
		if (A.GetBoneName(Index) != B.GetBoneName(Index) || A.GetParentIndex(Index) != B.GetParentIndex(Index) ||
			!A.GetRefBonePose()[Index].Equals(B.GetRefBonePose()[Index], 0.001f)) { return false; }
	}
	return true;
}

bool HasOutputSlot(const UAnimBlueprint* Blueprint)
{
	if (!Blueprint) { return false; }
	TArray<UAnimGraphNode_Root*> Roots;
	FBlueprintEditorUtils::GetAllNodesOfClass(Blueprint, Roots);
	for (const UAnimGraphNode_Root* Root : Roots)
	{
		if (!Root || Root->GetGraph()->GetFName() != TEXT("AnimGraph")) { continue; }
		for (const UEdGraphPin* Pin : Root->Pins)
		{
			if (Pin->Direction != EGPD_Input) { continue; }
			for (const UEdGraphPin* Link : Pin->LinkedTo)
			{
				const UAnimGraphNode_Slot* Slot = Link ? Cast<UAnimGraphNode_Slot>(Link->GetOwningNode()) : nullptr;
				if (!Slot || Slot->Node.SlotName != SlotName) { continue; }
				for (const UEdGraphPin* Source : Slot->Pins)
				{
					if (Source->Direction == EGPD_Input && Source->PinName == TEXT("Source") && Source->LinkedTo.Num() == 1) { return true; }
				}
			}
		}
	}
	return false;
}

bool ValidateMontage(const UAnimMontage* Montage, const UAnimSequence* Sequence, const USkeleton* Skeleton, float HitTime)
{
	if (!Montage || !Sequence || Montage->GetSkeleton() != Skeleton || Montage->SlotAnimTracks.Num() != 1 ||
		Montage->SlotAnimTracks[0].SlotName != SlotName || Montage->SlotAnimTracks[0].AnimTrack.AnimSegments.Num() != 1 ||
		Montage->SlotAnimTracks[0].AnimTrack.AnimSegments[0].GetAnimReference() != Sequence ||
		!FMath::IsNearlyEqual(Montage->GetPlayLength(), Sequence->GetPlayLength()) || Montage->Notifies.Num() != 1)
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Montage validation: %s skeleton=%s expected=%s slots=%d length=%f expected=%f notifies=%d"),
			*GetPathNameSafe(Montage), *GetPathNameSafe(Montage ? Montage->GetSkeleton() : nullptr), *GetPathNameSafe(Skeleton),
			Montage ? Montage->SlotAnimTracks.Num() : -1, Montage ? Montage->GetPlayLength() : -1.0f,
			Sequence ? Sequence->GetPlayLength() : -1.0f, Montage ? Montage->Notifies.Num() : -1);
		return false;
	}
	const FAnimNotifyEvent& Event = Montage->Notifies[0];
	const UAnimNotify_PlayMontageNotify* Notify = Cast<UAnimNotify_PlayMontageNotify>(Event.Notify);
	const bool bValid = Notify && Notify->GetNotifyName() == HitName.ToString() && Event.IsBranchingPoint() &&
		FMath::IsNearlyEqual(Event.GetTime(), HitTime, 0.001f);
	if (!bValid)
	{
		UE_LOG(LogAesirWarden, Display, TEXT("Montage notify validation: %s class=%s name=%s branch=%d time=%f expected=%f"),
			*Montage->GetPathName(), *GetNameSafe(Event.Notify), Notify ? *Notify->GetNotifyName() : TEXT("none"),
			Event.IsBranchingPoint(), Event.GetTime(), HitTime);
	}
	return bValid;
}

bool RestoreSequences(const FString& SourceProjectDirectory, USkeleton* Skeleton, USkeletalMesh* Mesh)
{
	bool bNeedsRestore = false;
	for (const FAnimationSpec& Spec : Specs)
	{
		const FString Package = FString(ClipPackagePrefix) + Spec.Sequence;
		UAnimSequence* Existing = Load<UAnimSequence>(ObjectPath(Package));
		if (Existing)
		{
			if (Existing->GetSkeleton() != Skeleton || Existing->GetPlayLength() <= 0.0f) { return Fail(TEXT("an existing local animation has an incompatible skeleton.")); }
		}
		else if (FPackageName::DoesPackageExist(Package)) { return Fail(TEXT("an existing animation package could not be loaded; preserving it.")); }
		else { bNeedsRestore = true; }
	}
	if (!bNeedsRestore) { return true; }
	const FString SourceContent = FPaths::ConvertRelativePathToFull(FPaths::Combine(SourceProjectDirectory, TEXT("Content/ParagonSparrow/")));
	for (const FAnimationSpec& Spec : Specs)
	{
		if (!FPaths::FileExists(FPaths::Combine(SourceContent, TEXT("Characters/Heroes/Sparrow/Animations/"), FString(Spec.Sequence) + TEXT(".uasset"))))
		{
			return Fail(TEXT("complete local Sparrow source project is required to restore both combat clips."));
		}
	}
	struct FMountGuard
	{
		FString Content;
		explicit FMountGuard(const FString& InContent) : Content(InContent)
		{
			Content.RemoveFromEnd(TEXT("/")); Content += TEXT("/");
			FPackageName::RegisterMountPoint(TEXT("/Game/ParagonSparrow/"), Content);
		}
		~FMountGuard() { FPackageName::UnRegisterMountPoint(TEXT("/Game/ParagonSparrow/"), Content); }
	} Mount(SourceContent);
	for (const FAnimationSpec& Spec : Specs)
	{
		const FString TargetPackage = FString(ClipPackagePrefix) + Spec.Sequence;
		if (Load<UAnimSequence>(ObjectPath(TargetPackage))) { continue; }
		UAnimSequence* Source = Load<UAnimSequence>(ObjectPath(FString(SourcePrefix) + Spec.Sequence));
		if (!Source || !SameRawBones(Source->GetSkeleton(), Skeleton)) { return Fail(TEXT("source combat clip does not have exactly the current Sparrow skeleton/bind pose.")); }
		auto Observation = MakeShared<FJsonObject>();
		Observation->SetStringField(TEXT("source"), Source->GetPathName());
		Observation->SetNumberField(TEXT("length_seconds"), Source->GetPlayLength());
		TArray<TSharedPtr<FJsonValue>> SourceNotifies;
		float HitTime = Source->GetPlayLength() * Spec.HitFraction;
		FString SelectedMarker;
		for (const FAnimNotifyEvent& Event : Source->Notifies)
		{
			const FString Name = Event.Notify ? Event.Notify->GetNotifyName() : Event.NotifyName.ToString();
			auto Marker = MakeShared<FJsonObject>();
			Marker->SetStringField(TEXT("name"), Name); Marker->SetNumberField(TEXT("time"), Event.GetTime());
			SourceNotifies.Add(MakeShared<FJsonValueObject>(Marker));
			const bool bLikelyRelease = Name.Contains(TEXT("Release")) || Name.Contains(TEXT("Fire")) || Name.Contains(TEXT("Shoot"));
			if (SelectedMarker.IsEmpty() && bLikelyRelease && Event.GetTime() > 0.0f && Event.GetTime() < Source->GetPlayLength())
			{
				HitTime = Event.GetTime(); SelectedMarker = Name;
			}
		}
		Observation->SetArrayField(TEXT("notifies"), SourceNotifies);
		Observation->SetNumberField(TEXT("selected_hit_time"), HitTime);
		Observation->SetStringField(TEXT("selection"), SelectedMarker.IsEmpty() ? TEXT("initial duration fraction; visual calibration pending") : SelectedMarker);
		SourceNotificationObservations.Add(MakeShared<FJsonValueObject>(Observation));
		UAnimSequence* Copy = DuplicateObject<UAnimSequence>(Source, CreatePackage(*TargetPackage), Spec.Sequence);
		Copy->ClearFlags(RF_Transient);
		Copy->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
		Copy->SetSkeleton(Skeleton);
		// UE 5.8's duplicated sequencer model retains its FK rig's transient
		// binding to the source skeleton. Rebind only rigs owned by this copy
		// before PostEditChange validates the tracks against the target.
		TArray<UObject*> Subobjects;
		GetObjectsWithOuter(Copy, Subobjects, EGetObjectsFlags::IncludeNestedObjects);
		for (UObject* Subobject : Subobjects)
		{
			if (UControlRig* Rig = Cast<UControlRig>(Subobject))
			{
				Rig->SetObjectBinding(MakeShared<FControlRigObjectBinding>());
				Rig->GetObjectBinding()->BindToObject(Skeleton);
			}
		}
		Copy->SetPreviewMesh(Mesh, false);
		Copy->ClearRetargetSourceAsset();
		Copy->RetargetSource = NAME_None;
		Copy->bEnableRootMotion = false;
		Copy->bForceRootLock = true;
		Copy->RootMotionRootLock = ERootMotionRootLock::AnimFirstFrame;
		Copy->GetOutermost()->GetMetaData().SetValue(Copy, TEXT("AesirCompanionHitTime"), *FString::SanitizeFloat(HitTime));
		Copy->GetOutermost()->GetMetaData().SetValue(Copy, TEXT("AesirCompanionHitSource"),
			SelectedMarker.IsEmpty() ? TEXT("initial duration fraction; visual calibration pending") : *SelectedMarker);
		// Source-pack notifications must not spawn arrows, sound or duplicate damage.
		// The project montage owns its one authoritative hit notification.
		Copy->Notifies.Reset();
		Copy->PostEditChange();
		FAssetRegistryModule::AssetCreated(Copy);
		if (!Save(Copy)) { return Fail(TEXT("could not save a restored local-only animation.")); }
	}
	return true;
}

bool ConfigureDefault(UBlueprint* Blueprint, const TCHAR* Name, UObject* Value, bool& bChanged)
{
	FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Blueprint->GeneratedClass, Name);
	if (!Property) { return false; }
	UObject* Defaults = Blueprint->GeneratedClass->GetDefaultObject();
	UObject* Existing = Property->GetObjectPropertyValue_InContainer(Defaults);
	if (Existing && Existing != Value) { return false; }
	if (Existing != Value) { Defaults->Modify(); Property->SetObjectPropertyValue_InContainer(Defaults, Value); bChanged = true; }
	return true;
}

bool ConfigureRate(UBlueprint* Blueprint, const TCHAR* Name)
{
	const FFloatProperty* Property = FindFProperty<FFloatProperty>(Blueprint->GeneratedClass, Name);
	return Property && FMath::IsNearlyEqual(Property->GetPropertyValue_InContainer(Blueprint->GeneratedClass->GetDefaultObject()), 1.0f);
}
}
#endif

bool UAesirCompanionAnimationEditorLibrary::CreateCompanionCombatAnimationAssets(const FString& SourceProjectDirectory)
{
#if WITH_EDITOR
	using namespace AesirCompanionAnimationEditor;
	if (GEditor && GEditor->PlayWorld) { return Fail(TEXT("stop Play/Simulate before changing animation assets.")); }
	UAnimBlueprint* AnimBlueprint = Load<UAnimBlueprint>(AnimBlueprintPath);
	USkeleton* Skeleton = Load<USkeleton>(SkeletonPath);
	USkeletalMesh* Mesh = Load<USkeletalMesh>(MeshPath);
	if (!Mesh || Mesh->GetSkeleton() != Skeleton || !Skeleton || !Skeleton->ContainsSlotName(SlotName) ||
		!AnimBlueprint || AnimBlueprint->TargetSkeleton != Skeleton || !HasOutputSlot(AnimBlueprint))
	{
		return Fail(TEXT("Alice mesh/skeleton or the connected locomotion -> DefaultSlot -> Output Pose graph is incompatible."));
	}
	// Restore missing ignored dependencies before loading a public Blueprint whose
	// saved montage defaults may already refer to them in a fresh checkout.
	if (!RestoreSequences(SourceProjectDirectory, Skeleton, Mesh)) { return false; }
	UBlueprint* Companion = Load<UBlueprint>(CompanionPath);
	if (!Companion || !Companion->GeneratedClass || !Companion->GeneratedClass->IsChildOf<AAesirCompanionCharacter>())
	{
		return Fail(TEXT("Alice companion Blueprint has an incompatible native parent."));
	}
	if (Companion->GetOutermost()->IsDirty() || AnimBlueprint->GetOutermost()->IsDirty()) { return Fail(TEXT("save Alice Blueprint edits before animation setup.")); }
	const AAesirCompanionCharacter* Defaults = Cast<AAesirCompanionCharacter>(Companion->GeneratedClass->GetDefaultObject());
	if (!Defaults || !Defaults->GetMesh() || Defaults->GetMesh()->GetSkeletalMeshAsset() != Mesh)
	{
		return Fail(TEXT("real Alice defaults do not use the expected Sparrow mesh/skeleton."));
	}
	bool bDefaultsChanged = false;
	for (const FAnimationSpec& Spec : Specs)
	{
		UAnimSequence* Sequence = Load<UAnimSequence>(ObjectPath(FString(ClipPackagePrefix) + Spec.Sequence));
		const FString Package = FString(MontagePrefix) + Spec.Montage;
		UAnimMontage* Montage = Load<UAnimMontage>(ObjectPath(Package));
		const float HitTime = Sequence ? HitTimeFor(Sequence, Spec) : 0.0f;
		if (!Sequence || HitTime <= 0.0f) { return Fail(TEXT("restored animation is missing or has invalid duration.")); }
		if (Montage)
		{
			if (Montage->GetOutermost()->IsDirty() || !ValidateMontage(Montage, Sequence, Skeleton, HitTime)) { return Fail(TEXT("existing companion montage differs or has unsaved edits; preserving it.")); }
		}
		else
		{
			if (FPackageName::DoesPackageExist(Package)) { return Fail(TEXT("existing montage package cannot be loaded; preserving it.")); }
			UAnimMontage* Dynamic = UAnimMontage::CreateSlotAnimationAsDynamicMontage(Sequence, SlotName, 0.08f, 0.12f, 1.0f, 1);
			if (!Dynamic) { return Fail(TEXT("could not create a montage from the compatible combat animation.")); }
			Montage = DuplicateObject<UAnimMontage>(Dynamic, CreatePackage(*Package), Spec.Montage);
			Montage->ClearFlags(RF_Transient);
			Montage->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
			// Dynamic montages set the runtime length directly. A saved UE 5.8
			// montage also needs its editor data model duration initialized.
			Montage->GetController().SetFrameRate(Sequence->GetSamplingFrameRate(), false);
			Montage->SetCompositeLength(Sequence->GetPlayLength());
			UAnimNotify_PlayMontageNotify* Notify = NewObject<UAnimNotify_PlayMontageNotify>(Montage, TEXT("CompanionCombatHitNotify"), RF_Transactional);
			FNameProperty* NotifyNameProperty = FindFProperty<FNameProperty>(Notify->GetClass(), TEXT("NotifyName"));
			if (!NotifyNameProperty) { return Fail(TEXT("engine montage notification schema changed.")); }
			NotifyNameProperty->SetPropertyValue_InContainer(Notify, HitName);
			FAnimNotifyEvent& Event = Montage->Notifies.AddDefaulted_GetRef();
			Event.NotifyName = HitName;
			Event.Notify = Notify;
			Event.MontageTickType = EMontageNotifyTickType::BranchingPoint;
			Event.Link(Montage, HitTime);
			Montage->PostEditChange();
			FAssetRegistryModule::AssetCreated(Montage);
			if (!ValidateMontage(Montage, Sequence, Skeleton, HitTime) || !Save(Montage)) { return Fail(TEXT("new montage validation/save failed.")); }
		}
		if (!ConfigureDefault(Companion, Spec.Property, Montage, bDefaultsChanged) || !ConfigureRate(Companion, Spec.RateProperty))
		{
			return Fail(TEXT("Alice has a custom montage/play rate or native animation properties are missing; preserving configuration."));
		}
	}
	if (bDefaultsChanged)
	{
		Companion->Modify();
		FBlueprintEditorUtils::MarkBlueprintAsModified(Companion);
		FCompilerResultsLog Results;
		FKismetEditorUtilities::CompileBlueprint(Companion, EBlueprintCompileOptions::SkipSave, &Results);
		if (Results.NumErrors || Companion->Status == BS_Error || !Save(Companion)) { return Fail(TEXT("Alice Blueprint failed compilation/save.")); }
	}
	UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_ANIMATION_ASSETS_PASS: compatible Sparrow clips, montages, authoritative hit notifies and Alice defaults configured."));
	return true;
#else
	return false;
#endif
}

FString UAesirCompanionAnimationEditorLibrary::GetCompanionCombatAnimationAssetReport()
{
#if WITH_EDITOR
	using namespace AesirCompanionAnimationEditor;
	UBlueprint* Companion = Load<UBlueprint>(CompanionPath);
	UAnimBlueprint* AnimBlueprint = Load<UAnimBlueprint>(AnimBlueprintPath);
	USkeleton* Skeleton = Load<USkeleton>(SkeletonPath);
	auto Report = MakeShared<FJsonObject>();
	bool bValid = Companion && Companion->GeneratedClass && Skeleton && AnimBlueprint && HasOutputSlot(AnimBlueprint);
	Report->SetBoolField(TEXT("connected_output_slot"), HasOutputSlot(AnimBlueprint));
	Report->SetStringField(TEXT("slot"), SlotName.ToString());
	Report->SetBoolField(TEXT("gameplay_tested"), false);
	Report->SetBoolField(TEXT("source_assets_saved"), false);
	TArray<TSharedPtr<FJsonValue>> Animations;
	for (const FAnimationSpec& Spec : Specs)
	{
		const FString SequencePath = ObjectPath(FString(ClipPackagePrefix) + Spec.Sequence);
		const FString MontagePath = ObjectPath(FString(MontagePrefix) + Spec.Montage);
		UAnimSequence* Sequence = Load<UAnimSequence>(SequencePath);
		UAnimMontage* Montage = Load<UAnimMontage>(MontagePath);
		const float Length = Sequence ? Sequence->GetPlayLength() : 0.0f;
		const FObjectPropertyBase* Property = Companion && Companion->GeneratedClass ? FindFProperty<FObjectPropertyBase>(Companion->GeneratedClass, Spec.Property) : nullptr;
		const bool bConfigured = Property && Property->GetObjectPropertyValue_InContainer(Companion->GeneratedClass->GetDefaultObject()) == Montage && Montage;
		const float HitTime = Sequence ? HitTimeFor(Sequence, Spec) : 0.0f;
		bValid &= bConfigured && Sequence && Sequence->GetSkeleton() == Skeleton && ValidateMontage(Montage, Sequence, Skeleton, HitTime) && ConfigureRate(Companion, Spec.RateProperty);
		auto Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("sequence"), SequencePath);
		Item->SetStringField(TEXT("montage"), MontagePath);
		Item->SetNumberField(TEXT("length_seconds"), Length);
		Item->SetNumberField(TEXT("hit_seconds"), HitTime);
		Item->SetStringField(TEXT("hit_selection"), Sequence ? Sequence->GetOutermost()->GetMetaData().GetValue(Sequence, TEXT("AesirCompanionHitSource")) : FString());
		Item->SetBoolField(TEXT("configured"), bConfigured);
		Animations.Add(MakeShared<FJsonValueObject>(Item));
	}
	Report->SetArrayField(TEXT("animations"), Animations);
	if (!SourceNotificationObservations.IsEmpty()) { Report->SetArrayField(TEXT("source_notification_observations"), SourceNotificationObservations); }
	Report->SetBoolField(TEXT("valid"), bValid);
	FString Json;
	FJsonSerializer::Serialize(Report, TJsonWriterFactory<>::Create(&Json));
	return Json;
#else
	return TEXT("{\"valid\":false,\"editor_only\":true}");
#endif
}
