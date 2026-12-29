# Roadmap

A milestone is complete only when its check has been run and passed. No dates: too much is unknown until milestone 1 ends.

| # | Milestone | Done when | State |
|---|---|---|---|
| 1a | LASRecomp studied | Architecture report | **Done** |
| 1b | Method tested without the game | End-to-end test equal to the emulated CPU; scaling measured | **Done** (28 of 28) |
| 1c | Game files analysed | `inventory.py` finds every file complete; ExeFS reports exist for both games, a RomFS report for FC 26 | **Blocked: files not available** |
| 1d | Decision | Gates G1 to G6 in the [feasibility report](FC26_FEASIBILITY_REPORT.md) each marked go, rethink or stop | Waits for 1c |
| 2 | Recompiler | Every module of FC 26 generates and compiles; no unsupported instruction in described functions; at least 95% of jump tables resolved; differential test over 10,000 instructions sampled from the game, 0 failures | Started: test harness exists |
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

## Work that needs no game files

Useful only if the decision is "go", so best left until 1d:

1. Loader and generator: DT_RELR, DT_GNU_HASH, any number of modules, larger layout. Check: end-to-end test with two
   modules and packed relocations through the project's own loader.
2. General jump table analysis. Check: at least 95% resolved on the OpenCV and LLVM test libraries (now 0% and 0.1%).
3. Exception unwinding. Check: a guest C++ program that throws across several frames gives the emulator's result.

## Next step

Milestone 1c. See "How to run it" in [FC26_EXECUTABLE_ANALYSIS.md](FC26_EXECUTABLE_ANALYSIS.md).
