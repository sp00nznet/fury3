/*
 * Fury3 Static Recompilation - runtime + entry point.
 *
 * Builds the simulated address space (loads the original PE's sections at their
 * original VAs), defines the global register model, implements indirect-call
 * dispatch, installs the import bridges, and (optionally) calls the recompiled
 * entry point.
 *
 * The host exe is linked at a high image base (see CMakeLists / build) so the
 * original game's VA range [0x00400000 ..] is free and we can map it fixed,
 * keeping g_mem_base == 0 (ADDR(va) == va) for both data and the simulated stack.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>            /* timeBeginPeriod (frame-throttle precision) */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <ctype.h>
#include "recomp_types.h"
#include "imports.h"

/* ---- global register model ---- */
uint32_t g_eax = 0, g_ecx = 0, g_edx = 0, g_esp = 0;
uint32_t g_ebx = 0, g_esi = 0, g_edi = 0;
uint16_t g_seg_cs = 0, g_seg_ds = 0, g_seg_es = 0;
uint16_t g_seg_fs = 0, g_seg_gs = 0, g_seg_ss = 0;
ptrdiff_t g_mem_base = 0;
uint32_t g_fs_base = 0;  /* simulated TIB base (set in setup) */
uint32_t g_gs_base = 0;

/* Global x87 FPU stack (shared across all recompiled functions). */
double   g_st[8] = {0};
int      g_fp_top = 0;
uint16_t g_fpu_cw = 0x037F;

uint32_t g_icall_trace[ICALL_TRACE_SIZE] = {0};
uint32_t g_icall_trace_idx = 0;
uint32_t g_icall_count = 0;
uint32_t g_cur_func = 0;   /* VA of the function currently executing */

/* Function-entry tracer (active with -DRECOMP_TRACE). */
#ifdef RECOMP_TRACE
uint32_t g_enter_trace[RECOMP_ENTER_SIZE] = {0};
uint32_t g_enter_idx = 0;
void recomp_trace_enter(uint32_t va) {
    g_enter_trace[g_enter_idx % RECOMP_ENTER_SIZE] = va;
    g_enter_idx++;
    /* Periodic loop probe: dump the ring every 200M entries to reveal a tight loop
     * the message pump never returns from (debug only). */
    if (getenv("FURY3_LOOPDUMP") && (g_enter_idx % 20000000u) == 0)
        recomp_dump_trace("periodic loop probe (20M entries)");
    /* Loop watchdog: an absurd number of entries without progress -> dump + bail. */
    if (g_enter_idx == 4000000000u) {
        recomp_dump_trace("loop watchdog (4B entries)");
        fflush(stderr);
        _Exit(7);
    }
}
#endif
void recomp_dump_trace(const char* why) {
#ifdef RECOMP_TRACE
    fprintf(stderr, "\n=== function-entry trace (last 48 before: %s) ===\n", why);
    uint32_t n = g_enter_idx < 64 ? g_enter_idx : 64;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t idx = (g_enter_idx - n + i) % RECOMP_ENTER_SIZE;
        fprintf(stderr, "  #%-3u 0x%08X\n", g_enter_idx - n + i, g_enter_trace[idx]);
    }
    fprintf(stderr, "  (total function entries: %u)\n", g_enter_idx);
#else
    (void)why;
#endif
}

/* ---- memory layout ---- */
#define FURY3_IMAGE_BASE 0x00400000u
#define FURY3_STACK_BASE 0x00200000u
#define FURY3_STACK_SIZE 0x00100000u  /* 1 MB */
#define FURY3_TIB_BASE   0x00100000u  /* simulated TIB/TEB (1 page) */
#define FURY3_TIB_SIZE   0x00001000u
#define FURY3_HEAP_BASE  0x10000000u  /* simulated heap (shim allocations) */
#define FURY3_HEAP_SIZE  0x08000000u  /* 128 MB */

static void* g_image_view = NULL;
static void* g_stack_view = NULL;
static void* g_tib_view = NULL;
static void* g_heap_view = NULL;
static uint32_t g_heap_next = FURY3_HEAP_BASE;

/* Bump-allocate `n` bytes from the simulated heap, `align`-aligned; returns a VA. */
uint32_t shim_alloc_aligned(uint32_t n, uint32_t align) {
    uint32_t mask = align - 1u;
    uint32_t va = (g_heap_next + mask) & ~mask;
    g_heap_next = va + ((n + 15u) & ~15u);
    if (g_heap_next > FURY3_HEAP_BASE + FURY3_HEAP_SIZE) {
        fprintf(stderr, "[shim_alloc] OUT OF SIMULATED HEAP\n");
        return 0;
    }
    return va;
}
uint32_t shim_alloc(uint32_t n) { return shim_alloc_aligned(n, 16); }

/* ---- host malloc/free/realloc/calloc: a simple free-list allocator that
 * replaces the lifted (and fragile) MSVC small-block heap. Each block carries a
 * 16-byte header [size, magic, free-next, pad]; data is 16-byte aligned. ---- */
#define HDR_MAGIC 0x46555259u  /* "FURY" */
static uint32_t g_free_head = 0;

uint32_t host_malloc(uint32_t n) {
    n = (n + 15u) & ~15u; if (!n) n = 16;
    uint32_t prev = 0, cur = g_free_head;
    while (cur) {                                   /* first-fit over the free list */
        uint32_t hdr = cur - 16;
        if (MEM32(hdr) >= n) {
            if (prev) MEM32(prev - 16 + 8) = MEM32(hdr + 8); else g_free_head = MEM32(hdr + 8);
            return cur;
        }
        prev = cur; cur = MEM32(hdr + 8);
    }
    uint32_t hdr = shim_alloc(16 + n);
    if (!hdr) return 0;
    MEM32(hdr) = n; MEM32(hdr + 4) = HDR_MAGIC; MEM32(hdr + 8) = 0;
    return hdr + 16;
}
void host_free(uint32_t ptr) {
    if (!ptr) return;
    uint32_t hdr = ptr - 16;
    if (MEM32(hdr + 4) != HDR_MAGIC) return;        /* not ours -> ignore (bad free) */
    MEM32(hdr + 8) = g_free_head; g_free_head = ptr;
}
uint32_t host_realloc(uint32_t ptr, uint32_t n) {
    if (!ptr) return host_malloc(n);
    if (!n) { host_free(ptr); return 0; }
    uint32_t hdr = ptr - 16;
    if (MEM32(hdr + 4) == HDR_MAGIC && MEM32(hdr) >= ((n + 15u) & ~15u)) return ptr;
    uint32_t old = (MEM32(hdr + 4) == HDR_MAGIC) ? MEM32(hdr) : 0;
    uint32_t np = host_malloc(n);
    uint32_t cp = old < n ? old : n;
    for (uint32_t i = 0; i < cp; i++) MEM8(np + i) = MEM8(ptr + i);
    host_free(ptr);
    return np;
}
uint32_t host_calloc(uint32_t num, uint32_t sz) {
    uint32_t n = num * sz, p = host_malloc(n);
    for (uint32_t i = 0; i < n; i++) MEM8(p + i) = 0;
    return p;
}

/* Milliseconds since runtime start (for timeGetTime/GetTickCount shims). */
static DWORD g_start_tick = 0;
uint32_t host_millis(void) { return (uint32_t)(GetTickCount() - g_start_tick); }
/* High-resolution ms for the game's timer (imp_timeGetTime). GetTickCount has ~15ms
 * granularity, so the game's frames (throttled to ~6ms) land in the same tick and
 * its dt = (timeGetTime delta * 1179.648)/18 rounds to 0, freezing time-gated loops.
 * timeGetTime() is 1ms with timeBeginPeriod(1) (set in main), so dt stays non-zero. */
uint32_t host_hires_ms(void) {
    static uint32_t base = 0; static int init = 0;
    uint32_t t = (uint32_t)timeGetTime();
    if (!init) { base = t; init = 1; }
    return t - base;   /* ms since first call, 1ms resolution, small range like host_millis */
}

/* ---- Joystick passthrough to the real WINMM API (flight controls) ----
 * Fury3 polls joyGetPos for analog stick (X=roll, Y=pitch, Z=throttle) + buttons.
 * Forward to the host's real joystick so a physical stick/gamepad just works. */
uint32_t host_joy_getnumdevs(void) {
    /* joyGetNumDevs() reports supported PORTS (usually 16) regardless of what's
     * plugged in; Fury3 treats a non-zero count as "a joystick is present" and
     * tries to use it. Report the number of CONNECTED sticks (probe joyGetPos) so
     * that with none plugged in we return 0 and the game falls back to keyboard. */
    UINT ports = joyGetNumDevs(); JOYINFO ji; UINT connected = 0;
    for (UINT i = 0; i < ports; i++) if (joyGetPos(i, &ji) == JOYERR_NOERROR) connected++;
    return connected;
}
uint32_t host_joy_getpos(uint32_t id, uint32_t *x, uint32_t *y, uint32_t *z, uint32_t *btn) {
    JOYINFO ji; MMRESULT r = joyGetPos(id, &ji);
    if (r == JOYERR_NOERROR) { *x = ji.wXpos; *y = ji.wYpos; *z = ji.wZpos; *btn = ji.wButtons; }
    return (uint32_t)r;
}
uint32_t host_joy_getdevcaps(uint32_t id, void *caps, uint32_t cb) {
    return (uint32_t)joyGetDevCapsA(id, (LPJOYCAPSA)caps, cb);
}

/* ============================================================
 * Display: a real Win32 window + an 8-bit DIB the game renders into.
 *
 * The game CreateDIBSection's a 320x200 8bpp surface (we hand it a real pixel
 * buffer in simulated memory via ppvBits), renders into it, sets a 256-colour
 * palette, and StretchBlt's it to its window DC each frame. We map all that onto
 * one real window and StretchDIBits the buffer to it. Fake 32-bit handles stand
 * in for the GDI/USER objects (there's only ever one window/DC/DIB).
 * ============================================================ */
static void sim_read_str(uint32_t va, char* out, int outsz);  /* defined below */

#define H_HWND  0x00010001u
#define H_HDC   0x00020001u
#define H_DIB   0x00030001u
#define H_PAL   0x00040001u

static HWND g_hwnd = NULL;
static HDC  g_hdc  = NULL;
static uint32_t g_dib_buf = 0;          /* sim VA of the 8bpp pixel buffer */
static uint32_t g_dibs[8]; static int g_ndibs = 0;  /* all DIB surfaces (multi-buffered) */
static int g_dib_w = 320, g_dib_h = 200;
static RGBQUAD g_pal[256];
static int g_quit = 0;
static uint32_t g_game_wndproc = 0;     /* the game's registered WndProc (sim VA) */

/* Call a lifted function by VA from host code (push dummy ret + dispatch). */
static void recomp_call_va(uint32_t va) {
    recomp_func_t fn = recomp_lookup_manual(va);
    if (!fn) fn = recomp_lookup(va);
    if (!fn) fn = recomp_lookup_import(va);
    if (fn) { PUSH32(g_esp, 0xDEAD0000u); fn(); }
}
/* Dispatch a window message to the game's WndProc (stdcall hwnd,msg,wParam,lParam).
 * The game's WM_PAINT handler is what BitBlt's the DIB to the window. Save/restore
 * the callee-saved regs + esp so re-entering lifted code here can't corrupt the
 * game's state across its PeekMessage call. */
static uint32_t call_game_wndproc(uint32_t msg, uint32_t wp, uint32_t lp) {
    if (!g_game_wndproc) return 0;
    /* Full save/restore: this re-enters lifted code from the message pump while
     * the game is mid-computation, so the WndProc must not perturb ANY game state
     * (integer regs + the global x87 stack). */
    uint32_t sa=g_eax,sc=g_ecx,sd=g_edx,sb=g_ebx,si=g_esi,sdi=g_edi,sp=g_esp;
    int sft=g_fp_top; uint16_t scw=g_fpu_cw; double sst[8]; memcpy(sst,g_st,sizeof(g_st));
    PUSH32(g_esp, lp); PUSH32(g_esp, wp); PUSH32(g_esp, msg); PUSH32(g_esp, H_HWND);
    recomp_call_va(g_game_wndproc);
    uint32_t result = g_eax;
    g_eax=sa;g_ecx=sc;g_edx=sd;g_ebx=sb;g_esi=si;g_edi=sdi;g_esp=sp;
    g_fp_top=sft;g_fpu_cw=scw;memcpy(g_st,sst,sizeof(g_st));
    return result;
}

static LRESULT CALLBACK fury3_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE || m == WM_DESTROY) { g_quit = 1; PostQuitMessage(0); return 0; }
    if (m == WM_KEYDOWN && w == VK_ESCAPE) { g_quit = 1; }
    /* Bridge into the game's lifted WndProc (its WM_PAINT blits the DIB, its key
     * handlers set the input flag). Full CPU+FPU state is saved/restored. */
    if (g_game_wndproc) { call_game_wndproc(m, (uint32_t)w, (uint32_t)l); }
    return DefWindowProcA(h, m, w, l);
}
void host_set_game_wndproc(uint32_t va) { g_game_wndproc = va; }

/* DispatchMessageA: route a game MSG to the game's WndProc. Some game loops poll
 * an input flag ([0x541F14]) that only the WndProc sets on WM_KEYDOWN, so the
 * dispatch must actually reach it -- a no-op stub would hang those loops. */
void host_dispatch_msg(uint32_t lpMsg) {
    if (!lpMsg || !g_game_wndproc) return;
    uint32_t m = MEM32(lpMsg + 4), w = MEM32(lpMsg + 8), l = MEM32(lpMsg + 12);
    if (m == WM_CLOSE || m == WM_DESTROY) { g_quit = 1; return; }
    if (m == WM_KEYDOWN && w == VK_ESCAPE) g_quit = 1;
    call_game_wndproc(m, w, l);
}

/* Translate an accelerator key into a WM_COMMAND sent to the game's WndProc.
 * The game's front-end keys (F2 = New Game -> command 32784, etc.) are an
 * ACCELERATOR table, not WndProc keystrokes: its message loop calls
 * TranslateAcceleratorA, which converts the keydown into WM_COMMAND. accelVA
 * points at the loaded RT_ACCELERATOR table (8-byte ACCEL entries:
 * WORD fFlags, WORD key, WORD id, WORD pad; fFlags bit0=FVIRTKEY, bit7=last). */
int host_translate_accel(uint32_t accelVA, uint32_t lpMsg) {
    if (!g_game_wndproc || !accelVA || !lpMsg) return 0;
    uint32_t msg = MEM32(lpMsg + 4), vk = MEM32(lpMsg + 8);
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return 0;
    for (int i = 0; i < 64; i++) {
        uint32_t e = accelVA + i * 8;
        uint16_t fFlags = MEM16(e + 0), key = MEM16(e + 2), id = MEM16(e + 4);
        if ((fFlags & 0x01) && key == (uint16_t)vk) {
            call_game_wndproc(WM_COMMAND, (uint32_t)id | (1u << 16) /*accelerator*/, 0);
            fprintf(stderr, "[accel] vk=0x%X -> WM_COMMAND id=%u\n", vk, id);
            return 1;
        }
        if (fFlags & 0x80) break;     /* last entry */
    }
    return 0;
}

#ifdef FURY3_SDL
#include "platform_sdl.inc"
#endif

uint32_t host_create_window(uint32_t title_va) {
    char title[128]; sim_read_str(title_va, title, sizeof(title));
#ifdef FURY3_SDL
    /* SDL2 + Dear ImGui frontend: SDL owns the window/present; the game's HWND is a
     * benign non-null fake (its GDI calls are shimmed; we present via SDL). */
    host_sdl_init(title);
    g_hwnd = (HWND)(uintptr_t)0x1;
    return H_HWND;
#endif
    if (!title[0]) snprintf(title, sizeof(title), "Fury3 (recompiled)");
    WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = fury3_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "Fury3Wnd";
    RegisterClassA(&wc);
    RECT r = { 0, 0, g_dib_w * 2, g_dib_h * 2 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExA(0, "Fury3Wnd", title, WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                             NULL, NULL, wc.hInstance, NULL);
    ShowWindow(g_hwnd, SW_SHOW);
    g_hdc = GetDC(g_hwnd);
    printf("[gfx] window created (%dx%d)\n", g_dib_w, g_dib_h);
    return H_HWND;
}

/* CreateDIBSection: parse the BITMAPINFOHEADER, allocate a sim pixel buffer, and
 * hand its VA back through ppvBits so the game renders into real memory. */
uint32_t host_create_dib(uint32_t pbmi_va, uint32_t ppvbits_va) {
    int w = (int32_t)MEM32(pbmi_va + 4);
    int h = (int32_t)MEM32(pbmi_va + 8);
    uint16_t bpp = MEM16(pbmi_va + 14);
    if (w) g_dib_w = w;
    if (h) g_dib_h = h < 0 ? -h : h;
    uint32_t stride = ((uint32_t)g_dib_w * (bpp ? bpp : 8) + 31) / 32 * 4;
    g_dib_buf = shim_alloc(stride * g_dib_h + 64);
    if (g_ndibs < 8) g_dibs[g_ndibs++] = g_dib_buf;
    if (ppvbits_va) MEM32(ppvbits_va) = g_dib_buf;
    printf("[gfx] CreateDIBSection %dx%d %dbpp -> buf 0x%08X\n", g_dib_w, g_dib_h, bpp, g_dib_buf);
    return H_DIB;
}

/* Load an Adobe Color Table (256 RGB triplets) into the palette as a fallback,
 * so a rendered frame is visible even while the game's own palette is mid-fade. */
void host_load_act(const char* path) {
    FILE* f = fopen(path, "rb"); if (!f) return;
    uint8_t rgb[768];
    if (fread(rgb, 1, 768, f) == 768)
        for (int i = 0; i < 256; i++) {
            g_pal[i].rgbRed = rgb[i*3]; g_pal[i].rgbGreen = rgb[i*3+1];
            g_pal[i].rgbBlue = rgb[i*3+2]; g_pal[i].rgbReserved = 0;
        }
    fclose(f);
}
static int pal_nonblack(void) {
    for (int i = 0; i < 256; i++) if (g_pal[i].rgbRed | g_pal[i].rgbGreen | g_pal[i].rgbBlue) return 1;
    return 0;
}

/* Capture the palette from a LOGPALETTE (CreatePalette): WORD ver, WORD count,
 * then PALETTEENTRY[] {R,G,B,flags}. This is the path Fury3 uses for its colours. */
void host_set_logpalette(uint32_t logpal) {
    if (!logpal) return;
    uint32_t n = MEM16(logpal + 2); if (n > 256) n = 256;
    RGBQUAD tmp[256]; uint32_t any = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = logpal + 4 + i * 4;
        tmp[i].rgbRed = MEM8(e+0); tmp[i].rgbGreen = MEM8(e+1);
        tmp[i].rgbBlue = MEM8(e+2); tmp[i].rgbReserved = 0;
        any |= tmp[i].rgbRed | tmp[i].rgbGreen | tmp[i].rgbBlue;
    }
    if (!any) return;                /* don't clobber a good palette with a black fade frame */
    for (uint32_t i = 0; i < n; i++) g_pal[i] = tmp[i];
}

void host_set_dib_colors(uint32_t start, uint32_t n, uint32_t prgb_va) {
    if (start + n > 256) n = 256 - start;
    RGBQUAD tmp[256]; uint32_t any = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = prgb_va + i * 4;            /* RGBQUAD: B,G,R,reserved */
        tmp[i].rgbBlue = MEM8(e+0); tmp[i].rgbGreen = MEM8(e+1);
        tmp[i].rgbRed = MEM8(e+2); tmp[i].rgbReserved = 0;
        any |= tmp[i].rgbRed | tmp[i].rgbGreen | tmp[i].rgbBlue;
    }
    if (!any) return;
    for (uint32_t i = 0; i < n; i++) g_pal[start + i] = tmp[i];
}

/* Dump the current 8-bit DIB (through the palette) to a 24-bit BMP, for inspection. */
void host_dump_bmp(const char* path, uint32_t buf) {
    if (!buf) return;
    int w = g_dib_w, h = g_dib_h, row = w * 3;
    uint32_t pix = (uint32_t)row * h, total = 54 + pix;
    FILE* f = fopen(path, "wb"); if (!f) return;
    uint8_t hdr[54] = {0};
    hdr[0]='B'; hdr[1]='M';
    *(uint32_t*)(hdr+2)=total; *(uint32_t*)(hdr+10)=54;
    *(uint32_t*)(hdr+14)=40; *(int32_t*)(hdr+18)=w; *(int32_t*)(hdr+22)=h;
    *(uint16_t*)(hdr+26)=1; *(uint16_t*)(hdr+28)=24; *(uint32_t*)(hdr+34)=pix;
    fwrite(hdr,1,54,f);
    for (int y = h - 1; y >= 0; y--)               /* BMP is bottom-up */
        for (int x = 0; x < w; x++) {
            uint8_t idx = MEM8(buf + (uint32_t)y * w + x);
            fputc(g_pal[idx].rgbBlue, f); fputc(g_pal[idx].rgbGreen, f); fputc(g_pal[idx].rgbRed, f);
        }
    fclose(f);
    fprintf(stderr, "[gfx] dumped %s (%dx%d)\n", path, w, h);
}

/* Voxel-aware dump: Fury3's span rasterizer is column-major -- dword_47BB70[x] is
 * the base of screen column x and pixel(x,y) = MEM8(col[x] + y). Transpose into a
 * row-major image and save (through the palette). table = VA of the 320-entry
 * column-pointer table (0x47BB70). */
void host_dump_voxel(const char* path, uint32_t table) {
    if (!table) return;
    int w = g_dib_w, h = g_dib_h, row = w * 3;
    uint32_t pix = (uint32_t)row * h, total = 54 + pix, nz = 0;
    FILE* f = fopen(path, "wb"); if (!f) return;
    uint8_t hdr[54] = {0};
    hdr[0]='B'; hdr[1]='M';
    *(uint32_t*)(hdr+2)=total; *(uint32_t*)(hdr+10)=54;
    *(uint32_t*)(hdr+14)=40; *(int32_t*)(hdr+18)=w; *(int32_t*)(hdr+22)=h;
    *(uint16_t*)(hdr+26)=1; *(uint16_t*)(hdr+28)=24; *(uint32_t*)(hdr+34)=pix;
    fwrite(hdr,1,54,f);
    for (int y = h - 1; y >= 0; y--) {             /* BMP bottom-up; dword_47BB70[y]=row base */
        uint32_t rowp = MEM32(table + (uint32_t)y * 4);
        for (int x = 0; x < w; x++) {
            uint8_t idx = rowp ? MEM8(rowp + (uint32_t)x) : 0;
            if (idx) nz++;
            fputc(g_pal[idx].rgbBlue, f); fputc(g_pal[idx].rgbGreen, f); fputc(g_pal[idx].rgbRed, f);
        }
    }
    fclose(f);
    fprintf(stderr, "[gfx] voxel-dumped %s nz=%u\n", path, nz);
}

/* Blit the 8-bit DIB to the window, scaled to the client area. */
void host_blit(void) {
    if (!g_hwnd || !g_dib_buf) return;
#ifdef FURY3_SDL
    host_frame_throttle();
    host_sdl_present(g_dib_buf);
    return;
#endif
    host_frame_throttle();   /* the true per-frame present: every render loop blits,
                              * even those that never pump messages (enemy-intro,
                              * fly-in, flight) — keeps the game's timeGetTime-derived
                              * dt non-zero so time-gated while(1) loops progress. */
    { static uint32_t bc=0; if(getenv("FURY3_FLY") && (bc++%200)==0) fprintf(stderr,"[blit] #%u @%ums dt=%d\n",bc,host_millis(),(int)MEM32(0x004EB9D0)); }
    struct { BITMAPINFOHEADER h; RGBQUAD pal[256]; } bi;
    memset(&bi, 0, sizeof(bi));
    bi.h.biSize = sizeof(BITMAPINFOHEADER);
    bi.h.biWidth = g_dib_w;
    bi.h.biHeight = -g_dib_h;                    /* top-down */
    bi.h.biPlanes = 1;
    bi.h.biBitCount = 8;
    bi.h.biCompression = BI_RGB;
    bi.h.biClrUsed = 256;
    memcpy(bi.pal, g_pal, sizeof(g_pal));
    RECT rc; GetClientRect(g_hwnd, &rc);
    HDC dc = GetDC(g_hwnd);
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, g_dib_w, g_dib_h,
                  (void*)(uintptr_t)ADDR(g_dib_buf), (BITMAPINFO*)&bi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(g_hwnd, dc);
}

void host_invalidate(void) { if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE); }

/* Frame-rate cap. The game derives its per-frame time delta dword_4EB9D0 from
 * timeGetTime() (1ms resolution): dt = (now - last)*1179.648/18. Our frames run
 * far faster than 1ms, so two reads land in the same ms -> dt rounds to 0 and
 * every time-based progression (briefing crawl, flight physics, animation)
 * freezes. Pace the frame loop to ~60fps so the ms clock actually advances each
 * frame; dt then scales with real frame time, so durations come out correct
 * regardless of the cap. Called once per frame from the PeekMessage shim. */
void host_frame_throttle(void) {
    static uint32_t last = 0;
    uint32_t now = host_millis();
    if (last) {
        uint32_t dt = now - last;
        if (dt < 6) { Sleep(6 - dt); now = host_millis(); }   /* ~160fps cap: keeps dt>0
                                                               * but lets per-frame-gated
                                                               * level loading run faster */
    }
    last = now;
}

/* Pump the window's messages, and present the game's DIB. Returns 1 to quit. */
/* Window upkeep + presentation, with NO input-message consumption: the game
 * reads keys from its own PeekMessage loop, so we must leave WM_KEY/WM_CHAR/
 * mouse messages in the queue for the game and only handle the rest ourselves. */
static int is_input_msg(UINT m) {
    return (m >= WM_KEYFIRST && m <= WM_KEYLAST) ||      /* 0x100..0x109 */
           (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST);     /* 0x200..0x20A */
}

void host_present_tick(void) {
#ifdef FURY3_SDL
    host_sdl_pump();           /* drain SDL events -> menu + synthetic game input */
#endif
    host_frame_throttle();     /* present = reliable per-frame boundary for ALL render
                                * loops (briefing, enemy-intro, flight) — many of them
                                * never hit the PeekMessage shim, so without this their
                                * frames run sub-millisecond and the game's dt
                                * (timeGetTime delta / 18) rounds to 0, freezing every
                                * time-gated `while(1)` (e.g. sub_446F50's v18). */
    { static int once=0; if(!once && g_hwnd){once=1; recomp_call_va(0x00425860u); fprintf(stderr,"[camp] forced sub_00425860 (hardcoded campaign init)\n");} }
    { static int dumped=0; if(!dumped && host_millis()>50000){ dumped=1; recomp_dump_trace("steady-state @50s"); } }
    { static uint32_t lp=0; if(getenv("FURY3_DT") && (lp++%120)==0)
        fprintf(stderr,"[dt] ms=%u dt=%d cur_func=0x%08X newgame[542464]=%d keyflag[541F14]=%d\n",host_millis(),(int)MEM32(0x004EB9D0),g_cur_func,(int)MEM32(0x00542464),(int)MEM32(0x00541F14)); }
    /* No real keyboard focus in headless testing: synthesize F2 (New Game, per
     * the Quick-Help dialog) / Enter periodically. Posted to the real queue so
     * host_peek_game_msg() hands them to the game's own input loop. */
    static uint32_t last_key = 0;
    if (g_hwnd && host_millis() - last_key > 700) {
        /* State-driven: keep firing F2 (New Game) until the new-game flag
         * [0x542464] is set by the menu handler (sub_44EE2C) -- fixed-time
         * injection raced with the now-throttled frame timing. Once New Game
         * has started, nudge the briefing/ready screens ([0x541F14]) with Enter. */
        static int new_game_started = 0;        /* latch: never re-fire F2 once New Game
                                                 * began (the flag is transient) */
        if (MEM32(0x00542464) != 0) new_game_started = 1;
        /* Only inject at the menu (rmode [0x53E860]==0). Once a mission is loading
         * (rmode==2: briefing/enemy-intro/fly-in) it auto-advances on its own timers,
         * and a stray injected Enter reaches the menu handler (sub_44E540) and can
         * open a modal pump -> intermittent freeze. In flight (rmode==1) a continuous
         * Enter feeds the cheat-code reader. So inject F2/Enter only in the menu. */
        int rmode = (int)MEM32(0x0053E860);
        WPARAM vk = (rmode != 0) ? 0
                  : (!new_game_started && host_millis() > 2500) ? VK_F2
                  : (new_game_started ? VK_RETURN : 0);
        if (vk) {
            last_key = host_millis();
#ifdef FURY3_SDL
            /* No real Win32 queue in SDL mode (headless auto-start): push the
             * synthetic New-Game F2 / Enter straight into the game's input queue. */
            synq_push(0x0100u, (uint32_t)vk); synq_push(0x0101u, (uint32_t)vk);
#else
            LPARAM sc = (LPARAM)(MapVirtualKeyA((UINT)vk, 0) << 16);
            PostMessageA(g_hwnd, WM_KEYDOWN, vk, sc | 1);
            PostMessageA(g_hwnd, WM_KEYUP,   vk, sc | 0xC0000001);
#endif
            { static int logged_ng = 0; if (vk == VK_F2 && !logged_ng) { logged_ng = 1; fprintf(stderr, "[input] injecting F2 (New Game) until flag set\n"); }
              if (vk == VK_RETURN) { static int once=0; if(!once){once=1; fprintf(stderr,"[input] New Game started; nudging with Enter\n"); } } }
        }
    }
    /* Present whichever surface has the most content (the active buffer); also
     * consider the game's 320x200 work buffer at [0x4EBC48]. */
    static uint32_t pumps = 0;
    if ((pumps++ % 4) != 0) return;
    uint32_t best = g_dib_buf, bestnz = 0;
    uint32_t cands[16]; int nc = 0;
    for (int i = 0; i < g_ndibs; i++) cands[nc++] = g_dibs[i];
    static uint32_t recent[4] = {0,0,0,0};       /* [0x4EBC48] is reallocated per frame */
    uint32_t wb = MEM32(0x004EBC48);
    if (wb && wb != recent[0]) { recent[3]=recent[2]; recent[2]=recent[1]; recent[1]=recent[0]; recent[0]=wb; }
    for (int r = 0; r < 4; r++) if (recent[r]) cands[nc++] = recent[r];
    uint32_t rt = MEM32(0x0047BB70);             /* span-rasterizer row-0 ptr = 3D render target */
    if (rt >= FURY3_HEAP_BASE && rt < FURY3_HEAP_BASE + FURY3_HEAP_SIZE) cands[nc++] = rt;
    for (int c = 0; c < nc; c++) {
        uint32_t nz = 0, b = cands[c];
        for (int i = 0; i < g_dib_w * g_dib_h; i += 16) if (MEM8(b + i)) nz++;
        if (nz > bestnz) { bestnz = nz; best = b; }
    }
    if (best) { g_dib_buf = best; host_blit();
        if (getenv("FURY3_DUMP")) {        /* capture each new peak-content frame + periodic */
            extern void host_dump_voxel(const char*,uint32_t);
            static uint32_t peak = 0, fn = 0;
            if (bestnz > peak + 200 || (fn % 60) == 0) {
                if (bestnz > peak) peak = bestnz;
                char path[80];
                snprintf(path, sizeof(path), "build/frames/f%06u_nz%05u_%08X.bmp", host_millis(), bestnz, best);
                host_dump_bmp(path, best);
                snprintf(path, sizeof(path), "build/frames/vx%06u.bmp", host_millis());   /* 3D voxel render target */
                host_dump_voxel(path, 0x0047BB70u);
            }
            /* In flight (rmode==1) dump EVERY candidate buffer (not just brightest) so
             * a dark canyon isn't hidden behind the static title art. */
            if (MEM32(0x0053E860) == 1 && (fn % 30) == 0) {
                for (int c = 0; c < nc; c++) {
                    uint32_t nz = 0; for (int i = 0; i < g_dib_w*g_dib_h; i += 16) if (MEM8(cands[c]+i)) nz++;
                    char path[96];
                    snprintf(path, sizeof(path), "build/frames/fly%06u_c%d_nz%05u_%08X.bmp", host_millis(), c, nz, cands[c]);
                    host_dump_bmp(path, cands[c]);
                }
            }
            fn++;
        }
        /* FURY3_SHOTS: dump every candidate buffer ~every 3s in ANY state, tagged
         * with render-mode + ms, so a representative frame per state (menu, briefing,
         * enemy-intro, fly-in, flight) can be picked for the README. */
        if (getenv("FURY3_SHOTS")) {
            extern void host_dump_voxel(const char*,uint32_t);
            static uint32_t last_shot = 0;
            if (host_millis() - last_shot >= 3000) {
                last_shot = host_millis();
                int rmode = (int)MEM32(0x0053E860);
                char path[112];
                /* The 3D rasterizer (briefing/enemy-intro/fly-in/canyon) renders to the
                 * row-major target 0x47BB70 -- capture it the voxel-aware way. */
                snprintf(path, sizeof(path), "build/frames/shot_%06ums_r%d_VOXEL.bmp", host_millis(), rmode);
                host_dump_voxel(path, 0x0047BB70u);
                for (int c = 0; c < nc; c++) {
                    uint32_t nz = 0; for (int i = 0; i < g_dib_w*g_dib_h; i += 16) if (MEM8(cands[c]+i)) nz++;
                    if (nz < 200) continue;            /* skip near-empty buffers */
                    snprintf(path, sizeof(path), "build/frames/shot_%06ums_r%d_c%d_nz%05u_%08X.bmp",
                             host_millis(), rmode, c, nz, cands[c]);
                    host_dump_bmp(path, cands[c]);
                }
            }
        }
    }
}

/* Dispatch all non-input window messages (paint/close/move/timer) to the real
 * WndProc so the window stays live, leaving input messages queued for the game. */
static void host_drain_noninput(void) {
    MSG m;
    while (g_hwnd && PeekMessageA(&m, NULL, 0, 0, PM_NOREMOVE)) {
        if (is_input_msg(m.message)) break;
        if (!PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) break;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

/* Deliver the next queued INPUT message to the game's MSG struct (sim memory),
 * remapping the host HWND to the game's fake handle. Returns 1 if delivered. */
int host_peek_game_msg(uint32_t lpMsg, int remove) {
#ifdef FURY3_SDL
    /* Deliver synthetic Win32 key messages built from SDL input by host_sdl_pump. */
    { uint32_t msg, vk;
      if (!synq_get(&msg, &vk, remove)) return 0;
      if (msg == 0x0100u && vk == VK_ESCAPE) g_quit = 1;
      if (lpMsg) {
          MEM32(lpMsg + 0) = H_HWND; MEM32(lpMsg + 4) = msg; MEM32(lpMsg + 8) = vk;
          MEM32(lpMsg + 12) = 0; MEM32(lpMsg + 16) = 0; MEM32(lpMsg + 20) = 0; MEM32(lpMsg + 24) = 0;
      }
      return 1; }
#endif
    host_drain_noninput();
    MSG m;
    if (!g_hwnd || !PeekMessageA(&m, NULL, 0, 0, PM_NOREMOVE)) return 0;
    if (!is_input_msg(m.message)) return 0;          /* (drained above; be safe) */
    /* Real keyboard/mouse input is delivered to the game in ALL states, including
     * flight — that's how flight controls work interactively. (The in-flight
     * cheat-code reader sub_43BFB0 that used to hang on key input is now a no-op
     * HOST_SHIM, so keys are safe to deliver while flying.) */
    if (remove) { PeekMessageA(&m, NULL, 0, 0, PM_REMOVE); TranslateMessage(&m); }
    if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) g_quit = 1;
    if (lpMsg) {
        MEM32(lpMsg + 0)  = (m.hwnd == g_hwnd) ? 0x10001u : 0u;  /* game's window handle */
        MEM32(lpMsg + 4)  = m.message;
        MEM32(lpMsg + 8)  = (uint32_t)m.wParam;
        MEM32(lpMsg + 12) = (uint32_t)m.lParam;
        MEM32(lpMsg + 16) = m.time;
        MEM32(lpMsg + 20) = (uint32_t)m.pt.x;
        MEM32(lpMsg + 24) = (uint32_t)m.pt.y;
    }
    return 1;
}

int host_pump(void) {
    host_present_tick();
    host_drain_noninput();
    return g_quit;
}
int host_should_quit(void) { return g_quit; }

/* ============================================================
 * Host file + INI I/O (backed by the real game directory).
 *
 * The game uses paths like ".\system\fury3.ini", "C:\FURY3\data\...", or bare
 * "mapback.raw". We translate them all to live under FURY3_GAME_ROOT so reads/
 * writes hit real files. Implemented here (where windows.h is available);
 * shims_impl.c calls these.
 * ============================================================ */
#define FURY3_GAME_ROOT "gamedata"

/* Read a NUL-terminated string out of simulated memory into a host buffer. */
static void sim_read_str(uint32_t va, char* out, int outsz) {
    int i = 0;
    if (!va) { out[0] = 0; return; }
    for (; i < outsz - 1; i++) { uint8_t c = MEM8(va + i); if (!c) break; out[i] = (char)c; }
    out[i] = 0;
}

/* ---- basename index: the game opens many assets by bare name (e.g. "laser.bin"
 * really MODELS/LASER.BIN). We scan the game tree once and resolve a bare name to
 * its real path when the literal path doesn't exist. ---- */
#define FURY3_MAX_INDEX 8192
static char  g_idx_name[FURY3_MAX_INDEX][28];   /* lowercase basename */
static char  g_idx_path[FURY3_MAX_INDEX][260];  /* full host path     */
static int   g_idx_count = 0;

static void index_dir(const char* dir) {
    char pat[300]; snprintf(pat, sizeof(pat), "%s/*", dir);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char full[300]; snprintf(full, sizeof(full), "%s/%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) index_dir(full);
        else if (g_idx_count < FURY3_MAX_INDEX) {
            int i = 0; for (; fd.cFileName[i] && i < 27; i++)
                g_idx_name[g_idx_count][i] = (char)tolower((unsigned char)fd.cFileName[i]);
            g_idx_name[g_idx_count][i] = 0;
            snprintf(g_idx_path[g_idx_count], 260, "%s", full);
            g_idx_count++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
void host_index_build(void) { g_idx_count = 0; index_dir(FURY3_GAME_ROOT); }

/* If `host` doesn't exist, try to resolve its basename via the index. */
static void index_resolve(char* host, int hostsz) {
    DWORD a = GetFileAttributesA(host);
    if (a != INVALID_FILE_ATTRIBUTES) return;            /* exact path exists */
    const char* b = host; for (const char* p = host; *p; p++) if (*p == '/' || *p == '\\') b = p + 1;
    char low[64]; int i = 0; for (; b[i] && i < 63; i++) low[i] = (char)tolower((unsigned char)b[i]); low[i] = 0;
    for (int k = 0; k < g_idx_count; k++)
        if (!strcmp(g_idx_name[k], low)) { snprintf(host, hostsz, "%s", g_idx_path[k]); return; }
}

/* Translate a game path to a host path under the game root. */
void host_translate_path(uint32_t va, char* out, int outsz) {
    char p[512]; sim_read_str(va, p, sizeof(p));
    for (char* q = p; *q; q++) if (*q == '\\') *q = '/';
    const char* rel = p;
    /* strip a drive letter ("c:/...") */
    if (rel[0] && rel[1] == ':') rel += 2;
    /* strip everything up to and incl. a "fury3/" segment, else a leading "./" or "/" */
    char low[512]; int i; for (i = 0; rel[i] && i < 511; i++) low[i] = (char)tolower((unsigned char)rel[i]); low[i] = 0;
    char* f = strstr(low, "fury3/");
    if (f) rel += (f - low) + 6;
    else { if (rel[0] == '.' && rel[1] == '/') rel += 2; else if (rel[0] == '/') rel += 1; }
    snprintf(out, outsz, "%s/%s", FURY3_GAME_ROOT, rel);
    index_resolve(out, outsz);   /* fall back to basename match if exact path missing */
}

/* File handle table: sim handle = index + base. */
#define FURY3_HANDLE_BASE 0x000A0000u
#define FURY3_MAX_FILES   64
static HANDLE g_files[FURY3_MAX_FILES];

uint32_t host_file_open(uint32_t name_va, uint32_t access, uint32_t disp) {
    char host[600]; host_translate_path(name_va, host, sizeof(host));
    DWORD acc = (access & 0x40000000u) ? GENERIC_WRITE : GENERIC_READ;
    if (access & 0x80000000u) acc = GENERIC_READ;
    DWORD cd = OPEN_EXISTING;
    if (disp == 2) cd = CREATE_ALWAYS;            /* CREATE_ALWAYS */
    else if (disp == 1) cd = CREATE_NEW;
    else if (disp == 4) cd = OPEN_ALWAYS;
    HANDLE h = CreateFileA(host, acc, FILE_SHARE_READ, NULL, cd, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "[io] open FAILED: %s\n", host);
        return 0xFFFFFFFFu;
    }
    for (int i = 0; i < FURY3_MAX_FILES; i++) if (!g_files[i]) {
        g_files[i] = h;
        return FURY3_HANDLE_BASE + i;
    }
    CloseHandle(h); return 0xFFFFFFFFu;
}
static HANDLE handle_of(uint32_t sh) {
    uint32_t i = sh - FURY3_HANDLE_BASE;
    return (i < FURY3_MAX_FILES) ? g_files[i] : NULL;
}
uint32_t host_file_read(uint32_t sh, uint32_t buf_va, uint32_t n) {
    HANDLE h = handle_of(sh); if (!h) return 0;
    DWORD got = 0; ReadFile(h, (void*)(uintptr_t)ADDR(buf_va), n, &got, NULL);
    return got;
}
uint32_t host_file_write(uint32_t sh, uint32_t buf_va, uint32_t n) {
    HANDLE h = handle_of(sh); if (!h) return 0;
    DWORD put = 0; WriteFile(h, (void*)(uintptr_t)ADDR(buf_va), n, &put, NULL);
    return put;
}
uint32_t host_file_seek(uint32_t sh, int32_t dist, uint32_t method) {
    HANDLE h = handle_of(sh); if (!h) return 0xFFFFFFFFu;
    return (uint32_t)SetFilePointer(h, dist, NULL, method);
}
uint32_t host_file_size(uint32_t sh) {
    HANDLE h = handle_of(sh); if (!h) return 0xFFFFFFFFu;
    return (uint32_t)GetFileSize(h, NULL);
}
void host_file_close(uint32_t sh) {
    uint32_t i = sh - FURY3_HANDLE_BASE;
    if (i < FURY3_MAX_FILES && g_files[i]) { CloseHandle(g_files[i]); g_files[i] = NULL; }
}
int host_file_getc(uint32_t sh) {
    HANDLE h = handle_of(sh); if (!h) return -1;
    uint8_t b; DWORD got = 0;
    if (!ReadFile(h, &b, 1, &got, NULL) || got != 1) return -1;
    return b;
}
int host_is_file(uint32_t sh) { return sh >= FURY3_HANDLE_BASE && sh < FURY3_HANDLE_BASE + FURY3_MAX_FILES; }

/* fopen returns a pointer to a real (mapped) MSVC-style FILE struct, because the
 * game dereferences it (the getc() macro reads _cnt/_ptr, code reads _file). We
 * keep _cnt=0 so getc always falls through to _filbuf, and stash our file-slot
 * index in _file (+16). Stream->handle conversion reads _file back. */
#define FILE_CNT  4    /* int _cnt   */
#define FILE_FLAG 12   /* int _flag  */
#define FILE_FILE 16   /* int _file  */
#define FILE_STRUCT_SIZE 32

uint32_t host_fopen(uint32_t name_va, uint32_t mode_va) {
    if (getenv("FURY3_OPENLOG")) { char nm[200]; sim_read_str(name_va, nm, sizeof(nm)); fprintf(stderr, "[fopen] %s (caller=0x%08X)\n", nm, g_cur_func); }
    char m[16]; sim_read_str(mode_va, m, sizeof(m));
    uint32_t access = 0x80000000u, disp = 3 /*OPEN_EXISTING*/;
    for (char* p = m; *p; p++) {
        if (*p == 'w') { access = 0x40000000u; disp = 2 /*CREATE_ALWAYS*/; }
        else if (*p == 'a') { access = 0x40000000u; disp = 4 /*OPEN_ALWAYS*/; }
        else if (*p == '+') { access = 0xC0000000u; }
    }
    uint32_t h = host_file_open(name_va, access, disp);
    if (h == 0xFFFFFFFFu) return 0;                 /* fopen -> NULL on failure */
    uint32_t i = h - FURY3_HANDLE_BASE;
    uint32_t f = shim_alloc(FILE_STRUCT_SIZE);
    for (int o = 0; o < FILE_STRUCT_SIZE; o += 4) MEM32(f + o) = 0;
    MEM32(f + FILE_CNT) = 0;                         /* getc -> _filbuf */
    MEM32(f + FILE_FILE) = i;                        /* our file-slot index */
    MEM32(f + FILE_FLAG) = (access == 0x80000000u) ? 1 : 2;
    return f;
}
/* Map a FILE* stream (our struct) to its sim file handle; 0 for console/_iob. */
uint32_t host_stream_handle(uint32_t stream_va) {
    if (stream_va < FURY3_HEAP_BASE) return 0;      /* _iob stdout/stderr/stdin */
    uint32_t i = MEM32(stream_va + FILE_FILE);
    return (i < FURY3_MAX_FILES) ? FURY3_HANDLE_BASE + i : 0;
}
/* Set/clear the EOF flag on a stream after a read. */
void host_stream_set_eof(uint32_t stream_va, int eof) {
    if (stream_va >= FURY3_HEAP_BASE) {
        uint32_t fl = MEM32(stream_va + FILE_FLAG);
        MEM32(stream_va + FILE_FLAG) = eof ? (fl | 0x10) : (fl & ~0x10u);
    }
}

/* stat(): fill an MSVC _stat struct (st_mode@+4, st_size@+16) for a game path.
 * Returns 0 if the file exists, -1 otherwise. */
uint32_t host_stat(uint32_t name_va, uint32_t buf_va) {
    char host[600]; host_translate_path(name_va, host, sizeof(host));
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(host, GetFileExInfoStandard, &fad)) {
        fprintf(stderr, "[io] stat FAILED: %s\n", host);
        return 0xFFFFFFFFu;
    }
    for (int o = 0; o < 32; o += 4) MEM32(buf_va + o) = 0;
    int dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    MEM16(buf_va + 4) = (uint16_t)(dir ? 0x4000 : 0x8000) | 0x1B6;  /* st_mode */
    MEM32(buf_va + 16) = fad.nFileSizeLow;                          /* st_size */
    return 0;
}

/* Length of a game file by path (the game's own POD length lookup isn't wired up,
 * so we answer from the extracted loose files). Returns size, or -1 if missing. */
uint32_t host_filelength(uint32_t name_va) {
    char host[600]; host_translate_path(name_va, host, sizeof(host));
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(host, GetFileExInfoStandard, &fad)) return 0xFFFFFFFFu;
    return fad.nFileSizeLow;
}

/* INI: delegate to the real Win32 profile API with a translated file path. */
uint32_t host_ini_string(uint32_t sect, uint32_t key, uint32_t def,
                         uint32_t buf, uint32_t bufsz, uint32_t file) {
    char s[128], k[128], d[256], host[600];
    sim_read_str(sect, s, sizeof(s)); sim_read_str(key, k, sizeof(k));
    sim_read_str(def, d, sizeof(d));  host_translate_path(file, host, sizeof(host));
    char tmp[1024];
    DWORD n = GetPrivateProfileStringA(s, key ? k : NULL, d, tmp, sizeof(tmp), host);
    n = n < bufsz ? n : (bufsz ? bufsz - 1 : 0);
    for (DWORD i = 0; i < n; i++) MEM8(buf + i) = (uint8_t)tmp[i];
    if (bufsz) MEM8(buf + n) = 0;
    return n;
}
uint32_t host_ini_int(uint32_t sect, uint32_t key, uint32_t def, uint32_t file) {
    char s[128], k[128], host[600];
    sim_read_str(sect, s, sizeof(s)); sim_read_str(key, k, sizeof(k));
    host_translate_path(file, host, sizeof(host));
    return (uint32_t)GetPrivateProfileIntA(s, k, (int)def, host);
}
uint32_t host_ini_write(uint32_t sect, uint32_t key, uint32_t val, uint32_t file) {
    char s[128], k[128], v[256], host[600];
    sim_read_str(sect, s, sizeof(s)); sim_read_str(key, k, sizeof(k));
    sim_read_str(val, v, sizeof(v));  host_translate_path(file, host, sizeof(host));
    return WritePrivateProfileStringA(s, key ? k : NULL, val ? v : NULL, host) ? 1 : 0;
}

/* Copy a host C string into simulated memory; returns its VA. */
uint32_t shim_strdup(const char* s) {
    uint32_t n = (uint32_t)strlen(s) + 1;
    uint32_t va = shim_alloc(n);
    if (va) memcpy((void*)(uintptr_t)ADDR(va), s, n);
    return va;
}

/* The recompiled entry point (CRT startup -> WinMain). From PE: EP RVA 0x53081. */
extern void sub_00453081(void);

/* ============================================================
 * Dispatch
 * ============================================================ */
recomp_func_t recomp_lookup(uint32_t va) {
    int lo = 0, hi = (int)recomp_dispatch_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t m = recomp_dispatch_table[mid].address;
        if (m == va) return recomp_dispatch_table[mid].func;
        else if (m < va) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}
/* Bring-up instrumentation: log when the game's WinMain is dispatched. */
extern void sub_0040BA90(void);
static void dump_str(const char* tag, uint32_t va) {
    fprintf(stderr, "  %s = 0x%08X -> \"", tag, va);
    for (int i = 0; i < 48 && va; i++) {
        uint8_t c = MEM8(va + i);
        if (!c) break;
        fputc(c >= 32 && c < 127 ? c : '.', stderr);
    }
    fprintf(stderr, "\"\n");
}
static void trace_winmain(void) {
    fprintf(stderr, "\n[BRINGUP] >>> game WinMain (0x0040BA90) entered <<<\n");
    /* At dispatch, g_esp points at the dummy ret; WinMain args follow. */
    for (int i = 1; i <= 5; i++)
        fprintf(stderr, "  arg%d [esp+0x%X] = 0x%08X\n", i, i*4, MEM32(g_esp + i*4));
    dump_str("arg3(lpCmdLine)", MEM32(g_esp + 0xC));
    sub_0040BA90();
}
recomp_func_t recomp_lookup_manual(uint32_t va) {
    if (va == 0x0040BA90u) return trace_winmain;
    return NULL;
}

recomp_func_t recomp_lookup_import(uint32_t va) {
    for (uint32_t i = 0; i < fury3_import_bridge_count; i++)
        if (fury3_import_bridges[i].address == va)
            return fury3_import_bridges[i].func;
    return NULL;
}

/* ============================================================
 * VEH crash handler
 * ============================================================ */
static void dump_state(void) {
    fprintf(stderr, "  EAX=%08X ECX=%08X EDX=%08X EBX=%08X\n", g_eax, g_ecx, g_edx, g_ebx);
    fprintf(stderr, "  ESP=%08X ESI=%08X EDI=%08X\n", g_esp, g_esi, g_edi);
    fprintf(stderr, "  last indirect-call targets:\n");
    for (int i = 0; i < ICALL_TRACE_SIZE; i++) {
        uint32_t idx = (g_icall_trace_idx - ICALL_TRACE_SIZE + i) & (ICALL_TRACE_SIZE - 1);
        if (g_icall_trace[idx]) fprintf(stderr, "    0x%08X\n", g_icall_trace[idx]);
    }
}
static LONG WINAPI veh(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    /* Ignore non-fatal C++/debug/control exceptions the CRT raises and handles. */
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_PRIV_INSTRUCTION && code != 0xC0000409 /*fast-fail*/)
        return EXCEPTION_CONTINUE_SEARCH;
    { uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
      uintptr_t ea = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
      fprintf(stderr, "\n=== EXCEPTION 0x%08lX at %p (g_cur_func=0x%08X) ===\n",
              (unsigned long)code, (void*)ea, g_cur_func);
      fprintf(stderr, "  module base=%p, addr2line target=0x%zX (run: addr2line -fe build/fury3_dbg.exe 0x%zX)\n",
              (void*)base, (size_t)(ea - base + 0x70000000ull), (size_t)(ea - base + 0x70000000ull)); }
    if (ep->ExceptionRecord->NumberParameters >= 2)
        fprintf(stderr, "  %s 0x%p\n",
                ep->ExceptionRecord->ExceptionInformation[0] ? "write to" : "read from",
                (void*)ep->ExceptionRecord->ExceptionInformation[1]);
    fprintf(stderr, "  current function: 0x%08X\n", g_cur_func);
    dump_state();
    recomp_dump_trace("access violation");
    fflush(stderr); fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ============================================================
 * PE image loader (parses section headers at runtime)
 * ============================================================ */
#pragma pack(push,1)
typedef struct { char name[8]; uint32_t vsize, vaddr, rsize, roff; uint32_t a,b; uint16_t c,d; uint32_t chr; } SecHdr;
#pragma pack(pop)

static int load_image(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "FATAL: cannot open %s\n", path); return 0; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* buf = (uint8_t*)malloc(sz);
    if (fread(buf, 1, sz, f) != (size_t)sz) { fclose(f); free(buf); return 0; }
    fclose(f);

    uint32_t e_lfanew = *(uint32_t*)(buf + 0x3C);
    uint8_t* nt = buf + e_lfanew;                 /* "PE\0\0" */
    uint16_t nsec = *(uint16_t*)(nt + 6);
    uint16_t opt_sz = *(uint16_t*)(nt + 20);
    SecHdr* sec = (SecHdr*)(nt + 24 + opt_sz);

    /* compute image span */
    uint32_t max_end = 0;
    for (int i = 0; i < nsec; i++) {
        uint32_t end = sec[i].vaddr + (sec[i].vsize ? sec[i].vsize : sec[i].rsize);
        if (end > max_end) max_end = end;
    }
    uint32_t span = (max_end + 0xFFF) & ~0xFFFu;  /* page round */

    g_image_view = VirtualAlloc((void*)(uintptr_t)FURY3_IMAGE_BASE, span,
                                MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!g_image_view) {
        fprintf(stderr, "FATAL: could not map image at 0x%08X (need high host base)\n", FURY3_IMAGE_BASE);
        free(buf); return 0;
    }
    g_mem_base = 0;  /* fixed mapping */

    /* zero the image (handles .bss) then copy each section's raw bytes to its VA */
    memset(g_image_view, 0, span);
    for (int i = 0; i < nsec; i++) {
        if (sec[i].rsize == 0) continue;
        uint32_t va = FURY3_IMAGE_BASE + sec[i].vaddr;
        uint32_t n = sec[i].rsize < sec[i].vsize || sec[i].vsize == 0 ? sec[i].rsize : sec[i].vsize;
        memcpy((void*)(uintptr_t)va, buf + sec[i].roff, n);
    }
    free(buf);
    printf("[*] image: %d sections, span 0x%X mapped at 0x%08X\n", nsec, span, FURY3_IMAGE_BASE);
    return 1;
}

/* ============================================================
 * Init: stack, IAT self-patch, bridge install
 * ============================================================ */
static int setup(const char* exe) {
    if (!load_image(exe)) return 0;

    g_stack_view = VirtualAlloc((void*)(uintptr_t)FURY3_STACK_BASE, FURY3_STACK_SIZE,
                                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_stack_view) { fprintf(stderr, "FATAL: stack alloc failed\n"); return 0; }
    g_esp = FURY3_STACK_BASE + FURY3_STACK_SIZE - 64;

    /* Simulated TIB so fs:[...] accesses (SEH setup in CRT startup) work.
     * fs:[0]=SEH chain head (-1 = end), fs:[4]=stack base (top), fs:[8]=stack
     * limit (bottom), fs:[0x18]=self (linear TEB address). */
    g_tib_view = VirtualAlloc((void*)(uintptr_t)FURY3_TIB_BASE, FURY3_TIB_SIZE,
                              MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_tib_view) { fprintf(stderr, "FATAL: TIB alloc failed\n"); return 0; }
    g_fs_base = FURY3_TIB_BASE;
    MEM32(g_fs_base + 0x00) = 0xFFFFFFFFu;                      /* ExceptionList */
    MEM32(g_fs_base + 0x04) = FURY3_STACK_BASE + FURY3_STACK_SIZE; /* StackBase   */
    MEM32(g_fs_base + 0x08) = FURY3_STACK_BASE;                 /* StackLimit    */
    MEM32(g_fs_base + 0x18) = g_fs_base;                        /* Self          */

    /* Simulated heap for shim allocations (GlobalAlloc/VirtualAlloc/CRT). */
    g_heap_view = VirtualAlloc((void*)(uintptr_t)FURY3_HEAP_BASE, FURY3_HEAP_SIZE,
                               MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_heap_view) { fprintf(stderr, "FATAL: heap alloc failed\n"); return 0; }
    g_heap_next = FURY3_HEAP_BASE;

    /* Self-patch IAT slots so both call paths resolve through the bridge table:
     *   direct : RECOMP_ICALL(slot_va)         -> lookup_import(slot_va)
     *   thunk  : RECOMP_ITAIL(MEM32(slot_va))  -> lookup_import(slot_va)   */
    for (uint32_t i = 0; i < fury3_iat_slot_count; i++)
        MEM32(fury3_iat_slots[i]) = fury3_iat_slots[i];

    printf("[*] stack: 0x%08X..0x%08X (ESP=0x%08X)\n",
           FURY3_STACK_BASE, FURY3_STACK_BASE + FURY3_STACK_SIZE, g_esp);
    printf("[*] dispatch table: %u functions\n", recomp_dispatch_count);
    printf("[*] import bridges: %u (%u IAT slots patched)\n",
           fury3_import_bridge_count, fury3_iat_slot_count);
    return 1;
}

/* Watchdog (enabled via FURY3_FLY): sample the runtime's progress to a raw file
 * every 500ms. Uses WriteFile (not stdio) so it keeps reporting even if the main
 * thread dies or hangs while holding the C stdio lock — which is how we localised
 * the flight-launch crash. Logs the current function plus a few flight-state words
 * (render mode, frame dt, ship Z) so menu/briefing/fly-in/flight are tellable
 * apart from the trace alone. */
static DWORD WINAPI watchdog_thread(LPVOID p) {
    (void)p;
    HANDLE wf = CreateFileA("build/watchdog.log", GENERIC_WRITE, FILE_SHARE_READ,
                            NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    for (;;) {
        Sleep(500);
        char line[128]; DWORD wn;
        int n = snprintf(line, sizeof(line), "%ums cur=0x%08X rmode[53E860]=%d dt[4EB9D0]=%d ship_z[4EBBD0]=%d\n",
                         host_millis(), g_cur_func, (int)MEM32(0x0053E860), (int)MEM32(0x004EB9D0), (int)MEM32(0x004EBBD0));
        if (wf != INVALID_HANDLE_VALUE) { WriteFile(wf, line, n, &wn, NULL); FlushFileBuffers(wf); }
    }
    return 0;
}

int main(int argc, char** argv) {
    printf("=== Fury3 Static Recompilation - runtime ===\n");
    if (argc < 2) {
        printf("usage: %s <path-to-FURY3.EXE> [--run]\n", argv[0]);
        return 2;
    }
    g_start_tick = GetTickCount();
    timeBeginPeriod(1);          /* 1ms scheduler granularity so the frame throttle
                                  * paces precisely (default ~15.6ms makes dt jitter) */
    host_index_build();
    host_load_act(FURY3_GAME_ROOT "/ART/VGA.ACT");   /* fallback palette so frames are visible during fade-in */
    AddVectoredExceptionHandler(1, veh);
    if (!setup(argv[1])) return 1;
    printf("[*] runtime initialized.\n");

    if (getenv("FURY3_FLY")) CreateThread(NULL, 0, watchdog_thread, NULL, 0, NULL);
    int run = (argc > 2 && strcmp(argv[2], "--run") == 0);
    if (run) {
        printf("[*] calling entry point sub_00453081 ...\n\n");
        PUSH32(g_esp, 0xDEAD0000u);  /* dummy return address */
        sub_00453081();
        printf("\n[*] entry returned. EAX=0x%08X\n", g_eax);
    } else {
        printf("[*] ready. Re-run with --run to call the entry point.\n");
    }
    return 0;
}
