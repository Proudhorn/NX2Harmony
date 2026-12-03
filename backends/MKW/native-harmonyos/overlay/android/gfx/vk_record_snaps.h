/* P6 C9 (docs/design/P6-C9-bind-worker.md 4.5 item 1): an immutable copy of one game submission's uniform snapshot table
   (nvn_vk.c g_snap, the live entries when it was copied), the "snapshot token" a frozen draw carries (vk_record_draw.snaps)
   so a recording worker can find the snapshot copy a uniform binding reads without touching the walker's g_snap.
   Pure logic: no Vulkan calls, no globals. Include after the Vulkan headers (vk_int.h). Mario Kart World only.

   Entries are sorted by lo and do not overlap (nvn_vk.c ucap_build merges a submission's ranges per pool); vk_record_snaps_find
   is nvn_vk.c snap_first + snap_find over the copy: the first entry ending above a, and only that one, must hold [a, a+n).
   Lifetime: built and reference-counted on the walker only (vk_record.c c9_snaps_capture / c9_snaps_reset); a ring slot
   holds a reference until vk_record_slot_reset, after its jobs were joined, assembled and re-checked. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct vk_record_snaps_ent { uint64_t lo, hi; VkBuffer buf; VkDeviceSize off; } vk_record_snaps_ent;
typedef struct vk_record_snaps {
    uint64_t generation;   /* nvn_vk.c g_snap_generation when it was copied */
    uint32_t n, refs;      /* refs: the slots holding it + 1 while it is the current generation's (walker only) */
    vk_record_snaps_ent e[];
} vk_record_snaps;

static inline vk_record_snaps *vk_record_snaps_alloc(uint32_t n) {
    vk_record_snaps *s = (vk_record_snaps *)malloc(sizeof *s + (size_t)n * sizeof s->e[0]);
    if (s) { s->generation = 0; s->n = n; s->refs = 0; }
    return s;
}
/* The first entry whose hi is above a (n when none): nvn_vk.c snap_first. */
static inline uint32_t vk_record_snaps_first(const vk_record_snaps *s, uint64_t a) {
    uint32_t lo = 0, hi = s->n;
    while (lo < hi) { uint32_t m = (lo + hi) >> 1; if (s->e[m].hi <= a) lo = m + 1; else hi = m; }
    return lo;
}
/* The copy holding all of [a, a+n): {buf, off + a - lo, n}. 0: none (no table, or the candidate does not hold it). */
static inline int vk_record_snaps_find(const vk_record_snaps *s, uint64_t a, uint64_t n, VkDescriptorBufferInfo *out) {
    if (!s || !s->n || a + n < a) return 0;
    uint32_t i = vk_record_snaps_first(s, a);
    if (i >= s->n || s->e[i].lo > a || a + n > s->e[i].hi) return 0;
    out->buffer = s->e[i].buf; out->offset = s->e[i].off + (a - s->e[i].lo); out->range = n;
    return 1;
}
/* Host fault injection only (TOTK_VK_REC_TEST_INJECT=c9snap): the neighbour of the right entry, as if the search were off by
   one; 0 when the right entry has no neighbour. */
static inline int vk_record_snaps_find_adjacent(const vk_record_snaps *s, uint64_t a, uint64_t n, VkDescriptorBufferInfo *out) {
    if (!vk_record_snaps_find(s, a, n, out)) return 0;
    uint32_t i = vk_record_snaps_first(s, a), k = i + 1 < s->n ? i + 1 : i ? i - 1 : i;
    if (k == i) return 0;
    out->buffer = s->e[k].buf; out->offset = s->e[k].off; return 1;
}
