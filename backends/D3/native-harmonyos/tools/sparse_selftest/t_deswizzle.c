/* T3 (P3-phase1-plan.md 9; P3 6.11 item 3): deswizzling sparse textures. run.py builds it twice, with GAME_NS2 (the
   Switch 2's GOB order) and without (the Tegra X1's), both with TOTK_GAME_MKW (the sparse layout).
   For 1, 2, 4, 8, 16 bytes a block (and BC1 / ASTC 8x8 blocks), the standard block height and packaged 2..5, a texture a
   whole number of tiles and one that is not (padded GOB columns, edge tiles), 2D and 2D arrays:
     1 nvn_deswizzle (overlay, N2: the padded GOB columns) == an independent block-linear address formula, every byte;
     2 every tiled level's tiles one by one (nvn_sparse_deswizzle_tile) == the level deswizzled whole;
     3 nvn_sparse_swizzle_tile undoes it (an interior tile comes back byte for byte);
     4 every tail level (nvn_sparse_deswizzle_tail) == the level deswizzled whole;
     5 nvn_deswizzle_region on padded levels (N2 in move_region) == the level deswizzled whole, every region (the Switch 2
       place of x bit 4 inside a GOB, fixed for Mario Kart World by the review), and nvn_swizzle_region writes it back. */
#include "nvn_sparse.h"
#include "nvn_deswizzle.h"
#include "selftest.h"

#ifdef GAME_NS2
static uint32_t ref_gob(uint32_t x, uint32_t y) { return (x % 64 / 32) * 256 + (y % 8 / 4) * 128 + (x % 32 / 16) * 64 + (y % 4 / 2) * 32 + (y % 2) * 16 + x % 16; }
#define ORDER "Switch 2 GOB order"
#else
static uint32_t ref_gob(uint32_t x, uint32_t y) { return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16; }
#define ORDER "Tegra X1 GOB order"
#endif
/* (x byte, y block row) of a level laid out gx GOB columns wide in blocks 2^th GOBs high */
static uint64_t ref_addr(uint32_t x, uint32_t y, uint32_t gx, unsigned th) {
    uint64_t block = 512ull << th;
    return (uint64_t)(y / (8u << th)) * gx * block + (uint64_t)(x / 64) * block + (uint64_t)((y % (8u << th)) / 8) * 512 + ref_gob(x % 64, y % 8);
}
static uint32_t mipv(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }

static unsigned long g_tiles, g_tails, g_levels, g_regions, g_region_ns2_bad;
static void one(int fmt, int pkg, uint32_t w, uint32_t h, uint32_t layers, uint32_t levels) {
    nvn_texdesc d; memset(&d, 0, sizeof d);
    d.target = layers > 1 ? 4 : 1; d.format = fmt; d.flags = 0x20; d.samples = 1; d.width = w; d.height = h; d.depth = layers; d.levels = levels; d.pkg_block_h = pkg;
    nvn_sp_geom g;
    if (nvn_sparse_geom(&d, &g)) { CHECK(0, "geom refused fmt %#x pkg %d %ux%ux%u", fmt, pkg, w, h, layers); return; }
    uint8_t *st = malloc(g.L.size); fill_rnd(st, g.L.size);
    uint32_t gw = 128u >> g.sh, tb = gw * 64, tr = 8u << g.sh;
    size_t tp = tb + 8;   /* a tile's linear pitch, wider than its rows */
    uint8_t *tl = malloc(tp * tr), *tile = malloc(65536);
    for (uint32_t layer = 0; layer < g.layers; layer++)
        for (uint32_t l = 0; l < g.levels; l++) {
            uint32_t lwb = (mipv(w, l) + g.bw - 1) / g.bw * g.bpb, lhb = (mipv(h, l) + g.bh - 1) / g.bh;
            size_t pitch = lwb + 16;
            uint8_t *lin = calloc(pitch, lhb);
            CHECK(!nvn_deswizzle(&d, l, layer, st, lin, pitch), "nvn_deswizzle fmt %#x level %u", fmt, l);
            unsigned th, td; nvn_tex_level_tiles(&d, l, &th, &td);
            uint32_t gx = (lwb + 63) / 64;
            if (l < g.tiled) gx = (gx + gw - 1) / gw * gw;   /* padded to whole tiles */
            const uint8_t *base = st + (uint64_t)layer * g.L.layer_size + g.loff[l];
            unsigned long bad = 0;
            for (uint32_t y = 0; y < lhb; y++) for (uint32_t x = 0; x < lwb; x += 16) {
                uint32_t n = lwb - x < 16 ? lwb - x : 16;
                if (memcmp(lin + (size_t)y * pitch + x, base + ref_addr(x, y, gx, th), n)) bad++;
            }
            CHECK(!bad, "fmt %#x pkg %d %ux%u level %u layer %u: %lu pieces differ from the address formula (gx %u th %u)", fmt, pkg, w, h, l, layer, bad, gx, th);
            g_levels++;
            if (l < g.tiled) {
                for (uint32_t ty = 0; ty < g.ty[l]; ty++) for (uint32_t tx = 0; tx < g.tx[l]; tx++) {
                    const uint8_t *src = st + nvn_sparse_tile_offset(&g, layer, l, tx, ty);
                    uint32_t wb, rows;
                    memset(tl, 0xEE, tp * tr);
                    CHECK(!nvn_sparse_deswizzle_tile(&g, l, tx, ty, src, tl, tp, &wb, &rows), "deswizzle_tile");
                    CHECK(wb == (lwb - tx * tb < tb ? lwb - tx * tb : tb) && rows == (lhb - ty * tr < tr ? lhb - ty * tr : tr), "tile %u,%u extent %ux%u", tx, ty, wb, rows);
                    for (uint32_t y = 0; y < rows; y++)
                        CHECK(!memcmp(tl + (size_t)y * tp, lin + (size_t)(ty * tr + y) * pitch + tx * tb, wb), "fmt %#x pkg %d level %u tile %u,%u row %u", fmt, pkg, l, tx, ty, y);
                    memset(tile, 0, 65536);
                    CHECK(!nvn_sparse_swizzle_tile(&g, l, tx, ty, tl, tp, tile), "swizzle_tile");
                    if (wb == tb && rows == tr) CHECK(!memcmp(tile, src, 65536), "interior tile %u,%u of level %u does not come back", tx, ty, l);
                    else {   /* an edge tile: what is inside the level comes back */
                        uint8_t *again = malloc(tp * tr); uint32_t w2, r2;
                        nvn_sparse_deswizzle_tile(&g, l, tx, ty, tile, again, tp, &w2, &r2);
                        for (uint32_t y = 0; y < rows; y++) CHECK(!memcmp(again + (size_t)y * tp, tl + (size_t)y * tp, wb), "edge tile round trip row %u", y);
                        free(again);
                    }
                    g_tiles++;
                }
            } else {
                uint8_t *t2 = calloc(pitch, lhb);
                CHECK(!nvn_sparse_deswizzle_tail(&g, l, st + (uint64_t)layer * g.L.layer_size + g.tail_off, t2, pitch), "deswizzle_tail level %u", l);
                for (uint32_t y = 0; y < lhb; y++) CHECK(!memcmp(t2 + (size_t)y * pitch, lin + (size_t)y * pitch, lwb), "fmt %#x pkg %d tail level %u row %u", fmt, pkg, l, y);
                free(t2); g_tails++;
            }
            /* regions: the padded rows of move_region (N2), and (review of P3 phase 1) the Switch 2 place of x bit 4 inside a
               GOB, fixed for Mario Kart World: every region is checked, narrow ones, wide ones and the whole level (the old
               code read every 16-byte piece with x bit 4 set from the Tegra X1 place in the Switch 2 build) */
            for (int k = 0; k < 7; k++) {
                uint32_t x = rnd_below(lwb), y = rnd_below(lhb), rw = 1 + rnd_below(lwb - x), rh = 1 + rnd_below(lhb - y);
                if (k == 6) { x = 0; y = 0; rw = lwb; rh = lhb; }   /* the whole level as one region: every x bit */
                uint8_t *out = malloc((size_t)rw * rh);
                CHECK(!nvn_deswizzle_region(&d, l, layer, x, y, 0, rw, rh, 1, st, out, rw, (size_t)rw * rh), "deswizzle_region");
                unsigned long diff = 0;
                for (uint32_t yy = 0; yy < rh; yy++) diff += memcmp(out + (size_t)yy * rw, lin + (size_t)(y + yy) * pitch + x, rw) != 0;
                CHECK(!diff, "fmt %#x level %u region %u,%u %ux%u: %lu rows differ", fmt, l, x, y, rw, rh, diff);
                g_regions++; g_region_ns2_bad += diff != 0;
                /* and back: nvn_swizzle_region of the level's linear rows writes the same bytes the level holds */
                if (k == 5 && rw >= 16) {
                    uint8_t *copy = malloc((size_t)g.L.layer_size * (layer + 1));
                    memcpy(copy, st, (size_t)g.L.layer_size * (layer + 1));
                    uint8_t *src = malloc((size_t)rw * rh);
                    for (uint32_t yy = 0; yy < rh; yy++) memcpy(src + (size_t)yy * rw, lin + (size_t)(y + yy) * pitch + x, rw);
                    for (uint64_t i = 0; i < g.L.layer_size; i++) copy[(uint64_t)layer * g.L.layer_size + i] ^= 0x5A;   /* spoil the layer first */
                    CHECK(!nvn_swizzle_region(&d, l, layer, x, y, 0, rw, rh, 1, src, rw, (size_t)rw * rh, copy), "swizzle_region");
                    uint8_t *back = malloc((size_t)rw * rh);
                    nvn_deswizzle_region(&d, l, layer, x, y, 0, rw, rh, 1, copy, back, rw, (size_t)rw * rh);
                    CHECK(!memcmp(back, src, (size_t)rw * rh), "fmt %#x level %u region %u,%u %ux%u: swizzle_region does not round-trip", fmt, l, x, y, rw, rh);
                    free(back); free(src); free(copy);
                }
                free(out);
            }
            free(lin);
        }
    free(tile); free(tl); free(st);
}

int main(void) {
    static const struct { int fmt, bpb, bw, bh; } F[] = {{0x01, 1, 1, 1}, {0x05, 2, 1, 1}, {0x25, 4, 1, 1}, {0x16, 8, 1, 1}, {0x2E, 16, 1, 1}, {0x41, 8, 4, 4}, {0x8E, 16, 8, 8}};
    static const int pkgs[] = {0, 3, 4, 5, 6};   /* standard, then packaged block heights 2..5 */
    item_begin();
    for (unsigned f = 0; f < sizeof F / sizeof *F; f++) for (unsigned p = 0; p < sizeof pkgs / sizeof *pkgs; p++) {
        nvn_texdesc pr; memset(&pr, 0, sizeof pr); pr.target = 1; pr.format = F[f].fmt; pr.flags = 0x20; pr.samples = 1; pr.width = pr.height = 16384; pr.levels = 1; pr.pkg_block_h = pkgs[p];
        uint32_t tw, th, td; nvn_tex_sparse_tiles(&pr, &tw, &th, &td);
        if (!tw || !th) { CHECK(0, "no tile for fmt %#x pkg %d", F[f].fmt, pkgs[p]); continue; }
        uint32_t lv = 1; while ((2 * tw > 2 * th ? 2 * tw : 2 * th) >> lv) lv++;
        one(F[f].fmt, pkgs[p], 2 * tw, 2 * th, 1, lv);                                       /* whole tiles, every level */
        one(F[f].fmt, pkgs[p], 3 * tw + tw / 2 + F[f].bw, th + th / 3, 2, 4);               /* padded columns, edge tiles, an array */
        one(F[f].fmt, pkgs[p], tw + 3 * F[f].bw, 2 * th + 5 * F[f].bh, 1, 3);
    }
    char what[200];
    snprintf(what, sizeof what, "%s: %lu levels == address formula, %lu tiles == the level (and back), %lu tail levels, %lu regions", ORDER, g_levels, g_tiles, g_tails, g_regions);
    item_end(ORDER[0] == 'S' ? "T3.ns2" : "T3.x1", what);
#ifdef GAME_NS2
    printf("INFO T3.ns2 regions read wrong by nvn_deswizzle_region: %lu of %lu (the old x bit 4 place read most wide ones wrong)\n", g_region_ns2_bad, g_regions);
#endif
    return finish();
}
