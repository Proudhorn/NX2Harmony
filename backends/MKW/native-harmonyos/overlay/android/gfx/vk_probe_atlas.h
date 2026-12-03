/* TOTK_OHOS_MKW_PROBE_ATLAS=1 (Mario Kart World only, default off; vk_draw.c's vk_probe_atlas.inc, the plan's C3): the pure
   parts, tested on the host (tools/sparse_selftest T22: t_probe_atlas.c, and t_probe_atlas_gpu.c on lavapipe).

   The environment-probe filter chain renders 3 chains x 6 levels (32x32 .. 1x1) as 18 one-draw passes into six
   B10G11R11 targets (cube faces at mip >= 1), and each such pass costs the GPU about the same whatever its size. With the
   switch the levels of a frame are drawn into one scratch pass instead: one 2D array image of six layers (attachment i =
   layer i), 192x96, a 32x32 cell for each level (VK_PA_COLS x VK_PA_ROWS), each draw with its viewport and scissor moved
   to its cell; then the cells are copied to the levels they stand for. Both chain fragment shaders read gl_FragCoord.w
   alone, never x or y (checked when they are loaded: vk_shader.c, spirv_fragcoord_xy), so a draw moved by whole pixels
   gives the same values. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

enum { VK_PA_CELL = 32, VK_PA_COLS = 6, VK_PA_ROWS = 3, VK_PA_CELLS = VK_PA_COLS * VK_PA_ROWS, VK_PA_LAYERS = 6,
       VK_PA_W = VK_PA_COLS * VK_PA_CELL, VK_PA_H = VK_PA_ROWS * VK_PA_CELL };

/* The two filter shaders (artifacts/runs/mkw-race3-pd/passdump/index.txt:202-237): the guest shader hashes; any translation
   of them qualifies once its module passes vk_pa_spirv_full and spirv_fragcoord_xy. The vertex shader they are drawn with,
   with this translation only: its position is (2 a0.x, 2 a0.y, 1, 1) (its disassembly; vk_pa_clip below). */
#define VK_PA_FS_A "4744589bb8f9f7ddc6dc4a9a8f4597d6132a31f662451c2cd88b08be05447999"
#define VK_PA_FS_B "765844f5609bb11b221bd1f8c463761f2fdfcd551d1d4af30a4ff3a7f5550ae9"
#define VK_PA_VS "b98b715804d846dc56de065b610e3c765017efeff028d6118c1924d9e322ae3c-b7530f698e76"
static inline int vk_pa_fs_key(const char *key) { return key && (!strncmp(key, VK_PA_FS_A, 64) || !strncmp(key, VK_PA_FS_B, 64)); }
int vk_probe_atlas_wants(const char *key);   /* vk_draw.c: the switch is on and key is one of the two (vk_shader.c, any thread) */

/* Cell k's top-left corner in the scratch image (k < VK_PA_CELLS): 32-aligned, so a level never shares a 32x32 tile with
   another. */
static inline void vk_pa_cell_origin(unsigned k, int32_t *x, int32_t *y) {
    *x = (int32_t)(k % VK_PA_COLS) * VK_PA_CELL; *y = (int32_t)(k / VK_PA_COLS) * VK_PA_CELL;
}

/* The chain vertex shader b98b7158's clip position of an attribute value: x, y doubled; z and w are 1 (z = fma(1, 0.5,
   0.5)), so nothing is clipped in depth (0 <= z <= w) and w = 1 everywhere. */
static inline void vk_pa_clip(const float a[2], float out[2]) { out[0] = a[0] * 2.0f; out[1] = a[1] * 2.0f; }

/* An IEEE half (vertex format R16G16[B16A16]_SFLOAT) as a float; NaN / infinity give NaN. */
static inline float vk_pa_half(uint16_t h) {
    unsigned e = h >> 10 & 31, m = h & 1023;
    if (e == 31) return NAN;
    float v = ldexpf((float)(e ? m + 1024 : m), e ? (int)e - 25 : -24);
    return h & 0x8000 ? -v : v;
}

/* Every pixel centre of the viewport is covered by the triangle and it is not culled: xy are the three clip positions
   (w = 1) in vertex order; cull is NVN's face (0 none, 1 front, 2 back, 3 both); front_ccw: the draw's VkFrontFace is
   COUNTER_CLOCKWISE (vk_draw.c dynamic_state). The triangle must hold the closed square [-1, 1]^2 (each corner on or
   inside every edge): the centres lie strictly inside it, so no edge rule decides one. vk_draw.c's viewport has a negative
   height, framebuffer y = -clip y up to scale and offset: Vulkan's area a = -1/2 sum(xf_i yf_i+1 - xf_i+1 yf_i) then has
   the sign of the clip-space sum(x_i y_i+1 - x_i+1 y_i), and a > 0 is front-facing for COUNTER_CLOCKWISE. Coordinates
   beyond +-16 (far outside a full-screen triangle's) or not finite are refused. */
static inline int vk_pa_covers(const float xy[3][2], int cull, int front_ccw) {
    for (int i = 0; i < 3; i++) for (int k = 0; k < 2; k++) if (!isfinite(xy[i][k]) || fabsf(xy[i][k]) > 16.0f) return 0;
    double s = 0;
    for (int i = 0; i < 3; i++) { int j = (i + 1) % 3; s += (double)xy[i][0] * xy[j][1] - (double)xy[j][0] * xy[i][1]; }
    if (s == 0) return 0;
    int front = front_ccw ? s > 0 : s < 0;
    if (cull == 3 || (cull == 1 && front) || (cull == 2 && !front)) return 0;
    for (unsigned c = 0; c < 4; c++) {
        double cx = c & 1 ? 1.0 : -1.0, cy = c & 2 ? 1.0 : -1.0;
        for (int i = 0; i < 3; i++) {
            int j = (i + 1) % 3;
            double e = ((double)xy[j][0] - xy[i][0]) * (cy - xy[i][1]) - ((double)xy[j][1] - xy[i][1]) * (cx - xy[i][0]);
            if (s > 0 ? e < 0 : e > 0) return 0;
        }
    }
    return 1;
}

/* An attachment's place in its real image: the image (as an integer, so the host test needs no Vulkan objects), mip level
   and array layer of the render-target view begin_rendering would attach. */
typedef struct { uint64_t img; uint32_t level, layer; } vk_pa_sub;

/* One cell's copies: attachment i (scratch layer i) at (cx, cy), w x h, into sub[i]. Attachments next to each other with the
   same image and level and the next layer make one region (a chain's six faces: one region of six layers). Returns how
   many regions; img[k] is region k's destination. */
static inline unsigned vk_pa_cell_regions(const vk_pa_sub *sub, unsigned n, int32_t cx, int32_t cy, uint32_t w, uint32_t h,
                                          uint64_t *img, VkImageCopy *reg) {
    unsigned nr = 0;
    for (unsigned i = 0; i < n; ) {
        unsigned k = 1;
        while (i + k < n && sub[i + k].img == sub[i].img && sub[i + k].level == sub[i].level && sub[i + k].layer == sub[i].layer + k) k++;
        img[nr] = sub[i].img;
        reg[nr] = (VkImageCopy){{VK_IMAGE_ASPECT_COLOR_BIT, 0, i, k}, {cx, cy, 0},
                                {VK_IMAGE_ASPECT_COLOR_BIT, sub[i].level, sub[i].layer, k}, {0, 0, 0}, {w, h, 1}};
        nr++; i += k;
    }
    return nr;
}

/* The copies in vkCmdCopyImage calls: one call per destination image, its regions in the order they were planned.
   ord[] gets the region indices grouped by image (images in order of first appearance); first[g] / count[g] are group g's
   part of ord. Returns the number of groups. */
static inline unsigned vk_pa_group(const uint64_t *img, unsigned n, unsigned *ord, unsigned *first, unsigned *count) {
    unsigned ng = 0, no = 0;
    for (unsigned i = 0; i < n; i++) {
        int seen = 0;
        for (unsigned j = 0; j < i && !seen; j++) seen = img[j] == img[i];
        if (seen) continue;
        first[ng] = no; count[ng] = 0;
        for (unsigned j = i; j < n; j++) if (img[j] == img[i]) { ord[no++] = j; count[ng]++; }
        ng++;
    }
    return ng;
}

/* A fragment module's output locations 0-7 it stores whole on every invocation: one function of one block (no branch,
   loop, switch, kill, demote, terminate or call), each location's four components stored through an access chain with a
   constant component, or the whole vector stored at once. 0 when an output is stored any other way (an unknown pointer,
   OpCopyMemory) or the module is not understood. vk_shader.c also wants spirv_fragcoord_xy() == 0 (FragCoord.w alone). */
static inline uint8_t vk_pa_spirv_full(const uint32_t *w, size_t nw) {
    if (nw < 5 || w[0] != 0x07230203u || !w[3] || w[3] > (1u << 22)) return 0;
    uint32_t bound = w[3];
    int8_t *loc = malloc(bound), *chain_loc = malloc(bound), *cval = malloc(bound);
    uint8_t *out = calloc(bound, 1), *chain_comp = calloc(bound, 1);
    uint8_t res = 0;
    if (!loc || !chain_loc || !cval || !out || !chain_comp) goto done;
    memset(loc, -1, bound); memset(chain_loc, -1, bound); memset(cval, -1, bound);
    unsigned functions = 0, labels = 0, comp[8] = {0}; int bad = 0;
    for (size_t i = 5; i < nw && !bad; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffffu;
        if (!n || i + n > nw) { bad = 1; break; }
        const uint32_t *a = w + i;
        switch (op) {
        case 71: if (n >= 4 && a[1] < bound && a[2] == 30) loc[a[1]] = a[3] < 8 ? (int8_t)a[3] : 8; break;   /* OpDecorate Location */
        case 43: if (n == 4 && a[2] < bound && a[3] < 4) cval[a[2]] = (int8_t)a[3]; break;                    /* OpConstant (small) */
        case 59: if (n >= 4 && a[2] < bound && a[3] == 3) out[a[2]] = 1; break;                                /* OpVariable Output */
        case 54: functions++; break;
        case 248: labels++; break;
        case 57: case 246: case 247: case 249: case 250: case 251: case 252: case 255: case 4416: case 5380: bad = 1; break;
        case 63: case 64: if (n >= 3 && ((a[1] < bound && out[a[1]]) || (a[1] < bound && chain_loc[a[1]] >= 0))) bad = 1; break;
        case 65: case 66:                                                                                     /* OpAccessChain */
            if (n >= 4 && a[3] < bound && out[a[3]]) {
                if (n != 5 || a[2] >= bound || a[4] >= bound || cval[a[4]] < 0 || loc[a[3]] < 0) { bad = 1; break; }
                chain_loc[a[2]] = loc[a[3]]; chain_comp[a[2]] = (uint8_t)cval[a[4]];
            }
            break;
        case 62:                                                                                              /* OpStore */
            if (n >= 3 && a[1] < bound) {
                if (out[a[1]]) { if (loc[a[1]] < 0) bad = 1; else if (loc[a[1]] < 8) comp[loc[a[1]]] |= 15; }
                else if (chain_loc[a[1]] >= 0) { if (chain_loc[a[1]] < 8) comp[chain_loc[a[1]]] |= 1u << chain_comp[a[1]]; }
            }
            break;
        }
        i += n;
    }
    if (!bad && functions == 1 && labels == 1)
        for (int l = 0; l < 8; l++) if (comp[l] == 15) res |= (uint8_t)(1u << l);
done:
    free(loc); free(chain_loc); free(cval); free(out); free(chain_comp);
    return res;
}
