# Fury3: Static Recompilation

Static recompilation of **Fury3** (Terminal Reality for Microsoft, 1995), the
Windows 95 flight shooter on Terminal Reality's voxel-terrain engine, from
its shipping `FURY3.EXE` to native C. A 32-bit host runs the lifted game on
Windows, through Windows' own DLLs, and on Linux, through pcrecomp's own
Win32 layer, with no Wine. No emulator, and nothing from IDA: every line
comes from the binary, through the
[pcrecomp](https://github.com/sp00nznet/pcrecomp) toolchain on its `main`
branch.

## Status

**v0.1.0, pre-alpha.** From a fresh clone it builds on Windows and on Linux
and plays from the title through New Game, the briefing and into mission 1,
on both. It has the presenter's window, a pad and sound. Saving, the later
missions and the movies are untested.

| Stage | State |
|---|---|
| Version recompiled | `FURY3.EXE`, 645,120 bytes, MS Link 2.55, 1995-08-14; no copy protection |
| Lift | 3,070 functions in the dispatch table (1,887 lifted, 1,183 alias entries), 78.4% of `.text`, **0 errors**; pcrecomp `disasm32` and `drive32`, no IDA |
| Windows | `runtime/native32`: the title, Quick Help, New Game (F2), Pilot Registration, the briefing and mission 1 in flight, headless on the test VM |
| Linux | `runtime/win32hle`, gcc `-m32` + SDL2: the same path into mission 1, headless on Debian 13 i386 |
| Window | pcrecomp's presenter: any window size (the game's 320x200 picture, sharp, 4:3), F11/Alt+Enter, F10, `fury3-recomp.ini`; `--classic` is the game's own window |
| Pad | an XInput pad as the game's joystick (its own flight model and bindings), proven with `--fake-pad` |
| Sound | the game's own 11 kHz mix through waveOut; a muted run's `--wav` tap proves it (Windows; Linux is silent for now) |
| Setup | `Setup.cmd` (Windows) and `setup.sh` (Linux), each proven from a fresh clone on netlab |

[docs/bringup.md](docs/bringup.md) logs each wall and its fix.

## Screenshots

All of these come from the recompiled game, in headless runs on netlab.

| Title | Briefing | Mission 1 |
|:---:|:---:|:---:|
| ![The title](docs/screenshots/title.png) | ![A briefing](docs/screenshots/briefing.png) | ![Mission 1](docs/screenshots/mission1.png) |

![Mission 1 on Linux (win32hle, Debian 13 i386)](docs/screenshots/linux-mission1.png)

## What the remaster adds

- **Its window:** pcrecomp's shared presenter. The window is resizable to any
  size. The game's picture keeps its 4:3 shape and is scaled sharp, with no
  blur. F11 or Alt+Enter gives borderless fullscreen. F10 opens the settings
  (scaling, the pad, the window). The window's place and size are kept in
  `fury3-recomp.ini` beside the program.
- **An Xbox pad:** it drives the game's own joystick code, so the analog
  flight model and the game's button settings apply.
  - Left stick: pitch and yaw.
  - A or RT: fire. B: next weapon.
  - RB and LB: throttle up and down.
  - Right stick: roll.
  - Y: Enter. Start: Esc.
- **Sound:** the game's own effects and music. `--wav FILE` saves what it
  plays.
- **`--classic`:** the game as it was, in its own window.

![The pad alone, --fake-pad on the test VM, at 1280x960: left stick right (top left), A fires (top right), left stick up (bottom left), then free flight](docs/screenshots/pad.png)

## Getting Started

You need **your own Fury3**. Use the folder its CD's setup made (`C:\FURY3`,
with `FURY3.EXE` and `system\FURY3.POD`), or a copy of that folder. Nothing
from the game is in this repository or downloaded for you. The lifted C is
generated on your machine, into the gitignored `src/recomp/gen/`.

### The installer

Download the installer from the
[latest release](https://github.com/sp00nznet/fury3/releases/latest) and run
it, then point it at your Fury3 folder. It downloads this repository and runs
the setup script below, so you end up with the same build.

### The setup script

**Windows:**

1. Download this repository: the green **Code** button, then **Download ZIP**.
   Unzip it somewhere with 1 GB free.
2. Double-click **`Setup.cmd`**.
3. Play with the **`Fury3`** shortcut in that folder.

The script:

- checks for Python 3.10+ (with `pefile` and `capstone`), git, and the Visual
  Studio 2022 C++ tools, and **asks** before installing any that are missing;
- clones pcrecomp next to the repository;
- finds the game, or asks for its folder (`Setup.cmd -GameDir D:\FURY3` skips
  the question, and `-Yes` answers every install question);
- catalogs, lifts and builds `build\fury3.exe`, which takes about 10 minutes
  the first time.

A rerun skips the steps already done. If the script stops, it says why, and
the details are in `setup.log`.

**Linux:** `./setup.sh --game-dir ~/FURY3`. It does the same steps and builds
`build-linux/fury3`. It does not install packages: if any are missing, it
lists them with the `apt`, `dnf` or `pacman` command, then stops. When it
finishes, it leaves `Fury3.sh`, which starts the game.

### Step by step

Windows needs Python 3.10+ with `pefile` and `capstone`, and Visual Studio
2022's C++ x86 tools. Clone pcrecomp next to this folder as `pcrecomp`, or
set `PCRECOMP` to a pcrecomp checkout. Then:

```
mklink /J game C:\FURY3
py -3 tools\catalog.py     & rem the function catalog, about a minute
py -3 run_lift.py          & rem the C, under a minute
build.cmd                  & rem build\fury3.exe
build\fury3.exe --run
```

`catalog.py` should print disasm32's function count and coverage. The last
line of `run_lift.py` should read `3070 functions in the dispatch table, lift
errors 0`. `build\fury3.exe` without `--run` maps and binds the game, then
stops.

Linux (Debian 13 or Ubuntu):

```
sudo dpkg --add-architecture i386 && sudo apt update
sudo apt install gcc-multilib cmake ninja-build pkg-config git python3-pefile python3-capstone \
     fonts-liberation libsdl2-dev:i386 libsdl2-ttf-dev:i386
git clone https://github.com/sp00nznet/pcrecomp ../pcrecomp
ln -s ~/FURY3 game
python3 tools/catalog.py
python3 run_lift.py
./build-linux.sh           # build-linux/fury3
build-linux/fury3 --run
```

Common trip-ups:

- On Windows, `python` may open the Microsoft Store; `py -3` does not.
- A Python installed just now needs a new terminal window before it is on
  PATH.
- The game folder needs `FURY3.EXE` and the `system` folder from the CD's
  setup. The CD alone is not enough if it has no `system` folder.

## Usage

```
build\fury3.exe --run                   the game, in the presenter's window
build\fury3.exe --run --classic         the game's own window, as in 1995
build\fury3.exe --run --res 1280x960    a larger screen for the game to draw into
build\fury3.exe --run --no-pad          leave the joystick to Windows
build\fury3.exe --run --wav out.wav     save what the game plays
```

The test options, which work the same on both hosts:

- `--headless`: run on a private desktop, with no window.
- `--watchdog S`: stop after S seconds.
- `--key VK@S`: press a key at second S.
- `--shot S FILE`: save a screenshot at second S.

The Windows host also has `--fake-pad S MS BUTTONS LX LY RX RY LT RT`, a
scripted pad, and `PCRECOMP_MUTE=1`, which mutes the run.

## Building from source

See Step by step above. On netlab, `netlab build fury3 --slot fury3` builds
it on the farm. `tools/vm.sh` runs a build on the test VM, headless and
muted. Both are described in [docs/bringup.md](docs/bringup.md).

## License

MIT for this repository's own code ([LICENSE](LICENSE)). Fury3 is © 1995
Microsoft Corporation and Terminal Reality, Inc. None of its files, and
nothing generated from them, is in this repository.
