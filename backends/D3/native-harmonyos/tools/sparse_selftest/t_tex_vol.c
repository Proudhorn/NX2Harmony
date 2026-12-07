/* T12: TOTK_OHOS_TEX_VOL_DECAY (docs/design/P6-perf-plan.md C2; overlay android/gfx/vk_tex_vol.h, which vk_res.c's
   tex_content_changed uses for Mario Kart World). A model of one texture of an untracked CPU pool: the walker checks it
   in the frames it is used (once or several times a frame, one check per submission), its guest bytes change on given
   frames (before that frame's checks), game flushes overlap it on given checks. A check hashes when tex_vol_cause says so
   and then does what tex_content_changed does: cframe = the frame; a hash equal to the last one may send a volatile
   texture back to the audit (tex_vol_decays); a different one makes it volatile (cchanged = the frame) and re-uploads,
   which takes the new hash as the baseline.
   Items:
   T12.1 decay 0 is the rule before it: random states give the same skip decisions as vk_res.c's old expression and
         Tears of the Kingdom's causes; with the decay on, the same decisions as Tears of the Kingdom's port (its catch-up
         counted as an audit there).
   T12.2 TOTK_OHOS_TEX_VOL_DECAY's parsing.
   T12.3 the save-load case (Tears of the Kingdom's: changes only while the save loaded, then none): decay 0 hashes the
         texture in every frame for good; decay 150 sends it back to the audit 150 frames after its last change, then
         hashes it on its audit frames only; no change is missed.
   T12.4 a change after the decay is seen within one audit period and makes the texture volatile again; it decays again.
   T12.5 random sweep (use patterns with gaps, 1-9 checks a frame, flushes, change bursts; audit 1/4/16/64, decay
         0/1/16/150/1000): every change is re-uploaded, no upload without a change, at most one hash a frame without a
         flush; with the decay on, every change is seen less than 2 audit periods + the longest use gap after it; a
         volatile texture decays only after the decay's frames unchanged.
   T12.6 catch-up: a texture used only off its audit frame is never hashed with decay 0 (the old blind spot: its change is
         never seen); with the decay on it is hashed every 2 audit periods and its change is seen.
   T12.7 several checks a frame: one hash a frame; a flush hashes again in the same frame.
   T12.8 TOTK_OHOS_TEX_CHECK=hash: hashed in every frame it is used, decay or not.
   T12.9 cost (informative, plus bounds): Tears of the Kingdom's 5 textures (~25 MiB) volatile from the load, and
         mkw-s0-1's 8 MiB uncached texture (1024x8192 format 0x1) changing every 137-411 frames without a flush: MiB
         hashed per 300 frames with decay 0 and 150, and how late the 8 MiB texture's changes are seen.
   T12.SW5 (the TOTK_GAME_SW5 build only; docs/DESIGN-SW5.md 4.6, 5.14): Samurai Warriors 5's TOTK_OHOS_TEX_VOL_PIN, MKW
         4d99a60's switch on this tree's rule without the decay, off by default (vk_tex_vol.h tex_vol_skip_sw5, which
         vk_res.c's SW5 build calls): tex_vol_pinned's truth table; unpinned, the skip is the rule before it term by term
         (random states against old_skip and tex_vol_cause with decay 0); pinned, no check is skipped, also a second check
         in the frame (cframe == fr) and a texture not volatile yet off its audit frame (!cvol); a glyph atlas used once a
         frame with audit 16 (SW5's TOTK_OHOS_TEX_AUDIT) and written at frames 37 and 50: unpinned uploaded at 43 (its
         audit frame) and 50, pinned at 37 and 50; a write between two checks of a frame is uploaded at the second check
         when pinned, the next frame unpinned. Reverse control: without `!pinned &&` in tex_vol_skip_sw5 it fails. */
#include "selftest.h"
#include "vk_tex_vol.h"

typedef struct {
    uint64_t serial, cframe, cchanged, chash, content;
    int cvol, hash_all;
    unsigned period, decay;
    uint64_t hashes, by_cause[TEX_VOL_CAUSES], decays, uploads, bytes, size;
    uint64_t last_hash_frame, hashes_this_frame;
    uint64_t bad_double;   /* a second hash in a frame without a flush */
    uint64_t bad_decay;    /* a decay before the decay's frames */
    int64_t decay_frame;   /* the last decay's frame, -1: none */
} model;

static void model_init(model *m, uint64_t serial, unsigned period, unsigned decay) {
    memset(m, 0, sizeof *m);
    m->serial = serial; m->period = period; m->decay = decay; m->size = 1; m->decay_frame = -1;
    m->content = m->chash = 0x1234;   /* the upload's baseline */
    m->last_hash_frame = ~0ull;
}
/* one check in frame fr; 1 when it re-uploads */
static int check(model *m, uint64_t fr, int flushed) {
    int c = tex_vol_cause(fr, m->cframe, m->serial, m->cvol, flushed, m->hash_all, m->period, m->decay);
    if (c == TEX_VOL_SKIP) return 0;
    if (m->last_hash_frame == fr) { m->hashes_this_frame++; if (!flushed) m->bad_double++; }
    else { m->last_hash_frame = fr; m->hashes_this_frame = 1; }
    m->cframe = fr;
    m->hashes++; m->by_cause[c]++; m->bytes += m->size;
    if (m->content == m->chash) {
        if (tex_vol_decays(fr, m->cchanged, m->cvol, m->decay)) {
            if (!m->decay || fr - m->cchanged < m->decay) m->bad_decay++;
            m->cvol = 0; m->decays++; m->decay_frame = (int64_t)fr;
        }
        return 0;
    }
    m->cvol = 1; m->cchanged = fr; m->chash = m->content; m->uploads++;
    return 1;
}

/* vk_res.c before C2 (and the OoT build): the skip decision */
static int old_skip(uint64_t fr, uint64_t cframe, uint64_t serial, int cvol, int flushed, int hash_all, unsigned period) {
    int audit = cframe != fr && (fr + serial) % period == 0;
    return !flushed && !audit && (cframe == fr || (!cvol && !hash_all));
}
/* Tears of the Kingdom's tex_content_changed (NativeGames-harmonyos vk_res.c 1051-1059): the cause, -1 for a skip */
enum { NG_AUDIT, NG_VOLATILE, NG_FLUSH };
static int ng_cause(uint64_t fr, uint64_t cframe, uint64_t serial, int cvol, int flushed, int hash_all, unsigned period, unsigned decay) {
    int audit = cframe != fr && (fr + serial) % period == 0;
    if (!audit && decay && cframe != fr && fr - cframe >= 2ull * period) audit = 1;
    if (!flushed && !audit && (cframe == fr || (!cvol && !hash_all))) return -1;
    return flushed ? NG_FLUSH : cvol || hash_all ? NG_VOLATILE : NG_AUDIT;
}

static void t1_same_rule(void) {
    static const unsigned periods[] = {1, 2, 3, 4, 16, 64, 4096}, decays[] = {0, 1, 2, 16, 150, 1000, 0x7fffffffu};
    item_begin();
    uint64_t n = 0, skips = 0;
    for (int i = 0; i < 2000000; i++) {
        unsigned period = rnd_below(4) ? periods[rnd_below(7)] : 1 + rnd_below(200);
        uint64_t fr = rnd_below(8) ? rnd_below(1000000) : rnd(), cframe;
        switch (rnd_below(6)) {
        case 0: cframe = fr; break;
        case 1: cframe = 0; break;
        case 2: cframe = fr - rnd_below(3 * period + 2); break;     /* around the catch-up edge */
        case 3: cframe = fr - 2ull * period + rnd_below(3) - 1; break;
        case 4: cframe = fr + 1 + rnd_below(10); break;          /* not expected (the frame only grows), any answer but consistent */
        default: cframe = rnd(); break;
        }
        uint64_t serial = rnd_below(2) ? rnd_below(100000) : rnd();
        int cvol = rnd_below(2), flushed = rnd_below(4) == 0, hash_all = rnd_below(8) == 0;
        /* decay 0: the old rule, Tears of the Kingdom's causes */
        int c0 = tex_vol_cause(fr, cframe, serial, cvol, flushed, hash_all, period, 0);
        int o = old_skip(fr, cframe, serial, cvol, flushed, hash_all, period), g0 = ng_cause(fr, cframe, serial, cvol, flushed, hash_all, period, 0);
        CHECK((c0 == TEX_VOL_SKIP) == o, "decay 0: fr %" PRIu64 " cframe %" PRIu64 " serial %" PRIu64 " cvol %d flushed %d all %d period %u: cause %d, old skip %d", fr, cframe, serial, cvol, flushed, hash_all, period, c0, o);
        CHECK(c0 != TEX_VOL_CATCHUP, "decay 0 gave a catch-up");
        CHECK(c0 == (g0 < 0 ? TEX_VOL_SKIP : g0 == NG_FLUSH ? TEX_VOL_FLUSH : g0 == NG_VOLATILE ? TEX_VOL_VOLATILE : TEX_VOL_AUDIT), "decay 0: cause %d, Tears of the Kingdom %d", c0, g0);
        /* decay on: Tears of the Kingdom's port */
        unsigned decay = decays[1 + rnd_below(6)];
        int c = tex_vol_cause(fr, cframe, serial, cvol, flushed, hash_all, period, decay), g = ng_cause(fr, cframe, serial, cvol, flushed, hash_all, period, decay);
        CHECK((c == TEX_VOL_SKIP) == (g < 0), "decay %u: fr %" PRIu64 " cframe %" PRIu64 " cvol %d flushed %d all %d period %u: cause %d, Tears of the Kingdom %d", decay, fr, cframe, cvol, flushed, hash_all, period, c, g);
        CHECK(g < 0 || c == (g == NG_FLUSH ? TEX_VOL_FLUSH : g == NG_VOLATILE ? TEX_VOL_VOLATILE : (fr + serial) % period == 0 ? TEX_VOL_AUDIT : TEX_VOL_CATCHUP),
              "decay %u: cause %d, Tears of the Kingdom %d", decay, c, g);
        /* the decay itself (Tears of the Kingdom 1064: x->cvol && decay && fr - x->cchanged >= decay) */
        uint64_t cchanged = fr - rnd_below(2 * decay < 4000 ? 2 * decay + 2 : 4000);
        CHECK(tex_vol_decays(fr, cchanged, cvol, decay) == (cvol && fr - cchanged >= decay), "decays");
        CHECK(!tex_vol_decays(fr, cchanged, cvol, 0), "decay 0 decayed");
        n++; skips += c0 == TEX_VOL_SKIP;
    }
    char what[200];
    snprintf(what, sizeof what, "decay 0 is the rule before it, the decay is Tears of the Kingdom's (%" PRIu64 " random states, %" PRIu64 " skips)", n, skips);
    item_end("T12.1", what);
}

static void t2_parse(void) {
    item_begin();
    CHECK(tex_vol_decay_parse(NULL) == 0, "unset");
    CHECK(tex_vol_decay_parse("") == 0, "empty");
    CHECK(tex_vol_decay_parse("0") == 0, "0");
    CHECK(tex_vol_decay_parse("-5") == 0, "-5");
    CHECK(tex_vol_decay_parse("abc") == 0, "abc");
    CHECK(tex_vol_decay_parse("1") == 1, "1");
    CHECK(tex_vol_decay_parse("150") == 150, "150");
    CHECK(tex_vol_decay_parse("150x") == 150, "150x (atoi-like, as Tears of the Kingdom)");
    CHECK(tex_vol_decay_parse("99999999999") == 0x7fffffffu, "clamped");
    item_end("T12.2", "TOTK_OHOS_TEX_VOL_DECAY parsing: unset, empty, 0, negative, text -> 0; 150 -> 150; huge -> 2^31-1");
}

/* the save-load case: used every frame (nsub checks a frame), changes at the given frames */
static void run_frames(model *m, uint64_t from, uint64_t to, int nsub, const uint64_t *chg, int nchg, uint64_t *seen) {
    for (uint64_t fr = from; fr < to; fr++) {
        for (int k = 0; k < nchg; k++) if (chg[k] == fr) m->content = 0xC0DE0000ull + fr;
        for (int s = 0; s < nsub; s++)
            if (check(m, fr, 0)) for (int k = nchg - 1; k >= 0; k--) if (chg[k] <= fr && seen[k] == ~0ull) { seen[k] = fr; break; }
    }
}

static void t3_save_load(void) {
    item_begin();
    static const uint64_t chg[] = {40, 45, 50, 55, 60};
    char what[400] = "";
    uint64_t win[2] = {0, 0};
    for (int d = 0; d < 2; d++) {
        model m; model_init(&m, 5, 16, d ? 150 : 0);
        uint64_t seen[5]; memset(seen, 0xff, sizeof seen);
        run_frames(&m, 1, 900, 9, chg, 5, seen);
        uint64_t h0 = m.hashes;
        run_frames(&m, 900, 1200, 9, chg, 5, seen);
        win[d] = m.hashes - h0;
        CHECK(m.uploads == 5, "decay %u: %" PRIu64 " uploads, want 5", m.decay, m.uploads);
        CHECK(seen[0] == 43, "decay %u: the first change (frame 40, not volatile yet) seen in frame %" PRIu64 ", want its audit frame 43", m.decay, seen[0]);
        for (int k = 1; k < 5; k++) CHECK(seen[k] == chg[k], "decay %u: change %d (frame %" PRIu64 ") seen in frame %" PRIu64, m.decay, k, chg[k], seen[k]);
        CHECK(m.bad_double == 0, "decay %u: %" PRIu64 " second hashes in a frame", m.decay, m.bad_double);
        CHECK(m.by_cause[TEX_VOL_CATCHUP] == 0, "decay %u: %" PRIu64 " catch-ups of a texture used every frame", m.decay, m.by_cause[TEX_VOL_CATCHUP]);
        if (!d) {
            CHECK(win[0] == 300, "decay 0: %" PRIu64 " hashes in frames 900-1199, want 300 (every frame, for good)", win[0]);
            CHECK(m.decays == 0 && m.cvol, "decay 0: decayed");
        } else {
            CHECK(m.decays == 1 && m.decay_frame == 210, "decay 150: %" PRIu64 " decays, the last in frame %" PRId64 ", want one in frame 210 (60 + 150)", m.decays, m.decay_frame);
            uint64_t want = 0; for (uint64_t fr = 900; fr < 1200; fr++) want += (fr + 5) % 16 == 0;
            CHECK(win[1] == want, "decay 150: %" PRIu64 " hashes in frames 900-1199, want %" PRIu64 " (its audit frames)", win[1], want);
            CHECK(m.bad_decay == 0, "early decay");
        }
    }
    snprintf(what, sizeof what, "save-load case: hashes in a 300-frame window %" PRIu64 " with decay 0, %" PRIu64 " with 150 (back to the audit in frame 210 = last change + 150); every change seen", win[0], win[1]);
    item_end("T12.3", what);
}

static void t4_after_decay(void) {
    item_begin();
    static const uint64_t chg[] = {40, 500, 520, 1000};
    model m; model_init(&m, 5, 16, 150);
    uint64_t seen[4]; memset(seen, 0xff, sizeof seen);
    run_frames(&m, 1, 1400, 3, chg, 4, seen);
    /* 40: first change, seen at the audit frame 43; decays at 193; 500: seen at the next audit frame (507), volatile again;
       520: seen at once; decays at 670; 1000: seen at 1003 */
    CHECK(seen[0] == 43 && seen[1] == 507 && seen[2] == 520 && seen[3] == 1003, "seen in %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 ", want 43 507 520 1003", seen[0], seen[1], seen[2], seen[3]);
    CHECK(seen[1] - chg[1] < 16 && seen[3] - chg[3] < 16, "a change after the decay seen later than one audit period");
    CHECK(m.decays == 3 && m.decay_frame == 1153, "%" PRIu64 " decays, the last in frame %" PRId64 ", want 3 (193, 670, 1153)", m.decays, m.decay_frame);
    CHECK(m.uploads == 4 && m.bad_double == 0 && m.bad_decay == 0, "uploads %" PRIu64 ", doubles %" PRIu64 ", early decays %" PRIu64, m.uploads, m.bad_double, m.bad_decay);
    model z; model_init(&z, 5, 16, 0);
    uint64_t zs[4]; memset(zs, 0xff, sizeof zs);
    run_frames(&z, 1, 1400, 3, chg, 4, zs);
    CHECK(zs[1] == 500 && zs[3] == 1000, "decay 0: later changes seen in %" PRIu64 " / %" PRIu64 ", want at once", zs[1], zs[3]);
    item_end("T12.4", "a change after the decay is seen at the next audit frame (7 and 3 frames late), volatile again, decays again 150 frames later; decay 0 sees it at once");
}

/* random sweep */
static void t5_sweep(int rounds) {
    static const unsigned periods[] = {1, 4, 16, 64}, decays[] = {0, 1, 16, 150, 1000};
    item_begin();
    uint64_t changes = 0, worst_on = 0, hashes[5] = {0};
    for (int r = 0; r < rounds; r++) {
        unsigned period = periods[rnd_below(4)];
        for (int di = 0; di < 5; di++) {
            uint64_t save = g_rng;   /* the same scenario for every decay */
            model m; model_init(&m, rnd(), period, decays[di]);
            int kind = rnd_below(4), gap = 1 + rnd_below(40), nsub_max = 1 + rnd_below(9);
            unsigned chg_per_mille = 1 + rnd_below(30), flush_pct = rnd_below(4) ? 0 : rnd_below(30);
            const uint64_t frames = 3000;
            uint64_t pend_frame = ~0ull, last_use = 0, max_gap = 0;   /* the oldest unseen change */
            int volatile_at_change = 0;
            for (uint64_t fr = 1; fr < frames; fr++) {
                int used = kind == 0 ? 1 : kind == 1 ? fr % gap == 0 : kind == 2 ? rnd_below(gap) == 0 : (fr / 200) % 2 == 0 || fr % gap == 0;
                if (rnd_below(1000) < chg_per_mille && fr < frames - 400) {
                    m.content = rnd();
                    if (pend_frame == ~0ull) { pend_frame = fr; volatile_at_change = m.cvol; }
                }
                if (!used) continue;
                if (fr - last_use > max_gap) max_gap = fr - last_use;   /* from frame 0 too: the time before its first use */
                last_use = fr;
                int nsub = 1 + rnd_below(nsub_max);
                for (int s = 0; s < nsub; s++) {
                    int flushed = rnd_below(100) < flush_pct;
                    if (check(&m, fr, flushed)) {
                        CHECK(pend_frame != ~0ull, "an upload without a change");
                        if (pend_frame != ~0ull) {
                            uint64_t late = fr - pend_frame;
                            changes++;
                            if (m.decay) {
                                /* bound: the first use at or after max(change, last hash + 2 periods) */
                                CHECK(late < 2ull * period + (max_gap > gap ? max_gap : gap) + 1, "decay %u period %u kind %d gap %d: a change in frame %" PRIu64 " seen %" PRIu64 " frames late", m.decay, period, kind, gap, pend_frame, late);
                                if (late > worst_on) worst_on = late;
                            }
                            if (volatile_at_change && !m.decay) CHECK(late <= (uint64_t)(max_gap > gap ? max_gap : gap), "volatile, decay 0: seen %" PRIu64 " frames late", late);
                            pend_frame = ~0ull;
                        }
                    }
                }
            }
            /* every change seen by the end with the decay on (uses continue past the last change) */
            if (m.decay) CHECK(pend_frame == ~0ull || kind == 2, "decay %u period %u kind %d: a change in frame %" PRIu64 " never seen", m.decay, period, kind, pend_frame);
            if (!m.decay && kind == 0 && period <= 64) CHECK(pend_frame == ~0ull, "decay 0, used every frame: a change in frame %" PRIu64 " never seen", pend_frame);
            CHECK(m.bad_double == 0, "decay %u: %" PRIu64 " second hashes in a frame without a flush", m.decay, m.bad_double);
            CHECK(m.bad_decay == 0, "decay %u: %" PRIu64 " early decays", m.decay, m.bad_decay);
            if (!m.decay) CHECK(m.decays == 0 && m.by_cause[TEX_VOL_CATCHUP] == 0, "decay 0: decays or catch-ups");
            hashes[di] += m.hashes;
            if (di < 4) g_rng = save;
        }
    }
    char what[300];
    snprintf(what, sizeof what, "random sweep, %d scenarios x 5 decays: %" PRIu64 " change bursts seen, no upload without a change, worst lateness with the decay on %" PRIu64 " frames; hashes decay 0/1/16/150/1000: %" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64,
             rounds, changes, worst_on, hashes[0], hashes[1], hashes[2], hashes[3], hashes[4]);
    item_end("T12.5", what);
}

static void t6_catchup(void) {
    item_begin();
    uint64_t h[2] = {0, 0}, seen[2] = {~0ull, ~0ull};
    for (int d = 0; d < 2; d++) {
        model m; model_init(&m, 3, 16, d ? 150 : 0);
        for (uint64_t fr = 1; fr < 2000; fr++) {
            if (fr == 1000) m.content = 0xBEEF;
            if ((fr + 3) % 16 != 8) continue;   /* used only 8 frames off its audit frame */
            if (check(&m, fr, 0) && seen[d] == ~0ull) seen[d] = fr;
        }
        h[d] = m.hashes;
        if (!d) CHECK(m.hashes == 0 && seen[0] == ~0ull, "decay 0: %" PRIu64 " hashes, change seen in %" PRIu64 " (the old rule never hashes it)", m.hashes, seen[0]);
        else {
            CHECK(m.by_cause[TEX_VOL_AUDIT] == 0 && m.by_cause[TEX_VOL_FLUSH] == 0 && m.by_cause[TEX_VOL_CATCHUP] + m.by_cause[TEX_VOL_VOLATILE] == m.hashes,
                  "decay 150: causes audit %" PRIu64 " flush %" PRIu64 " catch-up %" PRIu64 " volatile %" PRIu64 " of %" PRIu64, m.by_cause[TEX_VOL_AUDIT],
                  m.by_cause[TEX_VOL_FLUSH], m.by_cause[TEX_VOL_CATCHUP], m.by_cause[TEX_VOL_VOLATILE], m.hashes);
            CHECK(seen[1] != ~0ull && seen[1] - 1000 < 2 * 16 + 16, "decay 150: change in frame 1000 seen in %" PRIu64, seen[1]);
            /* uses every 16 frames, hashed when 32 frames or more since the last hash: every second use (1999 / 32 ~ 62) */
            CHECK(m.hashes >= 55 && m.hashes <= 70, "decay 150: %" PRIu64 " hashes in 2000 frames, want about 62", m.hashes);
        }
    }
    char what[300];
    snprintf(what, sizeof what, "catch-up: used only off its audit frame, decay 0 never hashes it (its change unseen), decay 150 hashes it %" PRIu64 " times in 2000 frames and sees its change %" PRIu64 " frames late", h[1], seen[1] - 1000);
    item_end("T12.6", what);
}

static void t7_same_frame(void) {
    item_begin();
    model m; model_init(&m, 0, 16, 150);
    for (uint64_t fr = 1; fr < 200; fr++) {
        uint64_t before = m.hashes;
        for (int s = 0; s < 9; s++) check(&m, fr, fr == 100 && s == 4);
        uint64_t n = m.hashes - before;
        if (fr == 100) CHECK(n == ((fr % 16 == 0) ? 2u : 1u), "frame 100: %" PRIu64 " hashes, want the flush's one (plus the audit's)", n);
        else CHECK(n <= 1, "frame %" PRIu64 ": %" PRIu64 " hashes", fr, n);
    }
    CHECK(m.by_cause[TEX_VOL_FLUSH] == 1, "%" PRIu64 " flush hashes", m.by_cause[TEX_VOL_FLUSH]);
    /* a volatile texture: still one a frame, the flush adds one in its frame */
    model v; model_init(&v, 0, 16, 150);
    v.content = 1; check(&v, 16, 0);   /* audit frame: changed, volatile */
    for (uint64_t fr = 17; fr < 60; fr++) {
        uint64_t before = v.hashes;
        for (int s = 0; s < 9; s++) check(&v, fr, fr == 30 && s == 8);
        CHECK(v.hashes - before == (fr == 30 ? 2u : 1u), "volatile, frame %" PRIu64 ": %" PRIu64 " hashes", fr, v.hashes - before);
    }
    item_end("T12.7", "9 checks a frame: one hash a frame; a flush hashes once more in its frame");
}

static void t8_hash_all(void) {
    item_begin();
    model m; model_init(&m, 7, 16, 150); m.hash_all = 1;
    for (uint64_t fr = 1; fr < 1000; fr++) {
        if (fr == 50) m.content = 9;
        uint64_t before = m.hashes;
        check(&m, fr, 0); check(&m, fr, 0);
        CHECK(m.hashes - before == 1, "frame %" PRIu64 ": %" PRIu64 " hashes", fr, m.hashes - before);
    }
    CHECK(m.decays == 1 && m.decay_frame == 200 && m.by_cause[TEX_VOL_VOLATILE] == m.hashes, "decays %" PRIu64 " (frame %" PRId64 "), volatile-cause %" PRIu64 " of %" PRIu64, m.decays, m.decay_frame, m.by_cause[TEX_VOL_VOLATILE], m.hashes);
    item_end("T12.8", "TOTK_OHOS_TEX_CHECK=hash: hashed in every frame it is used; the decay changes only the volatile mark");
}

static void t9_cost(void) {
    item_begin();
    char what[600];
    double mib[2][2]; uint64_t worst[2] = {0, 0};
    for (int d = 0; d < 2; d++) {
        unsigned decay = d ? 150 : 0;
        /* Tears of the Kingdom: 5 textures of 5 MiB that changed only while the save loaded (frames 30-90) */
        uint64_t b = 0;
        for (int i = 0; i < 5; i++) {
            model m; model_init(&m, 100 + i * 7, 16, decay); m.size = 5u << 20;
            for (uint64_t fr = 1; fr < 1500; fr++) {
                if (fr >= 30 && fr <= 90 && fr % 10 == i) m.content = fr;
                if (fr == 1200) m.bytes = 0;
                check(&m, fr, 0);
            }
            b += m.bytes;   /* 6-7 changes; the first two merge when the first audit frame comes after the second */
            CHECK(m.uploads >= 5 && m.uploads <= 7, "save texture %d: %" PRIu64 " uploads", i, m.uploads);
        }
        mib[d][0] = b / 1048576.0;
        /* mkw-s0-1: 8 MiB, uncached, no flush, changes 137, 185, 233, 248, 411 frames apart (frames 1794-3009 there) */
        static const uint64_t gaps[] = {137, 185, 233, 248, 411};
        uint64_t chg[6] = {200}; for (int k = 0; k < 5; k++) chg[k + 1] = chg[k] + gaps[k];
        model m; model_init(&m, 31, 16, decay); m.size = 8u << 20;
        uint64_t seen[6]; memset(seen, 0xff, sizeof seen);
        run_frames(&m, 1, chg[5] + 200, 1, chg, 6, seen);
        for (int k = 0; k < 6; k++) {
            CHECK(seen[k] != ~0ull, "8 MiB texture, decay %u: change %d never seen", decay, k);
            if (seen[k] != ~0ull && seen[k] - chg[k] > worst[d]) worst[d] = seen[k] - chg[k];
        }
        mib[d][1] = m.bytes / 1048576.0 * 300.0 / (double)(chg[5] + 199);
    }
    CHECK(mib[1][0] < mib[0][0] / 5, "save textures: %.0f MiB with decay 150, %.0f MiB without", mib[1][0], mib[0][0]);
    CHECK(mib[1][1] < mib[0][1], "8 MiB texture: %.0f MiB with decay 150, %.0f MiB without", mib[1][1], mib[0][1]);
    CHECK(worst[1] < 16, "8 MiB texture, decay 150: a change seen %" PRIu64 " frames late (more than one audit period)", worst[1]);
    snprintf(what, sizeof what, "cost per 300 frames: TotK's 5 save textures %.0f MiB (decay 0) -> %.0f MiB (150); mkw-s0-1's 8 MiB texture %.0f -> %.0f MiB, "
             "its changes seen up to %" PRIu64 " frames late (%" PRIu64 " with decay 0: only its first change, before it is volatile)",
             mib[0][0], mib[1][0], mib[0][1], mib[1][1], worst[1], worst[0]);
    item_end("T12.9", what);
}

#if defined(TOTK_GAME_SW5)
/* one check as vk_res.c's SW5 build does it (no decay); 1 when it re-uploads */
static int check_sw5(model *m, uint64_t fr, int flushed, int pinned) {
    if (tex_vol_skip_sw5(fr, m->cframe, m->serial, m->cvol, flushed, m->hash_all, m->period, pinned)) return 0;
    if (m->last_hash_frame == fr) m->hashes_this_frame++;
    else { m->last_hash_frame = fr; m->hashes_this_frame = 1; }
    m->cframe = fr; m->hashes++; m->bytes += m->size;
    if (m->content == m->chash) return 0;
    m->cvol = 1; m->cchanged = fr; m->chash = m->content; m->uploads++;
    return 1;
}
static void t_sw5_pin(void) {
    item_begin();
    CHECK(tex_vol_pinned(0x22, 0x10, 1) && tex_vol_pinned(0x22, 0x40, 1) && tex_vol_pinned(0x2, 0x50, 1), "pitch-linear in a CPU_UNCACHED pool not pinned");
    CHECK(!tex_vol_pinned(0x22, 0x10, 0) && !tex_vol_pinned(0x2, 0x50, 0), "pinned with the switch off");
    CHECK(!tex_vol_pinned(0x24, 0x10, 1) && !tex_vol_pinned(0x21, 0x10, 1), "pinned in a CPU_CACHED / CPU_NO_ACCESS pool");
    CHECK(!tex_vol_pinned(0x22, 0x0, 1) && !tex_vol_pinned(0x22, 0x8, 1) && !tex_vol_pinned(0x22, 0x4, 1), "a block-linear texture pinned");
    /* random states: unpinned is the rule before it, pinned never skips */
    uint64_t n = 0, skips = 0, same_frame = 0, not_volatile = 0;
    for (int i = 0; i < 1000000; i++) {
        unsigned period = rnd_below(4) ? (unsigned[]){1, 4, 16, 64}[rnd_below(4)] : 1 + rnd_below(200);
        uint64_t fr = rnd_below(8) ? rnd_below(1000000) : rnd();
        uint64_t cframe = rnd_below(3) == 0 ? fr : rnd_below(4) == 0 ? 0 : fr - rnd_below(3 * period + 2);
        uint64_t serial = rnd_below(2) ? rnd_below(100000) : rnd();
        int cvol = rnd_below(2), flushed = rnd_below(4) == 0, hash_all = rnd_below(8) == 0;
        int s0 = tex_vol_skip_sw5(fr, cframe, serial, cvol, flushed, hash_all, period, 0);
        CHECK(s0 == old_skip(fr, cframe, serial, cvol, flushed, hash_all, period), "unpinned: fr %" PRIu64 " cframe %" PRIu64 " cvol %d flushed %d all %d period %u: skip %d, the rule before it %d",
              fr, cframe, cvol, flushed, hash_all, period, s0, old_skip(fr, cframe, serial, cvol, flushed, hash_all, period));
        CHECK(s0 == (tex_vol_cause(fr, cframe, serial, cvol, flushed, hash_all, period, 0) == TEX_VOL_SKIP), "unpinned: not tex_vol_cause's decay 0");
        CHECK(!tex_vol_skip_sw5(fr, cframe, serial, cvol, flushed, hash_all, period, 1), "pinned: skipped (fr %" PRIu64 " cframe %" PRIu64 " cvol %d flushed %d)", fr, cframe, cvol, flushed);
        n++; skips += s0; same_frame += s0 && cframe == fr; not_volatile += s0 && cframe != fr;
    }
    /* the two skips the pin overrides, by name */
    CHECK(tex_vol_skip_sw5(100, 100, 5, 1, 0, 0, 16, 0) && !tex_vol_skip_sw5(100, 100, 5, 1, 0, 0, 16, 1), "a second check in the frame (cframe == fr)");
    CHECK(tex_vol_skip_sw5(100, 99, 5, 0, 0, 0, 16, 0) && !tex_vol_skip_sw5(100, 99, 5, 0, 0, 0, 16, 1), "not volatile, off its audit frame (!cvol)");
    /* a glyph atlas: one check a frame, audit 16, serial 5 (audit frames 11, 27, 43, ...), written at 37 and 50 */
    uint64_t up[2][4]; int nup[2] = {0, 0}; uint64_t hashes[2] = {0, 0};
    for (int pin = 0; pin < 2; pin++) {
        model m; model_init(&m, 5, 16, 0);
        for (uint64_t fr = 1; fr < 120; fr++) {
            if (fr == 37 || fr == 50) m.content = 0xC0DE0000ull + fr;
            if (check_sw5(&m, fr, 0, pin) && nup[pin] < 4) up[pin][nup[pin]++] = fr;
        }
        hashes[pin] = m.hashes;
    }
    CHECK(nup[0] == 2 && up[0][0] == 43 && up[0][1] == 50, "unpinned: %d uploads (%" PRIu64 " %" PRIu64 "), want 43 50", nup[0], nup[0] > 0 ? up[0][0] : 0, nup[0] > 1 ? up[0][1] : 0);
    CHECK(nup[1] == 2 && up[1][0] == 37 && up[1][1] == 50, "pinned: %d uploads (%" PRIu64 " %" PRIu64 "), want 37 50", nup[1], nup[1] > 0 ? up[1][0] : 0, nup[1] > 1 ? up[1][1] : 0);
    CHECK(hashes[1] == 119, "pinned: %" PRIu64 " hashes in 119 frames, want one a frame", hashes[1]);
    /* a write between checks 1 and 2 of frame 100 (two submissions), the texture volatile already */
    for (int pin = 0; pin < 2; pin++) {
        model m; model_init(&m, 7, 16, 0);
        m.cvol = 1; m.cchanged = 90; m.cframe = 99;
        check_sw5(&m, 100, 0, pin);
        m.content = 0xBEEF;
        int second = check_sw5(&m, 100, 0, pin), next = check_sw5(&m, 101, 0, pin);
        if (pin) CHECK(second && !next, "pinned: a write between two checks of a frame not uploaded at the second (%d, next frame %d)", second, next);
        else CHECK(!second && next, "unpinned: expected the upload in the next frame (%d / %d)", second, next);
    }
    char what[600];
    snprintf(what, sizeof what, "SW5 TOTK_OHOS_TEX_VOL_PIN (no decay): pitch-linear CPU_UNCACHED only; unpinned = the rule before it in %" PRIu64 " random states (%" PRIu64 " skips: %" PRIu64 " a second check in the frame, %" PRIu64 " not volatile off the audit frame), pinned never skips; "
             "atlas written at 37 / 50: unpinned 43 50, pinned 37 50 (%" PRIu64 " hashes in 119 frames, %" PRIu64 " unpinned); a mid-frame write uploaded at the next check when pinned", n, skips, same_frame, not_volatile, hashes[1], hashes[0]);
    item_end("T12.SW5", what);
}
#endif
int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 3000;
    t1_same_rule();
    t2_parse();
    t3_save_load();
    t4_after_decay();
    t5_sweep(rounds);
    t6_catchup();
    t7_same_frame();
    t8_hash_all();
    t9_cost();
#if defined(TOTK_GAME_SW5)
    t_sw5_pin();
#endif
    return finish();
}
