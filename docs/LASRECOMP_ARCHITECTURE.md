# LASRecomp architecture

Read from the source in `reference/LASRecomp/` (about 95,000 lines of C, C++ and Objective-C in `runtime/`), 29 December 2026.
Paths below are relative to that folder. Items marked **[ran]** were also executed here on x86-64 Linux; the rest is
from reading the code. The runtime itself was not built or run: it needs the game's files to do anything.

## Pipeline

```mermaid
flowchart TD
    A["Extracted game files: exefs/main, exefs/sdk, romfs/"] --> B["tools/nso.py: LZ4, segments, MOD0, relocations"]
    B --> C["tools/analyze.py + gen.py: find functions, split to a fixpoint, resolve jump tables with Unicorn"]
    C --> D["tools/lifter.py + simd_c.py: one AArch64 word -> C"]
    P["tools/patches.py: 103 patched sites, 32 hooks (Link's Awakening only)"] --> D
    D --> E["generated/*.c: one C function per guest function + address table"]
    E --> F["clang -O1 -march=x86-64-v3 -> lasgame.so"]
    F --> G["runtime/loader.c: map NSOs at fixed addresses, relocate, bind imports"]
    G --> H["kernel.c, ipc.c, services/, hle/: the Switch's OS"]
    G --> I["nvn/: 515 NVN entry points -> recorded command lists"]
    I --> J["nvn/maxwell/translate.c: Maxwell -> GLSL -> SPIR-V (shaderc)"]
    J --> K["nvn/vulkan/: Vulkan 1.3"]
    H --> L["Native Linux application (SDL3 window, input, audio)"]
    K --> L
```

## 1. Finding functions (`tools/gen.py`)

Function starts come from, in this order: `.eh_frame_hdr`, exported function symbols, base-relative relocations that
point into the text, `BL` targets, `ADR` results and `ADRP`+`ADD` pairs. Text is cut at every start. A branch that
leaves its function makes a new start, and this repeats until nothing changes. Nothing is thrown away: bytes that are
not code become traps if ever reached.

**Jump tables.** `br xN` is resolved by finding the `cmp #N` / `b.hi` guard and running the table arithmetic in Unicorn
for each index. If that fails but the target looks computed, every instruction of the function becomes a `switch`
label: still correct, but large and slow. Any other `br` is a tail call through the dispatcher.

## 2. Translation (`lifter.py`, `simd_c.py`)

- Direct translation, instruction by instruction, to C. There is no intermediate representation; clang does the optimising.
- Guest registers live in memory in a `Cpu` struct (`runtime/cpu.h`), passed to every function. Flags are packed NZCV,
  computed eagerly.
- Guest `BL` is a C call and guest `RET` is a C `return`. Tail branches use `musttail`.
- Guest addresses **are** host addresses: plain loads and stores, no translation.
- FP / SIMD on x86-64 goes through portable C helpers (`simd.h`, `simd_fp.h`) covering ARMv8.0-A, crypto and CRC32.
  **[ran]** its differential test against Unicorn's Cortex-A57: 31,992 cases, 0 failures. FPSR's cumulative exception
  bits are not modelled.
- `LDXR`/`STXR` become load + compare-and-swap. Barriers become sequentially consistent fences. x86's memory model is
  stronger than ARM's, so plain accesses need nothing further.
- Not translated (a trap at run time): exclusive pairs, ARMv8.1+ atomics, pointer-authenticated branches, FP16 arithmetic,
  dot product.

## 3. Address mapping (`rt.h`, `loader.c`, `dispatch.c`)

A 12.5 GB window at `0x70_0000_0000`:

| Region | Offset | Notes |
|---|---|---|
| `main` | `+0x0` | |
| `sdk` | `+0x400_0000` | so `main` with its BSS must fit in **64 MB** |
| Host function stubs | `+0x8000_0000` | fake addresses, 16 bytes each |
| Alias region | `+0x1_0000_0000` | |
| Stacks | `+0x2_0000_0000` | |
| Heap | `+0x2_4000_0000` | up to 3.25 GB |

Indirect calls look up `guest address -> C function` through a 4,096-entry per-thread cache backed by a binary search over
**two** tables. The loader takes exactly `main` and `sdk`, and handles `ABS64`, `GLOB_DAT`, `JUMP_SLOT` and `RELATIVE`
relocations. An import is bound to a host function if there is one, else to the guest SDK, else to a stub that logs and
returns 0.

## 4. Switch platform layer

| Area | Where | State |
|---|---|---|
| Kernel calls | `kernel.c` | Threads (host threads; core affinity ignored), mutexes, condition variables, address arbiters, events, shared and transfer memory, heap, `GetInfo` |
| IPC | `ipc.c` | HIPC / CMIF parsing, domains, sessions. Unknown services get a stub that logs and says OK |
| Services | `services/` | 21 names: `fsp-srv`, `hid`, `audren:u`, `audout:u`, `appletOE`, `acc:u0`, `time:*`, `set`, `nfp:user`, `pctl*`, `aoc:u` ... No sockets, TLS, network interface or friends |
| SDK functions replaced | `hle/` | Pads, vibration, shared font, `nn::vi`, `movie::` (video through FFmpeg), software keyboard, heap wrappers; `libc.c` swaps in the host's `memcpy` and friends |
| Audio | `services/audio.c` | CPU mixer (PCM16, ADPCM, sub mixes) modelled on Ryujinx's MIT code, output through SDL3. **Effects and splitters are not implemented** (its own comment) |
| RomFS | `romfs_build.c` | Builds the image layout from a folder; data is read from the files on demand |

## 5. Graphics

- `nvnBootstrapLoader` / `nvnDeviceGetProcAddress` hand out host functions by name: **515 NVN entry points**, 87 of
  which are empty. The empty ones include tessellation, transform feedback, conditional rendering, separate
  samplers, tiled caching and indirect-count draws. Ordinary indirect draws and compute dispatch are implemented.
- Command buffers are recorded into host structures and executed on a render thread. Maxwell command words are never
  parsed: only the NVN API is supported.
- `maxwell/translate.c` (3,548 lines) turns Maxwell machine code into GLSL, then shaderc makes SPIR-V. It has vertex,
  fragment and compute stages. Geometry and tessellation stages are recognised (`objects.c:732`) but every Vulkan
  pipeline is built from two stages. **[ran]** its operation and control-flow tests pass; 103 of 103 test shaders compile
  to SPIR-V that `spirv-val` accepts for Vulkan 1.3.
- Textures are deswizzled from Tegra block-linear layout. BC goes to the GPU; ASTC is decoded on the CPU where the
  GPU lacks it, as desktop AMD GPUs do.
- Pipelines are built before play from `shader_variants.txt` (2,175 pipeline records naming 1,855 shaders by hash). The
  shaders are found in Nintendo's BNSH containers in the player's files.

## 6. Build

A `Makefile`, not CMake. Generated C is built at `-O1` with `-fno-strict-aliasing`, in 178 (`sdk`) and 538 (`main`) files cut
at fixed addresses. In releases this happens on the player's machine with a bundled compiler, so no game code ships.

## 7. What can be reused

| Component | Verdict for FC 26 |
|---|---|
| `lifter.py`, `simd_c.py`, `cpu.h`, `simd.h`, `simd_fp.h` | **Reuse.** Not tied to the game; verified here on x86-64 |
| `gen.py` function discovery and emitter | **Adapt.** Drop patches and randomizer code, allow any number of modules, add more jump table forms |
| `nso.py`, `loader.c` | **Adapt.** Add DT_RELR and DT_GNU_HASH, more modules, a bigger layout |
| `kernel.c`, `ipc.c` | **Adapt.** Generic; hard-coded title ID; calls to add once the game's are known |
| `services/` | **Adapt.** Each is "enough for this game" |
| `nvn/objects.c`, `cmdbuf.c`, `formats.c`, `tegra.c`, `bc.c`, `astc.c` | **Reuse, then extend** |
| `nvn/maxwell/translate.c` | **Reuse, then extend.** Contains a few fixes for this game's own shaders (for example the program counter tests at line 963) |
| `nvn/vulkan/` | **Adapt.** Weather, snow and recolouring are woven into `exec.c` |
| `shader_prep.c` | **Idea only.** Relies on BNSH |
| `patches.py`, `game_addresses/`, most of `hle/`, `ui/`, `rando/`, `nvn/recolour*`, `weather*` | **Link's Awakening only** |

### Missing for a different game

1. **DT_RELR** relocations are ignored without a warning, by the generator and the loader. **[ran]** On a test module
   with 8 packed pointers LASRecomp's reader sees none. A newer toolchain that uses them would leave those pointers wrong.
2. **DT_GNU_HASH** is not read: a module without `DT_HASH` appears to have no symbols, so nothing links.
3. **C++ exceptions** cannot be caught. `hle/warp.c`, above `__cxa_throw`: "recompiled code can't unwind to a catch". Any throw ends the game.
4. **Run-time modules** (`nn::ro`, NRO files) and **run-time generated code** have no support.
5. More than two modules; a `main` over 64 MB; anything beyond the layout in section 3.
6. Geometry and tessellation shaders, transform feedback, conditional rendering, audio effects.
7. Networking services.

## 8. Licences

LASRecomp is MIT and its notice must stay with copied code. The audio renderer and shader structuring code derive from
Ryujinx (MIT). The generator uses **Unicorn, which is GPL-2.0**: fine as a development tool, but shipping a
generator that bundles it brings GPL terms. The randomizer's Keystone (GPL-2.0) is not needed here.
