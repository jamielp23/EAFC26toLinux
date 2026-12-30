// Graphics. The game draws through NVN, whose functions it asks for by name. The objects and the recording of command lists are
// LASRecomp's (nvn/objects.c, cmdbuf.c, formats.c, tegra.c), compiled unchanged; what runs the lists is ours.
//
// The lists run on a graphics card (vulkan.cpp). Without one, only what the processor can see of them happens (fences, events, counters,
// copies between buffers). Either way the display's pace is kept, and every shader is translated to find out which ones can be.
// Pictures of the frames shown go to a folder, and with --window into a window.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace nx {
uint64_t graphics_function(std::string_view name);  // the host's version of an imported graphics function, or 0
void graphics_folder(const char *folder);           // where translated shaders go; without it they are only counted
void graphics_report();                             // what was asked of it, for the start report
uint64_t frames_shown();
void graphics_picture_after(double seconds);  // one more, that much later
void graphics_story(uint64_t draws);  // from how many draws in a frame on it may be written down step by step
void graphics_pictures(const char *folder, double every);  // keeps a picture of the frame shown, every so many seconds

// shaders.cpp: `code` as the game hands it over; `limit` bytes of it may be read. Copied; the work happens on another thread.
void shader_seen(const uint8_t *code, uint64_t limit, int stage, const uint8_t *constants, uint64_t constants_size);
// The constants that the compiler put beside the code, with the jump tables: for the next translation (under shader_translator()).
extern "C" const uint8_t *maxwell_x_constants;
extern "C" size_t maxwell_x_constants_size;
void shader_folder(const char *folder);
// Where a shader's instructions begin and how many bytes they are (0: not found), and a number to know them by.
uint64_t shader_constants(uint64_t code, uint64_t offset, uint64_t size);  // how many bytes of them can be read
std::pair<uint64_t, uint64_t> shader_extent(const uint8_t *code, uint64_t limit, int stage);
uint64_t shader_hash(const uint8_t *code, uint64_t size, int stage);
std::mutex &shader_translator();  // LASRecomp's keeps its settings in global variables: one at a time
void shader_report();
}  // namespace nx
