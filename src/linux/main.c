/*
 * Fury3 - the native Linux host.
 *
 * The same lifted C as the Windows build (src/recomp/gen), on pcrecomp's
 * runtime/win32hle instead of runtime/native32: every Win32 call the game
 * makes is answered by win32hle (files, the .ini, windows, dialogs, GDI on
 * an SDL2 window, WINMM's timers and joystick), so there is no Windows and
 * no Wine. A 32-bit program (gcc -m32, cmake/linux-i386.cmake): the guest's
 * addresses are host addresses.
 *
 *   build-linux/fury3 --run                 # the game in ./game
 *   build-linux/fury3 --run --headless --watchdog 60 --key 0x71@20 --shot 50 s.ppm
 *
 * What the game needs answered differently from win32hle's defaults is here,
 * as in src/runtime/host.c: Windows 95 for GetVersion (on NT the game goes
 * full screen through DISPDIB.DLL), its [CD-ROM] POD paths found in the game
 * folder, and its message boxes answered. Sound is win32hle's silent waveOut.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <unistd.h>
#include <limits.h>
#include <pthread.h>
#include <execinfo.h>

#include "win32hle.h"
#include "pe_loader.h"
#include "host.h"

#define IMAGE_BASE 0x00400000u
#define GUEST_EXE  "C:\\FURY3.EXE"
#define SCREEN_W   640
#define SCREEN_H   480

int g_headless;
static unsigned g_watchdog_s;

/* ---- the screen: what the game's window DCs draw into -------------------- */

static uint32_t g_screen[SCREEN_W * SCREEN_H];

static recomp_func_t hle_fn(const win32hle_shim* t, const char* name) {
    for (; t->name; t++) if (!strcmp(t->name, name)) return t->fn;
    return NULL;
}
static recomp_func_t g_hle_ini, g_hle_create;
static volatile uint32_t g_wnd;

/* ---- what the game needs answered its own way --------------------------- */

static void f3_GetVersion(void) { RET(0xC3B60004u, 0); }   /* Windows 95, as host.c */

static void f3_MessageBoxA(void) {                          /* (hwnd, text, caption, type) */
    uint32_t type = A32(3) & 0xF, r = 1;                    /* IDOK */
    if (type == 1 || type == 5 || type == 3) r = 2;         /* OKCANCEL, RETRYCANCEL, YESNOCANCEL: IDCANCEL */
    else if (type == 4) r = 7;                              /* YESNO: IDNO */
    else if (type == 2) r = 3;                              /* ABORTRETRYIGNORE: IDABORT */
    fprintf(stderr, "[messagebox] %s: %s -> %u\n", ASTR(2) ? ASTR(2) : "", ASTR(1) ? ASTR(1) : "", r);
    RET(r, 4);
}

/* [CD-ROM]'s POD paths are absolute (C:\FURY3\System\...): the PODs are
 * looked for in the game folder (C:), in system\ or at its top. */
static void f3_GetPrivateProfileStringA(void) {             /* (sec, key, def, out, n, file) */
    const char *sec = ASTR(0), *key = A32(1) ? ASTR(1) : NULL, *want = NULL;
    uint32_t out = A32(3), n = A32(4);
    if (sec && key && out && n && !strcasecmp(sec, "CD-ROM")) {
        if (!strcasecmp(key, "startupPodName")) want = "STARTUP.POD";
        else if (!strcasecmp(key, "gamePodName")) want = "FURY3.POD";
    }
    if (want) {
        static const char* const dirs[] = { "C:\\SYSTEM\\", "C:\\" };
        char g[64], h[PATH_MAX];
        for (int i = 0; i < 2; i++) {
            snprintf(g, sizeof g, "%s%s", dirs[i], want);
            if (!hle_host_path(g, h, sizeof h)) continue;
            snprintf((char*)hle_ptr(out), n, "%s", g);
            fprintf(stderr, "[ini] [CD-ROM] %s = %s\n", key, g);
            RET(strlen(g) < n ? strlen(g) : n - 1, 6);
        }
    }
    g_hle_ini();
}

/* The game's main window (after the splash): where keys go with no dialog up. */
static void f3_CreateWindowExA(void) {
    uint32_t parent = A32(8), st = A32(3);
    int x = (int)A32(4), y = (int)A32(5), w = (int)A32(6), h = (int)A32(7);
    g_hle_create();
    fprintf(stderr, "[window] style %08X at %d,%d %dx%d parent %08X -> %08X\n", st, x, y, w, h, parent, g_eax);
    if (g_eax && !parent) g_wnd = g_eax;
}

/* What win32hle has no answer for yet: one window, no minimizing, MM_TEXT
 * only, and the pilot file dialogs cancelled. ponytail: here, not in
 * win32hle, until a second title wants them. */
static void f3_arg0_1(void) { RET(A32(0), 1); }   /* GetLastActivePopup: the window itself */
static void f3_ret0_0(void) { RET(0, 0); }        /* CommDlgExtendedError */
static void f3_ret0_1(void) { RET(0, 1); }        /* IsIconic, Get{Open,Save}FileNameA: cancelled */
static void f3_ret1_1(void) { RET(1, 1); }        /* GetMapMode: MM_TEXT */
static void f3_ret1_2(void) { RET(1, 2); }        /* SetMapMode, SetStretchBltMode: the old mode */

/* A shim of win32hle's, called from one of ours with arguments of our own. */
static void call_shim(recomp_func_t fn, int n, const uint32_t* a) {
    g_esp -= 4u + 4u * (uint32_t)n;
    MEM32(g_esp) = 0;
    for (int i = 0; i < n; i++) MEM32(g_esp + 4u + 4u * (uint32_t)i) = a[i];
    fn();                                             /* pops them (stdcall) */
}

/* The game maximizes its window (ShowWindow SW_MAXIMIZE) to fill the screen;
 * win32hle's windows have no frame, so maximized is the whole screen. */
static recomp_func_t g_hle_show, g_hle_move, g_hle_dialog;
static void f3_ShowWindow(void) {                     /* (hwnd, cmd) */
    if (A32(1) == 3) {
        uint32_t a[6] = { A32(0), 0, 0, SCREEN_W, SCREEN_H, 1 };
        call_shim(g_hle_move, 6, a);
    }
    g_hle_show();
}

/* Keys go to the dialog while one is up (its focused control), else to the
 * game's window. */
static volatile int g_in_dialog;
static void f3_DialogBoxParamA(void) {
    fprintf(stderr, "[dialog] %u\n", A32(1));
    if (A32(1) == 154) RET(1, 5);   /* "run in 256 colors": the screen here is the game's 256 */
    g_in_dialog++;
    g_hle_dialog();
    g_in_dialog--;
    fprintf(stderr, "[dialog] -> %d\n", (int)g_eax);
}

static const win32hle_shim g_shims[] = {
    { "ShowWindow", f3_ShowWindow }, { "DialogBoxParamA", f3_DialogBoxParamA },
    { "GetLastActivePopup", f3_arg0_1 }, { "IsIconic", f3_ret0_1 }, { "GetMapMode", f3_ret1_1 },
    { "SetMapMode", f3_ret1_2 }, { "SetStretchBltMode", f3_ret1_2 }, { "CommDlgExtendedError", f3_ret0_0 },
    { "GetOpenFileNameA", f3_ret0_1 }, { "GetSaveFileNameA", f3_ret0_1 },
    { "GetVersion", f3_GetVersion }, { "MessageBoxA", f3_MessageBoxA },
    { "GetPrivateProfileStringA", f3_GetPrivateProfileStringA }, { "CreateWindowExA", f3_CreateWindowExA },
    { 0, 0 }
};

/* ---- faults, the watchdog, scripted keys and shots ------------------------ */

/* The lift's landing pads (RECOMP_EH_FRAME: the CRT's __try frames), as
 * native32's eh32.c keeps them. ponytail: nothing raises into them here (a
 * guest fault is a host fault, on_fault); eh32.c's dispatch if one must. */
static __thread recomp_ehframe_t* t_frames;
void recomp_eh_push(recomp_ehframe_t* f) { f->prev = t_frames; t_frames = f; }
void recomp_eh_pop(recomp_ehframe_t* f) {
    for (recomp_ehframe_t* p = t_frames; p; p = p->prev)
        if (p == f) { t_frames = f->prev; return; }
}

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X  (called from 0x%08X)\n", va, g_cur_func);
    hle_exit(2);
}

static void on_fault(int sig, siginfo_t* si, void* uc) {
    static volatile int once;
    (void)uc;
    if (__sync_lock_test_and_set(&once, 1)) _exit(3);
    fprintf(stderr, "\n=== fault: signal %d, address %p ===\n  in lifted sub_%08X, last import %s\n", sig, si->si_addr,
            g_cur_func, g_cur_import ? g_cur_import : "(none)");
    void* frames[32];
    backtrace_symbols_fd(frames, backtrace(frames, 32), 2);
    _exit(3);
}

/* --shot S FILE: the screen as a PPM S seconds after start; --key VK@S:
 * a key pressed for 150 ms (to the focused window: a dialog's, else the
 * game's). Both at once, in time order, from one thread. */
typedef struct { double t; uint32_t vk; char file[PATH_MAX]; } ev_t;
static ev_t g_ev[64];
static int g_nev;

static void shot(const char* file) {
    FILE* f = fopen(file, "wb");
    if (!f) { fprintf(stderr, "[shot] cannot write %s\n", file); return; }
    fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
        uint8_t rgb[3] = { (uint8_t)(g_screen[i] >> 16), (uint8_t)(g_screen[i] >> 8), (uint8_t)g_screen[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    fprintf(stderr, "[shot] %s\n", file);
}

static void key(uint32_t vk, int down) {
    static const uint8_t scan[256] = { [0x0D] = 0x1C, [0x1B] = 0x01, [0x20] = 0x39, [0x71] = 0x3C, [0x72] = 0x3D,
                                       [0x09] = 0x0F, [0x24] = 0x47, [0x21] = 0x49 };
    mach_enter();
    if (down) fprintf(stderr, "[key] 0x%02X to %08X (focus %08X)\n", vk, hle_focus_window() ? hle_focus_window() : g_wnd, hle_focus_window());
    if (!g_in_dialog && g_wnd) hle_post_message(g_wnd, down ? 0x100 : 0x101, vk, 1u | (uint32_t)scan[vk & 0xFF] << 16 | (down ? 0 : 3u << 30));
    else hle_input_key(down, vk, scan[vk & 0xFF]);
    mach_leave();
}

static int ev_order(const void* a, const void* b) {
    double d = ((const ev_t*)a)->t - ((const ev_t*)b)->t;
    return d < 0 ? -1 : d > 0;
}

static void* script(void* unused) {
    (void)unused;
    uint32_t t0 = hle_ticks_ms();
    qsort(g_ev, (size_t)g_nev, sizeof *g_ev, ev_order);
    for (int i = 0; i < g_nev; i++) {
        uint32_t at = (uint32_t)(g_ev[i].t * 1000);
        while (hle_ticks_ms() - t0 < at) usleep(20000);
        if (g_ev[i].file[0]) { shot(g_ev[i].file); continue; }
        fprintf(stderr, "[key] 0x%02X at %u ms\n", g_ev[i].vk, hle_ticks_ms() - t0);
        key(g_ev[i].vk, 1);
        usleep(150000);
        key(g_ev[i].vk, 0);
    }
    return NULL;
}

static void* watchdog(void* unused) {
    (void)unused;
    sleep(g_watchdog_s);
    fprintf(stderr, "\n[watchdog] %u s: in sub_%08X, last import %s, %u indirect calls\n", g_watchdog_s, g_cur_func,
            g_cur_import ? g_cur_import : "(none)", g_icall_count);
    hle_exit(4);
    return NULL;
}

static void start_thread(void* (*fn)(void*)) {
    pthread_t t;
    pthread_create(&t, NULL, fn, NULL);
    pthread_detach(t);
}

static void absolute(const char* p, char* out) {
    char cwd[PATH_MAX];
    if (p[0] == '/') snprintf(out, PATH_MAX, "%s", p);
    else snprintf(out, PATH_MAX, "%s/%s", getcwd(cwd, sizeof cwd) ? cwd : ".", p);
}

int main(int argc, char** argv) {
    const char *game = "game", *exe = NULL;
    int run = 0;
    setvbuf(stderr, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--mute")) hle_dsound_set_master(0.0f);
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--exe") && i + 1 < argc) exe = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--trace")) win32hle_trace = 1;
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_nev < 64) {
            g_ev[g_nev].t = atof(argv[++i]);
            absolute(argv[++i], g_ev[g_nev++].file);
        } else if (!strcmp(argv[i], "--key") && i + 1 < argc && g_nev < 64) {
            if (sscanf(argv[++i], "%i@%lf", (int*)&g_ev[g_nev].vk, &g_ev[g_nev].t) == 2) g_nev++;
        } else {
            printf("usage: fury3 [--run] [--headless] [--mute] [--game game] [--exe game/FURY3.EXE]\n"
                   "             [--watchdog S] [--shot S out.ppm] [--key VK@S] [--trace]\n");
            return !strcmp(argv[i], "--help") || !strcmp(argv[i], "-h") ? 0 : 1;
        }
    }
    char game_full[PATH_MAX], exe_full[PATH_MAX], tried[PATH_MAX + 16];
    if (!realpath(game, game_full)) { fprintf(stderr, "no game folder at %s (README)\n", game); return 1; }
    if (!exe) {
        snprintf(tried, sizeof tried, "%s/FURY3.EXE", game_full);
        if (access(tried, R_OK)) snprintf(tried, sizeof tried, "%s/fury3.exe", game_full);
        exe = tried;
    }
    if (!realpath(exe, exe_full)) { fprintf(stderr, "no %s (README)\n", exe); return 1; }
    hle_set_drive('C', game_full);

    signal(SIGPIPE, SIG_IGN);
    { void* f[1]; backtrace(f, 1); }                     /* loads libgcc now, not in the fault handler */
    {
        static uint8_t alt[1 << 16];
        stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt };
        sigaltstack(&ss, NULL);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_fault;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGFPE, &sa, NULL);
        sigaction(SIGILL, &sa, NULL);
    }

    g_hle_ini = hle_fn(win32hle_kernel32_ext, "GetPrivateProfileStringA");
    g_hle_create = hle_fn(win32hle_user32, "CreateWindowExA");
    g_hle_show = hle_fn(win32hle_user32, "ShowWindow");
    g_hle_move = hle_fn(win32hle_user32, "MoveWindow");
    g_hle_dialog = hle_fn(win32hle_user32, "DialogBoxParamA");
    win32hle_register(g_shims);   /* first: the game's own answers win */
    recomp_host_init();
    printf("Fury3 recomp host (native Linux)\n  lifted functions in dispatch: %u\n", recomp_dispatch_count);

    pe_image img;
    if (recomp_pe_map(exe_full, &img) != 0 || img.base != IMAGE_BASE) {
        fprintf(stderr, "cannot map %s at 0x%08X\n", exe_full, IMAGE_BASE);
        return 1;
    }
    hle_module_add(GUEST_EXE, img.base, img.resource_rva, img.resource_size, 1);
    int unresolved = recomp_pe_bind(&img, hle_resolve_or_stub);
    printf("  mapped %s: 0x%08X-0x%08X, %d imports not implemented yet\n", exe_full, img.base, img.base + img.span, unresolved);
    hle_set_command_line("\"" GUEST_EXE "\"");
    if (!run) {
        printf("\n(dry run: image mapped and bound; --run enters 0x%08X)\n", img.entry);
        return 0;
    }
    if (chdir(game_full) != 0) { fprintf(stderr, "cannot enter %s\n", game_full); return 1; }   /* .\system\fury3.ini */

    hle_gdi_window_surface((uint8_t*)g_screen, SCREEN_W, SCREEN_H, SCREEN_W * 4, 32);
    hle_set_screen_size(SCREEN_W, SCREEN_H);
    if (hle_screen_open("Fury3", 0, g_headless) != 0) return 1;
    if (g_watchdog_s) start_thread(watchdog);
    if (g_nev) start_thread(script);
    printf("  entering 0x%08X\n\n", img.entry);
    fflush(stdout);
    uint32_t rc = hle_call_guest(img.entry, 0, NULL);
    printf("\nentry returned eax=%08X\n", rc);
    hle_exit((int)rc);
    return 0;
}
