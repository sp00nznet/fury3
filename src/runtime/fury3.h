/* fury3.h - what host.c, pad.c and sound.c share. */
#pragma once
#include <windows.h>

extern int g_classic;
extern volatile LONG g_frames;

/* pad.c: the Xbox pad as the game's joystick (WINMM joy*), and a few keys */
extern int g_pad_on;
int pad_arg(int argc, char** argv, int* i);   /* --no-pad, --fake-pad ... */
void pad_redirect(void);
void pad_poll(void);                          /* at the game's message pump */

/* sound.c: --wav FILE, what the game writes to waveOut */
void sound_redirect(void);
void sound_tap(const char* path);
void sound_close(void);
