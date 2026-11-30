"""Restore local Sparrow combat clips, author project montages, and configure Alice.

Set AESIR_SPARROW_SOURCE_PROJECT to a complete local Sparrow project when clips
are missing. Run a full Editor build first. This does not save a map, skeleton,
the authored animation blueprint, or anything in the source project.
"""
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil

import unreal

PROJECT = Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir()))
REPORT_ROOT = PROJECT / "Saved/Companion/CompanionAnimation"
SPARROW = PROJECT / "Content/ThirdParty/Epic/ParagonSparrow/Characters/Heroes/Sparrow"
MONTAGES = PROJECT / "Content/Aesir/Animations/Companions/Alice/Montages"
COMPANION_FILE = PROJECT / "Content/Aesir/Characters/Companions/BP_AliceCompanion.uasset"
ANIM_BLUEPRINT_FILE = PROJECT / "Content/Aesir/Animations/Companions/Alice/ABP_Alice.uasset"
EDITED_FILES = (
    COMPANION_FILE,
    MONTAGES / "AM_Alice_BasicAttack.uasset",
    MONTAGES / "AM_Alice_Explosion.uasset",
    SPARROW / "Animations/Primary_Fire_Med.uasset",
    SPARROW / "Animations/Q_Ability.uasset",
)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest() if path.is_file() else None


def setup_companion_combat_animation():
    library = getattr(unreal, "AesirCompanionAnimationEditorLibrary", None)
    if library is None:
        raise RuntimeError("Fully rebuild AesirWardenEditor with the animation helper first.")
    source_text = os.environ.get("AESIR_SPARROW_SOURCE_PROJECT", "")
    source = Path(source_text).resolve() if source_text else None
    protected = [ANIM_BLUEPRINT_FILE, SPARROW / "Meshes/Sparrow_Skeleton.uasset"]
    # Observe every existing target locomotion asset, but not the two new clips.
    protected += [p for p in (SPARROW / "Animations").rglob("*.uasset") if p not in EDITED_FILES]
    if source:
        protected += [source / "Content/ParagonSparrow/Characters/Heroes/Sparrow" / p for p in (
            "Animations/Primary_Fire_Med.uasset", "Animations/Q_Ability.uasset", "Meshes/Sparrow_Skeleton.uasset")]
    before_protected = {str(p): sha(p) for p in protected}
    if any(value is None for value in before_protected.values()):
        raise RuntimeError("A protected target/source asset is missing; inspect the local Sparrow paths.")
    before = {str(p): sha(p) for p in EDITED_FILES}
    backup = REPORT_ROOT / "BeforeSetup" / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    backup.mkdir(parents=True, exist_ok=False)
    copied = []
    for path in (*EDITED_FILES, ANIM_BLUEPRINT_FILE):
        for suffix in (".uasset", ".uexp", ".ubulk"):
            part = path.with_suffix(suffix)
            if part.is_file():
                dest = backup / part.relative_to(PROJECT)
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(part, dest)
                copied.append({"source": str(part), "backup": str(dest.relative_to(backup)), "sha256": sha(part)})
    (backup / "manifest.json").write_text(json.dumps({"files": copied}, indent=2), encoding="utf-8")
    if not library.create_companion_combat_animation_assets(str(source) if source else ""):
        raise RuntimeError("Companion animation setup failed; inspect LogAesirWarden. Backups were preserved.")
    report = json.loads(library.get_companion_combat_animation_asset_report())
    if not report.get("valid"):
        raise RuntimeError("The saved Alice combat montages/defaults did not validate.")
    after_protected = {str(p): sha(p) for p in protected}
    if before_protected != after_protected:
        raise RuntimeError("A source asset, skeleton, authored AnimBP or locomotion asset changed unexpectedly.")
    after = {str(p): sha(p) for p in EDITED_FILES}
    report.update({
        "backup": str(backup), "source_project": str(source) if source else None,
        "before_sha256": before, "after_sha256": after,
        "protected_sha256": after_protected, "changed": before != after,
        "source_assets_saved": False, "original_anim_blueprint_unchanged": True,
        "target_skeleton_unchanged": True, "map_modified": False,
        "restored_clips_are_local_ignored_assets": True, "gameplay_tested": False,
    })
    REPORT_ROOT.mkdir(parents=True, exist_ok=True)
    (REPORT_ROOT / "asset_setup.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    unreal.log("COMPANION_ANIMATION_SETUP_PASS " + json.dumps(report, ensure_ascii=False))
    return report


if __name__ == "__main__":
    setup_companion_combat_animation()
