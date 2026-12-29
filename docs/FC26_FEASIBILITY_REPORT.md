# FC 26 static recompilation: feasibility

29 December 2026.

## Verdict

**Conditional go: nothing read from the game so far rules it out, and one check remains.** This is not a statement that the game
will run. It means the method fits this executable, and that the known obstacles are engineering work, much of it large.

- **In favour:** it uses Nintendo's SDK by name, generates no code at run time, imports no C++ exceptions, keeps rendering in one
  small module and mixes its own audio.
- **Against:** 8 times the code of Link's Awakening, almost no function descriptions, a Frostbite renderer whose
  demands are not known yet, and deep online integration.
- **Remaining check:** the second scan of the executable (G1, G5).
- **Shown to work here:** LASRecomp's recompiler gives results identical to an emulated Cortex-A57 on x86-64.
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
  compile time on one core, and 0.7 to 0.9 GB of x86-64 code. Possible on a desktop. The generator has to work in
  parts to be usable on a 16 GB machine.
- Code grows about 4 to 5 times, which will cost instruction cache on the Steam Deck.
- LASRecomp's jump table recognition is fitted to its game's compiler. On OpenCV and LLVM it resolved 0 and 6 tables and used
  the slow fallback for 166 and 4,484. That is still correct, but it stops the compiler optimising those functions.

### 4. Finding functions without descriptions

FC 26's `main` describes only 400 functions. `tools/analysis/code_scan.py` finds starts from calls, pointers in data and addresses
formed in code. On libraries where the true list is known, ignoring that list:

| Code | Described functions found | Finds that follow the end of another function |
|---|---|---|
| OpenCV (C++) | 97% | 97% |
| FFmpeg (C) | 94% | 98% |
| LLVM (C++) | 87% | 94% |
| OpenSSL (much hand-written assembly) | 64% | 99.6% |

Following branches out of known functions, which this count leaves out, should reach more; that is not measured yet. What is still missed would stop the
program at run time and has to be added to a list.

## Findings by topic

| # | Topic | Finding | Class |
|---|---|---|---|
| 1 | Executable architecture | 64-bit AArch64 NSO modules, SDK 19.3.3, 39-bit address space | Confirmed |
| 2 | Engine | Frostbite | Confirmed |
| 3 | Graphics API | NVN, through Frostbite's own `PlatformNvn` module | Confirmed |
| 4 | Modules | `main` (176.7 MB of code), `sdk` (6.6 MB), `rtld`, and one module in the RomFS | Confirmed |
| 5 | Instructions | `sdk` needs only ARMv8.0-A with crypto and CRC32, which the lifter covers but for one word | Confirmed for `sdk`, Unknown for `main` |
| 6 | External dependencies | 768 imports, all from `sdk` except 9 from the renderer | Confirmed |
| 7 | Asset formats | Frostbite `.toc` / `.cas`, 37.8 GB, read by the game's own code | Confirmed |
| 8 | Graphics translation | Maxwell to SPIR-V exists for vertex, fragment and compute. NVN functions and shader stages in use | Unknown |
| 9 | Audio | Finished PCM through `AudioOut`; Opus decoding | Confirmed |
| 10 | Memory | About 3.2 GB for the guest and under 1 GB of generated code fit in 16 GB | Probable |
| 11 | Threads | `nn::os` and pthreads with core masks; effect on timing | Unknown |
| 12 | Recompilation compatibility | No blocker found; function discovery needed | Probable |
| 13 | Obstacles | Next section | |
| 14 | Complexity | Very high | Probable |
| 15 | Architecture | "The design", below | |

Details and evidence: [FC26_EXECUTABLE_ANALYSIS.md](FC26_EXECUTABLE_ANALYSIS.md).

## Obstacles, hardest first

1. **Graphics.** A Frostbite renderer probably uses more compute, more pipeline states and more NVN than Link's Awakening. 87 of
   LASRecomp's 515 NVN functions do nothing, geometry and tessellation shaders are not built, and its ahead-of-time shader
   list relies on Nintendo's shader container, which FC 26 does not use. Stutter from shaders first seen in play is likely.
2. **Finding every function.** See measurement 4. An unknown target of an indirect branch stops the program.
3. **Online features.** Kick-Off works offline on the Switch, so the target is that and other offline modes. The runtime must report
   "no connection" the way the console does. Online modes, and working around authentication, are outside this project.
4. **SDK breadth.** Sockets, friends, shop, web pages, cache storage, hardware Opus and more, all absent from LASRecomp. Each needs an
   honest "not available" or a real implementation.
5. **Build size.** See measurement 3.
6. **Performance.** Unknown until measured. The slowdowns above are against a Zen 2 far faster per core than the Switch's
   1 GHz cores, so the Switch's own frame rate looks plausible and more does not follow. 60 FPS may also mean changing how the
   game steps its simulation, if that is tied to 30.

C++ exceptions were on this list before the files were read. They are off it: `main` does not import them.

## Go / no-go

| Gate | Result | Evidence |
|---|---|---|
| G1. Built for the original Switch | **Go, to be confirmed** | NVN SDK, clean `sdk`, matching size. Most of `main` not scanned yet |
| G2. No run-time code generation | **Go** | The process has no permission for it |
| G3. Modules | **Rethink: manageable** | One module in the RomFS. Recompile it in advance and replace `nn::ro` |
| G4. SDK linked dynamically | **Go** | 768 imports by name |
| G5. Code can be read | **Rethink: manageable** | Readable, but 0.3% of `main` is described |
| G6. Offline modes | **Go** | Kick-Off works offline on the owner's Switch, as they reported on 29 December 2026. Other modes not checked |

"Stop" would still be: G1 finding newer CPU instructions throughout `main`.

## The design

Fork LASRecomp's design rather than start over:

1. **Keep:** direct translation to C, guest addresses as host addresses, the cut at SDK functions, NVN replaced by name,
   Maxwell to SPIR-V.
2. **Change first, because FC 26 cannot load without it:** packed relocations (1.2 million of them), an address layout with room for a
   204 MiB module, any number of modules, `nn::ro`, function discovery, a generator that works in parts.
3. **Change when the second scan calls for it:** missing NVN functions, `setjmp` / `longjmp`, general jump tables, exclusive pairs.
4. **Remove:** patches, randomizer, weather, recolouring and UI. These are the parts tied to Link's Awakening.
5. **Add an intermediate representation only for speed**, after a correct baseline exists to compare with.

**Recommendation:** run the second scan. If it does not say "Stop", start milestone 2 with the loader and
function discovery, which can be tested without running the game.
