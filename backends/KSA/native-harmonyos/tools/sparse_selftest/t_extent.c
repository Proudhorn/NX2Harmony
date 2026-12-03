/* T7 (mkw-boot7-p3, the fix after P3 phase 1): what the host touches of a texture's storage.

   boot7 (and boot6) died at 17 s in vk_res.c upload_inner -> tex_content_hash: t->mem 0x5d69a3000, L.size 0x160000, a
   fault at +0x159000 in a 16 KiB PROT_NONE unit of guest memory. The texture was a 512x512 4-byte sparse one (flags 0x28,
   10 levels) in an ordinary pool of 0x156000 bytes: P3's sparse layout pads its layer to 0x160000, its texels end at
   0x155c00, and the game sizes such pools from its own data. hle_nvn.c host_extent now sets tex_t.L.size to
   nvn_tex_host_size (overlay nvn_tex.c): outside a virtual pool the texel bytes (nvn_tex_content_size), in any pool no
   further than the pool's end; vk_res.c uploads a texture whose texels run past its pool from a zero-padded copy.

   T7.1  sweep: content <= storage size, == for every texture that is not sparse; every level of every layer as the
         deswizzler reads it (nvn_deswizzle_geom, the columns as laid out) lies inside the content, and the last one ends
         exactly there; nvn_tex_host_size keeps a virtual pool's size and bounds both by the room given.
   T7.2  the boot7 shapes: sizes, content, host sizes.
   T7.3  boot7 on the host: storage of the pool's size with PROT_NONE right after it: reading the layout's size faults
         (the crash), reading the host size does not, the packaged-data copy of the host size neither (of the layout's
         size it reads past the game's buffer), and every level deswizzles from it as from a full-size copy.
   T7.4  a pool that ends before the texels (a sparse texture whose widths are not whole tiles, pool sized as without the
         sparse rules): deswizzling from the storage faults, from the zero-padded copy (vk_res.c upload_short,
         pool_texels) it does not, and the levels inside the pool decode the same.
   T7.5  (argv: reserve none|zero|shared, run three times by run.py with TOTK_OHOS_SPARSE_RESERVE) totk_vpool.c's
         reservation of a CPU_NO_ACCESS SPARSE pool: none faults on a read, zero reads 0 and faults on a write, shared
         reads and writes.
   T7.6  (review of the fix) vk_extent.h, the code vk_res.c runs: every level of every layer as the deswizzler writes it
         ends at vk_ext_level_end (the write-back landing's level end), the last one inside the host size where the old
         end (the layer's end) ran past it; vk_ext_texel_span is the levels' footprints (pool_texels' copy); a landing of
         the boot7 texture in IDLE chunks owns nothing past L.size; vk_ext_copy_changed stores the changed bytes only and
         keeps a concurrent write elsewhere.
   T7.7  nvn_tex_sparse_block (vk_res.c stor_key_of, hle_nvn.c's block-shape census): the sparse rules' block height where
         it differs from the automatic one (1-byte 32 GOBs, 8 / 16-byte 8 GOBs), 0 where it does not (4-byte, packaged,
         not sparse, small).
   Built with -DTOTK_GAME_MKW -DGAME_NS2 -DNVN_SPARSE_TESTS with nvn_tex.c, nvn_deswizzle.c, nvn_sparse.c, totk_vpool.c, and
   overlay android/gfx/vk_extent.h. */
#include "selftest.h"
#include "nvn_deswizzle.h"
#include "nvn_sparse.h"
#include "totk_vpool.h"
#include "vk_extent.h"
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define POOL_MAGIC MAGIC('P', 'O', 'O', 'L')

/* what totk_vpool.c needs from the runtime and the backend (nvn_dirty.h, nvn_mtl.h): nothing happens */
void nvn_dirty_add_range(const void *mem, size_t size) { (void)mem; (void)size; }
void nvn_dirty_remove_range(const void *mem) { (void)mem; }
void mtl_pool_add(const void *mem, uint64_t size) { (void)mem; (void)size; }
void mtl_pool_del(const void *mem) { (void)mem; }

static nvn_texdesc desc(int target, int fmt, int flags, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels) {
    nvn_texdesc d; memset(&d, 0, sizeof d);
    d.target = target; d.format = fmt; d.flags = flags; d.samples = 1; d.width = w; d.height = h; d.depth = depth; d.levels = levels;
    return d;
}
static int sparse_desc(const nvn_texdesc *d) { return (d->flags & 0x20) && !(d->flags & 0x50) && d->target != 10; }
static uint32_t max_levels(uint32_t w, uint32_t h, uint32_t z) { uint32_t m = w > h ? w : h; if (z > m) m = z; uint32_t n = 1; while (m > 1) { m >>= 1; n++; } return n; }

/* the bytes the deswizzler touches of (level, layer): [*lo, *hi). nvn_deswizzle.c move(): the block rows of the level as
   laid out (a sparse texture's columns padded to whole tiles, nvn_tex_level_gobs). 0 when it does not handle the texture. */
static int footprint(const nvn_texdesc *d, unsigned level, unsigned layer, uint64_t *lo, uint64_t *hi) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return 0;
    uint64_t gx = (row_bytes + 63) / 64;
    if (d->flags & 0x20) { uint64_t s = nvn_tex_level_gobs(d, level); if (s > gx) gx = s; }
    uint64_t bh = 1ull << th, bd = 1ull << td, by = (rows + 8 * bh - 1) / (8 * bh), bz = (slices + bd - 1) / bd;
    *lo = base; *hi = base + gx * by * bz * bh * bd * 512;
    return 1;
}

static void t1(int n_cases) {
    item_begin();
    static const int fmts[] = {0x01, 0x06, 0x12, 0x25, 0x2A, 0x2E, 0x42, 0x47, 0x4D, 0x50, 0x79, 0x8E, 0x9D, 0xA1};
    static const int flagset[] = {0x20, 0x28, 0x220, 0x20, 0x28, 0, 0x8, 0x200, 0x10, 0x30, 0x60};
    static const int targets[] = {1, 1, 1, 4, 4, 8, 9, 2};
    unsigned long sparse_n = 0, padded_n = 0, fp_n = 0;
    for (int i = 0; i < n_cases; i++) {
        int target = targets[rnd_below(sizeof targets / sizeof *targets)];
        int fmt = fmts[rnd_below(sizeof fmts / sizeof *fmts)], flags = flagset[rnd_below(sizeof flagset / sizeof *flagset)];
        uint32_t big = target == 2 ? 256 : 4096;
        uint32_t w = rnd_below(3) ? 1u << rnd_below(target == 2 ? 9 : 13) : 1 + rnd_below(big), h = rnd_below(2) ? w : (rnd_below(3) ? 1u << rnd_below(target == 2 ? 9 : 13) : 1 + rnd_below(big));
        if (w > big) w = big;
        if (h > big) h = big;
        uint32_t depth = target == 4 ? 1 + rnd_below(8) : target == 9 ? 6 * (1 + rnd_below(4)) : target == 2 ? 1 + rnd_below(64) : 1;
        uint32_t ml = max_levels(w, h, target == 2 ? depth : 1), levels = 1 + rnd_below(ml);
        nvn_texdesc d = desc(target, fmt, flags, w, h, depth, levels);
        if (rnd_below(6) == 0) d.pkg_block_h = (signed int)(1 + rnd_below(6));
        nvn_texlayout L; nvn_tex_layout(&d, &L);
        if (!L.bpb) continue;
        uint64_t c = nvn_tex_content_size(&d), h0 = nvn_tex_host_size(&d, 0, UINT64_MAX), h1 = nvn_tex_host_size(&d, 1, UINT64_MAX);
        int sp = sparse_desc(&d);
        CHECK(c <= L.size, "case %d fmt %#x %ux%ux%u lv %u flags %#x target %d: content %#llx > size %#llx", i, fmt, w, h, depth, levels, flags, target,
              (unsigned long long)c, (unsigned long long)L.size);
        CHECK(h0 == c && h1 == L.size, "case %d: host sizes %#llx / %#llx, want %#llx / %#llx", i, (unsigned long long)h0, (unsigned long long)h1,
              (unsigned long long)c, (unsigned long long)L.size);
        if (!sp) CHECK(c == L.size, "case %d fmt %#x %ux%ux%u flags %#x target %d (not sparse): content %#llx != size %#llx", i, fmt, w, h, depth, flags, target,
                       (unsigned long long)c, (unsigned long long)L.size);
        else {
            sparse_n++; padded_n += c < L.size;
            CHECK(L.size - c < L.layer_size || !L.layer_size, "case %d: %#llx bytes cut, a layer is %#llx", i, (unsigned long long)(L.size - c), (unsigned long long)L.layer_size);
        }
        uint64_t room = rnd_below(2) ? c / 2 + rnd_below((uint32_t)(c / 2 + 1)) : L.size + rnd_below(4096);
        uint64_t hr0 = nvn_tex_host_size(&d, 0, room), hr1 = nvn_tex_host_size(&d, 1, room);
        CHECK(hr0 == (c < room ? c : room) && hr1 == (L.size < room ? L.size : room), "case %d: room %#llx gives %#llx / %#llx", i, (unsigned long long)room,
              (unsigned long long)hr0, (unsigned long long)hr1);
        /* the deswizzler's reads */
        uint64_t top = 0; int any = 0;
        unsigned layers = L.layers ? L.layers : 1;
        for (unsigned z = 0; z < layers; z++) {
            if (layers > 4 && z > 1 && z + 2 < layers) continue;   /* first two and last two layers */
            for (unsigned l = 0; l < levels; l++) {
                uint64_t lo, hi;
                if (!footprint(&d, l, z, &lo, &hi)) continue;
                any = 1; fp_n++;
                CHECK(hi <= c, "case %d fmt %#x %ux%ux%u lv %u flags %#x target %d pkg %d: level %u layer %u reads up to %#llx, past the content %#llx (size %#llx)",
                      i, fmt, w, h, depth, levels, flags, target, d.pkg_block_h, l, z, (unsigned long long)hi, (unsigned long long)c, (unsigned long long)L.size);
                if (hi > top) top = hi;
            }
        }
        if (any && sp) CHECK(top == c, "case %d fmt %#x %ux%ux%u lv %u flags %#x target %d: the last level ends at %#llx, the content at %#llx", i, fmt, w, h, depth, levels,
                             flags, target, (unsigned long long)top, (unsigned long long)c);
    }
    CHECK(sparse_n > (unsigned long)n_cases / 8 && padded_n > 0, "too few sparse cases (%lu, %lu padded)", sparse_n, padded_n);
    fprintf(stderr, "    %d cases: %lu sparse (%lu with padding cut), %lu level footprints\n", n_cases, sparse_n, padded_n, fp_n);
    item_end("T7.1", "content size: <= storage size, == when not sparse; every level as deswizzled lies inside it, the last ends there; host size bounds");
}

typedef struct { int fmt; uint32_t w, h, levels; uint64_t size, content, pool; } shape;
/* the boot7 shapes: the pools the game made (mkw-boot7-p3 totk-native.log :2318-2470, the same sizes before P3) */
static const shape g_shapes[] = {
    {0x25, 512, 512, 10, 0x160000, 0x155c00, 0x156000},   /* the crash: RGBA8 */
    {0x12, 512, 512, 10, 0x160000, 0x155c00, 0x156000},   /* RG16, the format of the 512x512 sparse textures */
    {0x47, 1024, 1024, 11, 0x160000, 0x155e00, 0x156000},
    {0x25, 1024, 1024, 11, 0x560000, 0x555c00, 0x556000},
    {0x25, 256, 256, 9, 0x60000, 0x55c00, 0x56000},
    {0x4D, 512, 512, 10, 0x60000, 0x55e00, 0x56000},
};
static void t2(void) {
    item_begin();
    for (unsigned i = 0; i < sizeof g_shapes / sizeof *g_shapes; i++) {
        const shape *s = &g_shapes[i];
        nvn_texdesc d = desc(1, s->fmt, 0x28, s->w, s->h, 1, s->levels);
        nvn_texlayout L; nvn_tex_layout(&d, &L);
        uint64_t c = nvn_tex_content_size(&d);
        CHECK(L.size == s->size && c == s->content, "fmt %#x %ux%u lv %u: size %#llx content %#llx, want %#llx %#llx", s->fmt, s->w, s->h, s->levels,
              (unsigned long long)L.size, (unsigned long long)c, (unsigned long long)s->size, (unsigned long long)s->content);
        CHECK(nvn_tex_host_size(&d, 0, s->pool) == s->content, "fmt %#x: host size in its pool %#llx", s->fmt, (unsigned long long)nvn_tex_host_size(&d, 0, s->pool));
        CHECK(nvn_tex_host_size(&d, 1, s->size) == s->size, "fmt %#x: a virtual pool's texture keeps its size", s->fmt);
        CHECK(nvn_tex_host_size(&d, 1, s->pool) == s->pool, "fmt %#x: a virtual pool's texture stops at its pool's end", s->fmt);
        nvn_texdesc n = desc(1, s->fmt, 0x08, s->w, s->h, 1, s->levels);   /* the same texture without SPARSE: the game's size */
        nvn_texlayout N; nvn_tex_layout(&n, &N);
        CHECK(N.size == s->content && nvn_tex_content_size(&n) == N.size, "fmt %#x without SPARSE: size %#llx, want %#llx", s->fmt, (unsigned long long)N.size,
              (unsigned long long)s->content);
    }
    item_end("T7.2", "boot7 shapes: layout 0x160000 / texels 0x155c00 (512x512x10 RGBA8, RG16) and the others; host size = texels in an ordinary pool");
}

/* a child process does `what`; returns 0 when it exited 0, else the signal (or 1000 + exit status) */
static int in_child(void (*what)(void *), void *arg) {
    fflush(stdout); fflush(stderr);
    pid_t p = fork();
    if (p < 0) return -1;
    if (!p) { what(arg); _exit(0); }
    int st = 0; waitpid(p, &st, 0);
    return WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st) ? 1000 + WEXITSTATUS(st) : 0;
}
typedef struct { const uint8_t *p; uint64_t n; const nvn_texdesc *d; uint8_t *dst; } job;
static void read_all(void *a) {   /* the content hash's access: every byte of [p, p + n) */
    const job *j = a; volatile uint64_t s = 0;
    for (uint64_t i = 0; i < j->n; i += 8) s += j->p[i];
    if (j->n) s += j->p[j->n - 1];
    (void)s;
}
static void copy_from(void *a) { const job *j = a; memcpy(j->dst, j->p, (size_t)j->n); }   /* the packaged-data copy */
static void deswizzle_all(void *a) {
    const job *j = a; int bw, bh, bpb = nvn_fmt_bpb(j->d->format, &bw, &bh);
    for (unsigned l = 0; l < j->d->levels; l++) {
        uint32_t lw = j->d->width >> l ? j->d->width >> l : 1, lh = j->d->height >> l ? j->d->height >> l : 1;
        size_t pitch = (size_t)((lw + bw - 1) / bw) * bpb, rows = (lh + bh - 1) / bh;
        uint8_t *out = malloc(pitch * rows);
        if (!out || nvn_deswizzle(j->d, l, 0, j->p, out, pitch)) _exit(2);
        free(out);
    }
}
/* storage of `room` bytes at the start of a mapping whose next page on is PROT_NONE (boot7: guest memory decommitted
   right after the pool; here at the first page past it, stricter than the phone's 16 KiB unit) */
static uint8_t *guarded(uint64_t room, uint8_t **base, size_t *span) {
    size_t pg = (size_t)sysconf(_SC_PAGESIZE), keep = ((size_t)room + pg - 1) / pg * pg;
    *span = keep + 0x200000;
    *base = mmap(NULL, *span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (*base == MAP_FAILED) return NULL;
    if (mprotect(*base + keep, *span - keep, PROT_NONE)) return NULL;
    return *base + keep - (size_t)room;   /* the pool ends exactly at the guard when room is not a page multiple */
}
static int same_levels(const nvn_texdesc *d, const uint8_t *a, const uint8_t *b, uint64_t inside, unsigned *checked) {
    int bw, bh, bpb = nvn_fmt_bpb(d->format, &bw, &bh), ok = 1; *checked = 0;
    for (unsigned l = 0; l < d->levels; l++) {
        uint64_t lo, hi;
        if (!footprint(d, l, 0, &lo, &hi) || hi > inside) continue;   /* only the levels the storage holds whole */
        uint32_t lw = d->width >> l ? d->width >> l : 1, lh = d->height >> l ? d->height >> l : 1;
        size_t pitch = (size_t)((lw + bw - 1) / bw) * bpb, rows = (lh + bh - 1) / bh;
        uint8_t *x = malloc(pitch * rows), *y = malloc(pitch * rows);
        int bad = !x || !y || nvn_deswizzle(d, l, 0, a, x, pitch) || nvn_deswizzle(d, l, 0, b, y, pitch) || memcmp(x, y, pitch * rows);
        if (bad) ok = 0;
        free(x); free(y); (*checked)++;
    }
    return ok;
}
static void t3(void) {
    item_begin();
    for (unsigned i = 0; i < sizeof g_shapes / sizeof *g_shapes; i++) {
        const shape *s = &g_shapes[i];
        nvn_texdesc d = desc(1, s->fmt, 0x28, s->w, s->h, 1, s->levels);
        nvn_texlayout L; nvn_tex_layout(&d, &L);
        uint64_t host = nvn_tex_host_size(&d, 0, s->pool);
        uint8_t *base; size_t span; uint8_t *mem = guarded(s->pool, &base, &span);
        CHECK(mem != NULL, "mmap"); if (!mem) continue;
        fill_rnd(mem, (size_t)s->pool);
        job crash = {mem, L.size, &d, NULL}, fixed = {mem, host, &d, NULL};
        int r = in_child(read_all, &crash);
        CHECK(r == SIGSEGV || r == SIGBUS, "fmt %#x %ux%u: reading the layout's %#llx bytes of a %#llx pool did not fault (%d): the guard is not there", s->fmt, s->w, s->h,
              (unsigned long long)L.size, (unsigned long long)s->pool, r);
        r = in_child(read_all, &fixed);
        CHECK(r == 0, "fmt %#x %ux%u: reading the host size %#llx faulted (%d)", s->fmt, s->w, s->h, (unsigned long long)host, r);
        r = in_child(deswizzle_all, &fixed);
        CHECK(r == 0, "fmt %#x %ux%u: deswizzling every level from the pool faulted (%d)", s->fmt, s->w, s->h, r);
        /* the packaged-data copy: the game's buffer holds the pool's bytes, a guard after it */
        uint8_t *pbase; size_t pspan; uint8_t *pkg = guarded(s->pool, &pbase, &pspan), *dst = malloc((size_t)L.size);
        CHECK(pkg && dst, "mmap / malloc");
        if (pkg && dst) {
            memcpy(pkg, mem, (size_t)s->pool);
            job pk = {pkg, host, &d, dst}, pk_old = {pkg, L.size, &d, dst};
            CHECK(in_child(copy_from, &pk) == 0, "fmt %#x: the packaged-data copy of the host size faulted", s->fmt);
            r = in_child(copy_from, &pk_old);
            CHECK(r == SIGSEGV || r == SIGBUS, "fmt %#x: the packaged-data copy of the layout's size read past the game's buffer without a fault (%d)", s->fmt, r);
        }
        free(dst); if (pkg) munmap(pbase, pspan);
        /* the content: every level from the pool's bytes as from a full-size copy */
        uint8_t *full = calloc(1, (size_t)L.size);
        if (full) {
            memcpy(full, mem, (size_t)s->pool);
            unsigned n; CHECK(same_levels(&d, mem, full, host, &n) && n == s->levels, "fmt %#x: levels differ (or only %u of %u checked)", s->fmt, n, s->levels);
        }
        free(full); munmap(base, span);
    }
    item_end("T7.3", "boot7 on the host: a pool with PROT_NONE after it: layout-size read faults (the crash), host-size read, deswizzle and packaged copy do not");
}
static void t4(void) {
    item_begin();
    /* 1000x600 RGBA8 sparse, 10 levels: the sparse rules lay its tiled levels 1024 texels wide (texels end at 0x395a00);
       without them it is 0x38ba00, a pool of 0x38c000 */
    nvn_texdesc d = desc(1, 0x25, 0x28, 1000, 600, 1, 10), n = desc(1, 0x25, 0x08, 1000, 600, 1, 10);
    nvn_texlayout L, N; nvn_tex_layout(&d, &L); nvn_tex_layout(&n, &N);
    uint64_t pool = (N.size + 4095) & ~4095ull, c = nvn_tex_content_size(&d), host = nvn_tex_host_size(&d, 0, pool);
    CHECK(c > pool && host == pool, "content %#llx pool %#llx host %#llx: not the short case", (unsigned long long)c, (unsigned long long)pool, (unsigned long long)host);
    uint8_t *base; size_t span; uint8_t *mem = guarded(pool, &base, &span);
    CHECK(mem != NULL, "mmap");
    if (mem) {
        fill_rnd(mem, (size_t)pool);
        job direct = {mem, host, &d, NULL};
        int r = in_child(deswizzle_all, &direct);
        CHECK(r == SIGSEGV || r == SIGBUS, "deswizzling from the storage did not fault (%d): the texels do not run past the pool", r);
        uint8_t *copy = malloc((size_t)c);   /* vk_res.c upload_short: L.size bytes, zeros to the texels' end */
        CHECK(copy != NULL, "malloc");
        if (copy) {
            memcpy(copy, mem, (size_t)host); memset(copy + host, 0, (size_t)(c - host));
            job padded = {copy, c, &d, NULL};
            CHECK(in_child(deswizzle_all, &padded) == 0, "deswizzling from the zero-padded copy faulted");
            /* the levels inside the pool decode from the storage itself as from the copy */
            unsigned k; CHECK(same_levels(&d, mem, copy, host, &k) && k > 0, "levels inside the pool differ (%u checked)", k);
        }
        free(copy); munmap(base, span);
    }
    item_end("T7.4", "a pool that ends before the texels: the deswizzle faults from the storage, not from the zero-padded copy (upload_short / pool_texels)");
}

/* a random descriptor as T7.1 draws them; 0 when its format has no layout */
static int gen_desc(nvn_texdesc *out, nvn_texlayout *L) {
    static const int fmts[] = {0x01, 0x06, 0x12, 0x25, 0x2A, 0x2E, 0x42, 0x47, 0x4D, 0x50, 0x79, 0x8E, 0x9D, 0xA1, 0x32};
    static const int flagset[] = {0x20, 0x28, 0x220, 0x20, 0x28, 0, 0x8, 0x200, 0x10, 0x30, 0x60};
    static const int targets[] = {1, 1, 1, 4, 4, 8, 9, 2};
    int target = targets[rnd_below(sizeof targets / sizeof *targets)];
    int fmt = fmts[rnd_below(sizeof fmts / sizeof *fmts)], flags = flagset[rnd_below(sizeof flagset / sizeof *flagset)];
    uint32_t big = target == 2 ? 256 : 4096;
    uint32_t w = rnd_below(3) ? 1u << rnd_below(target == 2 ? 9 : 13) : 1 + rnd_below(big), h = rnd_below(2) ? w : (rnd_below(3) ? 1u << rnd_below(target == 2 ? 9 : 13) : 1 + rnd_below(big));
    if (w > big) w = big;
    if (h > big) h = big;
    uint32_t depth = target == 4 ? 1 + rnd_below(8) : target == 9 ? 6 * (1 + rnd_below(4)) : target == 2 ? 1 + rnd_below(64) : 1;
    uint32_t ml = max_levels(w, h, target == 2 ? depth : 1), levels = 1 + rnd_below(ml);
    *out = desc(target, fmt, flags, w, h, depth, levels);
    if (rnd_below(6) == 0) out->pkg_block_h = (signed int)(1 + rnd_below(6));
    nvn_tex_layout(out, L);
    return L->bpb != 0;
}
static void t6(int n_cases) {
    item_begin();
    unsigned long levels_n = 0, tails = 0, spans = 0;
    for (int i = 0; i < n_cases; i++) {
        nvn_texdesc d; nvn_texlayout L;
        if (!gen_desc(&d, &L)) continue;
        uint64_t c = nvn_tex_content_size(&d), ls = L.layer_size;
        unsigned layers = L.layers ? L.layers : 1, levels = d.levels ? d.levels : 1;
        if (nvn_tex_is_linear(&d)) { CHECK(vk_ext_level_end(&d, ls, 0) == ls, "case %d: pitch storage's level end %#llx, layer %#llx", i, (unsigned long long)vk_ext_level_end(&d, ls, 0), (unsigned long long)ls); continue; }
        for (unsigned z = 0; z < layers; z++) {
            if (layers > 4 && z > 1 && z + 2 < layers) continue;
            for (unsigned l = 0; l < levels; l++) {
                uint64_t lo, hi;
                if (!footprint(&d, l, z, &lo, &hi)) continue;
                levels_n++;
                uint64_t base = (uint64_t)z * ls, end = vk_ext_level_end(&d, ls, l), old = l + 1 < levels ? nvn_tex_level_offset(&d, l + 1) : ls;
                CHECK(lo == base + nvn_tex_level_offset(&d, l) && hi == base + end, "case %d fmt %#x %ux%ux%u lv %u flags %#x target %d: level %u layer %u written %#llx-%#llx, the landing's end %#llx",
                      i, d.format, d.width, d.height, d.depth, levels, d.flags, d.target, l, z, (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)(base + end));
                CHECK(base + end <= c, "case %d: level %u layer %u ends at %#llx, past the host size %#llx", i, l, z, (unsigned long long)(base + end), (unsigned long long)c);
                if (l + 1 == levels && z + 1 == layers && base + old > c) tails++;   /* the old end ran past L.size: the boot7 tail */
            }
        }
        unsigned first = rnd_below(layers), n = 1 + rnd_below(layers - first), l = rnd_below(levels);
        uint64_t a0, a1, b0, b1, lo, hi;
        if (footprint(&d, l, first, &a0, &a1) && footprint(&d, l, first + n - 1, &b0, &b1)) {
            vk_ext_texel_span(&d, ls, l, first, n, &lo, &hi); spans++;
            CHECK(lo == a0 && hi == b1, "case %d: texel span of level %u layers %u+%u %#llx-%#llx, footprints %#llx .. %#llx", i, l, first, n,
                  (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)a0, (unsigned long long)b1);
        }
    }
    CHECK(tails > 0, "no case where the layer's end ran past the host size");
    fprintf(stderr, "    %d cases: %lu level footprints, %lu old ends past the host size, %lu texel spans\n", n_cases, levels_n, tails, spans);
    /* the boot7 texture: an IDLE landing in 64 KiB chunks (WB_LAND_CHUNK or less) owns [offset, offset + span) per chunk */
    {
        nvn_texdesc d = desc(1, 0x25, 0x28, 512, 512, 1, 10); nvn_texlayout L; nvn_tex_layout(&d, &L);
        uint64_t host = nvn_tex_host_size(&d, 0, 0x156000), top = 0;
        for (unsigned l = 0; l < 10; l++) {
            uint64_t level = nvn_tex_level_offset(&d, l), end = vk_ext_level_end(&d, L.layer_size, l);
            for (uint64_t pos = 0; pos < end - level; ) { uint64_t span = end - level - pos < 0x10000 ? end - level - pos : 0x10000; if (level + pos + span > top) top = level + pos + span; pos += span; }
        }
        CHECK(host == 0x155c00 && top == host, "boot7 texture: landing owns up to %#llx, host size %#llx", (unsigned long long)top, (unsigned long long)host);
        CHECK(L.layer_size == 0x160000 && L.layer_size > host, "boot7 texture: the old last-level end %#llx", (unsigned long long)L.layer_size);
    }
    /* stores what changed, keeps a concurrent write elsewhere */
    for (int k = 0; k < 200; k++) {
        size_t n = 1 + rnd_below(9000);
        uint8_t *before = malloc(n), *now = malloc(n), *guest = malloc(n), *want = malloc(n);
        fill_rnd(before, n); memcpy(now, before, n); memcpy(guest, before, n);
        for (unsigned j = rnd_below(40); j; j--) now[rnd_below((uint32_t)n)] = (uint8_t)rnd();   /* the texel write into the copy */
        size_t changed = 0;
        for (size_t j = 0; j < n; j++) changed += now[j] != before[j];
        memcpy(want, now, n);
        for (unsigned j = rnd_below(20); j; j--) {   /* another thread writes where the copy did not change */
            size_t at = rnd_below((uint32_t)n);
            if (now[at] == before[at]) { guest[at] = (uint8_t)(before[at] + 1); want[at] = guest[at]; }
        }
        size_t stored = vk_ext_copy_changed(guest, now, before, n);
        CHECK(stored == changed && !memcmp(guest, want, n), "copy_changed round %d: %zu stored, %zu changed, guest %s", k, stored, changed, memcmp(guest, want, n) ? "differs" : "right");
        free(before); free(now); free(guest); free(want);
    }
    item_end("T7.6", "vk_extent.h: level ends = the deswizzler's footprints (inside the host size; the old layer end ran past it), texel spans, the boot7 IDLE landing inside L.size, copy back of changed bytes only");
}
static void t7(void) {
    item_begin();
    static const struct { int fmt, flags; uint32_t w, h, levels; int pkg; uint32_t want; } c[] = {
        {0x01, 0x28, 16384, 16384, 6, 0, 0x10405},   /* R8 16384^2: 32 GOBs for 16 */
        {0x01, 0x28, 512, 512, 1, 0, 0x10405},
        {0x25, 0x28, 512, 512, 10, 0, 0},            /* RGBA8: 16 = 16 */
        {0x12, 0x28, 8192, 8192, 5, 0, 0},           /* RG16 */
        {0x2A, 0x28, 1024, 1024, 1, 0, 0x10403},     /* RGBA16F: 8 GOBs for 16 */
        {0x42, 0x28, 1024, 1024, 11, 0, 0x10403},    /* BC1: 8 for 16 */
        {0x8E, 0x28, 8192, 8192, 12, 0, 0x10403},    /* ASTC 8x8 */
        {0x42, 0x28, 1024, 1024, 11, 4, 0},          /* packaged: its own */
        {0x42, 0x08, 1024, 1024, 11, 0, 0},          /* not sparse */
        {0x2A, 0x28, 64, 64, 1, 0, 0},               /* smaller than a tile: no rule */
    };
    for (unsigned i = 0; i < sizeof c / sizeof *c; i++) {
        nvn_texdesc d = desc(1, c[i].fmt, c[i].flags, c[i].w, c[i].h, 1, c[i].levels); d.pkg_block_h = c[i].pkg;
        uint32_t b = nvn_tex_sparse_block(&d);
        CHECK(b == c[i].want, "fmt %#x %ux%u flags %#x pkg %d: %#x, want %#x", c[i].fmt, c[i].w, c[i].h, c[i].flags, c[i].pkg, b, c[i].want);
    }
    item_end("T7.7", "nvn_tex_sparse_block: 1-byte 32 GOBs and 8 / 16-byte 8 GOBs where the automatic choice is 16; 0 for 4-byte, packaged, not sparse, small");
}

/* T7.5: a child probes one byte of the reservation */
static void probe_read(void *a) { volatile uint8_t *p = a; if (p[0x1000] != 0) _exit(3); }
static void probe_write(void *a) { volatile uint8_t *p = a; p[0x2000] = 1; }
static int t5(const char *mode) {
    item_begin();
    const char *env = getenv("TOTK_OHOS_SPARSE_RESERVE");
    if (strcmp(mode, env ? env : "none")) CHECK(0, "run with TOTK_OHOS_SPARSE_RESERVE=%s, got %s", mode, env ? env : "(unset)");
    pool_t *v = calloc(1, sizeof *v);   /* NVN object memory: the pool's storage size and flags as the game sets them */
    v->magic = POOL_MAGIC; v->flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED | NVN_MEMORY_POOL_FLAGS_COMPRESSIBLE;
    v->size = 0x100000;
    CHECK(totk_vpool_init(v) == 1 && v->host && v->mem == v->host, "totk_vpool_init");
    uint8_t *host = v->host;
    CHECK(nvn_sparse_mode(v) == NVN_SP_MODE_UNDECIDED, "a small virtual pool starts UNDECIDED (mode %d)", (int)nvn_sparse_mode(v));
    CHECK(in_child(probe_read, host) == 0 && in_child(probe_write, host) == 0, "the shared reservation of an UNDECIDED pool is read-write");
    CHECK(totk_vpool_make_sparse(v, "T7.5") == NVN_SP_MODE_SPARSE && v->host == host, "made SPARSE in place");
    int r = in_child(probe_read, host), w = in_child(probe_write, host);
    if (!strcmp(mode, "none")) CHECK((r == SIGSEGV || r == SIGBUS) && (w == SIGSEGV || w == SIGBUS), "none: read %d write %d, want both to fault", r, w);
    else if (!strcmp(mode, "zero")) CHECK(r == 0 && (w == SIGSEGV || w == SIGBUS), "zero: read %d (want 0: zeros) write %d (want a fault)", r, w);
    else CHECK(r == 0 && w == 0, "shared: read %d write %d, want both to work", r, w);
    CHECK(nvn_sparse_describe((uintptr_t)host + 0x1000, NULL, 0) == 1, "nvn_sparse_describe does not know the reservation (N7)");
    CHECK(totk_vpool_fini(v) == 1, "totk_vpool_fini");
    free(v);
    char id[32], what[160];
    snprintf(id, sizeof id, "T7.5.%s", mode);
    snprintf(what, sizeof what, "TOTK_OHOS_SPARSE_RESERVE=%s: a CPU_NO_ACCESS SPARSE pool's reservation %s", mode,
             !strcmp(mode, "none") ? "faults on a read and a write (PROT_NONE)" : !strcmp(mode, "zero") ? "reads zeros, faults on a write" : "reads and writes (shared)");
    item_end(id, what);
    return finish();
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "reserve")) return t5(argv[2]);
    t1(argc > 1 ? atoi(argv[1]) : 40000);
    t2();
    t3();
    t4();
    t6(argc > 1 ? atoi(argv[1]) / 4 : 10000);
    t7();
    return finish();
}
