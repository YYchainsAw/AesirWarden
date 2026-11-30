"""Create, verify and restore a private Unreal project baseline (Python 3.11+)."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import shutil
import subprocess
import time

FOLDERS = (".github", "AesirAIService", "Config", "Content", "Docs", "Scripts", "Source", "SourceArt", "Plugins")
ROOT_FILES = ("AesirWarden.uproject", "README.md", ".gitignore", ".gitattributes", "AGENTS.md")
EXCLUDED_DIRS = {".git", "Binaries", "Intermediate", "DerivedDataCache", "Saved", "__pycache__", ".venv", "node_modules"}
CHUNK = 1024 * 1024


def now():
    return datetime.now(timezone.utc).isoformat()


def report(event, **values):
    print(json.dumps({"event": event, **values}, ensure_ascii=True), flush=True)


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, sort_keys=True, indent=2) + "\n", encoding="utf-8", newline="\n")


def sha256(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(CHUNK), b""):
            value.update(chunk)
    return value.hexdigest()


def contained(root, relative):
    name = PurePosixPath(relative)
    if name.is_absolute() or not name.parts or any(p in ("..", ".") or ":" in p or "\\" in p for p in name.parts):
        raise ValueError(f"Unsafe manifest path: {relative}")
    target = (root / Path(*name.parts)).resolve()
    if not target.is_relative_to(root.resolve()):
        raise ValueError(f"Path escapes root: {relative}")
    return target


def sensitive(path):
    return (path.name.startswith(".env") and path.name != ".env.example") or path.suffix.lower() in {".pem", ".pfx", ".key"}


def inventory(source):
    files = []
    for folder in FOLDERS:
        root = source / folder
        if not root.exists():
            continue
        if root.is_symlink() or (os.name == "nt" and bool(root.lstat().st_file_attributes & 0x400)):
            raise ValueError(f"Linked root directory requires explicit review: {root}")
        for base, dirs, names in os.walk(root, followlinks=False):
            dirs[:] = sorted(d for d in dirs if d not in EXCLUDED_DIRS)
            for d in dirs:
                child = Path(base) / d
                is_link = child.is_symlink()
                if os.name == "nt":
                    is_link = is_link or bool(child.lstat().st_file_attributes & 0x400)
                if is_link:
                    raise ValueError(f"Linked directory requires explicit review: {child}")
            for name in sorted(names):
                path = Path(base) / name
                if path.is_symlink():
                    raise ValueError(f"Linked file requires explicit review: {path}")
                if not sensitive(path) and path.suffix.lower() != ".pyc":
                    files.append(path)
    files.extend(source / name for name in ROOT_FILES if (source / name).is_file())
    return sorted(files, key=lambda p: p.relative_to(source).as_posix())


def copy_file(source, target):
    before = source.stat()
    target.parent.mkdir(parents=True, exist_ok=True)
    digest = hashlib.sha256()
    with source.open("rb") as src, target.open("xb") as dst:
        for chunk in iter(lambda: src.read(CHUNK), b""):
            if before.st_size < 2048 and chunk.startswith(b"version https://git-lfs.github.com/spec/"):
                raise ValueError(f"Asset is an unhydrated LFS pointer: {source}")
            dst.write(chunk)
            digest.update(chunk)
    after = source.stat()
    if (before.st_size, before.st_mtime_ns) != (after.st_size, after.st_mtime_ns):
        raise RuntimeError(f"Source changed during snapshot: {source}")
    shutil.copystat(source, target)
    return {"size": before.st_size, "sha256": digest.hexdigest()}


def git(source, *args, output=None):
    result = subprocess.run(["git", "-C", str(source), *map(str, args)], capture_output=True)
    if result.returncode:
        raise RuntimeError(result.stderr.decode("utf-8", "replace"))
    if output:
        output.write_bytes(result.stdout)
    return result.stdout.decode("utf-8", "replace").strip()


def engine_info(engine, project):
    version_file = engine / "Engine/Build/Build.version"
    data = {"path": str(engine), "build": json.loads(version_file.read_text(encoding="utf-8-sig")), "build_version_sha256": sha256(version_file), "plugins": []}
    requested = {p["Name"] for p in json.loads(project.read_text(encoding="utf-8-sig")).get("Plugins", []) if p.get("Enabled")}
    for base, dirs, names in os.walk(engine / "Engine/Plugins"):
        dirs[:] = [d for d in dirs if d not in EXCLUDED_DIRS]
        for name in names:
            if not name.endswith(".uplugin") or Path(name).stem not in requested:
                continue
            path = Path(base) / name
            description = json.loads(path.read_text(encoding="utf-8-sig"))
            data["plugins"].append({"name": path.stem, "path": str(path.relative_to(engine)), "sha256": sha256(path), "editor_only": description.get("EditorOnly", False), "experimental": description.get("IsExperimentalVersion", False), "modules": [{"Name": m["Name"], "Type": m["Type"]} for m in description.get("Modules", [])]})
    data["unresolved_enabled_engine_plugins"] = sorted(requested - {p["name"] for p in data["plugins"]})
    return data


def create(source, output, engine, workers):
    source, output, engine = source.resolve(), output.resolve(), engine.resolve()
    if output.exists() or output.is_relative_to(source) or source.is_relative_to(output):
        raise ValueError("Snapshot must use a new directory outside the source project")
    project = source / "AesirWarden.uproject"
    if not project.is_file() or not (source / "Content/Main.umap").is_file():
        raise ValueError("Expected project descriptor and complete current Main map")
    files = inventory(source)
    original_stats = {p: (p.stat().st_size, p.stat().st_mtime_ns) for p in files}
    size = sum(p.stat().st_size for p in files)
    ancestor = output.parent
    while not ancestor.exists():
        ancestor = ancestor.parent
    if shutil.disk_usage(ancestor).free < size * 2 + 8 * 1024**3:
        raise ValueError("Insufficient space for snapshot, independent restore and build margin")
    output.mkdir(parents=True)
    meta = output / "metadata"
    meta.mkdir()
    git_state = {"head": git(source, "rev-parse", "HEAD"), "branch": git(source, "branch", "--show-current"), "status": git(source, "status", "--porcelain=v1", "--untracked-files=all"), "remotes": git(source, "remote", "-v")}
    write_json(meta / "git-state.json", git_state)
    git(source, "diff", "--binary", "--no-ext-diff", "HEAD", output=meta / "worktree.patch")
    git(source, "bundle", "create", meta / "history.bundle", "--all")
    engine_data = engine_info(engine, project)
    write_json(meta / "engine.json", engine_data)
    report("copy_started", files=len(files), bytes=size, output=str(output))
    started = time.monotonic()
    entries = []
    with ThreadPoolExecutor(max_workers=workers) as pool:
        jobs = {pool.submit(copy_file, path, output / "project" / path.relative_to(source)): path for path in files}
        for count, future in enumerate(as_completed(jobs), 1):
            path = jobs[future]
            entry = future.result()
            entry["path"] = path.relative_to(source).as_posix()
            entries.append(entry)
            if count % 1000 == 0:
                report("copy_progress", complete=count, total=len(files))
    entries.sort(key=lambda item: item["path"])
    if inventory(source) != files or any((p.stat().st_size, p.stat().st_mtime_ns) != original_stats[p] for p in files):
        raise RuntimeError("Source file set changed during snapshot; preserve this incomplete attempt and create a new snapshot while the project is idle")
    manifest = {"schema": 1, "snapshot_id": output.name, "created_at_utc": now(), "source": str(source), "git": git_state, "engine": engine_data, "host": {"platform": platform.platform(), "python": platform.python_version()}, "file_count": len(entries), "total_bytes": size, "excluded_generated_directories": sorted(EXCLUDED_DIRS), "secret_file_patterns_excluded": [".env (except .env.example)", "*.pem", "*.pfx", "*.key"], "history_bundle_sha256": sha256(meta / "history.bundle"), "dirty_worktree": bool(git_state["status"]), "files": entries}
    manifest_path = output / "manifest.json"
    write_json(manifest_path, manifest)
    digest = sha256(manifest_path)
    (output / "manifest.sha256").write_text(digest + "  manifest.json\n", encoding="ascii", newline="\n")
    (output / "PRIVATE-RESTORE.txt").write_text("Private project/asset baseline. Do not upload licensed Content to the public repository.\nRestore into a NEW directory using project/Scripts/Project/project_baseline.py restore.\nEngine is not included; install the recorded UE build and enabled plugins.\nGenerated Binaries/Intermediate/DDC/Saved and local credentials are excluded.\nThe project payload includes the dirty working tree; metadata/history.bundle stores Git history, not LFS payloads.\n", encoding="utf-8", newline="\n")
    report("snapshot_created", snapshot_id=output.name, manifest_sha256=digest, files=len(entries), bytes=size, elapsed_seconds=round(time.monotonic()-started, 2))


def load_manifest(snapshot):
    expected = (snapshot / "manifest.sha256").read_text(encoding="ascii").split()[0]
    if sha256(snapshot / "manifest.json") != expected:
        raise ValueError("Manifest checksum mismatch")
    manifest = json.loads((snapshot / "manifest.json").read_text(encoding="utf-8"))
    if manifest.get("history_bundle_sha256") and sha256(snapshot / "metadata/history.bundle") != manifest["history_bundle_sha256"]:
        raise ValueError("Git history bundle checksum mismatch")
    paths = [entry["path"] for entry in manifest["files"]]
    if manifest.get("schema") != 1 or len(paths) != len(set(paths)) or len(paths) != manifest["file_count"] or sum(item["size"] for item in manifest["files"]) != manifest["total_bytes"]:
        raise ValueError("Invalid manifest schema or duplicate paths")
    for relative in paths:
        contained(snapshot / "project", relative)
    return manifest


def verify(snapshot, project, workers):
    snapshot, project = snapshot.resolve(), project.resolve()
    manifest = load_manifest(snapshot)
    failures = []
    started = time.monotonic()
    def check(entry):
        path = contained(project, entry["path"])
        if not path.is_file() or path.stat().st_size != entry["size"] or sha256(path) != entry["sha256"]:
            return entry["path"]
        return None
    with ThreadPoolExecutor(max_workers=workers) as pool:
        for count, failure in enumerate(pool.map(check, manifest["files"]), 1):
            if failure:
                failures.append(failure)
            if count % 2000 == 0:
                report("verify_progress", complete=count, total=manifest["file_count"])
    result = {"snapshot_id": manifest["snapshot_id"], "project": str(project), "checked_at_utc": now(), "checked_files": manifest["file_count"], "failed": failures, "passed": not failures, "elapsed_seconds": round(time.monotonic()-started, 2)}
    write_json(snapshot / "verification" / ("snapshot.json" if project == snapshot / "project" else "restored.json"), result)
    report("verification", **result)
    if failures:
        raise ValueError(f"Checksum failures: {len(failures)}")
    return result


def restore(snapshot, destination, workers):
    snapshot, destination = snapshot.resolve(), destination.resolve()
    manifest = load_manifest(snapshot)
    if destination.exists() or destination.is_relative_to(snapshot) or snapshot.is_relative_to(destination) or destination.is_relative_to(Path(manifest["source"]).resolve()):
        raise ValueError("Restore requires a new independent destination; never overwrite the source")
    ancestor = destination.parent
    while not ancestor.exists():
        ancestor = ancestor.parent
    if shutil.disk_usage(ancestor).free < manifest["total_bytes"] + 4 * 1024**3:
        raise ValueError("Insufficient space for restore and generated build files")
    destination.mkdir(parents=True)
    # Resolve and create parents before workers: Windows path resolution can race
    # with concurrent creation of the same previously absent ancestor chain.
    targets = {}
    for entry in manifest["files"]:
        path = contained(destination, entry["path"])
        path.parent.mkdir(parents=True, exist_ok=True)
        targets[entry["path"]] = path
    def copy(entry):
        result = copy_file(contained(snapshot / "project", entry["path"]), targets[entry["path"]])
        if result["size"] != entry["size"] or result["sha256"] != entry["sha256"]:
            raise ValueError(f"Snapshot payload mismatch: {entry['path']}")
    with ThreadPoolExecutor(max_workers=workers) as pool:
        for count, _ in enumerate(pool.map(copy, manifest["files"]), 1):
            if count % 2000 == 0:
                report("restore_progress", complete=count, total=manifest["file_count"])
    report("restore_copied", destination=str(destination), files=manifest["file_count"])
    return verify(snapshot, destination, workers)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=["create", "verify", "restore"])
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--snapshot", required=True, type=Path)
    parser.add_argument("--engine", type=Path)
    parser.add_argument("--destination", type=Path)
    parser.add_argument("--workers", type=int, default=4, choices=range(1, 9))
    args = parser.parse_args()
    if args.command == "create":
        if args.engine is None:
            parser.error("create requires --engine")
        create(args.source, args.snapshot, args.engine, args.workers)
    elif args.command == "verify":
        verify(args.snapshot, args.destination or args.snapshot / "project", args.workers)
    else:
        if args.destination is None:
            parser.error("restore requires --destination")
        restore(args.snapshot, args.destination, args.workers)
