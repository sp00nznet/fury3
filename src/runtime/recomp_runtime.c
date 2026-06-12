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
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "recomp_types.h"
#include "imports.h"

/* ---- global register model ---- */
uint32_t g_eax = 0, g_ecx = 0, g_edx = 0, g_esp = 0;
uint32_t g_ebx = 0, g_esi = 0, g_edi = 0;
uint16_t g_seg_cs = 0, g_seg_ds = 0, g_seg_es = 0;
uint16_t g_seg_fs = 0, g_seg_gs = 0, g_seg_ss = 0;
ptrdiff_t g_mem_base = 0;

uint32_t g_icall_trace[ICALL_TRACE_SIZE] = {0};
uint32_t g_icall_trace_idx = 0;
uint32_t g_icall_count = 0;

/* ---- memory layout ---- */
#define FURY3_IMAGE_BASE 0x00400000u
#define FURY3_STACK_BASE 0x00200000u
#define FURY3_STACK_SIZE 0x00100000u  /* 1 MB */

static void* g_image_view = NULL;
static void* g_stack_view = NULL;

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
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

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
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    fprintf(stderr, "\n=== Access Violation at %p ===\n",
            (void*)ep->ExceptionRecord->ExceptionAddress);
    dump_state();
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

int main(int argc, char** argv) {
    printf("=== Fury3 Static Recompilation - runtime ===\n");
    if (argc < 2) {
        printf("usage: %s <path-to-FURY3.EXE> [--run]\n", argv[0]);
        return 2;
    }
    AddVectoredExceptionHandler(1, veh);
    if (!setup(argv[1])) return 1;
    printf("[*] runtime initialized.\n");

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
