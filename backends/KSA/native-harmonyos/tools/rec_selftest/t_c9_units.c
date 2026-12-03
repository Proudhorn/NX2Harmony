/* P6 C9 unit tests (docs/design/P6-C9-bind-worker.md 6.1 "new unit tests" and "walker decision table"): the pure headers of
   the bind-worker split, built with the overlay's own files (run.py stages them):
     snaps   vk_record_snaps.h: vk_record_snaps_find against a linear reference, 10^6 random queries over random tables
             (empty, one entry, adjacent entries, boundaries), and the injected neighbour never equals the right answer;
     clean   vk_ub_clean.h: random marks, clears and journal replays (ubc_sync, rebuilds on full-range entries and on
             overwritten history) against the exact set of ranges that must count as dirty: "clean" never overlaps one;
             the false-dirty rate is printed;
     rules   vk_c9_rules.h: the gate's truth table, each condition of vk_c9_uniform_defer flipping its answer, the sampler
             encoding, and vk_c9_uniform_resolve against an independent model of vk_draw.c's walker over random worlds.
   PASS / FAIL lines; exit 0 when all passed. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "vk_record_snaps.h"
#include "vk_ub_clean.h"
#include "vk_c9_rules.h"

static uint64_t g_rng = 0x2545f4914f6cdd1dull;
static uint64_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return g_rng; }
static uint64_t rn(uint64_t n) { return n ? rnd() % n : 0; }
static int failed;
static void report(int ok, const char *name, const char *text) { printf("%s %s: %s\n", ok ? "PASS" : "FAIL", name, text); if (!ok) failed++; }

/* ---------- snaps ---------- */
static vk_record_snaps *table(uint32_t n, int adjacent) {
    vk_record_snaps *s = vk_record_snaps_alloc(n); uint64_t at = 0x1000 + rn(4096);
    for (uint32_t i = 0; i < n; i++) {
        uint64_t len = 1 + rn(adjacent ? 64 : 8192);
        s->e[i] = (vk_record_snaps_ent){at, at + len, (VkBuffer)(uintptr_t)(0x100 + i), rn(1 << 20)};
        at += len + (adjacent && rn(2) ? 0 : rn(512));
    }
    return s;
}
static int linear(const vk_record_snaps *s, uint64_t a, uint64_t n, VkDescriptorBufferInfo *out) {
    for (uint32_t i = 0; i < s->n; i++) if (s->e[i].hi > a) {   /* the first ending above a, and only it */
        if (s->e[i].lo <= a && a + n <= s->e[i].hi) { *out = (VkDescriptorBufferInfo){s->e[i].buf, s->e[i].off + a - s->e[i].lo, n}; return 1; }
        return 0;
    }
    return 0;
}
static void t_snaps(void) {
    uint64_t queries = 0, hits = 0, bad = 0, inj = 0, injbad = 0;
    for (int t = 0; t < 2000; t++) {
        uint32_t n = t < 3 ? (uint32_t)t : (uint32_t)rn(300); vk_record_snaps *s = table(n, t & 1);
        uint64_t top = n ? s->e[n - 1].hi + 64 : 0x2000;
        for (int q = 0; q < 500; q++, queries++) {
            uint64_t a; uint32_t r = (uint32_t)rn(4);
            if (n && r == 0) a = s->e[rn(n)].lo; else if (n && r == 1) a = s->e[rn(n)].hi - 1; else if (n && r == 2) a = s->e[rn(n)].hi; else a = rn(top + 1);
            uint64_t len = rn(3) ? 1 + rn(256) : 1 + rn(16384);
            VkDescriptorBufferInfo x = {0}, y = {0};
            int fx = vk_record_snaps_find(s, a, len, &x), fy = linear(s, a, len, &y);
            hits += fy;
            if (fx != fy || (fx && (x.buffer != y.buffer || x.offset != y.offset || x.range != y.range))) bad++;
            VkDescriptorBufferInfo z;
            if (vk_record_snaps_find_adjacent(s, a, len, &z)) { inj++; if (z.buffer == y.buffer && z.offset == y.offset) injbad++; }
        }
        free(s);
    }
    VkDescriptorBufferInfo o;
    int null_ok = !vk_record_snaps_find(NULL, 0x1000, 16, &o);
    char text[256]; snprintf(text, sizeof text, "%llu queries (%llu hits) equal to the linear reference, %llu differ; injected neighbours %llu, %llu equal to the right copy; NULL table finds nothing: %s",
                             (unsigned long long)queries, (unsigned long long)hits, (unsigned long long)bad, (unsigned long long)inj, (unsigned long long)injbad, null_ok ? "yes" : "no");
    report(!bad && !injbad && null_ok && hits > queries / 20 && inj > 0, "snapshot index lookup", text);
}

/* ---------- clean ---------- */
typedef struct { uint64_t lo, hi; } rg;
enum { JL = 256 };
static struct { uint64_t revision, lo, hi; } J[JL]; static uint64_t J_now = 1;
static int journal(void *ctx, uint64_t r, uint64_t *lo, uint64_t *hi) { (void)ctx; if (J[r % JL].revision != r) return 0; *lo = J[r % JL].lo; *hi = J[r % JL].hi; return 1; }
static void jput(uint64_t lo, uint64_t hi) { J_now++; J[J_now % JL].revision = J_now; J[J_now % JL].lo = lo; J[J_now % JL].hi = hi; }
static rg live[4096]; static int nlive;
static void t_clean(void) {
    vk_ub_clean_map m; memset(&m, 0, sizeof m);
    uint64_t checks = 0, bad = 0, clean = 0, false_dirty = 0, rebuilds = 0, steps = 0, overlapping = 0;
    for (int round = 0; round < 400; round++) {
        int events = 1 + (int)rn(round % 7 == 0 ? 400 : 40);
        for (int k = 0; k < events; k++, steps++) {
            uint32_t r = (uint32_t)rn(100);
            if (r < 70 && nlive < 4000) {   /* a log insertion or a snapshot death (some of them long merged ones): enters the journal with its range */
                uint64_t lo = 0x10000000ull + rn(1 << 26), n = rn(50) ? 16 + rn(4096) : 1 + rn(1 << 20);
                live[nlive++] = (rg){lo, lo + n}; jput(lo, lo + n);
            } else if (r < 85 && nlive) {   /* prune / seal: entries leave, [0, 0) */
                int keep = 0; for (int i = 0; i < nlive; i++) if (rn(4)) live[keep++] = live[i];
                nlive = keep; jput(0, 0);
            } else if (r < 92) {   /* forget: an entry shrinks, its range enters the journal */
                if (nlive) { rg *e = &live[rn(nlive)]; uint64_t cut = e->lo + (e->hi - e->lo) / 2; jput(cut, e->hi); e->hi = cut > e->lo ? cut : e->lo + 1; }
            } else {   /* snap_reset / ub_publish: a new base, [0, UINT64_MAX) */
                int keep = 0; for (int i = 0; i < nlive; i++) if (rn(2)) live[keep++] = live[i];
                nlive = keep; jput(0, UINT64_MAX);
            }
        }
        if (ubc_sync(&m, J_now, JL, journal, NULL)) {   /* what vk_c9_nv.inc c9_ubc_rebuild does */
            ubc_clear(&m); for (int i = 0; i < nlive; i++) ubc_mark(&m, live[i].lo, live[i].hi - live[i].lo);
            m.synced = J_now; rebuilds++;
        }
        for (int q = 0; q < 2000; q++, checks++) {
            uint64_t a = 0x10000000ull + rn(1 << 26), n = 16 + rn(rn(8) ? 4096 : 65536);
            if (q < 200 && nlive) { const rg *e = &live[rn(nlive)]; a = e->lo + rn(e->hi - e->lo + 64) - rn(64); }
            int truly = 0; for (int i = 0; i < nlive && !truly; i++) truly = a < live[i].hi && live[i].lo < a + n;
            int c = ubc_clean(&m, a, n);
            clean += c; overlapping += truly; if (c && truly) bad++; if (!c && !truly) false_dirty++;
        }
    }
    char text[384]; snprintf(text, sizeof text, "%llu journal events, %llu rebuilds, %llu queries: clean %llu, clean but overlapping %llu, called dirty though nothing overlaps %.1f%% of those (long ranges kept %llu, went wide %llu)",
                             (unsigned long long)steps, (unsigned long long)rebuilds, (unsigned long long)checks, (unsigned long long)clean,
                             (unsigned long long)bad, checks > overlapping ? 100.0 * false_dirty / (double)(checks - overlapping) : 0.0,
                             (unsigned long long)m.bigs, (unsigned long long)m.wides);
    report(!bad && clean > checks / 10 && rebuilds > 3 && m.bigs > 0, "clean map invariant (clean => no logged update or dead snapshot overlaps)", text);
    /* long ranges are kept exactly (review of C9: one dead merged snapshot of 256 KiB or more no longer makes the map wide) */
    vk_ub_clean_map b; memset(&b, 0, sizeof b); int wrong = 0;
    const uint64_t A = 0x20000000ull;
    ubc_mark(&b, A, 1 << 20);   /* 256 pages */
    wrong += b.wide || b.nbig != 1;
    wrong += ubc_clean(&b, A + (1 << 20), 4096) != 1 || ubc_clean(&b, A - 4096, 4096) != 1;   /* right next to it: clean */
    wrong += ubc_clean(&b, A + (512 << 10), 256) != 0 || ubc_clean(&b, A + (1 << 20) - 16, 64) != 0 || ubc_clean(&b, A - 16, 32) != 0;
    ubc_mark(&b, A + 4096, 1 << 19);   /* inside the first: nothing new */
    wrong += b.nbig != 1;
    for (int i = 1; i < UBC_BIG; i++) ubc_mark(&b, A + (uint64_t)i * (4u << 20), 1 << 20);
    wrong += b.wide || b.nbig != UBC_BIG || ubc_clean(&b, A + (2u << 20), 4096) != 1;
    ubc_mark(&b, A + (uint64_t)UBC_BIG * (4u << 20), 1 << 20);   /* one more than the list holds: wide */
    wrong += !b.wide || ubc_clean(&b, A + (2u << 20), 4096) != 0;
    ubc_clear(&b); wrong += b.wide || b.nbig || ubc_clean(&b, A, 4096) != 1;
    snprintf(text, sizeof text, "a 1 MiB range kept exactly (its neighbours clean, inside dirty), one inside it adds nothing, %d fill the list, one more goes wide, a clear empties it: %d wrong", UBC_BIG, wrong);
    report(!wrong, "clean map long ranges", text);
}

/* ---------- rules ---------- */
static int clean_yes(uint64_t a, uint64_t n) { return 1; }
static int clean_no(uint64_t a, uint64_t n) { return 0; }
static int frozen_yes(uint64_t a) { return 1; }
static int frozen_no(uint64_t a) { return 0; }
typedef struct { uint64_t lo, hi; VkBuffer buf; uint64_t off; } pool;
static pool frozen_p[8], live_p[8]; static int nfrozen, nlivep;
static int lk(const pool *p, int n, uint64_t a, VkBuffer *b, uint64_t *o, uint64_t *avail) {
    for (int i = 0; i < n; i++) if (p[i].lo <= a && a < p[i].hi) { *b = p[i].buf; *o = p[i].off + a - p[i].lo; *avail = p[i].hi - a; return 1; }
    return 0;
}
static int frozen_fn(void *ctx, uint64_t a, VkBuffer *b, uint64_t *o, uint64_t *avail) { return lk(frozen_p, nfrozen, a, b, o, avail); }
static void t_rules(void) {
    int bad = 0; char text[256];
    /* the gate: every keep-on-walker reason alone closes it; snapshots only matter for uniforms */
    for (unsigned mask = 0; mask < 256; mask++) {
        int latched = mask & 1, open = !(mask & 2), stats = mask >> 2 & 1, lag = mask >> 3 & 1, protect = mask >> 4 & 1, fg = mask >> 5 & 1, inflight = mask >> 6 & 1, snaps = !(mask & 128);
        unsigned g = vk_c9_gate(VK_C9_KINDS, latched, open, stats, lag, protect, fg, inflight, snaps);
        unsigned want = (latched || !open || stats || lag || protect || fg || inflight) ? 0 : snaps ? (VK_C9_UBO | VK_C9_SAMP) : VK_C9_SAMP;
        bad += g != want;
    }
    bad += vk_c9_gate(VK_C9_SAMP, 0, 1, 0, 0, 0, 0, 0, 1) != VK_C9_SAMP;
    bad += vk_c9_gate(VK_C9_REUSE, 0, 1, 0, 0, 0, 0, 0, 1) != 0;
    /* the uniform decision: each condition flips it */
    unsigned keep = 99;
    bad += !vk_c9_uniform_defer(0x10000100, 64, 256, 65536, 1, clean_yes, frozen_yes, &keep);
    bad += vk_c9_uniform_defer(0x10000110, 64, 256, 65536, 1, clean_yes, frozen_yes, &keep) || keep != C9_KEEP_UNALIGNED;
    bad += vk_c9_uniform_defer(0x10000100, 64, 256, 65536, 0, clean_yes, frozen_yes, &keep) || keep != C9_KEEP_BIAS;
    bad += vk_c9_uniform_defer(0x10000100, 64, 256, 65536, 1, clean_no, frozen_yes, &keep) || keep != C9_KEEP_DIRTY;
    bad += vk_c9_uniform_defer(0x10000100, 64, 256, 65536, 1, clean_yes, frozen_no, &keep) || keep != C9_KEEP_FROZEN;
    bad += vk_c9_uniform_range(0, 65536) != 0x10000 || vk_c9_uniform_range(0, 16384) != 16384 || vk_c9_uniform_range(100, 65536) != 100 ||
           vk_c9_uniform_range(1 << 20, 65536) != 65536;
    /* sampler encoding */
    for (int sid = -3; sid < 70000; sid += 7) {
        uint64_t raw = vk_c9_sampler_raw(sid);
        bad += !vk_c9_is_sampler_raw(raw) || vk_c9_sampler_sid(raw) != sid;
    }
    bad += vk_c9_is_sampler_raw(0) || vk_c9_is_sampler_raw(0x10000000ull);
    snprintf(text, sizeof text, "gate truth table (256 cases), uniform decision (each condition), sampler encoding: %d wrong", bad);
    report(!bad, "walker decision table", text);
    /* the worker's resolution against an independent model of vk_draw.c's walker (live lookup; frozen spans a subset: the
       walker defers only what the frozen spans resolve, review of C9) */
    uint64_t cases = 0, wrong = 0, kept_frozen = 0, paths[C9_U_N] = {0};
    for (int w = 0; w < 4000; w++) {
        nlivep = 1 + (int)rn(6); nfrozen = 0;
        for (int i = 0; i < nlivep; i++) {
            uint64_t lo = 0x10000000ull + (uint64_t)i * 0x1000000;
            live_p[i] = (pool){lo, lo + 0x1000 + rn(0x100000), (VkBuffer)(uintptr_t)(0x900 + i), rn(64) * 256 + (rn(8) ? 0 : 16)};
            if (rn(3)) frozen_p[nfrozen++] = live_p[i];   /* lazily backed ones: live only */
        }
        uint32_t n = (uint32_t)rn(20); vk_record_snaps *s = vk_record_snaps_alloc(n); uint64_t at = 0x10000000ull + rn(4096);
        for (uint32_t i = 0; i < n; i++) {
            uint64_t len = 256 + rn(8192); s->e[i] = (vk_record_snaps_ent){at, at + len, (VkBuffer)(uintptr_t)(0xa00 + i), rn(512) * 256 + (at & 255)};
            at += len + rn(3) * 256 + (rn(4) ? 0x80000 : 0);
        }
        for (int q = 0; q < 50; q++, cases++) {
            uint64_t a = rn(2) && n ? s->e[rn(n)].lo + rn(64) * 16 : live_p[rn(nlivep)].lo + rn(0x100000);
            a &= ~255ull; uint64_t size = rn(4) ? 16 * (1 + rn(512)) : 0;
            /* the walker: vk_ub_snapshot_descriptor(a, R), else ubo_desc over the live lookup */
            uint64_t R = vk_c9_uniform_range(size, 65536); VkDescriptorBufferInfo want = {0}; int have = 0;
            if (vk_record_snaps_find(s, a, R, &want)) have = 1;
            else {
                VkBuffer b; uint64_t o, avail;
                if (lk(live_p, nlivep, a, &b, &o, &avail)) {
                    uint64_t m = R < avail ? R : avail;
                    if (m < R && vk_record_snaps_find(s, a, m, &want)) have = 1;
                    else if (o % 256) have = -1;   /* unaligned: the walker copies (no worker answer) */
                    else { uint64_t z = !size || size > 65536 ? 65536 : size; want = (VkDescriptorBufferInfo){b, o, z < avail ? z : avail}; have = 1; }
                }
            }
            /* the walker's checks before deferring: the frozen spans resolve a, and keep the alignment there */
            VkBuffer fb; uint64_t fo, fa;
            if (!lk(frozen_p, nfrozen, a, &fb, &fo, &fa)) { cases--; kept_frozen++; continue; }
            if (fo % 256) { cases--; continue; }
            VkDescriptorBufferInfo got = {0};
            unsigned path = vk_c9_uniform_resolve(s, a, size, 65536, vk_record_snaps_find, frozen_fn, NULL, &got);
            paths[path]++;
            int got_have = path == C9_U_ZERO ? 0 : 1;
            if (got_have != have || (have == 1 && (got.buffer != want.buffer || got.offset != want.offset || got.range != want.range))) wrong++;
        }
        free(s);
    }
    snprintf(text, sizeof text, "%llu cases, %llu differ from the walker model; paths snapshot %llu pool %llu pool-snapshot %llu zero %llu; kept on the walker (not in the frozen spans) %llu",
             (unsigned long long)cases, (unsigned long long)wrong, (unsigned long long)paths[C9_U_SNAPSHOT], (unsigned long long)paths[C9_U_POOL],
             (unsigned long long)paths[C9_U_POOL_SNAPSHOT], (unsigned long long)paths[C9_U_ZERO], (unsigned long long)kept_frozen);
    int all = paths[C9_U_SNAPSHOT] && paths[C9_U_POOL] && paths[C9_U_POOL_SNAPSHOT] && !paths[C9_U_ZERO] && kept_frozen;
    report(!wrong && all, "worker uniform rule against the walker model", text);
}

int main(void) {
    t_snaps(); t_clean(); t_rules();
    printf("t_c9_units: %d failed\n", failed);
    return failed != 0;
}
