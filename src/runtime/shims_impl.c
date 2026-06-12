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
