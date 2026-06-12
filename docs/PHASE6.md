# Phase 6 — Bring-up (in progress)

**Status: 🟡 in progress (2026-06-12).** The recompiled binary now executes the
entire MSVC CRT startup. It terminates cleanly via `ExitProcess(0)` during CRT
init, just before the game's `WinMain`. No window yet — but we went from *faulting
on the very first instruction* to *running hundreds of instructions and dozens of
API calls deep into the C runtime*.

## Where we started

`--run` called the entry point and faulted immediately:

```
mov eax, dword ptr fs:[0]   ->  eax = MEM32(0);   // read VA 0 -> access violation
```

## Two fundamental lifter bugs fixed (pushed to pcrecomp)

### 1. `fs:`/`gs:` segment overrides were dropped

The lifter's memory-operand formatter ignored the segment register, so `fs:[0]`
(the TIB / SEH chain head that MSVC CRT startup reads first) lifted to `MEM32(0)`
— a null read. Fixed `_fmt_mem_addr` to route `fs:`/`gs:` accesses through a
runtime base:

```c
fs:[disp]  ->  MEM32(FS_BASE + (disp))
```

The runtime now allocates a **simulated TIB** and points `FS_BASE` at it
(ExceptionList = -1, StackBase/StackLimit, Self). `cs/ds/es/ss` stay flat.

### 2. `ret` didn't pop the return address — ESP drifted 4 bytes per call

`RECOMP_CALL` pushes a dummy return address, but the lifted `ret` emitted just
`return;` (and `ret N` emitted `esp += N`) — **neither popped the 4-byte return
address**. Every call drifted the simulated ESP down by 4, and after a few hundred
CRT calls the dummy sentinel got read as a function argument (we caught a
`VirtualAlloc(size = 0xDEAD1000)`). Fixed:

```
ret      ->  esp += 4;       return;
ret N    ->  esp += 4 + N;   return;
```

### 3. Configurable return sentinel

Made the dummy return address a `RECOMP_RETADDR` macro (default unchanged at
`0xDEAD0000` for other projects). Fury3 builds with `-DRECOMP_RETADDR=0u` so that
if a value ever still leaks, it's a benign `0` instead of a multi-gigabyte size.

## The CRT-bootstrap shim layer

With the lifter fixed, CRT startup ran far enough to depend on real Win32 behavior.
Hand-wrote ~22 shims (`src/runtime/shims_impl.c`) plus a simulated heap:

- **Heap**: a 128 MB region with a page-aligned bump allocator backing
  `VirtualAlloc`/`GlobalAlloc` (the CRT small-block heap reserves & commits through
  these).
- **Process/env**: `GetVersion`, `GetCommandLineA`, `GetModuleFileNameA`,
  `GetModuleHandleA`, `GetStartupInfoA`, `GetEnvironmentStrings`,
  `GetCurrentDirectoryA`, `GetACP`/`GetOEMCP`/`GetCPInfo`.
- **I/O**: `GetStdHandle`, `GetFileType`, `WriteFile` (→ host stdout),
  `GlobalMemoryStatus`.
- **`ExitProcess`** actually terminates (so we observe clean exits instead of
  running into garbage).

## How far it gets now

```
[*] runtime initialized.
[*] calling entry point sub_00453081 ...
[import-stub] GetLastError
[ExitProcess] game called ExitProcess(0) - terminating
```

The CRT startup runs to completion: heap init (multiple `VirtualAlloc`
reserve/commit pairs), `_ioinit`, command-line/environment setup, and the
`_initterm` initializer tables — hundreds of instructions, all dispatch and import
bridging working. Then it calls `ExitProcess(0)`.

**`WinMain` (`sub_0040BA90`) is confirmed *not yet* entered** — a runtime
manual-override hook on its VA (`recomp_lookup_manual`) never fires. So a CRT-init
path diverts to `exit()` before the `WinMain` call at `0x4531A4`.

## The map to `WinMain`

We traced the exact startup chain so the next session starts with a map:

```
sub_00453081  _mainCRTStartup  (heap/io/argv/env/_cinit, then:)
  GetModuleHandleA -> hInstance
  call sub_00401A05  (thunk) -> jmp sub_0040BA90   <-- the game's WinMain
  push eax (WinMain return)
  call sub_00451FF2  -> sub_00452040  doexit -> ExitProcess
```

`WinMain` (`sub_0040BA90`) itself is recovered and readable — it builds its module
path, strips the filename, `sprintf`s, and parses the command line before (in the
original) creating its window class.

## Next

1. Find the CRT-init function that diverts to `exit()` before `0x45319E` (suspect:
   a `_initterm` initializer hitting a stubbed dependency, or a residual
   control-flow/stack-precision case). A working debugger (the MSYS2 gdb is missing
   a DLL) or a direct-call tracer is the tool.
2. Once `WinMain` runs: implement the file-I/O shims (`CreateFileA`/`ReadFile`/
   `GetPrivateProfile*`) against the real game directory so it can load its config,
   then `RegisterClassA`/`CreateWindowExA` → the first window (Phase 7).

## Artifacts

- `src/runtime/shims_impl.c` — hand-written CRT-bootstrap shims (committed)
- `src/runtime/recomp_runtime.c` — TIB + heap + WinMain hook (committed)
- Build: add `-DRECOMP_RETADDR=0u`; see CMakeLists / docs.

## Pushed to pcrecomp this phase

- `lift/lift32.py` — `fs:`/`gs:` segment routing; `ret`/`ret N` now pop the return address.
- `runtime/recomp32/recomp_types.h` — `FS_BASE`/`GS_BASE`; configurable `RECOMP_RETADDR`.
