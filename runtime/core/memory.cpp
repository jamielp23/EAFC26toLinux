// Memory system calls on ranges: a map of what is mapped, and the host's page protection kept in step with it.
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "core.hpp"

namespace nx {
ProcessInfo g_process;

namespace {
// Where MapPhysicalMemory puts things: as large as on the console with 39-bit addresses, so outside the window of rt.h. Only addresses.
constexpr uint64_t kAlias = kLowest, kAliasSize = 0x1000000000;
constexpr uint64_t kPage = 0x1000, kApplicationMemory = 0xCD500000;  // (what an application gets on the console)
enum Type : uint32_t { kFree = 0, kCode = 3, kCodeData = 4, kNormal = 5, kShared = 6, kStackMemory = 0xB, kThreadLocal = 0xC,
                      kInaccessible = 0x10 };  // (the host's own part of the window)
enum Result : uint32_t { kOk = 0, kInvalidSize = 0xCA01, kInvalidAddress = 0xCC01, kOutOfMemory = 0xD001, kInvalidState = 0xD401,
                         kInvalidPermission = 0xD801, kInvalidRange = 0xDC01, kInvalidHandle = 0xE401 };

struct Range { uint64_t end; uint32_t type, attribute, perm; };
std::map<uint64_t, Range> g_ranges;  // by start; no overlap; what is missing is free
std::mutex g_lock;
uint64_t g_heap;
// Addresses for the graphics processor alone that stand for guest memory, piece by piece (memory_alias). Tables, not a second mapping of the
// same memory: that needs shared memory, which AMD's driver does not take from a program.
struct Piece { uint64_t end, real; };
std::map<uint64_t, Piece> g_pieces;
constexpr uint64_t kReserved = 0x2000000000;  // (behind the alias region; the console's graphics addresses have 40 bits)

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
    each(a, n, [&](uint64_t start, Range &r) { if (start == at && r.type != kInaccessible) at = r.end; });
    return at == a + n;
}

bool is_free(uint64_t a, uint64_t n) {
    auto it = g_ranges.lower_bound(a);
    return (it == g_ranges.end() || it->first >= a + n) && (it == g_ranges.begin() || std::prev(it)->second.end <= a);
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
    if (madvise(host(a), n, MADV_DONTNEED)) FATAL("cannot give back guest memory at %llx\n", (unsigned long long)a);
    protect(a, n, 0);
}

uint64_t used() {
    uint64_t n = 0;
    for (const auto &[a, r] : g_ranges)
        if (r.type != kInaccessible) n += r.end - a;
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
    if (!inside(to, n, GUEST_STACK_BASE, STACK_SIZE) || !is_free(to, n) || !mapped(from, n)) return kInvalidState;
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

// Anywhere in the region that GetInfo 12 and 13 name, except in the heap's: the SDK picks a random free place there.
// It tries another one if it is told that a place is taken (kInvalidState), but gives up at any other error.
uint32_t map_shared(uint32_t handle, uint64_t a, uint64_t n, uint32_t perm) {
    KObject *o = handle_get(handle);
    if (!o || o->type != KOBJ_SHMEM) return kInvalidHandle;
    auto *s = reinterpret_cast<KSharedMem *>(o);
    if (!aligned(a, 0)) return kInvalidAddress;
    if (!n || !aligned(0, n) || n != s->size) return kInvalidSize;
    if (!inside(a, n, GUEST_LO, GUEST_SIZE) || (a < HEAP_BASE + HEAP_MAX && a + n > HEAP_BASE)) return kInvalidRange;
    if (!is_free(a, n)) return kInvalidState;
    map(a, n, kShared, perm & 3), protect(a, n, 3);  // (the host writes there, whatever the guest may)
    s->guest_addr = a;
    if (s->on_map) s->on_map(s);
    return kOk;
}

uint32_t unmap_shared(uint32_t handle, uint64_t a, uint64_t n) {
    KObject *o = handle_get(handle);
    if (!o || o->type != KOBJ_SHMEM) return kInvalidHandle;
    if (!n || !aligned(a, n)) return kInvalidAddress;
    bool shared = mapped(a, n);
    each(a, n, [&](uint64_t, Range &r) { shared &= r.type == kShared; });
    if (!shared) return kInvalidState;
    unmap(a, n);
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

uint64_t memory_after(uint64_t a) {
    std::lock_guard l(g_lock);
    auto it = g_ranges.upper_bound(a);
    if (it == g_ranges.begin() || (--it)->second.end <= a) return 0;
    uint64_t end = a;
    for (; it != g_ranges.end() && (end == a || it->first == end) && it->second.type != kInaccessible && it->second.perm; ++it) end = it->second.end;
    return end - a;
}

// Addresses for the graphics processor alone, without memory: reads give zero, and what is written there is of no use to anyone.
uint64_t memory_reserve(uint64_t n) {
    static uint64_t next = kReserved;
    std::lock_guard l(g_lock);
    const uint64_t at = next;
    n = (n + 0xFFFF) & ~0xFFFFull;
    if (n > 0x7000000000 - at) FATAL("no addresses left for virtual graphics memory (%llu bytes)\n", (unsigned long long)n);
    if (mmap(host(at), n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) != host(at))
        FATAL("the address range at %llx is taken\n", (unsigned long long)at);
    next = at + n;
    return at;
}
void memory_release(uint64_t at, uint64_t n) {
    memory_alias(at, 0, n);
    munmap(host(at), (n + 0xFFFF) & ~0xFFFFull);
}

std::atomic<uint64_t> g_changes;
// From now on `to`, in a reserved range, stands for the guest memory at `from`. Without `from` it stands for none again.
bool memory_alias(uint64_t to, uint64_t from, uint64_t n) {
    if (!aligned(to | from, n)) return false;
    if (from && (memory_after(from) < n || !(inside(from, n, kAlias, kAliasSize) || inside(from, n, HEAP_BASE, HEAP_MAX)))) return false;
    std::lock_guard l(g_lock);
    const auto cut = [](uint64_t a) {
        auto it = g_pieces.upper_bound(a);
        if (it == g_pieces.begin() || (--it)->first == a || it->second.end <= a) return;
        const Piece tail{it->second.end, it->second.real + (a - it->first)};
        it->second.end = a;
        g_pieces.emplace(a, tail);
    };
    cut(to), cut(to + n);
    g_pieces.erase(g_pieces.lower_bound(to), g_pieces.lower_bound(to + n));
    if (from) g_pieces[to] = {to + n, from};
    g_changes++;
    return true;
}
uint64_t memory_changes() { return g_changes; }

std::vector<AliasPiece> memory_pieces() {
    std::lock_guard l(g_lock);
    std::vector<AliasPiece> all;
    for (const auto &[at, p] : g_pieces) all.push_back({at, p.end - at, p.real});
    return all;
}

// The guest memory that an address of the graphics processor stands for, or 0; `*run`: how many bytes from there on lie in one piece.
uint64_t memory_real(uint64_t at, uint64_t *run) {
    *run = ~0ull;
    if (at < kReserved || at >= GUEST_LO) return at;
    std::lock_guard l(g_lock);
    auto next = g_pieces.upper_bound(at);
    if (next != g_pieces.end()) *run = next->first - at;
    if (next == g_pieces.begin()) return 0;
    const auto &[start, p] = *std::prev(next);
    if (p.end <= at) return 0;
    *run = p.end - at;
    return p.real + (at - start);
}

// Copies between addresses as the graphics processor sees them. What stands for no memory reads as zero.
void memory_copy(uint64_t to, uint64_t from, uint64_t n) {
    while (n) {
        uint64_t a, b;
        const uint64_t d = memory_real(to, &a), s = memory_real(from, &b), part = std::min({n, a, b});
        if (d && s) std::memmove(host(d), host(s), part);
        else if (d) std::memset(host(d), 0, part);
        to += part, from += part, n -= part;
    }
}

void memory_init() {
    // The whole window, around the modules, which are there already.
    std::vector<std::pair<uint64_t, uint64_t>> parts{{kAlias, kAliasSize}};
    std::map<uint64_t, uint64_t> modules;
    for (const Module *m : g_loader.modules()) modules[m->base] = m->base + m->size;
    uint64_t from = GUEST_LO;
    for (const auto &[start, end] : modules) {
        if (start > from) parts.push_back({from, start - from});
        from = std::max(from, end);
    }
    parts.push_back({from, GUEST_HI - from});
    for (auto [at, size] : parts) {
        void *p = mmap(host(at), size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != host(at)) FATAL("the guest's address range at %llx is taken\n", (unsigned long long)at);
    }
    map(HLE_BASE, HLE_SIZE, kInaccessible, 0), map(HLE_HEAP, HLE_HEAP_SIZE, kInaccessible, 0);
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
    case 0x13: x[0] = map_shared(uint32_t(x[0]), x[1], x[2], uint32_t(x[3])); return true;
    case 0x14: x[0] = unmap_shared(uint32_t(x[0]), x[1], x[2]); return true;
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
