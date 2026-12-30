// Times how long the graphics driver takes for fragment shaders, each compiled on its own (VK_EXT_graphics_pipeline_library), and says
// where in the driver the time goes. For tests/game/slow_shaders.py.
//   time_shaders [--plain] <shader.spv>...     --plain: asks the driver not to optimise
#include <dlfcn.h>
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace {
#define VK(call) do { if (const VkResult r_ = (call); r_ != VK_SUCCESS) std::printf("failed (%d): %s\n", r_, #call), std::exit(2); } while (0)

constexpr unsigned kMost = 40000;
void *samples[kMost];
volatile unsigned taken;
void sample(int, siginfo_t *, void *context) {
    if (taken < kMost) samples[taken] = reinterpret_cast<void *>(static_cast<ucontext_t *>(context)->uc_mcontext.gregs[REG_RIP]), taken = taken + 1;
}
void every(int microseconds) {
    const itimerval t{{0, microseconds}, {0, microseconds}};
    setitimer(ITIMER_PROF, &t, nullptr);
}
// The places that took most, as file+offset of stretches of 64 bytes
void places() {
    std::map<std::string, unsigned> of;
    for (unsigned i = 0; i < taken; i++) {
        Dl_info d{};
        char b[200];
        const char *file = dladdr(samples[i], &d) && d.dli_fname ? std::strrchr(d.dli_fname, '/') : nullptr;
        std::snprintf(b, sizeof b, "%s+%zx", file ? file + 1 : "?", (static_cast<char *>(samples[i]) - static_cast<char *>(d.dli_fbase)) & ~size_t(63));
        of[b]++;
    }
    std::vector<std::pair<std::string, unsigned>> v(of.begin(), of.end());
    std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    std::printf("  of %u samples:", unsigned(taken));
    for (size_t i = 0; i < v.size() && i < 24; i++) std::printf(" %s x%u", v[i].first.c_str(), v[i].second);
    std::printf("\n");
}
}  // namespace

int main(int count, char **files) {
    const bool plain = count > 1 && !std::strcmp(files[1], "--plain");
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "time_shaders", 1, nullptr, 0, VK_API_VERSION_1_3};
    const VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, nullptr};
    VkInstance instance;
    VK(vkCreateInstance(&ii, nullptr, &instance));
    uint32_t n = 1;
    VkPhysicalDevice card{};
    vkEnumeratePhysicalDevices(instance, &n, &card);
    if (!n) { std::printf("no Vulkan device\n"); return 2; }
    vkEnumerateDeviceExtensionProperties(card, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> have(n);
    vkEnumerateDeviceExtensionProperties(card, nullptr, &n, have.data());
    const auto has = [&](const char *name) { return std::any_of(have.begin(), have.end(), [&](const auto &e) { return !std::strcmp(e.extensionName, name); }); };
    if (!has(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME)) { std::printf("the driver cannot compile a fragment shader on its own\n"); return 2; }
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT library{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT, nullptr, 0};
    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, f13.pNext = &library;
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, f12.pNext = &f13;
    VkPhysicalDeviceVulkan11Features f11{};
    f11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, f11.pNext = &f12;
    VkPhysicalDeviceFeatures2 f{};
    f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, f.pNext = &f11;
    vkGetPhysicalDeviceFeatures2(card, &f);
    VkPhysicalDeviceDriverProperties driver{};
    driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceProperties2 about{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver, {}};
    vkGetPhysicalDeviceProperties2(card, &about);
    std::printf("driver: %s, %s\n", about.properties.deviceName, driver.driverInfo);
    const float one = 1;
    const VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &one};
    const char *want[] = {VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME};
    const VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f, 0, 1, &qi, 0, nullptr, 2, want, nullptr};
    VkDevice device;
    VK(vkCreateDevice(card, &di, nullptr, &device));

    // As runtime/graphics/vulkan.cpp has them. Set 3: the pools (runtime/graphics/maxwell_extra.inc).
    std::vector<VkDescriptorSetLayoutBinding> of[4];
    for (int s = 0; s < 3; s++)
        for (uint32_t i = 0; i < 20; i++) of[s].push_back({i, s ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr});
    for (uint32_t i = 0; i < 35; i++) {
        const VkDescriptorType t = i < 16 ? i % 8 == 7 ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : i == 16 ? VK_DESCRIPTOR_TYPE_SAMPLER
                                 : (i - 17) % 6 == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        of[3].push_back({i, t, 4096, VK_SHADER_STAGE_ALL, nullptr});
    }
    VkDescriptorSetLayout sets[4];
    for (int s = 0; s < 4; s++) {
        const VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, uint32_t(of[s].size()), of[s].data()};
        VK(vkCreateDescriptorSetLayout(device, &li, nullptr, &sets[s]));
    }
    const VkPushConstantRange push{VK_SHADER_STAGE_ALL, 0, 128};
    const VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 4, sets, 1, &push};
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(device, &li, nullptr, &layout));

    struct sigaction act{};
    act.sa_sigaction = sample, act.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &act, nullptr);
    for (int i = 1 + plain; i < count; i++) {
        std::ifstream in(files[i], std::ios::binary);
        const std::vector<char> code{std::istreambuf_iterator<char>(in), {}};
        const VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, code.size(), reinterpret_cast<const uint32_t *>(code.data())};
        VkShaderModule module;
        VK(vkCreateShaderModule(device, &mi, nullptr, &module));
        const VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, module, "main", nullptr};
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, ds.maxDepthBounds = 1;
        const VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, nullptr, 0, 0, nullptr, VK_FORMAT_D32_SFLOAT, VK_FORMAT_UNDEFINED};
        const VkGraphicsPipelineLibraryCreateInfoEXT part{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, &ri, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT};
        VkGraphicsPipelineCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, pi.pNext = &part;
        pi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | (plain ? VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT : 0);
        pi.stageCount = 1, pi.pStages = &stage, pi.layout = layout, pi.pMultisampleState = &ms, pi.pDepthStencilState = &ds;
        VkPipeline p;
        taken = 0;
        every(1000);
        const auto begin = std::chrono::steady_clock::now();
        VK(vkCreateGraphicsPipelines(device, {}, 1, &pi, nullptr, &p));
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        every(0);
        std::printf("%.2f s: %s\n", s, files[i]);
        if (s > 1) places();
        std::fflush(stdout);
    }
    return 0;
}
