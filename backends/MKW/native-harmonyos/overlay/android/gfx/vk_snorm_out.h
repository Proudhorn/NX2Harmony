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
   The blend unit cannot blend into such an attachment (it would mix encoded bytes): the caller refuses those draws, or,
   with the visual track's A2 (TOTK_OHOS_MKW_SNORM_BLEND=1), has vk_spirv_snorm_blend below do the blend in the epilogue.
   Self-contained for the host tests (tools/sparse_selftest/t_snorm.c renders through it on lavapipe). */
#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* A2 of the 2026-12-01 visual track (docs/design/HANDOFF-MKW-2026-12-01.md 5, the SNORM skip; the skipped draws are fragment
   shader 4298d2fa, a signed round stamp into 512x512 R8 SNORM native sparse targets: 14-17 a frame on the title, 111-124 a
   frame on sand in a race): the blend done inside the snorm8 epilogue. This GPU (Maleoon) has no 8-bit SNORM colour
   attachment, no logicOp and no dualSrcBlend, but VK_EXT_shader_tile_image colour reads, coherent in rasterization order
   (shaderTileImageColorReadAccess and shaderTileImageCoherentReadAccelerated, LZA vk-profile-20261110-144844.json :352,
   :782). For each blended location the wrapper reads the attachment's current byte through its UNORM view and does
   Vulkan's fixed-point blend for a SNORM attachment ("Blend Operations": source, destination and both factors clamped
   to [-1, 1]):
       u (UNORM read) -> byte = RoundEven(u * 255) -> s = (int8) byte -> D = max(s / 127, -1)     (SNORM8 -> float)
       S = clamp(src, -1, 1); D's alpha is 1 where the attachment has none (R8 / RG8)
       factors of NVN's NVNblendFunc: ZERO, ONE, SRC_COLOR, DST_COLOR, SRC_ALPHA, DST_ALPHA and their ONE_MINUS forms
       (colour lanes from the colour factor, the alpha lane from the alpha factor), clamped to [-1, 1]
       ADD S*Fs + D*Fd, SUB S*Fs - D*Fd, REV_SUB D*Fd - S*Fs, MIN min(S, D), MAX max(S, D) (NVNblendEquation, rgb and
       alpha each their own), clamped to [-1, 1], then the encoding above.
   Not done (the caller keeps its skip): constant colour / alpha factors (dynamic state), SRC_ALPHA_SATURATE, dual-source
   factors, and a factor or equation that reads the source alpha unless the shader is seen to store component 3 of that
   output (4298d2fa declares a vec4 and stores .x alone: its alpha is undefined; review of A2, fix 2). Source components
   the shader is not seen to store read 0, and so does the source alpha where the blend does not read it. The products
   and their sum carry NoContraction, so the arithmetic is what a CPU reference computes (T10.7).
   fetch VK_SNB_FETCH_TILE (the device's): an OpColorAttachmentReadEXT of a TileImageEXT variable at the location (SPIR-V
   1.3 modules, as the game's, leave it out of OpEntryPoint; 1.4 and later list it). Two for the tests, as lavapipe has no
   tile image: VK_SNB_FETCH_SAMPLED, an OpImageFetch at FragCoord of a sampled image at (set, binding + location), which the
   test fills with a copy of the target before each draw; VK_SNB_FETCH_LOCAL_READ (review of A2, fix 6), an OpImageRead of
   an input attachment at (set, binding + location) with InputAttachmentIndex the location, the attachment itself read in
   the pass (VK_KHR_dynamic_rendering_local_read, rasterization order attachment access): overlapping stamps read what the
   ones before wrote, without copies, as the tile image reads do. */
enum { VK_SNB_F_ZERO = 1, VK_SNB_F_ONE, VK_SNB_F_SRC_COLOR, VK_SNB_F_OM_SRC_COLOR, VK_SNB_F_SRC_ALPHA, VK_SNB_F_OM_SRC_ALPHA,
       VK_SNB_F_DST_ALPHA, VK_SNB_F_OM_DST_ALPHA, VK_SNB_F_DST_COLOR, VK_SNB_F_OM_DST_COLOR };   /* NVNblendFunc's numbers */
enum { VK_SNB_EQ_ADD = 1, VK_SNB_EQ_SUB, VK_SNB_EQ_REV_SUB, VK_SNB_EQ_MIN, VK_SNB_EQ_MAX };          /* NVNblendEquation's */
enum { VK_SNB_FETCH_TILE, VK_SNB_FETCH_SAMPLED, VK_SNB_FETCH_LOCAL_READ };
#define VK_SNB_TUPLES 127   /* tuples a registry holds: bits 24-30 of a shader variant key (vk_shader.c vk_shader_snorm_blend) */
/* one blended location: comps, the attachment's components (1 R8, 2 RG8, 4 RGBA8); NVN's factors and equations */
typedef struct { uint8_t comps, src_rgb, dst_rgb, eq_rgb, src_a, dst_a, eq_a, pad; } vk_snorm_blend_loc;
typedef struct { uint32_t mask; vk_snorm_blend_loc loc[8]; } vk_snorm_blend;   /* mask: the locations blended in the shader */
#define VK_SNB_OM(f) ((f) >= VK_SNB_F_OM_SRC_COLOR && !((f) & 1))   /* a ONE_MINUS form: 1 - the factor before it */
static int vk_snorm_blend_loc_ok(const vk_snorm_blend_loc *l) {   /* what the epilogue does */
#define VK_SNB_F_OK(f) ((f) >= VK_SNB_F_ZERO && (f) <= VK_SNB_F_OM_DST_COLOR)
#define VK_SNB_EQ_OK(e) ((e) >= VK_SNB_EQ_ADD && (e) <= VK_SNB_EQ_MAX)
    return (l->comps == 1 || l->comps == 2 || l->comps == 4) && VK_SNB_F_OK(l->src_rgb) && VK_SNB_F_OK(l->dst_rgb) &&
           VK_SNB_F_OK(l->src_a) && VK_SNB_F_OK(l->dst_a) && VK_SNB_EQ_OK(l->eq_rgb) && VK_SNB_EQ_OK(l->eq_a);
#undef VK_SNB_F_OK
#undef VK_SNB_EQ_OK
}
/* whether the blend of a location reads the source alpha: a colour factor SRC_ALPHA / ONE_MINUS_SRC_ALPHA under ADD /
   SUB / REV_SUB, or, when the attachment has alpha, an alpha lane that takes it (MIN / MAX, a source alpha factor other
   than ZERO, a destination alpha factor of the source) */
static int vk_snorm_blend_reads_src_alpha(const vk_snorm_blend_loc *l) {
#define VK_SNB_SA(f) ((f) == VK_SNB_F_SRC_ALPHA || (f) == VK_SNB_F_OM_SRC_ALPHA)
    if (l->eq_rgb < VK_SNB_EQ_MIN && (VK_SNB_SA(l->src_rgb) || VK_SNB_SA(l->dst_rgb))) return 1;
    if (l->comps < 4) return 0;   /* no alpha in the attachment: that lane is dropped */
    if (l->eq_a >= VK_SNB_EQ_MIN) return 1;
    return l->src_a != VK_SNB_F_ZERO || VK_SNB_SA(l->dst_a) || l->dst_a == VK_SNB_F_SRC_COLOR || l->dst_a == VK_SNB_F_OM_SRC_COLOR;
#undef VK_SNB_SA
}
/* The tuples a process blends in the shader, numbered 1..VK_SNB_TUPLES in order of first use (a variant key carries the
   number). Entries never change once published; readers take n with acquire, the writer adds under mu. */
typedef struct { pthread_mutex_t mu; _Atomic uint32_t n; vk_snorm_blend b[VK_SNB_TUPLES + 1]; } vk_snorm_blend_reg;
/* the number of a tuple, added the first time; 0: not one the epilogue does, or the registry is full */
static uint32_t vk_snorm_blend_index(vk_snorm_blend_reg *r, const vk_snorm_blend *in) {
    vk_snorm_blend b; memset(&b, 0, sizeof b);   /* the canonical form: nothing outside the mask, no padding */
    b.mask = in->mask;
    if (!b.mask || b.mask > 0xff) return 0;
    for (int i = 0; i < 8; i++) if (b.mask >> i & 1) {
        b.loc[i] = in->loc[i]; b.loc[i].pad = 0;
        if (!vk_snorm_blend_loc_ok(&b.loc[i])) return 0;
    }
    uint32_t n = atomic_load_explicit(&r->n, memory_order_acquire), got = 0;
    for (uint32_t i = 1; i <= n; i++) if (!memcmp(&r->b[i], &b, sizeof b)) return i;
    pthread_mutex_lock(&r->mu);
    n = atomic_load_explicit(&r->n, memory_order_relaxed);
    for (uint32_t i = 1; i <= n && !got; i++) if (!memcmp(&r->b[i], &b, sizeof b)) got = i;
    if (!got && n < VK_SNB_TUPLES) { r->b[n + 1] = b; atomic_store_explicit(&r->n, n + 1, memory_order_release); got = n + 1; }
    pthread_mutex_unlock(&r->mu);
    return got;
}
static const vk_snorm_blend *vk_snorm_blend_at(vk_snorm_blend_reg *r, uint32_t i) {
    return i && i <= atomic_load_explicit(&r->n, memory_order_acquire) ? &r->b[i] : NULL;
}

typedef struct { uint32_t op, a, b, location, index, nidx; uint8_t has_location, fragcoord; } vk_snorm_id;
static int vk_snb_preamble(uint32_t op) {   /* a module's logical layout up to and with its annotations (sections 1-8) */
    switch (op) {
    case 2: case 3: case 4: case 5: case 6: case 7: case 10: case 11: case 14: case 15: case 16: case 17:
    case 71: case 72: case 73: case 74: case 75: case 330: case 331: case 332: case 5632: case 5633: return 1;
    }
    return 0;
}
static int vk_snb_out(const uint32_t *outs, uint32_t nout, uint32_t id) {
    for (uint32_t j = 0; j < nout; j++) if (outs[j] == id) return (int)j;
    return -1;
}
/* The epilogue: w / nw a fragment module, mask the colour locations to encode, bl NULL (encode only) or the locations of
   mask to blend first (fetch, set, binding: how the attachment is read). Returns the new module (malloc'd, *out_nw words)
   and in *done the locations it encodes (a location asked for without such an output is left out), or NULL: nothing to
   do (*done 0) or a module it cannot patch (*done ~0u: an asked-for location is an output of another type, the module is
   not one entry point, a location to blend has no output, or a blend it cannot do: see above). */
static uint32_t *vk_spirv_snorm8(const uint32_t *w, size_t nw, uint32_t mask, const vk_snorm_blend *bl, int fetch, uint32_t set,
                                 uint32_t binding, size_t *out_nw, uint32_t *done) {
    *done = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || !(mask & 0xff)) return NULL;
    uint32_t bmask = bl ? bl->mask : 0;
    if (bl && (!bmask || (bmask & ~(mask & 0xffu)) || (fetch != VK_SNB_FETCH_TILE && fetch != VK_SNB_FETCH_SAMPLED && fetch != VK_SNB_FETCH_LOCAL_READ))) { *done = ~0u; return NULL; }
    uint32_t cap_need = fetch == VK_SNB_FETCH_TILE ? 4166 : fetch == VK_SNB_FETCH_LOCAL_READ ? 40 : 0;   /* TileImageColorReadAccessEXT, InputAttachment */
    uint32_t bound = w[3], entry = 0, void_type = 0, function_type = 0, glsl = 0, tfloat = 0, tint = 0, nentry = 0;
    uint32_t tv[5] = {0}, ti[5] = {0};   /* [n]: the float / int type of n components (1: the scalar) */
    size_t memory_model = 0, functions = 0, caps_end = 0, annot_end = 0, entry_at = 0;
    uint32_t have_img = 0, have_cap = 0, have_ext = 0;   /* blend: an image type to reuse, the capability the read needs, the tile image extension */
    uint32_t *o = NULL, *decl = NULL, *annot = NULL, *body = NULL;
    vk_snorm_id *ids = calloc(bound, sizeof *ids);
    if (!ids) return NULL;
    for (size_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 65535;
        if (!n || i + n > nw) goto bad;
        if (op == 11 && n >= 3 && !memcmp(&w[i + 2], "GLSL.std.450", 12) && n == 6) glsl = w[i + 1];
        if (op == 14 && !memory_model) memory_model = i;
        if (op == 15 && n >= 4) { nentry++; if (w[i + 1] == 4) { entry = w[i + 2]; entry_at = i; } }
        if (op == 71 && n >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == 30) { ids[w[i + 1]].location = w[i + 3]; ids[w[i + 1]].has_location = 1; }
            if (w[i + 2] == 32) ids[w[i + 1]].index = w[i + 3];
            if (w[i + 2] == 11 && w[i + 3] == 15) ids[w[i + 1]].fragcoord = 1;   /* BuiltIn FragCoord */
        }
        if (op == 19 && n == 2) void_type = w[i + 1];
        if (op == 21 && n == 4 && w[i + 2] == 32 && !tint) tint = w[i + 1];
        if (op == 22 && n == 3 && w[i + 2] == 32) tfloat = w[i + 1];
        if ((op == 21 || op == 22 || op == 23 || op == 28 || op == 32) && n >= 3 && w[i + 1] < bound) {
            vk_snorm_id *d = &ids[w[i + 1]]; d->op = op; d->a = w[i + 2]; d->b = n > 3 ? w[i + 3] : 0;
        }
        if (op == 59 && n >= 4 && w[i + 2] < bound) { ids[w[i + 2]].op = op; ids[w[i + 2]].a = w[i + 1]; ids[w[i + 2]].b = w[i + 3]; }
        if (op == 54) { if (!functions) functions = i; if (n >= 5 && w[i + 2] == entry) function_type = w[i + 4]; }
        if (bl) {   /* what the blend adds needs: where capabilities and annotations end, constants, access chains, types */
            if (op != 17 && !caps_end) caps_end = i;
            if (!annot_end && !vk_snb_preamble(op)) annot_end = i;
            if (op == 17 && n == 2 && cap_need && w[i + 1] == cap_need) have_cap = 1;
            if (op == 10 && n == 8 && !memcmp(&w[i + 1], "SPV_EXT_shader_tile_image", 26)) have_ext = 1;
            if (op == 43 && n == 4 && w[i + 2] < bound) { ids[w[i + 2]].op = 43; ids[w[i + 2]].a = w[i + 1]; ids[w[i + 2]].b = w[i + 3]; }
            if ((op == 65 || op == 66) && n >= 4 && w[i + 2] < bound) {   /* OpAccessChain / OpInBoundsAccessChain */
                vk_snorm_id *d = &ids[w[i + 2]]; d->op = 65; d->a = w[i + 3]; d->b = n == 5 ? w[i + 4] : 0; d->nidx = n - 4;
            }
            if (op == 25 && n == 9 && tfloat && w[i + 2] == tfloat && !w[i + 4] && !w[i + 5] && !w[i + 6] && !w[i + 8] &&
                (fetch == VK_SNB_FETCH_TILE ? w[i + 3] == 4173 && w[i + 7] == 2 : fetch == VK_SNB_FETCH_LOCAL_READ ? w[i + 3] == 6 && w[i + 7] == 2 :
                 w[i + 3] == 1 && w[i + 7] == 1)) have_img = w[i + 1];   /* TileImageDataEXT; SubpassData; a sampled 2D image */
        }
        i += n;
    }
    if (!entry || nentry != 1 || !memory_model || !functions || !void_type || !function_type) goto refuse;
    if (bl && (!caps_end || !annot_end)) goto refuse;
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
    uint8_t keep[8] = {0};   /* blend: the components of each output the source takes from the shader (the others read 0) */
    if (bl) {
        if (bmask & ~*done) goto refuse;   /* a location to blend without an output */
        uint8_t stored[8] = {0}, full[8] = {0}, loose[8] = {0};   /* components stored through a constant index; whole; not followed */
        int infn = 0;   /* in the function bodies (from the first OpFunction) */
        for (size_t i = 5; i < nw;) {
            uint32_t n = w[i] >> 16, op = w[i] & 65535; int j;
            if (op == 54) infn = 1;
            if ((op == 62 || op == 63) && n >= 3) {   /* OpStore / OpCopyMemory into an output, or into one component of it */
                uint32_t p = w[i + 1];
                if ((j = vk_snb_out(outs, nout, p)) >= 0) full[j] = 1;
                else if (p < bound && ids[p].op == 65 && (j = vk_snb_out(outs, nout, ids[p].a)) >= 0) {
                    uint32_t x = ids[p].b, v = ~0u;
                    if (ids[p].nidx == 1 && x < bound && ids[x].op == 43 && ids[x].a < bound && ids[ids[x].a].op == 21 && ids[ids[x].a].a == 32) v = ids[x].b;
                    if (v < 4) stored[j] |= (uint8_t)(1u << v); else loose[j] = 1;
                }
            }
            if (op == 57) for (uint32_t q = 4; q < n; q++) {   /* an output, or a component of one, passed to a function */
                uint32_t p = w[i + q];
                if ((j = vk_snb_out(outs, nout, p)) >= 0 || (p < bound && ids[p].op == 65 && (j = vk_snb_out(outs, nout, ids[p].a)) >= 0)) loose[j] = 1;
            }
            if ((op == 65 || op == 66) && n >= 4 && w[i + 3] < bound && ids[w[i + 3]].op == 65 && (j = vk_snb_out(outs, nout, ids[w[i + 3]].a)) >= 0) loose[j] = 1;
            /* any other instruction in a function body naming an output or a chain of one (OpCopyObject, OpPtrAccessChain,
               OpSelect, OpPhi on pointers ...): not followed, so loose (kept) rather than "never stored" (zeroed). Left out: loads,
               the ones handled above, OpFunction, OpLine and the merges (no ids that can be pointers), and the literal words
               (OpExtInst's instruction number, the indexes of OpVectorShuffle / OpCompositeExtract / OpCompositeInsert, branch
               weights, OpSwitch's cases), so that a literal equal to an output's id does not count. Other literals (image
               operand masks, ...) can still match: loose only keeps a component, it never refuses or changes a stored one. */
            if (infn && op != 54 && op != 61 && op != 62 && op != 63 && op != 57 && op != 65 && op != 66 && op != 8 && op != 246 && op != 247) {
                uint32_t qn = op == 79 || op == 82 ? 5 : op == 81 ? 4 : op == 250 || op == 251 ? 2 : n;   /* the words before the literals */
                for (uint32_t q = 1; q < n && q < qn && i + q < nw; q++) {
                    if (op == 12 && q == 4) continue;   /* OpExtInst: result type, result, set, instruction (literal), operands */
                    uint32_t p = w[i + q];
                    if ((j = vk_snb_out(outs, nout, p)) >= 0 || (p < bound && ids[p].op == 65 && (j = vk_snb_out(outs, nout, ids[p].a)) >= 0)) loose[j] = 1;
                }
            }
            i += n;
        }
        for (uint32_t j = 0; j < nout; j++) {
            uint32_t L = ids[outs[j]].location;
            if (!(bmask >> L & 1)) continue;
            const vk_snorm_blend_loc *b = &bl->loc[L];
            if (!vk_snorm_blend_loc_ok(b)) goto refuse;
            /* not refused: an output of fewer components than the attachment (a vec3 into RGBA8) leaves the lanes past it
               undefined where hardware blending with ZERO / ONE factors would keep D's; the channel mask is not known here.
               MKW's 4298d2fa writes a vec4 into R8; A1's [snorm-blend] line shows the channel mask of any other. */
            uint32_t proven = full[j] ? 15u : stored[j], maybe = full[j] || loose[j] ? 15u : stored[j];
            int as = vk_snorm_blend_reads_src_alpha(b);
            if (as && !(comps[j] == 4 && (proven >> 3 & 1))) goto refuse;   /* reads a source alpha not seen stored */
            keep[j] = (uint8_t)(maybe & ((1u << comps[j]) - 1) & (as ? 15u : 7u));
        }
    }
    int add_glsl = !glsl, add_int = !tint, add_tv[5] = {0}, add_ti[5] = {0};
    uint32_t tneed = need | (bl ? 1u << 4 : 0) | (bl && fetch != VK_SNB_FETCH_TILE ? 1u << 2 : 0);   /* the vector types */
    if (bl) need |= 1u << 4;   /* and the constants: the blend works on vec4 */
    if (add_glsl) glsl = bound++;
    if (add_int) tint = ti[1] = bound++;
    for (uint32_t c = 2; c <= 4; c++) if (tneed >> c & 1) {
        if (!tv[c]) { tv[c] = bound++; add_tv[c] = 1; }
        if (!ti[c]) { ti[c] = bound++; add_ti[c] = 1; }
    }
    uint32_t wrapper = bound++, label = bound++, called = bound++;
    uint32_t m1 = bound++, p1 = bound++, c127 = bound++, inv255 = bound++, i255 = bound++;
    uint32_t m1v[5] = {0, m1}, p1v[5] = {0, p1}, i255v[5] = {0, i255};   /* [n]: -1, 1 and 255 of n components */
    for (uint32_t c = 2; c <= 4; c++) if (need >> c & 1) { m1v[c] = bound++; p1v[c] = bound++; i255v[c] = bound++; }
    /* blend: 0, 255, vec4 0, vec4 127, int 24 and its ivec4; the image type, its pointer, a variable a blended output;
       sampled: int 0 (the Lod) and FragCoord (the module's, else one added); local read: int 0 and ivec2 (0, 0) */
    uint32_t f0 = 0, f255 = 0, z4 = 0, f127v = 0, i24 = 0, i24v = 0, img = 0, ptr = 0, var[8] = {0}, i0 = 0, fcvar = 0, fcptr = 0, c00 = 0;
    int add_img = 0, add_fc = 0, add_fcptr = 0;
    if (bl) {
        f0 = bound++; f255 = bound++; z4 = bound++; f127v = bound++; i24 = bound++; i24v = bound++;
        if (!(img = have_img)) { img = bound++; add_img = 1; }
        ptr = bound++;
        for (uint32_t j = 0; j < nout; j++) if (bmask >> ids[outs[j]].location & 1) var[j] = bound++;
        if (fetch == VK_SNB_FETCH_LOCAL_READ) { i0 = bound++; c00 = bound++; }
        if (fetch == VK_SNB_FETCH_SAMPLED) {
            i0 = bound++;
            for (uint32_t i = 1; i < w[3]; i++)
                if (ids[i].op == 59 && ids[i].b == 1 && ids[i].fragcoord && ids[i].a < w[3] && ids[ids[i].a].op == 32 && ids[ids[i].a].b == tv[4]) fcvar = i;
            if (!fcvar) {
                add_fc = 1; fcvar = bound++;
                for (uint32_t i = 1; i < w[3]; i++) if (ids[i].op == 32 && ids[i].a == 1 && ids[i].b == tv[4]) fcptr = i;
                if (!fcptr) { fcptr = bound++; add_fcptr = 1; }
            }
        }
    }
    size_t kd = 0, ka = 0, kb = 0, cap_d = 512, cap_a = 512, cap_b = 64 + 400 * (size_t)nout;
    decl = malloc(cap_d * sizeof *decl); annot = malloc(cap_a * sizeof *annot); body = malloc(cap_b * sizeof *body);
    if (!decl || !annot || !body) goto bad;
#define VK_SNB_EMIT(buf, k_, cap, ...) do { const uint32_t x_[] = {__VA_ARGS__}; size_t n_ = sizeof x_ / sizeof *x_; \
        if ((k_) + n_ > (cap)) goto bad; else { memcpy((buf) + (k_), x_, sizeof x_); (k_) += n_; } } while (0)
#define A(...) VK_SNB_EMIT(decl, kd, cap_d, __VA_ARGS__)
#define N(...) VK_SNB_EMIT(annot, ka, cap_a, __VA_ARGS__)
#define B(...) VK_SNB_EMIT(body, kb, cap_b, __VA_ARGS__)
    /* the declarations, before the first function */
    if (add_int) A(4u << 16 | 21, tint, 32, 1);
    for (uint32_t c = 2; c <= 4; c++) {
        if (add_tv[c]) A(4u << 16 | 23, tv[c], tfloat, c);
        if (add_ti[c]) A(4u << 16 | 23, ti[c], tint, c);
    }
    A(4u << 16 | 43, tfloat, m1, 0xbf800000u); A(4u << 16 | 43, tfloat, p1, 0x3f800000u);
    A(4u << 16 | 43, tfloat, c127, 0x42fe0000u); A(4u << 16 | 43, tfloat, inv255, 0x3b808081u);   /* 127, 1 / 255 */
    A(4u << 16 | 43, tint, i255, 255);
    for (uint32_t c = 2; c <= 4; c++) if (need >> c & 1) {   /* OpConstantComposite of c equal scalars */
        uint32_t wc = (3u + c) << 16 | 44;
        if (c == 2) { A(wc, tv[c], m1v[c], m1, m1); A(wc, tv[c], p1v[c], p1, p1); A(wc, ti[c], i255v[c], i255, i255); }
        if (c == 3) { A(wc, tv[c], m1v[c], m1, m1, m1); A(wc, tv[c], p1v[c], p1, p1, p1); A(wc, ti[c], i255v[c], i255, i255, i255); }
        if (c == 4) { A(wc, tv[c], m1v[c], m1, m1, m1, m1); A(wc, tv[c], p1v[c], p1, p1, p1, p1); A(wc, ti[c], i255v[c], i255, i255, i255, i255); }
    }
    if (bl) {
        A(4u << 16 | 43, tfloat, f0, 0); A(4u << 16 | 43, tfloat, f255, 0x437f0000u);   /* 0, 255 */
        A(7u << 16 | 44, tv[4], z4, f0, f0, f0, f0); A(7u << 16 | 44, tv[4], f127v, c127, c127, c127, c127);
        A(4u << 16 | 43, tint, i24, 24); A(7u << 16 | 44, ti[4], i24v, i24, i24, i24, i24);
        if (fetch == VK_SNB_FETCH_TILE) {
            if (add_img) A(9u << 16 | 25, img, tfloat, 4173, 0, 0, 0, 2, 0);   /* OpTypeImage float TileImageDataEXT */
            A(4u << 16 | 32, ptr, 4172, img);                                   /* TileImageEXT storage */
            for (uint32_t j = 0; j < nout; j++) if (var[j]) A(4u << 16 | 59, ptr, var[j], 4172);
        } else if (fetch == VK_SNB_FETCH_LOCAL_READ) {
            if (add_img) A(9u << 16 | 25, img, tfloat, 6, 0, 0, 0, 2, 0);      /* a float SubpassData image (input attachment) */
            A(4u << 16 | 32, ptr, 0, img);                                      /* UniformConstant */
            for (uint32_t j = 0; j < nout; j++) if (var[j]) A(4u << 16 | 59, ptr, var[j], 0);
            A(4u << 16 | 43, tint, i0, 0); A(5u << 16 | 44, ti[2], c00, i0, i0);
        } else {
            if (add_img) A(9u << 16 | 25, img, tfloat, 1, 0, 0, 0, 1, 0);      /* a sampled 2D float image */
            A(4u << 16 | 32, ptr, 0, img);                                      /* UniformConstant */
            for (uint32_t j = 0; j < nout; j++) if (var[j]) A(4u << 16 | 59, ptr, var[j], 0);
            A(4u << 16 | 43, tint, i0, 0);
            if (add_fcptr) A(4u << 16 | 32, fcptr, 1, tv[4]);
            if (add_fc) A(4u << 16 | 59, fcptr, fcvar, 1);
        }
    }
    /* the wrapper */
    uint32_t nc[64], nnc = 0;   /* results that must not be contracted (fused) */
    B(5u << 16 | 54, void_type, wrapper, 0, function_type); B(2u << 16 | 248, label);
    B(4u << 16 | 57, void_type, called, entry);
    for (uint32_t j = 0; j < nout; j++) {
        uint32_t c = comps[j], ft = tv[c], it = ti[c];
        uint32_t x = bound++, cl = bound++, s = bound++, r = bound++, iv = bound++, b = bound++, f = bound++, e = bound++;
        B(4u << 16 | 61, ft, x, outs[j]);
        uint32_t val = x;
        if (var[j]) {   /* blend this location first (see the top of this file) */
            const vk_snorm_blend_loc *bk = &bl->loc[ids[outs[j]].location];
            uint32_t v4 = tv[4], iv4 = ti[4], sc[4], ac = bk->comps;
            for (uint32_t q = 0; q < 4; q++) {   /* the source as a vec4, clamped */
                if (!(keep[j] >> q & 1)) sc[q] = f0;
                else if (c == 1) sc[q] = x;
                else { sc[q] = bound++; B(5u << 16 | 81, tfloat, sc[q], x, q); }
            }
            uint32_t src = bound++, S = bound++;
            B(7u << 16 | 80, v4, src, sc[0], sc[1], sc[2], sc[3]);
            B(8u << 16 | 12, v4, S, glsl, 43, src, m1v[4], p1v[4]);
            uint32_t u = bound++;   /* the attachment's value through its UNORM view */
            if (fetch == VK_SNB_FETCH_TILE) { uint32_t t = bound++; B(4u << 16 | 61, img, t, var[j]); B(4u << 16 | 4160, v4, u, t); }
            else if (fetch == VK_SNB_FETCH_LOCAL_READ) { uint32_t t = bound++; B(4u << 16 | 61, img, t, var[j]); B(5u << 16 | 98, v4, u, t, c00); }   /* OpImageRead */
            else {
                uint32_t fc = bound++, xy = bound++, ixy = bound++, t = bound++;
                B(4u << 16 | 61, v4, fc, fcvar); B(7u << 16 | 79, tv[2], xy, fc, fc, 0, 1); B(4u << 16 | 110, ti[2], ixy, xy);
                B(4u << 16 | 61, img, t, var[j]); B(7u << 16 | 95, v4, u, t, ixy, 2, i0);   /* OpImageFetch, Lod 0 */
            }
            uint32_t ub = bound++, ur = bound++, st = bound++, ng = bound++, n255 = bound++, sm = bound++, sf = bound++, dq = bound++, d4 = bound++, D = d4;
            (void)iv4; (void)i24v;
            B(5u << 16 | 142, v4, ub, u, f255);              /* the byte: RoundEven(u * 255) */
            B(6u << 16 | 12, v4, ur, glsl, 2, ub);
            /* as int8, in float (exact on 0..255; the module's int type may be unsigned, and a negative value through a
               uint-typed OpConvertSToF is left to the compiler's reading of the operand type): r - 256 * (r > 127) */
            B(7u << 16 | 12, v4, st, glsl, 48, ur, f127v);   /* Step(r, 127): 1 while r <= 127 */
            B(5u << 16 | 131, v4, ng, p1v[4], st);           /* 1 when r >= 128 */
            B(5u << 16 | 142, v4, n255, ng, f255);
            B(5u << 16 | 131, v4, sm, ur, n255);
            B(5u << 16 | 131, v4, sf, sm, ng);               /* r - 255 n - n */
            B(5u << 16 | 136, v4, dq, sf, f127v);            /* s / 127, at least -1 */
            B(7u << 16 | 12, v4, d4, glsl, 40, dq, m1v[4]);
            if (ac < 4) { D = bound++; B(6u << 16 | 82, v4, D, p1, d4, 3); }   /* no alpha in the attachment: 1 */
            uint32_t t1 = 0, t2 = 0;
            if (bk->eq_rgb < VK_SNB_EQ_MIN || bk->eq_a < VK_SNB_EQ_MIN) {   /* factors and products */
                uint32_t fvs[11] = {0}, fl[4] = {bk->src_rgb, bk->src_a, bk->dst_rgb, bk->dst_a}, F[2];
                for (int q = 0; q < 4; q++) {
                    uint32_t fq = fl[q], base = VK_SNB_OM(fq) ? fq - 1 : fq;
                    for (int pass = 0; pass < 2; pass++) {   /* the factor a ONE_MINUS form is of, then the form */
                        uint32_t want = pass ? fq : base, id;
                        if (fvs[want]) continue;
                        switch (want) {
                        case VK_SNB_F_ZERO: id = z4; break;
                        case VK_SNB_F_ONE: id = p1v[4]; break;
                        case VK_SNB_F_SRC_COLOR: id = S; break;
                        case VK_SNB_F_DST_COLOR: id = D; break;
                        case VK_SNB_F_SRC_ALPHA: id = bound++; B(9u << 16 | 79, v4, id, S, S, 3, 3, 3, 3); break;
                        case VK_SNB_F_DST_ALPHA: id = bound++; B(9u << 16 | 79, v4, id, D, D, 3, 3, 3, 3); break;
                        default: id = bound++; B(5u << 16 | 131, v4, id, p1v[4], fvs[base]); break;   /* 1 - the factor before it */
                        }
                        fvs[want] = id;
                    }
                }
                for (int q = 0; q < 2; q++) {   /* source, destination: colour lanes from the colour factor, alpha from the alpha one */
                    uint32_t fr = fl[2 * q], fa = fl[2 * q + 1], id = fvs[fr];
                    if (fr != fa) { id = bound++; B(9u << 16 | 79, v4, id, fvs[fr], fvs[fa], 0, 1, 2, 7); }
                    if (VK_SNB_OM(fr) || VK_SNB_OM(fa)) { uint32_t k2 = bound++; B(8u << 16 | 12, v4, k2, glsl, 43, id, m1v[4], p1v[4]); id = k2; }
                    F[q] = id;
                }
                t1 = bound++; t2 = bound++; nc[nnc++] = t1; nc[nnc++] = t2;
                B(5u << 16 | 133, v4, t1, S, F[0]); B(5u << 16 | 133, v4, t2, D, F[1]);
            }
            uint32_t eq[2] = {bk->eq_rgb, bk->eq_a}, R2[2] = {0, 0};
            for (int q = 0; q < 2; q++) {
                if (q && eq[1] == eq[0]) { R2[1] = R2[0]; break; }
                uint32_t id = bound++;
                switch (eq[q]) {
                case VK_SNB_EQ_ADD: B(5u << 16 | 129, v4, id, t1, t2); nc[nnc++] = id; break;
                case VK_SNB_EQ_SUB: B(5u << 16 | 131, v4, id, t1, t2); nc[nnc++] = id; break;
                case VK_SNB_EQ_REV_SUB: B(5u << 16 | 131, v4, id, t2, t1); nc[nnc++] = id; break;
                case VK_SNB_EQ_MIN: B(7u << 16 | 12, v4, id, glsl, 37, S, D); break;
                default: B(7u << 16 | 12, v4, id, glsl, 40, S, D); break;
                }
                R2[q] = id;
            }
            uint32_t R = R2[0], Rc = bound++;
            if (R2[1] != R2[0]) { R = bound++; B(9u << 16 | 79, v4, R, R2[0], R2[1], 0, 1, 2, 7); }
            B(8u << 16 | 12, v4, Rc, glsl, 43, R, m1v[4], p1v[4]);
            val = Rc;   /* back to the output's components */
            if (c == 1) { val = bound++; B(5u << 16 | 81, tfloat, val, Rc, 0); }
            else if (c == 2) { val = bound++; B(7u << 16 | 79, ft, val, Rc, Rc, 0, 1); }
            else if (c == 3) { val = bound++; B(8u << 16 | 79, ft, val, Rc, Rc, 0, 1, 2); }
        }
        B(8u << 16 | 12, ft, cl, glsl, 43, val, m1v[c], p1v[c]);   /* FClamp */
        if (c > 1) B(5u << 16 | 142, ft, s, cl, c127);          /* OpVectorTimesScalar */
        else B(5u << 16 | 133, ft, s, cl, c127);                /* OpFMul */
        B(6u << 16 | 12, ft, r, glsl, 2, s);                    /* RoundEven */
        B(4u << 16 | 110, it, iv, r);                           /* OpConvertFToS */
        B(5u << 16 | 199, it, b, iv, i255v[c]);                 /* OpBitwiseAnd: the byte */
        B(4u << 16 | 111, ft, f, b);                            /* OpConvertSToF */
        if (c > 1) B(5u << 16 | 142, ft, e, f, inv255);
        else B(5u << 16 | 133, ft, e, f, inv255);
        B(3u << 16 | 62, outs[j], e);
    }
    B(1u << 16 | 253); B(1u << 16 | 56);
    /* blend: the annotations (the variables' location or set and binding, FragCoord, NoContraction) */
    if (bl) {
        for (uint32_t j = 0; j < nout; j++) if (var[j]) {
            uint32_t L = ids[outs[j]].location;
            if (fetch == VK_SNB_FETCH_TILE) N(4u << 16 | 71, var[j], 30, L);
            else { N(4u << 16 | 71, var[j], 34, set); N(4u << 16 | 71, var[j], 33, binding + L); }
            if (fetch == VK_SNB_FETCH_LOCAL_READ) N(4u << 16 | 71, var[j], 43, L);   /* InputAttachmentIndex */
        }
        if (add_fc) N(4u << 16 | 71, fcvar, 11, 15);
        for (uint32_t q = 0; q < nnc; q++) N(3u << 16 | 71, nc[q], 42);
    }
    /* the interface the entry point adds: FragCoord if added or not listed; the new variables from SPIR-V 1.4 on */
    uint32_t iface[10], nif = 0, listed_fc = 0;
    if (bl && entry_at) {   /* the interface ids follow the name (a nul-terminated string from word 3) */
        uint32_t en = w[entry_at] >> 16, q = 3;
        while (q < en && (w[entry_at + q] & 0xffu) && (w[entry_at + q] >> 8 & 0xffu) && (w[entry_at + q] >> 16 & 0xffu) && (w[entry_at + q] >> 24)) q++;
        for (q++; q < en; q++) if (fcvar && w[entry_at + q] == fcvar) listed_fc = 1;
    }
    if (bl && fetch == VK_SNB_FETCH_SAMPLED && !listed_fc) iface[nif++] = fcvar;
    if (bl && w[1] >= 0x00010400) for (uint32_t j = 0; j < nout; j++) if (var[j]) iface[nif++] = var[j];
    o = malloc((nw + 16 + ka + kd + nif + kb) * sizeof *o);
    if (!o) goto bad;
    size_t k = 5;
    memcpy(o, w, 20);
    for (size_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 65535;
        if (bl && i == caps_end && cap_need) {   /* TileImageColorReadAccessEXT and SPV_EXT_shader_tile_image; InputAttachment */
            if (!have_cap) { o[k++] = 2u << 16 | 17; o[k++] = cap_need; }
            if (fetch == VK_SNB_FETCH_TILE && !have_ext) { o[k++] = 8u << 16 | 10; memcpy(o + k, "SPV_EXT_shader_tile_image\0\0\0", 28); k += 7; }
        }
        if (i == memory_model && add_glsl) { o[k++] = 6u << 16 | 11; o[k++] = glsl; memcpy(o + k, "GLSL.std.450\0\0\0", 16); k += 4; }
        if (bl && i == annot_end) { memcpy(o + k, annot, ka * sizeof *o); k += ka; }
        if (i == functions) { memcpy(o + k, decl, kd * sizeof *o); k += kd; }
        memcpy(o + k, w + i, n * 4);
        if (op == 15 && n >= 4 && w[i + 2] == entry) {                                   /* the entry point is the wrapper */
            o[k + 2] = wrapper;
            if (nif) { memcpy(o + k + n, iface, nif * sizeof *o); o[k] = (n + nif) << 16 | 15; k += nif; }
        }
        if ((op == 16 || op == 331) && n >= 3 && w[i + 1] == entry) o[k + 1] = wrapper;  /* and so are its execution modes */
        k += n; i += n;
    }
    memcpy(o + k, body, kb * sizeof *o); k += kb;
#undef A
#undef N
#undef B
#undef VK_SNB_EMIT
    o[3] = bound; *out_nw = k;
    free(ids); free(decl); free(annot); free(body); return o;
refuse:
    *done = ~0u;
bad:
    free(ids); free(decl); free(annot); free(body); free(o); return NULL;
}
/* the encoding alone (P3 phase 2): w / nw a fragment module; mask: colour locations to encode. As vk_spirv_snorm8. */
static uint32_t *vk_spirv_snorm_out(const uint32_t *w, size_t nw, uint32_t mask, size_t *out_nw, uint32_t *done) {
    return vk_spirv_snorm8(w, nw, mask, NULL, VK_SNB_FETCH_TILE, 0, 0, out_nw, done);
}
/* the blend of bl's locations, then the encoding of mask's (A2); fetch, set, binding as above */
static uint32_t *vk_spirv_snorm_blend(const uint32_t *w, size_t nw, uint32_t mask, const vk_snorm_blend *bl, int fetch, uint32_t set,
                                      uint32_t binding, size_t *out_nw, uint32_t *done) {
    if (!bl) { *done = ~0u; return NULL; }
    return vk_spirv_snorm8(w, nw, mask, bl, fetch, set, binding, out_nw, done);
}
