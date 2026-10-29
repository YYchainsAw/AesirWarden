"""Read-only verification of saved Alice BT assets and the real Blueprint default chain.

Run in a fresh PythonScript commandlet after setup_companion_combat_bt.py.
This script neither starts PIE nor saves assets and does not claim GAS gameplay evidence.
"""

import hashlib
import json
from pathlib import Path

import unreal


PROJECT = Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir()))
REPORT_ROOT = PROJECT / "Saved/Companion/BTIntegration"
ASSET_FILES = (
    PROJECT / "Content/Aesir/AI/Companions/BT_Alice.uasset",
    PROJECT / "Content/Aesir/AI/Companions/BB_Alice.uasset",
    PROJECT / "Content/Aesir/AI/Companions/BT_AliceScoped.uasset",
    PROJECT / "Content/Aesir/AI/Companions/BB_AliceScoped.uasset",
    PROJECT / "Content/Aesir/AI/Companions/BP_AliceAIController.uasset",
    PROJECT / "Content/Aesir/Characters/Companions/BP_AliceCompanion.uasset",
)
COMPANION_PATH = "/Game/Aesir/Characters/Companions/BP_AliceCompanion"
CONTROLLER_PATH = "/Game/Aesir/AI/Companions/BP_AliceAIController"
TREE_PATH = "/Game/Aesir/AI/Companions/BT_AliceScoped.BT_AliceScoped"
BLACKBOARD_PATH = "/Game/Aesir/AI/Companions/BB_AliceScoped.BB_AliceScoped"


def hashes():
    return {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in ASSET_FILES}


def require(value, description):
    if not value:
        raise RuntimeError(description)
    return value


def verify_companion_combat_bt():
    before = hashes()
    library = require(getattr(unreal, "AesirCompanionBTEditorLibrary", None), "Build the Editor helper before verification.")
    report = json.loads(library.get_companion_combat_tree_asset_report())
    require(report.get("valid"), "Saved wrapper runtime/graph/blackboard/controller validation failed.")

    companion_class = require(unreal.EditorAssetLibrary.load_blueprint_class(COMPANION_PATH), "Alice companion Blueprint class is missing.")
    expected_controller_class = require(unreal.EditorAssetLibrary.load_blueprint_class(CONTROLLER_PATH), "Alice AI controller Blueprint class is missing.")
    companion_defaults = unreal.get_default_object(companion_class)
    assigned_controller_class = companion_defaults.get_editor_property("ai_controller_class")
    require(assigned_controller_class == expected_controller_class, "The real Alice companion does not use BP_AliceAIController.")
    controller_defaults = unreal.get_default_object(assigned_controller_class)
    assigned_tree = require(controller_defaults.get_editor_property("behavior_tree_asset"), "Alice controller has no behavior tree.")
    require(assigned_tree.get_path_name() == TREE_PATH, "Alice controller defaults do not reference the saved scoped wrapper.")
    blackboard = require(assigned_tree.get_editor_property("blackboard_asset"), "Scoped wrapper has no blackboard.")
    require(blackboard.get_path_name() == BLACKBOARD_PATH, "Scoped wrapper does not use BB_AliceScoped.")
    executor = require(companion_defaults.get_editor_property("companion_combat"), "Real Alice defaults have no native combat executor.")
    ability_system = require(companion_defaults.get_editor_property("companion_ability_system"), "Real Alice defaults have no native ability system.")

    setup_path = REPORT_ROOT / "asset_setup.json"
    setup = json.loads(setup_path.read_text(encoding="utf-8")) if setup_path.is_file() else {}
    preserved_hashes = setup.get("original_follow_sha256", {})
    require(preserved_hashes, "The setup report with original follow hashes is missing.")
    require(all(before.get(path) == digest for path, digest in preserved_hashes.items()), "Original follow assets differ from the preserved setup hashes.")
    after = hashes()
    require(before == after, "Asset bytes changed during read-only verification.")
    report.update({
        "verified_real_companion_class": companion_class.get_path_name(),
        "verified_real_controller_class": assigned_controller_class.get_path_name(),
        "companion_default_executor_class": executor.get_class().get_path_name(),
        "companion_default_ability_system_class": ability_system.get_class().get_path_name(),
        "asset_sha256": after,
        "original_follow_hashes_match_setup": True,
        "assets_saved": False,
        "asset_bytes_unchanged": True,
        "gameplay_tested": False,
    })
    REPORT_ROOT.mkdir(parents=True, exist_ok=True)
    (REPORT_ROOT / "asset_verification.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    unreal.log("COMPANION_BT_READONLY_VERIFY_PASS " + json.dumps(report, ensure_ascii=False))
    return report


if __name__ == "__main__":
    verify_companion_combat_bt()
