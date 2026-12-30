# EA SPORTS FC 26 on Linux: static recompilation study

Can the Nintendo Switch version of EA SPORTS FC 26 be recompiled into a native x86-64 Linux program, with the Steam Deck as
the main target?

**Status: early development. There is no playable program, and it is not yet known whether one is possible.** The game's
own code is recompiled, starts and runs its main loop at 30 frames a second on a desktop PC, in a window with keyboard and controller,
so far without sound. It draws its screens with Vulkan and reaches its main menu. A match has not been reached yet. Start with the
[feasibility report](docs/FC26_FEASIBILITY_REPORT.md), then the [roadmap](docs/ROADMAP.md).

| Document | Contents |
|---|---|
| [FC26_FEASIBILITY_REPORT.md](docs/FC26_FEASIBILITY_REPORT.md) | Verdict so far, measurements, go / no-go checks |
| [FC26_EXECUTABLE_ANALYSIS.md](docs/FC26_EXECUTABLE_ANALYSIS.md) | What is known about the game, and how to find out the rest |
| [RUNNING_THE_GAME_CHECK.md](docs/RUNNING_THE_GAME_CHECK.md) | Step by step on SteamOS: recompile the game's code and compare it with the original |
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

## Recompiler and runtime

| Part | Use |
|---|---|
| `recompiler/more_functions.py` | Finds and translates functions that the first pass missed, without compiling the rest again |
| `recompiler/generate.py` | Translates any number of modules to C, using LASRecomp's instruction lifter |
| `recompiler/jump_tables.py` | Finds the targets of computed jumps |
| `runtime/loader/` | Loads and links the modules at run time (C++20) |
| `runtime/core/` | Memory, calls, thread-local variables and start-up; uses LASRecomp's kernel, unchanged |
| `runtime/graphics/` | NVN and the display: takes the game's command lists, translates its shaders and draws with Vulkan 1.3, into the window, too |
| `runtime/services/` | System services that LASRecomp's versions do not fit |

## Checking the recompiled game

On an x86-64 Linux PC, with `main` and `sdk` from the ExeFS and the renderer's `.nro` from the RomFS in one folder:

```bash
python3 tests/game/run_game.py source_games/fc26
```

This translates and compiles the modules, loads them, and compares thousands of single functions with the original on an emulated
processor. `tests/game/start_game.py` then tries to start the game and reports how far it gets. Needs clang, lld and the Python packages below. The output, in `generated/`, is made from the
game's code and must not be shared, except `report.json` and `start-report.txt`. [How to do it on SteamOS](docs/RUNNING_THE_GAME_CHECK.md).

## Tests

On x86-64 Linux with AVX2, with clang, lld, CMake, Ninja the Python packages `lz4`, `capstone` and `unicorn`, and for the graphics
`glslang-tools`, `spirv-tools`, `libvulkan-dev`, `mesa-vulkan-drivers`, `vulkan-validationlayers`, `libopus0`, `libsdl2-2.0-0`, `xvfb` and `libxtst6` (Ubuntu's names; no graphics card is needed):

```bash
cmake -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++ && cmake --build build && ctest --test-dir build -j4 --output-on-failure
```

## Licences

`reference/LASRecomp/` is a copy of [LASRecomp](https://github.com/peiikai/LASRecomp) (MIT, with third-party parts under
their own licences) and is kept unchanged.
