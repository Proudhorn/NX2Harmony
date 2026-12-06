/* P6 C9 (docs/design/P6-C9-bind-worker.md 3.1, 4.5 item 2): the walker's conservative "clean" test for a uniform range.
   A 4096-bit map hashed by 4 KiB page holds every range that may need the walker's own resolution: every live inline-update
   log entry (nvn_vk.c g_ub; a binding overlapping one is renamed into a private copy) and every snapshot copy of this
   generation that died (snap_drop; snap_find skips it). Invariant: a range ubc_clean calls clean overlaps none of them, so
   nvn_vk.c resolves it with neither a rename nor a skipped snapshot, and a recording worker can repeat that from frozen
   inputs. The map is only ever a superset (pruned or shrunk entries keep their bits until the next rebuild). A range of 64
   pages or more is kept exactly instead, in a list of UBC_BIG intervals (review of C9: ucap_build merges a pool's ranges, so
   one dead merged snapshot of 256 KiB or more used to make the whole map dirty); only when that list is full does the map
   go "wide" (nothing clean until the next rebuild).

   Kept in step with nvn_vk.c's uniform change journal (ub_changed: g_record_uniform_changes, {revision, lo, hi} at
   revision % length): every log insertion, flush, forget and snapshot death enters its range there; snap_reset and
   ub_publish enter [0, UINT64_MAX), prune and seal [0, 0). ubc_sync replays the journal since the map's revision and says
   when the caller must rebuild from g_ub and the dead snapshots instead (a full-range entry, or entries overwritten).
   Pure logic, walker only, no allocation. Mario Kart World only. */
#pragma once
#include <stdint.h>
#include <string.h>

enum { UBC_BITS = 4096, UBC_PAGE_SHIFT = 12, UBC_WIDE_PAGES = 64, UBC_BIG = 16 };
typedef struct {
    uint64_t bits[UBC_BITS / 64];
    uint64_t big_lo[UBC_BIG], big_hi[UBC_BIG];   /* ranges of UBC_WIDE_PAGES pages or more, exactly */
    int nbig;
    uint64_t synced;            /* the journal revision the map reflects (0: never built) */
    int wide;                   /* more long ranges than UBC_BIG: nothing is clean */
    uint64_t rebuilds, wides, marks, bigs;   /* counts for [rec-c9] */
} vk_ub_clean_map;

static inline unsigned ubc_bit(uint64_t page) {
    page ^= page >> 17; page *= UINT64_C(0x9e3779b97f4a7c15);
    return (unsigned)(page >> 52);   /* 12 bits */
}
static inline void ubc_clear(vk_ub_clean_map *m) { memset(m->bits, 0, sizeof m->bits); m->nbig = 0; m->wide = 0; }
static inline void ubc_mark(vk_ub_clean_map *m, uint64_t lo, uint64_t n) {
    if (!n) return;
    uint64_t hi = lo + n; if (hi < lo) hi = UINT64_MAX;
    uint64_t first = lo >> UBC_PAGE_SHIFT, last = (hi - 1) >> UBC_PAGE_SHIFT;
    m->marks++;
    if (last - first >= UBC_WIDE_PAGES) {
        if (m->wide) return;
        for (int i = 0; i < m->nbig; i++)   /* inside one already kept: nothing new */
            if (m->big_lo[i] <= lo && hi <= m->big_hi[i]) return;
        if (m->nbig == UBC_BIG) { m->wides++; m->wide = 1; return; }
        m->big_lo[m->nbig] = lo; m->big_hi[m->nbig++] = hi; m->bigs++;
        return;
    }
    for (uint64_t p = first; p <= last; p++) { unsigned b = ubc_bit(p); m->bits[b >> 6] |= UINT64_C(1) << (b & 63); }
}
/* 1: nothing marked can overlap [lo, lo+n). 0: maybe (or a range too long to say). */
static inline int ubc_clean(const vk_ub_clean_map *m, uint64_t lo, uint64_t n) {
    if (m->wide) return 0;
    if (!n) return 1;
    uint64_t hi = lo + n; if (hi < lo) return 0;
    uint64_t first = lo >> UBC_PAGE_SHIFT, last = (hi - 1) >> UBC_PAGE_SHIFT;
    if (last - first >= UBC_WIDE_PAGES) return 0;
    for (int i = 0; i < m->nbig; i++) if (lo < m->big_hi[i] && m->big_lo[i] < hi) return 0;
    for (uint64_t p = first; p <= last; p++) { unsigned b = ubc_bit(p); if (m->bits[b >> 6] >> (b & 63) & 1) return 0; }
    return 1;
}
/* One journal entry: revision r is at r % length. Returns 0 when the slot no longer holds r. */
typedef int (*ubc_journal_fn)(void *ctx, uint64_t revision, uint64_t *lo, uint64_t *hi);
/* Bring the map from m->synced to revision now. 1: the caller must rebuild (clear, mark every live entry and dead snapshot,
   then set m->synced = now); 0: done (marked incrementally, or nothing to do). */
static inline int ubc_sync(vk_ub_clean_map *m, uint64_t now, unsigned length, ubc_journal_fn entry, void *ctx) {
    if (m->synced == now) return 0;
    if (!m->synced || now < m->synced || now - m->synced > length) return 1;
    uint64_t lo, hi;
    for (uint64_t r = m->synced + 1; r <= now; r++) {
        if (!entry(ctx, r, &lo, &hi)) return 1;
        if (!lo && hi == UINT64_MAX) return 1;   /* snap_reset, ub_publish: a new base */
    }
    for (uint64_t r = m->synced + 1; r <= now; r++) {
        entry(ctx, r, &lo, &hi);
        if (hi > lo) ubc_mark(m, lo, hi - lo);
    }
    m->synced = now;
    return 0;
}
