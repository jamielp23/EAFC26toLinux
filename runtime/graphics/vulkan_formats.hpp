// NVN's numbers for formats and fixed functions, and Vulkan's for the same. The pairs are those of LASRecomp's renderer
// (reference/LASRecomp/runtime/nvn/vulkan/textures.c and exec.c, MIT).
#pragma once
#include <vulkan/vulkan.h>

#include <cstdint>
#include <iterator>
#include <string_view>

namespace nx {
struct TextureFormat { VkFormat format = VK_FORMAT_UNDEFINED; bool opaque = false; };  // opaque: its fourth channel is not a channel

#define F(name) VK_FORMAT_##name
inline const TextureFormat &texture_format(uint32_t f) {  // three bytes for each place: made four (0x19)
    static constexpr TextureFormat all[] = {
    {}, {F(R8_UNORM)}, {F(R8_SNORM)}, {F(R8_UINT)}, {F(R8_SINT)}, {F(R16_SFLOAT)}, {F(R16_UNORM)}, {F(R16_SNORM)}, {F(R16_UINT)}, {F(R16_SINT)},
    {F(R32_SFLOAT)}, {F(R32_UINT)}, {F(R32_SINT)}, {F(R8G8_UNORM)}, {F(R8G8_SNORM)}, {F(R8G8_UINT)}, {F(R8G8_SINT)}, {F(R16G16_SFLOAT)},
    {F(R16G16_UNORM)}, {F(R16G16_SNORM)}, {F(R16G16_UINT)}, {F(R16G16_SINT)}, {F(R32G32_SFLOAT)}, {F(R32G32_UINT)}, {F(R32G32_SINT)},
    {F(R8G8B8A8_UNORM), true}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {F(R8G8B8A8_UNORM)}, {F(R8G8B8A8_SNORM)}, {F(R8G8B8A8_UINT)},
    {F(R8G8B8A8_SINT)}, {F(R16G16B16A16_SFLOAT)}, {F(R16G16B16A16_UNORM)}, {F(R16G16B16A16_SNORM)}, {F(R16G16B16A16_UINT)}, {F(R16G16B16A16_SINT)},
    {F(R32G32B32A32_SFLOAT)}, {F(R32G32B32A32_UINT)}, {F(R32G32B32A32_SINT)}, {F(S8_UINT)}, {F(D16_UNORM)}, {F(D32_SFLOAT)}, {F(D32_SFLOAT)},
    {F(D24_UNORM_S8_UINT)}, {F(D32_SFLOAT_S8_UINT)}, {F(R8G8B8A8_SRGB), true}, {F(R8G8B8A8_SRGB)}, {F(R4G4B4A4_UNORM_PACK16)},
    {F(R5G6B5_UNORM_PACK16)}, {F(R5G5B5A1_UNORM_PACK16)}, {F(R5G6B5_UNORM_PACK16)}, {F(A2B10G10R10_UNORM_PACK32)}, {F(A2B10G10R10_UINT_PACK32)},
    {F(B10G11R11_UFLOAT_PACK32)}, {F(E5B9G9R9_UFLOAT_PACK32)}, {F(BC1_RGBA_UNORM_BLOCK), true}, {F(BC1_RGBA_UNORM_BLOCK)}, {F(BC2_UNORM_BLOCK)},
    {F(BC3_UNORM_BLOCK)}, {F(BC1_RGBA_SRGB_BLOCK), true}, {F(BC1_RGBA_SRGB_BLOCK)}, {F(BC2_SRGB_BLOCK)}, {F(BC3_SRGB_BLOCK)}, {F(BC4_UNORM_BLOCK)},
    {F(BC4_SNORM_BLOCK)}, {F(BC5_UNORM_BLOCK)}, {F(BC5_SNORM_BLOCK)}, {F(BC7_UNORM_BLOCK)}, {F(BC7_SRGB_BLOCK)}, {F(BC6H_SFLOAT_BLOCK)},
    {F(BC6H_UFLOAT_BLOCK)}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {},
    {F(R8G8B8A8_UNORM), true}, {}, {}, {}, {F(R16G16B16A16_SFLOAT), true}, {}, {}, {}, {}, {F(R32G32B32A32_SFLOAT), true}, {}, {},
    {F(ASTC_4x4_UNORM_BLOCK)}, {F(ASTC_5x4_UNORM_BLOCK)}, {F(ASTC_5x5_UNORM_BLOCK)}, {F(ASTC_6x5_UNORM_BLOCK)}, {F(ASTC_6x6_UNORM_BLOCK)},
    {F(ASTC_8x5_UNORM_BLOCK)}, {F(ASTC_8x6_UNORM_BLOCK)}, {F(ASTC_8x8_UNORM_BLOCK)}, {F(ASTC_10x5_UNORM_BLOCK)}, {F(ASTC_10x6_UNORM_BLOCK)},
    {F(ASTC_10x8_UNORM_BLOCK)}, {F(ASTC_10x10_UNORM_BLOCK)}, {F(ASTC_12x10_UNORM_BLOCK)}, {F(ASTC_12x12_UNORM_BLOCK)}, {F(ASTC_4x4_SRGB_BLOCK)},
    {F(ASTC_5x4_SRGB_BLOCK)}, {F(ASTC_5x5_SRGB_BLOCK)}, {F(ASTC_6x5_SRGB_BLOCK)}, {F(ASTC_6x6_SRGB_BLOCK)}, {F(ASTC_8x5_SRGB_BLOCK)},
    {F(ASTC_8x6_SRGB_BLOCK)}, {F(ASTC_8x8_SRGB_BLOCK)}, {F(ASTC_10x5_SRGB_BLOCK)}, {F(ASTC_10x6_SRGB_BLOCK)}, {F(ASTC_10x8_SRGB_BLOCK)},
    {F(ASTC_10x10_SRGB_BLOCK)}, {F(ASTC_12x10_SRGB_BLOCK)}, {F(ASTC_12x12_SRGB_BLOCK)}, {F(R5G5B5A1_UNORM_PACK16)}, {F(R5G5B5A1_UNORM_PACK16)},
    {F(R5G5B5A1_UNORM_PACK16)}, {F(B8G8R8A8_UNORM)}, {F(B8G8R8A8_UNORM)}, {F(B8G8R8A8_SRGB)}, {F(B8G8R8A8_SRGB)},  // (0x98 and 0x9A: LASRecomp's
    // table says without a fourth channel, but the logos of FC 26 are 0x9A and are cut out with it)

    };
    return all[f < std::size(all) ? f : 0];
}
inline VkFormat vertex_format(uint32_t f) {
    static constexpr VkFormat all[] = {
    F(UNDEFINED), F(R8_UNORM), F(R8_SNORM), F(R8_UINT), F(R8_SINT), F(R16_SFLOAT), F(R16_UNORM), F(R16_SNORM), F(R16_UINT), F(R16_SINT),
    F(R32_SFLOAT), F(R32_UINT), F(R32_SINT), F(R8G8_UNORM), F(R8G8_SNORM), F(R8G8_UINT), F(R8G8_SINT), F(R16G16_SFLOAT), F(R16G16_UNORM),
    F(R16G16_SNORM), F(R16G16_UINT), F(R16G16_SINT), F(R32G32_SFLOAT), F(R32G32_UINT), F(R32G32_SINT), F(R8G8B8_UNORM), F(R8G8B8_SNORM),
    F(R8G8B8_UINT), F(R8G8B8_SINT), F(R16G16B16_SFLOAT), F(R16G16B16_UNORM), F(R16G16B16_SNORM), F(R16G16B16_UINT), F(R16G16B16_SINT),
    F(R32G32B32_SFLOAT), F(R32G32B32_UINT), F(R32G32B32_SINT), F(R8G8B8A8_UNORM), F(R8G8B8A8_SNORM), F(R8G8B8A8_UINT), F(R8G8B8A8_SINT),
    F(R16G16B16A16_SFLOAT), F(R16G16B16A16_UNORM), F(R16G16B16A16_SNORM), F(R16G16B16A16_UINT), F(R16G16B16A16_SINT), F(R32G32B32A32_SFLOAT),
    F(R32G32B32A32_UINT), F(R32G32B32A32_SINT), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED),
    F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(A2B10G10R10_UNORM_PACK32), F(UNDEFINED), F(B10G11R11_UFLOAT_PACK32),
    F(E5B9G9R9_UFLOAT_PACK32), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED),
    F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(R8_UINT), F(UNDEFINED),
    F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED),
    F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED), F(UNDEFINED),
    F(UNDEFINED), F(UNDEFINED), F(A2B10G10R10_SNORM_PACK32),
    };
    return all[f < std::size(all) ? f : 0];
}
#undef F

inline VkImageAspectFlags aspect_of(VkFormat f) {
    switch (f) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT: return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_UNDEFINED: return 0;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

// The bytes of a place (or of a block, then with a sign): two formats with the same number can be views of one image.
inline int size_class(VkFormat f) {
    if (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK) return -1 - (f == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || f == VK_FORMAT_BC1_RGBA_SRGB_BLOCK ? 0 : (f - VK_FORMAT_BC1_RGB_UNORM_BLOCK) / 2);
    if (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return -100 - (f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) / 2;
    if (f >= VK_FORMAT_R4G4_UNORM_PACK8 && f <= VK_FORMAT_R4G4_UNORM_PACK8) return 1;
    if (f >= VK_FORMAT_R4G4B4A4_UNORM_PACK16 && f <= VK_FORMAT_A1R5G5B5_UNORM_PACK16) return 2;
    if (f >= VK_FORMAT_R8_UNORM && f <= VK_FORMAT_R8_SRGB) return 1;
    if (f >= VK_FORMAT_R8G8_UNORM && f <= VK_FORMAT_R8G8_SRGB) return 2;
    if (f >= VK_FORMAT_R8G8B8A8_UNORM && f <= VK_FORMAT_A2B10G10R10_SINT_PACK32) return 4;
    if (f >= VK_FORMAT_R16_UNORM && f <= VK_FORMAT_R16_SFLOAT) return 2;
    if (f >= VK_FORMAT_R16G16_UNORM && f <= VK_FORMAT_R16G16_SFLOAT) return 4;
    if (f >= VK_FORMAT_R16G16B16A16_UNORM && f <= VK_FORMAT_R16G16B16A16_SFLOAT) return 8;
    if (f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32_SFLOAT) return 4;
    if (f >= VK_FORMAT_R32G32_UINT && f <= VK_FORMAT_R32G32_SFLOAT) return 8;
    if (f >= VK_FORMAT_R32G32B32A32_UINT && f <= VK_FORMAT_R32G32B32A32_SFLOAT) return 16;
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return 4;
    return 0;
}
inline bool same_size(VkFormat a, VkFormat b) { return a == b || (size_class(a) && size_class(a) == size_class(b)); }

// What a shader sees: 0 floats, 1 signed, 2 unsigned whole numbers (as in ShaderKey)
inline int kind_of(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16_UINT:
    case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        return 2;
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16_SINT:
    case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_SINT:
        return 1;
    default: return 0;
    }
}
inline VkFormat same_format(VkFormat f) { return f; }
inline VkFormat unsigned_like(VkFormat f) {  // (in these lists the signed format is the one behind the unsigned one)
    return kind_of(f) == 1 ? VkFormat(f - 1) : f;
}
inline VkFormat storable(VkFormat f) {  // for a shader to write to: without the change to sRGB, which it has to do itself
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    default: return f;
    }
}
inline VkFormat raw_format(VkFormat f) {  // one unsigned number for each place
    switch (size_class(f)) {
    case 1: return VK_FORMAT_R8_UINT;
    case 2: return VK_FORMAT_R16_UINT;
    case 4: return VK_FORMAT_R32_UINT;
    case 8: return VK_FORMAT_R32G32_UINT;
    case 16: return VK_FORMAT_R32G32B32A32_UINT;
    default: return VK_FORMAT_UNDEFINED;
    }
}
inline int picture_kind(VkFormat f) {  // 1 red first, 2 blue first, 3 ten bits each; 0 no format for a display
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: return 1;
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: return 2;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return 3;
    default: return 0;
    }
}

inline VkBlendFactor blend_factor(uint8_t f) {
    constexpr VkBlendFactor low[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
                                     VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR,
                                     VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
    if (f < std::size(low)) return low[f];
    switch (f) {
    case 0x10: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 0x11: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 0x12: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case 0x61: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x62: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x63: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x64: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: return VK_BLEND_FACTOR_ONE;
    }
}
inline VkBlendOp blend_op(uint8_t e) { return e >= 2 && e <= 5 ? VkBlendOp(e - 1) : VK_BLEND_OP_ADD; }            // add, subtract, reversed, min, max
inline VkCompareOp compare_op(uint32_t f) { return f >= 1 && f <= 7 ? VkCompareOp(f - 1) : VK_COMPARE_OP_ALWAYS; }  // the same order, one higher
inline VkStencilOp stencil_op(uint32_t o) {
    constexpr VkStencilOp all[] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP,
                                   VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
    return all[o < std::size(all) ? o : 0];
}
}  // namespace nx
