// Thread-local variables reached through descriptors (R_AARCH64_TLSDESC). The code calls the descriptor's function with the
// descriptor's address in x0 and gets the variable's distance from TPIDR_EL0; every other register must survive.
#include <mutex>
#include <unordered_map>

#include "core.hpp"

namespace nx {
namespace {
struct Descriptor { std::string module; uint64_t offset; };
std::vector<Descriptor> g_descriptors;
std::unordered_map<std::string, TlsImage> g_images;
std::mutex g_lock;
thread_local std::unordered_map<std::string, uint64_t> t_blocks;  // by module: this thread's copy

void resolve(Cpu *c) {
    const uint64_t index = LD64(c->x[0] + 8);
    if (index >= g_descriptors.size()) FATAL("damaged thread-local descriptor at %llx\n", (unsigned long long)c->x[0]);
    const Descriptor &d = g_descriptors[index];
    uint64_t &block = t_blocks[d.module];
    if (!block) {
        TlsImage t;
        {
            std::lock_guard lock(g_lock);
            if (auto it = g_images.find(d.module); it != g_images.end()) t = it->second;
        }
        if (!t.size) FATAL("thread-local variable of %s used, but its initial values were not announced\n", d.module.c_str());
        block = (reinterpret_cast<uint64_t>(hle_alloc(t.size + t.align)) + t.align - 1) & ~(t.align - 1);
        std::memcpy(reinterpret_cast<void *>(block), reinterpret_cast<const void *>(t.init), t.init_size);
    }
    c->x[0] = block + d.offset - c->tpidr;
}
}  // namespace

void tls_link(const LinkReport &report) {
    for (const auto &d : report.tls_descriptors) {
        ST64(d.slot, host_function("<thread-local descriptor>", resolve));
        ST64(d.slot + 8, g_descriptors.size());
        g_descriptors.push_back({d.module, d.offset});
    }
}

void tls_image(std::string_view module, TlsImage image) {
    std::lock_guard lock(g_lock);
    g_images[std::string(module)] = image;
}
}  // namespace nx
