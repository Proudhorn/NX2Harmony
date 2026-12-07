/* libbcx-hq only: the per-block best-of for the ETC2 classes (../bcpack_build.py, SW5 offline BC pack).

   The pack's ETC2 must never be worse than what the phone makes live (TOTK_OHOS_ETC_QUALITY 0). The full-search encoder
   (etcpak + ../etcpak-full-search.patch, ETCPAK_FULL_SEARCH) picks planar / ETC1 / T-H by etcpak's luma-weighted error, which is blind to
   chroma, so on some blocks it loses to the phone's quality-0 block. The builder therefore encodes every slice with
   several encoders (the candidates: hq quality 1 first, then the phone's quality 0 from libbcx-sse41, optionally stock
   quality 1) and bcx_best_of keeps, block by block, the candidate whose decode is closest to the BC decode:
     reference  the phone's own BC decode (nvn_bc_decode, as vk_res.c etc_band: per band of 32 texel rows, w x hh texels
                into a row of pw = ceil4(w) texels; R, G, B, A bytes). etc_band then swaps R / B for etcpak (BGRA) and pads
                the edge; neither matters here: the ETC2 decode below gives R, G, B in that order, and only texels inside
                the w x h image are counted (the padding texels are never sampled, and counting them could trade a
                visible texel for an invisible one).
     decode     bcx's own ETC2 / EAC decoder (bcx.c etc2_rgb, eac_a: the code of `bcx eval` and of the GPU
                check's etc2eval, which matched SwiftShader texel for texel), #included below unchanged.
     error      integer squared error over R, G, B and A (ETC2 RGBA8; RGB only for ETC2 RGB8), in-image texels only. The
                EAC alpha half is the same code in every candidate (ProcessAlpha_ETC2 does not depend on the quality), so
                in practice the choice is by RGB error; if the alpha halves do differ the whole 16-byte blocks are
                compared by that same RGB + A error, and the block is counted (st[BO_ST_ALPHA_DIFF]).
     ties       the lowest candidate index wins: candidate 0 (hq) on a tie.
   Every block written is one of the candidates' blocks, unchanged: valid ETC2 whatever the candidate. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define main bestof_cli_main_unused   /* bcx.c's CLI is not used: only its decoder; the name is not exported (libbcx.map) */
#include "bcx.c"
#undef main

extern int nvn_bc_decode(uint32_t nvn_fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint8_t *dst, size_t dpitch);
extern int vk_fmt_bc_etc(int f);

#define BO_MAXC 4
#define BO_BAND 32u              /* texel rows a band, as etc_band */
enum {
    BO_ST_PICK = 0,              /* [0, 4): blocks taken from candidate k (a strict win over every lower index) */
    BO_ST_SE = 4,                /* [4, 8): RGB + A squared error of candidate k over the slice */
    BO_ST_SE_BEST = 8,           /* the same for the blocks kept */
    BO_ST_ALPHA_DIFF = 9,        /* blocks whose EAC alpha halves differ between candidates */
    BO_ST_BLOCKS = 10,           /* blocks */
    BO_ST_ALL_SAME = 11,         /* blocks where every candidate wrote the same bytes */
    BO_ST_SE_RGB_BEST = 12,      /* RGB squared error of the blocks kept */
    BO_ST_SE_A_BEST = 13,        /* A squared error of the blocks kept */
    BO_ST_TEXELS = 14,           /* in-image texels */
    BO_ST_N = 16
};
#define BO_MIN(a, b) ((a) < (b) ? (a) : (b))

int bcx_bestof_abi(void) { return 1 << 8 | BO_ST_N; }   /* version 1, stats array length */

/* one candidate block against the reference texels r (row pitch rp texels), nx x ny of them inside the image */
static void blk_se(const uint8_t *r, size_t rp, uint32_t nx, uint32_t ny, const uint8_t *eb, int rgba, uint64_t *se_rgb, uint64_t *se_a) {
    uint8_t rgb[16][3], a[16];
    etc2_rgb(eb + (rgba ? 8 : 0), rgb);
    if (rgba) eac_a(eb, a);
    uint64_t s = 0, t = 0;
    for (uint32_t y = 0; y < ny; y++) for (uint32_t x = 0; x < nx; x++) {
        const uint8_t *p = r + (y * rp + x) * 4, *q = rgb[y * 4 + x];
        int d0 = (int)p[0] - q[0], d1 = (int)p[1] - q[1], d2 = (int)p[2] - q[2];
        s += (uint64_t)(d0 * d0 + d1 * d1 + d2 * d2);
        if (rgba) { int d3 = (int)p[3] - a[y * 4 + x]; t += (uint64_t)(d3 * d3); }
    }
    *se_rgb = s; *se_a = t;
}

/* w x h texels of BC block rows at src (row pitch `pitch`) in NVN format fmt (an ETC2 class); cand[0..n-1]: n complete
   ETC2 payloads of that slice (bcx_out_size bytes each, block rows of ceil(w/4) blocks). out (may be cand[0]): per block
   the best candidate's bytes. st: BO_ST_N counters, added to (the caller zeroes them). 0 on success, -1 on bad arguments
   or a BC decode failure. */
int bcx_best_of(uint32_t fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, const uint8_t *const *cand, int n, uint8_t *out, uint64_t *st) {
    int kind = vk_fmt_bc_etc((int)fmt);
    if (kind < 0 || !src || !cand || !out || !st || n < 1 || n > BO_MAXC || !w || !h) return -1;
    for (int k = 0; k < n; k++) if (!cand[k]) return -1;
    int rgba = kind == 1;
    size_t bb = rgba ? 16 : 8;
    uint32_t pw = (w + 3) & ~3u, ph = (h + 3) & ~3u, bw = pw / 4;
    uint8_t *ref = malloc((size_t)pw * BO_BAND * 4);
    if (!ref) return -1;
    for (uint32_t y0 = 0; y0 < ph; y0 += BO_BAND) {
        uint32_t bh = BO_MIN(BO_BAND, ph - y0), hh = BO_MIN(bh, h - y0);
        if (nvn_bc_decode(fmt, src + (size_t)(y0 / 4) * pitch, pitch, w, hh, ref, (size_t)pw * 4)) { free(ref); return -1; }
        for (uint32_t by = 0; by < bh / 4; by++) for (uint32_t bx = 0; bx < bw; bx++) {
            size_t off = ((size_t)(y0 / 4 + by) * bw + bx) * bb;
            uint32_t nx = BO_MIN(4u, w - bx * 4), ny = BO_MIN(4u, hh - by * 4);
            const uint8_t *r = ref + ((size_t)by * 4 * pw + (size_t)bx * 4) * 4;
            uint64_t sr[BO_MAXC], sa[BO_MAXC];
            int same = 1, adiff = 0, best = 0;
            blk_se(r, pw, nx, ny, cand[0] + off, rgba, &sr[0], &sa[0]);
            for (int k = 1; k < n; k++) {
                if (!memcmp(cand[k] + off, cand[0] + off, bb)) { sr[k] = sr[0]; sa[k] = sa[0]; continue; }
                same = 0;
                if (rgba && memcmp(cand[k] + off, cand[0] + off, 8)) adiff = 1;
                blk_se(r, pw, nx, ny, cand[k] + off, rgba, &sr[k], &sa[k]);
            }
            for (int k = 1; k < n; k++) if (sr[k] + sa[k] < sr[best] + sa[best]) best = k;   /* strict: a tie keeps the lower index */
            if (out + off != cand[best] + off) memcpy(out + off, cand[best] + off, bb);
            st[BO_ST_PICK + best]++;
            for (int k = 0; k < n; k++) st[BO_ST_SE + k] += sr[k] + sa[k];
            st[BO_ST_SE_BEST] += sr[best] + sa[best];
            st[BO_ST_SE_RGB_BEST] += sr[best];
            st[BO_ST_SE_A_BEST] += sa[best];
            st[BO_ST_ALPHA_DIFF] += (uint64_t)adiff;
            st[BO_ST_ALL_SAME] += (uint64_t)same;
            st[BO_ST_BLOCKS]++;
            st[BO_ST_TEXELS] += (uint64_t)nx * ny;
        }
    }
    free(ref);
    return 0;
}

/* the RGB and A squared error of one ETC2 payload of the slice against the BC decode, in-image texels (the checks use it
   on the pack's payload and on each candidate). se[0] RGB, se[1] A (0 for ETC2 RGB8). 0 on success. */
int bcx_etc2_se(uint32_t fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, const uint8_t *pay, uint64_t *se) {
    int kind = vk_fmt_bc_etc((int)fmt);
    if (kind < 0 || !src || !pay || !se || !w || !h) return -1;
    int rgba = kind == 1;
    size_t bb = rgba ? 16 : 8;
    uint32_t bw = (w + 3) / 4, bhn = (h + 3) / 4;
    uint8_t *ref = malloc((size_t)w * h * 4);
    if (!ref) return -1;
    if (nvn_bc_decode(fmt, src, pitch, w, h, ref, (size_t)w * 4)) { free(ref); return -1; }
    uint64_t s = 0, t = 0;
    for (uint32_t by = 0; by < bhn; by++) for (uint32_t bx = 0; bx < bw; bx++) {
        uint64_t a, b;
        blk_se(ref + ((size_t)by * 4 * w + (size_t)bx * 4) * 4, w, BO_MIN(4u, w - bx * 4), BO_MIN(4u, h - by * 4), pay + ((size_t)by * bw + bx) * bb, rgba, &a, &b);
        s += a; t += b;
    }
    free(ref);
    se[0] = s; se[1] = t;
    return 0;
}
