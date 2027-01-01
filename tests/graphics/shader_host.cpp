// Host side of run_shaders.py.
//   shader_host translate <words> <out.comp or .frag> [constants for c1]     a shader's instructions (a fragment shader's with its header) -> GLSL, through the runtime's translator
//   shader_host run <shader.spv> <constants> [invocations in the group]     runs it once on the first Vulkan device, with the pools below, and prints the output image.
//                                                constants: 256 bytes for c2, then 256 for c3 and 256 for c1
// Pools: textures 0 (2D, 8x8, two levels), 1 (2D array, 4x4x3), 2 (depth, 4x4), 3 (whole numbers, 4x4); images 5 (RGBA8), 6 (16-bit whole
// numbers), 7 (a buffer), 8 (2D array), 9 (for atomics), 10 (the output); samplers 0 (nearest), 1 (compares: reference <= texel).
#include "trace.hpp"

#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>
extern "C" {
#include "shader.h"
extern const uint8_t *maxwell_x_constants;
extern size_t maxwell_x_constants_size;
}

namespace {
std::vector<char> contents(const char *path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
void need(bool ok, const char *what) {
    if (!ok) std::fprintf(stderr, "failed: %s\n", what), std::exit(2);
}
#define VK(call) need((call) == VK_SUCCESS, #call)

VkInstance instance;
VkPhysicalDevice card;
VkDevice device;
VkQueue queue;
VkCommandBuffer commands;
VkPhysicalDeviceMemoryProperties memory_kinds;

VkDeviceMemory memory(VkMemoryRequirements r, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memory_kinds.memoryTypeCount; i++)
        if (r.memoryTypeBits >> i & 1 && (memory_kinds.memoryTypes[i].propertyFlags & want) == want) {
            const VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, i};
            VkDeviceMemory m;
            VK(vkAllocateMemory(device, &a, nullptr, &m));
            return m;
        }
    need(false, "a memory type");
    return {};
}

struct Buffer { VkBuffer buffer; void *data; };
Buffer make_buffer(uint64_t size, VkBufferUsageFlags use) {
    Buffer b;
    const VkBufferCreateInfo i{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, use, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VK(vkCreateBuffer(device, &i, nullptr, &b.buffer));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(device, b.buffer, &r);
    const VkDeviceMemory m = memory(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkBindBufferMemory(device, b.buffer, m, 0));
    VK(vkMapMemory(device, m, 0, size, 0, &b.data));
    return b;
}

// An image of 32-bit words or less per component, its texels made by a function: (x, y, layer, level, where to).
VkImage make_image(VkFormat f, uint32_t side, uint32_t height, uint32_t layers, uint32_t levels, uint32_t bytes, VkImageUsageFlags use, VkImageAspectFlags aspect,
                   const std::function<void(uint32_t, uint32_t, uint32_t, uint32_t, void *)> &texel) {
    const VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, VK_IMAGE_TYPE_2D, f, {side, height, 1}, levels, layers, VK_SAMPLE_COUNT_1_BIT,
                              VK_IMAGE_TILING_OPTIMAL, use | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage image;
    VK(vkCreateImage(device, &i, nullptr, &image));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(device, image, &r);
    VK(vkBindImageMemory(device, image, memory(r, 0), 0));
    const VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                 VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, {aspect, 0, levels, 0, layers}};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    for (uint32_t l = 0; l < levels; l++) {
        const uint32_t w = side >> l, h = height >> l ? height >> l : 1;
        const Buffer from = make_buffer(uint64_t(w) * h * layers * bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        for (uint32_t z = 0; z < layers; z++)
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++) texel(x, y, z, l, static_cast<char *>(from.data) + ((z * h + y) * w + x) * bytes);
        const VkBufferImageCopy c{0, 0, 0, {aspect, l, 0, layers}, {0, 0, 0}, {w, h, 1}};
        vkCmdCopyBufferToImage(commands, from.buffer, image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    return image;
}
VkImageView view(VkImage image, VkFormat f, VkImageViewType type, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
    const VkImageViewCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, image, type, f, {}, {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    VkImageView v;
    VK(vkCreateImageView(device, &i, nullptr, &v));
    return v;
}

int run(const char *spirv, const char *constants, uint32_t wide) {
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "shader_host", 1, nullptr, 0, VK_API_VERSION_1_3};
    const VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, nullptr};
    VK(vkCreateInstance(&ii, nullptr, &instance));
    uint32_t n = 1;
    vkEnumeratePhysicalDevices(instance, &n, &card);
    need(n == 1, "a Vulkan device");
    vkGetPhysicalDeviceMemoryProperties(card, &memory_kinds);
    VkPhysicalDeviceProperties about;
    vkGetPhysicalDeviceProperties(card, &about);
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12, {}};
    vkGetPhysicalDeviceFeatures2(card, &features);  // (everything the device has)
    need(f12.runtimeDescriptorArray && f12.descriptorBindingPartiallyBound && f12.shaderSampledImageArrayNonUniformIndexing && f12.shaderStorageImageArrayNonUniformIndexing &&
         features.features.shaderStorageImageReadWithoutFormat && features.features.shaderStorageImageWriteWithoutFormat, "the device's features");
    const float one = 1;
    const VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &one};
    const VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    VK(vkCreateDevice(card, &di, nullptr, &device));
    vkGetDeviceQueue(device, 0, 0, &queue);
    const VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, 0};
    VkCommandPool pool;
    VK(vkCreateCommandPool(device, &pi, nullptr, &pool));
    const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VK(vkAllocateCommandBuffers(device, &ai, &commands));
    const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, 0, nullptr};
    VK(vkBeginCommandBuffer(commands, &bi));

    // Set 0: constant buffers, the binding is the number. Set 3: the pools (runtime/graphics/maxwell_extra.inc).
    constexpr uint32_t kMany = 16;
    std::vector<VkDescriptorSetLayoutBinding> of[4];
    for (uint32_t i : {1u, 2u, 3u}) of[0].push_back({i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    for (uint32_t i = 0; i < 35; i++) {
        const VkDescriptorType t = i < 16 ? i % 8 == 7 ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : i == 16 ? VK_DESCRIPTOR_TYPE_SAMPLER
                                 : (i - 17) % 6 == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        of[3].push_back({i, t, kMany, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    }
    VkDescriptorSetLayout layouts[4];
    const std::vector<VkDescriptorBindingFlags> partly(35, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
    for (int s = 0; s < 4; s++) {
        const VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, uint32_t(of[s].size()), partly.data()};
        const VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fi, 0, uint32_t(of[s].size()), of[s].data()};
        VK(vkCreateDescriptorSetLayout(device, &li, nullptr, &layouts[s]));
    }
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 20 * kMany}, {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 4 * kMany},
                                          {VK_DESCRIPTOR_TYPE_SAMPLER, kMany}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 20 * kMany}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 4 * kMany}};
    const VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 4, 6, sizes};
    VkDescriptorPool descriptors;
    VK(vkCreateDescriptorPool(device, &dpi, nullptr, &descriptors));
    VkDescriptorSet sets[4];
    const VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptors, 4, layouts};
    VK(vkAllocateDescriptorSets(device, &dai, sets));
    const auto write = [&](uint32_t set, uint32_t binding, uint32_t at, const VkDescriptorImageInfo *im, const VkDescriptorBufferInfo *bu, const VkBufferView *bv) {
        VkDescriptorType t{};
        for (const auto &b : of[set]) if (b.binding == binding) t = b.descriptorType;
        const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[set], binding, at, 1, t, im, bu, bv};
        vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
    };
    const auto picture = [&](uint32_t binding, uint32_t at, VkImageView v) {
        const VkDescriptorImageInfo i{VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
        write(3, binding, at, &i, nullptr, nullptr);
    };
    const Buffer cb = make_buffer(0x30000, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const std::vector<char> words = contents(constants);
    need(words.size() == 768, "768 bytes of constants");
    for (uint32_t i = 0; i < 3; i++) {
        std::memcpy(static_cast<char *>(cb.data) + i * 0x10000, words.data() + i * 256, 256);
        const VkDescriptorBufferInfo b{cb.buffer, i * 0x10000, 0x10000};
        write(0, i == 2 ? 1 : 2 + i, 0, nullptr, &b, nullptr);
    }

    const VkImageUsageFlags kSampled = VK_IMAGE_USAGE_SAMPLED_BIT, kStorage = VK_IMAGE_USAGE_STORAGE_BIT;
    const auto four = [](uint32_t x, uint32_t y, uint32_t z, uint32_t l, void *to) {  // (what run_shaders.py expects)
        for (int k = 0; k < 4; k++) static_cast<float *>(to)[k] = float(k * 1000 + z * 200 + l * 100 + y * 10 + x);
    };
    const auto number = [](uint32_t x, uint32_t y, uint32_t z, uint32_t, void *to) { *static_cast<uint32_t *>(to) = 0x80000000u + z * 200 + y * 10 + x; };
    const VkImageAspectFlags kColour = VK_IMAGE_ASPECT_COLOR_BIT;
    picture(1, 0, view(make_image(VK_FORMAT_R32G32B32A32_SFLOAT, 8, 8, 1, 2, 16, kSampled, kColour, four), VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_VIEW_TYPE_2D));
    picture(4, 1, view(make_image(VK_FORMAT_R32G32B32A32_SFLOAT, 4, 4, 3, 1, 16, kSampled, kColour, four), VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_VIEW_TYPE_2D_ARRAY));
    picture(1, 2, view(make_image(VK_FORMAT_D32_SFLOAT, 4, 4, 1, 1, 4, kSampled, VK_IMAGE_ASPECT_DEPTH_BIT, [](uint32_t x, uint32_t y, uint32_t, uint32_t, void *to) {
        *static_cast<float *>(to) = float(y * 4 + x) / 16; }), VK_FORMAT_D32_SFLOAT, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT));
    picture(9, 3, view(make_image(VK_FORMAT_R32_UINT, 4, 4, 1, 1, 4, kSampled, kColour, number), VK_FORMAT_R32_UINT, VK_IMAGE_VIEW_TYPE_2D));
    const VkImage bytes = make_image(VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 1, 1, 4, kStorage, kColour, [](uint32_t x, uint32_t y, uint32_t, uint32_t, void *to) {
        const uint8_t v[4] = {uint8_t(x * 51), uint8_t(y * 51), 255, 0}; std::memcpy(to, v, 4); });
    picture(20, 5, view(bytes, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_VIEW_TYPE_2D)), picture(32, 5, view(bytes, VK_FORMAT_R32_UINT, VK_IMAGE_VIEW_TYPE_2D));
    const VkImage halves = make_image(VK_FORMAT_R16_UINT, 4, 4, 1, 1, 2, kStorage, kColour, [](uint32_t x, uint32_t y, uint32_t, uint32_t, void *to) {
        *static_cast<uint16_t *>(to) = uint16_t(0xFF00 + y * 16 + x); });
    picture(26, 6, view(halves, VK_FORMAT_R16_UINT, VK_IMAGE_VIEW_TYPE_2D)), picture(32, 6, view(halves, VK_FORMAT_R16_UINT, VK_IMAGE_VIEW_TYPE_2D));
    const Buffer list = make_buffer(256, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
    for (uint32_t i = 0; i < 64; i++) static_cast<uint32_t *>(list.data)[i] = i * 3;
    const VkBufferViewCreateInfo bvi{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, nullptr, 0, list.buffer, VK_FORMAT_R32_UINT, 0, VK_WHOLE_SIZE};
    VkBufferView list_view;
    VK(vkCreateBufferView(device, &bvi, nullptr, &list_view));
    write(3, 24, 7, nullptr, nullptr, &list_view);
    picture(27, 8, view(make_image(VK_FORMAT_R32_UINT, 4, 4, 3, 1, 4, kStorage, kColour, number), VK_FORMAT_R32_UINT, VK_IMAGE_VIEW_TYPE_2D_ARRAY));
    picture(32, 9, view(make_image(VK_FORMAT_R32_UINT, 4, 4, 1, 1, 4, kStorage, kColour, number), VK_FORMAT_R32_UINT, VK_IMAGE_VIEW_TYPE_2D));
    const VkImage out = make_image(VK_FORMAT_R32_UINT, 256, 1, 1, 1, 4, kStorage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, kColour, [](uint32_t, uint32_t, uint32_t, uint32_t, void *to) {
        *static_cast<uint32_t *>(to) = 0xDEADBEEF; });
    picture(26, 10, view(out, VK_FORMAT_R32_UINT, VK_IMAGE_VIEW_TYPE_2D));
    for (uint32_t i = 0; i < 2; i++) {
        VkSamplerCreateInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = VK_LOD_CLAMP_NONE;
        si.compareEnable = i, si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkDescriptorImageInfo d{};
        VK(vkCreateSampler(device, &si, nullptr, &d.sampler));
        write(3, 16, i, &d, nullptr, nullptr);
    }

    const std::vector<char> code = contents(spirv);
    const VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, code.size(), reinterpret_cast<const uint32_t *>(code.data())};
    VkShaderModule module;
    VK(vkCreateShaderModule(device, &mi, nullptr, &module));
    const VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 4, layouts, 0, nullptr};
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(device, &pli, nullptr, &layout));
    const uint32_t group[3] = {wide, 1, 1};
    const VkSpecializationMapEntry entries[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    const VkSpecializationInfo spec{3, entries, sizeof group, group};
    const VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
                                         {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", &spec}, layout, VK_NULL_HANDLE, 0};
    VkPipeline pipeline;
    VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline));
    const VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    const auto barrier = [&] { vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &all, 0, nullptr, 0, nullptr); };
    barrier();
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 4, sets, 0, nullptr);
    vkCmdDispatch(commands, 1, 1, 1);
    barrier();
    const Buffer back = make_buffer(1024, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkBufferImageCopy c{0, 0, 0, {kColour, 0, 0, 1}, {0, 0, 0}, {256, 1, 1}};
    vkCmdCopyImageToBuffer(commands, out, VK_IMAGE_LAYOUT_GENERAL, back.buffer, 1, &c);
    VK(vkEndCommandBuffer(commands));
    const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &commands, 0, nullptr};
    VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    VK(vkQueueWaitIdle(queue));
    std::printf("%s\n", about.deviceName);
    for (int i = 0; i < 256; i++) std::printf("%x\n", static_cast<uint32_t *>(back.data)[i]);
    return 0;
}
}  // namespace

int main(int argc, char **argv) {
    need(argc >= 4, "arguments");
    if (argv[1] == std::string("run")) return run(argv[2], argv[3], argc > 4 ? std::strtoul(argv[4], nullptr, 0) : 1);
    if (argv[1] == std::string("trace")) {  // a translated shader with the steps written down (runtime/graphics/trace.hpp)
        const std::vector<char> text = contents(argv[2]);
        const nx::TracePlan p = nx::traced(std::string(text.begin(), text.end()), !std::string_view(argv[2]).ends_with(".frag"), 0x100000);
        std::ofstream(argv[3]) << p.text;
        return p.steps.empty();
    }
    std::vector<char> code = contents(argv[2]);
    const size_t size = code.size();
    code.resize(size + 64);
    ShaderKey key = {};
    key.glsl = 1;
    maxwell_const_data = nullptr;
    const std::vector<char> constants = argc > 4 ? contents(argv[4]) : std::vector<char>();
    if (argc > 4) maxwell_x_constants = reinterpret_cast<const uint8_t *>(constants.data()), maxwell_x_constants_size = constants.size();
    ShaderInfo *s = maxwell_translate(reinterpret_cast<uint8_t *>(code.data()), size, std::string_view(argv[3]).ends_with(".frag") ? STAGE_FRAGMENT : STAGE_COMPUTE, &key);
    if (!s->msl) return std::fprintf(stderr, "not translated: %s\n", s->error), 1;
    std::ofstream(argv[3]) << s->msl;
}
