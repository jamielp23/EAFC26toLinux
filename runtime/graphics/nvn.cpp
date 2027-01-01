// NVN functions by name, the display (nn::vi), and the commands that need no graphics card. See graphics.hpp.
#include <time.h>

#include <atomic>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "../core/core.hpp"
#include "graphics.hpp"
#include "vulkan.hpp"
extern "C" {
#include "nvn/nvn.h"
#include "nvn/rqueue.h"
extern const HleImplEntry __start_hle_impls[], __stop_hle_impls[];  // (the linker's: every HLE_FUNC of LASRecomp's files)
int nvn_pool_flags_at(uint64_t addr);
}

namespace nx {
namespace {
std::mutex g_lock;
std::set<std::string, std::less<>> g_lacking, g_asked;
std::atomic<uint64_t> g_lists, g_command[CMD_COUNT + 1], g_frames, g_first_frame, g_last_frame;
std::atomic<int> g_interval{1};
struct Seen { uint32_t width = 0, height = 0; std::map<uint32_t, unsigned> formats, targets; } g_textures;

HostFn theirs(std::string_view name) {
    for (const HleImplEntry *e = __start_hle_impls; e != __stop_hle_impls; e++)
        if (name == e->name) return e->fn;
    return nullptr;
}

// ---- LASRecomp's functions with something added
struct Added { const char *name; void (*after)(const uint64_t *x); };  // (the arguments)

void device_info(const uint64_t *x) {  // (device, which, int *out)
    int32_t &out = *reinterpret_cast<int32_t *>(x[2]);
    // The version: LASRecomp's game has an older SDK. A program refuses a driver older than its headers, so the number must be high enough;
    // which one the console gives is not known.
    if (x[1] == 1) out = 400;
    static std::mutex lock;
    static std::set<uint64_t> seen;
    std::lock_guard l(lock);
    if (seen.insert(x[1]).second) LOG("[nvn] device info %llu -> %d%s\n", (unsigned long long)x[1], out, x[1] > 64 ? " (not known)" : "");
}

void shaders(const uint64_t *x) {  // (program, count, data)
    NvnProgram *p = HOST(NvnProgram, x[0]);
    vulkan_program(p);
    for (int i = 0; i < 6; i++) {
        const NvnShaderStage &s = p->stages[i];
        if (!(p->stage_mask >> i & 1)) continue;
        const uint32_t *control = reinterpret_cast<const uint32_t *>(s.control);
        static std::atomic<int> shown;
        if (shown++ < 8) {
            LOG("[nvn] shader of stage %d: control section begins %x %x %x %x, code begins %x, constants at %x, %x bytes\n", i, control[0], control[1], control[2], control[3],
                LD32(s.code_addr), s.const_offset, s.const_size);
            // (what is not zero, as place:value: the size of a compute shader's groups and of their shared memory must be somewhere here)
            for (const uint64_t from : {s.code_addr, reinterpret_cast<uint64_t>(control)}) {
                std::string list;
                for (int k = 1; k < (i == 5 ? 64 : 32); k++) {  // (before the instructions)
                    char b[24];
                    std::snprintf(b, sizeof b, " %x:%x", k * 4, LD32(from + k * 4));
                    if (LD32(from + k * 4)) list += b;
                }
                LOG("[nvn]   %s:%s\n", from != s.code_addr ? "control" : "header", list.c_str());
            }
            if (i == 5) {
                std::string list;
                for (int k = 0x6F0; k < 0x8A0; k += 4) {  // (where LASRecomp's SDK has the constants' place and size, and the size of a group)
                    char b[24];
                    std::snprintf(b, sizeof b, " %x:%x", k, control[k / 4]);
                    if (control[k / 4]) list += b;
                }
                LOG("[nvn]   control, further on:%s\n", list.c_str());
            }
        }
        // How much may be read: up to the constants behind it, if that is where they are, and never past the mapped memory.
        uint64_t limit = 0x40000;
        if (s.const_size && s.const_offset > 0x80 && s.const_offset < limit) limit = s.const_offset;
        shader_seen(reinterpret_cast<const uint8_t *>(s.code_addr), std::min(limit, memory_after(s.code_addr)), i,
                    reinterpret_cast<const uint8_t *>(s.code_addr + s.const_offset), shader_constants(s.code_addr, s.const_offset, s.const_size));
    }
}

void texture(const uint64_t *x) {
    const NvnTexture *t = HOST(NvnTexture, x[0]);
    std::lock_guard l(g_lock);
    g_textures.formats[t->format]++, g_textures.targets[t->target]++;
}

// The buffers and memory pools with the names that the program gives them, so that an address can be reported as something.
struct Named { uint64_t at = 0, size = 0; std::string name; };
std::map<uint64_t, Named> g_named;  // by the program's object; g_lock
void buffer_begins(const uint64_t *x) {  // (LASRecomp's layout: address at 0, size at 0x18)
    std::lock_guard l(g_lock);
    g_named[x[0]] = {LD64(x[0]), LD64(x[0] + 0x18), ""};
}
void named(const uint64_t *x) {
    std::lock_guard l(g_lock);
    const auto it = g_named.find(x[0]);
    if (it != g_named.end() && x[1]) it->second.name = std::string(reinterpret_cast<const char *>(x[1]), strnlen(reinterpret_cast<const char *>(x[1]), 80));
}
void buffer_ends(const uint64_t *x) {
    std::lock_guard l(g_lock);
    g_named.erase(x[0]);
}
std::string place_of(uint64_t at) {
    char b[160];
    std::lock_guard l(g_lock);
    const Named *best = nullptr;
    for (const auto &[_, n] : g_named)
        if (at - n.at < n.size && (!best || n.size < best->size)) best = &n;
    if (best) std::snprintf(b, sizeof b, "%#llx (buffer \"%s\" of %#llx bytes, +%#llx)", (unsigned long long)at, best->name.c_str(), (unsigned long long)best->size, (unsigned long long)(at - best->at));
    else std::snprintf(b, sizeof b, "%#llx", (unsigned long long)at);
    return b;
}

void interval(const uint64_t *x) { g_interval = int(x[1]); }

const Added kAdded[] = {
    {"nvnDeviceGetInteger", device_info},
    {"nvnProgramSetShaders", shaders},
    {"nvnProgramSetShadersExt", shaders},
    {"nvnTextureInitialize", texture},
    {"nvnWindowSetPresentInterval", interval},
    {"nvnBufferInitialize", buffer_begins},
    {"nvnBufferSetDebugLabel", named},
    {"nvnBufferFinalize", buffer_ends},
};
template <int kWhich> void then(Cpu *c) {
    static const HostFn original = theirs(kAdded[kWhich].name);
    uint64_t x[8];
    std::memcpy(x, c->x, sizeof x);
    original(c);
    kAdded[kWhich].after(x);
}
constexpr HostFn kThen[] = {then<0>, then<1>, then<2>, then<3>, then<4>, then<5>, then<6>, then<7>};
static_assert(std::size(kThen) == std::size(kAdded));

// Texture views are filled in by the program itself, often on its stack. LASRecomp's game has 0x28 bytes for one, FC 26 no more than 0x10: with
// LASRecomp's layout the kind of the texture (at 0x10) went over the caller's frame. So here they are packed; nx_view_read unpacks one.
std::map<std::pair<uint32_t, uint32_t>, unsigned> g_view_formats;
struct PackedView {
    uint8_t set, ds_mode, target, levels;
    uint16_t layers, first_layer, format;
    uint8_t first_level, swizzle[4];
};
static_assert(sizeof(PackedView) <= 16);
PackedView &view(Cpu *c) { return *reinterpret_cast<PackedView *>(c->x[0]); }
void give(Cpu *c, int i, uint32_t v) { std::memcpy(reinterpret_cast<void *>(c->x[i]), &v, 4); }
template <typename T> T fitted(uint64_t v) {  // (told, not cut off in silence)
    const uint32_t n = uint32_t(v);
    if (n > std::numeric_limits<T>::max()) FATAL("a texture view with the value %#x, which has no room\n", n);
    return T(n);
}
constexpr struct { const char *name; HostFn fn; } kViews[] = {
    {"SetDefaults", [](Cpu *c) { std::memset(&view(c), 0, sizeof(PackedView)); }},
    {"SetLevels", [](Cpu *c) { auto &v = view(c); v.set |= 1, v.first_level = fitted<uint8_t>(c->x[1]), v.levels = fitted<uint8_t>(c->x[2]); }},
    {"SetLayers", [](Cpu *c) { auto &v = view(c); v.set |= 2, v.first_layer = fitted<uint16_t>(c->x[1]), v.layers = fitted<uint16_t>(c->x[2]); }},
    {"SetFormat", [](Cpu *c) { auto &v = view(c); v.set |= 4, v.format = fitted<uint16_t>(c->x[1]); }},
    {"SetSwizzle", [](Cpu *c) { auto &v = view(c); v.set |= 8; for (int i = 0; i < 4; i++) v.swizzle[i] = fitted<uint8_t>(c->x[1 + i]); }},
    {"SetDepthStencilMode", [](Cpu *c) { auto &v = view(c); v.set |= 16, v.ds_mode = fitted<uint8_t>(c->x[1]); }},
    {"SetTarget", [](Cpu *c) { auto &v = view(c); v.set |= 32, v.target = fitted<uint8_t>(c->x[1]); }},
    {"GetLevels", [](Cpu *c) { auto &v = view(c); give(c, 1, v.first_level), give(c, 2, v.levels), c->x[0] = v.set & 1; }},
    {"GetLayers", [](Cpu *c) { auto &v = view(c); give(c, 1, v.first_layer), give(c, 2, v.layers), c->x[0] = v.set >> 1 & 1; }},
    {"GetFormat", [](Cpu *c) { auto &v = view(c); give(c, 1, v.format), c->x[0] = v.set >> 2 & 1; }},
    {"GetSwizzle", [](Cpu *c) { auto &v = view(c); for (int i = 0; i < 4; i++) give(c, 1 + i, v.swizzle[i]); c->x[0] = v.set >> 3 & 1; }},
    {"GetDepthStencilMode", [](Cpu *c) { auto &v = view(c); give(c, 1, v.ds_mode), c->x[0] = v.set >> 4 & 1; }},
    {"GetTarget", [](Cpu *c) { auto &v = view(c); give(c, 1, v.target), c->x[0] = v.set >> 5 & 1; }},
    {"Compare", [](Cpu *c) { c->x[0] = !std::memcmp(&view(c), reinterpret_cast<void *>(c->x[1]), sizeof(PackedView)); }},
};

// ---- virtual memory pools: a range of addresses to which the program gives memory of other pools, piece by piece. LASRecomp's game has none.
constexpr uint32_t kNoProcessor = 1, kVirtual = 0x200;
std::map<uint64_t, NvnPool *> g_pools;  // by the program's object; g_lock
unsigned g_virtual_pools, g_mapped, g_unmapped;

void pool_begins(Cpu *c) {
    static const HostFn original = theirs("nvnMemoryPoolInitialize");
    const uint64_t pool = c->x[0];
    original(c);
    NvnPool *p = HOST(NvnPool, pool);
    if (p->flags & kVirtual || !p->storage) {
        p->storage = memory_reserve(p->size);
        LOG("[nvn] memory pool without memory: %llu KB, flags %#x, at %llx\n", (unsigned long long)p->size >> 10, p->flags, (unsigned long long)p->storage);
        p->flags |= kVirtual;
        g_virtual_pools++;
    } else {
        vulkan_memory(p->storage, p->size);
    }
    std::lock_guard l(g_lock);
    g_pools[pool] = p;
}
void pool_ends(Cpu *c) {
    static const HostFn original = theirs("nvnMemoryPoolFinalize");
    const NvnPool *p = HOST(NvnPool, c->x[0]);
    if (p && p->flags & kVirtual) memory_release(p->storage, p->size);
    else if (p) vulkan_memory_gone(p->storage);
    {
        std::lock_guard l(g_lock);
        g_pools.erase(c->x[0]);
    }
    original(c);
}
// A pool whose flags keep the processor out has no address for it, whether the pool is virtual or not. The same goes for a buffer in one. FC 26
// depends on it: it adds the distance from here to a buffer's address, which then has to be the whole address.
void pool_map(Cpu *c) {
    const NvnPool *p = HOST(NvnPool, c->x[0]);
    c->x[0] = p->flags & (kVirtual | kNoProcessor) ? 0 : p->storage;
}
void buffer_map(Cpu *c) {
    static const HostFn original = theirs("nvnBufferMap");
    const NvnPool *p = HOST(NvnPool, LD64(c->x[0] + 8));  // (LASRecomp's layout: pool at 8)
    if (p && p->flags & (kVirtual | kNoProcessor)) { c->x[0] = 0; return; }
    original(c);
}
// (pool, how many, requests). The layout of a request is assumed: nothing public that is at hand describes it. So everything is checked.
struct Mapping { uint64_t pool, from, to, size; uint32_t storage_class, padding; };
void pool_map_virtual(Cpu *c) {
    const auto *m = reinterpret_cast<const Mapping *>(c->x[2]);
    std::lock_guard l(g_lock);
    const NvnPool *p = HOST(NvnPool, c->x[0]);
    for (int i = 0, n = int(c->x[1]); i < n; i++) {
        static int shown;
        const auto show = [&](const char *what) {
            LOG("[nvn] %s %llx: pool %llx, %llx -> %llx, %llx bytes, class %x\n", what, (unsigned long long)c->x[0], (unsigned long long)m[i].pool, (unsigned long long)m[i].from,
                (unsigned long long)m[i].to, (unsigned long long)m[i].size, m[i].storage_class);
        };
        if (shown++ < 4) show("virtual memory");
        const auto from = g_pools.find(m[i].pool);
        const auto fits = [&](const NvnPool *q, uint64_t at) { return m[i].size <= q->size && at <= q->size - m[i].size; };
        if (!(p->flags & kVirtual) || !fits(p, m[i].to) || (m[i].pool && (from == g_pools.end() || !fits(from->second, m[i].from))) ||
            !memory_alias(p->storage + m[i].to, m[i].pool ? from->second->storage + m[i].from : 0, m[i].size)) {
            show("virtual memory that does not fit");
            FATAL("a request for virtual graphics memory that the runtime does not understand\n");
        }
        (m[i].pool ? g_mapped : g_unmapped)++;
    }
    c->x[0] = 1;
}

// A copy from or to an address where nothing of the program's can be: the console's graphics processor could not do it either, so it is a sign of
// something wrong before it. It is left out, and the report says so, who asked for it, and with what.
std::atomic<unsigned> g_no_address;
void copy_buffer(Cpu *c) {  // (commands, from, to, bytes, flags)
    static const HostFn original = theirs("nvnCommandBufferCopyBufferToBuffer");
    static thread_local uint64_t before[4][3];
    static thread_local unsigned count;
    const uint64_t from = c->x[1], to = c->x[2], n = c->x[3];
    if (n && (from < kLowest || to < kLowest)) {
        if (const unsigned k = g_no_address++; k && k < 12) LOG("[nvn] another one: %#llx bytes from %s to %s, for %s\n", (unsigned long long)n, place_of(from).c_str(), place_of(to).c_str(), describe(c->x[30]).c_str());
        else if (!k) {
            for (unsigned i = count > 4 ? count - 4 : 0; i < count; i++)
                LOG("[nvn] before it: a copy of %#llx bytes from %s to %s\n", (unsigned long long)before[i % 4][2], place_of(before[i % 4][0]).c_str(), place_of(before[i % 4][1]).c_str());
            LOG("[nvn] a copy without an address, left out: %#llx bytes from %s to %s\n", (unsigned long long)n, place_of(from).c_str(), place_of(to).c_str());
            for (int i = 19; i < 29; i++) LOG("[nvn]   x%d %s\n", i, place_of(c->x[i]).c_str());
            print_host_calls("[nvn]");
            look_back(from < kLowest ? 1 : 2, "of a copy between buffers has no address");
        }
        return;
    }
    uint64_t *b = before[count++ % 4];
    b[0] = from, b[1] = to, b[2] = n;
    original(c);
}

uint64_t nvn_function(std::string_view name) {
    HostFn fn = theirs(name);
    if (name.starts_with("nvnTextureView")) {
        fn = nullptr;  // (one without an entry above would use LASRecomp's layout)
        for (const auto &v : kViews)
            if (name.substr(14) == v.name) fn = v.fn;
    }
    for (size_t i = 0; i < std::size(kAdded); i++)
        if (name == kAdded[i].name) fn = kThen[i];
    if (name == "nvnCommandBufferCopyBufferToBuffer") fn = copy_buffer;
    if (name == "nvnMemoryPoolInitialize") fn = pool_begins;
    if (name == "nvnMemoryPoolFinalize") fn = pool_ends;
    if (name == "nvnMemoryPoolMap") fn = pool_map;
    if (name == "nvnBufferMap") fn = buffer_map;
    if (name == "nvnMemoryPoolMapVirtual") fn = pool_map_virtual;
    if (name == "nvnBootstrapLoader") fn = [](Cpu *c) { c->x[0] = nvn_function(reinterpret_cast<const char *>(c->x[0])); };
    if (name == "nvnDeviceGetProcAddress") fn = [](Cpu *c) { c->x[0] = nvn_function(reinterpret_cast<const char *>(c->x[1])); };
    std::lock_guard l(g_lock);
    g_asked.emplace(name);
    if (!fn) g_lacking.emplace(name);
    return host_function(name, fn);  // (one that is lacking stops the program when it is called, not before)
}

// ---- the display
void nothing(Cpu *c) { c->x[0] = 0; }
void new_object(Cpu *c) { ST64(c->x[0], reinterpret_cast<uint64_t>(hle_alloc(0x100))), c->x[0] = 0; }

void latest_frame(Cpu *c) { ST64(c->x[0], g_frames), c->x[0] = 0; }  // (uint64_t *out, const Layer *)

template <int kWhat> void none(Cpu *c) {  // a list that the runtime leaves empty
    static std::atomic<bool> said;
    if (!said.exchange(true)) LOG("[vi] %s: answered with an empty list\n", kWhat ? "ListFrameHistory" : "ListDisplays");
    c->x[0] = 0;
}

// ---- running command lists
std::atomic<uint64_t> g_counters[64];  // reports asked for, by kind
std::atomic<uint64_t> g_most[4][6];  // the most places in use, by kind and stage
void count_places(const CmdRec *r) {  // (stage, first, how many)
    const uint64_t *x = r->x;
    int kind = 3;
    if (r->op == CMD_BIND_TEXTURES) kind = 0;
    else if (r->op == CMD_BIND_IMAGES) kind = 1;
    else if (r->op == CMD_BIND_STORAGE_BUFFERS) kind = 2;
    else if (r->op != CMD_BIND_UNIFORM_BUFFERS) return;
    std::atomic<uint64_t> &most = g_most[kind][std::min<uint64_t>(x[0], 5)];
    for (uint64_t now = most, end = x[1] + x[2]; now < end && !most.compare_exchange_weak(now, end);) {}
}

// What a list does that the processor sees: at once without a graphics card, else once the card has done everything before it.
void at_its_turn(std::function<void()> f) { vulkan_on() ? vulkan_later(std::move(f)) : f(); }
void run_list(uint64_t at, int depth) {
    while (at) {
        const auto *r = reinterpret_cast<const CmdRec *>(at);
        const uint64_t *x = r->x;
        if (r->op >= CMD_COUNT || (r->size < sizeof(CmdRec) && r->op != CMD_END)) FATAL("a command list is damaged: command %u, %u bytes\n", r->op, r->size);
        g_command[r->op].fetch_add(1, std::memory_order_relaxed);
        count_places(r);
        switch (r->op) {
        case CMD_END: return;
        case CMD_JUMP: at = x[0]; continue;
        case CMD_CALL:
            if (depth < 8)
                for (uint64_t i = 0; i < x[0]; i++) run_list(reinterpret_cast<const uint64_t *>(r->extra)[i], depth + 1);
            break;
        case CMD_REPORT_COUNTER:  // (which, buffer): a value and the time, in the clock of the Switch's graphics processor (614.4 MHz)
            g_counters[x[0] & 63]++;
            at_its_turn([x] { ST64(x[1], 0), ST64(x[1] + 8, uint64_t(static_cast<unsigned __int128>(plat_now_ns()) * 384 / 625)); });
            break;
        case CMD_SIGNAL_EVENT:  // (event, mode, place, flags, value), as far as is known: nothing public describes it
            at_its_turn([x] { ST32(LD64(x[0]), uint32_t(x[4])); });
            break;
        default:
            if (vulkan_command(r)) break;
            // Without a graphics card, only what happens to memory
            if (r->op == CMD_UPDATE_UNIFORM_BUFFER) memory_copy(x[0] + x[2], uint64_t(r->extra), x[3]);  // (buffer, size, offset, bytes, data)
            if (r->op == CMD_COPY_BUFFER_TO_BUFFER) memory_copy(x[1], x[0], x[2]);                        // (from, to, bytes, flags)
            if (r->op == CMD_CLEAR_BUFFER)                                                                // (buffer, bytes, value)
                for (uint64_t i = 0; i + 4 <= x[1]; i += 4) memory_copy(x[0] + i, uint64_t(&x[2]), 4);
        }
        at += r->size;
    }
}

// Pictures of the frames shown: the first one, and then one every so many seconds.
std::string g_pictures;
double g_every = 10;
uint64_t g_story_from = 250;  // draws in a frame, from which on its story is of interest
std::atomic<uint64_t> g_wanted{0};  // a picture at this time in any case
bool save_picture(const std::string &name, uint32_t w, uint32_t h, const std::vector<uint8_t> &rgb) {
    FILE *f = std::fopen((g_pictures + name).c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::fwrite(rgb.data(), 1, rgb.size(), f);
    return !std::fclose(f);
}
void keep_picture(NvnTexture *t, uint64_t now) {  // (under the display's lock)
    static uint64_t next = 0;
    static unsigned n = 0;
    const uint64_t wanted = g_wanted;
    const bool asked = wanted && now >= wanted;
    vulkan_look(false);
    // Frames with a scene in them: one is written down at the first chance, three more later on
    static uint64_t draws = 0, next_story = 0;
    static unsigned stories = 0;
    std::vector<uint8_t> sheet;
    uint32_t wide = 0, high = 0;
    vulkan_story(false, sheet, wide, high);
    if (!sheet.empty()) save_picture("/story-" + std::to_string(stories) + ".ppm", wide, high, sheet);
    const uint64_t drawn = vulkan_draws() - draws;
    draws += drawn;
    if (!g_pictures.empty() && drawn >= g_story_from && now >= next_story && stories < 4) stories++, next_story = now + 100000000000, vulkan_story(true, sheet, wide, high);
    if (g_pictures.empty() || (now < next && !asked) || n >= 150) return;
    if (asked) g_wanted = 0;
    else next = now + uint64_t(g_every * 1e9);
    std::vector<uint8_t> rgb;
    if (!vulkan_picture(t, rgb)) return;
    char name[40];
    std::snprintf(name, sizeof name, "/frame-%06llu.ppm", (unsigned long long)g_frames.load() + 1);
    n += save_picture(name, t->width, t->height, rgb);
    vulkan_look(true);  // (at the frame after it)
}
}  // namespace

uint64_t frames_shown() { return g_frames; }

uint64_t graphics_function(std::string_view s) {
    // The console's graphics driver is not there: NVN, which is above it, is replaced (as LASRecomp does).
    static const struct { std::string_view name; HostFn fn; } all[] = {
        {"_ZN2nv18InitializeGraphicsEPvm", nothing},
        {"_ZN2nv16FinalizeGraphicsEv", nothing},
        {"_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nothing},
        {"_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nothing},
        {"_ZN2nn2vi10InitializeEv", nothing},
        {"_ZN2nn2vi8FinalizeEv", nothing},
        {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", new_object},
        {"_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", nothing},
        {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", new_object},
        {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEPKNS0_21LayerCreationSettingsE", new_object},
        {"_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", nothing},
        {"_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii", nothing},
        {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", new_object},
        {"_ZN2nn2vi20GetLatestFrameNumberEPmPKNS0_5LayerE", latest_frame},
        {"_ZN2nn2vi16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE", none<1>},
        {"_ZN2nn2vi12ListDisplaysEPNS0_11DisplayInfoEi", none<0>},
    };
    if (s == "nvnBootstrapLoader") return nvn_function(s);
    for (const auto &f : all)
        if (f.name == s) return host_function(s, f.fn);
    return 0;
}

void graphics_folder(const char *folder) { shader_folder(folder); }
void graphics_pictures(const char *folder, double every) { g_pictures = folder, g_every = every, vulkan_watch(); }
void graphics_story(uint64_t draws) { g_story_from = draws; }

void graphics_picture_after(double seconds) { g_wanted = plat_now_ns() + uint64_t(seconds * 1e9); }

void graphics_report() {
    std::unique_lock l(g_lock, std::try_to_lock);
    if (!l || g_asked.empty()) return;
    LOG("[nvn] %zu functions asked for by name; %zu of them are lacking and stop the program if they are called:\n", g_asked.size(), g_lacking.size());
    std::string s;
    for (const std::string &n : g_lacking) s += " " + n.substr(3);
    if (!s.empty()) LOG("[nvn]  %s\n", s.substr(0, 580).c_str());
    s.clear();
    for (size_t k = 0; k < 64; k++) if (g_counters[k]) s += " " + std::to_string(k) + " x" + std::to_string(g_counters[k]);
    if (!s.empty()) LOG("[nvn] counters asked for, by kind (all answered with 0 and the time):%s\n", s.c_str());
    const uint64_t frames = g_frames;
    for (int k = 0; k < 4; k++)
        LOG("[nvn] places used for %s, by stage: %llu %llu %llu %llu %llu %llu\n", k == 0 ? "textures" : k == 1 ? "images" : k == 2 ? "storage buffers" : "uniform buffers", (unsigned long long)g_most[k][0],
            (unsigned long long)g_most[k][1], (unsigned long long)g_most[k][2], (unsigned long long)g_most[k][3], (unsigned long long)g_most[k][4], (unsigned long long)g_most[k][5]);
    LOG("[nvn] %llu command lists run, %llu frames shown%s", (unsigned long long)g_lists.load(), (unsigned long long)frames, vulkan_on() ? "" : " (nothing is drawn)");
    if (frames > 1) LOG(", %.1f frames a second", double(frames - 1) * 1e9 / double(g_last_frame - g_first_frame));
    LOG("\n");
    if (g_no_address) LOG("[nvn] ATTENTION: %u copies without an address were left out\n", g_no_address.load());
    if (g_virtual_pools) LOG("[nvn] %u virtual memory pools, %u pieces given memory, %u without memory again\n", g_virtual_pools, g_mapped, g_unmapped);
    static const char *const names[CMD_COUNT] = {
        "end", "jump", "call", "program", "blend", "channel mask", "colour", "depth stencil", "multisample", "polygon", "vertex attributes", "vertex streams", "vertex buffers",
        "uniform buffers", "storage buffers", "textures", "images", "texture pool", "sampler pool", "render targets", "viewports", "scissors", "depth ranges", "blend colour", "stencil",
        "primitive restart", "alpha reference", "depth bounds", "polygon offset", "line width", "point size", "sample mask", "render enable", "clear colour", "clear depth stencil",
        "clear texture", "clear buffer", "draw", "draw indexed", "draw indirect", "draw indexed indirect", "compute", "compute indirect", "copy buffer to buffer",
        "copy buffer to texture", "copy texture to buffer", "copy texture to texture", "downsample", "update uniform buffer", "fence", "wait sync", "barrier", "signal event", "wait event",
        "report counter", "discard colour", "discard depth stencil", "copy strides", "draw texture", "resolve depth"};
    for (int i = 0; i < CMD_COUNT; i++)
        if (g_command[i]) LOG("[nvn] command %s: %llu\n", names[i], (unsigned long long)g_command[i].load());
    s.clear();
    for (const auto &[f, n] : g_textures.formats) s += " " + std::to_string(f) + (nvn_format_info(f)->bpb && f ? "" : "?") + "x" + std::to_string(n);
    if (!s.empty()) LOG("[nvn] texture formats (NVN's number x how often):%s\n", s.substr(0, 540).c_str());
    s.clear();
    for (const auto &[f, n] : g_view_formats) s += " " + std::to_string(f.first) + "as" + std::to_string(f.second) + "x" + std::to_string(n);
    if (!s.empty()) LOG("[nvn] textures used in another format:%s\n", s.substr(0, 540).c_str());
    s.clear();
    for (const auto &[f, n] : g_textures.targets) s += " " + std::to_string(f) + "x" + std::to_string(n);
    if (!s.empty()) LOG("[nvn] texture kinds (NVN's number x how often):%s\n", s.c_str());
    l.unlock();
    vulkan_report();
    shader_report();
}
}  // namespace nx

// ---- what LASRecomp's objects.c and cmdbuf.c call. Lists run at once on the thread that hands them in, so every fence is already reached.
using namespace nx;
extern "C" {
void backend_init(void) {}
void backend_execute(uint64_t list) {
    g_lists++;
    const bool drawing = vulkan_on();
    if (drawing) vulkan_begin();
    run_list(list, 0);
    if (drawing) vulkan_end();
}
void backend_present(NvnTexture *t) {  // waits for the display's next turn: 60 a second, or every `interval`th
    constexpr uint64_t kFrame = 16666667;
    static std::mutex lock;
    static uint64_t next = 0;
    std::unique_lock l(lock);
    keep_picture(t, plat_now_ns());
    vulkan_show(t);
    const uint64_t now = plat_now_ns();
    next = std::max(next + kFrame * uint64_t(std::clamp(g_interval.load(), 0, 4)), now);
    const timespec until = {time_t(next / 1000000000), long(next % 1000000000)};
    l.unlock();
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr);
    g_last_frame = plat_now_ns();
    if (!g_frames++) {
        g_first_frame = g_last_frame.load();
        LOG("[nvn] first frame shown: %u x %u, format %u\n", t ? t->width : 0, t ? t->height : 0, t ? t->format : 0);
    }
}
void backend_texture_destroyed(NvnTexture *t) { vulkan_texture_gone(t); }
void backend_texture_view_format(NvnTexture *t, uint32_t format) {
    std::lock_guard l(g_lock);
    g_view_formats[{t->format, format}]++;
}
// Called by the corrected copies of LASRecomp's objects.c and cmdbuf.c (tests/support/runtime_build.py)
void nx_view_read(NvnTextureView *to, uint64_t guest) {
    const auto &v = *reinterpret_cast<const PackedView *>(guest);
    *to = {v.set, v.first_level, v.levels, v.first_layer, v.layers, v.format, v.target, v.ds_mode, {v.swizzle[0], v.swizzle[1], v.swizzle[2], v.swizzle[3]}};
}
void backend_pool_written(uint64_t, uint64_t) {}
void renderer_sync(void) {}
void renderer_flush(void) {}
uint64_t renderer_fence_seq(void) { return 0; }
void renderer_wait_seq(uint64_t) {}
uint64_t renderer_present_count(void) { return g_frames; }
void interp_free_begin(int, uint64_t) {}
void interp_free_end(void) {}
void shader_prep_boot(const char *) {}
// (LASRecomp's render thread: not used)
uint64_t rq_trace_t0;
bool rq_on(void) { return false; }
uint64_t rq_submit(uint64_t) { return 0; }
void rq_destroy_texture(NvnTexture *) {}
uint64_t rq_wait_item(uint64_t) { return 0; }
uint64_t rq_fence_seq(void) { return 0; }
bool rq_fence_info(uint64_t, uint64_t *, bool *) { return false; }
void rq_fence_times(uint64_t, uint64_t *, uint64_t *) {}
uint64_t rq_current_item(void) { return 0; }
void rq_drain(void) {}
void rq_flush(void) {}
void rq_watch(const char *, uint64_t) {}
void rq_hang_watch_start(void) {}
}
