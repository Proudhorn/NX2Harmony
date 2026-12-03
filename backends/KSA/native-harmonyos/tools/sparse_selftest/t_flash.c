/* T11: TOTK_OHOS_FLASH_DUMP's verdict and schedule (overlay android/gfx/vk_flash_detect.h; vk_flash_dump.inc uses it on
   1/4-size copies of the presented picture). Synthetic RGBA8 pictures: a race-like scene (sky gradient, a textured ground
   with moving road lines, buildings, a kart, the game's HUD in the bottom corners) that moves a little every frame, and
   the flashes of mkw-play-rec3's user video drawn over it for one frame: the whole picture red, a pale pink-white block
   over the left 58 %, the top two thirds red, the picture light blue with faint streaks, black with only a strip of the
   scene, the scene tinted blue, the scene darkened; and the geometry measured on the user video (review of the flash dump,
   item 3): the pink-white block 48 / 50 / 52 % wide, red over the top 56 % with the kart, the driver's head and the
   minimap drawn over it, a half-transparent pale block over the left half, on a warm track too.
   Items: T11.1 normal scenes; T11.2 each flash; T11.3 no false verdicts (fade, cut, loading, held white, a fast pan, two
   frames of red with span 1: a near miss instead); T11.4 sizes; T11.5 / T11.6 the ring schedule (finals one / two frames
   late); T11.7 vk_fd_maybe frees the frames around normal play; T11.8 the user video's geometry and a warm track;
   T11.9 span 2 (flashes of two frames, the schedule keeps their frames); T11.10 kinds (per-kind quotas);
   T11.11 vk_fd_odd (the pass copy that changed for the flash frame only); T11.12 half-float copies (NaN, infinity). */
#include "selftest.h"
#include "vk_flash_detect.h"

typedef struct { uint32_t w, h; uint8_t *px; } pic;
static pic pic_new(uint32_t w, uint32_t h) { pic p = {w, h, calloc((size_t)w * h, 4)}; return p; }
static void pic_free(pic *p) { free(p->px); p->px = NULL; }
static uint8_t clamp8(double v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5); }
static void put(pic *p, uint32_t x, uint32_t y, double r, double g, double b) { uint8_t *q = p->px + ((size_t)y * p->w + x) * 4; q[0] = clamp8(r); q[1] = clamp8(g); q[2] = clamp8(b); q[3] = 255; }
static void blend(pic *p, uint32_t x, uint32_t y, double r, double g, double b, double a) {
    uint8_t *q = p->px + ((size_t)y * p->w + x) * 4; q[0] = clamp8(q[0] * (1 - a) + r * a); q[1] = clamp8(q[1] * (1 - a) + g * a); q[2] = clamp8(q[2] * (1 - a) + b * a);
}
static uint32_t hash32(uint32_t x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16; return x; }

/* the game's HUD: coins and lap at the bottom left, the place at the bottom right (drawn over everything, flashes too) */
static void hud(pic *p) {
    for (uint32_t y = p->h * 86 / 100; y < p->h * 95 / 100; y++) {
        for (uint32_t x = p->w * 3 / 100; x < p->w * 14 / 100; x++) put(p, x, y, 30, 30, 40);
        for (uint32_t x = p->w * 88 / 100; x < p->w * 97 / 100; x++) put(p, x, y, 240, 190, 30);
    }
}
static double g_warm[3] = {1, 1, 1};   /* the track's light (T11.8: a warm one) */
static int g_pan = 1;                  /* camera speed */
/* the scene at time t (the camera moves sideways a little; light: overall brightness factor; k: a tint) */
static void scene(pic *p, int t, double light, double kr, double kg, double kb) {
    uint32_t horizon = p->h * 42 / 100;
    t *= g_pan;
    for (uint32_t y = 0; y < p->h; y++) for (uint32_t x = 0; x < p->w; x++) {
        double r, g, b, fx = (double)x / p->w, fy = (double)y / p->h;
        uint32_t n = hash32((x + (uint32_t)t * 3) * 7919u ^ y * 104729u);
        if (y < horizon) {   /* sky: blue at the top to pale at the horizon, a few clouds */
            double k = (double)y / horizon; r = 80 + 100 * k; g = 130 + 80 * k; b = 210 + 25 * k;
            if (((x + (uint32_t)t) / 23 + y / 9) % 7 == 0) { r += 30; g += 30; b += 20; }
            uint32_t bx = (x + (uint32_t)t * 2) % (p->w / 5);   /* buildings and the arch along the horizon */
            if (y > horizon * 6 / 10 && bx < p->w / 12) { r = 150 + 40 * (bx % 3); g = 60 + 20 * (bx % 2); b = 50; }
            if (y > horizon * 3 / 10 && y < horizon * 4 / 10 && fx > 0.3 && fx < 0.7) { r = 190; g = 40; b = 50; }
        } else {             /* ground: noisy dirt, road lines that move */
            r = 150 + (int)(n % 50) - 25; g = 110 + (int)(n / 50 % 50) - 25; b = 80 + (int)(n / 2500 % 40) - 20;
            double lane = fx - (fy - 0.42) * 0.9 + t * 0.004;
            if (fmod(lane + 10, 0.33) < 0.02) { r = 235; g = 235; b = 235; }
            if (fmod(lane + 10.1, 0.33) < 0.015) { r = 90; g = 200; b = 140; }
        }
        if (fx > 0.42 && fx < 0.58 && fy > 0.5 && fy < 0.8) { r = 200 + (n % 30); g = 40; b = 40; }   /* the kart */
        put(p, x, y, r * light * kr * g_warm[0], g * light * kg * g_warm[1], b * light * kb * g_warm[2]);
    }
    hud(p);
}
static void fill(pic *p, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, double r, double g, double b, int streaks) {
    for (uint32_t y = y0; y < y1; y++) for (uint32_t x = x0; x < x1; x++) {
        double s = streaks && ((x * 3 + y * 5) / 11) % 9 == 0 ? 6 : 0;
        put(p, x, y, r + s, g + s, b + s);
    }
}
/* the kart, the driver's head and the minimap over a flash in the top half (user video f0106) */
static void objects(pic *p, int t) {
    for (uint32_t y = p->h * 40 / 100; y < p->h * 80 / 100; y++) for (uint32_t x = p->w * 43 / 100; x < p->w * 57 / 100; x++) {
        double fy = (double)y / p->h; uint32_t n = hash32(x * 31u + y * 7u + (uint32_t)t);
        if (fy < 0.5) put(p, x, y, 230, 180 + n % 20, 150);   /* the head */
        else put(p, x, y, 200 + n % 30, 40, 40);             /* the kart */
    }
    for (uint32_t y = p->h * 22 / 100; y < p->h * 50 / 100; y++) for (uint32_t x = p->w * 80 / 100; x < p->w * 95 / 100; x++) {
        uint32_t n = hash32(x * 13u + y * 101u); put(p, x, y, 60 + n % 60, 120 + n % 50, 70);   /* the minimap */
    }
}
enum { F_NONE, F_RED, F_LEFT_PINK, F_TOP_RED, F_BLUE, F_BLACK_STRIP, F_BLUE_TINT, F_DARK,
       F_PINK48, F_PINK50, F_PINK52, F_TOP_RED56, F_PALE_LEFT, F_PINK_RED, F_N };
static const char *const fname[F_N] = {"none", "whole picture red", "left 58% pale pink-white", "top two thirds red", "light blue with streaks",
                                      "black with a strip of the scene", "scene tinted blue", "scene darkened",
                                      "left 48% pink-white", "left 50% pink-white", "left 52% pink-white", "red over the top 56% with kart, head, minimap",
                                      "half-transparent pale block over the left half", "pink-white left 50%, red top right"};
/* any of these bits is the verdict wanted; -1: any region */
static const unsigned fwant[F_N] = {0, VK_FD_SOLID, VK_FD_SOLID, VK_FD_SOLID, VK_FD_SOLID, VK_FD_SOLID, VK_FD_CAST, VK_FD_DARK,
                                    VK_FD_HALF, VK_FD_SOLID | VK_FD_HALF, VK_FD_SOLID | VK_FD_HALF, VK_FD_SOLID | VK_FD_CAST, VK_FD_HALF, VK_FD_SOLID | VK_FD_HALF | VK_FD_CAST};
static const int fregion[F_N] = {-1, 0, 1, 3, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1};   /* the black strip (78 % high) is the whole picture at 3/4 */
static void frame_pic(pic *p, int t, int f) {
    switch (f) {
        case F_BLUE_TINT: scene(p, t, 1.0, 0.55, 0.85, 1.35); return;
        case F_DARK: scene(p, t, 0.18, 1, 1, 1); return;
        default: scene(p, t, 1.0, 1, 1, 1); break;
    }
    if (f == F_RED) fill(p, 0, 0, p->w, p->h, 205, 30, 35, 0);
    if (f == F_LEFT_PINK) fill(p, 0, 0, p->w * 58 / 100, p->h, 236, 214, 226, 0);
    if (f == F_TOP_RED) fill(p, 0, 0, p->w, p->h * 66 / 100, 190, 24, 30, 0);
    if (f == F_BLUE) fill(p, 0, 0, p->w, p->h, 150, 198, 236, 1);
    if (f == F_BLACK_STRIP) fill(p, 0, 0, p->w, p->h * 78 / 100, 4, 4, 6, 0);
    if (f == F_PINK48) fill(p, 0, 0, p->w * 48 / 100, p->h, 236, 214, 226, 0);
    if (f == F_PINK50) fill(p, 0, 0, p->w * 50 / 100, p->h, 236, 214, 226, 0);
    if (f == F_PINK52) fill(p, 0, 0, p->w * 52 / 100, p->h, 236, 214, 226, 0);
    if (f == F_TOP_RED56) { fill(p, 0, 0, p->w, p->h * 56 / 100, 196, 28, 34, 0); objects(p, t); }
    if (f == F_PALE_LEFT) for (uint32_t y = 0; y < p->h; y++) for (uint32_t x = 0; x < p->w / 2; x++) blend(p, x, y, 250, 236, 244, 0.55);
    if (f == F_PINK_RED) { fill(p, 0, 0, p->w / 2, p->h, 236, 214, 226, 0); fill(p, p->w / 2, 0, p->w, p->h * 50 / 100, 196, 28, 34, 0); objects(p, t); }
    if (f != F_NONE) hud(p);
}
static void grid_of(int t, int f, uint32_t w, uint32_t h, vk_fd_grid *g) { pic p = pic_new(w, h); frame_pic(&p, t, f); vk_fd_grid_rgba8(p.px, p.w, p.h, (size_t)p.w * 4, g); pic_free(&p); }

/* the averages a frame is judged against, after normal frames t0 .. t0 + n - 1 */
static vk_fd_ref warm_ref(uint32_t w, uint32_t h, int t0, int n, const vk_fd_params *p) {
    vk_fd_avg a; vk_fd_avg_init(&a, p->cast);
    for (int t = t0; t < t0 + n; t++) { vk_fd_grid g; grid_of(t, F_NONE, w, h, &g); vk_fd_avg_step(&a, &g); }
    return a.r;
}

static void t_normal(uint32_t w, uint32_t h, const vk_fd_params *p) {
    item_begin();
    vk_fd_grid g[40]; for (int t = 0; t < 40; t++) grid_of(t, F_NONE, w, h, &g[t]);
    for (int r = 0; r < VK_FD_REGIONS; r++) CHECK(!vk_fd_solid(&g[5], r, p, NULL), "normal scene: the %s is one colour", vk_fd_region_name[r]);
    vk_fd_avg a; vk_fd_avg_init(&a, p->cast); vk_fd_ref ref[40];
    for (int t = 0; t < 40; t++) ref[t] = vk_fd_avg_step(&a, &g[t]);
    for (int t = 1; t < 39; t++) {
        vk_fd_verdict v; unsigned why = vk_fd_judge(&g[t - 1], &g[t], &g[t + 1], &ref[t], p, &v);
        char s[600]; vk_fd_verdict_text(&v, s, sizeof s);
        CHECK(!why, "normal frame %d judged a flash: %s", t, s);
        CHECK(!vk_fd_maybe(&g[t - 1], &g[t], &ref[t], p), "normal frame %d is a candidate (bits %#x)", t, vk_fd_maybe(&g[t - 1], &g[t], &ref[t], p));
    }
    char what[96]; snprintf(what, sizeof what, "40 frames of normal play at %ux%u: no verdict, no candidate, no region of one colour", w, h);
    item_end("T11.1", what);
}

/* each flash f at frame 21 between normal frames 20 and 22; returns failures */
static void check_flash(uint32_t w, uint32_t h, const vk_fd_params *p, int f, const vk_fd_ref *ref, int verbose) {
    vk_fd_grid a, b, c; grid_of(20, F_NONE, w, h, &a); grid_of(21, f, w, h, &b); grid_of(22, F_NONE, w, h, &c);
    vk_fd_verdict v; unsigned why = vk_fd_judge(&a, &b, &c, ref, p, &v);
    char s[600]; vk_fd_verdict_text(&v, s, sizeof s);
    CHECK(why & fwant[f], "%ux%u %s: verdict %#x (%s), wanted one of %#x", w, h, fname[f], why, s, fwant[f]);
    if (fregion[f] >= 0) CHECK(v.region == fregion[f], "%s: region %d (%s), wanted %d", fname[f], v.region, s, fregion[f]);
    CHECK(vk_fd_maybe(&a, &b, ref, p) & fwant[f], "%s: not a candidate before the next frame (%#x)", fname[f], vk_fd_maybe(&a, &b, ref, p));
    if (f == F_LEFT_PINK) CHECK(v.rgb[0] > 225 && v.rgb[1] > 205 && v.rgb[2] > 215, "pink block colour %.0f %.0f %.0f", v.rgb[0], v.rgb[1], v.rgb[2]);
    if (f == F_BLUE_TINT) CHECK(!(why & VK_FD_SOLID), "the tinted scene is not one colour: %s", s);
    if (f == F_PINK48) CHECK(v.half == 1, "48%% block: the half that jumps is %d, not the left one (%s)", v.half, s);
    if (verbose || getenv("T11_VERBOSE")) fprintf(stderr, "    %s: %s\n", fname[f], s);
}
static void t_flashes(uint32_t w, uint32_t h, const vk_fd_params *p, const char *id) {
    item_begin();
    vk_fd_ref ref = warm_ref(w, h, 9, 12, p);   /* frames 9 .. 20 */
    for (int f = 1; f <= F_DARK; f++) check_flash(w, h, p, f, &ref, 0);
    char what[160]; snprintf(what, sizeof what, "each flash of the user video found at %ux%u (red, pink-white left, red top, blue, black strip: solid; tint: cast; dark)", w, h);
    item_end(id, what);
}

/* no verdict: a fade-in, a cut to another scene, a loading screen and back, a white screen held, a fast pan, a flash two
   frames long (span 1: reported as a near miss) */
static void t_no_false(uint32_t w, uint32_t h, const vk_fd_params *p) {
    item_begin();
    vk_fd_sched s; vk_fd_sched_init(&s, 1, 1000, p);
    uint64_t fr = 1, two = 0; int misses = 0, miss_two = 0;
    pic q = pic_new(w, h);
    #define FEED(BUILD) do { BUILD; vk_fd_grid g_; vk_fd_grid_rgba8(q.px, w, h, (size_t)w * 4, &g_); vk_fd_sched_begin(&s, fr, 1); vk_fd_verdict v_[2]; uint64_t j_[2], m_; unsigned b_; \
        int n_ = vk_fd_sched_final(&s, fr, &g_, j_, v_, &m_, &b_); \
        for (int k_ = 0; k_ < n_; k_++) { char t_[600]; vk_fd_verdict_text(&v_[k_], t_, sizeof t_); CHECK(0, "frame %llu judged a flash: %s", (unsigned long long)j_[k_], t_); } \
        if (m_) { misses++; miss_two += two && m_ == two; } fr++; } while (0)
    for (int t = 0; t < 10; t++) FEED(scene(&q, t, 1, 1, 1, 1));
    for (int k = 0; k < 8; k++) FEED(fill(&q, 0, 0, w, h, 3, 3, 3, 0));                                 /* loading screen */
    for (int k = 0; k <= 12; k++) FEED(scene(&q, 10 + k, k / 12.0, 1, 1, 1));                           /* fade in */
    for (int t = 0; t < 8; t++) FEED(scene(&q, 30 + t, 1, 1, 1, 1));
    for (int t = 0; t < 8; t++) FEED(scene(&q, 60 + t, 1.1, 1.25, 0.95, 0.7));                          /* a cut: another place */
    for (int t = 0; t < 4; t++) FEED(scene(&q, 70 + t, 1, 1, 1, 1));
    two = fr; for (int k = 0; k < 2; k++) FEED(frame_pic(&q, 80 + k, F_RED));                            /* two frames of red */
    for (int t = 0; t < 4; t++) FEED(scene(&q, 90 + t, 1, 1, 1, 1));
    for (int k = 0; k < 6; k++) FEED(fill(&q, 0, 0, w, h, 245, 245, 245, 0));                           /* a white screen held */
    for (int t = 0; t < 4; t++) FEED(scene(&q, 100 + t, 1, 1, 1, 1));
    g_pan = 6; for (int t = 0; t < 12; t++) FEED(scene(&q, 120 + t, 1, 1, 1, 1)); g_pan = 1;           /* the camera flies (6x as fast) */
    #undef FEED
    pic_free(&q);
    CHECK(miss_two == 1, "the two-frame red flash at frame %llu: %d near misses there (%d in all), wanted one", (unsigned long long)two, miss_two, misses);
    char what[200]; snprintf(what, sizeof what, "no verdict for a fade-in, a cut, a loading screen, a held white screen, a fast pan and a two-frame flash (%d near misses logged, the flash's among them)", misses);
    item_end("T11.3", what);
}

/* The walker's ring: nslots, frames begun in order, finals read `lag` frames after the frame's present. Flashes at the
   given frames (kind[i] < 0: a flash of two frames of -kind[i]). Checks every judged frame is a planted flash, that the
   frame and the one before it still hold their slots then, and counts what was found and what was not captured. */
typedef struct { int nslots, lag, span; uint64_t first, last; const uint64_t *flash; const int *kind; int nflash; } sched_case;
static int planted_kind(const sched_case *c, uint64_t n) {
    for (int i = 0; i < c->nflash; i++) { if (c->flash[i] == n) return c->kind[i] < 0 ? -c->kind[i] : c->kind[i]; if (c->kind[i] < 0 && c->flash[i] + 1 == n) return -c->kind[i]; }
    return F_NONE;
}
static int sched_run(const sched_case *c, int *found, int *dumpable, int *uncaptured, uint32_t w, uint32_t h, const vk_fd_params *p0) {
    vk_fd_params p = *p0; p.span = c->span ? c->span : 1;
    vk_fd_sched s; vk_fd_sched_init(&s, c->first, c->last, &p);
    uint64_t slot[8] = {0}; int bad = 0; *found = *dumpable = *uncaptured = 0;
    vk_fd_grid *fin = calloc(c->last + 8, sizeof *fin);
    uint64_t next_final = c->first - 1;
    for (uint64_t n = c->first - 2; n <= c->last + 2 + (uint64_t)c->lag; n++) {
        if (n >= c->first - 1 && n <= c->last + 2) grid_of((int)n, planted_kind(c, n), w, h, &fin[n]);   /* frame n ends: its final picture */
        while (next_final + (uint64_t)c->lag <= n && next_final <= c->last + 2) {   /* finals up to n - lag are done on the GPU */
            vk_fd_verdict v[2]; uint64_t jj[2];
            int nj = vk_fd_sched_final(&s, next_final, &fin[next_final], jj, v, NULL, NULL);
            for (int q = 0; q < nj; q++) {
                uint64_t j = jj[q];
                int planted = 0; for (int i = 0; i < c->nflash; i++) planted |= c->flash[i] == j && ((c->kind[i] < 0) == (v[q].span > 1));
                CHECK(planted, "frame %llu judged a flash (span %d), not planted", (unsigned long long)j, v[q].span); bad += !planted;
                (*found)++;
                int a = 0, b = 0; for (int k = 0; k < c->nslots; k++) { a |= slot[k] == j - 1; b |= slot[k] == j; }
                const vk_fd_rec *rj = vk_fd_rec_get(&s, j), *ra = vk_fd_rec_get(&s, j - 1);
                if (rj && rj->captured && ra && ra->captured) {
                    CHECK(a && b, "flash %llu judged with its passes captured, but the slots no longer hold frame %llu (%d) / %llu (%d)",
                          (unsigned long long)j, (unsigned long long)(j - 1), a, (unsigned long long)j, b);
                    (*dumpable) += a && b;
                    for (int k = 0; k < c->nslots; k++) if (slot[k] == j || slot[k] == j - 1) slot[k] = 0;   /* copied out at once here */
                }
            }
            next_final++;
        }
        uint64_t f1 = n + 1;   /* frame n + 1 begins: free what is not needed, take a slot */
        if (f1 >= c->first - 1 && f1 <= c->last + 1) {
            int got = -1;
            for (int k = 0; k < c->nslots; k++) if (slot[k] && !vk_fd_sched_needed(&s, slot[k])) slot[k] = 0;
            for (int k = 0; k < c->nslots && got < 0; k++) if (!slot[k]) got = k;
            if (got >= 0) slot[got] = f1; else (*uncaptured)++;
            vk_fd_sched_begin(&s, f1, got >= 0);
        }
    }
    free(fin);
    return bad;
}
static void t_sched(int lag, int nslots, const char *id, uint32_t w, uint32_t h, const vk_fd_params *p) {
    item_begin();
    static const uint64_t fl[] = {4820, 4851, 4853, 4890, 4900, 4950, 5001, 5100, 5103};
    static const int kd[] = {F_LEFT_PINK, F_RED, F_TOP_RED, F_BLUE, F_BLACK_STRIP, F_DARK, F_BLUE_TINT, F_PINK48, F_RED};
    int nf = (int)(sizeof fl / sizeof *fl);
    sched_case c = {nslots, lag, 1, 4800, 5200, fl, kd, nf};
    int found, dumpable, unc;
    sched_run(&c, &found, &dumpable, &unc, w, h, p);
    CHECK(found == nf, "lag %d: %d of %d flashes judged", lag, found, nf);
    if (lag == 1) CHECK(dumpable >= nf - 2, "lag 1: %d of %d flashes had both frames captured", dumpable, nf);   /* two flashes two frames apart may share a frame */
    else CHECK(dumpable >= nf / 3, "lag 2: only %d of %d flashes had both frames captured", dumpable, nf);
    char what[192]; snprintf(what, sizeof what, "%d-slot ring, finals read %d frame(s) late: %d of %d flashes judged, %d with both frames held, %d of 402 frames not captured",
                             nslots, lag, found, nf, dumpable, unc);
    item_end(id, what);
}

/* normal play: vk_fd_maybe clears every frame, so a 3-slot ring captures every frame with finals one frame late */
static void t_coverage(uint32_t w, uint32_t h, const vk_fd_params *p) {
    item_begin();
    sched_case c = {3, 1, 1, 100, 300, NULL, NULL, 0};
    int found, dumpable, unc;
    sched_run(&c, &found, &dumpable, &unc, w, h, p);
    CHECK(!found, "normal play: %d frames judged a flash", found);
    CHECK(!unc, "normal play: %d frames not captured with 3 slots and finals one frame late", unc);
    c.lag = 2; sched_run(&c, &found, &dumpable, &unc, w, h, p);
    CHECK(unc <= 102, "normal play, lag 2: %d of 202 frames not captured", unc);
    int unc3 = unc;
    c.nslots = 4; sched_run(&c, &found, &dumpable, &unc, w, h, p);   /* the default TOTK_OHOS_FLASH_DUMP_SLOTS=4 */
    CHECK(!unc, "normal play, lag 2, 4 slots: %d of 202 frames not captured", unc);
    char what[192]; snprintf(what, sizeof what, "normal play keeps every frame captured with 3 slots (finals one frame late); finals two frames late: %d of 202 not captured with 3 slots, %d with 4", unc3, unc);
    item_end("T11.7", what);
}

/* the user video's geometry (review item 3), on the test track and on a warm one */
static void t_geometry(const vk_fd_params *p) {
    item_begin();
    static const uint32_t sz[][2] = {{320, 180}, {480, 270}};
    for (int warm = 0; warm < 2; warm++) {
        if (warm) { g_warm[0] = 1.12; g_warm[1] = 1.0; g_warm[2] = 0.8; }
        for (int i = 0; i < 2; i++) {
            vk_fd_ref ref = warm_ref(sz[i][0], sz[i][1], 9, 12, p);
            for (int f = F_PINK48; f < F_N; f++) check_flash(sz[i][0], sz[i][1], p, f, &ref, 0);
            check_flash(sz[i][0], sz[i][1], p, F_BLUE_TINT, &ref, 0);
            check_flash(sz[i][0], sz[i][1], p, F_TOP_RED, &ref, 0);
        }
        /* the red top on the warm track moves the colour cast too: CAST stands without SOLID */
        if (warm) {
            vk_fd_ref ref = warm_ref(320, 180, 9, 12, p);
            vk_fd_grid a, b, c; grid_of(20, F_NONE, 320, 180, &a); grid_of(21, F_TOP_RED56, 320, 180, &b); grid_of(22, F_NONE, 320, 180, &c);
            vk_fd_verdict v; vk_fd_judge(&a, &b, &c, &ref, p, &v);
            CHECK(v.why & VK_FD_CAST, "warm track, red top 56%%: no colour cast verdict (cast moves %.1f / %.1f)", v.cast_prev, v.cast_next);
        }
        /* a camera that flies does not make a half jump */
        g_pan = 6;
        for (int t = 30; t < 40; t++) {
            vk_fd_grid a, b, c; grid_of(t, F_NONE, 320, 180, &a); grid_of(t + 1, F_NONE, 320, 180, &b); grid_of(t + 2, F_NONE, 320, 180, &c);
            CHECK(!vk_fd_half(&a, &b, &c, p, NULL, NULL), "fast pan%s, frame %d: a half jump", warm ? " (warm)" : "", t + 1);
        }
        g_pan = 1;
    }
    g_warm[0] = g_warm[1] = g_warm[2] = 1;
    item_end("T11.8", "the user video's geometry found at 320x180 and 480x270 on a neutral and a warm track: pink-white 48% (half), 50 / 52% (solid or half), red top 56% with kart, head and minimap (solid or cast; cast alone on the warm track), a half-transparent pale half (half), pink-white + red; no half jump in a fast pan");
}

/* span 2: two frames of red are one flash (on its first frame); one-frame flashes still are; the ring keeps the frames */
static void t_span2(uint32_t w, uint32_t h, const vk_fd_params *p0) {
    item_begin();
    vk_fd_params p = *p0; p.span = 2;
    vk_fd_ref ref = warm_ref(w, h, 9, 12, &p);
    {   /* the verdict directly through the schedule */
        vk_fd_sched s; vk_fd_sched_init(&s, 1, 100, &p);
        int got = 0, got_span = 0; uint64_t at = 0;
        for (uint64_t f = 1; f <= 30; f++) {
            int kind = f == 15 || f == 16 ? F_RED : F_NONE;
            vk_fd_grid g; grid_of((int)f, kind, w, h, &g);
            vk_fd_sched_begin(&s, f, 1);
            uint64_t j[2]; vk_fd_verdict v[2]; int n = vk_fd_sched_final(&s, f, &g, j, v, NULL, NULL);
            for (int k = 0; k < n; k++) { got++; at = j[k]; got_span = v[k].span; }
        }
        CHECK(got == 1 && at == 15 && got_span == 2, "two frames of red at 15-16 with span 2: %d verdicts, the last on frame %llu with span %d", got, (unsigned long long)at, got_span);
    }
    (void)ref;
    static const uint64_t fl[] = {4820, 4860, 4900, 4950};
    static const int kd[] = {-F_RED, F_LEFT_PINK, -F_BLACK_STRIP, F_BLUE};
    sched_case c = {5, 1, 2, 4800, 5000, fl, kd, 4};
    int found, dumpable, unc;
    sched_run(&c, &found, &dumpable, &unc, w, h, &p);
    CHECK(found == 4, "span 2, 5 slots, lag 1: %d of 4 flashes judged", found);
    CHECK(dumpable == 4, "span 2, 5 slots, lag 1: %d of 4 flashes with both frames held", dumpable);
    char what[160]; snprintf(what, sizeof what, "span 2: two frames of red judged once on the first; in a 5-slot ring 2 two-frame and 2 one-frame flashes judged with both frames held (%d not captured)", unc);
    item_end("T11.9", what);
}

static void t_kinds(uint32_t w, uint32_t h, const vk_fd_params *p) {
    item_begin();
    vk_fd_ref ref = warm_ref(w, h, 9, 12, p);
    static const struct { int f, kind; } k[] = {{F_RED, VK_FD_K_BLOCK}, {F_BLUE, VK_FD_K_BLOCK}, {F_BLACK_STRIP, VK_FD_K_BLACK}, {F_DARK, VK_FD_K_BLACK},
                                                {F_BLUE_TINT, VK_FD_K_CAST}, {F_PINK48, VK_FD_K_HALF}, {F_LEFT_PINK, VK_FD_K_BLOCK}};
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) {
        vk_fd_grid a, b, c; grid_of(20, F_NONE, w, h, &a); grid_of(21, k[i].f, w, h, &b); grid_of(22, F_NONE, w, h, &c);
        vk_fd_verdict v; vk_fd_judge(&a, &b, &c, &ref, p, &v);
        CHECK(vk_fd_kind(&v) == k[i].kind, "%s: kind %s, wanted %s", fname[k[i].f], vk_fd_kind_name[vk_fd_kind(&v)], vk_fd_kind_name[k[i].kind]);
    }
    vk_fd_verdict b = {0}; b.why = VK_FD_BRIGHT; CHECK(vk_fd_kind(&b) == VK_FD_K_BRIGHT, "bright only: kind %s", vk_fd_kind_name[vk_fd_kind(&b)]);
    item_end("T11.10", "kinds: red and blue blocks block, the black strip and the dark frame black, the tint cast, the 48% pink half, bright alone bright");
}

/* vk_fd_odd on pass copies: a copy that turned red for the flash frame only is odd; a copy of the camera's view that moves
   (a, b, c all different) is not; a copy that stays is not; a copy changed from the flash frame on (b = c) is not */
static void t_odd(uint32_t w, uint32_t h, const vk_fd_params *p) {
    item_begin();
    vk_fd_grid a, b, c, d; int r; float dd[3];
    grid_of(20, F_NONE, w, h, &a); grid_of(21, F_PINK48, w, h, &b); grid_of(22, F_NONE, w, h, &c);
    CHECK(vk_fd_odd(&a, &b, &c, p, &r, dd), "pink 48%% copy not odd (%.1f %.1f %.1f)", dd[0], dd[1], dd[2]);
    CHECK(r == 1 || r == 0, "pink 48%% copy odd in region %d, wanted the left half or the whole", r);
    grid_of(21, F_RED, w, h, &b);
    CHECK(vk_fd_odd(&a, &b, &c, p, &r, dd), "red copy not odd");
    g_pan = 40; grid_of(20, F_NONE, w, h, &a); grid_of(21, F_NONE, w, h, &b); grid_of(22, F_NONE, w, h, &c); g_pan = 1;
    CHECK(!vk_fd_odd(&a, &b, &c, p, &r, dd), "a moving view is odd (region %d: %.1f %.1f %.1f)", r, dd[0], dd[1], dd[2]);
    grid_of(20, F_NONE, w, h, &a); grid_of(20, F_NONE, w, h, &b); grid_of(20, F_NONE, w, h, &c);
    CHECK(!vk_fd_odd(&a, &b, &c, p, NULL, NULL), "an unchanged copy is odd");
    grid_of(20, F_NONE, w, h, &a); grid_of(21, F_RED, w, h, &b); grid_of(22, F_RED, w, h, &d);
    CHECK(!vk_fd_odd(&a, &b, &d, p, NULL, NULL), "a copy that stays red after the flash frame is odd");
    item_end("T11.11", "vk_fd_odd: the copy that turned pink / red for the flash frame only is found; a moving view, an unchanged copy and a lasting change are not");
}

static uint16_t f2h(float f) {   /* float to half, round toward zero (test values are exact) */
    uint32_t u; memcpy(&u, &f, 4);
    uint32_t s = u >> 16 & 0x8000, e = u >> 23 & 255, m = u & 0x7fffff;
    if (e == 255) return (uint16_t)(s | 0x7c00 | (m ? 0x200 : 0));
    int ee = (int)e - 127 + 15;
    if (ee >= 31) return (uint16_t)(s | 0x7c00);
    if (ee <= 0) { if (ee < -10) return (uint16_t)s; m |= 0x800000; return (uint16_t)(s | m >> (14 - ee)); }
    return (uint16_t)(s | (uint32_t)ee << 10 | m >> 13);
}
static void t_half(void) {
    item_begin();
    static const float vals[] = {0, 0.5f, 1, 2, -1, 0.25f, 65504, 1e-6f};
    for (size_t i = 0; i < sizeof vals / sizeof *vals; i++) {
        float back = vk_fd_half_float(f2h(vals[i]));
        CHECK(fabsf(back - vals[i]) <= fabsf(vals[i]) * 1e-3f + 1e-7f, "half %g came back %g", vals[i], back);
    }
    CHECK(isnan(vk_fd_half_float(0x7e00)) && isinf(vk_fd_half_float(0x7c00)) && isinf(vk_fd_half_float(0xfc00)), "half NaN / +inf / -inf");
    CHECK(vk_fd_srgb8(0.5f) == 188 && vk_fd_srgb8(0) == 0 && vk_fd_srgb8(1) == 255 && vk_fd_srgb8(-3) == 0 && vk_fd_srgb8(7) == 255, "sRGB 0.5 -> %u", vk_fd_srgb8(0.5f));
    /* a 16x16 RGBA16F copy: a NaN block in the top left 8x8, infinity in one texel, 0.5 grey elsewhere */
    uint16_t px[16 * 16 * 4]; uint8_t out[16 * 16 * 4]; uint64_t nan = 0, inf = 0;
    for (int i = 0; i < 256; i++) for (int k = 0; k < 4; k++) px[i * 4 + k] = (i % 16 < 8 && i / 16 < 8 && k < 3) ? 0x7e00 : f2h(0.5f);
    px[(15 * 16 + 15) * 4 + 1] = 0x7c00;
    vk_fd_f16_rgba8(px, 16, 16, 4, out, &nan, &inf);
    CHECK(nan == 64 && inf == 1, "NaN %llu (64) infinity %llu (1)", (unsigned long long)nan, (unsigned long long)inf);
    CHECK(out[0] == 255 && out[1] == 0 && out[2] == 255 && out[3] == 255, "NaN shown %u %u %u", out[0], out[1], out[2]);
    CHECK(out[(15 * 16 + 15) * 4] == 0 && out[(15 * 16 + 15) * 4 + 1] == 255, "infinity shown %u %u", out[(15 * 16 + 15) * 4], out[(15 * 16 + 15) * 4 + 1]);
    CHECK(out[(8 * 16 + 8) * 4] == 188 && out[(8 * 16 + 8) * 4 + 2] == 188, "0.5 shown %u", out[(8 * 16 + 8) * 4]);
    vk_fd_grid g; vk_fd_grid_rgba8(out, 16, 16, 64, &g); vk_fd_params p = VK_FD_PARAMS_DEFAULT; float rgb[3];
    CHECK(g.ok && vk_fd_solid(&g, 1, &p, rgb) == 0, "the NaN copy's left half is not one colour (NaN top, grey bottom)");
    CHECK(vk_fd_solid(&g, 3, &p, rgb) == 0 || rgb[1] < 100, "the NaN quarter");
    /* one channel: grey; a NaN in the green of a 1-channel target does not count */
    uint16_t one[8 * 8 * 4]; for (int i = 0; i < 64; i++) { one[i * 4] = f2h(0.25f); one[i * 4 + 1] = 0x7e00; one[i * 4 + 2] = one[i * 4 + 3] = 0; }
    uint8_t o1[8 * 8 * 4]; nan = inf = 0; vk_fd_f16_rgba8(one, 8, 8, 1, o1, &nan, &inf);
    CHECK(!nan && o1[0] == o1[1] && o1[1] == o1[2] && o1[0] == vk_fd_srgb8(0.25f), "1-channel: %u %u %u, NaN %llu", o1[0], o1[1], o1[2], (unsigned long long)nan);
    item_end("T11.12", "half-float copies: values back exactly, NaN magenta and infinity cyan (counted), 0.5 sRGB 188, one channel grey");
}

int main(void) {
    vk_fd_params p = VK_FD_PARAMS_DEFAULT;
    t_normal(320, 180, &p);
    t_flashes(320, 180, &p, "T11.2");
    t_no_false(320, 180, &p);
    item_begin();
    {   /* the same verdicts on the sizes the copies have: 1/4 of 1920x1080, of 1248x700, of the 6144 targets capped, 1/8 */
        static const uint32_t sz[][2] = {{480, 270}, {312, 175}, {160, 90}, {640, 360}, {240, 135}};
        for (int i = 0; i < 5; i++) {
            vk_fd_ref ref = warm_ref(sz[i][0], sz[i][1], 9, 12, &p);
            for (int f = 1; f < F_N; f++) {
                vk_fd_grid a, b, c; grid_of(20, F_NONE, sz[i][0], sz[i][1], &a); grid_of(21, f, sz[i][0], sz[i][1], &b); grid_of(22, F_NONE, sz[i][0], sz[i][1], &c);
                unsigned why = vk_fd_judge(&a, &b, &c, &ref, &p, NULL);
                CHECK(why & fwant[f], "%ux%u: %s not found (%#x)", sz[i][0], sz[i][1], fname[f], why);
            }
            vk_fd_grid a, b, c; grid_of(30, F_NONE, sz[i][0], sz[i][1], &a); grid_of(31, F_NONE, sz[i][0], sz[i][1], &b); grid_of(32, F_NONE, sz[i][0], sz[i][1], &c);
            CHECK(!vk_fd_judge(&a, &b, &c, &ref, &p, NULL), "%ux%u: a normal frame judged a flash", sz[i][0], sz[i][1]);
        }
        vk_fd_grid tiny; uint8_t px[4 * 4 * 4] = {0}; vk_fd_grid_rgba8(px, 4, 4, 16, &tiny);
        CHECK(!tiny.ok, "a 4x4 picture has a grid");
        /* the walker's grid of the presented picture takes every other pixel: the same verdicts */
        vk_fd_ref ref = warm_ref(480, 270, 9, 12, &p);
        for (int f = 1; f < F_N; f++) {
            pic q[3] = {pic_new(480, 270), pic_new(480, 270), pic_new(480, 270)}; vk_fd_grid g[3];
            frame_pic(&q[0], 20, F_NONE); frame_pic(&q[1], 21, f); frame_pic(&q[2], 22, F_NONE);
            for (int k = 0; k < 3; k++) { vk_fd_grid_rgba8_step(q[k].px, 480, 270, 480 * 4, 2, &g[k]); pic_free(&q[k]); }
            CHECK(vk_fd_judge(&g[0], &g[1], &g[2], &ref, &p, NULL) & fwant[f], "step 2: %s not found", fname[f]);
        }
    }
    item_end("T11.4", "the same verdicts at 480x270, 312x175, 160x90, 640x360 and 240x135, and on every other pixel (the walker's grid); a picture under 8x8 gives none");
    t_sched(1, 3, "T11.5", 160, 90, &p);
    t_sched(2, 4, "T11.6", 160, 90, &p);
    t_coverage(160, 90, &p);
    t_geometry(&p);
    t_span2(160, 90, &p);
    t_kinds(320, 180, &p);
    t_odd(320, 180, &p);
    t_half();
    return finish();
}
