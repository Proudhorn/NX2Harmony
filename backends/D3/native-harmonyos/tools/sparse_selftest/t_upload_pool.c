/* T3.pool (integration): the parallel upload deswizzle (overlay android/gfx/vk_upload_pool.c) decodes a sparse texture
   exactly as nvn_deswizzle does. A sparse texture's tiled levels are laid out padded to whole 64 KiB tiles (overlay
   nvn_tex.c), so a block row holds more GOB columns than the texels need; the runs must be planned on the columns as laid
   out (nvn_tex_level_gobs), or the last block rows of each level are never decoded. Built with -DTOTK_GAME_MKW -DGAME_NS2;
   the non-sparse cases check that nothing else changed. */
#include "selftest.h"
#include "vk_upload_pool.h"
#include "nvn_deswizzle.h"

static void check_tex(const char *id, const char *what, int fmt, int flags, uint32_t w, uint32_t h, uint32_t layers, uint32_t levels) {
    item_begin();
    nvn_texdesc d; memset(&d, 0, sizeof d);
    d.target = layers > 1 ? 4 : 1; d.format = fmt; d.flags = flags; d.samples = 1; d.width = w; d.height = h; d.depth = layers; d.levels = levels;
    nvn_texlayout L; nvn_tex_layout(&d, &L);
    uint8_t *src = malloc((size_t)L.size);
    CHECK(src != NULL, "no memory for %llu bytes", (unsigned long long)L.size);
    if (!src) { item_end(id, what); return; }
    fill_rnd(src, (size_t)L.size);
    int bw, bh, bpb = nvn_fmt_bpb(fmt, &bw, &bh);
    upload_sub subs[64]; uint8_t *a[64], *b[64]; size_t sz[64]; unsigned n = 0;
    for (uint32_t y = 0; y < L.layers && n < 64; y++) for (uint32_t l = 0; l < levels && n < 64; l++) {
        uint32_t lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        size_t pitch = (size_t)((lw + bw - 1) / bw) * bpb, rows = (lh + bh - 1) / bh;
        sz[n] = pitch * rows; a[n] = calloc(1, sz[n]); b[n] = calloc(1, sz[n]);
        CHECK(!nvn_deswizzle(&d, l, y, src, a[n], pitch), "nvn_deswizzle level %u layer %u", l, y);
        subs[n] = (upload_sub){l, y, b[n], pitch}; n++;
    }
    upload_pool_configure(UPLOAD_POOL_MAX_HELPERS);
    upload_pool_stats st; upload_pool_stats_take(&st);
    CHECK(!upload_pool_deswizzle(&d, src, subs, n, 0), "upload_pool_deswizzle failed");
    upload_pool_stats_take(&st);
    CHECK(st.jobs == 1 && st.runs >= 2, "the upload was not split into parallel runs (jobs %llu, runs %llu)", (unsigned long long)st.jobs, (unsigned long long)st.runs);
    for (unsigned i = 0; i < n; i++) {
        if (memcmp(a[i], b[i], sz[i])) {
            size_t first = 0; while (first < sz[i] && a[i][first] == b[i][first]) first++;
            CHECK(0, "level %u layer %u: parallel decode differs from nvn_deswizzle from byte %zu of %zu (row %zu)",
                  subs[i].level, subs[i].layer, first, sz[i], first / subs[i].pitch);
        }
        free(a[i]); free(b[i]);
    }
    free(src);
    item_end(id, what);
}

int main(void) {
    /* RGBA8 (0x25, 128x128 tiles): 1000 texels = 4000 bytes, 63 GOB columns; padded to 1024 texels = 64 columns */
    check_tex("T3.pool.1", "sparse RGBA8 1000x1000 x2 layers x3 levels (widths not whole tiles): parallel upload == nvn_deswizzle", 0x25, 0x20, 1000, 1000, 2, 3);
    /* ASTC 8x8 (0x8E, 512x512 tiles) 2D, width 1500 texels = 188 blocks: 47 GOB columns, padded to 2048 texels = 64 */
    check_tex("T3.pool.2", "sparse ASTC 8x8 1500x1100 x4 levels: parallel upload == nvn_deswizzle", 0x8E, 0x20, 1500, 1100, 1, 4);
    /* whole tiles: no padding, as before */
    check_tex("T3.pool.3", "sparse RGBA8 1024x1024 x2 layers (whole tiles): parallel upload == nvn_deswizzle", 0x25, 0x20, 1024, 1024, 2, 2);
    /* not sparse: the texels' own columns, as before */
    check_tex("T3.pool.4", "non-sparse RGBA8 1000x1000 x2 layers x3 levels: parallel upload == nvn_deswizzle", 0x25, 0, 1000, 1000, 2, 3);
    return finish();
}
