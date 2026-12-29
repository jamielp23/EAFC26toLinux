// Guest test program in two modules, shaped like the target: a main program without frame descriptions that calls into, and is
// called back from, a renderer in a module of its own. Built for the Switch's CPU; our own code. See run_modules.py.
#include <stddef.h>
#include <stdint.h>
typedef uint64_t u64;
#define EXPORT __attribute__((visibility("default"), noinline))
#define KEEP __attribute__((noinline))

static u64 mix(u64 h, u64 v) { h ^= v; h *= 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }

// from the renderer: functions, and variables that hold functions (as the NVN header has them)
extern u64 rend_submit(const u64 *list, u64 n, u64 (*done)(u64));
extern u64 (*rend_proc_scale)(u64, u64), (*rend_proc_shift)(u64, u64);
extern const u64 rend_constants[4];
// from the host, and from nowhere
extern u64 host_mix(u64, u64);
extern u64 nobody_has_this(u64) __attribute__((weak));

EXPORT u64 main_note(u64 v) { return mix(v, 0xABCD); }           // imported by the renderer
KEEP static u64 on_done(u64 v) { return mix(v, 0x1111) + 1; }    // only its address leaves this module

EXPORT u64 t_cross(u64 seed, u64 n) {
    u64 list[16], h = seed;
    for (u64 i = 0; i < n; i++) {
        for (int k = 0; k < 16; k++) list[k] = h = mix(h, i + k);
        h ^= rend_submit(list, 1 + (h & 15), on_done);
        h = rend_proc_scale(h, rend_constants[i & 3]) ^ rend_proc_shift(h, i & 31);
        h += host_mix(h, i);
        if (nobody_has_this) h = nobody_has_this(h);
    }
    return h;
}

// functions known only through pointers in data, all of them packed relocations
#define F(n) KEEP static u64 op##n(u64 v) { return mix(v, n * 0x10001) ^ (v >> (n + 3)); }
F(0) F(1) F(2) F(3) F(4) F(5) F(6) F(7)
struct Node { u64 (*op)(u64); const struct Node *next; u64 weight; };
#define N(i, j) {op##i, &nodes[j], i * 77}
static const struct Node nodes[8] = {N(0, 3), N(1, 0), N(2, 5), N(3, 6), N(4, 1), N(5, 7), N(6, 4), N(7, 2)};
EXPORT u64 t_pointers(u64 seed, u64 n) {
    const struct Node *p = &nodes[seed & 7];
    u64 h = seed;
    for (u64 i = 0; i < n; i++, p = h & 64 ? p->next : p->next->next) h = p->op(h) + p->weight;
    return h;
}

// 128-bit compare and swap: LDXP / STXP
static unsigned __int128 pair __attribute__((aligned(16)));
static u64 half __attribute__((aligned(8)));
EXPORT u64 t_pair(u64 seed, u64 n) {
    u64 h = seed;
    __atomic_store_n((u64 *)&pair, seed, __ATOMIC_RELAXED), __atomic_store_n((u64 *)&pair + 1, ~seed, __ATOMIC_RELAXED);
    for (u64 i = 0; i < n; i++) {
        unsigned __int128 old = pair, seen;
        if (i % 5 == 4) old ^= 1;  // a stale guess must fail
        seen = __sync_val_compare_and_swap(&pair, old, (unsigned __int128)mix(h, i) << 64 | (u64)(old + i));
        h = mix(h, (u64)seen ^ (u64)(seen >> 64)) + (seen == old);
        uint32_t a, b, st;
        __asm__ volatile("1: ldaxp %w0, %w1, [%3]\n add %w0, %w0, %w1\n eor %w1, %w1, #0xff00\n stlxp %w2, %w0, %w1, [%3]\n cbnz %w2, 1b"
                         : "=&r"(a), "=&r"(b), "=&r"(st) : "r"(&half) : "memory");
        h += a ^ (u64)b << 20;
    }
    return h ^ (u64)pair ^ (u64)(pair >> 64) ^ half;
}

// interpreter with a table of 64-bit label addresses
EXPORT u64 t_threaded(u64 seed, u64 n) {
    static const void *const go[] = {&&add, &&eor, &&rot, &&mul, &&sub, &&add2, &&swap, &&stop};
    u64 a = seed, b = n;
next:
    if (!n--) return a ^ b;
    goto *go[(a ^ n) & 7];
add:  a += b; goto next;
eor:  a ^= b << 5; goto next;
rot:  a = a << 11 | a >> 53; goto next;
mul:  a = a * 0x5851F42D4C957F2Dull + 1; goto next;
sub:  b -= a; goto next;
add2: b += a >> 7; goto next;
swap: { u64 t = a; a = b; b = t + 1; } goto next;
stop: a = mix(a, b); goto next;
}

// assembly that returns without RET
__asm__(".text\n.p2align 2\nodd_leaf: add x0, x0, x1\n br x30\n"
        "odd_outer: mov x4, x30\n bl odd_leaf\n eor x0, x0, x1, lsl #3\n br x4\n");
__attribute__((visibility("hidden"))) extern u64 odd_outer(u64, u64) __asm__("odd_outer");
EXPORT u64 t_odd_return(u64 seed, u64 n) { return mix(odd_outer(seed, n), odd_outer(n, seed)); }

// a jump whose target is calculated, without a table: only the jump-to-anywhere fallback can translate it
__asm__(".text\n.p2align 2\nodd_jump: adr x9, 1f\n and x10, x0, #3\n add x9, x9, x10, lsl #3\n br x9\n"
        "1: add x0, x0, x1\n b 2f\n eor x0, x0, x1\n b 2f\n mul x0, x0, x1\n b 2f\n sub x0, x1, x0\n nop\n2: ret\n");
__attribute__((visibility("hidden"))) extern u64 odd_jump(u64, u64) __asm__("odd_jump");
EXPORT u64 t_odd_jump(u64 seed, u64 n) {
    u64 h = seed;
    for (u64 i = 0; i < n; i++) h = mix(odd_jump(h, i + 3), i);
    return h;
}

u64 started __attribute__((visibility("default")));
__attribute__((constructor)) static void init(void) { started = mix(rend_constants[1], 5); }
EXPORT u64 t_started(u64 seed, u64 n) { return mix(started, seed + n); }
