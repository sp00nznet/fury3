"""Phase 2 classification for Fury3: reachability, subsystem tagging, hot path,
and the FLIRT skip-list. Project-local (not a pcrecomp tool) — it encodes Fury3's
specific OS-API->subsystem mapping. Inputs: ida_funcs.json, ida_xrefs.json."""
import json, collections

funcs = {f["ea"]: f for f in json.load(open("analysis/ida_funcs.json"))["functions"]}
xr = json.load(open("analysis/ida_xrefs.json"))
nodes = {n["ea"]: n for n in xr["functions"]}
ENTRY = xr["entry"]

# --- OS API -> subsystem map (the only OS surface this game has) ---
SUBSYS = {
    "render": ["StretchBlt", "BitBlt", "CreateDIBSection", "SetDIBColorTable",
               "CreatePalette", "GetSystemPaletteEntries", "CreateCompatibleDC",
               "SelectObject", "DeleteObject", "SetStretchBltMode", "RealizePalette",
               "SelectPalette", "CreateDIBitmap", "GdiFlush", "GetDeviceCaps",
               "CreateCompatibleBitmap", "SetDIBitsToDevice", "GetDC", "ReleaseDC",
               "BeginPaint", "EndPaint", "InvalidateRect"],
    "audio":  ["waveOutOpen", "waveOutWrite", "waveOutReset", "waveOutClose",
               "waveOutPrepareHeader", "waveOutUnprepareHeader", "waveOutGetNumDevs",
               "waveOutGetDevCapsA", "timeSetEvent", "timeKillEvent", "timeGetTime",
               "mciSendCommandA"],
    "input":  ["GetAsyncKeyState", "GetKeyState", "PeekMessageA", "GetMessageA",
               "DispatchMessageA", "TranslateMessage", "SetCursorPos", "ShowCursor",
               "GetCursorPos", "ClipCursor", "SetCapture", "ReleaseCapture",
               "GetKeyboardState"],
    "window": ["CreateWindowExA", "RegisterClassA", "ShowWindow", "UpdateWindow",
               "DefWindowProcA", "SetWindowPos", "GetClientRect", "AdjustWindowRect",
               "DestroyWindow", "SetWindowLongA", "GetWindowLongA", "MessageBoxA",
               "LoadStringA", "LoadIconA", "LoadCursorA", "DialogBoxParamA",
               "SetWindowTextA", "GetSystemMetrics", "wsprintfA"],
    "io":     ["CreateFileA", "ReadFile", "WriteFile", "SetFilePointer", "CloseHandle",
               "GetPrivateProfileStringA", "GetPrivateProfileIntA",
               "WritePrivateProfileStringA", "FindResourceA", "LoadResource",
               "LockResource", "SizeofResource", "GlobalAlloc", "GlobalLock",
               "GlobalFree", "GlobalUnlock", "_lopen", "_lread", "_lclose",
               "GetModuleHandleA", "GetModuleFileNameA", "FindFirstFileA"],
    "dialog": ["GetOpenFileNameA", "GetSaveFileNameA"],
}
API2SUB = {api: sub for sub, apis in SUBSYS.items() for api in apis}
PRIORITY = ["render", "audio", "input", "window", "io", "dialog"]

# --- resolve MSVC incremental-linking thunks (call thunk -> jmp realfunc) ---
# This binary is an /INCREMENTAL build: nearly every call goes through a 5-byte
# jump thunk, which otherwise absorbs all the fan-in and flattens the call graph.
thunk_tgt = {}
for ea, f in funcs.items():
    if f["thunk"]:
        cs = nodes.get(ea, {}).get("callees", [])
        if len(cs) == 1:
            thunk_tgt[ea] = cs[0]

def resolve(ea):
    seen = 0
    while ea in thunk_tgt and seen < 8:
        ea = thunk_tgt[ea]
        seen += 1
    return ea

# --- reachability from entry over the thunk-collapsed call graph ---
live = set()
stack = [resolve(ENTRY)]
while stack:
    ea = stack.pop()
    if ea in live or ea not in nodes:
        continue
    live.add(ea)
    stack.extend(resolve(c) for c in nodes[ea]["callees"])

# --- true fan-in over resolved edges ---
fanin = collections.Counter()
for n in nodes.values():
    for c in {resolve(c) for c in n["callees"]}:
        fanin[c] += 1

real = {ea: f for ea, f in funcs.items() if not f["library"] and not f["thunk"]}

def fpu_density(ea):
    n = nodes.get(ea, {})
    ins = n.get("n_insns", 0) or 1
    return n.get("fpu_ops", 0) / ins

# --- classify every real function ---
classes = collections.Counter()
tags = {}
for ea, f in real.items():
    nd = nodes.get(ea, {})
    subs = {API2SUB[a] for a in nd.get("imports", []) if a in API2SUB}
    if subs:
        primary = min(subs, key=lambda s: PRIORITY.index(s))
        cls = "glue:" + primary
    elif fpu_density(ea) >= 0.12 and nd.get("n_insns", 0) >= 20:
        cls = "math3d"
    else:
        cls = "logic"
    tags[ea] = {"class": cls, "subs": sorted(subs), "fan_in": fanin.get(ea, 0),
                "fpu": nd.get("fpu_ops", 0), "n": nd.get("n_insns", 0),
                "size": f["size"], "name": f["name"], "live": ea in live}
    classes[cls] += 1

real_live = [ea for ea in real if ea in live]
print(f"== Phase 2 classification ==")
print(f"real functions: {len(real)}  (reachable from entry: {len(real_live)}, "
      f"dead/indirect-only: {len(real) - len(real_live)})")
print(f"entry: 0x{ENTRY:X}")
print("\nclass breakdown (real functions):")
for c, n in sorted(classes.items(), key=lambda x: -x[1]):
    print(f"  {c:16} {n:4}")

# --- glue layer: which functions touch the OS, by subsystem ---
print("\nOS glue functions by subsystem (the thin shim boundary):")
for sub in PRIORITY:
    g = [ea for ea in real if tags[ea]["class"] == "glue:" + sub]
    if g:
        apis = sorted({a for ea in g for a in nodes[ea]["imports"] if API2SUB.get(a) == sub})
        print(f"  {sub:8} {len(g):3} funcs  -> {', '.join(apis[:8])}{'...' if len(apis)>8 else ''}")

# --- hot path: highest fan-in real functions (the per-frame workhorses) ---
print("\nhot path — top 15 real functions by fan-in (most-called workhorses):")
hot = sorted(real, key=lambda ea: -tags[ea]["fan_in"])[:15]
for ea in hot:
    t = tags[ea]
    print(f"  0x{ea:08X}  fan_in={t['fan_in']:3}  fpu={t['fpu']:3}  {t['size']:5}b  {t['class']:12} {t['name']}")

# --- math3d core: highest FPU functions (3D transform / projection) ---
print("\n3D math core — top 12 real functions by FPU op count:")
m3 = sorted(real, key=lambda ea: -tags[ea]["fpu"])[:12]
for ea in m3:
    t = tags[ea]
    print(f"  0x{ea:08X}  fpu={t['fpu']:3}  dens={fpu_density(ea):.2f}  {t['size']:5}b  {t['class']:10} {t['name']}")

# --- write classification + skip list ---
skip = [{"ea": f["ea"], "name": f["name"]} for f in funcs.values() if f["library"]]
out = {
    "entry": ENTRY,
    "counts": {"total": len(funcs), "real": len(real), "real_live": len(real_live),
               "library_skip": len(skip), "classes": dict(classes)},
    "tags": {f"0x{ea:08X}": tags[ea] for ea in sorted(tags)},
    "flirt_skiplist": skip,
}
json.dump(out, open("analysis/classification.json", "w"), indent=1)
print(f"\nWrote analysis/classification.json (skip-list: {len(skip)} CRT funcs)")
