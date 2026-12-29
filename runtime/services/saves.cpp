#include "saves.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace nx {
namespace {
bool sync_path(const fs::path &p) {
    const int fd = open(p.c_str(), O_RDONLY);
    if (fd < 0) return false;
    const bool ok = !fsync(fd);
    close(fd);
    return ok;
}

// Makes `to` the same as `from`, safely on the disk.
bool mirror(const fs::path &from, const fs::path &to) {
    std::error_code e;
    fs::remove_all(to, e);
    if (e) return false;
    fs::copy(from, to, fs::copy_options::recursive, e);
    if (e) return false;
    for (fs::recursive_directory_iterator it(to, e), end; !e && it != end; it.increment(e))
        if (!sync_path(it->path())) return false;
    return !e && sync_path(to);
}
bool move(const fs::path &from, const fs::path &to) {
    std::error_code e;
    fs::rename(from, to, e);
    return !e && sync_path(to.parent_path());
}
}  // namespace

uint64_t SaveKey::id() const { return uint64_t(type + 1) << 32 | uint64_t(index) << 8 | 1; }

std::string SaveStore::path(const SaveKey &k) const {
    static const char *const names[] = {"system", "account", "bcat", "device", "temporary", "cache"};
    std::string s = folder_ + "/" + (k.type < 6 ? names[k.type] : "other");
    if (k.type == kAccountSave) {
        s += "-";
        char b[3];
        for (uint8_t v : k.user) std::snprintf(b, sizeof b, "%02x", v), s += b;
    }
    if (k.type == kCacheSave) s += "-" + std::to_string(k.index);
    return s;
}

bool SaveStore::exists(const SaveKey &k) const {
    std::error_code e;
    const fs::path p = path(k);
    return fs::is_directory(p / "0", e) || fs::is_directory(p / "_", e);
}

bool SaveStore::create(const SaveKey &k, SaveSize size) const {
    std::error_code e;
    fs::create_directories(fs::path(path(k)) / "0", e);
    return !e && resize(k, size);
}

bool SaveStore::remove(const SaveKey &k) const {
    std::error_code e;
    fs::remove_all(path(k), e);
    return !e;
}

SaveSize SaveStore::size(const SaveKey &k) const {
    SaveSize s;
    std::ifstream(path(k) + "/size") >> s.data >> s.journal;
    return s;
}
bool SaveStore::resize(const SaveKey &k, SaveSize s) const {
    std::ofstream f(path(k) + "/size");
    f << s.data << ' ' << s.journal << '\n';
    return bool(f.flush());
}

std::vector<SaveKey> SaveStore::list() const {
    std::vector<SaveKey> out;
    std::error_code e;
    for (fs::directory_iterator it(folder_, e), end; !e && it != end; it.increment(e)) {
        const std::string n = it->path().filename();
        SaveKey k;
        if (n == "bcat") k.type = kBcatSave;
        else if (n == "device") k.type = kDeviceSave;
        else if (n == "temporary") k.type = kTemporarySave;
        else if (n.starts_with("cache-")) k.type = kCacheSave, k.index = uint16_t(std::strtoul(n.c_str() + 6, nullptr, 10));
        else if (n.starts_with("account-") && n.size() == 8 + 32) {
            k.type = kAccountSave;
            for (int i = 0; i < 16; i++) k.user[i] = uint8_t(std::strtoul(n.substr(8 + i * 2, 2).c_str(), nullptr, 16));
        } else continue;
        if (exists(k)) out.push_back(k);
    }
    std::ranges::sort(out, {}, &SaveKey::id);
    return out;
}

std::string SaveStore::mount(const SaveKey &k) const {
    const fs::path p = path(k);
    std::error_code e;
    if (fs::is_directory(p / "0", e)) {
        fs::remove_all(p / "_", e);
        return mirror(p / "0", p / "1") ? (p / "1").string() : "";
    }
    // Interrupted while committing: the working copy is complete, and the commit is finished now.
    if (!fs::is_directory(p / "1", e) || !mirror(p / "1", p / "_") || !move(p / "_", p / "0")) return "";
    return (p / "1").string();
}

bool SaveStore::commit(const SaveKey &k) const {
    const fs::path p = path(k);
    std::error_code e;
    if (fs::is_directory(p / "0", e) && !move(p / "0", p / "_")) return false;
    return mirror(p / "1", p / "_") && move(p / "_", p / "0");
}
}  // namespace nx
