# Fury³ — Static Recompilation

```
   ███████╗██╗   ██╗██████╗ ██╗   ██╗██████╗
   ██╔════╝██║   ██║██╔══██╗╚██╗ ██╔╝╚════██╗
   █████╗  ██║   ██║██████╔╝ ╚████╔╝  █████╔╝
   ██╔══╝  ██║   ██║██╔══██╗  ╚██╔╝   ╚═══██╗
   ██║     ╚██████╔╝██║  ██║   ██║   ██████╔╝
   ╚═╝      ╚═════╝ ╚═╝  ╚═╝   ╚═╝   ╚═════╝
        outrun the fury · 1995 · reborn
```

**A from-the-binary static recompilation of _Fury³_ (1995) — Microsoft's Windows 95
launch-era arcade flight shooter — into clean, native, modern C.**

No DOSBox. No Win32s. No emulation. We disassemble the original 645 KB executable,
lift it to C, shim its handful of OS calls onto SDL2, and rebuild it as a real
program you can compile and run on Windows 11, Linux, or a Raspberry Pi.

> Part of the [pcrecomp](https://github.com/sp00nznet) family of PC static-recompilation
> projects (civ · elfish · gta · recoil · crimsonskies · black & white · …).

---

## Why Fury³?

Fury³ was Microsoft's flagship game for the Windows 95 era — a six-degrees-of-freedom
canyon-blasting shooter built by **Terminal Reality** on the same voxel-landscape
"fury" engine that powered _Terminal Velocity_ and later _Hellbender_. It came on the
disc that taught a generation of PCs what "multimedia" meant. Then Win32s, GDI, and
`waveOut` aged out from under it, and it became a pain to run.

But here's the thing that makes it a *perfect* recompilation target — we cracked open
the binary and it is **astonishingly clean**:

| | |
|---|---|
| **Format** | PE32, i386, Windows GUI |
| **Size** | 645,120 bytes — a single self-contained `FURY3.EXE` |
| **Code** | ~383 KB in `.text` (one `.text` section, no packing, no DRM) |
| **Linker** | Microsoft Link 2.55 (1995) — early, predictable codegen |
| **Built** | 1995-08-14 — three weeks before Windows 95 shipped |
| **OS surface** | **160 imports across just 5 DLLs** |

And those five DLLs are the whole story:

```
GDI32     →  CreateDIBSection + StretchBlt          the entire renderer is a
             SetDIBColorTable + CreatePalette        software rasterizer that draws
                                                      into a memory DIB, then blits it
USER32    →  window, message loop, keyboard/mouse    input + window
KERNEL32  →  file I/O, memory, GetPrivateProfile*    files + the .INI config
WINMM     →  waveOut* (raw PCM streaming)            audio
comdlg32  →  GetOpenFileName  (3 calls)              load/save dialog
```

There is **no DirectDraw, no WinG, no DCI, no DirectSound** — nothing exotic. The 3D
engine renders the world into an off-screen 8-bit DIB and `StretchBlt`s it to the
window. That means the *entire* operating-system dependency of this game maps onto a
few hundred lines of SDL2:

- the DIB framebuffer → an `SDL_Texture` we upload each frame
- the palette → `SDL_SetPaletteColors`
- `waveOut` PCM → `SDL_AudioStream`
- the message loop → `SDL_PollEvent`

The hard part of the game — the renderer, the physics, the AI, the mission logic —
is *self-contained 386 code with no OS entanglement*. That's exactly what static
recompilation eats for breakfast.

---

## Status

🟢 **Phase 3 — Lift to C: complete.** All **1,932 functions lifted to 124,518 lines
of C with 0 lift errors**, and the whole body **compiles to objects with 0 errors**
(6/6 translation units, 5.5 MB). Dispatch table generated for indirect calls. See
[docs/PHASE3.md](docs/PHASE3.md) and the [progress log](#progress-log).

```
[####################--------------------]  Phase 3 / 8   ·  Lifted & compiling, shimming next
```

| Phase | What | State |
|------:|------|:-----:|
| 0 | Reconnaissance — PE analysis, import map, engine ID | ✅ done |
| 1 | Disassembly — IDA + disasm32 function recovery | ✅ done |
| 2 | Classification — call graph, subsystems, hot path | ✅ done |
| 3 | Lift to C — 1,932 funcs → C, compiles to objects | ✅ done |
| 4 | Shim layer — GDI/USER/KERNEL/WINMM → SDL2 | ⬜ next |
| 5 | Build & link — it compiles, it links | ⬜ |
| 6 | Bring-up — window opens, main loop ticks | ⬜ |
| 7 | First pixels — the renderer draws a frame | ⬜ |
| 8 | Playable — you can fly the first canyon | ⬜ |

---

## How it works

This repo doesn't ship game assets — bring your own original `FURY3.EXE` and data
files. What lives here is the machinery that turns that binary into source:

```
fury3/
  analysis/        the target binary + raw analysis artifacts
  config/          pe_analysis.json and pipeline configuration
  docs/            PLAN.md — the full approach, phase by phase
  src/             (generated) lifted C + hand-written shims   ← coming in Phase 3
  runtime/         (vendored) recomp32 + SDL2 compat from pcrecomp
  CMakeLists.txt   (coming in Phase 5)
```

The recompilation pipeline, all from the shared [pcrecomp toolbox](https://github.com/sp00nznet):

```
FURY3.EXE
   │  pe_analyze.py            ← Phase 0 (done): sections, imports, entry point
   ▼
   │  disasm32.py              ← Phase 1: recursive-descent x86-32 disassembly
   ▼
   │  callgraph + bounds       ← Phase 2: function recovery, classification
   ▼
   │  lift32.py                ← Phase 3: x86 → readable C, one function at a time
   ▼
   │  compat/ (GDI→SDL2 …)     ← Phase 4: replace the 5 DLLs with a thin shim
   ▼
CMake + your C compiler        ← Phase 5+: build, link, run
```

Read the full battle plan in **[docs/PLAN.md](docs/PLAN.md)**.

---

## Building

> Nothing to build *yet* — we're at Phase 0. This section fills in at Phase 5.
> Watch the [progress log](#progress-log).

When it's ready it'll be the usual:

```bash
cmake -B build -DFURY3_EXE=/path/to/your/FURY3.EXE
cmake --build build
./build/fury3
```

You will need to provide your own legally-obtained copy of Fury³. This project
contains **no** copyrighted game code or assets — only tools and the transformations
we apply to *your* binary.

---

## Progress log

Newest first. This is the running diary of the recompilation.

### 2026-06-12 — Phase 3: 1,932 functions become 124K lines of compiling C
Lifted the whole binary. Full writeup in [docs/PHASE3.md](docs/PHASE3.md).

- **1,932 functions → 124,518 lines of C, 0 lift errors**, ~1 second. Driver
  (`run_lift.py`) seeds from IDA's exact `[start,end)` bounds, so no decode bleeds
  across data-in-code.
- **All 6 translation units compile to objects, 0 errors** (5.5 MB of object code).
- Generated a **1,932-entry dispatch table** so indirect `call [ptr]` sites (incl.
  the 100 function-pointer-dispatched funcs from Phase 2) resolve at runtime.
- Import calls are left as `RECOMP_ICALL(<IAT slot>)` — Phase 4 fills those 160 slots
  with SDL2 shims. The lift boundary lands exactly where we want it.
- Found & fixed a real pcrecomp runtime bug: the lifter emits a two-arg `POP32(sp,
  dest)` for `pop [mem]` that the runtime header never defined. Added it, pushed back.
- Not running yet (no runtime/loader/shims) — but the bulk artifact is done.
- Next: Phase 4 — the SDL2 shim layer + runtime, toward a first link.

### 2026-06-12 — Phase 2: mapped, and the shim boundary is tiny
Built the call graph + import-usage + FPU-density map from IDA and classified all
739 real functions. Full writeup in [docs/PHASE2.md](docs/PHASE2.md).

- **Only 58 functions touch the OS at all** — 12 render, 7 audio, 2 input, 28 window,
  9 io. That 58-function ring is the *entire* porting surface; the other 681 are
  self-contained computation.
- **26 functions are the FPU-dense 3D-math core** (the `0x42Axxx`/`0x42Exxx` cluster
  looks like one vector/matrix module — `0x42E250` is 87% FPU ops).
- Hot path found: `0x41AEC0` (a 41-byte leaf called 77×) and `0x4317B0` (the
  2nd-largest function *and* called 29× — the main per-frame update).
- Caught an **MSVC `/INCREMENTAL` build**: 721 jump-thunks were hiding the real call
  graph; collapsing them revealed the true fan-in.
- **100 functions are indirect-dispatch-only** (function-pointer tables) — Phase 3
  must recover those tables. CRT skip-list locked: 313 funcs we shim, never lift.
- Tooling pushed to pcrecomp: new `ida/ida_xrefs.py` (call graph + imports + FPU).
- Next: Phase 3 — start lifting, math core and hot leaves first.

### 2026-06-12 — Phase 1: disassembled, and it's small
Ran two passes over `.text`: pcrecomp's `disasm32` (portable baseline) and IDA Pro 9.1
headless (authoritative). Full writeup in [docs/PHASE1.md](docs/PHASE1.md).

- IDA recovered **1,932 functions** / 86,782 instruction heads. `.text` is 383 KB but
  only ~297 KB is code — the rest is data-in-code (jump tables, palettes, string
  tables) split across 1,086 ranges. This is why we trust IDA over a linear sweep.
- The real workload is **739 hand-written functions (~234 KB)**. The other ~1,200 are
  FLIRT-recognised CRT (313 — we *shim* these) and thunks (881 — trivial).
- **No function is larger than 3.2 KB.** The engine core lives in ~272 medium/large
  functions; the rest lift almost mechanically. This is a small, friendly target.
- Tooling pushed back to pcrecomp: gave `disasm32` a real CLI + honest coverage math,
  and added `ida/ida_funcs.py` (function catalog with FLIRT/thunk flags).
- Next: Phase 2 — call graph from the entry point, sort the 739 into subsystems.

### 2026-06-11 — Phase 0: it's Fury³
Surveyed ~1,080 Windows 3.x/9x titles for the next recomp target. Shortlisted five,
picked Fury³. Ran `pe_analyze` on `FURY3.EXE`:

- Single 645 KB PE32, i386, one un-packed `.text` (383 KB of code), no DRM.
- **160 imports, 5 DLLs**: GDI32 (20), KERNEL32 (61), USER32 (60), WINMM (16), comdlg32 (3).
- Renderer is a software rasterizer → 8-bit DIB → `StretchBlt`. No DirectX anywhere.
- Verdict: about the cleanest OS surface a 1995 commercial 3D game could possibly have.
  Pipeline locked: `disasm32 → lift32 → SDL2 compat`. Onward to Phase 1.

---

## License

Tooling and original code in this repo: MIT. _Fury³_ and all its assets are property
of their respective owners; none are included here. This is a preservation and
interoperability project.

---

*"everything old is new again." — built with stubbornness by [sp00nznet](https://github.com/sp00nznet)*
