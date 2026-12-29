// nn::ro: modules the game loads while it runs. All of them were translated in advance and are in memory from the start, so loading one
// means: make sure it is exactly that one, and run its start-up code.
#include <algorithm>
#include <mutex>
#include <set>

#include "../core/core.hpp"

namespace nx {
namespace {
constexpr uint32_t kNotFound = 22 | 1000 << 9;  // (ours: the original's number is not known; the log says when it is given)
std::mutex g_lock;
std::set<const Module *> g_loaded;

std::string hex(uint64_t at, size_t n) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < n; i++) std::snprintf(b, sizeof b, "%02x", LD8(at + i)), s += b;
    return s;
}
bool is_nro(uint64_t image) { return LD32(image + 0x10) == 0x304F524E; }

void nothing(Cpu *c) { c->x[0] = 0; }

void get_buffer_size(Cpu *c) {  // (size_t *out, const void *image)
    if (!is_nro(c->x[1])) FATAL("nn::ro::GetBufferSize: not a module\n");
    ST64(c->x[0], LD32(c->x[1] + 0x38));  // its zero-initialised variables
    c->x[0] = 0;
}

void load_module(Cpu *c) {  // (Module *out, const void *image, void *buffer, size_t, int flag)
    const uint64_t out = c->x[0], image = c->x[1];
    if (!is_nro(image)) FATAL("nn::ro::LoadModule: not a module\n");
    const std::string id = hex(image + 0x40, 0x20);
    const Module *m = nullptr;
    for (const Module *i : g_loader.modules())
        if (i->build_id == id) m = i;
    if (!m) FATAL("the game loads a module that was not translated (build %s)\n", id.c_str());
    {
        std::lock_guard lock(g_lock);
        if (!g_loaded.insert(m).second) FATAL("the game loads %s a second time, which the runtime cannot do yet\n", m->name.c_str());
    }
    LOG("[ro] the game loads %s\n", m->name.c_str());
    ST64(out, m->base);
    run_initialisers(c, *m);
    LOG("[ro] %s is ready\n", m->name.c_str());
    c->x[0] = 0;
}

void lookup_symbol(Cpu *c) {  // (uintptr_t *out, const Module *, const char *name)
    const uint64_t base = LD64(c->x[1]);
    const std::string_view name = reinterpret_cast<const char *>(c->x[2]);
    for (const Module *m : g_loader.modules()) {
        if (m->base != base) continue;
        const auto it = m->exports.find(name);
        if (it != m->exports.end()) ST64(c->x[0], it->second);
        else LOG("[ro] %s has no symbol %.*s\n", m->name.c_str(), int(name.size()), name.data());
        c->x[0] = it != m->exports.end() ? 0 : kNotFound;
        return;
    }
    FATAL("nn::ro::LookupModuleSymbol: a module that was not loaded\n");
}
}  // namespace

uint64_t module_function(std::string_view s) {
    static const struct { std::string_view name; HostFn fn; } all[] = {
        {"_ZN2nn2ro10InitializeEv", nothing},
        {"_ZN2nn2ro13GetBufferSizeEPmPKv", get_buffer_size},
        {"_ZN2nn2ro18RegisterModuleInfoEPNS0_16RegistrationInfoEPKv", nothing},  // (the list of hashes the console checks modules against)
        {"_ZN2nn2ro20UnregisterModuleInfoEPNS0_16RegistrationInfoE", nothing},
        {"_ZN2nn2ro10LoadModuleEPNS0_6ModuleEPKvPvmi", load_module},
        {"_ZN2nn2ro12UnloadModuleEPNS0_6ModuleE", nullptr},
        {"_ZN2nn2ro18LookupModuleSymbolEPmPKNS0_6ModuleEPKc", lookup_symbol},
    };
    for (const auto &f : all)
        if (f.name == s) return host_function(s, f.fn);
    return 0;
}
}  // namespace nx
