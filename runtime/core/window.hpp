// A window with the keyboard and the controllers that belong to it (window.cpp).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nx {
struct WindowInput {
    uint64_t buttons = 0;             // as in the console's memory for controllers
    int32_t stick[4] = {0, 0, 0, 0};  // left x, y, right x, y; -32767 to 32767
};
bool window_open(std::string &why);
std::vector<const char *> window_extensions();  // what Vulkan needs for it; none without a window
uint64_t window_surface(void *instance);        // a VkSurfaceKHR, or 0
WindowInput window_input();
bool window_closed();
}  // namespace nx
