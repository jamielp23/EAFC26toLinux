# Link's Awakening reference analysis

29 December 2026. **The Link's Awakening NSP is not in the repository**, in any branch, commit or release, and no copy was
reachable from the work session. So nothing here comes from the game's own files. It is what LASRecomp's source proves
about them, because that source only works if these things are true. What still needs the files is listed at the end.

Legend: **Confirmed** = stated or enforced by LASRecomp's code. **Hypothesis** = inferred.

## The game's files

| Fact | Status | Evidence |
|---|---|---|
| ExeFS holds six files: `main`, `main.npdm`, `rtld`, `sdk`, `subsdk0`, `subsdk1` | Confirmed | `runtime/game_addresses.h:69` |
| Title ID `01006BB00C6F0000` | Confirmed | `runtime/kernel.c`, `GetInfo` 18 |
| Build IDs of `main`: `AE16F71E...` (1.0.0), `909E904A...` (1.0.1 and 1.1.0) | Confirmed | `runtime/game_addresses/versions.h` |
| `main` has about 21 MB of code, `sdk` about 5.5 MB | Confirmed (lower bound) | last file cut in `tools/chunk_bounds.py`: `0x1421840`, `0x53e7f0` |
| Loaded images: `main` 29 MB, `sdk` 13 MB | Confirmed | comment in `runtime/rt.h` |
| RomFS has 3,836 files per version | Confirmed | `runtime/game_addresses/romfs_files.h` |
| Shaders are precompiled Maxwell code in BNSH containers (`.bfsha`, `.ptcl`, `.arc`, and in `main`) | Confirmed | `runtime/nvn/shader_prep.c:278` |
| `subsdk0` / `subsdk1` hold the NVN driver and media library | Hypothesis | never loaded, while `nvn*`, `nv::` and `movie::` are all replaced by host code |

## The seven questions

1. **Which sections are translated?** The whole text segment of `main` and `sdk`. `rtld`, `subsdk0` and `subsdk1` are neither
   translated nor loaded; `runtime/main.c` does rtld's work (constructors, start-up). Confirmed.
2. **Which functions are replaced?** By name: 515 NVN functions, 9 C library routines (`hle/hle_symbols.txt`) and about 70
   SDK functions (`hle/*.c`: pads, `nn::vi`, `movie::`, shared fonts, heaps, keyboard). By address: 103 patched
   instructions and 32 hook sites in `main`. Most of those serve added features such as widescreen and the randomizer. A few
   work around limits of the recompiler, for example `NO_HANDLER_SITES`, which jumps straight to the game's catch
   block where the game would have thrown. Confirmed.
3. **Which services are reimplemented?** 21 service names and 43 kernel calls. The guest's own `sdk` still runs for
   everything else and reaches the host through those. Confirmed.
4. **How are addresses mapped?** Guest address = host address, `main` at `0x7000000000`, `sdk` 64 MB above it; a
   sorted table maps each function start to its C function. Confirmed.
5. **How are shaders translated?** Maxwell machine code to GLSL to SPIR-V, before first play for the 2,175 known pipeline
   states, else at first use. Confirmed.
6. **How are assets read?** The game's own file code runs unchanged on a RomFS image that the runtime lays out over the
   extracted folder. No conversion. Textures are deswizzled as they are uploaded. Confirmed.
7. **How is it compiled and linked?** 716 C files, `clang -O1`, one shared library that the application loads, checked
   against the game's build ID. Confirmed.

## What this teaches

- Cutting at the **SDK's named functions**, not at hardware registers, is what keeps this feasible. It needs the SDK's
  dynamic symbols: `main` imports them by name.
- The recompiler is the small part: 3,800 lines against more than 40,000 for graphics.
- Asset formats did not have to be understood, because the original loader code runs.
- It is tuned to one game: two modules, almost no C++ exceptions, no networking, two shader stages.

None of this says FC 26 has the same structure.

## Still to be done with the files

```bash
python3 tools/extraction/inventory.py source_games
```

```bash
python3 tools/analysis/exefs_report.py <links-awakening>/exefs --json analysis/reports/la-exefs.json
```

The second report gives the baseline: function counts, instruction mix, kernel calls, NVN names, unresolved imports. For
a game known to work, every "gap" it lists is a harmless one, which makes it the yardstick for reading FC 26's.
