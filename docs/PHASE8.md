# Phase 8 — Into the front-end: input, accelerators, and the mission loader

**Status: 🟢 the game boots, renders, takes input, and starts a New Game — it loads
its campaign manifest and opens the first level file.** This phase closed the input
gap that left the title screen frozen and drove the game through its menu into the
mission-loading path.

## Where Phase 7 left it

After "first pixels," the game ran stably in its attract/menu loop with a window up
and a frame on screen, but it never advanced: injected keystrokes reached the game's
`WndProc` yet nothing happened. The render was correct (the steady 2-colour frame is a
real 2-colour front-end screen, and the per-frame `timeGetTime` tick-wait `sub_00446B60`
works as intended) — the game simply wasn't *acting* on input.

## A missing function IDA dropped (→ pcrecomp)

First, a real recompiler bug surfaced as `ITAIL: unresolved VA 0x004017C6` during the
front-end. `0x4017C6` is a `jmp`-thunk to `0x44FBB0` (a small flag-check helper); both
were reached **only** through a jmp-thunk chain — no direct `CALL`, no standard
prologue — so IDA's catalog (and a plain call-target scan) missed them.

- **pcrecomp `disasm32.py`**: `find_functions` now iterates to a fixpoint, following
  unconditional-jmp/call targets that land on uncovered code. (committed upstream)
- **`run_lift.py`**: `_recover_missing_funcs` does the same against IDA's catalog as the
  coverage base, recovering 10 functions IDA missed (with exact `[start,end)` bounds)
  and unioning them into the lift. Result: `ITAIL: unresolved` is gone.

## The input gap: the game reads keys from *its own* PeekMessage loop

The game's `WndProc` (`0x40AB30`) forwards `WM_KEYDOWN` straight to `DefWindowProc` — it
does **not** read keys there. It reads them from the **result of its own
`PeekMessage` loop**. Our `PeekMessageA` shim was calling an internal pump that
consumed and dispatched every message, then returned "no message" — so the game's loop
never saw a keystroke.

Fixed (`recomp_runtime.c` + `shims_impl.c`): `PeekMessageA`/`GetMessageA` now hand real
input messages (`WM_KEY*`/`WM_CHAR`/mouse) to the game's `MSG` (remapping the host
`HWND` to the game's fake handle), while we still dispatch window-upkeep messages
(paint/close) ourselves. A synthetic **F2** is posted once so the game receives input
with no real keyboard focus.

## F2 = New Game is an *accelerator*, not a keystroke

The front-end keys are an `RT_ACCELERATOR` table (id 128): **F2 → command 32784 (New
Game)**, F1 → Help, etc. The game's loop calls `TranslateAcceleratorA`, which converts
the keydown into a `WM_COMMAND` the `WndProc` *does* handle (it dispatches on `0x111`).
Our stub returned 0, so F2 did nothing.

Implemented (`shims_impl.c`, now in the `MANUAL` set): `LoadAcceleratorsA` returns the
loaded accelerator table's VA; `TranslateAcceleratorA` parses its 8-byte `ACCEL`
entries and, on a matching virtual key, sends `WM_COMMAND(id, accelerator)` into the
game's `WndProc`. **Pressing F2 now starts a New Game** — the game responds and begins
loading a mission.

## A working `fscanf` — the game parses its text manifests

New Game opens `mission.ini` and parses it with `fscanf("%d\n")` / `fscanf("%s\n")`, but
the lifted MSVC scanf core reads through a lowio path that bypasses our host FILE layer,
so it never saw the file's bytes — every parse failed ("Bad mission file").

Host-shimmed `fscanf` (`sub_0045223E`): a compact reader over `host_file_getc` covering
`%d/%i/%u/%x/%o`, `%s`, `%c`, `%f/%g/%e`, plus literal and whitespace matching. The game
now parses its text manifests correctly.

## The mission format — and a synthesized `mission.ini`

`mission.ini` is a **campaign manifest**: a count, then one `.LVL` filename per mission.
A `.LVL` is the same shape — a count followed by its component files
(`atmos.txt`, `atmos.raw`, `atmos.clr`, `atmos.act`, `atmos.tex`, …), all of which exist
in our extracted data. It is **not shipped** (absent from the original install and the
PODs) — the game only ever reads it — so we synthesize a minimal one:

```
1
ATMOS.LVL
```

With it in place, New Game parses the manifest, opens `ATMOS.LVL`, reads its header, and
the mission-load loop (`sub_004263xx`) runs cleanly: for each mission it opens the level
file, reads the count + first component line, and stores it in the campaign table.

> `gamedata/mission.ini` is gitignored along with the rest of the data. Create it with
> the two lines above (or list more `.LVL` files for a fuller campaign).

## The "Select Mission" dialog — auto-pick mission 0

After building the campaign table, the start-new-game path (`sub_00426890` →
`sub_004263B0`) calls **`DialogBoxParamA(template 145, "Select Mission")`** and reads the
chosen mission index from `[0x45FCC0]`. With no real dialog, the index stayed unset and
the loader returned 0, aborting the new game. The `DialogBoxParamA` shim now special-cases
template 145: it writes `[0x45FCC0] = 0` (pick the first mission) so the load proceeds.

**With that, New Game loads the whole mission**: it opens ~70 gameplay assets — the player
ship and weapon/projectile/power-up/enemy `MODELS/*.BIN`, the `STATBAR.RAW` cockpit HUD,
`TITLE.RAW`, the level palettes, and `MUSIC/SEX.MOD` — then settles into a per-frame
tick-wait.

## Where it stands now

```
boot → assets → window → dismiss info dialogs → front-end
   → [F2] → WM_COMMAND(New Game) → mission.ini → ATMOS.LVL → Select-Mission(auto 0)
   → load ship/weapons/enemies/HUD models + music → (waits on game-loop worker)
```

The recompiled game **boots, takes input, starts a New Game, and loads an entire
mission's worth of real 3D models, HUD, palettes, and music.**

## Current frontier — the game is multi-threaded

After the mission assets load, the main thread settles into a pure tick-wait
(`sub_00446B60`) with no render or simulation running. The reason: **Fury3 is
multi-threaded.** At init it `CreateThread`s a **game-loop worker**
(`sub_00409B90`: `while ([0x53E7C8]==0) { sub_0040190B(); (*callback)(); }`), and the
main thread does the window/message pump and then waits on that worker. Our `CreateThread`
is a stub that never runs the thread proc, so the worker — the per-frame
simulation/render loop — never executes.

Running it is the next major step, and it can't be done under the current **global
register model** (`g_eax`, the x87 `g_st[]` stack, etc. are shared singletons): two
threads of lifted code would clobber each other's register state. The fix is
**thread-local CPU registers + FPU stack** (keep `g_mem_base`/heap shared, add a heap
lock), then spawn the worker on a real OS thread with its own sim stack. That's a
self-contained change with broad pcrecomp value (any multi-threaded target needs it),
and it's the gateway to the first canyon. Audio (`waveOut`) follows.

## Artifacts

- pcrecomp `disasm32.py` — jmp/call-following function recovery (committed upstream)
- `run_lift.py` — `_recover_missing_funcs` (recovers thunk/tail-call targets IDA missed)
- `src/runtime/recomp_runtime.c` — input delivery (`host_peek_game_msg`,
  `host_present_tick`), accelerator translation (`host_translate_accel`), palette
  fallback (`host_load_act` + non-black guards)
- `src/runtime/shims_impl.c` — host `fscanf`, `PeekMessageA`/`GetMessageA` input
  delivery, `TranslateAcceleratorA`/`LoadAcceleratorsA`, `DialogBoxParamA` (auto-picks
  mission 0 for the "Select Mission" dialog)
