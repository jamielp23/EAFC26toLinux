// The console's own windows ("library applets") that a game can open: which player, an error, the controllers, a keyboard. None is drawn
// here. The runtime answers at once as a player would, and says so in the log: the one local player is chosen, errors and the
// controllers are confirmed, everything else is cancelled. Commands and layouts: switchbrew's Applet_Manager_services, libnx (psel.h).
#include <cstring>
#include <memory>
#include <vector>

#include "answer.hpp"

extern "C" {
extern const uint8_t g_user_id[16];
void nx_object_in(int i, Service *s);
void nx_applet_creator(Service *s, IpcReq *req, IpcResp *resp);
uint32_t nx_ready_event();
}

namespace {
constexpr uint32_t kNoData = 128 | 2 << 9, kCancelled = 128 | 22 << 9, kOutside = 128 | 503 << 9, kInvalid = 128 | 500 << 9, kCancelledByUser = 124 | 1 << 9;
using Data = std::shared_ptr<std::vector<uint8_t>>;
thread_local Service *g_object;  // the first object that came with the request

struct Event {
    uint32_t writable, readable;
    KEvent *e = kernel_create_event_pair(&writable, &readable);
    void signal() {
        pthread_mutex_lock(&g_klock);
        kernel_signal(e);
        pthread_mutex_unlock(&g_klock);
    }
};

void accessor(Service *s, IpcReq *req, IpcResp *resp) {
    auto &data = **static_cast<Data *>(s->state);
    if (req->cmd == 0) return out(resp, 0, int64_t(data.size()));  // GetSize
    if (req->cmd != 10 && req->cmd != 11) FATAL("the game uses IStorageAccessor command %u\n", req->cmd);
    const uint64_t at = in<uint64_t>(req, 0);
    const IpcBuf *b = req->cmd == 10 ? in_buf(req, 0) : out_buf(req, 0);
    if (!b || !b->size) return;
    if (at > data.size() || b->size > data.size() - at) resp->result = kOutside;
    else if (req->cmd == 10) std::memcpy(data.data() + at, host(b), b->size);
    else std::memcpy(host(b), data.data() + at, b->size);
}
void drop(Service *s) { delete static_cast<Data *>(s->state); }
void storage(Service *s, IpcReq *req, IpcResp *resp);
Service *with(const char *name, ServiceHandler h, const Data &d) {
    Service *s = service_new(name, h, new Data(d));
    s->on_close = drop;
    return s;
}
void storage(Service *s, IpcReq *req, IpcResp *resp) {
    if (req->cmd == 0) ipc_return_object(resp, with("IStorageAccessor", accessor, *static_cast<Data *>(s->state)));  // Open
    else FATAL("the game uses IStorage command %u of an applet\n", req->cmd);
}

enum Id : uint32_t { kController = 0x0C, kError = 0x0E, kPlayerSelect = 0x10 };
struct Applet {
    uint32_t id;
    std::vector<Data> in, out;  // (in[0]: the arguments that all have in common)
    Event changed, output, interactive;
    uint32_t result = 0;
    bool done = false;
};

template <class T> void put(std::vector<uint8_t> &d, uint32_t at, const T &v) { std::memcpy(d.data() + at, &v, sizeof v); }

void run(Applet &a) {
    const std::vector<uint8_t> none, &settings = a.in.size() > 1 ? *a.in[1] : none;
    uint32_t first = 0;
    if (settings.size() >= 4) std::memcpy(&first, settings.data(), 4);
    if (a.id == kPlayerSelect) {  // {result, the player's id}
        auto d = std::make_shared<std::vector<uint8_t>>(0x18);
        if (first == 0) std::memcpy(d->data() + 8, g_user_id, 16), LOG("[applet] which player: the local one\n");
        else put(*d, 0, kCancelledByUser), LOG("[applet] player window, kind %u: cancelled\n", first);
        a.out.push_back(d);
    } else if (a.id == kController) {  // {players, the chosen one, result}
        auto d = std::make_shared<std::vector<uint8_t>>(12);
        put(*d, 0, uint8_t(1));
        a.out.push_back(d);
        LOG("[applet] controllers: one, for the first player\n");
    } else if (a.id == kError) {
        char bytes[3 * 32 + 1] = "";
        for (size_t i = 0; i < settings.size() && i < 32; i++) std::snprintf(bytes + 3 * i, 4, " %02x", settings[i]);
        LOG("[applet] the game shows an error:%s\n", bytes);
    } else {
        LOG("[applet] window %#x: cancelled\n", a.id);
        a.result = kCancelled;
    }
    a.done = true;
    if (!a.out.empty()) a.output.signal();
    a.changed.signal();
}

void applet(Service *s, IpcReq *req, IpcResp *resp) {
    auto &a = *static_cast<Applet *>(s->state);
    const auto give = [&](const Event &e) { resp->copy_handles[resp->ncopy++] = e.readable; };
    switch (req->cmd) {
    case 0: give(a.changed); break;                    // GetAppletStateChangedEvent
    case 1: out(resp, 0, uint8_t(a.done)); break;      // IsCompleted
    case 10: if (!a.done) run(a); break;               // Start
    case 20: case 25: case 50: case 60: case 150: break;  // RequestExit, Terminate, and how it shares the console with the game
    case 30: resp->result = a.result; break;           // GetResult
    case 100: case 102: case 103:                      // PushInData, PushExtraStorage, PushInteractiveInData
        if (!g_object || g_object->handler != storage) resp->result = kInvalid;
        else if (req->cmd == 100) a.in.push_back(*static_cast<Data *>(g_object->state));
        break;
    case 101:                                          // PopOutData
        if (a.out.empty()) resp->result = kNoData;
        else ipc_return_object(resp, with("IStorage", storage, a.out.front())), a.out.erase(a.out.begin());
        break;
    case 104: resp->result = kNoData; break;           // PopInteractiveOutData
    case 105: give(a.output); break;
    case 106: give(a.interactive); break;
    case 110: out(resp, 0, uint8_t(0)); break;         // NeedsToExitProcess
    case 120: out(resp, 0, a.id), out(resp, 4, uint32_t(0)); break;  // GetLibraryAppletInfo
    default: FATAL("the game uses ILibraryAppletAccessor command %u\n", req->cmd);
    }
}
}  // namespace

// ipc.c tells us which object a request carries (tests/support/runtime_build.py)
void nx_object_in(int i, Service *s) { if (!i) g_object = s; }

uint32_t nx_ready_event() {
    Event e;
    e.signal();
    return e.readable;
}

void nx_applet_creator(Service *, IpcReq *req, IpcResp *resp) {
    switch (req->cmd) {
    case 0: case 3: {  // CreateLibraryApplet(which, how)
        auto *a = new Applet{};
        a->id = in<uint32_t>(req, 0);
        Service *s = service_new("ILibraryAppletAccessor", applet, a);
        s->on_close = [](Service *x) { delete static_cast<Applet *>(x->state); };
        ipc_return_object(resp, s);
        break;
    }
    case 2: out(resp, 0, uint8_t(0)); break;  // AreAnyLibraryAppletsLeft
    case 10: {  // CreateStorage(size)
        const int64_t size = in<int64_t>(req, 0);
        if (size <= 0 || size > 0x4000000) resp->result = kInvalid;
        else ipc_return_object(resp, with("IStorage", storage, std::make_shared<std::vector<uint8_t>>(size)));
        break;
    }
    default: FATAL("the game uses ILibraryAppletCreator command %u\n", req->cmd);
    }
}
