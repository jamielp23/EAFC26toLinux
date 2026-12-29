// acc:u0: a console with one local player, who has no Nintendo Account. Offline that player can do everything; whatever needs the online
// account fails with the console's own result for that case. In front of LASRecomp's acc.c. Commands: switchbrew's Account_services.
#include <cstring>

#include "answer.hpp"

extern "C" {
extern const uint8_t g_user_id[16];
void nx_acc_rest(Service *s, IpcReq *req, IpcResp *resp);
uint32_t nx_ready_event();
}

namespace {
constexpr uint32_t kNoOnlineAccount = 124 | 200 << 9;  // NetworkServiceAccountRegistrationRequired

void async(Service *, IpcReq *req, IpcResp *resp) {  // IAsyncContext: over as soon as it began
    switch (req->cmd) {
    case 0: resp->copy_handles[resp->ncopy++] = nx_ready_event(); break;  // GetSystemEvent
    case 1: break;                                                       // Cancel
    case 2: out(resp, 0, uint8_t(1)); break;                             // HasDone
    case 3: resp->result = kNoOnlineAccount; break;                      // GetResult
    default: FATAL("the game uses IAsyncContext command %u\n", req->cmd);
    }
}
void manager(Service *, IpcReq *req, IpcResp *resp) {  // IManagerForApplication
    LOG("[acc] the player's online account, command %u: there is none (2124-0200)\n", req->cmd);
    resp->result = kNoOnlineAccount;
}

}  // namespace

SERVICE("acc:u0", acc) {
    switch (req->cmd) {
    case 51: case 52: {  // TrySelectUserWithoutInteraction(must have an online account): the only player there is
        const bool online = in<uint8_t>(req, 0);
        LOG("[acc] which player%s: %s\n", online ? ", with an online account" : "", online ? "none" : "the local one");
        if (!online) std::memcpy(resp->data, g_user_id, 16);
        resp_size(resp, 16);
        break;
    }
    case 101: ipc_return_object(resp, service_new("IManagerForApplication", manager, nullptr)); break;
    case 102: case 103: ipc_return_object(resp, service_new("IAsyncContext", async, nullptr)); break;  // is the online account in order?
    case 131: out(resp, 0, uint32_t(0)); break;  // ListOpenContextStoredUsers (none in the list)
    case 160: break;                             // InitializeApplicationInfoV2
    default: nx_acc_rest(s, req, resp);
    }
}
