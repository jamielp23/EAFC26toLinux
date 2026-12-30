// A stand-in for the game: checks the runtime from the guest's side. Every failed check is printed with its line.
typedef unsigned long long u64;
typedef unsigned u32;
typedef unsigned char u8;
#define EXPORT __attribute__((visibility("default")))
#define DECL(name) extern u64 name(u64, u64, u64, u64, u64, u64, u64 *);
DECL(svc_set_heap) DECL(svc_permission) DECL(svc_map) DECL(svc_unmap) DECL(svc_query) DECL(svc_create_thread) DECL(svc_start_thread)
DECL(svc_exit_thread) DECL(svc_sleep) DECL(svc_signal) DECL(svc_wait) DECL(svc_lock) DECL(svc_unlock) DECL(svc_wait_key) DECL(svc_signal_key)
DECL(svc_connect) DECL(svc_request) DECL(svc_break) DECL(svc_print) DECL(svc_info) DECL(svc_map_physical) DECL(svc_unmap_physical)
DECL(svc_close) DECL(svc_reset) DECL(svc_event) DECL(svc_exit) DECL(svc_request_async) DECL(svc_preemption) DECL(svc_map_shared) DECL(svc_unmap_shared)
extern u64 thread_region(void);
extern void set_tpidr(u64);
extern void __nnmusl_init_dso(u64, u64);
extern volatile int sdk_ready;

static u32 session;
static int checks, failures, started;
__attribute__((constructor)) static void ctor(void) { __nnmusl_init_dso(1, 2); started = sdk_ready; }

static void print(const char *s, u64 v) {
    char b[80];
    int n = 0;
    while (s[n] && n < 60) b[n] = s[n], n++;
    char d[20];
    int k = 0;
    do d[k++] = '0' + v % 10, v /= 10; while (v);
    while (k) b[n++] = d[--k];
    svc_print((u64)b, n, 0, 0, 0, 0, 0);
}
static void check(int ok, int line) {
    __atomic_add_fetch(&checks, 1, __ATOMIC_SEQ_CST);
    if (!ok) __atomic_add_fetch(&failures, 1, __ATOMIC_SEQ_CST), print("FAILED at line ", line);
}
#define CHECK(x) check(!!(x), __LINE__)
#define PAGES 0x200000ull

typedef struct { u64 addr, size; u32 type, attribute, perm, ipc, device, pad; } Info;
static u64 info(u32 what) { u64 o[2]; CHECK(!svc_info(0, what, 0xFFFF8001, 0, 0, 0, o)); return o[0]; }
extern int nnMain_mark;
static Info query(u64 a) { Info i; u64 o[2]; CHECK(!svc_query((u64)&i, 0, a, 0, 0, 0, o)); return i; }

static void memory(void) {
    u64 o[2];
    CHECK(!svc_set_heap(0, 4 * PAGES, 0, 0, 0, 0, o));
    volatile u64 *h = (u64 *)o[0];
    CHECK((u64)h == info(4));
    h[0] = 5, h[4 * PAGES / 8 - 1] = 6;
    CHECK(!svc_set_heap(0, 2 * PAGES, 0, 0, 0, 0, o) && !svc_set_heap(0, 6 * PAGES, 0, 0, 0, 0, o));
    CHECK(h[0] == 5 && h[4 * PAGES / 8 - 1] == 0);  // given back and taken again: zero
    CHECK(svc_set_heap(0, 12345, 0, 0, 0, 0, o) == 0xCA01);
    // ranges in the middle of others
    const u64 alias = info(2), used = info(7);
    CHECK(!svc_map_physical(alias, 16 * PAGES, 0, 0, 0, 0, 0));
    CHECK(info(7) == used + 16 * PAGES);
    volatile u64 *a = (u64 *)alias;
    for (int i = 0; i < 16; i++) a[i * PAGES / 8] = i + 1;
    CHECK(!svc_unmap_physical(alias + 4 * PAGES, 2 * PAGES, 0, 0, 0, 0, 0));
    Info i = query(alias + 4 * PAGES + 123);
    CHECK(i.addr == alias + 4 * PAGES && i.size == 2 * PAGES && i.type == 0 && i.perm == 0);
    i = query(alias + PAGES);
    CHECK(i.addr == alias && i.size == 4 * PAGES && i.type == 5 && i.perm == 3);
    CHECK(!svc_permission(alias + 7 * PAGES, PAGES, 1, 0, 0, 0, 0));
    CHECK(!svc_map_physical(alias, 16 * PAGES, 0, 0, 0, 0, 0));  // fills the hole only
    CHECK(query(alias + 7 * PAGES).perm == 1 && !svc_permission(alias + 7 * PAGES, PAGES, 3, 0, 0, 0, 0));
    CHECK(a[3 * PAGES / 8] == 4 && a[4 * PAGES / 8] == 0 && a[6 * PAGES / 8] == 7);
    CHECK(info(7) == used + 16 * PAGES);
    CHECK(svc_map_physical(alias, 0xF0000000, 0, 0, 0, 0, 0) == 0xD001);  // more than there is
    CHECK(!svc_permission(alias + PAGES, PAGES, 1, 0, 0, 0, 0) && query(alias + PAGES).perm == 1 && query(alias).perm == 3);
    CHECK(a[PAGES / 8] == 2 && !svc_permission(alias + PAGES, PAGES, 3, 0, 0, 0, 0));
    // a second place for memory, as the SDK does with thread stacks
    const u64 to = info(14) + PAGES;
    CHECK(!svc_map(to, alias + 8 * PAGES, PAGES, 0, 0, 0, 0));
    CHECK(*(volatile u64 *)to == 9 && query(alias + 8 * PAGES).perm == 0 && query(to).type == 0xB);
    *(volatile u64 *)to = 99;
    CHECK(!svc_unmap(to, alias + 8 * PAGES, PAGES, 0, 0, 0, 0));
    CHECK(a[8 * PAGES / 8] == 99 && query(to).type == 0);
    const Info code = query((u64)&nnMain_mark);
    CHECK(code.type == 4 && query((u64)print).type == 3 && query((u64)print).perm == 5);
    const u64 far = alias + info(3) - PAGES;  // the last addresses of the region
    CHECK(info(3) == 1ull << 36 && !svc_map_physical(far, PAGES, 0, 0, 0, 0, 0));
    *(volatile u64 *)(far + PAGES - 8) = 1;
    CHECK(!svc_unmap_physical(far, PAGES, 0, 0, 0, 0, 0) && svc_map_physical(far, 2 * PAGES, 0, 0, 0, 0, 0) == 0xDC01);
    CHECK(info(23) == 1 && info(28) == 0);
    volatile u64 *process = (volatile u64 *)info(20);  // where nn::os::SetDyingMessageRegion writes an address and a size
    CHECK(process && !((u64)process & 0x1FF) && (u64)process != thread_region() && query((u64)process).perm == 3);
    CHECK(!process[0x1C0 / 8] && !process[0x1C8 / 8]);
    process[0x1C0 / 8] = (u64)a, process[0x1C8 / 8] = PAGES;
    CHECK(info(20) == (u64)process && process[0x1C0 / 8] == (u64)a && process[0x1C8 / 8] == PAGES);
    CHECK(!svc_info(0, 26, 0xFFFF8001, 0x36, 0, 0, o) && o[0] == 1 && !svc_preemption(0, 0, 0, 0, 0, 0, 0));
    CHECK(!svc_info(0, 25, 0xFFFF8000, -1ull, 0, 0, o) && o[0] > 0 && o[0] < 19200000ull * 60);
    CHECK(svc_info(0, 99, 0xFFFF8001, 0, 0, 0, o) == 0xF001);
    CHECK(info(18) == 0x1234 && info(16) == 0x600000);
}

// The SDK's locks: a word with the owner's handle, or'ed with 0x40000000 when others wait.
static u32 lock_word, key_word, turn;
static u64 total;
static void lock(u32 *m, u32 me) {
    for (;;) {
        u32 v = 0;
        if (__atomic_compare_exchange_n(m, &v, me, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
        if (v & 0x40000000 || __atomic_compare_exchange_n(m, &v, v | 0x40000000, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            svc_lock(v & ~0x40000000u, (u64)m, me, 0, 0, 0, 0);
            if ((__atomic_load_n(m, __ATOMIC_SEQ_CST) & ~0x40000000u) == me) return;
        }
    }
}
static void unlock(u32 *m, u32 me) {
    u32 v = me;
    if (!__atomic_compare_exchange_n(m, &v, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) svc_unlock((u64)m, 0, 0, 0, 0, 0, 0);
}

#define THREADS 6
static u64 handles[THREADS], regions[THREADS];
static u8 stacks[THREADS][0x4000] __attribute__((aligned(0x1000)));
extern u64 use_tls(u64);
static void worker(u64 n) {
    while (!__atomic_load_n(&handles[n], __ATOMIC_SEQ_CST)) svc_sleep(0, 0, 0, 0, 0, 0, 0);
    const u32 me = (u32)handles[n];
    regions[n] = thread_region();
    set_tpidr(regions[n] + 0x100 + n * 16);
    for (int i = 0; i < 3000; i++) {
        lock(&lock_word, me);
        total = total * 1 + 1;
        unlock(&lock_word, me);
    }
    for (int round = 0; round < 40; round++) {  // each in its turn: no wake-up may be lost
        lock(&lock_word, me);
        while (turn % THREADS != n) svc_wait_key((u64)&lock_word, (u64)&key_word, me, -1ull, 0, 0, 0);
        turn++;
        svc_signal_key((u64)&key_word, -1ull, 0, 0, 0, 0, 0);
        unlock(&lock_word, me);
    }
    for (u64 i = 1; i <= 100; i++) CHECK(use_tls(n) == 1000 + i * (n + 1));  // every thread has its own
    if (n & 1) svc_exit_thread(0, 0, 0, 0, 0, 0, 0);
}

// A semaphore as the SDK makes it: the one that adds to it looks at the word of the condition variable first, and makes no system call
// when that says that nobody waits. So a thread that goes to sleep must have left its mark there before it gives up the lock.
static u32 gate_lock, gate_key, gate_passed;
static volatile u32 gate_count, gate_sleeper;
#define ROUNDS 3000
static void sleeper(u64 unused) {
    const u32 me = gate_sleeper;
    for (int i = 0; i < ROUNDS; i++) {
        lock(&gate_lock, me);
        while (!gate_count) svc_wait_key((u64)&gate_lock, (u64)&gate_key, me, -1ull, 0, 0, 0);
        gate_count--;
        unlock(&gate_lock, me);
        __atomic_fetch_add(&gate_passed, 1, __ATOMIC_SEQ_CST);
    }
    svc_exit_thread(0, 0, 0, 0, 0, 0, 0);
}
static void sleeping_and_waking(u32 me) {
    static u8 stack[0x4000] __attribute__((aligned(0x1000)));
    u64 o[2], ticks, now;
    CHECK(!svc_create_thread(0, (u64)sleeper, 0, (u64)stack + sizeof stack, 44, -2ull, o));
    gate_sleeper = o[0];
    CHECK(!svc_start_thread(o[0], 0, 0, 0, 0, 0, 0));
    const u32 h = o[0];
    u32 lost = 0;
    for (u32 i = 0; i < ROUNDS; i++) {
        for (volatile u32 k = 0; k < i % 64 * 8; k++) {}  // (hits every moment of the other one's way to sleep)
        u32 nobody = 0;
        while (!__atomic_compare_exchange_n(&gate_lock, &nobody, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) nobody = 0;
        gate_count++;
        if (__atomic_load_n(&gate_key, __ATOMIC_SEQ_CST)) svc_signal_key((u64)&gate_key, 1, 0, 0, 0, 0, 0);
        unlock(&gate_lock, me);
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(ticks));
        while (__atomic_load_n(&gate_passed, __ATOMIC_SEQ_CST) <= i) {
            __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
            if (now - ticks < (lost ? 192000 : 19200000)) continue;  // a second, the first time
            lost++, ticks = now;
            svc_signal_key((u64)&gate_key, 1, 0, 0, 0, 0, 0);
        }
    }
    if (lost) print("wake-ups lost: ", lost);
    CHECK(!lost);
    CHECK(!svc_wait(0, (u64)&h, 1, 5000000000, 0, 0, o));
}

static void threads(void) {
    u64 o[2];
    for (u64 i = 0; i < THREADS; i++) {
        CHECK(!svc_create_thread(0, (u64)worker, i, (u64)stacks[i] + sizeof stacks[i], 44, -2ull, o));
        CHECK(!svc_start_thread(o[0], 0, 0, 0, 0, 0, 0));
        __atomic_store_n(&handles[i], o[0], __ATOMIC_SEQ_CST);
    }
    for (int i = 0; i < THREADS; i++) {
        u32 h = (u32)handles[i];
        CHECK(!svc_wait(0, (u64)&h, 1, 20000000000ull, 0, 0, o));
    }
    sleeping_and_waking(0x101);  // (the main thread's handle)
    CHECK(total == 3000 * THREADS && turn == 40 * THREADS);
    for (int i = 0; i < THREADS; i++)
        for (int k = 0; k < i; k++) CHECK(regions[i] != regions[k]);
    CHECK(!svc_event(0, 0, 0, 0, 0, 0, o));
    u32 r = (u32)o[1];
    CHECK(svc_wait(0, (u64)&r, 1, 1000000, 0, 0, 0) == 0xEA01);
    CHECK(!svc_signal(o[0], 0, 0, 0, 0, 0, 0) && !svc_wait(0, (u64)&r, 1, 1000000, 0, 0, 0));
}

// sm: -> set -> GetLanguageCode, by hand-written messages
static void service(void) {
    u64 o[2];
    CHECK(!svc_connect(0, (u64)"sm:", 0, 0, 0, 0, o));
    session = (u32)o[0];
    u32 *m = (u32 *)thread_region();
    for (int i = 0; i < 64; i++) m[i] = 0;
    m[0] = 4, m[1] = 12, m[4] = 0x49434653, m[6] = 1, m[8] = 's' | 'e' << 8 | 't' << 16;
    CHECK(!svc_request(session, 0, 0, 0, 0, 0, 0));
    const u32 set = m[3];
    CHECK((m[1] >> 31) && (m[2] >> 5 & 15) == 1 && set);
    for (int i = 0; i < 64; i++) m[i] = 0;
    m[0] = 4, m[1] = 12, m[4] = 0x49434653, m[6] = 0;
    CHECK(!svc_request(set, 0, 0, 0, 0, 0, 0));
    CHECK(m[4] == 0x4F434653 && !m[6] && ((char *)&m[8])[0] == 'e' && ((char *)&m[8])[1] == 'n');
}

// The same in the form newer SDKs use: the command in the message type, plain data, no header.
static void tiny_service(void) {
    u64 o[2];
    u32 *m = (u32 *)thread_region();
    CHECK(!svc_connect(0, (u64)"sm:", 0, 0, 0, 0, o));
    const u32 manager = (u32)o[0];
    m[0] = 16, m[1] = 1u << 31, m[2] = 1, m[3] = m[4] = 0;  // RegisterClient, with room for the process number
    CHECK(!svc_request(manager, 0, 0, 0, 0, 0, 0) && (m[1] & 0x3FF) == 1 && !(m[1] >> 31) && !m[2]);
    m[0] = 17, m[1] = 2, m[2] = 's' | 'e' << 8 | 't' << 16, m[3] = 0;
    CHECK(!svc_request(manager, 0, 0, 0, 0, 0, 0));
    const u32 set = m[3];
    CHECK((m[1] & 0x3FF) == 1 && m[1] >> 31 && m[2] == 1 << 5 && set && !m[4]);
    static u32 own[64] __attribute__((aligned(0x1000)));  // and a request that is answered later, in a buffer of our own
    own[0] = 4, own[1] = 12, own[4] = 0x49434653;
    CHECK(!svc_request_async(0, (u64)own, sizeof own, set, 0, 0, o));
    u32 done = (u32)o[0];
    CHECK(!svc_wait(0, (u64)&done, 1, 1000000000, 0, 0, 0) && own[4] == 0x4F434653 && ((char *)&own[8])[0] == 'e');
    m[0] = 15, m[1] = 0;
    CHECK(!svc_request(manager, 0, 0, 0, 0, 0, 0));
}

// ---- files
typedef struct { const void *x, *a; void *b; u64 nx, na, nb; } Buffers;
static u64 out_data[16];
static u32 out_handle, second_handle;
static void address(u32 *w, u64 a, u64 n) { w[0] = n, w[1] = (u32)a, w[2] = (a >> 32 & 15) << 28 | (a >> 36 & 7) << 2; }
static u32 call(u32 handle, u32 command, const void *in, int size, Buffers b) {
    u32 *m = (u32 *)thread_region();
    for (int i = 0; i < 64; i++) m[i] = 0;
    m[0] = 4 | (b.nx ? 1u << 16 : 0) | (b.na ? 1u << 20 : 0) | (b.nb ? 1u << 24 : 0), m[1] = 8 + (size + 3) / 4 + 4;
    int n = 2;
    if (b.nx) m[n] = b.nx << 16 | ((u64)b.x >> 32 & 15) << 12 | ((u64)b.x >> 36 & 7) << 6, m[n + 1] = (u32)(u64)b.x, n += 2;
    if (b.na) address(m + n, (u64)b.a, b.na), n += 3;
    if (b.nb) address(m + n, (u64)b.b, b.nb), n += 3;
    n = (n + 3) & ~3;
    m[n] = 0x49434653, m[n + 2] = command;
    for (int i = 0; i < size; i++) ((char *)&m[n + 4])[i] = ((const char *)in)[i];
    if (svc_request(handle, 0, 0, 0, 0, 0, 0)) return ~0u;
    out_handle = m[1] >> 31 ? m[3] : 0;
    n = m[4] == 0x4F434653 ? 4 : 8;  // (more than one handle moves the answer)
    second_handle = n == 8 ? m[4] : 0;
    for (int i = 0; i < 16; i++) out_data[i] = ((u64 *)&m[n + 4])[i];
    return m[n + 2];
}
#define NONE (Buffers){0}
#define PATH(p) (Buffers){.x = p, .nx = sizeof(p)}
static u32 get_service(const char name[8]) {
    u32 *m = (u32 *)thread_region();
    for (int i = 0; i < 64; i++) m[i] = 0;
    m[0] = 17, m[1] = 2;
    for (int i = 0; i < 8; i++) ((char *)&m[2])[i] = name[i];
    CHECK(!svc_request(session, 0, 0, 0, 0, 0, 0));
    return m[3];
}
static u32 file_service(void) { return get_service("fsp-srv"); }

// The SDK maps shared memory at a random place that is free: every such place has to do, and no other.
static void shared_memory(void) {
    CHECK(!call(get_service("time:u"), 20, 0, 0, NONE));
    const u32 h = out_handle;
    const u64 lo = info(12), hi = lo + info(13), heap = info(4), heap_end = heap + info(5), page = 0x1000, used = info(7);
    CHECK(query(lo + 0x80000000).type == 0x10 && query(lo + 0x92000000).type == 0x10);  // the runtime's own (HLE_OFF, HLE_HEAP_OFF in rt.h)
    // The clock as SDK 19 reads it: the processor's counter plus a correction, if the clock's id is the same everywhere.
    u64 clock = lo;
    while (query(clock).type || (clock >= heap && clock < heap_end)) clock = query(clock).addr + query(clock).size;
    CHECK(!svc_map_shared(h, clock, page, 1, 0, 0, 0));
    const u64 *m = (const u64 *)clock, *adjust = m + 0xD8 / 8 + (*(u32 *)(clock + 0xD0) & 1) * 7, *system = m + 0x40 / 8;
    CHECK(m[2] && m[2] == adjust[5] && m[3] == adjust[6] && m[2] == system[2] && m[3] == system[3]);
    CHECK(!adjust[1] && adjust[3] == adjust[4]);
    u64 ticks;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(ticks));
    const u64 now = ticks / 19200000 + adjust[3] / 1000000000 + system[0];
    CHECK(!call(get_service("time:u"), 0, 0, 0, NONE) && !call(out_handle, 0, 0, 0, NONE));
    CHECK(out_data[0] - now + 1 <= 3 && now > 1700000000);
    CHECK(!svc_unmap_shared(h, clock, page, 0, 0, 0, 0));
    int gaps = 0, taken = 0;
    for (u64 at = lo; at < hi;) {
        const Info i = query(at);
        u64 end = i.addr + i.size < hi ? i.addr + i.size : hi;
        if (i.type) {
            taken++;
            CHECK(svc_map_shared(h, at, page, 1, 0, 0, 0) == (at >= heap && at < heap_end ? 0xDC01 : 0xD401));
            CHECK(svc_unmap_shared(h, at, page, 0, 0, 0, 0) == 0xD401);
        } else if (at >= heap && at < heap_end) {
            if (end > heap_end) end = heap_end;
            CHECK(svc_map_shared(h, end - page, page, 1, 0, 0, 0) == 0xDC01);
        } else {
            if (at < heap && end > heap) end = heap;
            gaps++;
            const u64 places[3] = {at, at + (end - at) / 2 / page * page, end - page};
            for (int k = 0; k < 3; k++) {
                CHECK(!svc_map_shared(h, places[k], page, 1, 0, 0, 0) && *(volatile u64 *)(places[k] + 0x10));
                const Info s = query(places[k]);
                CHECK(s.type == 6 && s.addr == places[k] && s.size == page && s.perm == 1);
                CHECK(svc_map_shared(h, places[k], page, 1, 0, 0, 0) == 0xD401);
                CHECK(!svc_unmap_shared(h, places[k], page, 0, 0, 0, 0) && !query(places[k]).type);
            }
        }
        at = end;
    }
    CHECK(gaps >= 5 && taken >= 8 && info(7) == used);
    CHECK(svc_map_shared(h, hi, page, 1, 0, 0, 0) == 0xDC01 && svc_map_shared(h, lo + 1, page, 1, 0, 0, 0) == 0xCC01);
    CHECK(svc_map_shared(h, hi - 2 * page, 2 * page, 1, 0, 0, 0) == 0xCA01 && svc_map_shared(0x7777, hi - page, page, 1, 0, 0, 0) == 0xE401);
}

static u32 rom;
static u32 rom_read(void *to, u64 at, u64 n) { return call(rom, 0, (u64[]){at, n}, 16, (Buffers){.b = to, .nb = n}); }
static u64 rom_table[10];
static u8 rom_names[0x1000];
// Where a file's data is, by looking through the image's file table
static u64 rom_find(const char *name, u64 *size) {
    for (u64 o = 0; o + 0x20 <= rom_table[8];) {
        const u32 length = *(u32 *)&rom_names[o + 0x1C];
        u32 k = 0;
        while (k < length && rom_names[o + 0x20 + k] == name[k]) k++;
        if (k == length && !name[k]) return *size = *(u64 *)&rom_names[o + 16], rom_table[9] + *(u64 *)&rom_names[o + 8];
        o += 0x20 + ((length + 3) & ~3u);
    }
    return 0;
}
static u8 module[0x20000] __attribute__((aligned(0x1000)));
typedef struct { u64 v[64]; } Module;
extern u32 ro_size(u64 *, const void *) __asm__("_ZN2nn2ro13GetBufferSizeEPmPKv");
extern u32 ro_load(Module *, const void *, void *, u64, int) __asm__("_ZN2nn2ro10LoadModuleEPNS0_6ModuleEPKvPvmi");
extern u32 ro_symbol(u64 *, const Module *, const char *) __asm__("_ZN2nn2ro18LookupModuleSymbolEPmPKNS0_6ModuleEPKc");

extern u32 open_file(u64 *, const char *, int) __asm__("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci");
extern u32 initialize_graphics(void *, u64) __asm__("_ZN2nv18InitializeGraphicsEPvm");

static void game_files(void) {
    u64 opened = 0;
    CHECK(!open_file(&opened, "rom:/there", 1) && opened == 77 && open_file(&opened, "missing:/file", 1) == 0x202 && open_file(&opened, "missing:/file", 1) == 0x202);
    initialize_graphics(0, 0);
    const u32 fs = file_service();
    CHECK(!call(fs, 200, 0, 0, NONE));
    rom = out_handle;
    CHECK(!call(rom, 4, 0, 0, NONE));
    const u64 whole = out_data[0];
    CHECK(!rom_read(rom_table, 0, sizeof rom_table) && rom_table[0] == 0x50 && rom_table[7] + rom_table[8] == whole && rom_table[8] <= sizeof rom_names);
    CHECK(!rom_read(rom_names, rom_table[7], rom_table[8]));
    CHECK(rom_read(module, whole - 4, 8) == (2 | 3005 << 9));  // past the end
    u64 other, size, at = rom_find("numbers.bin", &size);
    CHECK(at && size == 100001 && rom_find(".hidden", &other) && other == 1 && rom_find("list.nrr", &other) && other == 3);
    CHECK(!rom_find(".DS_Store", &other) && !rom_find("._a", &other));
    static u8 part[70000];
    CHECK(!rom_read(part, at + 31234, size - 31234));
    int same = 1;
    for (u64 i = 0; i < size - 31234; i++) same &= part[i] == (u8)((i + 31234) * 7 >> 3);
    CHECK(same);
    at = rom_find("plugin.nro", &size);
    CHECK(at && size <= sizeof module && !rom_read(module, at, size));
    u64 bss, f = 0;
    static Module handle;
    CHECK(!ro_size(&bss, module) && bss >= 0x1000 && !ro_load(&handle, module, 0, 0, 1));
    CHECK(!ro_symbol(&f, &handle, "plugin_ready") && ((int (*)(void))f)() == 1 && ro_symbol(&f, &handle, "nothing"));
}

static void saves(void) {
    const u32 fs = file_service();
    struct { u64 space, attribute[8], filter_end; } where = {1};
    ((u8 *)where.attribute)[0x20] = 5;  // a cache storage: made by the game itself
    ((u8 *)where.attribute)[0x22] = 3;
    if (call(fs, 51, &where, 0x48, NONE)) {
        CHECK(call(fs, 51, &where, 0x48, NONE) == (2 | 1002 << 9));
        u64 create[18] = {0};
        for (int i = 0; i < 8; i++) create[i] = where.attribute[i];
        create[8] = 0x100000, create[9] = 0x80000;
        CHECK(!call(fs, 22, create, sizeof create, NONE) && call(fs, 22, create, sizeof create, NONE) == (2 | 2 << 9));
        CHECK(!call(fs, 51, &where, 0x48, NONE));
    }
    const u32 mount = out_handle;
    static u64 list[12 * 4];
    CHECK(!call(fs, 62, 0, 0, NONE));
    CHECK(!call(out_handle, 0, 0, 0, (Buffers){.b = list, .nb = sizeof list}) && (out_data[0] == 1 || out_data[0] == 2));
    const u64 *last = list + 12 * (out_data[0] - 1);  // (from the second run on, applet() has made the first one)
    CHECK(last[6] == 0x100000 && (last[7] & 0xFFFF) == 3);
    CHECK(!call(fs, 34, (u32[]){3}, 4, NONE) && out_data[0] == 0x100000 && out_data[1] == 0x80000);
    u64 number = 0;
    CHECK(call(mount, 8, (u32[]){1}, 4, PATH("/../../out")) == (2 | 6002 << 9));
    u32 r = call(mount, 8, (u32[]){7}, 4, PATH("/number"));
    if (r) {
        CHECK(!call(mount, 2, 0, 0, PATH("/folder")) && call(mount, 2, 0, 0, PATH("/folder")) == (2 | 2 << 9));
        CHECK(r == (2 | 1 << 9) && !call(mount, 0, (u64[]){0, 8}, 16, PATH("/number")) && !call(mount, 8, (u32[]){7}, 4, PATH("/number")));
    }
    u32 file = out_handle;
    CHECK(!call(file, 0, (u64[]){0, 0, 8}, 24, (Buffers){.b = &number, .nb = 8}) && out_data[0] == 8);
    print("save number: ", number);
    number++;
    CHECK(!call(file, 1, (u64[]){0, 0, 8}, 24, (Buffers){.a = &number, .na = 8}));
    CHECK(!call(mount, 10, 0, 0, NONE));
    number = 999;  // never committed
    CHECK(!call(file, 1, (u64[]){0, 0, 8}, 24, (Buffers){.a = &number, .na = 8}));
    CHECK(!call(mount, 8, (u32[]){3}, 4, PATH("/number")));  // without the right to make it longer
    CHECK(call(out_handle, 1, (u64[]){0, 4, 8}, 24, (Buffers){.a = &number, .na = 8}) == (2 | 6201 << 9));
    CHECK(!call(mount, 16, 0, 0, NONE) && (u32)out_data[0] == 0x01010101 && !(out_data[0] >> 32) && out_data[5] == (255 | 255ull << 32) && out_data[6] == (0x300 | 0x300ull << 32));
    static u64 entries[0x310 / 8 * 3];
    CHECK(!call(mount, 9, (u32[]){3}, 4, PATH("/")));
    CHECK(!call(out_handle, 0, 0, 0, (Buffers){.b = entries, .nb = sizeof entries}) && out_data[0] == 2);
    CHECK(((char *)entries)[0] == 'f' && !((char *)entries)[0x304] && ((char *)entries)[0x310] == 'n' && ((char *)entries)[0x310 + 0x304] == 1 && entries[(0x310 + 0x308) / 8] == 8);
    CHECK(!call(mount, 11, 0, 0, PATH("/")) && out_data[0] == 0x100000 - 0x4000);
}

// The applet service: what it says about saves has to agree with the file system
static void applet(void) {
    const u32 fs = file_service();
    struct { u64 space, attribute[8]; } first = {1};
    ((u8 *)first.attribute)[0x20] = 5;
    CHECK(!call(fs, 51, &first, 0x48, NONE));  // the first cache storage is always there
    ((u8 *)first.attribute)[0x20] = 1;
    first.attribute[1] = 77;
    const u32 am = get_service("appletOE");
    CHECK(!call(am, 0, 0, 0, NONE));
    const u32 proxy = out_handle;
    CHECK(!call(proxy, 20, 0, 0, NONE));
    const u32 application = out_handle;
    u64 user[5] = {1, 77, 0, 0x300000, 0x100000};
    if (call(fs, 53, &first, 0x48, NONE)) CHECK(call(application, 26, user, 24, NONE) == (2 | 1002 << 9));
    CHECK(!call(application, 20, user + 1, 16, NONE) && !call(fs, 53, &first, 0x48, NONE));
    CHECK(!call(application, 25, user, 40, NONE) && !call(application, 26, user, 24, NONE) && out_data[0] == 0x300000 && out_data[1] == 0x100000);
    if (call(fs, 34, (u32[]){2}, 4, NONE)) CHECK(!call(application, 27, (u64[]){2, 0x200000, 0x80000}, 24, NONE));
    CHECK(!call(fs, 34, (u32[]){2}, 4, NONE) && out_data[0] == 0x200000 && !call(fs, 33, (u32[]){2}, 4, NONE));
    CHECK(!call(proxy, 1, 0, 0, NONE) && !call(out_handle, 91, 0, 0, NONE) && out_handle);
}

// Which player? First without asking, then through the console's window, as the SDK does it: objects in a domain, the events, the answer.
static u32 domain, handle_in_domain;
static int call_object(u32 object, u32 command, const void *in, int size, int objects_in, u32 given, Buffers b) {
    u32 *m = (u32 *)thread_region();
    for (int i = 0; i < 64; i++) m[i] = 0;
    m[0] = 4 | (b.na ? 1u << 20 : 0) | (b.nb ? 1u << 24 : 0), m[1] = 12 + (size + 3) / 4 + objects_in + 4;
    int n = 2;
    if (b.na) address(m + n, (u64)b.a, b.na), n += 3;
    if (b.nb) address(m + n, (u64)b.b, b.nb), n += 3;
    n = (n + 3) & ~3;
    m[n] = 1 | objects_in << 8 | (16 + ((size + 3) & ~3)) << 16, m[n + 1] = object;
    n += 4;
    m[n] = 0x49434653, m[n + 2] = command;
    for (int i = 0; i < size; i++) ((char *)&m[n + 4])[i] = ((const char *)in)[i];
    if (objects_in) m[n + 4 + (size + 3) / 4] = given;
    if (svc_request(domain, 0, 0, 0, 0, 0, 0)) return ~0u;
    handle_in_domain = m[1] >> 31 ? m[3] : 0;
    n = 8;
    if (m[4] == 0x4F434653 || m[8] == 0x4F434653) n = m[8] == 0x4F434653 ? 8 : 4;
    for (int i = 0; i < 4; i++) out_data[i] = ((u64 *)&m[n + 4])[i];
    return m[n + 2];
}
static u32 keep(u32 object, const void *from, u64 size) {  // an IStorage with these bytes
    CHECK(!call_object(object, 10, &size, 8, 0, 0, NONE));
    const u32 storage = (u32)out_data[0];
    CHECK(!call_object(storage, 0, 0, 0, 0, 0, NONE));
    CHECK(!call_object((u32)out_data[0], 10, (u64[]){0}, 8, 0, 0, (Buffers){.a = from, .na = size}));
    return storage;
}
static void player(void) {
    const u32 acc = get_service("acc:u0\0");
    CHECK(!call(acc, 52, (u8[]){1}, 1, NONE) && !out_data[0] && !out_data[1]);  // nobody has an online account
    CHECK(!call(acc, 52, (u8[]){0}, 1, NONE) && out_data[0] && out_data[1]);
    const u64 who[2] = {out_data[0], out_data[1]};
    CHECK(!call(acc, 1, who, 16, NONE) && (u8)out_data[0] == 1);
    CHECK(!call(acc, 101, who, 16, NONE) && call(out_handle, 0, 0, 0, NONE) == (124 | 200 << 9));
    CHECK(!call(acc, 103, who, 16, NONE));
    const u32 asked = out_handle;
    CHECK(!call(asked, 0, 0, 0, NONE) && !svc_wait(0, (u64)&out_handle, 1, 0, 0, 0, 0) && !call(asked, 2, 0, 0, NONE) && (u8)out_data[0] == 1 && call(asked, 3, 0, 0, NONE) == (124 | 200 << 9));

    const u32 am = get_service("appletOE");
    CHECK(!call(am, 0, 0, 0, NONE));
    const u32 proxy = out_handle;
    CHECK(!call(proxy, 1, 0, 0, NONE) && !call(out_handle, 9, 0, 0, NONE));
    CHECK(!svc_wait(0, (u64)&out_handle, 1, 0, 0, 0, 0));  // a window can be opened now
    CHECK(!call(proxy, 11, 0, 0, NONE));
    domain = out_handle;
    u32 *m = (u32 *)thread_region();
    for (int i = 0; i < 64; i++) m[i] = 0;
    m[0] = 5, m[1] = 8, m[4] = 0x49434653;
    CHECK(!svc_request(domain, 0, 0, 0, 0, 0, 0) && m[8] == 1);  // ConvertCurrentObjectToDomain
    for (int way = 0; way < 3; way++) {  // choose one; make sure of an online account; a window that is not there
        CHECK(!call_object(1, 0, (u32[]){way == 2 ? 0x17 : 0x10, 0}, 8, 0, 0, NONE));
        const u32 window = (u32)out_data[0];
        const u32 common[8] = {1, 0x20}, settings[0x28] = {way * 2};
        CHECK(!call_object(window, 100, 0, 0, 1, keep(1, common, 0x20), NONE) && !call_object(window, 100, 0, 0, 1, keep(1, settings, 0xA0), NONE));
        CHECK(!call_object(window, 0, 0, 0, 0, 0, NONE));
        const u32 changed = handle_in_domain;
        CHECK(changed && svc_wait(0, (u64)&changed, 1, 0, 0, 0, 0) && !call_object(window, 10, 0, 0, 0, 0, NONE) && !svc_wait(0, (u64)&changed, 1, 0, 0, 0, 0));
        CHECK(call_object(window, 30, 0, 0, 0, 0, NONE) == (way == 2 ? 128 | 22 << 9 : 0));
        const u32 got = call_object(window, 101, 0, 0, 0, 0, NONE);
        if (way == 2) { CHECK(got == (128 | 2 << 9)); continue; }
        CHECK(!got && !call_object((u32)out_data[0], 0, 0, 0, 0, 0, NONE));
        const u32 reader = (u32)out_data[0];
        u64 answer[3] = {~0ull};
        CHECK(!call_object(reader, 0, 0, 0, 0, 0, NONE) && out_data[0] == 0x18);
        CHECK(!call_object(reader, 11, (u64[]){0}, 8, 0, 0, (Buffers){.b = answer, .nb = 0x18}));
        CHECK(way ? (u32)answer[0] == (124 | 1 << 9) && !answer[1] : !(u32)answer[0] && answer[1] == who[0] && answer[2] == who[1]);
        CHECK(call_object(reader, 11, (u64[]){8}, 8, 0, 0, (Buffers){.b = answer, .nb = 0x18}) == (128 | 503 << 9));
    }
}

// Two packets with three channels in two streams, made with libopus: tones of 500, 1000 and 2000 Hz.
static const u8 tones[2][248] = {
    {
     0, 0, 0, 240, 11, 2, 229, 0, 252, 147, 180, 152, 65, 189, 98, 4, 200, 168, 36, 34, 209, 61, 185, 221, 188, 87, 200, 102, 140, 26, 102, 66, 40, 4, 72,
     188, 88, 116, 109, 72, 132, 146, 217, 147, 98, 134, 76, 128, 112, 55, 39, 179, 101, 67, 83, 212, 42, 106, 55, 215, 161, 122, 179, 163, 210, 18, 142,
     183, 101, 18, 96, 35, 38, 36, 91, 36, 81, 82, 155, 10, 86, 31, 234, 254, 42, 52, 79, 51, 178, 117, 111, 16, 94, 250, 124, 36, 29, 92, 56, 71, 75, 116,
     182, 51, 55, 94, 146, 191, 165, 3, 5, 206, 68, 32, 209, 21, 253, 3, 189, 80, 72, 107, 233, 7, 73, 237, 94, 135, 97, 180, 144, 163, 250, 27, 166, 114,
     235, 252, 184, 145, 252, 247, 93, 213, 168, 78, 102, 137, 208, 236, 89, 121, 159, 124, 141, 71, 97, 120, 131, 108, 153, 5, 111, 69, 13, 14, 64, 211,
     127, 45, 10, 123, 26, 18, 90, 62, 61, 213, 157, 241, 45, 223, 170, 230, 50, 241, 89, 45, 181, 155, 227, 78, 253, 83, 190, 71, 178, 78, 14, 81, 143,
     148, 97, 253, 181, 192, 203, 99, 212, 61, 33, 61, 92, 132, 80, 51, 148, 82, 14, 188, 135, 61, 10, 179, 127, 126, 246, 120, 70, 27, 130, 129, 63, 86,
     52, 65, 255, 90, 129, 243, 77, 223, 147, 78, 180, 110, 137, 54},
    {
     0, 0, 0, 240, 100, 127, 10, 0, 252, 147, 179, 90, 40, 21, 23, 191, 95, 215, 35, 229, 64, 4, 171, 129, 104, 58, 217, 120, 232, 110, 124, 3, 40, 182,
     39, 60, 60, 240, 103, 122, 119, 167, 122, 119, 167, 122, 180, 242, 245, 253, 228, 254, 226, 243, 174, 71, 187, 162, 231, 20, 119, 30, 117, 172, 62, 3,
     181, 120, 168, 159, 78, 175, 177, 75, 164, 111, 85, 69, 147, 133, 90, 59, 90, 141, 32, 67, 11, 57, 132, 169, 99, 198, 72, 249, 94, 19, 69, 151, 100,
     201, 27, 184, 206, 40, 46, 59, 121, 151, 171, 60, 102, 74, 198, 122, 253, 185, 127, 127, 5, 232, 98, 76, 98, 43, 107, 199, 56, 59, 128, 121, 156, 159,
     121, 187, 114, 224, 128, 9, 11, 206, 165, 40, 15, 155, 140, 138, 169, 121, 185, 247, 11, 179, 246, 79, 164, 89, 161, 120, 159, 121, 86, 122, 250, 19,
     4, 82, 43, 107, 246, 173, 214, 86, 6, 131, 66, 101, 35, 58, 73, 125, 230, 125, 7, 236, 176, 217, 30, 74, 4, 210, 100, 136, 174, 116, 2, 177, 150, 208,
     51, 152, 149, 236, 90, 181, 187, 80, 121, 121, 95, 28, 124, 139, 122, 200, 217, 121, 11, 120, 150, 32, 132, 230, 103, 175, 195, 98, 204, 195, 118, 8,
     159, 185, 227, 63, 52, 116, 193, 147, 180, 215, 42, 119, 208, 90, 15, 3, 127, 196}};
static void sound_decoder(void) {
    const u32 opus = get_service("hwopus\0");
    struct { int rate, channels, streams, coupled; u32 large, none; u8 mapping[256]; } p = {48000, 3, 2, 1, 0, 0, {0, 1, 2}};
    const Buffers with = {.x = &p, .nx = sizeof p};
    CHECK(!call(opus, 9, 0, 0, with) && (u32)out_data[0] >= 0x1000 && !(out_data[0] & 0xFFF));
    CHECK(!call(opus, 6, (u32[]){0x10000}, 4, with) && out_handle);
    const u32 decoder = out_handle;
    static short heard[960 * 3];
    for (int i = 0; i < 2; i++) CHECK(!call(decoder, 9, (u8[]){0}, 1, (Buffers){.a = tones[i], .na = 248, .b = heard, .nb = sizeof heard}) && out_data[0] == (248 | 960ull << 32));
    for (int c = 0; c < 3; c++) {
        int turns = 0;
        for (int i = 3; i < 960 * 3; i += 3) turns += (heard[i + c] < 0) != (heard[i + c - 3] < 0);
        CHECK(turns == 20 << c);
    }
    CHECK(call(decoder, 9, (u8[]){0}, 1, (Buffers){.a = tones[0], .na = 200, .b = heard, .nb = sizeof heard}) == (111 | 3 << 9));    // cut off
    CHECK(call(decoder, 9, (u8[]){0}, 1, (Buffers){.a = tones[0], .na = 248, .b = heard, .nb = 60}) == (111 | 133 << 9));             // no room
    CHECK(!call(decoder, 9, (u8[]){1}, 1, (Buffers){.a = tones[0], .na = 248, .b = heard, .nb = sizeof heard}));                      // from the start again
    p.rate = 44100;
    CHECK(call(opus, 9, 0, 0, with) == (111 | 1001 << 9));
    CHECK(!call(opus, 1, (u32[]){48000, 2}, 8, NONE) && !call(opus, 0, (u32[]){48000, 2, 0x10000}, 12, NONE) && out_handle);
    CHECK(!call(out_handle, 8, (u8[]){0}, 1, (Buffers){.a = (u8[]){0, 0, 0, 1, 0, 0, 0, 0, 0xFC}, .na = 9, .b = heard, .nb = sizeof heard}) && out_data[0] == (9 | 960ull << 32));
}

// The controller as the SDK sees it: it is there, and A goes down once (--press).
static void controller(void) {
    const u32 hid = get_service("hid\0\0\0\0");
    CHECK(!call(hid, 100, (u64[]){0x1F, 0}, 16, NONE) && !call(hid, 101, (u64[]){0}, 8, NONE) && (u32)out_data[0] == 0x1F);
    CHECK(!call(hid, 106, (u64[]){0, 0, 0}, 24, NONE) && out_handle);
    const u32 changed = out_handle;
    CHECK(!svc_wait(0, (u64)&changed, 1, 0, 0, 0, 0));
    CHECK(!call(hid, 203, 0, 0, NONE) && out_handle && !call(out_handle, 0, (u32[]){0x10003}, 4, NONE));  // vibration: the right side
    CHECK(!call(hid, 200, (u32[]){0x10003}, 4, NONE) && out_data[0] == (1 | 2ull << 32) && !call(hid, 200, (u32[]){3}, 4, NONE) && out_data[0] == (1 | 1ull << 32));
    CHECK(!call(hid, 211, (u64[]){0x10003, 0}, 16, NONE) && (u8)out_data[0] == 1 && !call(hid, 211, (u64[]){0x10103, 0}, 16, NONE) && !(u8)out_data[0]);
    CHECK(!call(hid, 0, (u64[]){0}, 8, NONE) && !call(out_handle, 0, 0, 0, NONE));
    const u32 h = out_handle;
    const u64 lo = info(12), heap = info(4), heap_end = heap + info(5), size = 0x40000;
    u64 at = lo;
    while (query(at).type || query(at).size < size || (at < heap_end && at + size > heap)) at = query(at).addr + query(at).size;
    CHECK(!svc_map_shared(h, at, size, 1, 0, 0, 0));
    const volatile u8 *pad = (const volatile u8 *)at + 0x9A00;
#define PAD(type, from) (*(const volatile type *)(pad + (from)))
    for (int i = 0; i < 200 && !PAD(u32, 0); i++) svc_sleep(1000000, 0, 0, 0, 0, 0, 0);
    CHECK(PAD(u32, 0) == 1 && PAD(u32, 0x5000) == 0 && PAD(u32, 0x4188) == 1);
    int down = 0, before = 0;
    u64 last = 0;
    for (int i = 0; i < 400; i++) {
        const u64 place = PAD(u64, 0x28 + 0x10), entry = 0x28 + 0x20 + place * 0x30, number = PAD(u64, entry);
        if (PAD(u64, 0x28 + 8) != 17 || place > 16 || number < last || PAD(u32, entry + 40) != 3) { CHECK(0); break; }
        const int now = PAD(u64, entry + 16) == 1;
        down += now && !before, before = now, last = number;
        svc_sleep(1000000, 0, 0, 0, 0, 0, 0);
    }
    CHECK(last > 20);
    print("A went down: ", down);
}

// The network of a console with Wi-Fi off: the SDK gets every object it asks for, and nobody can be reached.
static void network(void) {
    const u32 off = 110 | 1111 << 9;
    CHECK(!call(get_service("nifm:u"), 5, (u64[]){0}, 8, NONE) && out_handle);
    const u32 general = out_handle;
    CHECK(!call(general, 4, (u32[]){2}, 4, NONE) && out_handle);
    const u32 wish = out_handle;
    CHECK(!call(wish, 2, 0, 0, NONE) && out_handle && second_handle && out_handle != second_handle);
    u32 changed = out_handle;
    u64 o[2];
    CHECK(svc_wait(0, (u64)&changed, 1, 0, 0, 0, o) == 0xEA01);
    CHECK(!call(wish, 4, 0, 0, NONE) && !svc_wait(0, (u64)&changed, 1, 0, 0, 0, o));
    CHECK(!call(wish, 0, 0, 0, NONE) && (u32)out_data[0] == 1 && call(wish, 1, 0, 0, NONE) == off);
    CHECK(call(general, 18, 0, 0, NONE) == off && !call(general, 21, 0, 0, NONE) && !(u8)out_data[0]);

    const u32 bsd = get_service("bsd:u");
    CHECK(!call(bsd, 0, (u64[]){0, 0, 0, 0}, 32, NONE) && !out_data[0]);
#define ANSWER(value, error) (out_data[0] == ((u32)(value) | (u64)(error) << 32))
    CHECK(!call(bsd, 2, (u32[]){2, 1, 0}, 12, NONE) && !(out_data[0] >> 32));
    const u32 stream = out_data[0];
    CHECK(!call(bsd, 2, (u32[]){2, 2, 0}, 12, NONE) && !(out_data[0] >> 32) && (u32)out_data[0] != stream);
    const u32 datagram = out_data[0];
    static u8 address[16] = {16, 2, 0, 80, 10, 0, 0, 1}, back[16];
    CHECK(!call(bsd, 14, &stream, 4, (Buffers){.a = address, .na = 16}) && ANSWER(-1, 101));
    CHECK(!call(bsd, 13, &datagram, 4, (Buffers){.a = address, .na = 16}) && ANSWER(0, 0));
    CHECK(!call(bsd, 16, &datagram, 4, (Buffers){.b = back, .nb = 16}) && ANSWER(0, 0) && (u32)out_data[1] == 16 && back[3] == 80 && back[4] == 10);
    CHECK(!call(bsd, 20, (u32[]){datagram, 4, 0x800}, 12, NONE) && !call(bsd, 20, (u32[]){datagram, 3, 0}, 12, NONE) && ANSWER(0x800, 0));
    CHECK(!call(bsd, 8, (u32[]){datagram, 0}, 8, (Buffers){.b = back, .nb = 16}) && ANSWER(-1, 11));
    static u32 wanted[4], got[4];
    wanted[0] = stream, wanted[1] = 5, wanted[2] = datagram, wanted[3] = 5;
    CHECK(!call(bsd, 6, (u32[]){2, 1000}, 8, (Buffers){.a = wanted, .na = 16, .b = got, .nb = 16}) && ANSWER(1, 0) && got[1] == 5 && got[3] == (5 | 4 << 16));
    CHECK(!call(bsd, 6, (u32[]){1, 5}, 8, (Buffers){.a = wanted, .na = 8, .b = got, .nb = 8}) && ANSWER(0, 0));  // after 5 ms
    CHECK(!call(bsd, 26, &stream, 4, NONE) && ANSWER(0, 0) && !call(bsd, 26, &stream, 4, NONE) && ANSWER(-1, 9));
    CHECK(!call(bsd, 26, &datagram, 4, NONE) && ANSWER(0, 0));
    CHECK(!call(get_service("sfdnsres"), 6, 0, 0, NONE) && (u32)out_data[0] && !(u32)out_data[1]);

    const u32 tls = get_service("ssl\0\0\0\0");
    CHECK(!call(tls, 5, (u32[]){3}, 4, NONE) && !call(tls, 0, (u64[]){1, 0}, 16, NONE) && out_handle);
    CHECK(!call(out_handle, 2, 0, 0, NONE) && out_handle && call(out_handle, 8, 0, 0, NONE) == (123 | 208 << 9));
    static u8 random[32];
    CHECK(!call(get_service("csrng\0\0"), 0, 0, 0, (Buffers){.b = random, .nb = 32}));
    int different = 0;
    for (int i = 1; i < 32; i++) different += random[i] != random[0];
    CHECK(different);
}

// The sound output as the SDK uses it: buffers go in with a number, and come back at the speed of the sound.
static u64 ticks_now(void) { u64 v; __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v)); return v; }
static u32 given_back(u32 sound, u64 *tags, u32 room) { CHECK(!call(sound, 8, 0, 0, (Buffers){.b = tags, .nb = room * 8})); return (u32)out_data[0]; }
static void audio(void) {
    static char name[0x100];
    const u32 sounds = get_service("audout:u");
    CHECK(!call(sounds, 2, 0, 0, (Buffers){.b = name, .nb = 0x100}) && (u32)out_data[0] == 1 && name[0] == 'D');
    CHECK(call(sounds, 3, (u32[]){44100, 2, 0, 0}, 16, NONE) == (153 | 3 << 9) && call(sounds, 3, (u32[]){0, 5, 0, 0}, 16, NONE) == (153 | 10 << 9));
    name[0] = 0;
    CHECK(!call(sounds, 3, (u32[]){48000, 0, 0, 0}, 16, (Buffers){.b = name, .nb = 0x100}) && out_handle && name[0] == 'D');
    CHECK(out_data[0] == (48000 | 2ull << 32) && out_data[1] == (2 | 1ull << 32));
    const u32 sound = out_handle;
    CHECK(!call(sound, 4, 0, 0, NONE) && out_handle);
    u32 event = out_handle;
    u64 o[2], tags[4], all[8], n = 0;
    static short samples[960 * 2];  // 20 ms
    const u64 buffer[5] = {0, (u64)samples, sizeof samples, sizeof samples, 0};
    for (u64 tag = 101; tag < 106; tag++) CHECK(!call(sound, 7, &tag, 8, (Buffers){.a = buffer, .na = sizeof buffer}));
    CHECK(!call(sound, 0, 0, 0, NONE) && (u32)out_data[0] == 1 && !call(sound, 9, 0, 0, NONE) && (u32)out_data[0] == 5);
    CHECK(svc_wait(0, (u64)&event, 1, 30000000, 0, 0, o) == 0xEA01 && !given_back(sound, tags, 4));  // not started: nothing moves
    const u64 start = ticks_now();
    CHECK(!call(sound, 1, 0, 0, NONE) && !call(sound, 0, 0, 0, NONE) && !(u32)out_data[0]);
    CHECK(!call(sound, 6, (u64[]){105}, 8, NONE) && (u8)out_data[0] && !call(sound, 6, (u64[]){99}, 8, NONE) && !(u8)out_data[0]);
    while (n < 4) {
        CHECK(!svc_wait(0, (u64)&event, 1, 5000000000, 0, 0, o));
        svc_reset(event, 0, 0, 0, 0, 0, 0);
        const u32 k = given_back(sound, tags, 4);
        for (u32 i = 0; i < k && n < 8; i++) all[n++] = tags[i];
    }
    const u64 took = ticks_now() - start;  // four buffers: 80 ms
    CHECK(took >= 19200 * 79 && took < 19200 * 3000 && all[0] == 101 && all[1] == 102 && all[2] == 103 && all[3] == 104);
    CHECK(!call(sound, 10, 0, 0, NONE) && out_data[0] >= 960 * 4);
    CHECK(!call(sound, 2, 0, 0, NONE) && !call(sound, 9, 0, 0, NONE) && !(u32)out_data[0]);  // stopped: all come back
    CHECK(n + given_back(sound, tags, 4) == 5 && !given_back(sound, tags, 4) && !tags[0]);
    u32 full = 0;
    for (u64 tag = 1; tag < 40 && !full; tag++) if ((full = call(sound, 7, &tag, 8, (Buffers){.a = buffer, .na = sizeof buffer}))) CHECK(tag == 33);
    CHECK(full == (153 | 8 << 9));
    CHECK(!svc_close(sound, 0, 0, 0, 0, 0, 0));

    const u32 microphones = get_service("audin:u\0");
    CHECK(!call(microphones, 2, 0, 0, (Buffers){.b = name, .nb = 0x100}) && !(u32)out_data[0]);
    CHECK(call(microphones, 3, (u32[]){0, 0, 0, 0}, 16, NONE) == (153 | 1 << 9));
    CHECK(!call(get_service("audren:u"), 2, (u64[]){0}, 8, NONE) && out_handle && call(out_handle, 15, (u64[]){0}, 8, NONE) == (153 | 513 << 9));
}

extern void *nvnBootstrapLoader(const char *);
extern u32 display_open(u64 *) __asm__("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE");
extern u32 layer_open(u64 *, u64, u64) __asm__("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEPKNS0_21LayerCreationSettingsE");
extern u32 window_of(u64 *, u64) __asm__("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE");
extern u32 latest_frame(u64 *, u64) __asm__("_ZN2nn2vi20GetLatestFrameNumberEPmPKNS0_5LayerE");
// NVN, by name as the game does it. Its objects are only storage to the caller.
typedef struct { u64 space[32]; } Object;
static u8 pool_memory[0x40000] __attribute__((aligned(0x1000)));
static u64 (*nvn_find)(Object *, const char *);
static Object device;
#define NVN(name, ...) ((u64 (*)())nvn_find(&device, "nvn" #name))(__VA_ARGS__)
static u64 more_memory, asked_for_memory;
static void out_of_memory(Object *commands, u32 event, u64 least, Object *pool) {
    asked_for_memory++;
    NVN(CommandBufferAddCommandMemory, commands, pool, more_memory, 0x1000ull);
    more_memory += 0x1000;
}
static u64 clock_now(void) { u64 v; __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v)); return v; }

static void graphics(void) {
    static Object builder, pool, queue, commands, sync, event, texture[2], window, program[3], layer;
    static u8 control[0x800];
    nvn_find = nvnBootstrapLoader("nvnDeviceGetProcAddress");
    CHECK(nvn_find && (u64)nvn_find(&device, "nvnDeviceGetProcAddress") == (u64)nvn_find);
    NVN(DeviceBuilderSetDefaults, &builder);
    CHECK(NVN(DeviceInitialize, &device, &builder) == 1);
    int major = 0, minor = 0;
    NVN(DeviceGetInteger, &device, 0, &major), NVN(DeviceGetInteger, &device, 1, &minor);
    CHECK(major == 53 && minor > 207);
    NVN(MemoryPoolBuilderSetDevice, &builder, &device), NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetFlags, &builder, 0x22);
    NVN(MemoryPoolBuilderSetStorage, &builder, pool_memory, (u64)sizeof pool_memory);
    CHECK(NVN(MemoryPoolInitialize, &pool, &builder) == 1 && NVN(MemoryPoolMap, &pool) == (u64)pool_memory);
    NVN(QueueBuilderSetDevice, &builder, &device), NVN(QueueBuilderSetDefaults, &builder);
    CHECK(NVN(QueueInitialize, &queue, &builder) == 1);
    CHECK(NVN(SyncInitialize, &sync, &device) == 1);
    NVN(EventBuilderSetDefaults, &builder), NVN(EventBuilderSetStorage, &builder, &pool, 0x100ull);
    CHECK(NVN(EventInitialize, &event, &builder) == 1);

    // Shaders: one that translates, the same again, one with an instruction (CSET) that is not translated, and one of a kind that has no translation
    static const u64 code[4] = {0x001fc400fe2007f1, 0x0103f8000007f000, 0xe30000000007000f, 0xe2400fffff87000f};
    for (int i = 0; i < 4; i++) {
        u8 *at = pool_memory + 0x2000 + i * 0x400;
        *(u32 *)at = 0x12345678, *(u32 *)(at + 0x30) = (i == 3 ? 4 : 5) << 10, *(u32 *)(at + 0x30 + 0x48) = 0xF;
        for (int k = 0; k < 4; k++) ((u64 *)(at + 0x80))[k] = i == 2 && k == 1 ? 0x5098000000000000 : code[k];
        ((u64 *)(at + 0x80))[4] = i;  // (behind the end: must not make a difference)
        const u64 data[2] = {(u64)at, (u64)control};
        Object *p = &program[i > 2 ? 2 : i];
        CHECK(NVN(ProgramInitialize, p, &device) == 1 && NVN(ProgramSetShaders, p, 1, data) == 1);
    }

    {   // Compute shaders of newer SDKs have a header of their own
        u8 *at = pool_memory + 0x3000;
        *(u32 *)at = 0x12345679, *(u32 *)(at + 4) = 9, *(u32 *)(at + 0x24) = 0x1000;
        for (int k = 0; k < 4; k++) ((u64 *)(at + 0x100))[k] = code[k];
        const u64 data[2] = {(u64)at, (u64)control};
        CHECK(NVN(ProgramSetShaders, &program[2], 1, data) == 1);
    }

    {   // Virtual memory: a pool without memory, to which two pieces of another pool are given in turn
        static Object far, buffer, close;
        const u64 near = info(2) + 0x4000000;
        CHECK(!svc_map_physical(near, 0x40000, 0, 0, 0, 0, 0));
        NVN(MemoryPoolBuilderSetDevice, &builder, &device), NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetStorage, &builder, near, 0x40000ull);
        CHECK(NVN(MemoryPoolInitialize, &close, &builder) == 1);
        struct { u64 pool, from, to, size; u32 kind, padding; } give[2] = {{(u64)&close, 0x30000, 0x100000, 0x10000}, {(u64)&close, 0x20000, 0x110000, 0x10000}};
        NVN(MemoryPoolBuilderSetDevice, &builder, &device), NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetFlags, &builder, 0x221);
        NVN(MemoryPoolBuilderSetStorage, &builder, 0ull, 0x40000000ull);
        CHECK(NVN(MemoryPoolInitialize, &far, &builder) == 1 && !NVN(MemoryPoolMap, &far) && NVN(MemoryPoolGetSize, &far) == 0x40000000);
        NVN(BufferBuilderSetDevice, &builder, &device), NVN(BufferBuilderSetDefaults, &builder), NVN(BufferBuilderSetStorage, &builder, &far, 0x100000ull, 0x20000ull);
        CHECK(NVN(BufferInitialize, &buffer, &builder) == 1);
        const u64 there = NVN(BufferGetAddress, &buffer);
        volatile u32 *const here = (u32 *)(near + 0x30000), *const seen = (u32 *)(near + 0x1000);
        CHECK(there && there != near);
        here[5] = 55, *(u32 *)(near + 0x20000 + 4) = 66;
        CHECK(NVN(MemoryPoolMapVirtual, &far, 2, give) == 1);
        CHECK(NVN(CommandBufferInitialize, &commands, &device) == 1);
        for (int turn = 0; turn < 2; turn++) {  // only commands see it: they copy out of it and into it, also across the border of two pieces
            NVN(CommandBufferAddCommandMemory, &commands, &pool, 0xF000ull, 0x1000ull), NVN(CommandBufferBeginRecording, &commands);
            NVN(CommandBufferCopyBufferToBuffer, &commands, there, (u64)seen, 0x10010ull, 0), NVN(CommandBufferClearBuffer, &commands, there + 24, 4ull, 77 + turn);
            const u64 list = NVN(CommandBufferEndRecording, &commands);
            NVN(QueueSubmitCommands, &queue, 1, &list), NVN(QueueFlush, &queue);
            CHECK(seen[5] == (turn ? 0 : 55) && seen[0x10000 / 4 + 1] == 66 && here[6] == 77);  // one memory, two addresses; then the first piece is gone
            give[0].pool = 0;
            if (!turn) CHECK(NVN(MemoryPoolMapVirtual, &far, 1, give) == 1 && here[5] == 55);
        }
        NVN(MemoryPoolFinalize, &far);
        CHECK(!svc_unmap_physical(near, 0x40000, 0, 0, 0, 0, 0) && !svc_map_physical(near, 0x40000, 0, 0, 0, 0, 0) && !here[5]);  // given back: zero again
        CHECK(!svc_unmap_physical(near, 0x40000, 0, 0, 0, 0, 0));
    }

    for (int i = 0; i < 2; i++) {  // A shader that writes to an image whose number it puts together from two constants, and one with an instruction not handled
        u8 *at = pool_memory + 0x3400 + i * 0x200;
        *(u32 *)at = 0x12345679;
        const u64 words[8] = {code[0], 0x4C98000800770000, 0x4C40000C00570000, i ? 0xDC3C000000070401 : 0xEB200000FFF70401, code[0], code[2], code[3], 0};
        for (int k = 0; k < 8; k++) ((u64 *)(at + 0x100))[k] = words[k];
        const u64 data[2] = {(u64)at, (u64)control};
        CHECK(NVN(ProgramSetShaders, &program[2], 1, data) == 1);
    }

    // Texture views: FC 26 has no more than 16 bytes for one
    static Object pictures_pool;
    struct { u64 view[2], behind[4]; } small = {{0, 0}, {11, 12, 13, 14}};
    u64 *const view = small.view;
    NVN(TextureBuilderSetDevice, &builder, &device), NVN(TextureBuilderSetDefaults, &builder);
    NVN(TextureBuilderSetSize2D, &builder, 64, 64), NVN(TextureBuilderSetFormat, &builder, 0x25), NVN(TextureBuilderSetStorage, &builder, &pool, 0x28000ull);
    CHECK(NVN(TextureInitialize, &texture[0], &builder) == 1);
    NVN(TextureViewSetDefaults, view), NVN(TextureViewSetTarget, view, 10), NVN(TextureViewSetLevels, view, 2, 3), NVN(TextureViewSetLayers, view, 500, 2047);
    NVN(TextureViewSetFormat, view, 0x38), NVN(TextureViewSetSwizzle, view, 5, 4, 3, 2), NVN(TextureViewSetDepthStencilMode, view, 1);
    u32 got[4] = {0};
    CHECK(NVN(TextureViewGetTarget, view, &got[0]) == 1 && got[0] == 10 && NVN(TextureViewGetFormat, view, &got[0]) == 1 && got[0] == 0x38);
    CHECK(NVN(TextureViewGetLevels, view, &got[0], &got[1]) == 1 && got[0] == 2 && got[1] == 3);
    CHECK(NVN(TextureViewGetLayers, view, &got[0], &got[1]) == 1 && got[0] == 500 && got[1] == 2047);
    CHECK(NVN(TextureViewGetSwizzle, view, &got[0], &got[1], &got[2], &got[3]) == 1 && got[0] == 5 && got[1] == 4 && got[2] == 3 && got[3] == 2);
    CHECK(NVN(TextureViewGetDepthStencilMode, view, &got[0]) == 1 && got[0] == 1 && NVN(TextureViewCompare, view, view) == 1);
    CHECK(small.behind[0] == 11 && small.behind[1] == 12 && small.behind[2] == 13 && small.behind[3] == 14);
    CHECK(NVN(TexturePoolInitialize, &pictures_pool, &pool, 0x20000ull, 512) == 1);
    NVN(TexturePoolRegisterTexture, &pictures_pool, 256, &texture[0], view);

    // A list longer than its memory, with everything in it that the processor can see
    CHECK(NVN(CommandBufferInitialize, &commands, &device) == 1);
    NVN(CommandBufferSetMemoryCallback, &commands, out_of_memory), NVN(CommandBufferSetMemoryCallbackData, &commands, &pool);
    more_memory = 0x10000;
    NVN(CommandBufferAddCommandMemory, &commands, &pool, 0xF000ull, 0x1000ull), NVN(CommandBufferAddControlMemory, &commands, pool_memory + 0x8000, 0x1000ull);
    NVN(CommandBufferBeginRecording, &commands);
    static const u64 some[2] = {0x80, 0x81};
    NVN(CommandBufferBindSeparateTextures, &commands, 1, 3, 2, some), NVN(CommandBufferBindImages, &commands, 5, 0, 1, some);
    const u64 at = (u64)pool_memory;
    static const u8 numbers[24] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};
    NVN(CommandBufferUpdateUniformBuffer, &commands, at + 0x200, 0x100ull, 8ull, 24ull, numbers);
    NVN(CommandBufferBindProgram, &commands, &program[0], 0x1Fu);
    for (int i = 0; i < 200; i++) NVN(CommandBufferDrawArrays, &commands, 4, i, 3);
    NVN(CommandBufferCopyBufferToBuffer, &commands, at + 0x208, at + 0x300, 16ull, 0);
    NVN(CommandBufferClearBuffer, &commands, at + 0x400, 32ull, 0xABCD1234u);
    NVN(CommandBufferReportCounter, &commands, 0, at + 0x500);
    {   // Every command that takes a view, each with a format of its own (the report counts them)
        const u64 views[1] = {(u64)view}, targets[1] = {(u64)&texture[0]};
        static const int region[6] = {0, 0, 0, 4, 4, 1};
        static const float color[4];
        NVN(TextureViewSetFormat, view, 0x39), NVN(CommandBufferSetRenderTargets, &commands, 1, targets, views, 0ull, 0ull);
        NVN(TextureViewSetFormat, view, 0x3A), NVN(CommandBufferSetRenderTargets, &commands, 0, 0ull, 0ull, &texture[0], view);
        NVN(TextureViewSetFormat, view, 0x3B), NVN(CommandBufferClearTexture, &commands, &texture[0], view, region, color);
        NVN(TextureViewSetFormat, view, 0x3C), NVN(CommandBufferCopyBufferToTexture, &commands, at + 0x400, &texture[0], view, region, 0);
        NVN(CommandBufferSetRenderTargets, &commands, 0, 0ull, 0ull, 0ull, 0ull);
    }
    NVN(CommandBufferSignalEvent, &commands, &event, 0, 0, 0, 77u);
    const u64 list = NVN(CommandBufferEndRecording, &commands);
    CHECK(asked_for_memory >= 3 && !pool_memory[0x300] && *(u32 *)(pool_memory + 0x100) == 0);  // (nothing happens before it is handed in)
    NVN(QueueSubmitCommands, &queue, 1, &list), NVN(QueueFenceSync, &queue, &sync, 0, 0), NVN(QueueFlush, &queue);
    CHECK(NVN(SyncWait, &sync, 1000000000ull) <= 1);
    CHECK(pool_memory[0x208] == 1 && pool_memory[0x21F] == 24 && !pool_memory[0x207] && !pool_memory[0x220]);
    CHECK(pool_memory[0x300] == 1 && pool_memory[0x30F] == 16 && !pool_memory[0x310]);
    CHECK(*(u32 *)(pool_memory + 0x400) == 0xABCD1234 && *(u32 *)(pool_memory + 0x41C) == 0xABCD1234 && !pool_memory[0x420]);
    CHECK(*(u32 *)(pool_memory + 0x100) == 77 && NVN(EventGetValue, &event) == 77);
    const u64 then = NVN(DeviceGetTimestampInNanoseconds, &device, at + 0x500), now = NVN(DeviceGetCurrentTimestampInNanoseconds, &device);
    CHECK(then <= now && now - then < 5000000000ull);

    // The window: its pictures in turn, at the display's pace
    CHECK(!display_open(&builder.space[0]) && !layer_open(&layer.space[0], builder.space[0], 0) && !window_of(&layer.space[1], layer.space[0]) && layer.space[1]);
    NVN(TextureBuilderSetDevice, &builder, &device), NVN(TextureBuilderSetDefaults, &builder);
    NVN(TextureBuilderSetSize2D, &builder, 64, 64), NVN(TextureBuilderSetFormat, &builder, 0x25), NVN(TextureBuilderSetStorage, &builder, &pool, 0x20000ull);
    CHECK(NVN(TextureBuilderGetStorageSize, &builder) == 64 * 64 * 4);
    for (int i = 0; i < 2; i++) CHECK(NVN(TextureInitialize, &texture[i], &builder) == 1);
    const u64 pictures[2] = {(u64)&texture[0], (u64)&texture[1]};
    NVN(WindowBuilderSetDevice, &builder, &device), NVN(WindowBuilderSetDefaults, &builder), NVN(WindowBuilderSetNativeWindow, &builder, layer.space[1]);
    NVN(WindowBuilderSetTextures, &builder, 2, pictures);
    CHECK(NVN(WindowInitialize, &window, &builder) == 1);
    for (int pace = 1; pace <= 2; pace++) {
        NVN(WindowSetPresentInterval, &window, pace);
        const u64 start = clock_now();
        for (int i = 0; i < 6; i++) {
            int turn = -1;
            CHECK(!NVN(WindowAcquireTexture, &window, &sync, &turn) && turn == i % 2);
            NVN(QueuePresentTexture, &queue, &window, turn);
        }
        const u64 took = (clock_now() - start) * 10 / 192;  // microseconds
        CHECK(took > 16600 * 5 * pace && took < 16700 * 6 * pace + 400000);
    }
    u64 frame = 0;
    CHECK(!latest_frame(&frame, layer.space[0]) && frame == 12);
}
#include "guest_drawing.c"

// Shows the last picture until + is pressed, and says what else is pressed.
static void show_until_plus(void) {
    u64 o[2];
    CHECK(!svc_connect(0, (u64)"sm:", 0, 0, 0, 0, o));
    session = (u32)o[0];
    const u32 hid = get_service("hid\0\0\0\0");
    CHECK(!call(hid, 100, (u64[]){0x1F, 0}, 16, NONE) && !call(hid, 0, (u64[]){0}, 8, NONE) && !call(out_handle, 0, 0, 0, NONE));
    const u64 lo = info(12), heap = info(4), heap_end = heap + info(5), size = 0x40000;
    u64 at = lo, before = 0;
    while (query(at).type || query(at).size < size || (at < heap_end && at + size > heap)) at = query(at).addr + query(at).size;
    CHECK(!svc_map_shared(out_handle, at, size, 1, 0, 0, 0));
    const volatile u8 *pad = (const volatile u8 *)at + 0x9A00;
    for (int i = 0; i < 3000 && !(before & 1 << 10); i++) {
        NVN(QueuePresentTexture, &draw_queue, shown_window, 0);
        const u64 entry = 0x28 + 0x20 + PAD(u64, 0x28 + 0x10) % 17 * 0x30, now = PAD(u64, entry + 16);
        if (now && now != before) print("pressed: ", now);
        if (now >> 17 & 1 && now != before) print("stick up: ", PAD(u32, entry + 28));
        before = now;
    }
}

// setjmp and longjmp: out of deep recursion, again and again, with one place inside another, and with what registers held before
typedef u64 Place[32];
__attribute__((noinline)) void leave_place(Place p) { extern int setjmp(Place) __attribute__((returns_twice)); volatile u64 room[8]; room[0] = setjmp(p); checks++; }
extern int setjmp(Place) __attribute__((returns_twice));
extern void longjmp(Place, int) __attribute__((noreturn));
static __attribute__((noinline)) u64 dive(Place out, int depth, int value) {
    volatile u64 here[4] = {depth};
    if (!depth) longjmp(out, value);
    return dive(out, depth - 1, value) + here[0];
}
static __attribute__((noinline)) int catch_inner(Place outer, int n) {
    Place inner;
    const int got = setjmp(inner);
    if (!got) dive(inner, 20, n + 1);
    if (n & 1) dive(outer, 5, got + 1000);  // passes it on, as an error that is not for this place
    return got;
}
static __attribute__((noinline)) u64 jumps(u64 seed, double fraction) {
    Place out;
    volatile u64 sum = 0;
    volatile int n = 0;
    const u64 a = seed * 3, b = seed ^ 0x55;  // (kept in registers over the jumps)
    const double d = fraction * 2.5;
    const int got = setjmp(out);
    sum += got;
    if (n < 40) {
        const int now = n++;
        if (now == 0) longjmp(out, 0);  // arrives as 1
        sum += catch_inner(out, now);
        dive(out, now * 10, 7);
    }
    return sum + a + b + (u64)(d * 4);
}
// The same buffer again in a function further in: the jump goes to the later of the two places.
static __attribute__((noinline)) int again(Place p) {
    volatile u64 room[6];
    room[0] = 40;
    const int got = setjmp(p);
    if (!got) dive(p, 3, 2);
    return got + room[0];
}
static __attribute__((noinline)) int place_used_twice(void) {
    Place p;
    if (setjmp(p)) return -1;
    return again(p);
}
// setjmp in a function that then goes on in a piece with its own start, as compilers place code that is seldom needed: the piece keeps the
// guest's frame, so the place stays good. What `deeper` holds in registers over all this must be as it was.
extern int in_two_pieces(Place p, u64 rounds);
__asm__(".text\n.globl in_two_pieces\n.type in_two_pieces, %function\nin_two_pieces:\n"
        "stp x29, x30, [sp, #-32]!\nmov x29, sp\nstp x19, x20, [sp, #16]\nmov x19, x0\nmov x20, x1\nbl setjmp\nb second_piece\n.size in_two_pieces, .-in_two_pieces\n"
        ".globl second_piece\n.type second_piece, %function\nsecond_piece:\n"
        "cbnz w0, 1f\nmov x0, x19\nmov x1, x20\nbl from_the_piece\n1: ldp x19, x20, [sp, #16]\nldp x29, x30, [sp], #32\nret\n.size second_piece, .-second_piece\n");
EXPORT __attribute__((noinline)) void from_the_piece(Place p, u64 rounds) { dive(p, rounds, rounds + 1); }
static __attribute__((noinline)) u64 deeper(volatile u64 *a, u64 n) {
    Place p;
    u64 sum = 0;
    for (u64 i = 0; i < n; i++) {
        a[i & 7] += i * a[(i + 1) & 7];
        const u64 got = in_two_pieces(p, i);
        a[(i + 3) & 7] ^= sum + got;
        sum += got * a[8 + (i & 1)];
    }
    return sum;
}
static void many_jumps(u64 seed) {
    volatile u64 a[10] = {1, 2, 3, 4, 5, 6, 7, 8, 1, 1};
    CHECK(deeper(a, 60) == 60 * 61 / 2);
    CHECK(place_used_twice() == 42);
    u64 want = 1;  // round 0: 0 becomes 1. Even rounds: what catch_inner gives, then 7. Odd ones: 1000 more, from inside.
    for (int now = 1; now < 40; now++) want += now & 1 ? now + 1 + 1000 : now + 1 + 7;
    CHECK(jumps(seed, (double)seed) == want + seed * 3 + (seed ^ 0x55) + seed * 10);
}

// A copy without an address, asked for two calls away from where the address was read
struct Source { u64 other, address; };
static __attribute__((noinline)) void copy_it(Object *commands, u64 bytes, u64 to, u64 from) {
    NVN(CommandBufferCopyBufferToBuffer, commands, from, to, bytes, 0);
    checks++;
}
static __attribute__((noinline)) void copy_from(Object *commands, const struct Source *volatile *s, u64 to) {
    copy_it(commands, 36, to, (*s)->address);
    checks++;
}
// Two functions that nothing calls by name, for recompiler/more_functions.py. The address of the first goes through another register, that of the
// second is calculated, which only a start that stops there can tell.
__asm__(".text\n.balign 16\n.hidden call_hidden\n.globl call_hidden\n.type call_hidden, %function\ncall_hidden:\n"
        "cmp x1, #0x123\n b.eq 5f\n cmp x1, #0x124\n b.eq 5f\n ret\n"  // (called with made-up arguments, it does nothing: tests/game/run_game.py)
        "5: stp x29, x30, [sp, #-16]!\n mov x29, sp\n tbz x1, #0, 2f\n adrp x9, .Lhidden\n mov x10, x9\n b 1f\n nop\n"
        "1: add x11, x10, :lo12:.Lhidden\n b 3f\n"
        "2: adr x9, call_hidden\n ldr w10, 4f\n add x11, x9, x10\n"
        "3: blr x11\n ldp x29, x30, [sp], #16\n ret\n"
        "4: .word .Lcalculated - call_hidden\n.balign 16\n"
        ".Lhidden: sub sp, sp, #16\n str x0, [sp]\n ldr x0, [sp]\n add x0, x0, #5\n cbz x0, .Lelsewhere\n add sp, sp, #16\n ret\n"
        ".Lcalculated: add x0, x0, #7\n ret\n"
        ".Lelsewhere: mov x0, #9\n add sp, sp, #16\n ret\n.size call_hidden, .-call_hidden\n");
extern u64 call_hidden(u64 x, u64 calculated);
EXPORT int nnMain_mark;
EXPORT void nnMain(u64 test) {
    u64 o[2];
    CHECK(started == 107);  // the SDK's constructor before ours
    if (test == 6) use_tls(0);
    if (test == 20 || test == 21) {  // 21: in a window; the same picture again and again, until + is pressed
        in_window = test == 21, drawing();
        if (in_window) show_until_plus();
        print("guest checks: ", checks);
        print("guest failures: ", failures);
        return;
    }
    memory();
    svc_connect(0, (u64)"sm:", 0, 0, 0, 0, o);
    session = (u32)o[0];
    shared_memory();
    game_files();
    saves();
    applet();
    controller();
    player();
    sound_decoder();
    network();
    audio();
    graphics();
    many_jumps(12);
    many_jumps(99);
    threads();
    service();
    tiny_service();
    print("guest checks: ", checks);
    print("guest failures: ", failures);
    if (test == 1) NVN(NotThere, 1);
    if (test == 2) *(volatile u64 *)0x7180000000 = 1;  // never mapped
    if (test == 15 || test == 16) print("hidden functions: ", call_hidden(10, 0x123) * 100 + (test == 16 ? call_hidden(10, 0x124) : 0));
    if (test == 14) {  // the function with that place has returned
        static Place gone;
        extern void leave_place(Place);
        leave_place(gone);
        longjmp(gone, 1);
    }
    if (test == 13) {
        static Object builder, pool, buffer, commands;
        static const struct Source nothing, *volatile source = &nothing;
        NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetStorage, &builder, pool_memory, (u64)sizeof pool_memory), NVN(MemoryPoolInitialize, &pool, &builder);
        NVN(BufferBuilderSetDefaults, &builder), NVN(BufferBuilderSetStorage, &builder, &pool, 0x100ull, 0x200ull), NVN(BufferInitialize, &buffer, &builder);
        NVN(BufferSetDebugLabel, &buffer, "some buffer");
        copy_from(&commands, &source, (u64)pool_memory + 0x110);
        NVN(CommandBufferCopyBufferToBuffer, &commands, 0x82C800ull, (u64)pool_memory + 0x110, 64ull, 0);
    }
    if (test == 12) {
        static Object builder, far;
        NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetStorage, &builder, 0ull, 0x100000ull);
        NVN(MemoryPoolInitialize, &far, &builder);
        const u64 give[5] = {0x1234, 0, 0, 0x10000, 0};
        NVN(MemoryPoolMapVirtual, &far, 1, give);
    }
    if (test == 11) NVN(MultisampleStateSetDefaults, (u8 *)__builtin_frame_address(0) - 8);  // an object that is smaller than the runtime thinks
    if (test == 9 || test == 10) {  // a crash in the runtime itself, and one in the C library that it calls
        static u64 texture[64], behind[1024];
        texture[0] = test == 9 ? 1 : (u64)behind;
        test == 9 ? NVN(TextureGetWidth, texture) : NVN(TextureSetDebugLabel, texture, 2ull);
    }
    if (test == 8) {  // a null pointer from memory, as the crash report should tell
        static struct Outer { u64 other; volatile unsigned short *volatile inner; } outer;
        static struct Outer *volatile way = &outer;
        checks += way->inner[1];
    }
    if (test == 3) {
        CHECK(!svc_event(0, 0, 0, 0, 0, 0, o));
        u32 r = (u32)o[1];
        svc_wait(0, (u64)&r, 1, -1ull, 0, 0, 0);
    }
    if (test == 7) for (volatile u64 i = 0;;) i++;
    if (test == 5) {
        u32 result = 0xCE01;
        svc_break(0, (u64)&result, 4, 0, 0, 0, 0);
    }
    if (test == 4) {
        u32 *m = (u32 *)thread_region();
        for (int i = 0; i < 64; i++) m[i] = 0;
        m[0] = 4, m[1] = 12, m[4] = 0x49434653, m[6] = 1;
        for (int i = 0; i < 8; i++) ((char *)&m[8])[i] = "fsp-srv"[i];
        CHECK(!svc_request(session, 0, 0, 0, 0, 0, 0));
        const u32 files = m[3];
        CHECK(call(files, 62, 0, 0, NONE) == 0 && call(files, 34, (u32[]){9}, 4, NONE) == (2 | 1002 << 9));  // in the report: one of each
        const u32 network = get_service("nifm:u");
        for (int i = 0; i < 64; i++) m[i] = 0;
        m[0] = 5, m[1] = 12, m[4] = 0x49434653;  // from here on this session carries several objects, as the SDK does it
        CHECK(!svc_request(network, 0, 0, 0, 0, 0, 0) && m[8] == 1);
        for (int k = 0; k < 2; k++) {
            for (int i = 0; i < 64; i++) m[i] = 0;
            m[0] = 4, m[1] = 16, m[4] = 1 | 24 << 16, m[5] = 1 + k, m[8] = 0x49434653, m[10] = k ? 15 : 5;
            CHECK(!svc_request(network, 0, 0, 0, 0, 0, 0));
        }
        for (int i = 0; i < 64; i++) m[i] = 0;
        m[0] = 4, m[1] = 12, m[4] = 0x49434653, m[6] = 9999;
        svc_request(files, 0, 0, 0, 0, 0, 0);
    }
}
