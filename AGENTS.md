# Notes for agents

- Read `docs/FC26_FEASIBILITY_REPORT.md` and `docs/ROADMAP.md` first. No recompiler development before the go / no-go gates
  are read from the real files.
- Never commit game files, extracted data or generated game code. They live in `source_games/`, `extracted/`,
  `generated/` and `analysis/local/`, all ignored by Git. Never decrypt, and never handle keys.
- `reference/LASRecomp/` stays unchanged. Its test scripts write into its own folder: run them in a copy, and set
  `PYTHONDONTWRITEBYTECODE=1` when importing its tools.
- Reports separate Confirmed, Probable and Unknown. A feature is done when its check in the roadmap has run and passed.
- Checks: `python3 -m unittest discover -s tests/analysis` and `python3 tests/recompiler/run_e2e.py`.
