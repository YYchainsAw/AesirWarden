"""Start a disposable loopback NPC contract service, with no real credentials.

Run with the Python environment belonging to the service repository.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--service-root", type=Path, required=True)
    parser.add_argument("--runtime-root", type=Path, default=Path(__file__).resolve().parents[2] / "Saved/Companion/ContractRuntime")
    parser.add_argument("--port", type=int, default=18020)
    args = parser.parse_args()
    source = args.service_root.resolve()
    runtime = args.runtime_root.resolve()
    if not (source / "app/main.py").is_file() or not (source / "data/policy/relationship_policy.yaml").is_file():
        parser.error("service-root must contain the NPC service app and policy data")
    if not 1 <= args.port <= 65535:
        parser.error("port must be between 1 and 65535")
    runtime.mkdir(parents=True, exist_ok=True)
    # Even a developer shell with a real key cannot pass it to this fixture.
    for key in list(os.environ):
        if key.startswith(("AESIR_", "LLM_")):
            del os.environ[key]
    os.environ.update({
        "PYTHON_DOTENV_DISABLED": "1",
        "AESIR_GAME_ID": "aesir",
        "AESIR_COORDINATION_BACKEND": "memory",
        "AESIR_SCOPE_IDENTITY_BACKEND": "development",
        "AESIR_SCOPE_DEV_PLAYER_ID": "27190000-0019-4019-8019-000000000001",
        "AESIR_SCOPE_DEV_SAVE_IDS": '["27190000-0019-4019-8019-000000000019"]',
        "AESIR_SCOPE_STORAGE_BACKEND": "json",
        "AESIR_SCOPE_LEGACY_ENABLED": "false",
        "AESIR_PARSER_BACKEND": "rule",
        "AESIR_INTENT_BACKEND": "rule",
        "AESIR_COMPANION_BACKEND": "mock",
        "AESIR_ASR_BACKEND": "mock",
        "AESIR_SCOPE_REQUEST_QUOTA_PER_MINUTE": "600",
    })
    for key in ("MEMORY_ROOT", "RELATIONSHIP_ROOT", "RECEIPTS_DIR", "DIALOGUE_SIGNALS_DIR", "AGENT_STEPS_DIR", "EVENT_SIGNALS_DIR", "REQUEST_TRACES_DIR"):
        os.environ["AESIR_" + key] = str(runtime / key.lower())
    sys.path.insert(0, str(source))
    os.chdir(source)
    import uvicorn
    uvicorn.run("app.main:app", host="127.0.0.1", port=args.port, workers=1, log_level="warning", access_log=False)


if __name__ == "__main__":
    main()
