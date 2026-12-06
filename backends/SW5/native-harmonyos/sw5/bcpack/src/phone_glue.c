/* The phone's BC conversion glue, copied verbatim from this repository at 80d51f7:
     artifacts/harmonyos-native/src/games/totk/android/gfx/vk_res.c (= native-harmonyos/overlay/android/gfx/vk_res.c)
       etc_band, bc_to_etc (upload_pool_run replaced by a loop on the caller: the bands are independent, each writes its
       own block rows, so the order cannot change a byte), e5_half, e5_pack, bc6_to_e5;
     android/gfx/vk_fmt.c vk_fmt_bc_etc (g_has_bc 0, g_has_etc 1: Maleoon, TOTK_OHOS_BC_ETC unset).
   The phone-side callers are vk_res.c upload_inner (deswizzled block rows, one subresource at a time) and, for SW5's
   nvnCommandBufferCopyBufferToTexture into a BC texture, vk_bc_copy_stage (linear block rows from the staging buffer);
   both call bc_to_etc / bc6_to_e5 / nvn_bc_decode on w x h texels of block rows with row pitch `pitch`.
   ../sync_check.py compares the copied functions with the tree's vk_res.c / vk_fmt.c text (bcpack.py runs it before every
   build): run it after any change there.
   Everything here is integer code except e5_half / e5_pack, whose float operations are exact (ldexpf / frexpf, products
   by powers of two, comparisons, one rounding add of a value already scaled by a power of two), so the bytes cannot
   depend on the CPU or on FMA contraction. */
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bcx.h"

#define MINV(a, b) ((a) < (b) ? (a) : (b))

extern size_t totk_etc_encode(int kind, const uint32_t *rgba, uint32_t w, uint32_t h, uint64_t *dst, int quality);   /* ohos/etc_encode.cpp */
extern int nvn_bc_unpacked(uint32_t nvn_fmt, uint32_t *mtl_pf, int *bpp);                                             /* gfx/tex/nvn_bcdec.c */
extern int nvn_bc_decode(uint32_t nvn_fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint8_t *dst, size_t dpitch);

int bcx_etc_quality_value = 0;   /* TOTK_OHOS_ETC_QUALITY (the phone's default 0) */
static int etc_quality(void) { return bcx_etc_quality_value; }

/* ---- vk_fmt.c ---- */
static const int g_has_bc = 0, g_has_etc = 1;   /* Maleoon: no BC, ETC2 (TOTK_OHOS_BC_ETC unset) */
int vk_fmt_bc_etc(int f);
/* BEGIN vk_fmt.c:vk_fmt_bc_etc */
int vk_fmt_bc_etc(int f) {   /* 0: ETC2 RGB8 (one word a block), 1: ETC2 RGBA8 (two words), -1: not transcoded */
    if (g_has_bc || !g_has_etc) return -1;
    switch (f) {
        case 0x41: case 0x45: return 0;
        case 0x42: case 0x43: case 0x44: case 0x46: case 0x47: case 0x48: case 0x4d: case 0x4e: return 1;
        default: return -1;
    }
}
/* END vk_fmt.c:vk_fmt_bc_etc */

/* ---- vk_res.c ---- */
/* BEGIN vk_res.c:etc_job */
typedef struct { uint32_t fmt; int kind; const uint8_t *blocks; size_t pitch; uint32_t w, h, pw, band; uint8_t *out; size_t bb; _Atomic int bad; } etc_job;
/* END vk_res.c:etc_job */
/* BEGIN vk_res.c:etc_band */
static void etc_band(unsigned i, void *ctx) {
    etc_job *j = ctx;
    uint32_t y0 = i * j->band, bh = MINV(j->band, ((j->h + 3) & ~3u) - y0), hh = MINV(bh, j->h - y0), pw = j->pw;
    uint32_t *rgba = malloc((size_t)pw * bh * 4);
    if (!rgba || nvn_bc_decode(j->fmt, j->blocks + (size_t)(y0 / 4) * j->pitch, j->pitch, j->w, hh, (uint8_t *)rgba, (size_t)pw * 4)) { free(rgba); atomic_store(&j->bad, 1); return; }
    for (size_t k = 0, n = (size_t)pw * hh; k < n; k++) { uint32_t p = rgba[k]; rgba[k] = (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu); }
    for (uint32_t y = 0; y < hh; y++) for (uint32_t x = j->w; x < pw; x++) rgba[(size_t)y * pw + x] = rgba[(size_t)y * pw + j->w - 1];
    for (uint32_t y = hh; y < bh; y++) memcpy(rgba + (size_t)y * pw, rgba + (size_t)(hh - 1) * pw, (size_t)pw * 4);
    size_t n = totk_etc_encode(j->kind, rgba, pw, bh, (uint64_t *)(j->out + (size_t)(y0 / 4) * (pw / 4) * j->bb), etc_quality());
    free(rgba);
    if (!n) atomic_store(&j->bad, 1);
}
/* END vk_res.c:etc_band */
/* vk_upload_pool.h upload_pool_run's shape: the caller and bcx_threads_value - 1 helpers pull band numbers. Only to show
   that the band order cannot change a byte (bcx -t); the pack builder runs one texture a process. */
int bcx_threads_value = 1;
typedef struct { etc_job *j; unsigned bands; _Atomic unsigned next; } band_pool;
static void *band_worker(void *arg) {
    band_pool *p = arg;
    for (unsigned i; (i = atomic_fetch_add(&p->next, 1)) < p->bands;) etc_band(i, p->j);
    return NULL;
}
static int bc_to_etc(uint32_t fmt, int kind, const uint8_t *blocks, size_t pitch, uint32_t w, uint32_t h, uint8_t *out) {
    uint32_t pw = (w + 3) & ~3u, ph = (h + 3) & ~3u;
    etc_job j = {fmt, kind, blocks, pitch, w, h, pw, 32, out, kind == 0 ? 8 : 16, 0};   /* 32 texel rows a band: 8 block rows */
    unsigned bands = (ph + j.band - 1) / j.band;
    if (bcx_threads_value > 1 && bands >= 2 && (uint64_t)pw * ph >= (256u << 10) / 4) {   /* the phone: upload_pool_run from 64K texels */
        band_pool p = {&j, bands, 0}; pthread_t t[16]; int nt = 0;
        for (int k = 1; k < bcx_threads_value && k < 16; k++) if (!pthread_create(&t[nt], NULL, band_worker, &p)) nt++;
        band_worker(&p);
        for (int k = 0; k < nt; k++) pthread_join(t[k], NULL);
    } else for (unsigned i = 0; i < bands; i++) etc_band(i, &j);
    return atomic_load(&j.bad) ? -1 : 0;
}
/* BEGIN vk_res.c:e5_half */
static float e5_half(uint16_t h) {
    uint32_t e = h >> 10 & 31, m = h & 1023;
    if (h & 0x8000) return 0.0f;
    if (e == 31) return m ? 0.0f : 65408.0f;
    return e ? ldexpf((float)(m | 1024), (int)e - 25) : ldexpf((float)m, -24);
}
/* END vk_res.c:e5_half */
/* BEGIN vk_res.c:e5_pack */
static uint32_t e5_pack(float r, float g, float b) {
    const float top = 65408.0f;   /* (2^9 - 1) / 2^9 * 2^16 */
    if (r > top) r = top; if (g > top) g = top; if (b > top) b = top;
    float m = r > g ? r : g; if (b > m) m = b;
    if (!(m > 0.0f)) return 0;
    int e; (void)frexpf(m, &e);                 /* m = f * 2^e, f in [0.5, 1): floor(log2 m) = e - 1 */
    int shared = (e < -15 ? -15 : e) + 15;      /* max(-16, floor(log2 m)) + 1 + 15 */
    float scale = ldexpf(1.0f, 9 + 15 - shared);
    if ((int)(m * scale + 0.5f) == 512) { shared++; scale *= 0.5f; }
    uint32_t R = (uint32_t)(r * scale + 0.5f), G = (uint32_t)(g * scale + 0.5f), B = (uint32_t)(b * scale + 0.5f);
    return (uint32_t)shared << 27 | B << 18 | G << 9 | R;
}
/* END vk_res.c:e5_pack */
/* BEGIN vk_res.c:bc6_to_e5 */
static int bc6_to_e5(int fmt, const uint8_t *blocks, size_t pitch, uint32_t w, uint32_t h, uint8_t *out) {
    size_t n = (size_t)w * h; uint16_t *half = malloc(n * 8);
    if (!half) return -1;
    int bad = nvn_bc_decode((uint32_t)fmt, blocks, pitch, w, h, (uint8_t *)half, (size_t)w * 8);
    if (!bad) for (size_t i = 0; i < n; i++) { uint32_t p = e5_pack(e5_half(half[4 * i]), e5_half(half[4 * i + 1]), e5_half(half[4 * i + 2])); memcpy(out + 4 * i, &p, 4); }
    free(half);
    return bad;
}
/* END vk_res.c:bc6_to_e5 */

/* ---- the CLI's view: one subresource, as vk_bc_copy_stage / upload_inner do it ---- */
int bcx_fmt_kind(uint32_t fmt, int e5) {
    uint32_t pf; int bpp;
    if (!nvn_bc_unpacked(fmt, &pf, &bpp)) return BCX_NOT_BC;
    int etc = vk_fmt_bc_etc((int)fmt);
    if (etc == 0) return BCX_ETC2_RGB8;
    if (etc == 1) return BCX_ETC2_RGBA8;
    if (fmt == 0x50 && e5) return BCX_E5B9G9R9;
    if (fmt == 0x4f || fmt == 0x50) return BCX_RGBA16F;
    return bpp == 1 ? BCX_R8 : BCX_RG8;
}
const char *bcx_kind_name(int kind) {
    static const char *n[] = {"not-BC", "ETC2_R8G8B8", "ETC2_R8G8B8A8", "R8", "RG8", "RGBA16F", "E5B9G9R9"};
    return kind >= 0 && kind <= BCX_E5B9G9R9 ? n[kind] : "?";
}
size_t bcx_out_size(uint32_t fmt, uint32_t w, uint32_t h, int e5) {
    size_t blocks = (size_t)((w + 3) / 4) * ((h + 3) / 4), tex = (size_t)w * h;
    switch (bcx_fmt_kind(fmt, e5)) {
        case BCX_ETC2_RGB8: return blocks * 8;
        case BCX_ETC2_RGBA8: return blocks * 16;
        case BCX_R8: return tex;
        case BCX_RG8: return tex * 2;
        case BCX_RGBA16F: return tex * 8;
        case BCX_E5B9G9R9: return tex * 4;
        default: return 0;
    }
}
size_t bcx_block_bytes(uint32_t fmt) {
    uint32_t pf; int bpp;
    if (!nvn_bc_unpacked(fmt, &pf, &bpp)) return 0;
    return (fmt == 0x41 || fmt == 0x42 || fmt == 0x45 || fmt == 0x46 || fmt == 0x49 || fmt == 0x4a) ? 8 : 16;
}
int bcx_transcode(uint32_t fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint8_t *out, int e5, int quality) {
    uint32_t pf = 0; int bpp = 0;
    if (!src || !out || !w || !h || !nvn_bc_unpacked(fmt, &pf, &bpp)) return -1;
    bcx_etc_quality_value = quality;
    int etc = vk_fmt_bc_etc((int)fmt);
    if (etc >= 0) return bc_to_etc(fmt, etc, src, pitch, w, h, out);
    if (fmt == 0x50 && e5) return bc6_to_e5((int)fmt, src, pitch, w, h, out);
    return nvn_bc_decode(fmt, src, pitch, w, h, out, (size_t)w * (size_t)bpp);
}
/* the decoded RGBA8 texels (R, G, B, A) the ETC2 encoder starts from, for the evaluation */
int bcx_decode_rgba(uint32_t fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint8_t *out) {
    uint32_t pf; int bpp;
    if (!nvn_bc_unpacked(fmt, &pf, &bpp) || bpp != 4) return -1;
    return nvn_bc_decode(fmt, src, pitch, w, h, out, (size_t)w * 4);
}
