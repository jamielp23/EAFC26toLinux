// Starts the translated game: loads its modules, builds the process, and runs the SDK's entry point (nn::init::Start), as the
// console's rtld does. Says on stderr what happens; the program ends at the first thing the runtime does not have.
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>

#include "../graphics/graphics.hpp"
#include "../graphics/vulkan.hpp"
#include "../services/files.hpp"
#include "core.hpp"
#include "window.hpp"

namespace nx {
namespace {
std::vector<uint8_t> contents(const char *path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw LoadError(std::string(path) + ": cannot be read");
    return {(std::istreambuf_iterator<char>(f)), {}};
}

void initialise(Cpu *c, const char *name) {
    for (const Module *m : g_loader.modules())
        if (m->name == name) run_initialisers(c, *m);
}

// What rtld hands to nn::init::Start. The roles of the first two are LASRecomp's finding for an older SDK, which had no third.
void callback(Cpu *c, int number) {
    LOG("[start] nn::init::Start calls its function %d, from %s\n", number, describe(c->x[30]).c_str());
    if (number == 1) initialise(c, "sdk");
    if (number == 2) initialise(c, "main");
    LOG("[start] function %d done\n", number);
}

// A module announces itself to the SDK's C library with the borders of its parts. Seen with FC 26's main, whose values fit together
// only like this: start, end, .tdata start, end, alignment (as a number, but relative to the module's start), .tdata start + alignment,
// then the same for .tbss, continued on the stack. The SDK's function runs afterwards as always.
void watch_init_dso(Cpu *c) {
    static const uint64_t real = g_loader.find("__nnmusl_init_dso");
    uint64_t a[14];
    for (int i = 0; i < 14; i++) a[i] = i < 8 ? c->x[i] : LD64(c->sp + (i - 8) * 8);
    const Module *m = nullptr;
    for (const Module *i : g_loader.modules())
        if (i->base == a[0]) m = i;
    const uint64_t data_align = a[4] - a[0], zero_align = a[8] - a[0];
    const auto power = [](uint64_t v) { return v && v <= 0x1000 && !(v & (v - 1)); };
    if (m && a[2] <= a[3] && a[3] <= a[6] && a[6] <= a[7] && a[7] <= a[0] + m->size && a[2] >= a[0] && power(data_align) && power(zero_align) &&
        a[5] == a[2] + data_align && a[9] == a[6] + zero_align) {
        LOG("[start] %s has %llu bytes of thread-local variables, %llu of them with initial values\n", m->name.c_str(), (unsigned long long)(a[7] - a[2]),
            (unsigned long long)(a[3] - a[2]));
        tls_image(m->name, {a[2], a[3] - a[2], a[7] - a[2], std::max(data_align, zero_align)});
    } else {
        std::string s;
        for (uint64_t v : a) s += " " + describe(v);
        LOG("[start] __nnmusl_init_dso with values that are not understood:%s\n", s.c_str());
    }
    if (!real) FATAL("no module has __nnmusl_init_dso\n");
    c->pc = real;
    rt_dispatch(c);
}

// The SDK looks for files of the RomFS by itself, in tables that it has read: a file that is not there leaves no trace in the messages.
template <int kWhat> void watch_open(Cpu *c) {  // (handle *out, const char *path, int mode)
    static const uint64_t real = g_loader.find(kWhat ? "_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci" : "_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci");
    if (!real) FATAL("no module has nn::fs::OpenFile or OpenDirectory\n");
    const std::string path = reinterpret_cast<const char *>(c->x[1]);
    guest_call(c, real);
    const auto result = uint32_t(c->x[0]);
    if (!result) return;
    static std::mutex lock;
    static std::set<std::string> seen;
    std::lock_guard l(lock);
    if (seen.size() < 300 && seen.insert(path).second)
        LOG("[fs] the game cannot open %s%s: %u-%04u\n", kWhat ? "the folder " : "", path.c_str(), 2000 + (result & 0x1FF), result >> 9 & 0x1FFF);
}

uint64_t host_symbol(std::string_view s) {
    if (s == "_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci") return host_function(s, watch_open<0>);
    if (s == "_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci") return host_function(s, watch_open<1>);
    if (const uint64_t f = graphics_function(s)) return f;
    if (s == "__nnmusl_init_dso") return host_function(s, watch_init_dso);
    if (s == "longjmp") return host_function(s, [](Cpu *c) { jump_back(c, "longjmp"); });
    if (s == "_longjmp") return host_function(s, [](Cpu *c) { jump_back(c, "_longjmp"); });
    if (s == "siglongjmp") return host_function(s, [](Cpu *c) { jump_back(c, "siglongjmp"); });
    return module_function(s);
}

int run(int argc, char **argv) {
    int seconds = 60;
    uint64_t tick = 0;
    uint64_t test = 0;  // what the test program is to do at its end: the second argument of nn::init::Start, unused by the console
    std::vector<const char *> files;
    const char *romfs = nullptr, *saves = "saves", *pictures = nullptr;
    VulkanOptions draw;
    int every = 10;
    for (int i = 1; i < argc; i++) {
        const std::string_view a = argv[i];
        auto number = [&](std::string_view key, auto &to) {
            if (!a.starts_with(key)) return false;
            to = std::strtoull(argv[i] + key.size(), nullptr, 0);
            return true;
        };
        if (number("--title=", g_process.title_id) || number("--resource=", g_process.system_resource) || number("--stack=", g_process.stack) ||
            number("--priority=", g_process.priority) || number("--seconds=", seconds) || number("--test=", test) || number("--tick=", tick))
            continue;
        if (a.starts_with("--romfs=")) { romfs = argv[i] + 8; continue; }
        if (a.starts_with("--saves=")) { saves = argv[i] + 8; continue; }
        if (a.starts_with("--shaders=")) { graphics_folder(argv[i] + 10), draw.folder = std::string(argv[i] + 10) + "/compiled"; continue; }
        if (a.starts_with("--pictures=")) { pictures = argv[i] + 11; continue; }
        if (number("--every=", every)) continue;
        if (uint64_t draws; number("--story=", draws)) { graphics_story(draws); continue; }
        if (a.starts_with("--press=")) {
            if (!controller_presses(argv[i] + 8)) throw LoadError(std::string(a) + ": want for example --press=30:A,45+10:PLUS");
            continue;
        }
        if (a.starts_with("--look=")) {  // x,y and more after +
            for (const char *p = argv[i] + 7; *p;) {
                float x, y;
                int n = 0;
                if (std::sscanf(p, "%f,%f%n", &x, &y, &n) < 2) { std::fprintf(stderr, "not understood: %s\n", argv[i]); return 2; }
                vulkan_look_at(x, y), p += n, p += *p == '+';
            }
            continue;
        }
        if (a == "--window") { draw.window = true; continue; }
        if (a == "--draw=no") { draw.draw = false; continue; }
        if (a == "--draw=software") { draw.software = true; continue; }  // also without a graphics card
        if (a == "--draw=checked") { draw.software = draw.validate = true; continue; }
        if (a == "--draw=copied") { draw.software = draw.validate = true, draw.import = false; continue; }
        files.push_back(argv[i]);
    }
    if (files.size() != rt_module_count) throw LoadError("want one file for each module: " + std::to_string(rt_module_count));
    for (uint64_t i = 0; i < rt_module_count; i++) {
        const RtModule &t = rt_modules[i];
        const Module &m = g_loader.load(t.name, contents(files[i]), t.base, t.build_id);
        if (m.size != t.size) throw LoadError(m.name + ": size differs from the generator's");
    }
    if (std::string no; draw.window && !window_open(no)) throw LoadError("there is no window: " + no);
    vulkan_options(draw);
    if (pictures) graphics_pictures(pictures, every);
    const LinkReport report = g_loader.link(host_symbol);
    for (const std::string &u : report.unresolved) LOG("[start] nothing provides %s\n", u.c_str());
    memory_init();
    watch_begin(tick);
    tls_link(report);
    std::string why;
    if (romfs && !romfs_open(romfs, why)) throw LoadError("RomFS: " + why);
    saves_open(saves);
    LOG("[start] %zu modules loaded and linked, %zu imports without a provider, %zu thread-local descriptors\n", g_loader.modules().size(),
        report.unresolved.size(), report.tls_descriptors.size());
    uint64_t entry = g_loader.find("_ZN2nn4init5StartEmmPFvvES2_S2_");
    if (!entry) entry = g_loader.find("_ZN2nn4init5StartEmmPFvvES2_");
    if (!entry) throw LoadError("no module has nn::init::Start");
    const uint64_t stack = (g_process.stack + 0xFFFF) & ~0xFFFFull;
    memory_add(STACK_BASE + STACK_SIZE - stack, stack, 0xB, 3);  // (where kernel.c puts it)
    KThread *t = kernel_create_main_thread(entry, g_process.stack, g_process.priority);
    t->cpu.x[4] = host_function("<start function 3>", [](Cpu *c) { callback(c, 3); });
    kernel_run_main(t, t->handle, test, host_function("<start function 1>", [](Cpu *c) { callback(c, 1); }),
                    host_function("<start function 2>", [](Cpu *c) { callback(c, 2); }));
    for (uint64_t end = plat_now_ns() + uint64_t(seconds) * 1000000000; plat_now_ns() < end;) {
        usleep(20000);
        pthread_mutex_lock(&g_klock);
        const bool over = t->finished;
        pthread_mutex_unlock(&g_klock);
        if (over) {
            rt_fatal_msg("the main thread returned\n");
            stop(0);
        }
        if (window_closed()) {
            rt_fatal_msg("the window was closed\n");
            watch_look();
            stop(4);
        }
    }
    rt_fatal_msg("still running after %d seconds\n", seconds);
    // Where the main thread is, three times: a loop without system calls leaves no other trace.
    static std::atomic<int> shown;
    struct sigaction look = {};
    look.sa_handler = [](int) { plat_print_backtrace(), shown++; };
    sigaction(SIGUSR1, &look, nullptr);
    for (int i = 0; i < 3; i++) {
        LOG("[fatal] main thread, look %d:\n", i + 1);
        pthread_kill(t->host, SIGUSR1);
        for (int k = 0; k < 200 && shown <= i; k++) usleep(10000);
        usleep(20000);
    }
    watch_look();
    stop(4);
}
}  // namespace
}  // namespace nx

// A module's DT_INIT announces it to the SDK's C library and then runs its constructors.
void nx::run_initialisers(Cpu *c, const Module &m) {
    LOG("[start] initialising %s: %s, %zu constructors\n", m.name.c_str(), m.init ? "DT_INIT" : "no DT_INIT", m.init_array.size());
    if (m.init) return guest_call(c, m.init);
    for (uint64_t fn : m.init_array)
        if (fn && fn != ~0ull) guest_call(c, fn);
}

int main(int argc, char **argv) try {
    return nx::run(argc, argv);
} catch (const nx::LoadError &e) {
    std::fprintf(stderr, "[end] cannot start: %s\n", e.what());
    return 2;
}
