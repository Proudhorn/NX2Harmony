/* bcx: the CLI around phone_glue.c (the phone's BC conversion) and the phone's own encoder / decoder sources.
     bcx info  FMT W H [-e E5]                         output format and bytes of one subresource
     bcx xcode FMT W H IN OUT [-p PITCH] [-n LAYERS] [-s SLICE] [-o OFFSET] [-q QUALITY] [-e E5] [-t THREADS]
                 IN: BC block rows (ceil(H/4) rows of PITCH bytes, default ceil(W/4) x block bytes) for each of LAYERS
                 slices SLICE bytes apart (default PITCH x rows), from OFFSET; OUT: the phone's upload bytes, the
                 layers one after another, tight (as vk_bc_copy_stage stages them).
     bcx gen   FMT W H KIND SEED OUT [-p PITCH] [-n LAYERS]   test blocks: KIND pic (a picture through a simple BC
                 encoder: gradients, a wave, edges, noise, flat and smooth areas, alpha steps) or rnd (random blocks;
                 BC7 with a valid mode bit); bytes past the block row in a wider PITCH are filler.
     bcx eval  FMT W H IN [-p PITCH] [-q QUALITY]       ETC2 formats: decode the BC (the encoder's input) and the ETC2
                 output, PSNR of RGB and of A, the ETC2 modes used; JSON on stdout.
     bcx bench FMT W H IN [-p PITCH] [-q QUALITY] [-m MS] [-e E5]   one thread: transcodes until MS (1000) ms passed;
                 Mpx/s (texels in) on stdout as JSON.
   FMT: NVN format, 0x41-0x50. QUALITY: TOTK_OHOS_ETC_QUALITY (default 0, the phone's). E5: 1 (default) BC6H_UFLOAT
   to E5B9G9R9, 0 to RGBA16F. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "bcx.h"

static void die(const char *m) { fprintf(stderr, "bcx: %s\n", m); exit(2); }
static uint8_t *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) die("cannot open input");
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(len > 0 ? (size_t)len : 1); if (!b) die("no memory");
    if (len > 0 && fread(b, 1, (size_t)len, f) != (size_t)len) die("short read");
    fclose(f); *n = (size_t)len; return b;
}
static void write_all(const char *path, const void *b, size_t n) {
    FILE *f = fopen(path, "wb"); if (!f) die("cannot open output");
    if (n && fwrite(b, 1, n, f) != n) die("short write");
    fclose(f);
}
static uint64_t rnd64(uint64_t *s) { uint64_t x = *s += 0x9e3779b97f4a7c15ull; x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull; x = (x ^ (x >> 27)) * 0x94d049bb133111ebull; return x ^ (x >> 31); }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* ---------------- options ---------------- */
typedef struct { size_t pitch, slice, offset; unsigned layers; int quality, e5, ms, threads; } opts;
static void parse_opts(int argc, char **argv, int first, opts *o) {
    o->pitch = 0; o->slice = 0; o->offset = 0; o->layers = 1; o->quality = 0; o->e5 = 1; o->ms = 1000; o->threads = 1;
    for (int i = first; i + 1 < argc; i += 2) {
        if (argv[i][0] != '-' || !argv[i][1] || argv[i][2]) die("bad option");
        unsigned long long v = strtoull(argv[i + 1], NULL, 0);
        switch (argv[i][1]) {
            case 'p': o->pitch = v; break; case 's': o->slice = v; break; case 'o': o->offset = v; break;
            case 'n': o->layers = (unsigned)v; break; case 'q': o->quality = (int)v; break; case 'e': o->e5 = (int)v; break;
            case 'm': o->ms = (int)v; break; case 't': o->threads = (int)v; break;
            default: die("unknown option");
        }
    }
    if (first < argc && (argc - first) % 2) die("option without a value");
    bcx_threads_value = o->threads < 1 ? 1 : o->threads;
}

/* ---------------- test-block encoders (simple, valid, not good) ---------------- */
static void picture(uint32_t w, uint32_t h, uint64_t seed, uint8_t *px, int layer) {   /* R, G, B, A */
    uint64_t rs = seed * 0x5357355f5134ull + (uint64_t)layer;
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        uint32_t n = (uint32_t)rnd64(&rs);
        uint32_t r = (x * 255 / w + (n & 15)) & 255, g = (uint32_t)(127.5 + 120 * sin((x + 2.0 * y + layer * 7) * 0.031)) & 255;
        uint32_t b = ((x / 37 + y / 29) & 1) ? 200 + (n >> 8 & 31) : 40 + (n >> 13 & 31);
        uint32_t a = ((x + y) * 255 / (w + h)) & 0xf0;
        if (x < w / 6 && y < h / 6) { r = 90; g = 160; b = 30; a = 255; }                                 /* flat: the solid path */
        else if (x >= w / 2 && x < w / 2 + w / 6) { r = x * 200 / w + 20; g = y * 200 / (h ? h : 1) + 10; b = (x + y) * 100 / (w + h) + 60; }   /* smooth */
        if (y > h - h / 8) a = ((x / 8) & 1) ? 0 : 255;                                                    /* punch-through */
        uint8_t *p = px + ((size_t)y * w + x) * 4; p[0] = (uint8_t)r; p[1] = (uint8_t)g; p[2] = (uint8_t)b; p[3] = (uint8_t)a;
    }
}
static void blk(const uint8_t *px, uint32_t w, uint32_t h, uint32_t bx, uint32_t by, uint8_t t[16][4]) {   /* edge texels repeated */
    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
        uint32_t sx = bx * 4 + x, sy = by * 4 + y; if (sx >= w) sx = w - 1; if (sy >= h) sy = h - 1;
        memcpy(t[y * 4 + x], px + ((size_t)sy * w + sx) * 4, 4);
    }
}
static uint16_t to565(int r, int g, int b) { return (uint16_t)(((r * 31 + 127) / 255) << 11 | ((g * 63 + 127) / 255) << 5 | ((b * 31 + 127) / 255)); }
static void from565(uint16_t c, int *v) { int R = c >> 11, G = c >> 5 & 63, B = c & 31; v[0] = R << 3 | R >> 2; v[1] = G << 2 | G >> 4; v[2] = B << 3 | B >> 2; }
static void enc_bc1(uint8_t t[16][4], uint8_t *o, int punch) {
    int mn[3] = {255, 255, 255}, mx[3] = {0, 0, 0}, anyt = 0, any = 0;
    for (int i = 0; i < 16; i++) {
        if (punch && t[i][3] < 128) { anyt = 1; continue; }
        any = 1; for (int c = 0; c < 3; c++) { if (t[i][c] < mn[c]) mn[c] = t[i][c]; if (t[i][c] > mx[c]) mx[c] = t[i][c]; }
    }
    if (!any) { mn[0] = mn[1] = mn[2] = mx[0] = mx[1] = mx[2] = 0; }
    uint16_t c0 = to565(mx[0], mx[1], mx[2]), c1 = to565(mn[0], mn[1], mn[2]);
    if (anyt ? c0 > c1 : c0 < c1) { uint16_t s = c0; c0 = c1; c1 = s; }
    int p[4][3]; from565(c0, p[0]); from565(c1, p[1]);
    int np = anyt ? 3 : 4;
    for (int c = 0; c < 3; c++) {
        if (anyt) { p[2][c] = (p[0][c] + p[1][c]) / 2; p[3][c] = 0; }
        else { p[2][c] = (2 * p[0][c] + p[1][c]) / 3; p[3][c] = (p[0][c] + 2 * p[1][c]) / 3; }
    }
    uint32_t idx = 0;
    for (int i = 0; i < 16; i++) {
        int best = 0, be = 1 << 30;
        if (anyt && t[i][3] < 128) best = 3;
        else if (c0 != c1) for (int k = 0; k < np; k++) { int e = 0; for (int c = 0; c < 3; c++) e += (t[i][c] - p[k][c]) * (t[i][c] - p[k][c]); if (e < be) { be = e; best = k; } }
        idx |= (uint32_t)best << (2 * i);
    }
    o[0] = (uint8_t)c0; o[1] = (uint8_t)(c0 >> 8); o[2] = (uint8_t)c1; o[3] = (uint8_t)(c1 >> 8);
    for (int k = 0; k < 4; k++) o[4 + k] = (uint8_t)(idx >> (8 * k));
}
static void enc_bc4(const int v[16], uint8_t *o, int sgn) {   /* v: 0..255, or -127..127 when signed */
    int a0 = -1000, a1 = 1000;
    for (int i = 0; i < 16; i++) { if (v[i] > a0) a0 = v[i]; if (v[i] < a1) a1 = v[i]; }
    int p[8] = {a0, a1}; for (int k = 1; k <= 6; k++) p[k + 1] = ((7 - k) * a0 + k * a1) / 7;
    uint64_t bits = 0;
    if (a0 != a1) for (int i = 0; i < 16; i++) {
        int best = 0, be = 1 << 30;
        for (int k = 0; k < 8; k++) { int e = abs(v[i] - p[k]); if (e < be) { be = e; best = k; } }
        bits |= (uint64_t)best << (3 * i);
    }
    o[0] = (uint8_t)(sgn ? (int8_t)a0 : a0); o[1] = (uint8_t)(sgn ? (int8_t)a1 : a1);
    for (int k = 0; k < 6; k++) o[2 + k] = (uint8_t)(bits >> (8 * k));
}
typedef struct { uint8_t *o; int pos; } bitw;
static void put(bitw *b, uint32_t v, int n) { for (int i = 0; i < n; i++, b->pos++) if (v >> i & 1) b->o[b->pos >> 3] |= (uint8_t)(1u << (b->pos & 7)); }
static void enc_bc7_m6(uint8_t t[16][4], uint8_t *o) {   /* mode 6: one subset, RGBA 7.1 endpoints, 4-bit indices */
    int e0[4], e1[4], q0[4], q1[4], d0[4], d1[4], p0 = 0, p1 = 1, idx[16];
    for (int c = 0; c < 4; c++) { e0[c] = 255; e1[c] = 0; for (int i = 0; i < 16; i++) { if (t[i][c] < e0[c]) e0[c] = t[i][c]; if (t[i][c] > e1[c]) e1[c] = t[i][c]; } }
    for (int c = 0; c < 4; c++) { q0[c] = e0[c] >> 1; q1[c] = e1[c] >> 1; d0[c] = q0[c] << 1 | p0; d1[c] = q1[c] << 1 | p1; }
    long den = 0; for (int c = 0; c < 4; c++) den += (long)(d1[c] - d0[c]) * (d1[c] - d0[c]);
    for (int i = 0; i < 16; i++) {
        long num = 0; for (int c = 0; c < 4; c++) num += (long)(t[i][c] - d0[c]) * (d1[c] - d0[c]);
        int k = den ? (int)((num * 15 + den / 2) / den) : 0; idx[i] = k < 0 ? 0 : k > 15 ? 15 : k;
    }
    if (idx[0] & 8) { for (int c = 0; c < 4; c++) { int s = q0[c]; q0[c] = q1[c]; q1[c] = s; } int s = p0; p0 = p1; p1 = s; for (int i = 0; i < 16; i++) idx[i] = 15 - idx[i]; }
    memset(o, 0, 16); bitw b = {o, 0};
    put(&b, 1u << 6, 7);
    for (int c = 0; c < 4; c++) { put(&b, (uint32_t)q0[c], 7); put(&b, (uint32_t)q1[c], 7); }
    put(&b, (uint32_t)p0, 1); put(&b, (uint32_t)p1, 1);
    put(&b, (uint32_t)idx[0], 3); for (int i = 1; i < 16; i++) put(&b, (uint32_t)idx[i], 4);
}
static void enc_block(uint32_t fmt, uint8_t t[16][4], uint8_t *o) {
    int v[16];
    switch (fmt) {
        case 0x41: case 0x45: enc_bc1(t, o, 0); break;
        case 0x42: case 0x46: enc_bc1(t, o, 1); break;
        case 0x43: case 0x47: { uint64_t a = 0; for (int i = 0; i < 16; i++) a |= (uint64_t)(t[i][3] >> 4) << (4 * i); for (int k = 0; k < 8; k++) o[k] = (uint8_t)(a >> (8 * k)); enc_bc1(t, o + 8, 0); break; }
        case 0x44: case 0x48: for (int i = 0; i < 16; i++) v[i] = t[i][3]; enc_bc4(v, o, 0); enc_bc1(t, o + 8, 0); break;
        case 0x49: for (int i = 0; i < 16; i++) v[i] = t[i][0]; enc_bc4(v, o, 0); break;
        case 0x4a: for (int i = 0; i < 16; i++) v[i] = t[i][0] - 128 < -127 ? -127 : t[i][0] - 128; enc_bc4(v, o, 1); break;
        case 0x4b: for (int i = 0; i < 16; i++) v[i] = t[i][0]; enc_bc4(v, o, 0); for (int i = 0; i < 16; i++) v[i] = t[i][1]; enc_bc4(v, o + 8, 0); break;
        case 0x4c: for (int i = 0; i < 16; i++) v[i] = t[i][0] - 128 < -127 ? -127 : t[i][0] - 128; enc_bc4(v, o, 1);
                   for (int i = 0; i < 16; i++) v[i] = t[i][1] - 128 < -127 ? -127 : t[i][1] - 128; enc_bc4(v, o + 8, 1); break;
        case 0x4d: case 0x4e: enc_bc7_m6(t, o); break;
        default: die("gen pic: no encoder for this format (use rnd)");
    }
}
static int cmd_gen(int argc, char **argv) {
    if (argc < 8) die("gen FMT W H KIND SEED OUT [-p PITCH] [-n LAYERS]");
    uint32_t fmt = (uint32_t)strtoul(argv[2], NULL, 0), w = (uint32_t)strtoul(argv[3], NULL, 0), h = (uint32_t)strtoul(argv[4], NULL, 0);
    const char *kind = argv[5]; uint64_t seed = strtoull(argv[6], NULL, 0);
    opts o; parse_opts(argc, argv, 8, &o);
    size_t bb = bcx_block_bytes(fmt); if (!bb || !w || !h) die("bad format or size");
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    size_t pitch = o.pitch ? o.pitch : bw * bb; if (pitch < bw * bb) die("pitch too small");
    size_t slice = (size_t)pitch * bh, total = slice * o.layers;
    uint8_t *out = malloc(total), *px = malloc((size_t)w * h * 4); if (!out || !px) die("no memory");
    uint64_t rs = seed ^ 0xf111e5ull;
    for (size_t i = 0; i < total; i++) out[i] = (uint8_t)(0xA5 ^ (uint8_t)rnd64(&rs));   /* filler: never read */
    for (unsigned l = 0; l < o.layers; l++) {
        int pic = !strcmp(kind, "pic");
        if (pic) picture(w, h, seed, px, (int)l);
        for (uint32_t by = 0; by < bh; by++) for (uint32_t bx = 0; bx < bw; bx++) {
            uint8_t *b = out + l * slice + by * pitch + bx * bb;
            if (pic) { uint8_t t[16][4]; blk(px, w, h, bx, by, t); enc_block(fmt, t, b); continue; }
            for (size_t k = 0; k < bb; k += 8) { uint64_t v = rnd64(&rs); memcpy(b + k, &v, 8); }
            if (fmt == 0x4d || fmt == 0x4e) { int m = (int)(b[1] & 7); b[0] = (uint8_t)((b[0] & ~((2u << m) - 1)) | (1u << m)); }   /* as sw5_probe.inc Q4 */
        }
    }
    write_all(argv[7], out, total);
    fprintf(stderr, "gen %#x %ux%u x%u %s: %zu bytes, pitch %zu\n", fmt, w, h, o.layers, kind, total, pitch);
    free(out); free(px);
    return 0;
}

/* ---------------- ETC2 decoder (for eval) ---------------- */
static const int etc1_mod[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
static const int th_dist[8] = {3, 6, 11, 16, 23, 32, 41, 64};
static const int eac_tab[16][8] = {
    {-3, -6, -9, -15, 2, 5, 8, 14}, {-3, -7, -10, -13, 2, 6, 9, 12}, {-2, -5, -8, -13, 1, 4, 7, 12}, {-2, -4, -6, -13, 1, 3, 5, 12},
    {-3, -6, -8, -12, 2, 5, 7, 11}, {-3, -7, -9, -11, 2, 6, 8, 10}, {-4, -7, -8, -11, 3, 6, 7, 10}, {-3, -5, -8, -11, 2, 4, 7, 10},
    {-2, -6, -8, -10, 1, 5, 7, 9}, {-2, -5, -8, -10, 1, 4, 7, 9}, {-2, -4, -8, -10, 1, 3, 7, 9}, {-2, -5, -7, -10, 1, 4, 6, 9},
    {-3, -4, -7, -10, 2, 3, 6, 9}, {-1, -2, -3, -10, 0, 1, 2, 9}, {-4, -6, -8, -9, 3, 5, 7, 8}, {-3, -5, -7, -9, 2, 4, 6, 8}};
static int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static int x4(int v) { return v << 4 | v; }
static int x5(int v) { return v << 3 | v >> 2; }
static int x6(int v) { return v << 2 | v >> 4; }
static int x7(int v) { return v << 1 | v >> 6; }
enum { M_IND, M_DIFF, M_T, M_H, M_PLANAR };
static int etc2_rgb(const uint8_t *b, uint8_t o[16][3]) {   /* o[y * 4 + x] */
    uint32_t msb = (uint32_t)b[4] << 8 | b[5], lsb = (uint32_t)b[6] << 8 | b[7];
    int mode, c[2][3], pal[4][3];
    if (!(b[3] & 2)) { mode = M_IND; for (int k = 0; k < 3; k++) { c[0][k] = x4(b[k] >> 4); c[1][k] = x4(b[k] & 15); } }
    else {
        int base[3], d[3];
        for (int k = 0; k < 3; k++) { base[k] = b[k] >> 3; d[k] = b[k] & 7; if (d[k] & 4) d[k] -= 8; }
        if (base[0] + d[0] < 0 || base[0] + d[0] > 31) mode = M_T;
        else if (base[1] + d[1] < 0 || base[1] + d[1] > 31) mode = M_H;
        else if (base[2] + d[2] < 0 || base[2] + d[2] > 31) mode = M_PLANAR;
        else { mode = M_DIFF; for (int k = 0; k < 3; k++) { c[0][k] = x5(base[k]); c[1][k] = x5(base[k] + d[k]); } }
    }
    if (mode == M_IND || mode == M_DIFF) {
        int cw[2] = {b[3] >> 5, b[3] >> 2 & 7}, flip = b[3] & 1;
        for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) {
            int k = x * 4 + y, ix = (int)((msb >> k & 1) << 1 | (lsb >> k & 1)), s = flip ? y >= 2 : x >= 2;
            int m = etc1_mod[cw[s]][ix & 1]; if (ix & 2) m = -m;
            for (int ch = 0; ch < 3; ch++) o[y * 4 + x][ch] = (uint8_t)clamp8(c[s][ch] + m);
        }
        return mode;
    }
    if (mode == M_PLANAR) {
        int ro = b[0] >> 1 & 63, go = (b[0] & 1) << 6 | (b[1] >> 1 & 63), bo = (b[1] & 1) << 5 | (b[2] & 0x18) | (b[2] & 3) << 1 | b[3] >> 7;
        int rh = (b[3] >> 2 & 31) << 1 | (b[3] & 1), gh = b[4] >> 1, bh = (b[4] & 1) << 5 | b[5] >> 3;
        int rv = (b[5] & 7) << 3 | b[6] >> 5, gv = (b[6] & 31) << 2 | b[7] >> 6, bv = b[7] & 63;
        int O[3] = {x6(ro), x7(go), x6(bo)}, H[3] = {x6(rh), x7(gh), x6(bh)}, V[3] = {x6(rv), x7(gv), x6(bv)};
        for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) for (int ch = 0; ch < 3; ch++)
            o[y * 4 + x][ch] = (uint8_t)clamp8((x * (H[ch] - O[ch]) + y * (V[ch] - O[ch]) + 4 * O[ch] + 2) >> 2);
        return mode;
    }
    int c1[3], c2[3], d;
    if (mode == M_T) {
        c1[0] = x4((b[0] >> 3 & 3) << 2 | (b[0] & 3)); c1[1] = x4(b[1] >> 4); c1[2] = x4(b[1] & 15);
        c2[0] = x4(b[2] >> 4); c2[1] = x4(b[2] & 15); c2[2] = x4(b[3] >> 4);
        d = th_dist[(b[3] >> 2 & 3) << 1 | (b[3] & 1)];
        for (int k = 0; k < 3; k++) { pal[0][k] = c1[k]; pal[1][k] = clamp8(c2[k] + d); pal[2][k] = c2[k]; pal[3][k] = clamp8(c2[k] - d); }
    } else {
        int r1 = b[0] >> 3 & 15, g1 = (b[0] & 7) << 1 | (b[1] >> 4 & 1), b1 = (b[1] & 8) | (b[1] & 3) << 1 | b[2] >> 7;
        int r2 = b[2] >> 3 & 15, g2 = (b[2] & 7) << 1 | b[3] >> 7, b2 = b[3] >> 3 & 15;
        d = th_dist[(b[3] & 4) | (b[3] & 1) << 1 | ((r1 << 8 | g1 << 4 | b1) >= (r2 << 8 | g2 << 4 | b2))];
        c1[0] = x4(r1); c1[1] = x4(g1); c1[2] = x4(b1); c2[0] = x4(r2); c2[1] = x4(g2); c2[2] = x4(b2);
        for (int k = 0; k < 3; k++) { pal[0][k] = clamp8(c1[k] + d); pal[1][k] = clamp8(c1[k] - d); pal[2][k] = clamp8(c2[k] + d); pal[3][k] = clamp8(c2[k] - d); }
    }
    for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) {
        int k = x * 4 + y, ix = (int)((msb >> k & 1) << 1 | (lsb >> k & 1));
        for (int ch = 0; ch < 3; ch++) o[y * 4 + x][ch] = (uint8_t)pal[ix][ch];
    }
    return mode;
}
static void eac_a(const uint8_t *b, uint8_t o[16]) {
    int base = b[0], mul = b[1] >> 4, t = b[1] & 15;
    uint64_t bits = 0; for (int k = 2; k < 8; k++) bits = bits << 8 | b[k];
    for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) { int k = x * 4 + y; o[y * 4 + x] = (uint8_t)clamp8(base + eac_tab[t][bits >> (45 - 3 * k) & 7] * mul); }
}
static int cmd_eval(int argc, char **argv) {
    if (argc < 6) die("eval FMT W H IN [-p PITCH] [-q QUALITY]");
    uint32_t fmt = (uint32_t)strtoul(argv[2], NULL, 0), w = (uint32_t)strtoul(argv[3], NULL, 0), h = (uint32_t)strtoul(argv[4], NULL, 0);
    opts o; parse_opts(argc, argv, 6, &o);
    int kind = bcx_fmt_kind(fmt, 1); if (kind != BCX_ETC2_RGB8 && kind != BCX_ETC2_RGBA8) die("eval: ETC2 formats only");
    size_t bb = bcx_block_bytes(fmt), pitch = o.pitch ? o.pitch : (size_t)((w + 3) / 4) * bb, n;
    uint8_t *in = read_all(argv[5], &n);
    if (n < pitch * ((h + 3) / 4)) die("input too short");
    uint8_t *ref = malloc((size_t)w * h * 4), *etc = malloc(bcx_out_size(fmt, w, h, 1)); if (!ref || !etc) die("no memory");
    if (bcx_decode_rgba(fmt, in, pitch, w, h, ref) || bcx_transcode(fmt, in, pitch, w, h, etc, 1, o.quality)) die("transcode failed");
    size_t ebb = kind == BCX_ETC2_RGB8 ? 8 : 16, modes[5] = {0}, nblk = 0;
    double se_rgb = 0, se_a = 0;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (uint32_t by = 0; by < bh; by++) for (uint32_t bx = 0; bx < bw; bx++) {
        const uint8_t *eb = etc + ((size_t)by * bw + bx) * ebb;
        uint8_t rgb[16][3], a[16]; memset(a, 255, 16);
        if (ebb == 16) eac_a(eb, a);
        modes[etc2_rgb(eb + ebb - 8, rgb)]++; nblk++;
        for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
            uint32_t sx = bx * 4 + x, sy = by * 4 + y; if (sx >= w || sy >= h) continue;
            const uint8_t *r = ref + ((size_t)sy * w + sx) * 4;
            for (int c = 0; c < 3; c++) { double d = (double)r[c] - rgb[y * 4 + x][c]; se_rgb += d * d; }
            if (ebb == 16) { double d = (double)r[3] - a[y * 4 + x]; se_a += d * d; }
        }
    }
    double px = (double)w * h, mse_rgb = se_rgb / (3 * px), mse_a = se_a / px;
    printf("{\"fmt\": \"%#x\", \"out\": \"%s\", \"w\": %u, \"h\": %u, \"quality\": %d, \"psnr_rgb\": %.3f, \"psnr_a\": %.3f, "
           "\"blocks\": %zu, \"modes\": {\"individual\": %zu, \"differential\": %zu, \"T\": %zu, \"H\": %zu, \"planar\": %zu}}\n",
           fmt, bcx_kind_name(kind), w, h, o.quality, mse_rgb > 0 ? 10 * log10(255.0 * 255.0 / mse_rgb) : 99.0,
           ebb == 8 ? 0.0 : mse_a > 0 ? 10 * log10(255.0 * 255.0 / mse_a) : 99.0, nblk, modes[0], modes[1], modes[2], modes[3], modes[4]);
    free(in); free(ref); free(etc);
    return 0;
}

/* ---------------- xcode / info / bench ---------------- */
static int cmd_xcode(int argc, char **argv) {
    if (argc < 7) die("xcode FMT W H IN OUT [-p PITCH] [-n LAYERS] [-s SLICE] [-o OFFSET] [-q QUALITY] [-e E5]");
    uint32_t fmt = (uint32_t)strtoul(argv[2], NULL, 0), w = (uint32_t)strtoul(argv[3], NULL, 0), h = (uint32_t)strtoul(argv[4], NULL, 0);
    opts o; parse_opts(argc, argv, 7, &o);
    size_t bb = bcx_block_bytes(fmt); if (!bb || !w || !h || !o.layers) die("bad format or size");
    size_t rows = (h + 3) / 4, pitch = o.pitch ? o.pitch : (size_t)((w + 3) / 4) * bb, slice = o.slice ? o.slice : pitch * rows;
    size_t n; uint8_t *in = read_all(argv[5], &n);
    if (o.offset + (size_t)(o.layers - 1) * slice + pitch * (rows - 1) + (size_t)((w + 3) / 4) * bb > n) die("input too short for the layout");
    size_t os = bcx_out_size(fmt, w, h, o.e5);
    uint8_t *out = malloc(os * o.layers); if (!out) die("no memory");
    for (unsigned l = 0; l < o.layers; l++)
        if (bcx_transcode(fmt, in + o.offset + l * slice, pitch, w, h, out + l * os, o.e5, o.quality)) die("transcode failed");
    write_all(argv[6], out, os * o.layers);
    fprintf(stderr, "xcode %#x %ux%u x%u -> %s, %zu bytes\n", fmt, w, h, o.layers, bcx_kind_name(bcx_fmt_kind(fmt, o.e5)), os * o.layers);
    free(in); free(out);
    return 0;
}
static int cmd_info(int argc, char **argv) {
    if (argc < 5) die("info FMT W H [-e E5]");
    uint32_t fmt = (uint32_t)strtoul(argv[2], NULL, 0), w = (uint32_t)strtoul(argv[3], NULL, 0), h = (uint32_t)strtoul(argv[4], NULL, 0);
    opts o; parse_opts(argc, argv, 5, &o);
    printf("{\"fmt\": \"%#x\", \"w\": %u, \"h\": %u, \"in_block_bytes\": %zu, \"out\": \"%s\", \"out_bytes\": %zu}\n", fmt, w, h,
           bcx_block_bytes(fmt), bcx_kind_name(bcx_fmt_kind(fmt, o.e5)), bcx_out_size(fmt, w, h, o.e5));
    return 0;
}
static int cmd_bench(int argc, char **argv) {
    if (argc < 6) die("bench FMT W H IN [-p PITCH] [-q QUALITY] [-m MS] [-e E5]");
    uint32_t fmt = (uint32_t)strtoul(argv[2], NULL, 0), w = (uint32_t)strtoul(argv[3], NULL, 0), h = (uint32_t)strtoul(argv[4], NULL, 0);
    opts o; parse_opts(argc, argv, 6, &o);
    size_t bb = bcx_block_bytes(fmt), pitch = o.pitch ? o.pitch : (size_t)((w + 3) / 4) * bb, n;
    uint8_t *in = read_all(argv[5], &n), *out = malloc(bcx_out_size(fmt, w, h, o.e5)); if (!out) die("no memory");
    unsigned reps = 0; double t0 = now_s(), t;
    do { if (bcx_transcode(fmt, in, pitch, w, h, out, o.e5, o.quality)) die("transcode failed"); reps++; t = now_s(); } while (t - t0 < o.ms / 1000.0);
    printf("{\"fmt\": \"%#x\", \"out\": \"%s\", \"w\": %u, \"h\": %u, \"quality\": %d, \"reps\": %u, \"seconds\": %.4f, \"mpx_per_s\": %.2f}\n",
           fmt, bcx_kind_name(bcx_fmt_kind(fmt, o.e5)), w, h, o.quality, reps, t - t0, (double)w * h * reps / 1e6 / (t - t0));
    free(in); free(out);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) die("usage: bcx info|xcode|gen|eval|bench ... (see bcx.c)");
    if (!strcmp(argv[1], "xcode")) return cmd_xcode(argc, argv);
    if (!strcmp(argv[1], "gen")) return cmd_gen(argc, argv);
    if (!strcmp(argv[1], "eval")) return cmd_eval(argc, argv);
    if (!strcmp(argv[1], "bench")) return cmd_bench(argc, argv);
    if (!strcmp(argv[1], "info")) return cmd_info(argc, argv);
    die("unknown command");
    return 2;
}
