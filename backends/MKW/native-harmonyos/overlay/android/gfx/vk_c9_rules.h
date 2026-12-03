/* P6 C9 (docs/design/P6-C9-bind-worker.md 4.1-4.4): the rules both sides of the bind-worker split follow, in one place.
   The walker (vk_draw.c, vk_draw_c9.inc) decides per binding whether to freeze only raw values; a recording worker
   (vk_record.c rec_resolve) turns them into the descriptor the walker would have bound at that point of the stream.
   Pure logic: no Vulkan calls, no globals. Include after the Vulkan headers and vk_record_snaps.h. Mario Kart World only.

   Raw values in vk_record_descriptor (vk_record.h):
     uniform  type UNIFORM_BUFFER, b.buffer VK_NULL_HANDLE, raw.address != 0, raw.size the binding's size (may be 0), on a
              draw whose c9 has VK_C9_UBO, and only where the draw's frozen spans resolve raw.address (the walker never
              leaves a uniform unresolved otherwise: vk_draw.c ubo_desc either resolves it or leaves all zeros, which the
              worker binds as its zero buffer);
     sampler  type SAMPLER or COMBINED_IMAGE_SAMPLER, raw.address = VK_REC_RAW_SAMPLER | sid (low 32 bits, as vk_draw.c's
              (int) cast of the handle took it), on a draw whose c9 has VK_C9_SAMP; b / raw are not in those types'
              template entries (vk_record_template points them at i). */
#pragma once
#include <stdint.h>

enum { VK_C9_UBO = 1u, VK_C9_SAMP = 2u, VK_C9_REUSE = 4u, VK_C9_KINDS = 7u };
#define VK_REC_RAW_SAMPLER (UINT64_C(0xC9) << 56)
static inline uint64_t vk_c9_sampler_raw(int sid) { return VK_REC_RAW_SAMPLER | (uint32_t)sid; }
static inline int vk_c9_is_sampler_raw(uint64_t address) { return (address >> 56) == 0xC9; }
static inline int vk_c9_sampler_sid(uint64_t address) { return (int)(uint32_t)address; }

/* 4.1: what the walker may defer at this stage. kinds: the launch kinds (TOTK_VK_REC_BIND_KINDS, VK_C9_REUSE is the worker's
   own); every other argument is a reason to keep the walker's own resolution (it registers or copies there). */
static inline unsigned vk_c9_gate(unsigned kinds, int latched, int open, int stats, int lag, int protect, int fg_extract,
                                  int inflight, int have_snaps) {
    if (latched || !open || stats || lag || protect || fg_extract || inflight) return 0;
    unsigned g = kinds & (VK_C9_UBO | VK_C9_SAMP);
    if (!have_snaps) g &= ~VK_C9_UBO;
    return g;
}

/* 4.3 c9_uniform: why a uniform binding stays on the walker */
enum { C9_KEEP_UNALIGNED, C9_KEEP_BIAS, C9_KEEP_DIRTY, C9_KEEP_FROZEN, C9_KEEP_N };
/* The walker's range for a uniform of `size` (vk_draw.c record_stage_impl: MINV(size ? size : 0x10000, maxUBR)). */
static inline uint64_t vk_c9_uniform_range(uint64_t size, uint64_t max_range) {
    uint64_t r = size ? size : 0x10000; return r < max_range ? r : max_range;
}
/* address != 0 (a zero address stays all zeros). bias_ok: the frozen spans' offsets keep `align` (vk_record_c9_nv
   spans_aligned, once per stage); clean: the walker's page map (nvn_vk.c, vk_ub_clean.h); frozen: the draw's frozen spans
   resolve the address (vk_record_resolve; review of C9: the worker reads frozen inputs only, so an address only the live
   lookup finds, a lazily backed unit or a pool registered since the freeze, stays on the walker). 1: freeze raw values. */
static inline int vk_c9_uniform_defer(uint64_t address, uint64_t size, uint64_t align, uint64_t max_range, int bias_ok,
                                      int (*clean)(uint64_t address, uint64_t size), int (*frozen)(uint64_t address), unsigned *keep) {
    if (align && address % align) { *keep = C9_KEEP_UNALIGNED; return 0; }
    if (!bias_ok) { *keep = C9_KEEP_BIAS; return 0; }
    if (!clean(address, vk_c9_uniform_range(size, max_range))) { *keep = C9_KEEP_DIRTY; return 0; }
    if (!frozen(address)) { *keep = C9_KEEP_FROZEN; return 0; }
    return 1;
}

/* 4.4: the worker's resolution of a deferred uniform, rule by rule what vk_draw.c's walker would have bound at the freeze
   for a clean, aligned range the frozen spans resolve (no lag capture, protection, extraction or in-flight sampling: the gate):
     vk_ub_snapshot_descriptor(a, R)        a live snapshot holding [a, a+R)        -> {snapshot, R}
     ubo_desc: vk_resolve_for(a, 1)         the pool (the walker made sure the frozen spans hold a: the same span)
       vk_ub_rename(a, n), n = min(R, avail): a snapshot holding the shorter [a, a+n) -> {snapshot, n}
       else the pool's own bytes             {buffer, offset, min(size or maxUBR, avail)}
     resolved nowhere                        all zeros -> the worker's zero buffer (cannot happen after the walker's check)
   frozen: the draw's frozen spans (the caller's hints); it returns buffer, offset and the bytes available from a. No live
   lookup: a worker never refreshes from live globals or takes the pool lock (nvn_vk.c's rule for recorder snapshots). */
enum { C9_U_SNAPSHOT, C9_U_POOL, C9_U_POOL_SNAPSHOT, C9_U_ZERO, C9_U_N };
typedef int (*vk_c9_lookup)(void *ctx, uint64_t address, VkBuffer *buffer, uint64_t *offset, uint64_t *available);
typedef int (*vk_c9_snaps_find)(const vk_record_snaps *snaps, uint64_t address, uint64_t size, VkDescriptorBufferInfo *out);
static inline unsigned vk_c9_uniform_resolve(const vk_record_snaps *snaps, uint64_t address, uint64_t size, uint64_t max_range,
                                             vk_c9_snaps_find find, vk_c9_lookup frozen, void *ctx, VkDescriptorBufferInfo *out) {
    uint64_t range = vk_c9_uniform_range(size, max_range);
    if (find(snaps, address, range, out)) return C9_U_SNAPSHOT;
    VkBuffer buffer; uint64_t offset, available;
    if (!frozen(ctx, address, &buffer, &offset, &available)) return C9_U_ZERO;
    uint64_t n = range < available ? range : available;
    if (n < range && find(snaps, address, n, out)) return C9_U_POOL_SNAPSHOT;   /* before ubo_desc's alignment copy, as there */
    uint64_t s = !size || size > max_range ? max_range : size;
    out->buffer = buffer; out->offset = offset; out->range = s < available ? s : available;
    return C9_U_POOL;
}
