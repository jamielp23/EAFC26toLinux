// Draws what the game's command lists ask for, with Vulkan 1.3. Simple on purpose, because it has to be right first:
//  - one list at a time: recorded, handed in and waited for, so all that the game sees afterwards is done;
//  - every pass, computation and copy waits for everything before it; all images stay in the general layout;
//  - the game's memory pools are given to the card in place, where the driver allows it, and copied for each use where not;
//  - a texture is an image of its own, read from the game's memory at its first use. Two textures over the same memory see each other only if they have the same form.
// Whatever is left out is counted and named in the report.
#pragma once
#include <functional>
#include <string>
#include <vector>

extern "C" {
#include "nvn/nvn.h"
}

namespace nx {
struct VulkanOptions {
    bool draw = true, software = false;  // software: also with a driver that runs on the processor
    bool import = true, validate = false, window = false;
    std::string folder = "/tmp/nx-shaders";  // compiled shaders
};
void vulkan_options(const VulkanOptions &o);  // before the first use
bool vulkan_on();

void vulkan_memory(uint64_t at, uint64_t size);  // a memory pool begins, ends
void vulkan_memory_gone(uint64_t at);
void vulkan_program(NvnProgram *p);  // its shaders were set
void vulkan_texture_gone(NvnTexture *t);

// A list: begin, each command, end. false: not a command of the renderer's. `later`: to be done once the card has done what comes before.
void vulkan_begin();
bool vulkan_command(const CmdRec *r);
void vulkan_later(std::function<void()> f);
void vulkan_end();

bool vulkan_picture(NvnTexture *t, std::vector<uint8_t> &rgb);  // what a texture shows, three bytes for each place
void vulkan_show(NvnTexture *t);  // in the window, if there is one
void vulkan_look_at(float x, float y);  // a place of a picture of 1920 by 1080: the report says which draws change it, in the frames where that is on
void vulkan_look(bool on);
// A frame written down step by step, for the report: from `on` to off, which also gives a sheet with small pictures. Call it with off at
// every frame: in the frames after a story, the shaders that gave black or no numbers are followed step by step (trace.hpp), which ends there too.
void vulkan_story(bool on, std::vector<uint8_t> &rgb, uint32_t &width, uint32_t &height);
void vulkan_watch();  // before the first use: computations that write to textures of a few texels are followed until they first give no number
uint64_t vulkan_draws();
void vulkan_report();
std::string vulkan_busy();  // which steps of drawing have taken long since the last call
}  // namespace nx
