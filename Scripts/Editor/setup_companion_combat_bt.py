"""Create the editable Alice combat-priority wrapper and preserve the authored follow tree.

Run after a full Editor build, with the interactive UE editor closed, on Entry:
UnrealEditor-Cmd.exe AesirWarden.uproject /Engine/Maps/Entry
-EnablePlugins=PythonScriptPlugin -ExecutePythonScript=".../setup_companion_combat_bt.py"
-unattended -NullRHI -nosound
"""

from datetime import datetime
import hashlib
import json
from pathlib import Path
import shutil

import unreal


PROJECT = Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir()))
REPORT_ROOT = PROJECT / "Saved/Companion/BTIntegration"
ORIGINAL_FILES = (
    PROJECT / "Content/Aesir/AI/Companions/BT_Alice.uasset",
    PROJECT / "Content/Aesir/AI/Companions/BB_Alice.uasset",
)
EDITED_PACKAGES = (
    PROJECT / "Content/Aesir/AI/Companions/BT_AliceScoped.uasset",
    PROJECT / "Content/Aesir/AI/Companions/BB_AliceScoped.uasset",
    PROJECT / "Content/Aesir/AI/Companions/BP_AliceAIController.uasset",
)


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def setup_companion_combat_bt():
    library = getattr(unreal, "AesirCompanionBTEditorLibrary", None)
    if library is None:
        raise RuntimeError("Fully rebuild AesirWardenEditor with the new BT task and editor helper first.")
    original_hashes = {str(path): sha256(path) for path in ORIGINAL_FILES}
    before = {str(path): sha256(path) if path.is_file() else None for path in EDITED_PACKAGES}
    backup = REPORT_ROOT / "BeforeSetup" / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    backup.mkdir(parents=True)
    copied = []
    for package in EDITED_PACKAGES:
        for suffix in (".uasset", ".uexp", ".ubulk"):
            part = package.with_suffix(suffix)
            if part.is_file():
                shutil.copy2(part, backup / part.name)
                copied.append({"source": str(part), "backup": part.name, "sha256": sha256(part)})
    (backup / "manifest.json").write_text(json.dumps({"packages": copied}, indent=2), encoding="utf-8")
    if not library.create_companion_combat_tree_assets():
        raise RuntimeError("Companion BT setup failed; inspect LogAesirWarden. Original follow assets were not saved.")
    report = json.loads(library.get_companion_combat_tree_asset_report())
    if not report.get("valid"):
        raise RuntimeError("Saved combat BT graph/runtime/controller validation failed.")
    after_originals = {str(path): sha256(path) for path in ORIGINAL_FILES}
    if original_hashes != after_originals:
        raise RuntimeError("Authored follow BT/blackboard disk bytes changed unexpectedly; inspect the backup before proceeding.")
    after = {str(path): sha256(path) for path in EDITED_PACKAGES}
    report.update({
        "backup": str(backup),
        "before_sha256": before,
        "after_sha256": after,
        "changed": before != after,
        "original_follow_assets_preserved": True,
        "original_follow_sha256": after_originals,
        "gameplay_tested": False,
    })
    REPORT_ROOT.mkdir(parents=True, exist_ok=True)
    (REPORT_ROOT / "asset_setup.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    unreal.log("COMPANION_BT_SETUP_PASS " + json.dumps(report, ensure_ascii=False))
    return report


if __name__ == "__main__":
    setup_companion_combat_bt()
