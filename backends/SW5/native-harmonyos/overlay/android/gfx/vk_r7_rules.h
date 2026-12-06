/* P8 R7 (docs/design/p8-third/R7.md 2.3): the delta freeze's rules in one place. A frozen stage that misses the freeze
   memo while the slot holds the same shader's last freeze of this chunk (same seal serial, stage, registry, samplers,
   spans, size, C9 inputs, texture identity revision) may take the elements of a binding whose value (vk_draw.c
   record_binding_of) did not change from that freeze instead of resolving them again, when the binding is of a copyable
   class: sampled textures (SAMPLED_IMAGE / COMBINED_IMAGE_SAMPLER of kind RB_TEX / RB_TEXSAMP, not written) and plain
   samplers (SAMPLER of kind RB_SAMP). Everything else (uniforms with their C9 decision, storage, generated blocks, push
   constants, texel buffers, storage images) is resolved as before.
   Pure logic: no Vulkan calls, no globals. Include after vk_int.h (RB_*) and vk_record_snaps.h (vk_c9_rules.h's needs).
   Mario Kart World only (vk_draw.c's MKW block; tools/rec_selftest t_r7_units.c, t_vkrecord_q1.c, t_r7_walk). */
#pragma once
#include <stdint.h>
#include <string.h>
#include "vk_c9_rules.h"   /* VK_C9_SAMP */

/* 1: a copyable class (2.3): its elements' bytes are a function of the binding's value and of what the R7 domain holds fixed */
static inline int vk_r7_copyable(unsigned dtype, unsigned kind, unsigned rw) {
    if (rw) return 0;
    if (dtype == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || dtype == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) return kind == RB_TEX || kind == RB_TEXSAMP;
    if (dtype == VK_DESCRIPTOR_TYPE_SAMPLER) return kind == RB_SAMP;
    return 0;
}
/* the C9 bits a copied element of this type carries, as the walk would have set them (vk_draw.c record_stage_impl: every
   SAMPLER and COMBINED_IMAGE_SAMPLER element under a gate with VK_C9_SAMP leaves its sampler id raw; a SAMPLED_IMAGE none) */
static inline unsigned vk_r7_bits(unsigned dtype, unsigned gate) {
    return (gate & VK_C9_SAMP) && (dtype == VK_DESCRIPTOR_TYPE_SAMPLER || dtype == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) ? VK_C9_SAMP : 0;
}
/* the keep mask: one bit per binding, 256 bindings at most */
enum { VK_R7_MAX_BINDINGS = 256 };
static inline int vk_r7_kept(const uint64_t keep[4], unsigned i) { return i < VK_R7_MAX_BINDINGS && (keep[i >> 6] >> (i & 63) & 1); }
static inline void vk_r7_keep(uint64_t keep[4], unsigned i) { if (i < VK_R7_MAX_BINDINGS) keep[i >> 6] |= UINT64_C(1) << (i & 63); }
/* A whole stage at once (the host tests' walk; vk_draw.c copies inside its own element loop, the same way): binding i has
   counts[i] elements of type dtypes[i], laid out one after another, `elem` bytes each; the elements of the kept bindings
   are copied byte for byte (padding included: the walk's descriptors are zero-filled before they are written, and the
   recorder's set cache hashes them word by word), the others are left alone. Returns the C9 bits of the copied elements;
   *copied (if not NULL) counts them. */
static inline unsigned vk_r7_apply(void *dst, const void *src, size_t elem, const uint32_t *counts, const uint32_t *dtypes, unsigned nb,
                                   const uint64_t keep[4], unsigned gate, uint64_t *copied) {
    unsigned bits = 0; size_t k = 0;
    for (unsigned i = 0; i < nb; k += counts[i], i++) {
        if (!vk_r7_kept(keep, i) || !counts[i]) continue;
        memcpy((char *)dst + k * elem, (const char *)src + k * elem, counts[i] * elem);
        bits |= vk_r7_bits(dtypes[i], gate);
        if (copied) *copied += counts[i];
    }
    return bits;
}
