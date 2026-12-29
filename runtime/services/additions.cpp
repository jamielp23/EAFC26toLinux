// Commands that LASRecomp's services answer with an empty "success", though the caller expects something. am.c is compiled with
// service_new renamed to nx_service_new, so its objects pass through here; everything else goes to the original.
#include <cstring>

#include "../core/core.hpp"
#include "files.hpp"

extern "C" {
#include "ipc.h"
Service *nx_service_new(const char *name, ServiceHandler h, void *state);
void nx_applet_creator(Service *s, IpcReq *req, IpcResp *resp);  // applets.cpp
uint32_t nx_ready_event();
KSharedMem *nx_time_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle);
}

namespace {
ServiceHandler g_self_controller, g_application_functions, g_common_state;

template <class T> T in(const IpcReq *r, uint32_t at) {
    T v;
    std::memcpy(&v, r->data + at, sizeof v);
    return v;
}
template <class T> void out(IpcResp *r, uint32_t at, T v) {
    std::memcpy(r->data + at, &v, sizeof v);
    resp_size(r, at + sizeof v);
}
uint32_t new_event() {
    uint32_t writable, readable;
    kernel_create_event_pair(&writable, &readable);
    return readable;
}

// What the game's control data would say (it is not in the ExeFS or RomFS): assumed, and large enough not to get in the way.
constexpr int64_t kSaveMax = 0x10000000, kJournalMax = 0x4000000, kCacheMax = 0x100000000;
constexpr int32_t kCacheIndexMax = 3;

void application_functions(Service *s, IpcReq *req, IpcResp *resp) {
    int64_t data = 0, journal = 0;
    switch (req->cmd) {
    case 20:  // EnsureSaveData(user)
        resp->result = nx::save_ensure(1, req->data);
        out(resp, 0, int64_t(0));  // (missing space)
        break;
    case 22: {  // SetTerminateResult: the game is about to end itself
        const uint32_t r = in<uint32_t>(req, 0);
        LOG("[am] the program will end with error %04u-%04u\n", 2000 + (r & 0x1FF), r >> 9 & 0x1FFF);
        break;
    }
    case 25:  // ExtendSaveData(type, user, size, journal)
        resp->result = nx::save_extend(req->data[0], req->data + 8, in<int64_t>(req, 0x18), in<int64_t>(req, 0x20));
        out(resp, 0, int64_t(0));
        break;
    case 26:  // GetSaveDataSize(type, user)
        resp->result = nx::save_size(req->data[0], req->data + 8, data, journal);
        out(resp, 0, data), out(resp, 8, journal);
        break;
    case 27:  // CreateCacheStorage(index, size, journal)
        resp->result = nx::cache_create(in<uint16_t>(req, 0), in<int64_t>(req, 8), in<int64_t>(req, 16));
        out(resp, 0, uint32_t(0)), out(resp, 8, int64_t(0));  // (which medium lacks space, and how much)
        break;
    case 28:  // GetSaveDataSizeMax
        LOG("[am] GetSaveDataSizeMax: an assumed value\n");
        out(resp, 0, kSaveMax), out(resp, 8, kJournalMax);
        break;
    case 29:  // GetCacheStorageMax
        LOG("[am] GetCacheStorageMax: an assumed value\n");
        out(resp, 0, kCacheIndexMax), out(resp, 8, kCacheMax);
        break;
    case 50: {  // GetPseudoDeviceId: any fixed UUID
        static const uint8_t id[16] = {0x6e, 0x78, 0x72, 0x74, 0, 1, 0x50, 0, 0x80, 0, 0, 0, 0, 0, 0, 1};
        std::memcpy(resp->data, id, 16);
        resp_size(resp, 16);
        break;
    }
    case 123: out(resp, 0, int32_t(-1)); break;                              // GetPreviousProgramIndex: none
    case 150: case 160: resp->copy_handles[resp->ncopy++] = new_event(); break;  // notifications, health warning
    default: return g_application_functions(s, req, resp);
    }
    if (resp->result) LOG("[am] IApplicationFunctions command %u failed: %04u-%04u\n", req->cmd, 2000 + (resp->result & 0x1FF), resp->result >> 9);
}

void common_state(Service *s, IpcReq *req, IpcResp *resp) {
    switch (req->cmd) {
    case 63: resp->copy_handles[resp->ncopy++] = new_event(); break;  // GetHdcpAuthenticationStateChangeEvent
    case 91: out(resp, 0, uint32_t(0x92220008)); break;               // GetCurrentPerformanceConfiguration: as LASRecomp's apm
    default: return g_common_state(s, req, resp);
    }
}

void self_controller(Service *s, IpcReq *req, IpcResp *resp) {
    if (req->cmd == 9) {  // GetLibraryAppletLaunchableEvent: a window of the console can be opened at any time
        resp->copy_handles[resp->ncopy++] = nx_ready_event();
        return;
    }
    if (req->cmd != 91) return g_self_controller(s, req, resp);
    resp->copy_handles[resp->ncopy++] = new_event();  // GetAccumulatedSuspendedTickChangedEvent: this program is never suspended
}
}  // namespace

Service *nx_service_new(const char *name, ServiceHandler h, void *state) {
    if (!std::strcmp(name, "ISelfController")) g_self_controller = h, h = self_controller;
    if (!std::strcmp(name, "IApplicationFunctions")) g_application_functions = h, h = application_functions;
    if (!std::strcmp(name, "ICommonStateGetter")) g_common_state = h, h = common_state;
    if (!std::strcmp(name, "ILibraryAppletCreator")) h = nx_applet_creator;
    return service_new(name, h, state);
}

// time.c fills the clock's shared memory as older SDKs read it. SDK 19 takes the steady clock from another part, at 0xD0: a counter, and from
// 0xD8 on two copies of {offset, scale, shift, lowest and highest correction, the clock's id}, 0x38 bytes each. The time is the
// processor's counter plus a correction between those two. Here the steady clock is that counter, so all that is missing is the
// id; without it the SDK says that the clocks cannot be compared, and the game asks again for ever.
static void (*g_time_mapped)(KSharedMem *);
KSharedMem *nx_time_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle) {
    g_time_mapped = on_map;
    return kernel_create_shared_memory(size, [](KSharedMem *s) {
        g_time_mapped(s);
        auto *m = reinterpret_cast<uint8_t *>(s->guest_addr);
        for (uint32_t copy : {0xD8, 0xD8 + 0x38}) std::memcpy(m + copy + 0x28, m + 0x10, 16);
    }, handle);
}
