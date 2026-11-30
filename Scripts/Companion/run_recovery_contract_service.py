"""Run the SQL recovery contract fixture on loopback, without real credentials.

SQLite is an explicit isolated test backend here, never a production fallback.
Only this project's Saved/Companion descendants may hold the fixture database.
Use the service repository's Python environment to run this file.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys

PLAYER_ID = "27190000-0019-4019-8019-000000000001"
SAVE_ID = "27190000-0019-4019-8019-000000000019"
COMPANION_ID = "companion.alice"
FIXTURE_KIND = "aesir-recovery-contract-sqlite-v1"


def configure_fixture(source: Path, runtime: Path) -> None:
    """Configure before importing app.config (which otherwise loads .env)."""
    allowed = Path(__file__).resolve().parents[2] / "Saved" / "Companion"
    allowed = allowed.resolve()
    if runtime == allowed or not runtime.is_relative_to(allowed):
        raise ValueError("runtime-root must be a descendant of this project's Saved/Companion")
    if not (source / "app/main.py").is_file() or not (source / "data/policy/relationship_policy.yaml").is_file():
        raise ValueError("service-root must contain the service app and policy data")
    runtime.mkdir(parents=True, exist_ok=True)
    marker = runtime / "recovery-fixture.json"
    if marker.exists():
        if json.loads(marker.read_text(encoding="utf-8")).get("fixture") != FIXTURE_KIND:
            raise ValueError("runtime-root belongs to another fixture")
    elif any(runtime.iterdir()):
        # The supervisor creates its own logs/report directory first. The DB
        # still requires an explicit fixture marker before the service starts.
        raise ValueError("nonempty runtime-root has no recovery fixture marker")
    else:
        marker.write_text(json.dumps({"fixture": FIXTURE_KIND, "player_id": PLAYER_ID,
                                      "save_id": SAVE_ID, "companion_id": COMPANION_ID}, indent=2) + "\n",
                          encoding="utf-8")

    for key in list(os.environ):
        if key.startswith(("AESIR_", "LLM_")):
            del os.environ[key]
    os.environ.update({
        "PYTHON_DOTENV_DISABLED": "1",
        "AESIR_GAME_ID": "aesir",
        "AESIR_COORDINATION_BACKEND": "memory",
        "AESIR_SCOPE_IDENTITY_BACKEND": "development",
        "AESIR_SCOPE_DEV_PLAYER_ID": PLAYER_ID,
        "AESIR_SCOPE_DEV_SAVE_IDS": json.dumps([SAVE_ID]),
        "AESIR_SCOPE_STORAGE_BACKEND": "sql",
        "AESIR_SCOPE_SQLITE_TEST_MODE": "true",
        "AESIR_SCOPE_DATABASE_URL": "sqlite:///" + (runtime / "recovery.sqlite3").as_posix(),
        "AESIR_SCOPE_LEGACY_ENABLED": "false",
        "AESIR_PARSER_BACKEND": "rule",
        "AESIR_INTENT_BACKEND": "rule",
        "AESIR_COMPANION_BACKEND": "mock",
        "AESIR_ASR_BACKEND": "mock",
        "AESIR_SCOPE_REQUEST_QUOTA_PER_MINUTE": "1000",
    })
    for name in ("MEMORY_ROOT", "RELATIONSHIP_ROOT", "RECEIPTS_DIR", "DIALOGUE_SIGNALS_DIR",
                 "AGENT_STEPS_DIR", "EVENT_SIGNALS_DIR", "REQUEST_TRACES_DIR"):
        os.environ["AESIR_" + name] = str(runtime / name.lower())
    sys.path.insert(0, str(source))
    os.chdir(source)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--service-root", type=Path, required=True)
    parser.add_argument("--runtime-root", type=Path,
                        default=Path(__file__).resolve().parents[2] / "Saved/Companion/RecoveryContractRuntime")
    parser.add_argument("--port", type=int, default=18021)
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("port must be between 1 and 65535")
    try:
        configure_fixture(args.service_root.resolve(), args.runtime_root.resolve())
    except (ValueError, OSError, json.JSONDecodeError) as error:
        parser.error(str(error))
    from app.persistence.database import database_for_initialization
    # This explicit fixture/operator step creates only an empty isolated DB.
    # Existing schemas are checked and never silently repaired.
    database = database_for_initialization()
    try:
        database.initialize_schema()
    finally:
        database.engine.dispose()
    import uvicorn
    uvicorn.run("app.main:app", host="127.0.0.1", port=args.port, workers=1,
                log_level="warning", access_log=False)


if __name__ == "__main__":
    main()
