// Maxwell instructions that LASRecomp's translator lacks and FC 26's shaders use. Becomes part of its translate.c: tests/support/runtime_build.py
// puts it into the build folder's copy. Encodings: Mesa's NAK compiler, src/nouveau/compiler/nak/sm50.rs (MIT).
//
// Textures and images named by a register ("bindless"). The number comes from the constant buffer with the draw's bindings, so the runtime
// makes it: bits 0-17 the place in the texture pool, bit 18 a buffer and not a 1D texture, bit 19 a format of whole numbers, bits 20-31 the
// place in the sampler pool. In Vulkan each pool is a set of descriptor arrays, one per kind of view. Descriptor set 3:
enum {
    X_FLOAT = 0,     // + TEXTYPE_*: sampled images whose texels are read as floats
    X_WHOLE = 8,     // + TEXTYPE_*: the same as whole numbers
    X_SAMPLER = 16,
    X_IMAGE = 17,    // + place in x_dims: storage images, floats
    X_IMAGE_WHOLE = 23,
    X_IMAGE_RAW = 29,  // one unsigned number per 8, 16 or 32 bits of the texel, whatever its format
};
static const char *const x_kinds[8] = {"1D", "2D", "3D", "Cube", "2DArray", "CubeArray", "1DArray", "Buffer"};
static const char *const x_dims[6] = {"1D", "Buffer", "1DArray", "2D", "2DArray", "3D"};

static bool x_zero_wins(Ctx *c, uint64_t marked) {
    if (!c->glsl || !marked) return false;
    return c->x_zero = true;
}
static void x_declare(Ctx *c, Str *s) {
    if (c->x_zero)
        sp(s, "float x_mulz(float a, float b) { return a == 0.0f || b == 0.0f ? 0.0f : a * b; }\n"
              "float x_fmaz(float a, float b, float d) { return a == 0.0f || b == 0.0f ? 0.0f + d : fma(a, b, d); }\n");
    for (int i = 0; i < 8; i++) {
        if (c->x_float >> i & 1) sp(s, "layout(set = 3, binding = %d) uniform texture%s xt%d[];\n", X_FLOAT + i, x_kinds[i], i);
        if (c->x_whole >> i & 1) sp(s, "layout(set = 3, binding = %d) uniform utexture%s xu%d[];\n", X_WHOLE + i, x_kinds[i], i);
    }
    if (c->x_sampler) sp(s, "layout(set = 3, binding = %d) uniform sampler xs[];\n", X_SAMPLER);
    if (c->x_compare) sp(s, "layout(set = 3, binding = %d) uniform samplerShadow xc[];\n", X_SAMPLER);
    for (int i = 0; i < 6; i++) {
        if (c->x_image >> i & 1)
            sp(s, "layout(set = 3, binding = %d) uniform image%s xi%d[];\nlayout(set = 3, binding = %d) uniform uimage%s xw%d[];\n",
               X_IMAGE + i, x_dims[i], i, X_IMAGE_WHOLE + i, x_dims[i], i);
        if (c->x_raw >> i & 1) sp(s, "layout(set = 3, binding = %d) uniform uimage%s xr%d[];\n", X_IMAGE_RAW + i, x_dims[i], i);
        if (c->x_atomic >> i & 1) sp(s, "layout(set = 3, binding = %d, r32ui) uniform uimage%s xa%d[];\n", X_IMAGE_RAW + i, x_dims[i], i);
    }
    if (c->x_shared) sp(s, "shared uint smem[%u];\n", X_SHARED_WORDS);
    if (c->x_memory) {
        // Memory by address: the buffers bound for the draw (y...), then all memory that the card can use in place (x...), which is in order and
        // has no overlaps. yn = how many, how many, where a miss is noted (0: nowhere); xa[i] = the program's address, size; xb[i] = the graphics card's address.
        const char *const w = c->x_memory_store ? "" : "readonly ";
        const int set = c->stage == STAGE_FRAGMENT ? 1 : 0;
        sp(s, "layout(buffer_reference, std430, buffer_reference_align = 4) %sbuffer XWord { uint w; };\n"
              "layout(buffer_reference, std430, buffer_reference_align = 4) buffer XNote { uint n, lo, hi, size; };\n"
              "layout(std140, set = %d, binding = %d) uniform XBound { uvec4 yn; uvec4 ya[%d]; uvec4 yb[%d]; };\n"
              "layout(std140, set = %d, binding = %d) uniform XRanges { uvec4 xa[%d]; uvec4 xb[%d]; };\n"
              "uint64_t x_at(uint64_t a, uint n) {\n"
              "  for (uint i = 0u; i < yn.x; i++) { uint64_t o = a - packUint2x32(ya[i].xy); if (o + uint64_t(n) <= uint64_t(ya[i].z)) return packUint2x32(yb[i].xy) + o; }\n"
              "  uint lo = 0u, hi = yn.y;\n"
              "  while (lo < hi) { uint i = (lo + hi) >> 1; if (packUint2x32(xa[i].xy) <= a) lo = i + 1u; else hi = i; }\n"
              "  if (lo > 0u) { uint64_t o = a - packUint2x32(xa[lo - 1u].xy); if (o + uint64_t(n) <= uint64_t(xa[lo - 1u].z)) return packUint2x32(xb[lo - 1u].xy) + o; }\n",
           w, set, X_BOUND, X_BOUND_MOST, X_BOUND_MOST, set, X_RANGES, X_RANGES_MOST, X_RANGES_MOST);
        if (c->stage == STAGE_COMPUTE)
            sp(s, "  XNote m = XNote(packUint2x32(yn.zw)); if (yn.z != 0u && m.n == 0u) { m.lo = uint(a); m.hi = uint(a >> 32); m.size = n; m.n = 1u; }\n");
        sp(s, "  return uint64_t(0);\n}\n");
    }
}

static void x_extensions(Ctx *c, Str *s) {
    if (c->x_memory) sp(s, "#extension GL_EXT_buffer_reference : require\n");
    if (c->x_float | c->x_whole | c->x_image | c->x_raw | c->x_atomic)
        sp(s, "#extension GL_EXT_nonuniform_qualifier : require\n#extension GL_EXT_samplerless_texture_functions : require\n");
    if (c->x_image | c->x_raw) sp(s, "#extension GL_EXT_shader_image_load_formatted : require\n");
    if (c->x_compare) sp(s, "#extension GL_EXT_texture_shadow_lod : require\n");
    if (c->x_vote) sp(s, "#extension GL_KHR_shader_subgroup_vote : require\n#extension GL_KHR_shader_subgroup_ballot : require\n");
}

// The components of uvec4 q that the mask selects, into registers from d on.
static void x_results(Ctx *c, int d, uint32_t mask) {
    for (int i = 0, n = 0; i < 4; i++) {
        if (!(mask >> i & 1)) continue;
        const int r = d == RZ || d + n >= RZ ? RZ : d + n;
        n++;
        if (r != RZ) { c->reg_used[r] = 1; sp(&c->body, "      r%d = q[%d];\n", r, i); }
    }
}

// TEX.B and TLD4.B. At register b on: the number, then level or bias, offsets, and the depth to compare with, as far as there are any.
static void x_texture(Ctx *c, uint64_t w, bool gather) {
    const int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), target = (int)bits(w, 29, 2);
    const bool array = bits(w, 28, 1), compare = bits(w, 50, 1);
    const uint32_t mask = (uint32_t)bits(w, 31, 4);
    static const uint8_t types[4][2] = {{TEXTYPE_1D, TEXTYPE_1D_ARRAY}, {TEXTYPE_2D, TEXTYPE_2D_ARRAY}, {TEXTYPE_3D, TEXTYPE_3D}, {TEXTYPE_CUBE, TEXTYPE_CUBE_ARRAY}};
    const int type = types[target][array], n = target == 0 ? 1 : target == 1 ? 2 : 3;
    int offsets = gather ? (int)bits(w, 36, 2) : (int)bits(w, 36, 1), mode = gather ? 0 : (int)bits(w, 37, 3);  // 0 implicit, 1 zero, 2 bias, 3 level
    int next = (int)bits(w, 20, 8);
    if ((target == 2 && (array || compare)) || (gather && (target == 0 || target == 2)) || (offsets && target == 3) || mode == 4 || mode == 5 || offsets == 3 ||
        (!gather && bits(w, 40, 1)) || bits(w, 35, 1)) {
        fail(c, "bindless texture instruction of a kind not handled (dimension %d, array %d, compare %d, offsets %d, level %d)", target, array, compare, offsets, mode);
        return;
    }
    if (mode >= 6) mode -= 4;  // (.LBA, .LLA)
    if (c->stage != STAGE_FRAGMENT && mode != 3) mode = 1;  // (no neighbours to take a level from)
    char at[200], level[40] = "0.0f", ref[40] = "", by[2][16];
    const char *const number = R(next); next++;
    if (mode >= 2) { sprintf(level, "%s", F(R(next))); next++; }
    for (int i = 0; i < offsets; i++) { sprintf(by[i], "%s", R(next)); next++; }
    if (compare) { sprintf(ref, "%s", F(R(next))); next++; }
    const int first = a == RZ ? RZ : a + array;
    if (n == 1) sprintf(at, "%s", F(R(first)));
    else if (n == 2) sprintf(at, "vec2(%s, %s)", F(R(first)), F(R(first == RZ ? RZ : first + 1)));
    else sprintf(at, "vec3(%s, %s, %s)", F(R(first)), F(R(first == RZ ? RZ : first + 1)), F(R(first == RZ ? RZ : first + 2)));
    if (compare) c->x_compare = true; else c->x_sampler = true;
    c->x_float |= 1u << type;
    sp(&c->body, "    { uint h = %s; %s p = %s; uvec4 q;\n", number, n == 1 ? "float" : n == 2 ? "vec2" : "vec3", at);
    char texture[2][160], whole[8], place[60];
    for (int k = 0; k < 2; k++)
        sprintf(texture[k], "%ssampler%s%s(%s%d[nonuniformEXT(h & 0x3FFFFu)], %s[nonuniformEXT(h >> 20)])", k ? "u" : "", x_kinds[type], compare ? "Shadow" : "",
                k ? "xu" : "xt", type, compare ? "xc" : "xs");
    sprintf(whole, "vec%d", n + array);
    sprintf(place, array ? "%s(p, float(%s & 0xFFFFu))" : "p", whole, R(a));
    if (gather) {
        // Depth, and stencil or other whole numbers: read without a filter, so the kind of format matters
        const int part = (int)bits(w, 38, 2);
        const bool both = !compare;
        if (both) c->x_whole |= 1u << type;
        for (int k = 0; k <= both; k++) {
            if (both) sp(&c->body, k ? "      } else {\n" : "      if ((h & 0x80000u) == 0u) {\n");
            const char *const wrap = k ? "" : "floatBitsToUint";
            char last[60];
            if (compare) sprintf(last, ", %s", ref);
            if (offsets == 2) {  // four offsets, one for each result
                for (int i = 0; i < 4; i++) {
                    char o[140];
                    sprintf(o, "ivec2(bitfieldExtract(int(%s), %d, 6), bitfieldExtract(int(%s), %d, 6))", by[i / 2], i % 2 * 16, by[i / 2], i % 2 * 16 + 8);
                    if (compare) sp(&c->body, "      q[%d] = floatBitsToUint(textureGatherOffset(%s, %s%s, %s).w);\n", i, texture[0], place, last, o);
                    else sp(&c->body, "      q[%d] = %s(textureGatherOffset(%s, %s, %s, %d).w);\n", i, wrap, texture[k], place, o, part);
                }
            } else if (offsets) {
                char o[140];
                sprintf(o, "ivec2(bitfieldExtract(int(%s), 0, 6), bitfieldExtract(int(%s), 8, 6))", by[0], by[0]);
                if (compare) sp(&c->body, "      q = floatBitsToUint(textureGatherOffset(%s, %s%s, %s));\n", texture[0], place, last, o);
                else sp(&c->body, "      q = %s(textureGatherOffset(%s, %s, %s, %d));\n", wrap, texture[k], place, o, part);
            } else if (compare) sp(&c->body, "      q = floatBitsToUint(textureGather(%s, %s%s));\n", texture[0], place, last);
            else sp(&c->body, "      q = %s(textureGather(%s, %s, %d));\n", wrap, texture[k], place, part);
        }
        if (both) sp(&c->body, "      }\n");
    } else {
        if (offsets) {  // (offsets known only at run time: moved by whole texels of the level)
            const char *const l = mode == 3 ? "int(max(lod_, 0.0f))" : "0";
            if (mode == 3) sp(&c->body, "      float lod_ = %s;\n", level);
            if (n == 1) sp(&c->body, "      p += float(bitfieldExtract(int(%s), 0, 4)) / float(textureSize(%s, %s)%s);\n", by[0], texture[0], l, array ? ".x" : "");
            else if (n == 2) sp(&c->body, "      p += vec2(bitfieldExtract(int(%s), 0, 4), bitfieldExtract(int(%s), 4, 4)) / vec2(textureSize(%s, %s)%s);\n",
                                by[0], by[0], texture[0], l, array ? ".xy" : "");
            else sp(&c->body, "      p += vec3(bitfieldExtract(int(%s), 0, 4), bitfieldExtract(int(%s), 4, 4), bitfieldExtract(int(%s), 8, 4)) / vec3(textureSize(%s, %s));\n",
                    by[0], by[0], by[0], texture[0], l);
        }
        char where[200], more[60] = "";
        const char *const call = mode == 1 || mode == 3 ? "textureLod" : "texture";
        if (mode) sprintf(more, ", %s", level);
        if (!compare) sprintf(where, "%s%s", place, more);
        else if (type == TEXTYPE_CUBE_ARRAY) sprintf(where, "%s, %s%s", place, ref, more);
        else sprintf(where, type == TEXTYPE_1D ? "vec3(%s, 0.0f, %s)%s" : type == TEXTYPE_1D_ARRAY || type == TEXTYPE_2D ? "vec3(%s, %s)%s" : "vec4(%s, %s)%s", place, ref, more);
        sp(&c->body, compare ? "      q = uvec4(floatBitsToUint(%s(%s, %s)));\n" : "      q = floatBitsToUint(%s(%s, %s));\n", call, texture[0], where);
    }
    x_results(c, d, mask);
    sp(&c->body, "    }\n");
}

// TLD: one texel by whole numbers, without a sampler. The texture's number is at a place in c2 (what the bits 36 to 48 name, in words) or, with
// .B, in a register. Unlike the instruction's short form (TLDS), the game uses it for textures that are bound apart from samplers.
static void x_fetch(Ctx *c, uint64_t w) {
    const bool named = bits(w, 56, 1), array = bits(w, 28, 1), level = bits(w, 55, 1);
    const int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), target = (int)bits(w, 29, 2);
    int more = (int)bits(w, 20, 8);
    if (target == 3 || (target == 2 && array) || bits(w, 35, 1) || bits(w, 50, 1)) {
        fail(c, "TLD of a kind not handled (dimension %d, array %d, offsets %d, samples %d)", target, array, (int)bits(w, 35, 1), (int)bits(w, 50, 1));
        return;
    }
    static const uint8_t types[3][2] = {{TEXTYPE_1D, TEXTYPE_1D_ARRAY}, {TEXTYPE_2D, TEXTYPE_2D_ARRAY}, {TEXTYPE_3D, TEXTYPE_3D}};
    const int type = types[target][array], n = target + 1, first = a == RZ ? RZ : a + array;
    char number[256], at[160], lod[40] = "0", last[24] = "";
    if (named) { snprintf(number, sizeof number, "%s", R(more)); more = more == RZ ? RZ : more + 1; }
    else cbuf_ref(c, 2, bits(w, 36, 13) * 4, NULL, number);
    if (level) snprintf(lod, sizeof lod, "int(%s)", R(more));
    if (array) snprintf(last, sizeof last, ", int(%s & 0xFFFFu)", R(a));
    const char *const x = R(first), *const y = R(first == RZ ? RZ : first + 1), *const z = R(first == RZ ? RZ : first + 2);
    if (n == 1) snprintf(at, sizeof at, array ? "ivec2(int(%s)%s)" : "int(%s)%s", x, last);
    else if (n == 2) snprintf(at, sizeof at, "ivec%d(int(%s), int(%s)%s)", 2 + array, x, y, last);
    else snprintf(at, sizeof at, "ivec3(int(%s), int(%s), int(%s))", x, y, z);
    c->x_float |= 1u << type, c->x_whole |= 1u << type;
    sp(&c->body, "    { uint h = %s; uvec4 q;\n", number);
    if (type == TEXTYPE_1D) {  // (a buffer is a texture with one dimension, too)
        c->x_float |= 1u << TEXTYPE_BUFFER, c->x_whole |= 1u << TEXTYPE_BUFFER;
        sp(&c->body, "      if ((h & 0x40000u) != 0u) q = (h & 0x80000u) == 0u ? floatBitsToUint(texelFetch(xt%d[nonuniformEXT(h & 0x3FFFFu)], %s)) : texelFetch(xu%d[nonuniformEXT(h & 0x3FFFFu)], %s);\n      else",
           TEXTYPE_BUFFER, at, TEXTYPE_BUFFER, at);
    }
    sp(&c->body, "      q = (h & 0x80000u) == 0u ? floatBitsToUint(texelFetch(xt%d[nonuniformEXT(h & 0x3FFFFu)], %s, %s)) : texelFetch(xu%d[nonuniformEXT(h & 0x3FFFFu)], %s, %s);\n",
       type, at, lod, type, at, lod);
    x_results(c, d, (uint32_t)bits(w, 31, 4));
    sp(&c->body, "    }\n");
}

// TXD: a texture with the steps of the place from one pixel to the next given, x and y in turn. Its number is in a register or in c2, as for TLD.
static void x_steps(Ctx *c, uint64_t w) {
    const bool named = bits(w, 54, 1), array = bits(w, 28, 1);
    const int d = (int)bits(w, 0, 8), target = (int)bits(w, 29, 2), n = target == 0 ? 1 : target == 1 ? 2 : 3, by = (int)bits(w, 20, 8);
    int a = (int)bits(w, 8, 8);
    if ((target >= 2 && array) || bits(w, 35, 1)) { fail(c, "TXD of a kind not handled (dimension %d, array %d, offsets %d)", target, array, (int)bits(w, 35, 1)); return; }
    static const uint8_t types[4][2] = {{TEXTYPE_1D, TEXTYPE_1D_ARRAY}, {TEXTYPE_2D, TEXTYPE_2D_ARRAY}, {TEXTYPE_3D}, {TEXTYPE_CUBE}};
    const int type = types[target][array];
    char number[256], v[3][3][24], part[3][100], last[60] = "";
    if (named) { snprintf(number, sizeof number, "%s", R(a)); a = a == RZ ? RZ : a + 1; }
    else cbuf_ref(c, 2, bits(w, 36, 13) * 4, NULL, number);
    for (int i = 0; i < n; i++) {
        snprintf(v[0][i], sizeof v[0][i], "%s", F(R(a == RZ ? RZ : a + i)));
        for (int k = 0; k < 2; k++) snprintf(v[1 + k][i], sizeof v[1 + k][i], "%s", F(R(by == RZ ? RZ : by + 2 * i + k)));
    }
    for (int k = 0; k < 3; k++) {
        if (n == 1) snprintf(part[k], sizeof part[k], "%s", v[k][0]);
        else snprintf(part[k], sizeof part[k], n == 2 ? "vec2(%s, %s)" : "vec3(%s, %s, %s)", v[k][0], v[k][1], v[k][2]);
    }
    if (array) snprintf(last, sizeof last, ", float(%s & 0xFFFFu))", R(a == RZ ? RZ : a + n));
    c->x_sampler = true, c->x_float |= 1u << type;
    sp(&c->body, "    { uint h = %s; uvec4 q = floatBitsToUint(textureGrad(sampler%s(xt%d[nonuniformEXT(h & 0x3FFFFu)], xs[nonuniformEXT(h >> 20)]), %s%s%s, %s, %s));\n",
       number, x_kinds[type], type, !array ? "" : n == 1 ? "vec2(" : "vec3(", part[0], last, part[1], part[2]);
    x_results(c, d, (uint32_t)bits(w, 31, 4));
    sp(&c->body, "    }\n");
}

// The program's address that a register names, or with `wide` two.
static void x_address(Ctx *c, int a, bool wide, long long offset, char *at) {
    if (a == RZ) sprintf(at, "uint64_t(%uu)", (uint32_t)offset);
    else if (wide) sprintf(at, "packUint2x32(uvec2(%s, %s)) + uint64_t(int64_t(%lld))", R(a), R(a + 1), offset);
    else sprintf(at, "uint64_t(%s) + uint64_t(int64_t(%lld))", R(a), offset);
}

// LDG, STG: memory by address
static void x_memory(Ctx *c, uint64_t w) {
    const int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8), size = (int)bits(w, 48, 3);
    const bool store = bits(w, 51, 1);
    const int words = size == 5 ? 2 : size >= 6 ? 4 : 1, width = size < 2 ? 8 : 16;
    char at[200];
    x_address(c, a, bits(w, 45, 1), (long long)sbits(w, 20, 24), at);
    c->x_memory = true;
    if (store) c->x_memory_store = true;
    sp(&c->body, "    { uint64_t m = x_at(%s, %du); uvec4 q = uvec4(0u);\n", at, size < 2 ? 1 : size < 4 ? 2 : words * 4);
    if (size < 4) sp(&c->body, "      uint s = uint(m) & 3u; s *= 8u; m &= ~uint64_t(3);\n");
    sp(&c->body, "      if (m != uint64_t(0)) {\n");
    if (store && size < 4)
        sp(&c->body, "        atomicAnd(XWord(m).w, ~(0x%xu << s)); atomicOr(XWord(m).w, (%s & 0x%xu) << s);\n", (1u << width) - 1, R(d), (1u << width) - 1);
    else for (int k = 0; k < words; k++)
        sp(&c->body, store ? "        XWord(m + uint64_t(%d)).w = %s;\n" : "        q[%d] = XWord(m + uint64_t(%s)).w;\n", store ? k * 4 : k,
           store ? R(d == RZ ? RZ : d + k) : k == 0 ? "0" : k == 1 ? "4" : k == 2 ? "8" : "12");
    if (!store && size < 4) sp(&c->body, size & 1 ? "        q.x = uint(bitfieldExtract(int(q.x), int(s), %d));\n" : "        q.x = bitfieldExtract(q.x, int(s), %d);\n", width);
    sp(&c->body, "      }\n");
    if (!store) x_results(c, d, (1u << words) - 1);
    sp(&c->body, "    }\n");
}

// Where in an image: its registers begin at a.
static void x_place(Ctx *c, int dim, int a, char *out) {
    const char *const x = R(a), *const y = R(a == RZ ? RZ : a + 1), *const z = R(a == RZ ? RZ : a + 2);
    if (dim < 2) sprintf(out, "int(%s)", x);
    else if (dim < 4) sprintf(out, dim == 2 ? "ivec2(%s, %s & 0xFFFFu)" : "ivec2(%s, %s)", x, y);
    else sprintf(out, dim == 4 ? "ivec3(%s, %s, %s & 0xFFFFu)" : "ivec3(%s, %s, %s)", x, y, z);
}

static const char *const x_atomics[9] = {"Add", "Min", "Max", NULL, NULL, "And", "Or", "Xor", "Exchange"};

static bool x_instruction(Ctx *c, uint64_t w) {
    const int d = (int)bits(w, 0, 8), a = (int)bits(w, 8, 8);
    const uint32_t op = (uint32_t)(w >> 48);
    char at[100];
    if ((op & 0xFFF8) == 0xDEB8 || (op & 0xFFF8) == 0xDEF8) {
        x_texture(c, w, (op & 0xFFF8) == 0xDEF8);
    } else if ((op & 0xFE78) == 0xDC38) {
        x_fetch(c, w);
    } else if ((op & 0xFFB8) == 0xDE38) {
        x_steps(c, w);
    } else if ((op & 0xFF00) == 0xED00) {  // ATOM: a word of memory by address
        const int kind = (int)bits(w, 49, 3), what = (int)bits(w, 52, 4);
        if (kind > 1 || what > 8 || !x_atomics[what] || (kind == 1 && (what == 1 || what == 2))) { fail(c, "atomic %d of type %d", what, kind); return true; }
        char by[200];
        x_address(c, a, bits(w, 48, 1), (long long)sbits(w, 28, 20), by);
        c->x_memory = c->x_memory_store = true;
        sp(&c->body, "    { uint64_t m = x_at(%s, 4u); uint q = 0u;\n      if (m != uint64_t(0)) q = atomic%s(XWord(m).w, %s);\n", by, x_atomics[what], R((int)bits(w, 20, 8)));
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = q;\n", d); }
        sp(&c->body, "    }\n");
    } else if ((op & 0xFFC8) == 0xEB00) {  // SULD, SUST with a number from a register
        const int dim = (int)bits(w, 33, 3);
        const bool raw = bits(w, 52, 1), store = bits(w, 53, 1);
        if (dim > 5) { fail(c, "image of dimension %d", dim); return true; }
        x_place(c, dim, a, at);
        sp(&c->body, "    { uint h = %s; uvec4 q = uvec4(0u);\n", R((int)bits(w, 39, 8)));
        if (raw) {
            const int size = (int)bits(w, 20, 3), words = size == 5 ? 2 : size == 6 ? 4 : 1;
            if (bits(w, 23, 1) || size > 6) { fail(c, "raw image access by bytes"); return true; }
            c->x_raw |= 1u << dim;
            if (store) {
                for (int i = 0; i < words; i++) sp(&c->body, "      q[%d] = %s;\n", i, R(d == RZ ? RZ : d + i));
                sp(&c->body, "      imageStore(xr%d[nonuniformEXT(h & 0x3FFFFu)], %s, q);\n", dim, at);
            } else {
                sp(&c->body, "      q = imageLoad(xr%d[nonuniformEXT(h & 0x3FFFFu)], %s);\n", dim, at);
                if (size == 1 || size == 3) sp(&c->body, "      q.x = uint(bitfieldExtract(int(q.x), 0, %d));\n", size == 1 ? 8 : 16);
                x_results(c, d, (1u << words) - 1);
            }
        } else {
            const uint32_t mask = (uint32_t)bits(w, 20, 4);
            c->x_image |= 1u << dim;
            if (store) {
                for (int i = 0, n = 0; i < 4; i++)
                    if (mask >> i & 1) { sp(&c->body, "      q[%d] = %s;\n", i, R(d == RZ ? RZ : d + n)); n++; }
                sp(&c->body, "      if ((h & 0x80000u) == 0u) imageStore(xi%d[nonuniformEXT(h & 0x3FFFFu)], %s, uintBitsToFloat(q));\n"
                             "      else imageStore(xw%d[nonuniformEXT(h & 0x3FFFFu)], %s, q);\n", dim, at, dim, at);
            } else {
                sp(&c->body, "      if ((h & 0x80000u) == 0u) q = floatBitsToUint(imageLoad(xi%d[nonuniformEXT(h & 0x3FFFFu)], %s));\n"
                             "      else q = imageLoad(xw%d[nonuniformEXT(h & 0x3FFFFu)], %s);\n", dim, at, dim, at);
                x_results(c, d, mask);
            }
        }
        sp(&c->body, "    }\n");
    } else if ((op & 0xFFF8) == 0xEA70) {  // SUATOM
        const int dim = (int)bits(w, 33, 3), kind = (int)bits(w, 36, 3), what = (int)bits(w, 29, 4);
        if (dim > 5 || kind > 1 || what > 8 || !x_atomics[what] || (kind == 1 && (what == 1 || what == 2)) || bits(w, 28, 1)) {
            fail(c, "image atomic %d of type %d, dimension %d", what, kind, dim);
            return true;
        }
        c->x_atomic |= 1u << dim;
        x_place(c, dim, a, at);
        sp(&c->body, "    { uint h = %s; uint q = imageAtomic%s(xa%d[nonuniformEXT(h & 0x3FFFFu)], %s, %s);\n", R((int)bits(w, 39, 8)), x_atomics[what], dim, at, R((int)bits(w, 20, 8)));
        if (d != RZ) sp(&c->body, "      %s = q;\n", R(d));
        sp(&c->body, "    }\n");
    } else if ((op & 0xFFE8) == 0xEF48) {  // LDS, STS: memory that a group of a compute shader shares
        const int size = (int)bits(w, 48, 3), words = size == 5 ? 2 : size == 6 ? 4 : 1, width = size < 2 ? 8 : 16;
        if (c->stage != STAGE_COMPUTE || size > 6) { fail(c, "shared memory outside a compute shader, or of size %d", size); return true; }
        c->x_shared = true;
        sp(&c->body, "    { uint m = %s + 0x%xu, i = (m >> 2) & %uu, s = (m & 3u) * 8u;\n", R(a), (uint32_t)bits(w, 20, 24), X_SHARED_WORDS - 1);
        if (op & 0x10) {
            if (size < 4)
                sp(&c->body, "      atomicAnd(smem[i], ~(0x%xu << s)); atomicOr(smem[i], (%s & 0x%xu) << s);\n", (1u << width) - 1, R(d), (1u << width) - 1);
            else for (int k = 0; k < words; k++)
                sp(&c->body, "      smem[(i + %du) & %uu] = %s;\n", k, X_SHARED_WORDS - 1, R(d == RZ ? RZ : d + k));
        } else {
            sp(&c->body, "      uvec4 q = uvec4(0u);\n");
            if (size < 4) sp(&c->body, size & 1 ? "      q.x = uint(bitfieldExtract(int(smem[i]), int(s), %d));\n" : "      q.x = bitfieldExtract(smem[i], int(s), %d);\n", width);
            else for (int k = 0; k < words; k++) sp(&c->body, "      q[%d] = smem[(i + %du) & %uu];\n", k, k, X_SHARED_WORDS - 1);
            x_results(c, d, (1u << words) - 1);
        }
        sp(&c->body, "    }\n");
    } else if ((op & 0xFF00) == 0xEC00) {  // ATOMS: the same memory, one word at once
        const int kind = (int)bits(w, 28, 2), what = (int)bits(w, 52, 4);
        if (c->stage != STAGE_COMPUTE || kind > 1 || what > 8 || !x_atomics[what] || (kind == 1 && (what == 1 || what == 2))) {
            fail(c, "shared atomic %d of type %d", what, kind);
            return true;
        }
        c->x_shared = true;
        sp(&c->body, "    { uint q = atomic%s(smem[((%s + 0x%xu) >> 2) & %uu], %s);\n", x_atomics[what], R(a), (uint32_t)bits(w, 30, 22) * 4, X_SHARED_WORDS - 1, R((int)bits(w, 20, 8)));
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = q;\n", d); }
        sp(&c->body, "    }\n");
    } else if ((op & 0xFFF8) == 0x5BD8 || (op & 0xFC00) == 0x1800) {  // LEA.HI: the upper word of a 64-bit number moved to the left, and another added
        const bool constant = (op & 0xFC00) == 0x1800;  // (the other from a constant buffer)
        const int scale = constant ? (int)bits(w, 51, 5) : (int)bits(w, 28, 5);
        char other[256];
        if (constant) cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, other);
        else snprintf(other, sizeof other, "%s", R((int)bits(w, 20, 8)));
        if (bits(w, constant ? 57 : 38, 1) || bits(w, 47, 1) || bits(w, 48, 3) != PT) { fail(c, "LEA.HI with a carry or a condition"); return true; }
        sp(&c->body, "    { uint64_t v = packUint2x32(uvec2(%s, %s));\n", R(a), R((int)bits(w, 39, 8)));
        if (bits(w, constant ? 56 : 37, 1)) sp(&c->body, "      v = ~v + uint64_t(1);\n");
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "      r%d = %s + uint(v >> %d);\n", d, other, scale ? 32 - scale : 0); }
        sp(&c->body, "    }\n");
    } else if ((op & 0xFFF8) == 0x5BD0 || (op & 0xFFF8) == 0x4BD0 || (op & 0xFEF8) == 0x36D0) {  // LEA: a number moved to the left, and another added
        char other[256];
        if (op >> 12 == 5) snprintf(other, sizeof other, "%s", R((int)bits(w, 20, 8)));
        else if (op >> 12 == 4) cbuf_ref(c, (int)bits(w, 34, 5), bits(w, 20, 14) * 4, NULL, other);
        else snprintf(other, sizeof other, "0x%xu", (uint32_t)bits(w, 20, 19) | (bits(w, 56, 1) ? 0xFFF80000u : 0));
        if (bits(w, 46, 2) || bits(w, 48, 3) != PT) { fail(c, "LEA with a carry or a condition"); return true; }
        if (d != RZ) { c->reg_used[d] = 1; sp(&c->body, "    r%d = ((%s%s) << %d) + %s;\n", d, bits(w, 45, 1) ? "0u - " : "", R(a), (int)bits(w, 39, 5), other); }
    } else if ((op & 0xFFF8) == 0x50D8) {  // VOTE among the invocations that run together (the console: 32, here what the driver has)
        static const char *const names[3] = {"subgroupAll", "subgroupAny", "subgroupAllEqual"};
        const int what = (int)bits(w, 48, 2), p = (int)bits(w, 45, 3);
        if (what > 2) { fail(c, "vote %d", what); return true; }
        c->x_vote = true;
        sp(&c->body, "    { bool v = %s;\n", P((int)bits(w, 39, 3), bits(w, 42, 1)));
        if (d != RZ) sp(&c->body, "      %s = subgroupBallot(v).x;\n", R(d));
        if (p != PT) { c->pred_used[p] = 1; sp(&c->body, "      p%d = %s(v);\n", p, names[what]); }
        sp(&c->body, "    }\n");
    } else if ((op & 0xFE00) == 0x3A00) {  // VMNMX: the lesser or greater of two, then the same or a sum with a third; here of whole registers
        const bool sa = bits(w, 48, 1), sb = bits(w, 49, 1), sd = bits(w, 54, 1), most = bits(w, 56, 1);
        const int then = (int)bits(w, 51, 3);
        if (!bits(w, 50, 1) || bits(w, 36, 3) != 6 || bits(w, 28, 3) != 6 || sa != sb || sa != sd || bits(w, 55, 1) || bits(w, 47, 1) || then < 4 || then > 6) {
            fail(c, "vmnmx %016llx", (unsigned long long)w);
            return true;
        }
        // (Bit 56 as "greater": Probable. It is the only form in which the games' use, the least of three numbers, makes sense.)
        const char *const to = sa ? "int" : "uint";
        sp(&c->body, "    { %s q = %s(%s(%s), %s(%s));\n", to, most ? "max" : "min", to, R(a), to, R((int)bits(w, 20, 8)));
        if (then == 4) sp(&c->body, "      q = q + %s(%s);\n", to, R((int)bits(w, 39, 8)));
        else sp(&c->body, "      q = %s(q, %s(%s));\n", then == 6 ? "max" : "min", to, R((int)bits(w, 39, 8)));
        if (d != RZ) sp(&c->body, "      %s = uint(q);\n", R(d));
        sp(&c->body, "    }\n");
    } else {
        return false;
    }
    return true;
}
