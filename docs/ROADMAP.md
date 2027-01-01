# Roadmap

A milestone is complete only when its check has been run and passed. No dates: too much is unknown until the graphics proof.

| # | Milestone | Done when | State |
|---|---|---|---|
| 1a | LASRecomp studied | Architecture report | **Done** |
| 1b | Method tested without the game | End-to-end test equal to the emulated CPU; scaling measured | **Done** (28 of 28) |
| 1c | Game files analysed | ExeFS reports exist for both games, and a RomFS report for FC 26 | FC 26: **done**. Link's Awakening: not run, and not needed for the decision |
| 1d | Decision | Gates G1 to G6 in the [feasibility report](FC26_FEASIBILITY_REPORT.md) each marked go, rethink or stop | **Done**: G1, G2, G4, G5, G6 go; G3 manageable |
| 2 | Recompiler | `main`, `sdk` and the renderer generate and compile, using at most 12 GB of RAM; no unsupported instruction in reachable code; at least 95% of jump tables resolved; differential test over 10,000 instructions sampled from the game, 0 failures | **Done**, on the game: everything compiles; translating takes 3.1 GB; 99.8% of jump tables; 19,461 of 19,461 runs equal over 210,032 different instructions. One reachable instruction is not translated, see below |
| 3 | Native runtime | All modules load and relocate, no unresolved strong import on the start-up path; one named FC 26 function gives the emulator's result | Under way: all three modules load, link and run their start-up code on the owner's PC |
| 4 | Graphics proof | 95% of the game's shaders translate and pass `spirv-val`; one shader pair draws a frame under RADV with a clean validation log | Under way, see below |
| 5 | Start-up | Game's `nnMain` runs to its first `nvnQueuePresentTexture` | **Done** on the owner's PC: 5,264 frames at 29.5 a second in a start of 180 seconds (the twentieth), ended by the time limit. The twenty-first drew its loading screen |
| 6 | Main menu | Reached and navigated with a controller, 10 minutes without a crash | Reached in the twenty-sixth start: 600 seconds without a crash at 30 frames a second, the last 500 or so of them in the main menu and its settings, moved through with timed buttons. Still to do for the full check: 10 minutes in the menu itself |
| 7 | Match loading | A Kick-Off match loads offline to the first in-match frame | Under way: the twenty-ninth start lost no more copies and translated every shader, but stood still for minutes and crashed in the same place, see "Next step" |
| 8 | Gameplay | A full match against the AI finishes with the right score and clock; screenshots compared with the Switch at fixed points | |
| 9 | Audio and presentation | Crowd, commentary, music and replays present through a full match | The sound service exists and keeps time; what it receives is not audible yet |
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
| 5. The three FC 26 modules, on the owner's computer | The milestone's own | All files compile (23 only without optimisation, because clang crashes), all modules linked, 19,461 of 19,461 runs equal. **Done** |

The reachable instruction without a translation is `STG` in `sdk` at 0x700d42a230. It belongs to ARM's memory tagging (ARMv8.5), which
the Switch's Cortex-A57 does not have: it would be an undefined instruction there too. Probable: code for newer processors, behind a
check. If it is ever reached, the program stops and names it.

## Milestone 3, in order

| Step | Check | State |
|---|---|---|
| 1. Kernel, threads, memory calls, thread-local descriptors, one service, reports of where it stopped | `tests/runtime/run_runtime.py`: an ARM64 test program checks them from the inside | **Done**, on the test program only |
| 2. The game's first start | `tests/game/start_game.py` on the owner's PC gives a report | **Done**: the game's own SDK runs. It stopped in `nnosInitialize`, because the kernel did not answer `GetInfo` 28 (`AliasRegionExtraSize`) |
| 3. What the reports list: missing calls and services, the third function of `nn::init::Start`, the renderer's thread-local values | Start-up reaches `nnMain` | Under way. `GetInfo` 28 is answered. Added ahead of need: the service manager's newer message format (TIPC), asynchronous requests, a 64 GB alias region. Second start: the SDK came up completely and `main` began its 3,115 constructors, until it opened its RomFS. Third start: it read its first file, and stopped at a missing cache storage (now made in advance, as on the console). Fourth start: the SDK's random place for the clock's shared memory was one that the runtime refused (now every free place works). Fifth start: all constructors ran and the game reached `nnMain`, where it asked for the network (`nifm:u`); the runtime now answers like a console with Wi-Fi off. Sixth start: the game accepted that, looked for `/LCU` in its save data, and asked for the longest path, a command that was missing. Seventh start: it read its table of contents, `initfs` and build settings and started three worker threads, then asked for the time for ever: SDK 19 reads a part of the clock's shared memory that LASRecomp does not fill (now filled). Eighth start: it got the time, saved its device id and read its first asset archives (`cas_01.cas`), then noted where its crash message is, in a region of the process that the runtime gave as address 0 (`GetInfo` 20, now a real one). Ninth start: it found its device id again, loaded its UI and global bundles with about ten more threads, and opened the sound output (`audout:u`), which was missing. The runtime now uses up the sound at its real speed, silently; there is no microphone. Tenth start: sound ran, and the game set up graphics (`nv::InitializeGraphics`) and went to load its renderer, whose list of modules (`.nrr/Application.nrr`) was missing from the RomFS: LASRecomp's image leaves out every name that begins with a dot. The runtime now has its own image, and the report names files that cannot be opened. Eleventh start: stopped earlier than the tenth, waiting for its loading thread for ever. LASRecomp's kernel gave up the mutex before it marked a condition variable as waited for, so the SDK did not send a wake-up that fell in between; the order is now the console's (corrected in a copy when the runtime is built). Twelfth start: that worked; the renderer was loaded and stopped at `nvnBootstrapLoader`, where milestone 4 begins. Thirteenth start: the game made its graphics device, queue, memory and first seven shaders, then crashed at address 2. Its compute shaders have a header that LASRecomp does not know; the start of their code is now searched. Fourteenth start: the same crash, so it was not the texture's label, as first thought; the shaders' code is found and none of the seven translates yet, for want of image instructions (`SULD`, `SUST`). The report now names the operation that crashed and where its address came from. Fifteenth start: that showed a frame pointer overwritten with 10, the kind of a texture view on the stack; FC 26 has at most 16 bytes for a view, LASRecomp writes 40. Views are now packed, and any function of the runtime that writes over its caller's frame stops the program with its name. Sixteenth start: that was it. The game made its window and its first 638 textures, handed in 40 command lists and showed 34 (empty) frames at 29 a second, then copied to or from address 0: it uses virtual memory pools, which LASRecomp leaves out. They are there now. Of 63 different shaders 16 were translated; what the others need first: bindless textures (19) and image stores (17). Seventeenth start: the virtual pools get their memory (the assumed layout of a request fits), but they were not the cause: the game itself records a copy of 36 bytes from address 0. Such a copy is now left out, counted, and traced back to where the address was read. Eighteenth start: 44 frames and 54 command lists, then `longjmp`, which the runtime lacked (step 5 below). Nineteenth start: no stop within its 60 seconds; the game loads, saves and presents 30 frames a second |
| 4. The file system service (RomFS, saves), `nn::ro` (loading the renderer) with its thread-local values | The same test program, from the inside; then the game | **Done** on the test program; not tried on the game yet |
| 5. `longjmp` | The game does not stop at it | **Done**: the game calls it 4 times and goes on. The translator marks each call of `setjmp`; `start_game.py` translates again by itself when the translator has changed |

## Milestone 4, in order

| Step | Check | State |
|---|---|---|
| 1. NVN's functions by name, its objects and command lists (LASRecomp's), the display, and a stand-in for the graphics card that runs the lists without drawing | `tests/runtime/run_runtime.py`: the test program goes through device, memory, shaders, a command list, events and a window | **Done** on the test program; the game gets as far as its first texture |
| 2. The game's shaders counted, translated and validated | `start-report.txt` of the next start: 95% | **Done**: twenty-first start, 66 of 67 translated (vertex 10 of 10, fragment 16 of 17, compute 40 of 40) and all 66 pass `spirv-val`. The last one uses `VMNMX`, added since. Later screens will bring more shaders. `tests/graphics/run_shaders.py` runs the added instructions on Vulkan and compares results. Vertex, fragment and compute only: other stages count as not translated |
| 3. Drawing with Vulkan (`runtime/graphics/vulkan.cpp`) | One of the game's shader pairs draws a frame under RADV with a clean validation log | Under way. Twenty-first start, on an RX 7800 XT (RADV): the game's loading screen is drawn, with its background, logo and moving symbol, at 29.3 frames a second for three minutes. Still to do: the same with the validation layer (`--draw=checked`). `tests/runtime/guest_drawing.c` clears, draws, computes and copies through NVN with shaders made from machine words, and compares pixels, without a complaint from the layer. The start showed two gaps, both closed since: copies of depth out of a texture with a stencil, and compute shaders that follow an address found in memory. Not handled, but counted in the report: several samples, geometry and tessellation shaders, targets with several layers, textures that share memory |
| 4. A window | The game's frames appear in a window at the display's pace | Works on the test program, and with the game in the twenty-seventh start |

Assumed, because nothing public describes it: the driver version given to the game (53.400), and the order of the arguments of
`nvnCommandBufferSignalEvent`. The report shows both. Taken from LASRecomp's older SDK, and
in agreement with what the twenty-first start showed: where a compute shader finds its storage buffers, and where the size of its groups is written.

Parts of the runtime: `runtime/core` and `runtime/services` are the project's own. The kernel objects, message passing and the small
services come from `reference/LASRecomp/runtime`, compiled unchanged. Those answer unknown commands and unknown services with
"success" and a line in the log, as LASRecomp does; such lines in a start report are gaps, not working features.

## Next step

Milestone 7: from the main menu into a match ("Kick Off" is the seventh entry).

- Confirmed (twenty-sixth start, 600 seconds, RX 7800 XT): the main menu, its settings and the controller settings, 30 frames a second throughout. The
  logos and buttons are cut out rightly. All sound packets were decoded, but the game's packets hold nothing to compare the result with.
- Confirmed (twenty-seventh start): the window opens on the owner's PC and follows what is pressed by hand. From the menu, "Kick Off" and five times
  A led into the loading of a match: licensed teams, commentary and stadium data were read. All 103 shaders were translated. After about 50 seconds the game
  crashed on a copy from `0x82c800`, which is an offset without its base.
- Confirmed (twenty-eighth start): the cause was the runtime's `nvnBufferMap`, which gave an address for buffers whose pool's flags keep the processor
  out. The game works out a copy's source from the difference between that and the buffer's address, and the base cancelled out. A first repair covered only
  virtual pools, which was too narrow: such addresses were asked for 723 times, and exactly 723 copies were lost. Now no such pool gives one, as in deko3d,
  an open library for the same hardware. The twenty-ninth start lost none.
- Confirmed (twenty-ninth start): all 281 shaders translate and are valid. The picture stood still because of the graphics driver: 166.1 of the 193.1
  seconds in command lists went into building 322 pipelines. The slowest six took 17 to 19 seconds each and share four fragment shaders.
- Confirmed (thirty-first start, 330 seconds): the title screen is complete with its background, 30 frames a second, and no picture stood still: the
  driver had the 322 pipelines from the start before in its own cache. No copy was lost.
- Refuted (measured on the owner's PC): that a small local array makes the four shaders slow. They have none. (Arrays stay at 128 words or more.)
- Confirmed: these four, alone, take 29 to 36 seconds each, and each was still one big `switch` over all its branches. An earlier entry here called the
  switch refuted as the cause; that was wrong, since these four had never been turned into nested code.
- Confirmed with a test shader: a jump through a table (`BRX`) led to the big switch, because the table lies in the shader's constants and the runtime did not pass
  them to the translator. It does now, and the test shader comes out as nested code with the right results.
- Confirmed (thirty-second start): that was the reason for the game's four, too. No shader is left as a big switch, and no pipeline took longer than 0.49 seconds.
- New: pipelines that a start needed are written down (`shaders/compiled/pipelines-*`), and the next start builds them ahead on up to eight threads.
- Confirmed (twenty-ninth start): the crash in `main+0x4a95b90` is still there with all copies made, so it does not follow from them. The program wrote through a
  register of the PC's processor that held an address of the runtime's own code.
- Refuted (thirty-first start): that `longjmp` causes this crash. Functions that call `setjmp` now keep their frame on the PC's stack, which repaired a real
  fault that a test reproduces, but the game crashed at the same place as before.
- Confirmed (thirty-second start, 496 seconds): with that one file compiled without the optimiser, the game got past the place and into the scenes before a
  match, Atlanta United against Orlando City: titles, commentators and both line-ups are drawn. The scene behind them stays black, at 9 to 21 frames a second. The
  optimised function read a place on the stack that no instruction before it had written.
- Confirmed: the cause is a fault in clang 18.1.3. In functions of 10,000 blocks and more, its CodeGenPrepare step puts the calculation of an address behind the
  code that uses it. Reproduced here with a made-up function, down to that step. `-mllvm -cgpp-huge-func=1000000000` avoids it, and a function below the limit comes
  out byte for byte the same with it. `start_game.py` compiles the files with such functions again and checks the machine code (`tests/game/unset_slots.cpp`).
- Unknown: whether the new crash, in `main+0x4f18520` through a null pointer, is the same fault. If that function is a smaller one, its file is compiled
  without the optimiser for the next start.
- Confirmed: two fragment shaders were not translated, for want of `LEA`, and 34,445 draws were left out. It is there now. The table of memory for shaders was
  too small as well (1,024 pieces, now 2,048).
- Probable: those two are among the reasons for the black scene.
- New: when the frame rate stays below two thirds of its best for 30 seconds, the report says which functions take the time (`[speed]`).
- Unknown: why the main menu has a black background in the twenty-ninth start's picture, and what the 472 texture numbers without a texture are.
- Unknown: whether everything that a match needs is there: geometry and tessellation shaders, targets with several layers and samples are not.
- Unknown: why the pages of the user agreement are slower.
- Confirmed (thirty-third start, 713 seconds): **a live match**. The scoreboard counts, the radar moves and the players' names are shown. The scene
  itself is black. `clang`'s fault was in `main+0x4f18520` too (four such reads in its machine code before, none after compiling again; the start got past it).
- Confirmed: the start ended because the game called `main+0x5a5ab00` through a pointer and the translation had no function there. `recompiler/more_functions.py` now
  looks further and also takes the places where an earlier start stopped; what it finds goes into files of its own, so the game is not compiled again.
- Unknown: why the scene is black. The renderer reports nothing left out. Two textures over the same memory did not see each other's content; those of the same form now
  share an image (tested on the test program). Whether that is the reason is not known. `start_game.py` therefore writes down up to four frames step by step
  (`[frame]` in the report, `pictures/story-*.png`): what each pass, computation and copy reads, and what it leaves.
- Confirmed: mostly 11 to 20 frames a second in the match and the scenes before it, with 1.3 to 4.5 of 10 seconds waiting for the card. The look at the threads (`[speed]`) came while the match
  loaded; it is now taken up to three times.
- Confirmed (thirty-fourth start, 772 seconds, ended by closing the window): `main+0x5a5ab00` is found, 166 functions were added, and the match ran past minute 21.
- Confirmed: the scene's shapes are right, its colours are not. In one frame of the match, 259 draws shade 19.9 million places and leave a right depth, but red, green and blue are
  exactly 0 in the target that the shaders write to. So it gets lost in the shading, not on the way to the screen.
- Confirmed: the texture of one texel that holds the scene's brightness is not a number (NaN), and it is worked out from its own last value, so it stays that. In the menu, a pass
  that reads nothing but constants and a placeholder texture gives NaN as well.
- Probable: both come from one bad constant or one bad calculation. Unknown: which.
- New: a shader whose result is NaN or black is followed back to where that begins (`runtime/graphics/trace.cpp`, `[trace]` in the report): a constant, a texture, memory, or the first
  calculation that gives NaN. Computations that write to textures of a few texels are followed from the start on, until that happens for the first time. Tested with two shaders
  made for it.
- New: multiplications in which 0 wins over infinity (`DNZ`) are translated as such; they were treated as plain ones, which gives NaN. Unknown: whether the game's shaders use them;
  the report counts them.

Next: start the game with `tests/game/start_game.py --window` ([RUNNING_THE_GAME_CHECK.md](RUNNING_THE_GAME_CHECK.md)). Everything it makes
stays there, in `generated/`, which Git ignores; only `report.json` and
`start-report.txt` are meant to be shared.
