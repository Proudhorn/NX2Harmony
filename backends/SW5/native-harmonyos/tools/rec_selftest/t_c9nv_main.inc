/* P6 C9 host test of nvn_vk.c's side (review of C9, item 1; c9nv_gen.py puts this after the lifted code and vk_c9_nv.inc).
   A random walk of the events that change nvn_vk.c's uniform log and snapshot table, in the order the walker meets them:
   a game submission's snapshots (snap_reset + snapshot_ubos_inner's table: per pool merged, sorted, disjoint, some ending at
   their pool's end, some long), inline updates (ub_log, bursts past the journal's length), flushes (ub_flush_inner, all or a
   range), seals and the GPU finishing (ub_seal, g_done, ub_prune), forgets (ub_forget), lag publications (ub_publish),
   snapshot deaths (snap_drop, sometimes across several copies) and new submissions (the rename memo's key). Between them,
   draws: the snapshot index of the generation (vk_c9_nv.inc snaps_build, rebuilt only when the generation changes, as
   vk_record.c c9_snaps_capture does) and uniform bindings (address, size). For every binding:
     - the clean map (vk_c9_nv.inc ub_clean, through vk_record_c9_nv_ops) never calls a range clean that a live log entry or a
       dead snapshot overlaps (the exact scan of g_ub and g_snap);
     - where the walker would defer it (aligned, clean, in the frozen spans), the worker's rule (vk_c9_rules.h
       vk_c9_uniform_resolve over that index and the frozen spans) gives byte for byte what the walker's own path gives here:
       vk_ub_snapshot_descriptor, else ubo_desc's uniform branch (vk_resolve_for, vk_ub_rename on the shorter range, the
       pool's own bytes), as vk_draw.c binds it (c9nv_gen.py asserts those lines are still there).
   argv[1]: seed (default 1), argv[2]: steps (default 200000). One line per check, PASS / FAIL; exit 0 when all passed.
   T_C9NV_IGNORE_CLEAN=1 (the negative control run.py runs): ranges the clean map calls dirty are compared too, and must differ. */
#include "vk_c9_rules.h"
static uint64_t g_rng;
static uint64_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return g_rng; }
static uint64_t rn(uint64_t n) { return n ? rnd() % n : 0; }
static int failed;
static void report(int ok, const char *name, const char *text) { printf("%s %s: %s\n", ok ? "PASS" : "FAIL", name, text); if (!ok) failed++; }
static uint64_t base(void) { return (uint64_t)(uintptr_t)g_mem; }
enum { POOL_BYTES = 4 << 20, ALIGN = 256 };

/* snapshot_ubos_inner's table for a new game submission (its copies' contents do not matter here: only descriptors) */
static uint64_t g_arena;   /* the snapshot arena's next offset */
#define T_SNAPBUF(k) ((VkBuffer)(uintptr_t)(0x5a00 + (k)))
static void t_snapshots(void) {
    snap_reset();
    g_prune_floor = atomic_load(&g_done);   /* cap->done */
    struct { uint64_t lo, hi; } r[96]; int n = 0, want = 4 + (int)rn(60);
    for (int k = 0; k < want && n < 96; k++) {
        const t_pool *p = &g_pool[rn(T_POOLS)];
        uint64_t len = rn(20) ? 256 + rn(64) * 256 : (256u << 10) + rn(8) * (256u << 10);   /* some long merged ones */
        uint64_t lo = rn(5) ? p->lo + (rn(POOL_BYTES - 4096) & ~15ull) : p->hi - len;   /* some end at their pool's end */
        if (lo < p->lo) lo = p->lo;
        uint64_t hi = lo + len < p->hi ? lo + len : p->hi;
        r[n].lo = lo; r[n].hi = hi; n++;
    }
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && r[j - 1].lo > r[j].lo; j--) { __typeof__(r[0]) t = r[j]; r[j] = r[j - 1]; r[j - 1] = t; }
    int m = 0;   /* ucap_build merges overlapping or touching ranges of a pool */
    for (int i = 0; i < n; i++) {
        if (m && r[i].lo <= r[m - 1].hi) { if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi; }
        else r[m++] = r[i];
    }
    if (m > g_capsnap) { g_capsnap = m + 256; g_snap = VK_REALLOC(g_snap, (size_t)g_capsnap * sizeof *g_snap); }
    for (int i = 0; i < m; i++) {
        uint64_t lo = r[i].lo, hi = r[i].hi, shift = lo % ALIGN, at = (g_arena + ALIGN - 1) / ALIGN * ALIGN;
        g_arena = at + (hi - lo) + shift;
        if (g_arena > (64u << 20)) { g_arena = 0; at = 0; }
        g_snap[g_nsnap++] = (snap_t){lo, hi, T_SNAPBUF(i % 7), at + shift, g_mem + (lo - base()), 0, 0};   /* the copy keeps the address's offset in the alignment */
    }
}
static uint64_t pick_in_snapshot(void) {
    if (!g_nsnap) return 0;
    const snap_t *s = &g_snap[rn(g_nsnap)];
    uint64_t a = s->lo + rn(s->hi - s->lo); return a;
}
static uint64_t pick_in_pool(void) { const t_pool *p = &g_pool[rn(T_POOLS)]; return p->lo + rn(POOL_BYTES); }
static uint8_t g_data[1 << 20];
static uint64_t g_fence;

/* the walker's own resolution, vk_draw.c record_stage_impl + ubo_desc's uniform branch (no lag, extraction, protection):
   1 out, 0 all zeros, -1 an alignment copy (never for a deferred binding) */
static int walker_uniform(uint64_t address, uint64_t size, VkDescriptorBufferInfo *out) {
    uint64_t range = MINV(size ? size : 0x10000, V.props.limits.maxUniformBufferRange);
    if (!address) return 0;
    if (vk_ub_snapshot_descriptor(address, range, out)) return 1;
    VkBuffer b; uint64_t off, avail;
    if (!vk_resolve_for(address, 1, &b, &off, &avail, VK_LOOKUP_UBO)) return 0;
    uint64_t n = MINV(size ? size : 0x10000, MINV(avail, V.props.limits.maxUniformBufferRange));
    if (vk_ub_rename(address, n, out)) return 1;
    uint64_t lim = V.props.limits.maxUniformBufferRange;
    if (!size || size > lim) size = lim;
    if (off % V.props.limits.minUniformBufferOffsetAlignment) return -1;
    *out = (VkDescriptorBufferInfo){b, off, MINV(size, avail)};
    return 1;
}
static int frozen_lookup(void *ctx, uint64_t a, VkBuffer *b, uint64_t *o, uint64_t *avail) { (void)ctx; return t_pool_find(a, 1, b, o, avail); }
static int truly_dirty(uint64_t a, uint64_t n) {   /* what the clean map must catch, exactly */
    for (int i = 0; i < g_nub; i++) if (a < g_ub[i].hi && g_ub[i].lo < a + n) return 1;
    for (int i = 0; i < g_nsnap; i++) if (g_snap[i].dead && a < g_snap[i].hi && g_snap[i].lo < a + n) return 1;
    return 0;
}
static vk_record_snaps *g_idx;
static const vk_record_snaps *t_index(uint64_t *builds) {   /* vk_record.c c9_snaps_capture: one copy per snapshot generation */
    const vk_record_c9_nv *nv = vk_record_c9_nv_ops;
    if (!g_idx || g_idx->generation != nv->snaps_generation()) { free(g_idx); g_idx = nv->snaps_build(); (*builds)++; }
    return g_idx;
}
int main(int argc, char **argv) {
    g_rng = 0x9e3779b97f4a7c15ull ^ (argc > 1 ? strtoull(argv[1], NULL, 0) * 0x2545f4914f6cdd1dull : 1);
    long steps = argc > 2 ? atol(argv[2]) : 200000;
    int ignore_clean = getenv("T_C9NV_IGNORE_CLEAN") != NULL;   /* negative control (run.py): must FAIL the comparison */
    setvbuf(stdout, NULL, _IOLBF, 0);
    setenv("TOTK_VK_UB_RENAME", "1", 1);   /* as the NAPI sets it on the device (vk_c9_nv.inc rename_on: C9 defers no uniform without it) */
    V.props.limits.minUniformBufferOffsetAlignment = ALIGN; V.props.limits.maxUniformBufferRange = 65536;
    g_mem = aligned_alloc(4096, T_MEM); if (!g_mem) DIE("guest memory");
    memset(g_mem, 0x5c, T_MEM);
    for (int i = 0; i < T_POOLS; i++) g_pool[i] = (t_pool){base() + (uint64_t)i * POOL_BYTES + (i ? 4096 : 0), base() + (uint64_t)(i + 1) * POOL_BYTES,
                                                       (VkBuffer)(uintptr_t)(0x9000 + i), (uint64_t)rn(64) * ALIGN};
    for (size_t i = 0; i < sizeof g_data; i++) g_data[i] = (uint8_t)rnd();
    const vk_record_c9_nv *nv = vk_record_c9_nv_ops;
    char text[640];
    /* the registration and the small parts */
    {   vk_record_spans a0 = {0}, a16 = {16}, a512 = {512};
        int ok = nv && nv->snaps_generation && nv->snaps_build && nv->ub_clean && nv->spans_aligned && nv->rename_on && nv->counts;
        ok = ok && nv->spans_aligned(&a0, ALIGN) && !nv->spans_aligned(&a16, ALIGN) && nv->spans_aligned(&a512, ALIGN) && !nv->spans_aligned(NULL, ALIGN) && nv->rename_on();
        report(ok, "vk_c9_nv.inc registration", ok ? "vk_record_c9_nv_ops set at load; spans_aligned by bias_bits; rename_on follows TOTK_VK_UB_RENAME" : "missing or wrong");
    }
    t_snapshots();
    uint64_t cases = 0, wrong = 0, clean_but_dirty = 0, queries = 0, clean = 0, copies = 0, builds = 0, paths[C9_U_N] = {0};
    uint64_t ev[10] = {0};
    for (long st = 0; st < steps; st++) {
        unsigned k = (unsigned)rn(1000);
        if (k < 15) { t_snapshots(); ev[0]++; if (rn(2)) g_submission++; }
        else if (k < 260) {   /* an inline update, mostly over a snapshot */
            uint64_t a = rn(3) ? pick_in_snapshot() : pick_in_pool(), n = 16 + rn(64) * 16;
            if (!a) a = pick_in_pool();
            ub_log(a & ~15ull, g_data + rn(sizeof g_data - 4096), n, !rn(10)); ev[1]++;
        }
        else if (k < 300) { if (rn(3)) ub_flush_inner(0, UINT64_MAX); else { uint64_t a = pick_in_pool(); ub_flush_inner(a, a + 65536); } ev[2]++; }
        else if (k < 340) {   /* a seal, and sometimes the GPU finishing up to a recent one */
            ub_seal(++g_fence);
            if (rn(2)) { uint64_t d = g_fence - rn(g_fence < 3 ? g_fence : 3); if (d > atomic_load(&g_done)) atomic_store(&g_done, d); }
            ub_prune(); ev[3]++;
        }
        else if (k < 365) { uint64_t a = rn(2) ? pick_in_snapshot() : pick_in_pool(); if (!a) a = pick_in_pool(); ub_forget(a, 16 + rn(4096)); ev[4]++; }
        else if (k < 368) { ub_publish(); ev[5]++; }
        else if (k < 400) {   /* a GPU write: the snapshot copies it overlaps die */
            uint64_t a = pick_in_snapshot(); if (!a) a = pick_in_pool();
            snap_drop(a, rn(10) ? 16 + rn(1024) : (1u << 20)); ev[6]++;
        }
        else if (k < 405) { for (int i = 0; i < 300; i++) { uint64_t a = pick_in_pool(); ub_log(a & ~15ull, g_data + rn(4096), 16 + rn(16) * 16, 0); } ev[7]++; }
        else if (k < 415) { g_submission++; ev[8]++; }
        else {   /* a draw: its snapshot index, then a uniform binding */
            const vk_record_snaps *idx = t_index(&builds);
            uint32_t r = (uint32_t)rn(100); uint64_t a;
            if (r < 50) { a = pick_in_snapshot(); if (!a) a = pick_in_pool(); a &= ~(uint64_t)(ALIGN - 1); }
            else if (r < 75) a = pick_in_pool() & ~(uint64_t)(ALIGN - 1);
            else if (r < 85) { const t_pool *p = &g_pool[rn(T_POOLS)]; a = p->hi - (1 + rn(64)) * ALIGN; }   /* near a pool's end: the shorter range */
            else if (r < 92) a = pick_in_pool() | 16;   /* unaligned */
            else if (r < 96) a = base() + T_MEM + (rn(1 << 20) & ~(uint64_t)(ALIGN - 1));   /* in no pool */
            else { a = g_nub ? g_ub[rn(g_nub)].lo & ~(uint64_t)(ALIGN - 1) : pick_in_pool(); }
            uint64_t size = rn(5) ? 16 * (1 + rn(512)) : 0, range = vk_c9_uniform_range(size, 65536);
            int c = nv->ub_clean(a, range); queries++; clean += c;
            if (ignore_clean) c = 1;   /* the negative control: defer dirty ranges too, the comparison must see renames differ */
            else if (c && truly_dirty(a, range)) {
                if (clean_but_dirty++ < 5) printf("  clean map: [%#llx, +%llu) called clean, a live log entry or dead snapshot overlaps it\n", (unsigned long long)(a - base()), (unsigned long long)range);
                continue;
            }
            VkBuffer fb; uint64_t fo, fav;
            if (a % ALIGN || !c || !t_pool_find(a, 1, &fb, &fo, &fav)) {   /* stays on the walker: its path still runs */
                VkDescriptorBufferInfo w; if (walker_uniform(a, size, &w) < 0) copies++;
                continue;
            }
            VkDescriptorBufferInfo got = {0}, want = {0};
            unsigned path = vk_c9_uniform_resolve(idx, a, size, 65536, vk_record_snaps_find, frozen_lookup, NULL, &got);
            int have = walker_uniform(a, size, &want);
            paths[path]++; cases++;
            int same = have == 1 && path != C9_U_ZERO && got.buffer == want.buffer && got.offset == want.offset && got.range == want.range;
            if (!same && wrong++ < 5)
                printf("  differs at step %ld: [%#llx size %llu] worker path %u {%#llx %llu %llu}, walker %d {%#llx %llu %llu}\n", st, (unsigned long long)(a - base()),
                       (unsigned long long)size, path, (unsigned long long)(uintptr_t)got.buffer, (unsigned long long)got.offset, (unsigned long long)got.range,
                       have, (unsigned long long)(uintptr_t)want.buffer, (unsigned long long)want.offset, (unsigned long long)want.range);
        }
    }
    uint64_t cnt[6] = {0}; nv->counts(cnt);
    snprintf(text, sizeof text, "%llu uniform bindings, %llu called clean; clean but overlapping a live log entry or dead snapshot: %llu; clean-map rebuilds %llu, "
             "long ranges kept %llu, went wide %llu, marks %llu; events: submissions %llu, updates %llu, flushes %llu, seals %llu, forgets %llu, publications %llu, "
             "snapshot deaths %llu, bursts of 300 %llu",
             (unsigned long long)queries, (unsigned long long)clean, (unsigned long long)clean_but_dirty, (unsigned long long)cnt[0], (unsigned long long)cnt[3],
             (unsigned long long)cnt[1], (unsigned long long)cnt[2], (unsigned long long)ev[0], (unsigned long long)ev[1], (unsigned long long)ev[2],
             (unsigned long long)ev[3], (unsigned long long)ev[4], (unsigned long long)ev[5], (unsigned long long)ev[6], (unsigned long long)ev[7]);
    report(!clean_but_dirty && clean > queries / 10 && cnt[0] > 2 && cnt[3] > 0, "clean map over nvn_vk.c's own log and snapshots (vk_c9_nv.inc)", text);
    snprintf(text, sizeof text, "%llu deferrable bindings, %llu differ; worker paths snapshot %llu, pool %llu, pool-snapshot %llu, zero %llu; snapshot index builds %llu "
             "(generations %llu); walker alignment copies outside the deferred ones %llu",
             (unsigned long long)cases, (unsigned long long)wrong, (unsigned long long)paths[C9_U_SNAPSHOT], (unsigned long long)paths[C9_U_POOL],
             (unsigned long long)paths[C9_U_POOL_SNAPSHOT], (unsigned long long)paths[C9_U_ZERO], (unsigned long long)builds, (unsigned long long)g_snap_generation,
             (unsigned long long)copies);
    report(!wrong && cases > 1000 && paths[C9_U_SNAPSHOT] && paths[C9_U_POOL] && paths[C9_U_POOL_SNAPSHOT] && !paths[C9_U_ZERO],
           "worker rule = walker's own path (vk_ub_snapshot_descriptor / ubo_desc) where the walker defers", text);
    free(g_idx); free(g_mem);
    printf("t_c9nv: %d failed\n", failed);
    return failed != 0;
}
