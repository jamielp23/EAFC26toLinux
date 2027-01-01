// Runs recorded command lists on a graphics card. See vulkan.hpp for what is simple on purpose.
//
// What the numbers in NVN's state objects mean, the view conversions and the pairs of formats follow LASRecomp's renderer
// (reference/LASRecomp/runtime/nvn/vulkan, MIT); the code is new and knows no particular game.
#include "trace.hpp"
#include "vulkan.hpp"

#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../core/core.hpp"
#include "../core/window.hpp"
#include "graphics.hpp"
#include "vulkan_formats.hpp"
extern "C" {
#include "nvn/maxwell/shader.h"
uint32_t nvn_window_origin(void);
uint32_t nvn_depth_mode(void);
}

namespace nx {
namespace {
std::mutex g_lock;  // one thread at a time
bool g_on = false;  // a device is there and still works
VulkanOptions g_options;
VkInstance g_instance;
VkPhysicalDevice g_card;
VkDevice g_device;
VkQueue g_queue;
VkCommandPool g_pool;
VkCommandBuffer g_cb;
VkFence g_fence;
VkPhysicalDeviceMemoryProperties g_memory_kinds;
VkPhysicalDeviceProperties g_about;
bool g_import = false, g_minmax = false, g_border = false;
PFN_vkGetMemoryHostPointerPropertiesEXT g_host_pointer;
constexpr VkImageLayout kLayout = VK_IMAGE_LAYOUT_GENERAL;
constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

// ---- for the report
std::map<std::string, uint64_t> g_notes;  // what was left out or done differently, and how often
void note(const std::string &what) { g_notes[what]++; }
uint64_t g_draws, g_dispatches, g_passes, g_submits, g_uploads, g_upload_bytes, g_run_ns, g_run_since;
std::string hex(uint64_t v) { char b[20]; std::snprintf(b, sizeof b, "%llx", (unsigned long long)v); return b; }

// Where the time in lists goes. A step inside another counts for itself alone; what takes long is named at once, because the picture stands still.
struct Step { const char *name; std::atomic<uint64_t> total{0}, times{0}; uint64_t most = 0; std::string which{}; };
Step g_translating{"translating shaders"}, g_compiling{"compiling to SPIR-V"}, g_building{"building pipelines"}, g_reading{"reading textures"}, g_finding{"finding what shaders see"},
    g_waiting{"waiting for the card"};
Step *const g_steps[] = {&g_translating, &g_compiling, &g_building, &g_reading, &g_finding, &g_waiting};
std::atomic<Step *> g_step;           // the one being done now, for others to look at
std::atomic<uint64_t> g_step_since;
struct Timed {
    Step &s;
    const std::string *which;
    Timed *const outer;
    const uint64_t begin = plat_now_ns();
    uint64_t inner = 0;
    static Timed *now;
    Timed(Step &step, const std::string *what = nullptr) : s(step), which(what), outer(now) { now = this, g_step_since = begin, g_step = &s; }
    ~Timed() {
        const uint64_t all = plat_now_ns() - begin, own = all - std::min(all, inner);
        s.total += own, s.times++;
        if (own > s.most) s.most = own, s.which = which ? *which : "";
        if (own > 1000000000) LOG("[vulkan] %.1f s for %s%s%s\n", double(own) / 1e9, s.name, which ? ": " : "", which ? which->c_str() : "");
        if (outer) outer->inner += all;
        now = outer, g_step_since = plat_now_ns(), g_step = outer ? &outer->s : nullptr;
    }
};
Timed *Timed::now;  // (under g_lock)

void lost(const char *what, int result) {
    if (g_on) LOG("[vulkan] %s failed (%d): nothing is drawn from here on\n", what, result);
    g_on = false;
}
#define VK(call) ([&] { const VkResult r_ = (call); if (r_ != VK_SUCCESS) lost(#call, r_); return r_ == VK_SUCCESS; }())

int memory_kind(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_memory_kinds.memoryTypeCount; i++)
        if (bits >> i & 1 && (g_memory_kinds.memoryTypes[i].propertyFlags & want) == want) return int(i);
    return -1;
}

struct Buffer { VkBuffer buffer = {}; VkDeviceMemory memory = {}; uint8_t *host = nullptr; VkDeviceAddress address = 0; uint64_t size = 0; };
constexpr VkBufferUsageFlags kBufferUse =
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

void drop(Buffer &b) {
    if (b.buffer) vkDestroyBuffer(g_device, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(g_device, b.memory, nullptr);
    b = {};
}
// `at`: the program's memory to put it over; null: memory of its own, visible to the processor.
bool make(Buffer &b, uint64_t size, void *at) {
    b.size = size;
    const VkExternalMemoryBufferCreateInfo outside{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    const VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, at ? &outside : nullptr, 0, size, kBufferUse, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    if (vkCreateBuffer(g_device, &bi, nullptr, &b.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(g_device, b.buffer, &r);
    int kind;
    if (at) {
        VkMemoryHostPointerPropertiesEXT p{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT, nullptr, 0};
        if (g_host_pointer(g_device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, at, &p) != VK_SUCCESS) p.memoryTypeBits = 0;
        kind = memory_kind(r.memoryTypeBits & p.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    } else {
        kind = memory_kind(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (kind < 0) kind = memory_kind(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    const VkImportMemoryHostPointerInfoEXT from{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, at};
    const VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, at ? &from : nullptr, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};
    const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags, at ? size : r.size, uint32_t(kind)};
    if (kind < 0 || vkAllocateMemory(g_device, &ai, nullptr, &b.memory) != VK_SUCCESS || vkBindBufferMemory(g_device, b.buffer, b.memory, 0) != VK_SUCCESS) {
        drop(b);
        return false;
    }
    if (at) b.host = static_cast<uint8_t *>(at);
    else if (vkMapMemory(g_device, b.memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void **>(&b.host)) != VK_SUCCESS) { drop(b); return false; }
    const VkBufferDeviceAddressInfo ad{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, b.buffer};
    b.address = vkGetBufferDeviceAddress(g_device, &ad);
    return true;
}

// ---- the command buffer being recorded
struct Span { VkBuffer buffer = {}; VkDeviceSize offset = 0; uint8_t *host = nullptr; VkDeviceAddress address = 0; uint64_t size = 0; };
bool g_recording = false, g_in_pass = false;
bool g_story = false;  // this frame is written down, see below
void story_pass();
bool g_wrote = false, g_will_write = false;  // the commands so far, and the one being prepared, write to the program's memory
std::vector<std::function<void()>> g_later;                    // once the card is done
std::vector<Buffer> g_chunks;                                  // memory for this submission alone
size_t g_chunk = 0;
uint64_t g_chunk_used = 0;
std::vector<VkDescriptorPool> g_set_pools;
size_t g_set_pool = 0;
Buffer g_zeros, g_missed;

Span transient(uint64_t size, uint64_t align = 256) {
    constexpr uint64_t kChunk = 32 << 20;
    for (;; g_chunk++, g_chunk_used = 0) {
        if (g_chunk == g_chunks.size()) {
            Buffer b;
            if (!make(b, std::max<uint64_t>(kChunk, (size + 0xFFFFF) & ~0xFFFFFull), nullptr)) { lost("memory for a transfer", 0); return {}; }
            g_chunks.push_back(b);
        }
        const Buffer &b = g_chunks[g_chunk];
        const uint64_t at = (g_chunk_used + align - 1) / align * align;
        if (at + size > b.size) continue;
        g_chunk_used = at + size;
        return {b.buffer, at, b.host + at, b.address + at, size};
    }
}
Span transient_copy(const void *from, uint64_t size) {
    const Span s = transient(size);
    if (s.host) std::memcpy(s.host, from, size);
    return s;
}

void begin() {
    if (g_recording) return;
    const VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    VK(vkBeginCommandBuffer(g_cb, &bi));
    g_recording = true;
}
void outside() {  // of a rendering pass
    begin();
    if (!g_in_pass) return;
    vkCmdEndRendering(g_cb), g_in_pass = false;
    if (g_story) story_pass();
}
void barrier() {  // everything before it is done and seen by everything after it
    outside();
    const VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo d{};
    d.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, d.memoryBarrierCount = 1, d.pMemoryBarriers = &m;
    vkCmdPipelineBarrier2(g_cb, &d);
}

void turn(VkImage image, VkImageLayout from, VkImageLayout to) {
    const VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                  VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d{};
    d.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, d.imageMemoryBarrierCount = 1, d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(g_cb, &d);
}

std::string g_last_shader;
void flush() {  // hands it in and waits
    if (g_recording) {
        barrier();
        g_recording = false;
        VK(vkEndCommandBuffer(g_cb));
        VkSubmitInfo s{};
        s.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, s.commandBufferCount = 1, s.pCommandBuffers = &g_cb;
        const Timed timed(g_waiting, &g_last_shader);
        if (g_on && VK(vkQueueSubmit(g_queue, 1, &s, g_fence))) {
            const VkResult r = vkWaitForFences(g_device, 1, &g_fence, VK_TRUE, 20000000000);
            if (r != VK_SUCCESS) {
                LOG("[vulkan] the last shader used: %s\n", g_last_shader.c_str());
                lost("waiting for the graphics card", r);
            } else {
                vkResetFences(g_device, 1, &g_fence);
            }
        }
        g_submits++;
        if (g_on) vkResetCommandPool(g_device, g_pool, 0);
    }
    auto later = std::move(g_later);
    g_later.clear();
    for (const auto &f : later) f();
    g_wrote = false;
    g_chunk = 0, g_chunk_used = 0;
    if (!g_on) return;
    for (size_t i = 0; i <= g_set_pool && i < g_set_pools.size(); i++) vkResetDescriptorPool(g_device, g_set_pools[i], 0);
    g_set_pool = 0;
    if (const auto *m = reinterpret_cast<uint32_t *>(g_missed.host); m && m[0]) {
        note("a compute shader's access to memory that is not bound, " + std::to_string(m[3]) + " bytes at " + hex((uint64_t(m[2]) << 32 | m[1]) & ~0xFFFFFull) + "...");
        std::memset(g_missed.host, 0, 16);
    }
}

// The processor is about to read memory that the card may still write to: everything so far has to be done first. That also gives up what was
// made ready for the command at hand, which is therefore begun anew (vulkan_command).
struct Again {};
void processor_reads() {
    if (!g_wrote) return;
    flush();
    throw Again{};
}

// ---- the program's memory
std::map<uint64_t, Buffer> g_guest;  // the pools that the card can use directly, by address
uint64_t g_guest_changes;
// Where `size` bytes at a graphics address are for the card; the size may come out smaller (the end of a piece). Null buffer: not in its reach.
Span find(uint64_t at, uint64_t size) {
    uint64_t run;
    const uint64_t real = memory_real(at, &run);
    if (!real || !size) return {};
    auto it = g_guest.upper_bound(real);
    for (int i = 0; i < 16 && it != g_guest.begin(); i++) {
        --it;
        const Buffer &b = it->second;
        const uint64_t offset = real - it->first;
        if (offset < b.size) return {b.buffer, offset, b.host + offset, b.address + offset, std::min({size, run, b.size - offset})};
    }
    return {};
}
// The same; out of its reach, a copy as the processor sees the memory now, and with `writes` what the card leaves there is copied back.
Span memory_of(uint64_t at, uint64_t size, bool writes) {
    if (!size) return {};
    Span s = find(at, size);
    if (writes) g_will_write = true;
    if (s.buffer && s.size == size) return s;
    uint64_t run;
    const uint64_t real = memory_real(at, &run);
    const uint64_t there = real ? std::min(run, memory_after(real)) : 0;
    if (!s.buffer && !there) { note("memory at an address that has none"); return {}; }
    if (run >= size && there < size) size = there;  // (it reaches past the end)
    processor_reads();
    s = transient(size);
    if (!s.host) return {};
    memory_copy(reinterpret_cast<uint64_t>(s.host), at, size);
    note(writes ? "memory copied for the card, there and back" : "memory copied for the card");
    if (writes) {
        g_later.push_back([=] { memory_copy(at, reinterpret_cast<uint64_t>(s.host), size); });
    }
    return s;
}

// ---- textures
struct View {
    VkImageViewType type;
    VkFormat format;
    uint32_t level, levels, layer, layers, aspect;
    uint8_t swizzle[4];
    uint32_t use;
};
struct Image {
    VkImage image = {};
    VkDeviceMemory memory = {};
    VkFormat format{};
    VkImageAspectFlags aspect = 0;
    VkImageType type{};
    VkImageUsageFlags use = 0;
    uint32_t width = 0, height = 0, depth = 1, layers = 1, levels = 1;
    bool filled = false, drawn = false;
    uint64_t filled_in = 0;  // the submission
    std::map<std::string, VkImageView> views;
    std::map<std::string, VkBufferView> texels;
    uint32_t users = 1;             // textures
    uint64_t at = 0, bytes = 0;     // the program's memory behind it
    uint64_t looked = 0;            // for one that was drawn to in the same memory, at this state of g_drawn_changes
};
uint64_t g_images, g_image_bytes;

// NVN sees texture and memory as one: what is drawn to one texture is there for every other one over the same memory. Here each texture has an image
// of its own, but one that nothing was drawn to takes over the image of one that has the same place and form (the format may differ).
std::unordered_map<uint64_t, std::vector<Image *>> g_drawn;  // by memory; the latest one last
uint64_t g_drawn_changes = 1;
void drawn(Image &m) {
    if (m.drawn) return;
    m.drawn = true;
    if (m.at) g_drawn[m.at].push_back(&m), g_drawn_changes++;
}
void destroy(Image *m) {
    if (m->drawn && m->at) {
        const auto it = g_drawn.find(m->at);
        if (it != g_drawn.end() && std::erase(it->second, m) && it->second.empty()) g_drawn.erase(it);
    }
    if (g_on) {
        for (const auto &[_, v] : m->views) if (v) vkDestroyImageView(g_device, v, nullptr);
        for (const auto &[_, v] : m->texels) if (v) vkDestroyBufferView(g_device, v, nullptr);
        if (m->image) vkDestroyImage(g_device, m->image, nullptr);
        if (m->memory) vkFreeMemory(g_device, m->memory, nullptr);
    }
    delete m;
}
bool share(NvnTexture *t, Image &m) {  // whether t has another image now
    if (m.drawn || !m.at || m.looked == g_drawn_changes || t->flags & 0x10) return false;  // (one laid out in rows is the processor's)
    m.looked = g_drawn_changes;
    const auto it = g_drawn.find(m.at);
    if (it == g_drawn.end()) return false;
    for (auto i = it->second.rbegin(); i != it->second.rend(); ++i) {
        Image &o = **i;
        if (o.type != m.type || o.width != m.width || o.height != m.height || o.depth != m.depth || o.layers != m.layers || o.levels != m.levels || o.aspect != m.aspect ||
            !(m.aspect == VK_IMAGE_ASPECT_COLOR_BIT ? same_size(o.format, m.format) : o.format == m.format)) continue;
        o.users++, t->backend = &o;
        if (!--m.users) g_later.push_back([gone = &m] { destroy(gone); });  // (the commands so far may name it)
        note("a texture over the memory of one that was drawn to: they share an image");
        return true;
    }
    return false;
}

VkFormatFeatureFlags features(VkFormat f) {
    static std::map<VkFormat, VkFormatFeatureFlags> known;
    const auto [it, first] = known.try_emplace(f, 0);
    if (first) {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_card, f, &p);
        it->second = p.optimalTilingFeatures;
    }
    return it->second;
}
const TextureFormat &format_of(uint32_t f) {
    static const bool d24 = [] {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_card, VK_FORMAT_D24_UNORM_S8_UINT, &p);
        return p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }();
    static const TextureFormat instead{VK_FORMAT_D32_SFLOAT_S8_UINT};
    return f == 0x35 && !d24 ? instead : texture_format(f);
}

void fill(NvnTexture *t, Image &m);
Image *image_of(NvnTexture *t) {
    if (t->backend) {
        if (share(t, *static_cast<Image *>(t->backend))) return static_cast<Image *>(t->backend);
        Image &m = *static_cast<Image *>(t->backend);
        // One laid out in rows is one that the processor writes to: read again for each list, unless the card draws to it.
        if (m.image && (!m.filled || (t->flags & 0x10 && !m.drawn && m.filled_in != g_submits))) fill(t, m);
        return &m;
    }
    auto *m = new Image;
    t->backend = m;
    const TextureFormat &f = format_of(t->format);
    if (!f.format) { note("texture format " + hex(t->format) + ": none like it"); return m; }
    m->format = f.format;
    if (uint64_t run; t->addr) m->at = memory_real(t->addr, &run), m->bytes = t->flags & 0x10 ? t->stride * t->height : tegra_total_size(&t->layout);
    m->aspect = aspect_of(f.format);
    const uint32_t k = t->target;
    m->type = k == 0 || k == 3 ? VK_IMAGE_TYPE_1D : k == 2 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    m->width = std::max(t->width, 1u), m->height = m->type == VK_IMAGE_TYPE_1D ? 1 : std::max(t->height, 1u);
    m->depth = k == 2 ? std::max(t->depth, 1u) : 1, m->layers = std::max(t->layout.layers, 1u);
    m->levels = std::min(t->levels, uint32_t(std::bit_width(std::max({m->width, m->height, m->depth}))));
    if (t->samples > 1) note("a texture with " + std::to_string(t->samples) + " samples, drawn with one");
    const VkFormatFeatureFlags can = features(f.format);
    m->use = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (can & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) m->use |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (can & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) m->use |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    if (can & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) m->use |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (m->aspect != VK_IMAGE_ASPECT_COLOR_BIT) m->use &= ~VK_IMAGE_USAGE_STORAGE_BIT;
    VkImageCreateInfo i{};
    i.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, i.imageType = m->type, i.format = f.format, i.extent = {m->width, m->height, m->depth};
    i.mipLevels = m->levels, i.arrayLayers = m->layers, i.samples = VK_SAMPLE_COUNT_1_BIT, i.usage = m->use;
    if (m->aspect == VK_IMAGE_ASPECT_COLOR_BIT) i.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    if (m->type == VK_IMAGE_TYPE_2D && m->layers >= 6 && m->width == m->height) i.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (m->type == VK_IMAGE_TYPE_3D && m->use & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) i.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    VkResult r = vkCreateImage(g_device, &i, nullptr, &m->image);
    if (r == VK_SUCCESS) {
        VkMemoryRequirements q;
        vkGetImageMemoryRequirements(g_device, m->image, &q);
        int kind = memory_kind(q.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (kind < 0) kind = memory_kind(q.memoryTypeBits, 0);
        const VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, q.size, uint32_t(kind)};
        r = vkAllocateMemory(g_device, &a, nullptr, &m->memory);
        if (r == VK_SUCCESS) r = vkBindImageMemory(g_device, m->image, m->memory, 0);
        if (r == VK_SUCCESS) g_images++, g_image_bytes += q.size;
        else vkDestroyImage(g_device, m->image, nullptr), m->image = {};
    }
    if (!m->image) {
        note("a texture that the card refuses: format " + hex(t->format) + ", kind " + std::to_string(k) + ", result " + std::to_string(r));
        return m;
    }
    outside();
    VkImageMemoryBarrier2 b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT, b.newLayout = kLayout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, b.image = m->image;
    b.subresourceRange = {m->aspect, 0, m->levels, 0, m->layers};
    VkDependencyInfo d{};
    d.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, d.imageMemoryBarrierCount = 1, d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(g_cb, &d);
    if (share(t, *m)) return static_cast<Image *>(t->backend);
    fill(t, *m);
    return m;
}

// For the report. By format, of textures with four bytes for each place: how many had only 0, only 255 or something else in the fourth. The order
// of the channels that textures are used with, by format.
std::map<uint32_t, std::array<unsigned, 3>> g_fourth_kinds;
std::map<std::pair<uint32_t, uint32_t>, unsigned> g_orders;

// What the program has put into the texture's memory. NVN sees texture and memory as one; here the memory is read when the texture is first used.
void fill(NvnTexture *t, Image &m) {
    processor_reads();
    const Timed timed(g_reading);
    m.filled = true, m.filled_in = g_submits;
    const FormatInfo &f = *t->layout.fmt;
    const bool rows = t->flags & 0x10, wider = f.bpb == 3;
    const uint32_t out = wider ? 4 : f.bpb;
    if (m.aspect != VK_IMAGE_ASPECT_COLOR_BIT && !(m.format == VK_FORMAT_D16_UNORM || t->format == 0x34 || t->format == 0x31)) return;  // (made by the card alone)
    if (t->samples > 1 || (f.bpb % 2 && f.bpb != 1 && f.bpb != 3) || (wider && t->format != 0x19)) { if (wider) note("texture format " + hex(t->format) + ": not read"); return; }
    const uint64_t size = rows ? t->stride * t->height : tegra_total_size(&t->layout);
    if (!t->addr || !size) return;
    uint64_t run;
    const uint64_t real = memory_real(t->addr, &run);
    std::vector<uint8_t> whole;
    const uint8_t *from = reinterpret_cast<const uint8_t *>(real);
    if (!real || run < size || memory_after(real) < size) {
        if (real && run >= size) { note("a texture that reaches past its memory"); return; }
        whole.resize(size);
        memory_copy(reinterpret_cast<uint64_t>(whole.data()), t->addr, size);
        from = whole.data();
    }
    barrier();
    std::vector<uint8_t> narrow;
    for (uint32_t layer = 0; layer < m.layers; layer++)
        for (uint32_t level = 0; level < (rows ? 1 : m.levels); level++) {
            const LevelLayout l = tegra_level(&t->layout, level);
            const uint64_t bytes = uint64_t(l.wb) * l.hb * l.d;
            const Span s = transient(bytes * out);
            if (!s.host) return;
            uint8_t *to = s.host;
            if (wider) narrow.resize(bytes * 3), to = narrow.data();
            if (rows) for (uint32_t y = 0; y < l.hb; y++) std::memcpy(to + uint64_t(y) * l.wb * f.bpb, from + y * t->stride, uint64_t(l.wb) * f.bpb);
            else tegra_deswizzle(from + layer * tegra_layer_size(&t->layout) + l.offset, to, l.wb, l.hb, l.d, f.bpb, l.block_height_log2, l.block_depth_log2);
            if (wider) for (uint64_t i = 0; i < bytes; i++) std::memcpy(s.host + i * 4, to + i * 3, 3), s.host[i * 4 + 3] = 255;
            if (!layer && !level && f.bpb == 4 && f.bw == 1 && (t->format == 0x25 || t->format == 0x28 || t->format >= 0x98)) {
                uint64_t none = 0, full = 0;
                for (uint64_t i = 0; i < bytes; i++) none += !s.host[4 * i + 3], full += s.host[4 * i + 3] == 255;
                g_fourth_kinds[t->format][none == bytes ? 0 : full == bytes ? 1 : 2]++;
            }
            const VkBufferImageCopy c{s.offset, 0, 0, {m.aspect, level, layer, 1}, {0, 0, 0},
                                      {std::max(m.width >> level, 1u), std::max(m.height >> level, 1u), std::max(m.depth >> level, 1u)}};
            vkCmdCopyBufferToImage(g_cb, s.buffer, m.image, kLayout, 1, &c);
            g_upload_bytes += bytes * out;
        }
    g_uploads++;
    barrier();
}

VkImageView view(Image &m, const View &v) {
    const std::string key(reinterpret_cast<const char *>(&v), sizeof v);
    const auto [it, first] = m.views.try_emplace(key);
    if (!first) return it->second;
    const VkImageViewUsageCreateInfo use{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr, v.use};
    VkImageViewCreateInfo i{};
    i.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, i.pNext = &use, i.image = m.image, i.viewType = v.type, i.format = v.format;
    const auto part = [&](int k) { return VkComponentSwizzle(v.swizzle[k] ? v.swizzle[k] : VK_COMPONENT_SWIZZLE_IDENTITY); };
    i.components = {part(0), part(1), part(2), part(3)};
    i.subresourceRange = {v.aspect, v.level, v.levels, v.layer, v.layers};
    if (vkCreateImageView(g_device, &i, nullptr, &it->second) != VK_SUCCESS) it->second = {}, note("a view that the card refuses");
    return it->second;
}

struct Part { VkFormat format; uint32_t level, levels, layer, layers; };  // of a texture, as a view names it
Part part_of(const NvnTexture *t, const Image &m, const NvnTextureView *v) {
    Part p{m.format, 0, m.levels, 0, m.layers};
    if (m.users > 1 && m.aspect == VK_IMAGE_ASPECT_COLOR_BIT) p.format = format_of(t->format).format;  // (the image may have been made for another texture)
    if (!v) return p;
    if (v->setmask & 4 && m.aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        const VkFormat f = format_of(v->format).format;
        if (f && same_size(f, m.format)) p.format = f;
        else if (f != m.format) note("a texture of format " + hex(t->format) + " seen as " + hex(v->format) + ": its own used");
    }
    if (v->setmask & 1) p.level = std::min<uint32_t>(v->base_level, m.levels - 1), p.levels = v->num_levels ? v->num_levels : ~0u;
    if (v->setmask & 2) p.layer = std::min<uint32_t>(v->min_layer, m.layers - 1), p.layers = v->num_layers ? v->num_layers : ~0u;
    p.levels = std::min(p.levels, m.levels - p.level), p.layers = std::min(p.layers, m.layers - p.layer);
    return p;
}

// A view of a texture as a shader wants it: `kind` is TEXTYPE_*. Null: the texture is not of that kind.
VkImageView sampled(NvnTexture *t, const NvnTextureView *v, int kind, bool whole) {
    Image &m = *image_of(t);
    if (!m.image || !(m.use & VK_IMAGE_USAGE_SAMPLED_BIT)) return {};
    const Part p = part_of(t, m, v);
    View w{};
    w.format = p.format, w.level = p.level, w.levels = p.levels, w.layer = p.layer, w.layers = p.layers, w.aspect = m.aspect, w.use = VK_IMAGE_USAGE_SAMPLED_BIT;
    const bool one = m.type == VK_IMAGE_TYPE_1D, three = m.type == VK_IMAGE_TYPE_3D;
    switch (kind) {
    case TEXTYPE_1D: if (!one) return {}; w.type = VK_IMAGE_VIEW_TYPE_1D, w.layers = 1; break;
    case TEXTYPE_1D_ARRAY: if (!one) return {}; w.type = VK_IMAGE_VIEW_TYPE_1D_ARRAY; break;
    case TEXTYPE_2D: if (one || three) return {}; w.type = VK_IMAGE_VIEW_TYPE_2D, w.layers = 1; break;
    case TEXTYPE_2D_ARRAY: if (one || three) return {}; w.type = VK_IMAGE_VIEW_TYPE_2D_ARRAY; break;
    case TEXTYPE_3D: if (!three) return {}; w.type = VK_IMAGE_VIEW_TYPE_3D; break;
    case TEXTYPE_CUBE: case TEXTYPE_CUBE_ARRAY:
        if (one || three || p.layers < 6 || m.width != m.height) return {};
        w.type = kind == TEXTYPE_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, w.layers = kind == TEXTYPE_CUBE ? 6 : p.layers / 6 * 6;
        break;
    default: return {};
    }
    if (m.aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        const uint8_t *s = v && v->setmask & 8 ? v->swizzle : t->swizzle;
        g_orders[{t->format, uint32_t(s[0] << 12 | s[1] << 8 | s[2] << 4 | s[3])}]++;
        const bool set = s[0] | s[1] | s[2] | s[3], opaque = format_of(v && v->setmask & 4 ? v->format : t->format).opaque;
        for (int i = 0; i < 4; i++) {
            const uint8_t from = !set || s[i] > 5 ? uint8_t(2 + i) : s[i];  // (0, 1, red, green, blue, alpha: one less than Vulkan's)
            w.swizzle[i] = opaque && from == 5 ? VK_COMPONENT_SWIZZLE_ONE : uint8_t(from + 1);
        }
        if (whole) w.format = unsigned_like(w.format);
    } else {
        const uint32_t mode = v && v->setmask & 16 ? v->ds_mode : t->ds_mode;
        w.aspect = m.aspect & VK_IMAGE_ASPECT_DEPTH_BIT && !(mode == 1 && m.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return view(m, w);
}
// `kind`: the place in maxwell_extra.inc's x_dims, 1D, Buffer, 1DArray, 2D, 2DArray, 3D
VkImageView stored(NvnTexture *t, const NvnTextureView *v, int kind, VkFormat (*as)(VkFormat)) {
    Image &m = *image_of(t);
    if (!m.image || !(m.use & VK_IMAGE_USAGE_STORAGE_BIT)) return {};
    const bool one = m.type == VK_IMAGE_TYPE_1D, three = m.type == VK_IMAGE_TYPE_3D;
    if (one != (kind == 0 || kind == 2) || three != (kind == 5) || kind == 1) return {};
    const Part p = part_of(t, m, v);
    const VkFormat f = as(p.format);
    if (!f || !(features(f) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) return {};
    View w{};
    constexpr VkImageViewType types[] = {VK_IMAGE_VIEW_TYPE_1D, {}, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_3D};
    w.type = types[kind], w.format = f, w.level = p.level, w.levels = 1, w.layer = p.layer, w.layers = kind == 2 || kind == 4 ? p.layers : 1;
    w.aspect = m.aspect, w.use = VK_IMAGE_USAGE_STORAGE_BIT;
    drawn(m);
    return view(m, w);
}
VkBufferView texels(NvnTexture *t, const NvnTextureView *v, VkFormat (*as)(VkFormat)) {
    Image &m = *static_cast<Image *>(t->backend ? t->backend : t->backend = new Image);
    const VkFormat f = as(format_of(v && v->setmask & 4 ? v->format : t->format).format);
    const Span s = find(t->addr, uint64_t(t->width) * t->layout.fmt->bpb);
    if (!f || !s.buffer) { note("a buffer texture without memory in the card's reach"); return {}; }
    const uint64_t key[3] = {uint64_t(f), uint64_t(s.buffer), s.offset};
    const auto [it, first] = m.texels.try_emplace(std::string(reinterpret_cast<const char *>(key), sizeof key));
    if (first) {
        const VkBufferViewCreateInfo i{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, nullptr, 0, s.buffer, f, s.offset, s.size};
        if (vkCreateBufferView(g_device, &i, nullptr, &it->second) != VK_SUCCESS) it->second = {}, note("a buffer texture that the card refuses");
    }
    return it->second;
}

VkSampler sampler(const NvnSamplerDesc &d, bool compares) {
    static std::map<std::string, VkSampler> known;
    const std::string key = std::string(reinterpret_cast<const char *>(&d), offsetof(NvnSamplerDesc, backend)) + char(compares);
    const auto [it, first] = known.try_emplace(key);
    if (!first) return it->second;
    VkSamplerCreateInfo s{};
    s.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    s.magFilter = d.mag_filter == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.minFilter = d.min_filter & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.mipmapMode = d.min_filter >= 4 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    bool border = false;
    const auto wrap = [&](uint32_t w) {
        switch (w) {
        case 0: case 7: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 2: case 3: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
        case 4: case 5: border = true; return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    };
    s.addressModeU = wrap(d.wrap[0]), s.addressModeV = wrap(d.wrap[1]), s.addressModeW = wrap(d.wrap[2]);
    s.minLod = std::clamp(d.lod_min, 0.f, 1000.f), s.maxLod = d.min_filter <= 1 ? s.minLod + 0.25f : std::clamp(d.lod_max, s.minLod, VK_LOD_CLAMP_NONE);
    s.mipLodBias = std::clamp(d.lod_bias, -g_about.limits.maxSamplerLodBias, g_about.limits.maxSamplerLodBias);
    if (d.max_aniso > 1) s.anisotropyEnable = VK_TRUE, s.maxAnisotropy = std::min(d.max_aniso, g_about.limits.maxSamplerAnisotropy);
    if (compares) s.compareEnable = VK_TRUE, s.compareOp = compare_op(d.compare_func);
    const VkSamplerReductionModeCreateInfo reduce{VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, nullptr,
                                                  d.reduction == 1 ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX};
    VkSamplerCustomBorderColorCreateInfoEXT colour{};
    colour.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT;
    if ((d.reduction == 1 || d.reduction == 2) && g_minmax && !compares) s.pNext = &reduce, s.anisotropyEnable = VK_FALSE;
    if (border) {
        const float *c = d.border;
        const auto is = [&](float rgb, float a) { return c[0] == rgb && c[1] == rgb && c[2] == rgb && c[3] == a; };
        if (is(0, 0)) s.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        else if (is(0, 1)) s.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        else if (is(1, 1)) s.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        else if (g_border) {
            std::memcpy(colour.customBorderColor.float32, c, 16);
            colour.pNext = s.pNext, s.pNext = &colour, s.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
        } else note("a border colour that the card lacks");
    }
    VK(vkCreateSampler(g_device, &s, nullptr, &it->second));
    return it->second;
}

// ---- descriptors. All shaders share one layout. Set 0: the constant buffers (binding = number, 17 the memory in reach, 18 and 19 of the
// translator) and combined textures (from 32 on) of the vertex or compute shader; set 1: the fragment shader's; set 3: the pools.
constexpr uint32_t kBuffers = 20, kTextures = 32, kMostTextures = 1 << 14, kMostSamplers = 4096;
VkDescriptorSetLayout g_set_layouts[4];
VkPipelineLayout g_layout;
VkDescriptorPool g_pools_pool;
VkDescriptorSet g_pools;
enum { X_FLOAT = 0, X_WHOLE = 8, X_SAMPLER = 16, X_IMAGE = 17, X_IMAGE_WHOLE = 23, X_IMAGE_RAW = 29, X_COUNT = 35 };  // (as in maxwell_extra.inc)
VkDescriptorType pools_type(uint32_t i) {
    if (i == X_SAMPLER) return VK_DESCRIPTOR_TYPE_SAMPLER;
    if (i < X_SAMPLER) return i % 8 == TEXTYPE_BUFFER ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    return (i - X_IMAGE) % 6 == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
}

bool make_layouts() {
    std::vector<VkDescriptorSetLayoutBinding> stage, pools;
    for (uint32_t i = 0; i < kBuffers; i++) stage.push_back({i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kStages, nullptr});
    for (uint32_t i = 0; i < kTextures; i++) stage.push_back({32 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, kStages, nullptr});
    std::map<VkDescriptorType, uint32_t> many;
    for (uint32_t i = 0; i < X_COUNT; i++) {
        pools.push_back({i, pools_type(i), i == X_SAMPLER ? kMostSamplers : kMostTextures, kStages, nullptr});
        many[pools_type(i)] += pools.back().descriptorCount;
    }
    const auto layout = [](const std::vector<VkDescriptorSetLayoutBinding> &b, bool late) {
        const std::vector<VkDescriptorBindingFlags> f(b.size(), VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | (late ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0));
        const VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, uint32_t(f.size()), f.data()};
        const VkDescriptorSetLayoutCreateInfo i{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fi, late ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0u,
                                                uint32_t(b.size()), b.data()};
        VkDescriptorSetLayout l = {};
        VK(vkCreateDescriptorSetLayout(g_device, &i, nullptr, &l));
        return l;
    };
    g_set_layouts[0] = g_set_layouts[1] = layout(stage, false), g_set_layouts[2] = layout({}, false), g_set_layouts[3] = layout(pools, true);
    VkPipelineLayoutCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, pi.setLayoutCount = 4, pi.pSetLayouts = g_set_layouts;
    std::vector<VkDescriptorPoolSize> sizes;
    for (const auto &[t, n] : many) sizes.push_back({t, n});
    const VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, 1, uint32_t(sizes.size()), sizes.data()};
    if (!g_on || !VK(vkCreatePipelineLayout(g_device, &pi, nullptr, &g_layout)) || !VK(vkCreateDescriptorPool(g_device, &dp, nullptr, &g_pools_pool))) return false;
    const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_pools_pool, 1, &g_set_layouts[3]};
    if (!VK(vkAllocateDescriptorSets(g_device, &ai, &g_pools))) return false;
    // Every place holds something from the start: a shader that picks an unused one reads zeros.
    const NvnSamplerDesc plain{};
    const std::vector<VkDescriptorImageInfo> none(kMostTextures, {{}, {}, kLayout}), samplers(kMostSamplers, {sampler(plain, false), {}, {}});
    const std::vector<VkBufferView> no_buffer(kMostTextures);
    for (uint32_t i = 0; i < X_COUNT; i++) {
        const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g_pools, i, 0, i == X_SAMPLER ? kMostSamplers : kMostTextures, pools_type(i),
                                     i == X_SAMPLER ? samplers.data() : none.data(), nullptr, no_buffer.data()};
        vkUpdateDescriptorSets(g_device, 1, &w, 0, nullptr);
    }
    return g_on;
}

VkDescriptorSet stage_set() {
    for (;; g_set_pool++) {
        if (g_set_pool == g_set_pools.size()) {
            constexpr uint32_t n = 512;
            const VkDescriptorPoolSize s[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n * kBuffers}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, n * kTextures}};
            const VkDescriptorPoolCreateInfo i{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, n, 2, s};
            VkDescriptorPool p = {};
            if (!VK(vkCreateDescriptorPool(g_device, &i, nullptr, &p))) return {};
            g_set_pools.push_back(p);
        }
        const VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_set_pools[g_set_pool], 1, &g_set_layouts[0]};
        VkDescriptorSet s;
        if (vkAllocateDescriptorSets(g_device, &a, &s) == VK_SUCCESS) return s;
    }
}

// ---- shaders
struct Code { uint64_t hash = 0; std::vector<uint8_t> words, constants; };
struct Program { Code code[6]; };  // what NvnProgram::backend points to
struct Shader { ShaderInfo *info = nullptr; VkShaderModule module = {}; uint64_t text = 0;  /* its GLSL's hash, which names its files */ std::string name; bool reaches = false, writes = false; };  // memory by address
std::map<std::string, Shader> g_shaders;
unsigned g_compiled, g_from_disk, g_failed;

bool read_spirv(const std::string &path, std::vector<uint32_t> &words) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint32_t w;
    words.clear();
    while (std::fread(&w, 4, 1, f) == 1) words.push_back(w);
    std::fclose(f);
    return words.size() > 5 && words[0] == 0x07230203;
}
std::string spirv_file(uint64_t text, const char *stage) { return g_options.folder + "/" + hex(text) + "." + stage + ".spv"; }

std::vector<uint32_t> spirv(const std::string &glsl, uint64_t text, const char *stage) {
    const std::string base = g_options.folder + "/" + hex(text), out = spirv_file(text, stage), in = base + "." + stage;
    std::vector<uint32_t> words;
    const auto read = [&] { return read_spirv(out, words); };
    if (read()) { g_from_disk++; return words; }
    const Timed timed(g_compiling, &out);
    if (FILE *f = std::fopen(in.c_str(), "wb")) std::fwrite(glsl.data(), 1, glsl.size(), f), std::fclose(f);
    const std::string command = "glslangValidator -V --target-env vulkan1.3 -S " + std::string(stage) + " '" + in + "' -o '" + out + ".part' > '" + base + ".log' 2>&1 && mv '" + out +
                                ".part' '" + out + "' && rm '" + base + ".log' '" + in + "'";
    if (std::system(command.c_str()) || !read()) { words.clear(); return words; }
    g_compiled++;
    return words;
}

Shader *shader(const Code &code, int stage, ShaderKey key) {
    if (code.words.empty()) return nullptr;
    key.glsl = 1;
    const std::string id = hex(code.hash) + char('0' + stage) + std::string(reinterpret_cast<const char *>(&key), sizeof key);
    const auto [it, first] = g_shaders.try_emplace(id);
    Shader &s = it->second;
    if (!first) return s.module ? &s : nullptr;
    constexpr const char *names[6] = {"vert", "frag", "geom", "tesc", "tese", "comp"};
    s.name = hex(code.hash) + "." + names[stage];
    {
        const Timed timed(g_translating, &s.name);
        std::lock_guard l(shader_translator());
        maxwell_gmem_base = GUEST_LO, maxwell_gmem_size = 0x320000000, maxwell_const_data = nullptr, maxwell_const_size = 0;
        maxwell_x_constants = code.constants.empty() ? nullptr : code.constants.data(), maxwell_x_constants_size = code.constants.size();
        s.info = maxwell_translate(code.words.data(), code.words.size() - 64, stage, &key);
    }
    if (!s.info || !s.info->msl) { g_failed++; return nullptr; }
    s.reaches = std::strstr(s.info->msl, "uniform XRanges"), s.writes = s.reaches && !std::strstr(s.info->msl, "readonly buffer XWord");
    s.text = 0xcbf29ce484222325;
    for (const char *c = s.info->msl; *c; c++) s.text = (s.text ^ uint8_t(*c)) * 0x100000001b3;
    const std::vector<uint32_t> words = spirv(s.info->msl, s.text, names[stage]);
    if (words.empty()) { g_failed++; note("a shader that glslangValidator refuses: " + s.name); return nullptr; }
    const VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size() * 4, words.data()};
    if (vkCreateShaderModule(g_device, &i, nullptr, &s.module) != VK_SUCCESS) s.module = {}, g_failed++;
    return s.module ? &s : nullptr;
}

// ---- the state that the commands build up (it outlasts a list, as LASRecomp has it)
struct Range { uint64_t at, size; };
constexpr uint32_t kRanges = 2048, kBound = 32;  // X_RANGES_MOST, X_BOUND_MOST in maxwell_extra.inc
struct Targets {
    int n;
    NvnTexture *colour[8], *depth;
    NvnTextureView views[8], depth_view;
    bool has_view[8], has_depth_view;
};
struct State {
    NvnProgram *program;
    uint8_t blend[8][8], colour[4], depth[8], polygon[4], samples[0x18];
    uint32_t mask, attributes[16], streams[16][2];
    int attribute_count, stream_count;
    Range vertex[16], uniform[6][18], storage[6][16];
    uint64_t texture[6][32], image[6][8], separate[6][128], samplers[6][32];
    NvnDescPool *textures, *sampler_pool;
    Targets targets;
    float viewport[16][4], depth_range[16][2], blend_colour[4], offset[3];
    int32_t scissor[16][4];
    uint32_t reference[2], stencil_mask[2], stencil_values[2];
    bool restart;
    uint64_t row_stride, image_stride;
} st;

void reset_state() {
    std::memset(static_cast<void *>(&st), 0, sizeof st);
    for (int i = 0; i < 16; i++) st.scissor[i][2] = st.scissor[i][3] = 16384, st.depth_range[i][1] = 1, st.viewport[i][2] = 1280, st.viewport[i][3] = 720;
    st.mask = ~0u, st.depth[1] = 1, st.depth[2] = 2, st.polygon[1] = 1, st.polygon[2] = 2;
    for (int i = 0; i < 2; i++) st.stencil_mask[i] = st.stencil_values[i] = 0xFF;
    for (auto &b : st.blend) b[1] = b[3] = 2, b[2] = b[4] = b[5] = b[6] = 1;
}

const NvnTexEntry *texture_entry(uint64_t handle) {
    const uint32_t id = handle & 0xFFFFF;
    if (!st.textures || id >= uint32_t(st.textures->count)) return nullptr;
    const auto *e = static_cast<const NvnTexEntry *>(st.textures->entries) + id;
    return e->tex ? e : nullptr;
}
const NvnSamplerDesc *sampler_entry(uint64_t handle) {
    const uint32_t id = handle >> 20 & 0xFFF;
    return st.sampler_pool && id < uint32_t(st.sampler_pool->count) ? static_cast<const NvnSamplerDesc *>(st.sampler_pool->entries) + id : nullptr;
}
const NvnTextureView *view_of(const NvnTexEntry &e) { return e.has_view ? &e.view : nullptr; }

// What set 3 holds at each place of the pools
struct Held { uint64_t texture = 0; NvnTextureView view{}; bool has_view = false, sampled = false, stored = false; VkImage image = {}; };
std::vector<Held> g_held(kMostTextures);
std::vector<std::string> g_held_samplers(kMostSamplers);
std::map<uint64_t, std::vector<uint32_t>> g_places;  // where a texture is

void put(uint32_t binding, uint32_t at, VkImageView v, VkBufferView b) {
    const VkDescriptorImageInfo i{{}, v, kLayout};
    const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g_pools, binding, at, 1, pools_type(binding), &i, nullptr, &b};
    vkUpdateDescriptorSets(g_device, 1, &w, 0, nullptr);
}
void empty_place(uint32_t id) {
    for (uint32_t i = 0; i < X_COUNT; i++)
        if (i != X_SAMPLER) put(i, id, {}, {});
    g_held[id] = {};
}

void story_uses(NvnTexture *t, const NvnTextureView *v, bool image);
// Makes a texture available to the shaders by its number and returns the number with the runtime's own bits (see maxwell_extra.inc).
uint32_t by_number(uint64_t handle, bool image) {
    const uint32_t id = handle & 0xFFFFF;
    const NvnTexEntry *e = texture_entry(handle);
    if (!e || id >= kMostTextures) {
        if (handle) note(e ? "a texture whose number is too high" : "a texture number without a texture");
        return uint32_t(handle);
    }
    NvnTexture *t = e->tex;
    const NvnTextureView *v = view_of(*e);
    if (g_story) story_uses(t, v, image);
    const VkFormat f = format_of(v && v->setmask & 4 ? v->format : t->format).format;
    const bool whole = kind_of(f) != 0, buffer = t->target == 10;
    const VkImage now = buffer ? VkImage{} : image_of(t)->image;
    Held &h = g_held[id];
    if (h.texture != t->debug_id + 1 || h.has_view != e->has_view || (e->has_view && std::memcmp(&h.view, &e->view, sizeof h.view)) || h.image != now) {
        empty_place(id);
        h.texture = t->debug_id + 1, h.view = e->view, h.has_view = e->has_view, h.image = now;
        g_places[h.texture].push_back(id);
    }
    if (!image && !h.sampled) {
        h.sampled = true;
        const uint32_t base = whole ? X_WHOLE : X_FLOAT;
        if (buffer) put(base + TEXTYPE_BUFFER, id, {}, texels(t, v, whole ? unsigned_like : same_format));
        else for (int k = 0; k < TEXTYPE_BUFFER; k++) if (const VkImageView w = sampled(t, v, k, whole)) put(base + uint32_t(k), id, w, {});
    }
    g_will_write |= image && buffer;
    if (image && !h.stored) {
        h.stored = true;
        const uint32_t base = whole ? X_IMAGE_WHOLE : X_IMAGE;
        if (buffer) {
            put(base + 1, id, {}, texels(t, v, whole ? unsigned_like : storable));
            if (raw_format(f)) put(X_IMAGE_RAW + 1, id, {}, texels(t, v, raw_format));
        } else {
            bool any = false;
            for (int k = 0; k < 6; k++) {
                if (const VkImageView w = stored(t, v, k, whole ? unsigned_like : storable)) put(base + uint32_t(k), id, w, {}), any = true;
                if (const VkImageView w = stored(t, v, k, raw_format)) put(X_IMAGE_RAW + uint32_t(k), id, w, {});
            }
            if (!any) note("an image of format " + hex(t->format) + " that shaders cannot write to");
        }
    }
    return uint32_t(handle) | (buffer ? 1u << 18 : 0) | (whole ? 1u << 19 : 0);
}
void sampler_by_number(uint64_t handle) {
    const uint32_t id = handle >> 20 & 0xFFF;
    const NvnSamplerDesc *d = sampler_entry(handle);
    if (!d) return;
    const std::string now(reinterpret_cast<const char *>(d), offsetof(NvnSamplerDesc, backend));
    if (g_held_samplers[id] == now) return;
    g_held_samplers[id] = now;
    const VkDescriptorImageInfo i{sampler(*d, d->compare_mode != 0), {}, {}};
    const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g_pools, X_SAMPLER, id, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &i, nullptr, nullptr};
    vkUpdateDescriptorSets(g_device, 1, &w, 0, nullptr);
}

struct Bound {  // all that a stage's shader can see; found before the pass begins, because finding it may need copies
    VkDescriptorBufferInfo buffers[kBuffers];
    VkDescriptorImageInfo textures[kTextures];
};
void uniform(Bound &b, uint32_t binding, const Span &s) {
    b.buffers[binding] = s.buffer && s.size ? VkDescriptorBufferInfo{s.buffer, s.offset, std::min<uint64_t>(s.size, 0x10000)} : VkDescriptorBufferInfo{g_zeros.buffer, 0, 0x10000};
}

// All memory that the card can use in place, for shaders that take addresses out of memory: in order and without overlaps, so that they find a
// piece among hundreds in a few steps. Made anew only when the memory has changed; each submission has a copy of its own.
struct Ranges { uint32_t a[kRanges][4], b[kRanges][4]; };
std::pair<Span, uint32_t> all_memory() {
    static Ranges r;
    static uint32_t n;
    static uint64_t made_of = ~0ull, copied_in;
    static Span copy;
    const uint64_t now = memory_changes() + g_guest_changes;  // (both only grow)
    if (now == made_of && copied_in == g_submits && copy.buffer) return {copy, n};
    if (now != made_of) {
        struct One { uint64_t at, size, to; };
        std::vector<One> all;
        for (const AliasPiece &p : memory_pieces()) if (const Span m = find(p.at, p.size); m.buffer) all.push_back({p.at, m.size, m.address});
        for (const auto &[at, m] : g_guest) all.push_back({at, m.size, m.address});
        std::sort(all.begin(), all.end(), [](const One &x, const One &y) { return x.at != y.at ? x.at < y.at : x.size > y.size; });
        n = 0;
        One last{0, 0, 0};
        const auto put = [&] {
            if (!last.size) return;
            if (n == kRanges) return note("more pieces of memory than a shader's table holds");
            uint32_t *a = r.a[n], *b = r.b[n++];
            a[0] = uint32_t(last.at), a[1] = uint32_t(last.at >> 32), a[2] = uint32_t(last.size), b[0] = uint32_t(last.to), b[1] = uint32_t(last.to >> 32);
        };
        for (One x : all) {
            const uint64_t end = last.at + last.size;
            if (last.size && x.at < end) {  // (two pools over the same memory: the first has it)
                if (x.at + x.size <= end) continue;
                x.size -= end - x.at, x.to += end - x.at, x.at = end;
            }
            if (last.size && x.at == end && x.to == last.to + last.size && last.size + x.size < 1ull << 32) { last.size += x.size; continue; }
            put();
            last = x, last.size = std::min<uint64_t>(x.size, ~0u);
        }
        put();
        made_of = now;
    }
    copy = transient_copy(&r, sizeof r), copied_in = g_submits;
    return {copy, n};
}

void prepare(Bound &b, const Shader &s, int stage, const uint32_t *groups) {
    const Timed timed(g_finding);
    const ShaderInfo &info = *s.info;
    const NvnShaderStage &from = st.program->stages[stage];
    for (uint32_t k = 0; k < kBuffers; k++) uniform(b, k, {});
    // The numbers in c2: NVN's places for combined textures, images, separate textures and separate samplers
    uint32_t c2[0x680 / 4] = {};
    for (int i = 0; i < 32; i++) if (st.texture[stage][i]) c2[0x20 / 4 + 2 * i] = by_number(st.texture[stage][i], false), sampler_by_number(st.texture[stage][i]);
    for (int i = 0; i < 8; i++) if (st.image[stage][i]) c2[0x120 / 4 + 2 * i] = by_number(st.image[stage][i], true);
    // (what an earlier program left at places that this one cannot read is passed over)
    const int most = info.cbuf_dynamic & 4 ? 128 : std::clamp((int(info.cbuf_size[2]) - 0x168 + 7) / 8, 0, 128);
    for (int i = 0; i < most; i++) if (st.separate[stage][i]) c2[0x168 / 4 + 2 * i] = by_number(st.separate[stage][i], false);
    for (int i = 0; i < 32; i++) if (st.samplers[stage][i]) c2[0x568 / 4 + 2 * i] = uint32_t(st.samplers[stage][i]), sampler_by_number(st.samplers[stage][i]);
    for (int i = 0; i < std::min(info.ntex, int(kTextures)); i++) {
        const ShaderTexture &t = info.tex[i];
        const uint32_t place = (t.handle_offset - 0x20) / 8;
        const uint64_t handle = place < 32 ? st.texture[stage][place] : 0;
        const NvnTexEntry *e = texture_entry(handle);
        const NvnSamplerDesc *d = sampler_entry(handle);
        VkImageView v = {};
        if (e && e->tex->target != 10) {
            v = sampled(e->tex, view_of(*e), t.type, false);
            if (!v) note("a texture of kind " + std::to_string(e->tex->target) + " where the shader wants " + std::to_string(t.type));
        }
        static const NvnSamplerDesc plain{};
        b.textures[i] = {sampler(d ? *d : plain, t.shadow), v, kLayout};
    }
    // Memory by address: the storage buffers, and what a compute shader reaches through a table
    struct Reach { uint32_t n[4], a[kBound][4], b[kBound][4]; } reach{};
    uint32_t c0[0x800 / 4] = {};
    const auto entry = [&](uint32_t at, const Range &r, bool writes) {
        if (!r.at || !r.size) return;
        c0[at / 4] = uint32_t(r.at), c0[at / 4 + 1] = uint32_t(r.at >> 32), c0[at / 4 + 2] = uint32_t(r.size);
        if (!s.reaches) return;
        const Span m = memory_of(r.at, r.size, writes);
        if (!m.buffer) return;
        uint32_t *a = reach.a[reach.n[0]], *to = reach.b[reach.n[0]];
        a[0] = uint32_t(r.at), a[1] = uint32_t(r.at >> 32), a[2] = uint32_t(m.size), to[0] = uint32_t(m.address), to[1] = uint32_t(m.address >> 32);
        reach.n[0]++;
    };
    for (uint32_t i = 0; i < 16; i++) entry((stage == 5 ? 0x310 : stage == 1 ? 0x510 : 0x110) + 16 * i, st.storage[stage][i], s.writes);
    if (stage == 5) {
        for (uint32_t i = 0; i < 16; i++) entry(0x210 + 16 * i, st.uniform[5][i], false);
        std::memcpy(&c0[0x200 / 4], groups, 12);
        reach.n[2] = uint32_t(g_missed.address), reach.n[3] = uint32_t(g_missed.address >> 32);
    }
    static const auto scale = [] {  // (the translator's own: sizes of targets and textures that differ from the game's. Ours do not.)
        std::vector<float> v(66 * 4, 1.f);
        v[2] = v[3] = 0, v[65 * 4 + 1] = v[65 * 4 + 2] = 0;
        return v;
    }();
    if (s.reaches) {
        const auto [table, n] = all_memory();
        reach.n[1] = n;
        uniform(b, 17, transient_copy(&reach, sizeof reach)), uniform(b, 19, table);
        if (s.writes) g_will_write = true;
    }
    uniform(b, 18, transient_copy(scale.data(), scale.size() * 4));
    for (uint32_t k = 0; k < 17; k++) {
        if (!(info.cbuf_mask >> k & 1)) continue;
        if (k == 0) uniform(b, k, transient_copy(c0, sizeof c0));
        else if (k == 1) { if (from.const_size) uniform(b, k, memory_of(from.code_addr + from.const_offset, from.const_size, false)); }
        else if (k == 2) uniform(b, k, transient_copy(c2, sizeof c2));
        else if (const Range &r = st.uniform[stage][k - 3]; r.at && r.size) {
            Span m = memory_of(r.at, std::min<uint64_t>(r.size, 0x10000), false);
            if (m.offset % g_about.limits.minUniformBufferOffsetAlignment) {
                const Span c = transient(m.size);
                const VkBufferCopy copy{m.offset, c.offset, m.size};
                barrier(), vkCmdCopyBuffer(g_cb, m.buffer, c.buffer, 1, &copy), barrier();
                m = c;
            }
            uniform(b, k, m);
        } else note("a constant buffer that is not bound");
    }
}
void bind(const Bound &b, const Shader &s, uint32_t set, VkPipelineBindPoint point) {
    const VkDescriptorSet d = stage_set();
    if (!d) return;
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, d, 0, 0, kBuffers, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, b.buffers, nullptr},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, d, 32, 0, uint32_t(std::min(s.info->ntex, int(kTextures))), VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, b.textures, nullptr, nullptr}};
    vkUpdateDescriptorSets(g_device, w[1].descriptorCount ? 2 : 1, w, 0, nullptr);
    vkCmdBindDescriptorSets(g_cb, point, g_layout, set, 1, &d, 0, nullptr);
}

// ---- rendering passes
struct Pass { VkFormat colour[8], depth, stencil; uint32_t n, width, height; } g_pass;
VkImageView target_view(NvnTexture *t, const NvnTextureView *v, VkFormat &f, uint32_t &w, uint32_t &h) {
    Image &m = *image_of(t);
    if (!m.image) return {};
    const Part p = part_of(t, m, v);
    View a{};
    a.type = VK_IMAGE_VIEW_TYPE_2D, a.format = p.format, a.level = p.level, a.levels = 1, a.layer = p.layer, a.layers = 1, a.aspect = m.aspect;
    a.use = m.aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (m.type == VK_IMAGE_TYPE_1D || !(m.use & a.use)) { note("a target of format " + hex(t->format) + " that cannot be drawn to"); return {}; }
    if (p.layers > 1) note("a target with several layers: only the first is drawn to");
    f = p.format, w = std::min(w, std::max(m.width >> p.level, 1u)), h = std::min(h, std::max(m.height >> p.level, 1u));
    drawn(m);
    return view(m, a);
}
void story_begins();
bool enter_pass() {  // false: there is nothing to draw to
    if (g_in_pass) return true;
    Pass p{};
    p.width = p.height = ~0u;
    VkRenderingAttachmentInfo a[8] = {}, d = {};
    const Targets &t = st.targets;
    bool any = false;
    const auto fill_in = [&](VkRenderingAttachmentInfo &i, VkImageView v) {
        i.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, i.imageView = v, i.imageLayout = kLayout, i.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, i.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        any |= v != VkImageView{};
    };
    for (int i = 0; i < t.n; i++) {
        fill_in(a[i], t.colour[i] ? target_view(t.colour[i], t.has_view[i] ? &t.views[i] : nullptr, p.colour[i], p.width, p.height) : VkImageView{});
        p.n = uint32_t(i) + 1;
    }
    if (t.depth) {
        VkFormat f{};
        fill_in(d, target_view(t.depth, t.has_depth_view ? &t.depth_view : nullptr, f, p.width, p.height));
        if (aspect_of(f) & VK_IMAGE_ASPECT_DEPTH_BIT) p.depth = f;
        if (aspect_of(f) & VK_IMAGE_ASPECT_STENCIL_BIT) p.stencil = f;
    }
    if (!any) return false;
    barrier();
    VkRenderingInfo r{};
    r.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, r.renderArea = {{0, 0}, {p.width, p.height}}, r.layerCount = 1;
    r.colorAttachmentCount = p.n, r.pColorAttachments = a, r.pDepthAttachment = p.depth ? &d : nullptr, r.pStencilAttachment = p.stencil ? &d : nullptr;
    if (g_story) story_begins();
    vkCmdBeginRendering(g_cb, &r);
    g_in_pass = true, g_pass = p, g_passes++;
    return true;
}
VkRect2D scissor(int i) {
    const int32_t *s = st.scissor[i], w = int32_t(g_pass.width), h = int32_t(g_pass.height);
    const int32_t x0 = std::clamp(s[0], 0, w), y0 = std::clamp(s[1], 0, h);
    const int32_t x1 = int32_t(std::clamp<int64_t>(int64_t(s[0]) + s[2], x0, w)), y1 = int32_t(std::clamp<int64_t>(int64_t(s[1]) + s[3], y0, h));
    return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
}
void clear(uint32_t target, VkImageAspectFlags aspect, const VkClearValue &v) {
    if (!enter_pass()) return;
    if (aspect == VK_IMAGE_ASPECT_COLOR_BIT && (target >= g_pass.n || !g_pass.colour[target])) return;
    aspect &= (aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : 0u) | (g_pass.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (g_pass.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
    const VkRect2D s = scissor(0);
    if (!aspect || !s.extent.width || !s.extent.height) return;
    const VkClearAttachment a{aspect, target, v};
    const VkClearRect r{s, 0, 1};
    vkCmdClearAttachments(g_cb, 1, &a, 1, &r);
}

// ---- the story of a frame: what each pass, computation and copy leaves in its targets, in numbers and as small pictures. When a scene stays black,
// this shows where it gets lost. Only for a few frames of a run, because it takes a second or two.
constexpr uint32_t kTileW = 160, kTileH = 90, kStoryTiles = 600, kGridW = 80, kGridH = 45, kStoryQueries = 1024;
struct Tile { bool made = false; std::vector<float> at; };  // four numbers for each place
std::vector<Tile> g_tiles;
std::vector<std::string> g_story_lines;
struct Usage { std::string name; uint64_t at, bytes; bool drawn; };
std::map<uint64_t, Usage> g_story_textures;      // all in this frame, by their number
std::vector<uint64_t> g_story_reads;             // since the last step
std::vector<std::pair<NvnTexture *, std::pair<NvnTextureView, bool>>> g_story_writes;
std::map<std::string, uint32_t> g_story_shaders;  // of the pass: how often
std::string g_story_state;                       // of its last draw
std::vector<std::string> g_story_makers;         // the shaders that made what story_result looks at
std::map<size_t, std::pair<bool, std::vector<std::string>>> g_story_bad;  // by line: results that are no numbers (true) or black, and their shaders
uint64_t g_story_vertices, g_story_draws;
VkImage g_tile_image;
VkQueryPool g_story_numbers, g_story_samples;
uint32_t g_story_query, g_story_open = ~0u;
bool g_story_counts = false;  // the card can

std::string story_name(NvnTexture *t) {
    if (!t) return "nothing";
    const std::string size = t->target == 10 ? "buffer" : std::to_string(t->width) + "x" + std::to_string(t->height) + (t->target == 2 ? "x" + std::to_string(t->depth) : "") + " " + hex(t->format);
    const Image *m = t->target == 10 ? nullptr : image_of(t);
    uint64_t run;
    g_story_textures[t->debug_id] = {size, m ? m->at : t->addr ? memory_real(t->addr, &run) : 0, m ? m->bytes : 0, m && m->drawn};
    return "t" + std::to_string(t->debug_id) + " (" + size + ")";
}
void story_uses(NvnTexture *t, const NvnTextureView *v, bool image) {
    if (image) {
        for (const auto &[have, _] : g_story_writes) if (have == t) return;
        g_story_writes.push_back({t, {v ? *v : NvnTextureView{}, v != nullptr}});
    }
    story_name(t);
    if (std::find(g_story_reads.begin(), g_story_reads.end(), t->debug_id) == g_story_reads.end()) g_story_reads.push_back(t->debug_id);
}
void story_step(const std::string &what) { g_story_lines.push_back(what); }
// The textures read since the last step: those that were drawn to by name, of the others only how many
std::string story_read() {
    std::string s;
    unsigned others = 0, shown = 0;
    for (const uint64_t id : g_story_reads) {
        const Usage &u = g_story_textures[id];
        if (u.drawn && shown++ < 24) s += " t" + std::to_string(id);
        else others++;
    }
    g_story_reads.clear();
    return "; reads" + s + (others ? " and " + std::to_string(others) + " others" : "");
}
bool story_ready() {  // the small image that pictures are brought into
    if (g_tile_image) return true;
    VkImageCreateInfo i{};
    i.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, i.imageType = VK_IMAGE_TYPE_2D, i.format = VK_FORMAT_R32G32B32A32_SFLOAT, i.extent = {kTileW, kTileH, 1};
    i.mipLevels = i.arrayLayers = 1, i.samples = VK_SAMPLE_COUNT_1_BIT, i.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!(features(i.format) & VK_FORMAT_FEATURE_BLIT_DST_BIT) || vkCreateImage(g_device, &i, nullptr, &g_tile_image) != VK_SUCCESS) { g_tile_image = {}; return false; }
    VkMemoryRequirements q;
    vkGetImageMemoryRequirements(g_device, g_tile_image, &q);
    const VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, q.size, uint32_t(std::max(memory_kind(q.memoryTypeBits, 0), 0))};
    VkDeviceMemory memory;
    if (vkAllocateMemory(g_device, &a, nullptr, &memory) != VK_SUCCESS || vkBindImageMemory(g_device, g_tile_image, memory, 0) != VK_SUCCESS) { g_tile_image = {}; return false; }
    outside(), turn(g_tile_image, VK_IMAGE_LAYOUT_UNDEFINED, kLayout);
    return true;
}
// A line about what a texture holds now, once the card is done, and a picture of it
void story_result(const std::string &how, NvnTexture *t, const NvnTextureView *v) {
    if (!t || t->target == 10) return;
    Image &m = *image_of(t);
    if (!m.image) return;
    const Part p = part_of(t, m, v);
    const uint32_t w = std::max(m.width >> p.level, 1u), h = std::max(m.height >> p.level, 1u), d = std::max(m.depth >> p.level, 1u);
    const size_t line = g_story_lines.size();
    g_story_lines.push_back(how + " " + story_name(t) + (p.level ? " level " + std::to_string(p.level) : "") + (p.layer ? " layer " + std::to_string(p.layer) : ""));
    const bool colour = m.aspect == VK_IMAGE_ASPECT_COLOR_BIT, wide = m.format == VK_FORMAT_D32_SFLOAT || m.format == VK_FORMAT_D32_SFLOAT_S8_UINT, d24 = m.format == VK_FORMAT_D24_UNORM_S8_UINT || m.format == VK_FORMAT_X8_D24_UNORM_PACK32;
    if (g_tiles.size() >= kStoryTiles || m.type == VK_IMAGE_TYPE_1D || (colour ? kind_of(m.format) || !(features(m.format) & VK_FORMAT_FEATURE_BLIT_SRC_BIT) : !(m.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || !(wide || d24 || m.format == VK_FORMAT_D16_UNORM))) {
        g_story_lines[line] += ": not looked at";
        return;
    }
    if (colour && !story_ready()) return;
    const size_t tile = g_tiles.size();
    g_tiles.push_back({});
    const uint32_t gw = colour ? kTileW : kGridW, gh = colour ? kTileH : kGridH;
    const Span s = transient(uint64_t(gw) * gh * 16);
    if (!s.host) return;
    barrier();
    if (colour) {
        const int32_t z = int32_t(d / 2);
        const VkImageBlit b{{VK_IMAGE_ASPECT_COLOR_BIT, p.level, p.layer, 1}, {{0, 0, z}, {int32_t(w), int32_t(h), z + 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {int32_t(kTileW), int32_t(kTileH), 1}}};
        vkCmdBlitImage(g_cb, m.image, kLayout, g_tile_image, kLayout, 1, &b, VK_FILTER_NEAREST);
        barrier();
        const VkBufferImageCopy c{s.offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {kTileW, kTileH, 1}};
        vkCmdCopyImageToBuffer(g_cb, g_tile_image, kLayout, s.buffer, 1, &c);
    } else {
        std::vector<VkBufferImageCopy> c;
        for (uint32_t y = 0; y < gh; y++)
            for (uint32_t x = 0; x < gw; x++)
                c.push_back({s.offset + (uint64_t(y) * gw + x) * 4, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, p.level, p.layer, 1}, {int32_t((2 * x + 1) * w / (2 * gw)), int32_t((2 * y + 1) * h / (2 * gh)), 0}, {1, 1, 1}});
        vkCmdCopyImageToBuffer(g_cb, m.image, kLayout, s.buffer, uint32_t(c.size()), c.data());
    }
    barrier();
    g_later.push_back([=, makers = colour ? g_story_makers : std::vector<std::string>{}, narrow = !colour && !wide && !d24] {
        if (tile >= g_tiles.size() || line >= g_story_lines.size()) return;
        Tile &to = g_tiles[tile];
        to.made = true, to.at.assign(kTileW * kTileH * 4, 1);
        for (uint32_t y = 0; y < kTileH; y++)
            for (uint32_t x = 0; x < kTileW; x++) {
                float *f = &to.at[(y * kTileW + x) * 4];
                if (colour) { std::memcpy(f, s.host + (y * kTileW + x) * 16, 16); continue; }
                const uint8_t *from = s.host + ((y / 2) * kGridW + x / 2) * 4;
                uint32_t n = 0;
                std::memcpy(&n, from, narrow ? 2 : 4);
                f[0] = wide ? std::bit_cast<float>(n) : narrow ? float(n) / 65535 : float(n & 0xFFFFFF) / 16777215;
                f[1] = f[2] = f[0];
            }
        std::string all = ": picture " + std::to_string(tile + 1);
        const uint64_t places = kTileW * kTileH;
        uint64_t odd = 0, none = 0;
        for (uint64_t i = 0; i < places; i++) {
            const float *f = &to.at[i * 4];
            odd += !std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]) || !std::isfinite(f[3]), none += !f[0] && !f[1] && !f[2];
        }
        for (int k = 0; k < (colour ? 4 : 1); k++) {
            float low = INFINITY, high = -INFINITY;
            double sum = 0;
            for (uint64_t i = 0; i < places; i++) if (const float f = to.at[i * 4 + size_t(k)]; std::isfinite(f)) low = std::min(low, f), high = std::max(high, f), sum += double(f);
            char b[80];
            std::snprintf(b, sizeof b, ", %s %.3g..%.3g mean %.3g", colour ? (const char *[]){"r", "g", "b", "a"}[k] : "depth", double(low), double(high), sum / double(places));
            all += b;
        }
        all += ", black " + std::to_string(none * 100 / places) + "%" + (odd ? ", not numbers " + std::to_string(odd * 100 / places) + "%" : "");
        g_story_lines[line] += all;
        if (!makers.empty() && (odd * 2 > places || none * 100 > places * 99)) g_story_bad[line] = {odd * 2 > places, makers};
    });
}
void story_begins() {  // a pass: its draws are counted
    g_story_shaders.clear(), g_story_draws = g_story_vertices = 0;
    if (!g_story_counts || g_story_query >= kStoryQueries) return;
    g_story_open = g_story_query++;
    vkCmdBeginQuery(g_cb, g_story_numbers, g_story_open, 0), vkCmdBeginQuery(g_cb, g_story_samples, g_story_open, VK_QUERY_CONTROL_PRECISE_BIT);
}
void story_draw(const std::string &shaders, uint32_t vertices, uint32_t instances) {
    g_story_shaders[shaders]++, g_story_draws++, g_story_vertices += uint64_t(vertices) * instances;
    char b[300];
    const float *v = st.viewport[0], *r = st.depth_range[0];
    std::snprintf(b, sizeof b, "; view %g,%g %gx%g depth %g..%g, cut %d,%d %dx%d, depth %s%s %x stencil %s, cull %x front %x, mask %x, blend %x", double(v[0]), double(v[1]), double(v[2]), double(v[3]), double(r[0]), double(r[1]), st.scissor[0][0],
                  st.scissor[0][1], st.scissor[0][2], st.scissor[0][3], st.depth[0] ? "test" : "off", st.depth[1] ? "+write" : "", st.depth[2], st.depth[3] ? "on" : "off", st.polygon[0], st.polygon[1], st.mask, st.colour[0]);
    g_story_state = b;
}
void story_pass() {  // it has ended
    const size_t line = g_story_lines.size();
    if (g_story_open != ~0u) {
        vkCmdEndQuery(g_cb, g_story_numbers, g_story_open), vkCmdEndQuery(g_cb, g_story_samples, g_story_open);
        g_later.push_back([line, q = g_story_open] {
            uint64_t n[3] = {}, passed = 0;
            if (line >= g_story_lines.size() || vkGetQueryPoolResults(g_device, g_story_numbers, q, 1, sizeof n, n, sizeof n, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS ||
                vkGetQueryPoolResults(g_device, g_story_samples, q, 1, sizeof passed, &passed, sizeof passed, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
            g_story_lines[line] += "; primitives " + std::to_string(n[0]) + ", in view " + std::to_string(n[1]) + ", shaded " + std::to_string(n[2]) + ", places passed " + std::to_string(passed);
        });
        g_story_open = ~0u;
    }
    std::string s = "pass: " + std::to_string(g_story_draws) + " draws, " + std::to_string(g_story_vertices) + " vertices" + (g_story_draws ? story_read() + g_story_state : " (cleared)");
    std::vector<std::pair<uint32_t, std::string>> most;
    for (const auto &[f, n] : g_story_shaders) most.push_back({n, f});
    std::sort(most.rbegin(), most.rend());
    for (size_t i = 0; i < most.size() && i < 4; i++) s += (i ? ", " : "; ") + most[i].second + " x" + std::to_string(most[i].first);
    story_step(s);
    g_story_writes.clear(), g_story_makers.clear();
    for (const auto &[n, f] : most) if (const size_t to = f.find(' '); to != std::string::npos && g_story_makers.size() < 5) g_story_makers.push_back(f.substr(to + 1));
    const Targets now = st.targets;
    for (int i = 0; i < now.n; i++) story_result("  colour " + std::to_string(i), now.colour[i], now.has_view[i] ? &now.views[i] : nullptr);
    story_result("  depth", now.depth, now.has_depth_view ? &now.depth_view : nullptr);
}
void story_computed(uint32_t x, uint32_t y, uint32_t z) {
    story_step("computation " + g_last_shader + ", groups " + std::to_string(x) + "x" + std::to_string(y) + "x" + std::to_string(z) + story_read());
    const auto writes = std::move(g_story_writes);
    g_story_writes.clear(), g_story_makers = {g_last_shader};
    for (const auto &[t, v] : writes) story_result("  image", t, v.second ? &v.first : nullptr);
}

// ---- looking at single places of the picture (--look): which draws change them, with what
struct Look { float x, y; };  // of a picture of 1920 by 1080
std::vector<Look> g_looks;
std::atomic<bool> g_looking{false};
unsigned g_look_lines = 0;
using Seen = std::array<uint8_t, 16>;

// The fourth byte of each place of a texture with four, read back from the card once: whether it holds something.
std::map<uint64_t, std::string> g_fourth;
void count_fourth(NvnTexture *t) {
    if (t->target == 10 || t->layout.fmt->bpb != 4 || t->layout.fmt->bw != 1) return;
    Image &m = *image_of(t);
    const uint64_t places = uint64_t(m.width) * m.height;
    if (!m.image || m.type != VK_IMAGE_TYPE_2D || m.aspect != VK_IMAGE_ASPECT_COLOR_BIT || places > 4 << 20 || !g_fourth.try_emplace(t->debug_id).second) return;
    const Span s = transient(places * 4);
    if (!s.host) return;
    const VkBufferImageCopy c{s.offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {m.width, m.height, 1}};
    vkCmdCopyImageToBuffer(g_cb, m.image, kLayout, s.buffer, 1, &c);
    g_later.push_back([=, id = t->debug_id] {
        uint64_t none = 0, full = 0;
        for (uint64_t k = 0; k < places; k++) none += !s.host[4 * k + 3], full += s.host[4 * k + 3] == 255;
        g_fourth[id] = " (fourth bytes: 0 x" + std::to_string(none) + ", 255 x" + std::to_string(full) + ", others x" + std::to_string(places - none - full) + ")";
    });
}
struct Used { std::string text; uint64_t id; };
std::vector<Used> used_textures() {
    std::vector<Used> all;
    const auto one = [&](uint64_t handle, const char *how, int i) {
        const NvnTexEntry *e = handle && all.size() < 6 ? texture_entry(handle) : nullptr;
        if (!e) return;
        NvnTexture *t = e->tex;
        const NvnTextureView *v = view_of(*e);
        const uint8_t *z = v && v->setmask & 8 ? v->swizzle : t->swizzle;
        char b[160];
        std::snprintf(b, sizeof b, "; %s %d: %ux%u format %#x as %#x order %u%u%u%u", how, i, t->width, t->height, t->format, v && v->setmask & 4 ? v->format : t->format, z[0], z[1], z[2], z[3]);
        all.push_back({b, t->debug_id});
        outside(), count_fourth(t);
    };
    for (int i = 0; i < 32; i++) one(st.texture[1][i], "texture", i);
    for (int i = 0; i < 128; i++) one(st.separate[1][i], "separate", i);
    return all;
}
// Called before a draw and after it, with the same `seen`. The values come in when the card is done.
void look(std::vector<std::shared_ptr<Seen>> &seen, const std::string &how, const std::vector<Used> &with) {
    NvnTexture *t = st.targets.n ? st.targets.colour[0] : nullptr;
    if (!t || t->samples > 1) return;
    Image &m = *image_of(t);
    const Part p = part_of(t, m, st.targets.has_view[0] ? &st.targets.views[0] : nullptr);
    const uint32_t w = std::max(m.width >> p.level, 1u), h = std::max(m.height >> p.level, 1u), bytes = uint32_t(t->layout.fmt->bpb);
    if (!m.image || m.aspect != VK_IMAGE_ASPECT_COLOR_BIT || m.type != VK_IMAGE_TYPE_2D || bytes > 16 || t->layout.fmt->bw != 1) return;
    const bool after = !seen.empty();
    outside(), barrier();
    for (size_t i = 0; i < g_looks.size(); i++) {
        const int32_t x = int32_t(g_looks[i].x * float(w) / 1920), y = int32_t(g_looks[i].y * float(h) / 1080);
        const Span s = transient(16);
        if (!s.host || uint32_t(x) >= w || uint32_t(y) >= h) { if (!after) seen.push_back({}); continue; }
        const VkBufferImageCopy c{s.offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, p.level, p.layer, 1}, {x, y, 0}, {1, 1, 1}};
        vkCmdCopyImageToBuffer(g_cb, m.image, kLayout, s.buffer, 1, &c);
        if (!after) seen.push_back(std::make_shared<Seen>());
        if (const auto keep = seen[i]; keep && !after) g_later.push_back([=] { std::memcpy(keep->data(), s.host, bytes); });
        else if (keep) g_later.push_back([=, at = g_looks[i], format = t->format] {
            if (!std::memcmp(keep->data(), s.host, bytes) || g_look_lines >= 60) return;
            g_look_lines++;
            char a[33] = "", b[33] = "";
            for (uint32_t k = 0; k < bytes; k++) std::snprintf(a + 2 * k, 3, "%02x", (*keep)[k]), std::snprintf(b + 2 * k, 3, "%02x", s.host[k]);
            std::string all = how;
            for (const Used &u : with) all += u.text + g_fourth[u.id];
            LOG("[pixel] %g,%g in %ux%u format %#x: %s -> %s, %s\n", double(at.x), double(at.y), w, h, format, a, b, all.c_str());
        });
    }
    barrier();
}

// ---- pipelines
struct Key {  // no padding: compared as bytes, and kept in a file. A computation has its shader in `vertex` and its group's size in `offset`.
    uint64_t vertex, fragment;  // the hashes of their GLSL
    VkFormat colour[8], depth, stencil;
    VkFormat attribute[32];
    uint32_t offset[32], stream[32], attributes, count;
    uint32_t streams[17][2];  // stride, divisor
    uint32_t mask, blended;
    uint8_t blend[8][8];
    uint32_t topology, lines;
};
constexpr uint32_t kComputation = 0xC0C0;  // in Key::topology
static_assert(std::has_unique_object_representations_v<Key>);
std::map<std::string, VkPipeline> g_pipelines;
VkPipelineCache g_cache;

VkPipeline build_computation(const Key &k, VkShaderModule module) {
    constexpr VkSpecializationMapEntry e[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    const VkSpecializationInfo si{3, e, 12, k.offset};
    const VkComputePipelineCreateInfo i{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
                                        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", &si}, g_layout, {}, 0};
    VkPipeline p = {};
    return vkCreateComputePipelines(g_device, g_cache, 1, &i, nullptr, &p) == VK_SUCCESS ? p : VkPipeline{};
}

// Several threads at once may be in here.
VkPipeline build(const Key &k, VkShaderModule vertex, VkShaderModule fragment) {
    if (k.topology == kComputation) return build_computation(k, vertex);
    VkPipelineShaderStageCreateInfo stages[2] = {};
    for (int i = 0; i < 2; i++)
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT,
        stages[i].module = i ? fragment : vertex, stages[i].pName = "main";
    std::vector<VkVertexInputAttributeDescription> attributes;
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputBindingDivisorDescriptionEXT> divisors;
    uint32_t used = 0;
    for (uint32_t i = 0; i < 32; i++)
        if (k.attributes >> i & 1) attributes.push_back({i, k.stream[i], k.attribute[i], k.offset[i]}), used |= 1u << k.stream[i];
    for (uint32_t i = 0; i < 17; i++) {
        if (!(used >> i & 1)) continue;
        bindings.push_back({i, k.streams[i][0], k.streams[i][1] ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
        if (k.streams[i][1] > 1) divisors.push_back({i, k.streams[i][1]});
    }
    VkPipelineVertexInputDivisorStateCreateInfoEXT di{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT, nullptr, uint32_t(divisors.size()), divisors.data()};
    const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, divisors.empty() ? nullptr : &di, 0, uint32_t(bindings.size()), bindings.data(),
                                                  uint32_t(attributes.size()), attributes.data()};
    const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VkPrimitiveTopology(k.topology), VK_FALSE};
    const VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, nullptr, 1, nullptr};
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, rs.lineWidth = 1, rs.polygonMode = k.lines ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, ds.maxDepthBounds = 1;
    VkPipelineColorBlendAttachmentState blend[8] = {};
    for (uint32_t i = 0; i < 8; i++) {
        const uint8_t *b = k.blend[i];
        blend[i] = {k.blended >> i & 1, blend_factor(b[1]), blend_factor(b[2]), blend_op(b[5]), blend_factor(b[3]), blend_factor(b[4]), blend_op(b[6]), k.mask >> (4 * i) & 15};
    }
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, cb.attachmentCount = k.count, cb.pAttachments = blend;
    constexpr VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                          VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
                                          VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                                          VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE};
    const VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, uint32_t(std::size(dynamic)), dynamic};
    const VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, nullptr, 0, k.count, k.colour, k.depth, k.stencil};
    VkGraphicsPipelineCreateInfo i{};
    i.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, i.pNext = &ri, i.stageCount = fragment ? 2 : 1, i.pStages = stages, i.pVertexInputState = &vi, i.pInputAssemblyState = &ia;
    i.pViewportState = &vp, i.pRasterizationState = &rs, i.pMultisampleState = &ms, i.pDepthStencilState = &ds, i.pColorBlendState = &cb, i.pDynamicState = &dy, i.layout = g_layout;
    VkPipeline p = {};
    return vkCreateGraphicsPipelines(g_device, g_cache, 1, &i, nullptr, &p) == VK_SUCCESS ? p : VkPipeline{};
}

// A driver can need seconds for one pipeline, and the picture stands still meanwhile. So what a run needed is written down, and the next one
// builds it on other processors from the start on. The file belongs to one version of the translator: another one makes other shaders.
#ifndef NX_TRANSLATOR
#define NX_TRANSLATOR "0"
#endif
struct Ahead {
    enum What { kWaiting, kBuilding, kReady };
    struct Item { What what = kWaiting; VkPipeline pipeline = {}; };
    std::mutex lock;
    std::condition_variable done;
    std::map<std::string, Item> items;
    std::deque<const std::string *> waiting;
    FILE *file = nullptr;
    unsigned threads = 0, built = 0, used = 0;
    uint64_t begin = 0;
} g_ahead;

VkShaderModule module_from_disk(uint64_t text, const char *stage) {
    std::vector<uint32_t> words;
    VkShaderModule m = {};
    if (!read_spirv(spirv_file(text, stage), words)) return m;
    const VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size() * 4, words.data()};
    return vkCreateShaderModule(g_device, &i, nullptr, &m) == VK_SUCCESS ? m : VkShaderModule{};
}

void build_ahead() {
    setpriority(PRIO_PROCESS, id_t(gettid()), 10);  // (the game comes first)
    Ahead &a = g_ahead;
    std::unique_lock l(a.lock);
    while (!a.waiting.empty()) {
        const std::string &id = *a.waiting.front();
        a.waiting.pop_front();
        Ahead::Item &item = a.items[id];
        if (item.what != Ahead::kWaiting) continue;  // (the game was faster)
        item.what = Ahead::kBuilding;
        l.unlock();
        Key k;
        std::memcpy(&k, id.data(), sizeof k);
        const bool computes = k.topology == kComputation;
        const VkShaderModule v = module_from_disk(k.vertex, computes ? "comp" : "vert"), f = k.fragment ? module_from_disk(k.fragment, "frag") : VkShaderModule{};
        const VkPipeline p = v && (f || !k.fragment) ? build(k, v, f) : VkPipeline{};
        if (v) vkDestroyShaderModule(g_device, v, nullptr);
        if (f) vkDestroyShaderModule(g_device, f, nullptr);
        l.lock();
        item.pipeline = p, item.what = p ? Ahead::kReady : Ahead::kWaiting, a.built += p != VkPipeline{};  // (without its shaders: whoever needs it builds it)
        a.done.notify_all();
    }
    if (!--a.threads) LOG("[vulkan] %u pipelines of earlier starts were built ahead, in %.1f s\n", a.built, double(plat_now_ns() - a.begin) / 1e9);
}

void start_ahead() {
    Ahead &a = g_ahead;
    const std::string path = g_options.folder + "/pipelines-" NX_TRANSLATOR;
    std::lock_guard l(a.lock);
    if (FILE *f = std::fopen(path.c_str(), "rb")) {
        std::string id(sizeof(Key), 0);
        while (std::fread(id.data(), 1, sizeof(Key), f) == sizeof(Key))
            if (const auto [it, first] = a.items.try_emplace(id); first) a.waiting.push_back(&it->first);
        std::fclose(f);
    }
    a.file = std::fopen(path.c_str(), "ab");
    a.begin = plat_now_ns();
    a.threads = unsigned(std::min<size_t>(a.waiting.size(), std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u)));
    for (unsigned i = 0; i < a.threads; i++) std::thread(build_ahead).detach();
}

VkPipeline pipeline(const Key &k, VkShaderModule vertex, VkShaderModule fragment) {
    const auto [it, first] = g_pipelines.try_emplace(std::string(reinterpret_cast<const char *>(&k), sizeof k));
    if (!first) return it->second;
    Ahead &a = g_ahead;
    std::unique_lock l(a.lock);
    const auto [at, unknown] = a.items.try_emplace(it->first);
    Ahead::Item &item = at->second;
    if (unknown && a.file) std::fwrite(&k, 1, sizeof k, a.file), std::fflush(a.file);
    if (item.what == Ahead::kReady) { a.used++; return it->second = item.pipeline; }
    const Timed timed(g_building, &g_last_shader);
    if (item.what == Ahead::kBuilding) {
        a.done.wait(l, [&] { return item.what != Ahead::kBuilding; });
        if (item.what == Ahead::kReady) { a.used++; return it->second = item.pipeline; }
    }
    item.what = Ahead::kBuilding;
    l.unlock();
    it->second = build(k, vertex, fragment);
    l.lock();
    item.pipeline = it->second, item.what = Ahead::kReady;
    if (!it->second) note("a pipeline that the card refuses");
    return it->second;
}

// ---- following bad values back (trace.hpp): after a story, the shaders whose results were no numbers or black run once more with every step written down
struct Traced { TracePlan plan; VkShaderModule module = {}; uint64_t text = 0; uint32_t place = 0; std::map<std::string, VkPipeline> pipelines; std::string sees; bool tried = false; };
constexpr uint32_t kTraced = 12;
std::map<std::string, Traced> g_traced;      // by the shader's name
std::vector<std::string> g_traced_order;
std::set<std::string> g_traced_before;
Buffer g_trace_memory;
bool g_tracing = false;
unsigned g_trace_frames;

void follow_it(Traced &t, const Shader &s, int stage, uint64_t memory) {
    t.tried = true, t.text = s.text;
    t.plan = traced(s.info->msl, stage == STAGE_COMPUTE, memory);
    uint64_t text = 0xcbf29ce484222325;
    for (const char c : t.plan.text) text = (text ^ uint8_t(c)) * 0x100000001b3;
    const char *const kind = stage == STAGE_COMPUTE ? "comp" : "frag";
    const unsigned compiled = g_compiled;
    const std::vector<uint32_t> words = t.plan.text.empty() ? std::vector<uint32_t>{} : spirv(t.plan.text, text, kind);
    g_compiled = compiled;
    if (words.empty()) note("a shader that cannot be followed: " + s.name);
    std::remove(spirv_file(text, kind).c_str());  // (it has an address of this run in it)
    const VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size() * 4, words.data()};
    if (!words.empty() && vkCreateShaderModule(g_device, &i, nullptr, &t.module) != VK_SUCCESS) t.module = {};
}
std::string constants_seen(const Shader &s, int stage) {
    std::string all;
    for (uint32_t k = 3; k < 17; k++)
        if (s.info->cbuf_mask >> k & 1) all += " c" + std::to_string(k) + " " + hex(st.uniform[stage][k - 3].size) + " bytes at " + hex(st.uniform[stage][k - 3].at) + ",";
    return all.empty() ? " no constants of the game" : all;
}
std::string texture_seen(uint32_t number) {
    const NvnTexEntry *e = texture_entry(number & 0x3FFFF);
    if (!e) return "number " + hex(number);
    const NvnTexture &t = *e->tex;
    return "t" + std::to_string(t.debug_id) + " (" + std::to_string(t.width) + "x" + std::to_string(t.height) + " " + hex(t.format) + (t.target != 10 && image_of(e->tex)->drawn ? ", drawn" : "") + ")";
}
Traced *traced_of(const Shader &s, int stage) {
    if (!g_tracing) return nullptr;
    const auto it = g_traced.find(s.name);
    if (it == g_traced.end()) return nullptr;
    Traced &t = it->second;
    if (!t.tried) follow_it(t, s, stage, g_trace_memory.address + uint64_t(t.place) * kTraceWords * 4), t.sees = constants_seen(s, stage);
    return t.module && t.text == s.text ? &t : nullptr;  // (the same code for other targets is another shader)
}
VkPipeline traced_pipeline(Traced &t, const Key &k, VkShaderModule vertex, VkShaderModule fragment) {
    const auto [it, first] = t.pipelines.try_emplace(std::string(reinterpret_cast<const char *>(&k), sizeof k));
    if (first) it->second = build(k, vertex, fragment);
    return it->second;
}
void trace_begins() {  // (the story's results are in)
    for (const bool odd : {true, false})
        for (const auto &[line, what] : g_story_bad)
            for (const std::string &name : what.second)
                if (what.first == odd && g_traced_order.size() < kTraced && g_traced_before.insert(name).second) g_traced[name].place = uint32_t(g_traced_order.size()), g_traced_order.push_back(name);
    g_story_bad.clear();
    if (g_traced.empty()) return;
    if (!g_trace_memory.buffer && !make(g_trace_memory, uint64_t(kTraced) * kTraceWords * 4, nullptr)) { g_traced.clear(), g_traced_order.clear(); return; }
    std::memset(g_trace_memory.host, 0, g_trace_memory.size);
    g_tracing = true, g_trace_frames = 0;
}
void trace_ends() {
    flush();
    g_tracing = false;
    for (const std::string &name : g_traced_order) {
        Traced &t = g_traced[name];
        if (!t.module) LOG("[trace] %s: %s\n", name.c_str(), t.tried ? "cannot be followed" : "did not run again");
        else {
            LOG("[trace] %s; sees%s\n", name.c_str(), t.sees.c_str());
            for (const std::string &s : explain(t.plan, reinterpret_cast<const uint32_t *>(g_trace_memory.host) + uint64_t(t.place) * kTraceWords, texture_seen)) LOG("[trace]   %.600s\n", s.c_str());
        }
        for (const auto &[_, p] : t.pipelines) if (p) vkDestroyPipeline(g_device, p, nullptr);
        if (t.module) vkDestroyShaderModule(g_device, t.module, nullptr);
    }
    g_traced.clear(), g_traced_order.clear();
}

// Textures of a few texels (the scene's brightness and such) often go on from their own last value: once broken, they stay it, and a later look
// shows no cause. So computations that write to such are followed from the start on, until the first time that they give what is not a number.
constexpr uint32_t kWatched = 10;
struct Watched { Traced t; uint64_t runs = 0; bool done = false; };
std::map<std::string, Watched> g_watched;
Buffer g_watch_memory;
bool g_watching = false;

Watched *watched_of(const Shader &s) {
    if (!g_watching || g_tracing) return nullptr;
    auto it = g_watched.find(s.name);
    if (it == g_watched.end()) {
        if (g_watched.size() >= kWatched) return nullptr;
        bool tiny = false;
        for (const uint64_t h : st.image[5]) if (const NvnTexEntry *e = h ? texture_entry(h) : nullptr) tiny |= e->tex->target != 10 && uint64_t(e->tex->width) * e->tex->height * std::max(e->tex->depth, 1u) <= 16;
        if (!tiny) return nullptr;
        if (!g_watch_memory.buffer && !make(g_watch_memory, uint64_t(kWatched) * kTraceWords * 4, nullptr)) { g_watching = false; return nullptr; }
        it = g_watched.try_emplace(s.name).first;
        it->second.t.place = uint32_t(g_watched.size() - 1);
        follow_it(it->second.t, s, STAGE_COMPUTE, g_watch_memory.address + uint64_t(it->second.t.place) * kTraceWords * 4);
    }
    Watched &w = it->second;
    return !w.done && w.t.module && w.t.text == s.text ? &w : nullptr;
}
constexpr uint64_t kWatchBytes = (kTraceHead + 1 + 2 * kTraceSteps) * 4;  // (the first of the runs written down)
void watch_begins(const Watched &w) {
    barrier();
    vkCmdFillBuffer(g_cb, g_watch_memory.buffer, uint64_t(w.t.place) * kTraceWords * 4, (kTraceHead + 1) * 4, 0);
}
void watch_ends(Watched &w, const Shader &s) {
    const Span to = transient(kWatchBytes);
    if (!to.host) return;
    barrier();
    const VkBufferCopy c{uint64_t(w.t.place) * kTraceWords * 4, to.offset, kWatchBytes};
    vkCmdCopyBuffer(g_cb, g_watch_memory.buffer, to.buffer, 1, &c);
    g_later.push_back([&w, name = s.name, sees = constants_seen(s, STAGE_COMPUTE), host = to.host] {
        if (w.done) return;
        w.runs++;
        const auto *from = reinterpret_cast<const uint32_t *>(host);
        if (!gives_no_number(w.t.plan, from)) return;
        w.done = true;
        std::vector<uint32_t> words(kTraceWords);
        std::memcpy(words.data(), from, kWatchBytes);
        LOG("[trace] %s gives no number for the first time, at its computation %llu, in frame %llu; sees%s\n", name.c_str(), (unsigned long long)w.runs, (unsigned long long)frames_shown() + 1, sees.c_str());
        for (const std::string &line : explain(w.t.plan, words.data(), texture_seen)) LOG("[trace]   %.600s\n", line.c_str());
    });
}

// ---- drawing
struct Draw { uint32_t mode, count, first, instances, base_instance; bool indexed; uint32_t type; uint64_t indices; int32_t base; };
void draw(const Draw &d) {
    if (!d.count || !d.instances) return;
    if (!st.program || !st.program->backend) { note("a draw without a program"); return; }
    if (d.mode > 9 || d.mode == 2) { note("a draw of primitives of kind " + std::to_string(d.mode)); return; }
    const Program &p = *static_cast<const Program *>(st.program->backend);
    if (st.program->stage_mask & 0x1C) note("a draw with a geometry or tessellation shader, drawn without it");
    ShaderKey vk{}, fk{};
    vk.flip_y = nvn_window_origin() == 0, vk.depth_minus_one = nvn_depth_mode() == 0;
    for (int i = 0; i < st.attribute_count; i++) vk.attr_kind[i] = uint8_t(kind_of(vertex_format(st.attributes[i] & 0xFF)));
    const Shader *v = shader(p.code[0], STAGE_VERTEX, vk), *f = nullptr;
    if (!v) { note("a draw whose vertex shader is lacking"); return; }
    if (st.program->stage_mask & 2) {
        fk.vs_out_mask = v->info->out_mask;
        for (int i = 0; i < st.targets.n; i++)
            if (const NvnTexture *t = st.targets.colour[i]) fk.rt_kind[i] = uint8_t(kind_of(format_of(st.targets.has_view[i] && st.targets.views[i].setmask & 4 ? st.targets.views[i].format : t->format).format));
        if (!(f = shader(p.code[1], STAGE_FRAGMENT, fk))) { note("a draw whose fragment shader is lacking"); return; }
    }
    g_last_shader = v->name + (f ? " " + f->name : "");
    static Bound bv, bf;
    prepare(bv, *v, 0, nullptr);
    if (f) prepare(bf, *f, 1, nullptr);

    Key k{};
    k.vertex = v->text, k.fragment = f ? f->text : 0;
    Span streams[17];
    uint32_t used = 0;
    for (uint32_t i = 0; i < 32; i++) {
        if (!(v->info->attr_mask >> i & 1)) continue;
        k.attributes |= 1u << i;
        const uint32_t a = i < uint32_t(st.attribute_count) ? st.attributes[i] : 0, stream = a >> 8 & 31;
        k.attribute[i] = vertex_format(a & 0xFF), k.stream[i] = 16;
        if (!k.attribute[i]) k.attribute[i] = VK_FORMAT_R32G32B32A32_SFLOAT;
        if (i >= uint32_t(st.attribute_count) || stream >= 16 || int(stream) >= st.stream_count || !st.vertex[stream].at) { note("a vertex attribute without data"); used |= 1u << 16; continue; }
        k.stream[i] = stream, k.offset[i] = a >> 13, used |= 1u << stream;
        k.streams[stream][0] = st.streams[stream][0], k.streams[stream][1] = st.streams[stream][1];
    }
    for (uint32_t i = 0; i < 17; i++) {
        if (!(used >> i & 1)) continue;
        if (i < 16) streams[i] = memory_of(st.vertex[i].at, st.vertex[i].size, false);
        if (!streams[i].buffer) streams[i] = {g_zeros.buffer, 0, g_zeros.host, 0, g_zeros.size};
    }
    // Indices. The card has neither four-cornered primitives nor, always, indices of one byte: those lists are made here.
    Span indices;
    uint32_t count = d.count, first = d.first;
    VkIndexType type = d.type == 2 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    const bool corners = d.mode == 7;
    if (corners || (d.indexed && d.type == 0)) {
        uint64_t run = 0;
        const uint64_t real = d.indexed ? memory_real(d.indices + (uint64_t(d.first) << d.type), &run) : 1;
        if (d.indexed && (!real || std::min(run, memory_after(real)) < uint64_t(count) << d.type)) { note("indices without memory"); return; }
        if (d.indexed) processor_reads();
        const auto at = [&](uint32_t i) -> uint32_t {
            if (!d.indexed) return i;
            const auto *p8 = reinterpret_cast<const uint8_t *>(real);
            uint32_t w = 0;
            std::memcpy(&w, p8 + (uint64_t(i) << d.type), size_t(1) << d.type);
            return w;
        };
        const uint32_t made = corners ? count / 4 * 6 : count;
        if (!made) return;
        indices = transient(uint64_t(made) * 4);
        if (!indices.host) return;
        auto *to = reinterpret_cast<uint32_t *>(indices.host);
        constexpr uint32_t order[6] = {0, 1, 2, 0, 2, 3};
        for (uint32_t i = 0; i < made; i++) to[i] = corners ? at(i / 6 * 4 + order[i % 6]) : at(i);
        if (!corners && st.restart) for (uint32_t i = 0; i < made; i++) if (to[i] == 0xFF) to[i] = ~0u;
        type = VK_INDEX_TYPE_UINT32, count = made, first = 0;
    } else if (d.indexed) {
        indices = memory_of(d.indices + (uint64_t(d.first) << d.type), uint64_t(count) << d.type, false), first = 0;
        if (!indices.buffer) return;
        if (indices.offset % (d.type == 2 ? 4 : 2)) { note("indices at an odd address"); return; }
    }
    std::vector<std::shared_ptr<Seen>> seen;
    if (g_looking) look(seen, {}, {});
    if (!enter_pass()) { note("a draw without a target"); return; }
    constexpr VkPrimitiveTopology topologies[10] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
                                                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN};
    const VkPrimitiveTopology topology = topologies[d.mode];
    k.topology = d.mode == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : d.mode <= 3 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;  // (the class; the rest is dynamic)
    k.lines = st.polygon[2] == 1;
    std::copy_n(g_pass.colour, 8, k.colour);
    k.depth = g_pass.depth, k.stencil = g_pass.stencil, k.count = g_pass.n;
    for (uint32_t i = 0; i < g_pass.n; i++) {
        if (!f || !(f->info->out_mask >> (4 * i) & 15) || !g_pass.colour[i]) continue;  // (a target that the shader does not write to stays as it is)
        k.mask |= st.mask & 15u << (4 * i);
        if (!(st.colour[0] >> i & 1) || !(features(g_pass.colour[i]) & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) continue;
        k.blended |= 1u << i;
        std::copy_n(st.blend[i], 8, k.blend[i]);
        k.blend[i][0] = k.blend[i][7] = 0;
    }
    if (st.colour[1] && st.colour[1] != 3 && st.colour[1] != 0xC) note("logic operation " + std::to_string(st.colour[1]));
    if (st.colour[2] && st.colour[2] != 8) note("alpha test " + std::to_string(st.colour[2]));
    Traced *const follow = f ? traced_of(*f, STAGE_FRAGMENT) : nullptr;
    const VkPipeline pipe = follow ? traced_pipeline(*follow, k, v->module, follow->module) : pipeline(k, v->module, f ? f->module : VkShaderModule{});
    if (!pipe) return;
    vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    bind(bv, *v, 0, VK_PIPELINE_BIND_POINT_GRAPHICS);
    if (f) bind(bf, *f, 1, VK_PIPELINE_BIND_POINT_GRAPHICS);
    vkCmdBindDescriptorSets(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 3, 1, &g_pools, 0, nullptr);
    for (uint32_t i = 0; i < 17; i++)
        if (used >> i & 1) vkCmdBindVertexBuffers2(g_cb, i, 1, &streams[i].buffer, &streams[i].offset, &streams[i].size, nullptr);
    const float *r = st.viewport[0];
    const VkViewport port{r[0], r[1] + r[3], r[2], -r[3], std::clamp(st.depth_range[0][0], 0.f, 1.f), std::clamp(st.depth_range[0][1], 0.f, 1.f)};
    const VkRect2D cut = scissor(0);
    if (!(port.width > 0) || !cut.extent.width || !cut.extent.height) return;
    vkCmdSetViewport(g_cb, 0, 1, &port);
    vkCmdSetScissor(g_cb, 0, 1, &cut);
    vkCmdSetPrimitiveTopology(g_cb, topology);
    vkCmdSetPrimitiveRestartEnable(g_cb, st.restart && d.indexed && (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN || topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP));
    vkCmdSetCullMode(g_cb, VkCullModeFlags(st.polygon[0] & 3));  // (1 the front, 2 the back)
    vkCmdSetFrontFace(g_cb, (st.polygon[1] == 1) != vk.flip_y ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    vkCmdSetDepthTestEnable(g_cb, st.depth[0] && k.depth);
    vkCmdSetDepthWriteEnable(g_cb, st.depth[0] && st.depth[1] && k.depth);
    vkCmdSetDepthCompareOp(g_cb, compare_op(st.depth[2]));
    vkCmdSetStencilTestEnable(g_cb, st.depth[3] && k.stencil);
    for (int i = 0; i < 2; i++) {
        const VkStencilFaceFlags face = i ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
        const auto nibble = [&](int n) { return uint32_t(st.depth[5 + n / 2] >> (n % 2 * 4) & 15); };
        vkCmdSetStencilOp(g_cb, face, stencil_op(nibble(3 * i)), stencil_op(nibble(3 * i + 2)), stencil_op(nibble(3 * i + 1)), compare_op(i ? st.depth[4] >> 4 : st.depth[4] & 15));
        vkCmdSetStencilReference(g_cb, face, st.reference[i]);
        vkCmdSetStencilWriteMask(g_cb, face, st.stencil_mask[i]);
        vkCmdSetStencilCompareMask(g_cb, face, st.stencil_values[i]);
    }
    vkCmdSetDepthBiasEnable(g_cb, (st.polygon[3] & 4) != 0);
    vkCmdSetDepthBias(g_cb, st.offset[1], st.offset[2], st.offset[0]);
    vkCmdSetBlendConstants(g_cb, st.blend_colour);
    if (indices.buffer) {
        vkCmdBindIndexBuffer(g_cb, indices.buffer, indices.offset, type);
        vkCmdDrawIndexed(g_cb, count, d.instances, first, d.indexed ? d.base : int32_t(d.first), d.base_instance);
    } else {
        vkCmdDraw(g_cb, count, d.instances, first, d.base_instance);
    }
    g_draws++;
    if (g_story) story_draw(g_last_shader, count, d.instances);
    if (!seen.empty()) {
        char b[160];
        const uint8_t *z = k.blend[0];
        std::snprintf(b, sizeof b, "shader %s, blend %s %u %u %u %u %u %u, channels %x", f ? f->name.c_str() : "none", k.blended & 1 ? "on" : "off", z[1], z[2], z[3], z[4], z[5], z[6], k.mask & 15);
        look(seen, b, used_textures());
    }
}

void dispatch(uint32_t x, uint32_t y, uint32_t z) {
    if (!x || !y || !z) return;
    if (!st.program || !st.program->backend || !(st.program->stage_mask & 0x20)) { note("a computation without a program"); return; }
    const Shader *s = shader(static_cast<const Program *>(st.program->backend)->code[5], STAGE_COMPUTE, {});
    if (!s) { note("a computation whose shader is lacking"); return; }
    uint32_t local[3];
    std::memcpy(local, st.program->stages[5].control + 0x748, 12);
    for (uint32_t &n : local) if (!n || n > 1024) note("a group size of " + std::to_string(n)), n = 1;
    g_last_shader = s->name;
    Key k{};
    k.vertex = s->text, k.topology = kComputation;
    std::memcpy(k.offset, local, 12);
    Watched *const watch = watched_of(*s);
    Traced *const follow = watch ? &watch->t : traced_of(*s, STAGE_COMPUTE);
    const VkPipeline p = follow ? traced_pipeline(*follow, k, follow->module, {}) : pipeline(k, s->module, {});
    if (!p) return;
    static Bound b;
    const uint32_t groups[3] = {x, y, z};
    prepare(b, *s, 5, groups);
    if (watch) watch_begins(*watch);
    barrier();
    vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    bind(b, *s, 0, VK_PIPELINE_BIND_POINT_COMPUTE);
    vkCmdBindDescriptorSets(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_layout, 3, 1, &g_pools, 0, nullptr);
    vkCmdDispatch(g_cb, x, y, z);
    g_dispatches++;
    if (watch) watch_ends(*watch, *s);
    if (g_story) story_computed(x, y, z);
}

// ---- copies
struct TexRef { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; };  // (cmdbuf.c)
struct Place { Image *m; VkImageSubresourceLayers layers; VkOffset3D at; VkExtent3D size; uint64_t row, slice; bool ok; };
Place place_of(const TexRef &r) {
    Place p{};
    auto *t = reinterpret_cast<NvnTexture *>(r.tex);
    if (!t) return p;
    if (t->target == 10) { note("a copy with a buffer texture"); return p; }
    p.m = image_of(t);
    if (!p.m->image) return p;
    const Part v = part_of(t, *p.m, r.has_view ? &r.view : nullptr);
    const int32_t *g = r.region;
    const uint32_t w = std::max(p.m->width >> v.level, 1u), h = std::max(p.m->height >> v.level, 1u), d = std::max(p.m->depth >> v.level, 1u);
    const uint32_t n = uint32_t(std::max(g[5], 1));
    p.at = {g[0], g[1], 0}, p.size = {g[3] ? uint32_t(g[3]) : w, g[4] ? uint32_t(g[4]) : h, 1};
    const FormatInfo &f = *t->layout.fmt;
    p.row = st.row_stride ? st.row_stride : uint64_t((p.size.width + f.bw - 1) / f.bw) * f.bpb;
    p.slice = st.image_stride ? st.image_stride : p.row * ((p.size.height + f.bh - 1) / f.bh);
    p.layers = {p.m->aspect, v.level, 0, 1};
    if (p.m->type == VK_IMAGE_TYPE_3D) p.at.z = g[2], p.size.depth = std::min(n, d - std::min<uint32_t>(uint32_t(g[2]), d));
    else p.layers.baseArrayLayer = v.layer + uint32_t(g[2]), p.layers.layerCount = std::min(n, p.m->layers - std::min(p.layers.baseArrayLayer, p.m->layers));
    if (g[0] < 0 || g[1] < 0 || g[2] < 0 || uint32_t(g[0]) >= w || uint32_t(g[1]) >= h) { note("a copy outside of its texture"); return p; }
    p.size.width = std::min(p.size.width, w - uint32_t(g[0])), p.size.height = std::min(p.size.height, h - uint32_t(g[1]));
    p.ok = p.size.depth && p.layers.layerCount;
    return p;
}

void copy_with_buffer(uint64_t at, const TexRef &ref, bool to_texture) {
    const Place p = place_of(ref);
    if (!p.ok) return;
    const auto *t = reinterpret_cast<const NvnTexture *>(ref.tex);
    const FormatInfo &f = *t->layout.fmt;
    if (p.m->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) || (p.m->aspect & VK_IMAGE_ASPECT_DEPTH_BIT && t->format == 0x33)) { note("a copy of depth and stencil together"); return; }
    if (f.bpb == 3 || p.row % f.bpb || p.slice % p.row) { note("a copy with rows that Vulkan cannot take: " + std::to_string(p.row) + ", " + std::to_string(p.slice)); return; }
    const uint32_t n = p.size.depth * p.layers.layerCount, rows = (p.size.height + f.bh - 1) / f.bh;
    const Span s = memory_of(at, p.slice * (n - 1) + p.row * (rows - 1) + uint64_t((p.size.width + f.bw - 1) / f.bw) * f.bpb, !to_texture);
    if (!s.buffer) return;
    if (s.offset % std::max<uint32_t>(f.bpb, 4)) { note("a copy at an odd address"); return; }
    barrier();
    const VkBufferImageCopy c{s.offset, uint32_t(p.row / f.bpb * f.bw), uint32_t(p.slice / p.row * f.bh), p.layers, p.at, p.size};
    if (to_texture) vkCmdCopyBufferToImage(g_cb, s.buffer, p.m->image, kLayout, 1, &c), drawn(*p.m);
    else vkCmdCopyImageToBuffer(g_cb, p.m->image, kLayout, s.buffer, 1, &c);
}

void copy_texture(const TexRef &from, const TexRef &to, uint64_t flags) {
    const Place a = place_of(from), b = place_of(to);
    if (!a.ok || !b.ok) return;
    drawn(*b.m);
    barrier();
    const uint32_t n = std::min(a.size.depth * a.layers.layerCount, b.size.depth * b.layers.layerCount);
    const bool same = a.size.width == b.size.width && a.size.height == b.size.height;
    const auto *ta = reinterpret_cast<const NvnTexture *>(from.tex), *tb = reinterpret_cast<const NvnTexture *>(to.tex);
    if (!(flags & 8) && a.m->aspect == b.m->aspect && (a.m->format == b.m->format || (same && same_size(a.m->format, b.m->format)))) {
        if (same) {
            VkImageCopy c{a.layers, a.at, b.layers, b.at, a.size};
            if (a.m->type != VK_IMAGE_TYPE_3D && b.m->type != VK_IMAGE_TYPE_3D) c.srcSubresource.layerCount = c.dstSubresource.layerCount = n;
            else c.extent.depth = n;
            vkCmdCopyImage(g_cb, a.m->image, kLayout, b.m->image, kLayout, 1, &c);
            return;
        }
    }
    const FormatInfo &fa = *ta->layout.fmt, &fb = *tb->layout.fmt;
    if (a.m->aspect != b.m->aspect || fa.kind == FMT_COMPRESSED || fb.kind == FMT_COMPRESSED) {  // the same bytes under another format, by way of a buffer
        const uint32_t w = (a.size.width + fa.bw - 1) / fa.bw, h = (a.size.height + fa.bh - 1) / fa.bh;
        if (fa.bpb != fb.bpb || w != (b.size.width + fb.bw - 1) / fb.bw || h != (b.size.height + fb.bh - 1) / fb.bh || n != 1 || std::popcount(a.m->aspect) > 1 || std::popcount(b.m->aspect) > 1) {
            // Depth goes over alone, if both keep it as a float. (Vulkan has no direct copy between two formats with depth.)
            const auto is_float = [](VkFormat f) { return f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; };
            if (same && n == 1 && is_float(a.m->format) && is_float(b.m->format)) {
                const Span s = transient(uint64_t(a.size.width) * a.size.height * 4);
                VkBufferImageCopy c{s.offset, 0, 0, a.layers, a.at, a.size};
                c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                vkCmdCopyImageToBuffer(g_cb, a.m->image, kLayout, s.buffer, 1, &c);
                barrier();
                c.imageSubresource = b.layers, c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, c.imageOffset = b.at;
                vkCmdCopyBufferToImage(g_cb, s.buffer, b.m->image, kLayout, 1, &c);
                return;
            }
            note("a copy from format " + hex(ta->format) + " to " + hex(tb->format));
            return;
        }
        const Span s = transient(uint64_t(w) * h * fa.bpb);
        VkBufferImageCopy c{s.offset, 0, 0, a.layers, a.at, a.size};
        vkCmdCopyImageToBuffer(g_cb, a.m->image, kLayout, s.buffer, 1, &c);
        barrier();
        c.imageSubresource = b.layers, c.imageOffset = b.at, c.imageExtent = b.size;
        vkCmdCopyBufferToImage(g_cb, s.buffer, b.m->image, kLayout, 1, &c);
        return;
    }
    if (!(features(a.m->format) & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !(features(b.m->format) & VK_FORMAT_FEATURE_BLIT_DST_BIT) ||
        (a.m->aspect != VK_IMAGE_ASPECT_COLOR_BIT && a.m->format != b.m->format) || kind_of(a.m->format) != kind_of(b.m->format)) {
        note("a copy with a change of size or format from " + hex(ta->format) + " to " + hex(tb->format));
        return;
    }
    VkImageBlit c{a.layers, {a.at, {a.at.x + int32_t(a.size.width), a.at.y + int32_t(a.size.height), a.at.z + 1}}, b.layers, {b.at, {b.at.x + int32_t(b.size.width), b.at.y + int32_t(b.size.height), b.at.z + 1}}};
    c.srcSubresource.layerCount = c.dstSubresource.layerCount = std::min(a.layers.layerCount, b.layers.layerCount);
    if (flags & 8) std::swap(c.srcOffsets[0].y, c.srcOffsets[1].y);
    const bool smooth = flags & 1 && a.m->aspect == VK_IMAGE_ASPECT_COLOR_BIT && !kind_of(a.m->format) && features(a.m->format) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    vkCmdBlitImage(g_cb, a.m->image, kLayout, b.m->image, kLayout, 1, &c, smooth ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}

void copy_memory(uint64_t to, uint64_t from, uint64_t n) {
    while (n) {
        const Span a = find(from, n), b = find(to, n);
        if (!a.buffer || !b.buffer) {  // (one of them is out of the card's reach: the processor copies the rest)
            flush();
            memory_copy(to, from, n);
            return;
        }
        const uint64_t part = std::min(a.size, b.size);
        barrier();
        if (a.buffer != b.buffer || a.offset + part <= b.offset || b.offset + part <= a.offset) {
            const VkBufferCopy c{a.offset, b.offset, part};
            vkCmdCopyBuffer(g_cb, a.buffer, b.buffer, 1, &c);
        } else {
            flush(), std::memmove(b.host, a.host, part);
        }
        g_wrote = true;
        from += part, to += part, n -= part;
    }
}

void story_copied(const TexRef &from, const TexRef &to) {
    g_story_makers.clear();
    story_step("copy from " + story_name(reinterpret_cast<NvnTexture *>(from.tex)));
    story_result("  to", reinterpret_cast<NvnTexture *>(to.tex), to.has_view ? &to.view : nullptr);
}

void targets(const CmdRec *r) {
    const struct { uint64_t tex[8]; NvnTextureView views[8]; uint8_t has_view[8]; uint64_t depth; NvnTextureView dview; uint8_t has_dview; } &x = *reinterpret_cast<decltype(&x)>(r->extra);
    Targets t;
    std::memset(static_cast<void *>(&t), 0, sizeof t);
    t.n = int(std::min<uint64_t>(r->x[0], 8));
    for (int i = 0; i < t.n; i++) {
        t.colour[i] = reinterpret_cast<NvnTexture *>(x.tex[i]);
        if ((t.has_view[i] = x.has_view[i])) t.views[i] = x.views[i];
    }
    t.depth = reinterpret_cast<NvnTexture *>(x.depth);
    if ((t.has_depth_view = x.has_dview)) t.depth_view = x.dview;
    if (!std::memcmp(&t, &st.targets, sizeof t)) return;
    st.targets = t;
    if (g_in_pass) outside();
}

template <typename T, size_t N> void set_some(T (&to)[N], uint64_t first, uint64_t n, const void *from) {
    for (uint64_t i = 0; i < n && first + i < N; i++) std::memcpy(&to[first + i], static_cast<const uint8_t *>(from) + i * sizeof(T), sizeof(T));
}

// ---- the window: each picture is copied into it, as large as it fits. The pace is kept elsewhere (nvn.cpp).
VkSurfaceKHR g_surface;
struct Chain { VkSwapchainKHR own = {}; VkExtent2D size = {}; VkFormat format = {}; std::vector<VkImage> images; } g_chain;
VkFence g_next;  // the next image of the chain is free
uint64_t g_shown, g_not_shown;

bool chain_for(VkFormat f) {
    VkSurfaceCapabilitiesKHR c;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_card, g_surface, &c) != VK_SUCCESS) return false;
    if (c.currentExtent.width == UINT32_MAX) c.currentExtent = {1280, 720};
    if (!c.currentExtent.width || !c.currentExtent.height) return false;  // (minimised)
    // Bytes are to arrive as they are: a picture in sRGB needs a window in sRGB, any other one without
    const bool srgb = f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_card, g_surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_card, g_surface, &n, formats.data());
    const VkFormat right[2] = {srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM};
    const auto it = std::find_if(formats.begin(), formats.end(), [&](const VkSurfaceFormatKHR &s) { return s.format == right[0] || s.format == right[1]; });
    if (it == formats.end()) { note("a window that does not take this kind of picture"); return false; }
    if (g_chain.own && g_chain.format == it->format && g_chain.size.width == c.currentExtent.width && g_chain.size.height == c.currentExtent.height) return true;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_card, g_surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_card, g_surface, &n, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    for (const VkPresentModeKHR m : modes) if (m == VK_PRESENT_MODE_MAILBOX_KHR || (m == VK_PRESENT_MODE_IMMEDIATE_KHR && mode != VK_PRESENT_MODE_MAILBOX_KHR)) mode = m;
    VkSwapchainCreateInfoKHR i{};
    i.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, i.surface = g_surface, i.minImageCount = std::max(c.minImageCount + 1, 3u);
    if (c.maxImageCount) i.minImageCount = std::min(i.minImageCount, c.maxImageCount);
    i.imageFormat = it->format, i.imageColorSpace = it->colorSpace, i.imageExtent = c.currentExtent, i.imageArrayLayers = 1, i.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    i.preTransform = c.currentTransform, i.presentMode = mode, i.clipped = VK_TRUE, i.oldSwapchain = g_chain.own;
    i.compositeAlpha = c.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    vkDeviceWaitIdle(g_device);
    Chain now;
    const VkResult r = vkCreateSwapchainKHR(g_device, &i, nullptr, &now.own);
    if (g_chain.own) vkDestroySwapchainKHR(g_device, g_chain.own, nullptr);
    g_chain = {};
    if (r != VK_SUCCESS) { note("a window that could not be drawn into"); return false; }
    vkGetSwapchainImagesKHR(g_device, now.own, &n, nullptr);
    now.images.resize(n), now.size = c.currentExtent, now.format = it->format;
    vkGetSwapchainImagesKHR(g_device, now.own, &n, now.images.data());
    g_chain = std::move(now);
    LOG("[window] %u x %u, %u images, mode %d\n", g_chain.size.width, g_chain.size.height, n, int(mode));
    return true;
}

VkBool32 VKAPI_PTR complaint(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT *d, void *) {
    static int shown;
    if (shown++ < 40) LOG("[vulkan] validation: %.600s\n", d->pMessage);
    return VK_FALSE;
}

bool start() {
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "nx-runtime", 1, nullptr, 0, VK_API_VERSION_1_3};
    const char *layer = "VK_LAYER_KHRONOS_validation", *debug = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, nullptr, 0,
                                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, complaint, nullptr};
    const uint32_t check = g_options.validate;
    std::vector<const char *> parts;
    if (g_options.window) parts = window_extensions();
    if (check) parts.push_back(debug);
    const VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, check ? &mi : nullptr, 0, &app, check, &layer, uint32_t(parts.size()), parts.data()};
    if (const VkResult r = vkCreateInstance(&ii, nullptr, &g_instance); r != VK_SUCCESS) { LOG("[vulkan] not available (%d): nothing is drawn\n", r); return false; }
    if (check)
        if (auto f = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(g_instance, "vkCreateDebugUtilsMessengerEXT"))) {
            VkDebugUtilsMessengerEXT m;
            f(g_instance, &mi, nullptr, &m);
        }
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_instance, &n, nullptr);
    std::vector<VkPhysicalDevice> cards(n);
    vkEnumeratePhysicalDevices(g_instance, &n, cards.data());
    int best = 0;
    for (const VkPhysicalDevice c : cards) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(c, &p);
        const int worth = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 1 : 2;
        LOG("[vulkan] device: %s, Vulkan %u.%u\n", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion));
        if (p.apiVersion >= VK_API_VERSION_1_3 && worth > best) best = worth, g_card = c, g_about = p;
    }
    if (!best) { LOG("[vulkan] no device with Vulkan 1.3: nothing is drawn\n"); return false; }
    if (best == 1 && !g_options.software) {
        LOG("[vulkan] only a driver that runs on the processor, no graphics card (was the container made with --device /dev/dri?): nothing is drawn\n");
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(g_card, &g_memory_kinds);
    vkEnumerateDeviceExtensionProperties(g_card, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> have(n);
    vkEnumerateDeviceExtensionProperties(g_card, nullptr, &n, have.data());
    std::vector<const char *> want;
    const auto use = [&](const char *name) {
        for (const auto &e : have)
            if (!std::strcmp(e.extensionName, name)) { want.push_back(name); return true; }
        return false;
    };
    if (!use(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME)) { LOG("[vulkan] the driver lacks %s: nothing is drawn\n", VK_EXT_ROBUSTNESS_2_EXTENSION_NAME); return false; }
    g_import = g_options.import && use(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    g_border = use(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    if (g_options.window && use(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) g_surface = reinterpret_cast<VkSurfaceKHR>(window_surface(g_instance));
    const bool divisor = use(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);

    VkPhysicalDeviceRobustness2FeaturesEXT robust{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, nullptr, 0, 0, 0};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT di{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, &robust, 0, 0};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT bo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, divisor ? static_cast<void *>(&di) : &robust, 0, 0};
    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, f13.pNext = g_border ? static_cast<void *>(&bo) : bo.pNext;
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, f12.pNext = &f13;
    VkPhysicalDeviceVulkan11Features f11{};
    f11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, f11.pNext = &f12;
    VkPhysicalDeviceFeatures2 f{};
    f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, f.pNext = &f11;
    vkGetPhysicalDeviceFeatures2(g_card, &f);
    const struct { VkBool32 has; const char *name; } needs[] = {
        {robust.nullDescriptor, "nullDescriptor"}, {f13.dynamicRendering, "dynamicRendering"}, {f13.synchronization2, "synchronization2"}, {f12.bufferDeviceAddress, "bufferDeviceAddress"},
        {f12.runtimeDescriptorArray, "runtimeDescriptorArray"}, {f12.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound"},
        {f12.descriptorBindingSampledImageUpdateAfterBind, "descriptorBindingSampledImageUpdateAfterBind"}, {f12.descriptorBindingStorageImageUpdateAfterBind, "descriptorBindingStorageImageUpdateAfterBind"},
        {f12.descriptorBindingUniformTexelBufferUpdateAfterBind, "descriptorBindingUniformTexelBufferUpdateAfterBind"},
        {f12.descriptorBindingStorageTexelBufferUpdateAfterBind, "descriptorBindingStorageTexelBufferUpdateAfterBind"},
        {f12.shaderSampledImageArrayNonUniformIndexing, "shaderSampledImageArrayNonUniformIndexing"}, {f.features.shaderInt64, "shaderInt64"}, {f.features.robustBufferAccess, "robustBufferAccess"},
        {f.features.shaderStorageImageReadWithoutFormat, "shaderStorageImageReadWithoutFormat"}, {f.features.shaderStorageImageWriteWithoutFormat, "shaderStorageImageWriteWithoutFormat"}};
    for (const auto &x : needs)
        if (!x.has) { LOG("[vulkan] the card lacks %s: nothing is drawn\n", x.name); return false; }
    robust.robustBufferAccess2 = robust.robustImageAccess2 = 0;
    g_story_counts = f.features.pipelineStatisticsQuery && f.features.occlusionQueryPrecise;
    g_minmax = f12.samplerFilterMinmax, g_border = g_border && bo.customBorderColors && bo.customBorderColorWithoutFormat;
    vkGetPhysicalDeviceQueueFamilyProperties(g_card, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(g_card, &n, families.data());
    uint32_t family = 0;
    while (family < n && (families[family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) family++;
    if (family == n) { LOG("[vulkan] the card has no queue for graphics: nothing is drawn\n"); return false; }
    if (VkBool32 shows = 0; g_surface && (vkGetPhysicalDeviceSurfaceSupportKHR(g_card, family, g_surface, &shows) != VK_SUCCESS || !shows)) g_surface = {};
    if (g_options.window && !g_surface) LOG("[window] the card cannot draw into it: it stays empty\n");
    const float one = 1;
    const VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &one};
    const VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f, 0, 1, &qi, 0, nullptr, uint32_t(want.size()), want.data(), nullptr};
    g_on = true;
    if (!VK(vkCreateDevice(g_card, &ci, nullptr, &g_device))) return false;
    vkGetDeviceQueue(g_device, family, 0, &g_queue);
    const VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, family};
    VK(vkCreateCommandPool(g_device, &pi, nullptr, &g_pool));
    const VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, g_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VK(vkAllocateCommandBuffers(g_device, &ai, &g_cb));
    const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VK(vkCreateFence(g_device, &fi, nullptr, &g_fence));
    const VkPipelineCacheCreateInfo cc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, 0, nullptr};
    VK(vkCreatePipelineCache(g_device, &cc, nullptr, &g_cache));
    if (g_import) {
        g_host_pointer = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(vkGetDeviceProcAddr(g_device, "vkGetMemoryHostPointerPropertiesEXT"));
        g_import = g_host_pointer != nullptr;
    }
    if (!g_on || !make(g_zeros, 0x10000, nullptr) || !make(g_missed, 0x1000, nullptr) || !make_layouts()) { g_on = false; return false; }
    std::memset(g_zeros.host, 0, g_zeros.size), std::memset(g_missed.host, 0, g_missed.size);
    if (std::system("glslangValidator --version > /dev/null 2>&1")) { LOG("[vulkan] glslangValidator is not installed, which the shaders need: nothing is drawn\n"); g_on = false; return false; }
    mkdir(g_options.folder.c_str(), 0755);
    LOG("[vulkan] draws with %s; the program's memory is %s\n", g_about.deviceName, g_import ? "used in place" : "copied for each use");
    start_ahead();
    reset_state();
    return true;
}
}  // namespace

void vulkan_options(const VulkanOptions &o) { g_options = o; }

bool vulkan_on() {
    static std::once_flag once;
    std::call_once(once, [] { if (g_options.draw) start(); });
    return g_on;
}

void vulkan_memory(uint64_t at, uint64_t size) {
    if (!vulkan_on() || !g_import) return;
    std::lock_guard l(g_lock);
    const uint64_t start = at & ~0xFFFull, whole = (at + size + 0xFFF & ~0xFFFull) - start;
    Buffer b;
    const auto it = g_guest.find(start);
    if (it != g_guest.end()) {
        if (it->second.size >= whole) return;
        drop(it->second), g_guest.erase(it), g_guest_changes++;
    }
    if (memory_after(start) >= whole && make(b, whole, reinterpret_cast<void *>(start))) g_guest[start] = b, g_guest_changes++;
    else note("a memory pool that the card cannot use in place");
}
void vulkan_memory_gone(uint64_t at) {
    if (!g_on) return;
    std::lock_guard l(g_lock);
    const auto it = g_guest.find(at & ~0xFFFull);
    if (it == g_guest.end()) return;
    drop(it->second), g_guest.erase(it), g_guest_changes++;
}

void vulkan_program(NvnProgram *p) {
    if (!vulkan_on()) return;
    std::lock_guard l(g_lock);
    auto *own = new Program;  // (an earlier one stays: a program that is set once is the rule)
    for (int i = 0; i < 6; i++) {
        const NvnShaderStage &s = p->stages[i];
        if (!(p->stage_mask >> i & 1) || !s.code_addr) continue;
        uint64_t limit = 0x40000;
        if (s.const_size && s.const_offset > 0x80 && s.const_offset < limit) limit = s.const_offset;
        const auto [start, size] = shader_extent(reinterpret_cast<const uint8_t *>(s.code_addr), std::min(limit, memory_after(s.code_addr)), i);
        if (!size) continue;
        const auto *code = reinterpret_cast<const uint8_t *>(s.code_addr) + start;
        own->code[i].hash = shader_hash(code, size, i);
        own->code[i].words.assign(code, code + size);
        const auto *constants = reinterpret_cast<const uint8_t *>(s.code_addr + s.const_offset);
        own->code[i].constants.assign(constants, constants + shader_constants(s.code_addr, s.const_offset, s.const_size));
        own->code[i].words.resize(size + 64);  // (the translator reads whole bundles)
    }
    p->backend = own;
}

void vulkan_texture_gone(NvnTexture *t) {
    if (!t->backend) return;
    std::lock_guard l(g_lock);
    auto *m = static_cast<Image *>(t->backend);
    t->backend = nullptr;
    for (auto &c : st.targets.colour) if (c == t) c = nullptr;
    if (st.targets.depth == t) st.targets.depth = nullptr;
    if (g_on) {
        const auto it = g_places.find(t->debug_id + 1);
        if (it != g_places.end()) {
            for (const uint32_t id : it->second) if (g_held[id].texture == it->first) empty_place(id);
            g_places.erase(it);
        }
    }
    if (!--m->users) destroy(m);
}

void vulkan_begin() { g_lock.lock(), g_run_since = plat_now_ns(); }
void vulkan_end() { flush(); g_run_ns += plat_now_ns() - g_run_since; g_lock.unlock(); }
void vulkan_later(std::function<void()> f) { g_later.push_back(std::move(f)); }

namespace {
bool command(const CmdRec *r) {
    const uint64_t *x = r->x;
    const uint8_t *e = r->extra;
    switch (r->op) {
    case CMD_BIND_PROGRAM: st.program = reinterpret_cast<NvnProgram *>(x[0]); break;
    case CMD_BIND_BLEND: std::memcpy(st.blend[e[0] & 7], e, 8); break;
    case CMD_BIND_CHANNEL_MASK: std::memcpy(&st.mask, e, 4); break;
    case CMD_BIND_COLOR: std::memcpy(st.colour, e, 4); break;
    case CMD_BIND_DEPTH_STENCIL: std::memcpy(st.depth, e, 8); break;
    case CMD_BIND_MULTISAMPLE: std::memcpy(st.samples, e, sizeof st.samples); break;
    case CMD_BIND_POLYGON: std::memcpy(st.polygon, e, 4); break;
    case CMD_BIND_VERTEX_ATTRIB: st.attribute_count = int(std::min<uint64_t>(x[0], 16)), set_some(st.attributes, 0, x[0], e); break;
    case CMD_BIND_VERTEX_STREAM: st.stream_count = int(std::min<uint64_t>(x[0], 16)), set_some(st.streams, 0, x[0], e); break;
    case CMD_BIND_VERTEX_BUFFERS: set_some(st.vertex, x[0], x[1], e); break;
    case CMD_BIND_UNIFORM_BUFFERS: if (x[0] < 6) set_some(st.uniform[x[0]], x[1], x[2], e); break;
    case CMD_BIND_STORAGE_BUFFERS: if (x[0] < 6) set_some(st.storage[x[0]], x[1], x[2], e); break;
    case CMD_BIND_TEXTURES:
        if (x[0] >= 6) break;
        if (x[6] == 1) set_some(st.separate[x[0]], x[1], x[2], e);
        else if (x[6] == 2) set_some(st.samplers[x[0]], x[1], x[2], e);
        else set_some(st.texture[x[0]], x[1], x[2], e);
        break;
    case CMD_BIND_IMAGES: if (x[0] < 6) set_some(st.image[x[0]], x[1], x[2], e); break;
    case CMD_SET_TEXTURE_POOL: st.textures = reinterpret_cast<NvnDescPool *>(x[0]); break;
    case CMD_SET_SAMPLER_POOL: st.sampler_pool = reinterpret_cast<NvnDescPool *>(x[0]); break;
    case CMD_SET_RENDER_TARGETS: targets(r); break;
    case CMD_SET_VIEWPORTS: set_some(st.viewport, x[0], x[1], e); break;
    case CMD_SET_SCISSORS: set_some(st.scissor, x[0], x[1], e); break;
    case CMD_SET_DEPTH_RANGES: set_some(st.depth_range, x[0], x[1], e); break;
    case CMD_SET_BLEND_COLOR: std::memcpy(st.blend_colour, e, 16); break;
    case CMD_SET_STENCIL:
        for (int i = 0; i < 2; i++)
            if (x[0] >> i & 1) (x[6] == 0 ? st.reference : x[6] == 1 ? st.stencil_mask : st.stencil_values)[i] = uint32_t(x[1]);
        break;
    case CMD_SET_POLYGON_OFFSET: std::memcpy(st.offset, r->f, sizeof st.offset); break;
    case CMD_SET_PRIMITIVE_RESTART: st.restart = x[0] != 0; break;
    case CMD_SET_COPY_STRIDES: st.row_stride = x[0], st.image_stride = x[1]; break;
    case CMD_CLEAR_COLOR: {  // (target, colour, mask); x[5]: floats, signed or unsigned numbers
        if ((x[2] & 15) != 15) note("a clear of some channels only: all are cleared");
        VkClearValue v;
        std::memcpy(&v.color, e, 16);
        clear(uint32_t(x[0]), VK_IMAGE_ASPECT_COLOR_BIT, v);
        break;
    }
    case CMD_CLEAR_DEPTH_STENCIL: {  // (depth value; whether, stencil value, mask)
        VkClearValue v;
        v.depthStencil = {std::clamp(r->f[0], 0.f, 1.f), uint32_t(x[1])};
        clear(0, (x[0] & 0xFF ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (x[2] & 0xFF ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u), v);
        break;
    }
    case CMD_CLEAR_TEXTURE: {
        const struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } &c = *reinterpret_cast<decltype(&c)>(e);
        image_of(reinterpret_cast<NvnTexture *>(c.tex));  // (it may have to begin anew: before the state is changed for a moment)
        const Targets before = st.targets;
        int32_t cut[4];
        std::memcpy(cut, st.scissor[0], 16);
        outside();
        std::memset(static_cast<void *>(&st.targets), 0, sizeof st.targets);
        st.targets.n = 1, st.targets.colour[0] = reinterpret_cast<NvnTexture *>(c.tex), st.targets.views[0] = c.view, st.targets.has_view[0] = c.has_view;
        const bool all = c.region[3] <= 0 || c.region[4] <= 0;
        const int32_t area[4] = {all ? 0 : c.region[0], all ? 0 : c.region[1], all ? 16384 : c.region[3], all ? 16384 : c.region[4]};
        std::memcpy(st.scissor[0], area, 16);
        VkClearValue v;
        std::memcpy(&v.color, c.color, 16);
        clear(0, VK_IMAGE_ASPECT_COLOR_BIT, v);
        outside();
        st.targets = before, std::memcpy(st.scissor[0], cut, 16);
        break;
    }
    case CMD_CLEAR_BUFFER: {  // (buffer, bytes, value)
        const Span s = memory_of(x[0], x[1] & ~3ull, true);
        if (s.buffer) barrier(), vkCmdFillBuffer(g_cb, s.buffer, s.offset & ~3ull, s.size & ~3ull, uint32_t(x[2]));
        break;
    }
    case CMD_UPDATE_UNIFORM_BUFFER: {  // (buffer, size, offset, bytes, data)
        const Span to = memory_of(x[0] + x[2], x[3], true), from = transient_copy(e, x[3]);
        if (!to.buffer || !from.buffer) break;
        const VkBufferCopy c{from.offset, to.offset, to.size};
        barrier(), vkCmdCopyBuffer(g_cb, from.buffer, to.buffer, 1, &c);
        break;
    }
    case CMD_COPY_BUFFER_TO_BUFFER: begin(), copy_memory(x[1], x[0], x[2]); break;
    case CMD_COPY_BUFFER_TO_TEXTURE: copy_with_buffer(x[0], *reinterpret_cast<const TexRef *>(e), true); break;
    case CMD_COPY_TEXTURE_TO_BUFFER: copy_with_buffer(x[3], *reinterpret_cast<const TexRef *>(e), false); break;
    case CMD_COPY_TEXTURE_TO_TEXTURE:
        copy_texture(reinterpret_cast<const TexRef *>(e)[0], reinterpret_cast<const TexRef *>(e)[1], x[6]);
        if (g_story) story_copied(reinterpret_cast<const TexRef *>(e)[0], reinterpret_cast<const TexRef *>(e)[1]);
        break;
    case CMD_DOWNSAMPLE: copy_texture(reinterpret_cast<const TexRef *>(e)[0], reinterpret_cast<const TexRef *>(e)[1], 1); break;
    case CMD_BARRIER: if (g_in_pass) outside(); break;  // (each pass, computation and copy waits for all before it anyway)
    case CMD_DRAW_ARRAYS: draw({uint32_t(x[0]), uint32_t(x[2]), uint32_t(x[1]), uint32_t(x[4]), uint32_t(x[3]), false, 0, 0, 0}); break;
    case CMD_DRAW_ELEMENTS: draw({uint32_t(x[0]), uint32_t(x[2]), 0, uint32_t(x[6]), uint32_t(x[5]), true, uint32_t(x[1]), x[3], int32_t(x[4])}); break;
    case CMD_DRAW_ARRAYS_INDIRECT: case CMD_DRAW_ELEMENTS_INDIRECT: case CMD_DISPATCH_INDIRECT: {  // (the numbers may come from the card: wait for them)
        const uint64_t at = r->op == CMD_DRAW_ARRAYS_INDIRECT ? x[1] : r->op == CMD_DRAW_ELEMENTS_INDIRECT ? x[3] : x[0];
        flush();
        if (!g_on) break;
        uint64_t run;
        uint32_t n[5] = {};
        const uint64_t real = memory_real(at, &run);
        if (!real || memory_after(real) < sizeof n) { note("numbers for a draw at an address without memory"); break; }
        memory_copy(reinterpret_cast<uint64_t>(n), at, r->op == CMD_DISPATCH_INDIRECT ? 12 : r->op == CMD_DRAW_ARRAYS_INDIRECT ? 16 : 20);
        if (r->op == CMD_DISPATCH_INDIRECT) dispatch(n[0], n[1], n[2]);
        else if (r->op == CMD_DRAW_ARRAYS_INDIRECT) draw({uint32_t(x[0]), n[0], n[2], n[1], n[3], false, 0, 0, 0});
        else draw({uint32_t(x[0]), n[0], n[2], n[1], n[4], true, uint32_t(x[1]), x[2], int32_t(n[3])});
        break;
    }
    case CMD_DISPATCH: dispatch(uint32_t(x[0]), uint32_t(x[1]), uint32_t(x[2])); break;
    default: return false;  // events, counters, calls: the caller's
    }
    return true;
}
}  // namespace

bool vulkan_command(const CmdRec *r) {
    if (!g_on) return false;
    for (;;)
        try {
            g_will_write = false;
            const bool ours = command(r);
            g_wrote |= g_will_write;
            return ours;
        } catch (const Again &) {}
}

bool vulkan_picture(NvnTexture *t, std::vector<uint8_t> &rgb) {
    if (!g_on || !t || t->target == 10) return false;
    std::lock_guard l(g_lock);
    flush(), begin();
    Image &m = *image_of(t);
    const int kind = picture_kind(m.format);
    if (!m.image || !kind) { flush(); return false; }
    const Span s = transient(uint64_t(m.width) * m.height * 4);
    if (!s.host) return false;
    barrier();
    const VkBufferImageCopy c{s.offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {m.width, m.height, 1}};
    vkCmdCopyImageToBuffer(g_cb, m.image, kLayout, s.buffer, 1, &c);
    g_later.push_back([&] {
        rgb.resize(size_t(m.width) * m.height * 3);
        for (size_t i = 0; i < size_t(m.width) * m.height; i++) {
            uint32_t w;
            std::memcpy(&w, s.host + i * 4, 4);
            if (kind == 3) w = (w >> 2 & 0xFF) | (w >> 12 & 0xFF) << 8 | (w >> 22 & 0xFF) << 16;  // (ten bits per channel)
            if (kind == 2) w = __builtin_bswap32(w) >> 8;
            rgb[i * 3] = uint8_t(w), rgb[i * 3 + 1] = uint8_t(w >> 8), rgb[i * 3 + 2] = uint8_t(w >> 16);
        }
    });
    flush();
    return g_on && !rgb.empty();
}

void vulkan_show(NvnTexture *t) {
    if (!t || t->target == 10 || !vulkan_on() || !g_surface) return;
    std::lock_guard l(g_lock);
    flush(), begin();
    Image &m = *image_of(t);
    if (!m.image || !picture_kind(m.format) || !chain_for(m.format)) { g_not_shown++, flush(); return; }
    if (!g_next) {
        const VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        VK(vkCreateFence(g_device, &f, nullptr, &g_next));
    }
    uint32_t i = 0;
    const VkResult got = vkAcquireNextImageKHR(g_device, g_chain.own, 50000000, {}, g_next, &i);
    if (got != VK_SUCCESS && got != VK_SUBOPTIMAL_KHR) {
        if (got == VK_ERROR_OUT_OF_DATE_KHR) g_chain.size = {};  // (made anew for the next one)
        g_not_shown++, flush();
        return;
    }
    vkWaitForFences(g_device, 1, &g_next, VK_TRUE, 1000000000), vkResetFences(g_device, 1, &g_next);
    const VkImage to = g_chain.images[i];
    const auto [w, h] = g_chain.size;
    const uint32_t wide = std::min<uint64_t>(w, uint64_t(h) * m.width / m.height), high = std::min<uint64_t>(h, uint64_t(w) * m.height / m.width);
    const int32_t x = int32_t(w - wide) / 2, y = int32_t(h - high) / 2;
    barrier();
    turn(to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue black{{0, 0, 0, 1}};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(g_cb, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    barrier();
    const VkImageBlit b{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {int32_t(m.width), int32_t(m.height), 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{x, y, 0}, {x + int32_t(wide), y + int32_t(high), 1}}};
    vkCmdBlitImage(g_cb, m.image, kLayout, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    turn(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    flush();  // (waits for the card, so there is nothing left for the window to wait for)
    if (!g_on) return;
    const VkPresentInfoKHR p{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 0, nullptr, 1, &g_chain.own, &i, nullptr};
    const VkResult r = vkQueuePresentKHR(g_queue, &p);
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) g_shown++;
    else g_not_shown++, g_chain.size = {};
}

void vulkan_look_at(float x, float y) { g_looks.push_back({x, y}), g_looking = true; }  // (from the start to the first frame, too)
void vulkan_look(bool on) {
    if (g_looks.empty() || on == g_looking) return;
    g_look_lines = 0;
    if (on) LOG("[pixel] the frame after frame %llu\n", (unsigned long long)frames_shown() + 1);
    g_looking = on;
}

std::string vulkan_busy() {
    static uint64_t before[std::size(g_steps)];
    std::string s;
    char b[100];
    for (size_t i = 0; i < std::size(g_steps); i++) {
        const uint64_t now = g_steps[i]->total;
        if (now - before[i] > 500000000) std::snprintf(b, sizeof b, "; %.1f s for %s", double(now - before[i]) / 1e9, g_steps[i]->name), s += b;
        before[i] = now;
    }
    const uint64_t since = g_step_since;
    if (const Step *p = g_step; p && plat_now_ns() > since + 1000000000) std::snprintf(b, sizeof b, "; %s for %.1f s now", p->name, double(plat_now_ns() - since) / 1e9), s += b;
    return s;
}

void vulkan_watch() { g_watching = true; }
void vulkan_story(bool on, std::vector<uint8_t> &rgb, uint32_t &width, uint32_t &height) {
    if (!g_on) return;
    std::lock_guard l(g_lock);
    if (!on && g_tracing && ++g_trace_frames == 3) trace_ends();
    if (on) {
        if (g_story || g_tracing) return;
        flush(), begin();
        if (!g_story_numbers && g_story_counts) {
            const VkQueryPoolCreateInfo n{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_PIPELINE_STATISTICS, kStoryQueries,
                                          VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT};
            const VkQueryPoolCreateInfo s{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_OCCLUSION, kStoryQueries, 0};
            g_story_counts = vkCreateQueryPool(g_device, &n, nullptr, &g_story_numbers) == VK_SUCCESS && vkCreateQueryPool(g_device, &s, nullptr, &g_story_samples) == VK_SUCCESS;
        }
        if (g_story_counts) vkCmdResetQueryPool(g_cb, g_story_numbers, 0, kStoryQueries), vkCmdResetQueryPool(g_cb, g_story_samples, 0, kStoryQueries);
        g_story_query = 0, g_story = true;
        return;
    }
    if (!g_story) return;
    flush();
    g_story = false;
    LOG("[frame] what happened in the frame shown as number %llu, %zu lines\n", (unsigned long long)frames_shown() + 1, g_story_lines.size());
    for (size_t i = 0; i < g_story_lines.size() && i < 1500; i++) LOG("[frame] %.700s\n", g_story_lines[i].c_str());
    unsigned lines = 0;
    for (const auto &[id, u] : g_story_textures) {
        if (u.drawn || !u.at) continue;
        for (const auto &[at, all] : g_drawn)
            for (const Image *m : all)
                if (at < u.at + u.bytes && u.at < at + m->bytes && lines++ < 60)
                    LOG("[frame] t%llu (%s) is used, but nothing was drawn to it. Its memory is also that of an image %ux%u, format %d, that was drawn to: %+lld bytes\n", (unsigned long long)id, u.name.c_str(), m->width, m->height, int(m->format), (long long)(at - u.at));
    }
    // One sheet of all the pictures, ten in a row. Each is as bright as it can be: they are about what is there, not how it looks.
    constexpr uint32_t kRow = 10, kGap = 4;
    const uint32_t rows = uint32_t(g_tiles.size() + kRow - 1) / kRow;
    width = kRow * (kTileW + kGap), height = rows * (kTileH + kGap);
    rgb.assign(size_t(width) * height * 3, 90);
    for (size_t n = 0; n < g_tiles.size(); n++) {
        const Tile &t = g_tiles[n];
        if (!t.made) continue;
        std::vector<float> all;
        for (size_t i = 0; i < t.at.size(); i++) if (i % 4 != 3 && std::isfinite(t.at[i])) all.push_back(t.at[i]);
        if (all.empty()) continue;
        std::sort(all.begin(), all.end());
        const float low = std::min(all[all.size() / 100], 0.f), high = std::max(all[all.size() - 1 - all.size() / 100], all.back() / 64), scale = high > low ? 1 / (high - low) : 0;
        for (uint32_t y = 0; y < kTileH; y++)
            for (uint32_t x = 0; x < kTileW; x++)
                for (uint32_t k = 0; k < 3; k++) {
                    const float f = t.at[(y * kTileW + x) * 4 + k];
                    rgb[((n / kRow * (kTileH + kGap) + y) * width + n % kRow * (kTileW + kGap) + x) * 3 + k] = std::isfinite(f) ? uint8_t(255 * std::sqrt(std::clamp((f - low) * scale, 0.f, 1.f))) : k == 1 ? 0 : 255;
                }
    }
    trace_begins();
    g_tiles.clear(), g_story_lines.clear(), g_story_textures.clear(), g_story_reads.clear(), g_story_writes.clear();
}
uint64_t vulkan_draws() { return g_draws; }

void vulkan_report() {
    if (!g_device) return;
    std::unique_lock l(g_lock, std::defer_lock);
    for (int i = 0; i < 100 && !l.try_lock(); i++) usleep(10000);
    if (!l) { LOG("[vulkan] busy: no figures\n"); return; }
    LOG("[vulkan] %llu draws, %llu computations, %llu passes, %llu submissions; %zu pipelines, %u shaders compiled, %u from disk, %u failed\n", (unsigned long long)g_draws, (unsigned long long)g_dispatches,
        (unsigned long long)g_passes, (unsigned long long)g_submits, g_pipelines.size(), g_compiled, g_from_disk, g_failed);
    for (const auto &[name, w] : g_watched) LOG("[trace] %s writes to a few texels: %llu computations followed, %s\n", name.c_str(), (unsigned long long)w.runs, w.done ? "until it gave no number" : "always gave numbers");
    LOG("[vulkan] %u of the pipelines were built ahead from what earlier starts needed\n", g_ahead.used);
    LOG("[vulkan] %llu images (%llu MB), %llu read from memory (%llu MB); %zu pools in place\n", (unsigned long long)g_images,
        (unsigned long long)g_image_bytes >> 20, (unsigned long long)g_uploads, (unsigned long long)g_upload_bytes >> 20, g_guest.size());
    LOG("[vulkan] %.1f s in lists. Of these:\n", double(g_run_ns) / 1e9);
    for (const Step *p : g_steps)
        LOG("[vulkan] %.1f s for %s, %llu times, at most %.2f s%s%s\n", double(p->total) / 1e9, p->name, (unsigned long long)p->times.load(), double(p->most) / 1e9, p->which.empty() ? "" : ": ", p->which.c_str());
    if (g_options.window) LOG("[window] %llu pictures shown, %llu not\n", (unsigned long long)g_shown, (unsigned long long)g_not_shown);
    std::string s;
    for (const auto &[f, n] : g_fourth_kinds) s += "; " + hex(f) + ": " + std::to_string(n[0]) + " only 0, " + std::to_string(n[1]) + " only 255, " + std::to_string(n[2]) + " others";
    if (!s.empty()) LOG("[vulkan] fourth byte of textures by format%s\n", s.c_str());
    s.clear();
    for (const auto &[f, n] : g_orders) if (f.second != 0x2345 && s.size() < 500) s += "; " + hex(f.first) + ": " + hex(f.second) + " x" + std::to_string(n);
    LOG("[vulkan] textures used with another order of channels than 2345%s\n", s.empty() ? ": none" : s.c_str());
    std::vector<std::pair<uint64_t, std::string>> all;
    for (const auto &[what, n] : g_notes) all.push_back({n, what});
    std::sort(all.rbegin(), all.rend());
    for (size_t i = 0; i < all.size() && i < 40; i++) LOG("[vulkan] %llu times: %s\n", (unsigned long long)all[i].first, all[i].second.c_str());
}
}  // namespace nx
