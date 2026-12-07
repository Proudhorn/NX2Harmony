/* T20: TOTK_OHOS_PSO_STATS, Samurai Warriors 5's copy of Mario Kart World's TOTK_OHOS_MKW_PSO_STATS (adfb0b0; this file is
   MKW's test as it was; overlay android/gfx/vk_pso_stats.h; MKW's 2026-12-01 analysis, visual track B2 and its
   review, B1 "measure coverage first"). Built with SW5's game flags here (run.py T20). The pure parts vk_draw.c's [pso-stats] line is made of.
   Items:
   T20.1 the classes of hand-made keys: each class, the order when several apply (mesh-vs, tf, snorm-twin, dc-twin,
         early-flip, stencil, pruned-vs, other, plain), and "other" for every way a key falls outside the upstream record
         (vk_pso_keys.h pso_name / pso_valid, vk_shader.c vk_shader_seed): 63 / 65 / 76 / 78 characters, upper-case or
         non-hex digits, the suffix dash elsewhere, a vertex word, fragment word bits above 15 the twins do not use.
   T20.2 random sweep against a reference written another way (strspn / sscanf over the record's rules): the same class
         for 200000 random keys (names of 0-79 characters near the two valid lengths, random word bits, stencil masks, tf,
         pruned). Negative control: a reference that forgets the 77-character form disagrees (the sweep reaches it).
   T20.3 the creation-time buckets at and next to every edge (1, 2, 4, 8, 16, 32 ms).
   T20.4 the outcome of a create from (probe, result, chained, feedback flags), every combination.
   T20.5 the verdict on the hit bit (the review of B2, fix 1: valid but never a hit is inconclusive) for each case.
   T20.6 the line: a window with every field at its largest fits in vk_draw.c's 4096 bytes; it starts with the tag, holds
         every class and outcome in order; cut short into small buffers it stays NUL-terminated, and size 0 writes nothing.
   T20.7 pso_dist_add: counts, sums, the maximum and the buckets of a random series against a direct computation. */
#include "selftest.h"
#include "vk_pso_stats.h"
#include <ctype.h>

static char g_key[2][96];
static const char *hex64(int which, uint64_t seed) {   /* a valid 64-digit lower-case name */
    static const char d[] = "0123456789abcdef";
    uint64_t s = seed * 0x9E3779B97F4A7C15ull + 1;
    for (int i = 0; i < 64; i++) { s ^= s >> 12; s ^= s << 25; s ^= s >> 27; g_key[which][i] = d[(s * 0x2545F4914F6CDD1Dull) >> 60]; }
    g_key[which][64] = 0;
    return g_key[which];
}
static const char *hex77(int which, uint64_t seed) { hex64(which, seed); g_key[which][64] = '-'; memcpy(g_key[which] + 65, hex64(!which, seed + 7), 12);
    memcpy(g_key[which] + 65, "0123456789ab", 12); g_key[which][77] = 0; return g_key[which]; }

static pso_class_in plain_in(void) {
    static char vs[96], fs[96];
    snprintf(vs, sizeof vs, "%s", hex64(0, 1)); snprintf(fs, sizeof fs, "%s", hex77(1, 2));
    pso_class_in in = {vs, fs, 0, 0, 0, 0, 0, 0};
    return in;
}

static void t1(void) {
    item_begin();
    pso_class_in in = plain_in();
    CHECK(pso_class_of(&in) == PSO_CLASS_PLAIN, "64 / 77-character names, words 0: plain");
    for (uint32_t w = 0; w <= 15; w++) { in.fs_word = w; CHECK(pso_class_of(&in) == PSO_CLASS_PLAIN, "fragment word %u (early tests, alpha 1-7) is recorded: plain", w); }
    in = plain_in(); in.fs_key = NULL; CHECK(pso_class_of(&in) == PSO_CLASS_PLAIN, "no fragment shader: plain");
    in.fs_key = ""; CHECK(pso_class_of(&in) == PSO_CLASS_PLAIN, "empty fragment name (optional): plain");
    in = plain_in(); in.vs_key = ""; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "empty vertex name: other");
    /* each class alone */
    char mesh[96]; snprintf(mesh, sizeof mesh, "%.64s-meshvs", hex64(0, 3));
    in = plain_in(); in.vs_key = mesh; CHECK(strlen(mesh) == 71 && pso_class_of(&in) == PSO_CLASS_MESH_VS, "<key>-meshvs: mesh-vs");
    in = plain_in(); in.vs_tf = 1; CHECK(pso_class_of(&in) == PSO_CLASS_TF, "tf");
    in = plain_in(); in.fs_word = 0x1u << 16; CHECK(pso_class_of(&in) == PSO_CLASS_SNORM, "snorm8 location 0: snorm-twin");
    in = plain_in(); in.fs_word = 0x80u << 16 | 1; CHECK(pso_class_of(&in) == PSO_CLASS_SNORM, "snorm8 location 7: snorm-twin");
    for (uint32_t m = 1; m <= 3; m++) { in = plain_in(); in.fs_word = m << 5; CHECK(pso_class_of(&in) == PSO_CLASS_DC, "draw-cost mode %u: dc-twin", m); }
    in = plain_in(); in.fs_word = 16 | 1; CHECK(pso_class_of(&in) == PSO_CLASS_EARLY_FLIP, "bit 4: early-flip");
    in = plain_in(); in.fs_stencil = 1ull << 63; CHECK(pso_class_of(&in) == PSO_CLASS_STENCIL, "fragment stencil view: stencil");
    in = plain_in(); in.vs_stencil = 4; CHECK(pso_class_of(&in) == PSO_CLASS_STENCIL, "vertex stencil view: stencil");
    in = plain_in(); in.vs_pruned = 1; CHECK(pso_class_of(&in) == PSO_CLASS_PRUNED, "pruned vertex shader: pruned-vs");
    /* the order when several apply */
    in = plain_in(); in.vs_key = mesh; in.vs_tf = 1; in.fs_word = 0x1u << 16 | 16 | 2 << 5; in.fs_stencil = 1; in.vs_pruned = 1;
    CHECK(pso_class_of(&in) == PSO_CLASS_MESH_VS, "everything at once: mesh-vs first");
    in.vs_key = plain_in().vs_key; CHECK(pso_class_of(&in) == PSO_CLASS_TF, "then tf");
    in.vs_tf = 0; CHECK(pso_class_of(&in) == PSO_CLASS_SNORM, "then snorm-twin");
    in.fs_word &= ~(0xffu << 16); CHECK(pso_class_of(&in) == PSO_CLASS_DC, "then dc-twin");
    in.fs_word &= ~(3u << 5); CHECK(pso_class_of(&in) == PSO_CLASS_EARLY_FLIP, "then early-flip");
    in.fs_word &= ~16u; CHECK(pso_class_of(&in) == PSO_CLASS_STENCIL, "then stencil");
    in.fs_stencil = 0; CHECK(pso_class_of(&in) == PSO_CLASS_PRUNED, "then pruned-vs");
    in.vs_pruned = 0; CHECK(pso_class_of(&in) == PSO_CLASS_PLAIN, "then plain");
    /* every way out of the record: other */
    char bad[96];
    static const int lens[] = {1, 63, 65, 76, 78, 79};
    for (unsigned i = 0; i < sizeof lens / sizeof *lens; i++) {
        memset(bad, 'a', sizeof bad); bad[lens[i]] = 0; if (lens[i] > 64) bad[64] = '-';
        in = plain_in(); in.vs_key = bad; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "vertex name of %d characters: other", lens[i]);
        in = plain_in(); in.fs_key = bad; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "fragment name of %d characters: other", lens[i]);
    }
    snprintf(bad, sizeof bad, "%s", hex64(0, 5)); bad[10] = 'A';
    in = plain_in(); in.vs_key = bad; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "upper-case digit: other");
    bad[10] = 'g'; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "non-hex digit: other");
    snprintf(bad, sizeof bad, "%s", hex77(0, 6)); bad[64] = '0'; bad[40] = '-';
    in = plain_in(); in.fs_key = bad; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "77 characters, dash not at 64: other");
    snprintf(bad, sizeof bad, "%s", hex77(0, 6)); bad[70] = '-';
    in = plain_in(); in.fs_key = bad; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "a second dash in the suffix: other");
    in = plain_in(); in.vs_word = 1; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "a vertex word: other");
    for (uint32_t b = 7; b < 16; b++) { in = plain_in(); in.fs_word = 1u << b; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "fragment word bit %u: other", b); }
    for (uint32_t b = 24; b < 32; b++) { in = plain_in(); in.fs_word = 1u << b; CHECK(pso_class_of(&in) == PSO_CLASS_OTHER, "fragment word bit %u: other", b); }
    for (int c = 0; c < PSO_CLASSES; c++) CHECK(strcmp(pso_class_name(c), "?") != 0, "class %d has a name", c);
    CHECK(!strcmp(pso_class_name(PSO_CLASSES), "?"), "no name past the classes");
    item_end("T20.1", "classes of hand-made keys: each class, their order, every way out of the upstream key record is 'other'");
}

/* the reference: the record's rules written another way */
static int ref_name(const char *p, int optional, int forget77) {
    size_t n = p ? strlen(p) : 0;
    if (!n) return optional;
    if (n == 64) return strspn(p, "0123456789abcdef") == 64;
    if (n == 77 && !forget77) return strspn(p, "0123456789abcdef") == 64 && p[64] == '-' && strspn(p + 65, "0123456789abcdef") == 12;
    return 0;
}
static int ref_class(const pso_class_in *in, int forget77) {
    const char *v = in->vs_key ? in->vs_key : "";
    char tail[8] = ""; size_t n = strlen(v);
    if (n >= 7) sscanf(v + n - 7, "%7s", tail);
    if (!strcmp(tail, "-meshvs")) return PSO_CLASS_MESH_VS;
    if (in->vs_tf) return PSO_CLASS_TF;
    if (in->fs_word & 0x00ff0000u) return PSO_CLASS_SNORM;
    if (in->fs_word & 0x60u) return PSO_CLASS_DC;
    if (in->fs_word & 0x10u) return PSO_CLASS_EARLY_FLIP;
    if (in->vs_stencil | in->fs_stencil) return PSO_CLASS_STENCIL;
    if (in->vs_pruned) return PSO_CLASS_PRUNED;
    int recorded = in->vs_word == 0 && (in->fs_word & ~0xfu) == 0 && ref_name(in->vs_key, 0, forget77) && ref_name(in->fs_key, 1, forget77);
    return recorded ? PSO_CLASS_PLAIN : PSO_CLASS_OTHER;
}
static void rand_name(char *b, int valid_bias) {
    static const char good[] = "0123456789abcdef", any[] = "0123456789abcdefABCDEFg-xz";
    static const int lens[] = {0, 1, 63, 64, 64, 64, 65, 71, 76, 77, 77, 77, 78, 79};
    int n = lens[rnd_below(sizeof lens / sizeof *lens)];
    int mesh = n == 71 && rnd_below(2);
    for (int i = 0; i < n; i++) b[i] = rnd_below(100) < valid_bias ? good[rnd_below(16)] : any[rnd_below(sizeof any - 1)];
    if (n == 77 && rnd_below(10)) b[64] = '-';
    if (mesh) memcpy(b + 64, "-meshvs", 7);
    b[n] = 0;
}
static void t2(void) {
    item_begin();
    uint64_t counts[PSO_CLASSES] = {0}, control = 0;
    char vs[96], fs[96];
    for (int i = 0; i < 200000; i++) {
        rand_name(vs, 97); rand_name(fs, 97);
        pso_class_in in = {vs, rnd_below(8) ? fs : NULL, rnd_below(16) ? 0 : (uint32_t)rnd(), 0, 0, 0, 0, 0};
        uint32_t r = (uint32_t)rnd();
        switch (rnd_below(6)) { case 0: in.fs_word = r & 0xf; break; case 1: in.fs_word = r; break; case 2: in.fs_word = r & 0x7f; break;
                                case 3: in.fs_word = r & 0xff000f; break; default: in.fs_word = r & 0x7; }
        if (!rnd_below(12)) in.vs_stencil = rnd();
        if (!rnd_below(12)) in.fs_stencil = rnd();
        in.vs_tf = !rnd_below(20); in.vs_pruned = !rnd_below(10);
        int c = pso_class_of(&in), e = ref_class(&in, 0);
        CHECK(c == e, "key %d: class %s, the reference %s (vs %s fs %s words %#x/%#x)", i, pso_class_name(c), pso_class_name(e), vs, in.fs_key ? in.fs_key : "-", in.vs_word, in.fs_word);
        if (c >= 0 && c < PSO_CLASSES) counts[c]++;
        control += ref_class(&in, 1) != c;
    }
    for (int c = 0; c < PSO_CLASSES; c++) CHECK(counts[c] > 100, "the sweep reached class %s %llu times", pso_class_name(c), (unsigned long long)counts[c]);
    CHECK(control > 100, "negative control: a reference without the 77-character form disagrees on %llu keys", (unsigned long long)control);
    printf("  T20.2 classes:"); for (int c = 0; c < PSO_CLASSES; c++) printf(" %s %llu", pso_class_name(c), (unsigned long long)counts[c]);
    printf("; negative control disagreements %llu\n", (unsigned long long)control);
    item_end("T20.2", "200000 random keys: the same class as a reference written another way; a broken reference disagrees (negative control)");
}

static void t3(void) {
    item_begin();
    CHECK(pso_time_bucket(0) == 0 && pso_time_bucket(999999) == 0, "<1 ms");
    const uint64_t ms = 1000000;
    for (unsigned b = 1; b < PSO_TIME_BUCKETS; b++) {
        uint64_t edge = ms << (b - 1);
        CHECK(pso_time_bucket(edge - 1) == b - 1, "%llu ns: bucket %u", (unsigned long long)(edge - 1), b - 1);
        CHECK(pso_time_bucket(edge) == b, "%llu ns: bucket %u", (unsigned long long)edge, b);
    }
    CHECK(pso_time_bucket(UINT64_MAX) == PSO_TIME_BUCKETS - 1 && pso_time_bucket(3000 * ms) == PSO_TIME_BUCKETS - 1, ">= 32 ms");
    item_end("T20.3", "creation-time buckets at every edge (<1, 1-2, 2-4, 4-8, 8-16, 16-32, >=32 ms)");
}

static void t4(void) {
    item_begin();
    for (int probe = 0; probe < 2; probe++) for (int res = 0; res < 3; res++) for (int ch = 0; ch < 2; ch++) for (uint32_t f = 0; f < 8; f++) {
        int ok = res == 0, cr = res == 1;   /* VK_SUCCESS, VK_PIPELINE_COMPILE_REQUIRED, another error */
        int o = pso_outcome(probe, ok, cr, ch, f), want;
        if (!ok) want = probe && cr ? PSO_D_PROBE_MISS : PSO_D_FAILED;
        else if (probe) want = PSO_D_PROBE_HIT;
        else if (!ch || !(f & 1)) want = PSO_D_BUILD_NOFB;
        else want = f & 2 ? PSO_D_BUILD_HIT : PSO_D_BUILD_NONHIT;
        CHECK(o == want, "probe %d result %d chained %d flags %#x: outcome %d, want %d", probe, res, ch, f, o, want);
    }
    CHECK(pso_outcome(0, 1, 0, 1, PSO_FB_HIT) == PSO_D_BUILD_NOFB, "a hit bit without the valid bit is no feedback");
    CHECK(pso_outcome(0, 1, 0, 0, PSO_FB_VALID | PSO_FB_HIT) == PSO_D_BUILD_NOFB, "flags of a struct not chained are ignored");
    item_end("T20.4", "outcome of every (probe, result, chained, flags) combination");
}

static void t5(void) {
    item_begin();
    pso_stats_window w; memset(&w, 0, sizeof w);
    CHECK(strstr(pso_stats_verdict(&w), "not offered") != NULL, "no feedback struct");
    w.feedback = 1;
    CHECK(!strcmp(pso_stats_verdict(&w), "no creates yet"), "nothing made");
    w.t_probe_miss = 4; CHECK(strstr(pso_stats_verdict(&w), "never valid") != NULL, "probe misses only: creates were tried");
    w.t_probe_miss = 0;
    w.t_probe_hit = 5; CHECK(strstr(pso_stats_verdict(&w), "never valid") != NULL, "creates without valid feedback");
    w.t_probe_valid = 5; CHECK(strstr(pso_stats_verdict(&w), "does not report hits") != NULL, "answered probes, valid, no hit bit");
    w.t_build_valid = 7; w.t_build_hit = 2;
    CHECK(strstr(pso_stats_verdict(&w), "hits on builds only") != NULL, "probes without the hit bit, builds with it");
    w.t_build_valid = 0; w.t_build_hit = 0;
    w.t_probe_valid = 0; w.t_build_valid = 7;
    CHECK(strstr(pso_stats_verdict(&w), "inconclusive") != NULL, "valid builds, never a hit bit: inconclusive, not misses");
    w.t_build_hit = 1; CHECK(strstr(pso_stats_verdict(&w), "reports cache hits") != NULL, "a build with the hit bit");
    w.t_build_hit = 0; w.t_probe_valid = 3; w.t_probe_hit_bit = 3; CHECK(strstr(pso_stats_verdict(&w), "reports cache hits") != NULL, "answered probes with the hit bit");
    item_end("T20.5", "the verdict on the hit bit: valid but never a hit is inconclusive; probes answered without it say the driver does not report hits");
}

static void fill_max(pso_stats_window *w) {
    memset(w, 0, sizeof *w);
    w->frame = w->frames = UINT64_MAX; w->feedback = 1;
    for (int o = 0; o < PSO_DISTS; o++) { pso_time_dist *d = &w->d[o]; d->n = d->ns = d->max_ns = d->driver_ns = UINT64_MAX;
        for (int b = 0; b < PSO_TIME_BUCKETS; b++) d->bucket[b] = UINT64_MAX; }
    w->probe_valid = w->probe_hit_bit = UINT64_MAX;
    for (int c = 0; c < PSO_CLASSES; c++) w->keys[c] = w->key_ns[c] = w->skips[c] = UINT64_MAX;
    w->t_probe_hit = w->t_probe_miss = w->t_probe_valid = w->t_probe_hit_bit = w->t_builds = w->t_build_valid = w->t_build_hit = UINT64_MAX;
    w->t_keys = w->t_plain = UINT64_MAX;
    w->cache_bytes = INT64_MAX; w->cache_frame = UINT64_MAX; w->cache_query_ms = 1e12;
}
static void t6(void) {
    item_begin();
    char line[4096];
    pso_stats_window w; fill_max(&w);
    size_t n = pso_stats_format(line, sizeof line, &w);
    CHECK(n < sizeof line && strlen(line) == n, "the largest window: %zu characters (vk_draw.c's buffer is 4096)", n);
    printf("  T20.6 the largest line: %zu characters\n", n);
    CHECK(!strncmp(line, "[pso-stats] frame ", 18), "the tag first");
    const char *p = line;
    static const char *const outs[] = {"probe hit", "probe miss", "build hit", "build valid non-hit", "build no feedback", "failed"};
    for (unsigned i = 0; i < 6; i++) { const char *q = strstr(p, outs[i]); CHECK(q != NULL, "outcome %s in order", outs[i]); if (q) p = q; }
    for (int c = 0; c < PSO_CLASSES; c++) { char want[32]; snprintf(want, sizeof want, " %s ", pso_class_name(c));
        const char *q = strstr(p, want); CHECK(q != NULL, "class %s in order", pso_class_name(c)); if (q) p = q; }
    CHECK(strstr(line, "since launch") && strstr(line, "pipeline cache data") && strstr(line, "the driver reports cache hits"), "totals, cache and verdict");
    /* a typical window: the numbers where they belong */
    memset(&w, 0, sizeof w);
    w.frame = 5400; w.frames = 300; w.feedback = 1;
    pso_dist_add(&w.d[PSO_D_PROBE_HIT], 1500000, 1400000); pso_dist_add(&w.d[PSO_D_PROBE_HIT], 3500000, 3300000);
    pso_dist_add(&w.d[PSO_D_PROBE_MISS], 200000, 0); pso_dist_add(&w.d[PSO_D_BUILD_NONHIT], 9800000, 9000000);
    w.probe_valid = 2; w.probe_hit_bit = 2; w.keys[PSO_CLASS_PLAIN] = 3; w.key_ns[PSO_CLASS_PLAIN] = 5200000; w.skips[PSO_CLASS_PLAIN] = 4;
    w.keys[PSO_CLASS_MESH_VS] = 1; w.t_keys = 4; w.t_plain = 3; w.t_probe_hit = 2; w.t_probe_valid = 2; w.t_probe_hit_bit = 2;
    w.cache_bytes = 2512 << 10; w.cache_frame = 5400; w.cache_query_ms = 0.25;
    n = pso_stats_format(line, sizeof line, &w);
    printf("  T20.6 a typical line: %s\n", line);
    CHECK(strstr(line, "frame 5400, last 300 frames: probes answered by the cache 2 (feedback valid 2, hit bit 2), compile required 1; builds 1 (feedback on: valid 1, hit bit 0)") != NULL, "header counts");
    CHECK(strstr(line, "probe hit 2 [0/1/1/0/0/0/0] sum 5.0 max 3.5 driver 4.7") != NULL, "probe-hit distribution");
    CHECK(strstr(line, "build valid non-hit 1 [0/0/0/0/1/0/0] sum 9.8 max 9.8 driver 9.0") != NULL, "non-hit distribution");
    CHECK(strstr(line, "build hit 0,") != NULL, "an empty distribution is its count alone");
    CHECK(strstr(line, " mesh-vs 1/0.0/0,") != NULL && strstr(line, " plain 3/5.2/4;") != NULL, "classes keys/ms/skips");
    CHECK(strstr(line, "new keys 4 (plain 3, 75%)") != NULL, "plain share");
    CHECK(strstr(line, "pipeline cache data 2512 KiB at frame 5400 (query 0.25 ms)") != NULL, "cache size");
    w.cache_query_ms = -1; pso_stats_format(line, sizeof line, &w);
    CHECK(strstr(line, "2512 KiB at frame 5400;") != NULL, "no query this time: no query time");
    w.cache_bytes = -1; pso_stats_format(line, sizeof line, &w);
    CHECK(strstr(line, "pipeline cache data: none") != NULL, "no cache");
    /* cut short */
    fill_max(&w);
    char small[97]; memset(small, 'x', sizeof small);
    for (size_t size = 1; size < sizeof small; size += 7) {
        memset(small, 'x', sizeof small);
        size_t m = pso_stats_format(small, size, &w);
        CHECK(m >= size && small[size - 1] == 0 && strlen(small) == size - 1, "size %zu: cut and NUL-terminated", size);
        CHECK(size == sizeof small || small[size] == 'x', "size %zu: nothing past the buffer", size);
    }
    small[0] = 'x'; CHECK(pso_stats_format(small, 0, &w) == 0 && small[0] == 'x', "size 0 writes nothing");
    item_end("T20.6", "the [pso-stats] line: the largest window fits 4096 bytes, fields in order, cut short safely");
}

static void t7(void) {
    item_begin();
    pso_time_dist d; memset(&d, 0, sizeof d);
    uint64_t n = 0, sum = 0, drv = 0, max = 0, b[PSO_TIME_BUCKETS] = {0};
    for (int i = 0; i < 10000; i++) {
        uint64_t ns = rnd() % 50000000ull, dn = rnd() % 1000;
        pso_dist_add(&d, ns, dn); n++; sum += ns; drv += dn; if (ns > max) max = ns;
        unsigned k = ns < 1000000 ? 0 : ns < 2000000 ? 1 : ns < 4000000 ? 2 : ns < 8000000 ? 3 : ns < 16000000 ? 4 : ns < 32000000 ? 5 : 6;
        b[k]++;
    }
    CHECK(d.n == n && d.ns == sum && d.driver_ns == drv && d.max_ns == max, "count, sums and maximum");
    for (int k = 0; k < PSO_TIME_BUCKETS; k++) CHECK(d.bucket[k] == b[k], "bucket %d: %llu, want %llu", k, (unsigned long long)d.bucket[k], (unsigned long long)b[k]);
    item_end("T20.7", "a distribution of 10000 random creation times: counts, sums, maximum and buckets");
}

int main(void) {
    t1(); t2(); t3(); t4(); t5(); t6(); t7();
    return finish();
}
