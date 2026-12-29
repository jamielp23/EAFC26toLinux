// Loads the guest's modules (NSO and NRO files) at the addresses their code was translated for, and links them together.
// Input is checked as it is read: a damaged file gives an error, not a crash.
#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nx {

struct LoadError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Segment {
    uint32_t offset = 0, size = 0;
};

struct Module {
    std::string name, build_id;
    uint64_t base = 0, size = 0;  // size: whole pages, BSS included
    Segment text, rodata, data;
    uint64_t init = 0, fini = 0;  // guest addresses; 0 if there is none
    std::span<const uint64_t> init_array, fini_array;
    std::vector<std::string> needed;
    std::unordered_map<std::string_view, uint64_t> exports;

private:
    friend class Loader;
    struct Table { uint64_t offset = 0, size = 0; };
    Table rela, plt, relr;
    uint64_t symtab = 0, strtab = 0, symbols = 0;
};

struct LinkReport {
    std::vector<std::string> unresolved;          // imports nothing provides, "module: symbol"; their slots hold 0
    struct TlsDescriptor { std::string module; uint64_t slot, offset; };  // offset: within the module's thread-local block
    std::vector<TlsDescriptor> tls_descriptors;   // filled in by core/tls.cpp
};

class Loader {
public:
    // The host's own version of an imported symbol (its guest address), or 0. It wins over the guest's.
    using HostSymbol = std::function<uint64_t(std::string_view)>;

    Loader() = default;
    Loader(const Loader &) = delete;
    Loader &operator=(const Loader &) = delete;
    ~Loader();

    // `build_id` in hexadecimal: the one the translated code was made from. Empty: not checked.
    const Module &load(std::string name, std::span<const uint8_t> file, uint64_t base, std::string_view build_id = {});
    // Relocates every module loaded since the last call; earlier modules' symbols are visible to it.
    LinkReport link(const HostSymbol &host = {});
    // Address of an exported symbol in the first module that has it, or 0.
    uint64_t find(std::string_view symbol) const;
    const std::vector<Module *> &modules() const { return modules_; }

private:
    std::vector<Module *> modules_;
    size_t linked_ = 0;
};

// LZ4 block decompression; false if the data is damaged or does not fill `out` exactly.
bool lz4_block(std::span<const uint8_t> in, std::span<uint8_t> out);

}  // namespace nx
