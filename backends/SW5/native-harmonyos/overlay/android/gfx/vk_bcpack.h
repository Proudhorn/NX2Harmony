/* Samurai Warriors 5 only: vk_res.c includes this inside #if defined(TOTK_GAME_SW5) (other games never see it).
   The offline BC pack (TOTK_SW5_BCPACK). The phone has no BC; vk_res.c converts every BC slice it stages (upload_inner,
   vk_bc_copy_stage): colour BC to ETC2 (bc_to_etc), BC4 / BC5 to R8 / RG8 and BC6H to RGBA16F (nvn_bc_decode), BC6H_UFLOAT
   to E5B9G9R9 (bc6_to_e5). The pack holds those bytes, converted on the PC ahead of time, found by content.

   Unit: one slice = one level of one layer (2D, array, cube face) or one depth slice of one level (3D), or one slice of a
   buffer-to-texture copy region (w x h = the region). Its source: ceil(h / 4) block rows of ceil(w / 4) * bpb bytes
   (bpb 8 for BC1 / BC4, 16 otherwise), at some pitch.

   Key: (NVN format with sRGB folded to its UNORM twin, w, h in texels, hash of the slice's packed block rows). Bytes of the
   source pitch beyond each row's ceil(w / 4) * bpb are not hashed, so a slice hashes the same deswizzled from a
   block-linear texture and read from a pitched staging buffer.
   Hash ("xxh64-tree-64k"): the packed rows as one stream, cut into 64 KiB leaves (the last one shorter); each leaf's
   XXH64 (seed 0); the root = XXH64 (seed 0) of the leaves' digests, each as 8 little-endian bytes. Leaves can be hashed
   apart (bcpk_read does, on the upload helpers); a one-leaf slice is XXH64(XXH64(rows)).
   Not in the key: how a slice is converted. Colour BC -> ETC2 or RGBA8 and BC6H_UFLOAT -> E5 or RGBA16F are device /
   environment choices (vk_fmt.c: TOTK_OHOS_BC_ETC, TOTK_OHOS_BC6_E5): one pack is built for one choice, recorded in its
   header (config) and checked against this device at load; each entry repeats its output kind, checked at every hit. The
   ETC2 encoder and quality are in the header for the record only (any valid ETC2 block is right for the image).
   sRGB is in neither: the converted bytes are the same, only the Vulkan format differs (vk_fmt.c bc_unpacked).

   File, little-endian: bcpk_header (64 bytes) | index: count x bcpk_entry (32 bytes), sorted by (hash, w, h, fmt), keys
   unique | payloads, each 16-byte aligned: exactly the staging bytes of the slice (ETC2: ceil(h/4) rows of ceil(w/4) * 8
   or 16 bytes; decoded: h rows of w * bpp bytes, bpp 1 R8, 2 RG8, 4 RGBA8 / E5, 8 RGBA16F with alpha 0x3c00).
   Where: <working folder>/bcpack/sw5.bcpack, the working folder taken (getcwd) at the first BC slice: files/android, where
   totk_napi.c chdir'ed before it started the game; that bcpack/ folder is made then, so hdc can send into it.
   TOTK_SW5_BCPACK_PATH: another file. Every path below may be given relative: to that working folder, taken once, so a
   later chdir moves none of them.
   Reading: the file stays open for the process's life, nothing of it mapped. At the first BC slice the header and the
   index (count x 32 bytes, ~1.3 MiB) are read into memory and checked; a hit's payload is read with pread straight into
   the staging (any thread at once: pread has no shared file offset). The pages it reads stay in the page cache, which
   the system reclaims, and never in the app's resident set: the reader mapped the whole file before (sw5-a11), and the
   pages of every hit under 1 MiB plus their fault-around neighbours stayed mapped, counted as the app's RssFile against
   its resident-set kill line (nvn_vk.c's totk-seed-drop thread drops only seed.vkpack's mappings). A read that fails
   or comes short (the file changed under it) is a miss: converted live, or filled in strict; logged once, counted in
   the report, not listed. So the file is replaced only with the app stopped (native-harmonyos/sw5/bcpack_push.ps1
   refuses while the app runs).
   No posix_fadvise, by measurement (2026-12-06, prepared/sw5/bcpack/runtime-int/mem: a file with this pack's layout on
   ext4 in Docker, the manifest's rows replayed in texture order, medians of 3 runs): a boot-to-battle-sized session
   (8,018 slices, 658 MiB) read cold in 1.16 s (sw5-a11's mapping: 1.19 s, and +416 MiB RssFile kept);
   POSIX_FADV_RANDOM 1.38 s (no readahead into a texture's next mips); POSIX_FADV_DONTNEED after each hit of 1 MiB or
   more 1.09 s, but 0.38 s instead of 0.12 s when the same textures load again. Both only trim the page cache, which is
   no part of the resident set.

   TOTK_SW5_BCPACK (read once, at the first BC slice):
     1 (default)  the pack; a miss is converted live as before and listed once. No (usable) pack: one log line, and every
                  slice is converted live as before with no hashing at all, unless TOTK_SW5_BCPACK_MISS or
                  TOTK_SW5_BCPACK_MISS_BLOCKS=1 asks for the list (then every slice is a miss: a run without a pack lists
                  what one needs).
     0            no pack, no lookups, the code path of before.
     strict       no live conversion at all: a miss (or a slice the pack cannot key) is filled, magenta for colour and
                  BC6H, zero for BC4 / BC5, counted and listed. Without a pack every BC slice is filled (on purpose).
     strict0      as strict, filled with zero.
     verify       a hit is converted live too and compared (decoded kinds must be equal; ETC2 may differ when the pack used
                  another encoder or quality), counted in the report line.
   Misses: once per key, a line in <working folder>/bcpack-miss.tsv (TOTK_SW5_BCPACK_MISS: another file); with
   TOTK_SW5_BCPACK_MISS_BLOCKS=1 also the slice's packed source rows in <working folder>/bcpack-miss/<fmt>-<w>x<h>-<hash>.bc
   (TOTK_SW5_BCPACK_MISS_DIR: another folder), at most TOTK_SW5_BCPACK_MISS_MB in all (default 1024), for a top-up on the
   PC that needs no RomFS lookup. Both stay on the phone and the PC. They are written by a thread of their own
   (bcpack-miss, nice 19): the walker only copies a missed slice's rows into a queue of at most 64 MiB, and waits only
   when that is full. A key is marked listed, and its rows take their share of the budget, only once its record and its
   copy are allocated: when an allocation fails nothing is kept, so a later miss of that key tries again. The tsv is
   appended to across runs; the header is written once, into an empty file.
   TOTK_SW5_BCPACK_READ_MT=0: a copy's staging rows are read by the calling thread alone (default: a slice of 1 MiB or more
   is read and hashed on the upload helpers too, TOTK_VK_UPLOAD_THREADS).
   Report: vk_upload_report, every 300 presents, one "BC pack:" line while lookups ran (bcpack_report). */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------- the key hash ---------- */
#define BCPK_P1 0x9E3779B185EBCA87ull
#define BCPK_P2 0xC2B2AE3D27D4EB4Full
#define BCPK_P3 0x165667B19E3779F9ull
#define BCPK_P4 0x85EBCA77C2B2AE63ull
#define BCPK_P5 0x27D4EB2F165667C5ull
#define BCPK_LEAF ((size_t)64 << 10)
typedef struct { uint64_t v[4], total; uint8_t mem[32]; uint32_t n; } bcpk_xxh;   /* streaming XXH64, seed 0 */
static inline uint64_t bcpk_rotl(uint64_t x, int r) { return x << r | x >> (64 - r); }
static inline uint64_t bcpk_rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }   /* little-endian host */
static inline uint32_t bcpk_rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t bcpk_round(uint64_t acc, uint64_t in) { acc += in * BCPK_P2; acc = bcpk_rotl(acc, 31); return acc * BCPK_P1; }
static inline uint64_t bcpk_merge(uint64_t acc, uint64_t v) { acc ^= bcpk_round(0, v); return acc * BCPK_P1 + BCPK_P4; }
static inline void bcpk_xxh_init(bcpk_xxh *s) {
    s->v[0] = BCPK_P1 + BCPK_P2; s->v[1] = BCPK_P2; s->v[2] = 0; s->v[3] = 0 - BCPK_P1; s->total = 0; s->n = 0;
}
static inline void bcpk_stripe(uint64_t v[4], const uint8_t *p) {
    v[0] = bcpk_round(v[0], bcpk_rd64(p)); v[1] = bcpk_round(v[1], bcpk_rd64(p + 8));
    v[2] = bcpk_round(v[2], bcpk_rd64(p + 16)); v[3] = bcpk_round(v[3], bcpk_rd64(p + 24));
}
static void bcpk_xxh_update(bcpk_xxh *s, const uint8_t *p, size_t len) {
    s->total += len;
    if (s->n + len < 32) { memcpy(s->mem + s->n, p, len); s->n += (uint32_t)len; return; }
    if (s->n) { size_t k = 32 - s->n; memcpy(s->mem + s->n, p, k); p += k; len -= k; bcpk_stripe(s->v, s->mem); s->n = 0; }
    for (; len >= 32; p += 32, len -= 32) bcpk_stripe(s->v, p);
    if (len) { memcpy(s->mem, p, len); s->n = (uint32_t)len; }
}
static uint64_t bcpk_xxh_digest(const bcpk_xxh *s) {
    uint64_t h;
    if (s->total >= 32) {
        h = bcpk_rotl(s->v[0], 1) + bcpk_rotl(s->v[1], 7) + bcpk_rotl(s->v[2], 12) + bcpk_rotl(s->v[3], 18);
        for (int i = 0; i < 4; i++) h = bcpk_merge(h, s->v[i]);
    } else h = BCPK_P5;
    h += s->total;
    const uint8_t *p = s->mem; uint32_t n = s->n;
    for (; n >= 8; p += 8, n -= 8) { h ^= bcpk_round(0, bcpk_rd64(p)); h = bcpk_rotl(h, 27) * BCPK_P1 + BCPK_P4; }
    if (n >= 4) { h ^= (uint64_t)bcpk_rd32(p) * BCPK_P1; h = bcpk_rotl(h, 23) * BCPK_P2 + BCPK_P3; p += 4; n -= 4; }
    for (; n; p++, n--) { h ^= *p * BCPK_P5; h = bcpk_rotl(h, 11) * BCPK_P1; }
    h ^= h >> 33; h *= BCPK_P2; h ^= h >> 29; h *= BCPK_P3; h ^= h >> 32;
    return h;
}
static uint64_t bcpk_xxh64(const void *p, size_t n) { bcpk_xxh s; bcpk_xxh_init(&s); bcpk_xxh_update(&s, p, n); return bcpk_xxh_digest(&s); }
/* rows x row_bytes at src, pitch apart: the key hash (xxh64-tree-64k). For cached memory (upload_inner's deswizzled copy);
   a copy's staging rows go through bcpk_read instead, which reads the uncached pool once. */
static uint64_t bcpk_slice_hash(const uint8_t *src, size_t pitch, size_t row_bytes, size_t rows) {
    bcpk_xxh root, leaf; bcpk_xxh_init(&root); bcpk_xxh_init(&leaf); size_t in_leaf = 0;
    for (size_t r = 0; r < rows; r++) {
        const uint8_t *p = src + r * pitch; size_t left = row_bytes;
        while (left) {
            size_t k = left < BCPK_LEAF - in_leaf ? left : BCPK_LEAF - in_leaf;
            bcpk_xxh_update(&leaf, p, k); p += k; left -= k; in_leaf += k;
            if (in_leaf == BCPK_LEAF) { uint64_t d = bcpk_xxh_digest(&leaf); bcpk_xxh_update(&root, (const uint8_t *)&d, 8); bcpk_xxh_init(&leaf); in_leaf = 0; }
        }
    }
    if (in_leaf) { uint64_t d = bcpk_xxh_digest(&leaf); bcpk_xxh_update(&root, (const uint8_t *)&d, 8); }
    return bcpk_xxh_digest(&root);
}

/* ---------- formats and output kinds ---------- */
enum { BCPK_ETC_RGB8 = 0, BCPK_ETC_RGBA8 = 1, BCPK_R8 = 2, BCPK_RG8 = 3, BCPK_RGBA8 = 4, BCPK_RGBA16F = 5, BCPK_E5 = 6 };
static inline int bcpk_canon(int f) { return (f >= 0x45 && f <= 0x48) ? f - 4 : f == 0x4e ? 0x4d : f; }   /* sRGB -> UNORM twin */
static inline int bcpk_bpb(int f) { f = bcpk_canon(f); return f == 0x41 || f == 0x42 || f == 0x49 || f == 0x4a ? 8 : 16; }
/* the kind the live path makes: etc = vk_fmt_bc_etc(fmt) (0 RGB8, 1 RGBA8, -1 none), e5 = the image is E5B9G9R9 */
static inline int bcpk_kind(int f, int etc, int e5) {
    if (etc >= 0) return etc ? BCPK_ETC_RGBA8 : BCPK_ETC_RGB8;
    if (e5) return BCPK_E5;
    f = bcpk_canon(f);
    return f == 0x49 || f == 0x4a ? BCPK_R8 : f == 0x4b || f == 0x4c ? BCPK_RG8 : f == 0x4f || f == 0x50 ? BCPK_RGBA16F : BCPK_RGBA8;
}
static inline size_t bcpk_out_bytes(int kind, uint32_t w, uint32_t h) {
    size_t blocks = (size_t)((w + 3) / 4) * ((h + 3) / 4), px = (size_t)w * h;
    switch (kind) {
        case BCPK_ETC_RGB8: return blocks * 8; case BCPK_ETC_RGBA8: return blocks * 16;
        case BCPK_R8: return px; case BCPK_RG8: return px * 2; case BCPK_RGBA8: case BCPK_E5: return px * 4; case BCPK_RGBA16F: return px * 8;
    }
    return 0;
}
/* a slice the pack can key: its size fits the entry's 16-bit fields and the caller's output is the kind's size */
static inline int bcpk_keyable(int kind, uint32_t w, uint32_t h, size_t out_bytes) {
    return w && h && w <= 0xffff && h <= 0xffff && out_bytes == bcpk_out_bytes(kind, w, h);
}

/* ---------- the file ---------- */
#define BCPK_MAGIC "SW5BCPK1"
#define BCPK_VERSION 1u
#define BCPK_CFG_ETC 0x1u          /* colour BC (0x41-0x48, 0x4d, 0x4e) -> ETC2 RGB8 / RGBA8; clear: RGBA8 decoded */
#define BCPK_CFG_E5 0x2u           /* BC6H_UFLOAT (0x50) -> E5B9G9R9; clear: RGBA16F */
#define BCPK_CFG_QUALITY(c) (((c) >> 8) & 0xffu)    /* the ETC2 quality it was encoded at (record only) */
#define BCPK_CFG_HASH(c) (((c) >> 16) & 0xffu)      /* 1: xxh64-tree-64k */
typedef struct { char magic[8]; uint32_t version, config; uint64_t count, index_off, data_off, file_size, index_xxh; uint32_t tool, pad; } bcpk_header;
typedef struct { uint64_t hash; uint16_t w, h; uint8_t fmt, kind; uint16_t flags; uint64_t off; uint32_t size, raw; } bcpk_entry;   /* flags 0: stored as is (size == raw) */
_Static_assert(sizeof(bcpk_header) == 64, "bcpk_header");
_Static_assert(sizeof(bcpk_entry) == 32, "bcpk_entry");
static inline int bcpk_cmp(uint64_t h, uint32_t w, uint32_t hh, uint32_t f, const bcpk_entry *e) {
    if (h != e->hash) return h < e->hash ? -1 : 1;
    if (w != e->w) return w < e->w ? -1 : 1;
    if (hh != e->h) return hh < e->h ? -1 : 1;
    if (f != e->fmt) return f < e->fmt ? -1 : 1;
    return 0;
}

/* ---------- mode, the pack, the paths ---------- */
enum { BCPK_OFF = 0, BCPK_ON = 1, BCPK_STRICT = 2, BCPK_STRICT0 = 3, BCPK_VERIFY = 4 };
static _Atomic int g_bcpk_mode = -1, g_bcpk_mode_unknown;
static int bcpk_mode(void) {   /* TOTK_SW5_BCPACK, read once (any thread; the same answer every time) */
    int m = atomic_load_explicit(&g_bcpk_mode, memory_order_relaxed);
    if (m >= 0) return m;
    const char *e = getenv("TOTK_SW5_BCPACK");
    m = !e || !*e || !strcmp(e, "1") ? BCPK_ON : !strcmp(e, "0") ? BCPK_OFF : !strcmp(e, "strict") ? BCPK_STRICT :
        !strcmp(e, "strict0") ? BCPK_STRICT0 : !strcmp(e, "verify") ? BCPK_VERIFY : -2;
    if (m == -2) { atomic_store_explicit(&g_bcpk_mode_unknown, 1, memory_order_relaxed); m = BCPK_ON; }
    atomic_store_explicit(&g_bcpk_mode, m, memory_order_relaxed);
    return m;
}
static const char *bcpk_mode_name(int m) { return m == BCPK_OFF ? "0" : m == BCPK_STRICT ? "strict" : m == BCPK_STRICT0 ? "strict0" : m == BCPK_VERIFY ? "verify" : "1"; }
extern int vk_fmt_bc_etc(int f);   /* vk_fmt.c */
extern int vk_fmt_bc6_e5(int f);
void upload_pool_run(unsigned n, void (*fn)(unsigned index, void *ctx), void *ctx);   /* vk_upload_pool.h */
int upload_pool_helpers(void);
/* Written once by bcpk_load (pthread_once), read-only after: every reader passes the once first. */
static struct {
    int fd;                /* the pack, open for the process's life (-1: none) */
    size_t size; const bcpk_entry *ix; uint64_t n; uint32_t *bucket, config, tool;
    int use;               /* lookups run (bcpk_use) */
    int blocks, read_mt;   /* TOTK_SW5_BCPACK_MISS_BLOCKS=1; TOTK_SW5_BCPACK_READ_MT */
    uint64_t cap;          /* TOTK_SW5_BCPACK_MISS_MB in bytes */
    char path[1024], tsv[1024], blkdir[1024];
} g_bcpk = {.fd = -1};
static pthread_once_t g_bcpk_once = PTHREAD_ONCE_INIT;
static _Atomic uint64_t g_bcpk_look, g_bcpk_hit, g_bcpk_hit_bytes, g_bcpk_copy_ns, g_bcpk_miss, g_bcpk_newkeys, g_bcpk_fill, g_bcpk_live,
                        g_bcpk_verified, g_bcpk_bad_etc, g_bcpk_bad_dec, g_bcpk_rd_ns, g_bcpk_rd_bytes, g_bcpk_hash_ns, g_bcpk_hash_bytes,
                        g_bcpk_blk_cap, g_bcpk_blk_fail, g_bcpk_pack_rd_fail, g_bcpk_note_fail;
/* n bytes at off of the file into dst, through short reads and EINTR; 0, or -1 with errno (EIO: the file ended early).
   pread moves no file offset, so the walker and the upload helpers read at once. */
static int bcpk_pread(int fd, void *dst, size_t n, uint64_t off) {
    uint8_t *p = dst;
    while (n) {
        ssize_t r = pread(fd, p, n, (off_t)off);
        if (r > 0) { p += r; n -= (size_t)r; off += (uint64_t)r; continue; }
        if (r < 0 && errno == EINTR) continue;
        if (!r) errno = EIO;
        return -1;
    }
    return 0;
}
/* The pack at the path, opened and checked: the header and the index read into memory, the descriptor kept for the
   payloads. NULL, or why it was refused (nothing is left open or allocated). */
static const char *bcpk_open(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC); struct stat st;
    if (fd < 0) return strerror(errno);
    bcpk_header H; memset(&H, 0, sizeof H);
    bcpk_entry *ix = NULL; uint32_t *bucket = NULL; size_t size = 0, ixb = 0;
    const char *why = NULL;
    uint32_t want = (vk_fmt_bc_etc(0x44) >= 0 ? BCPK_CFG_ETC : 0) | (vk_fmt_bc6_e5(0x50) ? BCPK_CFG_E5 : 0);
    if (fstat(fd, &st) || (uint64_t)st.st_size < sizeof H) why = "too short";
    else size = (size_t)st.st_size;
    if (!why && bcpk_pread(fd, &H, sizeof H, 0)) why = "its header could not be read";
    else if (!why && (memcmp(H.magic, BCPK_MAGIC, 8) || H.version != BCPK_VERSION)) why = "not an SW5 BC pack of version 1";
    else if (!why && (H.file_size != size || H.index_off != sizeof H || H.count >= 0xffffffffu || H.count > (size - sizeof H) / sizeof(bcpk_entry) ||
                      H.data_off < H.index_off + H.count * sizeof(bcpk_entry) || H.data_off > size))
        why = "truncated or inconsistent (sent while the app ran?)";
    else if (!why && BCPK_CFG_HASH(H.config) != 1) why = "another key hash";
    else if (!why && (H.config & (BCPK_CFG_ETC | BCPK_CFG_E5)) != want) why = "built for another conversion (TOTK_OHOS_BC_ETC / TOTK_OHOS_BC6_E5 / this GPU's formats)";
    if (!why) {   /* the index into memory: a copy of its own, checked here, read by every lookup after */
        ixb = (size_t)H.count * sizeof(bcpk_entry);
        if (!(ix = malloc(ixb ? ixb : 1))) why = "no memory for its index";
        else if (bcpk_pread(fd, ix, ixb, H.index_off)) why = "its index could not be read";
        else if (bcpk_xxh64(ix, ixb) != H.index_xxh) why = "index checksum";
    }
    for (uint64_t i = 0; !why && i < H.count; i++) {
        const bcpk_entry *e = ix + i;
        if (e->flags || e->size != e->raw || !e->raw || e->off < H.data_off || e->off > size || e->raw > size - e->off || e->raw != bcpk_out_bytes(e->kind, e->w, e->h)) why = "a bad entry";
        else if (i && bcpk_cmp(e->hash, e->w, e->h, e->fmt, e - 1) <= 0) why = "index not sorted / duplicate keys";
    }
    if (!why && !(bucket = malloc(65537 * sizeof *bucket))) why = "no memory for its bucket table";
    if (why) { free(ix); close(fd); return why; }
    for (uint64_t i = 0, k = 0; k <= 65536; k++) { while (i < H.count && (ix[i].hash >> 48) < k) i++; bucket[k] = (uint32_t)i; }
    g_bcpk.fd = fd; g_bcpk.size = size; g_bcpk.ix = ix; g_bcpk.n = H.count; g_bcpk.bucket = bucket; g_bcpk.config = H.config; g_bcpk.tool = H.tool;
    return NULL;
}
static void bcpk_abs(char *dst, size_t n, const char *cwd, const char *p) {   /* p when absolute, else under cwd */
    if (p[0] == '/') snprintf(dst, n, "%s", p); else snprintf(dst, n, "%s/%s", cwd, p);
}
static void bcpk_load(void) {
    int mode = bcpk_mode();
    char cwd[900];
    if (!getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
    const char *e = getenv("TOTK_SW5_BCPACK_PATH");
    if (e && *e) bcpk_abs(g_bcpk.path, sizeof g_bcpk.path, cwd, e);
    else { snprintf(g_bcpk.path, sizeof g_bcpk.path, "%s/bcpack", cwd); mkdir(g_bcpk.path, 0770); snprintf(g_bcpk.path, sizeof g_bcpk.path, "%s/bcpack/sw5.bcpack", cwd); }
    const char *miss = getenv("TOTK_SW5_BCPACK_MISS");
    bcpk_abs(g_bcpk.tsv, sizeof g_bcpk.tsv, cwd, miss && *miss ? miss : "bcpack-miss.tsv");
    e = getenv("TOTK_SW5_BCPACK_MISS_DIR");
    bcpk_abs(g_bcpk.blkdir, sizeof g_bcpk.blkdir, cwd, e && *e ? e : "bcpack-miss");
    e = getenv("TOTK_SW5_BCPACK_MISS_BLOCKS"); g_bcpk.blocks = e && *e == '1';
    e = getenv("TOTK_SW5_BCPACK_MISS_MB"); long mb = e && *e ? atol(e) : 1024; g_bcpk.cap = mb > 0 ? (uint64_t)mb << 20 : 0;
    e = getenv("TOTK_SW5_BCPACK_READ_MT"); g_bcpk.read_mt = !(e && !strcmp(e, "0"));
    const char *why = mode == BCPK_OFF ? NULL : bcpk_open(g_bcpk.path);
    int listed = (miss && *miss) || g_bcpk.blocks, have = mode != BCPK_OFF && !why;
    g_bcpk.use = have || (mode != BCPK_OFF && (mode == BCPK_STRICT || mode == BCPK_STRICT0 || listed));
    char blk[1200] = "";
    if (g_bcpk.use && g_bcpk.blocks) snprintf(blk, sizeof blk, ", their blocks to %s (up to %llu MiB)", g_bcpk.blkdir, (unsigned long long)(g_bcpk.cap >> 20));
    const char *unk = atomic_load_explicit(&g_bcpk_mode_unknown, memory_order_relaxed) ? " (TOTK_SW5_BCPACK is not 0 / 1 / strict / strict0 / verify: 1)" : "";
    if (mode == BCPK_OFF) LOGV("[bcpack] TOTK_SW5_BCPACK=0: no pack, every BC slice converted live as before");
    else if (have)
        LOGV("[bcpack] %s: %llu slices, %.1f MiB (ETC2 %d, E5 %d, ETC2 quality %u, tool %u); TOTK_SW5_BCPACK=%s%s; misses listed in %s%s",
             g_bcpk.path, (unsigned long long)g_bcpk.n, g_bcpk.size / 1048576.0, !!(g_bcpk.config & BCPK_CFG_ETC), !!(g_bcpk.config & BCPK_CFG_E5),
             BCPK_CFG_QUALITY(g_bcpk.config), g_bcpk.tool, bcpk_mode_name(mode), unk, g_bcpk.tsv, blk);
    else if (!g_bcpk.use) LOGV("[bcpack] %s: %s; every BC slice converted live as before (TOTK_SW5_BCPACK=%s%s)", g_bcpk.path, why, bcpk_mode_name(mode), unk);
    else LOGV("【红】[bcpack] %s: %s; TOTK_SW5_BCPACK=%s%s: %s every BC slice listed in %s%s", g_bcpk.path, why, bcpk_mode_name(mode), unk,
              mode == BCPK_STRICT || mode == BCPK_STRICT0 ? "every BC slice is filled, not converted;" : "converted live,", g_bcpk.tsv, blk);
}
/* Whether BC slices go through the pack (lookups): the first call loads it. 0: convert live exactly as before. */
static int bcpk_use(void) {
    if (bcpk_mode() == BCPK_OFF) return 0;
    pthread_once(&g_bcpk_once, bcpk_load);
    return g_bcpk.use;
}
static const bcpk_entry *bcpk_find(uint64_t h, uint32_t w, uint32_t hh, uint32_t f) {
    if (!g_bcpk.n) return NULL;
    uint32_t lo = g_bcpk.bucket[h >> 48], hi = g_bcpk.bucket[(h >> 48) + 1];
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2; int c = bcpk_cmp(h, w, hh, f, g_bcpk.ix + mid);
        if (!c) return g_bcpk.ix + mid;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

/* ---------- reading a copy's staging rows: once, uncached -> cached, leaf hashes on the way ---------- */
#ifndef BCPK_PAR_MIN
#define BCPK_PAR_MIN ((size_t)1 << 20)    /* a slice this big is read on the upload helpers too */
#endif
#ifndef BCPK_PAR_BAND
#define BCPK_PAR_BAND ((size_t)256 << 10) /* at least this much a band (a whole number of leaves) */
#endif
typedef struct { const uint8_t *src; size_t pitch, row_bytes, total, per; uint8_t *dst; uint64_t *leaf; } bcpk_rd_job;
static void bcpk_rd_band(unsigned i, void *ctx) {   /* bytes [i * per, +per) of the packed stream: copied, then their leaves hashed */
    const bcpk_rd_job *j = ctx;
    size_t a = (size_t)i * j->per, b = j->total - a < j->per ? j->total : a + j->per;
    for (size_t p = a; p < b;) {
        size_t r = p / j->row_bytes, c = p - r * j->row_bytes, k = j->row_bytes - c < b - p ? j->row_bytes - c : b - p;
        memcpy(j->dst + p, j->src + r * j->pitch + c, k); p += k;
    }
    for (size_t p = a; p < b; p += BCPK_LEAF) j->leaf[p / BCPK_LEAF] = bcpk_xxh64(j->dst + p, b - p < BCPK_LEAF ? b - p : BCPK_LEAF);
}
static size_t bcpk_leaves(size_t bytes) { return (bytes + BCPK_LEAF - 1) / BCPK_LEAF; }
/* rows x row_bytes at src (pitch apart, pitch >= row_bytes; an uncached staging pool) into dst packed (rows * row_bytes
   bytes, cached), each source byte read once; leaf: bcpk_leaves(rows * row_bytes) digests. The key hash. */
static uint64_t bcpk_read(const uint8_t *src, size_t pitch, size_t row_bytes, size_t rows, uint8_t *dst, uint64_t *leaf) {
    uint64_t t0 = host_now_ns();
    bcpk_rd_job j = {src, pitch, row_bytes, row_bytes * rows, 0, dst, leaf};
    unsigned n = 1, helpers = g_bcpk.read_mt && j.total >= BCPK_PAR_MIN ? (unsigned)upload_pool_helpers() : 0;
    if (helpers) {
        size_t per = (j.total / (4 * (helpers + 1)) + BCPK_LEAF - 1) / BCPK_LEAF * BCPK_LEAF;
        j.per = per < BCPK_PAR_BAND ? (BCPK_PAR_BAND + BCPK_LEAF - 1) / BCPK_LEAF * BCPK_LEAF : per;
        n = (unsigned)((j.total + j.per - 1) / j.per);
    }
    if (n < 2) { j.per = j.total; bcpk_rd_band(0, &j); }
    else upload_pool_run(n, bcpk_rd_band, &j);
    uint64_t hs = bcpk_xxh64(leaf, bcpk_leaves(j.total) * 8);   /* the digests as little-endian u64 (a little-endian host) */
    atomic_fetch_add_explicit(&g_bcpk_rd_ns, host_now_ns() - t0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_bcpk_rd_bytes, j.total, memory_order_relaxed);
    return hs;
}

/* ---------- misses: the list, written by a thread of its own ---------- */
typedef struct { const char *path; uint64_t serial, guest; int level; unsigned slice; uint32_t tw, th, td, levels; } bcpk_why;
/* path "up" upload_inner, "cp" copy_b2t (level: -1 when the region's size is no level's); tw th td levels: the texture */
typedef struct bcpk_rec { struct bcpk_rec *next; uint64_t h; uint32_t w, hh; int f, kind, blk; bcpk_why why; size_t src_bytes; uint8_t *blocks; } bcpk_rec;
#ifndef BCPK_QUEUE_CAP
#define BCPK_QUEUE_CAP ((size_t)64 << 20)   /* block bytes waiting for the writer; the thread that met a miss waits above it */
#endif
static nvn_hmap g_bcpk_missed = {.klen = 16};
static pthread_mutex_t g_bcpk_mu = PTHREAD_MUTEX_INITIALIZER;   /* the miss set, the block budget */
static uint64_t g_bcpk_dumped;
static struct { pthread_mutex_t mu; pthread_cond_t more, room; bcpk_rec *head, *tail; size_t queued; int busy; } g_bcpk_q =
    {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL, 0, 0};
static pthread_mutex_t g_bcpk_io_mu = PTHREAD_MUTEX_INITIALIZER;   /* the tsv and the block folder */
static FILE *g_bcpk_tsv; static int g_bcpk_tsv_failed, g_bcpk_dir_made;
static pthread_once_t g_bcpk_writer_once = PTHREAD_ONCE_INIT;
static int g_bcpk_writer_ok;
static void bcpk_write_rec(bcpk_rec *r) {   /* its block file (if asked), then its tsv line saying how that went */
    pthread_mutex_lock(&g_bcpk_io_mu);
    if (r->blocks) {
        char name[1400];
        if (!g_bcpk_dir_made) { mkdir(g_bcpk.blkdir, 0770); g_bcpk_dir_made = 1; }
        snprintf(name, sizeof name, "%s/%02x-%ux%u-%016llx.bc", g_bcpk.blkdir, (unsigned)r->f, r->w, r->hh, (unsigned long long)r->h);
        FILE *o = fopen(name, "wb");
        int ok = o && fwrite(r->blocks, 1, r->src_bytes, o) == r->src_bytes;
        if (o && fclose(o)) ok = 0;
        if (!ok) { r->blk = -2; atomic_fetch_add_explicit(&g_bcpk_blk_fail, 1, memory_order_relaxed); remove(name); }
    }
    if (!g_bcpk_tsv && !g_bcpk_tsv_failed) {
        if ((g_bcpk_tsv = fopen(g_bcpk.tsv, "a"))) {   /* the header once, into an empty file (musl's ftell after "a" is 0 until a write) */
            if (!fseek(g_bcpk_tsv, 0, SEEK_END) && ftell(g_bcpk_tsv) == 0)
                fputs("hash\tfmt\tw\th\tkind\tpath\tserial\tguest\tlevel\tslice\tsrc_bytes\ttex_w\ttex_h\ttex_d\ttex_levels\tblocks\n", g_bcpk_tsv);
        } else { g_bcpk_tsv_failed = 1; RED(2, "[bcpack] cannot write %s: %s", g_bcpk.tsv, strerror(errno)); }
    }
    if (g_bcpk_tsv) {
        const bcpk_why *y = &r->why;
        fprintf(g_bcpk_tsv, "%016llx\t%#x\t%u\t%u\t%d\t%s\t%llu\t%#llx\t%d\t%u\t%zu\t%u\t%u\t%u\t%u\t%d\n", (unsigned long long)r->h, (unsigned)r->f, r->w, r->hh,
                r->kind, y->path ? y->path : "?", (unsigned long long)y->serial, (unsigned long long)y->guest, y->level, y->slice, r->src_bytes,
                y->tw, y->th, y->td, y->levels, r->blk);
        fflush(g_bcpk_tsv);
    }
    pthread_mutex_unlock(&g_bcpk_io_mu);
}
static void *bcpk_writer(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "bcpack-miss");
    /* nice 19, this thread only (Linux), as nvn_vk.c's totk-seed-drop: it was made by the thread that met the first miss
       (the walker, nice -20, or an upload helper) and kept that thread's nice */
    setpriority(PRIO_PROCESS, 0, 19);
    pthread_mutex_lock(&g_bcpk_q.mu);
    for (;;) {
        while (!g_bcpk_q.head) pthread_cond_wait(&g_bcpk_q.more, &g_bcpk_q.mu);
        bcpk_rec *r = g_bcpk_q.head; g_bcpk_q.head = r->next; if (!g_bcpk_q.head) g_bcpk_q.tail = NULL;
        g_bcpk_q.busy = 1;
        pthread_mutex_unlock(&g_bcpk_q.mu);
        size_t n = r->blocks ? r->src_bytes : 0;
        bcpk_write_rec(r); free(r->blocks); free(r);
        pthread_mutex_lock(&g_bcpk_q.mu);
        g_bcpk_q.queued -= n; g_bcpk_q.busy = 0;
        pthread_cond_broadcast(&g_bcpk_q.room);
    }
    return NULL;
}
static void bcpk_writer_start(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, bcpk_writer, NULL)) { RED(2, "[bcpack] no writer thread: misses are written by the thread that met them"); return; }
    pthread_detach(t); g_bcpk_writer_ok = 1;
}
/* Waits until every miss noted so far is written (host test; a pull of the list after a run needs nothing of it). */
__attribute__((unused)) static void bcpk_miss_sync(void) {
    pthread_mutex_lock(&g_bcpk_q.mu);
    while (g_bcpk_q.head || g_bcpk_q.busy) pthread_cond_wait(&g_bcpk_q.room, &g_bcpk_q.mu);
    pthread_mutex_unlock(&g_bcpk_q.mu);
}
/* A missed key, once: its line (and, with TOTK_SW5_BCPACK_MISS_BLOCKS=1 within the budget, a copy of its packed rows, src
   being cached memory) handed to the writer. The record and the copy are allocated before the key is marked and the
   budget taken: a failed allocation leaves the key unmarked and the budget whole, so a later miss of it tries again. */
static void bcpk_note_miss(uint64_t h, uint32_t w, uint32_t hh, int f, int kind, const uint8_t *src, size_t pitch, size_t row_bytes, size_t rows, const bcpk_why *why) {
    struct { uint64_t h; uint16_t w, hh; uint8_t f, kind, pad[2]; } k = {h, (uint16_t)w, (uint16_t)hh, (uint8_t)f, (uint8_t)kind, {0, 0}};
    _Static_assert(sizeof k == 16, "bcpk miss key");
    size_t n = row_bytes * rows; int blk = 0, room;
    pthread_mutex_lock(&g_bcpk_mu);
    if (nvn_hm_get(&g_bcpk_missed, &k)) { pthread_mutex_unlock(&g_bcpk_mu); return; }   /* listed already: the common case, no allocation */
    room = g_bcpk.blocks && g_bcpk_dumped + n <= g_bcpk.cap;   /* the budget only shrinks: no room now is no room later */
    pthread_mutex_unlock(&g_bcpk_mu);
    bcpk_rec *r = calloc(1, sizeof *r);
    uint8_t *blocks = r && room ? malloc(n) : NULL;
    if (!r || (room && !blocks)) {
        free(r);
        atomic_fetch_add_explicit(&g_bcpk_note_fail, 1, memory_order_relaxed);
        RED(2, "[bcpack] miss %016llx fmt %#x %ux%u: out of memory for its record%s: not listed now, a later miss of it tries again",
            (unsigned long long)h, (unsigned)f, w, hh, room ? " or the copy of its rows" : "");
        return;
    }
    pthread_mutex_lock(&g_bcpk_mu);
    if (nvn_hm_get(&g_bcpk_missed, &k)) { pthread_mutex_unlock(&g_bcpk_mu); free(blocks); free(r); return; }   /* another thread listed it meanwhile */
    nvn_hm_put(&g_bcpk_missed, &k, (void *)1);
    if (g_bcpk.blocks) {
        if (blocks && g_bcpk_dumped + n <= g_bcpk.cap) { g_bcpk_dumped += n; blk = 1; }
        else { blk = -1; atomic_fetch_add_explicit(&g_bcpk_blk_cap, 1, memory_order_relaxed); }
    }
    pthread_mutex_unlock(&g_bcpk_mu);
    if (blk != 1) { free(blocks); blocks = NULL; }   /* the budget went to other keys in between */
    uint64_t nk = atomic_fetch_add_explicit(&g_bcpk_newkeys, 1, memory_order_relaxed) + 1;
    if (nk <= 8) LOGV("[bcpack] miss %016llx fmt %#x %ux%u kind %d (%s ser %llu level %d slice %u)", (unsigned long long)h, (unsigned)f, w, hh, kind,
                      why ? why->path : "?", why ? (unsigned long long)why->serial : 0ull, why ? why->level : -1, why ? why->slice : 0u);
    *r = (bcpk_rec){NULL, h, w, hh, f, kind, blk, why ? *why : (bcpk_why){"?", 0, 0, -1, 0, 0, 0, 0, 0}, n, blocks};
    if (blocks) for (size_t i = 0; i < rows; i++) memcpy(blocks + i * row_bytes, src + i * pitch, row_bytes);
    pthread_once(&g_bcpk_writer_once, bcpk_writer_start);
    if (!g_bcpk_writer_ok) { bcpk_write_rec(r); free(r->blocks); free(r); return; }
    size_t q = r->blocks ? n : 0;
    pthread_mutex_lock(&g_bcpk_q.mu);
    while (g_bcpk_q.queued && g_bcpk_q.queued + q > BCPK_QUEUE_CAP) pthread_cond_wait(&g_bcpk_q.room, &g_bcpk_q.mu);   /* the writer is behind */
    if (g_bcpk_q.tail) g_bcpk_q.tail->next = r; else g_bcpk_q.head = r;
    g_bcpk_q.tail = r; g_bcpk_q.queued += q;
    pthread_cond_signal(&g_bcpk_q.more);
    pthread_mutex_unlock(&g_bcpk_q.mu);
}

/* ---------- strict mode's fill ---------- */
extern size_t totk_etc_encode(int kind, const uint32_t *rgba, uint32_t w, uint32_t h, uint64_t *dst, int quality);   /* ohos/etc_encode.cpp */
static uint64_t g_bcpk_etc_fill[2][2];
static pthread_once_t g_bcpk_fill_once = PTHREAD_ONCE_INIT;
static void bcpk_fill_init(void) {   /* one 4x4 magenta tile through etcpak (B,G,R,A order; magenta is the same either way) */
    uint32_t tile[16]; for (int i = 0; i < 16; i++) tile[i] = 0xffff00ffu;
    totk_etc_encode(0, tile, 4, 4, g_bcpk_etc_fill[0], 0);
    totk_etc_encode(1, tile, 4, 4, g_bcpk_etc_fill[1], 0);
}
static void bcpk_fill(uint8_t *out, size_t n, int kind, int zero) {
    atomic_fetch_add_explicit(&g_bcpk_fill, 1, memory_order_relaxed);
    if (zero || kind == BCPK_R8 || kind == BCPK_RG8) { memset(out, 0, n); return; }
    uint8_t pat[16]; size_t ps;
    switch (kind) {
        case BCPK_ETC_RGB8: case BCPK_ETC_RGBA8: pthread_once(&g_bcpk_fill_once, bcpk_fill_init); ps = kind == BCPK_ETC_RGB8 ? 8 : 16; memcpy(pat, g_bcpk_etc_fill[kind], ps); break;
        case BCPK_RGBA16F: { const uint16_t v[4] = {0x3c00, 0, 0x3c00, 0x3c00}; memcpy(pat, v, 8); ps = 8; break; }
        case BCPK_E5: { const uint32_t v = 16u << 27 | 256u << 18 | 256u; memcpy(pat, &v, 4); ps = 4; break; }   /* (1, 0, 1) */
        default: { const uint8_t v[4] = {255, 0, 255, 255}; memcpy(pat, v, 4); ps = 4; break; }
    }
    size_t i = 0; for (; i + ps <= n; i += ps) memcpy(out + i, pat, ps);
    if (i < n) memset(out + i, 0, n - i);
}

/* ---------- the lookup ---------- */
/* One slice whose key hash is hs (fmt, kind as bcpk_kind, w x h texels, rows of packed blocks at src, pitch apart, cached;
   out_bytes as bcpk_out_bytes). 1: out holds it, read from the pack; 0: not in the pack (listed once per key), or its read
   failed (not listed); -1: lookups off (bcpk_use) or a slice the pack cannot key. */
static int vk_bcpack_lookup_hashed(int fmt, int kind, uint32_t w, uint32_t h, uint64_t hs, const uint8_t *src, size_t pitch, uint8_t *out,
                                   size_t out_bytes, const bcpk_why *why) {
    if (!bcpk_use() || !bcpk_keyable(kind, w, h, out_bytes)) return -1;
    int cf = bcpk_canon(fmt);
    const bcpk_entry *e = bcpk_find(hs, w, h, (uint32_t)cf);
    if (e && e->kind == kind && e->raw == out_bytes) {
        uint64_t t0 = host_now_ns();
        if (!bcpk_pread(g_bcpk.fd, out, out_bytes, e->off)) {   /* straight into the staging: nothing mapped, nothing left resident */
            atomic_fetch_add_explicit(&g_bcpk_copy_ns, host_now_ns() - t0, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_bcpk_hit, 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_bcpk_hit_bytes, out_bytes, memory_order_relaxed);
            return 1;
        }
        int err = errno;   /* the file changed under it (replaced while the app ran?) or the storage failed: a miss, the key not listed */
        atomic_fetch_add_explicit(&g_bcpk_pack_rd_fail, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_bcpk_miss, 1, memory_order_relaxed);
        RED(1, "[bcpack] %s: reading %u bytes at %llu failed (%s): that slice is a miss (converted live, or filled in strict), as is any later one "
               "whose read fails (counted in the report line, not listed)", g_bcpk.path, e->raw, (unsigned long long)e->off, strerror(err));
        return 0;
    }
    if (e) RED(8, "[bcpack] %016llx fmt %#x %ux%u: the pack's entry is kind %d, %u bytes; this slice wants kind %d, %zu bytes (treated as a miss)",
               (unsigned long long)hs, (unsigned)cf, w, h, e->kind, e->raw, kind, out_bytes);
    atomic_fetch_add_explicit(&g_bcpk_miss, 1, memory_order_relaxed);
    bcpk_note_miss(hs, w, h, cf, kind, src, pitch, (size_t)((w + 3) / 4) * (size_t)bcpk_bpb(fmt), (h + 3) / 4, why);
    return 0;
}
/* The same for a slice in cached memory whose hash is not known yet (upload_inner's deswizzled copy). */
static int vk_bcpack_lookup(int fmt, int kind, uint32_t w, uint32_t h, const uint8_t *src, size_t pitch, uint8_t *out, size_t out_bytes, const bcpk_why *why) {
    if (!bcpk_use() || !bcpk_keyable(kind, w, h, out_bytes)) return -1;
    size_t row_bytes = (size_t)((w + 3) / 4) * (size_t)bcpk_bpb(fmt), rows = (h + 3) / 4;
    uint64_t t0 = host_now_ns(), hs = bcpk_slice_hash(src, pitch, row_bytes, rows);
    atomic_fetch_add_explicit(&g_bcpk_hash_ns, host_now_ns() - t0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_bcpk_hash_bytes, row_bytes * rows, memory_order_relaxed);
    return vk_bcpack_lookup_hashed(fmt, kind, w, h, hs, src, pitch, out, out_bytes, why);
}

/* ---------- one slice, the policy ---------- */
/* One BC slice while lookups run (bcpk_use() true): from the pack; on a miss converted by live(ctx, dst) (the phone's own
   conversion of this slice into dst; 0 on success), or filled (strict, strict0: also a slice the pack cannot key);
   verify converts a hit live as well, into memory of its own, and compares. hash: the key hash when the caller has it
   (bcpk_read), else NULL (hashed here). 0, or live's failure. */
static int bcpk_slice(int fmt, int kind, uint32_t w, uint32_t h, const uint8_t *blocks, size_t pitch, uint8_t *out, size_t out_bytes,
                      const uint64_t *hash, const bcpk_why *why, int (*live)(void *ctx, uint8_t *dst), void *ctx) {
    int mode = bcpk_mode();
    atomic_fetch_add_explicit(&g_bcpk_look, 1, memory_order_relaxed);
    int r = hash ? vk_bcpack_lookup_hashed(fmt, kind, w, h, *hash, blocks, pitch, out, out_bytes, why)
                 : vk_bcpack_lookup(fmt, kind, w, h, blocks, pitch, out, out_bytes, why);
    if (r == 1 && mode != BCPK_VERIFY) return 0;
    if (r != 1 && (mode == BCPK_STRICT || mode == BCPK_STRICT0)) {
        if (r < 0) RED(4, "[bcpack] fmt %#x %ux%u kind %d: a slice the pack cannot key (output %zu bytes), filled (TOTK_SW5_BCPACK=%s)",
                       (unsigned)fmt, w, h, kind, out_bytes, bcpk_mode_name(mode));
        bcpk_fill(out, out_bytes, kind, mode == BCPK_STRICT0);
        return 0;
    }
    if (r != 1) { atomic_fetch_add_explicit(&g_bcpk_live, 1, memory_order_relaxed); return live(ctx, out); }
    uint8_t *dst = malloc(out_bytes);   /* verify: the live conversion beside the pack's */
    if (!dst) return 0;
    atomic_fetch_add_explicit(&g_bcpk_live, 1, memory_order_relaxed);
    if (!live(ctx, dst)) {
        atomic_fetch_add_explicit(&g_bcpk_verified, 1, memory_order_relaxed);
        if (memcmp(dst, out, out_bytes)) {
            int etc = kind <= BCPK_ETC_RGBA8;
            atomic_fetch_add_explicit(etc ? &g_bcpk_bad_etc : &g_bcpk_bad_dec, 1, memory_order_relaxed);
            RED(16, "[bcpack] verify: fmt %#x %ux%u kind %d differs from the live conversion%s", (unsigned)fmt, w, h, kind,
                etc ? " (ETC2: another encoder or quality gives other valid blocks)" : "");
        }
    }
    free(dst);
    return 0;
}
static void bcpack_report(uint64_t frame) {   /* vk_upload_report, every 300 presents */
    if (bcpk_mode() == BCPK_OFF) return;
    uint64_t n = atomic_exchange_explicit(&g_bcpk_look, 0, memory_order_relaxed);
    if (!n && !atomic_load_explicit(&g_bcpk_fill, memory_order_relaxed)) return;   /* (a strict fill of a copy that could not be keyed is no lookup) */
    pthread_once(&g_bcpk_once, bcpk_load);   /* loaded already (bcpk_use ran); this orders the reads of g_bcpk below */
    uint64_t hit = atomic_exchange_explicit(&g_bcpk_hit, 0, memory_order_relaxed), hb = atomic_exchange_explicit(&g_bcpk_hit_bytes, 0, memory_order_relaxed),
             cns = atomic_exchange_explicit(&g_bcpk_copy_ns, 0, memory_order_relaxed), miss = atomic_exchange_explicit(&g_bcpk_miss, 0, memory_order_relaxed),
             fill = atomic_exchange_explicit(&g_bcpk_fill, 0, memory_order_relaxed), live = atomic_exchange_explicit(&g_bcpk_live, 0, memory_order_relaxed),
             ver = atomic_exchange_explicit(&g_bcpk_verified, 0, memory_order_relaxed), be = atomic_exchange_explicit(&g_bcpk_bad_etc, 0, memory_order_relaxed),
             bd = atomic_exchange_explicit(&g_bcpk_bad_dec, 0, memory_order_relaxed), rns = atomic_exchange_explicit(&g_bcpk_rd_ns, 0, memory_order_relaxed),
             rby = atomic_exchange_explicit(&g_bcpk_rd_bytes, 0, memory_order_relaxed), hns = atomic_exchange_explicit(&g_bcpk_hash_ns, 0, memory_order_relaxed),
             hby = atomic_exchange_explicit(&g_bcpk_hash_bytes, 0, memory_order_relaxed);
    int mode = bcpk_mode();
    char ver_s[160] = "", blk_s[160] = "", fail_s[200] = "";
    uint64_t rdf = atomic_load_explicit(&g_bcpk_pack_rd_fail, memory_order_relaxed), nf = atomic_load_explicit(&g_bcpk_note_fail, memory_order_relaxed);
    if (rdf || nf) snprintf(fail_s, sizeof fail_s, "; so far %llu pack reads failed (misses, not listed), %llu misses not listed for want of memory",
                            (unsigned long long)rdf, (unsigned long long)nf);
    if (mode == BCPK_VERIFY) snprintf(ver_s, sizeof ver_s, "; verify: %llu hits compared, %llu ETC2 and %llu decoded differ", (unsigned long long)ver,
                                      (unsigned long long)be, (unsigned long long)bd);
    if (g_bcpk.blocks) {
        pthread_mutex_lock(&g_bcpk_mu); uint64_t dumped = g_bcpk_dumped; pthread_mutex_unlock(&g_bcpk_mu);
        snprintf(blk_s, sizeof blk_s, "; miss blocks %.1f MiB queued so far (%llu over the budget, %llu failed)", dumped / 1048576.0,
                 (unsigned long long)atomic_load(&g_bcpk_blk_cap), (unsigned long long)atomic_load(&g_bcpk_blk_fail));
    }
    LOGV("frame %llu, BC pack: %llu slices, %llu from the pack (%.1f MiB read in %.1f ms), %llu misses (%llu keys so far), %llu converted live, %llu filled%s; "
         "copy sources read and hashed %.1f MiB in %.1f ms (%.2f GB/s), cached sources hashed %.1f MiB in %.1f ms; TOTK_SW5_BCPACK=%s, %llu entries%s%s",
         (unsigned long long)frame, (unsigned long long)n, (unsigned long long)hit, hb / 1048576.0, cns / 1e6, (unsigned long long)miss,
         (unsigned long long)atomic_load(&g_bcpk_newkeys), (unsigned long long)live, (unsigned long long)fill, ver_s, rby / 1048576.0, rns / 1e6,
         rns ? rby / (double)rns : 0.0, hby / 1048576.0, hns / 1e6, bcpk_mode_name(mode), (unsigned long long)g_bcpk.n, blk_s, fail_s);
}
