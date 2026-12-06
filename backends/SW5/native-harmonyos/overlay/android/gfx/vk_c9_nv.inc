/* ---------- P6 C9: nvn_vk.c's side of the bind-worker split (docs/design/P6-C9-bind-worker.md 4.5 items 1-4) ----------
   Included at the very end of nvn_vk.c (Mario Kart World only), after everything it names below is defined:

       #ifdef TOTK_GAME_MKW
       #include "vk_c9_nv.inc"
       #endif

   No other nvn_vk.c change: the clean map follows the uniform change journal ub_changed already keeps for the recorder's
   freeze memo (g_record_uniform_changes, recorded while vk_record_enabled()), so neither ub_log nor snap_drop needs a hook.
   The contract this rests on (a rule for nvn_vk.c from here on): every change of g_ub (log, flush, forget, prune, seal,
   publish) and of g_snap (snap_reset, a snapshot dying in snap_drop) goes through ub_changed with its range (snap_reset and
   ub_publish [0, UINT64_MAX), prune and seal [0, 0)); a new way to change either must do the same, or the clean map lies.
   It registers vk_record.h's vk_record_c9_nv at load. Everything below runs on the walker, and only when
   TOTK_VK_REC_BIND_WORKER=1 asks for it; a recording worker calls none of it (it resolves from the draw's frozen spans and
   snapshot index alone, never from live globals or under g_pool_mu: review of C9).

   snaps_generation / snaps_build  g_snap_generation; a malloc'ed copy of the live snapshot copies of g_snap, sorted and
                                   disjoint as ucap_build made them (vk_record_snaps.h). vk_record.c holds and frees it.
   ub_clean                        vk_ub_clean.h's map: rebuilt from every live g_ub entry and every dead snapshot when the
                                   journal has a full-range entry (snap_reset, ub_publish) or was overwritten, else marked with
                                   the journal's ranges since the last call (log insertions, flushes, forgets, snap_drop).
                                   A range it calls clean overlaps no live log entry and no dead snapshot: vk_ub_snapshot_descriptor
                                   / vk_ub_rename resolve it without a rename, and snap_find does not skip its snapshot.
   spans_aligned                   every frozen span keeps `align` (bias_bits, as vk_record_storage_aligned for storage)
   rename_on                       ub_rename_on(): with renaming off vk_ub_rename never takes the shorter snapshot, which the
                                   worker's rule (vk_c9_rules.h C9_U_POOL_SNAPSHOT) assumes, so no uniform is deferred then
   counts                          rebuilds, wide, marks, long ranges kept exactly, and the dead snapshots of this generation now
                                   (count, KiB): whether dead merged snapshots are what keeps uniforms on the walker */
#include "vk_record_snaps.h"
#include "vk_ub_clean.h"
static vk_ub_clean_map g_c9_ubc;   /* walker */
static int c9_journal(void *ctx, uint64_t revision, uint64_t *lo, uint64_t *hi) {
    (void)ctx;
    const __typeof__(*g_record_uniform_changes) *c = &g_record_uniform_changes[revision % REC_UNIFORM_CHANGES];
    if (c->revision != revision) return 0;
    *lo = c->lo; *hi = c->hi; return 1;
}
static void c9_ubc_rebuild(void) {
    ubc_clear(&g_c9_ubc);
    for (int i = 0; i < g_nub; i++) ubc_mark(&g_c9_ubc, g_ub[i].lo, g_ub[i].hi - g_ub[i].lo);
    for (int i = 0; i < g_nsnap; i++) if (g_snap[i].dead) ubc_mark(&g_c9_ubc, g_snap[i].lo, g_snap[i].hi - g_snap[i].lo);
    g_c9_ubc.synced = g_ub_gen; g_c9_ubc.rebuilds++;
}
static int c9_ub_clean(uint64_t address, uint64_t size) {
    if (ubc_sync(&g_c9_ubc, g_ub_gen, REC_UNIFORM_CHANGES, c9_journal, NULL)) c9_ubc_rebuild();
    return ubc_clean(&g_c9_ubc, ub_address(address, size), size);
}
static uint64_t c9_snaps_generation(void) { return g_snap_generation; }
static vk_record_snaps *c9_snaps_build(void) {
    uint32_t n = 0;
    for (int i = 0; i < g_nsnap; i++) n += !g_snap[i].dead;
    vk_record_snaps *s = vk_record_snaps_alloc(n);
    if (!s) return NULL;
    uint32_t k = 0;
    for (int i = 0; i < g_nsnap; i++) if (!g_snap[i].dead) s->e[k++] = (vk_record_snaps_ent){g_snap[i].lo, g_snap[i].hi, g_snap[i].buf, g_snap[i].off};
    s->generation = g_snap_generation;
    return s;
}
static int c9_spans_aligned(const vk_record_spans *s, uint64_t align) { return s && align && !(s->bias_bits % align); }
static int c9_rename_on(void) { return ub_rename_on(); }
static void c9_nv_counts(uint64_t out[6]) {
    out[0] = g_c9_ubc.rebuilds; out[1] = g_c9_ubc.wides; out[2] = g_c9_ubc.marks; out[3] = g_c9_ubc.bigs; out[4] = out[5] = 0;
    for (int i = 0; i < g_nsnap; i++) if (g_snap[i].dead) { out[4]++; out[5] += (g_snap[i].hi - g_snap[i].lo) >> 10; }
}
static const vk_record_c9_nv c9_nv = {c9_snaps_generation, c9_snaps_build, c9_ub_clean, c9_spans_aligned, c9_rename_on, c9_nv_counts};
__attribute__((constructor)) static void c9_nv_register(void) { vk_record_c9_nv_ops = &c9_nv; }
