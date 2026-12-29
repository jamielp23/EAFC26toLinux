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
| 6 | Main menu | Reached and navigated with a controller, 10 minutes without a crash | Under way. In the twenty-fourth start the game followed the controller through the screens of a first start, and in the twenty-fifth up to the choice of a club, see "Next step" |
| 7 | Match loading | A Kick-Off match loads offline to the first in-match frame | |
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
| 4. A window | The game's frames appear in a window at the display's pace | |

Assumed, because nothing public describes it: the driver version given to the game (53.400), and the order of the arguments of
`nvnCommandBufferSignalEvent`. The report shows both. Taken from LASRecomp's older SDK, and
in agreement with what the twenty-first start showed: where a compute shader finds its storage buffers, and where the size of its groups is written.

Parts of the runtime: `runtime/core` and `runtime/services` are the project's own. The kernel objects, message passing and the small
services come from `reference/LASRecomp/runtime`, compiled unchanged. Those answer unknown commands and unknown services with
"success" and a line in the log, as LASRecomp does; such lines in a start report are gaps, not working features.

## Next step

Milestone 6: go through the screens of a first start to the main menu, and draw them right.

- Confirmed (twenty-fourth start, 180 seconds, RX 7800 XT): no crash. The game chose the console's player, wrote its save, and followed the
  timed buttons: accessibility settings, opening video, title, user agreement, favourite country, favourite league. It stood there because no
  more buttons came. 30 frames a second, but 23 to 25 between second 80 and 120.
- Confirmed: until then the only things it had waited for were a controller, a place for a vibration device, and the console's window
  that asks who is playing. It has all three.
- Confirmed: one vertex shader was not translated (`LEA.HI` with a constant), and 336 draws were left out. It is translated now, with a test.
- Confirmed (twenty-fifth start): the game went on through the choice of a league and a club, then crashed at 162 seconds, because its
  thread for sound opened the console's Opus decoder (`hwopus`), which was missing. It is there now (`runtime/services/opus.cpp`, with
  the host's libopus), and decodes test packets with several streams. The report says whether the game's packets come out as they were made.
- Confirmed: the solid boxes behind logos came from texture format 0x9A, taken for one without a fourth channel. The textures
  hold the outline of the logo there. Put right, with a test; not seen in the game yet.
- Unknown: what comes after the choice of a club.
- Unknown: why the pages of the user agreement are slower.

Next: start the game with `tests/game/start_game.py --press=...` ([RUNNING_THE_GAME_CHECK.md](RUNNING_THE_GAME_CHECK.md)). Everything it makes
stays there, in `generated/`, which Git ignores; only `report.json` and
`start-report.txt` are meant to be shared.
