// Save data as folders. Changes go to a working copy and become permanent all at once with the game's commit, as on the console:
//   <save>/0  what was committed last      <save>/1  the working copy      <save>/_  a commit under way
// The method (rename 0 to _, copy 1 over it, rename _ to 0) survives being interrupted at any point.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nx {
enum SaveType : uint8_t { kSystemSave = 0, kAccountSave, kBcatSave, kDeviceSave, kTemporarySave, kCacheSave };

struct SaveKey {
    uint8_t type = 0;
    uint16_t index = 0;  // of a cache storage
    uint8_t user[16] = {};
    uint64_t id() const;  // stable, and tells type and index
};
struct SaveSize { int64_t data = 0, journal = 0; };

class SaveStore {
public:
    explicit SaveStore(std::string folder) : folder_(std::move(folder)) {}
    bool exists(const SaveKey &k) const;
    bool create(const SaveKey &k, SaveSize size) const;  // false: the host refused
    bool remove(const SaveKey &k) const;
    SaveSize size(const SaveKey &k) const;
    bool resize(const SaveKey &k, SaveSize size) const;
    std::string path(const SaveKey &k) const;
    std::vector<SaveKey> list() const;
    // Puts the working copy in order (dropping what was never committed) and returns its folder; empty: the host refused.
    std::string mount(const SaveKey &k) const;
    bool commit(const SaveKey &k) const;

private:
    std::string folder_;
};
}  // namespace nx
