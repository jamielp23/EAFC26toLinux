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
}  // namespace nx
