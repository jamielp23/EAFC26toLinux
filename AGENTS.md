# Notes for agents

- On the PC that has the game: read `docs/HANDOFF.md`.
- Read `docs/FC26_FEASIBILITY_REPORT.md` and `docs/ROADMAP.md` first. The go / no-go gates are
  passed; the main menu is reached, and milestone 7 (into a match) is next.
- Never commit game files, extracted data or generated game code. They live in `source_games/`, `extracted/`,
  `generated/` and `analysis/local/`, all ignored by Git. Never decrypt, and never handle keys.
- `reference/LASRecomp/` stays unchanged. Its test scripts write into its own folder: run them in a copy, and set
  `PYTHONDONTWRITEBYTECODE=1` when importing its tools.
- Reports separate Confirmed, Probable and Unknown. A feature is done when its check in the roadmap has run and passed.
- Checks: `python3 -m unittest discover -s tests/analysis`, the same for `tests/recompiler`, `python3 tests/recompiler/run_modules.py`
  and `python3 tests/recompiler/run_e2e.py`, `python3 tests/runtime/run_runtime.py`, `python3 tests/graphics/run_shaders.py`. `ctest` runs them all, and the game check on test modules (see `README.md`).
