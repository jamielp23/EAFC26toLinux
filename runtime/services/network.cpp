// The network services of a console whose connection is switched off. Nothing here ever opens a connection of the host: requests for one
// fail with the console's own error, sockets exist but reach nobody, and names are not found. Results: switchbrew's Error_codes.
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../core/core.hpp"

extern "C" {
#include "ipc.h"
}

namespace {
constexpr uint32_t kWifiOff = 110 | 1111 << 9, kNoSslConnection = 123 | 208 << 9;

template <class T> T in(const IpcReq *r, uint32_t at) {
    T v{};
    if (at + sizeof v <= r->data_size) std::memcpy(&v, r->data + at, sizeof v);
    return v;
}
template <class T> void out(IpcResp *r, uint32_t at, T v) {
    std::memcpy(r->data + at, &v, sizeof v);
    resp_size(r, at + sizeof v);
}
uint8_t *host(const IpcBuf *b) { return reinterpret_cast<uint8_t *>(b->addr); }

// Says once per command that it was answered in general terms only.
void note(const char *service, uint32_t command, const char *answer) {
    static std::mutex lock;
    static std::set<std::pair<std::string, uint32_t>> seen;
    std::lock_guard l(lock);
    if (seen.insert({service, command}).second) LOG("[net] %s command %u: %s\n", service, command, answer);
}

// ---- nifm: requests for a connection
enum RequestState : uint32_t { kFree = 1 };
struct Request { KEvent *changed; uint32_t handles[2]; };

void request(Service *s, IpcReq *req, IpcResp *resp) {
    auto *r = static_cast<Request *>(s->state);
    switch (req->cmd) {
    case 0: out(resp, 0, uint32_t(kFree)); break;  // GetRequestState: refused as soon as it is made
    case 1: resp->result = kWifiOff; break;        // GetResult
    case 2:                                        // GetSystemEventReadableHandles
        for (uint32_t h : r->handles) resp->copy_handles[resp->ncopy++] = h;
        break;
    case 4:  // Submit
        LOG("[net] a connection was asked for: refused, as with Wi-Fi switched off\n");
        pthread_mutex_lock(&g_klock);
        kernel_signal(r->changed);
        pthread_mutex_unlock(&g_klock);
        break;
    case 3: case 5: case 6: case 8: case 9: case 10: case 11: case 12: case 13: case 14: case 15: case 16: case 17: case 18: case 23:
        break;  // Cancel, and what the connection should be like
    default:  // (GetAppletInfo too: with an error the SDK shows no error window)
        note("IRequest", req->cmd, "2110-1111");
        resp->result = kWifiOff;
    }
}

void general_service(Service *, IpcReq *req, IpcResp *resp) {
    switch (req->cmd) {
    case 1: {  // GetClientId
        const IpcBuf *b = out_buf(req, 0);
        const uint32_t id = 1;
        if (b && b->size >= 4) std::memcpy(host(b), &id, 4);
        break;
    }
    case 4: {  // CreateRequest
        auto *r = new Request{};
        uint32_t writable;
        r->changed = kernel_create_event_pair(&writable, &r->handles[0]);
        kernel_create_event_pair(&writable, &r->handles[1]);
        ipc_return_object(resp, service_new("IRequest", request, r));
        break;
    }
    case 17: case 20: case 21: case 22: case 44: case 45: out(resp, 0, uint8_t(0)); break;  // is Wi-Fi/Ethernet on, is a request accepted: no
    default:
        note("IGeneralService", req->cmd, "2110-1111");
        resp->result = kWifiOff;
    }
}

void nifm(Service *, IpcReq *req, IpcResp *resp) {
    if (req->cmd == 4 || req->cmd == 5) ipc_return_object(resp, service_new("IGeneralService", general_service, nullptr));
    else FATAL("the game uses nifm:u command %u\n", req->cmd);
}

// ---- bsd: sockets that reach nobody. Error numbers are Linux's.
enum Error : int { kBadSocket = 9, kAgain = 11, kInvalid = 22, kTooMany = 24, kNotSupported = 95, kUnreachable = 101, kNotConnected = 107, kRefused = 111 };
constexpr int kDatagram = 2, kFirst = 3, kLast = 128;  // (0 to 2 are never sockets on the console either)
constexpr uint16_t kIn = 1, kOut = 4, kClosed = 0x20;
struct Socket { int type; int flags = 0; uint8_t address[16] = {16, 2}; std::map<std::pair<int, int>, std::vector<uint8_t>> options; };
std::map<int, Socket> g_sockets;
std::mutex g_lock;
std::condition_variable g_closed;  // a socket was closed
uint64_t g_closings;

using Clock = std::chrono::steady_clock;

// Waits until `ready` says so, or for that long. Nothing but another thread's close can change the state of a socket here.
template <class F> bool wait(std::unique_lock<std::mutex> &l, int64_t microseconds, F ready) {
    if (microseconds >= 0) return g_closed.wait_for(l, std::chrono::microseconds(microseconds), ready);
    g_closed.wait(l, ready);
    return true;
}
uint16_t state(int fd, uint16_t wanted) {
    const auto s = g_sockets.find(fd);
    if (s == g_sockets.end()) return kClosed;
    return s->second.type == kDatagram ? wanted & kOut : 0;  // (there is always room to send a datagram)
}

int receive(std::unique_lock<std::mutex> &l, int fd, const Socket &s, int flags) {
    if (s.type != kDatagram) return -kNotConnected;
    if ((s.flags & 0x800) || (flags & 0x80)) return -kAgain;  // O_NONBLOCK, MSG_DONTWAIT
    int64_t limit = -1;
    if (auto o = s.options.find({0xFFFF, 0x1006}); o != s.options.end() && o->second.size() >= 16) {  // SO_RCVTIMEO
        int64_t t[2];
        std::memcpy(t, o->second.data(), 16);
        if (t[0] || t[1]) limit = t[0] * 1000000 + t[1];
    }
    const uint64_t before = g_closings;
    return wait(l, limit, [&] { return g_closings != before && !g_sockets.count(fd); }) ? -kBadSocket : -kAgain;
}

bool loopback(const IpcBuf *b) { return b && b->size >= 8 && host(b)[4] == 127; }

int poll(IpcReq *req, std::unique_lock<std::mutex> &l) {
    struct Entry { int fd; uint16_t events, result; };
    const uint32_t n = in<uint32_t>(req, 0);
    const int32_t ms = in<int32_t>(req, 4);
    const IpcBuf *from = in_buf(req, 0), *to = out_buf(req, 0);
    if (n && (!from || !to || from->size / 8 < n || to->size / 8 < n)) return -kInvalid;
    std::vector<Entry> e(n);
    if (n) std::memcpy(e.data(), host(from), n * 8);
    int count = 0;
    wait(l, ms < 0 ? -1 : int64_t(ms) * 1000, [&] {
        count = 0;
        for (Entry &x : e) count += (x.result = x.fd < 0 ? 0 : state(x.fd, x.events)) != 0;
        return count != 0;
    });
    if (n) std::memcpy(host(to), e.data(), n * 8);
    return count;
}

int select(IpcReq *req, std::unique_lock<std::mutex> &l) {
    const int n = in<int32_t>(req, 0);
    const int64_t limit = in<uint8_t>(req, 24) ? -1 : in<int64_t>(req, 8) * 1000000 + in<int64_t>(req, 16);
    uint8_t set[3][128] = {}, result[3][128] = {};  // reading, writing, errors
    if (n < 0 || n > 1024) return -kInvalid;
    for (int i = 0; i < 3; i++)
        if (const IpcBuf *b = in_buf(req, i); b && b->size) std::memcpy(set[i], host(b), std::min<uint64_t>(b->size, 128));
    int count = 0;
    bool bad = false;
    wait(l, limit, [&] {
        count = 0;
        for (int fd = 0; fd < n; fd++)
            for (int i = 0; i < 3; i++) {
                if (!(set[i][fd / 8] >> (fd % 8) & 1)) continue;
                const uint16_t s = state(fd, i == 1 ? kOut : kIn);
                bad |= s == kClosed;
                if (s == kOut) result[i][fd / 8] |= 1 << (fd % 8), count++;
            }
        return bad || count;
    });
    if (bad) return -kBadSocket;
    for (int i = 0; i < 3; i++)
        if (const IpcBuf *b = out_buf(req, i); b && b->size) std::memcpy(host(b), result[i], std::min<uint64_t>(b->size, 128));
    return count;
}

// Returns the value, or the error as a negative number.
int socket_command(IpcReq *req, IpcResp *resp) {
    std::unique_lock l(g_lock);
    const int fd = in<int32_t>(req, 0);
    if (req->cmd == 2) {  // Socket(domain, type, protocol)
        const int type = in<int32_t>(req, 4);
        for (int i = kFirst; i < kLast; i++)
            if (!g_sockets.count(i)) {
                Socket &s = g_sockets[i];
                s.type = type & 0xF, s.flags = type & 0x20000000 ? 0x800 : 0;  // (SOCK_NONBLOCK)
                LOG("[net] socket %d, type %d\n", i, s.type);
                return i;
            }
        return -kTooMany;
    }
    if (req->cmd == 5) return select(req, l);
    if (req->cmd == 6) return poll(req, l);
    if (req->cmd == 23 || req->cmd == 40) return g_sockets.clear(), g_closings++, g_closed.notify_all(), 0;  // ShutdownAllSockets
    const auto at = g_sockets.find(fd);
    if (at == g_sockets.end()) return -kBadSocket;
    Socket &s = at->second;
    const IpcBuf *a = in_buf(req, 0), *b = out_buf(req, 0);
    switch (req->cmd) {
    case 8: case 9: return receive(l, fd, s, in<int32_t>(req, 4));  // Recv, RecvFrom
    case 25: return receive(l, fd, s, 0);                           // Read
    case 10: case 24: return s.type == kDatagram ? -kUnreachable : -kNotConnected;  // Send, Write
    case 11: return loopback(in_buf(req, 1)) ? -kRefused : -kUnreachable;           // SendTo
    case 12: {  // Accept
        if (s.type == kDatagram) return -kNotSupported;
        if (s.flags & 0x800) return -kAgain;
        const uint64_t before = g_closings;
        wait(l, -1, [&] { return g_closings != before && !g_sockets.count(fd); });
        return -kBadSocket;
    }
    case 13:  // Bind
        if (!a || a->size < 8) return -kInvalid;
        std::memcpy(s.address, host(a), std::min<uint64_t>(a->size, 16));
        if (!s.address[2] && !s.address[3]) s.address[2] = 0xC0, s.address[3] = uint8_t(fd);  // (port 0: any)
        return 0;
    case 14:  // Connect
        note("bsd:u", 14, "nobody can be reached");
        return loopback(a) ? -kRefused : -kUnreachable;
    case 15: case 22: return -kNotConnected;  // GetPeerName, Shutdown
    case 16:                                  // GetSockName
        if (b) std::memcpy(host(b), s.address, std::min<uint64_t>(b->size, 16));
        out(resp, 8, uint32_t(16));
        return 0;
    case 17: {  // GetSockOpt(socket, level, name)
        const auto o = s.options.find({in<int32_t>(req, 4), in<int32_t>(req, 8)});
        const uint64_t n = b ? std::min<uint64_t>(b->size, o == s.options.end() ? 4 : o->second.size()) : 0;
        if (n) std::memset(host(b), 0, n);
        if (n && o != s.options.end()) std::memcpy(host(b), o->second.data(), n);
        out(resp, 8, uint32_t(n));
        return 0;
    }
    case 21:  // SetSockOpt(socket, level, name)
        if (a && a->size <= 256) s.options[{in<int32_t>(req, 4), in<int32_t>(req, 8)}].assign(host(a), host(a) + a->size);
        return 0;
    case 18: return s.type == kDatagram ? -kNotSupported : 0;  // Listen
    case 20: {                                                 // Fcntl: get or set flags
        const int what = in<int32_t>(req, 4);
        if (what == 3) return s.flags;
        if (what != 4) return -kInvalid;
        s.flags = in<int32_t>(req, 8) & 0x800;
        return 0;
    }
    case 26: return g_sockets.erase(at), g_closings++, g_closed.notify_all(), 0;  // Close
    default: note("bsd:u", req->cmd, "not supported"); return -kNotSupported;
    }
}

// ---- ssl: contexts can be set up; there is nothing to shake hands with
void ssl_connection(Service *, IpcReq *req, IpcResp *resp) {
    switch (req->cmd) {
    case 0: out(resp, 0, int32_t(-1)); break;  // SetSocketDescriptor: no second socket that the SDK would have to close
    case 1: case 2: case 3: case 17: case 20: case 22: case 26: case 30: case 34: break;  // settings
    default:
        note("ISslConnection", req->cmd, "2123-0208");
        resp->result = kNoSslConnection;
    }
}
void ssl_context(Service *, IpcReq *req, IpcResp *resp) {
    static uint64_t id;
    switch (req->cmd) {
    case 0: case 6: case 7: case 9: case 11: break;  // SetOption, removals, AddPolicyOid
    case 1: case 3: out(resp, 0, uint32_t(0)); break;  // GetOption, GetConnectionCount
    case 2: ipc_return_object(resp, service_new("ISslConnection", ssl_connection, nullptr)); break;
    case 4: case 5: case 8: case 10: case 12: out(resp, 0, uint64_t(__atomic_add_fetch(&id, 1, __ATOMIC_RELAXED))); break;  // imports: a number
    default:
        note("ISslContext", req->cmd, "2123-0208");
        resp->result = kNoSslConnection;
    }
}
}  // namespace

SERVICE("nifm:u", nifm_u) { nifm(s, req, resp); }

SERVICE("bsd:u", bsd_u) {
    if (req->cmd == 0 || req->cmd == 33) return out(resp, 0, uint64_t(0));  // RegisterClient
    if (req->cmd == 1) return;                                              // StartMonitoring
    const int r = socket_command(req, resp);
    out(resp, 0, int32_t(r < 0 ? -1 : r)), out(resp, 4, int32_t(r < 0 ? -r : 0));
}

SERVICE("sfdnsres", sfdnsres) {
    switch (req->cmd) {
    case 2: case 3: case 6: case 7:  // by name, by address: two errors ("try again" and EAGAIN) and the size of the answer
        note("sfdnsres", req->cmd, "name not found");
        out(resp, 0, int32_t(2)), out(resp, 4, int32_t(kAgain)), out(resp, 8, uint32_t(0));
        break;
    case 10: case 11: case 12: case 13:  // the same with options: the size comes first
        note("sfdnsres", req->cmd, "name not found");
        out(resp, 0, uint32_t(0)), out(resp, 4, int32_t(2)), out(resp, 8, int32_t(kAgain));
        break;
    case 8: out(resp, 0, uint32_t(1)); break;  // GetCancelHandleRequest
    case 9: break;                             // CancelRequest
    case 14: out(resp, 0, int32_t(0)); break;  // ResolverSetOptionRequest
    default: FATAL("the game uses sfdnsres command %u\n", req->cmd);
    }
}

SERVICE("ssl", ssl) {
    switch (req->cmd) {
    case 0: ipc_return_object(resp, service_new("ISslContext", ssl_context, nullptr)); break;
    case 1: case 6: out(resp, 0, uint32_t(0)); break;  // GetContextCount, FlushSessionCache
    case 5: case 9: break;                             // SetInterfaceVersion, ClearTls12FallbackFlag
    default:
        note("ssl", req->cmd, "2123-0208");
        resp->result = kNoSslConnection;
    }
}

SERVICE("csrng", csrng) {
    if (req->cmd) FATAL("the game uses csrng command %u\n", req->cmd);
    const IpcBuf *b = out_buf(req, 0);
    static std::random_device random;
    static std::mutex lock;
    std::lock_guard l(lock);
    for (uint64_t i = 0; b && i < b->size; i++) host(b)[i] = uint8_t(random());
}
