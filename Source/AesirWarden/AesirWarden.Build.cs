// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

public class AesirWarden : ModuleRules
{
	public AesirWarden(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[] {
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"EnhancedInput",
			"AIModule",
			"StateTreeModule",
			"GameplayStateTreeModule",
			"UMG",
			"Slate",
			"SlateCore",
			"GameplayTags",
			"GameplayAbilities",
			"GameplayTasks",
			"MotionWarping"
		});

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(new string[] {
				"UnrealEd", "UMGEditor", "KismetCompiler", "AssetRegistry", "BehaviorTreeEditor", "AIGraph", "AnimGraph", "BlueprintGraph", "ControlRig"
			});
		}

		PrivateDependencyModuleNames.AddRange(new string[] {
			"AnimGraphRuntime",
			"NavigationSystem",
			"LevelSequence",
			"MovieScene",
			"HTTP",
			"Json",
			"JsonUtilities"
		});

		// Uncomment if you are using Slate UI
		// PrivateDependencyModuleNames.AddRange(new string[] { "Slate", "SlateCore" });
		
		// Uncomment if you are using online features
		// PrivateDependencyModuleNames.Add("OnlineSubsystem");

		// To include OnlineSubsystemSteam, add it to the plugins section in your uproject file with the Enabled attribute set to true
	}
}
