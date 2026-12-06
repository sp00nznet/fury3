# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses
[SemVer](https://semver.org/).

## [Unreleased]

## [0.1.0] - 2026-12-06

### Added
- The lift on pcrecomp main: `tools/catalog.py` (disasm32) and `run_lift.py`
  (drive32): 3,070 functions, 0 errors, no IDA.
- The Windows host on `runtime/native32` (`src/runtime/host.c`): from the
  title through New Game and the briefing into mission 1.
- The Linux host on `runtime/win32hle` (`src/linux/main.c`, `build-linux.sh`):
  the same path, with no Wine; needs pcrecomp#253 (accelerator tables).
- The remaster: pcrecomp's shared presenter (any window size, F11/Alt+Enter,
  F10, `fury3-recomp.ini`), an XInput pad as the game's joystick, and a WAV tap
  of the game's sound (`--wav`); `--classic` for the original window.
- Headless runs: `--headless`, `--watchdog`, `--key`, `--shot`, `--fake-pad`;
  `tools/vm.sh` for the netlab test VM.
- `Setup.cmd`/`tools/setup.ps1`, `setup.sh`, `launcher/launcher.json` and the
  installer workflow.
- `docs/bringup.md`: each wall and its fix.

### Removed
- The IDA-seeded pipeline (`gen_imports.py`, `analysis/classify.py`,
  `config/pe_analysis.json`), the hand-written import bridge, and the SDL2 +
  Dear ImGui frontend (the presenter covers the window and its settings).

### Fixed
- A fresh clone builds again with today's pcrecomp (issue #1).
