# Handoff: working on the PC that has the game

For a Claude Code session that runs on the PC itself. Read it after `AGENTS.md`, then the end of [ROADMAP.md](ROADMAP.md), where every start is recorded.

## Where things are

| | On the PC | In the container |
|---|---|---|
| Project | `~/fc26/project` | `/work/project` |
| Game files | `~/fc26/game` | `/work/game` |
| Access to the display | `~/fc26/xauth` | `/work/xauth` |

The container is `fc26-play` (podman, Ubuntu 24.04, clang 18.1.3, Mesa 25.2.8). Claude Code runs outside it, on SteamOS, which has no compiler: edit files and
use Git outside, build and run inside. `.venv` belongs to the container.

```bash
podman start fc26-play
podman exec -w /work/project fc26-play .venv/bin/python tests/game/start_game.py ../game --window
```

After the PC was restarted, first `cp "$XAUTHORITY" "$HOME/fc26/xauth"` in a terminal on the desktop. A start ends when its window is closed; it can run for many
minutes, so run it in the background. Somebody has to be at the PC to play into the match.

What a start leaves, all ignored by Git: `start-report.txt`, `start.log` and `pictures/` below `generated/game/`. Compiled shaders are in `generated/game/shaders/compiled/`.

## What not to do

- What Claude Code opens is sent to Anthropic. The user's rule is that game code and assets are not uploaded. So do not open, print or search with visible results: the
  game files, `extracted/`, the translated C code and the shaders' text in `generated/`. Programs may read them, and their reports (kinds, counts, addresses, values) may be
  read. If the code itself seems necessary, ask the user first and say which part.
- Never change the game files. Never commit them, reports, pictures or anything in `generated/`: the repository is public.
- `reference/LASRecomp/` stays as it is. Its files are corrected on copies: `CORRECTIONS` in `tests/support/runtime_build.py`.
- No circumventing of encryption, no online services, no leaked SDK material, no code from GPL emulators.
- No pull request and no change to Git's history unless asked. A feature counts as done when its check has run.

## State after the thirty-fourth start

A live match runs for more than ten minutes at mostly 18 to 20 frames a second, with its overlay. The 3D scene and the main menu's background are black.

- Confirmed: shapes and depth are right. The scene's target (1280x720, format 0x3f) gets exactly 0 from 259 draws that shade 19.9 million places.
- Confirmed: the one-texel brightness texture (format 0x29) is NaN. It is written by `20f51c052663d8e.comp` and `6cac4edf2c2e8b5.comp`, out of its own last value.
- Confirmed: `389c47ee20c6b0d6.frag` (256x1, in the menu) gives NaN in all channels and reads no real texture. `c17efe76a019058.comp` gives 0 from a source that is fine.
- Probable: a NaN that is drawn to format 0x3f shows as 0, and all of it goes back to one bad constant, such as the exposure that the processor hands to every shader.
- Looked at and found harmless: LASRecomp's own rule for constants 0x240 and 0x244 of buffer 4; its colour table, which shares binding 19 with our table of memory; constant
  0x644 of vertex shaders, which stays 0 because Vulkan's instance number has the base in it already.
- Not run on the game yet (commit 2fc463d): the tracer (`[trace]` in the report) and multiplications in which 0 wins (`DNZ`).

## Next

1. Start the game, play into the match, stay for four minutes, close the window.
2. Read `[trace]` in the report. The first line with "for the first time" and the first line marked "begins here" are the ones that count.
   - A constant that is NaN or 0: find who writes it. If the processor does, the cause may be in the translated game code or in what the runtime answers; if the card does,
     in a copy or computation before it.
   - A calculation: its translation in `translate.c` (through `CORRECTIONS`) or `runtime/graphics/maxwell_extra.inc`, with a test in `tests/graphics/run_shaders.py`.
   - A texture: what made it, from the `[frame]` lines.
3. `[shaders] ... multiply so that 0 wins` says whether the game uses `DNZ`.
4. When the scene shows: a first run on the Steam Deck, then speed. Functions that take the most time: `main+0x132fcf4`, `main+0x5f65b50`, `main+0xa063d58`, `main+0xa105550`.

## Good to know

- Changing `run_game.CFLAGS`, `generate.VERSION` or a header in `runtime/include` compiles the whole game again. Changes in `runtime/graphics` take seconds.
- A change to the translator gives shaders new names and builds them and their pipelines once more.
- All checks: `ctest` (see `README.md`), two to three minutes. The drawing test runs on a driver that uses the processor; a fault of the real card shows only in the game.
- Open besides: audible sound, geometry and tessellation shaders, targets with layers and samples, 20 missing NVN functions, 8,692 uses of texture numbers without a texture.
