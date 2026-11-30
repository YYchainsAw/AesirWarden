"""Recovery integrity and overwrite protections; no engine or production assets required."""
import json
from pathlib import Path
import tempfile
import unittest

from project_baseline import contained, copy_file, inventory, restore, sha256, verify, write_json


class ProjectBaselineTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.source = self.root / "original"
        self.snapshot = self.root / "snapshot"
        files = {
            "Content/Main.umap": b"map binary",
            "Content/__ExternalActors__/Main/AA/BB.uasset": b"world partition actor",
            "Source/Uncommitted.cpp": b"uncommitted source",
        }
        entries = []
        for relative, data in files.items():
            path = self.source / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            entry = copy_file(path, self.snapshot / "project" / relative)
            entries.append({"path": relative, **entry})
        self.manifest = {"schema": 1, "snapshot_id": "test", "source": str(self.source), "file_count": len(entries), "total_bytes": sum(e["size"] for e in entries), "files": entries}
        self.save_manifest()

    def save_manifest(self):
        write_json(self.snapshot / "manifest.json", self.manifest)
        (self.snapshot / "manifest.sha256").write_text(sha256(self.snapshot / "manifest.json") + "  manifest.json\n", encoding="ascii")

    def tearDown(self):
        self.temp.cleanup()

    def test_restore_includes_external_actors_and_detects_tampering(self):
        destination = self.root / "restored"
        result = restore(self.snapshot, destination, 2)
        self.assertTrue(result["passed"])
        self.assertEqual((destination / "Content/__ExternalActors__/Main/AA/BB.uasset").read_bytes(), b"world partition actor")
        (destination / "Content/Main.umap").write_bytes(b"corrupted map")
        with self.assertRaisesRegex(ValueError, "Checksum failures"):
            verify(self.snapshot, destination, 2)

    def test_restore_rejects_existing_or_original_destination(self):
        for path in [self.source, self.source / "nested", self.snapshot / "nested"]:
            with self.assertRaisesRegex(ValueError, "new independent destination"):
                restore(self.snapshot, path, 1)
        self.assertEqual((self.source / "Content/Main.umap").read_bytes(), b"map binary")

    def test_manifest_path_cannot_escape_snapshot(self):
        self.manifest["files"][0]["path"] = "../outside.umap"
        self.save_manifest()
        with self.assertRaisesRegex(ValueError, "Unsafe manifest path"):
            restore(self.snapshot, self.root / "restored", 1)
        for path in ["/absolute", "C:/absolute", "Content/../../outside", "Content\\outside"]:
            with self.assertRaises(ValueError):
                contained(self.root, path)

    def test_inventory_keeps_ignored_assets_but_excludes_local_secrets_and_caches(self):
        for relative in ["Source/.env", "Source/private.key", "Content/Intermediate/generated.uasset", "Source/__pycache__/cache.pyc"]:
            path = self.source / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("local", encoding="utf-8")
        paths = {p.relative_to(self.source).as_posix() for p in inventory(self.source)}
        self.assertIn("Content/__ExternalActors__/Main/AA/BB.uasset", paths)
        self.assertIn("Source/Uncommitted.cpp", paths)
        self.assertEqual(len(paths), 3)

    def test_lfs_pointer_is_rejected_for_font_and_sidecar(self):
        for name in ["font.otf", "asset.uexp"]:
            path = self.source / name
            path.write_bytes(b"version https://git-lfs.github.com/spec/v1\noid sha256:abc\nsize 20\n")
            with self.assertRaisesRegex(ValueError, "unhydrated LFS pointer"):
                copy_file(path, self.root / (name + ".copy"))

    def test_history_bundle_checksum_is_verified(self):
        bundle = self.snapshot / "metadata/history.bundle"
        bundle.parent.mkdir(parents=True)
        bundle.write_bytes(b"original history")
        self.manifest["history_bundle_sha256"] = sha256(bundle)
        self.save_manifest()
        bundle.write_bytes(b"corrupted history")
        with self.assertRaisesRegex(ValueError, "history bundle checksum"):
            restore(self.snapshot, self.root / "restored", 1)


if __name__ == "__main__":
    unittest.main()
