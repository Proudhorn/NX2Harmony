/* T1 (P3-phase1-plan.md 9): the storage layout of the overlay nvn_tex.c.
   run.py compiles four copies of nvn_tex.c with their exported names prefixed:
     up_   the Android port's file (UP, what OoT and MKW compiled before)
     oot_  the overlay file without TOTK_GAME_MKW (what every other game compiles now)
     mkw_  the overlay file with TOTK_GAME_MKW and GAME_NS2
     mm_   MacNativeGames games/mkw nvn_tex.c (kartnative's sparse rules; optional: only when /mm is mounted)
     nx_   nxnative dm/gfx/nvn/nvn_tex.c (its sparse 3D rule; optional: only when /nx is mounted)
   and passes layout_ref.py's case file (the Python port of the MM algorithm, layout.py's mac_layout) as argv[1].
   Items: 1 oot == up everywhere; 2 mkw == up on every descriptor that is not sparse (NVN2's 0x9d-0xa2 aside: the MKW build
   knows them, UP does not); 3 mkw == layout_ref.py on the sparse cases; 4 fixed values (P3 6.2.2, plan 1.3, the NVN2
   formats); 5 sparse + MINIMAL_LAYOUT keeps the block height; 6 sparse + packaged block height 2..5 (the case file's
   packaged cases, and BC6H sh 4 -> 128x512); 7 mkw == mm on every sparse descriptor but 3D ones (MM has no sparse 3D rule);
   8 mkw == nx on sparse 3D descriptors.
   Run with TOTK_OHOS_SPARSE_LAYOUT=0 (run.py does, a second time): only item 9, mkw == up on every descriptor, sparse ones
   included (NVN2's formats aside): the switch gives the boot4 layouts back. */
#include "nvn_tex.h"
#include "selftest.h"

typedef void (*fn_layout)(const nvn_texdesc *, nvn_texlayout *);
typedef uint64_t (*fn_off)(const nvn_texdesc *, unsigned);
typedef int (*fn_bpb)(int, int *, int *);
typedef void (*fn_tiles)(const nvn_texdesc *, unsigned, unsigned *, unsigned *);
typedef uint32_t (*fn_gobs)(const nvn_texdesc *, unsigned);
typedef int (*fn_sparse)(const nvn_texdesc *, uint32_t *, uint32_t *, uint32_t *);
#define DECL(P) void P##_nvn_tex_layout(const nvn_texdesc *, nvn_texlayout *) __attribute__((weak)); \
    uint64_t P##_nvn_tex_level_offset(const nvn_texdesc *, unsigned) __attribute__((weak)); \
    int P##_nvn_fmt_bpb(int, int *, int *) __attribute__((weak)); \
    void P##_nvn_tex_level_tiles(const nvn_texdesc *, unsigned, unsigned *, unsigned *) __attribute__((weak));
DECL(up) DECL(oot) DECL(mkw) DECL(mm) DECL(nx)
uint32_t mkw_nvn_tex_level_gobs(const nvn_texdesc *, unsigned) __attribute__((weak));
int mkw_nvn_tex_sparse_tiles(const nvn_texdesc *, uint32_t *, uint32_t *, uint32_t *) __attribute__((weak));
uint32_t mm_nvn_tex_level_gobs(const nvn_texdesc *, unsigned) __attribute__((weak));
int mm_nvn_tex_sparse_tiles(const nvn_texdesc *, uint32_t *, uint32_t *, uint32_t *) __attribute__((weak));
uint32_t nx_nvn_tex_level_gobs(const nvn_texdesc *, unsigned) __attribute__((weak));
int nx_nvn_tex_sparse_tiles(const nvn_texdesc *, uint32_t *, uint32_t *, uint32_t *) __attribute__((weak));
static int nvn2_fmt(int f) { return f >= 0x9D && f <= 0xA2; }

typedef struct { const char *name; fn_layout layout; fn_off off; fn_bpb bpb; fn_tiles tiles; fn_gobs gobs; fn_sparse sparse; } impl;
static impl UP = {"up", up_nvn_tex_layout, up_nvn_tex_level_offset, up_nvn_fmt_bpb, up_nvn_tex_level_tiles, NULL, NULL};
static impl OOT = {"oot", oot_nvn_tex_layout, oot_nvn_tex_level_offset, oot_nvn_fmt_bpb, oot_nvn_tex_level_tiles, NULL, NULL};
static impl MKW = {"mkw", mkw_nvn_tex_layout, mkw_nvn_tex_level_offset, mkw_nvn_fmt_bpb, mkw_nvn_tex_level_tiles, mkw_nvn_tex_level_gobs, mkw_nvn_tex_sparse_tiles};
static impl MM = {"mm", mm_nvn_tex_layout, mm_nvn_tex_level_offset, mm_nvn_fmt_bpb, mm_nvn_tex_level_tiles, mm_nvn_tex_level_gobs, mm_nvn_tex_sparse_tiles};
static impl NX = {"nx", nx_nvn_tex_layout, nx_nvn_tex_level_offset, nx_nvn_fmt_bpb, nx_nvn_tex_level_tiles, nx_nvn_tex_level_gobs, nx_nvn_tex_sparse_tiles};

#define MAXL 18
typedef struct { nvn_texlayout L; uint64_t off[MAXL]; unsigned th[MAXL], td[MAXL]; uint32_t gobs[MAXL]; int bpb, bw, bh, ntl; uint32_t tw, tth, ttd; } res;
static void eval(const impl *m, const nvn_texdesc *d, res *r, int extended) {
    memset(r, 0, sizeof *r);
    m->layout(d, &r->L);
    r->bpb = m->bpb(d->format, &r->bw, &r->bh);
    unsigned lv = d->levels ? d->levels : 1; if (lv > MAXL - 1) lv = MAXL - 1;
    for (unsigned l = 0; l <= lv; l++) r->off[l] = m->off(d, l);
    for (unsigned l = 0; l < lv; l++) m->tiles(d, l, &r->th[l], &r->td[l]);
    if (extended && m->gobs) {
        for (unsigned l = 0; l < lv; l++) r->gobs[l] = m->gobs(d, l);
        r->ntl = m->sparse(d, &r->tw, &r->tth, &r->ttd);
    }
}
static int same(const res *a, const res *b) {
    return a->L.size == b->L.size && a->L.layer_size == b->L.layer_size && a->L.align == b->L.align && a->L.layers == b->L.layers &&
           a->L.bpb == b->L.bpb && a->L.tileH == b->L.tileH && a->L.tileD == b->L.tileD && !memcmp(a->off, b->off, sizeof a->off) &&
           !memcmp(a->th, b->th, sizeof a->th) && !memcmp(a->td, b->td, sizeof a->td) && !memcmp(a->gobs, b->gobs, sizeof a->gobs) &&
           a->bpb == b->bpb && a->bw == b->bw && a->bh == b->bh && a->ntl == b->ntl && a->tw == b->tw && a->tth == b->tth && a->ttd == b->ttd;
}
static const char *desc_s(const nvn_texdesc *d) {
    static char b[160];
    snprintf(b, sizeof b, "t%d f%#x fl%#x s%d %ux%ux%u l%u st%u pkg%d", d->target, d->format, d->flags, d->samples, d->width, d->height, d->depth, d->levels, d->stride, d->pkg_block_h);
    return b;
}
static int sparse_desc(const nvn_texdesc *d) { return (d->flags & 0x20) && !(d->flags & 0x50) && d->target != 10; }

/* ---- descriptors: a grid over the dimensions that matter and a random sweep ---- */
static const uint32_t SIZES[] = {1, 2, 3, 5, 8, 15, 16, 17, 31, 64, 65, 100, 127, 128, 129, 200, 255, 256, 257, 300, 384, 500, 512, 513, 640,
                                 720, 768, 1000, 1023, 1024, 1025, 1280, 1536, 2048, 3072, 4096, 6144, 8192, 16384};
#define NSIZES (sizeof SIZES / sizeof *SIZES)
static unsigned full_levels(uint32_t w, uint32_t h) { unsigned n = 1; while ((w > h ? w : h) >> n) n++; return n; }
typedef void (*visit_fn)(const nvn_texdesc *d);
static void grid(visit_fn f, int max_format) {
    static const int targets[] = {1, 4}, flagsv[] = {0, 0x20, 0x200, 0x220}, pkgs[] = {0, 1, 3, 4, 5, 6, 7};
    for (int fmt = 0; fmt <= max_format; fmt++)
        for (unsigned si = 0; si < NSIZES; si++) for (unsigned sj = 0; sj < NSIZES; sj += (si % 5 == 0 ? 1 : 7)) {
            uint32_t w = SIZES[si], h = SIZES[sj];
            for (unsigned ti = 0; ti < 2; ti++) for (unsigned fi = 0; fi < 4; fi++) for (unsigned pi = 0; pi < 7; pi++) {
                unsigned lvs[3] = {1, 3, full_levels(w, h)};
                for (unsigned li = 0; li < 3; li++) {
                    if (li && lvs[li] == lvs[li - 1]) continue;
                    nvn_texdesc d; memset(&d, 0, sizeof d);
                    d.target = targets[ti]; d.format = fmt; d.flags = flagsv[fi]; d.samples = 1; d.width = w; d.height = h;
                    d.depth = targets[ti] == 4 ? (si % 3 == 0 ? 68 : 2) : 1; d.levels = lvs[li]; d.pkg_block_h = pkgs[pi];
                    f(&d);
                }
            }
        }
}
static void sweep(visit_fn f, unsigned n, int max_format) {
    static const int tg[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 1, 1, 4, 4};
    static const int fb[] = {0x20, 0x200, 0x10, 0x40, 0x4, 0x1, 0x100, 0x8};
    for (unsigned i = 0; i < n; i++) {
        nvn_texdesc d; memset(&d, 0, sizeof d);
        d.target = tg[rnd_below(sizeof tg / sizeof *tg)];
        d.format = (int)rnd_below((uint32_t)max_format + 1);
        for (unsigned k = 0; k < sizeof fb / sizeof *fb; k++) if (rnd_below(3) == 0) d.flags |= fb[k];
        static const int sm[] = {0, 1, 1, 1, 2, 4, 8}; d.samples = sm[rnd_below(7)];
        d.width = 1u << rnd_below(15); d.width += rnd_below(d.width); if (d.width > 16384) d.width = 16384;
        d.height = 1u << rnd_below(15); d.height += rnd_below(d.height); if (d.height > 16384) d.height = 16384;
        if (rnd_below(4) == 0) d.height = d.width;
        static const uint32_t dz[] = {0, 1, 2, 3, 6, 12, 68, 7, 33}; d.depth = dz[rnd_below(9)];
        d.levels = rnd_below(16);
        d.stride = rnd_below(4) == 0 ? (rnd_below(64) + 1) * 32 : 0;
        d.pkg_block_h = rnd_below(3) == 0 ? (int)(rnd_below(0x60) + 1) : 0;
        f(&d);
    }
}

/* ---- items 1, 2, 5, 7: per-descriptor visitors ---- */
static unsigned long g_n1, g_n2, g_n5, g_n7;
static void v_oot(const nvn_texdesc *d) {
    res a, b; eval(&UP, d, &a, 0); eval(&OOT, d, &b, 0);
    CHECK(same(&a, &b), "oot != up: %s (size %#llx/%#llx tileH %u/%u)", desc_s(d), (unsigned long long)a.L.size, (unsigned long long)b.L.size, a.L.tileH, b.L.tileH);
    g_n1++;
}
static void v_mkw_plain(const nvn_texdesc *d) {
    if (sparse_desc(d) || nvn2_fmt(d->format)) return;   /* NVN2's formats: T1.4 (the MKW build knows them, UP does not) */
    res a, b; eval(&UP, d, &a, 0); eval(&MKW, d, &b, 0);
    CHECK(same(&a, &b), "mkw != up on a descriptor that is not sparse: %s (size %#llx/%#llx tileH %u/%u align %u/%u)", desc_s(d),
          (unsigned long long)a.L.size, (unsigned long long)b.L.size, a.L.tileH, b.L.tileH, a.L.align, b.L.align);
    /* the new functions agree with the old layout there: unpadded GOB columns, no tiles */
    unsigned lv = d->levels ? d->levels : 1; if (lv > MAXL - 1) lv = MAXL - 1;
    if (b.bpb && !(d->flags & 0x50) && d->target != 10)
        for (unsigned l = 0; l < lv; l++) {
            uint32_t sx = d->samples == 2 || d->samples == 4 ? 2 : d->samples == 8 ? 4 : 1;
            uint32_t w = d->target == 0 || d->target == 3 ? d->width : d->width;
            uint32_t lw = (w * sx) >> l; if (!lw) lw = 1;
            uint32_t want = (((lw + (uint32_t)b.bw - 1) / (uint32_t)b.bw) * (uint32_t)b.bpb + 63) / 64;
            CHECK(mkw_nvn_tex_level_gobs(d, l) == want, "gobs of level %u = %u, want %u: %s", l, mkw_nvn_tex_level_gobs(d, l), want, desc_s(d));
        }
    uint32_t tw, th, td; CHECK(mkw_nvn_tex_sparse_tiles(d, &tw, &th, &td) == 0 && !tw && !th && !td, "tiles of a descriptor that is not sparse: %s", desc_s(d));
    g_n2++;
}
static void v_minimal(const nvn_texdesc *d) {
    if (!sparse_desc(d) || (d->flags & 0x200)) return;
    nvn_texdesc e = *d; e.flags |= 0x200;
    res a, b; eval(&MKW, d, &a, 1); eval(&MKW, &e, &b, 1);
    CHECK(same(&a, &b), "sparse + MINIMAL_LAYOUT changed the layout: %s (tileH %u -> %u, size %#llx -> %#llx)", desc_s(d), a.L.tileH, b.L.tileH,
          (unsigned long long)a.L.size, (unsigned long long)b.L.size);
    g_n5++;
}
static void v_mm(const nvn_texdesc *d) {
    if (!sparse_desc(d) || d->target == 2) return;   /* 3D: nxnative's rule, which MM does not have (T1.8) */
    res a, b; eval(&MKW, d, &a, 1); eval(&MM, d, &b, 1);
    CHECK(same(&a, &b), "mkw != mm on a sparse descriptor: %s (size %#llx/%#llx tileH %u/%u tiles %d %ux%u / %d %ux%u)", desc_s(d),
          (unsigned long long)a.L.size, (unsigned long long)b.L.size, a.L.tileH, b.L.tileH, a.ntl, a.tw, a.tth, b.ntl, b.tw, b.tth);
    g_n7++;
}
static unsigned long g_n8, g_n8_std, g_n9;
static void v_nx3d(const nvn_texdesc *d) {
    if (!sparse_desc(d) || d->target != 2 || nvn2_fmt(d->format)) return;   /* nxnative's fmt_of has no NVN2 formats */
    res a, b; eval(&MKW, d, &a, 1); eval(&NX, d, &b, 1);
    CHECK(same(&a, &b), "mkw != nxnative on a sparse 3D descriptor: %s (size %#llx/%#llx tileH %u/%u tileD %u/%u tiles %d %ux%ux%u / %d %ux%ux%u)", desc_s(d),
          (unsigned long long)a.L.size, (unsigned long long)b.L.size, a.L.tileH, b.L.tileH, a.L.tileD, b.L.tileD, a.ntl, a.tw, a.tth, a.ttd, b.ntl, b.tw, b.tth, b.ttd);
    g_n8++; g_n8_std += a.ntl > 0;
}
static void v_layout_off(const nvn_texdesc *d) {
    if (nvn2_fmt(d->format)) return;
    res a, b; eval(&UP, d, &a, 0); eval(&MKW, d, &b, 0);
    CHECK(same(&a, &b), "TOTK_OHOS_SPARSE_LAYOUT=0: mkw != up: %s (size %#llx/%#llx tileH %u/%u align %u/%u)", desc_s(d),
          (unsigned long long)a.L.size, (unsigned long long)b.L.size, a.L.tileH, b.L.tileH, a.L.align, b.L.align);
    uint32_t tw, th, td; CHECK(mkw_nvn_tex_sparse_tiles(d, &tw, &th, &td) == 0 && !tw, "TOTK_OHOS_SPARSE_LAYOUT=0: sparse tiles of %s", desc_s(d));
    g_n9++;
}
static void grid3d(visit_fn f, int max_format) {   /* 3D shapes around the standard 3D tiles (64x32x32 .. 16x16x16 blocks) */
    static const uint32_t S[] = {1, 15, 16, 17, 31, 32, 33, 63, 64, 65, 96, 128, 200, 256, 368, 512, 1000};
    for (int fmt = 0; fmt <= max_format; fmt++)
        for (unsigned i = 0; i < 17; i++) for (unsigned j = 0; j < 17; j += 2) for (unsigned k = 0; k < 17; k += 3) {
            static const int fl[] = {0x20, 0x220};
            for (unsigned fi = 0; fi < 2; fi++) for (int pkg = 0; pkg <= 0x22; pkg += 0x11) {
                nvn_texdesc d; memset(&d, 0, sizeof d);
                d.target = 2; d.format = fmt; d.flags = fl[fi]; d.samples = 1; d.width = S[i]; d.height = S[j]; d.depth = S[k]; d.levels = (i + j + k) % 7 + 1; d.pkg_block_h = pkg;
                f(&d);
            }
        }
}

/* ---- item 3: the case file ---- */
static int read_cases(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { CHECK(0, "cannot open %s", path); return 0; }
    char *line = NULL; size_t cap = 0; int n = 0;
    while (getline(&line, &cap, f) > 0) {
        if (line[0] != 'C') continue;
        char name[128]; unsigned long long v[64]; int pos = 0, k = 0;
        if (sscanf(line, "C %127s%n", name, &pos) != 1) continue;
        const char *p = line + pos; int used;
        while (k < 64 && sscanf(p, "%llu%n", &v[k], &used) == 1) { p += used; k++; }
        /* fmt w h z levels target flags pkg bpb bw bh layer size align tileH tiled tw th per_layer tail_off tail_bytes nlev offs.. ntiled */
        if (k < 22) { CHECK(0, "short case line %s", name); continue; }
        nvn_texdesc d; memset(&d, 0, sizeof d);
        d.format = (int)v[0]; d.width = (uint32_t)v[1]; d.height = (uint32_t)v[2]; d.depth = (uint32_t)v[3]; d.levels = (uint32_t)v[4];
        d.target = (int)v[5]; d.flags = (int)v[6]; d.pkg_block_h = (int)v[7]; d.samples = 1;
        unsigned nlev = (unsigned)v[21];
        nvn_texlayout L; mkw_nvn_tex_layout(&d, &L);
        int bw, bh; int bpb = mkw_nvn_fmt_bpb(d.format, &bw, &bh);
        CHECK(bpb == (int)v[8] && bw == (int)v[9] && bh == (int)v[10], "%s: format %#x is %d B %dx%d here", name, d.format, bpb, bw, bh);
        CHECK(L.layer_size == v[11] && L.size == v[12] && L.align == v[13] && L.tileH == v[14],
              "%s: layer %#llx size %#llx align %#x tileH %u, layout_ref %#llx %#llx %#llx %llu", name, (unsigned long long)L.layer_size,
              (unsigned long long)L.size, L.align, L.tileH, v[11], v[12], v[13], v[14]);
        for (unsigned l = 0; l <= nlev && 22 + l < (unsigned)k; l++)
            CHECK(mkw_nvn_tex_level_offset(&d, l) == v[22 + l], "%s: level %u at %#llx, layout_ref %#llx", name, l, (unsigned long long)mkw_nvn_tex_level_offset(&d, l), v[22 + l]);
        uint32_t tw, th, td; int nt = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td);
        CHECK(nt == (int)v[15] && tw == v[16] && th == v[17] && td == 1, "%s: %d tiled levels of %ux%ux%u, layout_ref %llu of %llux%llu", name, nt, tw, th, td, v[15], v[16], v[17]);
        n++;
    }
    free(line); fclose(f);
    return n;
}

int main(int argc, char **argv) {
    unsigned long sweep_n = argc > 2 ? strtoul(argv[2], NULL, 0) : 300000;
    char what[200];
    const char *lo = getenv("TOTK_OHOS_SPARSE_LAYOUT");
    if (lo && *lo == '0') {
        item_begin(); grid(v_layout_off, 0xA2); grid3d(v_layout_off, 0x9C); sweep(v_layout_off, (unsigned)sweep_n, 0xA2);
        snprintf(what, sizeof what, "TOTK_OHOS_SPARSE_LAYOUT=0: the MKW build == UP on every descriptor, sparse ones included (%lu; NVN2 formats aside)", g_n9);
        item_end("T1.9", what);
        return finish();
    }

    item_begin(); grid(v_oot, 0xA2); sweep(v_oot, (unsigned)sweep_n, 0xA2);
    snprintf(what, sizeof what, "overlay nvn_tex.c without TOTK_GAME_MKW == UP nvn_tex.c (%lu descriptors)", g_n1); item_end("T1.1", what);

    item_begin(); grid(v_mkw_plain, 0xA2); sweep(v_mkw_plain, (unsigned)sweep_n, 0xA2);
    snprintf(what, sizeof what, "MKW build == UP on descriptors that are not sparse (%lu descriptors)", g_n2); item_end("T1.2", what);

    item_begin(); int nc = argc > 1 ? read_cases(argv[1]) : 0;
    if (!nc) CHECK(0, "no case file");
    snprintf(what, sizeof what, "sparse layouts == layout_ref.py (layout.py mac_layout + packaged / MINIMAL) on %d cases", nc); item_end("T1.3", what);

    item_begin();
    {   nvn_texdesc d; memset(&d, 0, sizeof d); nvn_texlayout L; uint32_t tw, th, td; int n;
        d.target = 4; d.flags = 0x20; d.samples = 1; d.width = d.height = 8192; d.depth = 68; d.levels = 12;
        d.format = 0x50; mkw_nvn_tex_layout(&d, &L);   /* BC6H */
        CHECK(L.layer_size == 0x5560000 && L.align == 0x10000, "BC6H layer %#llx align %#x", (unsigned long long)L.layer_size, L.align);
        n = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td); CHECK(n == 6 && tw == 256 && th == 256 && td == 1, "BC6H tiles {%d,%u,%u,%u}", n, tw, th, td);
        d.format = 0x8E; mkw_nvn_tex_layout(&d, &L);   /* ASTC 8x8 SRGB */
        CHECK(L.layer_size == 0x1560000 && L.align == 0x10000, "ASTC layer %#llx align %#x", (unsigned long long)L.layer_size, L.align);
        n = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td); CHECK(n == 5 && tw == 512 && th == 512 && td == 1, "ASTC tiles {%d,%u,%u,%u}", n, tw, th, td);
        d.format = 0x26; d.width = d.height = 6144; d.depth = 2; d.levels = 4; mkw_nvn_tex_layout(&d, &L);   /* RGBA8 SNORM */
        CHECK(L.layer_size == 0xBF40000 && L.layer_size / 0x10000 == 3060, "RGBA8 6144 layer %#llx", (unsigned long long)L.layer_size);
        n = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td); CHECK(n == 4 && tw == 128 && th == 128 && td == 1, "RGBA8 tiles {%d,%u,%u,%u}", n, tw, th, td);
        d.format = 0x01; d.target = 1; d.width = d.height = 16384; d.depth = 1; d.levels = 6;   /* R8 */
        n = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td); CHECK(n == 6 && tw == 256 && th == 256 && td == 1, "R8 tiles {%d,%u,%u,%u}", n, tw, th, td);
        d.format = 0x50; d.target = 4; d.width = d.height = 8192; d.depth = 68; d.levels = 12; mkw_nvn_tex_layout(&d, &L);
        nvn_texlayout U; up_nvn_tex_layout(&d, &U);
        CHECK(U.layer_size == 0x5556000 && U.align == 512, "UP BC6H layer %#llx (the old answer)", (unsigned long long)U.layer_size);
        d.flags = 0; mkw_nvn_tex_layout(&d, &L); CHECK(L.align == 512 && L.layer_size == U.layer_size, "BC6H not sparse: layer %#llx align %#x", (unsigned long long)L.layer_size, L.align);
        /* NVN2's formats (MacNativeGames games/mkw nvn_tex.c:19, 27): 0x9d / 0x9f BC1-like 8 B, 0x9e / 0xa0 BC2-like 16 B in 4x4 blocks, 0xa1 / 0xa2 8 B texels */
        static const int nb[6][3] = {{8, 4, 4}, {16, 4, 4}, {8, 4, 4}, {16, 4, 4}, {8, 1, 1}, {8, 1, 1}};
        for (int f = 0x9D; f <= 0xA2; f++) {
            int bw, bh, b = mkw_nvn_fmt_bpb(f, &bw, &bh), ubw, ubh, ub = up_nvn_fmt_bpb(f, &ubw, &ubh);
            CHECK(b == nb[f - 0x9D][0] && bw == nb[f - 0x9D][1] && bh == nb[f - 0x9D][2] && !ub, "NVN2 format %#x: %d B %dx%d (UP %d B)", f, b, bw, bh, ub);
            if (mm_nvn_fmt_bpb) { int mbw, mbh, mb = mm_nvn_fmt_bpb(f, &mbw, &mbh); CHECK(mb == b && mbw == bw && mbh == bh, "NVN2 format %#x: %d B %dx%d, MM %d B %dx%d", f, b, bw, bh, mb, mbw, mbh); }
            int oow, ooh; CHECK(!oot_nvn_fmt_bpb(f, &oow, &ooh), "NVN2 format %#x known without TOTK_GAME_MKW", f);
        }
        memset(&d, 0, sizeof d); d.target = 1; d.format = 0x9E; d.flags = 0x20; d.samples = 1; d.width = d.height = 4096; d.levels = 13;
        n = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td); mkw_nvn_tex_layout(&d, &L);
        CHECK(n == 5 && tw == 256 && th == 256 && td == 1 && L.size && L.align == 0x10000, "NVN2 0x9e sparse 4096^2: {%d,%u,%u,%u} size %#llx (review probe B: storage 0)", n, tw, th, td, (unsigned long long)L.size);
        /* review probe A: a sparse 3D texture takes the standard 3D tile (nxnative's rule): {4,64,32,32} for R8 512x256x368 */
        memset(&d, 0, sizeof d); d.target = 2; d.format = 0x01; d.flags = 0x20; d.samples = 1; d.width = 512; d.height = 256; d.depth = 368; d.levels = 6;
        n = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td); mkw_nvn_tex_layout(&d, &L);
        CHECK(n == 4 && tw == 64 && th == 32 && td == 32 && L.tileH == 2 && L.tileD == 5, "R8 3D sparse: {%d,%u,%u,%u} tileH %u tileD %u, want {4,64,32,32} 2 5", n, tw, th, td, L.tileH, L.tileD);
    }
    item_end("T1.4", "fixed values: BC6H / ASTC 8x8 layers 0x5560000 / 0x1560000, align 64 KiB, tile layouts {6,256,256,1} {5,512,512,1} {4,128,128,1} {6,256,256,1}, RGBA8 6144 3,060 tiles a layer; NVN2 formats (MKW only); a sparse 3D R8 {4,64,32,32}");

    item_begin(); grid(v_minimal, 0x9C);
    {   nvn_texdesc d; memset(&d, 0, sizeof d); nvn_texlayout L;   /* the case P3 6.2.2 names: MINIMAL would reset the block height to 0 */
        d.target = 4; d.flags = 0x220; d.samples = 1; d.width = d.height = 8192; d.depth = 68; d.levels = 12; d.format = 0x50;
        mkw_nvn_tex_layout(&d, &L); CHECK(L.tileH == 3 && L.layer_size == 0x5560000, "BC6H sparse + MINIMAL: tileH %u layer %#llx", L.tileH, (unsigned long long)L.layer_size);
        d.flags = 0x200; up_nvn_tex_layout(&d, &L); /* informative: UP with MINIMAL alone */ }
    snprintf(what, sizeof what, "sparse + MINIMAL_LAYOUT (0x220) lays out as sparse alone (%lu descriptors)", g_n5); item_end("T1.5", what);

    item_begin();
    {   nvn_texdesc d; memset(&d, 0, sizeof d); uint32_t tw, th, td; nvn_texlayout L;
        d.target = 4; d.flags = 0x20; d.samples = 1; d.width = d.height = 8192; d.depth = 68; d.levels = 12; d.format = 0x50;
        for (int sh = 2; sh <= 5; sh++) {
            d.pkg_block_h = sh + 1; mkw_nvn_tex_layout(&d, &L); int n = mkw_nvn_tex_sparse_tiles(&d, &tw, &th, &td);
            CHECK(L.tileH == (unsigned)sh && tw == (128u >> sh) * 64 / 16 * 4 && th == (8u << sh) * 4, "BC6H packaged sh %d: tileH %u tiles %d %ux%u", sh, L.tileH, n, tw, th);
            if (sh == 4) CHECK(tw == 128 && th == 512, "BC6H sh 4 tile %ux%u, want 128x512", tw, th);
        }
    }
    item_end("T1.6", "sparse + packaged block height 2..5: the case file's packaged cases (T1.3) and BC6H sh 4 -> 128x512");

    if (!mm_nvn_tex_layout) item_skip("T1.7", "MKW build == MacNativeGames nvn_tex.c on sparse descriptors", "MM not mounted");
    else {
        item_begin(); grid(v_mm, 0xA2); sweep(v_mm, (unsigned)sweep_n, 0xA2);
        snprintf(what, sizeof what, "MKW build == MacNativeGames nvn_tex.c on sparse descriptors but 3D ones, gobs and tiles included, NVN2 formats too (%lu descriptors)", g_n7); item_end("T1.7", what);
    }
    if (!nx_nvn_tex_layout) item_skip("T1.8", "MKW build == nxnative nvn_tex.c on sparse 3D descriptors", "nxnative not mounted (/nx)");
    else {
        item_begin(); grid3d(v_nx3d, 0x9C); sweep(v_nx3d, (unsigned)sweep_n, 0x9C);
        snprintf(what, sizeof what, "MKW build == nxnative nvn_tex.c on sparse 3D descriptors: layout, gobs, standard 3D tiles (%lu descriptors, %lu with tiled levels)", g_n8, g_n8_std); item_end("T1.8", what);
    }
    return finish();
}
