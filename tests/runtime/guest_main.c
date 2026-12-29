// A stand-in for the game: checks the runtime from the guest's side. Every failed check is printed with its line.
typedef unsigned long long u64;
typedef unsigned u32;
typedef unsigned char u8;
#define EXPORT __attribute__((visibility("default")))
#define DECL(name) extern u64 name(u64, u64, u64, u64, u64, u64, u64 *);
DECL(svc_set_heap) DECL(svc_permission) DECL(svc_map) DECL(svc_unmap) DECL(svc_query) DECL(svc_create_thread) DECL(svc_start_thread)
DECL(svc_exit_thread) DECL(svc_sleep) DECL(svc_signal) DECL(svc_wait) DECL(svc_lock) DECL(svc_unlock) DECL(svc_wait_key) DECL(svc_signal_key)
DECL(svc_connect) DECL(svc_request) DECL(svc_break) DECL(svc_print) DECL(svc_info) DECL(svc_map_physical) DECL(svc_unmap_physical)
DECL(svc_event) DECL(svc_exit) DECL(svc_request_async) DECL(svc_preemption)
extern u64 thread_region(void);
extern void set_tpidr(u64);
extern void __nnmusl_init_dso(u64, u64);
extern volatile int sdk_ready;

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
    CHECK(total == 3000 * THREADS && turn == 40 * THREADS);
    for (int i = 0; i < THREADS; i++)
        for (int k = 0; k < i; k++) CHECK(regions[i] != regions[k]);
    CHECK(!svc_event(0, 0, 0, 0, 0, 0, o));
    u32 r = (u32)o[1];
    CHECK(svc_wait(0, (u64)&r, 1, 1000000, 0, 0, 0) == 0xEA01);
    CHECK(!svc_signal(o[0], 0, 0, 0, 0, 0, 0) && !svc_wait(0, (u64)&r, 1, 1000000, 0, 0, 0));
}

// sm: -> set -> GetLanguageCode, by hand-written messages
static u32 session;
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

extern u64 nvnBootstrapLoader(u64);
EXPORT int nnMain_mark;
EXPORT void nnMain(u64 test) {
    u64 o[2];
    CHECK(started == 107);  // the SDK's constructor before ours
    memory();
    threads();
    service();
    tiny_service();
    print("guest checks: ", checks);
    print("guest failures: ", failures);
    if (test == 1) nvnBootstrapLoader(1);
    if (test == 2) *(volatile u64 *)0x7180000000 = 1;  // never mapped
    if (test == 3) {
        CHECK(!svc_event(0, 0, 0, 0, 0, 0, o));
        u32 r = (u32)o[1];
        svc_wait(0, (u64)&r, 1, -1ull, 0, 0, 0);
    }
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
        for (int i = 0; i < 64; i++) m[i] = 0;
        m[0] = 4, m[1] = 12, m[4] = 0x49434653, m[6] = 200;
        svc_request(files, 0, 0, 0, 0, 0, 0);
    }
}
