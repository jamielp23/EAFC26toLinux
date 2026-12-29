// Graphics. The game draws through NVN, whose functions it asks for by name. The objects and the recording of command lists are
// LASRecomp's (nvn/objects.c, cmdbuf.c, formats.c, tegra.c), compiled unchanged; what runs the lists is ours.
//
// Nothing is drawn yet: the lists run without a graphics card. What the processor can see of them happens (fences, events, counters,
// copies between buffers), the display's pace is kept, and every shader is translated to find out which ones can be.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace nx {
uint64_t graphics_function(std::string_view name);  // the host's version of an imported graphics function, or 0
void graphics_folder(const char *folder);           // where translated shaders go; without it they are only counted
void graphics_report();                             // what was asked of it, for the start report
uint64_t frames_shown();

// shaders.cpp: `code` as the game hands it over; `limit` bytes of it may be read. Copied; the work happens on another thread.
void shader_seen(const uint8_t *code, uint64_t limit, int stage);
void shader_folder(const char *folder);
void shader_report();
}  // namespace nx
