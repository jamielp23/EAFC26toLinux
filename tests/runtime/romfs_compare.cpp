// Lays out a folder with our code and with LASRecomp's, which has served a whole game, and compares the images. Usage: <folder>
#include <cstdio>
#include <cstring>

#include "../../runtime/services/files.hpp"
extern "C" {
#include "romfs_build.h"
}

int main(int, char **argv) {
    RomfsLayout theirs;
    char why[256] = "";
    if (!romfs_layout(argv[1], &theirs, why, sizeof why)) return std::puts(why), 2;
    const nx::RomImage ours = nx::romfs_image(argv[1]);
    bool same = ours.size == theirs.size && ours.tables_at == theirs.tables_off && ours.tables.size() == theirs.tables_size &&
                !std::memcmp(ours.header, theirs.header, sizeof ours.header) && !std::memcmp(ours.tables.data(), theirs.tables, theirs.tables_size) &&
                ours.files.size() == size_t(theirs.nfiles);
    for (int i = 0; same && i < theirs.nfiles; i++)
        same = ours.files[i].start == theirs.files[i].start && ours.files[i].size == theirs.files[i].size && ours.files[i].path == theirs.files[i].path;
    std::printf("%zu files, %llu bytes: %s\n", ours.files.size(), (unsigned long long)ours.size, same ? "the same" : "DIFFERENT");
    return !same;
}
