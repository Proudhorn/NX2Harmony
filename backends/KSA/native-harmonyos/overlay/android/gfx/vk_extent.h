/* vk_extent.h -- Mario Kart World (review of the mkw-boot7-p3 fix): which bytes of a texture's storage vk_res.c touches in
   a write-back landing and a CPU texel access, as pure functions over nvn_tex.h, so that the host test T7
   (tools/sparse_selftest/t_extent.c) runs the code vk_res.c runs. hle_nvn.c host_extent sets tex_t.L.size to the bytes
   the host may touch: a texture's texels (a sparse texture's 64 KiB layer padding after its last layer goes), no further
   than its pool's end. vk_res.c includes this under TOTK_GAME_MKW only. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "nvn_tex.h"

/* The end of level `level` in its layer, from the layer's start, for a write-back landing (vk_res.c wb_land_inner): the
   next level's offset, also for the last level landed. The Android port's file takes the layer's end there, and a sparse
   texture's last layer ends in 64 KiB of padding past L.size (and maybe past its pool): the IDLE landing took dirty
   ownership of that span (nvn_dirty_gpu_write_try_begin then sees a range past the tracked pool and lands without owning
   it). nvn_deswizzle.c move() writes a level's GOBs up to exactly this offset (T7.1, T7.6). Pitch storage and buffers:
   the one level fills the layer. */
static inline uint64_t vk_ext_level_end(const nvn_texdesc *d, uint64_t layer_size, unsigned level) {
    return nvn_tex_is_linear(d) || d->target == 10 ? layer_size : nvn_tex_level_offset(d, level + 1);
}
/* The bytes a CPU texel access (vk_res.c pool_texels) of level `level`, layers [first, first + n) can touch, [*lo, *hi):
   from the level's start in the first layer to its end in the last. The region engine and the whole-level fallback stay
   inside; a 3D texture's level holds all its slices (first 0, n 1). */
static inline void vk_ext_texel_span(const nvn_texdesc *d, uint64_t layer_size, unsigned level, unsigned first, unsigned n,
                                     uint64_t *lo, uint64_t *hi) {
    uint64_t a = nvn_tex_is_linear(d) || d->target == 10 ? 0 : nvn_tex_level_offset(d, level);
    if (!n) n = 1;
    *lo = (uint64_t)first * layer_size + a;
    *hi = (uint64_t)(first + n - 1) * layer_size + vk_ext_level_end(d, layer_size, level);
}
/* What a write into a copy changed goes back, nothing else: the bytes of `now` that differ from `before` are stored at
   `dst` (n bytes each, the same offsets). A CPU write by another thread elsewhere in the span between the copy and this
   stays. Returns the bytes stored. */
static inline size_t vk_ext_copy_changed(uint8_t *dst, const uint8_t *now, const uint8_t *before, size_t n) {
    size_t stored = 0;
    for (size_t i = 0; i < n; i += 64) {
        size_t c = n - i < 64 ? n - i : 64;
        if (!memcmp(now + i, before + i, c)) continue;
        for (size_t j = i; j < i + c; j++) if (now[j] != before[j]) { dst[j] = now[j]; stored++; }
    }
    return stored;
}
