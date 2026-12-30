// The controller. The SDK reads controllers from memory that the console's `hid` service fills; this fills it, with one Pro Controller for the
// first player. Layout: switchbrew's HID_Shared_Memory. Its buttons are pressed at given times (--press), and by hand in the window (--window).
// Commands that need nothing of their own go on to LASRecomp's service (its hid_set.c, renamed when the runtime is built).
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#include "../core/window.hpp"
#include "../graphics/graphics.hpp"
#include "answer.hpp"

extern "C" {
void nx_hid_rest(Service *s, IpcReq *req, IpcResp *resp);
extern KSharedMem *g_hid_shmem;
}

namespace {
constexpr uint32_t kProController = 1, kConnected = 1, kWired = 2;
constexpr uint64_t kPads = 0x9A00, kLists[] = {0x28, 0x378, 0x6C8, 0xA18, 0xD68, 0x1408};  // one list of states for each style; the last: any
constexpr uint64_t kEntries = 17, kEntry = 0x30, kHeader = 0x20;
std::atomic<uint32_t> g_styles{0x1F};  // those that the game supports
std::mutex g_lock;
std::vector<std::pair<uint32_t, uint32_t>> g_events;  // (whose, handle): a controller came, went, or changed its style

constexpr const char *kNames[] = {"A", "B", "X", "Y", "LSTICK", "RSTICK", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};
struct Press { double first, every; uint64_t buttons; std::string name; };
std::vector<Press> g_presses;

template <class T> void put(uint8_t *at, T v) { __atomic_store_n(reinterpret_cast<T *>(at), v, __ATOMIC_RELEASE); }

void add_state(uint8_t *list, uint64_t number, const nx::WindowInput &now, uint32_t attributes) {
    const uint64_t at = number % kEntries;
    uint8_t *e = list + kHeader + at * kEntry;
    put<uint64_t>(e, number), put<uint64_t>(e + 8, number), put<uint64_t>(e + 16, now.buttons);
    for (int i = 0; i < 4; i++) put<int32_t>(e + 24 + 4 * i, now.stick[i]);
    put<uint32_t>(e + 40, attributes);
    put<uint64_t>(list + 8, kEntries), put<uint64_t>(list + 16, at), put<uint64_t>(list + 24, std::min(number, kEntries - 1));
}

uint64_t pressed(double now) {
    static uint64_t before;
    uint64_t all = 0;
    std::string names;
    for (const Press &p : g_presses) {
        double since = now - p.first;
        if (p.every > 0 && since > 0) since -= p.every * double(uint64_t(since / p.every));
        if (since >= 0 && since < 0.15) all |= p.buttons, names += " " + p.name;
    }
    if (all && all != before) LOG("[pad] at %.0f s:%s\n", now, names.c_str()), nx::graphics_picture_after(2);
    return before = all;
}

// What is pressed by hand, for the report
void by_hand(double now, uint64_t buttons) {
    static uint64_t before;
    static int lines;
    if (const uint64_t down = buttons & ~before & 0xFFFF; down && lines++ < 400) {
        std::string names;
        for (int i = 0; i < 16; i++) if (down >> i & 1) names += std::string(" ") + kNames[i];
        LOG("[pad] by hand at %.1f s:%s\n", now, names.c_str());
    }
    before = buttons;
}

void fill() {
    const uint64_t begin = plat_now_ns();
    for (uint64_t number = 1;; number++, usleep(5000)) {
        auto *pad = reinterpret_cast<uint8_t *>(g_hid_shmem->guest_addr + kPads);
        const bool here = g_styles & kProController;
        nx::WindowInput now;
        if (here) {
            const double at = double(plat_now_ns() - begin) / 1e9;
            now = nx::window_input();
            by_hand(at, now.buttons), now.buttons |= pressed(at);
        }
        if (number == 1) {
            put<uint32_t>(pad + 0x4, 0);  // both halves belong together
            put<uint32_t>(pad + 0x8, 0), put<uint32_t>(pad + 0xC, 0xFF2D2D2D), put<uint32_t>(pad + 0x10, 0xFFE6E6E6);  // its colours
            put<uint32_t>(pad + 0x4188, 1);         // what it is: a Pro Controller
            put<uint64_t>(pad + 0x4190, 7ull << 3);  // on a cable, charged
            for (int i = 0; i < 3; i++) put<uint32_t>(pad + 0x419C + 4 * i, 4);
        }
        add_state(pad + kLists[0], number, now, here ? kConnected | kWired : 0);
        add_state(pad + kLists[5], number, now, here ? kConnected | kWired : 0);
        for (int i = 1; i < 5; i++) add_state(pad + kLists[i], number, {}, 0);
        put<uint32_t>(pad, here ? kProController : 0);  // (last: from here on it is there)
    }
}

// Vibration: the game can set it up and use it; nothing shakes yet. A handle's bytes: kind of controller, whose, which side.
void vibration_devices(Service *, IpcReq *req, IpcResp *) {
    if (req->cmd) FATAL("the game uses IActiveVibrationDeviceList command %u\n", req->cmd);  // (0: ActivateVibrationDevice)
}
bool shakes(uint32_t handle) { return (handle >> 8 & 0xFF) == 0 && (handle >> 16 & 0xFF) < 2 && g_styles & kProController; }

void tell() {
    std::lock_guard l(g_lock);
    pthread_mutex_lock(&g_klock);
    for (const auto &[who, h] : g_events)
        if (KObject *o = handle_get(h); o && !who) kernel_signal(o);
    pthread_mutex_unlock(&g_klock);
}
}  // namespace

// "30:A,45+10:PLUS": A after 30 seconds, + after 45 seconds and then every 10. Counted from the moment the game has a controller.
bool nx::controller_presses(const char *text) {
    for (const char *p = text; *p;) {
        char *end;
        Press n{std::strtod(p, &end), 0, 0, {}};
        if (end == p) return false;
        if (*end == '+') p = end + 1, n.every = std::strtod(p, &end);
        if (*end != ':') return false;
        p = end + 1;
        n.name.assign(p, std::strcspn(p, ",")), p += n.name.size();
        for (int i = 0; i < 16; i++)
            if (n.name == kNames[i]) n.buttons = 1ull << i;
        if (!n.buttons) return false;
        g_presses.push_back(n);
        if (*p == ',') p++;
    }
    return true;
}

// Called by LASRecomp's hid_set.c once the game has mapped the memory.
extern "C" void nx_hid_mapped(KSharedMem *) {
    static std::once_flag once;
    std::call_once(once, [] {
        LOG("[pad] a Pro Controller for the first player\n");
        std::thread(fill).detach();
    });
}

SERVICE("hid", hid) {
    switch (req->cmd) {
    case 100: g_styles = in<uint32_t>(req, 0), LOG("[pad] the game takes controllers of the styles %x\n", g_styles.load()), tell(); break;
    case 101: out(resp, 0, g_styles.load()); break;
    case 106: {  // AcquireNpadStyleSetUpdateEventHandle(whose)
        uint32_t writable, readable;
        kernel_create_event_pair(&writable, &readable);
        { std::lock_guard l(g_lock); g_events.push_back({in<uint32_t>(req, 0), readable}); }
        resp->copy_handles[resp->ncopy++] = readable;
        tell();
        break;
    }
    case 108: out(resp, 0, uint64_t(in<uint32_t>(req, 0) ? 0 : 1)); break;  // GetPlayerLedPattern: the first light
    case 200: {  // GetVibrationDeviceInfo: its kind (1: the console's usual one), its place (1 left, 2 right)
        const uint32_t side = in<uint32_t>(req, 0) >> 16 & 0xFF;
        out(resp, 0, uint32_t(1)), out(resp, 4, side < 2 ? side + 1 : 0);
        break;
    }
    case 203: ipc_return_object(resp, service_new("IActiveVibrationDeviceList", vibration_devices, nullptr)); break;  // CreateActiveVibrationDeviceList
    case 211: out(resp, 0, uint8_t(shakes(in<uint32_t>(req, 0)))); break;  // IsVibrationDeviceMounted
    default: nx_hid_rest(s, req, resp);
    }
}
