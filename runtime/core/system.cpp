// System calls and values that appeared after the SDK of LASRecomp's game.
#include <pthread.h>
#include <time.h>

#include "core.hpp"

extern "C" {
#include "ipc.h"
int ipc_handle_request(Cpu *c, uint32_t handle);  // LASRecomp's ipc.c
}

namespace nx {
namespace {
constexpr uint32_t kInvalidHandle = 0xE401, kInvalidCombination = 0xE801;

// The service manager is spoken to in TIPC since system version 12: the message type is the command + 16, the data follows at once
// and has no header. LASRecomp's service manager knows only the older CMIF, so the message is rewritten to that and back.
bool tiny_message(Cpu *c, uint32_t handle) {
    auto *m = reinterpret_cast<uint32_t *>(c->tpidrro);
    const uint32_t type = m[0] & 0xFFFF;
    if (type < 15) return false;
    KObject *o = handle_get(handle);
    if (!o || o->type != KOBJ_SESSION) {
        c->x[0] = kInvalidHandle;
        return true;
    }
    if (type == 15) {  // end of the session
        m[0] = 2, m[1] = 0;
        c->x[0] = uint32_t(ipc_handle_request(c, handle));
        return true;
    }
    const char *service = reinterpret_cast<KSession *>(o)->svc->name;
    const uint32_t command = type - 16;
    // RegisterClient, GetServiceHandle, DetachClient
    if (std::strcmp(service, "sm:") || (command != 0 && command != 1 && command != 4))
        FATAL("TIPC command %u of service %s, which the runtime does not have yet\n", command, service);
    const uint32_t *p = m + 2;
    if (m[1] >> 31) {
        const uint32_t special = *p++;
        p += (special & 1 ? 2 : 0) + (special >> 1 & 15) + (special >> 5 & 15);
    }
    uint32_t name[2] = {};
    if (command == 1) std::memcpy(name, p, sizeof name);
    std::memset(m, 0, 0x100);
    m[0] = 4, m[1] = 12, m[4] = 0x49434653 /* SFCI */, m[6] = command, m[8] = name[0], m[9] = name[1];
    const uint32_t error = uint32_t(ipc_handle_request(c, handle));
    c->x[0] = error;
    if (error) return true;
    uint32_t moved = 0, result = 0;
    if (m[1] >> 31) {
        const uint32_t copies = m[2] >> 1 & 15, moves = m[2] >> 5 & 15;
        if (moves) moved = m[3 + copies];
        result = LD32((reinterpret_cast<uint64_t>(m + 3 + copies + moves) + 15 & ~15ull) + 8);
    } else {
        result = m[6];
    }
    std::memset(m, 0, 0x100);
    if (moved) m[1] = 1 | 1u << 31, m[2] = 1 << 5, m[3] = moved, m[4] = result;
    else m[1] = 1, m[2] = result;
    return true;
}

bool info(Cpu *c) {  // GetInfo(_, what, handle, sub)
    uint64_t *x = c->x, v = 0;
    uint32_t result = 0;
    switch (uint32_t(x[1])) {
    // UserExceptionContextAddress: 0x200 bytes for the process, laid out like a thread's own region. The SDK notes there where the
    // game keeps its last words for a crash report (0x1C0, 0x1C8). kernel.c hands out the regions from the start; this is the last.
    case 20: v = TLS_BASE + TLS_SIZE - 0x200; break;
    case 23: v = 1; break;    // IsApplication
    case 25: {  // ThreadTickCount: processor time used, on all cores only
        KObject *o = handle_get(uint32_t(x[2]));
        clockid_t clock;
        timespec t;
        if (!o || o->type != KOBJ_THREAD) result = kInvalidHandle;
        else if (x[3] != ~0ull) return false;
        else if (reinterpret_cast<KThread *>(o)->started && !pthread_getcpuclockid(reinterpret_cast<KThread *>(o)->host, &clock) && !clock_gettime(clock, &t))
            v = uint64_t(t.tv_sec) * 19200000 + uint64_t(t.tv_nsec) * 12 / 625;
        break;
    }
    case 26:  // IsSvcPermitted: the kernel answers it for SynchronizePreemptionState only
        if (x[3] == 0x36) v = 1;
        else result = kInvalidCombination;
        break;
    default: return false;
    }
    x[0] = result, x[1] = v;
    return true;
}
}  // namespace

bool system_svc(Cpu *c, uint32_t number) {
    uint64_t *x = c->x;
    switch (number) {
    case 0x21: return tiny_message(c, uint32_t(x[0]));  // SendSyncRequest
    case 0x23: {  // SendAsyncRequestWithUserBuffer(_, message, size, session): answered at once, so the event is signalled already
        const uint64_t region = c->tpidrro;
        const uint32_t session = uint32_t(x[3]);
        c->tpidrro = x[1];
        if (!tiny_message(c, session)) x[0] = uint32_t(ipc_handle_request(c, session));
        c->tpidrro = region;
        if (x[0]) return true;
        uint32_t writable, readable;
        KEvent *e = kernel_create_event_pair(&writable, &readable);
        pthread_mutex_lock(&g_klock);
        kernel_signal(e);
        pthread_mutex_unlock(&g_klock);
        x[1] = readable;
        return true;
    }
    case 0x29: return info(c);
    case 0x2A: return true;  // FlushEntireDataCache: nothing here sees past the caches
    case 0x36: return true;  // SynchronizePreemptionState: the host's threads can always be interrupted
    default: return false;
    }
}
}  // namespace nx
