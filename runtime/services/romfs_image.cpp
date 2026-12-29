// The game's RomFS as one image, from a folder with its files. The layout is that of LASRecomp's romfs_build.c, byte for byte (compared
// by tests/runtime/romfs_compare.cpp), except for names that begin with a dot: LASRecomp leaves all of them out, but the list of the
// modules a game may load is in a folder called ".nrr". Here only what macOS leaves behind is left out.
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "files.hpp"

namespace fs = std::filesystem;
namespace nx {
namespace {
constexpr uint32_t kNone = 0xFFFFFFFF;

struct Dir;
struct File { std::string name, path; uint64_t size = 0, data = 0; uint32_t entry = 0; const Dir *parent = nullptr; };
struct Dir {
    std::string name;
    const Dir *parent = nullptr;
    std::vector<std::unique_ptr<Dir>> dirs;
    std::vector<std::unique_ptr<File>> files;
    uint32_t entry = 0;
};

bool left_by_macos(const std::string &name) {
    if (name.starts_with("._")) return true;
    for (const char *n : {".DS_Store", ".Spotlight-V100", ".Trashes", ".fseventsd", ".TemporaryItems", ".DocumentRevisions-V100"})
        if (name == n) return true;
    return false;
}

std::unique_ptr<Dir> scan(const fs::path &path, std::string name, const Dir *parent) {  // throws fs::filesystem_error
    auto d = std::make_unique<Dir>();
    d->name = std::move(name), d->parent = parent;
    for (const auto &e : fs::directory_iterator(path)) {
        std::string n = e.path().filename().string();
        if (left_by_macos(n)) continue;
        if (e.is_directory()) {
            d->dirs.push_back(scan(e.path(), std::move(n), d.get()));
        } else if (e.is_regular_file()) {
            auto &f = d->files.emplace_back(std::make_unique<File>());
            f->path = e.path().string(), f->size = e.file_size(), f->name = std::move(n), f->parent = d.get();
        }
    }
    const auto by_name = [](const auto &a, const auto &b) { return a->name < b->name; };
    std::sort(d->dirs.begin(), d->dirs.end(), by_name);
    std::sort(d->files.begin(), d->files.end(), by_name);
    return d;
}

void flatten(Dir &d, std::vector<Dir *> &dirs, std::vector<File *> &files) {
    for (auto &f : d.files) files.push_back(f.get());
    for (auto &c : d.dirs) dirs.push_back(c.get());
    for (auto &c : d.dirs) flatten(*c, dirs, files);
}

uint32_t hash(uint32_t parent, const std::string &name) {
    uint32_t h = parent ^ 123456789;
    for (unsigned char c : name) h = (h >> 5 | h << 27) ^ c;
    return h;
}
uint32_t buckets(uint32_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    while (n % 2 == 0 || n % 3 == 0 || n % 5 == 0 || n % 7 == 0 || n % 11 == 0 || n % 13 == 0 || n % 17 == 0) n++;
    return n;
}

template <class T> void put(std::vector<uint8_t> &t, size_t at, T v) { std::memcpy(t.data() + at, &v, sizeof v); }
void add_name(std::vector<uint8_t> &t, const std::string &name) {
    t.insert(t.end(), name.begin(), name.end());
    t.resize((t.size() + 3) & ~size_t(3));
}

// The entry after this one in the same folder
template <class T> uint32_t next(const std::vector<std::unique_ptr<T>> &all, const T *one) {
    const auto it = std::lower_bound(all.begin(), all.end(), one->name, [](const auto &a, const std::string &n) { return a->name < n; }) + 1;
    return it == all.end() ? kNone : (*it)->entry;
}
}  // namespace

RomImage romfs_image(const std::string &folder) {
    const auto root = scan(folder, "", nullptr);
    std::vector<Dir *> dirs{root.get()};
    std::vector<File *> files;
    flatten(*root, dirs, files);

    uint64_t at = 0;
    uint32_t entry = 0;
    for (Dir *d : dirs) d->entry = entry, entry += 0x18 + ((d->name.size() + 3) & ~size_t(3));
    entry = 0;
    for (File *f : files) {
        f->entry = entry, entry += 0x20 + ((f->name.size() + 3) & ~size_t(3));
        at = (at + 15) & ~15ull, f->data = at, at += f->size;
    }

    std::vector<uint32_t> dir_hash(buckets(uint32_t(dirs.size())), kNone), file_hash(buckets(uint32_t(files.size())), kNone);
    std::vector<uint8_t> dir_table, file_table;
    for (const Dir *d : dirs) {
        const uint32_t parent = d->parent ? d->parent->entry : 0;
        uint32_t &bucket = dir_hash[hash(parent, d->name) % dir_hash.size()];
        dir_table.resize(d->entry + 0x18);
        put(dir_table, d->entry, parent);
        put(dir_table, d->entry + 4, d->parent ? next(d->parent->dirs, d) : kNone);
        put(dir_table, d->entry + 8, d->dirs.empty() ? kNone : d->dirs[0]->entry);
        put(dir_table, d->entry + 12, d->files.empty() ? kNone : d->files[0]->entry);
        put(dir_table, d->entry + 16, bucket);
        put(dir_table, d->entry + 20, uint32_t(d->name.size()));
        add_name(dir_table, d->name);
        bucket = d->entry;
    }
    for (const File *f : files) {
        uint32_t &bucket = file_hash[hash(f->parent->entry, f->name) % file_hash.size()];
        file_table.resize(f->entry + 0x20);
        put(file_table, f->entry, f->parent->entry);
        put(file_table, f->entry + 4, next(f->parent->files, f));
        put(file_table, f->entry + 8, f->data);
        put(file_table, f->entry + 16, f->size);
        put(file_table, f->entry + 24, bucket);
        put(file_table, f->entry + 28, uint32_t(f->name.size()));
        add_name(file_table, f->name);
        bucket = f->entry;
    }

    RomImage r;
    r.tables_at = (RomImage::kData + at + 3) & ~3ull;
    uint64_t header[10] = {0x50}, *h = header + 1;
    const auto add = [&](const auto &table) {
        const size_t size = table.size() * sizeof table[0];
        *h++ = r.tables_at + r.tables.size(), *h++ = size;
        const auto *p = reinterpret_cast<const uint8_t *>(table.data());
        r.tables.insert(r.tables.end(), p, p + size);
    };
    add(dir_hash), add(dir_table), add(file_hash), add(file_table);
    header[9] = RomImage::kData;
    std::memcpy(r.header, header, sizeof header);
    r.size = r.tables_at + r.tables.size();
    for (File *f : files) r.files.push_back({RomImage::kData + f->data, f->size, std::move(f->path)});
    return r;
}
}  // namespace nx
