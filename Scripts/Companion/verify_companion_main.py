"""Verify end-to-end Alice exploration + combat + SQL receipt flow on packaged /Game/Main."""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import socket
import sqlite3
import subprocess
import sys
import time
from urllib.request import ProxyHandler, Request, build_opener


PROJECT_ROOT = Path(__file__).resolve().parents[2]
PROCESS_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)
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


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def wait_for_health(port: int, proc: subprocess.Popen, timeout: float = 20.0) -> dict:
    opener = build_opener(ProxyHandler({}))
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"Recovery contract service exited early with code {proc.returncode}")
        try:
            with opener.open(Request(f"http://127.0.0.1:{port}/health"), timeout=2.0) as resp:
                if resp.status == 200:
                    return json.loads(resp.read().decode("utf-8"))
        except Exception:
            time.sleep(0.2)
    raise RuntimeError("Timed out waiting for recovery contract service /health")


def extract_kv(line: str) -> dict[str, str]:
    return dict(re.findall(r"([a-zA-Z0-9_]+)=([^\s]+)", line))


def inspect_sqlite(db_path: Path) -> dict:
    if not db_path.is_file():
        return {"exists": False}
    conn = sqlite3.connect(str(db_path))
    try:
        tables = [r[0] for r in conn.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall()]
        directives = []
        receipts = []
        if "documents" in tables:
            for (raw_payload,) in conn.execute("SELECT payload FROM documents WHERE namespace = 'directive'").fetchall():
                item = json.loads(raw_payload)
                directives.append({
                    k: item.get(k)
                    for k in ("ability_id", "encounter_id", "state", "last_result", "sequence", "receipt_count")
                    if k in item
                })
            for (raw_payload,) in conn.execute("SELECT payload FROM documents WHERE namespace = 'receipt'").fetchall():
                item = json.loads(raw_payload)
                receipts.append({
                    k: item.get(k)
                    for k in ("order_id", "ability_id", "result", "reason_code", "sequence", "encounter_id")
                    if k in item
                })
        return {
            "exists": True,
            "tables": tables,
            "directive_records": directives,
            "receipt_records": receipts,
        }
    finally:
        conn.close()


def check_retry_metrics(metrics: dict[str, str], encounters: list[dict[str, str]], sqlite_info: dict) -> tuple[bool, dict]:
    expected = {
        "retries": "2",
        "returned_to_menu": "true",
        "restarted": "true",
        "unique_encounters": "4",
        "basic_hits": "3",
        "burst_hits": "2",
        "stale_state_leaks": "0",
        "pending_receipts": "0",
    }
    basic, burst = "ability.alice.basic_attack", "ability.alice.explosion"
    expected_by_round = ({basic, burst}, {basic}, {burst}, {basic})
    minimum_receipts = {basic: 3, burst: 2}
    encounter_ids_by_round = [encounter.get("encounter_id", "") for encounter in encounters]
    executed = {
        (receipt["encounter_id"], receipt["ability_id"], receipt["order_id"])
        for receipt in sqlite_info.get("receipt_records", [])
        if receipt.get("result") == "executed"
        and receipt.get("encounter_id") in encounter_ids_by_round
        and receipt.get("ability_id") in minimum_receipts
        and receipt.get("order_id")
    }
    abilities_by_encounter = {encounter_id: set() for encounter_id in encounter_ids_by_round}
    for encounter_id, ability, _ in executed:
        abilities_by_encounter[encounter_id].add(ability)
    encounter_ids = sorted({encounter_id for encounter_id, _, _ in executed})
    receipt_counts = Counter(ability for _, ability, _ in executed)
    passed = (
        all(metrics.get(key) == value for key, value in expected.items())
        and [encounter.get("round") for encounter in encounters] == ["0", "1", "2", "3"]
        and all(encounter_ids_by_round)
        and len(encounter_ids) >= 4
        and all(required <= abilities_by_encounter[encounter_id]
                for encounter_id, required in zip(encounter_ids_by_round, expected_by_round))
        and all(receipt_counts[ability] >= minimum for ability, minimum in minimum_receipts.items())
    )
    return passed, {
        "game_encounter_ids_by_round": encounter_ids_by_round,
        "executed_encounter_ids": encounter_ids,
        "executed_receipts_by_ability": {ability: receipt_counts[ability] for ability in minimum_receipts},
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True, help="Staged Windows directory containing AesirWarden/Binaries/Win64.")
    parser.add_argument("--service-root", type=Path, default=Path(r"D:\YYchainsaw\PycharmProjects\aesir-ai-service"))
    parser.add_argument("--python", type=Path, default=Path(sys.executable), help="Python interpreter with service + sqlalchemy dependencies.")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--mode", choices=("single", "retry"), default="single")
    args = parser.parse_args()

    package = args.package.resolve()
    service_root = args.service_root.resolve()
    executable = package / "AesirWarden/Binaries/Win64/AesirWarden.exe"
    if not executable.is_file():
        parser.error(f"Packaged game executable not found: {executable}")
    if not (service_root / "app/main.py").is_file():
        parser.error(f"Invalid --service-root: {service_root}")

    ts = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    retry = args.mode == "retry"
    verification_name = "CompanionMainRetry" if retry else "CompanionMain"
    smoke_command = "Aesir.Companion.MainRetrySmoke" if retry else "Aesir.Companion.MainSmoke"
    marker_prefix = "COMPANION_RETRY_SMOKE_" if retry else "COMPANION_MAIN_SMOKE_"
    output_dir = args.output.resolve() if args.output else (PROJECT_ROOT / "Saved/Verification" / verification_name / ts)
    output_dir.mkdir(parents=True, exist_ok=True)
    # run_recovery_contract_service requires runtime-root to live inside Saved/Companion.
    service_runtime = PROJECT_ROOT / "Saved/Companion/MainVerify" / ts
    service_runtime.mkdir(parents=True, exist_ok=True)
    port = free_port()

    service_log = (output_dir / "service.log").open("wb")
    service_proc = subprocess.Popen(
        [
            str(args.python),
            str(PROJECT_ROOT / "Scripts/Companion/run_recovery_contract_service.py"),
            "--service-root", str(service_root),
            "--runtime-root", str(service_runtime),
            "--port", str(port),
        ],
        stdout=service_log,
        stderr=subprocess.STDOUT,
        creationflags=PROCESS_FLAGS,
    )

    try:
        health = wait_for_health(port, service_proc)
        ue_log = output_dir / "MainCompanion.log"
        ue_console = output_dir / "MainCompanion.console.log"
        user_dir = output_dir / "UEUser"

        env = os.environ.copy()
        env.update({
            "AESIR_NPC_BASE_URL": f"http://127.0.0.1:{port}",
            "AESIR_NPC_GAME_ID": "aesir",
            "AESIR_NPC_SAVE_ID": "27190000-0019-4019-8019-000000000019",
            "AESIR_NPC_COMPANION_ID": "companion.alice",
        })
        env.pop("AESIR_NPC_BEARER_TOKEN", None)

        cmd = [
            str(executable),
            "/Game/Main",
            "-unattended",
            "-nop4",
            "-nosound",
            "-NoSplash",
            "-RenderOffscreen",
            "-windowed",
            "-ForceRes",
            "-ResX=1280",
            "-ResY=720",
            f"-UserDir={user_dir}",
            f"-AbsLog={ue_log}",
            f"-ExecCmds={OFFSCREEN_EXEC_CMDS},{smoke_command}",
        ]
        started = time.monotonic()
        exit_code = None
        try:
            with ue_console.open("wb") as con:
                exit_code = subprocess.run(
                    cmd,
                    cwd=package,
                    env=env,
                    stdout=con,
                    stderr=subprocess.STDOUT,
                    timeout=300 if retry else 240,
                    creationflags=PROCESS_FLAGS,
                ).returncode
        except subprocess.TimeoutExpired:
            exit_code = None
        duration = round(time.monotonic() - started, 3)
    finally:
        if service_proc.poll() is None:
            service_proc.terminate()
            try:
                service_proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                service_proc.kill()
                service_proc.wait(timeout=8)
        service_log.close()

    text = ue_log.read_text(encoding="utf-8-sig", errors="replace") if ue_log.is_file() else ""
    markers = [
        line.strip() for line in text.splitlines()
        if any(tag in line for tag in (
            marker_prefix,
            "Companion BT task entered",
            "Companion combat approach",
            "Companion combat GAS hit",
            "Companion combat receipt acknowledged",
            "Companion encounter bound",
        ))
    ]
    pass_lines = [line for line in markers if f"{marker_prefix}PASS:" in line]
    fail_lines = [line for line in markers if f"{marker_prefix}FAIL:" in line]
    pass_kv = extract_kv(pass_lines[-1]) if pass_lines else {}
    sqlite_info = inspect_sqlite(service_runtime / "recovery.sqlite3")
    passed = exit_code == 0 and len(pass_lines) == 1 and not fail_lines
    if retry:
        encounters = [extract_kv(line) for line in markers if "COMPANION_RETRY_SMOKE_ENCOUNTER:" in line]
        metrics_passed, receipt_evidence = check_retry_metrics(pass_kv, encounters, sqlite_info)
        passed = passed and metrics_passed
    else:
        executed_abilities = {
            rec.get("ability_id")
            for rec in sqlite_info.get("receipt_records", [])
            if rec.get("result") == "executed"
        }
        passed = (
            passed
            and float(pass_kv.get("basic_damage", "0")) >= 11.5
            and float(pass_kv.get("burst_damage", "0")) >= 34.5
            and float(pass_kv.get("follow_moved", "0")) >= 120.0
            and float(pass_kv.get("approach_moved", "0")) >= 50.0
            and int(pass_kv.get("pending_receipts", "1")) == 0
            and {"ability.alice.basic_attack", "ability.alice.explosion"}.issubset(executed_abilities)
        )

    summary = {
        "package": str(package),
        "service_root": str(service_root),
        "service_commit": health.get("service_commit"),
        "exit_code": exit_code,
        "duration_seconds": duration,
        "metrics": pass_kv,
        "markers": markers,
        "sqlite": sqlite_info,
        "passed": passed,
    }
    if retry:
        summary["receipt_evidence"] = receipt_evidence
    summary_path = output_dir / "summary.json"
    summary_path.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"{verification_name}: {'PASS' if passed else 'FAIL'} ({duration}s) metrics={pass_kv}")
    print(f"Summary: {summary_path}")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
