# FC 26 static recompilation: feasibility

29 December 2026.

## Verdict

**Go for the recompiler and runtime (milestones 2 and 3): every check that can be made on the files has passed or is manageable.**
This is not a statement that the game will run. It means the method fits this executable, and that the known obstacles are
engineering work, much of it large. Graphics (milestone 4) is the next point where the project can fail.

- **In favour:** all of its code is for the original Switch's CPU, it uses Nintendo's SDK by name, generates no code at run time, imports no C++ exceptions, keeps rendering in one
  small module and mixes its own audio.
- **Against:** 8 times the code of Link's Awakening, almost no function descriptions, a Frostbite renderer whose
  demands are not known yet, and deep online integration.
- **Shown to work here, on our own test programs:** LASRecomp's recompiler gives results identical to an emulated Cortex-A57 on x86-64. So does
  this project's generator with its own loader, on a program in two modules built like FC 26 and on 19,821 functions of open-source libraries, and on 7,173 functions of FC 26 itself.
- **Not shown:** that FC 26's modules load, that its shaders translate, that it starts, or how fast it would run.

## What was measured

Host: x86-64 Linux, Intel Xeon at 2.1 GHz with AVX2, 4 cores, clang 18. Test code is our own or open source.

### 1. Correctness

`tests/recompiler/run_e2e.py` builds a guest program for the Cortex-A57 (jump table, virtual calls, NEON skinning,
double-precision physics, recursion with callbacks, atomics), wraps it as an NSO, recompiles it with LASRecomp and runs it.

| Check | Result |
|---|---|
| Results equal to the original on an emulated Cortex-A57 | 28 of 28 |
| Same, guest linked with packed relocations (our loader handles them) | 28 of 28 |
| LASRecomp's own FP / SIMD differential test | 31,992 cases, 0 failures |
| LASRecomp's shader tests: operations; control flow | 34 cases, 0 failures; 0 failures |
| Test shaders to valid Vulkan 1.3 SPIR-V | 103 of 103 |

The shader tests show the translator is sound on the operations they cover. They say nothing about FC 26's shaders.

### 2. Speed of recompiled code

The same source, native against recompiled, on the same machine:

| Work | Slowdown |
|---|---|
| Integer arithmetic | none (0.8x) |
| Atomics | 1.2x |
| State machine with a jump table | 1.5x |
| Sort with callbacks | 1.7x |
| Double-precision physics | 2.0x |
| Virtual calls | 3.9x |
| NEON matrix skinning | 4.8x |

Animation and skinning are where a football game spends time, and they come out worst. The likely reason is that guest
registers stay in memory and vector operations go through lane helpers. An intermediate representation that keeps
registers in locals is the obvious improvement, worth making once the game runs.

### 3. Scale

LASRecomp's unmodified generator on open-source AArch64 libraries. Link's Awakening's `main` is about 21 MB.

| Code | Functions | Generate | Peak RAM | C produced | Compile, CPU time | x86-64 code |
|---|---|---|---|---|---|---|
| 1.4 MB (OpenSSL) | 12,527 | 2 s | 0.2 GB | 23 MB | 76 s | 5.9 MB |
| 8.6 MB (FFmpeg) | 11,810 | 10 s | 0.8 GB | 144 MB | ~9 min | ~38 MB |
| 28 MB (OpenCV) | 40,623 | 34 s | 2.3 GB | 427 MB | ~31 min | ~144 MB |
| 78 MB (LLVM) | 248,001 | 102 s | 6.2 GB | 1.2 GB | ~64 min | ~317 MB |

"~" values are extrapolated from a sample of the files: 1 in 12, 30 and 90. CPU time divides across cores.

- **FC 26's `main` has 176.7 MB of code.** In proportion: about 14 GB of RAM to generate, 2.7 GB of C, 2.4 to 3.2 hours of
  compile time on one core, and 0.7 to 0.9 GB of x86-64 code. Possible on a desktop.
- Code grows about 4 to 5 times, which will cost instruction cache on the Steam Deck.
- LASRecomp's jump table recognition is fitted to its game's compiler. On OpenCV and LLVM it resolved 0 and 6 tables and used
  the slow fallback for 166 and 4,484. That is still correct, but it stops the compiler optimising those functions.

This project's generator (`recompiler/generate.py`, which reuses LASRecomp's translation of each instruction) on the same libraries:

| Code | Function starts, LASRecomp | Ours | Really described | Tables resolved | Time | Largest process |
|---|---|---|---|---|---|---|
| 28 MB (OpenCV) | 40,623 | 37,934 | 37,207 | 77 of 77 | about the same | 0.24 GB (was 2.3) |
| 78 MB (LLVM) | 248,001 | 119,879 | 119,541 | 2,249 of 2,300 | 52 s, 3 processes | 0.76 GB (was 6.2) |

- Fewer false starts matter: each one cuts a function in two, which costs speed. LASRecomp's came from table addresses and data
  taken for functions.
- "Resolved" was tested, not only counted: in LLVM's 1,162 functions whose tables are all resolved, following the branches and tables reaches every
  instruction. A table read too short would leave some out. (OpenCV cannot be tested this way: its exception handlers are
  not reached by branches.)
- Where a bounds check was not found (1,099 of LLVM's), a table is read until its first impossible entry. That can add targets, not lose them.

### 4. Finding functions without descriptions

FC 26's `main` describes only 400 functions. The generator finds the rest from calls, pointers in data, addresses formed in code,
and branches and tables that leave a function. On libraries where the true list is known, with that list hidden:

| Code | Described functions found | Missed | Of those, any code that could refer to them |
|---|---|---|---|
| OpenCV (C++) | 99.96% | 16 | at most 4 |
| FFmpeg (C) | 99.8% | 14 | 0 |
| OpenSSL (much hand-written assembly) | 99.2% | 48 | 0 |
| LLVM (C++) | 91.3% | 10,381 | at most 162 |

The last column is a deliberately loose test: any page address and any offset in the same function count as a reference. So nearly all
that is missed is dead code, and LLVM simply carries much of it. A function missed by mistake would stop the program at run time with its
address, and would have to be added to a list.

### 5. Loading several modules

`tests/recompiler/run_modules.py`: a main program (compressed NSO) and a renderer (NRO) without function descriptions, with packed
relocations, calling each other through imports, exported variables and callbacks, with 128-bit atomics and two kinds of jump table.
Generated by our generator, loaded and linked by `runtime/loader`.

| Check | Result |
|---|---|
| Results equal to the original on an emulated Cortex-A57 | 28 of 28 |
| Wrong, cut or damaged files refused with a reason | 8 of 8 |
| Randomly damaged files, 6,000: loaded or refused, never a crash | passed, also with undefined-behaviour checks |

### 6. Real code against the original, function by function

`tests/game/run_game.py`, made for the game, on open-source libraries. Each function starts from the same registers and memory in the emulator
and in the recompiled code, and every register and all memory written must match.

| Code | Functions tried | Comparable | Runs equal |
|---|---|---|---|
| OpenSSL | 12,206 | 2,719 | 6,900 of 6,900 |
| FFmpeg | 10,775 | 4,411 | 7,462 of 7,462 |
| OpenCV | 20,000 | 6,126 | 16,506 of 16,506 |
| LLVM | 20,000 | 6,565 | 18,384 of 18,384 |
| FC 26, all three modules (on the owner's PC) | 20,000 | 7,173 | 19,461 of 19,461 |

- Functions that need real objects as arguments stop in the emulator too and are not comparable.
- The first OpenCV run had 23 unequal runs in 14 functions: hand-written assembly that returns with `br x30`, which the translator took for a call. Fixed.
- Of 12 functions broken on purpose, 11 were reported. In the twelfth, no comparable run reached the broken instruction: only the paths that run are checked.
- Compiling took 80 to 95 seconds of processor time per MB of code, so 4 to 5 hours for FC 26 on this machine's processor, divided by the number of cores.

## Findings by topic

| # | Topic | Finding | Class |
|---|---|---|---|
| 1 | Executable architecture | 64-bit AArch64 NSO modules, SDK 19.3.3, 39-bit address space | Confirmed |
| 2 | Engine | Frostbite | Confirmed |
| 3 | Graphics API | NVN, through Frostbite's own `PlatformNvn` module | Confirmed |
| 4 | Modules | `main` (176.7 MB of code), `sdk` (6.6 MB), `rtld`, and one module in the RomFS | Confirmed |
| 5 | Instructions | ARMv8.0-A with crypto and CRC32 throughout. Beyond LASRecomp's lifter: 128-bit exclusive pairs, now added, and 2 odd words | Confirmed |
| 6 | External dependencies | 768 imports, all from `sdk` except 9 from the renderer | Confirmed |
| 7 | Asset formats | Frostbite `.toc` / `.cas`, 37.8 GB, read by the game's own code | Confirmed |
| 8 | Graphics translation | Maxwell to SPIR-V exists for vertex, fragment and compute. At most 536 NVN functions, 513 of them known to LASRecomp. Shader stages in use: open | Unknown |
| 9 | Audio | Finished PCM through `AudioOut`; Opus decoding | Confirmed |
| 10 | Memory | About 3.2 GB for the guest and under 1 GB of generated code fit in 16 GB | Probable |
| 11 | Threads | `nn::os` and pthreads with core masks; effect on timing | Unknown |
| 12 | Recompilation compatibility | No blocker found in the whole executable | Probable |
| 13 | Obstacles | Next section | |
| 14 | Complexity | Very high | Probable |
| 15 | Architecture | "The design", below | |

Details and evidence: [FC26_EXECUTABLE_ANALYSIS.md](FC26_EXECUTABLE_ANALYSIS.md).

## Obstacles, hardest first

1. **Graphics.** A Frostbite renderer probably uses more compute, more pipeline states and more NVN than Link's Awakening. 87 of
   LASRecomp's 515 NVN functions do nothing, geometry and tessellation shaders are not built, and its ahead-of-time shader
   list relies on Nintendo's shader container, which FC 26 does not use. Stutter from shaders first seen in play is likely.
2. **Online features.** Kick-Off works offline on the Switch, so the target is that and other offline modes. The runtime must report
   "no connection" the way the console does. Online modes, and working around authentication, are outside this project.
3. **SDK breadth.** Sockets, friends, shop, web pages, cache storage, hardware Opus and more, all absent from LASRecomp. Each needs an
   honest "not available" or a real implementation.
4. **Build size.** See measurement 3.
5. **Performance.** Unknown until measured. The slowdowns above are against a Zen 2 far faster per core than the Switch's
   1 GHz cores, so the Switch's own frame rate looks plausible and more does not follow. 60 FPS may also mean changing how the
   game steps its simulation, if that is tied to 30.

Off this list since the files were read: C++ exceptions, which `main` does not import, and finding every function. An earlier version called
the second a major obstacle because it took LASRecomp's generator to depend on descriptions. That was wrong: it finds functions by calls
and branches too. What it lacked was packed relocations, and those are done.

## Go / no-go

| Gate | Result | Evidence |
|---|---|---|
| G1. Built for the original Switch | **Go** | No newer instruction in any of the 44 million words of `main` |
| G2. No run-time code generation | **Go** | The process has no permission for it |
| G3. Modules | **Rethink: manageable** | One module in the RomFS, the only one the game may load. Recompile it in advance and replace `nn::ro` |
| G4. SDK linked dynamically | **Go** | 768 imports by name |
| G5. Code can be read | **Go** | 260,538 function starts found, 99.8% of them where another function ends |
| G6. Offline modes | **Go** | Kick-Off works offline on the owner's Switch, as they reported on 29 December 2026. Other modes not checked |

No gate says "Stop".

## The design

Fork LASRecomp's design rather than start over:

1. **Keep:** direct translation to C, guest addresses as host addresses, the cut at SDK functions, NVN replaced by name,
   Maxwell to SPIR-V.
2. **Change first, because FC 26 cannot load without it.** Done: packed relocations (1.2 million of them), an address layout with room
   for a 204 MiB module, any number of modules, exclusive pairs, general jump tables, a generator that works in parts. To do: `nn::ro`,
   thread-local descriptors, `setjmp` / `longjmp`.
3. **Then:** the NVN functions that LASRecomp lacks or leaves empty.
4. **Remove:** patches, randomizer, weather, recolouring and UI. These are the parts tied to Link's Awakening.
5. **Add an intermediate representation only for speed**, after a correct baseline exists to compare with.

**Recommendation:** run the generator on the game's own modules, on the owner's computer, and compile the result. That ends milestone 2.
Then go for the graphics proof early: it is the largest unknown left.
