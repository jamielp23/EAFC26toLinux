# EA SPORTS FC 26 executable analysis

29 December 2026. Based on two reports that the owner of the game made from their own extracted copy with
`exefs_report.py` and `romfs_report.py`. The reports hold counts, sizes, hashes and SDK symbol names. Nobody but the owner
has handled the game's files.

Legend: **Confirmed** = read from the files. **Probable** = inferred, with the reason given. **Unknown** = open.

## In short

- One very large program, about 8 times the code of Link's Awakening, on Frostbite.
- It reaches the system through Nintendo's SDK by name. That is the cut LASRecomp's method needs.
- Rendering sits in a module of its own, loaded from the RomFS.
- No run-time code generation. No C++ exceptions imported.
- `main` has almost no frame descriptions, so its functions have to be found another way.

## Identity

| Fact | Value | Class |
|---|---|---|
| Title ID | `01004FF021942000` | Confirmed |
| Build ID of `main` | `c4d335206d970e7386747a27f650d905` | Confirmed |
| Nintendo SDK | 19.3.3, 64-bit, with NVN | Confirmed |
| Files undamaged | All segment hashes of `main`, `rtld` and `sdk` match | Confirmed |
| Made for the original Switch | The SDK carries NVN 19.3.3, its 32,095 described functions use no ARMv8.1+ instruction, and the size fits the Switch listing, not the Switch 2 one | Probable |
| Full game, not only the card's limited version | RomFS of 37.8 GB (35.2 GiB) against [35.4 GB listed by Nintendo](https://ec.nintendo.com/AU/en/titles/70010000091348) | Probable |
| ExeFS and RomFS are the same version | | Unknown |

## Modules

| Module | Where | Code | Read-only | Data + BSS | Imports | Exports | Packed relocations |
|---|---|---|---|---|---|---|---|
| `main` | ExeFS | 176.7 MB | 10.6 MB | 26.2 MB | 768 | 50 | 1,184,959 |
| `sdk` | ExeFS | 6.6 MB | 5.2 MB | 1.2 MB | 8 | 22,998 | 14,682 |
| `rtld` | ExeFS | 8 KB | 4 KB | 8 KB | 2 | 0 | 39 |
| one `.nro` | RomFS | 0.96 MB file | | | | | Not read yet |
| one `.nrs` | RomFS | 11.9 MB file, an ELF | | | | | Not read yet |

- There is no `subsdk` module. `main` names the renderer as a library it needs:
  `RenderCore2/nx-arm64-clang-retail/bin/Engine.Render.Core2.PlatformNvn.nrs`. Confirmed.
- The `.nro` is that renderer, and the `.nrs` is the same module before conversion. Probable: there is one of each, and the
  names match. If the `.nrs` still has its symbol table, it will help a great deal.
- One `.nrr` file lists the modules the game may load, so the set is fixed and can be recompiled in advance. Confirmed that it exists;
  its contents are not read yet.

## Code

| Question | Finding | Class |
|---|---|---|
| Can it be read? | Yes. Hashes match, about 1.2 million pointers decode, and `main` as a whole compresses to 56%, which encrypted code would not | Probable |
| Function descriptions | 400, for 0.3% of `main`. 197,823 more addresses in the code are pointed at from data | Confirmed |
| Run-time code generation | None. The process may not call `CreateCodeMemory`, `ControlCodeMemory`, `SetProcessMemoryPermission` or `MapProcessCodeMemory`, has no `jit:u` access and imports no `nn::jit`. `sdk` contains a wrapper for the first, which the process has no permission to use | Confirmed |
| C++ exceptions | `main` imports no throw, catch or unwind function | Confirmed |
| `setjmp` / `longjmp` | Imported by `main`. LASRecomp has no replacement for them | Confirmed |
| ARMv8.1+ instructions in `main` | None among the 0.3% that the first scan covered | Unknown for the rest |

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
| Online | `nn::socket`, `nn::nifm`, `nn::account`, `nn::friends`, `nn::ec`, `nn::web`; 1,414 mentions of Blaze, EA's online service | Heavy. Must be able to say "no connection" everywhere |

The process may open 49 services. 36 of those are not in LASRecomp, but permission is not use: many are never opened,
and some, such as `vi:u` and `nvdrv`, LASRecomp replaces one level higher.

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
| Function descriptions | Yes, its generator depends on them | 0.3% | New function discovery |
| Relocations | Plain | Packed (RELR) | LASRecomp ignores these without a word |
| Modules recompiled | 2 | 3 | Loader for any number, plus `nn::ro` |
| NVN | Called from `main` | In its own module | Cleaner than Link's Awakening |
| Shaders | Nintendo containers | Frostbite data | Collect while running, instead of beforehand |
| Audio | Audio renderer | Finished PCM | Simpler |
| Exceptions | Used in places | Not imported | Simpler |
| Network | None | Heavy | New |
| Assets | 3,836 files | 37.8 GB in 307 files | No conversion in either |

The Link's Awakening column comes from LASRecomp's source, not from the game's files.

## Still open, and what answers it

A second run of the improved `exefs_report.py` answers all but the last two:

1. ARMv8.1+ instructions anywhere in `main`.
2. How many functions can be found, and what the indirect branches are.
3. Which NVN functions the renderer really calls, and which of them LASRecomp lacks.
4. Whether the `.nrs` still has symbols.
5. Whether Kick-Off works without a connection. Try it on the Switch in flight mode.
6. Shader stages in use. Needs the renderer running, or a study of the Frostbite data.

```bash
python3 tools/analysis/exefs_report.py <fc26>/exefs --romfs <fc26>/romfs --json fc26-exefs-2.json
```
