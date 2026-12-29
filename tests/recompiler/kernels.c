// Guest test program for run_e2e.py: built for the Switch's CPU, recompiled, run natively and compared with the
// original running on an emulated Cortex-A57. Freestanding, our own code. Each kernel returns a digest of its work
// and stands for something a sports game's main module does a lot of.
#include <stddef.h>
#include <stdint.h>

#define EXPORT __attribute__((visibility("default"), noinline))
typedef uint64_t u64;
typedef uint32_t u32;

void *memcpy(void *d, const void *s, size_t n) { char *a = d; const char *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, size_t n) { char *a = d; while (n--) *a++ = (char)c; return d; }

static u64 mix(u64 h, u64 v) { h ^= v; h *= 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }
static u64 bits_f(float f) { u32 u; __builtin_memcpy(&u, &f, 4); return u; }
static u64 bits_d(double d) { u64 u; __builtin_memcpy(&u, &d, 8); return u; }

// integer / bitfield / carry work
EXPORT u64 k_integer(u64 seed, u64 n) {
    u64 h = seed;
    for (u64 i = 0; i < n; i++) {
        unsigned __int128 p = (unsigned __int128)(h | 1) * (i + 0x1234567);
        h = mix(h, (u64)p + (u64)(p >> 64));
        h += __builtin_clzll(h | 1) + __builtin_ctzll(h | 256) + (h >> 13 & 0x3FF);
        h ^= (u64)((int64_t)h / (int64_t)(i + 3));
    }
    return h;
}

// a dense switch (jump table): state machines, script interpreters
EXPORT u64 k_switch(u64 seed, u64 n) {
    u64 a = seed, b = 1;
    for (u64 i = 0; i < n; i++) {
        switch ((a ^ i) % 23) {
        case 0: a += b; break;
        case 1: a ^= b << 3; break;
        case 2: b = a * 5; break;
        case 3: a = mix(a, i); break;
        case 4: b -= a; break;
        case 5: a = (a << 7) | (a >> 57); break;
        case 6: b ^= 0xFF00FF; break;
        case 7: a -= 77; break;
        case 8: b = mix(b, a); break;
        case 9: a |= 1; break;
        case 10: b = ~b; break;
        case 11: a = a * 9 + b; break;
        case 12: b >>= 1; break;
        case 13: a ^= a >> 11; break;
        case 14: b += i * i; break;
        case 15: a -= b ^ i; break;
        case 16: b = (b << 9) | (b >> 55); break;
        case 17: a = __builtin_bswap64(a); break;
        case 18: b |= a >> 40; break;
        case 19: a += b * b; break;
        default: a += 3; b++; break;
        }
    }
    return mix(a, b);
}

// virtual calls through relocated tables
typedef struct Obj { const struct Vt *vt; u64 v; } Obj;
typedef struct Vt { u64 (*tick)(Obj *, u64); void (*poke)(Obj *); } Vt;
static u64 t0(Obj *o, u64 x) { return o->v += x; }
static u64 t1(Obj *o, u64 x) { return o->v ^= x * 3; }
static u64 t2(Obj *o, u64 x) { return o->v = mix(o->v, x); }
static void p0(Obj *o) { o->v++; }
static void p1(Obj *o) { o->v = ~o->v; }
static const Vt vts[4] = {{t0, p0}, {t1, p1}, {t2, p0}, {t0, p1}};
EXPORT u64 k_virtual(u64 seed, u64 n) {
    Obj o[8];
    for (int i = 0; i < 8; i++) o[i] = (Obj){&vts[(seed + i) & 3], seed * i};
    u64 h = 0;
    for (u64 i = 0; i < n; i++) {
        Obj *p = &o[i & 7];
        h += p->vt->tick(p, i);
        if (!(i & 15)) p->vt->poke(p);
    }
    return h;
}

// matrix palette skinning (NEON)
EXPORT u64 k_skinning(u64 seed, u64 n) {
    float m[4][16], v[64][4], out[64][4];
    for (int i = 0; i < 64; i++) ((float *)m)[i] = (float)((seed + i * 37) % 101) * 0.01f - 0.5f;
    for (int i = 0; i < 256; i++) ((float *)v)[i] = (float)(i % 17) * 0.25f - 2.0f;
    for (u64 r = 0; r < n; r++) {
        for (int i = 0; i < 64; i++) {
            const float *a = m[i & 3], *b = m[(i + 1) & 3];
            float w = (float)(i & 7) * 0.125f;
            for (int c = 0; c < 4; c++) {
                float s = 0;
                for (int k = 0; k < 4; k++) s += (a[k * 4 + c] * (1 - w) + b[k * 4 + c] * w) * v[i][k];
                out[i][c] = s;
            }
        }
        for (int i = 0; i < 64; i++) for (int c = 0; c < 4; c++) v[i][c] = v[i][c] * 0.5f + out[i][c] * 0.25f;
    }
    u64 h = 0;
    for (int i = 0; i < 256; i++) h = mix(h, bits_f(((float *)v)[i]));
    return h;
}

// ball physics: drag, spin, bounce (scalar doubles, fused multiply-add, square roots, conversions)
EXPORT u64 k_physics(u64 seed, u64 n) {
    double p[3] = {0, 1, 0}, v[3] = {20.0 + (double)(seed % 7), 12, 3}, w = 9.5;
    u64 bounces = 0;
    for (u64 i = 0; i < n; i++) {
        double sp = __builtin_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        double k = -0.0046 * sp;
        v[0] += (k * v[0] + 0.001 * w * v[2]) * (1.0 / 240);
        v[1] += (k * v[1] - 9.81) * (1.0 / 240);
        v[2] += (k * v[2] - 0.001 * w * v[0]) * (1.0 / 240);
        for (int c = 0; c < 3; c++) p[c] += v[c] * (1.0 / 240);
        if (p[1] < 0.11) { p[1] = 0.22 - p[1]; v[1] = -v[1] * 0.6 + 3.0; w *= 0.9; bounces++; }
        if (p[0] > 1000 || p[0] < -1000) p[0] = (double)(int32_t)p[0] * 0.001;
    }
    return mix(mix(mix(bits_d(p[0]), bits_d(p[1])), bits_d(v[2])), bounces);
}

// recursion with a comparison callback
static int cmp(const void *a, const void *b) { u32 x = *(const u32 *)a, y = *(const u32 *)b; return x < y ? -1 : x > y; }
static void qs(u32 *a, long lo, long hi, int (*f)(const void *, const void *)) {
    while (lo < hi) {
        u32 p = a[(lo + hi) >> 1];
        long i = lo, j = hi;
        while (i <= j) {
            while (f(&a[i], &p) < 0) i++;
            while (f(&a[j], &p) > 0) j--;
            if (i <= j) { u32 t = a[i]; a[i++] = a[j]; a[j--] = t; }
        }
        if (j - lo < hi - i) { qs(a, lo, j, f); lo = i; } else { qs(a, i, hi, f); hi = j; }
    }
}
static u32 pool[4096];
EXPORT u64 k_sort(u64 seed, u64 n) {
    u64 h = seed;
    for (u64 r = 0; r < n; r++) {
        for (int i = 0; i < 4096; i++) { h = mix(h, i); pool[i] = (u32)h; }
        qs(pool, 0, 4095, cmp);
        for (int i = 0; i < 4096; i += 63) h = mix(h, pool[i]);
    }
    return h;
}

// job-queue style atomics (exclusive loads and stores)
static u64 counter;
static u32 lock;
EXPORT u64 k_atomics(u64 seed, u64 n) {
    __atomic_store_n(&counter, seed, __ATOMIC_RELEASE);
    for (u64 i = 0; i < n; i++) {
        while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {}
        u64 c = __atomic_load_n(&counter, __ATOMIC_RELAXED);
        __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
        __atomic_fetch_add(&counter, i ^ (c & 7), __ATOMIC_ACQ_REL);
        __atomic_compare_exchange_n(&counter, &c, i, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&counter, __ATOMIC_ACQUIRE);
}
