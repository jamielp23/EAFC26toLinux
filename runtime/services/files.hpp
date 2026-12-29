// Files on the host behind the game's file system calls.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace nx {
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
