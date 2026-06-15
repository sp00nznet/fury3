/* SDL2 + Dear ImGui presentation/input frontend for Fury3 (FURY3_SDL build).
 *
 * #included into recomp_runtime.c so it shares the framebuffer/window statics
 * (g_dib_buf, g_pal, g_dib_w/h, g_quit, MEM8, RGBQUAD). Replaces the GDI present
 * (host_blit) and the real-Win32 input pump with: SDL window + streaming texture
 * of the game's 8bpp framebuffer, the imgui menu overlay on top, and SDL keyboard
 * /controller translated into the game's input. The game keeps its own input
 * model — we feed it synthetic Win32 key messages (host_peek_game_msg) and a
 * synthetic joystick (host_joy_getpos reads the SDL game controller).
 */
#define SDL_MAIN_HANDLED   /* we keep our own main(); don't let SDL remap it */
#include <SDL.h>
#include "menu_overlay.h"

static SDL_Window     *s_win = NULL;
static SDL_Renderer   *s_ren = NULL;
static SDL_Texture    *s_tex = NULL;
static SDL_GameController *s_pad = NULL;
static uint32_t        s_rgba[1024 * 768];   /* RGBA scratch for the framebuffer */
static int             s_sdl_ready = 0;

/* Synthetic Win32 key message queue: SDL key events -> {WM_KEYDOWN/UP, VK} the
 * game's WndProc + PeekMessage path consume. */
typedef struct { uint32_t msg, vk; } SynKey;
static SynKey s_synq[256]; static int s_synq_head = 0, s_synq_tail = 0;
static void synq_push(uint32_t msg, uint32_t vk) {
    int nt = (s_synq_tail + 1) & 255;
    if (nt == s_synq_head) return;            /* full -> drop */
    s_synq[s_synq_tail].msg = msg; s_synq[s_synq_tail].vk = vk; s_synq_tail = nt;
}
static int synq_get(uint32_t *msg, uint32_t *vk, int remove) {
    if (s_synq_head == s_synq_tail) return 0;
    *msg = s_synq[s_synq_head].msg; *vk = s_synq[s_synq_head].vk;
    if (remove) s_synq_head = (s_synq_head + 1) & 255;
    return 1;
}

/* SDL keycode -> Win32 virtual-key (the codes Fury3's WndProc reads). */
static uint32_t sdl_to_vk(SDL_Keycode k) {
    switch (k) {
        case SDLK_UP: return VK_UP;       case SDLK_DOWN: return VK_DOWN;
        case SDLK_LEFT: return VK_LEFT;   case SDLK_RIGHT: return VK_RIGHT;
        case SDLK_LCTRL: case SDLK_RCTRL: return VK_CONTROL;
        case SDLK_LSHIFT: case SDLK_RSHIFT: return VK_SHIFT;
        case SDLK_LALT: case SDLK_RALT: return VK_MENU;
        case SDLK_SPACE: return VK_SPACE; case SDLK_RETURN: return VK_RETURN;
        case SDLK_ESCAPE: return VK_ESCAPE; case SDLK_TAB: return VK_TAB;
        case SDLK_BACKSPACE: return VK_BACK;
        case SDLK_COMMA: return VK_OEM_COMMA; case SDLK_PERIOD: return VK_OEM_PERIOD;
        case SDLK_F1: return VK_F1; case SDLK_F2: return VK_F2; case SDLK_F3: return VK_F3;
        case SDLK_F4: return VK_F4; case SDLK_F5: return VK_F5; case SDLK_F6: return VK_F6;
        default:
            if (k >= SDLK_a && k <= SDLK_z) return (uint32_t)('A' + (k - SDLK_a));
            if (k >= SDLK_0 && k <= SDLK_9) return (uint32_t)('0' + (k - SDLK_0));
            return 0;
    }
}

static void host_sdl_init(const char *title) {
    if (s_sdl_ready) return;     /* the game may create its window more than once */
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
        fprintf(stderr, "[sdl] SDL_Init failed: %s\n", SDL_GetError()); return;
    }
    int scale = 3;
    int mbar = 20;   /* approx menu-bar height reserve */
    s_win = SDL_CreateWindow(title[0] ? title : "Fury3 (recompiled)",
                             SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             g_dib_w * scale, g_dib_h * scale + mbar,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!s_win) { fprintf(stderr, "[sdl] CreateWindow failed: %s\n", SDL_GetError()); return; }
    s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!s_ren) s_ren = SDL_CreateRenderer(s_win, -1, 0);
    if (!s_ren) { fprintf(stderr, "[sdl] CreateRenderer failed: %s\n", SDL_GetError()); return; }
    s_tex = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                              g_dib_w, g_dib_h);
    SDL_SetTextureScaleMode(s_tex, SDL_ScaleModeLinear);
    menu_overlay_init(s_win, s_ren);
    if (getenv("FURY3_MENU_OPEN")) {     /* start with the menu open (for screenshots) */
        SDL_Event ev; memset(&ev, 0, sizeof(ev));
        ev.type = SDL_KEYDOWN; ev.key.keysym.sym = SDLK_F1;
        ev.key.keysym.scancode = SDL_SCANCODE_F1;
        menu_overlay_process_event(&ev);
    }
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i)) { s_pad = SDL_GameControllerOpen(i); break; }
    s_sdl_ready = 1;
    fprintf(stderr, "[sdl] window %dx%d (scale %d)%s\n", g_dib_w, g_dib_h, scale,
            s_pad ? ", game controller connected" : "");
}

/* Drain SDL events: menu first, then translate game input. Called each frame from
 * the pump. */
static void host_sdl_pump(void) {
    if (!s_sdl_ready) return;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (menu_overlay_process_event(&e)) continue;     /* menu consumed it */
        switch (e.type) {
            case SDL_QUIT: g_quit = 1; break;
            case SDL_CONTROLLERDEVICEADDED:
                if (!s_pad && SDL_IsGameController(e.cdevice.which))
                    s_pad = SDL_GameControllerOpen(e.cdevice.which);
                break;
            case SDL_KEYDOWN:
            case SDL_KEYUP:
                if (!menu_overlay_is_active() && !e.key.repeat) {
                    uint32_t vk = sdl_to_vk(e.key.keysym.sym);
                    if (vk) synq_push(e.type == SDL_KEYDOWN ? 0x0100u /*WM_KEYDOWN*/
                                                            : 0x0101u /*WM_KEYUP*/, vk);
                }
                break;
        }
    }
    /* File-menu one-shots. New Game = synthesize F2 (the game's New-Game key). */
    if (menu_overlay_take_new_game()) { synq_push(0x0100u, VK_F2); synq_push(0x0101u, VK_F2); }
    if (menu_overlay_take_save_state())
        fprintf(stderr, "[sdl] Save State requested -- not yet wired (recomp save states "
                        "need a re-entrant snapshot of sim memory + CPU/FPU state).\n");
    if (menu_overlay_take_load_state())
        fprintf(stderr, "[sdl] Load State requested -- not yet wired.\n");
}

/* Apply video settings the menu may have changed. */
static void host_sdl_apply_settings(void) {
    static int last_scale = 0, last_filter = -1, last_fs = -1;
    int scale = menu_overlay_get_scale();
    if (scale != last_scale) { last_scale = scale;
        int mh = menu_overlay_get_menubar_height();
        SDL_SetWindowSize(s_win, g_dib_w * scale, g_dib_h * scale + (mh ? mh : 20)); }
    int filter = menu_overlay_get_filter();
    if (filter != last_filter) { last_filter = filter;
        SDL_SetTextureScaleMode(s_tex, filter ? SDL_ScaleModeLinear : SDL_ScaleModeNearest); }
    int fs = menu_overlay_get_fullscreen();
    if (fs != last_fs) { last_fs = fs;
        SDL_SetWindowFullscreen(s_win, fs ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0); }
}

/* Present the chosen game framebuffer (sim VA `buf`, 8bpp) + the menu overlay. */
static void host_sdl_present(uint32_t buf) {
    if (!s_sdl_ready) return;
    host_sdl_apply_settings();
    int n = g_dib_w * g_dib_h;
    if (n > (int)(sizeof(s_rgba)/4)) n = (int)(sizeof(s_rgba)/4);
    for (int i = 0; i < n; i++) {
        RGBQUAD c = g_pal[MEM8(buf + i)];
        s_rgba[i] = 0xFF000000u | ((uint32_t)c.rgbRed << 16) | ((uint32_t)c.rgbGreen << 8) | c.rgbBlue;
    }
    SDL_UpdateTexture(s_tex, NULL, s_rgba, g_dib_w * 4);
    SDL_SetRenderDrawColor(s_ren, 18, 18, 22, 255);
    SDL_RenderClear(s_ren);
    int ow, oh; SDL_GetRendererOutputSize(s_ren, &ow, &oh);
    int mh = menu_overlay_get_menubar_height();
    SDL_Rect dst = { 0, mh, ow, oh - mh };
    SDL_RenderCopy(s_ren, s_tex, NULL, &dst);
    /* FURY3_MENU_AT=<ms>: pop the menu open at a chosen time (so we can screenshot
     * it over live gameplay, after the game has reached flight with the menu shut). */
    if (getenv("FURY3_MENU_AT")) {
        static int opened = 0;
        if (!opened && host_millis() > (uint32_t)atoi(getenv("FURY3_MENU_AT"))) {
            opened = 1; SDL_Event ev; memset(&ev, 0, sizeof(ev));
            ev.type = SDL_KEYDOWN; ev.key.keysym.sym = SDLK_F1; ev.key.keysym.scancode = SDL_SCANCODE_F1;
            menu_overlay_process_event(&ev);
        }
    }
    menu_overlay_render();
    /* FURY3_SDL_SHOT=<ms>: save one screenshot of the composited frame (game+menu). */
    if (getenv("FURY3_SDL_SHOT")) {
        static int shot = 0;
        if (!shot && host_millis() > (uint32_t)atoi(getenv("FURY3_SDL_SHOT"))) {
            shot = 1; int w, h; SDL_GetRendererOutputSize(s_ren, &w, &h);
            SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
            if (s && SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch) == 0)
                SDL_SaveBMP(s, "build/frames/sdl_shot.bmp");
            if (s) SDL_FreeSurface(s);
            fprintf(stderr, "[sdl] saved screenshot\n");
        }
    }
    SDL_RenderPresent(s_ren);
}
