# Roadmap

A milestone is complete only when its check has been run and passed. No dates: too much is unknown until the graphics proof.

| # | Milestone | Done when | State |
|---|---|---|---|
| 1a | LASRecomp studied | Architecture report | **Done** |
| 1b | Method tested without the game | End-to-end test equal to the emulated CPU; scaling measured | **Done** (28 of 28) |
| 1c | Game files analysed | ExeFS reports exist for both games, and a RomFS report for FC 26 | FC 26: **done**. Link's Awakening: not run, and not needed for the decision |
| 1d | Decision | Gates G1 to G6 in the [feasibility report](FC26_FEASIBILITY_REPORT.md) each marked go, rethink or stop | **Done**: G1, G2, G4, G5, G6 go; G3 manageable |
| 2 | Recompiler | `main`, `sdk` and the renderer generate and compile, using at most 12 GB of RAM; no unsupported instruction in reachable code; at least 95% of jump tables resolved; differential test over 10,000 instructions sampled from the game, 0 failures | Nearly done. On the game: everything compiles, 99.8% of jump tables, 19,461 of 19,461 runs equal. Not measured yet: memory for translating, whether 5 untranslated instructions are reachable, the number of different instructions compared |
| 3 | Native runtime | All modules load and relocate, no unresolved strong import on the start-up path; one named FC 26 function gives the emulator's result | |
| 4 | Graphics proof | 95% of the game's shaders translate and pass `spirv-val`; one shader pair draws a frame under RADV with a clean validation log | |
| 5 | Start-up | Game's `nnMain` runs to its first `nvnQueuePresentTexture` | |
| 6 | Main menu | Reached and navigated with a controller, 10 minutes without a crash | |
| 7 | Match loading | A Kick-Off match loads offline to the first in-match frame | |
| 8 | Gameplay | A full match against the AI finishes with the right score and clock; screenshots compared with the Switch at fixed points | |
| 9 | Audio and presentation | Crowd, commentary, music and replays present through a full match | |
| 10 | Steam Deck | Profiled on a Deck: average, 1% low and frame times recorded for each preset; 40 FPS preset holds within 25 ms for 99% of frames | |
| 11 | Desktop | Same measurements at 1440p and 4K on the RX 7800 XT | |
| 12 | Packaging | Starts from Gaming Mode on a clean SteamOS install, building the game code from the user's own files | |

## Milestone 2, in order

| Step | Check | State |
|---|---|---|
| 1. Loader and generator: packed relocations, any number of modules, larger layout | End-to-end test with two modules through the project's own loader | **Done**, 28 of 28 |
| 2. Function discovery without frame descriptions | At least 99% of described functions found with the descriptions hidden | OpenCV 99.96%: **done**. LLVM 91.3%: the target was wrong for it, because 10,381 of its functions are missed and at most 162 of those are referred to by any code. Counting only functions that are referred to: 99.85% |
| 3. Generator that works in parts | LLVM library within 3 GB | **Done**: 0.76 GB in the largest process (was 6.2 GB). The output is meant to differ from LASRecomp's: fewer false functions |
| 4. General jump table analysis | At least 95% resolved on both libraries | **Done**: OpenCV 100%, LLVM 97.8% (LASRecomp: 0% and 0.1%) |
| 5. The three FC 26 modules, on the owner's computer | The milestone's own | All files compile (23 only without optimisation, because clang crashes), all modules linked, 19,461 of 19,461 runs equal. Left: the three figures above |

Left for later, and reported by the loader or generator rather than hidden: thread-local descriptors (2 in the renderer),
`setjmp` / `longjmp`, `nn::ro`. These belong to milestone 3.

## Next step

Milestone 3: thread-local storage, then the start-up path of `sdk` and `main`. The figures still missing for milestone 2 come with the
next run of `tests/game/run_game.py` on the owner's PC ([RUNNING_THE_GAME_CHECK.md](RUNNING_THE_GAME_CHECK.md)). Everything it makes
stays there, in `generated/`, which Git ignores; only `report.json` is meant to be shared.
