/* Shared memory spill, the runtime's half (docs/design/P2-spill.md 5.3.8, P2-spill-impl.md 4.5 / 5.3; abi 1: vk_spill.h).
   Included by vk_draw.c in VK_SPILL builds (vk_int.h: Mario Kart World), before the descriptor sets. Recording thread,
   as everything that calls it: shader loads (vk_shader.c), bind_stage_body, dispatch_bound.

   Mario Kart World's 168 skeleton kernels (DrivePassShaderDefault.sharcb, 64 x 1 x 1) declare 49,152 bytes of shared
   memory; Maleoon takes 32,768. The translator moves the array into a storage buffer (kind RB_SPILL, .vk line "spill").
   Its slices live in one resident device-local buffer of K x the largest slice of the shaders loaded so far, K = Ncap
   (TOTK_OHOS_SPILL_SLICES, default 512: 24 MiB for 48 KB; at most VK_SPILL_SLICES_MAX, fewer past maxStorageBufferRange),
   made when the first shader with a spill line loads: never in the submission slot's transient arena (each of its 8 slots
   keeps its high water for the session: the mesh buffers' oot-a71c, mesh_alloc), never per dispatch. A larger slice
   makes a new buffer; the old one is freed once the submission that was being recorded when it was replaced has
   completed. Every kernel is bound [0, K' x its slice) with K' = vk_spill_slices(Ncap, its slice, the buffer's size)
   (spill_k: Ncap for every kernel unless the range limited the buffer), so the kernel computes S = K' slices and the
   split below is exact.

   Invariant (P2-spill.md 5.3.8 "concurrency"): one queue, and dispatch_bound puts a full barrier (vk_barrier_all) before
   and after every dispatch and spill_dispatch one between its commands, so no two dispatches use the slices at once, in
   one submission or across the frames in flight. A dispatch that binds the slices goes through dispatch_bound only.
   Narrowing those barriers or adding an asynchronous compute queue needs two buffers in turn (or a range a dispatch).

   Failure policy: a dispatch without its slices is skipped (red, once a key), never run with the zero buffer: spill_ready
   before the bind, and spill_bound_ok after it (a spill binding bind_stage_body could not fill). A spill kernel with a
   workgroup barrier runs only when the seed step checked it (T4, P2-spill-impl.md 9: tools/barrier_exit.py in
   mkw/mkw_seed.py's check; its marker, read and taken out at load by vk_spill.h vk_spill_bexit_take, vk_shader.c):
   "rewritten" (Mario Kart World's 84 barrier kernels: the early return made a live flag, every invocation reaches the
   same barrier as often as the others) runs unless TOTK_OHOS_SPILL_BEXIT=skip (the kill switch for the first runs on the
   phone); "uniform" (every barrier reached by the whole workgroup as it is) runs; one without a marker (an older seed, a
   fill the pass refused or could not prove) or with an early return ahead of a nested barrier (spirv_barrier_safe_returns
   -1; Maleoon hangs there, R6) is skipped unless TOTK_OHOS_SPILL_NESTED_BARRIER=run.

   Logs for P4's spill_dispatch.tsv: "[spill] first <key16> grid XxYxZ direct|indirect chunks N K=<K> slice=<bytes>" at a
   key's first dispatch (chunks 0: over TOTK_OHOS_SPILL_CHUNK_MAX, dispatched whole; an indirect dispatch's grid is the
   1 x 1 x 1 placeholder), and every 300 frames "[spill] indirect <key16> max N (K=<K>) dispatches D read R" for the keys
   dispatched indirectly and one "[spill] 300 frames" summary. An indirect dispatch's counts are on the GPU: each one's
   12 bytes are copied into the next record of a ring (SPILL_FB_RING records of 16 bytes in host-visible memory of its
   own: never a part of a shared block, which another user may have mapped already), read back in order once their
   submission's fence is reached (its closing barrier_host makes the copy visible to the host), so the maximum is over
   every dispatch read, not only a key's last one; red when it is over K (the modulo is then only as good as the GPU's
   scheduling, P2-spill.md R2). Counted and said when not read: the records all still in flight (the ring full), the keys
   past SPILL_SITES. */
enum { SPILL_SITES = 256, SPILL_OLD = 8, SPILL_FB_RING = 4096 };
static struct {
    int init, nested_run, bexit_run, fb_failed, desc_failed;
    uint32_t ncap, chunk_max;
    VkBuffer buf; vk_alloc mem; VkDeviceSize size; uint32_t cap_slice; uint64_t gen;   /* the slices; the largest slice they hold; gen changes with buf */
    struct { VkBuffer buf; vk_alloc mem; uint64_t after; } old[SPILL_OLD]; int nold;   /* replaced, freed after the fence `after` */
    VkBuffer fb; VkDeviceMemory fb_mem; const volatile uint32_t *fb_map;               /* the indirect counts' ring */
    struct { uint64_t fence; uint16_t site; } ring[SPILL_FB_RING]; uint64_t head, tail; /* records [tail, head) not read yet */
    struct { const vk_shader *sh; uint64_t max, n, read; } site[SPILL_SITES]; int nsite;   /* vk_shader spill_site = index + 1 */
    uint64_t unsampled, unsited;
    uint64_t report_group, dispatches, direct, chunked, commands, whole, indirect, skipped, bexit;   /* bexit: of rewritten barrier kernels */
} g_spill;
static uint64_t g_present_n;   /* (tentative: defined with the presenter's state, mtl_present) the frame for the 300-frame report */

static void spill_init(void) {
    if (g_spill.init) return;
    g_spill.init = 1;
    const char *e = getenv("TOTK_OHOS_SPILL_SLICES"); long n = e && *e ? atol(e) : 0;
    g_spill.ncap = n > 0 && n <= VK_SPILL_SLICES_MAX ? (uint32_t)n : VK_SPILL_SLICES_DEFAULT;
    if (n && (unsigned long)n != g_spill.ncap) RED(1, "[spill] TOTK_OHOS_SPILL_SLICES=%s is not 1..%d: %u slices", e, VK_SPILL_SLICES_MAX, g_spill.ncap);
    e = getenv("TOTK_OHOS_SPILL_CHUNK_MAX"); n = e && *e ? atol(e) : 0;
    g_spill.chunk_max = n > 0 ? (uint32_t)n : VK_SPILL_CHUNK_MAX_DEFAULT;
    e = getenv("TOTK_OHOS_SPILL_NESTED_BARRIER"); g_spill.nested_run = e && !strcmp(e, "run");
    e = getenv("TOTK_OHOS_SPILL_BEXIT"); g_spill.bexit_run = !(e && !strcmp(e, "skip"));
    LOGV("[spill] shared memory spill (abi %d): %u slices a kernel (TOTK_OHOS_SPILL_SLICES), a direct dispatch split into %u commands at most (TOTK_OHOS_SPILL_CHUNK_MAX); "
         "barrier kernels rewritten offline (T4): %s (TOTK_OHOS_SPILL_BEXIT); barrier kernels not checked offline or nested after an early return: %s (TOTK_OHOS_SPILL_NESTED_BARRIER)",
         VK_SPILL_ABI, g_spill.ncap, g_spill.chunk_max, g_spill.bexit_run ? "run" : "skipped", g_spill.nested_run ? "run (may hang Maleoon)" : "skipped");
}
/* K' of a kernel: Ncap of its slices, fewer only when they pass the buffer (made for the largest slice within
   maxStorageBufferRange): its bound range never leaves the buffer */
static uint32_t spill_k(const vk_shader *sh) { return vk_spill_slices(g_spill.ncap, sh->spill_slice, g_spill.size); }
static void spill_retire(void) {   /* the replaced buffers whose last submission has completed */
    int k = 0;
    for (int i = 0; i < g_spill.nold; i++) {
        if (mtl_wait(g_spill.old[i].after, 0)) { vkDestroyBuffer(V.dev, g_spill.old[i].buf, NULL); vk_mem_free(&g_spill.old[i].mem); }
        else g_spill.old[k++] = g_spill.old[i];
    }
    g_spill.nold = k;
}
/* vk_int.h: slices for kernels of `slice` bytes (vk_shader.c once a shader with a spill line is loaded; a dispatch that
   finds none tries again). Size: K x slice, K = vk_spill_slices(Ncap, slice, maxStorageBufferRange); a smaller kernel's
   [0, K' x its slice) fits in it (spill_k). */
int vk_spill_reserve(uint32_t slice) {
    spill_init();
    if (!slice) return 0;
    if (g_spill.buf && slice <= g_spill.cap_slice) return 1;
    spill_retire();
    if (g_spill.buf && g_spill.nold == SPILL_OLD) return 0;   /* the replaced ones are all still in flight: later */
    uint64_t range = V.props.limits.maxStorageBufferRange;
    if (range < slice) { RED(4, "[spill] a slice of %u bytes is over maxStorageBufferRange %llu", slice, (unsigned long long)range); return 0; }
    VkDeviceSize size = (VkDeviceSize)vk_spill_slices(g_spill.ncap, slice, range) * slice;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer b; vk_alloc m;
    if (vkCreateBuffer(V.dev, &bci, NULL, &b)) { RED(4, "[spill] vkCreateBuffer of %.1f MiB failed", size / 1048576.0); return 0; }
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
    if (!vk_mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &m)) {
        vkDestroyBuffer(V.dev, b, NULL); RED(4, "[spill] no device-local memory for %.1f MiB of slices", size / 1048576.0); return 0;
    }
    if (vkBindBufferMemory(V.dev, b, m.mem, m.off)) {
        vkDestroyBuffer(V.dev, b, NULL); vk_mem_free(&m); RED(4, "[spill] vkBindBufferMemory of %.1f MiB of slices failed", size / 1048576.0); return 0;
    }
    if (g_spill.buf) g_spill.old[g_spill.nold++] = (__typeof__(g_spill.old[0])){g_spill.buf, g_spill.mem, mtl_last_fence() + 1};   /* the submission being recorded may use it */
    LOGV("[spill] slices: %u x %u bytes, %.1f MiB of device memory%s", (uint32_t)(size / slice), slice, size / 1048576.0,
         g_spill.buf ? " (a larger slice: the old buffer goes once its last submission completes)" : "");
    g_spill.buf = b; g_spill.mem = m; g_spill.size = size; g_spill.cap_slice = slice; g_spill.gen++;
    return 1;
}
/* bind_stage_body: kind RB_SPILL. 0 (no slices) only where dispatch_bound skipped the dispatch already (spill_ready);
   should it happen anyway, desc_failed makes dispatch_bound skip the dispatch after the bind (spill_bound_ok): the zero
   buffer bind_stage_body writes into the set then is never run with. */
static int spill_desc(const vk_shader *sh, VkDescriptorBufferInfo *out) {
    if (!g_spill.buf || !sh->spill_slice || sh->spill_slice > g_spill.cap_slice) { g_spill.desc_failed = 1; return 0; }
    *out = (VkDescriptorBufferInfo){g_spill.buf, 0, (VkDeviceSize)spill_k(sh) * sh->spill_slice};
    return 1;
}
/* dispatch_bound, before anything is bound: 0 = the dispatch is skipped (said why). */
static int spill_ready(vk_shader *sh) {
    spill_init(); spill_retire();
    if (!vk_spill_barrier_runs(sh->spill_barrier, g_spill.bexit_run, g_spill.nested_run)) {
        int rewritten = sh->spill_barrier == VK_SPILL_BARRIER_REWRITTEN;
        if (!(sh->spill_said & 1)) {
            sh->spill_said |= 1;
            LOGV("【红】[spill] %.16s: %s (P2-spill-impl.md R6 / 9: Maleoon hangs where an invocation that returned never reaches a barrier): "
                 "its dispatches are skipped (%s)", sh->key, vk_spill_barrier_name(sh->spill_barrier),
                 rewritten ? "TOTK_OHOS_SPILL_BEXIT=skip" : "TOTK_OHOS_SPILL_NESTED_BARRIER=run runs them");
        }
        g_spill.skipped++; g_stat_skips[9]++;
        pd_dispatch_skip(sh, rewritten ? "spill: barrier kernel rewritten offline (TOTK_OHOS_SPILL_BEXIT=skip)"
                                       : "spill: barrier kernel not checked offline (TOTK_OHOS_SPILL_NESTED_BARRIER)");
        return 0;
    }
    if (!vk_spill_reserve(sh->spill_slice)) {
        if (!(sh->spill_said & 2)) { sh->spill_said |= 2; LOGV("【红】[spill] %.16s: no slices of %u bytes: its dispatches are skipped", sh->key, sh->spill_slice); }
        g_spill.skipped++; g_stat_skips[9]++; pd_dispatch_skip(sh, "spill: no slices");
        return 0;
    }
    g_spill.desc_failed = 0;
    return 1;
}
/* dispatch_bound, after bind_stage: 0 = its spill binding got no slices there (not expected after spill_ready): skipped */
static int spill_bound_ok(vk_shader *sh) {
    if (!g_spill.desc_failed) return 1;
    g_spill.desc_failed = 0;
    RED(4, "[spill] %.16s: bound without its slices: not dispatched", sh->key);
    g_spill.skipped++; g_stat_skips[9]++; pd_dispatch_skip(sh, "spill: bound without slices");
    return 0;
}
static int spill_fb_init(void) {
    if (g_spill.fb) return 1;
    if (g_spill.fb_failed) return 0;
    g_spill.fb_failed = 1;
    const VkDeviceSize bytes = (VkDeviceSize)SPILL_FB_RING * 16;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; void *map = NULL;
    if (!vkCreateBuffer(V.dev, &bci, NULL, &b)) {
        VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
        int t = vk_pick_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = (uint32_t)(t < 0 ? 0 : t)};
        if (t >= 0 && !vk_memory_allocate(&mai, &m, VK_MEMORY_DIAGNOSTIC) && !vkBindBufferMemory(V.dev, b, m, 0) &&
            !vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &map)) {   /* its own VkDeviceMemory: mapped by nobody else */
            memset(map, 0, bytes); g_spill.fb = b; g_spill.fb_mem = m; g_spill.fb_map = map; g_spill.fb_failed = 0;
            return 1;
        }
        vkDestroyBuffer(V.dev, b, NULL);
        if (m) vk_memory_release(m, VK_MEMORY_DIAGNOSTIC);
    }
    RED(1, "[spill] no feedback buffer for the indirect dispatches' counts: they are not checked against K");
    return 0;
}
static void spill_fb_fold(void) {   /* the records whose submission has completed, oldest first, into their keys' maximum */
    while (g_spill.tail < g_spill.head) {
        uint64_t j = g_spill.tail % SPILL_FB_RING;
        if (!mtl_wait(g_spill.ring[j].fence, 0)) break;
        const volatile uint32_t *w = g_spill.fb_map + 4 * j;
        uint64_t g = (uint64_t)w[0] * w[1] * w[2];
        int s = g_spill.ring[j].site;
        if (g > g_spill.site[s].max) g_spill.site[s].max = g;
        g_spill.site[s].read++; g_spill.tail++;
    }
}
static void spill_feedback(VkCommandBuffer cb, vk_shader *sh, VkBuffer ind, VkDeviceSize off) {
    if (!spill_fb_init()) return;
    if (!sh->spill_site) {
        if (g_spill.nsite == SPILL_SITES) {
            if (!g_spill.unsited++) LOGV("【红】[spill] more than %d kernels dispatched indirectly: %.16s and later ones are not counted", SPILL_SITES, sh->key);
            return;
        }
        g_spill.site[g_spill.nsite].sh = sh; sh->spill_site = (uint16_t)++g_spill.nsite;
    }
    int s = sh->spill_site - 1;
    g_spill.site[s].n++;
    spill_fb_fold();
    if (g_spill.head - g_spill.tail == SPILL_FB_RING) { g_spill.unsampled++; return; }   /* every record still in flight */
    uint64_t j = g_spill.head++ % SPILL_FB_RING;
    g_spill.ring[j].fence = mtl_last_fence() + 1; g_spill.ring[j].site = (uint16_t)s;   /* the submission being recorded */
    VkBufferCopy r = {off, j * 16, 12};   /* after the dispatch that reads the same counts; the submission ends with barrier_host */
    vkCmdCopyBuffer(cb, ind, g_spill.fb, 1, &r);
}
static void spill_report(void) {
    uint64_t group = g_present_n / 300;
    if (group == g_spill.report_group) return;
    g_spill.report_group = group;
    if (g_spill.fb) spill_fb_fold();
    for (int i = 0; i < g_spill.nsite; i++) {
        if (!g_spill.site[i].n && !g_spill.site[i].read) continue;
        uint32_t k = spill_k(g_spill.site[i].sh);
        LOGV("%s[spill] indirect %.16s max %llu (K=%u) dispatches %llu read %llu", g_spill.site[i].max > k ? "【红】" : "", g_spill.site[i].sh->key,
             (unsigned long long)g_spill.site[i].max, k, (unsigned long long)g_spill.site[i].n, (unsigned long long)g_spill.site[i].read);
        g_spill.site[i].n = g_spill.site[i].max = g_spill.site[i].read = 0;
    }
    LOGV("%s[spill] 300 frames: %llu dispatches (%llu direct, %llu of them split into %llu commands, %llu over the command limit run whole; "
         "%llu indirect, %llu of them not read: the feedback ring full, %llu of kernels past the first %d; %llu of barrier kernels rewritten offline), "
         "%llu skipped; slices %llu x %u bytes",
         g_spill.unsampled || g_spill.unsited ? "【红】" : "",
         (unsigned long long)g_spill.dispatches, (unsigned long long)g_spill.direct, (unsigned long long)g_spill.chunked, (unsigned long long)g_spill.commands,
         (unsigned long long)g_spill.whole, (unsigned long long)g_spill.indirect, (unsigned long long)g_spill.unsampled, (unsigned long long)g_spill.unsited,
         SPILL_SITES, (unsigned long long)g_spill.bexit, (unsigned long long)g_spill.skipped,
         (unsigned long long)(g_spill.cap_slice ? g_spill.size / g_spill.cap_slice : 0), g_spill.cap_slice);
    g_spill.dispatches = g_spill.direct = g_spill.chunked = g_spill.commands = g_spill.whole = g_spill.indirect = g_spill.skipped = g_spill.bexit = 0;
    g_spill.unsampled = g_spill.unsited = 0;
}
static void spill_cmd(void *ctx, const uint32_t base[3], const uint32_t count[3]) {
    VkCommandBuffer cb = (VkCommandBuffer)ctx;
    if (!base[0] && !base[1] && !base[2]) vkCmdDispatch(cb, count[0], count[1], count[2]);
    else vkCmdDispatchBase(cb, base[0], base[1], base[2], count[0], count[1], count[2]);   /* the pipeline has VK_PIPELINE_CREATE_DISPATCH_BASE_BIT (vk_compute.c) */
}
static void spill_cmd_barrier(void *ctx) { vk_barrier_all((VkCommandBuffer)ctx); }   /* the next command reuses the slices */
/* dispatch_bound's dispatch for a shader with a spill line (its pipeline bound, its set bound by bind_stage). */
static void spill_dispatch(VkCommandBuffer cb, vk_shader *sh, const uint32_t grid[3], VkBuffer ind, VkDeviceSize ind_off) {
    static const vk_spill_ops ops = {spill_cmd, spill_cmd_barrier};
    uint32_t k = spill_k(sh); uint64_t n = 1;
    g_spill.dispatches++;
    if (sh->spill_barrier == VK_SPILL_BARRIER_REWRITTEN) g_spill.bexit++;
    if (ind) {   /* the counts are on the GPU: one command, slices modulo K (P2-spill.md 5.3.8) */
        vkCmdDispatchIndirect(cb, ind, ind_off);
        spill_feedback(cb, sh, ind, ind_off);
        g_spill.indirect++;
    } else {
        g_spill.direct++;
        n = vk_spill_run_direct(grid, k, g_spill.chunk_max, &ops, cb);
        if (!n) {
            if (!(sh->spill_said & 4)) {
                sh->spill_said |= 4;
                LOGV("【红】[spill] %.16s: grid %ux%ux%u would take %llu commands of %u slices (over TOTK_OHOS_SPILL_CHUNK_MAX=%u): dispatched whole, the slices shared modulo %u",
                     sh->key, grid[0], grid[1], grid[2], (unsigned long long)vk_spill_commands(grid[0], grid[1], grid[2], k), k, g_spill.chunk_max, k);
            }
            vkCmdDispatch(cb, grid[0], grid[1], grid[2]);
            g_spill.whole++;
        } else if (n > 1) { g_spill.chunked++; g_spill.commands += n; }
    }
    if (!(sh->spill_said & 8)) {
        sh->spill_said |= 8;
        LOGV("[spill] first %.16s grid %ux%ux%u %s chunks %llu K=%u slice=%u", sh->key, grid[0], grid[1], grid[2], ind ? "indirect" : "direct", (unsigned long long)n, k, sh->spill_slice);
    }
    spill_report();
}
