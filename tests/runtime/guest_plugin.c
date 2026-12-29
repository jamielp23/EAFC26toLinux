// A stand-in for the renderer: a module that the game loads itself, with thread-local variables reached through descriptors.
// It announces itself as the SDK's start-up code does; run_runtime.py fills in the borders of the thread-local parts.
typedef unsigned long long u64;
#define EXPORT __attribute__((visibility("default")))
#ifndef TDATA
#define TDATA 0
#define TDATA_END 0
#define TBSS 0
#define TBSS_END 0
#endif
static __thread u64 zero;
static __thread u64 counter __attribute__((aligned(64))) = 1000;
static int ready;
extern const char start[] __asm__("__ehdr_start") __attribute__((visibility("hidden")));
extern void __nnmusl_init_dso(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
__attribute__((constructor)) static void ctor(void) {
    const u64 b = (u64)start;
    __nnmusl_init_dso(b, b + 0x1000, b + TDATA, b + TDATA_END, b + 64, b + TDATA + 64, b + TBSS, b + TBSS_END, b + 8, b + TBSS + 8, 0, 0, 0, 0);
    ready = 1;
}
EXPORT u64 nvnBootstrapLoader(u64 a) { return a; }
EXPORT int plugin_ready(void) { return ready; }
EXPORT __attribute__((noinline)) u64 use_tls(u64 n) {
    zero += n + 1, counter += n + 1;
    return counter == 1000 + zero ? counter : 0;
}
