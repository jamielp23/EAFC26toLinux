# Running the game check on SteamOS

What it does: translates the game's program to C, compiles it for x86-64, loads it, and compares thousands of its functions with
the original on an emulated Switch processor. It does not start the game.

SteamOS keeps its system files read-only, so the tools go into a container with Ubuntu. Nothing on the system itself changes.
Needs about 10 GB of free disk space, and an internet connection for the set-up.

## 1. Files

Make a folder `fc26/game` in your home folder and put three files in it, all from the same version of the game:

| File | From |
|---|---|
| `main` | ExeFS |
| `sdk` | ExeFS |
| `Engine.Render.Core2.PlatformNvn.nro` | RomFS |

The rest of the ExeFS may be there too. The check needs no other RomFS files. Starting the game (section 5) needs all of them, about 38 GB:
put the whole RomFS in `fc26/romfs`, next to `fc26/game`, with its folders as they are. It must belong to the same version.
One of them, `.nrr`, begins with a dot, so file managers hide it: check that it came along (`ls -A fc26/romfs`).

## 2. Container

In Desktop Mode, open Konsole:

```bash
podman run -it --name fc26-gpu --device /dev/dri -v "$HOME/fc26:/work" -w /work docker.io/library/ubuntu:24.04 bash
```

The prompt now begins with `root@`. That is the container; it sees only the folder `fc26` and, because of `--device /dev/dri`, the graphics
card. A container cannot be given the card later. If you have an older one named `fc26`, make this new one beside it: everything that was
built is in the folder `fc26` and is used again, so only the next command is needed, not the two after it.

```bash
apt update && apt install -y git clang lld python3-venv glslang-tools spirv-tools libvulkan-dev mesa-vulkan-drivers vulkan-validationlayers libopus0
```

```bash
git clone -b claude/funny-turing-jk08uc https://github.com/jamielp23/EAFC26toLinux project
```

```bash
cd project && python3 -m venv .venv && .venv/bin/pip install lz4 capstone unicorn
```

## 3. Run

```bash
.venv/bin/python tests/game/run_game.py ../game
```

If it is stopped, the same command goes on where it was. `--jobs 8` compiles fewer files at once, if the PC becomes too slow to use or
runs out of memory.

If files fail to compile, they are tried again at the end, one at a time, with more stack and then without optimisation. If one still fails, the check goes on without it and the report
says why.

## 4. Result

`fc26/project/generated/game/report.json`. It holds counts, times, addresses and register values. **Do not share anything else from
that folder** (except `start-report.txt` and, if you like, the sheet of pictures, see below): it is made from the game's code.

## 5. First start of the game

After the check above has compiled everything:

```bash
.venv/bin/python tests/game/start_game.py ../game
```

This starts the translated game for at most a minute (`--seconds=180`: three). No window opens (see "In a window" for that). The game is drawn all the same, and a picture is kept every
ten seconds: `generated/game/pictures/sheet.png` shows them all, small. They are pictures of the game, so they stay on your computer unless you decide to share them.
The report is `fc26/project/generated/game/start-report.txt`. It holds names of functions, services and game files,
addresses, counts, and what the game itself prints. After a crash it also names the operation
that crashed and where its address came from: `[place]` lines near the top, at most eight single operations of the game's code.
`[look]` lines, at most eight more, do the same for a graphics command without an address. `[names]` lines, at most 400, say what the game
was busy with at the end: for a function that was running, up to four of the short texts it uses, such as names of parts of the game or messages. Game files are only read. Saves go to `generated/game/saves`.

The game's shaders are translated on the way, to `generated/game/shaders`, and checked if `glslang-tools` and `spirv-tools` are installed
(only the counts and the compiler's messages reach the report). **Do not share that folder.** The first start with drawing takes
longer to get going, because each shader is compiled once.

| Added to the command | What it does |
|---|---|
| `--draw=no` | Draws nothing, as before |
| `--draw=checked` | Lets Vulkan's validation layer look over every step. Slower |
| `--draw=copied` | The same, and copies the game's memory for each use instead of using it in place. Very slow |
| `--every=2` | A picture every two seconds (at most 150) |
| `--press=40:A,60+20:PLUS` | Presses A after 40 seconds, and + after 60 seconds and then every 20. A picture follows two seconds after each. Also B, X, Y, L, R, ZL, ZR, MINUS, UP, DOWN, LEFT, RIGHT, LSTICK, RSTICK |
| `--story=250` | From how many draws on a frame is written down step by step, four at most (`pictures/story-*.png`, `[frame]` in the report). Shaders that gave black or no numbers in it are then followed step by step (`[trace]`) |
| `--look=960,540+100,50` | For those places of the picture (1920 by 1080, from the upper left): which draws change them in the frame after each picture, with which colours, shader and textures. `[pixel]` lines in the report |

## 6. In a window

A container is given the screen when it is made, so this needs another one beside the old. What was built is in the folder `fc26` and is used again.
Connect a controller first, if you want to use one: the container only knows those that are there when it is made. In Desktop Mode, in Konsole:

```bash
cp "$XAUTHORITY" "$HOME/fc26/xauth"
```

```bash
podman run -it --name fc26-play --hostname "$(uname -n)" --device /dev/dri --device /dev/input -e DISPLAY -e XAUTHORITY=/work/xauth -v /tmp/.X11-unix:/tmp/.X11-unix -v "$HOME/fc26:/work" -w /work/project docker.io/library/ubuntu:24.04 bash
```

Inside the container, once:

```bash
apt update && apt install -y git clang lld python3-venv glslang-tools spirv-tools libvulkan-dev mesa-vulkan-drivers vulkan-validationlayers libopus0 libsdl2-2.0-0
```

Then:

```bash
.venv/bin/python tests/game/start_game.py ../game --window
```

It goes on until the window is closed, at most two hours, and then writes the report and the pictures as before. There is no sound yet. After the PC was
started anew, copy `xauth` again (the first command) before `podman start -ai fc26-play`.

| Console | Keyboard | | Console | Keyboard |
|---|---|---|---|---|
| A | Return, or L | | Left stick | W A S D |
| B | Backspace, Escape, or K | | Right stick | 8 4 2 6 of the number pad |
| X | I | | Directions | Arrows |
| Y | J | | Left, right stick pressed | F, G |
| L, R | Q, E | | + | P |
| ZL, ZR | 1, 3 | | - | M |

F11 fills the screen. A controller's buttons count by their letters: A is A, also where an Xbox controller has them the other way round.

## Later

To go back into the container after closing it, and to get a newer version of the project:

```bash
podman start -ai fc26-gpu
```

```bash
cd /work/project && git pull
```

## What the check can and cannot show

A function gets made-up arguments: pointers into a small piece of memory filled with pointers, small numbers and floats. Most functions need
real game objects and stop with a memory fault in the emulator; they are counted as not comparable. For the others, every register
and all memory written must be the same. Only the paths that such arguments reach are checked, so equal results are strong
evidence for the translation of each instruction, and none for whether the game starts.
