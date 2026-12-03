// NVN 贴图的存储尺寸 / 对齐 / 各级偏移（Tegra X1 块线性布局）。
// 基于 deko3d source/dk_image.cpp（zlib 许可，Copyright (C) 2018-2020 fincs），自动块高按 NVN SDK 的整除规则修正：
//   一个 GOB = 64 字节 × 8 行 = 512 字节；块高（tileH，单位 GOB）按「高度×1.5」挑；各级按块对齐累加。
// 游戏的预排布贴图（SetPackagedTextureLayout）带 8 字节布局参数：第 0 字节低半字节 = 块高 log2，高半字节 = 块深 log2（3D 用），
// 有它时以它为准。立方体数组的 depth 已经是层面数（6 的倍数），不是立方体个数。这两条和线性贴图按像素行算尺寸，
// 都是 digitalhivehub 用原驱动对拍得出的（nxnative PR #11，98fc8a0 / bacf2cb）。
// Storage size / alignment / per-level offsets of NVN textures (Tegra X1 block-linear layout).
// Based on deko3d source/dk_image.cpp (zlib license, Copyright (C) 2018-2020 fincs), with NVN SDK integer rounding for automatic tile height:
//   one GOB = 64 bytes × 8 rows = 512 bytes; the block height (tileH, in GOBs) is picked by 'height×1.5'; levels are accumulated with block alignment.
// The game's packaged textures (SetPackagedTextureLayout) carry 8 bytes of layout parameters: byte 0's low nibble = log2 of the block height, its high nibble = log2 of the
// block depth (3D); when present they take precedence. CUBEMAP_ARRAY depth already counts layer-faces (a multiple of 6), not cubes. These two rules and linear sizes in
// pixel rows were found by digitalhivehub against the original NVN driver run under emulation (nxnative PR #11, 98fc8a0 / bacf2cb).
// HarmonyOS overlay copy (Mario Kart World, P3 phase 1, docs/design/P3-phase1-plan.md N1): the Android port's file unchanged
// for every other game; under TOTK_GAME_MKW the storage rules of sparse textures (flag SPARSE, 0x20) are added. Those
// rules come from kartnative's nvn_tex.c (MIT, Copyright (c) 2026 seedds; third_party/d2r_gfx/KARTNATIVE_LICENSE) as
// MacNativeGames games/mkw carries it (P3-sparse-memory.md 6.2.2): only the eight sparse items, not the whole file.
#include "nvn_tex.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t bpb, bw, bh; } fmt_t;   // 每块字节、块宽、块高（非压缩格式块宽高 = 1） | Bytes per block, block width, block height (for uncompressed formats block width and height = 1)

static fmt_t fmt_of(int f) {
    static const uint8_t astc[14][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
    if (f >= 0x79 && f <= 0x94) { int k = (f - 0x79) % 14; return (fmt_t){16, astc[k][0], astc[k][1]}; }
    if (f >= 0x41 && f <= 0x50) {                         // DXT / RGTC / BPTC：4×4 块 | DXT / RGTC / BPTC: 4×4 blocks
        int b8 = (f <= 0x42) || (f == 0x45 || f == 0x46) || (f == 0x49 || f == 0x4A);
        return (fmt_t){b8 ? 8 : 16, 4, 4};
    }
#ifdef TOTK_GAME_MKW
    /* Mario Kart World: the NVN2 (Switch 2) formats as MacNativeGames games/mkw nvn_tex.c:19, 27 has them (0x9d / 0x9f the
       hardware format of RGB_DXT1, 0x9e / 0xa0 that of RGBA_DXT3; 0xa1 / 0xa2 8-byte RG32I / RG32UI texels). Without them
       such a texture's storage and sparse tile layout were 0 (a game divides by the tile size). */
    if (f >= 0x9D && f <= 0xA0) return (fmt_t){f & 1 ? 8 : 16, 4, 4};
    if (f >= 0xA1 && f <= 0xA2) return (fmt_t){8, 1, 1};
#endif
    static const struct { uint8_t lo, hi, bpb; } r[] = {
        {0x01,0x04,1},{0x05,0x09,2},{0x0A,0x0C,4},{0x0D,0x10,2},{0x11,0x15,4},{0x16,0x18,8},
        {0x19,0x1C,3},{0x1D,0x21,6},{0x22,0x24,12},{0x25,0x28,4},{0x29,0x2D,8},{0x2E,0x30,16},
        {0x31,0x31,1},{0x32,0x32,2},{0x33,0x35,4},{0x36,0x36,8},{0x37,0x38,4},{0x39,0x3C,2},{0x3D,0x40,4},
        {0x51,0x52,1},{0x53,0x54,2},{0x55,0x56,4},{0x57,0x58,2},{0x59,0x5A,4},{0x5B,0x5C,8},
        {0x5D,0x5E,3},{0x5F,0x60,6},{0x61,0x62,12},{0x63,0x64,4},{0x65,0x66,8},{0x67,0x68,16},
        {0x69,0x6C,4},{0x6D,0x70,4},{0x71,0x75,8},{0x76,0x78,16},{0x95,0x98,2},{0x99,0x9C,4},
    };
    for (unsigned i = 0; i < sizeof r / sizeof *r; i++)
        if (f >= r[i].lo && f <= r[i].hi) return (fmt_t){r[i].bpb, 1, 1};
    return (fmt_t){0, 1, 1};
}

int nvn_fmt_bpb(int f, int *bw, int *bh) { fmt_t t = fmt_of(f); if (bw) *bw = t.bw; if (bh) *bh = t.bh; return t.bpb; }

static uint32_t mip(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }
static uint32_t blk(uint32_t s, uint32_t b) { return (s + b - 1) / b; }
static unsigned pick_tile(uint32_t gobs) { return gobs >= 16 ? 4 : gobs >= 8 ? 3 : gobs >= 4 ? 2 : gobs >= 2 ? 1 : 0; }
static unsigned adj_tile(unsigned shift, uint32_t unit, uint32_t dim) {
    if (!shift) return 0;
    uint32_t x = unit << (shift - 1);
    if (x >= dim) while (--shift) { x >>= 1; if (x < dim) break; }
    return shift;
}

// target：NVNtextureTarget；dims 维数、是否分层由 target 决定
// target: NVNtextureTarget; the number of dims and whether it is layered are determined by target
static void shape(const nvn_texdesc *d, unsigned *dpl, int *layered, uint32_t *w, uint32_t *h, uint32_t *z) {
    *w = d->width; *h = d->height; *z = d->depth; *layered = 0;
    switch (d->target) {
        case 0: *dpl = 1; *h = 1; *z = 1; break;                       // 1D
        case 3: *dpl = 1; *z = d->height; *h = 1; *layered = 1; break; // 1D_ARRAY（层数在 height） | 1D_ARRAY (layer count is in height)
        case 2: *dpl = 3; break;                                        // 3D
        case 4: case 6: *dpl = 2; *layered = 1; break;                  // 2D_ARRAY / MS_ARRAY
        case 8: *dpl = 2; *z = 6; *layered = 1; break;                  // CUBEMAP
        case 9: *dpl = 2; *layered = 1; break;                          // CUBEMAP_ARRAY（depth 已是层面数 | depth already counts layer-faces）
        default: *dpl = 2; *z = 1; break;                               // 2D / MS / RECTANGLE
    }
    if (*z == 0) *z = 1;
}

static void samples_xy(int s, uint32_t *sx, uint32_t *sy) {
    *sx = *sy = 1;
    if (s == 2) *sx = 2; else if (s == 4) *sx = *sy = 2; else if (s == 8) { *sx = 4; *sy = 2; }
}

#ifdef TOTK_GAME_MKW
/* Sparse textures (flag SPARSE, block-linear, not a buffer) are mapped in 64 KiB tiles: one row of blocks, 128 GOBs /
   (block height x block depth) wide (NO:103). A level at least one tile wide, high and deep is laid out with its width
   padded to whole tiles, so it fills whole tiles; the levels from the first smaller one on form the mip tail, packed as
   usual from there; a layer is whole tiles and the storage is 64 KiB aligned. A sparse 2D texture without a packaged
   layout whose level 0 is at least one tile wide and high takes the block height of the standard 64 KiB tile of its
   block size (256x256 / 256x128 / 128x128 / 128x64 / 64x64 blocks for 1 / 2 / 4 / 8 / 16 bytes: 32 / 16 / 16 / 8 / 8
   GOBs) instead of the automatic one; a packaged layout keeps its own, and its tiles take that height. (kartnative
   nvn_tex.c; MacNativeGames games/mkw nvn_tex.c:70-115, where the games it was found on are listed.)
   A sparse 3D texture without a packaged layout whose level 0 is at least one standard 3D tile wide, high and deep takes
   the block height and depth of that tile: 64x32x32 / 32x32x32 / 32x32x16 / 32x16x16 / 16x16x16 blocks for 1 / 2 / 4 /
   8 / 16 bytes per block (nxnative dm/gfx/nvn/nvn_tex.c:84-89, 160-161: Metroid Prime Remastered maps the standard
   tiles whatever the host's tile layout says, GitHub issue #783). Its tile layout then is the standard one P1 answered.
   TOTK_OHOS_SPARSE_LAYOUT=0 (read once): none of these rules, every texture laid out as the Android port's file does
   (with TOTK_OHOS_SPARSE=0, the mkw-p4-boot4 control). */
enum { SPARSE_TILE = 0x10000 };
static int sparse_layout_on(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) { const char *e = getenv("TOTK_OHOS_SPARSE_LAYOUT"); v = !(e && *e == '0'); atomic_store_explicit(&on, v, memory_order_relaxed); }
    return v;
}
static int sparse_of(const nvn_texdesc *d) { return (d->flags & 0x20) && !(d->flags & 0x50) && d->target != 10 && sparse_layout_on(); }
static int sparse_tile_h(unsigned bpb) { return bpb == 1 ? 5 : bpb == 2 || bpb == 4 ? 4 : bpb == 8 || bpb == 16 ? 3 : -1; }
static int sparse_tile_h3(unsigned bpb) { return bpb == 1 || bpb == 2 || bpb == 4 ? 2 : bpb == 8 || bpb == 16 ? 1 : -1; }
static int sparse_tile_d3(unsigned bpb) { return bpb == 1 || bpb == 2 ? 5 : bpb == 4 || bpb == 8 || bpb == 16 ? 4 : -1; }
/* The block height that shapes a sparse texture's 64 KiB tiles: the standard one for its block size, or its own when it
   has a packaged layout or another block size */
static unsigned tile_shape_h(const nvn_texdesc *d, unsigned dpl, fmt_t t, unsigned tileH) {
    return dpl == 2 && !d->pkg_block_h && sparse_tile_h(t.bpb) >= 0 ? (unsigned)sparse_tile_h(t.bpb) : tileH;
}
/* Offset of level `level` from the start of its layer, and the GOB columns it is laid out with (*gobs, may be NULL).
   For a texture that is not sparse this is the loop of level_offset below, term for term. */
static uint64_t level_walk(const nvn_texdesc *d, unsigned level, unsigned dpl, uint32_t w, uint32_t h, uint32_t z,
                           unsigned tileH, unsigned tileD, fmt_t t, uint32_t *gobs) {
    uint32_t sx, sy; samples_xy(d->samples, &sx, &sy);
    unsigned sh = tile_shape_h(d, dpl, t, tileH);
    uint32_t tw = 128u >> (sh + tileD); if (!tw) tw = 1;   // GOB columns of a 64 KiB tile
    int tiled = sparse_of(d);   // still in a sparse texture's tiled levels
    uint64_t off = 0;
    for (unsigned i = 0;; i++) {
        uint32_t lw = blk(mip(w * sx, i), t.bw);
        uint32_t lh = dpl >= 2 ? blk(mip(h * sy, i), t.bh) : 1;
        uint32_t ld = dpl >= 3 ? mip(z, i) : 1;
        uint32_t lwb = lw * t.bpb;
        unsigned th = adj_tile(tileH, 8, lh), td = adj_tile(tileD, 1, ld);
        uint32_t wg = (lwb + 63) / 64, hg = (lh + 7) / 8;
        tiled = tiled && lwb >= tw * 64 && lh >= 8u << sh && ld >= 1u << tileD;
        if (tiled) wg = (wg + tw - 1) / tw * tw;
        if (i == level) { if (gobs) *gobs = wg; return off; }
        uint32_t ht = (hg + (1u << th) - 1) >> th, dt = (ld + (1u << td) - 1) >> td;
        off += (uint64_t)wg * ht * dt << (9 + th + td);
    }
}
/* A sparse 2D texture's block height from its 64 KiB tile (see above): 1 and *tileH set when the rule applies */
static int sparse_std_h(const nvn_texdesc *d, unsigned dpl, uint32_t w, uint32_t h, uint32_t sx, uint32_t sy, fmt_t t, unsigned *tileH) {
    int s = sparse_tile_h(t.bpb);
    if (dpl != 2 || !sparse_of(d) || s < 0 || blk(w * sx, t.bw) * t.bpb < (128u >> s) * 64 || blk(h * sy, t.bh) < 8u << s) return 0;
    *tileH = (unsigned)s; return 1;
}
/* A sparse 3D texture's block height and depth from its standard 3D tile (see above; nxnative nvn_tex.c:160-161) */
static int sparse_std_3d(const nvn_texdesc *d, unsigned dpl, uint32_t w, uint32_t h, uint32_t z, uint32_t sx, uint32_t sy, fmt_t t,
                         unsigned *tileH, unsigned *tileD) {
    int sh = sparse_tile_h3(t.bpb), sd = sparse_tile_d3(t.bpb);
    if (dpl != 3 || !sparse_of(d) || sh < 0 || blk(w * sx, t.bw) * t.bpb < (128u >> (sh + sd)) * 64 || blk(h * sy, t.bh) < 8u << sh || z < 1u << sd) return 0;
    *tileH = (unsigned)sh; *tileD = (unsigned)sd; return 1;
}
static uint64_t level_offset(const nvn_texdesc *d, unsigned level, unsigned dpl, uint32_t w, uint32_t h, uint32_t z,
                             unsigned tileH, unsigned tileD, fmt_t t) {
    return level_walk(d, level, dpl, w, h, z, tileH, tileD, t, NULL);
}
#else
static uint64_t level_offset(const nvn_texdesc *d, unsigned level, unsigned dpl, uint32_t w, uint32_t h, uint32_t z,
                             unsigned tileH, unsigned tileD, fmt_t t) {
    uint32_t sx, sy; samples_xy(d->samples, &sx, &sy);
    uint64_t off = 0;
    for (unsigned i = 0; i < level; i++) {
        uint32_t lw = blk(mip(w * sx, i), t.bw);
        uint32_t lh = dpl >= 2 ? blk(mip(h * sy, i), t.bh) : 1;
        uint32_t ld = dpl >= 3 ? mip(z, i) : 1;
        uint32_t lwb = lw * t.bpb;
        unsigned th = adj_tile(tileH, 8, lh), td = adj_tile(tileD, 1, ld);
        uint32_t wg = (lwb + 63) / 64, hg = (lh + 7) / 8;
        uint32_t wt = wg, ht = (hg + (1u << th) - 1) >> th, dt = (ld + (1u << td) - 1) >> td;
        off += (uint64_t)wt * ht * dt << (9 + th + td);
    }
    return off;
}
#endif

/* NVN v55 sdk+0x4429c8 compares the default footprint against one-GOB tiles
   for MINIMAL_LAYOUT. Keep the default if equal; otherwise use tile H=D=0.
   Packaged layouts override this choice. Layout cannot be switched on live
   resources: the startup-only knob is a negative control for fresh sessions. */
static int minimal_layout_on(void) {
    static _Atomic int enabled = -1;
    int value = atomic_load(&enabled);
    if (value < 0) { const char *e = getenv("TOTK_MINIMAL_LAYOUT"); value = !(e && !strcmp(e, "0")); atomic_store(&enabled, value); }
    return value;
}
static uint64_t layer_bytes(const nvn_texdesc *d, unsigned dpl, int layered,
                            uint32_t w, uint32_t h, uint32_t z, unsigned tileH, unsigned tileD, fmt_t t) {
    uint64_t ls = level_offset(d, d->levels ? d->levels : 1, dpl, w, h, z, tileH, tileD, t);
#ifdef TOTK_GAME_MKW
    if (sparse_of(d)) ls = (ls + SPARSE_TILE - 1) & ~(uint64_t)(SPARSE_TILE - 1);   // a sparse layer is whole 64 KiB tiles
#endif
    if (layered) {
        uint32_t hh = blk(h, t.bh); unsigned th = tileH, td = tileD;
        while (th && hh <= (8u << (th - 1))) th--;
        while (td && z <= (1u << (td - 1))) td--;
        uint64_t align = 1ull << (th + td + 9);
        ls = (ls + align - 1) & ~(align - 1);
    }
    return ls;
}

void nvn_tex_layout(const nvn_texdesc *d, nvn_texlayout *o) {
    fmt_t t = fmt_of(d->format);
    unsigned dpl; int layered; uint32_t w, h, z;
    shape(d, &dpl, &layered, &w, &h, &z);
    uint32_t sx, sy; samples_xy(d->samples, &sx, &sy);
    o->bpb = t.bpb; o->tileH = o->tileD = 0; o->layers = layered ? z : 1;
    if (!t.bpb) { o->size = 0; o->align = 512; o->layer_size = 0; return; }
    if (d->target == 10) {                                            // BUFFER
        o->layer_size = o->size = (uint64_t)t.bpb * d->width;
        o->align = t.bpb == 12 ? 4 : t.bpb; return;
    }
    if (nvn_tex_is_linear(d)) {                                            // Pitch storage: explicit stride, otherwise 32-byte (LINEAR) / 128-byte (LINEAR_RENDER_TARGET) alignment
        o->align = (d->flags & 0x40) ? 128 : 32;
        uint32_t stride = nvn_tex_linear_stride(d);
        o->layer_size = o->size = (uint64_t)stride * h;              // 驱动按像素行算，压缩格式也一样 | the driver counts pixel rows, also for block-compressed formats
        return;
    }
    unsigned tileH = 0, tileD = 0;
    /* NVN truncates height*1.5 to whole GOB rows before choosing the power of
       two. Rounding up here changes e.g. 40 BC rows from H2 to H3 even when
       the total allocation size is unchanged, so padding becomes black texels. */
    if (d->pkg_block_h) {                                             // 预排布第 0 字节：低半字节块高，高半字节块深 | packaged byte 0: low nibble block height, high nibble block depth
        unsigned pl = (unsigned)(d->pkg_block_h - 1) & 0xFF;
        if (dpl >= 2) tileH = pl & 0xF;
        if (dpl == 3) tileD = pl >> 4;
#ifdef TOTK_GAME_MKW
    } else if (sparse_std_h(d, dpl, w, h, sx, sy, t, &tileH)) {   // a sparse 2D texture: its tile's block height
    } else if (sparse_std_3d(d, dpl, w, h, z, sx, sy, t, &tileH, &tileD)) {   // a sparse 3D texture: its standard 3D tile
#endif
    } else if (dpl == 2) { uint32_t ah = blk(h * sy, t.bh); tileH = pick_tile((ah + ah / 2) / 8); }
    else if (dpl == 3) tileD = pick_tile(z + z / 2);
    uint64_t ls = layer_bytes(d, dpl, layered, w, h, z, tileH, tileD, t);
#ifdef TOTK_GAME_MKW
    /* a sparse texture's tiles keep their block height (MacNativeGames games/mkw nvn_tex.c:160-164): reset to one GOB,
       the 64 KiB tiles of a sparse texture with MINIMAL_LAYOUT would no longer be whole block rows */
    if ((d->flags & 0x200) && !d->pkg_block_h && !sparse_of(d) && minimal_layout_on()) {
#else
    if ((d->flags & 0x200) && !d->pkg_block_h && minimal_layout_on()) {
#endif
        uint64_t minimal = layer_bytes(d, dpl, layered, w, h, z, 0, 0, t);
        if (minimal != ls) { tileH = tileD = 0; ls = minimal; }
    }
    o->tileH = tileH; o->tileD = tileD;
    o->layer_size = ls;
    o->size = layered ? ls * z : ls;
#ifdef TOTK_GAME_MKW
    o->align = sparse_of(d) ? SPARSE_TILE : 512;
#else
    o->align = 512;
#endif
}

uint64_t nvn_tex_level_offset(const nvn_texdesc *d, unsigned level) {
    fmt_t t = fmt_of(d->format);
    unsigned dpl; int layered; uint32_t w, h, z;
    shape(d, &dpl, &layered, &w, &h, &z);
    if (!t.bpb || nvn_tex_is_linear(d) || d->target == 10) return 0;
    nvn_texlayout L; nvn_tex_layout(d, &L);
    return level_offset(d, level, dpl, w, h, z, L.tileH, L.tileD, t);
}

void nvn_tex_level_tiles(const nvn_texdesc *d, unsigned level, unsigned *tileH, unsigned *tileD) {
    fmt_t t = fmt_of(d->format);
    unsigned dpl; int layered; uint32_t w, h, z;
    shape(d, &dpl, &layered, &w, &h, &z);
    uint32_t sx, sy; samples_xy(d->samples, &sx, &sy);
    nvn_texlayout L; nvn_tex_layout(d, &L);
    uint32_t lh = dpl >= 2 ? blk(mip(h * sy, level), t.bh) : 1;
    uint32_t ld = dpl >= 3 ? mip(z, level) : 1;
    *tileH = adj_tile(L.tileH, 8, lh);
    *tileD = adj_tile(L.tileD, 1, ld);
}
#ifdef TOTK_GAME_MKW
uint32_t nvn_tex_level_gobs(const nvn_texdesc *d, unsigned level) {
    fmt_t t = fmt_of(d->format);
    unsigned dpl; int layered; uint32_t w, h, z, g = 0;
    shape(d, &dpl, &layered, &w, &h, &z);
    if (!t.bpb || nvn_tex_is_linear(d) || d->target == 10) return 0;
    nvn_texlayout L; nvn_tex_layout(d, &L);
    level_walk(d, level, dpl, w, h, z, L.tileH, L.tileD, t, &g);
    return g;
}

int nvn_tex_sparse_tiles(const nvn_texdesc *d, uint32_t *tw, uint32_t *th, uint32_t *td) {
    fmt_t t = fmt_of(d->format);
    unsigned dpl; int layered; uint32_t w, h, z;
    shape(d, &dpl, &layered, &w, &h, &z);
    *tw = *th = *td = 0;
    if (!sparse_of(d) || !t.bpb) return 0;
    uint32_t sx, sy; samples_xy(d->samples, &sx, &sy);
    nvn_texlayout L; nvn_tex_layout(d, &L);
    unsigned sh = tile_shape_h(d, dpl, t, L.tileH);
    uint32_t gw = 128u >> (sh + L.tileD); if (!gw) gw = 1;   // GOB columns of a tile, as level_walk
    *tw = gw * 64 / t.bpb * t.bw / sx; *th = dpl >= 2 ? (8u << sh) * t.bh / sy : 1; *td = dpl >= 3 ? 1u << L.tileD : 1;
    unsigned levels = d->levels ? d->levels : 1, n = 0;
    for (; n < levels; n++) {   // the same test as level_walk's: a level at least one tile wide, high and deep
        uint32_t lwb = blk(mip(w * sx, n), t.bw) * t.bpb, lh = dpl >= 2 ? blk(mip(h * sy, n), t.bh) : 1, ld = dpl >= 3 ? mip(z, n) : 1;
        if (lwb < gw * 64 || lh < 8u << sh || ld < 1u << L.tileD) break;
    }
    return (int)n;
}
/* The bytes of a texture's storage that hold its texels: the end of its last level in its last layer. A sparse texture's
   layer is padded to whole 64 KiB tiles (layer_bytes above), and that padding after the last layer holds no texel: the
   layers before it keep their padded stride, only the tail goes. Every other texture: its storage size, unchanged.
   mkw-boot7-p3: a 512x512 RGBA8 sparse texture with 10 levels lays out as 0x160000 bytes, its texels end at 0x155c00, and
   the game gave it a pool of 0x156000 (the pool sizes come from its data, the same before P3), with the next 16 KiB of
   guest memory decommitted: hashing 0x160000 bytes faulted there (hle_nvn.c host_extent). */
uint64_t nvn_tex_content_size(const nvn_texdesc *d) {
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (!sparse_of(d) || !L.bpb || !L.layers) return L.size;
    fmt_t t = fmt_of(d->format);
    unsigned dpl; int layered; uint32_t w, h, z;
    shape(d, &dpl, &layered, &w, &h, &z);
    uint64_t end = level_offset(d, d->levels ? d->levels : 1, dpl, w, h, z, L.tileH, L.tileD, t);
    if (end > L.layer_size) end = L.layer_size;
    return (uint64_t)(L.layers - 1) * L.layer_size + end;
}
/* What the host may touch of a texture's storage (hle_nvn.c host_extent: tex_t.L.size). Outside a virtual pool its texels
   only (nvn_tex_content_size); in a virtual pool its layout size (vk_sparse.c holds a SPARSE pool's texture to it, and the
   game sizes those pools with the builder's answer); in any pool no further than `room`, the bytes from its offset to the
   pool's end (UINT64_MAX: nothing bounds it). */
uint64_t nvn_tex_host_size(const nvn_texdesc *d, int virtual_pool, uint64_t room) {
    uint64_t n;
    if (virtual_pool) { nvn_texlayout L; nvn_tex_layout(d, &L); n = L.size; }
    else n = nvn_tex_content_size(d);
    return n > room ? room : n;
}
/* A sparse texture whose block height or depth the sparse rules above set (the standard 64 KiB tile's, rule 5 / the 3D
   rule) where the same descriptor without SPARSE gets another (the automatic choice): 0x10000 | tileH | tileD << 4 |
   automatic tileH << 8 | automatic tileD << 12. 0 when not sparse or both are the same. Review of the boot7 fix: storage
   sizes of the two can now be equal (hle_nvn.c host_extent), so vk_res.c keys storage sharing with this; hle_nvn.c counts
   such textures (P3-phase1-plan.md 15.6 item 6, 16). */
uint32_t nvn_tex_sparse_block(const nvn_texdesc *d) {
    if (!sparse_of(d)) return 0;
    nvn_texdesc a = *d; a.flags &= ~0x20;
    nvn_texlayout L, A; nvn_tex_layout(d, &L); nvn_tex_layout(&a, &A);
    if (L.tileH == A.tileH && L.tileD == A.tileD) return 0;
    return 0x10000u | (L.tileH & 15u) | (L.tileD & 15u) << 4 | (A.tileH & 15u) << 8 | (A.tileD & 15u) << 12;
}
#endif
