// The window (--window), the keyboard and the controllers, through SDL 2, which is loaded only when a window is asked for. Its library has kept
// the same binary interface for years, so the few functions used are declared here and nothing but the library itself has to be installed.
// All of SDL runs on one thread. What it draws into the window is in graphics/vulkan.cpp.
#include "window.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <future>
#include <mutex>
#include <thread>

#include "core.hpp"

namespace nx {
namespace {
struct Sdl {
    int (*Init)(uint32_t);
    const char *(*GetError)();
    int (*SetHint)(const char *, const char *);
    void *(*CreateWindow)(const char *, int, int, int, int, uint32_t);
    int (*SetWindowFullscreen)(void *, uint32_t);
    void (*RaiseWindow)(void *);
    int (*PollEvent)(void *);
    const uint8_t *(*GetKeyboardState)(int *);
    int (*NumJoysticks)();
    int (*IsGameController)(int);
    void *(*GameControllerOpen)(int);
    void (*GameControllerClose)(void *);
    int (*GameControllerGetAttached)(void *);
    const char *(*GameControllerName)(void *);
    uint8_t (*GameControllerGetButton)(void *, int);
    int16_t (*GameControllerGetAxis)(void *, int);
    int (*Vulkan_GetInstanceExtensions)(void *, unsigned *, const char **);
    int (*Vulkan_CreateSurface)(void *, void *, uint64_t *);
} sdl;
void *g_window;
std::atomic<bool> g_closed{false};
std::mutex g_lock;
WindowInput g_input;
std::promise<uint64_t> *g_surface_wanted;  // (under g_lock)
void *g_instance;

bool load(std::string &why) {
    void *h = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!h) { why = "libSDL2-2.0.so.0 is missing (package libsdl2-2.0-0)"; return false; }
    bool all = true;
    const auto get = [&](auto &f, const char *name) {
        f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(h, (std::string("SDL_") + name).c_str()));
        if (!f) why = std::string("SDL has no ") + name, all = false;
    };
#define GET(n) get(sdl.n, #n)
    GET(Init), GET(GetError), GET(SetHint), GET(CreateWindow), GET(SetWindowFullscreen), GET(RaiseWindow), GET(PollEvent), GET(GetKeyboardState), GET(NumJoysticks), GET(IsGameController);
    GET(GameControllerOpen), GET(GameControllerClose), GET(GameControllerGetAttached), GET(GameControllerName), GET(GameControllerGetButton), GET(GameControllerGetAxis);
    GET(Vulkan_GetInstanceExtensions), GET(Vulkan_CreateSurface);
#undef GET
    return all;
}

// SDL's numbers for keys (by place, as on a US keyboard) and the console's buttons, sticks: 16-19 left, up, right, down; 20-23 the right one
constexpr struct { uint8_t key, button; } kKeys[] = {
    {40, 0}, {15, 0}, {42, 1}, {41, 1}, {14, 1}, {12, 2}, {13, 3},   // Return and L: A; Backspace, Escape and K: B; I: X; J: Y
    {20, 6}, {8, 7}, {30, 8}, {32, 9}, {19, 10}, {16, 11},           // Q: L; E: R; 1: ZL; 3: ZR; P: +; M: -
    {9, 4}, {10, 5}, {80, 12}, {82, 13}, {79, 14}, {81, 15},         // F, G: the sticks pressed; arrows
    {4, 16}, {26, 17}, {7, 18}, {22, 19}, {92, 20}, {96, 21}, {94, 22}, {90, 23}};  // W, A, S, D; 8, 4, 2, 6 of the number pad
constexpr uint8_t kPad[] = {0, 1, 2, 3, 11, 255, 10, 4, 5, 6, 7, 13, 15, 12, 14};  // SDL's buttons of a controller, by their letters

void run(std::promise<std::string> *opened) {
    sdl.SetHint("SDL_NO_SIGNAL_HANDLERS", "1");  // (the runtime has its own)
    // In a container there is no udev to ask for controllers: SDL is to look in /dev/input itself
    if (!access("/run/.containerenv", F_OK) || !access("/.dockerenv", F_OK)) setenv("SDL_JOYSTICK_DISABLE_UDEV", "1", 0);
    if (sdl.Init(0x20)) { opened->set_value(std::string("no display: ") + sdl.GetError()); return; }
    constexpr uint32_t kVulkan = 0x10000000, kResizable = 0x20;
    constexpr int kCentre = 0x2FFF0000;
    g_window = sdl.CreateWindow("EAFC26toLinux", kCentre, kCentre, 1280, 720, kVulkan | kResizable);
    if (!g_window) { opened->set_value(sdl.GetError()); return; }
    const bool pads_on = !sdl.Init(0x2000);
    if (!pads_on) LOG("[window] no controllers: %s\n", sdl.GetError());
    sdl.RaiseWindow(g_window);
    opened->set_value({});
    std::vector<void *> pads;
    int joysticks = 0;
    bool full = false, full_key = false;
    for (;; usleep(4000)) {
        alignas(8) uint8_t event[128];
        while (sdl.PollEvent(event)) {
            uint32_t type;
            std::memcpy(&type, event, 4);
            if (type == 0x100 && !g_closed.exchange(true)) LOG("[window] closed\n");
        }
        if (pads_on && sdl.NumJoysticks() != joysticks) {
            for (void *p : pads) sdl.GameControllerClose(p);
            pads.clear(), joysticks = sdl.NumJoysticks();
            for (int i = 0; i < joysticks; i++)
                if (void *p = sdl.IsGameController(i) ? sdl.GameControllerOpen(i) : nullptr) {
                    const char *name = sdl.GameControllerName(p);
                    LOG("[window] controller: %s\n", name ? name : "without a name"), pads.push_back(p);
                }
        }
        WindowInput now;
        int count = 0;
        const uint8_t *keys = sdl.GetKeyboardState(&count);
        const auto key = [&](int k) { return k < count && keys[k]; };
        for (const auto &k : kKeys) if (key(k.key)) now.buttons |= 1ull << k.button;
        for (void *p : pads) {
            if (!sdl.GameControllerGetAttached(p)) continue;
            for (int i = 0; i < int(std::size(kPad)); i++) if (kPad[i] < 24 && sdl.GameControllerGetButton(p, i)) now.buttons |= 1ull << kPad[i];
            for (int i = 0; i < 2; i++) if (sdl.GameControllerGetAxis(p, 4 + i) > 8000) now.buttons |= 1ull << (8 + i);
            for (int i = 0; i < 4; i++) {
                const int v = sdl.GameControllerGetAxis(p, i) * (i & 1 ? -1 : 1);  // (up is positive on the console)
                if (std::abs(v) > std::abs(now.stick[i])) now.stick[i] = std::clamp(v, -32767, 32767);
            }
        }
        for (int i = 0; i < 4; i++) {  // keys push a stick all the way; a pushed stick is a button, too
            const int less = i < 2 ? (i ? 19 : 16) : i == 3 ? 23 : 20, more = i < 2 ? (i ? 17 : 18) : i == 3 ? 21 : 22;
            if (now.buttons >> less & 1) now.stick[i] = -32767;
            if (now.buttons >> more & 1) now.stick[i] = 32767;
            if (now.stick[i] < -16000) now.buttons |= 1ull << less;
            if (now.stick[i] > 16000) now.buttons |= 1ull << more;
        }
        if (key(68) != full_key && (full_key = key(68))) sdl.SetWindowFullscreen(g_window, (full = !full) ? 0x1001 : 0);  // F11
        std::lock_guard l(g_lock);
        g_input = now;
        if (g_surface_wanted) {
            uint64_t s = 0;
            if (!sdl.Vulkan_CreateSurface(g_window, g_instance, &s)) LOG("[window] %s\n", sdl.GetError());
            g_surface_wanted->set_value(s), g_surface_wanted = nullptr;
        }
    }
}
}  // namespace

bool window_open(std::string &why) {
    if (!load(why)) return false;
    std::promise<std::string> opened;
    auto answer = opened.get_future();
    std::thread(run, &opened).detach();
    why = answer.get();
    return why.empty();
}
std::vector<const char *> window_extensions() {
    unsigned n = 0;
    if (!g_window || !sdl.Vulkan_GetInstanceExtensions(g_window, &n, nullptr)) return {};
    std::vector<const char *> all(n);
    if (!sdl.Vulkan_GetInstanceExtensions(g_window, &n, all.data())) return {};
    return all;
}
uint64_t window_surface(void *instance) {
    if (!g_window) return 0;
    std::promise<uint64_t> made;
    auto answer = made.get_future();
    { std::lock_guard l(g_lock); g_instance = instance, g_surface_wanted = &made; }
    return answer.get();
}
WindowInput window_input() { std::lock_guard l(g_lock); return g_input; }
bool window_closed() { return g_closed; }
}  // namespace nx
