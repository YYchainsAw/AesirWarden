"""Verify M2 bundled Boss inference EXE hosting in a staged Windows package.

Uses only the Python standard library and launches the staged Win64 game with
-AesirBossManaged (never starting an external Python inference service).
Validates:
  - Normal RL combat (RLCombat) with startup/ready/stop lifecycle and UseAbility=0
  - Cross-round retry and return-to-menu process reuse (Retry)
  - 3-style adaptation (Adaptation: balanced -> aggressive via bundled EXE)
  - Fault / recovery cases with clean BT fallback and 0 orphan processes:
      * PortConflict (verifies foreign listener on port 8012 stays alive)
      * MissingExecutable (verifies missing path with spaces fails cleanly)
      * TamperedManifest (verifies SHA256 mismatch fails before process launch)
      * ProcessCrash (kills owned aesir-boss-policy.exe mid-combat -> BT fallback)
"""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import socket
import statistics
import subprocess
import time


PROJECT_ROOT = Path(__file__).resolve().parents[2]
PROCESS_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)
DEFAULT_CASES = (
    "RLCombat",
    "Retry",
    "Adaptation",
    "PortConflict",
    "MissingExecutable",
    "TamperedManifest",
    "ProcessCrash",
)
OFFSCREEN_EXEC_CMDS = ",".join((
    "DisableAllScreenMessages",
    "t.IdleWhenNotForeground 0",
    "t.MaxFPS 60",
    "r.VSync 0",
    "r.Lumen.HardwareRayTracing 0",
    "sg.GlobalIlluminationQuality 0",
    "sg.ReflectionQuality 0",
    "sg.ShadowQuality 0",
    "sg.EffectsQuality 0",
    "sg.PostProcessQuality 0",
    "r.ScreenPercentage 50",
))
ACTION_NAMES = {
    0: "LightAttack",
    1: "HeavyAttack",
    2: "Defend",
    3: "Dodge",
    4: "Pursue",
    5: "Disengage",
    6: "UseAbility",
    7: "GapCloserSkill",
    8: "UnblockableAreaSkill",
}


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def extract_kv(line: str) -> dict[str, str]:
    return dict(re.findall(r"([a-zA-Z0-9_]+)=([^\s]+)", line))


def list_boss_policy_pids() -> list[int]:
    result = subprocess.run(
        [
            "powershell",
            "-NoProfile",
            "-Command",
            "Get-CimInstance Win32_Process -Filter \"Name='aesir-boss-policy.exe'\" | Select-Object -ExpandProperty ProcessId",
        ],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=15,
        creationflags=PROCESS_FLAGS,
    )
    if result.returncode != 0:
        return []
    pids: list[int] = []
    for line in result.stdout.splitlines():
        text = line.strip()
        if text.isdigit():
            pids.append(int(text))
    return sorted(pids)


def read_episode_telemetry(episode_id: str, telemetry_dir: Path) -> dict | None:
    path = telemetry_dir / f"{episode_id}.json"
    if not path.is_file():
        return None
    raw = json.loads(path.read_text(encoding="utf-8-sig"))
    summary = raw.get("episode", {})
    decisions = raw.get("decisions", [])
    action_counts = Counter(int(d.get("action_id", -1)) for d in decisions if d.get("action_id") is not None)
    eval_ms = [float(d.get("policy_evaluation_milliseconds", 0.0)) for d in decisions]
    return {
        "file": str(path),
        "schema_version": raw.get("observation_schema_version"),
        "summary": summary,
        "decision_rows": len(decisions),
        "action_counts": {ACTION_NAMES.get(k, str(k)): v for k, v in sorted(action_counts.items())},
        "use_ability_count": action_counts.get(6, 0),
        "mean_policy_eval_ms": round(statistics.mean(eval_ms), 3) if eval_ms else 0.0,
        "max_policy_eval_ms": round(max(eval_ms), 3) if eval_ms else 0.0,
    }


def read_retry_episodes(markers: list[str], telemetry_dir: Path) -> list[dict]:
    episodes = []
    for line in markers:
        if "MATCH_RETRY_SMOKE_EPISODE:" not in line:
            continue
        fields = extract_kv(line)
        episode_id = fields.get("episode")
        episodes.append({
            "round": fields.get("round"),
            "episode": episode_id,
            "policy": fields.get("policy"),
            "style": fields.get("style"),
            "telemetry": read_episode_telemetry(episode_id, telemetry_dir) if episode_id else None,
        })
    return episodes


def parse_boss_process_logs(text: str) -> dict:
    started = [line.strip() for line in text.splitlines() if "Boss process started:" in line]
    ready = [line.strip() for line in text.splitlines() if "Boss process ready:" in line]
    stopping = [line.strip() for line in text.splitlines() if "Boss process stopping:" in line]
    unavailable = [line.strip() for line in text.splitlines() if "Boss process unavailable:" in line]
    validating = [line.strip() for line in text.splitlines() if "Boss process validating:" in line]
    return {
        "validating": validating,
        "started": started,
        "ready": ready,
        "stopping": stopping,
        "unavailable": unavailable,
    }


def build_ue_command(
    executable: Path,
    log_path: Path,
    user_dir: Path,
    smoke_cmd: str,
    extra_args: list[str],
) -> list[str]:
    return [
        str(executable),
        "/Game/Main",
        "-unattended",
        "-nop4",
        "-nosound",
        "-NoSplash",
        "-RenderOffscreen",
        "-windowed",
        "-ForceRes",
        "-ResX=1920",
        "-ResY=1080",
        "-AesirBossManaged",
        "-AesirBossPolicy=RL",
        "-AesirBossRequestTimeout=0.75",
        f"-UserDir={user_dir}",
        f"-AbsLog={log_path}",
        f"-ExecCmds={OFFSCREEN_EXEC_CMDS},{smoke_cmd}",
        *extra_args,
    ]


def ue_env() -> dict[str, str]:
    env = os.environ.copy()
    env.update(AESIR_NPC_BASE_URL="http://127.0.0.1:9", AESIR_NPC_SAVE_ID="disabled-baseline")
    env.pop("AESIR_NPC_BEARER_TOKEN", None)
    return env


def run_ue(
    executable: Path,
    package: Path,
    log_path: Path,
    console_path: Path,
    user_dir: Path,
    smoke_cmd: str,
    extra_args: list[str],
    timeout: int = 450,
) -> tuple[int | None, str, list[str], dict]:
    command = build_ue_command(executable, log_path, user_dir, smoke_cmd, extra_args)
    exit_code = None
    try:
        with console_path.open("wb") as console:
            exit_code = subprocess.run(
                command,
                cwd=package,
                env=ue_env(),
                stdout=console,
                stderr=subprocess.STDOUT,
                timeout=timeout,
                creationflags=PROCESS_FLAGS,
            ).returncode
    except subprocess.TimeoutExpired:
        exit_code = None
    text = log_path.read_text(encoding="utf-8-sig", errors="replace") if log_path.is_file() else ""
    markers = [line for line in text.splitlines() if "MATCH_MAIN_SMOKE_" in line or "MATCH_RETRY_SMOKE_" in line]
    return exit_code, text, markers, parse_boss_process_logs(text)


def wait_for_clean_pids(timeout_seconds: float = 5.0) -> list[int]:
    deadline = time.monotonic() + timeout_seconds
    pids = list_boss_policy_pids()
    while pids and time.monotonic() < deadline:
        time.sleep(0.25)
        pids = list_boss_policy_pids()
    return pids


def run_rl_combat(executable: Path, package: Path, output_dir: Path, style_models: dict) -> dict:
    user_dir = output_dir / "RLCombat_UEUser"
    telemetry_dir = user_dir / "Saved/AesirTelemetry/BossEpisodes"
    log_path = output_dir / "RLCombat.log"
    started = time.monotonic()
    exit_code, _, markers, proc_logs = run_ue(
        executable, package, log_path, output_dir / "RLCombat.console.log", user_dir,
        "Aesir.Match.Smoke RLCombat", [],
    )
    orphans = wait_for_clean_pids()
    pass_lines = [line for line in markers if "MATCH_MAIN_SMOKE_PASS: case=RLCombat" in line]
    fail_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FAIL:" in line]
    end_lines = [line for line in markers if "MATCH_MAIN_SMOKE_COMBAT_END:" in line]
    episode_id = extract_kv(end_lines[-1]).get("episode") if end_lines else None
    telemetry = read_episode_telemetry(episode_id, telemetry_dir) if episode_id else None
    expected_model = style_models["balanced"]["model_id"]
    ready_kv = extract_kv(proc_logs["ready"][-1]) if proc_logs["ready"] else {}
    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and len(proc_logs["started"]) == 1
        and len(proc_logs["ready"]) == 1
        and len(proc_logs["stopping"]) >= 1
        and not proc_logs["unavailable"]
        and telemetry is not None
        and telemetry["schema_version"] == 4
        and telemetry["summary"].get("policy_source") == "ReinforcementLearning"
        and telemetry["summary"].get("policy_identifier") == expected_model
        and telemetry["summary"].get("decision_count", 0) > 0
        and telemetry["summary"].get("accepted_action_count", 0) > 0
        and telemetry["use_ability_count"] == 0
        and not orphans
    )
    return {
        "name": "RLCombat",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "startup_seconds": float(ready_kv["startup_seconds"]) if "startup_seconds" in ready_kv else None,
        "process_logs": proc_logs,
        "episode_id": episode_id,
        "telemetry": telemetry,
        "orphan_pids_after": orphans,
        "passed": passed,
    }


def run_retry(executable: Path, package: Path, output_dir: Path, style_models: dict) -> dict:
    user_dir = output_dir / "Retry_UEUser"
    telemetry_dir = user_dir / "Saved/AesirTelemetry/BossEpisodes"
    log_path = output_dir / "Retry.log"
    started = time.monotonic()
    exit_code, _, markers, proc_logs = run_ue(
        executable, package, log_path, output_dir / "Retry.console.log", user_dir,
        "Aesir.Match.RetrySmoke", [],
    )
    orphans = wait_for_clean_pids()
    episodes = read_retry_episodes(markers, telemetry_dir)
    pass_lines = [line for line in markers if "MATCH_RETRY_SMOKE_PASS: retries=2 returned_to_menu=true restarted=true defeats=3 unique_episodes=4" in line]
    fail_lines = [line for line in markers if "MATCH_RETRY_SMOKE_FAIL:" in line]
    expected_model = style_models["balanced"]["model_id"]
    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and len(proc_logs["started"]) == 1
        and len(proc_logs["ready"]) == 1
        and len(proc_logs["stopping"]) >= 1
        and not proc_logs["unavailable"]
        and len(episodes) == 4
        and len({e["episode"] for e in episodes}) == 4
        and all(
            e["telemetry"] is not None
            and e["telemetry"]["summary"].get("policy_source") == "ReinforcementLearning"
            and e["telemetry"]["summary"].get("policy_identifier") == expected_model
            and e["telemetry"]["use_ability_count"] == 0
            for e in episodes
        )
        and all(e["telemetry"]["summary"].get("result") == "BossVictory" for e in episodes[:3])
        and episodes[3]["telemetry"]["summary"].get("result") == "Aborted"
        and not orphans
    )
    return {
        "name": "Retry",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "process_logs": proc_logs,
        "episodes": episodes,
        "orphan_pids_after": orphans,
        "passed": passed,
    }


def run_adaptation(executable: Path, package: Path, output_dir: Path, style_models: dict) -> dict:
    user_dir = output_dir / "Adaptation_UEUser"
    telemetry_dir = user_dir / "Saved/AesirTelemetry/BossEpisodes"
    log_path = output_dir / "Adaptation.log"
    started = time.monotonic()
    exit_code, _, markers, proc_logs = run_ue(
        executable, package, log_path, output_dir / "Adaptation.console.log", user_dir,
        "Aesir.Match.RetrySmoke Adaptation", [],
    )
    orphans = wait_for_clean_pids()
    episodes = read_retry_episodes(markers, telemetry_dir)
    pass_lines = [line for line in markers if "MATCH_RETRY_SMOKE_PASS:" in line and "adaptation=true" in line]
    fail_lines = [line for line in markers if "MATCH_RETRY_SMOKE_FAIL:" in line]
    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and len(proc_logs["started"]) == 1
        and len(proc_logs["ready"]) == 1
        and len(proc_logs["stopping"]) >= 1
        and not proc_logs["unavailable"]
        and len(episodes) == 2
        and len({e["episode"] for e in episodes}) == 2
        and not orphans
    )
    for item, style in zip(episodes, ("balanced", "aggressive")):
        tel = item["telemetry"] or {}
        summary = tel.get("summary") or {}
        passed = passed and (
            item["style"] == style
            and tel.get("schema_version") == 4
            and tel.get("use_ability_count") == 0
            and summary.get("policy_source") == "ReinforcementLearning"
            and summary.get("policy_identifier") == style_models[style]["model_id"]
            and summary.get("style_id") == style
            and summary.get("requested_style_id") == style
            and summary.get("result") == "BossVictory"
        )
    if len(episodes) == 2:
        first = (episodes[0]["telemetry"] or {}).get("summary") or {}
        second = (episodes[1]["telemetry"] or {}).get("summary") or {}
        passed = passed and (
            first.get("style_selection_reason") == "insufficient_profile"
            and second.get("style_selection_reason") == "guard_pressure"
        )
    return {
        "name": "Adaptation",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "process_logs": proc_logs,
        "episodes": episodes,
        "orphan_pids_after": orphans,
        "passed": passed,
    }


def check_fault_fallback_case(
    name: str,
    executable: Path,
    package: Path,
    output_dir: Path,
    extra_args: list[str],
    expected_reason_substring: str,
) -> dict:
    user_dir = output_dir / f"{name}_UEUser"
    telemetry_dir = user_dir / "Saved/AesirTelemetry/BossEpisodes"
    log_path = output_dir / f"{name}.log"
    started = time.monotonic()
    exit_code, _, markers, proc_logs = run_ue(
        executable, package, log_path, output_dir / f"{name}.console.log", user_dir,
        "Aesir.Match.Smoke RLFallback", extra_args,
    )
    orphans = wait_for_clean_pids()
    pass_lines = [line for line in markers if "MATCH_MAIN_SMOKE_PASS: case=RLFallback" in line]
    fail_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FAIL:" in line]
    fb_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FALLBACK:" in line]
    fb_kv = extract_kv(fb_lines[-1]) if fb_lines else {}
    initial_ep = fb_kv.get("initial_episode")
    fallback_ep = fb_kv.get("fallback_episode")
    initial_tel = read_episode_telemetry(initial_ep, telemetry_dir) if initial_ep else None
    fallback_tel = read_episode_telemetry(fallback_ep, telemetry_dir) if fallback_ep else None
    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and len(fb_lines) == 1
        and any(expected_reason_substring in line for line in proc_logs["unavailable"])
        and initial_tel is not None
        and initial_tel["summary"].get("policy_source") == "ReinforcementLearning"
        and initial_tel["summary"].get("result") == "Aborted"
        and fallback_tel is not None
        and fallback_tel["summary"].get("policy_source") == "Fallback"
        and fallback_tel["summary"].get("policy_identifier") == "bt_baseline_v1"
        and fallback_tel["summary"].get("result") == "BossVictory"
        and not orphans
    )
    return {
        "name": name,
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "process_logs": proc_logs,
        "initial_episode": initial_tel,
        "fallback_episode": fallback_tel,
        "orphan_pids_after": orphans,
        "passed": passed,
    }


def run_port_conflict(executable: Path, package: Path, output_dir: Path) -> dict:
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.bind(("127.0.0.1", 8012))
    sock.listen(2)
    listener_alive_after = False
    try:
        result = check_fault_fallback_case(
            "PortConflict", executable, package, output_dir, [], "reason=port_in_use",
        )
        # Probe our own foreign listener after UE exits to prove UE did not kill it.
        with socket.create_connection(("127.0.0.1", 8012), timeout=2.0) as client:
            conn, _ = sock.accept()
            conn.sendall(b"ok")
            conn.close()
            listener_alive_after = client.recv(2) == b"ok"
    finally:
        sock.close()
    result["foreign_listener_alive_after"] = listener_alive_after
    result["passed"] = result["passed"] and listener_alive_after and not result["process_logs"]["started"]
    return result


def run_missing_executable(executable: Path, package: Path, output_dir: Path) -> dict:
    missing_exe = output_dir / "Missing Dir" / "aesir-boss-policy.exe"
    return check_fault_fallback_case(
        "MissingExecutable",
        executable,
        package,
        output_dir,
        [f"-AesirBossExecutable={missing_exe}"],
        "Cannot read runtime file",
    )


def run_tampered_manifest(executable: Path, package: Path, output_dir: Path) -> dict:
    bundle_dir = output_dir / "Tampered Bundle"
    bundle_dir.mkdir(parents=True, exist_ok=True)
    src_dir = package / "AesirWarden/Binaries/Win64/BossPolicy"
    tampered_exe = bundle_dir / "aesir-boss-policy.exe"
    shutil.copyfile(src_dir / "aesir-boss-policy.exe", tampered_exe)
    manifest_bytes = (src_dir / "release-manifest.json").read_bytes()
    # Flip trailing newline/whitespace or append one byte so JSON still differs in SHA256.
    (bundle_dir / "release-manifest.json").write_bytes(manifest_bytes + b" ")
    try:
        return check_fault_fallback_case(
            "TamperedManifest",
            executable,
            package,
            output_dir,
            [f"-AesirBossExecutable={tampered_exe}"],
            "Boss runtime manifest SHA256 does not match",
        )
    finally:
        if tampered_exe.is_file():
            tampered_exe.unlink()


def run_process_crash(executable: Path, package: Path, output_dir: Path, style_models: dict) -> dict:
    user_dir = output_dir / "ProcessCrash_UEUser"
    telemetry_dir = user_dir / "Saved/AesirTelemetry/BossEpisodes"
    log_path = output_dir / "ProcessCrash.log"
    console_path = output_dir / "ProcessCrash.console.log"
    started = time.monotonic()
    killed_pid: int | None = None
    kill_exit_code: int | None = None
    command = build_ue_command(executable, log_path, user_dir, "Aesir.Match.Smoke RLFallback", [])

    exit_code = None
    with console_path.open("wb") as console:
        proc = subprocess.Popen(
            command,
            cwd=package,
            env=ue_env(),
            stdout=console,
            stderr=subprocess.STDOUT,
            creationflags=PROCESS_FLAGS,
        )
        try:
            deadline = time.monotonic() + 360.0
            ready_pid: int | None = None
            encounter_seen = False
            encounter_seen_at: float | None = None
            while proc.poll() is None and time.monotonic() < deadline:
                if log_path.is_file():
                    text = log_path.read_text(encoding="utf-8-sig", errors="replace")
                    if ready_pid is None:
                        m = re.search(r"Boss process ready: pid=(\d+)", text)
                        if m:
                            ready_pid = int(m.group(1))
                    if not encounter_seen and "MATCH_MAIN_SMOKE_ENCOUNTER:" in text:
                        encounter_seen = True
                        encounter_seen_at = time.monotonic()
                    if (
                        ready_pid is not None
                        and encounter_seen
                        and killed_pid is None
                        and encounter_seen_at is not None
                        and (time.monotonic() - encounter_seen_at) >= 1.5
                        and ready_pid in list_boss_policy_pids()
                    ):
                        kill_res = subprocess.run(
                            ["taskkill", "/PID", str(ready_pid), "/F"],
                            capture_output=True,
                            text=True,
                            creationflags=PROCESS_FLAGS,
                        )
                        killed_pid = ready_pid
                        kill_exit_code = kill_res.returncode
                time.sleep(0.25)
            remaining = max(5.0, deadline - time.monotonic())
            exit_code = proc.wait(timeout=remaining)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()

    orphans = wait_for_clean_pids()
    text = log_path.read_text(encoding="utf-8-sig", errors="replace") if log_path.is_file() else ""
    markers = [line for line in text.splitlines() if "MATCH_MAIN_SMOKE_" in line or "MATCH_RETRY_SMOKE_" in line]
    proc_logs = parse_boss_process_logs(text)
    pass_lines = [line for line in markers if "MATCH_MAIN_SMOKE_PASS: case=RLFallback" in line]
    fail_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FAIL:" in line]
    fb_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FALLBACK:" in line]
    fb_kv = extract_kv(fb_lines[-1]) if fb_lines else {}
    initial_ep = fb_kv.get("initial_episode")
    fallback_ep = fb_kv.get("fallback_episode")
    initial_tel = read_episode_telemetry(initial_ep, telemetry_dir) if initial_ep else None
    fallback_tel = read_episode_telemetry(fallback_ep, telemetry_dir) if fallback_ep else None

    passed = (
        exit_code == 0
        and killed_pid is not None
        and kill_exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and len(fb_lines) == 1
        and len(proc_logs["ready"]) == 1
        and any("reason=process_exited_" in line for line in proc_logs["unavailable"])
        and initial_tel is not None
        and initial_tel["summary"].get("policy_source") == "ReinforcementLearning"
        and initial_tel["summary"].get("policy_identifier") == style_models["balanced"]["model_id"]
        and initial_tel["summary"].get("result") == "Aborted"
        and fallback_tel is not None
        and fallback_tel["summary"].get("policy_source") == "Fallback"
        and fallback_tel["summary"].get("policy_identifier") == "bt_baseline_v1"
        and fallback_tel["summary"].get("result") == "BossVictory"
        and not orphans
    )
    return {
        "name": "ProcessCrash",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "killed_pid": killed_pid,
        "kill_exit_code": kill_exit_code,
        "process_logs": proc_logs,
        "initial_episode": initial_tel,
        "fallback_episode": fallback_tel,
        "orphan_pids_after": orphans,
        "passed": passed,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True, help="Staged Windows directory containing AesirWarden/Binaries/Win64.")
    parser.add_argument("--cases", default=",".join(DEFAULT_CASES), help="Comma-separated case names to run.")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    package = args.package.resolve()
    executable = package / "AesirWarden/Binaries/Win64/AesirWarden.exe"
    boss_exe = package / "AesirWarden/Binaries/Win64/BossPolicy/aesir-boss-policy.exe"
    manifest_path = package / "AesirWarden/Binaries/Win64/BossPolicy/release-manifest.json"
    paks = package / "AesirWarden/Content/Paks"

    for path, label in (
        (executable, "Packaged AesirWarden.exe"),
        (boss_exe, "Bundled aesir-boss-policy.exe"),
        (manifest_path, "Bundled release-manifest.json"),
    ):
        if not path.is_file():
            parser.error(f"{label} not found: {path}")
    if not paks.is_dir() or not any(paks.iterdir()):
        parser.error(f"Packaged Content/Paks directory is missing or empty: {paks}")

    preexisting_pids = list_boss_policy_pids()
    if preexisting_pids:
        parser.error(f"Refusing to run while aesir-boss-policy.exe is already running: {preexisting_pids}")

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    style_models = manifest.get("styles") or {"balanced": manifest.get("model", {})}
    output_dir = (
        args.output.resolve()
        if args.output
        else (PROJECT_ROOT / "Saved/Verification/BossManagedPackage" / datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ"))
    )
    output_dir.mkdir(parents=True, exist_ok=False)

    requested = [c.strip() for c in args.cases.split(",") if c.strip()]
    unknown = [c for c in requested if c not in DEFAULT_CASES]
    if unknown:
        parser.error(f"Unknown case(s): {unknown}")

    report: dict = {
        "started_at_utc": utc_now(),
        "package": str(package),
        "path_has_spaces": " " in str(package),
        "executable": str(executable),
        "executable_sha256": file_sha256(executable),
        "boss_exe": str(boss_exe),
        "boss_exe_sha256": file_sha256(boss_exe),
        "boss_manifest": str(manifest_path),
        "boss_manifest_sha256": file_sha256(manifest_path),
        "source_commit": manifest.get("source_commit"),
        "model": manifest.get("model"),
        "styles": list(style_models.keys()),
        "cases": {},
    }

    runners = {
        "RLCombat": lambda: run_rl_combat(executable, package, output_dir, style_models),
        "Retry": lambda: run_retry(executable, package, output_dir, style_models),
        "Adaptation": lambda: run_adaptation(executable, package, output_dir, style_models),
        "PortConflict": lambda: run_port_conflict(executable, package, output_dir),
        "MissingExecutable": lambda: run_missing_executable(executable, package, output_dir),
        "TamperedManifest": lambda: run_tampered_manifest(executable, package, output_dir),
        "ProcessCrash": lambda: run_process_crash(executable, package, output_dir, style_models),
    }

    for name in requested:
        result = runners[name]()
        report["cases"][name] = result
        print(f"{name}: {'PASS' if result['passed'] else 'FAIL'} ({result['duration_wall_seconds']}s)", flush=True)

    report["finished_at_utc"] = utc_now()
    report["passed"] = bool(report["cases"]) and all(c["passed"] for c in report["cases"].values())
    summary_path = output_dir / "summary.json"
    summary_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Summary: {summary_path}", flush=True)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
