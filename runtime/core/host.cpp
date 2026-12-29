// What LASRecomp's kernel and services expect from the parts of LASRecomp that are not used here.
#include <time.h>

#include "core.hpp"

extern "C" {
#include "rumble.h"
::Module g_modules[4];  // only for its own memory map, which core/memory.cpp replaces
int g_nmodules = 0;
const char *g_romfs_dir = "";
uint64_t plat_now_ns(void) {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000 + uint64_t(t.tv_nsec);
}
void plat_commit(uint64_t, uint64_t) {}
const char *plat_symbol(uint64_t, uint64_t *) { return nullptr; }
void plat_thread_guest(int) {}
void plat_thread_perf_core(int) {}
uint32_t vi_vsync_handle(void) { return 0; }
const char *settings_language(void) { return "en-GB"; }
bool input_rumble_permitted(void) { return false; }
void input_rumble_permit(bool) {}
void input_rumble_send(uint32_t, const RumbleValue *) {}
RumbleValue input_rumble_get(uint32_t) { return {}; }

// Guest-visible memory owned by the host; never freed.
void *hle_alloc(uint64_t size) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t used;
    pthread_mutex_lock(&lock);
    const uint64_t at = HLE_HEAP + used;
    used += (size + 63) & ~63ull;
    if (used > HLE_HEAP_SIZE) FATAL("the host's part of guest memory is full\n");
    pthread_mutex_unlock(&lock);
    return reinterpret_cast<void *>(at);
}
}
