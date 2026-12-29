// The table recompiler/generate.py writes (modules.c): which modules the code was made from, and where they must be loaded.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "cpu.h"

typedef struct RtModule {
    const char *name;
    const char *build_id;       // hexadecimal; a different file must not run with this code
    uint64_t base, size;        // guest addresses are host addresses
    uint64_t fn_count;
    const uint64_t *fn_addrs;   // sorted
    const GuestFn *fn_ptrs;
} RtModule;

extern const RtModule rt_modules[];
extern const uint64_t rt_module_count;
#ifdef __cplusplus
}
#endif
