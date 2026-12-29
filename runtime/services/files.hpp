// Files on the host behind the game's file system calls.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nx {
struct FileReads { uint64_t bytes, reads; std::string last; };
FileReads romfs_reads();  // so far

// ---- romfs_image.cpp: a folder as the RomFS image that the game expects. The files' contents stay where they are.
struct RomImage {
    static constexpr uint64_t kData = 0x200;  // where the first file begins
    struct File { uint64_t start, size; std::string path; };
    uint8_t header[kData] = {};
    uint64_t tables_at = 0, size = 0;
    std::vector<uint8_t> tables;
    std::vector<File> files;  // sorted by start; what is between them reads as zeros
};
RomImage romfs_image(const std::string &folder);  // throws std::filesystem::filesystem_error

// The game's RomFS, served from the folder it was extracted to. Null if there is none.
bool romfs_open(const char *folder, std::string &why);
// Where saves, cache and temporary storage go: one folder for each.
void saves_open(std::string folder);

// The same saves, as the applet service sees them. Types as in saves.hpp; results are the console's.
uint32_t save_ensure(uint8_t type, const uint8_t *user);
uint32_t save_size(uint8_t type, const uint8_t *user, int64_t &data, int64_t &journal);
uint32_t save_extend(uint8_t type, const uint8_t *user, int64_t data, int64_t journal);
uint32_t cache_create(uint16_t index, int64_t data, int64_t journal);
}  // namespace nx
