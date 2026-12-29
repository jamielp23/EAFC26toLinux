// Memory system calls on ranges: a map of what is mapped, and the host's page protection kept in step with it.
#include <sys/mman.h>

#include <map>
#include <mutex>
#include <utility>

#include "core.hpp"

namespace nx {
ProcessInfo g_process;

namespace {
// Where MapPhysicalMemory puts things: as large as on the console with 39-bit addresses, so outside the window of rt.h. Only addresses.
constexpr uint64_t kAlias = 0x1000000000, kAliasSize = 0x1000000000;
constexpr uint64_t kPage = 0x1000, kApplicationMemory = 0xCD500000;  // (what an application gets on the console)
enum Type : uint32_t { kFree = 0, kCode = 3, kCodeData = 4, kNormal = 5, kShared = 6, kStackMemory = 0xB, kThreadLocal = 0xC };
enum Result : uint32_t { kOk = 0, kInvalidSize = 0xCA01, kInvalidAddress = 0xCC01, kOutOfMemory = 0xD001, kInvalidState = 0xD401,
                         kInvalidPermission = 0xD801, kInvalidRange = 0xDC01, kInvalidHandle = 0xE401 };

struct Range { uint64_t end; uint32_t type, attribute, perm; };
std::map<uint64_t, Range> g_ranges;  // by start; no overlap; what is missing is free
std::mutex g_lock;
uint64_t g_heap;

uint8_t *host(uint64_t a) { return reinterpret_cast<uint8_t *>(a); }
bool aligned(uint64_t a, uint64_t n) { return !((a | n) & (kPage - 1)); }
bool inside(uint64_t a, uint64_t n, uint64_t lo, uint64_t size) { return a >= lo && n <= size && a - lo <= size - n; }

void protect(uint64_t a, uint64_t n, uint32_t perm) {
    const int p = (perm & 1 ? PROT_READ : 0) | (perm & 2 ? PROT_READ | PROT_WRITE : 0);  // (code runs translated, never from here)
    if (n && mprotect(host(a), n, p)) FATAL("cannot protect guest memory at %llx\n", (unsigned long long)a);
}

// Makes `a` a border between ranges.
void split(uint64_t a) {
    auto it = g_ranges.upper_bound(a);
    if (it == g_ranges.begin() || (--it)->first == a || it->second.end <= a) return;
    Range tail = it->second;
    it->second.end = a;
    g_ranges.emplace(a, tail);
}

template <class F> void each(uint64_t a, uint64_t n, F f) {
    split(a), split(a + n);
    for (auto it = g_ranges.lower_bound(a); it != g_ranges.end() && it->first < a + n; ++it) f(it->first, it->second);
}

bool mapped(uint64_t a, uint64_t n) {
    uint64_t at = a;
    each(a, n, [&](uint64_t start, Range &r) { if (start == at) at = r.end; });
    return at == a + n;
}

void map(uint64_t a, uint64_t n, uint32_t type, uint32_t perm) {
    split(a), split(a + n);
    g_ranges.erase(g_ranges.lower_bound(a), g_ranges.lower_bound(a + n));
    if (n) g_ranges[a] = {a + n, type, 0, perm};
}

// Gives the pages back; if they are mapped again they read as zero.
void unmap(uint64_t a, uint64_t n) {
    if (!n) return;
    map(a, n, kFree, 0);
    g_ranges.erase(a);
    madvise(host(a), n, MADV_DONTNEED);
    protect(a, n, 0);
}

uint64_t used() {
    uint64_t n = 0;
    for (const auto &[a, r] : g_ranges) n += r.end - a;
    return n;
}

uint32_t set_heap(uint64_t n) {
    if (n & 0x1FFFFF) return kInvalidSize;
    if (n > HEAP_MAX) return kOutOfMemory;
    if (n > g_heap) map(HEAP_BASE + g_heap, n - g_heap, kNormal, 3), protect(HEAP_BASE + g_heap, n - g_heap, 3);
    else unmap(HEAP_BASE + n, g_heap - n);
    g_heap = n;
    return kOk;
}

// The kernel forbids access to `from` while it is mapped at `to`, so a copy cannot be told from a second mapping.
uint32_t map_memory(uint64_t to, uint64_t from, uint64_t n) {
    if (!n || !aligned(to | from, n)) return kInvalidAddress;
    if (!inside(to, n, GUEST_STACK_BASE, STACK_SIZE) || !mapped(from, n)) return kInvalidState;
    map(to, n, kStackMemory, 3), protect(to, n, 3);
    std::memcpy(host(to), host(from), n);
    each(from, n, [](uint64_t, Range &r) { r.perm = 0, r.attribute |= 1; });  // (locked)
    protect(from, n, 0);
    return kOk;
}

uint32_t unmap_memory(uint64_t to, uint64_t from, uint64_t n) {
    if (!n || !aligned(to | from, n)) return kInvalidAddress;
    if (!inside(to, n, GUEST_STACK_BASE, STACK_SIZE) || !mapped(to, n) || !mapped(from, n)) return kInvalidState;
    protect(from, n, 3);
    each(from, n, [](uint64_t, Range &r) { r.perm = 3, r.attribute &= ~1u; });
    std::memcpy(host(from), host(to), n);
    unmap(to, n);
    return kOk;
}

// Only the parts that are free get new pages, as in Horizon.
uint32_t map_physical(uint64_t a, uint64_t n, bool add) {
    if (!n || !aligned(a, n)) return kInvalidAddress;
    if (!inside(a, n, kAlias, kAliasSize)) return kInvalidRange;
    if (!add) {
        unmap(a, n);
        return kOk;
    }
    split(a), split(a + n);
    uint64_t need = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass && used() + need > kApplicationMemory) return kOutOfMemory;
        for (uint64_t at = a; at < a + n;) {
            auto it = g_ranges.lower_bound(at);
            const uint64_t gap = it == g_ranges.end() ? a + n : std::min(it->first, a + n);
            if (gap > at) {
                if (pass) map(at, gap - at, kNormal, 3), protect(at, gap - at, 3);
                else need += gap - at;
                at = gap;
            } else {
                at = it->second.end;
            }
        }
    }
    return kOk;
}

uint32_t set_permission(uint64_t a, uint64_t n, uint32_t perm) {
    if (!n || !aligned(a, n)) return kInvalidAddress;
    if (perm != 0 && perm != 1 && perm != 3) return kInvalidPermission;
    if (!mapped(a, n)) return kInvalidState;
    each(a, n, [&](uint64_t, Range &r) { r.perm = perm; });
    protect(a, n, perm);
    return kOk;
}

void query(uint64_t a, uint64_t out) {
    uint64_t lo = 0, hi = 1ull << 39;
    Range r{};
    auto next = g_ranges.upper_bound(a);
    if (next != g_ranges.end()) hi = next->first;
    if (next != g_ranges.begin()) {
        const auto &[start, v] = *std::prev(next);
        if (a < v.end) lo = start, hi = v.end, r = v;
        else lo = v.end;
    }
    const uint64_t info[5] = {lo, hi - lo, r.type | uint64_t(r.attribute) << 32, r.perm, 0};
    std::memcpy(host(out), info, sizeof info);
}
}  // namespace

void memory_init() {
    for (auto [at, size] : {std::pair{uint64_t(HLE_BASE), GUEST_HI - HLE_BASE}, {kAlias, kAliasSize}}) {
        void *p = mmap(host(at), size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != host(at)) FATAL("the guest's address range at %llx is taken\n", (unsigned long long)at);
    }
    protect(HLE_HEAP, HLE_HEAP_SIZE, 3);
    memory_add(TLS_BASE, TLS_SIZE, kThreadLocal, 3);
    protect(TLS_BASE, TLS_SIZE, 3);
    const auto up = [](uint64_t a) { return (a + kPage - 1) & ~(kPage - 1); };
    for (const Module *m : g_loader.modules()) {
        const uint64_t text = m->base + m->text.offset, data = m->base + m->data.offset;
        if ((text | data) & (kPage - 1)) FATAL("%s: segments that do not start at a page\n", m->name.c_str());
        map(m->base, m->size, kCode, 1), map(text, up(m->text.size), kCode, 5), map(data, m->base + m->size - data, kCodeData, 3);
    }
}

void memory_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    std::lock_guard lock(g_lock);
    map(addr, size, type, perm);
    if (addr >= HLE_BASE) protect(addr, size, perm);
}

bool memory_svc(Cpu *c, uint32_t number) {
    uint64_t *x = c->x;
    std::lock_guard lock(g_lock);
    switch (number) {
    case 0x01: x[0] = set_heap(x[1]), x[1] = HEAP_BASE; return true;
    case 0x02: x[0] = set_permission(x[0], x[1], uint32_t(x[2])); return true;
    case 0x03: {  // SetMemoryAttribute(addr, size, mask, value): only "uncached", which means nothing here
        if (!aligned(x[0], x[1]) || !mapped(x[0], x[1])) { x[0] = kInvalidState; return true; }
        const uint32_t mask = uint32_t(x[2]), value = uint32_t(x[3]);
        each(x[0], x[1], [&](uint64_t, Range &r) { r.attribute = (r.attribute & ~mask) | (value & mask); });
        x[0] = kOk;
        return true;
    }
    case 0x04: x[0] = map_memory(x[0], x[1], x[2]); return true;
    case 0x05: x[0] = unmap_memory(x[0], x[1], x[2]); return true;
    case 0x06: query(x[2], x[0]), x[0] = kOk, x[1] = 0; return true;
    case 0x13: {  // MapSharedMemory(handle, addr, size, perm)
        KObject *o = handle_get(uint32_t(x[0]));
        if (!o || o->type != KOBJ_SHMEM) { x[0] = kInvalidHandle; return true; }
        if (!x[2] || !aligned(x[1], x[2]) || !inside(x[1], x[2], HLE_BASE, GUEST_HI - HLE_BASE)) { x[0] = kInvalidAddress; return true; }
        auto *s = reinterpret_cast<KSharedMem *>(o);
        map(x[1], x[2], kShared, uint32_t(x[3]) & 3), protect(x[1], x[2], 3);  // (the host writes there, whatever the guest may)
        s->guest_addr = x[1];
        if (s->on_map) s->on_map(s);
        x[0] = kOk;
        return true;
    }
    case 0x14: unmap(x[1], x[2]), x[0] = kOk; return true;
    case 0x2C: x[0] = map_physical(x[0], x[1], true); return true;
    case 0x2D: x[0] = map_physical(x[0], x[1], false); return true;
    case 0x29: {  // GetInfo(_, what, handle, sub): the ones about memory and this title
        uint64_t v;
        switch (uint32_t(x[1])) {
        case 2: v = kAlias; break;
        case 3: v = kAliasSize; break;
        case 28: v = 0; break;  // AliasRegionExtraSize: only for programs that ask for it when they are created
        case 6: case 21: v = kApplicationMemory; break;
        case 7: case 22: v = used(); break;
        case 16: v = g_process.system_resource; break;
        case 17: v = 0; break;
        case 18: v = g_process.title_id; break;
        default: return false;
        }
        x[0] = kOk, x[1] = v;
        return true;
    }
    default: return false;
    }
}
}  // namespace nx
