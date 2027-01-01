// Part of guest_main.c: draws, computes and copies through NVN as the game does, and compares what comes out, pixel by pixel.
// draw_shaders.h is made by draw_shaders.py. A pixel is written as 0xAABBGGRR, as it lies in memory.
#include "draw_shaders.h"

enum { SHADERS = 0, COMMANDS = 0x10000, DATA = 0x30000, POOLS = 0x40000, TEXTURES = 0x100000, OUT = 0x400000, GIVEN = 0x600000, SIZE = 0x800000 };
static u8 *room;  // all of the drawing's memory: one pool
static Object draw_pool, draw_queue, draw_commands, draw_sync, names, samplers, blend, depth_state, colour_state, mask_state, polygon;
static u64 next_texture = TEXTURES;
#define CMD(name, ...) NVN(CommandBuffer##name, &draw_commands, ##__VA_ARGS__)

static void record(void) { CMD(AddCommandMemory, &draw_pool, (u64)COMMANDS, 0x20000ull), CMD(BeginRecording); }
static void run(void) {
    const u64 list = CMD(EndRecording);
    NVN(QueueSubmitCommands, &draw_queue, 1, &list), NVN(QueueFenceSync, &draw_queue, &draw_sync, 0, 0), NVN(QueueFlush, &draw_queue);
    CHECK(NVN(SyncWait, &draw_sync, 20000000000ull) <= 1);
}
static void picture(Object *t, u32 format, int w, int h, int levels, u32 flags, u64 stride) {
    Object b;
    NVN(TextureBuilderSetDevice, &b, &device), NVN(TextureBuilderSetDefaults, &b), NVN(TextureBuilderSetSize2D, &b, w, h), NVN(TextureBuilderSetFormat, &b, format);
    NVN(TextureBuilderSetLevels, &b, levels), NVN(TextureBuilderSetFlags, &b, flags), NVN(TextureBuilderSetStride, &b, stride), NVN(TextureBuilderSetStorage, &b, &draw_pool, next_texture);
    CHECK(NVN(TextureInitialize, t, &b) == 1);
    next_texture += 0x10000;
}
static void target(Object *colour, Object *more, Object *depth) {
    const u64 all[2] = {(u64)colour, (u64)more};
    CMD(SetRenderTargets, more ? 2 : colour ? 1 : 0, all, 0ull, depth, 0ull);
}
static void area(int w, int h) { CMD(SetViewport, 0, 0, w, h), CMD(SetScissor, 0, 0, w, h); }
static void clear(float r, float g, float b, float a) { const float c[4] = {r, g, b, a}; CMD(ClearColor, 0, c, 15); }
static void clear_depth(float d, int stencil) { ((void (*)(Object *, float, int, int, int))nvn_find(&device, "nvnCommandBufferClearDepthStencil"))(&draw_commands, d, 1, stencil, 0xFF); }
static void program_of(Object *p, int n, const u32 *const *code, const u64 *size, u64 at) {
    static u8 control[2][0x800];
    u64 data[4];
    for (int i = 0; i < n; i++) {
        for (u64 k = 0; k < size[i] / 4; k++) ((u32 *)(room + at + i * 0x800))[k] = code[i][k];
        data[2 * i] = (u64)(room + at + i * 0x800), data[2 * i + 1] = (u64)control[i];
    }
    *(u32 *)(control[0] + 0x748) = 8, *(u32 *)(control[0] + 0x74C) = *(u32 *)(control[0] + 0x750) = 1;  // the size of a group
    CHECK(NVN(ProgramInitialize, p, &device) == 1 && NVN(ProgramSetShaders, p, n, data) == 1);
}
#define PROGRAM(p, at, ...) do { static const u32 *const codes_[] = {__VA_ARGS__}; const u64 sizes_[] = {sizeof vertex_code, second_size}; program_of(p, 2, codes_, sizes_, at); } while (0)

// Reads a texture back as rows of w * 4 bytes, and compares.
static u32 *out_at(int n) { return (u32 *)(room + OUT + n * 0x4000); }
static void take(Object *t, int w, int h, int n) {
    const int all[6] = {0, 0, 0, w, h, 1};
    CMD(CopyTextureToBuffer, t, 0ull, all, out_at(n), 0);
}
static int near_(u32 a, u32 b) {  // (a step more or less in each channel is the driver's to decide)
    for (int i = 0; i < 32; i += 8) {
        const int d = (int)(a >> i & 255) - (int)(b >> i & 255);
        if (d > 1 || d < -1) return 0;
    }
    return 1;
}
static void pixel(int n, int w, int x, int y, u32 want, int line) {
    const u32 got = out_at(n)[y * w + x];
    check(near_(got, want), line);
    if (!near_(got, want)) print("  picture ", n), print("  x ", x), print("  y ", y), print("  is ", got), print("  not ", want);
}
#define PIXEL(n, w, x, y, want) pixel(n, w, x, y, want, __LINE__)

typedef struct { float x, y, z, w; u32 colour; float u, v; } Corner;
static Corner *corners;
static int corner_count;
static int quad(float x0, float y0, float x1, float y1, float z, u32 colour) {  // two triangles; x1, y1: right and top. The texture's first row is at the top.
    const Corner a = {x0, y1, z, 1, colour, 0, 0}, b = {x1, y1, z, 1, colour, 1, 0}, c = {x1, y0, z, 1, colour, 1, 1}, d = {x0, y0, z, 1, colour, 0, 1};
    const int first = corner_count;
    const Corner all[6] = {a, d, c, a, c, b};  // (counter-clockwise)
    for (int i = 0; i < 6; i++) corners[corner_count++] = all[i];
    return first;
}
static void inputs(void) {
    u32 attributes[3], streams[2] = {0, 0};
    for (int i = 0; i < 3; i++) NVN(VertexAttribStateSetDefaults, &attributes[i]), NVN(VertexAttribStateSetStreamIndex, &attributes[i], 0);
    NVN(VertexAttribStateSetFormat, &attributes[0], 46, 0ull), NVN(VertexAttribStateSetFormat, &attributes[1], 0x25, 16ull), NVN(VertexAttribStateSetFormat, &attributes[2], 0x16, 20ull);
    NVN(VertexStreamStateSetDefaults, streams), NVN(VertexStreamStateSetStride, streams, (u64)sizeof(Corner));
    CMD(BindVertexAttribState, 3, attributes), CMD(BindVertexStreamState, 1, streams), CMD(BindVertexBuffer, 0, corners, 0x4000ull);
    CMD(BindUniformBuffer, 0, 0, room + DATA, 0x100ull);
    CMD(SetTexturePool, &names), CMD(SetSamplerPool, &samplers);
    NVN(BlendStateSetDefaults, &blend), NVN(DepthStencilStateSetDefaults, &depth_state), NVN(ColorStateSetDefaults, &colour_state), NVN(ChannelMaskStateSetDefaults, &mask_state), NVN(PolygonStateSetDefaults, &polygon);
    CMD(BindBlendState, &blend), CMD(BindDepthStencilState, &depth_state), CMD(BindColorState, &colour_state), CMD(BindChannelMaskState, &mask_state), CMD(BindPolygonState, &polygon);
}

static int in_window;
static void *shown_window;
static void drawing(void) {
    static Object builder, broken, broken_compute, odd, one, plain, both, separate, combined, compute, sampler[2], canvas, second, deep, depth, stencil, small, tiny, rows, block, large, whole, window, layer, shown;
    nvn_find = nvnBootstrapLoader("nvnDeviceGetProcAddress");
    NVN(DeviceBuilderSetDefaults, &builder);
    CHECK(NVN(DeviceInitialize, &device, &builder) == 1);
    NVN(DeviceSetWindowOriginMode, &device, 1), NVN(DeviceSetDepthMode, &device, 1);  // (as FC 26)
    room = (u8 *)(info(2) + 0x8000000);
    CHECK(!svc_map_physical((u64)room, SIZE + 0x10000, 0, 0, 0, 0, 0));
    NVN(MemoryPoolBuilderSetDevice, &builder, &device), NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetFlags, &builder, 0x22), NVN(MemoryPoolBuilderSetStorage, &builder, room, (u64)SIZE);
    CHECK(NVN(MemoryPoolInitialize, &draw_pool, &builder) == 1);
    NVN(QueueBuilderSetDevice, &builder, &device), NVN(QueueBuilderSetDefaults, &builder);
    CHECK(NVN(QueueInitialize, &draw_queue, &builder) == 1 && NVN(SyncInitialize, &draw_sync, &device) == 1 && NVN(CommandBufferInitialize, &draw_commands, &device) == 1);
    CMD(AddControlMemory, room + POOLS + 0x20000, 0x1000ull);
    u64 second_size = sizeof plain_code;
    PROGRAM(&plain, 0x0, vertex_code, plain_code);
    second_size = sizeof both_code;
    PROGRAM(&both, 0x1000, vertex_code, both_code);
    second_size = sizeof separate_code;
    PROGRAM(&separate, 0x2000, vertex_code, separate_code);
    second_size = sizeof combined_code;
    PROGRAM(&combined, 0x3000, vertex_code, combined_code);
    second_size = sizeof broken_code;
    PROGRAM(&broken, 0x5000, vertex_code, broken_code);
    program_of(&compute, 1, (const u32 *const[]){compute_code}, (const u64[]){sizeof compute_code}, 0x4000);
    program_of(&broken_compute, 1, (const u32 *const[]){broken_compute_code}, (const u64[]){sizeof broken_compute_code}, 0x6000);
    CHECK(NVN(TexturePoolInitialize, &names, &draw_pool, (u64)POOLS, 1024) == 1 && NVN(SamplerPoolInitialize, &samplers, &draw_pool, (u64)POOLS + 0x10000, 1024) == 1);
    for (int i = 0; i < 2; i++) {  // 0 as it is, 1 smooth
        NVN(SamplerBuilderSetDevice, &builder, &device), NVN(SamplerBuilderSetDefaults, &builder), NVN(SamplerBuilderSetWrapMode, &builder, 0, 0, 0);
        if (i) NVN(SamplerBuilderSetMinMagFilter, &builder, 1, 1);
        CHECK(NVN(SamplerInitialize, &sampler[i], &builder) == 1);
        NVN(SamplerPoolRegisterSampler, &samplers, 256 + i, &sampler[i]);
    }
    corners = (Corner *)(room + DATA + 0x1000);
    float *const scale = (float *)(room + DATA);
    scale[0] = 1;
    quad(-1, -1, 1, 1, 0, 0xFFFFFFFF);  // (so that no quad in use begins at 0)
    const int red = quad(-1, 0, 0, 1, 0.5f, 0xFF0000FF), all_green = quad(-1, -1, 1, 1, 0.25f, 0xFF00FF00), all_blue = quad(-1, -1, 1, 1, 0.75f, 0x80FF0000);
    picture(&canvas, 0x25, 64, 32, 1, 0, 0), picture(&second, 0x25, 64, 32, 1, 0, 0), picture(&depth, 0x34, 64, 32, 1, 0, 0), picture(&stencil, 0x35, 64, 32, 1, 0, 0), picture(&deep, 0x36, 64, 32, 1, 0, 0);
    picture(&small, 0x25, 8, 8, 2, 0, 0), picture(&tiny, 0x25, 8, 8, 1, 0, 0), picture(&rows, 0x25, 8, 8, 1, 0x10, 0x100), picture(&block, 0x42, 8, 8, 1, 0, 0);
    picture(&large, 0x25, 16, 16, 1, 0, 0), picture(&whole, 0x25, 32, 8, 1, 0, 0);

    // 1. A clear, and a quad in the upper left quarter; the same moved by a uniform buffer that changes in the middle of the list; a window
    record(), inputs(), target(&canvas, 0, 0), area(64, 32), clear(0.25f, 0.5f, 0.75f, 1), CMD(BindProgram, &plain, 0x1Fu), CMD(DrawArrays, 4, red, 6), take(&canvas, 64, 32, 0);
    const float turned = -1;
    CMD(UpdateUniformBuffer, room + DATA, 0x100ull, 0ull, 4ull, &turned), CMD(DrawArrays, 4, red, 6), take(&canvas, 64, 32, 1);
    const float back = 1;
    CMD(UpdateUniformBuffer, room + DATA, 0x100ull, 0ull, 4ull, &back), CMD(SetScissor, 8, 20, 16, 4), CMD(DrawArrays, 4, all_green, 6), take(&canvas, 64, 32, 2);
    run();
    PIXEL(0, 64, 0, 0, 0xFF0000FF), PIXEL(0, 64, 31, 15, 0xFF0000FF), PIXEL(0, 64, 32, 5, 0xFFBF8040), PIXEL(0, 64, 5, 16, 0xFFBF8040);
    PIXEL(1, 64, 5, 5, 0xFF0000FF), PIXEL(1, 64, 40, 5, 0xFF0000FF), PIXEL(1, 64, 40, 20, 0xFFBF8040);
    PIXEL(2, 64, 8, 20, 0xFF00FF00), PIXEL(2, 64, 23, 23, 0xFF00FF00), PIXEL(2, 64, 7, 20, 0xFFBF8040), PIXEL(2, 64, 24, 20, 0xFFBF8040), PIXEL(2, 64, 8, 19, 0xFFBF8040), PIXEL(2, 64, 8, 24, 0xFFBF8040);

    // 2. Two targets, channels kept, one colour added to another
    record(), inputs(), target(&canvas, &second, 0), area(64, 32), clear(0, 0, 0, 0), CMD(BindProgram, &both, 0x1Fu), CMD(DrawArrays, 4, all_green, 6);
    NVN(ColorStateSetBlendEnable, &colour_state, 0, 1), CMD(BindColorState, &colour_state);
    NVN(BlendStateSetBlendFunc, &blend, 6, 2, 1, 2), CMD(BindBlendState, &blend);  // source alpha, one; zero, one
    NVN(ChannelMaskStateSetChannelMask, &mask_state, 1, 1, 1, 0, 1), CMD(BindChannelMaskState, &mask_state);
    CMD(DrawArrays, 4, all_blue, 6), take(&canvas, 64, 32, 0), take(&second, 64, 32, 1), run();
    PIXEL(0, 64, 9, 9, 0xFF80FF00), PIXEL(1, 64, 9, 9, 0x40000000);

    // 3. Depth, and culling: what lies behind stays hidden, and what shows its back is left out
    record(), inputs(), target(&canvas, 0, &depth), area(64, 32), clear(0, 0, 0, 0), clear_depth(1, 0), CMD(BindProgram, &plain, 0x1Fu);
    NVN(DepthStencilStateSetDepthTestEnable, &depth_state, 1), CMD(BindDepthStencilState, &depth_state);
    CMD(DrawArrays, 4, red, 6), CMD(DrawArrays, 4, all_blue, 6), take(&canvas, 64, 32, 0);
    CMD(DrawArrays, 4, all_green, 6), take(&canvas, 64, 32, 1);
    NVN(DepthStencilStateSetDepthTestEnable, &depth_state, 0), CMD(BindDepthStencilState, &depth_state);
    NVN(PolygonStateSetCullFace, &polygon, 2), CMD(BindPolygonState, &polygon), CMD(DrawArrays, 4, all_blue, 6), take(&canvas, 64, 32, 2);
    NVN(PolygonStateSetCullFace, &polygon, 1), CMD(BindPolygonState, &polygon), CMD(DrawArrays, 4, red, 6), take(&canvas, 64, 32, 3), take(&depth, 64, 32, 4), run();
    PIXEL(0, 64, 5, 5, 0xFF0000FF), PIXEL(0, 64, 40, 5, 0x80FF0000), PIXEL(1, 64, 5, 5, 0xFF00FF00), PIXEL(1, 64, 40, 5, 0xFF00FF00), PIXEL(2, 64, 5, 5, 0x80FF0000), PIXEL(3, 64, 5, 5, 0x80FF0000);
    CHECK(*(float *)&out_at(4)[5] == 0.25f);
    // Depth alone, out of a texture that also has a stencil
    record(), inputs(), target(0, 0, &deep), area(64, 32), clear_depth(0.625f, 3), CMD(CopyTextureToTexture, &deep, 0ull, (const int[6]){0, 0, 0, 32, 32, 1}, &depth, 0ull, (const int[6]){32, 0, 0, 32, 32, 1}, 0), take(&depth, 64, 32, 0), run();
    CHECK(*(float *)&out_at(0)[5] == 0.25f && *(float *)&out_at(0)[32] == 0.625f && *(float *)&out_at(0)[31 * 64 + 63] == 0.625f);

    // 4. Stencil: a mark first, then only where the mark is
    record(), inputs(), target(&canvas, 0, &stencil), area(64, 32), clear(0, 0, 0, 0), clear_depth(1, 0), CMD(BindProgram, &plain, 0x1Fu);
    NVN(DepthStencilStateSetStencilTestEnable, &depth_state, 1), NVN(DepthStencilStateSetStencilOp, &depth_state, 3, 1, 1, 3), CMD(BindDepthStencilState, &depth_state);
    CMD(SetStencilRef, 3, 5), CMD(SetStencilMask, 3, 0xFF), CMD(SetStencilValueMask, 3, 0xFF), CMD(DrawArrays, 4, red, 6);
    NVN(DepthStencilStateSetStencilFunc, &depth_state, 3, 3), CMD(BindDepthStencilState, &depth_state), CMD(DrawArrays, 4, all_green, 6), take(&canvas, 64, 32, 0), run();
    PIXEL(0, 64, 5, 5, 0xFF00FF00), PIXEL(0, 64, 40, 5, 0), PIXEL(0, 64, 5, 20, 0);

    // 5. Textures: copied in, laid in rows by the processor, compressed; with the sampler apart and together
    u32 *const given = (u32 *)(room + GIVEN);
    for (int i = 0; i < 64; i++) given[i] = 0xFF000000 | i << 16 | (i % 8 * 30) << 8 | i / 8 * 30, ((u32 *)NVN(TextureGetTextureAddress, &rows))[i / 8 * 64 + i % 8] = ~given[i] | 0xFF000000;
    for (int i = 0; i < 4; i++) given[0x100 + 2 * i] = i & 1 ? 0xF800F800 : 0x07E007E0, given[0x101 + 2 * i] = 0;  // blocks of red and green
    const int full[6] = {0, 0, 0, 8, 8, 1}, half[6] = {0, 0, 0, 4, 4, 1};
    static u32 level_view[10];
    NVN(TextureViewSetDefaults, level_view), NVN(TextureViewSetLevels, level_view, 1, 1);
    static Object *textures[4] = {&small, &rows, &block, &small};
    for (int i = 0; i < 4; i++) NVN(TexturePoolRegisterTexture, &names, 256 + i, textures[i], i == 3 ? level_view : 0);
    record(), inputs(), area(8, 8);
    CMD(CopyBufferToTexture, given, &small, 0ull, full, 0), CMD(CopyBufferToTexture, given, &small, level_view, half, 0), CMD(CopyBufferToTexture, given + 0x100, &block, 0ull, full, 0);
    for (int i = 0; i < 4; i++) {
        target(&tiny, 0, 0), clear(0, 0, 0, 0);
        const u64 texture = NVN(DeviceGetSeparateTextureHandle, &device, 256 + i), how = NVN(DeviceGetSeparateSamplerHandle, &device, 256);
        const u64 together = NVN(DeviceGetTextureHandle, &device, 256 + i, 256);
        CMD(BindSeparateTexture, 1, 0, texture), CMD(BindSeparateSampler, 1, 0, how), CMD(BindTexture, 1, 0, together);
        CMD(BindProgram, i & 1 ? &combined : &separate, 0x1Fu), CMD(DrawArrays, 4, all_green, 6), take(&tiny, 8, 8, i);
    }
    CMD(BindTexture, 1, 0, NVN(DeviceGetTextureHandle, &device, 258, 257)), CMD(BindProgram, &combined, 0x1Fu), CMD(DrawArrays, 4, all_green, 6), take(&tiny, 8, 8, 4);
    CMD(BindSeparateTexture, 1, 0, NVN(DeviceGetSeparateTextureHandle, &device, 259)), CMD(BindSeparateSampler, 1, 0, NVN(DeviceGetSeparateSamplerHandle, &device, 257)), CMD(BindProgram, &separate, 0x1Fu);
    CMD(DrawArrays, 4, all_green, 6), take(&tiny, 8, 8, 5), run();
    for (int i = 0; i < 64; i += 7) PIXEL(0, 8, i % 8, i / 8, given[i]), PIXEL(1, 8, i % 8, i / 8, ~given[i] | 0xFF000000);
    PIXEL(2, 8, 1, 1, 0xFF00FF00), PIXEL(2, 8, 5, 1, 0xFF0000FF), PIXEL(2, 8, 2, 6, 0xFF00FF00);
    PIXEL(3, 8, 0, 0, given[0]), PIXEL(3, 8, 7, 0, given[3]), PIXEL(3, 8, 0, 7, given[12]), PIXEL(3, 8, 7, 7, given[15]);
    PIXEL(4, 8, 1, 1, 0xFF00FF00), PIXEL(5, 8, 2, 0, 0xFF011700);  // (three parts of one texel, one of the next)
    // The fourth byte counts or not as the format says under which a texture is used, not the one it was made with
    static Object bare;
    static u32 other_view[10];
    picture(&bare, 0x37, 8, 8, 1, 0, 0);
    NVN(TextureViewSetDefaults, other_view), NVN(TextureViewSetFormat, other_view, 0x38);
    NVN(TexturePoolRegisterTexture, &names, 260, &bare, 0ull), NVN(TexturePoolRegisterTexture, &names, 261, &bare, other_view);
    for (int i = 0; i < 64; i++) given[0x200 + i] = 0x40FF00FF;
    record(), inputs(), area(8, 8), CMD(CopyBufferToTexture, given + 0x200, &bare, 0ull, full, 0), CMD(BindProgram, &combined, 0x1Fu);
    for (int i = 0; i < 2; i++) target(&tiny, 0, 0), CMD(BindTexture, 1, 0, NVN(DeviceGetTextureHandle, &device, 260 + i, 256)), CMD(DrawArrays, 4, all_green, 6), take(&tiny, 8, 8, i);
    run();
    PIXEL(0, 8, 3, 3, 0xFFFF00FF), PIXEL(1, 8, 3, 3, 0x40FF00FF);
    static Object logo;
    picture(&logo, 0x9A, 8, 8, 1, 0, 0), NVN(TexturePoolRegisterTexture, &names, 262, &logo, 0ull);
    record(), inputs(), area(8, 8), CMD(CopyBufferToTexture, given + 0x200, &logo, 0ull, full, 0), CMD(BindProgram, &combined, 0x1Fu);
    target(&tiny, 0, 0), CMD(BindTexture, 1, 0, NVN(DeviceGetTextureHandle, &device, 262, 256)), CMD(DrawArrays, 4, all_green, 6), take(&tiny, 8, 8, 0);
    run();
    PIXEL(0, 8, 3, 3, 0x40FF00FF);
    // The processor changes the rows, and the next list sees it
    ((u32 *)NVN(TextureGetTextureAddress, &rows))[2] = 0xFF123456;
    record(), inputs(), area(8, 8), target(&tiny, 0, 0), CMD(BindTexture, 1, 0, NVN(DeviceGetTextureHandle, &device, 257, 256)), CMD(BindProgram, &combined, 0x1Fu), CMD(DrawArrays, 4, all_green, 6);
    take(&tiny, 8, 8, 0), run();
    PIXEL(0, 8, 2, 0, 0xFF123456), PIXEL(0, 8, 3, 0, ~given[3] | 0xFF000000);

    // 6. Copies between textures: a part, and with another size
    record();
    const int from[6] = {2, 2, 0, 4, 4, 1}, to[6] = {4, 0, 0, 4, 4, 1}, sixteen[6] = {0, 0, 0, 16, 16, 1};
    CMD(CopyTextureToTexture, &small, 0ull, from, &tiny, 0ull, to, 0), CMD(CopyTextureToTexture, &small, 0ull, full, &large, 0ull, sixteen, 0), take(&tiny, 8, 8, 0), take(&large, 16, 16, 1), run();
    PIXEL(0, 8, 4, 0, given[18]), PIXEL(0, 8, 7, 3, given[45]), PIXEL(0, 8, 2, 0, 0xFF123456), PIXEL(1, 16, 0, 0, given[0]), PIXEL(1, 16, 15, 1, given[7]), PIXEL(1, 16, 7, 15, given[59]);

    // 7. Indices of each size; four-cornered primitives; numbers of a draw from memory
    for (int i = 0; i < 6; i++) room[DATA + 0x100 + i] = i, ((unsigned short *)(room + DATA + 0x200))[i] = i, ((u32 *)(room + DATA + 0x300))[i] = red + i;
    static const u8 fan[4] = {0, 1, 2, 5};
    for (int i = 0; i < 4; i++) room[DATA + 0x110 + i] = fan[i];
    ((u32 *)(room + DATA + 0x400))[0] = 6, ((u32 *)(room + DATA + 0x400))[1] = 1, ((u32 *)(room + DATA + 0x400))[2] = red;
    record(), inputs(), target(&canvas, 0, 0), area(64, 32), CMD(BindProgram, &plain, 0x1Fu);
    for (int i = 0; i < 5; i++) {
        clear(0, 0, 0, 0);
        if (i < 2) CMD(DrawElementsBaseVertex, 4, i, 6, room + DATA + 0x100 * (i + 1), red);
        if (i == 2) CMD(DrawElements, 4, 2, 6, room + DATA + 0x300);
        if (i == 3) CMD(DrawElementsBaseVertex, 7, 0, 4, room + DATA + 0x110, red);
        if (i == 4) CMD(DrawArraysIndirect, 4, room + DATA + 0x400);
        take(&canvas, 64, 32, i);
    }
    run();
    for (int i = 0; i < 5; i++) PIXEL(i, 64, 3, 2, 0xFF0000FF), PIXEL(i, 64, 28, 13, 0xFF0000FF), PIXEL(i, 64, 40, 20, 0);

    // 8. A computation that reads and writes virtual memory, and an image; the number of groups from memory
    static Object far;
    NVN(MemoryPoolBuilderSetDevice, &builder, &device), NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetFlags, &builder, 0x221), NVN(MemoryPoolBuilderSetStorage, &builder, 0ull, 0x1000000ull);
    CHECK(NVN(MemoryPoolInitialize, &far, &builder) == 1);
    struct { u64 pool, from, to, size; u32 kind, padding; } give = {(u64)&draw_pool, GIVEN + 0x10000, 0x200000, 0x10000};
    CHECK(NVN(MemoryPoolMapVirtual, &far, 1, &give) == 1);
    NVN(BufferBuilderSetDevice, &builder, &device), NVN(BufferBuilderSetDefaults, &builder), NVN(BufferBuilderSetStorage, &builder, &far, 0x200000ull, 0x10000ull);
    static Object buffer;
    CHECK(NVN(BufferInitialize, &buffer, &builder) == 1);
    const u64 there = NVN(BufferGetAddress, &buffer);
    CHECK(there && !NVN(BufferMap, &buffer) && !NVN(MemoryPoolMap, &far));  // (only the graphics processor reaches it)
    // The same for a pool with memory of its own whose flags keep the processor out: the game takes the distance from here to the address
    static Object apart, inside;
    NVN(MemoryPoolBuilderSetDefaults, &builder), NVN(MemoryPoolBuilderSetFlags, &builder, 0x21), NVN(MemoryPoolBuilderSetStorage, &builder, room + SIZE, 0x10000ull);
    CHECK(NVN(MemoryPoolInitialize, &apart, &builder) == 1);
    NVN(BufferBuilderSetDevice, &builder, &device), NVN(BufferBuilderSetDefaults, &builder), NVN(BufferBuilderSetStorage, &builder, &apart, 0x100ull, 0x100ull);
    CHECK(NVN(BufferInitialize, &inside, &builder) == 1 && NVN(BufferGetAddress, &inside) == (u64)room + SIZE + 0x100);
    CHECK(!NVN(BufferMap, &inside) && !NVN(MemoryPoolMap, &apart) && NVN(MemoryPoolMap, &draw_pool) == (u64)room);
    for (int i = 0; i < 64; i++) given[i] = 1000 + i;
    ((u32 *)(room + DATA))[1] = 0, *(u32 *)(room + DATA + 0x80) = 5;
    *(u64 *)(room + DATA + 0x90) = (u64)room + DATA + 0x600, *(volatile u32 *)(room + DATA + 0x600) = 0, *(volatile u32 *)(room + DATA + 0x604) = 100;
    for (int i = 0; i < 3; i++) ((u32 *)(room + DATA + 0x500))[i] = 1 + (i == 0) * 2;
    NVN(TexturePoolRegisterImage, &names, 300, &whole, 0ull);
    record(), CMD(SetTexturePool, &names), CMD(SetSamplerPool, &samplers), CMD(ClearTexture, &whole, 0ull, (const int[6]){0, 0, 0, 32, 8, 1}, (const float[4]){0, 0, 0, 0}, 15);
    CMD(CopyBufferToBuffer, given, there, 256ull, 0), CMD(ClearBuffer, there + 0x100, 256ull, 7);
    CMD(BindStorageBuffer, 5, 0, there, 256ull), CMD(BindStorageBuffer, 5, 1, there + 0x100, 256ull), CMD(BindUniformBuffer, 5, 0, room + DATA + 0x80, 0x40ull);
    CMD(BindImage, 5, 0, NVN(DeviceGetImageHandle, &device, 300)), CMD(BindProgram, &compute, 0x20u);
    CMD(DispatchComputeIndirect, room + DATA + 0x500), CMD(Barrier, 4), CMD(CopyBufferToBuffer, there + 0x100, out_at(0), 256ull, 0), take(&whole, 32, 8, 1), run();
    print("through an address in memory: ", *(volatile u32 *)(room + DATA + 0x600));
    print("counted through an address in memory: ", *(volatile u32 *)(room + DATA + 0x604));
    for (int i = 0; i < 24; i++) {
        CHECK(out_at(0)[i] == 1005 + i && ((unsigned short *)out_at(0))[48 + i] == (0x4000 | i));
        CHECK(out_at(0)[36 + i] == 0xFFFFFF00 + ((1000 + i) & 255));
    }
    for (int i = 60; i < 64; i++) CHECK(out_at(0)[i] == 1000 + i);
    PIXEL(1, 32, 7, 2, 0xFFFF0017), PIXEL(1, 32, 0, 1, 0xFFFF0008), PIXEL(1, 32, 8, 1, 0);
    CHECK(given[0x4000 + 64] == 1005);  // (where the virtual memory really is)

    // Two textures over the same memory: what is drawn to the one is in the other, also in another format
    static Object same;
    const u64 before = next_texture;
    next_texture = NVN(TextureGetTextureAddress, &second) - (u64)room;
    picture(&same, 0x28, 64, 32, 1, 0, 0), next_texture = before;
    record(), inputs(), target(&second, 0, 0), area(64, 32), clear(0, 0, 0, 0), CMD(BindProgram, &plain, 0x1Fu), CMD(DrawArrays, 4, red, 6), take(&same, 64, 32, 0), clear(0, 1, 0, 1), take(&same, 64, 32, 1), run();
    PIXEL(0, 64, 0, 0, 0xFF0000FF), PIXEL(0, 64, 40, 20, 0), PIXEL(1, 64, 0, 0, 0xFF00FF00);

    // 9. One picture on the display
    CHECK(!display_open(&builder.space[0]) && !layer_open(&layer.space[0], builder.space[0], 0) && !window_of(&layer.space[1], layer.space[0]));
    const u64 shown_[1] = {(u64)&canvas};
    NVN(WindowBuilderSetDevice, &builder, &device), NVN(WindowBuilderSetDefaults, &builder), NVN(WindowBuilderSetNativeWindow, &builder, layer.space[1]), NVN(WindowBuilderSetTextures, &builder, 1, shown_);
    CHECK(NVN(WindowInitialize, &window, &builder) == 1);
    record(), inputs(), target(&canvas, 0, 0), area(64, 32), clear(0, 0, 1, 1), CMD(BindProgram, &plain, 0x1Fu), CMD(DrawArrays, 4, red, 6), run();
    NVN(QueuePresentTexture, &draw_queue, &window, 0);
    if (in_window) { shown_window = &window; return; }
    // A frame that is written down (--story=1): a pass with depth, a computation, a copy
    record(), inputs(), target(&canvas, 0, &depth), area(64, 32), clear(0, 0, 1, 1), clear_depth(1, 0), CMD(BindProgram, &plain, 0x1Fu), CMD(DrawArrays, 4, red, 6);
    CMD(CopyTextureToTexture, &canvas, 0ull, (const int[6]){0, 0, 0, 64, 32, 1}, &second, 0ull, (const int[6]){0, 0, 0, 64, 32, 1}, 0);
    CMD(BindStorageBuffer, 5, 0, there, 256ull), CMD(BindStorageBuffer, 5, 1, there + 0x100, 256ull), CMD(BindUniformBuffer, 5, 0, room + DATA + 0x80, 0x40ull);
    CMD(BindImage, 5, 0, NVN(DeviceGetImageHandle, &device, 300)), CMD(BindProgram, &compute, 0x20u), CMD(DispatchCompute, 3, 1, 1);
    // and a pass that leaves what is not a number, in this frame and in the ones after it, in which its shader is followed step by step
    picture(&odd, 0x29, 64, 32, 1, 0, 0), picture(&one, 0x29, 1, 1, 1, 0, 0);
    NVN(TexturePoolRegisterImage, &names, 301, &one, 0ull);
    for (int i = 0; i < 2; i++) scale[0x140 / 4 + i] = 2;
    CMD(BindImage, 5, 0, NVN(DeviceGetImageHandle, &device, 301)), CMD(BindProgram, &broken_compute, 0x20u);
    for (int i = 0; i < 3; i++) CMD(BindUniformBuffer, 5, 0, room + DATA + (i < 2 ? 0x100 : 0), 0x80ull), CMD(DispatchCompute, 1, 1, 1);  // (a number twice)
    for (int i = 0; i < 5; i++) {
        if (i) record(), inputs();
        CMD(BindUniformBuffer, 1, 0, room + DATA, 0x100ull), target(&odd, 0, 0), area(64, 32), CMD(BindProgram, &broken, 0x1Fu), CMD(DrawArrays, 4, all_green, 6), run();
        NVN(QueuePresentTexture, &draw_queue, &window, 0);
    }
    NVN(TextureFinalize, &small), NVN(MemoryPoolFinalize, &far), NVN(MemoryPoolFinalize, &apart);
}
