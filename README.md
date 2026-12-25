> [!WARNING]
> **This project is 100% AI-generated.**
> Every line of code, every tool, the build files, and notes were written by an AI model (Claude, working through Claude Code).
> No human wrote or reviewed the code line by line. It was tested only as far as the "Status" section says.
> Expect bugs, wrong assumptions and rough edges, and read the code before you trust it with anything.

# mbaacc-nx

An unofficial native port of the PC (Steam) version of *MELTY BLOOD Actress Again Current Code* to the
Nintendo Switch, made purely for fun of it with no comercial goal.

It is not an emulator and not a rewrite of the game. The game's own `MBAA.exe` is translated ahead of time
from x86 machine code into C, and that C is compiled for the Switch's ARM processor. Everything the game
expects from Windows (Win32, Direct3D 9, D3DX, DirectSound, DirectInput, the Steam API) is replaced by a
small reimplementation on top of SDL2 and OpenGL.

## You need your own copy of the game

This repository contains **no game code and no game data**. To build or run anything you need your own
legally obtained copy of the Steam release. The build reads `MBAA.exe` from it and the port loads the
game's data files from it.

Anything you build from this (`gen/`, `mbaa_rc32`, `mbaa64`, `mbaa.nro`) contains code translated from the
game's executable. **Those files are for your own use only. Do not distribute them.** The same goes for the
game's data files.

This project is not affiliated with or endorsed by the game's developers or publishers, by Nintendo, or by
Valve.

## Status

Goal: offline versus and training, possibly arcade. Netplay is possible in the future, but no promisses.

Current build: 18. Checked on a real Switch (Atmosphère, firmware 23.0.1), mostly by reading the port's own
logs and screenshots over the network. The build each item was last checked with is given in brackets; later
builds were not replayed through it.

- Boot, logos, opening movie, title screen, attract demo, main menu (build 18).
- The three movies (opening, title background, versus background with its jingle) at full speed, no dropped
  pictures (build 18). An empty file `nomovie.txt` next to `mbaacc.nro` switches them off.
- Versus against the CPU at a steady 60 frames per second, including a match with two tag-team characters
  (build 14).
- Training mode with its pause menu (build 11).
- Arcade mode: one complete playthrough by hand, first stage to the ending and credits (build 16).
- Sound effects, voices and music (build 13).

Known gaps:

- EXIT GAME ends the port, but the console then shows its "the software was closed because an error occurred"
  screen instead of returning to the homebrew menu.
- Menu text that the game draws through GDI (for example the "Information" panel) is blank.
- During the opening movie about one frame in ten is late (23–25 ms instead of 16.7 ms). Nobody has compared
  sound and picture timing of the movies by ear.
- There is no netplay; the NETWORK MODE menu row has not been tried on the console.
- Not tested on hardware: Player vs Player with two controllers, replays, most tag-team pairings, arcade mode
  with more than one character.
- No comparison of gameplay accuracy against the original has been done. The x87 floating-point emulation
  and the recompiler have no instruction-level test suite.
- Once in about eight Linux runs the game wrote into a compressed texture it normally never touches. The
  port now survives it and logs one line; the cause is unknown.
- C++ exceptions, SEH unwinding and `longjmp` in the game's code are not supported (not hit so far).

`notes/STATUS.md` is the running engineering log with the details.

## How it works

| Part | What it does |
|------|--------------|
| `tools/recomp/analyze.py` | Finds the code in `MBAA.exe` (functions, jump tables) starting from the relocation table. |
| `tools/recomp/emit.py` | Translates each x86 function to C (`gen/`, not committed). About 407,000 instructions in 7,400 functions. |
| `recomp_rt/` | Runtime for the translated code: CPU state and instruction helpers (`cpu.h`), dispatch, callbacks and threads (`rt.c`), the 32-bit guest address space inside a 64-bit process (`gheap.c`), Switch glue (`nx_compat.c`). |
| `runtime/` | The replacement for Windows: loader, kernel32/user32/gdi32, Direct3D 9 and D3DX on OpenGL, DirectSound on an SDL software mixer, DirectInput, a Steam API stub, and DirectShow for the game's MPEG-1 movies (decoded with [pl_mpeg](https://github.com/phoboslab/pl_mpeg), `runtime/pl_mpeg.h`). |
| `tools/` | Checks for the COM vtables, a profiler report, and scripts that drive a Switch remotely. |

The game's shader effects are recognised by a hash of their source and replaced with hand-translated GLSL.
An effect the port has never seen stops it on purpose.

## Building the Switch version (Windows, Linux, macOS)

One command does everything: it translates the game's executable, compiles the port and puts together the
folder for the SD card.

You need:

- your installed Steam copy of the game,
- [Python](https://www.python.org/downloads/) 3.8 or newer,
- [Docker](https://www.docker.com/products/docker-desktop/) (Docker Desktop on Windows and macOS), running.
  The compiler for the Switch comes as a Docker image, so nothing else has to be installed.

Then, in this folder:

```
python build.py
```

It looks for the game in your Steam libraries. If it cannot find it, give the folder:

```
python build.py "C:\Program Files (x86)\Steam\steamapps\common\MELTY BLOOD Actress Again Current Code"
```

The first run downloads the compiler image (about 1 GB) and takes a few minutes. The result is
`out/switch/mbaacc/` with `mbaacc.nro` and the game's data files (about 2.2 GB). Copy the `switch` folder
to the root of your SD card.

| Option | Effect |
|--------|--------|
| `--sd E:\` | Write straight to the SD card (give its root) instead of `out/`. |
| `--nro-only` | Only rebuild and copy `mbaacc.nro`; leave the data files alone. |
| `--out DIR` | Put the `switch` folder somewhere else. |
| `--jobs N` | Parallel compiler jobs (default: up to 4; each needs about 1 GB of memory). |
| `--skip-compile` | Do not run Docker; package the `mbaa.nro` that is already there. |
| `--force` | Continue with an `MBAA.exe` the port was not made for (it will most likely crash). |

Things worth knowing:

- The game folder is only read, never changed.
- Running it again copies only what is missing or different. Save data and settings already on the card
  (`System/`, `ReplayVS/`, `RepDummy/`, `controls.txt`) are never overwritten.
- The port is tied to one exact `MBAA.exe` (the current Steam build when it was written). The script
  checks this and stops if yours is different.
- On Windows and macOS this script has not been run yet; it was written to be portable and tested on Linux
  only. There, a fresh copy of the repository builds in about three minutes.

### Building without Docker

If you have [devkitPro](https://devkitpro.org/wiki/Getting_Started) installed with the `switch-dev`,
`switch-sdl2`, `switch-mesa` and `switch-glad` packages, compile in its shell instead of Docker:

```
python build.py --skip-compile      # stops at step 3 the first time, after translating the executable
make -f Makefile.switch -j4
python build.py --skip-compile      # packages the mbaa.nro that make produced
```

This route has not been tested.

## Development builds (Linux)

Development was done on Debian 13 (x86-64) without root access, so the 32-bit and 64-bit development
headers and libraries were unpacked from `.deb` files into `sysroot/` and `sysroot64/`. Those directories
are not in the repository. If your system has the SDL2 and OpenGL development packages installed (plus
their i386 versions for the 32-bit builds), adjust the `SR`/`SR64` paths at the top of `Makefile`.
`build_env.sh` contains an absolute path from the original machine and needs editing before use.

1. Point the port at your game:

   ```sh
   ln -s "/path/to/steamapps/common/MELTY BLOOD Actress Again Current Code" game
   ```

   The port never writes into `game/`. It runs in `gamedir/`, a shadow directory you create with links to
   the archives (`0000.p`–`0008.p`, `dat/`, `Movie/`, `System/`) and copies of the folders the game writes
   to (`ReplayVS/`, `RepDummy/`, `log/`). `MBAA_DIR` and `MBAA_EXE` override both locations.

2. Generate the C code (needs Python with the packages in `tools/venv`):

   ```sh
   make gen
   ```

3. Build one of the Linux targets:

   | Target | What it is |
   |--------|------------|
   | `make mbaa` | 32-bit process that runs the original x86 code directly. No recompiler involved; best for working on the Windows replacement layer. |
   | `make mbaa_rc32` | 32-bit process running the translated C. Separates recompiler bugs from 64-bit bugs. |
   | `make mbaa64` | 64-bit process running the translated C. Same shape as the Switch build. |

4. Build for Switch with the official devkitPro container (nothing is installed on the host):

   ```sh
   docker run --rm -u $(id -u):$(id -g) -v "$PWD":/src -w /src devkitpro/devkita64 \
       make -f Makefile.switch -j4
   ```

   This produces `mbaa.nro`.

## Running on Linux

```sh
ulimit -s 256                       # the Switch build has small thread stacks; test the same way
SDL_VIDEO_X11_FORCE_EGL=1 ./mbaa64  # EGL behaves like the Switch's GL setup
```

Default keys: player 1 moves with `W A S D`, attacks with `U I O J`, `Tab` pauses.

Useful environment variables:

| Variable | Effect |
|----------|--------|
| `MBAA_HIDDEN=1` | No visible window. |
| `MBAA_AUDIO=none` | No sound device; the mixer still runs. |
| `MBAA_NOMOVIE=1` | No movies: the opening is skipped, title and versus screens have no moving background. |
| `MBAA_KEYS="1500:U,1700:S,..."` | Scripted key presses by frame number. |
| `MBAA_EXIT_FRAME=N` | Quit after N frames. |
| `MBAA_SHOT_FRAMES="a,b"`, `MBAA_DUMP_DIR=dir` | Save screenshots of those frames. |
| `MBAA_TRACE=1` | Log every call into the Windows replacement layer. |
| `MBAA_HLEPROF=1`, `MBAA_PROF=1` | Per-call timing, sampling profiler. |
| `MBAA_SNDLOG=1` | Log sound playback and streaming. |
| `MBAA_WATCH="5c5134,..."` | Log changes of those game memory addresses once per frame. |

## Running on a Switch

You need a console that can run homebrew.

1. Copy the `switch` folder made by `build.py` to the root of the SD card. (By hand: `sdmc:/switch/mbaacc/`
   needs `mbaa.nro` renamed to `mbaacc.nro`, and from your game folder `MBAA.exe`, `0000.p`–`0008.p`, `dat/`,
   `Movie/`, `System/`, `ReplayVS/`, `RepDummy/`.)
2. Start the homebrew menu **through a game** (hold R while launching one), not from the album. The port
   needs the memory of application mode.
3. Launch it from the homebrew menu.

The log is written to `sdmc:/switch/mbaacc/port_log.txt`.

### Controls

The first run writes `sdmc:/switch/mbaacc/controls.txt`; edit it to change the layout, delete it to get the
defaults back. D-pad and sticks are always the directions. A second controller is player 2.

| Switch button | In a match | In menus |
|---------------|------------|----------|
| Y | A | D |
| X | B | C |
| A | C | A (confirm) |
| B | D | B (cancel) |
| R | A+B | A+B |
| ZR | B+C | – |
| L | A+D | QA |
| ZL | A+B+C | – |
| Plus | pause (FN1) | FN1 |
| Minus | QA | QA |

### Remote development loop

With the [sys-botbase](https://github.com/olliz0r/sys-botbase) sysmodule on the console and the homebrew
menu's NetLoader, a build can be pushed and driven from the PC:

```sh
tools/nx_hbmenu.sh <switch-ip>                    # from HOME, open the homebrew menu through the selected game
tools/nx_push.sh <switch-ip> live.log             # push mbaa.nro, stream the log back
tools/nx_remote.py <switch-ip> shot screen.jpg    # screenshot
tools/nx_remote.py <switch-ip> click A            # press a button
```

These scripts press real buttons on a real console. Take a screenshot and check what is on screen before
every confirm; a press sent to the wrong screen does whatever that screen does with it.
`tools/nx_quit.py <switch-ip>` quits the port from a versus result screen or the main menu; it reads the
screen before each press and stops on anything it does not recognise.

## Licence

No licence has been chosen for the code in this repository. `runtime/pl_mpeg.h` is a copy of pl_mpeg by Dominic
Szablewski under the MIT licence (with one marked local change). The game, its code, characters, art and sound
belong to their respective owners.
