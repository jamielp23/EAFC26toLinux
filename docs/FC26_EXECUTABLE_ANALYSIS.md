# EA SPORTS FC 26 executable analysis

29 December 2026. Based on three reports that the owner of the game made from their own extracted copy with
`exefs_report.py` (twice) and `romfs_report.py`. The reports hold counts, sizes, hashes and SDK symbol names. Nobody but the owner
has handled the game's files.

Legend: **Confirmed** = read from the files. **Probable** = inferred, with the reason given. **Unknown** = open.

## In short

- One very large program, about 8 times the code of Link's Awakening, on Frostbite.
- It reaches the system through Nintendo's SDK by name. That is the cut LASRecomp's method needs.
- Rendering sits in a module of its own, loaded from the RomFS.
- No run-time code generation. No C++ exceptions imported.
- `main` has almost no frame descriptions, but 260,538 function starts can be found without them.
- No instruction newer than the original Switch's CPU anywhere in `main`.
- The renderer comes with a second copy that still has its symbols.

## Identity

| Fact | Value | Class |
|---|---|---|
| Title ID | `01004FF021942000` | Confirmed |
| Build ID of `main` | `c4d335206d970e7386747a27f650d905` | Confirmed |
| Nintendo SDK | 19.3.3, 64-bit, with NVN | Confirmed |
| Files undamaged | All segment hashes of `main`, `rtld` and `sdk` match | Confirmed |
| Made for the original Switch | All 44,163,144 instruction words of `main` were scanned: none is from ARMv8.1 or later | Confirmed |
| Full game, not only the card's limited version | RomFS of 37.8 GB (35.2 GiB) against [35.4 GB listed by Nintendo](https://ec.nintendo.com/AU/en/titles/70010000091348) | Probable |
| ExeFS and RomFS are the same version | The renderer in the RomFS has the name `main` asks for, and every import resolves between the two. A mix of card and update could still pass that | Probable |

## Modules

| Module | Where | Code | Read-only | Data + BSS | Imports | Exports | Packed relocations |
|---|---|---|---|---|---|---|---|
| `main` | ExeFS | 176.7 MB | 10.6 MB | 26.2 MB | 768 | 50 | 1,184,959 |
| `sdk` | ExeFS | 6.6 MB | 5.2 MB | 1.2 MB | 8 | 22,998 | 14,682 |
| `rtld` | ExeFS | 8 KB | 4 KB | 8 KB | 2 | 0 | 39 |
| `Engine.Render.Core2.PlatformNvn.nro` | RomFS | 0.72 MB | 0.20 MB | 0.09 MB | 82 | 559 | 3,498 |

- There is no `subsdk` module. `main` names the renderer as a library it needs:
  `RenderCore2/nx-arm64-clang-retail/bin/Engine.Render.Core2.PlatformNvn.nrs`. Confirmed.
- The `.nro` is that renderer. The 11.9 MB `.nrs` next to it is the same module (same build ID) as an ELF file that still has its
  symbols: 6,892 of them, 1,992 for functions. Confirmed. The names make the most important module readable.
- The one `.nrr` file, which lists the modules the game may load, holds a single entry: the renderer's hash. So the set is
  fixed and can be recompiled in advance. Confirmed.
- Every import of every module is exported by another. Confirmed.
- The renderer has 2 thread-local descriptors (TLSDESC), a relocation LASRecomp does not handle. Confirmed.

## Code

| Question | Finding | Class |
|---|---|---|
| Can it be read? | Yes. Hashes match, about 1.2 million pointers decode, and `main` as a whole compresses to 56%, which encrypted code would not | Probable |
| Function descriptions | 400, for 0.3% of `main` | Confirmed |
| Functions found without them | 260,538 starts: 191,170 pointed at from data, 58,423 called, 10,945 addressed in code. 99.8% directly follow the end of another function. Of the 400 described ones, 84% were found, before following branches | Confirmed |
| Run-time code generation | None. The process may not call `CreateCodeMemory`, `ControlCodeMemory`, `SetProcessMemoryPermission` or `MapProcessCodeMemory`, has no `jit:u` access and imports no `nn::jit`. `sdk` contains a wrapper for the first, which the process has no permission to use | Confirmed |
| C++ exceptions | `main` imports no throw, catch or unwind function | Confirmed |
| `setjmp` / `longjmp` | Imported by `main`. LASRecomp has no replacement for them | Confirmed |
| ARMv8.1+ instructions in `main` | None | Confirmed |
| Words LASRecomp cannot translate | 184,593 (0.42%): 183,196 are padding or data, 1,395 are 128-bit exclusive pairs (`LDXP` / `STXP`), 2 are odd encodings to look at | Confirmed |
| Atomics | 389,127 exclusive loads and stores, 73,985 barriers. `main` makes no system call itself | Confirmed |
| Indirect branches | 27,304 calls through a pointer in tail position, 7,909 jump tables (5,253 with 8-bit entries, 1,739 with 16, 394 with 32, 523 with 64), 715 import stubs, 680 not recognised by the scan | Confirmed |

## What `main` asks of the system

Of its 768 imports, 9 are not in `sdk`. All 9 are NVN function pointers, so they must come from the renderer module.

| Area | Finding | Meaning |
|---|---|---|
| Graphics | No NVN name in `main`; 9 pointers (memory pools, one texture read) through the renderer | The NVN work is confined to a module of under 1 MB |
| Audio | Only `AudioOut` and `AudioIn`; no audio renderer | The game mixes its own sound. The runtime only has to play finished PCM, and LASRecomp's missing effects do not matter |
| Speech and music | `nn::codec` Opus, software and hardware | The software decoder can run as guest code; the hardware one needs a replacement |
| Video | VP8 / VP9 names in `main`, no Nintendo movie library | The game decodes its own video. Probable |
| Threads | `nn::os` and pthreads, with core masks and priorities | More than Link's Awakening uses |
| Memory | `AllocateMemoryPages`, `AllocateAddressRegion` | Engine-managed memory over a large address range |
| Input | Pads, touch, gestures, vibration | |
| Storage | Saves, add-on content, cache storage, temporary storage | Cache and temporary storage are not in LASRecomp |
| Online | `nn::socket`, `nn::nifm`, `nn::account`, `nn::friends`, `nn::ec`, `nn::web`; 1,414 mentions of Blaze, EA's online service | Heavy. Must be able to say "no connection" everywhere. Kick-Off works offline on the owner's Switch |

`main` announces its thread-local variables (4,360 bytes, 20 of them with initial values) to the SDK's C library with the borders of
its sections, seen when it started. Confirmed.

The process may open 49 services. 36 of those are not in LASRecomp, but permission is not use: many are never opened,
and some, such as `vi:u` and `nvdrv`, LASRecomp replaces one level higher.

## What the renderer asks of NVN

- Its strings name **536** NVN functions. That is the most it can use. LASRecomp knows 513 of them; the other 23 are mainly
  deferred binding (6), checkpoints (8) and a few queries. Confirmed.
- It was seen to use 223, and `main` 9. **These counts are too low**: the scan missed uses where several function pointers
  share one base register, `nvnQueueSubmitCommands` among them. The tool is fixed; the reports were made before that.
- LASRecomp has an entry for every function seen in use, but 26 of the entries do nothing. Most are clean-up and debug labels. The ones
  that can matter: conservative rasterisation, depth clamp, patch size, stencil cull criteria, sample locations and
  invalidating mapped memory.
- Setting the patch size suggests tessellation. Whether the game draws with it is Unknown.

## Engine and data

**Frostbite: Confirmed.** 223 `.toc` files all start with Frostbite's `00 D1 CE 01`, 72 `.cas` files hold 37.7 of the 37.8 GB,
and `main` contains the name 30 times along with EASTL. The `.cas` data is dense (7.65 bits per byte), as compressed
data is; `main` mentions Oodle, zstd and LZ4. The original code reads these files, so they need no conversion.

There is no Nintendo shader container (`.bfsha`) as a file. The shaders are therefore somewhere in the Frostbite data. Probable.

## Against Link's Awakening

| | Link's Awakening | FC 26 | Effect |
|---|---|---|---|
| Code in `main` | about 21 MB | 176.7 MB | 8 times the build work |
| Image of `main` | 29 MB | 204 MiB | Does not fit LASRecomp's 64 MB window |
| Function descriptions | Yes | 0.3% | Functions must be found from calls, pointers and branches |
| Relocations | Plain | Packed (RELR) | LASRecomp ignores these without a word |
| Modules recompiled | 2 | 3 | Loader for any number, plus `nn::ro` |
| NVN | Called from `main` | In its own module | Cleaner than Link's Awakening |
| Shaders | Nintendo containers | Frostbite data | Collect while running, instead of beforehand |
| Audio | Audio renderer | Finished PCM | Simpler |
| Exceptions | Used in places | Not imported | Simpler |
| Network | None | Heavy | New |
| Assets | 3,836 files | 37.8 GB in 307 files | No conversion in either |

The Link's Awakening column comes from LASRecomp's source, not from the game's files.

## Translated on the owner's PC

First run of `tests/game/run_game.py`, 29 December 2026, desktop PC with 16 threads. Confirmed:

| Module | Functions | Jump tables resolved | Jumps left to the slow fallback | Untranslated instructions |
|---|---|---|---|---|
| `main` | 279,615 | 7,389 of 7,403 (99.8%) | 14 | 2 |
| `sdk` | 40,213 | 602 of 604 | 2 | 1 |
| renderer | 1,692 | 131 of 132 | 1 | 2 |

Second run, the same day. Confirmed:

- 19,461 of 19,461 runs equal to the emulated Cortex-A57, over 7,173 functions of the 20,000 sampled; no function differs.
  12,137 of the others need real arguments, 665 make a system call or trap, 25 run too long.
- The three modules load and link with no unresolved import. Two thread-local descriptors are not handled yet.
- Translating takes 81 seconds, compiling 24 minutes; 914 MB of program.
- 23 of the 3,773 files of `main` did not compile: clang 18.1 itself crashed (code 139) with 26.7 GB of memory free.

Third run, the same day. Confirmed:

- All files compile. The 23 needed `-O0`; a 1 GB stack did not help. 1,074 MB of program. Again 19,461 of 19,461 runs equal.
- The crash is inside clang, in the steps that assign registers: 18 times in the machine instruction scheduler, 4 times in the greedy
  register allocator, once in the register coalescer. Neither memory nor stack is the cause.

Unknown: what in those 23 functions sets it off; no library reproduces it. The files run slower than the rest, which matters
only if one of them turns out to be hot. To be looked at again with a profile, or with a newer clang.

## Still open, and what answers it

1. The exact list of NVN functions in use: a third run of `exefs_report.py`. Useful before milestone 4, not needed sooner.
2. Which shader stages are in use, and the shaders themselves: the renderer running, or a study of the Frostbite data.
3. Whether the ExeFS comes from the card or from the update. The RomFS must be from the same one.
4. Whether the 5 untranslated instructions can be reached, and how much memory translating takes: the next run reports both.
