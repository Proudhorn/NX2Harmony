/* T14: TOTK_OHOS_MESH_FB_BATCH (docs/design/P10-gpu-cost-2026-12-01.md 2.6; overlay android/gfx/vk_mesh_fb.h, which
   vk_draw.c's mesh_feedback_batch runs for Mario Kart World). A model of the feedback words: each mesh draw's control
   block (MESH_C_WORDS words in a vk_transient buffer, possibly a new arena chunk mid-run) holds what it ran in its
   MESH_C_DISP and MESH_C_TDISP words; today's copies (one after each draw, serialized by vk_barrier_all) put them into
   the draw's site of the feedback buffer in command order; the batched plan copies once per run. Runs are cut as
   vk_draw.c cuts them: mesh_draw's head plus at most MESH_Q draws queued by mesh_ahead (a full queue ends the run with
   stop = OP_COUNT_), one draw a run with TOTK_OHOS_MESH_AHEAD=0. A plan's regions are applied in a random order (one
   vkCmdCopyBuffer does not order its regions), the per-run copies in their order.
   Items:
   T14.1 the race run (mkw-gprof1: 68 draws on 12 sites, one buffer): 1 group, 24 regions, 56 deduped; each site's two
         regions come from its last draw (DISP -> 8 * site, TDISP -> 8 * site + 4, 4 bytes each); the feedback equals
         today's.
   T14.2 two and three source buffers (the arena took a new chunk mid-run; also interleaved): one group per buffer that
         holds a site's last draw, each group's regions from its own buffer only, the groups contiguous and covering all
         regions; the feedback equals today's.
   T14.3 draws without a copy: ok = 0 (the kernels missing or building) and fb_due = 0 are skipped, and such a later
         draw of a site does not hide the earlier due one; nothing due: 0 groups, no region.
   T14.4 one site a draw (P10 2.2's TOTK_OHOS_MESH_SITE_SEQ): 2 regions a draw, nothing deduped.
   T14.5 TOTK_OHOS_MESH_AHEAD=0 (review of 2.6): one draw a run, 2 regions in 1 group each; a frame of 68 such runs on
         12 sites gives today's feedback.
   T14.6 the queue limit (review of 2.6): a run of MESH_Q + 1 = 97 draws, the rest in the next run: 97 unique sites need
         194 regions, the 2 * (MESH_Q + 1) array of vk_draw.c; shared sites across the two runs give today's feedback.
         Refusals (-1, vk_draw.c then makes today's copies): more than VK_MESH_FB_MAX draws, a site at or past the
         table, regions or groups past their arrays; n = 0 plans nothing.
   T14.7 random sweep: frames of random runs (1-97 draws, AHEAD on or off), 1-20 shared sites or unique ones, 5% of the
         draws without a copy, 1-3 buffers: per run the counts (due, deduped, regions = 2 x the distinct due sites),
         destinations pairwise disjoint, groups contiguous with one source each; the feedback equals today's.
   T14.8 negative control: without the dedupe (each draw planned alone, all regions in one list newest first, applied in
         list order as lavapipe does) the race run leaves 12 sites with an older draw's words, and the destinations
         overlap; the dedupe is what makes the one copy right.
   T14.9 TOTK_OHOS_MESH_FB_BATCH's parsing: '1...' on; unset, empty, '0', '2' off. */
#include "selftest.h"
#include "vk_mesh_fb.h"

/* vk_draw.c's control block words and table sizes (MESH_C_* at the mesh section's enum, MESH_SITES / MESH_Q) */
enum { MESH_C_TDISP = 4, MESH_C_DISP = 8, MESH_C_WORDS = 20, MESH_SITES = 512, MESH_Q = 96, RUN_MAX = MESH_Q + 1 };
enum { NBUF = 3, BUF_BYTES = 4096 * MESH_C_WORDS * 4 };

typedef struct { uint32_t site; int ok, due, buf; uint32_t disp, tdisp; } draw_t;   /* one mesh draw of a frame */
static uint8_t g_mem[NBUF][BUF_BYTES];   /* the control-block buffers */
static uint32_t g_used[NBUF];            /* bytes allocated in each (an arena chunk) */
static uint32_t fb_today[MESH_SITES * 2], fb_batch[MESH_SITES * 2];

static uint64_t buf_id(int b) { return 0xB0000000ull + (uint64_t)b * 0x1000; }   /* a VkBuffer's bits */
static int buf_of(uint64_t id) { return (int)((id - 0xB0000000ull) / 0x1000); }

/* the control block of a draw, as mesh_dispatch fills it and its kernels leave it */
static vk_mesh_fb_in place(const draw_t *d) {
    uint32_t coff = g_used[d->buf]; g_used[d->buf] += MESH_C_WORDS * 4;
    if (g_used[d->buf] > BUF_BYTES) { fprintf(stderr, "test arena full\n"); exit(2); }
    uint32_t *c = (uint32_t *)(g_mem[d->buf] + coff);
    for (int w = 0; w < MESH_C_WORDS; w++) c[w] = 0xC0DE0000u + w;
    c[MESH_C_DISP] = d->disp; c[MESH_C_TDISP] = d->tdisp;
    return (vk_mesh_fb_in){buf_id(d->buf), coff + 4u * MESH_C_DISP, coff + 4u * MESH_C_TDISP, d->site, d->ok, d->due};
}
/* today's copies: each draw with ok and due, in command order */
static void apply_today(const draw_t *d, int n) {
    for (int i = 0; i < n; i++) if (d[i].ok && d[i].due) { fb_today[2 * d[i].site] = d[i].disp; fb_today[2 * d[i].site + 1] = d[i].tdisp; }
}
/* one vkCmdCopyBuffer: its regions in a random order (shuffle 1), or in list order (0) */
static void apply_copy(uint64_t src, const vk_mesh_fb_region *r, int n, int shuffle, uint32_t *fb) {
    int idx[2 * VK_MESH_FB_MAX * 2];
    for (int k = 0; k < n; k++) idx[k] = k;
    for (int k = n - 1; shuffle && k > 0; k--) { int j = (int)rnd_below((uint32_t)k + 1), t = idx[k]; idx[k] = idx[j]; idx[j] = t; }
    for (int k = 0; k < n; k++) {
        const vk_mesh_fb_region *x = &r[idx[k]];
        CHECK(x->size == 4 && x->dst_off % 4 == 0 && x->dst_off + 4 <= MESH_SITES * 8 && x->src_off + 4 <= BUF_BYTES, "region out of range");
        memcpy((uint8_t *)fb + x->dst_off, g_mem[buf_of(src)] + x->src_off, 4);
    }
}
/* 1 when two regions of the list write the same bytes */
static int dst_overlap(const vk_mesh_fb_region *r, int n) {
    for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++)
        if (r[a].dst_off < r[b].dst_off + r[b].size && r[b].dst_off < r[a].dst_off + r[a].size) return 1;
    return 0;
}

typedef struct { int runs, groups, regions, due, deduped, refused; } totals;
/* Plans and applies one run (draws d[0..n), the run's head first), checking the plan's invariants. */
static void run_batched(const draw_t *d, int n, totals *t) {
    static vk_mesh_fb_in in[VK_MESH_FB_MAX]; static vk_mesh_fb_region r[2 * RUN_MAX]; static vk_mesh_fb_group g[RUN_MAX];
    for (int i = 0; i < n; i++) in[i] = place(&d[i]);
    vk_mesh_fb_sum s;
    int ng = vk_mesh_fb_plan(in, n, MESH_SITES, r, 2 * RUN_MAX, g, RUN_MAX, &s);
    CHECK(ng >= 0, "a run of %d draws refused", n);
    if (ng < 0) { t->refused++; apply_today(d, n); return; }
    /* the expected counts */
    int due = 0, distinct = 0;
    for (int i = 0; i < n; i++) {
        if (!d[i].ok || !d[i].due) continue;
        due++;
        int later = 0; for (int j = i + 1; j < n; j++) later |= d[j].ok && d[j].due && d[j].site == d[i].site;
        distinct += !later;
    }
    CHECK(s.due == due && s.deduped == due - distinct && s.regions == 2 * distinct && s.groups == ng, "counts: due %d/%d deduped %d/%d regions %d/%d groups %d/%d",
          s.due, due, s.deduped, due - distinct, s.regions, 2 * distinct, s.groups, ng);
    CHECK(!dst_overlap(r, s.regions), "destinations overlap in a run of %d draws", n);
    int at = 0;
    for (int k = 0; k < ng; k++) {
        CHECK(g[k].first == at && g[k].count > 0 && g[k].count % 2 == 0, "group %d: first %d count %d (expected first %d)", k, g[k].first, g[k].count, at);
        CHECK(g[k].entry >= 0 && g[k].entry < n && in[g[k].entry].src == g[k].src, "group %d: its entry's buffer", k);
        for (int j = 0; j < k; j++) CHECK(g[j].src != g[k].src, "two groups of one buffer");
        for (int q = g[k].first; q < g[k].first + g[k].count; q++) {   /* each region comes from a draw of this buffer */
            int found = 0;
            for (int i = 0; i < n && !found; i++)
                found = in[i].src == g[k].src && (r[q].src_off == in[i].disp_off || r[q].src_off == in[i].tdisp_off);
            CHECK(found, "group %d region %d: not from its buffer", k, q);
        }
        apply_copy(g[k].src, r + g[k].first, g[k].count, 1, fb_batch);
        at += g[k].count;
    }
    CHECK(at == s.regions, "groups cover %d of %d regions", at, s.regions);
    apply_today(d, n);
    t->runs++; t->groups += ng; t->regions += s.regions; t->due += s.due; t->deduped += s.deduped;
}
/* A frame: draws cut into runs of at most run_max (vk_draw.c: head + MESH_Q; 1 with TOTK_OHOS_MESH_AHEAD=0). */
static void frame(const draw_t *d, int n, int run_max, totals *t) {
    for (int at = 0; at < n; ) { int len = n - at < run_max ? n - at : run_max; run_batched(d + at, len, t); at += len; }
}
static void reset(void) {
    memset(g_used, 0, sizeof g_used); memset(g_mem, 0, sizeof g_mem);
    for (int i = 0; i < MESH_SITES * 2; i++) fb_today[i] = fb_batch[i] = 0xEEEEEEEEu;
}
static int fb_same(void) { return !memcmp(fb_today, fb_batch, sizeof fb_today); }
static uint32_t race_site(int i) { return (uint32_t)(i % 12) * 37 % MESH_SITES + 3; }   /* 12 sites spread over the table */
static void race_draws(draw_t *d, int n, int nsites_unique) {
    for (int i = 0; i < n; i++)
        d[i] = (draw_t){nsites_unique ? (uint32_t)(i * 5 + 1) % MESH_SITES : race_site(i), 1, 1, 0, (uint32_t)(i * 7 + 3), (uint32_t)(i * 5 + 1)};
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 3000;
    static draw_t d[4096];

    item_begin(); {   /* T14.1 */
        reset(); race_draws(d, 68, 0);
        vk_mesh_fb_in in[68]; vk_mesh_fb_region r[2 * RUN_MAX]; vk_mesh_fb_group g[RUN_MAX]; vk_mesh_fb_sum s;
        for (int i = 0; i < 68; i++) in[i] = place(&d[i]);
        int ng = vk_mesh_fb_plan(in, 68, MESH_SITES, r, 2 * RUN_MAX, g, RUN_MAX, &s);
        CHECK(ng == 1 && s.regions == 24 && s.due == 68 && s.deduped == 56 && g[0].first == 0 && g[0].count == 24, "ng %d regions %d due %d deduped %d", ng, s.regions, s.due, s.deduped);
        for (int k = 0; ng == 1 && k < 24; k += 2) {
            uint32_t site = (uint32_t)(r[k].dst_off / 8); int last = -1;
            for (int i = 0; i < 68; i++) if (d[i].site == site) last = i;
            CHECK(last >= 56, "site %u: no draw in the last 12", site);
            if (last < 0) continue;
            CHECK(r[k].src_off == in[last].disp_off && r[k].dst_off == 8ull * site && r[k].size == 4, "site %u DISP region", site);
            CHECK(r[k + 1].src_off == in[last].tdisp_off && r[k + 1].dst_off == 8ull * site + 4 && r[k + 1].size == 4, "site %u TDISP region", site);
        }
        if (ng == 1) apply_copy(g[0].src, r, s.regions, 1, fb_batch);
        apply_today(d, 68);
        CHECK(fb_same(), "the feedback differs from today's");
    } item_end("T14.1", "the race run, 68 draws on 12 sites in one buffer: 1 copy of 24 regions (the last draw of each site), 56 deduped, today's feedback");

    item_begin(); {   /* T14.2 */
        /* the last 12 draws (56-67) are the sites' last ones. 0: a new chunk at draw 60 (two buffers hold last draws);
           1: buffers alternating every 5 draws (two); 2: 0-19, 20-59, 60-63 in buffers 0, 1, 2, 64-67 back in 0 (three);
           3: a new chunk at draw 40, before the last draws (only buffer 1 holds last ones: one copy) */
        static const int want_groups[4] = {2, 2, 3, 1};
        for (int variant = 0; variant < 4; variant++) {
            reset(); race_draws(d, 68, 0);
            for (int i = 0; i < 68; i++)
                d[i].buf = variant == 0 ? i >= 60 : variant == 1 ? (i / 5) % 2 : variant == 2 ? (i < 20 ? 0 : i < 60 ? 1 : i < 64 ? 2 : 0) : i >= 40;
            totals t = {0}; run_batched(d, 68, &t);
            CHECK(t.groups == want_groups[variant], "variant %d: %d groups, %d expected", variant, t.groups, want_groups[variant]);
            CHECK(t.regions == 24 && t.deduped == 56, "variant %d: regions %d deduped %d", variant, t.regions, t.deduped);
            CHECK(fb_same(), "variant %d: the feedback differs from today's", variant);
        }
        /* three buffers each holding last draws: sites 0-2 last in buffer 0, 1, 2 */
        reset();
        for (int i = 0; i < 9; i++) d[i] = (draw_t){(uint32_t)(i % 3), 1, 1, i % 3 == 0 ? 2 : i % 3 == 1 ? 0 : 1, 100u + i, 200u + i};
        d[6].buf = 0; d[7].buf = 1; d[8].buf = 2;
        totals t = {0}; run_batched(d, 9, &t);
        CHECK(t.groups == 3 && t.regions == 6 && t.deduped == 6, "three buffers: groups %d regions %d deduped %d", t.groups, t.regions, t.deduped);
        CHECK(fb_same(), "three buffers: the feedback differs from today's");
    } item_end("T14.2", "two and three source buffers (a new arena chunk mid-run, interleaved): one copy per buffer holding a site's last draw, each from its own buffer only, today's feedback");

    item_begin(); {   /* T14.3 */
        reset();
        /* site 5: draw 1 due, draw 3 ok 0 (later), draw 4 due 0 (later): draw 1's words */
        d[0] = (draw_t){9, 1, 1, 0, 11, 12}; d[1] = (draw_t){5, 1, 1, 0, 21, 22}; d[2] = (draw_t){9, 0, 1, 0, 31, 32};
        d[3] = (draw_t){5, 0, 1, 0, 41, 42}; d[4] = (draw_t){5, 1, 0, 0, 51, 52};
        totals t = {0}; run_batched(d, 5, &t);
        CHECK(t.groups == 1 && t.regions == 4 && t.due == 2 && t.deduped == 0, "groups %d regions %d due %d deduped %d", t.groups, t.regions, t.due, t.deduped);
        CHECK(fb_batch[10] == 21 && fb_batch[11] == 22 && fb_batch[18] == 11 && fb_batch[19] == 12, "site 5 %u/%u, site 9 %u/%u", fb_batch[10], fb_batch[11], fb_batch[18], fb_batch[19]);
        CHECK(fb_same(), "the feedback differs from today's");
        /* nothing due */
        for (int i = 0; i < 5; i++) d[i].ok = i % 2, d[i].due = !(i % 2);
        vk_mesh_fb_in in[5]; vk_mesh_fb_region r[10]; vk_mesh_fb_group g[5]; vk_mesh_fb_sum s;
        for (int i = 0; i < 5; i++) in[i] = place(&d[i]);
        int ng = vk_mesh_fb_plan(in, 5, MESH_SITES, r, 10, g, 5, &s);
        CHECK(ng == 0 && s.regions == 0 && s.due == 0 && s.groups == 0, "nothing due: ng %d regions %d", ng, s.regions);
    } item_end("T14.3", "ok = 0 and fb_due = 0 draws are skipped, a later such draw does not hide a site's due draw; nothing due plans nothing");

    item_begin(); {   /* T14.4 */
        reset(); race_draws(d, 68, 1);
        totals t = {0}; run_batched(d, 68, &t);
        CHECK(t.groups == 1 && t.regions == 136 && t.deduped == 0, "groups %d regions %d deduped %d", t.groups, t.regions, t.deduped);
        CHECK(fb_same(), "the feedback differs from today's");
    } item_end("T14.4", "one site a draw (P10 2.2 TOTK_OHOS_MESH_SITE_SEQ): 136 regions for 68 draws, nothing deduped");

    item_begin(); {   /* T14.5 */
        reset(); race_draws(d, 68, 0);
        totals t = {0}; frame(d, 68, 1, &t);
        CHECK(t.runs == 68 && t.groups == 68 && t.regions == 136 && t.deduped == 0, "runs %d groups %d regions %d deduped %d", t.runs, t.groups, t.regions, t.deduped);
        CHECK(fb_same(), "the feedback differs from today's");
    } item_end("T14.5", "TOTK_OHOS_MESH_AHEAD=0: one draw a run, 1 copy of 2 regions each; 68 runs on 12 sites give today's feedback");

    item_begin(); {   /* T14.6 */
        reset(); race_draws(d, RUN_MAX, 1);
        totals t = {0}; run_batched(d, RUN_MAX, &t);
        CHECK(t.regions == 2 * RUN_MAX && t.groups == 1, "a full run of unique sites: regions %d", t.regions);
        CHECK(fb_same(), "a full run: the feedback differs");
        reset(); race_draws(d, 130, 0); t = (totals){0}; frame(d, 130, RUN_MAX, &t);   /* stop = OP_COUNT_ after 97, the rest a run of 33 */
        CHECK(t.runs == 2 && t.regions == 48 && t.deduped == 130 - 24, "130 draws: runs %d regions %d deduped %d", t.runs, t.regions, t.deduped);
        CHECK(fb_same(), "two runs: the feedback differs");
        /* refusals */
        vk_mesh_fb_in in[VK_MESH_FB_MAX + 1]; vk_mesh_fb_region r[2 * (VK_MESH_FB_MAX + 1)]; vk_mesh_fb_group g[VK_MESH_FB_MAX + 1]; vk_mesh_fb_sum s;
        reset(); race_draws(d, VK_MESH_FB_MAX + 1, 1);
        for (int i = 0; i < VK_MESH_FB_MAX + 1; i++) in[i] = place(&d[i]);
        CHECK(vk_mesh_fb_plan(in, VK_MESH_FB_MAX + 1, MESH_SITES, r, 2 * (VK_MESH_FB_MAX + 1), g, VK_MESH_FB_MAX + 1, &s) == -1, "more than VK_MESH_FB_MAX draws not refused");
        CHECK(vk_mesh_fb_plan(in, VK_MESH_FB_MAX, MESH_SITES, r, 2 * VK_MESH_FB_MAX, g, VK_MESH_FB_MAX, &s) == 1, "VK_MESH_FB_MAX draws refused");
        CHECK(vk_mesh_fb_plan(in, RUN_MAX, MESH_SITES, r, 2 * RUN_MAX - 1, g, RUN_MAX, &s) == -1, "regions past the array not refused");
        CHECK(vk_mesh_fb_plan(in, -1, MESH_SITES, r, 2, g, 1, &s) == -1, "n < 0 not refused");
        CHECK(vk_mesh_fb_plan(in, 0, MESH_SITES, r, 0, g, 0, &s) == 0 && s.regions == 0, "n = 0");
        in[3].site = MESH_SITES;
        CHECK(vk_mesh_fb_plan(in, 10, MESH_SITES, r, 20, g, 10, &s) == -1, "a site past the table not refused");
        in[3].site = 3; in[1].src = buf_id(1); in[2].src = buf_id(2);
        CHECK(vk_mesh_fb_plan(in, 10, MESH_SITES, r, 20, g, 2, &s) == -1, "groups past the array not refused");
        CHECK(vk_mesh_fb_plan(in, 10, MESH_SITES, r, 20, g, 3, &s) == 3, "three groups in an array of three");
    } item_end("T14.6", "the queue limit: 97 draws (head + MESH_Q) of unique sites fill the 2 * (MESH_Q + 1) regions; 130 draws in runs of 97 + 33 give today's feedback; refusals past VK_MESH_FB_MAX, the table, the arrays");

    item_begin(); {   /* T14.7 */
        totals all = {0}; int frames = 0;
        for (int round = 0; round < rounds; round++) {
            reset();
            int n = 1 + (int)rnd_below(300), ahead = rnd_below(4) != 0, unique = rnd_below(5) == 0;
            uint32_t nsites = 1 + rnd_below(20), nbuf = 1 + rnd_below(NBUF);
            int buf = 0;
            for (int i = 0; i < n; i++) {
                if (rnd_below(16) == 0) buf = (int)rnd_below(nbuf);   /* a new arena chunk, or back to another */
                uint32_t site = unique ? (uint32_t)(i * 13 + round) % MESH_SITES : (uint32_t)(rnd_below(nsites) * 41 + round) % MESH_SITES;
                d[i] = (draw_t){site, rnd_below(20) != 0, rnd_below(20) != 0, buf, (uint32_t)rnd(), (uint32_t)rnd()};
            }
            /* runs: random lengths up to head + MESH_Q (a run also ends at a dispatch, a copy ...), or one draw each */
            for (int at = 0; at < n; ) {
                int len = ahead ? 1 + (int)rnd_below(RUN_MAX) : 1; if (len > n - at) len = n - at;
                run_batched(d + at, len, &all); at += len;
            }
            CHECK(fb_same(), "round %d: the feedback differs from today's", round);
            frames++;
        }
        printf("  T14.7: %d frames, %d runs, %d copies, %d regions, %d draws due, %d deduped, %d refused\n", frames, all.runs, all.groups, all.regions, all.due, all.deduped, all.refused);
        CHECK(all.refused == 0, "%d runs refused", all.refused);
    } item_end("T14.7", "random sweep (runs of 1-97 draws or one each, 1-20 shared sites or unique, draws without a copy, 1-3 buffers): counts, disjoint destinations, groups, today's feedback");

    item_begin(); {   /* T14.8 */
        reset(); race_draws(d, 68, 0);
        vk_mesh_fb_in in[68]; vk_mesh_fb_region all[136]; int nr = 0;
        for (int i = 0; i < 68; i++) in[i] = place(&d[i]);
        for (int i = 67; i >= 0; i--) {   /* each draw planned alone: no dedupe across draws, newest first */
            vk_mesh_fb_region r[2]; vk_mesh_fb_group g[1]; vk_mesh_fb_sum s;
            CHECK(vk_mesh_fb_plan(&in[i], 1, MESH_SITES, r, 2, g, 1, &s) == 1, "draw %d alone", i);
            all[nr++] = r[0]; all[nr++] = r[1];
        }
        CHECK(nr == 136 && dst_overlap(all, nr), "136 regions, destinations overlapping");
        apply_copy(buf_id(0), all, nr, 0, fb_batch);
        apply_today(d, 68);
        int wrong = 0; for (uint32_t s = 0; s < MESH_SITES; s++) wrong += fb_today[2 * s] != fb_batch[2 * s] || fb_today[2 * s + 1] != fb_batch[2 * s + 1];
        printf("  T14.8: without the dedupe, %d sites of 12 keep an older draw's words\n", wrong);
        CHECK(wrong == 12, "%d sites wrong (12 expected)", wrong);
    } item_end("T14.8", "negative control: without the dedupe the 136 regions overlap and, applied in list order, 12 sites keep an older draw's words");

    item_begin(); {   /* T14.9 */
        CHECK(!vk_mesh_fb_switch(NULL) && !vk_mesh_fb_switch("") && !vk_mesh_fb_switch("0") && !vk_mesh_fb_switch("2") && !vk_mesh_fb_switch("on"), "off values");
        CHECK(vk_mesh_fb_switch("1") && vk_mesh_fb_switch("1 "), "on values");
    } item_end("T14.9", "TOTK_OHOS_MESH_FB_BATCH: '1' on; unset, empty, '0', '2', 'on' off");

    return finish();
}
