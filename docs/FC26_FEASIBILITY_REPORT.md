# FC 26 static recompilation: feasibility

29 December 2026.

## Verdict

**Undecided, because the game's files were not available.** The method holds up: nothing found rules it out, and its core
now has test results on x86-64. Whether *this game* fits it depends on six properties of its executable, listed under
"Go / no-go". All but one can be read in minutes from an extracted ExeFS, without writing any more code.

- **Shown to work here:** LASRecomp's recompiler turns Cortex-A57 code into native x86-64 code that gives identical
  results, and it copes with a program several times larger than Link's Awakening.
- **Not shown:** that FC 26's modules load, that its shaders translate, that it starts, or how fast it would run.
- **Largest cost if it goes ahead:** graphics, then the parts of the Switch SDK that Link's Awakening never used.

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

- Size alone does not block the project, even at several times Link's Awakening.
- Code grows about 4 to 5 times, which will cost instruction cache on the Steam Deck.
- LASRecomp's jump table recognition is fitted to its game's compiler. On OpenCV and LLVM it resolved 0 and 6 tables and used
  the slow fallback for 166 and 4,484. That is still correct, but it stops the compiler optimising those functions.

## Findings by topic

| # | Topic | Finding | Class |
|---|---|---|---|
| 1 | Executable architecture | AArch64 NSO modules, as for 64-bit Switch software in general | Probable |
| 2 | Engine | Frostbite | Probable ([evidence](FC26_EXECUTABLE_ANALYSIS.md)) |
| 3 | Graphics API | NVN, directly or under an engine layer | Probable |
| 4 | Modules | Number, size and names | Unknown |
| 5 | Instructions | ARMv8.0-A with crypto and CRC32 if built for the original Switch: all covered by the lifter except exclusive pairs | Probable |
| 6 | External dependencies | SDK version, middleware, services | Unknown |
| 7 | Asset formats | Frostbite containers if 2 holds. The game's own loader would read them, so they need not be understood to run the game | Probable |
| 8 | Graphics translation | Maxwell to SPIR-V exists for vertex, fragment and compute; container, stages and NVN features used are not known | Unknown |
| 9 | Audio | PCM and ADPCM voices work in LASRecomp; effects and splitters do not. Commentary codec | Unknown |
| 10 | Memory | The Switch gives an application about 3.2 GB, which fits in 16 GB beside a few hundred MB of generated code | Probable |
| 11 | Threads | Guest threads map to host threads. Behaviour that relies on core pinning or strict priority would need work | Unknown |
| 12 | Recompilation compatibility | Open until the go / no-go checks are done | Unknown |
| 13 | Obstacles | Next section | |
| 14 | Complexity | Very high. LASRecomp's NVN layer alone is about 41,000 lines, for a game with simpler rendering than a Frostbite title | Probable |
| 15 | Architecture | "If it is a go", below | |

## Obstacles, hardest first

1. **Graphics.** A Frostbite renderer probably uses more compute, more pipeline states and more NVN than Link's Awakening. 87 of
   LASRecomp's 515 NVN functions do nothing, geometry and tessellation shaders are not built, and its ahead-of-time shader
   list relies on Nintendo's shader container.
2. **SDK breadth.** Every import that nothing provides, and every service the runtime only pretends to have, is a possible
   silent failure.
3. **Online checks.** If the game will not reach a menu without EA's servers, offline modes cannot be reached. Working around
   authentication is outside this project.
4. **C++ exceptions.** LASRecomp stops at the first throw. If the game relies on them, unwinding has to be built: read
   the guest's frame tables and unwind the host stack alongside.
5. **Indirect branches.** A target that is not a known function start stops the program. Finding them all in a stripped
   executable takes runs and fixes.
6. **Performance.** Unknown until measured. The slowdowns above are against a Zen 2 far faster per core than the Switch's
   1 GHz cores, so the Switch's own frame rate looks plausible and more does not follow. 60 FPS may also mean changing how the
   game steps its simulation, if that is tied to 30.

## Go / no-go

Run `tools/analysis/exefs_report.py` on the extracted ExeFS and check:

| Gate | Go | Rethink | Stop |
|---|---|---|---|
| G1. Built for the original Switch | No ARMv8.1+ instructions in described functions | A handful (library code chosen at run time) | Switch 2 build: new CPU features and a GPU LASRecomp does not cover |
| G2. No run-time code generation | No JIT calls or `nn::jit` | Imported, but never used offline | Needed for gameplay |
| G3. Modules | All in the ExeFS | NROs in the RomFS: each is recompiled in advance and `nn::ro` replaced | Modules downloaded or encrypted at run time |
| G4. SDK linked dynamically | `nn::` and `nvn` functions imported by name | Partly static: match by signature | Fully static *and* stripped: the cut has to move to kernel and GPU level, a far larger job |
| G5. Code can be read | Described functions cover nearly all text | Low coverage | Packed or encrypted code: out of scope |
| G6. Offline modes | Kick-Off starts without a connection | Connection only at first start | Always online |

G6 shows only partly in the report. The quickest answer is to try it on your Switch in flight mode.

## If it is a go

Fork LASRecomp's design rather than start over:

1. **Keep:** direct translation to C, guest addresses as host addresses, the cut at SDK functions, NVN replaced by name,
   Maxwell to SPIR-V.
2. **Change first:** any number of modules, a larger address layout, packed relocations, GNU hash tables, general jump
   tables. These are small and testable today.
3. **Change when the reports call for it:** exceptions, `nn::ro`, exclusive pairs.
4. **Remove:** patches, randomizer, weather, recolouring and UI. These are the parts tied to Link's Awakening.
5. **Add an intermediate representation only for speed**, after a correct baseline exists to compare with.

**Recommendation:** spend nothing on the recompiler until G1 to G5 are read. If any lands under "Stop", the project should
stop or change target.
