/* Mario Kart World, TOTK_OHOS_FLASH_DUMP (vk_draw.c, vk_flash_dump.inc): the verdict on a presented frame, from small
   copies of the frame before it, the frame itself and the frame after it, and which frames' pass copies are still needed.

   A frame F is a flash when its picture jumps against the frame before it and is back in the frame after it, as the
   race-start flashes do (mkw-play-rec3, user video: the whole picture red, a pale pink-white block over the left half,
   the picture blue, black with only a strip of the scene left; one frame each, the next one normal). Any of:
     VK_FD_DARK / VK_FD_BRIGHT  black_check's brightness rule (vk_draw.c): m, the mean of (R + G + B) / 3 at the 7 x 7
                                inner points of an 8 x 8 grid, against the running average of the frames before it: below
                                0.45 x average (dark), or above 1.6 x average and more than 35 above it (bright); and back
                                in the frame after it (dark: at least 0.75 x average, black_check's "back"; bright: at most
                                half way up again), the frame before not dark (bright) itself. black_check waits up to five
                                frames for "back"; here it is the next one (or, with span 2, the one after).
     VK_FD_SOLID                a large block of one colour. The picture in 8 x 8 cells; in the whole picture, its left,
                                right, top or bottom half, at least solid_frac (3/4) of the cells have one colour (each channel
                                of the cell's mean within solid_tol of the region's per-channel median) and no texture (the
                                deviation of (R + G + B) / 3 inside the cell at most cell_dev), and the region differs from the
                                frame before and from the frame after (the mean of |cell - cell'| over its cells and channels
                                above diff). 3/4, not more: the game's HUD, the kart, the driver's head and the minimap stay
                                drawn over such a block (review of the flash dump: the user video's red top is ~56 % high).
     VK_FD_HALF                 one half of the picture jumps for one frame while the other half stays: the half's mean
                                |cell - cell'| above half_jump (40) against the frame before and the frame after, the opposite
                                half's below max(half_still (16), a quarter of that). No colour rule: a pale or half-transparent
                                block over ~half the picture (the pink-white block at 48-52 % wide) that SOLID's 3/4 misses.
                                A camera move changes both halves; a cut is not back in the next frame.
     VK_FD_CAST                 the whole picture's colour cast (its mean colour minus that colour's grey) is more than cast
                                off the running cast of the frames before it (vk_fd_avg_step) and moves by more than cast in
                                a channel against both neighbours (the blue picture with the scene still visible; on the
                                user video's warm track the red sky and the pink-white + red frames move R by ~45 too).
                                The running cast keeps a normal frame between two flashes from being one.
   Values are 0..255 (the copies are RGBA8). With span 1 (default) two frames in a row of the same flash are not one;
   with span 2 (TOTK_OHOS_FLASH_DUMP_SPAN=2) frames F and F + 1 that both jump the same way against F - 1 and are both back
   in F + 2 are a flash of two frames (verdict on F, span 2). A frame that jumps but is not back (a cut, or a longer
   flash) is reported to the caller as a near miss (vk_fd_sched_final's miss).

   The schedule (vk_fd_sched): frames are begun in order (vk_fd_sched_begin: whether its passes are copied in full) and
   their final pictures read in order once the GPU has them (vk_fd_sched_final, which returns the frames judged then: the
   one before, or with span 2 the one two before). A frame's pass copies are needed while its own verdict is open (it may
   be dumped, with the frame before it as the reference) or while the next frame's is (as that one's reference);
   vk_fd_sched_needed. vk_fd_maybe is the verdict without the frame after: a frame it clears cannot become a flash, so the
   frame before it is free already.

   Also here, for the dump's writer: the kind of a verdict (per-kind quotas), vk_fd_odd (which pass copy changed for the
   flash frame only), and the display of a half-float copy (NaN magenta, infinity cyan, sRGB-encoded).
   Self-contained for the host tests (tools/sparse_selftest/t_flash.c). */
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { VK_FD_N = 8, VK_FD_CELLS = VK_FD_N * VK_FD_N, VK_FD_REGIONS = 5, VK_FD_HIST = 16 };
enum { VK_FD_DARK = 1, VK_FD_BRIGHT = 2, VK_FD_SOLID = 4, VK_FD_CAST = 8, VK_FD_HALF = 16 };
static const char *const vk_fd_region_name[VK_FD_REGIONS] = {"whole picture", "left half", "right half", "top half", "bottom half"};

typedef struct {
    float mean[VK_FD_CELLS][3];   /* each cell's mean R, G, B (row by row from the top left) */
    float dev[VK_FD_CELLS];       /* each cell's standard deviation of (R + G + B) / 3 */
    float bright;                 /* black_check's m */
    int ok;                       /* 0: the picture was smaller than 8 x 8 */
} vk_fd_grid;

typedef struct { float solid_tol, cell_dev, diff, cast, half_jump, half_still, solid_frac; int span; } vk_fd_params;
#define VK_FD_PARAMS_DEFAULT {16.f, 12.f, 24.f, 24.f, 40.f, 16.f, 0.75f, 1}

typedef struct {
    unsigned why;                 /* VK_FD_* */
    int span;                     /* 1, or 2: a flash of two frames */
    int region;                   /* VK_FD_SOLID: the first region that is one (whole, left, right, top, bottom) */
    float rgb[3];                 /* its colour */
    float diff_prev, diff_next;   /* VK_FD_SOLID: the region against the frame before / after */
    int half;                     /* VK_FD_HALF: the half that jumps (1..4) */
    float half_prev, half_next, still_prev, still_next;   /* VK_FD_HALF: that half's move, the opposite half's */
    float cast_prev, cast_next;   /* the colour cast's move against the frame before / after */
    float m, avg, m_next;         /* brightness of the frame, the average it was judged against, the next frame's */
} vk_fd_verdict;

/* An RGBA8 picture (pitch bytes a row) in 8 x 8 cells, every step-th pixel each way (1: all). */
static void vk_fd_grid_rgba8_step(const uint8_t *px, uint32_t w, uint32_t h, size_t pitch, uint32_t step, vk_fd_grid *g) {
    memset(g, 0, sizeof *g);
    if (!px || w < VK_FD_N || h < VK_FD_N) return;
    if (!step) step = 1;
    for (int cy = 0; cy < VK_FD_N; cy++) for (int cx = 0; cx < VK_FD_N; cx++) {
        uint32_t x0 = (uint32_t)((uint64_t)w * cx / VK_FD_N), x1 = (uint32_t)((uint64_t)w * (cx + 1) / VK_FD_N);
        uint32_t y0 = (uint32_t)((uint64_t)h * cy / VK_FD_N), y1 = (uint32_t)((uint64_t)h * (cy + 1) / VK_FD_N);
        uint64_t s[3] = {0, 0, 0}, l = 0, l2 = 0, n = 0;
        for (uint32_t y = y0; y < y1; y += step) {
            const uint8_t *p = px + (size_t)y * pitch + (size_t)x0 * 4;
            for (uint32_t x = x0; x < x1; x += step, p += 4 * step) {
                uint32_t v = (uint32_t)p[0] + p[1] + p[2];
                s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; l += v; l2 += (uint64_t)v * v; n++;
            }
        }
        int c = cy * VK_FD_N + cx;
        if (!n) continue;
        for (int k = 0; k < 3; k++) g->mean[c][k] = (float)((double)s[k] / (double)n);
        double mu = (double)l / (double)n, var = ((double)l2 / (double)n - mu * mu) / 9.0;   /* of (R + G + B) / 3 */
        g->dev[c] = (float)sqrt(var > 0 ? var : 0);
    }
    double b = 0;
    for (uint32_t gy = 1; gy < VK_FD_N; gy++) for (uint32_t gx = 1; gx < VK_FD_N; gx++) {
        const uint8_t *p = px + (size_t)(h * gy / VK_FD_N) * pitch + (size_t)(w * gx / VK_FD_N) * 4;
        b += (p[0] + p[1] + p[2]) / 3.0;
    }
    g->bright = (float)(b / 49); g->ok = 1;
}
static void vk_fd_grid_rgba8(const uint8_t *px, uint32_t w, uint32_t h, size_t pitch, vk_fd_grid *g) { vk_fd_grid_rgba8_step(px, w, h, pitch, 1, g); }

static uint64_t vk_fd_region_cells(int r) {
    uint64_t m = 0;
    for (int c = 0; c < VK_FD_CELLS; c++) {
        int x = c % VK_FD_N, y = c / VK_FD_N;
        if (r == 0 || (r == 1 && x < VK_FD_N / 2) || (r == 2 && x >= VK_FD_N / 2) || (r == 3 && y < VK_FD_N / 2) || (r == 4 && y >= VK_FD_N / 2)) m |= 1ull << c;
    }
    return m;
}
static int vk_fd_opposite(int r) { return r == 1 ? 2 : r == 2 ? 1 : r == 3 ? 4 : r == 4 ? 3 : 0; }

/* 1 when at least solid_frac of the region's cells have one colour and no texture; rgb: the region's median colour */
static int vk_fd_solid(const vk_fd_grid *g, int r, const vk_fd_params *p, float rgb[3]) {
    uint64_t m = vk_fd_region_cells(r);
    float v[3][VK_FD_CELLS], med[3]; int n = 0;
    for (int c = 0; c < VK_FD_CELLS; c++) if (m >> c & 1) { for (int k = 0; k < 3; k++) v[k][n] = g->mean[c][k]; n++; }
    if (!g->ok || !n) return 0;
    for (int k = 0; k < 3; k++) {   /* insertion sort: at most 64 */
        for (int i = 1; i < n; i++) { float t = v[k][i]; int j = i; while (j > 0 && v[k][j - 1] > t) { v[k][j] = v[k][j - 1]; j--; } v[k][j] = t; }
        med[k] = v[k][n / 2];
    }
    int match = 0;
    for (int c = 0; c < VK_FD_CELLS; c++) if (m >> c & 1) {
        int ok = g->dev[c] <= p->cell_dev;
        for (int k = 0; k < 3 && ok; k++) ok = fabsf(g->mean[c][k] - med[k]) <= p->solid_tol;
        match += ok;
    }
    if (rgb) for (int k = 0; k < 3; k++) rgb[k] = med[k];
    return (float)match >= p->solid_frac * (float)n - 1e-3f;
}

/* the mean |cell - cell'| over the region's cells and the three channels */
static float vk_fd_diff(const vk_fd_grid *a, const vk_fd_grid *b, int r) {
    uint64_t m = vk_fd_region_cells(r); double s = 0; int n = 0;
    for (int c = 0; c < VK_FD_CELLS; c++) if (m >> c & 1) { for (int k = 0; k < 3; k++) s += fabs((double)a->mean[c][k] - b->mean[c][k]); n++; }
    return n ? (float)(s / (3.0 * n)) : 0.f;
}

/* VK_FD_HALF: the half (1..4) of cur that jumps against prev (and next, when given) while its opposite half stays; 0: none.
   j / s (may be NULL): the half's move and the opposite half's, against prev [0] and next [1]. */
static int vk_fd_half(const vk_fd_grid *prev, const vk_fd_grid *cur, const vk_fd_grid *next, const vk_fd_params *p, float j[2], float s[2]) {
    int best = 0; float best_j = 0, bj[2] = {0, 0}, bs[2] = {0, 0};
    for (int r = 1; r <= 4; r++) {
        int o = vk_fd_opposite(r);
        float jp = vk_fd_diff(cur, prev, r), sp = vk_fd_diff(cur, prev, o);
        float jn = next ? vk_fd_diff(cur, next, r) : jp, sn = next ? vk_fd_diff(cur, next, o) : sp;
        if (jp <= p->half_jump || jn <= p->half_jump) continue;
        if (sp >= fmaxf(p->half_still, jp * 0.25f) || sn >= fmaxf(p->half_still, jn * 0.25f)) continue;
        float m = fminf(jp, jn);
        if (m > best_j) { best = r; best_j = m; bj[0] = jp; bj[1] = jn; bs[0] = sp; bs[1] = sn; }
    }
    if (j) { j[0] = bj[0]; j[1] = bj[1]; }
    if (s) { s[0] = bs[0]; s[1] = bs[1]; }
    return best;
}

/* the whole picture's colour cast: its mean colour minus that colour's grey */
static void vk_fd_cast_of(const vk_fd_grid *g, float out[3]) {
    double s[3] = {0, 0, 0};
    for (int c = 0; c < VK_FD_CELLS; c++) for (int k = 0; k < 3; k++) s[k] += g->mean[c][k];
    double grey = (s[0] + s[1] + s[2]) / 3;
    for (int k = 0; k < 3; k++) out[k] = (float)((s[k] - grey) / VK_FD_CELLS);
}
static float vk_fd_cast_dist(const float a[3], const float b[3]) {
    float mx = 0; for (int k = 0; k < 3; k++) { float d = fabsf(a[k] - b[k]); if (d > mx) mx = d; } return mx;
}
/* the largest channel move of the colour cast between two pictures */
static float vk_fd_cast_move(const vk_fd_grid *a, const vk_fd_grid *b) { float ca[3], cb[3]; vk_fd_cast_of(a, ca); vk_fd_cast_of(b, cb); return vk_fd_cast_dist(ca, cb); }

static int vk_fd_is_dark(double m, double avg) { return avg > 6 && m < avg * 0.45; }
static int vk_fd_is_bright(double m, double avg) { return avg > 6 && m > avg * 1.6 && m - avg > 35; }

/* What a frame is judged against: black_check's running brightness average and, the same way, a running colour cast.
   vk_fd_avg_step returns the values before the frame, then takes it in. Brightness as black_check: a bright frame counts a
   tenth, a dark one not at all until it has stayed dark for more than five frames (a fade). Cast: a frame whose cast is
   more than `cast` off the average is not taken until the cast has stayed off for more than five frames (a cut to another
   place), so a normal frame between two flashes still has the normal cast to be judged against. */
typedef struct { double avg; float cast[3]; int cast_ok; } vk_fd_ref;
typedef struct { vk_fd_ref r; int dark_run, cast_run; float cast_tol; } vk_fd_avg;
static void vk_fd_avg_init(vk_fd_avg *a, float cast_tol) { memset(a, 0, sizeof *a); a->r.avg = -1; a->cast_tol = cast_tol; }
static vk_fd_ref vk_fd_avg_step(vk_fd_avg *a, const vk_fd_grid *g) {
    vk_fd_ref before = a->r;
    double m = g->bright;
    if (a->r.avg < 0) a->r.avg = m;
    else if (vk_fd_is_bright(m, a->r.avg)) { a->r.avg = a->r.avg * 0.9 + m * 0.1; a->dark_run = 0; }
    else if (vk_fd_is_dark(m, a->r.avg)) { if (++a->dark_run > 5) { a->r.avg = m; a->dark_run = 0; } }
    else { a->r.avg = a->r.avg * 0.75 + m * 0.25; a->dark_run = 0; }
    float c[3]; vk_fd_cast_of(g, c);
    if (!a->r.cast_ok) { memcpy(a->r.cast, c, sizeof c); a->r.cast_ok = 1; }
    else if (vk_fd_cast_dist(c, a->r.cast) > a->cast_tol) { if (++a->cast_run > 5) { memcpy(a->r.cast, c, sizeof c); a->cast_run = 0; } }
    else { for (int k = 0; k < 3; k++) a->r.cast[k] = a->r.cast[k] * 0.75f + c[k] * 0.25f; a->cast_run = 0; }
    return before;
}

/* The verdict without the frame after: 0 means cur cannot be a flash, whatever comes after it. */
static unsigned vk_fd_maybe(const vk_fd_grid *prev, const vk_fd_grid *cur, const vk_fd_ref *ref, const vk_fd_params *p) {
    if (!prev->ok || !cur->ok) return 0;
    unsigned why = 0;
    if (vk_fd_is_dark(cur->bright, ref->avg) && !vk_fd_is_dark(prev->bright, ref->avg)) why |= VK_FD_DARK;
    if (vk_fd_is_bright(cur->bright, ref->avg) && !vk_fd_is_bright(prev->bright, ref->avg)) why |= VK_FD_BRIGHT;
    for (int r = 0; r < VK_FD_REGIONS; r++) if (vk_fd_solid(cur, r, p, NULL) && vk_fd_diff(cur, prev, r) > p->diff) { why |= VK_FD_SOLID; break; }
    if (vk_fd_half(prev, cur, NULL, p, NULL, NULL)) why |= VK_FD_HALF;
    float c[3]; vk_fd_cast_of(cur, c);
    if (ref->cast_ok && vk_fd_cast_dist(c, ref->cast) > p->cast && vk_fd_cast_move(cur, prev) > p->cast) why |= VK_FD_CAST;
    return why;
}

/* The verdict on cur (VK_FD_* bits, 0: not a flash); v (may be NULL) gets the numbers. */
static unsigned vk_fd_judge(const vk_fd_grid *prev, const vk_fd_grid *cur, const vk_fd_grid *next, const vk_fd_ref *ref, const vk_fd_params *p, vk_fd_verdict *v) {
    vk_fd_verdict t; memset(&t, 0, sizeof t); t.region = -1; t.span = 1;
    if (!prev->ok || !cur->ok || !next->ok) { if (v) *v = t; return 0; }
    double avg = ref->avg;
    t.m = cur->bright; t.avg = (float)avg; t.m_next = next->bright;
    /* a jump: the frame before is not dark (bright) itself (the second frame of two dark ones is no flash of its own) */
    if (vk_fd_is_dark(cur->bright, avg) && !vk_fd_is_dark(prev->bright, avg) && next->bright >= avg * 0.75) t.why |= VK_FD_DARK;
    if (vk_fd_is_bright(cur->bright, avg) && !vk_fd_is_bright(prev->bright, avg) && next->bright <= avg + 0.5 * (cur->bright - avg)) t.why |= VK_FD_BRIGHT;
    for (int r = 0; r < VK_FD_REGIONS; r++) {
        float rgb[3];
        if (!vk_fd_solid(cur, r, p, rgb)) continue;
        float dp = vk_fd_diff(cur, prev, r), dn = vk_fd_diff(cur, next, r);
        if (dp > p->diff && dn > p->diff) { t.why |= VK_FD_SOLID; t.region = r; memcpy(t.rgb, rgb, sizeof rgb); t.diff_prev = dp; t.diff_next = dn; break; }
    }
    { float j[2], s[2]; int h = vk_fd_half(prev, cur, next, p, j, s);
      if (h) { t.why |= VK_FD_HALF; t.half = h; t.half_prev = j[0]; t.half_next = j[1]; t.still_prev = s[0]; t.still_next = s[1]; } }
    float c[3]; vk_fd_cast_of(cur, c);
    t.cast_prev = vk_fd_cast_move(cur, prev); t.cast_next = vk_fd_cast_move(cur, next);
    if (ref->cast_ok && vk_fd_cast_dist(c, ref->cast) > p->cast && t.cast_prev > p->cast && t.cast_next > p->cast) t.why |= VK_FD_CAST;
    if (v) *v = t;
    return t.why;
}

/* The kind of a verdict, for the per-kind quotas of the dumps: a dark block or a dark picture is "black" (rec3 had one
   every ~15 frames; it must not use up the dumps the red, pink and blue ones need). */
enum { VK_FD_K_BLACK, VK_FD_K_BLOCK, VK_FD_K_HALF, VK_FD_K_CAST, VK_FD_K_BRIGHT, VK_FD_KINDS };
static const char *const vk_fd_kind_name[VK_FD_KINDS] = {"black", "block", "half", "cast", "bright"};
static int vk_fd_kind(const vk_fd_verdict *v) {
    if (v->why & VK_FD_SOLID) return fmaxf(v->rgb[0], fmaxf(v->rgb[1], v->rgb[2])) < 48 ? VK_FD_K_BLACK : VK_FD_K_BLOCK;
    if (v->why & VK_FD_HALF) return VK_FD_K_HALF;
    if (v->why & VK_FD_DARK) return VK_FD_K_BLACK;
    if (v->why & VK_FD_CAST) return VK_FD_K_CAST;
    return VK_FD_K_BRIGHT;
}

static int vk_fd_verdict_text(const vk_fd_verdict *v, char *out, size_t n) {
    int k = 0; out[0] = 0;
    #define VK_FD_PUT(...) do { if (k >= 0 && (size_t)k < n) k += snprintf(out + k, n - (size_t)k, __VA_ARGS__); } while (0)
    if (v->span > 1) VK_FD_PUT("two frames: ");
    int k0 = k;
    if (v->why & VK_FD_DARK) VK_FD_PUT("%sdark (brightness %.1f, average before it %.1f, next frame %.1f)", k > k0 ? "; " : "", v->m, v->avg, v->m_next);
    if (v->why & VK_FD_BRIGHT) VK_FD_PUT("%sbright (brightness %.1f, average before it %.1f, next frame %.1f)", k > k0 ? "; " : "", v->m, v->avg, v->m_next);
    if (v->why & VK_FD_SOLID) VK_FD_PUT("%ssolid %s rgb(%.0f,%.0f,%.0f), differs from the frame before by %.1f and from the frame after by %.1f",
                                        k > k0 ? "; " : "", v->region >= 0 && v->region < VK_FD_REGIONS ? vk_fd_region_name[v->region] : "?", v->rgb[0], v->rgb[1], v->rgb[2], v->diff_prev, v->diff_next);
    if (v->why & VK_FD_HALF) VK_FD_PUT("%s%s jumps by %.1f / %.1f against the frame before / after while the %s moves %.1f / %.1f", k > k0 ? "; " : "",
                                       v->half >= 1 && v->half <= 4 ? vk_fd_region_name[v->half] : "?", v->half_prev, v->half_next,
                                       v->half >= 1 && v->half <= 4 ? vk_fd_region_name[vk_fd_opposite(v->half)] : "?", v->still_prev, v->still_next);
    if (v->why & VK_FD_CAST) VK_FD_PUT("%scolour cast moved by %.1f against the frame before and %.1f against the frame after", k > k0 ? "; " : "", v->cast_prev, v->cast_next);
    #undef VK_FD_PUT
    return k;
}

/* A pass copy of the flash frame (b) against the same copy in the frame before (a) and after (c): 1 when it changed for
   the flash frame only, in the whole picture or a half: |b - a| and |b - c| above p->diff, |a - c| under half the smaller.
   The first such copy in pass order is where the flash starts (camera moves change every copy against a and c alike).
   region / d (may be NULL): the region, and |b - a|, |b - c|, |a - c| there. */
static int vk_fd_odd(const vk_fd_grid *a, const vk_fd_grid *b, const vk_fd_grid *c, const vk_fd_params *p, int *region, float d[3]) {
    int best = -1; float bm = 0, bd[3] = {0, 0, 0};
    if (a->ok && b->ok && c->ok) for (int r = 0; r < VK_FD_REGIONS; r++) {
        float ba = vk_fd_diff(b, a, r), bc = vk_fd_diff(b, c, r), ac = vk_fd_diff(a, c, r), m = fminf(ba, bc);
        if (m > p->diff && ac < 0.5f * m && m - ac > bm) { best = r; bm = m - ac; bd[0] = ba; bd[1] = bc; bd[2] = ac; }
    }
    if (region) *region = best;
    if (d) memcpy(d, bd, sizeof bd);
    return best >= 0;
}

/* ---------- half-float copies (float targets, the F16 atlas): what they show ---------- */
static float vk_fd_half_float(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = h >> 10 & 31, m = h & 1023, u;
    if (e == 31) u = s | 0x7f800000u | m << 13;                       /* infinity, NaN */
    else if (e) u = s | (e + 112) << 23 | m << 13;
    else if (!m) u = s;
    else { e = 113; while (!(m & 1024)) { m <<= 1; e--; } u = s | e << 23 | (m & 1023) << 13; }   /* subnormal */
    float f; memcpy(&f, &u, 4); return f;
}
static uint8_t vk_fd_srgb8(float x) {   /* linear 0..1 to sRGB-encoded 0..255 */
    static uint8_t lut[4097]; static int ready;
    if (!ready) {
        for (int i = 0; i <= 4096; i++) { double l = i / 4096.0, e = l <= 0.0031308 ? 12.92 * l : 1.055 * pow(l, 1 / 2.4) - 0.055; lut[i] = (uint8_t)(e * 255 + 0.5); }
        ready = 1;
    }
    if (!(x > 0)) return 0;
    if (x >= 1) return 255;
    return lut[(int)(x * 4096 + 0.5f)];
}
/* An RGBA16F picture as RGBA8 to look at: NaN in a shown channel magenta, infinity cyan (counted), the rest clamped to
   0..1 and sRGB-encoded; nch 1: grey, 2: red-green; alpha opaque. */
static void vk_fd_f16_rgba8(const uint16_t *src, uint32_t w, uint32_t h, int nch, uint8_t *dst, uint64_t *nan, uint64_t *inf) {
    for (size_t i = 0; i < (size_t)w * h; i++) {
        float c[3]; int bad = 0, big = 0;
        for (int k = 0; k < 3; k++) {
            int ch = nch == 1 ? 0 : (nch == 2 && k == 2) ? -1 : k;
            c[k] = ch < 0 ? 0.f : vk_fd_half_float(src[i * 4 + (size_t)ch]);
            if (c[k] != c[k]) bad = 1; else if (isinf(c[k])) big = 1;
        }
        uint8_t *d = dst + i * 4;
        if (bad) { d[0] = 255; d[1] = 0; d[2] = 255; if (nan) (*nan)++; }
        else if (big) { d[0] = 0; d[1] = 255; d[2] = 255; if (inf) (*inf)++; }
        else for (int k = 0; k < 3; k++) d[k] = vk_fd_srgb8(c[k]);
        d[3] = 255;
    }
}

/* ---------- the schedule ---------- */
typedef struct {
    uint64_t frame;      /* 0: empty (frame numbers start at 1) */
    uint8_t captured;    /* its passes are copied (from the frame's start) */
    uint8_t processed;   /* its final picture was read, or it has none */
    uint8_t decided;     /* its own verdict is known, or cannot be had, or is not wanted */
    uint8_t pending2;    /* span 2: not back in the next frame, which jumped the same way: judged at the frame after that */
    unsigned maybe;      /* vk_fd_maybe against the frame before it */
    vk_fd_ref ref;       /* the averages it is judged against */
    vk_fd_grid g;        /* its final picture (g.ok 0: none) */
} vk_fd_rec;
typedef struct {
    vk_fd_params p;
    vk_fd_avg avg;
    uint64_t first, last;   /* frames that may be judged */
    vk_fd_rec r[VK_FD_HIST];
} vk_fd_sched;

static void vk_fd_sched_init(vk_fd_sched *s, uint64_t first, uint64_t last, const vk_fd_params *p) {
    memset(s, 0, sizeof *s); s->first = first; s->last = last;
    if (p) s->p = *p; else { vk_fd_params d = VK_FD_PARAMS_DEFAULT; s->p = d; }
    if (s->p.span < 1) s->p.span = 1;
    if (s->p.span > 2) s->p.span = 2;
    vk_fd_avg_init(&s->avg, s->p.cast);
}
static vk_fd_rec *vk_fd_rec_of(vk_fd_sched *s, uint64_t f) { vk_fd_rec *r = &s->r[f % VK_FD_HIST]; return f && r->frame == f ? r : NULL; }
static const vk_fd_rec *vk_fd_rec_get(const vk_fd_sched *s, uint64_t f) { const vk_fd_rec *r = &s->r[f % VK_FD_HIST]; return f && r->frame == f ? r : NULL; }
/* frame f starts being recorded; captured: its passes will be copied */
static void vk_fd_sched_begin(vk_fd_sched *s, uint64_t f, int captured) {
    vk_fd_rec *r = &s->r[f % VK_FD_HIST]; memset(r, 0, sizeof *r); r->frame = f; r->captured = (uint8_t)!!captured;
}
/* frame f's copies were not taken at all: neither dumped nor a reference */
static void vk_fd_sched_lost(vk_fd_sched *s, uint64_t f) { vk_fd_rec *r = vk_fd_rec_of(s, f); if (r) r->captured = 0; }
/* Frame f's final picture (frames in order; g NULL or not ok: none). The frames judged a flash now go to judged[] with
   their verdicts in v[] (at most 2; the return value is how many): f - 1, or with span 2 f - 2. *miss (may be NULL): a frame
   that jumped (bits in *miss_bits) but is not back in the frame after, 0 if none. */
static int vk_fd_sched_final(vk_fd_sched *s, uint64_t f, const vk_fd_grid *g, uint64_t judged[2], vk_fd_verdict v[2], uint64_t *miss, unsigned *miss_bits) {
    vk_fd_rec *r = vk_fd_rec_of(s, f);
    if (!r) { vk_fd_sched_begin(s, f, 0); r = vk_fd_rec_of(s, f); }
    vk_fd_rec *pr = f > 1 ? vk_fd_rec_of(s, f - 1) : NULL, *pp = f > 2 ? vk_fd_rec_of(s, f - 2) : NULL;
    int nj = 0;
    if (miss) *miss = 0;
    if (miss_bits) *miss_bits = 0;
    r->processed = 1;
    if (g && g->ok) {
        r->g = *g;
        r->ref = vk_fd_avg_step(&s->avg, g);
        r->maybe = pr && pr->g.ok ? vk_fd_maybe(&pr->g, g, &r->ref, &s->p) : 0;
    }
    if (!r->maybe || f < s->first || f > s->last) r->decided = 1;
    /* span 2: f - 2 and f - 1 jumped the same way against f - 3; both back in f? */
    if (pp && pp->pending2 && !pp->decided) {
        vk_fd_rec *p3 = f > 3 ? vk_fd_rec_of(s, f - 3) : NULL;
        if (p3 && p3->g.ok && pr && pr->g.ok && r->g.ok && vk_fd_judge(&p3->g, &pp->g, &r->g, &pp->ref, &s->p, &v[nj]) &&
            vk_fd_judge(&p3->g, &pr->g, &r->g, &pp->ref, &s->p, NULL)) { v[nj].span = 2; judged[nj++] = f - 2; }
        else if (miss && !*miss) { *miss = f - 2; if (miss_bits) *miss_bits = pp->maybe; }
        pp->decided = 1;
    }
    /* one frame: f - 1 jumped against f - 2 and is back in f */
    if (pr && !pr->decided && !pr->pending2) {
        if (pr->maybe && r->g.ok && pp && pp->g.ok) {
            if (vk_fd_judge(&pp->g, &pr->g, &r->g, &pr->ref, &s->p, &v[nj])) judged[nj++] = f - 1;
            else if (s->p.span >= 2 && (vk_fd_maybe(&pp->g, &r->g, &pr->ref, &s->p) & pr->maybe)) pr->pending2 = 1;   /* f jumped the same way: wait for f + 1 */
            else if (miss && !*miss) { *miss = f - 1; if (miss_bits) *miss_bits = pr->maybe; }
        }
        if (!pr->pending2) pr->decided = 1;
    }
    return nj;
}
/* 1 while frame f's pass copies may still be dumped: as the flash itself or as the reference of the frame after it */
static int vk_fd_sched_needed(const vk_fd_sched *s, uint64_t f) {
    const vk_fd_rec *r = vk_fd_rec_get(s, f);
    if (!r || !r->captured) return 0;
    const vk_fd_rec *pr = f > 1 ? vk_fd_rec_get(s, f - 1) : NULL, *nx = vk_fd_rec_get(s, f + 1);
    int self = f >= s->first && f <= s->last && pr && pr->captured && (!r->processed || (r->maybe && !r->decided));
    int ref = f + 1 >= s->first && f + 1 <= s->last && (!nx || (nx->captured && (!nx->processed || (nx->maybe && !nx->decided))));
    return self || ref;
}
