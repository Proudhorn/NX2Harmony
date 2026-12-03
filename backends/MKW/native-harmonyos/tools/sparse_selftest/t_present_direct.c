/* T13: P10 2.4 TOTK_OHOS_PRESENT=direct (docs/design/P10-gpu-cost-2026-12-01.md 2.4 and 6.3; overlay
   android/gfx/vk_present_direct.h, which vk_draw.c's present_window uses for its present-copy block). The helpers on the
   host, and a CPU model of the presenter buffers: today's copy path (window cleared black, the picture copied 1:1 into
   the fitted rectangle, the overlay panel at the window's corner, the whole window copied) against the direct path
   (borders filled once per buffer and geometry, the panel drawn into the picture, the picture copied into the fitted
   rectangle with bufferRowLength = the window width).
   Items:
   T13.1 TOTK_OHOS_PRESENT's parsing: only "direct" turns it on.
   T13.2 the reasons: every combination of the six conditions gives the first failing one, in the order of the checks
         (no post, not SGSR1, frame generation, native UI, format, size), and VK_PD_DIRECT only when all hold.
   T13.3 vk_present_direct_fits: the race geometry (2848x1320, 2347x1320 at 250,0) and others accepted; a crop, a scaled
         picture, an image of another size, a rectangle outside the window, empty or negative sizes refused; large values
         without 32-bit wrap.
   T13.4 the copy region: bufferOffset (dy*ow+dx)*4, bufferRowLength ow, bufferImageHeight oh, extent dw x dh for dx > 0,
         dy > 0, both and no border; the last byte written is inside the ow*oh*4 buffer (equal to it when the rectangle
         touches the bottom-right corner) over a random sweep.
   T13.5 the border key: no borders, never a fill; borders: a fill when the key is unknown, none for the same geometry and
         buffer, a fill when any of ow, oh, dx, dy, dw, dh or the buffer differs; a cleared key fills again.
   T13.6 the model over 3 presenter buffers, 4000 frames: geometry changes (2848x1320-like borders left/right, top/bottom,
         odd offsets, none), the overlay toggled, frames that take the copy path, generated frames, new buffers (fresh
         garbage). After every direct frame the buffer equals today's copy path with the panel in the picture's corner,
         byte for byte. Negative controls, each must differ at least once: N1 no key (borders filled only at a buffer's
         first frame), N2 a copy-path frame not clearing the key (its window-corner panel stays in the border), N3 a
         generated frame not clearing it, N4 a new buffer with the old handle value not clearing it (pres_alloc's clear).
   T13.7 the traffic of the race geometry (informative, plus a bound): bytes moved by today's present-copy and by the
         direct copy, per frame. */
#include "selftest.h"
#include "vk_present_direct.h"

static void t13_1(void) {
    item_begin();
    CHECK(vk_present_direct_parse("direct") == 1, "\"direct\" not on");
    const char *off[] = {NULL, "", "0", "1", "Direct", "DIRECT", "direct ", " direct", "directx", "dir", "zerocopy", "copy", "on"};
    for (unsigned k = 0; k < sizeof off / sizeof *off; k++)
        CHECK(vk_present_direct_parse(off[k]) == 0, "\"%s\" turns it on", off[k] ? off[k] : "(unset)");
    item_end("T13.1", "TOTK_OHOS_PRESENT: only \"direct\" turns it on (unset, empty, 0/1, other case, spaces, other words: off)");
}

/* bit k of m set: condition k holds (post, SGSR1, frame generation off, native UI off, format, fits), in the order of
   the checks; the first that does not hold is the reason */
static int reason_ref(unsigned m) {
    static const int why[6] = {VK_PD_NO_POST, VK_PD_NOT_SGSR, VK_PD_FRAMEGEN, VK_PD_NATIVE_UI, VK_PD_FORMAT, VK_PD_SIZE};
    for (int k = 0; k < 6; k++) if (!(m >> k & 1)) return why[k];
    return VK_PD_DIRECT;
}
static void t13_2(void) {
    item_begin();
    unsigned direct = 0;
    for (unsigned m = 0; m < 64; m++) {
        int post = m & 1, sgsr = m >> 1 & 1, fg = !(m >> 2 & 1), nui = !(m >> 3 & 1), fmt = m >> 4 & 1, fits = m >> 5 & 1;
        int got = vk_present_direct_reason(post, sgsr, fg, nui, fmt, fits);
        CHECK(got == reason_ref(m), "conditions 0x%02x: reason %d, expected %d", m, got, reason_ref(m));
        direct += got == VK_PD_DIRECT;
    }
    CHECK(direct == 1, "%u combinations go direct (only all six may)", direct);
    CHECK(vk_present_direct_reason(1, 1, 0, 0, 1, 1) == VK_PD_DIRECT, "all conditions: not direct");
    CHECK(vk_present_direct_reason(1, 1, 1, 0, 1, 1) == VK_PD_FRAMEGEN, "frame generation on: not refused as such");
    CHECK(vk_present_direct_reason(1, 0, 0, 0, 1, 1) == VK_PD_NOT_SGSR, "an FSR1 / XEngine / native-UI result: not refused as not SGSR1");
    item_end("T13.2", "reasons: 64 combinations, the first failing check wins; direct only when all six hold");
}

static void t13_3(void) {
    item_begin();
    /* accepted: (cx, cy, w, h, img_w, img_h, dx, dy, dw, dh, ow, oh) */
    struct { int32_t cx, cy; uint32_t w, h, iw, ih; int32_t dx, dy, dw, dh; uint32_t ow, oh; int want; const char *what; } c[] = {
        {0, 0, 2347, 1320, 2347, 1320, 250, 0, 2347, 1320, 2848, 1320, 1, "the race (mkw-la-k2a: TOTK_APP_WIDTH=2848, 16:9 fit)"},
        {0, 0, 1920, 1080, 1920, 1080, 240, 0, 1920, 1080, 2400, 1080, 1, "2400x1080, borders left and right"},
        {0, 0, 2000, 1125, 2000, 1125, 0, 97, 2000, 1125, 2000, 1320, 1, "2000x1320, borders top and bottom"},
        {0, 0, 1280, 720, 1280, 720, 0, 0, 1280, 720, 1280, 720, 1, "no border"},
        {0, 0, 1599, 899, 1599, 899, 1, 1, 1599, 899, 1601, 901, 1, "odd offsets and sizes"},
        {0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, "1x1"},
        {1, 0, 2347, 1320, 2347, 1320, 250, 0, 2347, 1320, 2848, 1320, 0, "a crop x (the blit reads from cx)"},
        {0, 1, 2347, 1320, 2347, 1320, 250, 0, 2347, 1320, 2848, 1320, 0, "a crop y"},
        {0, 0, 2346, 1320, 2347, 1320, 250, 0, 2347, 1320, 2848, 1320, 0, "w != dw (scaled)"},
        {0, 0, 2347, 1321, 2347, 1320, 250, 0, 2347, 1320, 2848, 1320, 0, "h != dh (scaled)"},
        {0, 0, 2347, 1320, 2348, 1320, 250, 0, 2347, 1320, 2848, 1320, 0, "image wider than the rectangle"},
        {0, 0, 2347, 1320, 2347, 1319, 250, 0, 2347, 1320, 2848, 1320, 0, "image shorter than the rectangle"},
        {0, 0, 2347, 1320, 2347, 1320, -1, 0, 2347, 1320, 2848, 1320, 0, "dx < 0"},
        {0, 0, 2347, 1320, 2347, 1320, 250, -1, 2347, 1320, 2848, 1320, 0, "dy < 0"},
        {0, 0, 2347, 1320, 2347, 1320, 502, 0, 2347, 1320, 2848, 1320, 0, "dx + dw > ow"},
        {0, 0, 2347, 1320, 2347, 1320, 250, 1, 2347, 1320, 2848, 1320, 0, "dy + dh > oh"},
        {0, 0, 0, 1320, 0, 1320, 250, 0, 0, 1320, 2848, 1320, 0, "dw 0"},
        {0, 0, 2347, 0, 2347, 0, 250, 0, 2347, 0, 2848, 1320, 0, "dh 0"},
        {0, 0, 0xffffffffu, 1320, 0xffffffffu, 1320, 0, 0, -1, 1320, 2848, 1320, 0, "dw negative (as uint32 the image width)"},
        {0, 0, 16, 16, 16, 16, 0, 0, 16, 16, 0, 16, 0, "ow 0"},
        {0, 0, 0x7fffffffu, 1, 0x7fffffffu, 1, 0x7fffffff, 0, 0x7fffffff, 1, 0xfffffff0u, 1, 0, "dx + dw past a 32-bit window"},
        {0, 0, 0x7fffffffu, 1, 0x7fffffffu, 1, 0x7fffffff, 0, 0x7fffffff, 1, 0xffffffffu, 1, 1, "dx + dw = 2^32 - 2 inside a 2^32 - 1 window"},
    };
    unsigned n = sizeof c / sizeof *c;
    for (unsigned k = 0; k < n; k++)
        CHECK(vk_present_direct_fits(c[k].cx, c[k].cy, c[k].w, c[k].h, c[k].iw, c[k].ih, c[k].dx, c[k].dy, c[k].dw, c[k].dh, c[k].ow, c[k].oh) == c[k].want,
              "%s: fits %d, expected %d", c[k].what, !c[k].want, c[k].want);
    char what[128]; snprintf(what, sizeof what, "fits: %u cases (the race geometry accepted; crop, scale, size, outside, empty refused)", n);
    item_end("T13.3", what);
}

static void t13_4(void) {
    item_begin();
    struct { int32_t dx, dy; uint32_t dw, dh, ow, oh; } g[] = {{250, 0, 2347, 1320, 2848, 1320}, {0, 97, 2000, 1125, 2000, 1320}, {7, 3, 50, 24, 64, 30}, {0, 0, 1280, 720, 1280, 720}};
    for (unsigned k = 0; k < 4; k++) {
        vk_present_direct_region r = vk_present_direct_copy(g[k].dx, g[k].dy, g[k].dw, g[k].dh, g[k].ow, g[k].oh);
        CHECK(r.offset == ((uint64_t)g[k].dy * g[k].ow + g[k].dx) * 4, "case %u: offset %llu", k, (unsigned long long)r.offset);
        CHECK(r.row_length == g[k].ow && r.image_height == g[k].oh && r.w == g[k].dw && r.h == g[k].dh, "case %u: row length / height / extent", k);
    }
    vk_present_direct_region race = vk_present_direct_copy(250, 0, 2347, 1320, 2848, 1320);
    CHECK(race.offset == 1000, "the race's offset %llu (250 texels = 1000 B: rows start 1000 B into each 11392 B window row)", (unsigned long long)race.offset);
    CHECK(vk_present_direct_end(&race) == (uint64_t)1319 * 2848 * 4 + (250 + 2347) * 4, "the race's end");
    vk_present_direct_region full = vk_present_direct_copy(0, 0, 1280, 720, 1280, 720);
    CHECK(full.offset == 0 && vk_present_direct_end(&full) == (uint64_t)1280 * 720 * 4, "no border: the whole buffer");
    /* random sweep over accepted geometries: inside the buffer, aligned, exact at the corner */
    unsigned corner = 0;
    for (unsigned it = 0; it < 200000; it++) {
        uint32_t ow = 1 + rnd_below(4096), oh = 1 + rnd_below(2304), dw = 1 + rnd_below(ow), dh = 1 + rnd_below(oh);
        int32_t dx = (int32_t)rnd_below(ow - dw + 1), dy = (int32_t)rnd_below(oh - dh + 1);
        if (!vk_present_direct_fits(0, 0, dw, dh, dw, dh, dx, dy, (int32_t)dw, (int32_t)dh, ow, oh)) { CHECK(0, "sweep %u: a valid geometry refused", it); continue; }
        vk_present_direct_region r = vk_present_direct_copy(dx, dy, dw, dh, ow, oh);
        uint64_t end = vk_present_direct_end(&r), size = (uint64_t)ow * oh * 4;
        CHECK(end <= size, "sweep %u: end %llu past the buffer %llu (%ux%u at %d,%d in %ux%u)", it, (unsigned long long)end, (unsigned long long)size, dw, dh, dx, dy, ow, oh);
        CHECK(r.offset % 4 == 0 && r.row_length >= r.w && r.image_height >= r.h, "sweep %u: alignment / row length", it);
        if ((uint32_t)dx + dw == ow && (uint32_t)dy + dh == oh) { corner++; CHECK(end == size, "sweep %u: the bottom-right corner ends at %llu, not %llu", it, (unsigned long long)end, (unsigned long long)size); }
    }
    char what[160]; snprintf(what, sizeof what, "copy region: offset (dy*ow+dx)*4, row length ow, height oh; 200000 random geometries inside the buffer (%u touching the corner end exactly at ow*oh*4)", corner);
    item_end("T13.4", what);
}

static void t13_5(void) {
    item_begin();
    vk_present_direct_key none; vk_present_direct_key_clear(&none);
    vk_present_direct_key race = vk_present_direct_key_make(2848, 1320, 250, 0, 2347, 1320, 0x1234);
    CHECK(vk_present_direct_need_fill(&none, &race), "unknown key, borders: no fill");
    CHECK(!vk_present_direct_need_fill(&race, &race), "same key: a fill");
    vk_present_direct_key nob = vk_present_direct_key_make(1280, 720, 0, 0, 1280, 720, 0x1234);
    CHECK(!vk_present_direct_need_fill(&none, &nob), "no border: a fill");
    CHECK(!vk_present_direct_need_fill(&race, &nob), "no border after another geometry: a fill");
    vk_present_direct_key v[7];
    for (int k = 0; k < 7; k++) v[k] = race;
    v[0].ow++; v[1].oh++; v[2].dx++; v[3].dy++; v[4].dw--; v[5].dh--; v[6].buf++;
    for (int k = 0; k < 7; k++) {
        CHECK(vk_present_direct_need_fill(&race, &v[k]), "field %d differs: no fill", k);
        CHECK(vk_present_direct_need_fill(&v[k], &race), "field %d differs (other way): no fill", k);
    }
    vk_present_direct_key was = race; vk_present_direct_key_clear(&was);
    CHECK(vk_present_direct_need_fill(&was, &race), "a cleared key: no fill");
    CHECK(!vk_present_direct_key_same(&none, &none), "two unknown keys count as the same");
    item_end("T13.5", "border key: fill when unknown or any of ow/oh/dx/dy/dw/dh/buffer differs, never without borders, again after a clear");
}

/* ---- T13.6: a CPU model of the presenter buffers ---- */
enum { NB = 3, MAXW = 72, MAXH = 44 };
typedef struct { uint32_t ow, oh, dw, dh; int32_t dx, dy; } geom;
static const geom G[] = {
    {64, 30, 50, 30, 7, 0},    /* the race's shape: borders left and right */
    {60, 40, 60, 34, 0, 3},    /* borders top and bottom */
    {33, 20, 31, 20, 1, 0},    /* odd offset, 1-texel borders */
    {48, 27, 48, 27, 0, 0},    /* no border */
    {72, 44, 56, 30, 9, 7},    /* borders on all sides */
    {64, 30, 50, 30, 6, 0},    /* the first window, the picture one texel left */
};
enum { NG = sizeof G / sizeof *G };
typedef struct { uint32_t x, y, w, h; } rect;
static rect panel_at(uint32_t w, uint32_t h) {   /* vk_overlay_configure's top-right placement (TOTK_OVERLAY_POS=tr) */
    uint32_t rw = w < 12 ? w : 12, rh = h < 5 ? h : 5, mx = (w - rw) / 2 < 2 ? (w - rw) / 2 : 2, my = (h - rh) / 2 < 2 ? (h - rh) / 2 : 2;
    return (rect){w - rw - mx, my, rw, rh};
}
static void put(uint8_t *img, uint32_t stride, rect r, const uint8_t *panel) {   /* an opaque panel copied in */
    for (uint32_t y = 0; y < r.h; y++) memcpy(img + ((size_t)(r.y + y) * stride + r.x) * 4, panel + (size_t)y * r.w * 4, (size_t)r.w * 4);
}
typedef struct { uint8_t px[MAXW * MAXH * 4]; vk_present_direct_key key; uint64_t handle; int used; } pbuf;
static uint64_t g_handles;
/* Today's copy path into buffer b: the window cleared, the picture copied 1:1 into the fitted rectangle, the panel at the
   window's corner (overlay on), the whole window copied. Also what a generated frame writes (another picture). */
static void copy_path(uint8_t *out, const geom *g, const uint8_t *pic, int overlay, const uint8_t *panel) {
    static uint8_t win[MAXW * MAXH * 4];
    const uint32_t black = 0xFF000000u;
    for (uint32_t k = 0; k < g->ow * g->oh; k++) memcpy(win + (size_t)k * 4, &black, 4);
    for (uint32_t y = 0; y < g->dh; y++) memcpy(win + ((size_t)(g->dy + y) * g->ow + g->dx) * 4, pic + (size_t)y * g->dw * 4, (size_t)g->dw * 4);
    if (overlay) put(win, g->ow, panel_at(g->ow, g->oh), panel);
    memcpy(out, win, (size_t)g->ow * g->oh * 4);
}
/* The direct path: fill when the key says so, the panel into the picture, the picture copied with the helper's region. */
typedef enum { M_DIRECT, M_N1, M_N2, M_N3, M_N4, M_MODELS } model;
static int direct_path(pbuf *b, model m, const geom *g, uint8_t *pic, int overlay, const uint8_t *panel) {
    vk_present_direct_key now = vk_present_direct_key_make(g->ow, g->oh, g->dx, g->dy, g->dw, g->dh, b->handle);
    int fill = m == M_N1 ? !b->used : vk_present_direct_need_fill(&b->key, &now);
    if (fill) { const uint32_t black = 0xFF000000u; for (uint32_t k = 0; k < g->ow * g->oh; k++) memcpy(b->px + (size_t)k * 4, &black, 4); }
    b->key = now; b->used = 1;
    if (overlay) put(pic, g->dw, panel_at(g->dw, g->dh), panel);
    vk_present_direct_region r = vk_present_direct_copy(g->dx, g->dy, g->dw, g->dh, g->ow, g->oh);
    if (vk_present_direct_end(&r) > sizeof b->px) { CHECK(0, "region past the model buffer"); return fill; }
    for (uint32_t y = 0; y < r.h; y++) memcpy(b->px + r.offset + (size_t)y * r.row_length * 4, pic + (size_t)y * r.w * 4, (size_t)r.w * 4);
    return fill;
}
static void t13_6(void) {
    item_begin();
    static pbuf B[M_MODELS][NB];
    for (int m = 0; m < M_MODELS; m++) for (int s = 0; s < NB; s++) { fill_rnd(B[m][s].px, sizeof B[m][s].px); vk_present_direct_key_clear(&B[m][s].key); B[m][s].handle = ++g_handles; B[m][s].used = 0; }
    uint8_t pic[MAXW * MAXH * 4], pic2[MAXW * MAXH * 4], ref[MAXW * MAXH * 4], panel[12 * 5 * 4];
    unsigned differ[M_MODELS] = {0}, direct = 0, copies = 0, generated = 0, fresh = 0, fills = 0, fill_frames = 0;
    unsigned gi = 0; int overlay = 1;
    for (unsigned fr = 0; fr < 4000; fr++) {
        if (rnd_below(40) == 0) gi = rnd_below(NG);                 /* a window or aspect change */
        if (rnd_below(25) == 0) overlay = !overlay;                 /* Minus+R */
        const geom *g = &G[gi]; unsigned s = fr % NB;
        fill_rnd(panel, sizeof panel);
        unsigned ev = rnd_below(100);
        if (ev < 2) {   /* pres_alloc made a new buffer: garbage contents; N4 gets the old handle value back */
            for (int m = 0; m < M_MODELS; m++) {
                fill_rnd(B[m][s].px, sizeof B[m][s].px);
                if (m != M_N4) { vk_present_direct_key_clear(&B[m][s].key); B[m][s].handle = ++g_handles; }
            }
            fresh++;
        }
        fill_rnd(pic, (size_t)g->dw * g->dh * 4);
        if (ev >= 2 && ev < 8) {   /* this frame takes the copy path (e.g. a menu frame without SGSR1): it clears the key */
            for (int m = 0; m < M_MODELS; m++) {
                copy_path(B[m][s].px, g, pic, overlay, panel);
                if (m != M_N2) vk_present_direct_key_clear(&B[m][s].key);
            }
            copies++;
            continue;
        }
        if (ev >= 8 && ev < 12) {   /* a generated frame lands in this buffer (present_generated): it clears the key */
            for (int m = 0; m < M_MODELS; m++) {
                copy_path(B[m][s].px, g, pic, overlay, panel);
                if (m != M_N3) vk_present_direct_key_clear(&B[m][s].key);
            }
            generated++;
            continue;
        }
        /* a direct frame: the reference is today's path with the panel in the picture's corner */
        memcpy(pic2, pic, (size_t)g->dw * g->dh * 4);
        if (overlay) put(pic2, g->dw, panel_at(g->dw, g->dh), panel);
        copy_path(ref, g, pic2, 0, panel);
        size_t n = (size_t)g->ow * g->oh * 4;
        for (int m = 0; m < M_MODELS; m++) {
            memcpy(pic2, pic, (size_t)g->dw * g->dh * 4);
            int f = direct_path(&B[m][s], (model)m, g, pic2, overlay, panel);
            if (m == M_DIRECT) { fills += f; fill_frames += f && vk_present_direct_border(g->dw, g->dh, g->ow, g->oh); }
            if (memcmp(B[m][s].px, ref, n)) differ[m]++;
        }
        direct++;
    }
    CHECK(!differ[M_DIRECT], "%u direct frames differ from today's path (panel in the picture)", differ[M_DIRECT]);
    CHECK(differ[M_N1], "N1 (no key: borders filled at a buffer's first frame only) never differed");
    CHECK(differ[M_N2], "N2 (a copy-path frame keeps the key) never differed");
    CHECK(differ[M_N3], "N3 (a generated frame keeps the key) never differed");
    CHECK(differ[M_N4], "N4 (a new buffer with the old handle keeps the key) never differed");
    CHECK(fills < direct / 2, "%u fills in %u direct frames: not once per geometry", fills, direct);
    char what[400];
    snprintf(what, sizeof what, "model, 3 buffers, 4000 frames (%u direct, %u copy path, %u generated, %u new buffers, %u fills): direct == today's with the panel in the picture; "
             "negative controls differ in %u (N1 no key) / %u (N2 copy path keeps key) / %u (N3 generated keeps key) / %u (N4 new buffer keeps key) frames",
             direct, copies, generated, fresh, fills, differ[M_N1], differ[M_N2], differ[M_N3], differ[M_N4]);
    item_end("T13.6", what);
}

static void t13_7(void) {
    item_begin();
    const double ow = 2848, oh = 1320, dw = 2347, dh = 1320, MB = 1e6;
    double win = ow * oh * 4, pic = dw * dh * 4;
    double today = win /* clear */ + 2 * pic /* blit read + write */ + 2 * win /* copy read + write */, direct = 2 * pic;
    printf("  T13.7 race 2848x1320, picture 2347x1320 at 250,0: today's present-copy %.1f MB a frame (clear %.1f, blit %.1f, copy %.1f), direct %.1f MB (%.0f%%); "
           "at 27 fps %.2f GB/s less\n", today / MB, win / MB, 2 * pic / MB, 2 * win / MB, direct / MB, 100 * direct / today, (today - direct) * 27 / 1e9);
    CHECK(direct / today < 0.4, "the direct copy moves %.0f%% of today's bytes", 100 * direct / today);
    item_end("T13.7", "traffic of the race geometry: today's present-copy vs the direct copy (printed)");
}

int main(void) {
    t13_1(); t13_2(); t13_3(); t13_4(); t13_5(); t13_6(); t13_7();
    return finish();
}
