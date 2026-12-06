# Bring-up: Fury3 on pcrecomp main

This file logs how Fury3 came back up on pcrecomp's current pipeline in
December 2026. That pipeline is the `disasm32` catalog, the `drive32` lift,
`runtime/native32` on Windows and `runtime/win32hle` on Linux, the same
layout as the other titles. For each wall it gives what was seen and the fix.
The earlier IDA-seeded pipeline (June 2026) is described in
[PROGRESS.md](PROGRESS.md); none of it is used any more.

## The copy

- `FURY3.EXE`: 645,120 bytes. It was linked with MS Link 2.55 on 1995-08-14
  and has a PE checksum of 0. It imports 160 functions from KERNEL32, USER32,
  GDI32, WINMM and comdlg32.
- There is no copy protection:
  - The "insert the CD" box is only a retry when it cannot open a POD.
  - The drive calls (`GetDriveTypeA`, `GetLogicalDrives`) are in the C
    runtime.
- The game reads its data from two POD archives: `STARTUP.POD` and
  `FURY3.POD`. They sit in `system\` of an install, next to `fury3.ini`.

## 1. The lift (issue #1)

`run_lift.py` imported `pe_analyze` from `../tools/tools/pe`, a path from an
older pcrecomp layout. It also read function bounds exported from IDA. On a
fresh clone it failed on its first import (issue #1, Debian 13 and Termux).

**Fix:**

- `tools/catalog.py` runs pcrecomp's `tools/disasm/disasm32.py`.
- `run_lift.py` calls the shared `tools/lift/drive32.py` (`lift_image`), as
  the other titles do.
- pcrecomp is found at `../pcrecomp` or through `PCRECOMP`. CMake uses the
  same knob, `-DPCRECOMP`.
- Nothing from IDA is used or tracked any more.

**The numbers:**

| | |
|---|---|
| Functions in the dispatch table | 3,070: 1,887 lifted, 1,183 alias entries |
| Coverage | 78.4% of `.text` (300,746 of 383,488 bytes) |
| Lift errors | 0 |
| Unimplemented instructions | `fnstenv` ×2, `fldenv` ×2 (the C runtime's FPU exception code) |
| Lift time | about 8 s on the farm |

## 2. The host (Windows)

The old runtime called lifted functions by the names the IDA pipeline gave
them. It was replaced with `src/runtime/host.c`, modeled on Afterlife's: one
module (`FURY3.EXE` at 0x00400000), its imports bound to Windows through
native32, and a 16 MB guest stack.

## 3. The PODs

`fury3.ini` `[CD-ROM]` holds absolute paths
(`C:\FURY3\System\fury3.pod`). Any other install folder fails to open them,
and the game then shows its retry box forever.

**Fix:** `GetPrivateProfileStringA` answers those keys with the PODs found
in the game folder (`system\`, then the top). The message box answers Cancel
when it has one.

## 4. An invisible modal dialog

The game stopped after start-up with no window drawn. The watchdog suspends
the game's thread and walks its stack with dbghelp; it showed the thread
inside `DialogBoxParamA` for dialog 139, Quick Help. The dialog was not
visible because a dialog box shows itself only once its queue is empty.

**Fix:** none is needed in the game. A headless run sends Enter to the
dialog's focused control (`--key 0x0D@22`), as a player would.

## 5. Full screen through DISPDIB

The game picks its display path from `GetVersion`:

- With the high bit clear (NT) it goes full screen through `DISPDIB.DLL`'s
  `DisplayDibWindow`. Today's Windows answers that with a popup that never
  draws.
- On Windows 95 it plays in its own window.

**Fix:** `GetVersion` answers Windows 95 (4.0, build 950). The presenter
then gives that window full screen (F11).

## 6. No frames on the headless desktop

The game runs its frame loop, but it draws only in `WM_PAINT`, after an
`InvalidateRect`. A `--headless` run is on a private desktop that is never
the input desktop, and Windows sends no `WM_PAINT` to windows there.

**Fix:**

- With `--headless`, `InvalidateRect` on the game's window also posts the
  paint message.
- The window is told it is the active application when it is shown
  (`WM_ACTIVATEAPP`): the window procedure keeps that flag, and nothing
  activates a window on that desktop.

After these two fixes, a headless run on the test VM goes from the title
through New Game (F2), Pilot Registration and the briefing into mission 1.

## 7. Linux: win32hle

`src/linux/main.c` is the same lifted C on pcrecomp's `runtime/win32hle`.
It is built with gcc `-m32` and SDL2, with no Wine. The walls:

- **`recomp_eh_push`/`recomp_eh_pop`:** the lift gives two C runtime
  `__try` frames a landing pad. native32 keeps those frames in `eh32.c`;
  win32hle has no such file. The host keeps the frame list itself, since a
  guest fault on Linux is a host fault anyway.
- **Eight imports win32hle had no answer for:**
  `GetLastActivePopup`, `IsIconic`, `GetMapMode`, `SetMapMode`,
  `SetStretchBltMode`, `CommDlgExtendedError`, `GetOpenFileNameA` and
  `GetSaveFileNameA`. The host answers them: one window, never minimized,
  `MM_TEXT`, and the file dialogs cancelled.
- **`GetVersion`:** win32hle answers XP, which is NT, so the host answers
  Windows 95 here too.
- **The 256-colour warning (dialog 154):** the game checks the desktop's
  depth, and win32hle's is 32-bit. The game's own picture is 256 colours
  whatever the desktop's depth, so the host answers that dialog OK.
- **The maximized window:** the game maximizes its window to fill the screen.
  win32hle's windows have no frame and did not grow, so the picture stayed
  at 328x246 in the corner. The host moves a maximized window to the whole
  screen.
- **F2 did nothing:** the game's New Game key exists only in its accelerator
  table. win32hle's `TranslateAcceleratorA` always answered 0. Now it
  matches keys against the `RT_ACCELERATOR` resource and sends `WM_COMMAND`,
  as Windows does (pcrecomp#253).

After these fixes the Linux build plays the same path as the Windows build:
title, Quick Help, New Game, Pilot Registration, briefing, and mission 1.
This was checked on Debian 13 i386 (gcc 14), the issue #1 reporter's system.

## 8. The remaster

- **The window:** pcrecomp's shared presenter. The game's window DC is an
  8-bit screen of the host's (`--res`, 640x480 by default); each blit the
  game makes lands there as palette indices. The presenter scales that screen
  into a window of any size, keeping it 4:3 with bars. It adds F11 and
  Alt+Enter for borderless fullscreen, the F10 settings menu, and
  `fury3-recomp.ini` beside the program.
- **The old frontend:** the SDL2 + Dear ImGui frontend is gone. The
  presenter covers the window, fullscreen and settings, and the game's own
  menu bar has the rest.
- **The picture size:** the game's 3D is its own fixed 320x200. The
  `[Graphics] gamePIXX/gamePIXY` keys set the view inside that buffer, not
  the buffer's size; the game read 640 for `gamePIXX` and still blitted
  320x200. The presenter draws that picture sharp at any window size.
- **The pad:** an XInput pad drives the game's own joystick code
  (`joyGetPos`), so its analog flight model and its `[Control]` button
  bindings apply. `pad.c` lists the mapping. `--fake-pad` scripts a pad on a
  machine that has none.
- **The sound:** the game mixes its own effects and music at 11025 Hz, 8-bit
  mono, and streams the mix through `waveOutWrite`. `--wav FILE` copies that
  stream into a WAV, so a muted run (`PCRECOMP_MUTE=1`) still shows there was
  sound.
- **`--classic`:** the game's own window, with no presenter and no pad.

The proof run (`p1`, test VM, 2026-12-06) was muted and used `--res
1280x960`. It went through New Game into mission 1. At 100 s, `--fake-pad`
pushed the left stick right, then pressed A at 108 s and pushed the left stick
up at 115 s. The shots show the ship banking, the fire stream, then a climb
into the sky (`docs/screenshots/pad.png`). The `--wav` tap saved 156.6 s of
11025 Hz 8-bit mono. Its loudness is about 22 RMS (around the 128 midpoint) at
the title, and 35 to 47 RMS in flight.

## Testing on netlab

- The build runs on the farm: `netlab build fury3 --slot fury3`. The catalog
  and the lift run in the slot's workspace on the builder.
- `tools/vm.sh` copies the build to the test VM and runs it there under the
  machine's lock. Each run is headless and muted, and its log, shots and WAV
  come back to `work/runs/`.
- The Linux build was proven on the builder, in a Debian 13 i386 root
  (`SDL_VIDEODRIVER=dummy`). The Linux test VM (linuxbox) did not resolve.

Fresh-clone proofs, 2026-12-06, both from GitHub at 1f04451:

- **Linux:** in the Debian 13 i386 root, `./setup.sh --yes --game-dir ...`.
  It cloned pcrecomp, cataloged (3,070 functions, 78.4%), lifted (0 errors)
  and built `build-linux/fury3`. A headless run then went from the title
  through F2 and the briefing into mission 1.
- **Windows:** on the test VM, `tools\setup.ps1 -Yes -GameDir ...` as
  recomp-launcher runs it (`RECOMP_LAUNCHER=1`). It took 5 steps, built
  `build\fury3.exe` and made `Fury3.lnk`. A headless run of that build went
  through the same path into mission 1.
