"""Verify UE /Game/Main Boss RL integration, fallback, retry, and BT-vs-RL sparring.

Starts the frozen CPU Boss inference service from aesir-ai-service on loopback,
runs standalone /Game/Main editor smoke cases against the live service (plus a
loopback fault-injection proxy for mid-encounter fallback), reads exported UE
BossEpisodes telemetry JSONs, and summarizes controlled BT vs. RL sparring runs.
"""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import socket
import statistics
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request


PROJECT_ROOT = Path(__file__).resolve().parents[2]
AI_REPO_DEFAULT = Path("D:/YYchainsaw/PycharmProjects/aesir-ai-service")
ENGINE_DEFAULT = Path("D:/Program Files/Epic/UE_5.9")
PROCESS_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)
SPAR_PROFILES = ("SparAggressive", "SparBalanced", "SparDefensive")
# Keep unfocused offscreen runs ticking at gameplay rates (the project's
# HWRT Lumen defaults dropped background runs to ~5 FPS on a laptop GPU).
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
# Loopback inference takes ~2 ms; widen the client timeout so frame hitches
# are not misread as service failures. Fault injection uses immediate 503s.
RL_TIMEOUT_ARG = "-AesirBossRequestTimeout=0.75"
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


def free_loopback_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def http_json(url: str, payload: dict | None = None, timeout: float = 5.0) -> tuple[int, dict]:
    data = None
    headers = {}
    if payload is not None:
        data = json.dumps(payload, allow_nan=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method="POST" if data else "GET")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return int(resp.status), json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as err:
        body = err.read().decode("utf-8", errors="replace")
        try:
            parsed = json.loads(body) if body else {}
        except ValueError:
            parsed = {"raw": body}
        return int(err.code), parsed


def warmup_payload() -> dict:
    # Schema v4 neutral combat state with melee + movement actions available.
    obs = [0.0] * 26
    obs[0] = 1.0  # boss_health_ratio
    obs[1] = 1.0  # target_health_ratio
    obs[2] = 0.09  # normalized_distance (180 cm)
    obs[3] = 1.0  # facing_alignment
    obs[4] = 1.0  # has_line_of_sight
    obs[10] = 1.0  # boss_poise_ratio
    obs[16] = 0.5  # distance_trend
    obs[17] = 1.0  # light_attack_available
    obs[18] = 1.0  # heavy_attack_available
    obs[19] = 1.0  # defend_available
    obs[20] = 1.0  # dodge_available
    obs[21] = 0.0  # pursue_available (blocked when Distance2D <= 200 cm / 0.10 norm)
    obs[22] = 1.0  # disengage_available
    obs[23] = 0.0  # use_ability_available (masked in sim-006 / UE)
    obs[24] = 0.0  # gap_closer_skill_available
    obs[25] = 1.0  # unblockable_area_skill_available
    return {
        "protocol_version": "1.0",
        "request_id": "verify-boss-rl-main-warmup",
        "schema_version": 4,
        "sequence": 0,
        "observation": obs,
    }


class FallbackFaultProxy(ThreadingHTTPServer):
    daemon_threads = False

    def __init__(self, target_url: str, healthy_forwards: int = 3):
        super().__init__(("127.0.0.1", 0), FallbackFaultHandler)
        self.target_url = target_url
        self.healthy_forwards = healthy_forwards
        self.lock = threading.Lock()
        self.count = 0
        self.records: list[dict] = []

    def next_ordinal(self) -> int:
        with self.lock:
            self.count += 1
            return self.count

    def record(self, item: dict) -> None:
        with self.lock:
            self.records.append(item)


class FallbackFaultHandler(BaseHTTPRequestHandler):
    server: FallbackFaultProxy
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args) -> None:
        pass

    def respond(self, status: int, body: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def do_POST(self) -> None:
        if self.path != "/v1/boss/policy/decide":
            self.respond(404, b"{}")
            return
        ordinal = self.server.next_ordinal()
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length > 0 else b"{}"
        try:
            req = json.loads(raw.decode("utf-8"))
        except ValueError:
            self.respond(400, b"{}")
            return

        if ordinal <= self.server.healthy_forwards:
            forward_req = urllib.request.Request(
                f"{self.server.target_url}/v1/boss/policy/decide",
                data=raw,
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            with urllib.request.urlopen(forward_req, timeout=5.0) as resp:
                resp_bytes = resp.read()
                parsed = json.loads(resp_bytes.decode("utf-8"))
                self.server.record({
                    "ordinal": ordinal,
                    "mode": "forwarded",
                    "status": int(resp.status),
                    "sequence": req.get("sequence"),
                    "model_id": parsed.get("model_id"),
                    "style_id": parsed.get("style_id"),
                    "actionable": parsed.get("actionable"),
                    "action_id": parsed.get("action_id"),
                    "action_name": parsed.get("action_name"),
                })
                self.respond(int(resp.status), resp_bytes)
            return

        self.server.record({
            "ordinal": ordinal,
            "mode": "injected_503",
            "status": 503,
            "sequence": req.get("sequence"),
        })
        self.respond(503, b"{}")


class ReengageMockServer(ThreadingHTTPServer):
    daemon_threads = False

    def __init__(self) -> None:
        super().__init__(("127.0.0.1", 0), ReengageMockHandler)
        self.lock = threading.Lock()
        self.records: list[dict] = []

    def record(self, item: dict) -> None:
        with self.lock:
            self.records.append(item)


class ReengageMockHandler(BaseHTTPRequestHandler):
    server: ReengageMockServer
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args) -> None:
        pass

    def respond(self, status: int, payload: dict) -> None:
        body = json.dumps(payload, allow_nan=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def do_GET(self) -> None:
        if self.path == "/health":
            self.respond(200, {
                "status": "ok",
                "loaded": True,
                "styles": {"balanced": {"loaded": True}},
            })
            return
        self.respond(404, {})

    def do_POST(self) -> None:
        if self.path != "/v1/boss/policy/decide":
            self.respond(404, {})
            return
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length > 0 else b"{}"
        try:
            req = json.loads(raw.decode("utf-8"))
        except ValueError:
            self.respond(400, {})
            return
        obs = req.get("observation") or []
        area_available = len(obs) == 26 and float(obs[25]) > 0.5
        payload = {
            "protocol_version": "1.0",
            "request_id": req.get("request_id", ""),
            "sequence": req.get("sequence", 0),
            "schema_version": 4,
            "model_id": "mock_reengage_v1",
            "style_id": "balanced",
            "reason": "mock_force_area" if area_available else "mock_wait_area",
            "inference_milliseconds": 0.1,
            "actionable": area_available,
            "action_id": 8 if area_available else None,
            **({"action_name": "UnblockableAreaSkill"} if area_available else {}),
        }
        self.server.record({
            "sequence": req.get("sequence"),
            "normalized_distance": float(obs[2]) if len(obs) > 2 else None,
            "area_available": area_available,
            "actionable": area_available,
            "action_id": payload["action_id"],
        })
        self.respond(200, payload)


def wait_for_service(serve_url: str, proc: subprocess.Popen, timeout: float = 35.0) -> dict:
    deadline = time.monotonic() + timeout
    last_error = None
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"serve.py exited early with code {proc.returncode}")
        try:
            status, health = http_json(f"{serve_url}/health", timeout=2.0)
            if status == 200 and health.get("status") == "ok" and health.get("loaded") is True:
                return health
        except OSError as exc:
            last_error = str(exc)
        time.sleep(0.25)
    raise RuntimeError(f"serve.py failed to become healthy within {timeout}s (last_error={last_error})")


def read_episode_telemetry(
    episode_id: str,
    telemetry_dir: Path | None = None,
    include_decisions: bool = False,
) -> dict | None:
    base_dir = telemetry_dir or (PROJECT_ROOT / "Saved/AesirTelemetry/BossEpisodes")
    path = base_dir / f"{episode_id}.json"
    if not path.is_file():
        return None
    raw = json.loads(path.read_text(encoding="utf-8-sig"))
    summary = raw.get("episode", {})
    decisions = raw.get("decisions", [])
    action_counts = Counter(int(d.get("action_id", -1)) for d in decisions if d.get("action_id") is not None)
    eval_ms = [float(d.get("policy_evaluation_milliseconds", 0.0)) for d in decisions]
    result = {
        "file": str(path),
        "schema_version": raw.get("observation_schema_version"),
        "summary": summary,
        "decision_rows": len(decisions),
        "action_counts": {ACTION_NAMES.get(k, str(k)): v for k, v in sorted(action_counts.items())},
        "use_ability_count": action_counts.get(6, 0),
        "mean_policy_eval_ms": round(statistics.mean(eval_ms), 3) if eval_ms else 0.0,
        "max_policy_eval_ms": round(max(eval_ms), 3) if eval_ms else 0.0,
    }
    if include_decisions:
        result["decisions"] = decisions
    return result


def run_ue_case(
    executable: Path,
    log_path: Path,
    console_path: Path,
    smoke_cmd: str,
    extra_args: list[str],
    timeout: int = 300,
    package: Path | None = None,
    user_dir: Path | None = None,
) -> tuple[int | None, str, list[str]]:
    env = os.environ.copy()
    env.update(AESIR_NPC_BASE_URL="http://127.0.0.1:9", AESIR_NPC_SAVE_ID="disabled-baseline")
    env.pop("AESIR_NPC_BEARER_TOKEN", None)
    command = [str(executable)]
    if package is None:
        command += [str(PROJECT_ROOT / "AesirWarden.uproject"), "-game", "-NoLiveCoding"]
    command += [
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
        f"-AbsLog={log_path}",
    ]
    if user_dir is not None:
        command.append(f"-UserDir={user_dir}")
    command += [
        f"-ExecCmds={OFFSCREEN_EXEC_CMDS},{smoke_cmd}",
        *extra_args,
    ]
    exit_code = None
    try:
        with console_path.open("wb") as console:
            exit_code = subprocess.run(
                command,
                cwd=package or PROJECT_ROOT,
                env=env,
                stdout=console,
                stderr=subprocess.STDOUT,
                timeout=timeout,
                creationflags=PROCESS_FLAGS,
            ).returncode
    except subprocess.TimeoutExpired:
        exit_code = None
    text = log_path.read_text(encoding="utf-8-sig", errors="replace") if log_path.is_file() else ""
    markers = [line for line in text.splitlines() if "MATCH_MAIN_SMOKE_" in line or "MATCH_RETRY_SMOKE_" in line]
    return exit_code, text, markers


def extract_kv(line: str) -> dict[str, str]:
    return dict(re.findall(r"([a-zA-Z0-9_]+)=([^\s]+)", line))


def run_smoke_combat_case(
    name: str,
    smoke_case: str,
    executable: Path,
    output_dir: Path,
    extra_args: list[str],
    expected_policy_source: str,
    require_rl_model: str | None = None,
    package: Path | None = None,
) -> dict:
    log_path = output_dir / f"{name}.log"
    console_path = output_dir / f"{name}.console.log"
    user_dir = (output_dir / f"{name}_UEUser") if package is not None else None
    telemetry_dir = (user_dir / "Saved/AesirTelemetry/BossEpisodes") if user_dir is not None else None
    started = time.monotonic()
    exit_code, text, markers = run_ue_case(
        executable,
        log_path,
        console_path,
        f"Aesir.Match.Smoke {smoke_case}",
        extra_args,
        package=package,
        user_dir=user_dir,
    )
    end_lines = [line for line in markers if "MATCH_MAIN_SMOKE_COMBAT_END:" in line]
    pass_lines = [line for line in markers if f"MATCH_MAIN_SMOKE_PASS: case={smoke_case}" in line]
    fail_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FAIL:" in line]
    episode_id = extract_kv(end_lines[-1]).get("episode") if end_lines else None
    telemetry = read_episode_telemetry(episode_id, telemetry_dir=telemetry_dir) if episode_id else None

    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and telemetry is not None
        and telemetry["summary"].get("policy_source") == expected_policy_source
        and telemetry["schema_version"] == 4
    )
    if require_rl_model is not None and telemetry is not None:
        passed = (
            passed
            and telemetry["summary"].get("policy_identifier") == require_rl_model
            and telemetry["use_ability_count"] == 0
        )

    result = {
        "name": name,
        "case": smoke_case,
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "markers": markers,
        "episode_id": episode_id,
        "telemetry": telemetry,
        "passed": passed,
    }
    print(f"{name}: {'PASS' if passed else 'FAIL'} episode={episode_id}", flush=True)
    return result


def run_rl_fallback_case(
    executable: Path,
    output_dir: Path,
    serve_url: str,
    expected_model_id: str,
    package: Path | None = None,
) -> dict:
    proxy = FallbackFaultProxy(serve_url, healthy_forwards=3)
    proxy_url = f"http://127.0.0.1:{proxy.server_port}"
    proxy_thread = threading.Thread(target=proxy.serve_forever, daemon=True)
    proxy_thread.start()
    user_dir = (output_dir / "RLFallback_UEUser") if package is not None else None
    telemetry_dir = (user_dir / "Saved/AesirTelemetry/BossEpisodes") if user_dir is not None else None
    started = time.monotonic()
    try:
        log_path = output_dir / "RLFallback.log"
        console_path = output_dir / "RLFallback.console.log"
        exit_code, text, markers = run_ue_case(
            executable,
            log_path,
            console_path,
            "Aesir.Match.Smoke RLFallback",
            ["-AesirBossPolicy=RL", f"-AesirBossServiceUrl={proxy_url}", RL_TIMEOUT_ARG],
            package=package,
            user_dir=user_dir,
        )
    finally:
        proxy.shutdown()
        proxy.server_close()
        proxy_thread.join(timeout=5)

    fallback_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FALLBACK:" in line]
    end_lines = [line for line in markers if "MATCH_MAIN_SMOKE_COMBAT_END:" in line]
    pass_lines = [line for line in markers if "MATCH_MAIN_SMOKE_PASS: case=RLFallback" in line]
    fail_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FAIL:" in line]

    fb_kv = extract_kv(fallback_lines[-1]) if fallback_lines else {}
    initial_ep = fb_kv.get("initial_episode")
    fallback_ep = fb_kv.get("fallback_episode")
    initial_tel = read_episode_telemetry(initial_ep, telemetry_dir=telemetry_dir) if initial_ep else None
    fallback_tel = read_episode_telemetry(fallback_ep, telemetry_dir=telemetry_dir) if fallback_ep else None

    forwarded_ok = [r for r in proxy.records if r.get("mode") == "forwarded" and r.get("status") == 200]
    injected_503 = [r for r in proxy.records if r.get("mode") == "injected_503" and r.get("status") == 503]

    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and len(forwarded_ok) == 3
        and all(r["model_id"] == expected_model_id for r in forwarded_ok)
        and len(injected_503) == 3
        and initial_ep is not None
        and fallback_ep is not None
        and initial_ep != fallback_ep
        and initial_tel is not None
        and initial_tel["summary"].get("policy_source") == "ReinforcementLearning"
        and initial_tel["summary"].get("policy_identifier") == expected_model_id
        and initial_tel["summary"].get("result") == "Aborted"
        and initial_tel["use_ability_count"] == 0
        and fallback_tel is not None
        and fallback_tel["summary"].get("policy_source") == "Fallback"
        and fallback_tel["summary"].get("policy_identifier") == "bt_baseline_v1"
        and fallback_tel["summary"].get("result") == "BossVictory"
    )
    print(f"RLFallback: {'PASS' if passed else 'FAIL'} initial={initial_ep} fallback={fallback_ep}", flush=True)
    return {
        "name": "RLFallback",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "markers": markers,
        "proxy_records": proxy.records,
        "initial_episode": initial_tel,
        "fallback_episode": fallback_tel,
        "passed": passed,
    }


def run_rl_reengage_case(
    executable: Path,
    output_dir: Path,
    package: Path | None = None,
) -> dict:
    mock = ReengageMockServer()
    mock_url = f"http://127.0.0.1:{mock.server_port}"
    mock_thread = threading.Thread(target=mock.serve_forever, daemon=True)
    mock_thread.start()
    user_dir = (output_dir / "RLReengage_UEUser") if package is not None else None
    telemetry_dir = (user_dir / "Saved/AesirTelemetry/BossEpisodes") if user_dir is not None else None
    started = time.monotonic()
    try:
        log_path = output_dir / "RLReengage.log"
        console_path = output_dir / "RLReengage.console.log"
        exit_code, _, markers = run_ue_case(
            executable,
            log_path,
            console_path,
            "Aesir.Match.Smoke RLReengage",
            ["-AesirBossPolicy=RL", f"-AesirBossServiceUrl={mock_url}", RL_TIMEOUT_ARG],
            timeout=150,
            package=package,
            user_dir=user_dir,
        )
    finally:
        mock.shutdown()
        mock.server_close()
        mock_thread.join(timeout=5)

    reengage_lines = [line for line in markers if "MATCH_MAIN_SMOKE_REENGAGE:" in line]
    pass_lines = [line for line in markers if "MATCH_MAIN_SMOKE_PASS: case=RLReengage" in line]
    fail_lines = [line for line in markers if "MATCH_MAIN_SMOKE_FAIL:" in line]
    kv = extract_kv(reengage_lines[-1]) if reengage_lines else {}
    episode_id = kv.get("episode")
    telemetry = (
        read_episode_telemetry(episode_id, telemetry_dir=telemetry_dir, include_decisions=True)
        if episode_id
        else None
    )

    decisions = (telemetry or {}).get("decisions") or []
    far_substituted = [
        d for d in decisions
        if len(d.get("observation") or []) > 2
        and float(d["observation"][2]) * 2000.0 > 900.0
        and d.get("policy_requested_action_id") == 8
        and d.get("action_id") == 4
        and d.get("action_result") == "Accepted"
    ]
    close_preserved = [
        d for d in decisions
        if len(d.get("observation") or []) > 2
        and float(d["observation"][2]) * 2000.0 <= 900.0
        and "policy_requested_action_id" not in d
        and d.get("action_id") == 8
        and d.get("action_result") == "Accepted"
    ]
    initial_dist = float(kv.get("initial_distance", "0"))
    min_dist = float(kv.get("min_distance", "99999"))
    boss_moved = float(kv.get("boss_moved", "0"))
    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and initial_dist > 900.0
        and min_dist < 900.0
        and boss_moved >= 100.0
        and telemetry is not None
        and telemetry["schema_version"] == 4
        and telemetry["use_ability_count"] == 0
        and telemetry["summary"].get("result") == "Aborted"
        and telemetry["summary"].get("policy_source") == "ReinforcementLearning"
        and telemetry["summary"].get("policy_identifier") == "mock_reengage_v1"
        and len(far_substituted) >= 1
        and len(close_preserved) >= 1
    )
    print(
        f"RLReengage: {'PASS' if passed else 'FAIL'} episode={episode_id} "
        f"init_dist={initial_dist:.1f} min_dist={min_dist:.1f} moved={boss_moved:.1f} "
        f"far_sub={len(far_substituted)} close_area={len(close_preserved)}",
        flush=True,
    )
    return {
        "name": "RLReengage",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "markers": markers,
        "episode_id": episode_id,
        "initial_distance_cm": initial_dist,
        "min_distance_cm": min_dist,
        "boss_moved_cm": boss_moved,
        "far_substituted_count": len(far_substituted),
        "close_preserved_count": len(close_preserved),
        "mock_records": mock.records,
        "telemetry": {k: v for k, v in telemetry.items() if k != "decisions"} if telemetry else None,
        "passed": passed,
    }


def run_retry_rl_case(
    executable: Path,
    output_dir: Path,
    serve_url: str,
    expected_model_id: str,
    package: Path | None = None,
) -> dict:
    log_path = output_dir / "RetryRL.log"
    console_path = output_dir / "RetryRL.console.log"
    user_dir = (output_dir / "RetryRL_UEUser") if package is not None else None
    telemetry_dir = (user_dir / "Saved/AesirTelemetry/BossEpisodes") if user_dir is not None else None
    started = time.monotonic()
    exit_code, text, markers = run_ue_case(
        executable,
        log_path,
        console_path,
        "Aesir.Match.RetrySmoke",
        ["-AesirBossPolicy=RL", f"-AesirBossServiceUrl={serve_url}", RL_TIMEOUT_ARG],
        package=package,
        user_dir=user_dir,
    )
    pass_lines = [line for line in markers if "MATCH_RETRY_SMOKE_PASS: retries=2 returned_to_menu=true restarted=true defeats=3 unique_episodes=4" in line]
    fail_lines = [line for line in markers if "MATCH_RETRY_SMOKE_FAIL:" in line]
    episodes = read_retry_episodes(markers, telemetry_dir=telemetry_dir)

    defeated_rounds_ok = all(
        item["telemetry"] is not None
        and item["telemetry"]["summary"].get("policy_source") == "ReinforcementLearning"
        and item["telemetry"]["summary"].get("policy_identifier") == expected_model_id
        and item["telemetry"]["summary"].get("result") == "BossVictory"
        for item in episodes[:3]
    )
    round3_ok = (
        len(episodes) == 4
        and episodes[3]["telemetry"] is not None
        and episodes[3]["telemetry"]["summary"].get("policy_source") == "ReinforcementLearning"
        and episodes[3]["telemetry"]["summary"].get("result") == "Aborted"
    )
    passed = (
        exit_code == 0
        and len(pass_lines) == 1
        and not fail_lines
        and len(episodes) == 4
        and len({e["episode"] for e in episodes}) == 4
        and defeated_rounds_ok
        and round3_ok
    )
    print(f"RetryRL: {'PASS' if passed else 'FAIL'} unique_episodes={len({e['episode'] for e in episodes})}", flush=True)
    return {
        "name": "RetryRL",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "markers": markers,
        "episodes": episodes,
        "passed": passed,
    }


def read_retry_episodes(markers: list[str], telemetry_dir: Path | None = None) -> list[dict]:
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
            "telemetry": read_episode_telemetry(episode_id, telemetry_dir=telemetry_dir) if episode_id else None,
        })
    return episodes


def run_adaptation_case(
    executable: Path,
    output_dir: Path,
    serve_url: str,
    style_models: dict,
    package: Path | None = None,
) -> dict:
    log_path = output_dir / "Adaptation.log"
    user_dir = (output_dir / "Adaptation_UEUser") if package is not None else None
    telemetry_dir = (user_dir / "Saved/AesirTelemetry/BossEpisodes") if user_dir is not None else None
    started = time.monotonic()
    exit_code, _, markers = run_ue_case(
        executable,
        log_path,
        output_dir / "Adaptation.console.log",
        "Aesir.Match.RetrySmoke Adaptation",
        ["-AesirBossPolicy=RL", f"-AesirBossServiceUrl={serve_url}", RL_TIMEOUT_ARG],
        package=package,
        user_dir=user_dir,
    )
    episodes = read_retry_episodes(markers, telemetry_dir=telemetry_dir)
    expected_styles = ("balanced", "aggressive")
    pass_lines = [line for line in markers if "MATCH_RETRY_SMOKE_PASS:" in line and "adaptation=true" in line]
    fail_lines = [line for line in markers if "MATCH_RETRY_SMOKE_FAIL:" in line]
    passed = (
        exit_code == 0 and len(pass_lines) == 1 and not fail_lines
        and len(episodes) == 2 and len({item["episode"] for item in episodes}) == 2
    )
    for item, style in zip(episodes, expected_styles):
        telemetry = item["telemetry"] or {}
        summary = telemetry.get("summary") or {}
        passed = passed and (
            item["style"] == style
            and telemetry.get("schema_version") == 4
            and telemetry.get("use_ability_count") == 0
            and summary.get("policy_source") == "ReinforcementLearning"
            and summary.get("policy_identifier") == style_models[style]["model_id"]
            and summary.get("style_id") == style
            and summary.get("requested_style_id") == style
            and summary.get("result") == "BossVictory"
        )
    if len(episodes) == 2:
        first = (episodes[0]["telemetry"] or {}).get("summary") or {}
        second = (episodes[1]["telemetry"] or {}).get("summary") or {}
        profile = first.get("player_profile") or {}
        passed = passed and (
            first.get("style_selection_reason") == "insufficient_profile"
            and second.get("style_selection_reason") == "guard_pressure"
            and profile.get("result") == "BossVictory"
            and profile.get("sample_count", 0) >= 8
            and profile.get("guard_fraction", 0) >= 0.45
            and profile.get("mean_distance_cm", 0) > 0
        )
    print(f"Adaptation: {'PASS' if passed else 'FAIL'} styles={[item['style'] for item in episodes]}", flush=True)
    return {
        "name": "Adaptation",
        "exit_code": exit_code,
        "duration_wall_seconds": round(time.monotonic() - started, 3),
        "log": str(log_path),
        "markers": markers,
        "episodes": episodes,
        "passed": passed,
    }


def summarize_spar_group(runs: list[dict]) -> dict:
    if not runs:
        return {}
    measured = [r for r in runs if (r.get("telemetry") or {}).get("summary")]
    summaries = [r["telemetry"]["summary"] for r in measured]
    wins = sum(s.get("result") == "BossVictory" for s in summaries)
    total_decisions = sum(int(s.get("decision_count", 0)) for s in summaries)
    total_accepted = sum(int(s.get("accepted_action_count", 0)) for s in summaries)
    total_rejected = sum(int(s.get("rejected_action_count", 0)) for s in summaries)
    action_totals: Counter = Counter()
    decision_telemetry = []
    for run in measured:
        telemetry = run["telemetry"]
        action_totals.update(telemetry["action_counts"])
        if telemetry["decision_rows"] > 0:
            decision_telemetry.append(telemetry)

    def mean_field(rows: list[dict], field: str) -> float | None:
        return round(statistics.mean(float(row.get(field, 0)) for row in rows), 2) if rows else None

    return {
        "episodes": len(runs),
        "episodes_with_telemetry": len(measured),
        "boss_wins": wins,
        "boss_win_rate": round(wins / len(measured), 4) if measured else None,
        "mean_duration_seconds": mean_field(summaries, "duration_seconds"),
        "mean_damage_dealt": mean_field(summaries, "damage_dealt"),
        "mean_damage_received": mean_field(summaries, "damage_received"),
        "mean_player_attacks": mean_field(measured, "player_attacks"),
        "mean_player_guards": mean_field(measured, "player_guards"),
        "mean_player_evades": mean_field(measured, "player_evades"),
        "total_decisions": total_decisions,
        "accepted_rate": round(total_accepted / max(total_decisions, 1), 4),
        "rejected_rate": round(total_rejected / max(total_decisions, 1), 4),
        "mean_policy_eval_ms": round(statistics.mean(t["mean_policy_eval_ms"] for t in decision_telemetry), 3)
        if decision_telemetry else 0.0,
        "max_policy_eval_ms": round(max((t["max_policy_eval_ms"] for t in decision_telemetry), default=0.0), 3),
        "action_counts": dict(sorted(action_totals.items())),
    }


def run_spar_comparison(
    executable: Path,
    output_dir: Path,
    serve_url: str,
    expected_model_id: str,
    seeds: list[int],
    package: Path | None = None,
) -> dict:
    results = {"BT": [], "RL": []}
    for policy_label, policy_flag, extra in (
        ("BT", "BehaviorTree", ["-AesirBossPolicy=BT"]),
        ("RL", "ReinforcementLearning", ["-AesirBossPolicy=RL", f"-AesirBossServiceUrl={serve_url}", RL_TIMEOUT_ARG]),
    ):
        for profile in SPAR_PROFILES:
            for seed in seeds:
                name = f"{policy_label}_{profile}_seed{seed}"
                run = run_smoke_combat_case(
                    name=name,
                    smoke_case=profile,
                    executable=executable,
                    output_dir=output_dir,
                    extra_args=[*extra, f"-AesirSparSeed={seed}"],
                    expected_policy_source=policy_flag,
                    require_rl_model=expected_model_id if policy_label == "RL" else None,
                    package=package,
                )
                spar_lines = [line for line in run["markers"] if "MATCH_MAIN_SMOKE_SPAR_END:" in line]
                if spar_lines:
                    kv = extract_kv(spar_lines[-1])
                    run["player_attacks"] = int(kv.get("player_attacks", "0"))
                    run["player_guards"] = int(kv.get("player_guards", "0"))
                    run["player_evades"] = int(kv.get("player_evades", "0"))
                results[policy_label].append(run)

    return {
        "seeds": seeds,
        "runs": results,
        "summary": {
            "BT": summarize_spar_group(results["BT"]),
            "RL": summarize_spar_group(results["RL"]),
            "by_profile": {
                profile: {
                    "BT": summarize_spar_group([r for r in results["BT"] if r["case"] == profile]),
                    "RL": summarize_spar_group([r for r in results["RL"] if r["case"] == profile]),
                }
                for profile in SPAR_PROFILES
            },
        },
        "passed": all(r["passed"] for r in results["BT"] + results["RL"]),
    }


def git_dirty_assets() -> list[str]:
    proc = subprocess.run(
        ["git", "-C", str(PROJECT_ROOT), "status", "--porcelain"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=20,
        creationflags=PROCESS_FLAGS,
    )
    if proc.returncode != 0:
        return ["git_status_failed"]
    return [line for line in proc.stdout.splitlines() if ".uasset" in line.lower() or ".umap" in line.lower()]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, default=ENGINE_DEFAULT)
    parser.add_argument("--package", type=Path, help="staged Windows Development root containing AesirWarden/Binaries")
    parser.add_argument("--ai-repo", type=Path, default=AI_REPO_DEFAULT)
    parser.add_argument("--ai-python", type=Path, default=None)
    parser.add_argument("--only", choices=("BTCombat", "RLCombat", "RLFallback", "RLReengage", "RetryRL", "Spar", "Adaptation"))
    parser.add_argument("--spar-seeds", default="1001,1002")
    args = parser.parse_args()

    package = args.package.resolve() if args.package else None
    if package is not None:
        executable = package / "AesirWarden/Binaries/Win64/AesirWarden.exe"
        paks = package / "AesirWarden/Content/Paks"
        if not paks.is_dir() or not any(paks.iterdir()):
            parser.error(f"package must contain cooked AesirWarden/Content/Paks: {package}")
    else:
        executable = args.engine.resolve() / "Engine/Binaries/Win64/UnrealEditor.exe"
    ai_repo = args.ai_repo.resolve()
    ai_python = (args.ai_python or (ai_repo / ".venv/Scripts/python.exe")).resolve()
    serve_script = ai_repo / "scripts/rl/boss/serve.py"
    if not executable.is_file():
        parser.error(f"executable must exist: {executable}")

    selected = (args.only,) if args.only else ("RLReengage", "BTCombat", "RLCombat", "RLFallback", "RetryRL", "Spar")
    needs_serve = selected != ("RLReengage",)
    if needs_serve and (not ai_python.is_file() or not serve_script.is_file()):
        parser.error("ai-python and aesir-ai-service/scripts/rl/boss/serve.py must exist")

    seeds = [int(item.strip()) for item in args.spar_seeds.split(",") if item.strip()]
    output_dir = PROJECT_ROOT / "Saved/Verification/BossRLMain" / datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    output_dir.mkdir(parents=True, exist_ok=False)

    dirty_assets_before = git_dirty_assets()
    serve_port = free_loopback_port() if needs_serve else None
    serve_url = f"http://127.0.0.1:{serve_port}" if serve_port is not None else None
    serve_log = output_dir / "serve.log"
    summary: dict[str, object] = {
        "started_utc": utc_now(),
        "package": str(package) if package else None,
        "executable": str(executable),
        "serve_url": serve_url,
        "output_dir": str(output_dir),
        "dirty_assets_before": dirty_assets_before,
        "cases": {},
        "passed": False,
    }

    serve_proc = None
    serve_file = serve_log.open("wb") if needs_serve else None
    try:
        expected_model_id = None
        styles: dict = {}
        if needs_serve:
            serve_proc = subprocess.Popen(
                [str(ai_python), str(serve_script), "--host", "127.0.0.1", "--port", str(serve_port)],
                cwd=ai_repo,
                stdout=serve_file,
                stderr=subprocess.STDOUT,
                creationflags=PROCESS_FLAGS,
            )
            health = wait_for_service(serve_url, serve_proc)
            if health.get("simulation_revision") != "boss-sim-007" or health.get("reward_revision") != "boss-reward-005":
                raise RuntimeError(f"Unexpected service revisions: {health}")
            warmup_status, warmup_resp = http_json(f"{serve_url}/v1/boss/policy/decide", warmup_payload(), timeout=10.0)
            if warmup_status != 200 or not warmup_resp.get("actionable"):
                raise RuntimeError(f"Service warmup failed: status={warmup_status} resp={warmup_resp}")

            expected_model_id = str(health["model_id"])
            summary["service_health"] = health
            summary["warmup_response"] = warmup_resp
            styles = health.get("styles") or {}
            if not args.only and all(style in styles for style in ("balanced", "aggressive", "defensive")):
                selected += ("Adaptation",)

        cases: dict[str, object] = {}
        if "RLReengage" in selected:
            cases["RLReengage"] = run_rl_reengage_case(executable, output_dir, package=package)
        if "BTCombat" in selected:
            cases["BTCombat"] = run_smoke_combat_case(
                "BTCombat", "BTCombat", executable, output_dir, ["-AesirBossPolicy=BT"], "BehaviorTree",
                package=package,
            )
        if "RLCombat" in selected:
            cases["RLCombat"] = run_smoke_combat_case(
                "RLCombat",
                "RLCombat",
                executable,
                output_dir,
                ["-AesirBossPolicy=RL", f"-AesirBossServiceUrl={serve_url}", RL_TIMEOUT_ARG],
                "ReinforcementLearning",
                require_rl_model=expected_model_id,
                package=package,
            )
        if "RLFallback" in selected:
            cases["RLFallback"] = run_rl_fallback_case(
                executable, output_dir, serve_url, expected_model_id, package=package
            )
        if "RetryRL" in selected:
            cases["RetryRL"] = run_retry_rl_case(
                executable, output_dir, serve_url, expected_model_id, package=package
            )
        if "Spar" in selected:
            cases["Spar"] = run_spar_comparison(
                executable, output_dir, serve_url, expected_model_id, seeds, package=package
            )
        if "Adaptation" in selected:
            for style in ("balanced", "aggressive", "defensive"):
                if style not in styles:
                    raise RuntimeError(f"Missing {style} in the style archive: {styles}")
                status, response = http_json(
                    f"{serve_url}/v1/boss/policy/decide", {**warmup_payload(), "style_id": style}, timeout=10.0,
                )
                if (status != 200 or response.get("style_id") != style
                        or response.get("model_id") != styles[style].get("model_id")
                        or not response.get("actionable") or response.get("action_id") == 6):
                    raise RuntimeError(f"{style} warmup failed: status={status} response={response}")
            cases["Adaptation"] = run_adaptation_case(executable, output_dir, serve_url, styles, package=package)

        summary["cases"] = cases
        dirty_assets_after = git_dirty_assets()
        summary["dirty_assets_after"] = dirty_assets_after
        summary["passed"] = (
            bool(cases)
            and all(bool(item["passed"]) for item in cases.values())
            and dirty_assets_after == dirty_assets_before
        )
    finally:
        if serve_proc is not None and serve_proc.poll() is None:
            serve_proc.terminate()
            try:
                serve_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                serve_proc.kill()
                serve_proc.wait()
        if serve_file is not None:
            serve_file.close()
        summary["finished_utc"] = utc_now()
        report_path = output_dir / "summary.json"
        report_path.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"{'PASS' if summary['passed'] else 'FAIL'} {report_path}", flush=True)

    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
