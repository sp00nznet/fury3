/*
 * pad.c - an Xbox controller for Fury3, through the game's own joystick
 * code: WINMM's joyGetNumDevs / joyGetDevCapsA / joyGetPos answer with the
 * pad (pcrecomp's present_pad_read: XInput, the first pad, only while the
 * window is in front), so the game's analog flight model and its own button
 * bindings (fury3.ini [Control]) apply. A real joystick still works when no
 * pad is connected: the calls then go to Windows.
 *
 *   left stick   pitch and yaw (the joystick's X and Y)
 *   A, RT        fire              (joystick button 1, buttonFire)
 *   B            next weapon       (button 2, buttonWeapon)
 *   RB / LB      throttle up/down  (buttons 8 and 4)
 *   right stick  roll left/right   (the rollLeftKey/rollRightKey keys)
 *   Y            Enter (past the title and the briefings)
 *   Start        Esc
 *
 * The game reads its [Control] joystickActive at start; with the pad on it
 * reads 1. --no-pad (or F10's menu) leaves the joystick to Windows.
 * --fake-pad S MS BUTTONS LX LY RX RY LT RT: the pad's state from S seconds
 * after start for MS milliseconds, in place of a controller (netlab has
 * none); buttons in XInput's bits. Given more than once.
 */
#include "fury3.h"
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "present/present.h"

int g_pad_on = 1;
static struct { DWORD at, ms; present_pad p; } g_script[64];
static int g_nscript;
static DWORD g_t0;

int pad_arg(int argc, char** argv, int* i) {
    if (!strcmp(argv[*i], "--no-pad")) { g_pad_on = 0; return 1; }
    if (strcmp(argv[*i], "--fake-pad") || *i + 9 >= argc || g_nscript >= 64) return 0;
    char** a = argv + *i + 1;
    present_pad* p = &g_script[g_nscript].p;
    g_script[g_nscript].at = (DWORD)(atof(a[0]) * 1000);
    g_script[g_nscript].ms = strtoul(a[1], NULL, 0);
    p->buttons = strtoul(a[2], NULL, 0);
    p->lx = (float)atof(a[3]), p->ly = (float)atof(a[4]), p->rx = (float)atof(a[5]), p->ry = (float)atof(a[6]);
    p->lt = (float)atof(a[7]), p->rt = (float)atof(a[8]);
    g_nscript++;
    *i += 9;
    return 1;
}

/* The pad now: the script's (--fake-pad), else the controller's. 0: none. */
static int pad_now(present_pad* p) {
    memset(p, 0, sizeof *p);
    if (!g_pad_on) return 0;
    if (g_nscript) {
        DWORD t = GetTickCount() - g_t0;
        for (int i = 0; i < g_nscript; i++)
            if (t >= g_script[i].at && t < g_script[i].at + g_script[i].ms) { *p = g_script[i].p; break; }
        return 1;
    }
    return present_pad_read(p);
}

static UINT WINAPI f3_joyGetNumDevs(void) {
    present_pad p;
    return pad_now(&p) ? 1 : joyGetNumDevs();
}

static MMRESULT WINAPI f3_joyGetDevCapsA(UINT_PTR id, LPJOYCAPSA c, UINT n) {
    present_pad p;
    if (!pad_now(&p) || id != 0 || !c) return joyGetDevCapsA(id, c, n);
    memset(c, 0, n);
    strcpy(c->szPname, "Xbox controller");
    c->wXmax = c->wYmax = c->wZmax = 65535;
    c->wNumButtons = c->wMaxButtons = 4;
    c->wNumAxes = c->wMaxAxes = 2;
    c->wPeriodMin = 10, c->wPeriodMax = 1000;
    return JOYERR_NOERROR;
}

static UINT axis(float v) {
    int r = 32767 + (int)(v * 32767.0f);
    return (UINT)(r < 0 ? 0 : r > 65535 ? 65535 : r);
}

static MMRESULT WINAPI f3_joyGetPos(UINT id, LPJOYINFO ji) {
    present_pad p;
    if (!pad_now(&p) || id != 0 || !ji) return joyGetPos(id, ji);
    ji->wXpos = axis(p.lx), ji->wYpos = axis(p.ly), ji->wZpos = 32767;
    ji->wButtons = 0;
    if ((p.buttons & PRESENT_PAD_A) || p.rt > 0.5f) ji->wButtons |= JOY_BUTTON1;
    if (p.buttons & PRESENT_PAD_B) ji->wButtons |= JOY_BUTTON2;
    if (p.buttons & PRESENT_PAD_LB) ji->wButtons |= JOY_BUTTON3;   /* buttonThrottleDown=4 */
    if (p.buttons & PRESENT_PAD_RB) ji->wButtons |= JOY_BUTTON4;   /* buttonThrottleUp=8 */
    return JOYERR_NOERROR;
}

/* [Control] joystickActive: on with the pad. */
static UINT WINAPI f3_GetPrivateProfileIntA(LPCSTR sec, LPCSTR key, INT def, LPCSTR file) {
    present_pad p;
    if (key && !_stricmp(key, "joystickActive") && pad_now(&p)) return 1;
    return GetPrivateProfileIntA(sec, key, def, file);
}

void pad_redirect(void) {
    g_t0 = GetTickCount();
    native32_redirect("joyGetNumDevs", (void*)f3_joyGetNumDevs);
    native32_redirect("joyGetDevCapsA", (void*)f3_joyGetDevCapsA);
    native32_redirect("joyGetPos", (void*)f3_joyGetPos);
    native32_redirect("GetPrivateProfileIntA", (void*)f3_GetPrivateProfileIntA);
}

/* The keys: posted to the game's window on a change, as the keyboard's are. */
static void key(HWND w, WORD vk, int down) {
    LPARAM lp = 1 | ((LPARAM)MapVirtualKeyA(vk, 0) << 16);
    PostMessageA(w, down ? WM_KEYDOWN : WM_KEYUP, vk, down ? lp : lp | 0xC0000000);
}

void pad_poll(void) {
    static int was[4];
    static HWND w;
    present_pad p;
    int now[4];
    if (!w && !(w = (HWND)present_window())) return;
    pad_now(&p);
    now[0] = p.rx < -0.5f, now[1] = p.rx > 0.5f;
    now[2] = !!(p.buttons & PRESENT_PAD_Y), now[3] = !!(p.buttons & PRESENT_PAD_START);
    static const WORD vk[4] = { VK_HOME, VK_PRIOR, VK_RETURN, VK_ESCAPE };   /* rollLeftKey=71, rollRightKey=73 */
    for (int i = 0; i < 4; i++)
        if (now[i] != was[i]) key(w, vk[i], now[i]), was[i] = now[i];
}
