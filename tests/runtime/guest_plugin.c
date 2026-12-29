// A stand-in for the renderer: a module with thread-local variables, reached through descriptors.
typedef unsigned long long u64;
#define EXPORT __attribute__((visibility("default")))
static __thread u64 zero;
static __thread u64 counter __attribute__((aligned(64))) = 1000;
EXPORT u64 nvnBootstrapLoader(u64 a) { return a; }
EXPORT __attribute__((noinline)) u64 use_tls(u64 n) {
    zero += n + 1, counter += n + 1;
    return counter == 1000 + zero ? counter : 0;
}
