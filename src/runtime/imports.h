/*
 * Fury3 Recompilation - import bridge helpers.
 *
 * Shims run inside the recomp register/stack model. When the lifted code calls
 * an import, RECOMP_ICALL has already pushed a dummy return address, so the
 * stack from ESP looks like: [ret][arg0][arg1]... Each arg is one 32-bit slot.
 *
 *   ARG(n)     read argument n (0-based)
 *   ARGP(n,T)  read argument n as a host pointer of type T* (maps VA->host)
 *   RET(v)     set the return value (EAX)
 *   STDRET(k)  stdcall epilogue: pop the dummy ret addr + k argument slots
 */
#ifndef FURY3_IMPORTS_H
#define FURY3_IMPORTS_H

#include "recomp_types.h"

#define ARG(n)      MEM32(g_esp + 4 + (n)*4)
#define ARGP(n, T)  ((T*)(void*)(uintptr_t)ADDR(ARG(n)))
#define RET(v)      do { g_eax = (uint32_t)(v); } while (0)
#define STDRET(k)   do { g_esp += 4 + (uint32_t)(k)*4; } while (0)

/* Log an unimplemented import once, by name. */
#define IMPORT_STUB(nm) do { \
    static int _w = 0; \
    if (!_w) { fprintf(stderr, "[import-stub] %s\n", (nm)); _w = 1; } \
} while (0)

/* Simulated-memory allocators (recomp_runtime.c). Return VAs. */
uint32_t shim_alloc(uint32_t n);
uint32_t shim_alloc_aligned(uint32_t n, uint32_t align);
uint32_t shim_strdup(const char* s);
uint32_t host_millis(void);

/* Generated bridge tables (imports_gen.c). */
extern const recomp_dispatch_entry_t fury3_import_bridges[];
extern const uint32_t fury3_import_bridge_count;
extern const uint32_t fury3_iat_slots[];
extern const uint32_t fury3_iat_slot_count;

#endif /* FURY3_IMPORTS_H */
