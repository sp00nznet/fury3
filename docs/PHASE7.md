# Phase 7 — Real I/O & Assets (in progress)

**Status: 🟡 in progress (2026-06-13). The game runs ~2.7M function calls into its
own logic with real data loaded.** It boots, loads its actual POD game assets, parses
data files, and runs deep into model/asset loading before an asset-lookup edge case.

## What got built

With bring-up complete (Phase 6), the game needed real file I/O and its data. We built
a complete host-backed I/O layer and gave it the real assets.

### A real file + stdio layer (`recomp_runtime.c` + `shims_impl.c`)

The game does its file access through the **MSVC CRT stdio family**, and the lifted
`_iob` FILE table isn't viable, so we host-shim the whole family onto real files:

- **`CreateFileA`/`ReadFile`/`WriteFile`/`SetFilePointer`/`CloseHandle`/`GetFileType`**
  — Win32-backed, with a small handle table.
- **`fopen`/`fclose`/`fread`/`fwrite`/`fseek`/`ftell`/`fgets`/`_filbuf`/`fprintf`/`fflush`**
  — host-shimmed. `fopen` returns a *real, mapped* MSVC-style FILE struct (with
  `_cnt=0` so `getc` falls through to `_filbuf`, and our file-slot index in `_file`),
  because the game dereferences the FILE pointer directly.
- **`_stat`** — fills the MSVC `_stat` struct (st_mode/st_size) from host file info.
- **`GetPrivateProfile*`/`WritePrivateProfileStringA`** — real `FURY3.INI` via Win32.
- A **null-safe formatter** shared by `sprintf`/`printf`/`fprintf` (prints `(null)`
  for a null `%s`, matching MSVC) — the game floods debug logs, and the lifted
  `__output` dereferenced null args.

### Path translation + basename index

Game paths (`.\system\fury3.ini`, `C:\FURY3\...`, bare `mapback.raw`) are translated
to live under `gamedata/`. The game also opens many assets by **bare name**
(`laser.bin` is really `MODELS/LASER.BIN`), so we build a one-time **basename index**
of the game tree and resolve bare names against it when the literal path is missing.

### The game's data: POD archives

Fury3's data lives in **POD archives** (`startup.pod` 4 MB, `fury3.pod` 44 MB —
Terminal Reality's format) shipped on the CD. `tools/extract_pod.py` unpacks them
(`u32 count`, 80-byte comment, then `{name[32], size, offset}` entries) — **3,581
asset files**: ART, LEVELS, MODELS, MUSIC, SOUND, FOG. We also author `pod.ini` (the
`[Game]` POD manifest the game reads).

## How far it runs

```
WinMain → window → frame loop → load VGA palette (ART/VGA.ACT) → parse data files
(fscanf via _filbuf) → load models/assets → ... ~2,676,410 function calls ...
```

The game loads its real palette, parses its config and data files, and runs deep into
asset loading — millions of instructions of *actual game logic*, all reading real
data off disk through the shim layer. It currently exits(1) after the intro/init when
it can't resolve one asset (`laser.bin`).

## Current frontier

Two things remain for visible gameplay:

1. **The game's POD virtual filesystem.** The game has its *own* POD layer (lookup
   table at `0x4FF600`): for some assets it scans the mounted POD directory rather
   than hitting disk. That mount isn't fully populated, so POD-only lookups
   (`laser.bin`) miss even though the file exists on disk. Either get the game's POD
   mount to work, or extend the basename index so the game's loose-disk fallback
   always resolves.
2. **The render path → first pixels.** `CreateDIBSection`/`StretchBlt` are still
   stubs. The game renders into a 320×200 DIB; wiring that to a real Win32 window
   (the host exe is already a GUI app) is what puts pixels on screen.

## Artifacts

- `tools/extract_pod.py` — POD1 archive extractor (committed)
- `gamedata/` — extracted assets + PODs (gitignored; bring your own Fury3 data)
- `src/runtime/recomp_runtime.c` — host file/stdio/INI/stat layer + basename index
- `src/runtime/shims_impl.c` — the stdio + I/O shims

No pcrecomp/lifter changes this phase — it's all project-side runtime/shims.
