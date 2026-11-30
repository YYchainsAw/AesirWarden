# Companion issue #20 Python patch

Apply this patch in the **aesir-ai-service** repository, not in the UE repository.
It was prepared against server HEAD `e10b2b33f1b7a1b69f47c28de9eeb315b72ccb39`.
`manifest.json` records before/after source hashes; unrelated DeepSeek changes
and credentials are excluded.

```sh
git apply --check /path/to/companion-combat-issue20.patch
git apply /path/to/companion-combat-issue20.patch
```

This adds the formal `basic_attack` wire action and `basic_attack_hostile`
intent, rule/LLM intent vocabulary, ready checks, public scoped regressions,
and prevents unmet stun conditions from becoming future actions.
Explosion remains `burst`. No extra receipt result enum is introduced.

353 targeted Python tests passed in an isolated source mirror. Deployment on
the user's configured server completed on 2026-10-28, preserving `.env` and
unrelated changes. Source backup:
`/etc/aesir-ai/dev/backups/issue20-20261028T020851Z/`.
The single-worker service was restarted; loopback and domain health checks
returned 200. The full real-map combat acceptance remains pending.

See `Docs/05_Development_Guide/12_CompanionCombatSetup.md` for UE integration,
validation evidence and the disposable loopback test launcher.
