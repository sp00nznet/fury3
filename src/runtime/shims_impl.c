/*
 * Fury3 Recompilation - hand-written import shims.
 *
 * These replace the auto-generated stubs for imports that the MSVC CRT startup
 * and early game init actually depend on (command line, environment, std
 * handles, the heap). Each runs in the recomp stack model: read args with
 * ARG()/ARGP(), return via RET(), and clean the stack with STDRET(argc).
 *
 * Names listed in gen_imports.py's MANUAL set resolve here (the generator emits
 * an extern decl and the bridge table points at these).
 */
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include "imports.h"
#include <string.h>

/* ---- versions / locale ---- */
void imp_GetVersion(void)      { RET(0x00000004u); STDRET(0); }   /* Windows 4.0 */
void imp_GetACP(void)          { RET(1252); STDRET(0); }
void imp_GetOEMCP(void)        { RET(437);  STDRET(0); }
void imp_GetCPInfo(void) {       /* (CodePage, CPINFO* lpCPInfo) */
    uint32_t p = ARG(1);
    MEM32(p + 0) = 1;            /* MaxCharSize = 1 */
    MEM8(p + 4) = 0;            /* DefaultChar[0] */
    RET(1); STDRET(2);
}

/* ---- module / command line / environment ---- */
void imp_GetModuleHandleA(void) { RET(0x00400000u); STDRET(1); } /* hModule = image base */

void imp_GetCommandLineA(void) {
    static uint32_t va = 0;
    if (!va) va = shim_strdup("fury3.exe");
    RET(va); STDRET(0);
}
void imp_GetModuleFileNameA(void) { /* (hModule, lpFilename, nSize) */
    const char* path = "C:\\FURY3\\FURY3.EXE";
    uint32_t buf = ARG(1), n = ARG(2), len = (uint32_t)strlen(path);
    if (len + 1 > n) len = n ? n - 1 : 0;
    for (uint32_t i = 0; i < len; i++) MEM8(buf + i) = (uint8_t)path[i];
    MEM8(buf + len) = 0;
    RET(len); STDRET(3);
}
void imp_GetCurrentDirectoryA(void) { /* (nBufferLength, lpBuffer) */
    const char* d = "C:\\FURY3";
    uint32_t n = ARG(0), buf = ARG(1), len = (uint32_t)strlen(d);
    if (buf && len + 1 <= n) { for (uint32_t i=0;i<=len;i++) MEM8(buf+i)=(uint8_t)d[i]; }
    RET(len); STDRET(2);
}
void imp_GetEnvironmentStrings(void) {
    static uint32_t va = 0;
    if (!va) { va = shim_alloc(2); MEM8(va) = 0; MEM8(va + 1) = 0; }  /* "\0\0" */
    RET(va); STDRET(0);
}

/* ---- std handles / file output ---- */
void imp_GetStdHandle(void)  { RET(0xF0000000u | (ARG(0) & 0xFu)); STDRET(1); }
void imp_SetStdHandle(void)  { RET(1); STDRET(2); }
void imp_GetFileType(void)   { RET(2 /*FILE_TYPE_CHAR*/); STDRET(1); }
void imp_WriteFile(void) {     /* (hFile, lpBuffer, nToWrite, lpWritten, lpOverlapped) */
    uint32_t buf = ARG(1), n = ARG(2), pw = ARG(3);
    for (uint32_t i = 0; i < n; i++) fputc(MEM8(buf + i), stdout);
    if (pw) MEM32(pw) = n;
    RET(1); STDRET(5);
}

/* ---- startup info ---- */
void imp_GetStartupInfoA(void) { /* (LPSTARTUPINFOA) - 68 bytes */
    uint32_t p = ARG(0);
    for (int i = 0; i < 68; i += 4) MEM32(p + i) = 0;
    MEM32(p + 0) = 68;          /* cb */
    RET(0); STDRET(1);
}

/* ---- memory ---- */
/* VirtualAlloc returns page-aligned memory; the CRT heap relies on that. */
void imp_VirtualAlloc(void) {  /* (lpAddress, dwSize, flAllocationType, flProtect) */
    uint32_t addr = ARG(0), size = ARG(1);
    RET(addr ? addr : shim_alloc_aligned(size, 0x1000));
    STDRET(4);
}
void imp_VirtualFree(void)   { RET(1); STDRET(3); }
void imp_GlobalAlloc(void)   { /* (uFlags, dwBytes) */ RET(shim_alloc(ARG(1))); STDRET(2); }
void imp_GlobalLock(void)    { RET(ARG(0)); STDRET(1); }
void imp_GlobalFree(void)    { RET(0); STDRET(1); }
void imp_GlobalMemoryStatus(void) { /* (LPMEMORYSTATUS) - 32 bytes */
    uint32_t p = ARG(0);
    for (int i = 0; i < 32; i += 4) MEM32(p + i) = 0;
    MEM32(p + 0)  = 32;            /* dwLength */
    MEM32(p + 4)  = 50;            /* dwMemoryLoad % */
    MEM32(p + 8)  = 0x20000000u;   /* dwTotalPhys = 512 MB */
    MEM32(p + 12) = 0x10000000u;   /* dwAvailPhys = 256 MB */
    RET(0); STDRET(1);
}

/* ============================================================
 * Host-shimmed CRT functions (declared in the generated dispatch, defined here).
 * These replace lifted library code whose internals aren't worth debugging.
 * ============================================================ */

/* _sprintf(char *buf, const char *fmt, ...)  — sub_00450AE7.
 * cdecl/varargs: at entry [esp]=dummy ret, [esp+4]=buf, [esp+8]=fmt, args follow.
 * Reads the format + args from simulated memory, formats each conversion with the
 * host CRT, and writes the result into the simulated dest buffer. Returns length
 * in EAX and pops only the dummy return address (caller cleans the varargs). */
void sub_00450AE7(void) {
    uint32_t buf = MEM32(g_esp + 4);
    uint32_t fmt = MEM32(g_esp + 8);
    uint32_t ap  = g_esp + 12;          /* first vararg */
    uint32_t out = buf;
    char spec[64]; char tmp[1024]; char hoststr[2048];

    for (uint32_t f = fmt; MEM8(f); ) {
        char c = (char)MEM8(f++);
        if (c != '%') { MEM8(out++) = (uint8_t)c; continue; }
        /* copy the whole conversion spec into `spec`, capturing '*' width/prec */
        int si = 0; spec[si++] = '%';
        int star_args = 0; uint32_t starv[2] = {0,0};
        for (;;) {
            char d = (char)MEM8(f++);
            if (si < (int)sizeof(spec) - 2) spec[si++] = d;
            if (d == '*') { starv[star_args < 2 ? star_args : 1] = MEM32(ap); ap += 4; star_args++; continue; }
            if (d == '%' || d == 'c' || d == 's' || d == 'd' || d == 'i' || d == 'u' ||
                d == 'x' || d == 'X' || d == 'o' || d == 'p' || d == 'e' || d == 'E' ||
                d == 'f' || d == 'g' || d == 'G' || d == 0) break;
            /* else: flags/width/precision/length-modifier -> keep scanning */
        }
        spec[si] = 0;
        char conv = spec[si - 1];
        /* strip an 'l'/'h' length modifier the host doesn't need for 32-bit */
        for (int k = 0; spec[k]; k++) if (spec[k] == 'l' || spec[k] == 'h') {
            for (int j = k; spec[j]; j++) spec[j] = spec[j + 1];
            k--;
        }
        if (conv == '%') { MEM8(out++) = '%'; continue; }

        int n = 0;
        if (conv == 's') {
            uint32_t sva = MEM32(ap); ap += 4;
            uint32_t h = 0;
            while (h < sizeof(hoststr) - 1 && MEM8(sva + h)) { hoststr[h] = (char)MEM8(sva + h); h++; }
            hoststr[h] = 0;
            if (star_args == 2) n = snprintf(tmp, sizeof(tmp), spec, starv[0], starv[1], hoststr);
            else if (star_args == 1) n = snprintf(tmp, sizeof(tmp), spec, starv[0], hoststr);
            else n = snprintf(tmp, sizeof(tmp), spec, hoststr);
        } else if (conv == 'c') {
            uint32_t v = MEM32(ap); ap += 4;
            n = snprintf(tmp, sizeof(tmp), spec, (int)(v & 0xFF));
        } else if (conv == 'e' || conv == 'E' || conv == 'f' || conv == 'g' || conv == 'G') {
            /* doubles are 8 bytes on the stack */
            union { uint64_t u; double d; } u; u.u = MEM32(ap) | ((uint64_t)MEM32(ap + 4) << 32); ap += 8;
            n = snprintf(tmp, sizeof(tmp), spec, u.d);
        } else { /* d i u x X o p */
            uint32_t v = MEM32(ap); ap += 4;
            if (star_args == 2) n = snprintf(tmp, sizeof(tmp), spec, starv[0], starv[1], v);
            else if (star_args == 1) n = snprintf(tmp, sizeof(tmp), spec, starv[0], v);
            else n = snprintf(tmp, sizeof(tmp), spec, v);
        }
        for (int k = 0; k < n && k < (int)sizeof(tmp); k++) MEM8(out++) = (uint8_t)tmp[k];
    }
    MEM8(out) = 0;
    RET(out - buf);
    g_esp += 4;          /* pop dummy ret only (cdecl: caller cleans args) */
}

/* ---- diagnostics ---- */
void imp_MessageBoxA(void) {   /* (hWnd, lpText, lpCaption, uType) */
    uint32_t text = ARG(1), cap = ARG(2);
    char t[512], c[128]; uint32_t i;
    for (i = 0; i < sizeof(t) - 1 && MEM8(text + i); i++) t[i] = (char)MEM8(text + i);
    t[i] = 0;
    for (i = 0; i < sizeof(c) - 1 && MEM8(cap + i); i++) c[i] = (char)MEM8(cap + i);
    c[i] = 0;
    fprintf(stderr, "\n=== MessageBox [%s] ===\n%s\n=====================\n", c, t);
    RET(1 /*IDOK*/); STDRET(4);
}

/* ---- timing: must actually advance or the game's wait loops spin forever ---- */
void imp_timeGetTime(void)    { RET(host_millis()); STDRET(0); }
void imp_timeBeginPeriod(void){ RET(0); STDRET(1); }
void imp_timeEndPeriod(void)  { RET(0); STDRET(1); }

/* ---- dynamic loading (no real DLLs; report failure cleanly) ---- */
void imp_LoadLibraryA(void)  { RET(0); STDRET(1); }
void imp_GetProcAddress(void){ RET(0); STDRET(2); }

/* ---- process exit: actually terminate so we don't run into garbage ---- */
void imp_ExitProcess(void) {   /* (uExitCode) */
    uint32_t code = ARG(0);
    fprintf(stderr, "\n[ExitProcess] game called ExitProcess(%u) - terminating\n", code);
    recomp_dump_trace("ExitProcess");
    fflush(stdout); fflush(stderr);
    exit((int)code);
}
