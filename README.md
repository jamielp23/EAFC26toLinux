# EA SPORTS FC 26 on Linux: static recompilation study

Can the Nintendo Switch version of EA SPORTS FC 26 be recompiled into a native x86-64 Linux program, with the Steam Deck as
the main target?

**Status: research. There is no playable program, and it is not yet known whether one is possible.** The method has been tested
on other code, and a first look at the game's executable found nothing that rules it out. Start with the
[feasibility report](docs/FC26_FEASIBILITY_REPORT.md), then the [roadmap](docs/ROADMAP.md).

| Document | Contents |
|---|---|
| [FC26_FEASIBILITY_REPORT.md](docs/FC26_FEASIBILITY_REPORT.md) | Verdict so far, measurements, go / no-go checks |
| [FC26_EXECUTABLE_ANALYSIS.md](docs/FC26_EXECUTABLE_ANALYSIS.md) | What is known about the game, and how to find out the rest |
| [LASRECOMP_ARCHITECTURE.md](docs/LASRECOMP_ARCHITECTURE.md) | How the reference project works and what can be reused |
| [LINKS_AWAKENING_REFERENCE_ANALYSIS.md](docs/LINKS_AWAKENING_REFERENCE_ANALYSIS.md) | How the reference game maps to it |

## Game files

No game file belongs in this repository: not the NSPs, nothing extracted from them, no code generated from them. Keep them in
`source_games/`, which Git ignores. The tools never decrypt anything.

## Tools

| Tool | Use |
|---|---|
| `tools/extraction/inventory.py` | Lists files, hashes and completeness |
| `tools/analysis/exefs_report.py` | Profiles an extracted ExeFS, and modules in the RomFS, and lists the gaps against LASRecomp |
| `tools/analysis/romfs_report.py` | Profiles asset types |

## Tests

Tool tests need clang and lld:

```bash
python3 -m unittest discover -s tests/analysis
```

The end-to-end recompiler test also needs the packages `lz4`, `capstone` and `unicorn`, on x86-64 Linux with AVX2:

```bash
python3 tests/recompiler/run_e2e.py
```

## Licences

`reference/LASRecomp/` is a copy of [LASRecomp](https://github.com/peiikai/LASRecomp) (MIT, with third-party parts under
their own licences) and is kept unchanged.
