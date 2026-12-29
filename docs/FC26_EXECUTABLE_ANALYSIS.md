# EA SPORTS FC 26 executable analysis

29 December 2026. **Status: not started, because the game is not available.** No FC 26 file is in the repository or was
reachable from the work session. This page holds the few facts that public sources support, the open questions, and the
tool that answers each one.

## Known from public sources

| Finding | Class | Source |
|---|---|---|
| The Switch and Switch 2 versions are separate games | Confirmed | [EA, Switch 2 deep dive](https://www.ea.com/games/ea-sports-fc/fc-26/news/pitch-notes-fc26-switch-2-deep-dive), [Nintenderos](https://www.nintenderos.com/2025/08/ea-sports-fc-26-confirma-descuento-en-nintendo-switch-2-si-ya-lo-tienes-en-nintendo-switch-1-ausencia-de-cross-play-entre-estas-versiones-y-mas/) |
| FC 24 was the first EA SPORTS game on Switch to use Frostbite | Confirmed | [Nintendo, FC 24](https://nintendo.com/whatsnew/ea-sports-fc-24-a-brand-new-soccer-experience-is-coming-to-nintendo-switch) |
| FC 26 on Switch uses Frostbite as well | Probable | Follows from the line above; nothing found states it for FC 26 |
| A physical copy is an 8 GB card with a limited version; the rest is downloaded | Confirmed for "EA SPORTS FC on Switch" | [EA Help](https://help.ea.com/da/articles/ea-sports-fc/download-fc-on-nintendo-switch/) |
| Full download about 31 to 36 GB | Probable; listings disagree | [Nintendo Everything](https://nintendoeverything.com/?p=896474) 30.9 GB, [Deku Deals](https://www.dekudeals.com/items/ea-sports-fc-26) 35.54 GB |

Two of these decide whether your copy is usable:

- **It must be the original Switch version.** Switch 2 has a newer CPU, a different GPU generation and a different graphics
  API version, so LASRecomp's Maxwell translator would not apply. `exefs_report.py` shows it: ARMv8.1 or later
  instructions in described functions mean the code was not built for the Switch's Cortex-A57.
- **A card dump alone is not the whole game.** The base, the update and any downloaded content are separate NSPs. For
  a consistent executable and data set all three must be the same version.

## Unknown, and what answers it

Everything below is **Unknown** today.

| Question | Tool | Look at |
|---|---|---|
| Version, title ID, files complete | `inventory.py`, `exefs_report.py` | hashes against NCA names, NPDM title ID |
| Modules and code size | `exefs_report.py` | module table |
| Middleware and versions | `exefs_report.py` | `SDK MW+...` tags, `needs` |
| Engine | `exefs_report.py`, `romfs_report.py` | `fb::` / EASTL markers; `.toc`, `.sb`, `.cas` files |
| Linked statically or through modules | `exefs_report.py` | imports, exports, `subsdk*` |
| Modules loaded at run time | `exefs_report.py` | `nn::ro` imports; `.nro` / `.nrr` in the RomFS |
| Run-time code generation | `exefs_report.py` | kernel calls `0x4b`, `0x4c`, `0x73`, `0x77`; `nn::jit` |
| C++ exceptions | `exefs_report.py` | `__cxa_throw`, `__cxa_begin_catch`, `_Unwind_*` |
| Relocation format | `exefs_report.py` | RELR count, symbol hash |
| NVN use and features | `exefs_report.py` | names missing from, or empty in, LASRecomp |
| Shader stages and container | needs a dump at run time, or a format study | |
| Audio path | `exefs_report.py` | `nn::audio`, `nn::codec`, Opus or middleware tags |
| Network needed to boot | `exefs_report.py`, then a boot trace | sockets, `nn::nifm`, `nn::account`; services in the NPDM |
| Asset containers | `romfs_report.py` | signatures, entropy (compressed or not) |

## How to run it

Both tools need Python 3 and nothing else. They read only, and their output is counts, sizes, hashes and SDK symbol names,
with no code or assets. They work on **extracted** `exefs` and `romfs` folders. Encrypted NCAs are reported as such
and left alone: this project has no decryption step and does not handle keys.

```bash
python3 tools/extraction/inventory.py source_games --json analysis/local/inventory.json
```

```bash
python3 tools/analysis/exefs_report.py <fc26>/exefs --json analysis/reports/fc26-exefs.json
```

```bash
python3 tools/analysis/romfs_report.py <fc26>/romfs --json analysis/reports/fc26-romfs.json
```

`source_games/` and `analysis/local/` are ignored by Git; `analysis/reports/` is not. An executable report with 78 MB of code takes
about half a minute.

## Against Link's Awakening

The comparison asked for in Step 5 needs both sets of reports. The Link's Awakening side is described in
[LINKS_AWAKENING_REFERENCE_ANALYSIS.md](LINKS_AWAKENING_REFERENCE_ANALYSIS.md).
