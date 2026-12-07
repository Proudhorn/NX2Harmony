/* Samurai Warriors 5 (docs/DESIGN-SW5.md 5.14, P1b; docs/review/p0-nxnative-ktgl.md section 9): a buffer texture's
   view format by the scalar type the shader declares. KTGL reads its light and decal lists through buffer textures
   (Hyrule Warriors: Age of Calamity, the same engine: 16,438 shaders, slots 16-21; nxnative docs/reference/rendering.md
   "Buffer textures"): the lists are 32-bit words that the shaders take back as bits, and the format NVN gives the
   texture need not be of the class the translated shader declares (a float samplerBuffer over R32UI words). Vulkan wants
   the view's numeric type to be the shader's Sampled Type (VUID-vkCmdDraw-format-07753, -SampledType-04470..04472); a
   mismatch is undefined. vk_res.c (tbuf_as) takes the view of the shader's class where that keeps every bit: formats of
   32-bit channels only (R32, RG32, RGB32, RGBA32: UINT / SINT / SFLOAT are the same 32 bits each). Narrower channels
   would not keep them (an 8- or 16-bit integer is extended to 32 bits by its signedness, a normalized or half value is
   converted), so those keep the NVN format and are reported (vk_res.c, a red line once per format and class).
   vk_shader.c (tbuf_classes) reads the class from the module itself: the seed's reflection line says only integer or
   not, not signed or unsigned. Storage texel buffers keep the NVN format (vk_tbuf_bind_class). A float view of integer
   words is exact as memory, but the read goes through OpImageFetch as floats, where Vulkan lets a device flush denormals
   and lose NaN payloads: vk_tbuf_probe.h measures that on the device once, and vk_tbuf_fview_pick decides from it.

   No runtime state here: the host tests (tools/sparse_selftest/t_tbuf_fmt.c) run both functions, and on lavapipe the
   views they choose. The includer brings <vulkan/vulkan.h>. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum { VK_TBUF_FLOAT = 0, VK_TBUF_UINT = 1, VK_TBUF_SINT = 2 };   /* vk_bind.is_int of a texel buffer in SW5 (vk_shader.c tbuf_classes) */
static inline const char *vk_tbuf_class_name(int c) { return c == VK_TBUF_UINT ? "uint" : c == VK_TBUF_SINT ? "sint" : c == VK_TBUF_FLOAT ? "float" : "?"; }
/* The texel buffers of descriptor set 0 (or of no set) in a SPIR-V module, with the scalar class of their Sampled Type:
   out[binding] = 1 + VK_TBUF_* for each binding below nout whose variable is an image of Dim Buffer, alone, sampled
   (OpTypeSampledImage) or in an array; other bindings are left as they were (0). Returns how many were classed, -1 for a
   module it cannot read (no SPIR-V magic, an instruction past the end or of no words, ids past the bound). */
static inline int vk_spirv_texel_classes(const uint32_t *w, size_t nw, uint8_t *out, uint32_t nout) {
    if (!w || nw < 5 || w[0] != 0x07230203u) return -1;
    uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return -1;
    /* per id: kind (1 int, 2 float, 3 image of Dim Buffer, 4 sampled image, 5 array, 6 pointer, 7 variable), its operand
       (int: signed; image / sampled image / array / pointer: the type it refers to; variable: its pointer type), the
       binding and the descriptor set (-1 none) */
    uint8_t *kind = calloc(bound, 1); uint32_t *ref = calloc(bound, sizeof *ref); int32_t *bind = malloc(bound * sizeof *bind), *set = malloc(bound * sizeof *set);
    if (!kind || !ref || !bind || !set) { free(kind); free(ref); free(bind); free(set); return -1; }
    for (uint32_t i = 0; i < bound; i++) { bind[i] = -1; set[i] = -1; }
    int bad = 0;
    for (size_t i = 5; i < nw; ) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16;
        if (!n || i + n > nw) { bad = 1; break; }
        const uint32_t *a = w + i + 1;
#define TB_ID(x) ((x) && (x) < bound)
        switch (op) {
            case 71:   /* OpDecorate <id> Binding / DescriptorSet <n> */
                if (n >= 4 && TB_ID(a[0])) { if (a[1] == 33) bind[a[0]] = (int32_t)a[2]; else if (a[1] == 34) set[a[0]] = (int32_t)a[2]; }
                break;
            case 21: if (n >= 4 && TB_ID(a[0])) { kind[a[0]] = 1; ref[a[0]] = a[2]; } break;          /* OpTypeInt <id> width signedness */
            case 22: if (n >= 3 && TB_ID(a[0])) kind[a[0]] = 2; break;                                 /* OpTypeFloat */
            case 25: if (n >= 9 && TB_ID(a[0]) && a[2] == 5) { kind[a[0]] = 3; ref[a[0]] = a[1]; } break;   /* OpTypeImage <id> <sampled type> Dim Buffer */
            case 27: if (n >= 3 && TB_ID(a[0])) { kind[a[0]] = 4; ref[a[0]] = a[1]; } break;          /* OpTypeSampledImage */
            case 28: case 29: if (n >= 3 && TB_ID(a[0])) { kind[a[0]] = 5; ref[a[0]] = a[1]; } break; /* OpTypeArray / OpTypeRuntimeArray */
            case 32: if (n >= 4 && TB_ID(a[0])) { kind[a[0]] = 6; ref[a[0]] = a[2]; } break;          /* OpTypePointer <id> <storage> <type> */
            case 59: if (n >= 4 && TB_ID(a[1]) && a[2] == 0) { kind[a[1]] = 7; ref[a[1]] = a[0]; } break;   /* OpVariable <type> <id> UniformConstant */
            default: break;
        }
#undef TB_ID
        i += n;
    }
    int found = 0;
    for (uint32_t v = 1; v < bound && !bad; v++) {
        if (kind[v] != 7 || bind[v] < 0 || (uint32_t)bind[v] >= nout || (set[v] != -1 && set[v] != 0)) continue;
        uint32_t t = ref[v];
        for (int hop = 0; hop < 8 && t && t < bound && (kind[t] == 6 || kind[t] == 5 || kind[t] == 4); hop++) t = ref[t];   /* pointer, arrays, sampled image */
        if (!t || t >= bound || kind[t] != 3) continue;
        uint32_t s = ref[t];
        if (!s || s >= bound || (kind[s] != 1 && kind[s] != 2)) continue;
        out[bind[v]] = (uint8_t)(1 + (kind[s] == 2 ? VK_TBUF_FLOAT : ref[s] ? VK_TBUF_SINT : VK_TBUF_UINT));
        found++;
    }
    free(kind); free(ref); free(bind); free(set);
    return bad ? -1 : found;
}
/* The scalar class of a Vulkan format: VK_TBUF_UINT for *_UINT, VK_TBUF_SINT for *_SINT, VK_TBUF_FLOAT otherwise (UNORM,
   SNORM, SFLOAT, UFLOAT, SRGB, SCALED: the shader reads floats). */
static inline int vk_tbuf_format_class(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_B8G8R8_UINT: case VK_FORMAT_R8G8B8A8_UINT:
        case VK_FORMAT_B8G8R8A8_UINT: case VK_FORMAT_A8B8G8R8_UINT_PACK32: case VK_FORMAT_A2R10G10B10_UINT_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32A32_UINT:
        case VK_FORMAT_R64_UINT: case VK_FORMAT_R64G64_UINT: case VK_FORMAT_R64G64B64_UINT: case VK_FORMAT_R64G64B64A64_UINT:
            return VK_TBUF_UINT;
        case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_B8G8R8_SINT: case VK_FORMAT_R8G8B8A8_SINT:
        case VK_FORMAT_B8G8R8A8_SINT: case VK_FORMAT_A8B8G8R8_SINT_PACK32: case VK_FORMAT_A2R10G10B10_SINT_PACK32: case VK_FORMAT_A2B10G10R10_SINT_PACK32:
        case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_SINT:
        case VK_FORMAT_R64_SINT: case VK_FORMAT_R64G64_SINT: case VK_FORMAT_R64G64B64_SINT: case VK_FORMAT_R64G64B64A64_SINT:
            return VK_TBUF_SINT;
        default: return VK_TBUF_FLOAT;
    }
}
/* The class a texel buffer binding asks tbuf_as for: its declared class (is_int, as tbuf_classes set it), with
   VK_TBUF_STORAGE when the descriptor is a storage texel buffer or the binding is written (rw). A storage binding keeps
   the NVN format's view (its format is the one the image declares; a class view would need STORAGE_TEXEL_BUFFER in that
   format too), a class mismatch there is reported; vk_dummy_tbuf_as takes the class without the flag (cls & 3). */
enum { VK_TBUF_STORAGE = 4 };
static inline int vk_tbuf_bind_class(int storage_descriptor, int rw, int is_int) {
    return (storage_descriptor || rw ? VK_TBUF_STORAGE : 0) | (is_int & 3);
}
/* The probe of vk_tbuf_probe.h (P1b review): VK_TBUF_PROBE_N words a float declaration must read back as their bits
   through a float view. Integers below 0x00800000 are denormals as floats (a list's indices), ~0 and 0x7fc00001 NaNs
   (an end marker, a payload), 0x80000000 is -0.0; each word twice, in another order the second time. */
enum { VK_TBUF_PROBE_N = 64 };
static inline uint32_t vk_tbuf_probe_word(uint32_t i) {
    static const uint32_t w[32] = {0x00000000u, 0x00000001u, 0x00000002u, 0x00000003u, 0x0000007fu, 0x00001234u, 0x0007ffffu, 0x007fffffu,
                                   0x80000000u, 0x80000001u, 0x807fffffu, 0xffffffffu, 0x7fc00001u, 0x7f800001u, 0xff800001u, 0x7fffffffu,
                                   0x7fc00000u, 0xffc00000u, 0x7f800000u, 0xff800000u, 0x00800000u, 0x3f800000u, 0xbf800000u, 0x12345678u,
                                   0xdeadbeefu, 0xfffffffeu, 0x00000100u, 0x4b000000u, 0x00400000u, 0x80400000u, 0x7fbfffffu, 0xffbfffffu};
    i %= VK_TBUF_PROBE_N;
    return w[(i < 32 ? i : i * 7u) % 32u];
}
/* got: the probe's 2 * VK_TBUF_PROBE_N words (the one-channel view's, then the four-channel view's). Returns how many
   differ from vk_tbuf_probe_word; *first: the index of the first that does (VK_TBUF_PROBE_N * 2 when none). */
static inline uint32_t vk_tbuf_probe_judge(const uint32_t *got, uint32_t *first) {
    uint32_t bad = 0; if (first) *first = 2 * VK_TBUF_PROBE_N;
    for (uint32_t i = 0; i < 2 * VK_TBUF_PROBE_N; i++) if (got[i] != vk_tbuf_probe_word(i)) { if (!bad && first) *first = i; bad++; }
    return bad;
}
/* What tbuf_as gives a float declaration over a format of 32-bit integer channels (vk_res.c g_tbuf_fview): 1 the float
   view (Vulkan's rule), 0 the NVN format's integer view (another class: undefined by Vulkan, what was done before P1b).
   From the probe's two legs, each -1 (not run) or the words that did not come back: cls_bad through the float view,
   nvn_bad through the integer view. The float view unless it is measured to lose bits and the integer view is measured
   to keep them all. env (TOTK_OHOS_TBUF_FVIEW, NULL or "" unset): '0' the integer view, anything else the float view. */
static inline int vk_tbuf_fview_pick(long cls_bad, long nvn_bad, const char *env) {
    if (env && *env) return *env != '0';
    if (cls_bad <= 0) return 1;
    return nvn_bad == 0 ? 0 : 1;
}
/* The view format for a buffer texture whose NVN format is f (vk_fmt's), read by a shader that declares class cls:
   f itself when it is of that class (*exact 1); the same channels of 32 bits in that class when f has 32-bit channels
   (*exact 1: the same bits); otherwise f (*exact 0: no view of that class keeps the bits; the caller reports it). */
static inline VkFormat vk_tbuf_view_format(VkFormat f, int cls, int *exact) {
    static const VkFormat rows[4][3] = {   /* [channels - 1][VK_TBUF_*] */
        {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT},
        {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT},
        {VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32_SINT},
        {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT}};
    if (cls < VK_TBUF_FLOAT || cls > VK_TBUF_SINT) { if (exact) *exact = 0; return f; }
    if (vk_tbuf_format_class(f) == cls) { if (exact) *exact = 1; return f; }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 3; c++) if (rows[r][c] == f) { if (exact) *exact = 1; return rows[r][cls]; }
    if (exact) *exact = 0;
    return f;
}
