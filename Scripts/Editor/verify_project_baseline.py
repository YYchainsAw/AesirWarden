"""Read-only dependency/default audit. Run with Unreal's PythonScriptPlugin."""
import json
import os
from pathlib import Path
import unreal

root = Path(unreal.Paths.project_dir()).resolve()
output = Path(os.environ.get("AESIR_BASELINE_AUDIT_OUTPUT", str(root / "Saved/Baseline/AssetAudit.json")))
assets = [
    "/Game/Aesir/Framework/BP_AesirGameMode",
    "/Game/Aesir/Framework/BP_AesirPlayerController",
    "/Game/Aesir/Framework/Flow/BP_AesirCampfireStart",
    "/Game/Aesir/Characters/Player/BP_AesirPlayerCharacter",
    "/Game/Aesir/Characters/Enemies/BP_AesirBoss",
    "/Game/Aesir/Characters/Companions/BP_AliceCompanion",
    "/Game/Aesir/AI/Boss/BP_AesirBossAIController",
    "/Game/Aesir/AI/Boss/BT_AesirBoss",
    "/Game/Aesir/AI/Boss/BB_AesirBoss",
]
results = []
for asset in assets:
    obj = unreal.load_asset(asset)
    results.append({"asset": asset, "loaded": obj is not None, "class": obj.get_class().get_name() if obj else None})

controller_class = unreal.EditorAssetLibrary.load_blueprint_class("/Game/Aesir/AI/Boss/BP_AesirBossAIController")
defaults = {}
if controller_class:
    default = unreal.get_default_object(controller_class)
    for field in ["bUseReinforcementLearningPolicy", "BossBehaviorTree"]:
        try:
            value = default.get_editor_property(field)
            defaults[field] = value.get_path_name() if isinstance(value, unreal.Object) else value
        except Exception as exc:
            defaults[field] = {"error": str(exc)}

report = {
    "project": str(root),
    "assets": results,
    "boss_controller_defaults": defaults,
    "main_present": (root / "Content/Main.umap").is_file(),
    "main_external_actors": len(list((root / "Content/__ExternalActors__/Main").rglob("*.uasset"))),
    "main_external_objects": len(list((root / "Content/__ExternalObjects__/Main").rglob("*.uasset"))),
    "assets_saved": False,
    "runtime_play_started": False,
}
report["passed"] = (report["main_present"] and all(item["loaded"] for item in results)
                    and defaults.get("bUseReinforcementLearningPolicy") is False
                    and defaults.get("BossBehaviorTree") == "/Game/Aesir/AI/Boss/BT_AesirBoss.BT_AesirBoss")
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
if not report["passed"]:
    raise RuntimeError("BASELINE_ASSET_AUDIT_FAIL: " + str(output))
unreal.log("BASELINE_ASSET_AUDIT_PASS: " + str(output))
