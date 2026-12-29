// The file system service (fsp-srv): the game's RomFS, and its saves. Command numbers and structures: switchbrew.org, "Filesystem services".
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>

#include "../core/core.hpp"
#include "files.hpp"
#include "saves.hpp"

extern "C" {
#include "ipc.h"
extern const uint8_t g_user_id[16];  // LASRecomp's acc.c: the one local user
}

namespace nx {
namespace {
constexpr uint32_t error(uint32_t description) { return 2 | description << 9; }
constexpr uint32_t kPathNotFound = error(1), kPathAlreadyExists = error(2), kDirectoryNotEmpty = error(8), kNoSpace = error(30), kTargetNotFound = error(1002),
                   kNoSdCard = error(2001), kOutOfRange = error(3005), kHostFailure = error(4000), kInvalidPath = error(6002), kWriteNotPermitted = error(6203),
                   kReadNotPermitted = error(6202), kAppendNotPermitted = error(6201), kUnsupported = error(6300);

uint32_t host_error() {
    switch (errno) {
    case ENOENT: case ENOTDIR: return kPathNotFound;
    case EEXIST: return kPathAlreadyExists;
    case ENOTEMPTY: return kDirectoryNotEmpty;
    case ENOSPC: case EDQUOT: return kNoSpace;
    default: LOG("[fs] the host failed: %s\n", strerror(errno)); return kHostFailure;
    }
}

uint8_t *host(uint64_t a) { return reinterpret_cast<uint8_t *>(a); }
template <class T> void out(IpcResp *r, uint32_t at, T v) {
    std::memcpy(r->data + at, &v, sizeof v);
    resp_size(r, at + sizeof v);
}
template <class T> T in(const IpcReq *r, uint32_t at) {
    T v;
    std::memcpy(&v, r->data + at, sizeof v);
    return v;
}
template <class T> void give(IpcResp *resp, const char *name, ServiceHandler h, T *state) {
    Service *s = service_new(name, h, state);
    s->on_close = [](Service *s) { delete static_cast<T *>(s->state); s->state = nullptr; };
    ipc_return_object(resp, s);
}
[[noreturn]] void missing(const Service *s, const IpcReq *req) {
    FATAL("the game uses %s command %u, which the runtime does not have yet\n", s->name, req->cmd);
}

// ---- RomFS
RomImage g_romfs;
std::string g_romfs_why = "no folder was given";
std::unique_ptr<std::atomic<int>[]> g_romfs_files;  // open files, -1: not yet

void read_part(uint8_t *to, uint64_t from, uint64_t size, const uint8_t *part, uint64_t start, uint64_t length) {
    const uint64_t a = std::max(from, start), b = std::min(from + size, start + length);
    if (a < b) std::memcpy(to + (a - from), part + (a - start), b - a);
}

std::atomic<uint64_t> g_read_bytes, g_reads;
std::atomic<const char *> g_read_last{""};

void read_romfs(uint8_t *to, uint64_t from, uint64_t size) {
    g_reads++, g_read_bytes += size;
    std::memset(to, 0, size);
    read_part(to, from, size, g_romfs.header, 0, sizeof g_romfs.header);
    read_part(to, from, size, g_romfs.tables.data(), g_romfs.tables_at, g_romfs.tables.size());
    const RomImage::File *first = g_romfs.files.data(), *e = first + g_romfs.files.size();
    for (auto *f = std::partition_point(first, e, [&](const RomImage::File &x) { return x.start + x.size <= from; }); f != e && f->start < from + size; f++) {
        std::atomic<int> &slot = g_romfs_files[f - first];
        int fd = slot;
        if (fd < 0) {
            fd = open(f->path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) FATAL("a game file cannot be opened: %s\n", strerror(errno));
            LOG("[fs] first read of %s\n", f->path.c_str() + g_romfs_why.size());
            int none = -1;
            if (!slot.compare_exchange_strong(none, fd)) close(fd), fd = none;
        }
        for (uint64_t at = std::max(from, f->start), end = std::min(from + size, f->start + f->size); at < end;) {
            const ssize_t n = pread(fd, to + (at - from), end - at, off_t(at - f->start));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) FATAL("a game file cannot be read (%s): %s\n", n ? strerror(errno) : "it became shorter", f->path.c_str() + g_romfs_why.size());
            at += uint64_t(n);
        }
        g_read_last = f->path.c_str() + g_romfs_why.size();
    }
}

void storage(Service *s, IpcReq *req, IpcResp *resp) {
    switch (req->cmd) {
    case 0: {  // Read(offset, size)
        const auto from = in<int64_t>(req, 0), size = in<int64_t>(req, 8);
        const IpcBuf *b = out_buf(req, 0);
        if (from < 0 || size < 0 || uint64_t(from) > g_romfs.size || uint64_t(size) > g_romfs.size - uint64_t(from) || (size && (!b || uint64_t(size) > b->size)))
            resp->result = kOutOfRange;
        else if (size) read_romfs(host(b->addr), uint64_t(from), uint64_t(size));
        break;
    }
    case 1: case 3: resp->result = kUnsupported; break;  // Write, SetSize
    case 2: break;                                       // Flush
    case 4: out(resp, 0, int64_t(g_romfs.size)); break;  // GetSize
    case 5: resp_size(resp, 0x40); break;                // OperateRange: cache hints, and a query about the medium (nothing special)
    default: missing(s, req);
    }
}

// ---- Saves
std::unique_ptr<SaveStore> g_saves;
std::mutex g_lock;  // everything that changes saves
struct Mount { std::string root; int users; };
std::map<uint64_t, Mount> g_mounts;  // by save id

struct FileSystem {
    SaveKey key;
    std::string root;
    bool read_only;
    ~FileSystem() {
        std::lock_guard lock(g_lock);
        if (auto it = g_mounts.find(key.id()); it != g_mounts.end() && !--it->second.users) g_mounts.erase(it);
    }
};

int64_t used(const std::string &root) {
    int64_t n = 0;
    std::error_code e;
    for (std::filesystem::recursive_directory_iterator it(root, e), end; !e && it != end; it.increment(e)) {
        std::error_code ignore;
        if (it->is_regular_file(ignore)) n += int64_t(it->file_size(ignore) + 0x3FFF & ~0x3FFFull);
    }
    return n;
}

struct File {
    int fd;
    uint32_t mode;  // 1 read, 2 write, 4 append
    ~File() { close(fd); }
};

void file(Service *s, IpcReq *req, IpcResp *resp) {
    auto *f = static_cast<File *>(s->state);
    struct stat st;
    if (fstat(f->fd, &st)) { resp->result = host_error(); return; }
    switch (req->cmd) {
    case 0: {  // Read(option, offset, size)
        const auto from = in<int64_t>(req, 8), size = in<int64_t>(req, 16);
        const IpcBuf *b = out_buf(req, 0);
        if (!(f->mode & 1)) { resp->result = kReadNotPermitted; break; }
        if (from < 0 || size < 0 || from > st.st_size || (size && (!b || uint64_t(size) > b->size))) { resp->result = kOutOfRange; break; }
        int64_t done = 0;
        while (done < size) {
            const ssize_t n = pread(f->fd, host(b->addr) + done, size_t(size - done), from + done);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) { resp->result = host_error(); return; }
            if (!n) break;
            done += n;
        }
        out(resp, 0, done);
        break;
    }
    case 1: {  // Write(option, offset, size)
        const auto from = in<int64_t>(req, 8), size = in<int64_t>(req, 16);
        const IpcBuf *b = in_buf(req, 0);
        if (!(f->mode & 2)) { resp->result = kWriteNotPermitted; break; }
        if (from < 0 || size < 0 || (size && (!b || uint64_t(size) > b->size))) { resp->result = kOutOfRange; break; }
        if (from + size > st.st_size && !(f->mode & 4)) { resp->result = kAppendNotPermitted; break; }
        for (int64_t done = 0; done < size;) {
            const ssize_t n = pwrite(f->fd, host(b->addr) + done, size_t(size - done), from + done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { resp->result = host_error(); return; }
            done += n;
        }
        break;
    }
    case 2: break;  // Flush: into the working copy, which is not permanent anyway
    case 3:         // SetSize
        if (!(f->mode & 2)) resp->result = kWriteNotPermitted;
        else if (in<int64_t>(req, 0) < 0) resp->result = kOutOfRange;
        else if (ftruncate(f->fd, in<int64_t>(req, 0))) resp->result = host_error();
        break;
    case 4: out(resp, 0, int64_t(st.st_size)); break;
    case 5: resp_size(resp, 0x40); break;  // OperateRange, see above
    default: missing(s, req);
    }
}

struct Entry {  // nn::fs::DirectoryEntry
    char name[0x301];
    uint8_t attributes, pad1[2];
    int8_t type;
    uint8_t pad2[3];
    int64_t size;
};
static_assert(sizeof(Entry) == 0x310 && offsetof(Entry, type) == 0x304 && offsetof(Entry, size) == 0x308);
struct Directory { std::vector<Entry> entries; size_t at = 0; };

void directory(Service *s, IpcReq *req, IpcResp *resp) {
    auto *d = static_cast<Directory *>(s->state);
    if (req->cmd == 0) {  // Read
        const IpcBuf *b = out_buf(req, 0);
        const size_t n = b ? std::min<size_t>(b->size / sizeof(Entry), d->entries.size() - d->at) : 0;
        if (n) std::memcpy(host(b->addr), &d->entries[d->at], n * sizeof(Entry));
        d->at += n;
        out(resp, 0, int64_t(n));
    } else if (req->cmd == 1) {
        out(resp, 0, int64_t(d->entries.size()));
    } else {
        missing(s, req);
    }
}

// The host's path for one of the game's, or false: the game must not get out of the save's folder.
bool host_path(const FileSystem &f, const IpcReq *req, int i, std::string &to) {
    const IpcBuf *b = i < req->nx ? &req->x[i] : i < req->na ? &req->a[i] : nullptr;
    if (!b || !b->size) return false;
    const auto *p = reinterpret_cast<const char *>(b->addr);
    const std::string_view path(p, strnlen(p, b->size));
    if (path.empty() || path[0] != '/') return false;
    for (size_t at = 0; at < path.size();) {
        const size_t end = std::min(path.find('/', at), path.size());
        if (path.substr(at, end - at) == "..") return false;
        at = end + 1;
    }
    to = f.root + std::string(path);
    while (to.size() > f.root.size() && to.back() == '/') to.pop_back();
    return true;
}

void filesystem_command(Service *s, IpcReq *req, IpcResp *resp) {
    auto *f = static_cast<FileSystem *>(s->state);
    std::lock_guard lock(g_lock);
    std::string p, q;
    std::error_code e;
    if (req->cmd == 10) {  // Commit
        if (f->read_only || f->key.type == kTemporarySave) return;
        if (!g_saves->commit(f->key)) LOG("[save] a commit failed\n"), resp->result = kHostFailure;
        else LOG("[save] committed\n");
        return;
    }
    if (req->cmd == 16) {  // GetFileSystemAttribute: what names and paths may be. No path comes with it.
        // libnx's fs.h: a byte for each of the 13 limits (is it given?), from 0x28 on the limits as numbers; the ones in UTF-16 are not given.
        static_assert(NAME_MAX == 255);
        const int32_t limits[4] = {NAME_MAX, NAME_MAX, 0x300, 0x300};  // name of a directory, of a file; path of a directory, of a file
        for (uint32_t i = 0; i < 4; i++) out(resp, i, uint8_t(1)), out(resp, 0x28 + 4 * i, limits[i]);
        resp_size(resp, 0xC0);
        return;
    }
    if (req->cmd > 14) missing(s, req);
    if (!host_path(*f, req, 0, p)) { resp->result = kInvalidPath; return; }
    if (f->read_only && (req->cmd < 7 || req->cmd == 13)) { resp->result = kWriteNotPermitted; return; }
    struct stat st;
    switch (req->cmd) {
    case 0: {  // CreateFile(option, size)
        const int64_t size = in<int64_t>(req, 8);
        if (size < 0) { resp->result = kOutOfRange; break; }
        const int fd = open(p.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0644);
        if (fd < 0 || ftruncate(fd, size)) resp->result = host_error();
        if (fd >= 0) close(fd);
        break;
    }
    case 1: if (unlink(p.c_str())) resp->result = errno == EISDIR ? kPathNotFound : host_error(); break;
    case 2: if (mkdir(p.c_str(), 0755)) resp->result = host_error(); break;
    case 3: if (rmdir(p.c_str())) resp->result = host_error(); break;
    case 4: case 13:  // DeleteDirectoryRecursively, CleanDirectoryRecursively
        if (stat(p.c_str(), &st) || !S_ISDIR(st.st_mode)) { resp->result = kPathNotFound; break; }
        if (req->cmd == 4) std::filesystem::remove_all(p, e);
        else for (std::filesystem::directory_iterator it(p, e), end; !e && it != end; it.increment(e)) std::filesystem::remove_all(it->path(), e);
        if (e) errno = e.value(), resp->result = host_error();
        break;
    case 5: case 6:  // RenameFile, RenameDirectory: never onto something
        if (!host_path(*f, req, 1, q)) { resp->result = kInvalidPath; break; }
        if (stat(p.c_str(), &st) || S_ISDIR(st.st_mode) != (req->cmd == 6)) resp->result = kPathNotFound;
        else if (!stat(q.c_str(), &st)) resp->result = kPathAlreadyExists;
        else if (rename(p.c_str(), q.c_str())) resp->result = host_error();
        break;
    case 7:  // GetEntryType
        if (stat(p.c_str(), &st)) resp->result = host_error();
        else out(resp, 0, uint32_t(S_ISDIR(st.st_mode) ? 0 : 1));
        break;
    case 8: {  // OpenFile(mode)
        const uint32_t mode = in<uint32_t>(req, 0);
        if (stat(p.c_str(), &st) || S_ISDIR(st.st_mode)) { resp->result = kPathNotFound; break; }
        if (f->read_only && mode & 2) { resp->result = kWriteNotPermitted; break; }
        const int fd = open(p.c_str(), (mode & 2 ? O_RDWR : O_RDONLY) | O_CLOEXEC);
        if (fd < 0) resp->result = host_error();
        else give(resp, "IFile", file, new File{fd, mode});
        break;
    }
    case 9: {  // OpenDirectory(filter): 1 directories, 2 files
        const uint32_t filter = in<uint32_t>(req, 0);
        DIR *d = opendir(p.c_str());
        if (!d) { resp->result = host_error(); break; }
        auto *list = new Directory;
        while (const dirent *i = readdir(d)) {
            const std::string_view n = i->d_name;
            if (n == "." || n == ".." || stat((p + "/" + i->d_name).c_str(), &st)) continue;
            const bool dir = S_ISDIR(st.st_mode);
            if (!(filter & (dir ? 1 : 2))) continue;
            Entry x{};
            std::memcpy(x.name, n.data(), std::min(n.size(), sizeof x.name - 1));
            x.attributes = dir, x.type = dir ? 0 : 1, x.size = dir ? 0 : int64_t(st.st_size);
            list->entries.push_back(x);
        }
        closedir(d);
        std::ranges::sort(list->entries, [](const Entry &a, const Entry &b) { return std::strcmp(a.name, b.name) < 0; });
        give(resp, "IDirectory", directory, list);
        break;
    }
    case 11: case 12: {  // GetFreeSpaceSize, GetTotalSpaceSize: as large as the game made it; else what the disk has
        int64_t size = g_saves->size(f->key).data;
        struct statvfs v;
        if (!size && !statvfs(f->root.c_str(), &v)) size = int64_t(v.f_bavail * v.f_frsize);
        out(resp, 0, req->cmd == 12 ? size : std::max<int64_t>(0, size - used(f->root)));
        break;
    }
    case 14:  // GetFileTimeStampRaw: created, accessed, modified, local time
        if (stat(p.c_str(), &st)) { resp->result = host_error(); break; }
        out(resp, 0, int64_t(st.st_mtime)), out(resp, 8, int64_t(st.st_atime)), out(resp, 16, int64_t(st.st_mtime)), out(resp, 24, uint64_t(0));
        break;
    default: missing(s, req);
    }
}

void filesystem(Service *s, IpcReq *req, IpcResp *resp) {
    filesystem_command(s, req, resp);
    std::string p;
    const auto *f = static_cast<FileSystem *>(s->state);
    if (!resp->result) return;
    const bool usable = host_path(*f, req, 0, p);
    LOG("[save] command %u failed for %s: 2002-%04u\n", req->cmd, usable ? p.c_str() + f->root.size() : "a path that cannot be used", resp->result >> 9);
}

SaveKey key_of(const uint8_t *attribute) {  // nn::fs::SaveDataAttribute
    SaveKey k;
    k.type = attribute[0x20];
    std::memcpy(&k.index, attribute + 0x22, 2);
    std::memcpy(k.user, attribute + 8, 16);
    return k;
}
bool key_of_id(uint64_t id, SaveKey &to) {
    for (const SaveKey &k : g_saves->list())
        if (k.id() == id) return to = k, true;
    return false;
}

void open_save(const IpcReq *req, IpcResp *resp, bool read_only) {
    const SaveKey k = key_of(req->data + 8);
    std::lock_guard lock(g_lock);
    if (!g_saves->exists(k)) {
        // The console makes these before the game starts, the first cache storage among them: the SDK stops the game if that is missing.
        const bool automatic = k.type == kAccountSave || k.type == kBcatSave || k.type == kDeviceSave || k.type == kTemporarySave || (k.type == kCacheSave && !k.index);
        if (!automatic || read_only) { resp->result = kTargetNotFound; return; }
        if (!g_saves->create(k, {})) { resp->result = kHostFailure; return; }
    }
    Mount &m = g_mounts[k.id()];
    if (!m.users) m.root = g_saves->mount(k);
    if (m.root.empty()) {
        g_mounts.erase(k.id());
        LOG("[save] %s cannot be used\n", g_saves->path(k).c_str());
        resp->result = kHostFailure;
        return;
    }
    m.users++;
    LOG("[save] opened save type %u, index %u%s\n", k.type, k.index, read_only ? ", read-only" : "");
    give(resp, "IFileSystem", filesystem, new FileSystem{k, m.root, read_only});
}

uint32_t create_save(const SaveKey &k, int64_t size, int64_t journal) {
    std::lock_guard lock(g_lock);
    LOG("[save] create save type %u, index %u, %lld + %lld bytes\n", k.type, k.index, (long long)size, (long long)journal);
    if (g_saves->exists(k)) return kPathAlreadyExists;
    return g_saves->create(k, {size, journal}) ? 0 : kHostFailure;
}
SaveKey key_for(uint8_t type, const uint8_t *user) {
    SaveKey k;
    k.type = type;
    if (type == kAccountSave) std::memcpy(k.user, user, 16);
    return k;
}

struct SaveInfo {  // nn::fs::SaveDataInfo
    uint64_t id;
    uint8_t space, type, pad[6], user[16];
    uint64_t system_id, title;
    int64_t size;
    uint16_t index;
    uint8_t rank, state, reserved[0x24];
};
static_assert(sizeof(SaveInfo) == 0x60 && offsetof(SaveInfo, index) == 0x38);
struct SaveList { std::vector<SaveInfo> entries; size_t at = 0; };

SaveInfo info_of(const SaveKey &k) {
    SaveInfo i{};
    i.id = k.id(), i.space = 1, i.type = k.type, i.title = g_process.title_id, i.size = g_saves->size(k).data, i.index = k.index;
    std::memcpy(i.user, k.user, 16);
    return i;
}
std::vector<SaveInfo> find_saves(const uint8_t *filter) {  // nn::fs::SaveDataFilter, or null
    std::vector<SaveInfo> v;
    std::lock_guard lock(g_lock);
    for (const SaveKey &k : g_saves->list()) {
        if (filter) {
            const SaveKey want = key_of(filter + 8);
            uint64_t title;
            std::memcpy(&title, filter + 8, 8);
            if ((filter[0] && title && title != g_process.title_id) || (filter[1] && want.type != k.type) || (filter[2] && std::memcmp(want.user, k.user, 16)) ||
                (filter[4] && want.index != k.index))
                continue;
        }
        v.push_back(info_of(k));
    }
    return v;
}
void save_list(Service *s, IpcReq *req, IpcResp *resp) {
    auto *l = static_cast<SaveList *>(s->state);
    if (req->cmd) missing(s, req);
    const IpcBuf *b = out_buf(req, 0);
    const size_t n = b ? std::min<size_t>(b->size / sizeof(SaveInfo), l->entries.size() - l->at) : 0;
    if (n) std::memcpy(host(b->addr), &l->entries[l->at], n * sizeof(SaveInfo));
    l->at += n;
    out(resp, 0, int64_t(n));
}
}  // namespace

FileReads romfs_reads() { return {g_read_bytes, g_reads, g_read_last.load()}; }
bool romfs_open(const char *folder, std::string &why) {
    try {
        g_romfs = romfs_image(folder);
        if (g_romfs.files.empty()) why = std::string("no files in ") + folder;
    } catch (const std::filesystem::filesystem_error &e) {
        why = e.what();
    }
    if (!why.empty()) {
        g_romfs_why = why;
        return false;
    }
    g_romfs_why = folder;  // (from here on: the length to cut off names in the log)
    g_romfs_files = std::make_unique<std::atomic<int>[]>(g_romfs.files.size());
    for (size_t i = 0; i < g_romfs.files.size(); i++) g_romfs_files[i] = -1;
    LOG("[fs] RomFS: %zu files, %llu bytes\n", g_romfs.files.size(), (unsigned long long)g_romfs.size);
    const auto has = [](const char *end) { return std::any_of(g_romfs.files.begin(), g_romfs.files.end(), [&](const auto &f) { return f.path.ends_with(end); }); };
    if (has(".nro") && !has(".nrr")) LOG("[fs] the RomFS has modules (.nro), but not the list of them (a file ending in .nrr, in the hidden folder .nrr)\n");
    return true;
}

void saves_open(std::string folder) {
    g_saves = std::make_unique<SaveStore>(std::move(folder));
    SaveKey temporary;
    temporary.type = kTemporarySave;
    g_saves->remove(temporary);  // it lasts as long as the game runs
}

uint32_t save_ensure(uint8_t type, const uint8_t *user) {
    const SaveKey k = key_for(type, user);
    std::lock_guard lock(g_lock);
    return g_saves->exists(k) || g_saves->create(k, {}) ? 0 : kHostFailure;
}
uint32_t save_size(uint8_t type, const uint8_t *user, int64_t &data, int64_t &journal) {
    const SaveKey k = key_for(type, user);
    std::lock_guard lock(g_lock);
    if (!g_saves->exists(k)) return kTargetNotFound;
    const SaveSize s = g_saves->size(k);
    data = s.data, journal = s.journal;
    return 0;
}
uint32_t save_extend(uint8_t type, const uint8_t *user, int64_t data, int64_t journal) {
    const SaveKey k = key_for(type, user);
    std::lock_guard lock(g_lock);
    if (!g_saves->exists(k)) return kTargetNotFound;
    return g_saves->resize(k, {data, journal}) ? 0 : kHostFailure;
}
uint32_t cache_create(uint16_t index, int64_t data, int64_t journal) {
    SaveKey k;
    k.type = kCacheSave, k.index = index;
    return create_save(k, data, journal);
}

static void fsp_srv_command(Service *s, IpcReq *req, IpcResp *resp) {
    const uint8_t *d = req->data;
    SaveKey k;
    switch (req->cmd) {
    case 1: break;                                 // SetCurrentProcess
    case 18: resp->result = kNoSdCard; break;      // OpenSdCardFileSystem
    case 22: case 35:                              // CreateSaveDataFileSystem, ...WithHashSalt
        resp->result = create_save(key_of(d), in<int64_t>(req, 0x40), in<int64_t>(req, 0x48));
        break;
    case 37: {                                     // CreateSaveDataFileSystemWithCreationInfo2: a buffer
        const IpcBuf *b = in_buf(req, 0);
        if (!b || b->size < 0x200) missing(s, req);
        resp->result = create_save(key_of(host(b->addr) + 8), int64_t(LD64(b->addr + 0x48)), int64_t(LD64(b->addr + 0x50)));
        break;
    }
    case 25: case 32: case 57: {                   // Delete, Extend(size, journal), ReadExtraData of a save by space and id
        std::lock_guard lock(g_lock);
        if (!key_of_id(in<uint64_t>(req, 8), k)) { resp->result = kTargetNotFound; break; }
        if (req->cmd == 25 && !g_saves->remove(k)) resp->result = kHostFailure;
        if (req->cmd == 32 && !g_saves->resize(k, {in<int64_t>(req, 16), in<int64_t>(req, 24)})) resp->result = kHostFailure;
        if (req->cmd == 57) {
            const IpcBuf *b = out_buf(req, 0);
            if (!b || b->size < 0x200) missing(s, req);
            uint8_t *x = host(b->addr);
            const SaveSize size = g_saves->size(k);
            std::memset(x, 0, 0x200);
            std::memcpy(x, &g_process.title_id, 8), std::memcpy(x + 8, k.user, 16), x[0x20] = k.type, std::memcpy(x + 0x22, &k.index, 2);
            std::memcpy(x + 0x40, &g_process.title_id, 8), std::memcpy(x + 0x58, &size.data, 8), std::memcpy(x + 0x60, &size.journal, 8);
        }
        break;
    }
    case 28: {                                     // DeleteSaveDataFileSystemBySaveDataAttribute(space, attribute)
        std::lock_guard lock(g_lock);
        k = key_of(d + 8);
        if (!g_saves->exists(k)) resp->result = kTargetNotFound;
        else if (!g_saves->remove(k)) resp->result = kHostFailure;
        break;
    }
    case 33: case 34: {                            // DeleteCacheStorage, GetCacheStorageSize (index)
        std::lock_guard lock(g_lock);
        k.type = kCacheSave, k.index = in<uint16_t>(req, 0);
        if (!g_saves->exists(k)) { resp->result = kTargetNotFound; break; }
        const SaveSize size = g_saves->size(k);
        if (req->cmd == 34) out(resp, 0, size.data), out(resp, 8, size.journal);
        else if (!g_saves->remove(k)) resp->result = kHostFailure;
        break;
    }
    case 51: open_save(req, resp, false); break;
    case 53: open_save(req, resp, true); break;
    case 60: case 61: give(resp, "ISaveDataInfoReader", save_list, new SaveList{find_saves(nullptr)}); break;
    case 62: {                                     // only cache storages
        uint8_t filter[0x48] = {0, 1};
        filter[8 + 0x20] = kCacheSave;
        give(resp, "ISaveDataInfoReader", save_list, new SaveList{find_saves(filter)});
        break;
    }
    case 67: {                                     // FindSaveDataWithFilter(space, filter)
        const auto found = find_saves(d + 8);
        const IpcBuf *b = out_buf(req, 0);
        if (!found.empty() && b && b->size >= sizeof(SaveInfo)) std::memcpy(host(b->addr), &found[0], sizeof(SaveInfo));
        out(resp, 0, int64_t(!found.empty()));
        break;
    }
    case 68: give(resp, "ISaveDataInfoReader", save_list, new SaveList{find_saves(d + 8)}); break;
    case 200:                                      // OpenDataStorageByCurrentProcess
        if (!g_romfs_files) FATAL("the game opens its files (RomFS), but they cannot be used: %s\n", g_romfs_why.c_str());
        ipc_return_object(resp, service_new("IStorage", storage, nullptr));
        break;
    case 202: case 203:                            // system data, patch data
        LOG("[fs] command %u: no such data (%llx)\n", req->cmd, (unsigned long long)in<uint64_t>(req, 8));
        resp->result = kTargetNotFound;
        break;
    case 1003: case 1004: case 1006: break;        // about the access log, which is off
    case 1005: out(resp, 0, uint32_t(0)); break;
    case 1011: out(resp, 0, uint32_t(0)), out(resp, 4, uint32_t(0)); break;
    default: missing(s, req);
    }
}
}  // namespace nx

extern "C" {
SERVICE("fsp-srv", fsp_srv) {
    nx::fsp_srv_command(s, req, resp);
    if (resp->result) LOG("[fs] command %u failed: 2002-%04u\n", req->cmd, resp->result >> 9);
}
}
