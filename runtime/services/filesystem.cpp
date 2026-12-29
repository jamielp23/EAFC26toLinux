// The file system service. LASRecomp's expects the folders of Link's Awakening; FC 26's own is still to be written.
#include "../core/core.hpp"

extern "C" {
#include "ipc.h"

SERVICE("fsp-srv", fsp_srv) {
    if (req->cmd == 1) return;  // SetCurrentProcess
    if (req->cmd == 1005) {     // GetGlobalAccessLogMode: no log
        resp_size(resp, 4);
        return;
    }
    (void)s;
    FATAL("the game opens its files (fsp-srv command %u), which the runtime cannot do yet\n", req->cmd);
}
}
