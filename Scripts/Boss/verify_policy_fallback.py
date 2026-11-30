"""Run UE Boss policy regressions against disposable loopback fault fixtures.

Uses only the Python standard library. Reports contract/fallback verification;
it does not validate a trained model, real combat or a cooked Windows package.
Request bodies, observations, request IDs and credentials are never recorded.
"""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import threading
import time
from urllib.parse import urlsplit


SCENARIOS = (
    "missing_action", "invalid_action", "mixed_errors", "invalid_json",
    "schema_mismatch", "http_failure", "disconnect", "timeout",
)
CALLBACK_CASES = (
    "MissingActionsFallback", "InvalidActionsFallback", "MixedFailuresFallback",
    "ValidActionClearsFailures", "StateLockedClearsFailures", "MalformedEnvelopeRejected",
    "CancelledAndUnrelatedResponsesIgnored", "FallbackRemainsUntilEpisodeEnd",
)
PROJECT_ROOT = Path(__file__).resolve().parents[2]
PROCESS_FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0)


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


class PolicyFixture(ThreadingHTTPServer):
    # server_close waits for the last delayed response before saving metadata.
    daemon_threads = False

    def __init__(self):
        super().__init__(("127.0.0.1", 0), PolicyHandler)
        self.lock = threading.Lock()
        self.counts: Counter = Counter()
        self.requests: list[dict] = []

    def next_request(self, scenario: str) -> int:
        with self.lock:
            self.counts[scenario] += 1
            return self.counts[scenario]

    def record(self, result: dict) -> None:
        with self.lock:
            self.requests.append(result)

    def handle_error(self, request, client_address) -> None:
        # The fixture deliberately causes disconnects; never dump request data.
        pass


class PolicyHandler(BaseHTTPRequestHandler):
    server: PolicyFixture
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args) -> None:
        pass

    def respond(self, status: int, data: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
        self.close_connection = True

    def do_POST(self) -> None:
        path = urlsplit(self.path).path.split("/")
        if (len(path) != 6 or path[1] not in SCENARIOS
                or path[2:] != ["v1", "boss", "policy", "decide"]):
            self.respond(404, b'{}')
            return
        scenario = path[1]
        ordinal = self.server.next_request(scenario)
        started = time.monotonic()
        result = {"scenario": scenario, "ordinal": ordinal,
                  "http_result": "invalid_request"}
        self.connection.settimeout(5)
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 1024 * 1024:
                self.respond(400, b'{}')
                return
            request = json.loads(self.rfile.read(length))
            if not isinstance(request, dict):
                self.respond(400, b'{}')
                return
            sequence = request.get("sequence")
            if isinstance(sequence, int) and not isinstance(sequence, bool):
                result["sequence"] = sequence
            response = {
                "protocol_version": request.get("protocol_version"),
                "request_id": request.get("request_id"),
                "schema_version": request.get("schema_version"),
                "sequence": sequence,
                "model_id": "boss-policy-contract-fixture",
                "reason": "policy_action",
                "inference_milliseconds": 0,
                "actionable": True,
                "action_id": 0,
            }
            fault = scenario
            if scenario == "mixed_errors":
                fault = ("missing_action", "invalid_action", "invalid_json")[(ordinal - 1) % 3]
            result["fault"] = fault
            if fault == "disconnect":
                result["http_result"] = "disconnected"
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                self.connection.close()
                return
            if fault == "timeout":
                time.sleep(0.5)
            if fault == "http_failure":
                result["http_result"] = 503
                self.respond(503, b'{}')
                return
            if fault == "missing_action":
                response.pop("action_id")
            elif fault == "invalid_action":
                response["action_id"] = 9
            elif fault == "schema_mismatch":
                response["schema_version"] = request["schema_version"] + 1
            payload = b'{broken' if fault == "invalid_json" else json.dumps(
                response, allow_nan=False, separators=(",", ":")).encode("utf-8")
            result["http_result"] = 200
            self.respond(200, payload)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            result["http_result"] = "client_closed"
        except (ValueError, TypeError, KeyError, OSError):
            result["http_result"] = "fixture_request_error"
            self.close_connection = True
        finally:
            result["duration_ms"] = round((time.monotonic() - started) * 1000, 3)
            self.server.record(result)


def run_process(command: list[str], output: Path, env: dict, timeout: int) -> dict:
    started = time.monotonic()
    timed_out = False
    with output.open("wb") as log:
        process = subprocess.Popen(command, cwd=PROJECT_ROOT, env=env,
                                   stdout=log, stderr=subprocess.STDOUT,
                                   creationflags=PROCESS_FLAGS)
        try:
            exit_code = process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            timed_out = True
            # This handle belongs only to the subprocess started above.
            process.kill()
            exit_code = process.wait()
    return {"command": command, "exit_code": exit_code, "timed_out": timed_out,
            "duration_seconds": round(time.monotonic() - started, 3)}


def git_metadata(project: Path) -> dict:
    def git(*args: str) -> str:
        result = subprocess.run(["git", "-C", str(project.parent), *args],
                                capture_output=True, text=True, encoding="utf-8",
                                errors="replace", timeout=20, creationflags=PROCESS_FLAGS)
        return result.stdout.strip() if result.returncode == 0 else ""

    try:
        status = git("status", "--porcelain", "--untracked-files=normal")
        return {"sha": git("rev-parse", "HEAD"),
                "branch": git("branch", "--show-current"),
                "dirty": bool(status), "changed_path_count": len(status.splitlines())}
    except (OSError, subprocess.TimeoutExpired):
        return {"available": False}


def source_hashes(project: Path) -> dict:
    paths = (
        "Source/AesirWarden/Private/AI/Boss/AesirBossPolicyClientComponent.cpp",
        "Source/AesirWarden/Public/AI/Boss/AesirBossPolicyClientComponent.h",
        "Source/AesirWarden/Private/Tests/AesirBossPolicyClientTests.cpp",
        "Scripts/Boss/verify_policy_fallback.py",
    )
    hashes = {}
    for relative in paths:
        try:
            hashes[relative] = hashlib.sha256((project.parent / relative).read_bytes()).hexdigest()
        except OSError:
            hashes[relative] = None
    return hashes


def read_report(path: Path) -> dict:
    report = json.loads(path.read_text(encoding="utf-8-sig"))
    tests = []
    for test in report.get("tests", []):
        entries = test.get("entries", [])
        skipped = any(
            marker in str(entry.get("event", {}).get("message", "")).lower()
            for entry in entries for marker in ("skip", "跳过"))
        tests.append({"name": test.get("fullTestPath", ""),
                      "state": test.get("state"),
                      "warnings": test.get("warnings", 0),
                      "errors": test.get("errors", 0),
                      "skipped": skipped,
                      "duration_seconds": test.get("duration", 0)})
    expected_http = {f"Aesir.Boss.Policy.Http.{case}" for case in SCENARIOS}
    expected = expected_http | {f"Aesir.Boss.PolicyClient.{case}" for case in CALLBACK_CASES}
    passed = {test["name"] for test in tests
              if test["state"] == "Success" and not test["skipped"] and not test["errors"]}
    counters = {key: report.get(key, 0) for key in (
        "succeeded", "succeededWithWarnings", "failed", "notRun", "inProcess")}
    return {"counts": counters, "tests": tests,
            "warnings": sum(test["warnings"] for test in tests),
            "errors": sum(test["errors"] for test in tests),
            "skipped": [test["name"] for test in tests if test["skipped"]],
            "missing_or_unpassed_http_tests": sorted(expected_http - passed),
            "missing_or_unpassed_tests": sorted(expected - passed),
            "passed": bool(tests) and all(test["name"] in passed for test in tests)
            and not any(counters[key] for key in ("failed", "notRun", "inProcess"))
            and expected <= passed}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, default=Path("D:/Program Files/Epic/UE_5.8"))
    parser.add_argument("--project", type=Path, default=PROJECT_ROOT / "AesirWarden.uproject")
    parser.add_argument("--build", action="store_true", help="Build the Development Editor target first")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    project = args.project.resolve()
    if project.is_dir():
        candidates = list(project.glob("*.uproject"))
        if len(candidates) != 1:
            parser.error("--project must name one .uproject file or a directory containing one")
        project = candidates[0]
    editor = args.engine.resolve() / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe"
    if not project.is_file() or not editor.is_file():
        parser.error("the project file and UnrealEditor-Cmd.exe must exist")
    timestamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    output = (args.output or project.parent / "Saved/Verification/BossPolicy" / timestamp).resolve()
    output.mkdir(parents=True, exist_ok=False)
    summary = {"started_utc": utc_now(), "project": str(project),
               "git": git_metadata(project), "source_sha256": source_hashes(project),
               "passed": False,
               "verification_scope": "UE policy contract and failure fallback only",
               "real_trained_model": False, "real_combat": False, "cooked_windows_package": False,
               "environment_isolation": {"global_environment_changed": False,
                   "npc_base_url": "http://127.0.0.1:9", "npc_save_id": "disabled-baseline",
                   "npc_bearer_removed": True, "fixture_loopback_only": True}}
    env = {key: value for key, value in os.environ.items()
           if key.upper() != "AESIR_NPC_BEARER_TOKEN"}
    env.update(AESIR_NPC_BASE_URL="http://127.0.0.1:9", AESIR_NPC_SAVE_ID="disabled-baseline")
    started = time.monotonic()
    fixture = None
    server_thread = None
    try:
        if args.build:
            build = args.engine.resolve() / "Engine/Build/BatchFiles/Build.bat"
            command = [str(build), project.stem + "Editor", "Win64", "Development",
                       "-Project=" + str(project), "-WaitMutex", "-NoHotReloadFromIDE"]
            summary["build"] = {"command": command}
            summary["build"] = run_process(command, output / "Build.log", env, 600)
            if summary["build"]["exit_code"] != 0 or summary["build"]["timed_out"]:
                summary["failure_reason"] = "editor_build_failed"
                return 1
        fixture = PolicyFixture()
        origin = f"http://127.0.0.1:{fixture.server_port}"
        env["AESIR_BOSS_POLICY_TEST_URL"] = origin
        summary["fixture_origin"] = origin
        server_thread = threading.Thread(target=fixture.serve_forever, daemon=True)
        server_thread.start()
        command = [str(editor), str(project), "/Engine/Maps/Entry", "-NullRHI",
                   "-unattended", "-nop4", "-nosound", "-NoLiveCoding", "-NoSplash",
                   "-UTF8Output", "-ExecCmds=Automation RunTests Aesir.Boss.Policy",
                   "-TestExit=Automation Test Queue Empty",
                   "-ReportExportPath=" + str(output / "Automation"),
                   "-AbsLog=" + str(output / "Unreal.log")]
        summary["editor"] = {"command": command}
        summary["editor"] = run_process(command, output / "Process.log", env, 600)
        summary["automation"] = read_report(output / "Automation/index.json")
        summary["passed"] = (summary["editor"]["exit_code"] == 0
                             and not summary["editor"]["timed_out"]
                             and summary["automation"]["passed"]
                             and all(fixture.counts[case] > 0 for case in SCENARIOS))
    except (OSError, ValueError, TypeError, KeyError, subprocess.SubprocessError) as error:
        # Exception messages may include external content; save only the class.
        summary["failure_reason"] = type(error).__name__
    finally:
        if fixture is not None:
            if server_thread is not None and server_thread.is_alive():
                fixture.shutdown()
            fixture.server_close()
            if server_thread is not None:
                server_thread.join(timeout=5)
            summary["fixture_request_counts"] = {case: fixture.counts[case] for case in SCENARIOS}
            summary["fixture_requests"] = sorted(fixture.requests,
                                                   key=lambda item: (item["scenario"], item["ordinal"]))
        summary["finished_utc"] = utc_now()
        summary["duration_seconds"] = round(time.monotonic() - started, 3)
        (output / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False)
                                            + "\n", encoding="utf-8")
        print(f"{'PASS' if summary['passed'] else 'FAIL'} {output / 'summary.json'}")
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
