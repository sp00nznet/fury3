/*
 * Fury3 (Terminal Reality / Microsoft, 1995) - static recompilation host.
 *
 * A 32-bit host on pcrecomp's runtime/native32. The game is one executable,
 * FURY3.EXE, mapped at its own base 0x00400000 and lifted whole; its imports
 * (GDI, USER, KERNEL, WINMM, COMDLG) are Windows' own, called through the
 * bridge. It draws with plain GDI: its voxel renderer fills an 8-bit DIB
 * section, which it StretchBlts to its window.
 *
 * The window is pcrecomp's shared presenter (runtime/present): the game's
 * window DC is a screen of ours, an 8-bit DIB of the size the game is told
 * its window has (--res, 640x480 by default); every blit the game makes to
 * its window lands there as palette indices, and the presenter scales it into
 * the real window (any size, F11 fullscreen, F10 settings, fury3.ini).
 * --classic leaves the window to the game as it was. The pad drives the
 * game's own joystick code (pad.c); --wav taps the game's waveOut stream.
 * docs/bringup.md has every wall and its fix.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "recomp_trace.h"
#include "present/present_int.h"   /* present_fit: scripted clicks in frame pixels */
#include "fury3.h"

#define EXE_BASE 0x00400000u
#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static native32_module_t g_mods[] = { { "FURY3.EXE", EXE_BASE } };
static char g_game_dir[MAX_PATH];
static DWORD g_watchdog_s;
static int g_headless, g_scripted;
int g_classic;
volatile LONG g_frames;

static void pad_menu(void* m);
static void pad_command(int id);
present_hooks present_title = {
    .name = "Fury3", .ini = "fury3-recomp.ini", .section = "display", .scale = PRESENT_SHARP,
    .menu = pad_menu, .command = pad_command,
};

/* The game's message boxes go to the log. The "insert the CD" box is
 * OK/Cancel and OK retries forever: a box with Cancel answers Cancel. */
static void shim_MessageBoxA(void) {
    UINT type = ARG(3);
    fprintf(stderr, "[messagebox] %s: %s\n", (char*)(uintptr_t)ARG(2), (char*)(uintptr_t)ARG(1));
    switch (type & 0xF) {
    case MB_OKCANCEL: case MB_RETRYCANCEL: case MB_YESNOCANCEL: g_eax = IDCANCEL; break;
    case MB_YESNO: g_eax = IDNO; break;
    case MB_ABORTRETRYIGNORE: g_eax = IDABORT; break;
    default: g_eax = IDOK;
    }
    g_esp += 4 + 4 * 4;
}

/* ---- the screen ------------------------------------------------------------
 * The game's window DC is g_screen, an 8-bit top-down DIB section of the size
 * the game believes its client area is (g_w x g_h). A blit to it from one of
 * the game's 8-bit DIB sections copies indices, nearest when stretched; the
 * colours are that DIB's colour table, which the game sets with
 * SetDIBColorTable. The presenter turns indices into colour when it draws. */
static int g_w = 640, g_h = 480;
static HWND g_wnd;
static HDC g_screen;
static uint8_t* g_screen_px;
static int g_pitch;
static volatile LONG g_dirty;
static uint32_t g_pal[256];
static WNDPROC g_game_proc;
static HDC g_paint_dc;
static DWORD g_presented_at;

static int ours(HWND h) { return !g_classic && h && h == g_wnd; }

static void screen_make(void) {
    struct { BITMAPINFOHEADER h; RGBQUAD q[256]; } bi = { { sizeof(BITMAPINFOHEADER), g_w, -g_h, 1, 8, BI_RGB } };
    for (int i = 0; i < 256; i++) bi.q[i].rgbRed = bi.q[i].rgbGreen = bi.q[i].rgbBlue = (BYTE)i;
    g_screen = CreateCompatibleDC(NULL);
    SelectObject(g_screen, CreateDIBSection(g_screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, (void**)&g_screen_px, NULL, 0));
    g_pitch = (g_w + 3) & ~3;
}

/* GetObject does not say which way up a DIB section is, so the top-down ones
 * are noted as they are made. ponytail: a fixed table; the game keeps a few. */
static HBITMAP g_topdown[256];

static HBITMAP WINAPI f3_CreateDIBSection(HDC dc, const BITMAPINFO* bi, UINT use, void** bits, HANDLE sec, DWORD off) {
    HBITMAP b = CreateDIBSection(dc, bi, use, bits, sec, off);
    for (int i = 0; b && i < 256; i++) if (g_topdown[i] == b) g_topdown[i] = NULL;   /* a reused handle */
    if (b && bi->bmiHeader.biHeight < 0)
        for (int i = 0; i < 256; i++)
            if (!g_topdown[i] || GetObjectType(g_topdown[i]) != OBJ_BITMAP) { g_topdown[i] = b; break; }
    printf("[dib] %ldx%ld %d-bit %s -> %p\n", bi->bmiHeader.biWidth, bi->bmiHeader.biHeight,
           bi->bmiHeader.biBitCount, use == DIB_PAL_COLORS ? "pal" : "rgb", (void*)b);
    return b;
}

/* An 8-bit DIB section's bits in dc, top row first (pitch < 0 for a bottom-up one). */
static int dib8(HDC dc, const uint8_t** top, int* w, int* h, int* pitch) {
    DIBSECTION ds;
    int down = 0;
    HBITMAP b = (HBITMAP)GetCurrentObject(dc, OBJ_BITMAP);
    if (!b || GetObjectA(b, sizeof ds, &ds) != sizeof ds || ds.dsBm.bmBitsPixel != 8 || !ds.dsBm.bmBits) return 0;
    for (int i = 0; i < 256 && !down; i++) down = g_topdown[i] == b;
    *w = ds.dsBm.bmWidth, *h = ds.dsBm.bmHeight;
    *top = (const uint8_t*)ds.dsBm.bmBits;
    *pitch = ds.dsBm.bmWidthBytes;
    if (!down) *top += (size_t)(*h - 1) * *pitch, *pitch = -*pitch;
    return 1;
}

/* A blit into the screen from an 8-bit DIB section: its indices and its
 * colour table. 0: not that case, GDI does it. */
static int screen_blit(int dx, int dy, int dw, int dh, HDC src, int sx, int sy, int sw, int sh) {
    const uint8_t* s;
    int w, h, p;
    RGBQUAD q[256];
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || !dib8(src, &s, &w, &h, &p)) return 0;
    GdiFlush();
    if (GetDIBColorTable(src, 0, 256, q) == 256) {
        for (int i = 0; i < 256; i++) g_pal[i] = (uint32_t)q[i].rgbRed << 16 | q[i].rgbGreen << 8 | q[i].rgbBlue;
        SetDIBColorTable(g_screen, 0, 256, q);   /* the game's own GDI drawing matches against it */
    }
    for (int y = 0; y < dh; y++) {
        int ty = dy + y, fy = sy + (int)((long long)y * sh / dh);
        if (ty < 0 || ty >= g_h || fy < 0 || fy >= h) continue;
        uint8_t* d = g_screen_px + (size_t)ty * g_pitch;
        const uint8_t* r = s + (ptrdiff_t)fy * p;
        for (int x = 0; x < dw; x++) {
            int tx = dx + x, fx = sx + (dw == sw ? x : (int)((long long)x * sw / dw));
            if (tx >= 0 && tx < g_w && fx >= 0 && fx < w) d[tx] = r[fx];
        }
    }
    InterlockedExchange(&g_dirty, 1);
    return 1;
}

/* Under the presenter's procedure: the game sees its own resolution, and the
 * pointer it reads is where its last mouse message was (frame pixels). */
static volatile LONG g_cur_x = 320, g_cur_y = 240;

static LRESULT CALLBACK game_side(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST && m != WM_MOUSEWHEEL)
        InterlockedExchange(&g_cur_x, (short)LOWORD(lp)), InterlockedExchange(&g_cur_y, (short)HIWORD(lp));
    if (m == WM_SIZE) lp = MAKELPARAM(g_w, g_h);
    if (m == WM_WINDOWPOSCHANGING) return DefWindowProcA(h, m, wp, lp);
    return CallWindowProcA(g_game_proc, h, m, wp, lp);
}

static void record_frame(void);

static void screen_present(void) {
    DWORD now = GetTickCount();
    if (!g_screen || !g_wnd || !g_dirty || now - g_presented_at < 8) return;
    InterlockedExchange(&g_dirty, 0);
    g_presented_at = now;
    InterlockedIncrement(&g_frames);
    GdiFlush();
    present_frame f = { g_screen_px, g_w, g_h, 8, g_pitch, g_pal, 4, 3 };
    int first = !g_game_proc;
    present_show(g_wnd, &f);
    if (first) {
        g_game_proc = (WNDPROC)present_swap_game_proc((void*)game_side);
        int x, y, w, h;
        RECT wa;
        if (present_saved_place(&x, &y, &w, &h)) SetWindowPos(g_wnd, NULL, x, y, w, h, SWP_NOZORDER);
        else if (!g_present.fullscreen && SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
            h = (wa.bottom - wa.top) * 85 / 100;
            present_resize(h * 4 / 3, h);
        }
    }
    record_frame();
}

/* ---- the game's window calls, answered for the screen (native32_redirect) -- */

static HWND WINAPI f3_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD st, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE hi, LPVOID p) {
    if (!g_classic) present_dpi_aware();
    HWND r = CreateWindowExA(ex, cls, name, st, x, y, w, h, parent, menu, hi, p);
    printf("[window] %s %dx%d style %08lX -> %p\n", name ? name : "", w, h, st, (void*)r);
    if (r && !parent && !g_wnd) g_wnd = r;
    return r;
}

static HDC WINAPI f3_GetDC(HWND h) {
    static int n = 8;
    if (n > 0) n--, printf("[getdc] %p%s\n", (void*)h, ours(h) ? " (ours)" : "");
    return ours(h) ? g_screen : GetDC(h);
}

/* The game plays only while it is the active application (WM_ACTIVATEAPP).
 * On --headless's private desktop no window is ever activated, so it is told
 * it is when its window is shown. */
static BOOL WINAPI f3_ShowWindow(HWND h, int cmd) {
    printf("[show] %p %d%s\n", (void*)h, cmd, h == g_wnd ? " (the game's window)" : "");
    BOOL r = ShowWindow(h, cmd);
    if (g_headless && h == g_wnd && cmd != SW_HIDE) PostMessageA(h, WM_ACTIVATEAPP, TRUE, 0);
    return r;
}

static int WINAPI f3_ReleaseDC(HWND h, HDC dc) {
    if (dc && dc == g_screen) { InterlockedExchange(&g_dirty, 1); return 1; }
    return ReleaseDC(h, dc);
}

static HDC WINAPI f3_BeginPaint(HWND h, LPPAINTSTRUCT ps) {
    HDC dc = BeginPaint(h, ps);
    if (!ours(h) || !dc) return dc;
    g_paint_dc = dc;
    ps->hdc = g_screen;
    return g_screen;
}

static BOOL WINAPI f3_EndPaint(HWND h, const PAINTSTRUCT* ps) {
    if (ours(h) && ps->hdc == g_screen) {
        PAINTSTRUCT real = *ps;
        real.hdc = g_paint_dc;
        InterlockedExchange(&g_dirty, 1);
        return EndPaint(h, &real);
    }
    return EndPaint(h, ps);
}

/* The game draws its window in WM_PAINT, after InvalidateRect. On
 * --headless's private desktop (never the input desktop) Windows makes no
 * WM_PAINT for any window, so there the paint is posted. */
static BOOL WINAPI f3_InvalidateRect(HWND h, const RECT* r, BOOL erase) {
    BOOL ok = InvalidateRect(h, r, erase);
    if (g_headless && ours(h)) PostMessageA(h, WM_PAINT, 0, 0);
    return ok;
}

static BOOL WINAPI f3_PeekMessageA(LPMSG m, HWND h, UINT lo, UINT hi, UINT flags) {
    for (;;) {
        if (!g_classic) screen_present();
        pad_poll();
        BOOL r = PeekMessageA(m, h, lo, hi, flags);
        if (r && (flags & PM_REMOVE) && !g_classic && present_takes_message(m)) {
            TranslateMessage(m);
            DispatchMessageA(m);
            continue;
        }
        return r;
    }
}

static BOOL WINAPI f3_MoveWindow(HWND h, int x, int y, int w, int hh, BOOL rp) {
    return ours(h) ? TRUE : MoveWindow(h, x, y, w, hh, rp);
}

static BOOL WINAPI f3_SetWindowPos(HWND h, HWND after, int x, int y, int w, int hh, UINT f) {
    return ours(h) ? TRUE : SetWindowPos(h, after, x, y, w, hh, f);
}

static BOOL WINAPI f3_GetClientRect(HWND h, LPRECT r) {
    if (ours(h)) { SetRect(r, 0, 0, g_w, g_h); return TRUE; }
    return GetClientRect(h, r);
}

static BOOL WINAPI f3_GetWindowRect(HWND h, LPRECT r) {
    if (ours(h)) { SetRect(r, 0, 0, g_w, g_h); return TRUE; }
    return GetWindowRect(h, r);
}

static BOOL WINAPI f3_BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop);
static BOOL WINAPI f3_StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop);

static BOOL WINAPI f3_PatBlt(HDC d, int x, int y, int w, int h, DWORD rop) {
    if (d && d == g_screen) InterlockedExchange(&g_dirty, 1);
    return PatBlt(d, x, y, w, h, rop);
}

/* The cursor: frame pixels under the presenter; in a scripted or headless
 * run never the user's real pointer. */
static BOOL WINAPI f3_SetCursorPos(int x, int y) {
    if (g_classic && !g_scripted && !g_headless) return SetCursorPos(x, y);
    InterlockedExchange(&g_cur_x, x), InterlockedExchange(&g_cur_y, y);
    return TRUE;
}

/* ---- the game's files -------------------------------------------------------
 * system\fury3.ini's [CD-ROM] names the two POD archives and the movies by
 * the absolute paths Setup wrote (C:\FURY3\System\startup.pod, the CD's
 * D:\fury3\system\...). They are answered from the game folder instead,
 * wherever the file is there: system\, or the folder itself. */
static int find_in_game(const char* name, char* out, DWORD n) {
    static const char* dirs[] = { "\\system\\", "\\SYSTEM\\", "\\" };
    for (int i = 0; i < 3; i++) {
        _snprintf(out, n - 1, "%s%s%s", g_game_dir, dirs[i], name);
        out[n - 1] = 0;
        if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return 1;
    }
    return 0;
}

static DWORD WINAPI f3_GetPrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR def, LPSTR out, DWORD n, LPCSTR file) {
    char p[MAX_PATH];
    const char* want = NULL;
    if (sec && key && out && n && !_stricmp(sec, "CD-ROM")) {
        if (!_stricmp(key, "startupPodName")) want = "STARTUP.POD";
        else if (!_stricmp(key, "gamePodName")) want = "FURY3.POD";
        else if (!_stricmp(key, "CDROMPath")) want = "story";
    }
    if (want && find_in_game(want, p, sizeof p)) {
        lstrcpynA(out, p, n);
        printf("[ini] [CD-ROM] %s = %s\n", key, out);
        return (DWORD)strlen(out);
    }
    return GetPrivateProfileStringA(sec, key, def, out, n, file);
}

/* Windows 95 (4.0, build 950), the system the game was made for. On a
 * Windows NT version it goes full screen through DISPDIB.DLL's DisplayDib
 * window, which today's Windows answers with an empty popup that never
 * draws; on 95 it plays in its own window, the presenter's. */
static DWORD WINAPI f3_GetVersion(void) { return 0xC3B60004u; }

/* The game's dialogs, named in the log (a modal one waits for its answer;
 * a headless run's --key goes to it). */
static INT_PTR WINAPI f3_DialogBoxParamA(HINSTANCE hi, LPCSTR tpl, HWND parent, DLGPROC proc, LPARAM lp) {
    printf("[dialog] %u\n", IS_INTRESOURCE(tpl) ? (unsigned)(uintptr_t)tpl : 0);
    INT_PTR r = DialogBoxParamA(hi, tpl, parent, proc, lp);
    printf("[dialog] %u -> %d\n", IS_INTRESOURCE(tpl) ? (unsigned)(uintptr_t)tpl : 0, (int)r);
    return r;
}

static void redirect_window_calls(void) {
    native32_redirect("DialogBoxParamA", (void*)f3_DialogBoxParamA);
    native32_redirect("ShowWindow", (void*)f3_ShowWindow);
    native32_redirect("GetVersion", (void*)f3_GetVersion);
    native32_redirect("GetPrivateProfileStringA", (void*)f3_GetPrivateProfileStringA);
    native32_redirect("BitBlt", (void*)f3_BitBlt);
    native32_redirect("StretchBlt", (void*)f3_StretchBlt);
    native32_redirect("SetCursorPos", (void*)f3_SetCursorPos);
    native32_redirect("CreateWindowExA", (void*)f3_CreateWindowExA);
    native32_redirect("PeekMessageA", (void*)f3_PeekMessageA);
    native32_redirect("CreateDIBSection", (void*)f3_CreateDIBSection);
    sound_redirect();
    pad_redirect();
    if (g_classic) return;
    native32_redirect("GetDC", (void*)f3_GetDC);
    native32_redirect("ReleaseDC", (void*)f3_ReleaseDC);
    native32_redirect("BeginPaint", (void*)f3_BeginPaint);
    native32_redirect("EndPaint", (void*)f3_EndPaint);
    native32_redirect("PatBlt", (void*)f3_PatBlt);
    native32_redirect("InvalidateRect", (void*)f3_InvalidateRect);
    native32_redirect("MoveWindow", (void*)f3_MoveWindow);
    native32_redirect("SetWindowPos", (void*)f3_SetWindowPos);
    native32_redirect("GetClientRect", (void*)f3_GetClientRect);
    native32_redirect("GetWindowRect", (void*)f3_GetWindowRect);
}

/* ---- diagnostics ---------------------------------------------------------- */

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X  (called from 0x%08X)\n", va, g_cur_func);
    recomp_dump_trace("not-lifted");
    native32_dump_icalls(8);
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 2);
}

recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    HMODULE hm;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)r->ExceptionAddress, &hm) && hm != GetModuleHandleA(NULL))
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedExchange(&once, 1)) { Sleep(5000); TerminateProcess(GetCurrentProcess(), 3); }
    fprintf(stderr, "\n=== fault 0x%08lX at %p, thread %lu ===\n", r->ExceptionCode, r->ExceptionAddress,
            GetCurrentThreadId());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        fprintf(stderr, "  %s of 0x%08X\n", r->ExceptionInformation[0] == 0 ? "read" :
                r->ExceptionInformation[0] == 1 ? "write" : "execute", (uint32_t)r->ExceptionInformation[1]);
    fprintf(stderr, "  in lifted sub_%08X, last native call %s\n", g_cur_func, g_cur_import);
    fprintf(stderr, "  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
            g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    native32_dump_icalls(12);
    recomp_trace_flush();
    sound_close();
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Where the game's first thread is, when the watchdog fires: its EIP and the
 * return addresses on its stack, named by dbghelp (exports of Windows' DLLs,
 * the host's own functions from its PDB). The lifted code's own place is
 * g_cur_func, but a thread blocked in a native call (a modal loop, a wait)
 * shows only here. */
static HANDLE g_main_thread;

static void name_addr(HANDLE proc, DWORD64 a) {
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO* s = (SYMBOL_INFO*)buf;
    DWORD64 off = 0;
    char mod[MAX_PATH] = "?";
    HMODULE hm;
    s->SizeOfStruct = sizeof(SYMBOL_INFO), s->MaxNameLen = 255;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)a, &hm))
        GetModuleFileNameA(hm, mod, sizeof mod);
    const char* m = strrchr(mod, '\\');
    if (SymFromAddr(proc, a, &off, s)) fprintf(stderr, "    %08llX %s!%s+0x%llX\n", a, m ? m + 1 : mod, s->Name, off);
    else fprintf(stderr, "    %08llX %s\n", a, m ? m + 1 : mod);
}

static void main_thread_stack(void) {
    CONTEXT c = { 0 };
    HANDLE proc = GetCurrentProcess();
    if (!g_main_thread || SuspendThread(g_main_thread) == (DWORD)-1) return;
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (GetThreadContext(g_main_thread, &c)) {
        SymInitialize(proc, NULL, TRUE);
        fprintf(stderr, "  the game's first thread: eip=%08lX esp=%08lX\n", c.Eip, c.Esp);
        name_addr(proc, c.Eip);
        int n = 0;
        for (DWORD p = c.Esp; p < c.Esp + 0x8000 && n < 40; p += 4) {
            MEMORY_BASIC_INFORMATION mi;
            DWORD v;
            if (!VirtualQuery((void*)(uintptr_t)p, &mi, sizeof mi) || mi.State != MEM_COMMIT) break;
            v = *(DWORD*)(uintptr_t)p;
            if (VirtualQuery((void*)(uintptr_t)v, &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.Type == MEM_IMAGE &&
                (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
                name_addr(proc, v);
                n++;
            }
        }
    }
    ResumeThread(g_main_thread);
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    main_thread_stack();
    if (g_wnd) {
        RECT u = { 0 }, c = { 0 };
        BOOL upd = GetUpdateRect(g_wnd, &u, FALSE);
        GetClientRect(g_wnd, &c);
        fprintf(stderr, "  the game's window: style %08lX, visible %d, iconic %d, client %ldx%ld, update %d (%ld,%ld-%ld,%ld)\n",
                (unsigned long)GetWindowLongA(g_wnd, GWL_STYLE), IsWindowVisible(g_wnd), IsIconic(g_wnd), c.right, c.bottom, upd, u.left, u.top, u.right, u.bottom);
    }
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X, last native call %s, %u indirect calls, %ld frames\n",
            g_watchdog_s, g_cur_func, g_cur_import, g_icall_count, g_frames);
    native32_dump_icalls(8);
    recomp_trace_flush();
    sound_close();
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

/* ---- --shot S FILE: the frame the game presents ---------------------------
 * The screen (or, with --classic, a 32-bit shadow of the game's blits to its
 * window: on --headless's private desktop a copy of the window is black). */
static DWORD g_shot_s[32];
static char g_shot_file[32][MAX_PATH];
static int g_shots;
static volatile LONG g_shot_due = -1;
static HDC g_shadow;
static uint8_t* g_shadow_px;     /* --classic: BGRX, top-down, 640x480 */

static BOOL CALLBACK find_window(HWND w, LPARAM out) {
    DWORD pid;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w)) { *(HWND*)out = w; return FALSE; }
    return TRUE;
}

static HWND game_window(void) {
    HWND w = g_wnd;
    if (!w) EnumWindows(find_window, (LPARAM)&w);
    return w;
}

/* Keys go to the game's dialog while one is up (class #32770), else its
 * window. Visible or not: DialogBox shows its dialog only once the queue is
 * empty, which the busy headless run may not reach for a while. */
static BOOL CALLBACK find_dialog(HWND w, LPARAM out) {
    DWORD pid;
    char cls[16];
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && GetClassNameA(w, cls, sizeof cls) && !strcmp(cls, "#32770")) {
        *(HWND*)out = w;
        return FALSE;
    }
    return TRUE;
}

static HWND key_window(void) {
    HWND w = NULL;
    GUITHREADINFO gi = { sizeof gi };
    EnumWindows(find_dialog, (LPARAM)&w);
    if (!w) return game_window();
    /* the dialog's focused control: the dialog manager (IsDialogMessage in
     * its modal loop) takes Enter, Esc and Tab from there */
    if (GetGUIThreadInfo(GetWindowThreadProcessId(w, NULL), &gi) && gi.hwndFocus && IsChild(w, gi.hwndFocus))
        return gi.hwndFocus;
    return w;
}

static void write_bmp(const char* file, int w, int h, const uint8_t* bgr, DWORD stride) {
    BITMAPINFOHEADER bh = { sizeof bh, w, h, 1, 24, BI_RGB };
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bh + stride * h, 0, 0, sizeof fh + sizeof bh };
    FILE* f = fopen(file, "wb");
    if (!f) return;
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&bh, sizeof bh, 1, f);
    fwrite(bgr, stride * h, 1, f);
    fclose(f);
    printf("[shot] %dx%d -> %s\n", w, h, file);
}

static uint32_t* frame_bgrx(int* w, int* h) {
    uint32_t* out;
    if (g_screen_px) {
        *w = g_w, *h = g_h;
        if (!(out = (uint32_t*)malloc((size_t)g_w * g_h * 4))) return NULL;
        for (int y = 0; y < g_h; y++)
            for (int x = 0; x < g_w; x++) out[y * g_w + x] = g_pal[g_screen_px[(size_t)y * g_pitch + x]];
        return out;
    }
    if (!g_shadow_px) return NULL;
    *w = 640, *h = 480;
    if (!(out = (uint32_t*)malloc(640 * 480 * 4))) return NULL;
    GdiFlush();
    memcpy(out, g_shadow_px, 640 * 480 * 4);
    return out;
}

static void shot_write(LONG due) {
    int w, h;
    uint32_t* px;
    if (due < 0 || !(px = frame_bgrx(&w, &h))) return;
    DWORD stride = (w * 3 + 3) & ~3u;
    uint8_t* out = (uint8_t*)calloc(stride, h);
    for (int y = 0; out && y < h; y++)
        for (int x = 0; x < w; x++) memcpy(out + (size_t)(h - 1 - y) * stride + x * 3, px + y * w + x, 3);
    if (out) write_bmp(g_shot_file[due], w, h, out, stride);
    free(out);
    free(px);
    InterlockedExchange(&g_shot_due, -1);
}

static void record_frame(void) {}

static void shadow_blit(HDC dst, int dx, int dy, int dw, int dh, HDC src, int sx, int sy, int sw, int sh) {
    if (!WindowFromDC(dst) || !g_shots) return;
    if (!g_shadow) {
        BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), 640, -480, 1, 32, BI_RGB } };
        g_shadow = CreateCompatibleDC(NULL);
        SelectObject(g_shadow, CreateDIBSection(g_shadow, &bi, DIB_RGB_COLORS, (void**)&g_shadow_px, NULL, 0));
    }
    if (dw == sw && dh == sh) BitBlt(g_shadow, dx, dy, dw, dh, src, sx, sy, SRCCOPY);
    else StretchBlt(g_shadow, dx, dy, dw, dh, src, sx, sy, sw, sh, SRCCOPY);
    InterlockedIncrement(&g_frames);
}

static int g_blitlog = 12;
static void blitlog(const char* f, HDC d, int x, int y, int w, int h, HDC s, int sw, int sh, DWORD rop) {
    static int last_sw, last_sh;
    if (g_blitlog <= 0 && sw == last_sw && sh == last_sh) return;   /* the first 12, then each new size */
    g_blitlog--, last_sw = sw, last_sh = sh;
    printf("[blit] %s to %p%s (%d,%d %dx%d) from %p %dx%d rop %08lX\n", f, (void*)d, d == g_screen ? " (screen)" : "",
           x, y, w, h, (void*)s, sw, sh, (unsigned long)rop);
}

static BOOL WINAPI f3_BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop) {
    blitlog("BitBlt", d, x, y, w, h, s, w, h, rop);
    if (d && d == g_screen) {
        if (s && rop == SRCCOPY && screen_blit(x, y, w, h, s, sx, sy, w, h)) return TRUE;
        InterlockedExchange(&g_dirty, 1);
        return BitBlt(d, x, y, w, h, s, sx, sy, rop);
    }
    BOOL r = BitBlt(d, x, y, w, h, s, sx, sy, rop);
    if (g_classic && s && rop == SRCCOPY) shadow_blit(d, x, y, w, h, s, sx, sy, w, h);
    return r;
}

static BOOL WINAPI f3_StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop) {
    blitlog("StretchBlt", d, x, y, w, h, s, sw, sh, rop);
    if (d && d == g_screen) {
        if (s && rop == SRCCOPY && screen_blit(x, y, w, h, s, sx, sy, sw, sh)) return TRUE;
        InterlockedExchange(&g_dirty, 1);
        return StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop);
    }
    BOOL r = StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop);
    if (g_classic && s && rop == SRCCOPY) shadow_blit(d, x, y, w, h, s, sx, sy, sw, sh);
    return r;
}

static DWORD WINAPI shot_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_shots; i++) {
        DWORD at = t0 + g_shot_s[i] * 1000, now = GetTickCount();
        if (at > now) Sleep(at - now);
        /* ponytail: read without a lock; a torn frame is fine for a shot. */
        InterlockedExchange(&g_shot_due, i);
        shot_write(i);
    }
    return 0;
}

/* ---- --key VK@S, --hold VK@S,MS, --click X,Y@S ----------------------------
 * Posted to the game window, not SendInput: under --headless the window is on
 * a desktop of its own, and SendInput would type into the user's session. */
static struct { int x, y; WORD vk; DWORD at, ms; } g_input[128];
static int g_ninput;

static LPARAM client_lp(HWND w, int x, int y) {
    RECT cr;
    present_rect r;
    present_frame f = { g_screen_px, g_w, g_h, 8, g_pitch, g_pal, 4, 3 };
    if (g_classic || !GetClientRect(w, &cr)) return MAKELPARAM(x, y);
    present_fit(cr.right, cr.bottom, &f, g_present.scale, &r);
    int dw = r.right - r.left, dh = r.bottom - r.top;
    return MAKELPARAM(r.left + (x * dw + g_w - 1) / g_w, r.top + (y * dh + g_h - 1) / g_h);
}

static void post_key(HWND w, WORD vk, int down) {
    LPARAM lp = 1 | ((LPARAM)MapVirtualKeyA(vk, 0) << 16);
    PostMessageA(w, down ? WM_KEYDOWN : WM_KEYUP, vk, down ? lp : lp | 0xC0000000);
}

static DWORD WINAPI input_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_ninput; i++) {
        DWORD at = t0 + g_input[i].at, now = GetTickCount();
        if (at > now) Sleep(at - now);
        HWND w = g_input[i].vk ? key_window() : game_window();
        if (!w) { printf("[input] no window\n"); continue; }
        if (g_input[i].vk) {
            post_key(w, g_input[i].vk, 1);
            /* a held key repeats, as the keyboard's does */
            for (DWORD k = 0; k + 50 < g_input[i].ms; k += 50) { Sleep(50); if (k >= 250) post_key(w, g_input[i].vk, 1); }
            Sleep(g_input[i].ms < 50 ? g_input[i].ms : 50);
            post_key(w, g_input[i].vk, 0);
            printf("[key] 0x%02X %lu ms at %lu ms to %p\n", g_input[i].vk, g_input[i].ms, GetTickCount() - t0, (void*)w);
            continue;
        }
        int x = g_input[i].x, y = g_input[i].y;
        InterlockedExchange(&g_cur_x, x), InterlockedExchange(&g_cur_y, y);
        PostMessageA(w, WM_MOUSEMOVE, 0, client_lp(w, x, y));
        Sleep(200);
        PostMessageA(w, WM_LBUTTONDOWN, MK_LBUTTON, client_lp(w, x, y));
        Sleep(150);
        PostMessageA(w, WM_LBUTTONUP, 0, client_lp(w, x, y));
        printf("[click] %d,%d at %lu ms\n", x, y, GetTickCount() - t0);
    }
    return 0;
}

static int add_input(const char* spec, int kind) {
    const char* at = strchr(spec, '@');
    if (!at || g_ninput >= 128) return 0;
    memset(&g_input[g_ninput], 0, sizeof g_input[0]);
    if (kind == 'c') {
        if (sscanf(spec, "%d,%d", &g_input[g_ninput].x, &g_input[g_ninput].y) != 2) return 0;
    } else {
        g_input[g_ninput].vk = (WORD)strtoul(spec, NULL, 0);
        g_input[g_ninput].ms = 150;
        const char* c = strchr(at, ',');
        if (kind == 'h' && c) g_input[g_ninput].ms = strtoul(c + 1, NULL, 0);
    }
    g_input[g_ninput++].at = (DWORD)(atof(at + 1) * 1000);
    return 1;
}

static int set_resolution(const char* s) {
    int w, h;
    if (sscanf(s, "%dx%d", &w, &h) != 2 || w < 320 || h < 200 || w > 4096 || h > 4096) return 0;
    g_w = w, g_h = h;
    return 1;
}

/* ---- the F10 menu: the pad -------------------------------------------- */
enum { CMD_PAD = 1 };
static void pad_menu(void* m) {
    AppendMenuA((HMENU)m, MF_STRING | (g_pad_on ? MF_CHECKED : 0), CMD_PAD, "Xbox controller as joystick");
}
static void pad_command(int id) {
    if (id != CMD_PAD) return;
    g_pad_on = !g_pad_on;
    present_ini_set_int("fury3", "pad", g_pad_on);
}

static int host_main(int argc, char** argv) {
    const char* game = "game";
    const char* wav = NULL;
    int run = 0;
    char res[32];
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--mute") ||
            (!strcmp(argv[i], "--headless") && !GetEnvironmentVariableA("PCRECOMP_MUTE", NULL, 0)))
            SetEnvironmentVariableA("PCRECOMP_MUTE", "1");
    for (int i = 1; i < argc; i++) {
        int rc;
        if (!strcmp(argv[i], "--headless") && (rc = native32_headless()) >= 0) return rc;
    }
    present_load_settings();
    present_ini_get("display", "resolution", "640x480", res, sizeof res);
    set_resolution(res);
    g_pad_on = present_ini_int("fury3", "pad", 1);
    for (int i = 1; i < argc; i++) {
        int n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (present_arg(argc, argv, &i)) continue;
        if (pad_arg(argc, argv, &i)) continue;
        if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--mute")) ;
        else if (!strcmp(argv[i], "--classic")) g_classic = 1;
        else if (!strcmp(argv[i], "--res") && i + 1 < argc) { if (!set_resolution(argv[++i])) return 1; }
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_shots < 32) {
            g_shot_s[g_shots] = strtoul(argv[++i], NULL, 0);
            GetFullPathNameA(argv[++i], MAX_PATH, g_shot_file[g_shots++], NULL);
        }
        else if (!strcmp(argv[i], "--key") && i + 1 < argc) { if (!add_input(argv[++i], 'k')) return 1; }
        else if (!strcmp(argv[i], "--hold") && i + 1 < argc) { if (!add_input(argv[++i], 'h')) return 1; }
        else if (!strcmp(argv[i], "--click") && i + 1 < argc) { if (!add_input(argv[++i], 'c')) return 1; }
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else {
            printf("usage: fury3 [--run] [--game DIR] [--classic] [--res WxH] [--headless] [--watchdog S]\n"
                   "             [--scale sharp|smooth|crt|nearest|integer] [--fullscreen|--windowed]\n"
                   "             [--vsync 0|1] [--gdi] [--no-pad] [--fake-pad S MS BUTTONS LX LY RX RY LT RT]\n"
                   "             [--shot S FILE.bmp] [--wav FILE.wav] [--mute]\n"
                   "             [--key VK@S] [--hold VK@S,MS] [--click X,Y@S] [--native-trace]\n");
            recomp_trace_help();
            return argv[i][1] == 'h' || argv[i][2] == 'h' ? 0 : 1;
        }
    }
    if (g_classic) g_pad_on = 0;
    g_scripted = g_ninput > 0;
    GetFullPathNameA(game, MAX_PATH, g_game_dir, NULL);
    {
        char exe[MAX_PATH];
        _snprintf(exe, sizeof exe - 1, "%s\\FURY3.EXE", g_game_dir);
        exe[MAX_PATH - 1] = 0;
        native32_hold_image(exe, EXE_BASE);
    }
    native32_init();
    /* The game was made for a 256-colour desktop (it warns otherwise, and
     * realizes its palette): native32's palette device answers as one. */
    native32_palette_device();
    redirect_window_calls();
    if (wav) sound_tap(wav);
    if (!g_classic) screen_make();
    AddVectoredExceptionHandler(0, crash);
    printf("Fury3 recomp host\n  lifted functions in dispatch: %u\n  %dx%d, %s\n", recomp_dispatch_count, g_w, g_h,
           g_classic ? "classic window" : "presenter");
    if (native32_modules_map(g_game_dir, g_game_dir, g_mods, 1) != 1) {
        fprintf(stderr, "cannot map %s\\FURY3.EXE at 0x%08X\n", g_game_dir, EXE_BASE);
        return 1;
    }
    native32_shim_t shims[] = { { "MessageBoxA", shim_MessageBoxA } };
    int missing = native32_modules_bind(shims, 1);
    if (missing) fprintf(stderr, "warning: %d imports unresolved\n", missing);
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(uintptr_t)(EXE_BASE + MEM32(EXE_BASE + 0x3C));
    uint32_t entry = EXE_BASE + nt->OptionalHeader.AddressOfEntryPoint;
    if (!run) {
        printf("\n(dry run: mapped and bound; --run enters 0x%08X)\n", entry);
        return missing ? 1 : 0;
    }
    if (!SetCurrentDirectoryA(g_game_dir)) { fprintf(stderr, "cannot enter %s\n", g_game_dir); return 1; }
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    if (g_shots) CloseHandle(CreateThread(NULL, 0, shot_thread, NULL, 0, NULL));
    if (g_ninput) CloseHandle(CreateThread(NULL, 0, input_thread, NULL, 0, NULL));
    if (!native32_attach_imports(EXE_BASE)) return 1;
    printf("  entering 0x%08X\n\n", entry);
    native32_call_guest(entry, 0, NULL);
    sound_close();
    printf("\nentry returned eax=%08X\n", g_eax);
    return (int)g_eax;
}

/* Lifted code runs on the host's C stack and nests deeply, so it gets 16 MB on
 * a thread of its own; the first thread is linked with 256 KB (CMakeLists.txt)
 * so its stack fits below FURY3.EXE (native32_hold_image). */
static int g_argc;
static char** g_argv;
static DWORD WINAPI host_thread(LPVOID unused) { (void)unused; return (DWORD)host_main(g_argc, g_argv); }

int main(int argc, char** argv) {
    DWORD code = 1;
    g_argc = argc;
    g_argv = argv;
    HANDLE t = CreateThread(NULL, 16u << 20, host_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) return 1;
    WaitForSingleObject(t, INFINITE);
    GetExitCodeThread(t, &code);
    return (int)code;
}
