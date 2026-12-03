/* T4 (P3-phase1-plan.md 9; P3 6.11 item 9, the arithmetic): nvn_sparse_geom / locate / tile_offset / tile_layout.
   argv[1]: layout_ref.py's case file. Items:
     1 every case: tiled levels, tile size, tiles across / down of each tiled level, level offsets, tail, layer size,
       standard and edge flags == layout_ref.py (layout.py's mac_layout extended);
     2 every 64 KiB offset of every case locates to a place whose tile_offset is that offset again, and every place of
       the tiled levels is reached exactly once;
     3 the terrain arrays: 341 / 1365 tiles a layer, 23,188 / 92,820 in all;
     4 nvn_sparse_tile_layout == the storage layout for sparse descriptors, == P1's table for the others;
     5 geom refuses what is not a sparse 2D texture or 2D array. */
#include "nvn_sparse.h"
#include "selftest.h"

/* P1's answer for a descriptor that is not sparse (hle_nvn.c before P3, MacNativeGames games/mkw hle_nvn.c:541-562) */
static void p1_table(const nvn_texdesc *d, int32_t out[8]) {
    int bw = 1, bh = 1, bpb = nvn_fmt_bpb(d->format, &bw, &bh), k = 0;
    while (k < 4 && bpb > (1 << k)) k++;
    static const int w2[5] = {256, 256, 128, 128, 64}, h2[5] = {256, 128, 128, 64, 64};
    static const int w3[5] = {64, 32, 32, 32, 16}, h3[5] = {32, 32, 32, 16, 16}, z3[5] = {32, 32, 16, 16, 16};
    int is3d = d->target == 2;
    memset(out, 0, 32);
    out[1] = (is3d ? w3[k] : w2[k]) * bw; out[2] = (is3d ? h3[k] : h2[k]) * bh; out[3] = is3d ? z3[k] : 1;
    for (unsigned l = 0; l < (d->levels ? d->levels : 1); l++) {
        uint32_t w = d->width >> l, h = d->height >> l, z = is3d ? d->depth >> l : 1;
        if ((int)(w ? w : 1) < out[1] || (int)(h ? h : 1) < out[2] || (int)(z ? z : 1) < out[3]) break;
        out[0]++;
    }
}
static uint32_t mipv(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }

static unsigned long g_cases, g_offsets;
static nvn_sp_geom *g_geoms; static char (*g_names)[128]; static int g_ngeom;
static void roundtrip(const nvn_sp_geom *g, const char *name) {
    uint32_t per = g->per_layer;
    uint8_t *seen = calloc(per ? per : 1, 1);
    for (uint64_t off = 0; off < g->L.size; off += 0x10000) {
        nvn_sp_loc c;
        if (nvn_sparse_locate(g, off, &c)) { CHECK(0, "%s: offset %#llx not located", name, (unsigned long long)off); continue; }
        uint64_t back = nvn_sparse_tile_offset(g, c.layer, c.level, c.tx, c.ty);
        if (c.tail) CHECK(back + (off - back) == off && off >= back && off - back < g->tail_bytes && c.level == g->tiled, "%s: tail offset %#llx -> %#llx", name, (unsigned long long)off, (unsigned long long)back);
        else {
            CHECK(back == off && c.level < g->tiled && c.tx < g->tx[c.level] && c.ty < g->ty[c.level], "%s: %#llx -> layer %u level %u (%u,%u) -> %#llx", name, (unsigned long long)off, c.layer, c.level, c.tx, c.ty, (unsigned long long)back);
            if (c.layer == 0 && c.level < g->tiled) { uint32_t k = g->first[c.level] + c.ty * g->tx[c.level] + c.tx; if (k < per) seen[k]++; }
        }
        g_offsets++;
    }
    for (uint32_t k = 0; k < per; k++) CHECK(seen[k] == 1, "%s: place %u of layer 0 reached %u times", name, k, seen[k]);
    nvn_sp_loc c; CHECK(nvn_sparse_locate(g, g->L.size, &c) == -1 && nvn_sparse_locate(g, 0x1000, &c) == -1, "%s: locate accepts an offset outside or not 64 KiB aligned", name);
    free(seen);
}

static int read_cases(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { CHECK(0, "cannot open %s", path); return 0; }
    char *line = NULL; size_t cap = 0; int n = 0;
    while (getline(&line, &cap, f) > 0) {
        if (line[0] != 'C') continue;
        char name[128]; unsigned long long v[80]; int pos = 0, k = 0, used;
        if (sscanf(line, "C %127s%n", name, &pos) != 1) continue;
        const char *p = line + pos;
        while (k < 80 && sscanf(p, "%llu%n", &v[k], &used) == 1) { p += used; k++; }
        nvn_texdesc d; memset(&d, 0, sizeof d);
        d.format = (int)v[0]; d.width = (uint32_t)v[1]; d.height = (uint32_t)v[2]; d.depth = (uint32_t)v[3]; d.levels = (uint32_t)v[4];
        d.target = (int)v[5]; d.flags = (int)v[6]; d.pkg_block_h = (int)v[7]; d.samples = 1;
        unsigned nlev = (unsigned)v[21], ti = 22 + nlev + 1, ntiled = (unsigned)v[ti];
        nvn_sp_geom g;
        if (nvn_sparse_geom(&d, &g)) { CHECK(0, "%s: geom refused", name); continue; }
        CHECK(g.tiled == v[15] && g.tw == v[16] && g.th == v[17] && g.per_layer == v[18] && g.tail_off == v[19] && g.tail_bytes == v[20] && g.L.layer_size == v[11] && ntiled == g.tiled,
              "%s: tiled %u tile %ux%u per layer %u tail %#llx+%#llx layer %#llx; layout_ref %llu %llux%llu %llu %#llx+%#llx %#llx",
              name, g.tiled, g.tw, g.th, g.per_layer, (unsigned long long)g.tail_off, (unsigned long long)g.tail_bytes, (unsigned long long)g.L.layer_size,
              v[15], v[16], v[17], v[18], v[19], v[20], v[11]);
        for (unsigned l = 0; l <= nlev; l++) CHECK(g.loff[l] == v[22 + l], "%s: level %u offset %#llx, layout_ref %#llx", name, l, (unsigned long long)g.loff[l], v[22 + l]);
        int edge = 0;
        for (unsigned l = 0; l < ntiled && ti + 2 + 2 * l < (unsigned)k; l++) {
            CHECK(g.tx[l] == v[ti + 1 + 2 * l] && g.ty[l] == v[ti + 2 + 2 * l], "%s: level %u %ux%u tiles, layout_ref %llux%llu", name, l, g.tx[l], g.ty[l], v[ti + 1 + 2 * l], v[ti + 2 + 2 * l]);
            edge |= mipv(d.width, l) % g.tw != 0 || mipv(d.height, l) % g.th != 0;
        }
        uint32_t bpb = (uint32_t)v[8]; int sth = bpb == 1 ? 5 : bpb == 2 || bpb == 4 ? 4 : bpb == 8 || bpb == 16 ? 3 : -1;
        int standard = sth >= 0 && (d.pkg_block_h == 0 || d.pkg_block_h - 1 == sth);
        CHECK(g.standard == standard && g.edge == edge, "%s: standard %d edge %d, expected %d %d", name, g.standard, g.edge, standard, edge);
        int32_t tl[8]; nvn_sparse_tile_layout(&d, tl);
        CHECK(tl[0] == (int32_t)g.tiled && tl[1] == (int32_t)g.tw && tl[2] == (int32_t)g.th && tl[3] == 1 && !tl[4] && !tl[5] && !tl[6] && !tl[7], "%s: tile layout {%d,%d,%d,%d}", name, tl[0], tl[1], tl[2], tl[3]);
        if (!(g_ngeom & 1023)) { g_geoms = realloc(g_geoms, (g_ngeom + 1024) * sizeof *g_geoms); g_names = realloc(g_names, (g_ngeom + 1024) * sizeof *g_names); }
        g_geoms[g_ngeom] = g; snprintf(g_names[g_ngeom], sizeof *g_names, "%s", name); g_ngeom++;
        n++; g_cases++;
    }
    free(line); fclose(f);
    return n;
}

int main(int argc, char **argv) {
    char what[200];
    item_begin();
    int n = argc > 1 ? read_cases(argv[1]) : 0;
    if (!n) CHECK(0, "no case file");
    snprintf(what, sizeof what, "geometry == layout_ref.py on %d cases (tiles a level, offsets, tail, standard, edge, tile layout)", n); item_end("T4.1", what);
    item_begin();
    for (int i = 0; i < g_ngeom; i++) roundtrip(&g_geoms[i], g_names[i]);
    snprintf(what, sizeof what, "locate / tile_offset round trip on all %lu 64 KiB offsets of those cases; every place of layer 0 reached once", g_offsets);
    item_end("T4.2", what);

    item_begin();
    {   nvn_texdesc d; memset(&d, 0, sizeof d); nvn_sp_geom g;
        d.target = 4; d.flags = 0x20; d.samples = 1; d.width = d.height = 8192; d.depth = 68; d.levels = 12;
        d.format = 0x8E; CHECK(!nvn_sparse_geom(&d, &g), "ASTC geom");
        CHECK(g.per_layer == 341 && (uint64_t)g.per_layer * g.layers == 23188 && g.tiled == 5 && g.tail_bytes == 0x10000 && g.standard && !g.edge, "ASTC: %u a layer, %u tiled, tail %#llx", g.per_layer, g.tiled, (unsigned long long)g.tail_bytes);
        d.format = 0x50; CHECK(!nvn_sparse_geom(&d, &g), "BC6H geom");
        CHECK(g.per_layer == 1365 && (uint64_t)g.per_layer * g.layers == 92820 && g.tiled == 6 && g.tail_bytes == 0x10000 && g.standard && !g.edge, "BC6H: %u a layer, %u tiled", g.per_layer, g.tiled);
        d.format = 0x26; d.width = d.height = 6144; d.depth = 2; d.levels = 4; CHECK(!nvn_sparse_geom(&d, &g), "RGBA8 geom");
        CHECK(g.per_layer == 3060 && g.tiled == 4 && g.tail_bytes == 0 && g.standard && !g.edge, "RGBA8 6144: %u a layer, tail %#llx", g.per_layer, (unsigned long long)g.tail_bytes);
        d.format = 0x01; d.target = 1; d.width = d.height = 16384; d.depth = 1; d.levels = 6; CHECK(!nvn_sparse_geom(&d, &g), "R8 geom");
        CHECK(g.per_layer == 4096 + 1024 + 256 + 64 + 16 + 4 && g.tiled == 6 && g.tail_bytes == 0 && g.tw == 256 && g.th == 256, "R8 16384: %u", g.per_layer);
    }
    item_end("T4.3", "terrain arrays: ASTC 341 / 23,188 and BC6H 1,365 / 92,820 tiles; RGBA8 6144 3,060 a layer; R8 16384 5,460; one-page tails");

    item_begin();
    {   unsigned long cnt = 0;
        unsigned long std3 = 0, unknown = 0;
        for (int i = 0; i < 200000; i++) {
            nvn_texdesc d; memset(&d, 0, sizeof d);
            static const int tg[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 2, 2};
            d.target = tg[rnd_below(13)]; d.format = (int)rnd_below(0xA8); d.samples = 1;   /* NVN2's 0x9d-0xa2 and unknown formats too */
            d.flags = (rnd_below(2) ? 0x20 : 0) | (rnd_below(4) == 0 ? 0x10 : 0) | (rnd_below(4) == 0 ? 0x200 : 0);
            d.width = 1 + rnd_below(1u << (1 + rnd_below(14))); d.height = 1 + rnd_below(1u << (1 + rnd_below(14))); d.depth = 1 + rnd_below(d.target == 2 ? 400 : 70);
            d.levels = rnd_below(15); d.pkg_block_h = rnd_below(3) == 0 ? (int)rnd_below(6) + 1 : 0;
            int32_t a[8], b[8], p1[8]; nvn_sparse_tile_layout(&d, a); p1_table(&d, p1);
            int sparse = (d.flags & 0x20) && !(d.flags & 0x50) && d.target != 10;
            memcpy(b, p1, sizeof b);
            if (sparse) {   /* the storage layout's tiles; P1's when the layout gives none, or a 3D one smaller than the standard tile */
                uint32_t tw, th, td; int n = nvn_tex_sparse_tiles(&d, &tw, &th, &td);
                if (!tw || !th || !td) unknown++;
                else if (d.target == 2 && !d.pkg_block_h && ((int)tw != p1[1] || (int)th != p1[2] || (int)td != p1[3])) std3++;
                else { b[0] = n; b[1] = (int)tw; b[2] = (int)th; b[3] = (int)td; }
            }
            CHECK(!memcmp(a, b, sizeof a), "tile layout of t%d f%#x fl%#x %ux%ux%u l%u: {%d,%d,%d,%d} want {%d,%d,%d,%d}", d.target, d.format, d.flags, d.width, d.height, d.depth, d.levels,
                  a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
            CHECK(a[1] > 0 && a[2] > 0 && a[3] > 0, "a zero tile size: t%d f%#x fl%#x {%d,%d,%d,%d}", d.target, d.format, d.flags, a[0], a[1], a[2], a[3]);
            cnt++;
        }
        /* fixed: probe A of the review (512x256x368, 6 levels) now answers the standard 3D tile from the storage layout; probe B
           (an NVN2 format) a real tile; a format no table knows the standard tile */
        static const struct { int fmt; int32_t want[4]; } P3[] = {{0x01, {4, 64, 32, 32}}, {0x25, {4, 32, 32, 16}}, {0x50, {3, 64, 64, 16}}, {0x42, {3, 128, 64, 16}}};
        for (unsigned i = 0; i < sizeof P3 / sizeof *P3; i++) {
            nvn_texdesc d; memset(&d, 0, sizeof d); d.target = 2; d.format = P3[i].fmt; d.flags = 0x20; d.samples = 1; d.width = 512; d.height = 256; d.depth = 368; d.levels = 6;
            int32_t a[8]; nvn_sparse_tile_layout(&d, a); uint32_t tw, th, td; int n = nvn_tex_sparse_tiles(&d, &tw, &th, &td);
            CHECK(!memcmp(a, P3[i].want, 16) && n == a[0] && (int)tw == a[1] && (int)th == a[2] && (int)td == a[3], "3D fmt %#x: {%d,%d,%d,%d} storage {%d,%u,%u,%u}, want {%d,%d,%d,%d}",
                  P3[i].fmt, a[0], a[1], a[2], a[3], n, tw, th, td, P3[i].want[0], P3[i].want[1], P3[i].want[2], P3[i].want[3]);
        }
        {   nvn_texdesc d; memset(&d, 0, sizeof d); d.target = 1; d.format = 0x9e; d.flags = 0x20; d.samples = 1; d.width = d.height = 4096; d.depth = 1; d.levels = 13;
            int32_t a[8]; nvn_sparse_tile_layout(&d, a);
            CHECK(a[0] == 5 && a[1] == 256 && a[2] == 256 && a[3] == 1, "NVN2 0x9e sparse: {%d,%d,%d,%d}, want {5,256,256,1}", a[0], a[1], a[2], a[3]);
            d.format = 0xa7; nvn_sparse_tile_layout(&d, a);
            CHECK(a[1] == 256 && a[2] == 256 && a[3] == 1, "unknown 0xa7 sparse: {%d,%d,%d,%d}, want the 1-byte standard tile", a[0], a[1], a[2], a[3]); }
        snprintf(what, sizeof what, "nvn_sparse_tile_layout: sparse == the storage layout (%lu 3D under one tile and %lu unknown formats: P1's), otherwise == P1's table (%lu random); never a 0 tile; review probes A, B",
                 std3, unknown, cnt);
    }
    item_end("T4.4", what);

    item_begin();
    {   nvn_texdesc d; memset(&d, 0, sizeof d); nvn_sp_geom g;
        d.target = 1; d.format = 0x25; d.flags = 0x20; d.samples = 1; d.width = d.height = 1024; d.depth = 1; d.levels = 3;
        CHECK(!nvn_sparse_geom(&d, &g), "plain sparse RGBA8 refused");
        nvn_texdesc e = d; e.flags = 0; CHECK(nvn_sparse_geom(&e, &g) == -1, "not sparse");
        e = d; e.flags = 0x30; CHECK(nvn_sparse_geom(&e, &g) == -1, "linear");
        e = d; e.target = 2; CHECK(nvn_sparse_geom(&e, &g) == -1, "3D");
        e = d; e.target = 5; e.samples = 4; CHECK(nvn_sparse_geom(&e, &g) == -1, "multisampled");
        e = d; e.target = 10; CHECK(nvn_sparse_geom(&e, &g) == -1, "buffer");
        e = d; e.format = 0; CHECK(nvn_sparse_geom(&e, &g) == -1, "unknown format");
        e = d; e.levels = 17; CHECK(nvn_sparse_geom(&e, &g) == -1, "17 levels");
        e = d; e.width = 64; e.height = 64; CHECK(!nvn_sparse_geom(&e, &g) && g.tiled == 0 && g.tail_off == 0 && g.tail_bytes == 0x10000 && g.per_layer == 0, "smaller than a tile: all tail (tiled %u tail %#llx)", g.tiled, (unsigned long long)g.tail_bytes);
    }
    item_end("T4.5", "geom refuses: not sparse, linear, 3D, multisampled, buffer, unknown format, 17 levels; a texture smaller than a tile is all tail");
    return finish();
}
