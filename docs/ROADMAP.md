# Roadmap

A milestone is complete only when its check has been run and passed. No dates: too much is unknown until milestone 1 ends.

| # | Milestone | Done when | State |
|---|---|---|---|
| 1a | LASRecomp studied | Architecture report | **Done** |
| 1b | Method tested without the game | End-to-end test equal to the emulated CPU; scaling measured | **Done** (28 of 28) |
| 1c | Game files analysed | ExeFS reports exist for both games, and a RomFS report for FC 26 | FC 26: first run **done**, second run needed for the renderer and the rest of `main`. Link's Awakening: not run |
| 1d | Decision | Gates G1 to G6 in the [feasibility report](FC26_FEASIBILITY_REPORT.md) each marked go, rethink or stop | G2, G4, G6 go; G3, G5 manageable; **G1 waits for the second scan** |
| 2 | Recompiler | `main`, `sdk` and the renderer generate and compile, using at most 12 GB of RAM; no unsupported instruction in reachable code; at least 95% of jump tables resolved; differential test over 10,000 instructions sampled from the game, 0 failures | Started: test harness and function finder exist |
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

Starts once 1d is settled. The first four can be tested on open-source libraries.

1. Loader and generator: DT_RELR, any number of modules, larger layout. Check: end-to-end test with two modules and packed
   relocations through the project's own loader.
2. Function discovery without frame descriptions. Check: at least 99% of described functions found on the OpenCV and LLVM test
   libraries with the descriptions hidden (now 97% and 87% before following branches).
3. Generator that works in parts. Check: LLVM library within 3 GB of RAM (now 6.2 GB), same output.
4. General jump table analysis. Check: at least 95% resolved on both libraries (now 0% and 0.1%).
5. The three FC 26 modules, on the owner's computer. Check: the milestone's own.

## Next step

The second scan. See the end of [FC26_EXECUTABLE_ANALYSIS.md](FC26_EXECUTABLE_ANALYSIS.md).
