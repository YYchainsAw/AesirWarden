"""Compare fixed, random and adaptive Boss styles in paired UE /Game/Main retries."""

from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
from hashlib import file_digest
import json
import math
import os
from pathlib import Path
import re
from statistics import fmean
import subprocess
from uuid import UUID

from verify_boss_rl_main import (
    ACTION_NAMES,
    AI_REPO_DEFAULT,
    OFFSCREEN_EXEC_CMDS,
    PROCESS_FLAGS,
    PROJECT_ROOT,
    RL_TIMEOUT_ARG,
    extract_kv,
    free_loopback_port,
    git_dirty_assets,
    http_json,
    utc_now,
    wait_for_service,
    warmup_payload,
)


ENGINE_DEFAULT = Path("D:/Program Files/Epic/UE_5.9")
MODES = ("FixedBalanced", "RandomStyle", "RuleAdaptive")
STYLES = ("balanced", "aggressive", "defensive")
SCENARIO_SETS = {
    2: {
        "stable": ("SparAggressive", "SparAggressive"),
        "changed": ("SparAggressive", "SparDefensive"),
    },
    3: {
        "stable": ("SparAggressive", "SparAggressive", "SparAggressive"),
        "changed": ("SparAggressive", "SparDefensive", "SparDefensive"),
    },
}
SCENARIOS = SCENARIO_SETS[3]
ROUND_TIMEOUT_SECONDS = 180
TERMINAL_RESULTS = {"BossVictory", "BossDefeat"}
RULE_REASONS = {
    "insufficient_profile": "balanced",
    "mixed_profile": "balanced",
    "guard_pressure": "aggressive",
    "evasive_spacing": "aggressive",
    "attack_pressure": "defensive",
}


def parse_seeds(text: str) -> list[int]:
    try:
        seeds = [int(value.strip()) for value in text.split(",")]
    except ValueError as exc:
        raise argparse.ArgumentTypeError("use comma-separated integer seeds") from exc
    if not seeds or len(set(seeds)) != len(seeds) or any(not -2**31 <= seed < 2**31 for seed in seeds):
        raise argparse.ArgumentTypeError("use non-empty distinct signed 32-bit seeds")
    return seeds


def validate_seed_ranges(seeds: list[int], rounds: int) -> None:
    covered: set[int] = set()
    for seed in seeds:
        if seed + rounds - 1 >= 2**31:
            raise ValueError(f"seed {seed} exceeds signed 32-bit range over {rounds} rounds")
        block = set(range(seed, seed + rounds))
        overlap = sorted(covered & block)
        if overlap:
            raise ValueError(f"seed blocks overlap at {overlap} for rounds={rounds}; use stride >= {rounds}")
        covered |= block


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def warmup_archive(url: str, health: dict) -> dict[str, dict]:
    if (health.get("schema_version") != 4 or health.get("observation_dimension") != 26
            or health.get("simulation_revision") != "boss-sim-007"
            or health.get("reward_revision") != "boss-reward-005"):
        raise ValueError("frozen service does not match the schema/simulation/reward contract")
    archive = health.get("styles") or {}
    responses = {}
    for style in STYLES:
        metadata = archive.get(style) or {}
        if not metadata.get("loaded") or not all(metadata.get(key) for key in ("model_id", "model_sha256", "release_id")):
            raise ValueError(f"frozen service has no loaded and identified {style} model")
        status, response = http_json(f"{url}/v1/boss/policy/decide", {
            **warmup_payload(), "request_id": f"verify-styles-warmup-{style}", "style_id": style,
        }, timeout=10.0)
        action = response.get("action_id")
        if (status != 200 or response.get("style_id") != style or response.get("actionable") is not True
                or type(action) is not int or action not in ACTION_NAMES or action == 6
                or any(response.get(key) != metadata[key] for key in ("model_id", "model_sha256", "release_id"))):
            raise ValueError(f"unexpected {style} warmup response: {status} {response}")
        responses[style] = response
    if len({response["model_id"] for response in responses.values()}) != len(STYLES):
        raise ValueError("the style archive must contain three distinct model IDs")
    return responses


def read_telemetry(directory: Path, episode_id: str) -> dict:
    if str(UUID(episode_id)) != episode_id.lower():
        raise ValueError("episode ID must be a hyphenated UUID")
    path = directory / f"{episode_id}.json"
    def reject_nonfinite(value: str) -> None:
        raise ValueError(f"invalid non-finite JSON number: {value}")

    raw = json.loads(path.read_text(encoding="utf-8-sig"), parse_constant=reject_nonfinite)
    summary = raw["episode"]
    decisions = raw["decisions"]
    if raw.get("observation_schema_version") != 4 or summary.get("episode_id") != episode_id:
        raise ValueError("wrong telemetry schema or episode ID")
    if not isinstance(decisions, list) or any(not isinstance(decision, dict) for decision in decisions):
        raise ValueError("invalid telemetry decision records")
    actions: Counter = Counter()
    substituted = 0
    for row in decisions:
        action_id = row.get("action_id")
        if type(action_id) is not int or action_id not in ACTION_NAMES or action_id == 6:
            raise ValueError("unknown or masked action appeared in decision telemetry")
        actions[ACTION_NAMES[action_id]] += 1
        if row.get("policy_requested_action_id") is not None:
            substituted += 1
    if any(not math.isfinite(summary[key]) or summary[key] < 0 for key in (
        "duration_seconds", "damage_dealt", "damage_received", "accepted_action_count", "rejected_action_count",
    )):
        raise ValueError("invalid combat metrics in episode telemetry")
    return {
        "file": str(path), "sha256": sha256(path), "summary": summary,
        "action_counts": dict(actions), "substituted_action_count": substituted,
    }


def validate_round(marker: dict, mode: str, index: int, profiles: tuple[str, ...], seed: int,
                   archive: dict, telemetry_dir: Path) -> dict:
    if index >= len(profiles) or (marker["profile"], int(marker["seed"])) != (profiles[index], seed + index):
        raise ValueError("round/profile/seed does not match the pairing plan")
    status, result = marker["status"], marker["result"]
    if not ((status == "terminal" and result in TERMINAL_RESULTS) or (status == "censored" and result == "Timeout")):
        raise ValueError("round marker contains no valid natural result or explicit timeout")
    duration = float(marker["duration_seconds"])
    if not math.isfinite(duration) or duration <= 0:
        raise ValueError("round marker contains an invalid duration")
    requested, reason = marker["requested_style"], marker["reason"]
    if (requested not in STYLES
            or (mode == "FixedBalanced" and (requested, reason) != ("balanced", "fixed_balanced"))
            or (mode == "RandomStyle" and reason != "random_style")
            or (mode == "RuleAdaptive" and (RULE_REASONS.get(reason) != requested
                                           or (index == 0 and reason != "insufficient_profile")))):
        raise ValueError("unexpected requested style/reason for the selector mode")

    telemetry = read_telemetry(telemetry_dir, marker["episode"])
    summary = telemetry["summary"]
    source = marker["policy_source"]
    actual_style = "" if marker["style"] == "none" else marker["style"]
    if (summary["result"] != result or summary["policy_source"] != source
            or summary["policy_identifier"] != marker["policy"] or summary["style_id"] != actual_style
            or summary["requested_style_id"] != requested or summary["style_selection_reason"] != reason):
        raise ValueError("round marker and episode telemetry disagree")
    if status == "terminal":
        profile = summary["player_profile"]
        samples = profile["sample_count"]
        if (profile["result"] != result or type(samples) is not int or samples < 0
                or any(not math.isfinite(profile[key]) or profile[key] < 0 for key in (
                    "duration_seconds", "attack_rate", "guard_fraction", "evade_rate", "mean_distance_cm",
                )) or profile["guard_fraction"] > 1):
            raise ValueError("invalid or mismatched settled player profile")

    initial = None
    if source == "Fallback":
        if marker["policy"] != "bt_baseline_v1" or actual_style or marker["episode"] == marker["initial_episode"]:
            raise ValueError("fallback lacks a distinct BT segment")
        initial = read_telemetry(telemetry_dir, marker["initial_episode"])
        initial_summary = initial["summary"]
        if (initial_summary["result"] != "Aborted" or initial_summary["policy_source"] != "ReinforcementLearning"
                or initial_summary["requested_style_id"] != requested):
            raise ValueError("fallback initial segment is not the aborted requested RL episode")
    elif (source != "ReinforcementLearning" or actual_style != requested
          or marker["policy"] != archive[requested]["model_id"] or marker["episode"] != marker["initial_episode"]):
        raise ValueError("round did not use its requested frozen style identity")

    counts = {key: int(marker[key]) for key in ("player_attacks", "player_guards", "player_evades")}
    if min(counts.values()) < 0:
        raise ValueError("player action counts cannot be negative")
    return {
        "status": status, "result": result, "duration_seconds": duration, "fallback": source == "Fallback",
        "style_id": actual_style or None, "requested_style_id": requested, "selection_reason": reason,
        "substituted_action_count": telemetry["substituted_action_count"],
        "player_actions": counts, "telemetry": telemetry, "initial_rl_telemetry": initial,
    }


def parse_vector(value: str) -> tuple[float, float, float]:
    if value == "V(0)":
        return 0.0, 0.0, 0.0
    if not value.startswith("V(") or not value.endswith(")"):
        raise ValueError("invalid compact position vector")
    values = dict(item.split("=") for item in value[2:-1].split(", "))
    coordinates = tuple(float(values.get(axis, 0)) for axis in "XYZ")
    if not values or values.keys() - {"X", "Y", "Z"} or not all(map(math.isfinite, coordinates)):
        raise ValueError("invalid compact position vector")
    return coordinates


def parse_setup(line: str, profiles: tuple[str, ...], seed: int) -> tuple[int, dict]:
    fields = extract_kv(line)
    index = int(fields["round"])
    placement = re.search(r" player=(.*?) boss=(.*?) distance=", line)
    if placement is None or not 0 <= index < len(profiles):
        raise ValueError("invalid spar setup round or position")
    player, boss = map(parse_vector, placement.groups())
    actual_distance = math.dist(player[:2], boss[:2])
    distance, player_hp, boss_hp = map(float, (fields["distance"], fields["player_hp"], fields["boss_hp"]))
    if (fields["profile"] != profiles[index] or int(fields["seed"]) != seed + index
            or not (0 < distance < math.inf and 0 < actual_distance < math.inf)
            or (player_hp, boss_hp) != (150.0, 500.0)):
        raise ValueError("spar setup did not match the planned profile, seed, combat placement, and fresh health")
    return index, {"profile": fields["profile"], "seed": int(fields["seed"]), "distance": distance,
                   "player_hp": player_hp, "boss_hp": boss_hp, "player": player, "boss": boss,
                   "actual_flat_distance_cm": actual_distance}


def parse_session(text: str, *, mode: str, profiles: tuple[str, ...], seed: int,
                  archive: dict, telemetry_dir: Path) -> dict:
    markers = [line for line in text.splitlines() if "MATCH_SPAR_SEQUENCE_" in line
               or "MATCH_RETRY_SMOKE_FAIL:" in line or "MATCH_RETRY_SMOKE_TRAVEL:" in line]
    failures = [line for line in markers if "MATCH_RETRY_SMOKE_FAIL:" in line]
    starts = [extract_kv(line) for line in markers if "MATCH_SPAR_SEQUENCE_START:" in line]
    starts_by_round = {fields.get("round"): fields.get("episode") for fields in starts}
    begins = [extract_kv(line) for line in markers if "MATCH_SPAR_SEQUENCE_BEGIN:" in line]
    if begins != [{"planned": str(len(profiles)), "round_limit_seconds": str(ROUND_TIMEOUT_SECONDS)}]:
        failures.append("missing or inconsistent sequence begin marker")
    setups = {}
    for line in markers:
        if "MATCH_SPAR_SEQUENCE_SETUP:" not in line:
            continue
        try:
            index, setup = parse_setup(line, profiles, seed)
            if index in setups:
                raise ValueError("duplicate round setup marker")
            setups[index] = setup
        except (KeyError, ValueError) as exc:
            failures.append(f"round setup: {exc}")
    end_markers = [extract_kv(line) for line in markers if "MATCH_SPAR_SEQUENCE_END:" in line]
    rows = [{"round": index, "profile": profile, "opponent_seed": seed + index, "setup": setups.get(index),
             "status": "missing_result" if str(index) in starts_by_round else "unattempted"}
            for index, profile in enumerate(profiles)]
    round_markers = [extract_kv(line) for line in markers if "MATCH_SPAR_SEQUENCE_ROUND:" in line]
    episode_ids = set()
    for expected_index, marker in enumerate(round_markers):
        try:
            index = int(marker["round"])
            if index != expected_index or not 0 <= index < len(rows) or marker["episode"] in episode_ids:
                raise ValueError("duplicated or out-of-order round/episode markers")
            episode_ids.add(marker["episode"])
            rows[index]["marker"] = marker
            try:
                setup = rows[index]["setup"]
                if not setup or starts_by_round.get(str(index)) != marker["initial_episode"]:
                    raise ValueError("round setup/start markers do not support the reported matchup and initial episode")
                rows[index].update(validate_round(marker, mode, index, profiles, seed, archive, telemetry_dir))
            except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
                rows[index]["status"] = "invalid_evidence"
                failures.append(f"round {index}: {exc}")
        except (ValueError, KeyError) as exc:
            failures.append(str(exc))

    end = end_markers[0] if len(end_markers) == 1 else {}
    reported_statuses = [marker.get("status") for marker in round_markers]
    terminal_count = reported_statuses.count("terminal")
    expected_end = "complete" if reported_statuses == ["terminal"] * len(rows) else "censored"
    if (set(setups) != set(range(len(round_markers))) or len(starts) != len(round_markers)
            or set(starts_by_round) != {str(index) for index in range(len(round_markers))}
            or len(set(starts_by_round.values())) != len(starts)):
        failures.append("round setup/start marker counts or initial episode IDs are inconsistent")
    retries = [extract_kv(line) for line in markers if "MATCH_RETRY_SMOKE_TRAVEL:" in line]
    if retries != [{"round": str(index), "action": "retry"} for index in range(max(0, len(round_markers) - 1))]:
        failures.append("rounds were not linked by the expected Retry actions")
    if (end.get("status") != expected_end or end.get("attempted") != str(len(round_markers))
            or end.get("terminal") != str(terminal_count)
            or any(row["status"] == "missing_result" for row in rows)
            or (expected_end == "censored" and reported_statuses != ["terminal"] * terminal_count + ["censored"])):
        failures.append("missing or inconsistent sequence end marker")
    return {"rounds": rows, "markers": markers, "reported_end": end, "failures": failures}


def summarize(sessions: list[dict]) -> dict:
    summary = {}
    for mode in MODES:
        mode_sessions = [session for session in sessions if session["mode"] == mode]
        rows = [row for session in mode_sessions for row in session["rounds"]]
        rl_terminal = [row for row in rows if row["status"] == "terminal" and not row["fallback"]]
        wins = sum(row["result"] == "BossVictory" for row in rl_terminal)
        actions: Counter = Counter()
        for row in rl_terminal:
            actions.update(row["telemetry"]["action_counts"])
        rl_metrics = [row["telemetry"]["summary"] for row in rl_terminal]
        accepted = sum(stats["accepted_action_count"] for stats in rl_metrics)
        rejected = sum(stats["rejected_action_count"] for stats in rl_metrics)
        censored = sum(row["status"] == "censored" for row in rows)
        unattempted_timeout = sum(
            sum(row["status"] == "unattempted" for row in session["rounds"])
            for session in mode_sessions
            if any(row["status"] == "censored" for row in session["rounds"])
        )
        substituted_total = sum(row.get("substituted_action_count", 0) for row in rows)
        round_indices = sorted({row["round"] for row in rows})
        by_round = {}
        for idx in round_indices:
            round_rows = [row for row in rows if row["round"] == idx]
            by_round[str(idx)] = {
                "round_status_counts": dict(Counter(row["status"] for row in round_rows)),
                "natural_results": dict(Counter(row["result"] for row in round_rows if row["status"] == "terminal")),
                "requested_style_counts": dict(Counter(
                    row["requested_style_id"] for row in round_rows if "requested_style_id" in row
                )),
                "selection_reason_counts": dict(Counter(
                    row["selection_reason"] for row in round_rows if "selection_reason" in row
                )),
                "rl_substituted_action_count": sum(row.get("substituted_action_count", 0) for row in round_rows),
            }
        summary[mode] = {
            "planned_rounds": len(rows), "round_status_counts": dict(Counter(row["status"] for row in rows)),
            "censored_rounds": censored,
            "unattempted_due_to_timeout_rounds": unattempted_timeout,
            "natural_results": dict(Counter(row["result"] for row in rows if row["status"] == "terminal")),
            "fallback_rounds": sum(row.get("fallback", False) for row in rows),
            "requested_style_counts": dict(Counter(row["requested_style_id"] for row in rows if "requested_style_id" in row)),
            "rl_natural_rounds": len(rl_terminal), "rl_boss_wins": wins,
            "rl_boss_win_rate_among_natural_rounds": wins / len(rl_terminal) if rl_terminal else None,
            "rl_natural_mean_metrics": {key: fmean(stats[key] for stats in rl_metrics) for key in (
                "duration_seconds", "damage_dealt", "damage_received",
            )} if rl_terminal else None,
            "rl_natural_rejection_rate": rejected / (accepted + rejected) if accepted + rejected else None,
            "rl_substituted_action_count": substituted_total,
            "rl_natural_action_counts": dict(sorted(actions.items())),
            "by_round": by_round,
        }
    return summary


def compare_pairs(sessions: list[dict]) -> list[dict]:
    keyed: dict[tuple, dict] = {}
    for session in sessions:
        for row in session["rounds"]:
            key = (session["scenario"], session["seed"], row["round"])
            keyed.setdefault(key, {})[session["mode"]] = row
    pairs = []
    for (scenario, seed, index), modes in keyed.items():
        setups = [row["setup"] for row in modes.values() if row["setup"]]
        starts_match = setups.count(setups[0]) == len(setups) if len(setups) > 1 else None
        pairs.append({
            "scenario": scenario, "seed": seed, "round": index, "available_setups_match": starts_match,
            "all_modes_natural_rl": len(setups) == len(MODES) and starts_match and all(
                mode in modes and modes[mode]["status"] == "terminal" and not modes[mode]["fallback"] for mode in MODES
            ),
            "modes": {mode: {"status": row["status"], "result": row.get("result"), "fallback": row.get("fallback"),
                             "style_id": row.get("style_id")} for mode, row in modes.items()},
        })
    return pairs


def run_session(*, executable: Path, package: Path | None, output: Path, url: str,
                scenario: str, profiles: tuple[str, ...], seed: int, mode: str, archive: dict) -> dict:
    output.mkdir()
    log = output / "Unreal.log"
    console = output / "console.log"
    user_dir = output / "UEUser"
    start = utc_now()
    selector_seed = seed ^ 0x5A17C0DE
    command = [str(executable)]
    if package is None:
        command += [str(PROJECT_ROOT / "AesirWarden.uproject"), "-game", "-NoLiveCoding"]
    pairs = ",".join(f"{profile}:{seed + index}" for index, profile in enumerate(profiles))
    command += [
        "/Game/Main", "-unattended", "-nop4", "-nosound", "-NoSplash", "-RenderOffscreen", "-windowed",
        "-ForceRes", "-ResX=1280", "-ResY=720", f"-AbsLog={log}", f"-UserDir={user_dir}",
        f"-ExecCmds={OFFSCREEN_EXEC_CMDS},Aesir.Match.RetrySmoke SparSequence", "-AesirBossPolicy=RL",
        f"-AesirBossServiceUrl={url}", RL_TIMEOUT_ARG, f"-AesirSparSequence={pairs}",
        f"-AesirBossStyleSelection={mode}", f"-AesirBossStyleSeed={selector_seed}",
    ]
    env = os.environ.copy()
    env.update(AESIR_NPC_BASE_URL="http://127.0.0.1:9", AESIR_NPC_SAVE_ID="disabled-baseline")
    env.pop("AESIR_NPC_BEARER_TOKEN", None)
    exit_code, error = None, None
    try:
        with console.open("wb") as stream:
            exit_code = subprocess.run(command, cwd=package or PROJECT_ROOT, env=env, stdout=stream,
                                       stderr=subprocess.STDOUT, creationflags=PROCESS_FLAGS,
                                       timeout=120 + len(profiles) * (ROUND_TIMEOUT_SECONDS + 30)).returncode
    except subprocess.TimeoutExpired:
        error = "UE process reached the outer watchdog; this is not a per-round censor marker"
    except OSError as exc:
        error = str(exc)

    body = log.read_text(encoding="utf-8-sig", errors="replace") if log.is_file() else ""
    evidence = parse_session(body, mode=mode, profiles=profiles, seed=seed, archive=archive,
                             telemetry_dir=user_dir / "Saved/AesirTelemetry/BossEpisodes")
    return {
        "scenario": scenario, "seed": seed, "selector_seed": selector_seed, "mode": mode,
        "started_utc": start, "finished_utc": utc_now(),
        "command": command, "exit_code": exit_code, "process_error": error, "log": str(log),
        "log_sha256": sha256(log) if log.is_file() else None, "console_log": str(console),
        "passed": exit_code == 0 and not evidence["failures"], **evidence,
    }


def write_report(path: Path, report: dict) -> None:
    provisional = path.with_suffix(".tmp")
    provisional.write_text(json.dumps(report, indent=2, ensure_ascii=False, allow_nan=False) + "\n", encoding="utf-8")
    provisional.replace(path)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, default=ENGINE_DEFAULT, help="UE 5.9 engine root for standalone editor runs")
    parser.add_argument("--package", type=Path, help="staged Windows Development root containing AesirWarden/Binaries")
    parser.add_argument("--ai-repo", type=Path, default=AI_REPO_DEFAULT)
    parser.add_argument("--ai-python", type=Path)
    parser.add_argument("--seeds", type=parse_seeds, default="1101", help="paired session seeds, comma-separated")
    parser.add_argument("--rounds", type=int, choices=(2, 3), default=3, help="planned consecutive rounds per session")
    parser.add_argument("--scenario", choices=("both", *SCENARIOS), default="both")
    parser.add_argument("--out", type=Path, help="new output directory")
    args = parser.parse_args(argv)
    try:
        validate_seed_ranges(args.seeds, args.rounds)
    except ValueError as exc:
        parser.error(str(exc))

    scenarios_map = SCENARIO_SETS[args.rounds]
    package = args.package.resolve() if args.package else None
    if package:
        executable = package / "AesirWarden/Binaries/Win64/AesirWarden.exe"
        paks = package / "AesirWarden/Content/Paks"
        if not paks.is_dir() or not any(paks.iterdir()):
            parser.error(f"package must contain cooked AesirWarden/Content/Paks: {package}")
    else:
        executable = args.engine.resolve() / "Engine/Binaries/Win64/UnrealEditor.exe"
    ai_repo = args.ai_repo.resolve()
    ai_python = (args.ai_python or ai_repo / ".venv/Scripts/python.exe").resolve()
    serve = ai_repo / "scripts/rl/boss/serve.py"
    for path in (executable, ai_python, serve):
        if not path.is_file():
            parser.error(f"required file is missing: {path}")
    output = (args.out or PROJECT_ROOT / "Saved/Verification/BossRLStyles" /
              datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")).resolve()
    try:
        output.mkdir(parents=True, exist_ok=False)
    except FileExistsError:
        parser.error(f"output already exists: {output}")

    scenarios = tuple(scenarios_map) if args.scenario == "both" else (args.scenario,)
    plan = [(scenario, seed, mode) for seed in args.seeds for scenario in scenarios for mode in MODES]
    before = git_dirty_assets()
    report_path = output / "summary.json"
    port = free_loopback_port()
    url = f"http://127.0.0.1:{port}"
    service_command = [str(ai_python), str(serve), "--host", "127.0.0.1", "--port", str(port)]
    report = {
        "scope": "UE 5.9 /Game/Main controlled natural combat with cross-Retry style selection",
        "limitations": ["Scripted player behavior and small paired pilot; descriptive outcomes.",
                        "Timeout stops natural Retry; remaining planned rounds are unattempted.",
                        "Natural outcomes after BT takeover are tracked separately from RL-only win rates."],
        "started_utc": utc_now(), "package": str(package) if package else None,
        "executable": str(executable), "executable_sha256": sha256(executable),
        "service_command": service_command, "dirty_assets_before": before,
        "rounds_per_session": args.rounds,
        "scenarios": {name: scenarios_map[name] for name in scenarios}, "seeds": args.seeds,
        "round_timeout_seconds": ROUND_TIMEOUT_SECONDS, "planned_sessions": plan, "sessions": [], "passed": False,
    }
    print(f"Evidence {report_path}", flush=True)
    write_report(report_path, report)
    try:
        with (output / "serve.log").open("wb") as service_log:
            service = subprocess.Popen(service_command, cwd=ai_repo, stdout=service_log, stderr=subprocess.STDOUT,
                                       creationflags=PROCESS_FLAGS)
            try:
                health = wait_for_service(url, service, timeout=90)
                report["service_health"] = health
                report["warmup"] = warmup_archive(url, health)
                for scenario, seed, mode in plan:
                    print(f"Running {scenario} seed={seed} mode={mode}", flush=True)
                    session = run_session(executable=executable, package=package, url=url,
                                          output=output / f"{scenario}-{seed}-{mode}",
                                          scenario=scenario, profiles=scenarios_map[scenario],
                                          seed=seed, mode=mode, archive=health["styles"])
                    report["sessions"].append(session)
                    write_report(report_path, report)
                    statuses = ", ".join(row["status"] for row in session["rounds"])
                    print(f"{scenario} seed={seed} mode={mode}: {statuses}", flush=True)
            finally:
                if service.poll() is None:
                    service.terminate()
                    try:
                        service.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        service.kill()
                        service.wait()
    except (OSError, ValueError, RuntimeError) as exc:
        report["error"] = str(exc)
    finally:
        sessions = report["sessions"]
        report["finished_utc"] = utc_now()
        report["dirty_assets_after"] = git_dirty_assets()
        completed = {(session["scenario"], session["seed"], session["mode"]) for session in sessions}
        report["unrun_sessions"] = [session for session in plan if session not in completed]
        report["overall"] = summarize(sessions)
        report["by_scenario"] = {scenario: summarize([s for s in sessions if s["scenario"] == scenario])
                                 for scenario in scenarios}
        report["paired_rounds"] = compare_pairs(sessions)
        report["passed"] = (len(sessions) == len(plan) and all(session["passed"] for session in sessions)
                            and all(pair["available_setups_match"] is not False for pair in report["paired_rounds"])
                            and report["dirty_assets_after"] == before and "git_status_failed" not in before)
        write_report(report_path, report)
        print(f"{'PASS' if report['passed'] else 'FAIL'} {report_path}", flush=True)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
