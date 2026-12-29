// Host side of run_e2e.py: maps the guest image where the generated code expects it, applies base-relative
// relocations (RELA and RELR), and calls recompiled functions. Only what the test needs: no kernel, no services.
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

#include "cpu.h"

#define BASE 0x7000000000ull
#define STACK_TOP (BASE + 0x10000000ull)
#define STACK_SIZE 0x100000ull

extern const uint64_t guest_fn_addrs[], guest_fn_count;
extern const GuestFn guest_fn_ptrs[];
volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t b, uint64_t c) { (void)a, (void)b, (void)c; }

static GuestFn find(uint64_t a) {
    uint64_t lo = 0, hi = guest_fn_count;
    while (lo < hi) { uint64_t m = (lo + hi) / 2; if (guest_fn_addrs[m] < a) lo = m + 1; else hi = m; }
    return lo < guest_fn_count && guest_fn_addrs[lo] == a ? guest_fn_ptrs[lo] : NULL;
}
static __thread struct { uint64_t a; GuestFn f; } cache[4096];
void rt_dispatch(Cpu *c) {
    unsigned h = (unsigned)((c->pc >> 4) ^ (c->pc >> 14)) & 4095;
    if (cache[h].a != c->pc) {
        GuestFn f = find(c->pc);
        if (!f) { printf("no function at %llx\n", (unsigned long long)c->pc); exit(3); }
        cache[h].a = c->pc, cache[h].f = f;
    }
    __attribute__((musttail)) return cache[h].f(c);
}
int rt_hook(Cpu *c, uint64_t s) { (void)c, (void)s; return 0; }
void rt_svc(Cpu *c, uint32_t i, uint64_t pc) { (void)c, (void)pc; printf("svc %u\n", i); exit(4); }
void rt_brk(Cpu *c, uint32_t i, uint64_t pc) { (void)c, (void)i; printf("brk at %llx\n", (unsigned long long)pc); exit(5); }
void rt_udf(Cpu *c, uint64_t pc) { (void)c; printf("undefined at %llx\n", (unsigned long long)pc); exit(6); }
uint64_t rt_ticks(void) { return 0; }

// harness <image.bin> <relocs.bin> then lines "<fn hex> <seed> <n>" on stdin
int main(int argc, char **argv) {
    if (argc < 3) return 1;
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    const int fl = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE;
    if (mmap((void *)BASE, size, PROT_READ | PROT_WRITE, fl, -1, 0) != (void *)BASE ||
        mmap((void *)(STACK_TOP - STACK_SIZE), STACK_SIZE, PROT_READ | PROT_WRITE, fl, -1, 0) == MAP_FAILED ||
        fread((void *)BASE, 1, size, f) != (size_t)size) { perror("image"); return 1; }
    fclose(f);
    f = fopen(argv[2], "rb");  // pairs: offset, value relative to the base
    for (uint64_t r[2]; fread(r, 16, 1, f) == 1;) *(uint64_t *)(BASE + r[0]) = BASE + r[1];
    fclose(f);
    static Cpu c;
    unsigned long long fn, seed, n;
    while (scanf("%llx %llu %llu", &fn, &seed, &n) == 3) {
        memset(&c, 0, sizeof c);
        c.sp = STACK_TOP - 256;
        c.x[0] = seed, c.x[1] = n, c.pc = BASE + fn;
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        rt_dispatch(&c);
        clock_gettime(CLOCK_MONOTONIC, &b);
        printf("%llx %.6f\n", (unsigned long long)c.x[0], (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9);
    }
    return 0;
}
