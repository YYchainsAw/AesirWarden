"""Exercise historical receipt recovery against a disposable SQL HTTP service.

Starts and restarts only its own loopback subprocess. Uses declared fixture
receipts; this does not verify UE abilities, damage, animations or disk queues.
Reports metadata and assertions, never dialogue, tokens or remote error bodies.
"""
from __future__ import annotations

import argparse
from copy import deepcopy
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener
from uuid import uuid4

from run_recovery_contract_service import COMPANION_ID, FIXTURE_KIND, PLAYER_ID, SAVE_ID


def new_id() -> str:
    return str(uuid4())


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def loopback_origin(value: str) -> str:
    parsed = urlsplit(value)
    if (parsed.scheme != "http" or parsed.hostname not in {"127.0.0.1", "localhost", "::1"}
            or parsed.username or parsed.password or parsed.query or parsed.fragment
            or parsed.path not in {"", "/"} or not parsed.port):
        raise ValueError("only explicit-port loopback HTTP origins are allowed")
    return value.rstrip("/")


class NoRedirects(HTTPRedirectHandler):
    def redirect_request(self, request, fp, code, message, headers, newurl):
        raise RuntimeError("fixture redirects are not allowed")


class HTTP:
    def __init__(self, origin: str):
        self.origin = loopback_origin(origin)
        self.opener = build_opener(ProxyHandler({}), NoRedirects())

    def request(self, path: str, body=None, *, expected=200, reason=None, discard_ack=False):
        if not path.startswith("/") or path.startswith("//"):
            raise ValueError("fixture paths must be relative to the checked origin")
        headers = {"Accept": "application/json"}
        if body is not None:
            headers["Content-Type"] = "application/json"
        data = json.dumps(body, ensure_ascii=False, allow_nan=False).encode("utf-8") if body is not None else None
        request = Request(self.origin + path, data=data, headers=headers,
                          method="POST" if body is not None else "GET")
        try:
            response = self.opener.open(request, timeout=8)
        except HTTPError as error:
            response = error
        with response:
            status = response.status
            if discard_ack:
                # Headers arrive after the transaction; intentionally close
                # without consuming the acknowledgement body. This models a
                # lost application acknowledgement, not an injected SQL fault.
                assert status == expected, f"HTTP {status}, expected {expected}"
                return None
            root = json.loads(response.read(4 * 1024 * 1024).decode("utf-8"))
        assert status == expected, f"HTTP {status}, expected {expected}"
        if reason:
            assert root.get("detail", {}).get("code") == reason, "unexpected fixed error code"
        if expected == 200 and path.startswith("/v1/scoped/recovery/"):
            assert not {"payload", "directive", "reply_text", "timing", "world_context"} & root.keys(), "recovery exposed an action"
        return root


class Server:
    def __init__(self, service: Path, runtime: Path, port: int):
        self.service, self.runtime, self.port = service, runtime, port
        self.process = None
        self.log_file = None
        self.starts = 0
        self.http = HTTP(f"http://127.0.0.1:{port}")

    def start(self):
        # Do not attach to, stop or replace a process already using this port.
        port_deadline = time.monotonic() + (5 if self.starts else 0)
        while True:
            with socket.socket() as probe:
                probe.settimeout(0.2)
                available = probe.connect_ex(("127.0.0.1", self.port)) != 0
            if available:
                break
            assert time.monotonic() < port_deadline, "fixture port is already in use"
            time.sleep(0.1)
        self.starts += 1
        self.log_file = (self.runtime / f"server-{self.starts}.log").open("wb")
        environment = {key: value for key, value in os.environ.items()
                       if not key.startswith(("AESIR_", "LLM_"))}
        environment["PYTHON_DOTENV_DISABLED"] = "1"
        self.process = subprocess.Popen([
            sys.executable, str(Path(__file__).with_name("run_recovery_contract_service.py")),
            "--service-root", str(self.service), "--runtime-root", str(self.runtime), "--port", str(self.port),
        ], stdout=self.log_file, stderr=subprocess.STDOUT, env=environment,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            assert self.process.poll() is None, "owned fixture process exited before readiness"
            try:
                self.http.request("/health")
                return
            except (URLError, TimeoutError, ConnectionError):
                time.sleep(0.1)
        raise RuntimeError("owned fixture did not become ready")

    def stop(self):
        if self.process is not None:
            if self.process.poll() is None:
                self.process.terminate()
                try:
                    self.process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    self.process.kill()
                    self.process.wait(timeout=8)
            self.process = None
        if self.log_file is not None:
            self.log_file.close()
            self.log_file = None

    def restart(self):
        self.stop()
        self.start()


class Verification:
    def __init__(self, server: Server):
        self.server, self.http = server, server.http
        self.cases = []
        self.query = urlencode({"save_id": SAVE_ID, "companion_id": COMPANION_ID})

    def passed(self, name, **metadata):
        self.cases.append({"name": name, "passed": True, **metadata})

    def context(self):
        value = self.http.request("/v1/scoped/context?" + self.query)
        assert value["scope"] == {"game_id": "aesir", "player_id": PLAYER_ID,
                                  "save_id": SAVE_ID, "companion_id": COMPANION_ID}
        return value

    def bind(self):
        context = self.context()
        self.http.request("/v1/scoped/runs/bind", {
            "protocol_version": "0.4", "request_id": new_id(), "save_id": SAVE_ID,
            "service_instance_id": context["service_instance_id"],
            "expected_control_revision": context["control_revision"],
            "expected_run_id": context["run_id"], "run_id": new_id(),
        })
        return self.context()

    def payload(self, context, **fields):
        value = {name: context[name] for name in ("service_instance_id", "run_id", "run_binding_id", "memory_epoch", "encounter_id")}
        return {"protocol_version": "0.4", "request_id": new_id(), "save_id": SAVE_ID,
                "companion_id": COMPANION_ID, **value, **fields}

    def state(self):
        return self.http.request("/v1/scoped/recovery/state?" + self.query)

    def directive(self, origin, directive_id, **options):
        return self.http.request(f"/v1/scoped/recovery/directives/{directive_id}?" + self.query
                                 + "&" + urlencode({"run_id": origin["run_id"]}), **options)

    def issue(self, context):
        snapshot, captured = new_id(), utc_now()
        player = {"id": "party.player", "hp_percent": 100, "is_downed": False}
        companion = {"id": COMPANION_ID, "hp_percent": 100, "mp_percent": 100, "current_behavior": "combat"}
        combat = {"encounter_id": context["encounter_id"], "snapshot_id": snapshot,
                  "captured_at": captured, "mode": "combat",
                  "player": {**player, "distance_to_boss_m": 2},
                  "companion": {**companion, "ability_states": {
                      "ability.alice.basic_attack": "ready", "ability.alice.explosion": "ready"}},
                  "boss": {"id": "encounter.primary_hostile", "hp_percent": 100,
                           "stun_percent": 0, "state_tags": [], "stunned_remaining_seconds": None,
                           "phase": 1, "is_enraged": False}}
        body = self.payload(context, text="EIRIN basic attack", world_context={
            "snapshot_id": snapshot, "captured_at": captured, "scene": "combat", "ui_popup": False,
            "player": player, "companion": {**companion, "is_casting": False}, "combat": combat},
            timing={"capture_age_ms": 0, "request_age_ms": 0,
                    "max_snapshot_age_ms": 10000, "max_request_age_ms": 10000})
        response = self.http.request("/v1/scoped/agent/step", body)
        directive = response.get("directive")
        assert response.get("action") == "directive" and directive, "fixture command produced no directive"
        assert directive["payload"]["ability_id"] == "ability.alice.basic_attack"
        receipt = {"protocol_version": "0.4", "order_id": directive["directive_id"],
                   "result": "executed", "encounter_id": context["encounter_id"],
                   "request_id": body["request_id"], "agent_id": COMPANION_ID,
                   "ability_id": directive["payload"]["ability_id"], "reported_at": utc_now(),
                   "reason_code": "CONTRACT_FIXTURE_REPORTED", "policy_revision": directive["policy_revision"], "sequence": 2}
        return body, receipt

    def archive(self, context, receipt, **changes):
        current = self.state()
        return {"protocol_version": "0.4", "request_id": new_id(), "save_id": SAVE_ID,
                "companion_id": COMPANION_ID, "origin_run_id": context["run_id"],
                "origin_memory_epoch": context["memory_epoch"], "save_generation": current["save_generation"],
                "expected_state_version": current["state_version"], "receipts": [deepcopy(receipt)], **changes}

    def run(self):
        origin = self.bind()
        self.http.request("/v1/scoped/encounters/control", {
            "protocol_version": "0.4", "request_id": new_id(), "save_id": SAVE_ID,
            "service_instance_id": origin["service_instance_id"], "run_id": origin["run_id"],
            "run_binding_id": origin["run_binding_id"], "op": "begin",
            "expected_encounter_revision": origin["encounter_revision"],
            "expected_encounter_id": origin["encounter_id"], "encounter_id": new_id(),
        })
        origin = self.context()
        command, receipt = self.issue(origin)
        repeated = self.http.request("/v1/scoped/agent/step", command)
        assert repeated["directive"]["directive_id"] == receipt["order_id"]
        assert self.directive(origin, receipt["order_id"])["receipt_count"] == 0
        self.passed("stable_command_replay_returns_same_directive", request_id=command["request_id"], directive_id=receipt["order_id"])

        accepted = {**receipt, "result": "accepted", "sequence": 1}
        live = self.http.request("/v1/scoped/tactical/executions", self.payload(origin, receipt=accepted), expected=202)
        assert live["stored"] == 1
        duplicate = self.http.request("/v1/scoped/recovery/receipts", self.archive(origin, accepted, expected_state_version=0))
        assert duplicate["stored"] == 0 and duplicate["duplicate"] is True
        self.passed("realtime_and_archive_share_receipt_identity")

        before = self.state()
        batch = self.archive(origin, receipt)
        self.http.request("/v1/scoped/recovery/receipts", batch, discard_ack=True)
        acknowledgement = self.http.request("/v1/scoped/recovery/receipts", batch)
        after = self.state()
        assert acknowledgement["request_id"] == batch["request_id"] and acknowledgement["stored"] == 1
        assert acknowledgement["state_version"] == after["state_version"]
        assert self.directive(origin, receipt["order_id"])["receipt_count"] == 2
        assert all(before[name] == after[name] for name in ("memory", "relationship", "memory_epoch", "save_generation"))
        assert self.http.request("/v1/scoped/recovery/receipts", batch) == acknowledgement
        assert self.state()["state_version"] == after["state_version"]
        self.passed("discarded_ack_replays_stable_batch_without_duplicate_receipt",
                    batch_id=batch["request_id"], receipt_count=2, acknowledgement_body_discarded=True)

        late = self.http.request("/v1/scoped/recovery/receipts", self.archive(origin, {**accepted, "sequence": 3}))
        terminal = self.directive(origin, receipt["order_id"])
        assert late["stored"] == 0 and late["duplicate"] is False
        assert terminal["state"] == "executed" and terminal["sequence"] == 2 and terminal["receipt_count"] == 2
        self.passed("late_accepted_does_not_downgrade_terminal")

        _, second = self.issue(origin)
        conflict = self.archive(origin, second, expected_state_version=0)
        self.http.request("/v1/scoped/recovery/receipts", conflict, expected=409, reason="STATE_VERSION_CONFLICT")
        changed = {**conflict, "expected_state_version": self.state()["state_version"]}
        self.http.request("/v1/scoped/recovery/receipts", changed, expected=409, reason="REQUEST_ID_CONFLICT")
        changed["request_id"] = new_id()
        assert changed["receipts"] == conflict["receipts"]
        assert self.http.request("/v1/scoped/recovery/receipts", changed)["stored"] == 1
        self.passed("version_conflict_refresh_uses_new_batch_and_original_receipt",
                    original_directive_id=second["order_id"], original_sequence=second["sequence"])

        third_command, third = self.issue(origin)
        self.http.request("/v1/scoped/companion/chat", self.payload(origin, text="Contract fixture memory seed.",
                          timing={"capture_age_ms": 0, "request_age_ms": 0,
                                  "max_snapshot_age_ms": 10000, "max_request_age_ms": 10000}))
        seeded = self.state()
        assert any(seeded["memory"].values()), "fixture chat did not seed memory before reset"
        self.http.request("/v1/scoped/console/memory/reset", self.payload(origin))
        reset = self.state()
        assert reset["memory_epoch"] != origin["memory_epoch"]
        assert all(not value for value in reset["memory"].values())
        assert all(reset[name] == seeded[name] for name in ("relationship", "save_generation")), "reset changed preserved state"
        self.server.restart()
        restarted = self.state()
        assert restarted["service_instance_id"] != reset["service_instance_id"]
        assert all(restarted[name] == reset[name] for name in ("memory", "relationship", "memory_epoch", "save_generation", "state_version"))
        self.bind()
        original_confirmation = self.directive(origin, third["order_id"])
        assert original_confirmation["origin_request_id"] == third_command["request_id"]
        assert original_confirmation["origin_service_instance_id"] == origin["service_instance_id"]
        assert original_confirmation["origin_memory_epoch"] == origin["memory_epoch"]
        operation = self.http.request("/v1/scoped/recovery/operations/" + third_command["request_id"]
                                      + "?" + self.query + "&" + urlencode({"run_id": origin["run_id"], "operation": "agent-step"}))
        assert operation["state"] == "complete" and operation["origin_service_instance_id"] == origin["service_instance_id"]
        self.http.request("/v1/scoped/agent/step", command, expected=409, reason="SERVER_INSTANCE_CHANGED")
        self.passed("process_restart_preserves_snapshot_and_confirms_original_ids_without_action")

        assert self.http.request("/v1/scoped/recovery/receipts", batch) == acknowledgement
        old_batch = self.archive(origin, third)
        old_ack = self.http.request("/v1/scoped/recovery/receipts", old_batch)
        archived = self.state()
        assert old_ack["stored"] == 1
        assert all(archived[name] == reset[name] for name in ("memory", "relationship", "memory_epoch", "save_generation"))
        assert self.directive(origin, third["order_id"])["state"] == "executed"
        self.passed("old_epoch_receipt_after_reset_and_restart_never_restores_memory_or_relationship")

        self.server.restart()
        assert self.http.request("/v1/scoped/recovery/receipts", old_batch) == old_ack
        assert self.directive(origin, third["order_id"])["receipt_count"] == 1
        self.passed("archive_ack_survives_second_process_restart", server_starts=self.server.starts)

        unknown = new_id()
        self.directive(origin, unknown, expected=404, reason="DIRECTIVE_UNKNOWN")
        missing = self.archive(origin, {**third, "order_id": unknown})
        self.http.request("/v1/scoped/recovery/receipts", missing, expected=409, reason="DIRECTIVE_UNKNOWN")
        self.passed("unknown_directive_cannot_be_claimed_or_reexecuted")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--service-root", type=Path, required=True)
    parser.add_argument("--runtime-root", type=Path)
    parser.add_argument("--port", type=int, default=18021)
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("port must be between 1 and 65535")
    allowed = (Path(__file__).resolve().parents[2] / "Saved/Companion").resolve()
    runtime = (args.runtime_root or allowed / "RecoveryContractRuntime" / ("Verify-" + new_id())).resolve()
    if runtime == allowed or not runtime.is_relative_to(allowed):
        parser.error("runtime-root must be a descendant of this project's Saved/Companion")
    if runtime.exists() and any(runtime.iterdir()):
        parser.error("verification requires a new empty runtime-root; standalone service supports restarts")
    runtime.mkdir(parents=True, exist_ok=True)
    (runtime / "recovery-fixture.json").write_text(json.dumps({"fixture": FIXTURE_KIND,
        "player_id": PLAYER_ID, "save_id": SAVE_ID, "companion_id": COMPANION_ID}, indent=2) + "\n", encoding="utf-8")
    server = Server(args.service_root.resolve(), runtime, args.port)
    verification = Verification(server)
    report = {"started_at_utc": utc_now(), "storage": "isolated_sqlite", "identity": "development_fixture",
              "real_llm": False, "real_ue_damage": False, "ue_disk_queue_tested": False, "cases": verification.cases}
    exit_code = 0
    try:
        server.start()
        verification.run()
        report["passed"] = True
    except Exception as error:
        exit_code = 1
        report["passed"] = False
        # Assertion strings and exception classes are fixed local diagnostics;
        # never include remote bodies, dialogue or request payloads.
        report["failure"] = {"type": type(error).__name__, "check": str(error) if isinstance(error, AssertionError) else "fixture operation failed"}
    finally:
        server.stop()
        report.update(finished_at_utc=utc_now(), server_starts=server.starts,
                      owned_process_stopped=server.process is None, passed_cases=len(verification.cases))
        report_path = runtime / "verification.json"
        report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(json.dumps({"passed": report["passed"], "cases": len(verification.cases),
                          "server_starts": server.starts, "owned_process_stopped": server.process is None,
                          "report": str(report_path)}, ensure_ascii=False))
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
