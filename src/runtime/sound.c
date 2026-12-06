/*
 * sound.c - the game's own sound, and --wav FILE: a copy of every buffer the
 * game hands waveOut, as a WAV, so a muted test run (PCRECOMP_MUTE=1) still
 * proves there was sound. Fury3 mixes its effects and music itself, on a
 * thread of its own (11025 Hz by its .ini), and streams the mix through
 * waveOutWrite; the calls go to Windows unchanged, the tap only reads them.
 */
#include "fury3.h"
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>

#include "native32.h"

static FILE* g_wav;
static WAVEFORMATEX g_fmt;
static DWORD g_data, g_said;
static HWAVEOUT g_out;
static CRITICAL_SECTION g_lock;

static void wav_header(void) {
    DWORD fsize = 16, riff = 4 + 8 + fsize + 8 + g_data;
    fseek(g_wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, g_wav), fwrite(&riff, 4, 1, g_wav), fwrite("WAVEfmt ", 1, 8, g_wav);
    fwrite(&fsize, 4, 1, g_wav), fwrite(&g_fmt, 16, 1, g_wav);
    fwrite("data", 1, 4, g_wav), fwrite(&g_data, 4, 1, g_wav);
    fseek(g_wav, 0, SEEK_END);
}

static MMRESULT WINAPI f3_waveOutOpen(LPHWAVEOUT h, UINT dev, LPCWAVEFORMATEX f, DWORD_PTR cb, DWORD_PTR inst, DWORD fl) {
    MMRESULT r = waveOutOpen(h, dev, f, cb, inst, fl);
    if (f) printf("[snd] waveOutOpen %u Hz, %u-bit, %u channel(s), flags %lX -> %u\n",
                  (unsigned)f->nSamplesPerSec, f->wBitsPerSample, f->nChannels, (unsigned long)fl, r);
    if (!r && f && h && !(fl & WAVE_FORMAT_QUERY)) {
        EnterCriticalSection(&g_lock);
        g_out = *h;
        memcpy(&g_fmt, f, 16);
        g_fmt.cbSize = 0;
        LeaveCriticalSection(&g_lock);
    }
    return r;
}

static MMRESULT WINAPI f3_waveOutWrite(HWAVEOUT h, LPWAVEHDR hdr, UINT n) {
    if (g_wav && h == g_out && hdr && hdr->lpData) {
        EnterCriticalSection(&g_lock);
        if (!g_data) wav_header();
        fwrite(hdr->lpData, 1, hdr->dwBufferLength, g_wav);
        g_data += hdr->dwBufferLength;
        if (g_data - g_said >= g_fmt.nAvgBytesPerSec) wav_header(), g_said = g_data;   /* readable mid-run */
        LeaveCriticalSection(&g_lock);
    }
    return waveOutWrite(h, hdr, n);
}

void sound_redirect(void) {
    InitializeCriticalSection(&g_lock);
    native32_redirect("waveOutOpen", (void*)f3_waveOutOpen);
    native32_redirect("waveOutWrite", (void*)f3_waveOutWrite);
}

void sound_tap(const char* path) {
    if (!(g_wav = fopen(path, "wb"))) fprintf(stderr, "cannot write %s\n", path);
}

void sound_close(void) {
    if (!g_wav) return;
    EnterCriticalSection(&g_lock);
    if (g_data) wav_header();
    fclose(g_wav);
    g_wav = NULL;
    printf("[snd] tap: %lu bytes, %.1f s\n", g_data, g_fmt.nAvgBytesPerSec ? (double)g_data / g_fmt.nAvgBytesPerSec : 0.0);
    LeaveCriticalSection(&g_lock);
}
