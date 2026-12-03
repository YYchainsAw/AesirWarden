"""Collect a preregistered BT versus bundled boss-sim-007 comparison on Win64."""

from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
from statistics import fmean
import subprocess
import sys
import time
from uuid import UUID


PROJECT_ROOT = Path(__file__).resolve().parents[2]
AI_REPO = Path("D:/YYchainsaw/PycharmProjects/aesir-ai-service")
ENGINE_BUILD = Path("D:/Program Files/Epic/UE_5.9/Engine/Build/Build.version")
PROCESS_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)
PROFILES = ("SparAggressive", "SparBalanced", "SparDefensive")
SCENARIOS = {"stable": ("SparAggressive",) * 3, "changed": ("SparAggressive", "SparDefensive", "SparDefensive")}
MODE_SELECTORS = {"BT": None, "RL_FixedBalanced": "FixedBalanced", "RL_RuleAdaptive": "RuleAdaptive"}
STYLE_REASONS = {
    "insufficient_profile": "balanced", "mixed_profile": "balanced",
    "guard_pressure": "aggressive", "evasive_spacing": "aggressive", "attack_pressure": "defensive",
}
ACTION_NAMES = (
    "LightAttack", "HeavyAttack", "Defend", "Dodge", "Pursue", "Disengage",
    "UseAbility", "GapCloserSkill", "UnblockableAreaSkill",
)
POLICY_SOURCES = ("BehaviorTree", "ReinforcementLearning", "Fallback")
TERMINAL = {"BossVictory", "BossDefeat"}
OFFSCREEN_EXEC_CMDS = (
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
)
NPC_ENV = {"AESIR_NPC_BASE_URL": "http://127.0.0.1:9", "AESIR_NPC_SAVE_ID": "disabled-baseline"}
PERF_FIELDS = ("avg_fps", "avg_frame_ms", "p95_frame_ms", "max_frame_ms")
CRITERIA = (
    "Every planned case completes all natural rounds and its smoke checks with exit code 0.",
    "The executable reports UE 5.9 and paired rounds match the planned opponent profile, seed, and logged initial setup.",
    "Each terminal round has unique matching schema-4 telemetry and combat frame samples.",
    "BT requires BehaviorTree/bt_baseline_v1 with no managed helper launch. RL requires a matching managed helper lifecycle "
    "and the declared bundle model and selector. Fallback fails the intended arm and its telemetry is retained separately.",
    "No helper or identified descendant process may remain after a case.",
    "Win rate, action usage, decision latency and performance are descriptive outcomes.",
)


def parse_seeds(value: str) -> list[int]:
    parts = [part.strip() for part in value.split(",")]
    if any(not re.fullmatch(r"[+-]?[0-9]+", part) for part in parts):
        raise argparse.ArgumentTypeError("seeds must be comma-separated signed 32-bit integers")
    seeds = [int(part) for part in parts]
    ordered = sorted(seeds)
    if ordered[0] < -(2**31) or ordered[-1] + 2 >= 2**31:
        raise argparse.ArgumentTypeError("each seed and its next two round seeds must fit a signed 32-bit integer")
    if any(right - left < 3 for left, right in zip(ordered, ordered[1:])):
        raise argparse.ArgumentTypeError("seeds must be unique and at least three apart")
    return seeds


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_json(path: Path) -> dict:
    value = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(value, dict):
        raise ValueError(f"expected a JSON object in {path}")
    return value


def write_json(path: Path, data: dict) -> None:
    pending = path.with_suffix(".tmp")
    pending.write_text(json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + "\n", encoding="utf-8")
    pending.replace(path)


def command_output(command: list[str], timeout: int = 20) -> str:
    result = subprocess.run(
        command, capture_output=True, text=True, encoding="utf-8", errors="replace",
        timeout=timeout, creationflags=PROCESS_FLAGS,
    )
    if result.returncode:
        raise RuntimeError(f"{command[0]} exited {result.returncode}: {result.stderr.strip()}")
    return result.stdout.strip()


def powershell(script: str) -> str:
    return command_output([
        "powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
        "$ErrorActionPreference='Stop'; [Console]::OutputEncoding=[Text.Encoding]::UTF8; " + script,
    ])


def git_state(path: Path) -> dict:
    if not path.is_dir():
        return {"path": str(path), "present": False, "commit": None, "dirty": None}
    git = ["git", "--no-optional-locks", "-C", str(path)]
    status = command_output([*git, "status", "--porcelain=v1", "--untracked-files=all"])
    return {"path": str(path), "present": True, "commit": command_output([*git, "rev-parse", "HEAD"]),
            "dirty": bool(status), "status": status.splitlines()}


def environment(package: Path) -> dict:
    host = json.loads(powershell(
        "$cpu=Get-CimInstance Win32_Processor; $pc=Get-CimInstance Win32_ComputerSystem; "
        "@{cpu=@($cpu | ForEach-Object {$_.Name.Trim()}); ram_bytes=[uint64]$pc.TotalPhysicalMemory} "
        "| ConvertTo-Json -Compress"
    ))
    versions = (package / "Engine/Build/Build.version", ENGINE_BUILD)
    version_file = next((path for path in versions if path.is_file()), None)
    host.update({
        "os": platform.platform(), "os_version": platform.version(), "machine": platform.machine(),
        "logical_cpus": os.cpu_count(), "python_version": platform.python_version(), "ue_version": "5.9",
        "ue_build_metadata": read_json(version_file) if version_file else None,
        "ue_build_metadata_source": str(version_file) if version_file else None,
    })
    return host


def package_info(package: Path) -> dict:
    bin_dir = package / "AesirWarden/Binaries/Win64"
    paths = {
        "game": bin_dir / "AesirWarden.exe",
        "helper": bin_dir / "BossPolicy/aesir-boss-policy.exe",
        "manifest": bin_dir / "BossPolicy/release-manifest.json",
    }
    for path in paths.values():
        if not path.is_file():
            raise ValueError(f"required staged package file is missing: {path}")
    manifest = read_json(paths["manifest"])
    if manifest.get("format") != "aesir-boss-windows-onedir-v1":
        raise ValueError("the package must include the managed Windows release manifest")
    models = manifest["styles"]
    if not isinstance(models, dict) or set(models) != {"balanced", "aggressive", "defensive"}:
        raise ValueError("the staged bundle must include all three frozen styles")
    bundle_identity = ("model_id", "model_sha256", "release_id")
    for style, model in models.items():
        if (model["simulation_revision"], model["reward_revision"], model["schema_version"],
                model["observation_dimension"], model["action_count"]) != ("boss-sim-007", "boss-reward-005", 4, 26, 9):
            raise ValueError(f"{style} model does not match the frozen boss-sim-007 contract")
        if (not all(isinstance(model[key], str) and model[key].strip() for key in bundle_identity)
                or not re.fullmatch(r"[0-9a-fA-F]{64}", model["model_sha256"])):
            raise ValueError(f"{style} model identity is incomplete")
    if (len({model["model_id"] for model in models.values()}) != len(models)
            or any(manifest["model"][key] != models["balanced"][key] for key in bundle_identity)):
        raise ValueError("the staged bundle has conflicting model identities")
    return {
        "artifacts": {name: {"path": str(path), "sha256": sha256(path)} for name, path in paths.items()},
        "model_sha256": manifest["model"]["model_sha256"],
        "source_commit": manifest.get("source_commit"), "styles": models,
        "simulation_revision": "boss-sim-007", "reward_revision": "boss-reward-005",
    }


def planned_case(executable: str, output: Path, kind: str, scenario: str,
                 profiles: tuple[str, ...], seed: int, mode: str) -> dict:
    folder = output / f"{kind}-{scenario}-{seed}-{mode}"
    log = folder / "Unreal.log"
    user_dir = folder / "UEUser"
    rounds = [{"round": index, "profile": profile, "opponent_seed": seed + index}
              for index, profile in enumerate(profiles)]
    if kind == "single":
        smoke = f"Aesir.Match.Smoke {profiles[0]}"
        seed_arg = f"-AesirSparSeed={seed}"
    else:
        smoke = "Aesir.Match.RetrySmoke SparSequence"
        sequence = ",".join(f"{item['profile']}:{item['opponent_seed']}" for item in rounds)
        seed_arg = f"-AesirSparSequence={sequence}"
    command = [
        executable, "/Game/Main", "-unattended", "-nop4", "-nosound", "-NoSplash", "-RenderOffscreen",
        "-windowed", "-ForceRes", "-ResX=1280", "-ResY=720", f"-UserDir={user_dir}", f"-AbsLog={log}",
        f"-ExecCmds={','.join((*OFFSCREEN_EXEC_CMDS, smoke))}", seed_arg,
    ]
    selector = MODE_SELECTORS[mode]
    if selector is None:
        command += ["-AesirBossPolicy=BT"]
    else:
        command += ["-AesirBossPolicy=RL", "-AesirBossManaged", "-AesirBossRequestTimeout=0.75",
                    f"-AesirBossStyleSelection={selector}"]
    return {
        "id": folder.name, "kind": kind, "scenario": scenario, "seed": seed, "mode": mode, "rounds": rounds,
        "argv": command, "watchdog_seconds": 450 if kind == "single" else 1050,
        "output": str(folder), "user_dir": str(user_dir), "log": str(log), "console_log": str(folder / "console.log"),
    }


def build_matrix(executable: str, output: Path, seeds: list[int]) -> list[dict]:
    matrix = []
    for seed in seeds:
        matrix.extend(planned_case(executable, output, "single", profile, (profile,), seed, mode)
                      for profile in PROFILES for mode in ("BT", "RL_FixedBalanced"))
        matrix.extend(planned_case(executable, output, "retry", name, profiles, seed, mode)
                      for name, profiles in SCENARIOS.items() for mode in MODE_SELECTORS)
    return matrix


def related_processes(roots: set[int]) -> list[dict]:
    snapshot = json.loads(powershell(
        "ConvertTo-Json -Compress -InputObject @(Get-CimInstance Win32_Process | "
        "Select-Object Name,ProcessId,ParentProcessId)"
    ))
    pids = roots | {row["ProcessId"] for row in snapshot if row["Name"].lower() == "aesir-boss-policy.exe"}
    while True:
        related = pids | {row["ProcessId"] for row in snapshot if row["ParentProcessId"] in pids}
        if related == pids:
            return sorted((row for row in snapshot if row["ProcessId"] in related), key=lambda row: row["ProcessId"])
        pids = related


def wait_for_processes(roots: set[int]) -> list[dict]:
    deadline = time.monotonic() + 8
    remaining = related_processes(roots)
    while remaining and time.monotonic() < deadline:
        time.sleep(0.25)
        remaining = related_processes(roots)
    return remaining


def fields(line: str) -> dict[str, str]:
    return dict(re.findall(r"\b(\w+)=([^\s]*)", line))


def selected(lines: list[str], marker: str) -> list[str]:
    return [line.split(f"{marker}:", 1)[1].strip() for line in lines if f"{marker}:" in line]


def one(rows: list, name: str):
    if len(rows) != 1:
        raise ValueError(f"expected one {name}, got {len(rows)}")
    return rows[0]


def number(value) -> float:
    result = float(value)
    if not math.isfinite(result) or result < 0:
        raise ValueError(f"invalid nonnegative measurement {value!r}")
    return result


def rounded(value: float | None) -> float | None:
    return round(value, 4) if value is not None else None


def optional_mean(values) -> float | None:
    samples = [value for value in values if value is not None]
    return rounded(fmean(samples)) if samples else None


def read_episode(path: Path) -> dict:
    raw = read_json(path)
    summary, decisions = raw["episode"], raw["decisions"]
    episode_id, source = summary["episode_id"], summary["policy_source"]
    if (str(UUID(episode_id)) != episode_id or path.stem != episode_id
            or raw["observation_schema_version"] != 4 or source not in POLICY_SOURCES):
        raise ValueError("wrong episode identifier, telemetry schema or policy source")
    counts = [summary[key] for key in ("decision_count", "accepted_action_count", "rejected_action_count")]
    total, accepted, rejected = counts
    if (any(type(count) is not int or count < 0 for count in counts) or not isinstance(decisions, list)
            or total != len(decisions) or total != accepted + rejected):
        raise ValueError("inconsistent telemetry decision counts")
    actions, times = Counter(), []
    for decision in decisions:
        action = decision["action_id"]
        if (decision["policy_source"] != source or type(action) is not int or not 0 <= action < len(ACTION_NAMES)):
            raise ValueError("decision action or source does not match episode telemetry")
        actions[ACTION_NAMES[action]] += 1
        if source == "ReinforcementLearning":
            times.append(number(decision["policy_evaluation_milliseconds"]))
    return {
        "id": episode_id, "source": source, "model_id": summary["policy_identifier"], "result": summary["result"],
        "style_id": summary["style_id"], "requested_style_id": summary["requested_style_id"],
        "style_selection_reason": summary["style_selection_reason"], "duration_s": number(summary["duration_seconds"]),
        "decisions": total, "accepted": accepted, "rejected": rejected, "accepted_ratio": accepted / total if total else None,
        "damage_dealt": number(summary["damage_dealt"]), "damage_received": number(summary["damage_received"]),
        "use_ability_total": actions["UseAbility"], "action_distribution": dict(sorted(actions.items())),
        "policy_eval_samples": len(times), "policy_eval_ms_sum": sum(times),
        "mean_policy_eval_ms": optional_mean(times), "max_policy_eval_ms": rounded(max(times, default=None)),
        "file": str(path), "sha256": sha256(path),
    }


def performance(row: dict) -> dict:
    metrics = {key: number(row[key]) for key in PERF_FIELDS}
    count = int(row["frames"])
    if count <= 0 or min(metrics.values()) <= 0 or max(metrics["avg_frame_ms"], metrics["p95_frame_ms"]) > metrics["max_frame_ms"]:
        raise ValueError("missing or inconsistent combat frame samples")
    return {"frames": count, **metrics}


def setup(line: str) -> dict:
    positions = re.search(r"\bplayer=(.*?) boss=(.*?) distance=", line)
    values = fields(line)
    player_hp, boss_hp, distance = [number(values[key]) for key in ("player_hp", "boss_hp", "distance")]
    if not positions or (player_hp, boss_hp) != (150.0, 500.0) or distance <= 0:
        raise ValueError("expected fresh 150/500 HP and valid spar placement")
    return {"player": positions[1], "boss": positions[2], "player_hp": player_hp, "boss_hp": boss_hp, "distance": distance}


def validate_style(episode: dict, mode: str, index: int, models: dict) -> None:
    requested, actual, reason = (episode[key] for key in ("requested_style_id", "style_id", "style_selection_reason"))
    if (requested not in models or actual != requested or episode["model_id"] != models[requested]["model_id"]):
        raise ValueError("RL episode does not identify the requested frozen model")
    if mode == "RL_FixedBalanced" and (requested, reason) != ("balanced", "fixed_balanced"):
        raise ValueError("expected the fixed balanced selector")
    if mode == "RL_RuleAdaptive" and (STYLE_REASONS.get(reason) != requested
                                       or (index == 0 and reason != "insufficient_profile")):
        raise ValueError("expected a valid rule-adaptive style and reason")


def classify(mode: str, round_index: int, terminal: dict, initial: dict | None, models: dict) -> str:
    source = terminal["source"]
    if source == "Fallback":
        if (mode == "BT" or terminal["model_id"] != "bt_baseline_v1" or initial is None
                or initial["result"] != "Aborted" or initial["source"] != "ReinforcementLearning"
                or terminal["id"] == initial["id"]):
            raise ValueError("fallback lacks an independent aborted RL segment")
        return "fallback"
    if initial is None or terminal["id"] != initial["id"]:
        raise ValueError("the terminal episode does not match the encounter start")
    if mode == "BT":
        if source != "BehaviorTree" or terminal["model_id"] != "bt_baseline_v1":
            raise ValueError("the BT arm did not use the authored behavior tree")
        return "bt"
    if source != "ReinforcementLearning":
        raise ValueError("the RL arm did not use reinforcement learning")
    validate_style(terminal, mode, round_index, models)
    return "pure_rl"


def same(values: dict, expected: dict, label: str) -> None:
    if any(values.get(key) != value for key, value in expected.items()):
        raise ValueError(f"{label} does not match expected fields {expected}")


def parse_single(lines: list[str], planned: dict, episodes: dict, models: dict, row: dict) -> None:
    case = planned["scenario"]
    start = fields(one(selected(lines, "MATCH_MAIN_SMOKE_ENCOUNTER"), "single encounter"))
    result = fields(one(selected(lines, "MATCH_MAIN_SMOKE_SPAR_END"), "single spar end"))
    end = fields(one(selected(lines, "MATCH_MAIN_SMOKE_PASS"), "single smoke pass"))
    raw_setup = one(selected(lines, "MATCH_MAIN_SMOKE_COMBAT_SETUP"), "single setup")
    row.update(setup=setup(raw_setup), marker=result, episode=result["episode"], initial_episode=start["episode"])
    terminal = episodes[row["episode"]]
    expected_result = {"Defeat": "BossVictory", "Victory": "BossDefeat"}[result["match_result"]]
    same(start, {"case": case}, "encounter")
    same(end, {"case": case, "episode": row["episode"]}, "pass marker")
    same(fields(raw_setup), {"case": case, "test_placement": "true"}, "initial setup")
    same(terminal, {"result": expected_result}, "telemetry")
    same(result, {
        "case": case, "policy_id": terminal["model_id"], "policy_source": str(POLICY_SOURCES.index(terminal["source"])),
        "decisions": str(terminal["decisions"]), "accepted": str(terminal["accepted"]), "rejected": str(terminal["rejected"]),
    }, "spar end marker")
    row["classification"] = classify(planned["mode"], 0, terminal, episodes.get(row["initial_episode"]), models)
    row["status"] = "terminal"
    perf = fields(one(selected(lines, "MATCH_MAIN_SMOKE_PERF"), "single frame metrics"))
    same(perf, {"case": case}, "frame marker")
    row["performance"] = performance(perf)


def parse_retry_round(markers: dict, planned: dict, episodes: dict, models: dict, row: dict) -> None:
    index = row["round"]
    raw_setup = one(markers["MATCH_SPAR_SEQUENCE_SETUP"][index], "retry setup")
    row["setup"] = setup(raw_setup)
    expected = {"profile": row["profile"], "seed": str(row["opponent_seed"])}
    same(fields(raw_setup), expected, "retry setup")
    start = fields(one(markers["MATCH_SPAR_SEQUENCE_START"][index], "retry encounter"))
    row["initial_episode"] = start["episode"]
    result = fields(one(markers["MATCH_SPAR_SEQUENCE_ROUND"][index], "retry result"))
    row.update(marker=result, episode=result["episode"])
    same(result, {**expected, "initial_episode": row["initial_episode"]}, "retry round")
    terminal = episodes[row["episode"]]
    same(terminal, {
        "result": result["result"], "source": result["policy_source"], "model_id": result["policy"],
        "style_id": "" if result["style"] == "none" else result["style"],
        "requested_style_id": "" if result["requested_style"] == "none" else result["requested_style"],
        "style_selection_reason": "" if result["reason"] == "none" else result["reason"],
    }, "retry telemetry")
    status = result["status"]
    if status == "censored" and terminal["result"] == "Timeout":
        row["status"] = "censored"
        raise ValueError("combat time limit reached")
    if status != "terminal" or terminal["result"] not in TERMINAL:
        raise ValueError("retry did not reach a natural terminal result")
    episode_marker = fields(one(markers["MATCH_RETRY_SMOKE_EPISODE"][index], "retry episode"))
    same(episode_marker, {"episode": row["episode"], "policy": terminal["model_id"], "style": terminal["style_id"]},
         "retry episode marker")
    row["classification"] = classify(planned["mode"], index, terminal, episodes.get(row["initial_episode"]), models)
    row["status"] = "terminal"
    row["performance"] = performance(fields(one(markers["MATCH_RETRY_SMOKE_PERF"][index], "retry frame metrics")))


def parse_retry(lines: list[str], planned: dict, episodes: dict, models: dict,
                rounds: list[dict], failures: list[str]) -> None:
    starts = [fields(line) for line in selected(lines, "MATCH_SPAR_SEQUENCE_BEGIN")]
    if starts != [{"planned": str(len(rounds)), "round_limit_seconds": "180"}]:
        failures.append("missing or inconsistent retry sequence start")
    markers = {}
    for name in ("MATCH_SPAR_SEQUENCE_SETUP", "MATCH_SPAR_SEQUENCE_START", "MATCH_SPAR_SEQUENCE_ROUND",
                 "MATCH_RETRY_SMOKE_EPISODE", "MATCH_RETRY_SMOKE_PERF"):
        by_round = {index: [] for index in range(len(rounds))}
        for line in selected(lines, name):
            try:
                by_round[int(fields(line)["round"])].append(line)
            except (KeyError, ValueError):
                failures.append(f"invalid round index in {name}: {line}")
        markers[name] = by_round
    for row in rounds:
        try:
            index = row["round"]
            if markers["MATCH_SPAR_SEQUENCE_SETUP"][index] or markers["MATCH_SPAR_SEQUENCE_ROUND"][index]:
                row["status"] = "incomplete"
                parse_retry_round(markers, planned, episodes, models, row)
        except (KeyError, ValueError, TypeError) as exc:
            failures.append(f"round {row['round']}: {exc}")
    end = fields(one(selected(lines, "MATCH_SPAR_SEQUENCE_END"), "retry sequence end"))
    same(end, {"status": "complete", "attempted": str(len(rounds)), "terminal": str(len(rounds))}, "retry sequence end")


def process_evidence(lines: list[str], mode: str, models: dict, failures: list[str]) -> dict:
    lifecycle = {event: selected(lines, f"Boss process {event}") for event in ("started", "ready", "stopping", "unavailable")}
    try:
        if mode == "BT":
            if any(lifecycle.values()):
                raise ValueError("unexpected helper lifecycle in BT arm")
        else:
            started = fields(one(lifecycle["started"], "managed helper start"))
            ready = fields(one(lifecycle["ready"], "managed helper readiness"))
            stopped = fields(one(lifecycle["stopping"], "managed helper stop"))
            master = models["balanced"]
            same(ready, {"pid": started["pid"], "release": master["release_id"], "model": master["model_id"]}, "helper readiness")
            same(stopped, {"owned_pid": started["pid"]}, "helper stop")
            if ready["sha256"].lower() != master["model_sha256"].lower() or lifecycle["unavailable"]:
                raise ValueError("managed helper reported an unavailable or mismatched release")
    except (KeyError, ValueError) as exc:
        failures.append(f"managed helper: {exc}")
    return lifecycle


def read_case(planned: dict, models: dict, failures: list[str]) -> dict:
    log_path = Path(planned["log"])
    lines = log_path.read_text(encoding="utf-8-sig", errors="replace").splitlines() if log_path.is_file() else []
    failures.extend(selected(lines, "MATCH_MAIN_SMOKE_FAIL") + selected(lines, "MATCH_RETRY_SMOKE_FAIL"))
    versions = selected([line for line in lines if "LogInit: Engine Version:" in line], "Engine Version")
    ue_version = versions[0] if len(versions) == 1 else None
    if not ue_version or not re.match(r"^5\.9(?:[.-]|$)", ue_version):
        failures.append("expected a packaged Unreal Engine 5.9 log")
    telemetry_dir = Path(planned["user_dir"]) / "Saved/AesirTelemetry/BossEpisodes"
    episodes = {}
    for path in sorted(telemetry_dir.glob("*.json")):
        try:
            episode = read_episode(path)
            episodes[episode["id"]] = episode
        except (OSError, KeyError, ValueError, TypeError) as exc:
            failures.append(f"telemetry {path.name}: {exc}")
    rounds = [{**item, "status": "unattempted"} for item in planned["rounds"]]
    try:
        if planned["kind"] == "single":
            rounds[0]["status"] = "incomplete"
            parse_single(lines, planned, episodes, models, rounds[0])
        else:
            parse_retry(lines, planned, episodes, models, rounds, failures)
    except (KeyError, ValueError, TypeError) as exc:
        failures.append(str(exc))
    linked = {row[key] for row in rounds for key in ("episode", "initial_episode") if key in row}
    if episodes.keys() - linked:
        failures.append("unmatched telemetry: " + ", ".join(sorted(episodes.keys() - linked)))
    terminal_counts = Counter(row["episode"] for row in rounds if row["status"] == "terminal")
    if len(terminal_counts) != len(rounds):
        failures.append("the case did not produce one unique terminal episode per planned round")
    for row in rounds:
        if terminal_counts[row.get("episode")] > 1:
            row["status"] = "invalid"
            row.pop("classification", None)
    if any(item["source"] == "Fallback" for item in episodes.values()) or selected(lines, "Boss RL policy unavailable; activating BT fallback"):
        failures.append("the intended policy fell back to BT")
    lifecycle = process_evidence(lines, planned["mode"], models, failures)
    return {
        "rounds": rounds, "raw_episodes": list(episodes.values()), "ue_version": ue_version,
        "log_sha256": sha256(log_path) if log_path.is_file() else None, "helper_lifecycle": lifecycle,
    }


def run_case(planned: dict, package: Path, models: dict, env: dict) -> dict:
    failures = []
    code, interrupted, pid = None, False, None
    started_utc, started_at = utc_now(), time.monotonic()
    Path(planned["output"]).mkdir()
    try:
        with Path(planned["console_log"]).open("wb") as console:
            with subprocess.Popen(
                planned["argv"], cwd=package, env=env, stdout=console, stderr=subprocess.STDOUT,
                creationflags=PROCESS_FLAGS,
            ) as game:
                pid = game.pid
                try:
                    code = game.wait(timeout=planned["watchdog_seconds"])
                except (subprocess.TimeoutExpired, KeyboardInterrupt):
                    game.kill()
                    raise
        if code:
            failures.append(f"game exited with code {code}")
    except subprocess.TimeoutExpired:
        failures.append("game process exceeded the outer watchdog")
    except OSError as exc:
        failures.append(f"game process: {exc}")
    except KeyboardInterrupt:
        interrupted = True
        failures.append("collector interrupted")
    try:
        evidence = read_case(planned, models, failures)
    except OSError as exc:
        failures.append(f"cannot read run output: {exc}")
        evidence = {"rounds": [], "raw_episodes": [], "helper_lifecycle": {}}
    started = evidence["helper_lifecycle"].get("started", [])
    owned = [int(value) for line in started if (value := fields(line).get("pid", "")).isdigit()]
    remaining = None
    try:
        remaining = wait_for_processes(({pid} if pid is not None else set()) | set(owned))
        if remaining:
            failures.append(f"helper or descendant processes remain after shutdown: {remaining}")
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as exc:
        failures.append(f"process cleanup check: {exc}")
    helpers = sorted(row["ProcessId"] for row in remaining or [] if row["Name"].lower() == "aesir-boss-policy.exe")
    return {
        **planned, **evidence, "started_utc": started_utc, "finished_utc": utc_now(),
        "wall_seconds": rounded(time.monotonic() - started_at), "exit_code": code, "game_pid": pid,
        "interrupted": interrupted, "owned_helper_pids": owned, "processes_after": remaining,
        "helper_pids_after": helpers if remaining is not None else None,
        "owned_helper_pids_after": sorted(set(owned) & set(helpers)), "failures": failures, "passed": code == 0 and not failures,
    }


def metrics(episodes: list[dict], frame_samples: list[dict]) -> dict:
    actions = Counter()
    for episode in episodes:
        actions.update(episode["action_distribution"])
    evaluations = sum(episode["policy_eval_samples"] for episode in episodes)
    return {
        "boss_victories": sum(episode["result"] == "BossVictory" for episode in episodes),
        "boss_defeats": sum(episode["result"] == "BossDefeat" for episode in episodes),
        **{f"avg_{key}": optional_mean(episode[key] for episode in episodes) for key in (
            "duration_s", "decisions", "accepted_ratio", "damage_dealt", "damage_received",
        )},
        "use_ability_total": actions["UseAbility"], "action_distribution": dict(sorted(actions.items())),
        "mean_policy_eval_ms": rounded(sum(episode["policy_eval_ms_sum"] for episode in episodes) / evaluations)
        if evaluations else None,
        "max_policy_eval_ms": max((episode["max_policy_eval_ms"] for episode in episodes
                                    if episode["max_policy_eval_ms"] is not None), default=None),
        "avg_fps": optional_mean(frame["avg_fps"] for frame in frame_samples),
        "avg_frame_ms": optional_mean(frame["avg_frame_ms"] for frame in frame_samples),
        "p95_frame_ms": optional_mean(frame["p95_frame_ms"] for frame in frame_samples),
        "max_frame_ms": max((frame["max_frame_ms"] for frame in frame_samples), default=None),
        "styles_selected": dict(sorted(Counter(episode["style_id"] for episode in episodes if episode["style_id"]).items())),
    }


def summarize(runs: list[dict], planned: int) -> dict:
    primary, primary_frames, fallback, fallback_frames = [], [], [], []
    episode_counts = Counter()
    aborted_rl, wrong_policy = 0, 0
    for run in runs:
        by_id = {episode["id"]: episode for episode in run["raw_episodes"]}
        episode_counts.update(episode["source"] for episode in by_id.values())
        fallback.extend(episode for episode in by_id.values() if episode["source"] == "Fallback")
        wrong_policy += sum(episode["source"] == "BehaviorTree" for episode in by_id.values()) if run["mode"] != "BT" else 0
        aborted_rl += sum(episode["source"] == "ReinforcementLearning" and episode["result"] == "Aborted"
                          for episode in by_id.values())
        for row in run["rounds"]:
            if row.get("classification") in ("bt", "pure_rl"):
                primary.append(by_id[row["episode"]])
                if "performance" in row:
                    primary_frames.append(row["performance"])
            elif row.get("classification") == "fallback" and "performance" in row:
                fallback_frames.append(row["performance"])
    return {
        "planned_runs": planned, "completed_runs": len(runs),
        "episodes": sum(episode_counts.values()), "primary_episodes": len(primary),
        "pure_rl_episodes": sum(episode["source"] == "ReinforcementLearning" for episode in primary),
        "fallback_episodes": len(fallback), "aborted_rl_episodes": aborted_rl, "wrong_policy_episodes": wrong_policy,
        "round_statuses": dict(sorted(Counter(row["status"] for run in runs for row in run["rounds"]).items())),
        **metrics(primary, primary_frames), "fallback_metrics": metrics(fallback, fallback_frames),
        "passed": len(runs) == planned and all(run["passed"] for run in runs),
    }


def aggregate(matrix: list[dict], runs: list[dict]) -> dict:
    planned_groups = {}
    finished = {run["id"]: run for run in runs}
    for case in matrix:
        key = (case["kind"], case["scenario"], case["mode"])
        planned_groups.setdefault(key, []).append(case["id"])
    groups = {"single": {}, "retry": {}}
    for (kind, scenario, mode), run_ids in planned_groups.items():
        groups[kind].setdefault(scenario, {})[mode] = summarize(
            [finished[run_id] for run_id in run_ids if run_id in finished], len(run_ids),
        )
    return groups


def pair_rounds(matrix: list[dict], runs: list[dict]) -> list[dict]:
    finished = {run["id"]: run for run in runs}
    pairs = {}
    for case in matrix:
        run = finished.get(case["id"], {})
        rounds = {row["round"]: row for row in run.get("rounds", [])}
        episodes = {row["id"]: row for row in run.get("raw_episodes", [])}
        for spec in case["rounds"]:
            index = spec["round"]
            key = (case["kind"], case["scenario"], case["seed"], index)
            pair = pairs.setdefault(key, {"kind": key[0], "scenario": key[1], "seed": key[2], **spec, "modes": {}})
            row = rounds.get(index, {})
            episode = episodes.get(row.get("episode"), {})
            pair["modes"][case["mode"]] = {
                "run_id": case["id"], "status": row.get("status", "unattempted"), "setup": row.get("setup"),
                "classification": row.get("classification"), "result": episode.get("result"),
                "style_id": episode.get("style_id"), "style_selection_reason": episode.get("style_selection_reason"),
                "duration_s": episode.get("duration_s"), "performance": row.get("performance"),
            }
    for pair in pairs.values():
        values = list(pair["modes"].values())
        first = values[0]["setup"]
        pair["setup_matches"] = first is not None and all(row["setup"] == first for row in values)
        pair["passed"] = pair["setup_matches"] and all(
            row["status"] == "terminal" and row["classification"] == ("bt" if mode == "BT" else "pure_rl")
            and row["performance"] is not None
            for mode, row in pair["modes"].items()
        )
    return list(pairs.values())


def report_text(manifest: dict, summary: dict) -> str:
    host = manifest["environment"]
    version = ", ".join(sorted({run["ue_version"] for run in summary["runs"] if run.get("ue_version")}))
    lines = [
        "# D0 打包版 Boss 策略对照",
        "",
        f"采集{'通过' if summary['passed'] else '未通过'}。执行 {len(summary['runs'])}/{len(manifest['matrix'])} 组，"
        f"有效配对回合 {sum(pair['passed'] for pair in summary['paired_rounds'])}/{len(summary['paired_rounds'])}。",
        "",
        "## 运行环境与留档",
        "",
        f"- UE {version or host['ue_version'] + '（预登记）'}，{host['os']}，"
        f"{', '.join(host['cpu'])}，逻辑核心 {host['logical_cpus']}，内存 {host['ram_bytes'] / 2**30:.1f} GiB。",
        "- 场景为 /Game/Main，离屏窗口 1280×720，帧率上限 60。逐组启动参数和判定标准见 [预登记清单](manifest.json)。",
        f"- 配对基准种子为 {', '.join(map(str, manifest['seeds']))}，每个三回合序列使用基准种子及后续两个整数。",
    ]
    for name, repo in manifest["repositories"].items():
        state = ("有改动" if repo["dirty"] else "干净") if repo["present"] else "本机目录缺席"
        lines.append(f"- {name} 源码 {repo['commit'] or '未记录'}，{state}。")
    for name, artifact in manifest["artifacts"].items():
        lines.append(f"- {name} SHA-256 为 {artifact['sha256']}。")
    lines.append(f"- Bundled model 来源提交为 {manifest['source_commit'] or '未记录'}。")
    for style, model in manifest["styles"].items():
        lines.append(f"- {style} 模型 {model['model_id']} 的 SHA-256 为 {model['model_sha256']}。")

    def cell(value) -> str:
        return "—" if value is None else f"{value:.2f}" if isinstance(value, float) else str(value)

    for kind, title in (("single", "单局对照"), ("retry", "跨 Retry 对照")):
        lines.extend([
            "", f"## {title}", "",
            "| 对手／序列 | 策略 | 执行组／计划组 | 有效局 | Boss 胜／负 | 时长 s | 决策 | 接受比例 | "
            "造成／承受伤害 | 纯 RL／回退 |",
            "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
        ])
        for scenario, modes in summary["aggregate"][kind].items():
            for mode, row in modes.items():
                stats = [scenario, mode, f"{row['completed_runs']}/{row['planned_runs']}", row["primary_episodes"],
                         f"{row['boss_victories']}/{row['boss_defeats']}", row["avg_duration_s"], row["avg_decisions"],
                         row["avg_accepted_ratio"], f"{cell(row['avg_damage_dealt'])}/{cell(row['avg_damage_received'])}",
                         f"{row['pure_rl_episodes']}/{row['fallback_episodes']}"]
                lines.append("| " + " | ".join(map(cell, stats)) + " |")

    lines.extend([
        "", "## 动作、风格、延迟与帧率", "",
        "| 对手／序列 | 策略 | 动作计数 | 风格计数 | UseAbility | 决策延迟均值／最大 ms | "
        "FPS | 帧耗时均值／P95／最大 ms | 回退局 Boss 胜／负 |",
        "| --- | --- | --- | --- | ---: | ---: | ---: | ---: | ---: |",
    ])
    for groups in summary["aggregate"].values():
        for scenario, modes in groups.items():
            for mode, row in modes.items():
                actions = ", ".join(f"{key}={value}" for key, value in row["action_distribution"].items()) or "—"
                styles = ", ".join(f"{key}={value}" for key, value in row["styles_selected"].items()) or "—"
                delay = "/".join(cell(row[key]) for key in ("mean_policy_eval_ms", "max_policy_eval_ms"))
                frame = "/".join(cell(row[key]) for key in ("avg_frame_ms", "p95_frame_ms", "max_frame_ms"))
                fallback = row["fallback_metrics"]
                lines.append(
                    f"| {scenario} | {mode} | {actions} | {styles} | {row['use_ability_total']} | {delay} | "
                    f"{cell(row['avg_fps'])} | {frame} | {fallback['boss_victories']}/{fallback['boss_defeats']} |"
                )
    adaptive_runs = [run for run in summary["runs"] if run["mode"] == "RL_RuleAdaptive"]
    if adaptive_runs:
        lines.extend(["", "### 自适应风格路径", ""])
    for run in adaptive_runs:
        episodes = {episode["id"]: episode for episode in run["raw_episodes"]}
        styles = []
        for row in run["rounds"]:
            episode = episodes.get(row.get("episode"), {})
            style = episode.get("style_id") or episode.get("source") or "未取得"
            reason = episode.get("style_selection_reason")
            styles.append(f"{style}（{reason}）" if reason else style)
        lines.append(f"- {run['scenario']} / {run['seed']} 的选型路径为 {' → '.join(styles) or '未取得'}。")
    lines.extend([
        "", "## 口径和限制", "",
        "- stable 始终使用 SparAggressive。changed 从 SparAggressive 转为连续两局 SparDefensive。",
        "- 主表按自然终局统计。RL 的主表仅含来源、风格与模型核验通过的纯 RL 局。回退接管段单独计数，"
        "中止的 RL 段、策略不符和超时证据保存在 [原始结果](summary.json)。",
        "- 策略延迟取 UE 侧已记录的 RL 决策请求往返时间。BT 无此项测量。FPS 和帧耗时均值按回合等权汇总。"
        "表中 P95 为各回合 P95 的均值，最大值取各回合最大值。动作计数涵盖执行器接受和拒绝的请求。",
        "- 采集通过取决于对局、遥测、配对起始条件和进程证据是否齐全。胜负和完成时间用于描述观察结果。",
        "- 结果仅描述这批脚本对手、种子、打包构建和测试机器。重试回合共享历史画像，"
        "小样本结果不足以推断统计显著性或 RL 的普遍优势。",
    ])
    if summary["errors"] or any(run["failures"] for run in summary["runs"]):
        lines.extend(["", "## 未通过项", ""])
        lines.extend(f"- {error}" for error in summary["errors"])
        for run in summary["runs"]:
            if run["failures"]:
                lines.append(f"- {run['id']} · {'，'.join(run['failures'])}")
    return "\n".join(lines) + "\n"


def update_summary(summary: dict, matrix: list[dict]) -> None:
    runs = summary["runs"]
    completed = {run["id"] for run in runs}
    summary["unrun_cases"] = [case["id"] for case in matrix if case["id"] not in completed]
    summary["aggregate"] = aggregate(matrix, runs)
    summary["paired_rounds"] = pair_rounds(matrix, runs)
    summary["passed"] = (
        not summary["errors"] and not summary["unrun_cases"]
        and all(run["passed"] for run in runs)
        and all(pair["passed"] for pair in summary["paired_rounds"])
    )


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", required=True, type=Path, help="staged Windows Development package root")
    parser.add_argument("--seeds", type=parse_seeds, default="101,104", help="comma-separated paired base seeds")
    parser.add_argument("--output", type=Path, help="empty or new output directory (default: Saved/Verification/D0Comparison/<UTC>)")
    cli = list(sys.argv[1:] if argv is None else argv)
    for index in range(len(cli) - 2, -1, -1):
        if cli[index] == "--seeds" and re.match(r"-[0-9]", cli[index + 1]):
            cli[index:index + 2] = [f"--seeds={cli[index + 1]}"]
    args = parser.parse_args(cli)
    package = args.package.resolve()
    timestamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    output = (args.output or PROJECT_ROOT / "Saved/Verification/D0Comparison" / timestamp).resolve()
    try:
        bundle = package_info(package)
        host = environment(package)
        repos = {"AesirWarden": git_state(PROJECT_ROOT), "aesir-ai-service": git_state(AI_REPO)}
        output.mkdir(parents=True, exist_ok=True)
        if any(output.iterdir()):
            raise ValueError(f"output directory is not empty: {output}")
    except (OSError, KeyError, ValueError, TypeError, RuntimeError, subprocess.TimeoutExpired) as exc:
        parser.error(str(exc))
    matrix = build_matrix(bundle["artifacts"]["game"]["path"], output, args.seeds)
    manifest = {
        "registered_utc": utc_now(), "package": str(package), "cwd": str(package),
        "environment": host, "repositories": repos, **bundle,
        "render": {"width": 1280, "height": 720, "mode": "RenderOffscreen", "exec_cmds": list(OFFSCREEN_EXEC_CMDS)},
        "environment_overrides": NPC_ENV, "environment_removed": ["AESIR_NPC_BEARER_TOKEN"],
        "planned_runs": {"single_match": sum(case["kind"] == "single" for case in matrix),
                         "cross_retry": sum(case["kind"] == "retry" for case in matrix)},
        "seeds": args.seeds, "criteria": list(CRITERIA), "matrix": matrix,
    }
    manifest_path = output / "manifest.json"
    try:
        with manifest_path.open("x", encoding="utf-8") as stream:
            json.dump(manifest, stream, indent=2, ensure_ascii=False, allow_nan=False)
            stream.write("\n")
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print(f"Preregistered {len(matrix)} cases in {manifest_path}", flush=True)

    env = os.environ.copy()
    env.update(NPC_ENV)
    env.pop("AESIR_NPC_BEARER_TOKEN", None)
    summary_path = output / "summary.json"
    summary = {"manifest": str(manifest_path), "manifest_sha256": sha256(manifest_path),
               "model_sha256": bundle["model_sha256"], "started_utc": utc_now(), "runs": [], "errors": []}
    interrupted = False
    try:
        preexisting = related_processes(set())
        summary["preexisting_helper_processes"] = preexisting
        if preexisting:
            raise RuntimeError(f"helper processes already running before the experiment: {preexisting}")
        for case in matrix:
            print(f"Running {case['id']}", flush=True)
            run = run_case(case, package, bundle["styles"], env)
            run.update(summarize([run], 1))
            summary["runs"].append(run)
            update_summary(summary, matrix)
            write_json(summary_path, summary)
            print(f"{'PASS' if run['passed'] else 'FAIL'} {case['id']}", flush=True)
            if run["interrupted"]:
                interrupted = True
                break
            if run["processes_after"] != []:
                raise RuntimeError(f"process cleanup could not be established after {case['id']}")
    except KeyboardInterrupt:
        interrupted = True
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as exc:
        summary["errors"].append(str(exc))
    finally:
        if interrupted:
            summary["errors"].append("collector interrupted")
        summary["finished_utc"] = utc_now()
        update_summary(summary, matrix)
        write_json(summary_path, summary)
        (output / "comparison_report.md").write_text(report_text(manifest, summary), encoding="utf-8")
        print(f"{'PASS' if summary['passed'] else 'FAIL'} {summary_path}", flush=True)
    return 130 if interrupted else 0 if summary["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
