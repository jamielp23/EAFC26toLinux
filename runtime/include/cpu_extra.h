// Instructions that LASRecomp's cpu.h lacks. Same scheme: an exclusive store succeeds if the memory still holds what the
// exclusive load saw.
#pragma once
#include <immintrin.h>

#include "cpu.h"

// (the second half of the value seen, in the spare room of Cpu)
#define EXCL_HI(c) (*(uint64_t *)(void *)&(c)->_pad[0])

static inline void ldxp64(Cpu *c, uint64_t a, uint64_t *lo, uint64_t *hi) {
    // An aligned 16-byte load is atomic on every x86-64 processor with AVX (Intel SDM 3A 9.1.1, AMD APM 2 7.3.2).
    __m128i v = _mm_load_si128((const __m128i *)(uintptr_t)a);
    __asm__ volatile("" ::: "memory");
    c->excl_addr = a;
    c->excl_val = *lo = (uint64_t)_mm_cvtsi128_si64(v);
    EXCL_HI(c) = *hi = (uint64_t)_mm_extract_epi64(v, 1);
}

static inline uint32_t stxp64(Cpu *c, uint64_t a, uint64_t lo, uint64_t hi) {
    if (c->excl_addr != a) return 1;
    c->excl_addr = ~0ull;
    __uint128_t seen = (__uint128_t)EXCL_HI(c) << 64 | c->excl_val, want = (__uint128_t)hi << 64 | lo;
    return !__sync_bool_compare_and_swap((__uint128_t *)(uintptr_t)a, seen, want);
}

static inline void ldxp32(Cpu *c, uint64_t a, uint64_t *lo, uint64_t *hi) {
    uint64_t v = ldx64(c, a);
    *lo = (uint32_t)v, *hi = v >> 32;
}

static inline uint32_t stxp32(Cpu *c, uint64_t a, uint32_t lo, uint32_t hi) {
    return stx64(c, a, (uint64_t)hi << 32 | lo);
}
