// Commands that LASRecomp's services answer with an empty "success", though the caller expects something. am.c is compiled with
// service_new renamed to nx_service_new, so its objects pass through here; everything else goes to the original.
#include <cstring>

#include "../core/core.hpp"

extern "C" {
#include "ipc.h"
Service *nx_service_new(const char *name, ServiceHandler h, void *state);
}

namespace {
ServiceHandler g_self_controller;

void self_controller(Service *s, IpcReq *req, IpcResp *resp) {
    if (req->cmd != 91) return g_self_controller(s, req, resp);
    static const uint32_t event = [] {  // GetAccumulatedSuspendedTickChangedEvent: this program is never suspended
        uint32_t writable, readable;
        kernel_create_event_pair(&writable, &readable);
        return readable;
    }();
    resp->copy_handles[resp->ncopy++] = event;
}
}  // namespace

Service *nx_service_new(const char *name, ServiceHandler h, void *state) {
    if (!std::strcmp(name, "ISelfController")) g_self_controller = h, h = self_controller;
    return service_new(name, h, state);
}
