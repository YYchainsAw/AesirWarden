#include "Editor/AesirCompanionBTEditorLibrary.h"

#include "AesirWarden.h"

#if WITH_EDITOR
#include "AI/Companion/AesirCompanionAIController.h"
#include "AI/Companion/BehaviorTree/AesirBTTask_ExecuteCompanionDirective.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "BehaviorTree/BehaviorTree.h"
#include "BehaviorTree/BlackboardData.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Bool.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Object.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_String.h"
#include "BehaviorTree/Composites/BTComposite_Selector.h"
#include "BehaviorTree/Composites/BTComposite_Sequence.h"
#include "BehaviorTree/Decorators/BTDecorator_Blackboard.h"
#include "BehaviorTree/Tasks/BTTask_RunBehavior.h"
#include "BehaviorTreeGraph.h"
#include "BehaviorTreeGraphNode.h"
#include "BehaviorTreeGraphNode_Composite.h"
#include "BehaviorTreeGraphNode_Root.h"
#include "Dom/JsonObject.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphSchema_BehaviorTree.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/SavePackage.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace AesirCompanionBTEditor
{
constexpr TCHAR OriginalTreePath[] = TEXT("/Game/Aesir/AI/Companions/BT_Alice.BT_Alice");
constexpr TCHAR OriginalBlackboardPath[] = TEXT("/Game/Aesir/AI/Companions/BB_Alice.BB_Alice");
constexpr TCHAR TreePackage[] = TEXT("/Game/Aesir/AI/Companions/BT_AliceScoped");
constexpr TCHAR TreePath[] = TEXT("/Game/Aesir/AI/Companions/BT_AliceScoped.BT_AliceScoped");
constexpr TCHAR BlackboardPackage[] = TEXT("/Game/Aesir/AI/Companions/BB_AliceScoped");
constexpr TCHAR BlackboardPath[] = TEXT("/Game/Aesir/AI/Companions/BB_AliceScoped.BB_AliceScoped");
constexpr TCHAR ControllerPath[] = TEXT("/Game/Aesir/AI/Companions/BP_AliceAIController.BP_AliceAIController");
const FName HasDirectiveKey(TEXT("ScopedCombatHasDirective"));
const FName DirectiveIdKey(TEXT("ScopedCombatDirectiveId"));
const FName TargetKey(TEXT("ScopedCombatTarget"));

bool Fail(const TCHAR* Message)
{
	UE_LOG(LogAesirWarden, Error, TEXT("Companion BT setup: %s"), Message);
	return false;
}

template<class T> T* Load(const TCHAR* Path)
{
	return LoadObject<T>(nullptr, Path, nullptr, LOAD_NoWarn);
}

bool SetByte(UObject* Object, const TCHAR* Name, uint8 Value)
{
	FByteProperty* Property = FindFProperty<FByteProperty>(Object->GetClass(), Name);
	if (!Property) { return false; }
	Property->SetPropertyValue_InContainer(Object, Value);
	return true;
}

bool ValidateBlackboard(const UBlackboardData* Blackboard, const UBlackboardData* Original)
{
	if (!Blackboard || Blackboard->Parent != Original || !Blackboard->IsValid() || Blackboard->Keys.Num() != 3) { return false; }
	for (const auto& Entry : Blackboard->Keys)
	{
		if (!Entry.KeyType || Entry.bInstanceSynced) { return false; }
		if (Entry.EntryName == HasDirectiveKey && Entry.KeyType->GetClass() == UBlackboardKeyType_Bool::StaticClass()) { continue; }
		if (Entry.EntryName == DirectiveIdKey && Entry.KeyType->GetClass() == UBlackboardKeyType_String::StaticClass()) { continue; }
		const auto* ObjectKey = Cast<UBlackboardKeyType_Object>(Entry.KeyType);
		if (Entry.EntryName == TargetKey && ObjectKey && ObjectKey->BaseClass == AActor::StaticClass()) { continue; }
		return false;
	}
	return Blackboard->GetKeyID(HasDirectiveKey) != FBlackboard::InvalidKey &&
		Blackboard->GetKeyID(DirectiveIdKey) != FBlackboard::InvalidKey && Blackboard->GetKeyID(TargetKey) != FBlackboard::InvalidKey;
}

UBehaviorTreeGraphNode* FindGraphNode(const UBehaviorTreeGraph* Graph, const UObject* Instance)
{
	UBehaviorTreeGraphNode* Found = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		UBehaviorTreeGraphNode* BTNode = Cast<UBehaviorTreeGraphNode>(Node);
		if (BTNode && BTNode->NodeInstance == Instance)
		{
			if (Found) { return nullptr; }
			Found = BTNode;
		}
	}
	return Found;
}

bool HasConnection(const UBehaviorTreeGraphNode* Parent, const UBehaviorTreeGraphNode* Child)
{
	const UEdGraphPin* Output = Parent ? Parent->GetOutputPin() : nullptr;
	const UEdGraphPin* Input = Child ? Child->GetInputPin() : nullptr;
	return Output && Input && Output->LinkedTo.Contains(Input);
}

bool ValidateTree(const UBehaviorTree* Tree, const UBlackboardData* Blackboard, const UBehaviorTree* Original)
{
	if (!Tree || Tree->BlackboardAsset != Blackboard || !Tree->RootDecorators.IsEmpty()) { return false; }
	const UBTComposite_Selector* Selector = Cast<UBTComposite_Selector>(Tree->RootNode);
	if (!Selector || Selector->Children.Num() != 2) { return false; }
	const UBTComposite_Sequence* Combat = Cast<UBTComposite_Sequence>(Selector->Children[0].ChildComposite);
	const UBTTask_RunBehavior* Follow = Cast<UBTTask_RunBehavior>(Selector->Children[1].ChildTask);
	if (!Combat || Combat->Children.Num() != 1 || !Combat->Children[0].ChildTask ||
		!Combat->Children[0].ChildTask->IsA<UAesirBTTask_ExecuteCompanionDirective>() ||
		!Follow || Follow->GetSubtreeAsset() != Original || Selector->Children[0].Decorators.Num() != 1) { return false; }
	const UBTDecorator_Blackboard* Condition = Cast<UBTDecorator_Blackboard>(Selector->Children[0].Decorators[0]);
	if (!Condition || Condition->GetSelectedBlackboardKey() != HasDirectiveKey || Condition->IsInversed() ||
		Condition->GetFlowAbortMode() != EBTFlowAbortMode::Both) { return false; }
	const FByteProperty* Operation = FindFProperty<FByteProperty>(Condition->GetClass(), TEXT("OperationType"));
	if (!Operation || Operation->GetPropertyValue_InContainer(Condition) != static_cast<uint8>(EBasicKeyOperation::Set)) { return false; }
	const UBehaviorTreeGraph* Graph = Cast<UBehaviorTreeGraph>(Tree->BTGraph);
	if (!Graph || !Graph->GetSchema() || !Graph->GetSchema()->IsA<UEdGraphSchema_BehaviorTree>()) { return false; }
	const auto* SelectorGraph = FindGraphNode(Graph, Selector);
	const auto* CombatGraph = FindGraphNode(Graph, Combat);
	const auto* TaskGraph = FindGraphNode(Graph, Combat->Children[0].ChildTask);
	const auto* FollowGraph = FindGraphNode(Graph, Follow);
	const UBehaviorTreeGraphNode_Root* RootGraph = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (const auto* Root = Cast<UBehaviorTreeGraphNode_Root>(Node)) { if (RootGraph) { return false; } RootGraph = Root; }
	}
	if (!RootGraph || RootGraph->BlackboardAsset != Blackboard ||
		!HasConnection(RootGraph, SelectorGraph) || !HasConnection(SelectorGraph, CombatGraph) ||
		!HasConnection(SelectorGraph, FollowGraph) || !HasConnection(CombatGraph, TaskGraph) ||
		!CombatGraph || CombatGraph->Decorators.Num() != 1 || CombatGraph->Decorators[0]->NodeInstance != Condition) { return false; }
	return true;
}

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

FObjectPropertyBase* TreeProperty(UBlueprint* Blueprint)
{
	return Blueprint && Blueprint->GeneratedClass && Blueprint->GeneratedClass->IsChildOf<AAesirCompanionAIController>()
		? FindFProperty<FObjectPropertyBase>(Blueprint->GeneratedClass, TEXT("BehaviorTreeAsset")) : nullptr;
}
}
#endif

bool UAesirCompanionBTEditorLibrary::CreateCompanionCombatTreeAssets()
{
#if WITH_EDITOR
	using namespace AesirCompanionBTEditor;
	if (GEditor && GEditor->PlayWorld) { return Fail(TEXT("stop Play/Simulate before changing BT assets.")); }
	UBehaviorTree* Original = Load<UBehaviorTree>(OriginalTreePath);
	UBlackboardData* OriginalBlackboard = Load<UBlackboardData>(OriginalBlackboardPath);
	UBlueprint* Blueprint = Load<UBlueprint>(ControllerPath);
	FObjectPropertyBase* Property = TreeProperty(Blueprint);
	if (!Original || !Original->RootNode || !OriginalBlackboard || Original->BlackboardAsset != OriginalBlackboard || !Property)
	{
		return Fail(TEXT("the authored Alice tree, blackboard or controller parent is missing/incompatible."));
	}
	if (Blueprint->GetOutermost()->IsDirty()) { return Fail(TEXT("save the Alice AI controller before running setup.")); }
	UBlackboardData* Blackboard = Load<UBlackboardData>(BlackboardPath);
	UBehaviorTree* Tree = Load<UBehaviorTree>(TreePath);
	if ((!Blackboard && FPackageName::DoesPackageExist(BlackboardPackage)) || (!Tree && FPackageName::DoesPackageExist(TreePackage)))
	{
		return Fail(TEXT("an existing wrapper package could not be loaded; preserving it."));
	}
	if (Blackboard && (Blackboard->GetOutermost()->IsDirty() || !ValidateBlackboard(Blackboard, OriginalBlackboard)))
	{
		return Fail(TEXT("existing scoped blackboard differs or has unsaved edits; preserving it."));
	}
	if (Tree && (Tree->GetOutermost()->IsDirty() || !ValidateTree(Tree, Blackboard, Original)))
	{
		return Fail(TEXT("existing scoped tree differs or has unsaved edits; preserving it."));
	}
	UObject* Defaults = Blueprint->GeneratedClass->GetDefaultObject();
	const UObject* PreviousTree = Property->GetObjectPropertyValue_InContainer(Defaults);
	if (PreviousTree != Original && (!Tree || PreviousTree != Tree)) { return Fail(TEXT("controller uses a different authored behavior tree; preserving its configuration.")); }
	const bool bNewBlackboard = !Blackboard;
	const bool bNewTree = !Tree;
	if (!Blackboard)
	{
		Blackboard = NewObject<UBlackboardData>(CreatePackage(BlackboardPackage), TEXT("BB_AliceScoped"), RF_Public | RF_Standalone | RF_Transactional);
		Blackboard->Parent = OriginalBlackboard;
		auto AddKey = [Blackboard](FName Name, UClass* Class)
		{
			FBlackboardEntry Entry;
			Entry.EntryName = Name;
			Entry.EntryCategory = TEXT("Scoped Combat");
			Entry.KeyType = NewObject<UBlackboardKeyType>(Blackboard, Class, Name, RF_Transactional);
			Blackboard->Keys.Add(Entry);
			return Entry.KeyType;
		};
		AddKey(HasDirectiveKey, UBlackboardKeyType_Bool::StaticClass());
		AddKey(DirectiveIdKey, UBlackboardKeyType_String::StaticClass());
		CastChecked<UBlackboardKeyType_Object>(AddKey(TargetKey, UBlackboardKeyType_Object::StaticClass()))->BaseClass = AActor::StaticClass();
		Blackboard->UpdateParentKeys();
		Blackboard->UpdateKeyIDs();
		FAssetRegistryModule::AssetCreated(Blackboard);
	}
	if (!Tree)
	{
		Tree = NewObject<UBehaviorTree>(CreatePackage(TreePackage), TEXT("BT_AliceScoped"), RF_Public | RF_Standalone | RF_Transactional);
		Tree->BlackboardAsset = Blackboard;
		UBTComposite_Selector* Selector = NewObject<UBTComposite_Selector>(Tree, TEXT("ScopedCombatOrDefaultFollow"), RF_Transactional);
		UBTComposite_Sequence* Combat = NewObject<UBTComposite_Sequence>(Tree, TEXT("ExecuteScopedCombatDirective"), RF_Transactional);
		Combat->Children.AddDefaulted_GetRef().ChildTask = NewObject<UAesirBTTask_ExecuteCompanionDirective>(Tree, TEXT("ExecuteValidatedCompanionDirective"), RF_Transactional);
		UBTDecorator_Blackboard* Condition = NewObject<UBTDecorator_Blackboard>(Tree, TEXT("HasScopedCombatDirective"), RF_Transactional);
		FStructProperty* KeyProperty = FindFProperty<FStructProperty>(Condition->GetClass(), TEXT("BlackboardKey"));
		if (!KeyProperty || !SetByte(Condition, TEXT("FlowAbortMode"), EBTFlowAbortMode::Both) ||
			!SetByte(Condition, TEXT("OperationType"), EBasicKeyOperation::Set) || !SetByte(Condition, TEXT("BasicOperation"), EBasicKeyOperation::Set) ||
			!SetByte(Condition, TEXT("NotifyObserver"), EBTBlackboardRestart::ResultChange)) { return Fail(TEXT("engine decorator properties changed.")); }
		FBlackboardKeySelector* Key = KeyProperty->ContainerPtrToValuePtr<FBlackboardKeySelector>(Condition);
		Key->SelectedKeyName = HasDirectiveKey;
		Key->ResolveSelectedKey(*Blackboard);
		static_cast<UBTNode*>(Condition)->InitializeFromAsset(*Tree);
		Condition->BuildDescription();
		FBTCompositeChild& CombatChild = Selector->Children.AddDefaulted_GetRef();
		CombatChild.ChildComposite = Combat;
		CombatChild.Decorators.Add(Condition);
		UBTTask_RunBehavior* Follow = NewObject<UBTTask_RunBehavior>(Tree, TEXT("RunOriginalAliceFollowTree"), RF_Transactional);
		FObjectPropertyBase* SubtreeProperty = FindFProperty<FObjectPropertyBase>(Follow->GetClass(), TEXT("BehaviorAsset"));
		if (!SubtreeProperty) { return Fail(TEXT("engine subtree property changed.")); }
		SubtreeProperty->SetObjectPropertyValue_InContainer(Follow, Original);
		Selector->Children.AddDefaulted_GetRef().ChildTask = Follow;
		Tree->RootNode = Selector;
		Tree->BTGraph = FBlueprintEditorUtils::CreateNewGraph(Tree, TEXT("Behavior Tree"), UBehaviorTreeGraph::StaticClass(), UEdGraphSchema_BehaviorTree::StaticClass());
		UBehaviorTreeGraph* Graph = CastChecked<UBehaviorTreeGraph>(Tree->BTGraph);
		// SpawnMissingDecoratorNodes adds a subnode before assigning its runtime
		// instance. AddSubNode normally triggers UpdateAsset immediately, which
		// would validate that half-built decorator and log an empty missing-node
		// error. Batch construction just like the editor's graph-paste operation.
		Graph->LockUpdates();
		Graph->GetSchema()->CreateDefaultNodesForGraph(*Graph);
		// The engine's root-node factory chooses an arbitrary loaded blackboard.
		// Set both references before it initializes the nodes generated from this tree.
		Tree->BlackboardAsset = Blackboard;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (auto* Root = Cast<UBehaviorTreeGraphNode_Root>(Node)) { Root->BlackboardAsset = Blackboard; }
		}
		Graph->OnCreated(); // Spawns editor graph nodes from the runtime tree, including decorators/subtree.
		Graph->Initialize();
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (auto* BTNode = Cast<UBehaviorTreeGraphNode>(Node))
			{
				BTNode->UpdateNodeClassData();
				for (UBehaviorTreeGraphNode* Decorator : BTNode->Decorators) { Decorator->UpdateNodeClassData(); }
			}
		}
		Graph->UnlockUpdates(); // Rebuild and validate once every node/link is complete.
		FAssetRegistryModule::AssetCreated(Tree);
	}
	if (!ValidateBlackboard(Blackboard, OriginalBlackboard) || !ValidateTree(Tree, Blackboard, Original))
	{
		return Fail(TEXT("wrapper graph/runtime/blackboard validation failed; no controller was changed."));
	}
	if ((bNewBlackboard && !Save(Blackboard)) || (bNewTree && !Save(Tree))) { return Fail(TEXT("could not save wrapper assets.")); }
	if (PreviousTree != Tree)
	{
		Blueprint->Modify(); Defaults->Modify();
		Property->SetObjectPropertyValue_InContainer(Defaults, Tree);
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		FCompilerResultsLog Results;
		FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave, &Results);
		Property = TreeProperty(Blueprint);
		if (Results.NumErrors || Blueprint->Status == BS_Error || !Property ||
			Property->GetObjectPropertyValue_InContainer(Blueprint->GeneratedClass->GetDefaultObject()) != Tree)
		{
			return Fail(TEXT("controller compilation/default verification failed; controller package was not saved."));
		}
		if (!Save(Blueprint)) { return Fail(TEXT("could not save the Alice AI controller.")); }
	}
	UE_LOG(LogAesirWarden, Display, TEXT("COMPANION_BT_ASSETS_PASS: combat priority branch and original follow subtree are installed."));
	return true;
#else
	return false;
#endif
}

FString UAesirCompanionBTEditorLibrary::GetCompanionCombatTreeAssetReport()
{
#if WITH_EDITOR
	using namespace AesirCompanionBTEditor;
	UBehaviorTree* Original = Load<UBehaviorTree>(OriginalTreePath);
	UBlackboardData* OriginalBlackboard = Load<UBlackboardData>(OriginalBlackboardPath);
	UBehaviorTree* Tree = Load<UBehaviorTree>(TreePath);
	UBlackboardData* Blackboard = Load<UBlackboardData>(BlackboardPath);
	UBlueprint* Blueprint = Load<UBlueprint>(ControllerPath);
	FObjectPropertyBase* Property = TreeProperty(Blueprint);
	const bool bConfigured = Property && Property->GetObjectPropertyValue_InContainer(Blueprint->GeneratedClass->GetDefaultObject()) == Tree && Tree;
	auto Report = MakeShared<FJsonObject>();
	Report->SetBoolField(TEXT("valid"), ValidateBlackboard(Blackboard, OriginalBlackboard) && ValidateTree(Tree, Blackboard, Original) && bConfigured);
	Report->SetStringField(TEXT("tree"), TreePath);
	Report->SetStringField(TEXT("blackboard"), BlackboardPath);
	Report->SetStringField(TEXT("blackboard_parent"), OriginalBlackboardPath);
	Report->SetStringField(TEXT("fallback_subtree"), OriginalTreePath);
	Report->SetStringField(TEXT("combat_task_class"), UAesirBTTask_ExecuteCompanionDirective::StaticClass()->GetPathName());
	Report->SetStringField(TEXT("abort_mode"), TEXT("Both"));
	Report->SetBoolField(TEXT("controller_configured"), bConfigured);
	Report->SetNumberField(TEXT("editor_graph_nodes"), Tree && Tree->BTGraph ? Tree->BTGraph->Nodes.Num() : 0);
	Report->SetBoolField(TEXT("gameplay_tested"), false);
	FString Json;
	FJsonSerializer::Serialize(Report, TJsonWriterFactory<>::Create(&Json));
	return Json;
#else
	return TEXT("{\"valid\":false,\"editor_only\":true}");
#endif
}
