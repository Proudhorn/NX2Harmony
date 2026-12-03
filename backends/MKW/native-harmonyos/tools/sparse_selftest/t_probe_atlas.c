/* T22: TOTK_OHOS_MKW_PROBE_ATLAS's pure parts (overlay android/gfx/vk_probe_atlas.h) on the host.
     T22.1 the cells: 18 of 32x32 in the 192x96 scratch image, 32-aligned, disjoint, every level 32x32 .. 1x1 inside its own.
     T22.2 vk_pa_covers against a brute-force model: the pixel centres of viewports 1x1 .. 32x32 tested against the triangle's
           edges, and Vulkan's facing from its area in framebuffer space with vk_draw.c's y-flipped viewport. Every triangle it
           accepts covers every centre and is drawn (soundness, 200000 random triangles); the full-screen triangles are accepted
           in both windings when not culled (completeness where it matters); negative controls: half-screen, culled, degenerate,
           NaN, far away.
     T22.3 vk_pa_half: known values, NaN / infinity, every finite half against ldexp.
     T22.4 vk_pa_cell_regions / vk_pa_group: a chain's six faces one region of six layers at its layer base (6 for 765844f5's
           second chain), split where an image, a level or the next layer differs; offsets, extents; grouped by image in order
           of first appearance, every region once.
     T22.5 vk_pa_spirv_full (and vk_shader.c's spirv_fragcoord_xy, lifted by run.py) on modules given on the command line:
           <name>=<path> with name game (the two chain shaders: outputs 0-7 whole, xy not read), plain (t_probe_atlas.frag:
           0x3f), xy (its XY variant: xy read), neg (NEG_KILL / NEG_BRANCH / NEG_MISSING / NEG_CALL: not 0x3f). A game module
           that is absent is a SKIP. */
#include <vulkan/vulkan.h>
#include "vk_probe_atlas.h"
#include "selftest.h"
#ifdef PA_FRAGCOORD
#include PA_FRAGCOORD   /* run.py: vk_shader.c's spirv_fragcoord_xy, as it is there */
#endif

static void t1(void) {
    item_begin();
    uint8_t used[VK_PA_H][VK_PA_W]; memset(used, 0, sizeof used);
    for (unsigned k = 0; k < VK_PA_CELLS; k++) {
        int32_t x, y; vk_pa_cell_origin(k, &x, &y);
        CHECK(x % VK_PA_CELL == 0 && y % VK_PA_CELL == 0, "cell %u at %d,%d not aligned", k, x, y);
        CHECK(x >= 0 && y >= 0 && x + VK_PA_CELL <= VK_PA_W && y + VK_PA_CELL <= VK_PA_H, "cell %u at %d,%d outside", k, x, y);
        if (x < 0 || y < 0 || x + VK_PA_CELL > VK_PA_W || y + VK_PA_CELL > VK_PA_H) continue;
        for (int j = 0; j < VK_PA_CELL; j++) for (int i = 0; i < VK_PA_CELL; i++) { CHECK(!used[y + j][x + i], "cells overlap at %d,%d", x + i, y + j); used[y + j][x + i] = 1; }
    }
    CHECK(VK_PA_CELLS == 18 && VK_PA_W == 192 && VK_PA_H == 96 && VK_PA_LAYERS == 6, "layout constants");
    item_end("T22.1", "18 cells of 32x32 in 192x96, aligned and disjoint");
}

/* the model: Vulkan's area with a viewport of W x -H at (0, H) (vk_draw.c dynamic_state), its facing, every centre inside */
static int model(const float xy[3][2], int cull, int front_ccw, unsigned W, unsigned H, int *drawn) {
    double xf[3], yf[3], a = 0;
    for (int i = 0; i < 3; i++) { xf[i] = (xy[i][0] + 1.0) * W / 2.0; yf[i] = H + (xy[i][1] + 1.0) * -(double)H / 2.0; }
    for (int i = 0; i < 3; i++) { int j = (i + 1) % 3; a += xf[i] * yf[j] - xf[j] * yf[i]; }
    a *= -0.5;
    int front = front_ccw ? a > 0 : a < 0;
    *drawn = a != 0 && !(cull == 3 || (cull == 1 && front) || (cull == 2 && !front));
    if (!*drawn) return 0;
    for (unsigned py = 0; py < H; py++) for (unsigned px = 0; px < W; px++) {
        double cx = px + 0.5, cy = py + 0.5;
        int pos = 0, neg = 0;
        for (int i = 0; i < 3; i++) { int j = (i + 1) % 3; double e = (xf[j] - xf[i]) * (cy - yf[i]) - (yf[j] - yf[i]) * (cx - xf[i]); pos |= e > 0; neg |= e < 0; }
        if (pos && neg) return 0;   /* outside (a centre exactly on an edge counts as inside here: the model is lenient) */
    }
    return 1;
}
static void t2(void) {
    item_begin();
    static const unsigned sizes[] = {1, 2, 4, 8, 16, 32};
    uint64_t accepted = 0;
    for (int n = 0; n < 200000; n++) {
        float xy[3][2];
        for (int i = 0; i < 3; i++) for (int k = 0; k < 2; k++) xy[i][k] = (float)((int)rnd_below(161) - 80) / 16.0f;   /* -5 .. 5 in 1/16 */
        if (n % 4 == 0) { xy[0][0] = -1; xy[0][1] = -1; }   /* near the full-screen ones too */
        int cull = (int)rnd_below(4), ccw = (int)rnd_below(2);
        if (!vk_pa_covers(xy, cull, ccw)) continue;
        accepted++;
        for (unsigned s = 0; s < 6; s++) for (unsigned t = 0; t < 6; t += 5) {
            int drawn; int ok = model(xy, cull, ccw, sizes[s], sizes[t], &drawn);
            CHECK(ok && drawn, "accepted (%g,%g)(%g,%g)(%g,%g) cull %d ccw %d: %ux%u %s", xy[0][0], xy[0][1], xy[1][0], xy[1][1], xy[2][0], xy[2][1], cull, ccw,
                  sizes[s], sizes[t], drawn ? "a centre outside" : "culled");
        }
    }
    CHECK(accepted > 1000, "only %llu random triangles accepted", (unsigned long long)accepted);
    /* the full-screen triangle (a = (-0.5,-0.5), (1.5,-0.5), (-0.5,1.5) doubled) in both windings */
    const float fs[3][2] = {{-1, -1}, {3, -1}, {-1, 3}}, rv[3][2] = {{-1, -1}, {-1, 3}, {3, -1}};
    for (int cull = 0; cull < 4; cull++) for (int ccw = 0; ccw < 2; ccw++) for (int w = 0; w < 2; w++) {
        const float (*tri)[2] = w ? rv : fs; int drawn; model(tri, cull, ccw, 32, 32, &drawn);
        int got = vk_pa_covers(tri, cull, ccw), ok = model(tri, cull, ccw, 32, 32, &drawn);
        CHECK(got == (ok && drawn), "full-screen winding %d cull %d ccw %d: %d, model %d", w, cull, ccw, got, ok && drawn);
    }
    CHECK(vk_pa_covers(fs, 0, 1) && vk_pa_covers(rv, 0, 0) && vk_pa_covers(fs, 2, 0) == !vk_pa_covers(fs, 1, 0), "full-screen verdicts");
    /* negative controls */
    const float half[3][2] = {{-1, -1}, {1, -1}, {-1, 1}}, degen[3][2] = {{-1, -1}, {3, -1}, {1, -1}}, far[3][2] = {{-1, -1}, {40, -1}, {-1, 40}};
    float nan_[3][2] = {{-1, -1}, {3, -1}, {-1, 3}}; nan_[1][0] = NAN;
    CHECK(!vk_pa_covers(half, 0, 1), "half-screen accepted");
    CHECK(!vk_pa_covers(degen, 0, 1), "degenerate accepted");
    CHECK(!vk_pa_covers(far, 0, 1), "far vertices accepted");
    CHECK(!vk_pa_covers(nan_, 0, 1), "NaN accepted");
    CHECK(!vk_pa_covers(fs, 3, 1) && !vk_pa_covers(fs, 3, 0), "cull front and back accepted");
    item_end("T22.2", "vk_pa_covers: accepted triangles cover every pixel centre and are drawn (brute-force model, 1x1..32x32); full-screen in both windings; negatives refused");
}

static void t3(void) {
    item_begin();
    CHECK(vk_pa_half(0x3c00) == 1.0f && vk_pa_half(0xbc00) == -1.0f && vk_pa_half(0x3800) == 0.5f && vk_pa_half(0xb800) == -0.5f &&
          vk_pa_half(0x3e00) == 1.5f && vk_pa_half(0x4000) == 2.0f && vk_pa_half(0) == 0.0f && vk_pa_half(1) == ldexpf(1, -24), "known halves");
    CHECK(isnan(vk_pa_half(0x7c00)) && isnan(vk_pa_half(0xfc00)) && isnan(vk_pa_half(0x7e00)), "infinity / NaN not NaN");
    for (unsigned h = 0; h < 65536; h++) {
        unsigned e = h >> 10 & 31, m = h & 1023; if (e == 31) continue;
        double ref = e ? ldexp(1.0 + m / 1024.0, (int)e - 15) : ldexp(m / 1024.0, -14);
        if (h & 0x8000) ref = -ref;
        CHECK((double)vk_pa_half((uint16_t)h) == ref, "half %#x: %g, want %g", h, (double)vk_pa_half((uint16_t)h), ref);
    }
    item_end("T22.3", "vk_pa_half: every finite half exact, infinity and NaN as NaN");
}

static void t4(void) {
    item_begin();
    uint64_t img[8]; VkImageCopy r[8];
    vk_pa_sub a[6], b[6], c[6];
    for (unsigned i = 0; i < 6; i++) { a[i] = (vk_pa_sub){0xA, 3, i}; b[i] = (vk_pa_sub){0xB, 2, 6 + i}; c[i] = (vk_pa_sub){0xA, 1, i}; }
    unsigned n = vk_pa_cell_regions(a, 6, 96, 32, 4, 4, img, r);
    CHECK(n == 1 && img[0] == 0xA, "six faces: %u regions", n);
    CHECK(r[0].srcSubresource.mipLevel == 0 && r[0].srcSubresource.baseArrayLayer == 0 && r[0].srcSubresource.layerCount == 6 &&
          r[0].srcOffset.x == 96 && r[0].srcOffset.y == 32 && r[0].dstSubresource.mipLevel == 3 && r[0].dstSubresource.baseArrayLayer == 0 &&
          r[0].dstSubresource.layerCount == 6 && r[0].dstOffset.x == 0 && r[0].dstOffset.y == 0 && r[0].extent.width == 4 && r[0].extent.height == 4 &&
          r[0].extent.depth == 1 && r[0].srcSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT, "six faces: region");
    n = vk_pa_cell_regions(b, 6, 0, 64, 32, 32, img, r);
    CHECK(n == 1 && r[0].dstSubresource.baseArrayLayer == 6 && r[0].dstSubresource.layerCount == 6 && r[0].dstSubresource.mipLevel == 2, "layer base 6");
    vk_pa_sub m[6] = {{0xA, 1, 0}, {0xA, 1, 1}, {0xA, 1, 3}, {0xB, 1, 4}, {0xB, 2, 5}, {0xB, 2, 6}};
    n = vk_pa_cell_regions(m, 6, 32, 0, 16, 16, img, r);
    CHECK(n == 4, "mixed: %u regions, want 4", n);
    if (n == 4) {
        CHECK(img[0] == 0xA && r[0].srcSubresource.baseArrayLayer == 0 && r[0].dstSubresource.layerCount == 2, "run 0");
        CHECK(img[1] == 0xA && r[1].srcSubresource.baseArrayLayer == 2 && r[1].dstSubresource.baseArrayLayer == 3 && r[1].dstSubresource.layerCount == 1, "run 1 (layer gap)");
        CHECK(img[2] == 0xB && r[2].srcSubresource.baseArrayLayer == 3 && r[2].dstSubresource.mipLevel == 1 && r[2].dstSubresource.layerCount == 1, "run 2 (image)");
        CHECK(img[3] == 0xB && r[3].srcSubresource.baseArrayLayer == 4 && r[3].dstSubresource.mipLevel == 2 && r[3].dstSubresource.baseArrayLayer == 5 &&
              r[3].srcSubresource.layerCount == 2, "run 3 (level)");
        unsigned total = 0; for (unsigned k = 0; k < n; k++) total += r[k].srcSubresource.layerCount;
        CHECK(total == 6, "layers covered %u", total);
    }
    /* grouping: three chains' cells (A, B, B) and a stray image */
    uint64_t gi[20]; VkImageCopy gr[20]; unsigned gn = 0;
    for (unsigned lv = 1; lv <= 6; lv++) { for (unsigned i = 0; i < 6; i++) c[i].level = lv; gn += vk_pa_cell_regions(c, 6, 0, 0, 1, 1, gi + gn, gr + gn); }
    for (unsigned lv = 1; lv <= 6; lv++) { for (unsigned i = 0; i < 6; i++) b[i].level = lv; gn += vk_pa_cell_regions(b, 6, 0, 0, 1, 1, gi + gn, gr + gn); }
    gi[gn] = 0xC; gr[gn] = gr[0]; gn++;
    gi[gn] = 0xA; gr[gn] = gr[0]; gn++;
    unsigned ord[20], first[20], count[20], ng = vk_pa_group(gi, gn, ord, first, count);
    CHECK(ng == 3, "groups %u", ng);
    uint8_t seen[20] = {0}; unsigned tot = 0;
    for (unsigned g = 0; g < ng; g++) for (unsigned j = 0; j < count[g]; j++) {
        unsigned k = ord[first[g] + j]; tot++;
        CHECK(k < gn && !seen[k], "region %u twice or out of range", k); if (k < gn) seen[k] = 1;
        CHECK(gi[k] == gi[ord[first[g]]], "group %u mixes images", g);
        if (j) CHECK(ord[first[g] + j - 1] < k, "group %u out of order", g);
    }
    CHECK(tot == gn, "%u of %u regions grouped", tot, gn);
    CHECK(ng == 3 && gi[ord[first[0]]] == 0xA && gi[ord[first[1]]] == 0xB && gi[ord[first[2]]] == 0xC && count[0] == 7 && count[1] == 6 && count[2] == 1, "group order / sizes");
    item_end("T22.4", "cell regions (six faces one region; layer base; splits by image, level, layer) and grouping by image");
}

static uint32_t *load(const char *path, size_t *nw) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = n > 0 ? malloc((size_t)n) : NULL;
    if (w && fread(w, 1, (size_t)n, f) != (size_t)n) { free(w); w = NULL; }
    fclose(f); *nw = (size_t)n / 4; return w;
}
static void t5(int argc, char **argv) {
    int games = 0, plain = 0, neg = 0;
    for (int pass = 0; pass < 2; pass++) {   /* the stand-in and its controls, then the game's modules */
        item_begin();
        for (int a = 1; a < argc; a++) {
            const char *eq = strchr(argv[a], '='); int game = !strncmp(argv[a], "game=", 5);
            if (!eq || game != pass) continue;
            size_t nw = 0; uint32_t *w = load(eq + 1, &nw);
            if (!w) { CHECK(0, "%s: cannot read", eq + 1); continue; }
            uint8_t full = vk_pa_spirv_full(w, nw);
#ifdef PA_FRAGCOORD
            int fxy = spirv_fragcoord_xy(w, nw);
#else
            int fxy = -1;
#endif
            printf("  %s: outputs stored whole %#x, FragCoord.xy read %d\n", argv[a], full, fxy);
            if (game) { games++; CHECK(full == 0xff && fxy != 1, "%s: %#x / %d", eq + 1, full, fxy); }
            else if (!strncmp(argv[a], "plain=", 6)) { plain++; CHECK((full & 0x3f) == 0x3f && fxy != 1, "plain: %#x / %d", full, fxy); }
            else if (!strncmp(argv[a], "xy=", 3)) CHECK(fxy != 0, "xy variant: FragCoord.xy not seen (%d)", fxy);
            else if (!strncmp(argv[a], "neg=", 4)) { neg++; CHECK((full & 0x3f) != 0x3f, "%s certified (%#x)", eq + 1, full); }
            free(w);
        }
        if (!pass) {
            CHECK(plain && neg >= 4, "plain %d, negative controls %d", plain, neg);
            item_end("T22.5", "vk_pa_spirv_full / spirv_fragcoord_xy: the stand-in certified, the negative controls (kill, branch, missing output, call) not, the XY variant seen");
        } else if (games) item_end("T22.5g", "the game's chain modules 4744589b / 765844f5: outputs 0-7 stored whole, straight line, FragCoord.xy not read");
        else item_skip("T22.5g", "the game's chain modules", "not given (no prepared/mkw seed pack)");
    }
}

int main(int argc, char **argv) {
    t1(); t2(); t3(); t4(); t5(argc, argv);
    return finish();
}
