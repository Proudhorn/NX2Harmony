/* Mario Kart World, P3 phase 2's snorm8 output (docs/design/P3-phase1-plan.md 11 / 14 / 19): a fragment shader whose colour
   outputs are written as 8-bit SNORM bytes into a UNORM attachment view. A native sparse R8 / RG8 / RGBA8 SNORM render
   target is stored as the UNORM format of its size (RT-F1, vk_sparse.c vk_sparse_storage_format) because this GPU cannot
   render SNORM; the pass attaches its UNORM view (vk_draw.c begin_rendering) and the draws' fragment shaders take this
   epilogue (vk_shader.c vk_shader_snorm_out), so the bytes in memory are the SNORM encoding the game samples back through
   the SNORM view: for each component x
       byte = (int8) RoundEven(clamp(x, -1, 1) * 127)      (Vulkan's float -> SNORM8, as vk_sparse.c vk_sparse_snorm_clear)
       out  = byte / 255                                    (what the UNORM view stores as that same byte)
   As vk_alpha_test.h: the original entry point stays an ordinary function; a new entry calls it, then loads each encoded
   output (an Output float or vec2 / vec3 / vec4 of 32-bit floats at one of the locations asked for, index 0), encodes it
   and stores it back. Components the attachment does not have are encoded too and dropped by the attachment, as any
   output's extra components.
   Blending into such an attachment cannot be followed (it would mix encoded bytes): the caller refuses those draws.
   Self-contained for the host tests (tools/sparse_selftest/t_snorm.c renders through it on lavapipe). */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t op, a, b, location, index; uint8_t has_location; } vk_snorm_id;
/* w / nw: a fragment module; mask: colour locations to encode. Returns the new module (malloc'd, *out_nw words) and in
   *done the locations it encodes (a location asked for without such an output is left out), or NULL: nothing to do
   (*done 0) or a module it cannot patch (*done ~0u: an asked-for location is an output of another type, or the module is
   not one entry point). */
static uint32_t *vk_spirv_snorm_out(const uint32_t *w, size_t nw, uint32_t mask, size_t *out_nw, uint32_t *done) {
    *done = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || !(mask & 0xff)) return NULL;
    uint32_t bound = w[3], entry = 0, void_type = 0, function_type = 0, glsl = 0, tfloat = 0, tint = 0, nentry = 0;
    uint32_t tv[5] = {0}, ti[5] = {0};   /* [n]: the float / int type of n components (1: the scalar) */
    size_t memory_model = 0, functions = 0;
    vk_snorm_id *ids = calloc(bound, sizeof *ids);
    if (!ids) return NULL;
    for (size_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 65535;
        if (!n || i + n > nw) goto bad;
        if (op == 11 && n >= 3 && !memcmp(&w[i + 2], "GLSL.std.450", 12) && n == 6) glsl = w[i + 1];
        if (op == 14 && !memory_model) memory_model = i;
        if (op == 15 && n >= 4) { nentry++; if (w[i + 1] == 4) entry = w[i + 2]; }
        if (op == 71 && n >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == 30) { ids[w[i + 1]].location = w[i + 3]; ids[w[i + 1]].has_location = 1; }
            if (w[i + 2] == 32) ids[w[i + 1]].index = w[i + 3];
        }
        if (op == 19 && n == 2) void_type = w[i + 1];
        if (op == 21 && n == 4 && w[i + 2] == 32 && !tint) tint = w[i + 1];
        if (op == 22 && n == 3 && w[i + 2] == 32) tfloat = w[i + 1];
        if ((op == 21 || op == 22 || op == 23 || op == 28 || op == 32) && n >= 3 && w[i + 1] < bound) {
            vk_snorm_id *d = &ids[w[i + 1]]; d->op = op; d->a = w[i + 2]; d->b = n > 3 ? w[i + 3] : 0;
        }
        if (op == 59 && n >= 4 && w[i + 2] < bound) { ids[w[i + 2]].op = op; ids[w[i + 2]].a = w[i + 1]; ids[w[i + 2]].b = w[i + 3]; }
        if (op == 54) { if (!functions) functions = i; if (n >= 5 && w[i + 2] == entry) function_type = w[i + 4]; }
        i += n;
    }
    if (!entry || nentry != 1 || !memory_model || !functions || !void_type || !function_type) goto refuse;
    tv[1] = tfloat; ti[1] = tint;
    for (uint32_t i = 1; i < bound; i++) {   /* existing vectors of those scalars (a type is declared once) */
        if (ids[i].op != 23 || ids[i].b < 2 || ids[i].b > 4) continue;
        if (tfloat && ids[i].a == tfloat) tv[ids[i].b] = i;
        if (tint && ids[i].a == tint) ti[ids[i].b] = i;
    }
    uint32_t outs[8], comps[8], nout = 0, need = 0;   /* need: bit n, an output of n components */
    for (uint32_t i = 1; i < bound; i++) {
        if (ids[i].op != 59 || ids[i].b != 3 || !ids[i].has_location || ids[i].location >= 8 || !(mask >> ids[i].location & 1)) continue;
        uint32_t ptr = ids[i].a, type = ptr < bound && ids[ptr].op == 32 ? ids[ptr].b : 0, c = 0;
        if (type && tfloat && type == tfloat) c = 1;
        else if (type && type < bound && ids[type].op == 23 && tfloat && ids[type].a == tfloat && ids[type].b >= 2 && ids[type].b <= 4) c = ids[type].b;
        if (ids[i].index || !c) goto refuse;   /* only a float or a vector of 32-bit floats is encoded */
        if (*done >> ids[i].location & 1) goto refuse;
        *done |= 1u << ids[i].location; outs[nout] = i; comps[nout++] = c; need |= 1u << c;
    }
    if (!nout) { free(ids); return NULL; }
    int add_glsl = !glsl, add_int = !tint, add_tv[5] = {0}, add_ti[5] = {0};
    if (add_glsl) glsl = bound++;
    if (add_int) tint = ti[1] = bound++;
    for (uint32_t c = 2; c <= 4; c++) if (need >> c & 1) {
        if (!tv[c]) { tv[c] = bound++; add_tv[c] = 1; }
        if (!ti[c]) { ti[c] = bound++; add_ti[c] = 1; }
    }
    uint32_t wrapper = bound++, label = bound++, called = bound++;
    uint32_t m1 = bound++, p1 = bound++, c127 = bound++, inv255 = bound++, i255 = bound++;
    uint32_t m1v[5] = {0, m1}, p1v[5] = {0, p1}, i255v[5] = {0, i255};   /* [n]: -1, 1 and 255 of n components */
    for (uint32_t c = 2; c <= 4; c++) if (need >> c & 1) { m1v[c] = bound++; p1v[c] = bound++; i255v[c] = bound++; }
    uint32_t *o = malloc((nw + 160 + 48 * nout) * sizeof *o);   /* at most 136 words of declarations and wrapper, 44 an output */
    if (!o) goto bad;
    size_t k = 0;
#define A(...) do { const uint32_t x_[] = {__VA_ARGS__}; memcpy(o + k, x_, sizeof x_); k += sizeof x_ / sizeof *x_; } while (0)
    memcpy(o, w, 20); k = 5;
    for (size_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 65535;
        if (i == memory_model && add_glsl) { A(6u << 16 | 11, glsl); memcpy(o + k, "GLSL.std.450\0\0\0", 16); k += 4; }
        if (i == functions) {
            if (add_int) A(4u << 16 | 21, tint, 32, 1);
            for (uint32_t c = 2; c <= 4; c++) {
                if (add_tv[c]) A(4u << 16 | 23, tv[c], tfloat, c);
                if (add_ti[c]) A(4u << 16 | 23, ti[c], tint, c);
            }
            A(4u << 16 | 43, tfloat, m1, 0xbf800000u); A(4u << 16 | 43, tfloat, p1, 0x3f800000u);
            A(4u << 16 | 43, tfloat, c127, 0x42fe0000u); A(4u << 16 | 43, tfloat, inv255, 0x3b808081u);   /* 127, 1 / 255 */
            A(4u << 16 | 43, tint, i255, 255);
            for (uint32_t c = 2; c <= 4; c++) if (need >> c & 1) {   /* OpConstantComposite of c equal scalars */
                o[k++] = (3u + c) << 16 | 44; o[k++] = tv[c]; o[k++] = m1v[c]; for (uint32_t j = 0; j < c; j++) o[k++] = m1;
                o[k++] = (3u + c) << 16 | 44; o[k++] = tv[c]; o[k++] = p1v[c]; for (uint32_t j = 0; j < c; j++) o[k++] = p1;
                o[k++] = (3u + c) << 16 | 44; o[k++] = ti[c]; o[k++] = i255v[c]; for (uint32_t j = 0; j < c; j++) o[k++] = i255;
            }
        }
        memcpy(o + k, w + i, n * 4);
        if (op == 15 && n >= 4 && w[i + 2] == entry) o[k + 2] = wrapper;                 /* the entry point is the wrapper */
        if ((op == 16 || op == 331) && n >= 3 && w[i + 1] == entry) o[k + 1] = wrapper;  /* and so are its execution modes */
        k += n; i += n;
    }
    A(5u << 16 | 54, void_type, wrapper, 0, function_type); A(2u << 16 | 248, label);
    A(4u << 16 | 57, void_type, called, entry);
    for (uint32_t j = 0; j < nout; j++) {
        uint32_t c = comps[j], ft = tv[c], it = ti[c];
        uint32_t x = bound++, cl = bound++, s = bound++, r = bound++, iv = bound++, b = bound++, f = bound++, e = bound++;
        A(4u << 16 | 61, ft, x, outs[j]);
        A(8u << 16 | 12, ft, cl, glsl, 43, x, m1v[c], p1v[c]);   /* FClamp */
        if (c > 1) A(5u << 16 | 142, ft, s, cl, c127);          /* OpVectorTimesScalar */
        else A(5u << 16 | 133, ft, s, cl, c127);                /* OpFMul */
        A(6u << 16 | 12, ft, r, glsl, 2, s);                    /* RoundEven */
        A(4u << 16 | 110, it, iv, r);                           /* OpConvertFToS */
        A(5u << 16 | 199, it, b, iv, i255v[c]);                 /* OpBitwiseAnd: the byte */
        A(4u << 16 | 111, ft, f, b);                            /* OpConvertSToF */
        if (c > 1) A(5u << 16 | 142, ft, e, f, inv255);
        else A(5u << 16 | 133, ft, e, f, inv255);
        A(3u << 16 | 62, outs[j], e);
    }
    A(1u << 16 | 253); A(1u << 16 | 56);
#undef A
    o[3] = bound; *out_nw = k;
    free(ids); return o;
refuse:
    *done = ~0u;
bad:
    free(ids); return NULL;
}
