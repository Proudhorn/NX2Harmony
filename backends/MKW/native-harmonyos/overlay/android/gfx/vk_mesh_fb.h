/* Mario Kart World, P10 2.6 (docs/design/P10-gpu-cost-2026-12-01.md 2.6; TOTK_OHOS_MESH_FB_BATCH=1, default off): the
   feedback copies of a mesh run, batched to the run's end.

   A mesh draw's kernels leave what it ran (the mesh workgroups in its control block's MESH_C_DISP word, the task
   launches in MESH_C_TDISP) for the next frames' capacities: two 4-byte words copied into the draw's site of the
   feedback buffer (vk_draw.c g_mesh_fb, words 2 * site and 2 * site + 1), which only the CPU reads, when it records later
   draws (mesh_dispatch). With full barriers (the default) each draw recorded vk_barrier_all and a 2-region 8-byte
   vkCmdCopyBuffer after its mesh kernel: about 90 transfers a frame between compute dispatches in a race, each gap
   11.4 us against 7.8 us for a barrier-only gap (mkw-gprof1 race.log:14503-14504). With the switch the copies of a run
   are made once, after its last kernel (vk_draw.c mesh_feedback_batch): one vkCmdCopyBuffer per source buffer.

   The final value of each site is today's: draws share sites (12 sites for 68 draws in a race, until P10 2.2's
   TOTK_OHOS_MESH_SITE_SEQ gives each draw its own), and today's copies, serialized by the barriers, leave the last draw's
   words in command order. The plan keeps only that draw per site, walking the run newest first. That dedupe is also
   what makes one copy right: the order in which one vkCmdCopyBuffer applies its regions is not defined, so regions
   writing the same destination words leave whichever lands last (the validation layer does not flag it); without the
   dedupe the 136 regions of 68 draws leave wrong bytes on lavapipe (tools/sparse_selftest t_mesh_fb_gpu.c G6, the
   negative control).

   No runtime state and no Vulkan here: vk_draw.c turns the regions into VkBufferCopy (same three fields) and keeps the
   VkBuffer of each group's entry; tools/sparse_selftest/t_mesh_fb.c (T14) runs the plan on the host and
   t_mesh_fb_gpu.c (G6) with the copies on lavapipe. */
#pragma once
#include <stdint.h>

/* The most draws one run can have: vk_draw.c's head plus its queue (MESH_Q 96; static assert there). A local array of
   this many entry indices is the plan's only scratch. */
enum { VK_MESH_FB_MAX = 128 };

/* One draw of a run, in command order: vk_draw.c's head (the run's first draw), then g_mesh_q[0 .. qn-1]. */
typedef struct {
    uint64_t src;                   /* the control block's buffer (a VkBuffer handle's bits): only compared */
    uint64_t disp_off, tdisp_off;   /* byte offsets of its MESH_C_DISP and MESH_C_TDISP words in src */
    uint32_t site;                  /* its feedback site: bytes 8 * site .. 8 * site + 7 of the feedback buffer */
    int ok, due;                    /* mesh_pre ok and fb_due: a copy waits only when both are set (as mesh_feedback_flush) */
} vk_mesh_fb_in;
typedef struct { uint64_t src_off, dst_off, size; } vk_mesh_fb_region;   /* VkBufferCopy's fields, in its order */
/* One vkCmdCopyBuffer: from the buffer of in[entry] (src), regions [first, first + count). */
typedef struct { uint64_t src; int entry, first, count; } vk_mesh_fb_group;
/* For the [mesh-fb] report: due = draws whose copy waited, deduped = those a newer draw of the same site replaced. */
typedef struct { int groups, regions, due, deduped; } vk_mesh_fb_sum;

/* TOTK_OHOS_MESH_FB_BATCH: on when it starts with '1' (as TOTK_OHOS_MESH_RECHUNK); unset, empty or anything else off
   (the per-draw copies, the reference). */
static inline int vk_mesh_fb_switch(const char *e) { return e && *e == '1'; }

/* Plans the run's copies. Returns the number of groups (0: nothing due), or -1 when refused: more than VK_MESH_FB_MAX
   entries, a site at or past sites, or the region / group arrays too small (rcap 2 * n and gcap n always suffice). The
   caller then makes today's copies, one draw at a time. Regions are grouped by source buffer, the groups in the order
   their newest draw comes, the regions of a group newest draw first (any order is right: no two overlap). */
static inline int vk_mesh_fb_plan(const vk_mesh_fb_in *in, int n, uint32_t sites, vk_mesh_fb_region *r, int rcap,
                                  vk_mesh_fb_group *g, int gcap, vk_mesh_fb_sum *sum) {
    int pick[VK_MESH_FB_MAX], np = 0, ng = 0, nr = 0;
    sum->groups = sum->regions = sum->due = sum->deduped = 0;
    if (n < 0 || n > VK_MESH_FB_MAX) return -1;
    for (int i = n - 1; i >= 0; i--) {   /* newest first: the first draw met of a site is its last in command order */
        if (!in[i].ok || !in[i].due) continue;
        if (in[i].site >= sites) return -1;
        sum->due++;
        int seen = 0;
        for (int k = 0; k < np && !seen; k++) seen = in[pick[k]].site == in[i].site;
        if (seen) { sum->deduped++; continue; }
        pick[np++] = i;
    }
    for (int k = 0; k < np; k++) {   /* the groups, and how many regions each */
        const vk_mesh_fb_in *e = &in[pick[k]]; int j = 0;
        while (j < ng && g[j].src != e->src) j++;
        if (j == ng) { if (ng == gcap) return -1; g[ng++] = (vk_mesh_fb_group){e->src, pick[k], 0, 0}; }
        g[j].count += 2; nr += 2;
    }
    if (nr > rcap) return -1;
    for (int j = 0, at = 0; j < ng; j++) {   /* each group's regions together, newest draw first */
        g[j].first = at;
        for (int k = 0; k < np; k++) {
            const vk_mesh_fb_in *e = &in[pick[k]];
            if (e->src != g[j].src) continue;
            r[at++] = (vk_mesh_fb_region){e->disp_off, 8ull * e->site, 4};
            r[at++] = (vk_mesh_fb_region){e->tdisp_off, 8ull * e->site + 4, 4};
        }
    }
    sum->groups = ng; sum->regions = nr;
    return ng;
}
