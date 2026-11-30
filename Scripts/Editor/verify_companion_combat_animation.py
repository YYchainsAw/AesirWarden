"""Read-only reload of Alice combat animations and real Blueprint configuration."""
import hashlib
import json
from pathlib import Path

import unreal


def verify_companion_combat_animation():
    project = Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir()))
    reports = project / "Saved/Companion/CompanionAnimation"
    setup = json.loads((reports / "asset_setup.json").read_text(encoding="utf-8"))
    files = set(setup["after_sha256"]) | set(setup["protected_sha256"])
    before = {p: hashlib.sha256(Path(p).read_bytes()).hexdigest() for p in files}
    library = getattr(unreal, "AesirCompanionAnimationEditorLibrary", None)
    if library is None:
        raise RuntimeError("Build the animation helper first.")
    report = json.loads(library.get_companion_combat_animation_asset_report())
    if not report.get("valid"):
        raise RuntimeError("Saved animation montage/skeleton/notify/default configuration is invalid.")
    cls = unreal.EditorAssetLibrary.load_blueprint_class("/Game/Aesir/Characters/Companions/BP_AliceCompanion")
    defaults = unreal.get_default_object(cls)
    report["verified_real_companion_class"] = cls.get_path_name()
    report["real_default_basic_montage"] = defaults.get_editor_property("basic_attack_montage").get_path_name()
    report["real_default_explosion_montage"] = defaults.get_editor_property("explosion_montage").get_path_name()
    after = {p: hashlib.sha256(Path(p).read_bytes()).hexdigest() for p in files}
    if before != after:
        raise RuntimeError("Read-only verification modified asset bytes.")
    if any(after[path] != digest for path, digest in setup["protected_sha256"].items()):
        raise RuntimeError("A protected asset differs from its setup hash.")
    report.update({"asset_bytes_unchanged": True, "protected_assets_match_setup": True,
                   "assets_saved": False, "gameplay_tested": False, "asset_sha256": after})
    (reports / "asset_verification.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    unreal.log("COMPANION_ANIMATION_READONLY_VERIFY_PASS " + json.dumps(report, ensure_ascii=False))
    return report


if __name__ == "__main__":
    verify_companion_combat_animation()
