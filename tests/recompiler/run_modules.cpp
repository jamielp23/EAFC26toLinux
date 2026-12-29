// Host side of run_modules.py: loads the modules with the project's loader where generate.py put their code, links them, runs
// their constructors, then calls recompiled functions. Jobs on stdin: "<symbol> <seed> <n>".
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <sys/mman.h>

#include "module_loader.hpp"
#include "rt_modules.h"

namespace {
constexpr uint64_t kHostMix = 0x6FFF000000, kStack = 0x6FE0000000, kStackSize = 0x100000;  // guest addresses outside every module

GuestFn find(uint64_t a) {
    for (uint64_t i = 0; i < rt_module_count; i++) {
        const RtModule &m = rt_modules[i];
        if (a - m.base >= m.size) continue;
        const uint64_t *e = m.fn_addrs + m.fn_count, *p = std::lower_bound(m.fn_addrs, e, a);
        return p != e && *p == a ? m.fn_ptrs[p - m.fn_addrs] : nullptr;
    }
    return nullptr;
}
void host_mix(Cpu *c) { c->x[0] = (c->x[0] ^ c->x[1]) + 0x55; }
}  // namespace

extern "C" {
volatile int g_fnprof;
void fnprof_hit(uint64_t, uint64_t, uint64_t) {}
void rt_dispatch(Cpu *c) {
    if (c->pc == kHostMix) return host_mix(c);
    GuestFn f = find(c->pc);
    if (!f) { std::printf("no function at %llx\n", (unsigned long long)c->pc); std::exit(3); }
    __attribute__((musttail)) return f(c);
}
int rt_hook(Cpu *, uint64_t) { return 0; }
void rt_svc(Cpu *, uint32_t i, uint64_t) { std::printf("svc %u\n", i); std::exit(4); }
void rt_brk(Cpu *, uint32_t, uint64_t pc) { std::printf("brk at %llx\n", (unsigned long long)pc); std::exit(5); }
void rt_udf(Cpu *, uint64_t pc) { std::printf("undefined at %llx\n", (unsigned long long)pc); std::exit(6); }
uint64_t rt_ticks(void) { return 0; }
}

namespace {
std::vector<uint8_t> contents(const char *path) {
    std::ifstream f(path, std::ios::binary);
    return {(std::istreambuf_iterator<char>(f)), {}};
}

// Loads thousands of damaged copies of a file. Each must load, or be refused: anything else ends this process.
int damage(const char *path, int rounds) {
    const std::vector<uint8_t> good = contents(path);
    std::mt19937_64 rng(26);
    int refused = 0;
    for (int i = 0; i < rounds; i++) {
        std::vector<uint8_t> bad = good;
        // half of the damage goes to the header, where one byte changes most
        for (uint64_t n = 1 + rng() % 4; n--;) bad[rng() % (rng() & 1 ? 0x100 : bad.size())] = rng() % 3 ? rng() : 0xFF;
        if (rng() % 8 == 0) bad.resize(rng() % bad.size());
        try {
            nx::Loader l;
            l.load("damaged", bad, rt_modules[0].base);
            l.link();
        } catch (const nx::LoadError &) {
            refused++;
        }
    }
    std::printf("%d of %d damaged files refused, the others loaded\n", refused, rounds);
    return refused ? 0 : 1;
}

bool writable(uint64_t a) {
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
        unsigned long long lo, hi;
        char mode[5];
        if (std::sscanf(line.c_str(), "%llx-%llx %4s", &lo, &hi, mode) == 3 && a >= lo && a < hi) return mode[1] == 'w';
    }
    return false;
}
}  // namespace

int main(int argc, char **argv) try {
    if (argc == 4 && std::string_view(argv[1]) == "--damage") return damage(argv[2], std::atoi(argv[3]));
    nx::Loader loader;
    for (uint64_t i = 0; i < rt_module_count && int(i) + 1 < argc; i++) {
        const nx::Module &m = loader.load(rt_modules[i].name, contents(argv[i + 1]), rt_modules[i].base, rt_modules[i].build_id);
        if (m.size != rt_modules[i].size) throw nx::LoadError(m.name + ": size differs from the generator's");
    }
    auto report = loader.link([](std::string_view s) { return s == "host_mix" ? kHostMix : 0; });
    for (const auto &u : report.unresolved) std::cerr << "unresolved " << u << '\n';
    if (!report.unresolved.empty() || !report.tls_descriptors.empty()) return 7;
    for (const nx::Module *m : loader.modules())
        if (writable(m->base + m->text.offset) || writable(m->base + m->rodata.offset) || !writable(m->base + m->data.offset))
            throw nx::LoadError(m->name + ": wrong page protection");
    mmap(reinterpret_cast<void *>(kStack - kStackSize), kStackSize + 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    alignas(16) static Cpu c;
    auto call = [&](uint64_t fn, uint64_t a, uint64_t b) {
        c = {};
        c.sp = kStack - 256, c.x[0] = a, c.x[1] = b, c.pc = fn;
        rt_dispatch(&c);
        return c.x[0];
    };
    const auto &mods = loader.modules();
    for (auto m = mods.rbegin(); m != mods.rend(); ++m)  // what a module needs starts before it
        for (uint64_t fn : (*m)->init_array) call(fn, 0, 0);
    std::string name;
    uint64_t seed, n;
    while (std::cin >> name >> seed >> n) {
        const uint64_t fn = loader.find(name);
        if (!fn) throw nx::LoadError("no symbol " + name);
        std::printf("%llx\n", (unsigned long long)call(fn, seed, n));
    }
} catch (const nx::LoadError &e) {
    std::printf("load error: %s\n", e.what());
    return 2;
}
