#include "module_loader.hpp"

#include <sys/mman.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace nx {
namespace {

constexpr uint64_t kPage = 0x1000;
enum : uint64_t { kNeeded = 1, kPltRelSz = 2, kHash = 4, kStrTab = 5, kSymTab = 6, kRela = 7, kRelaSz = 8, kInit = 12,
                  kFini = 13, kJmpRel = 23, kInitArray = 25, kFiniArray = 26, kInitArraySz = 27, kFiniArraySz = 28, kRelrSz = 35,
                  kRelr = 36, kGnuHash = 0x6FFFFEF5 };
enum : uint32_t { kAbs64 = 257, kGlobDat = 1025, kJumpSlot = 1026, kRelative = 1027, kTlsDesc = 1031 };

struct Sym { uint32_t name; uint8_t info, other; uint16_t section; uint64_t value, size; };
struct Rela { uint64_t offset; uint32_t type, symbol; int64_t addend; };

[[noreturn]] void fail(const std::string &name, const std::string &what) { throw LoadError(name + ": " + what); }

template <class T> T read(std::span<const uint8_t> b, size_t at) {
    T v;
    if (at > b.size() || b.size() - at < sizeof v) throw LoadError("file is truncated");
    std::memcpy(&v, b.data() + at, sizeof v);
    return v;
}

// The loaded image, every access checked.
struct Image {
    const Module &m;
    void check(uint64_t at, uint64_t bytes) const {
        if (at > m.size || m.size - at < bytes) fail(m.name, "a table points outside the module");
    }
    template <class T> T get(uint64_t at) const {
        check(at, sizeof(T));
        T v;
        std::memcpy(&v, reinterpret_cast<const void *>(m.base + at), sizeof v);
        return v;
    }
    void put(uint64_t at, uint64_t v) const {
        check(at, 8);
        std::memcpy(reinterpret_cast<void *>(m.base + at), &v, 8);
    }
    std::string_view text(uint64_t at) const {
        check(at, 1);
        const char *s = reinterpret_cast<const char *>(m.base + at);
        size_t n = strnlen(s, m.size - at);
        if (n == m.size - at) fail(m.name, "unterminated string");
        return {s, n};
    }
};

std::string hex(std::span<const uint8_t> b) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    for (uint8_t v : b) s += {digits[v >> 4], digits[v & 15]};
    return s;
}

// DT_GNU_HASH does not say how many symbols there are: the last chain's end does.
uint64_t gnu_symbols(const Image &img, uint64_t table) {
    uint32_t buckets = img.get<uint32_t>(table), first = img.get<uint32_t>(table + 4), bloom = img.get<uint32_t>(table + 8), last = 0;
    uint64_t bucket = table + 16 + bloom * 8ull, chain = bucket + buckets * 4ull;
    for (uint32_t i = 0; i < buckets; i++) last = std::max(last, img.get<uint32_t>(bucket + i * 4ull));
    if (last < first) return first;
    while (!(img.get<uint32_t>(chain + (last - first) * 4ull) & 1)) last++;
    return last + 1ull;
}

}  // namespace

bool lz4_block(std::span<const uint8_t> in, std::span<uint8_t> out) {
    size_t i = 0, o = 0;
    auto length = [&](size_t n) -> size_t {
        if (n != 15) return n;
        for (uint8_t b = 255; b == 255; n += b) {
            if (i >= in.size()) return SIZE_MAX / 2;
            b = in[i++];
        }
        return n;
    };
    while (i < in.size()) {
        const uint8_t token = in[i++];
        const size_t literals = length(token >> 4);
        if (literals > in.size() - i || literals > out.size() - o) return false;
        if (literals) std::memcpy(out.data() + o, in.data() + i, literals);
        i += literals, o += literals;
        if (i == in.size()) break;
        if (in.size() - i < 2) return false;
        const size_t back = in[i] | in[i + 1] << 8;
        i += 2;
        const size_t match = length(token & 15) + 4;
        if (!back || back > o || match > out.size() - o) return false;
        for (size_t k = 0; k < match; k++, o++) out[o] = out[o - back];
    }
    return o == out.size();
}

Loader::~Loader() {
    for (Module *m : modules_) {
        munmap(reinterpret_cast<void *>(m->base), m->size);
        delete m;
    }
}

const Module &Loader::load(std::string name, std::span<const uint8_t> file, uint64_t base, std::string_view build_id) {
    auto m = std::make_unique<Module>();
    m->name = std::move(name);
    m->base = base;
    std::array<Segment *, 3> seg{&m->text, &m->rodata, &m->data};
    std::array<uint32_t, 3> at{}, stored{};
    uint32_t bss = 0, compressed = 0;
    try {
        if (file.size() >= 4 && !std::memcmp(file.data(), "NSO0", 4)) {
            compressed = read<uint32_t>(file, 0xC);
            for (int i = 0; i < 3; i++) {
                at[i] = read<uint32_t>(file, 0x10 + i * 0x10);
                *seg[i] = {read<uint32_t>(file, 0x14 + i * 0x10), read<uint32_t>(file, 0x18 + i * 0x10)};
                stored[i] = compressed >> i & 1 ? read<uint32_t>(file, 0x60 + i * 4) : seg[i]->size;
            }
            bss = read<uint32_t>(file, 0x3C);
        } else if (file.size() >= 0x80 && !std::memcmp(file.data() + 0x10, "NRO0", 4)) {
            for (int i = 0; i < 3; i++) {
                *seg[i] = {read<uint32_t>(file, 0x20 + i * 8), read<uint32_t>(file, 0x24 + i * 8)};
                at[i] = seg[i]->offset, stored[i] = seg[i]->size;
            }
            bss = read<uint32_t>(file, 0x38);
        } else {
            throw LoadError("not an NSO or NRO file");
        }
        m->build_id = hex(file.subspan(0x40, std::min<size_t>(0x20, file.size() - 0x40)));
    } catch (const LoadError &e) {
        fail(m->name, e.what());
    }
    if (!build_id.empty() && m->build_id != build_id)
        fail(m->name, "build " + m->build_id.substr(0, 40) + ", but the translated code was made from " + std::string(build_id.substr(0, 40)));
    uint64_t end = 0;
    for (int i = 0; i < 3; i++) {
        if (at[i] > file.size() || file.size() - at[i] < stored[i]) fail(m->name, "file is truncated");
        end = std::max(end, uint64_t(seg[i]->offset) + seg[i]->size);
    }
    m->size = (end + bss + kPage - 1) & ~(kPage - 1);
    if (!m->size || base % kPage) fail(m->name, "nothing to load, or not at a page boundary");
    void *p = mmap(reinterpret_cast<void *>(base), m->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != reinterpret_cast<void *>(base)) {
        if (p != MAP_FAILED) munmap(p, m->size);  // (kernels before 4.17 take the address as a hint)
        fail(m->name, "its address range is taken");
    }
    try {
        for (int i = 0; i < 3; i++) {
            std::span<uint8_t> to(reinterpret_cast<uint8_t *>(base) + seg[i]->offset, seg[i]->size);
            auto from = file.subspan(at[i], stored[i]);
            if (!(compressed >> i & 1)) std::copy(from.begin(), from.end(), to.begin());
            else if (!lz4_block(from, to)) fail(m->name, "damaged LZ4 data");
        }
        const Image img{*m};
        const uint64_t mod0 = img.get<uint32_t>(4);
        if (img.get<uint32_t>(mod0) != 0x30444F4D) fail(m->name, "no MOD0 header");
        const uint64_t dynamic = mod0 + int64_t(img.get<int32_t>(mod0 + 4));
        uint64_t hash = 0, gnu_hash = 0;
        Module::Table init, fini;
        std::vector<uint64_t> needed;
        for (uint64_t d = dynamic;; d += 16) {
            const uint64_t tag = img.get<uint64_t>(d), v = img.get<uint64_t>(d + 8);
            if (!tag) break;
            switch (tag) {
            case kNeeded: needed.push_back(v); break;
            case kStrTab: m->strtab = v; break;
            case kSymTab: m->symtab = v; break;
            case kHash: hash = v; break;
            case kGnuHash: gnu_hash = v; break;
            case kRela: m->rela.offset = v; break;
            case kRelaSz: m->rela.size = v; break;
            case kJmpRel: m->plt.offset = v; break;
            case kPltRelSz: m->plt.size = v; break;
            case kRelr: m->relr.offset = v; break;
            case kRelrSz: m->relr.size = v; break;
            case kInit: m->init = base + v; break;
            case kFini: m->fini = base + v; break;
            case kInitArray: init.offset = v; break;
            case kInitArraySz: init.size = v; break;
            case kFiniArray: fini.offset = v; break;
            case kFiniArraySz: fini.size = v; break;
            }
        }
        for (const auto &t : {init, fini, m->rela, m->plt, m->relr}) img.check(t.offset, t.size);
        if ((init.offset | fini.offset) & 7) fail(m->name, "misaligned constructor table");
        m->init_array = {reinterpret_cast<const uint64_t *>(base + init.offset), init.size / 8};
        m->fini_array = {reinterpret_cast<const uint64_t *>(base + fini.offset), fini.size / 8};
        for (uint64_t n : needed) m->needed.emplace_back(img.text(m->strtab + n));
        if (hash) m->symbols = img.get<uint32_t>(hash + 4);
        else if (gnu_hash) m->symbols = gnu_symbols(img, gnu_hash);
        img.check(m->symtab, m->symbols * sizeof(Sym));
        for (uint64_t i = 1; i < m->symbols; i++) {
            const Sym s = img.get<Sym>(m->symtab + i * sizeof(Sym));
            if (s.section && s.name && s.info >> 4) m->exports.emplace(img.text(m->strtab + s.name), base + s.value);
        }
    } catch (...) {
        munmap(p, m->size);
        throw;
    }
    modules_.push_back(m.get());
    return *m.release();
}

uint64_t Loader::find(std::string_view symbol) const {
    for (const Module *m : modules_)
        if (auto it = m->exports.find(symbol); it != m->exports.end()) return it->second;
    return 0;
}

LinkReport Loader::link(const HostSymbol &host) {
    LinkReport report;
    for (; linked_ < modules_.size(); linked_++) {
        Module &m = *modules_[linked_];
        const Image img{m};
        // Packed relative relocations: an address, then bitmaps over the 63 words after it.
        uint64_t where = 0;
        for (uint64_t i = 0; i < m.relr.size / 8; i++) {
            const uint64_t e = img.get<uint64_t>(m.relr.offset + i * 8);
            if (!(e & 1)) {
                img.put(e, m.base + img.get<uint64_t>(e));
                where = e + 8;
                continue;
            }
            for (int bit = 0; bit < 63; bit++)
                if (e >> (bit + 1) & 1) img.put(where + bit * 8, m.base + img.get<uint64_t>(where + bit * 8));
            where += 63 * 8;
        }
        std::vector<uint64_t> address(m.symbols, UINT64_MAX);
        auto resolve = [&](uint32_t index) -> uint64_t {
            if (!index) return 0;
            if (index >= m.symbols) fail(m.name, "a relocation names no symbol");
            if (address[index] != UINT64_MAX) return address[index];
            const Sym s = img.get<Sym>(m.symtab + index * sizeof(Sym));
            uint64_t a = 0;
            if (s.section) {
                a = m.base + s.value;
            } else {
                const std::string_view name = img.text(m.strtab + s.name);
                if (host) a = host(name);
                if (!a) a = find(name);
                if (!a && s.info >> 4 != 2) report.unresolved.push_back(m.name + ": " + std::string(name));  // (2: weak)
            }
            return address[index] = a;
        };
        for (const Module::Table &t : {m.rela, m.plt}) {
            for (uint64_t i = 0; i < t.size / sizeof(Rela); i++) {
                const Rela r = img.get<Rela>(t.offset + i * sizeof(Rela));
                switch (r.type) {
                case kRelative: img.put(r.offset, m.base + r.addend); break;
                case kAbs64:
                case kGlobDat:
                case kJumpSlot: {
                    const uint64_t a = resolve(r.symbol);
                    img.put(r.offset, a ? a + r.addend : 0);
                    break;
                }
                case kTlsDesc: {
                    img.check(r.offset, 16);
                    uint64_t at = r.addend;
                    if (r.symbol) {
                        if (r.symbol >= m.symbols) fail(m.name, "a relocation names no symbol");
                        const Sym s = img.get<Sym>(m.symtab + r.symbol * sizeof(Sym));
                        if (!s.section) {  // another module's: nothing provides those yet
                            report.unresolved.push_back(m.name + ": " + std::string(img.text(m.strtab + s.name)));
                            break;
                        }
                        at += s.value;
                    }
                    report.tls_descriptors.push_back({m.name, m.base + r.offset, at});
                    break;
                }
                default: fail(m.name, "relocation type " + std::to_string(r.type) + " is not supported");
                }
            }
        }
        // As on the console, code and constants cannot be written from here on (unless data shares their last page).
        for (const Segment &s : {m.text, m.rodata}) {
            const uint64_t end = (uint64_t(s.offset) + s.size + kPage - 1) & ~(kPage - 1);
            const bool shared = s.offset % kPage || (m.data.offset < end && m.data.offset + uint64_t(m.data.size) > s.offset);
            if (s.size && !shared && mprotect(reinterpret_cast<void *>(m.base + s.offset), end - s.offset, PROT_READ))
                fail(m.name, "cannot make its code read-only");
        }
    }
    return report;
}

}  // namespace nx
