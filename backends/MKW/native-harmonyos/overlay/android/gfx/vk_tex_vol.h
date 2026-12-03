/* Mario Kart World (docs/design/P6-perf-plan.md C2): TOTK_OHOS_TEX_VOL_DECAY, ported from Tears of the Kingdom
   (NativeGames-harmonyos overlay/android/gfx/vk_res.c tex_vol_decay / tex_content_changed, 2026-11-15; its frontend sets
   150). vk_res.c's tex_content_changed decides with these whether a texture of an untracked CPU pool is hashed in this
   check; tools/sparse_selftest/t_tex_vol.c runs them on the host.

   The rule before it (and with TOTK_OHOS_TEX_VOL_DECAY unset or 0, the same): a texture is hashed at most once a frame,
   on a game flush over it, on its audit frame (once per TOTK_OHOS_TEX_AUDIT frames, staggered by serial), and on every
   frame once it changed ("volatile", for good). With TOTK_OHOS_TEX_VOL_DECAY=<frames>:
   - a volatile texture whose hash matched <frames> or more frames after its last change goes back to the audit; a later
     change is found by the audit (up to TOTK_OHOS_TEX_AUDIT frames late, or at the next flush) and makes it volatile again;
   - a texture not hashed for 2 audit periods is hashed at its next check ("catch-up"): one used only on some frames could
     miss its staggered audit frame for good, and a decayed texture is one known to change. */
#pragma once
#include <stdint.h>
#include <stdlib.h>

/* Why a texture is hashed in this check. TEX_VOL_CATCHUP only with the decay on. */
enum { TEX_VOL_SKIP = -1, TEX_VOL_AUDIT, TEX_VOL_VOLATILE, TEX_VOL_FLUSH, TEX_VOL_CATCHUP, TEX_VOL_CAUSES };

/* TOTK_OHOS_TEX_VOL_DECAY's value in frames; unset, empty, not a number or negative: 0 (never). */
static inline unsigned tex_vol_decay_parse(const char *e) {
    long n = e && *e ? strtol(e, NULL, 10) : 0;
    return n <= 0 ? 0u : n > 0x7fffffffL ? 0x7fffffffu : (unsigned)n;
}

/* The cause of hashing a texture checked in frame fr, or TEX_VOL_SKIP.
   cframe: the frame it was last hashed in (0: none since its baseline); serial: staggers the audit frames; cvol: it
   changed and has not decayed; flushed: a game flush overlapped it since the last check; hash_all:
   TOTK_OHOS_TEX_CHECK=hash; period: TOTK_OHOS_TEX_AUDIT (>= 1); decay: TOTK_OHOS_TEX_VOL_DECAY (0: the rule before it). */
static inline int tex_vol_cause(uint64_t fr, uint64_t cframe, uint64_t serial, int cvol, int flushed, int hash_all,
                                unsigned period, unsigned decay) {
    int audit = cframe != fr && (fr + serial) % period == 0;
    int catchup = !audit && decay && cframe != fr && fr - cframe >= 2ull * period;
    if (!flushed && !audit && !catchup && (cframe == fr || (!cvol && !hash_all))) return TEX_VOL_SKIP;
    return flushed ? TEX_VOL_FLUSH : cvol || hash_all ? TEX_VOL_VOLATILE : audit ? TEX_VOL_AUDIT : TEX_VOL_CATCHUP;
}

/* After a hash in frame fr that matched the last one: 1 when the volatile texture goes back to the audit (its last
   change, in frame cchanged, lies decay frames or more before fr). */
static inline int tex_vol_decays(uint64_t fr, uint64_t cchanged, int cvol, unsigned decay) {
    return cvol && decay && fr - cchanged >= decay;
}

/* TOTK_OHOS_TEX_VOL_PIN (default on; docs/design/Q-ui-text-2026-12-01.md): a texture the CPU draws with plain stores and no
   flush announces, pitch-linear (NVN_TEXTURE_FLAGS_LINEAR 0x10 or LINEAR_RENDER_TARGET 0x40) in a CPU_UNCACHED (0x2) pool:
   Mario Kart World's 1024x8192 R8 glyph atlas. The game renders some text once into a cached layer (the pause menu's
   quit dialog, 1050x400): a glyph written in the frame that render samples it must be on the GPU by then, or the layer
   keeps the slot's old glyph (or nothing) for as long as the dialog shows. So such a texture is hashed at every check
   (vk_res.c checks once per submission that uses it), even twice in a frame, and never goes back to the audit.
   on: the switch's value. */
static inline int tex_vol_pinned(unsigned pool_flags, unsigned tex_flags, int on) {
    return on && (pool_flags & 0x2u) && (tex_flags & 0x50u);
}
/* tex_vol_cause with the pin: a pinned texture is hashed at every check (a flush still counts as the cause). */
static inline int tex_vol_cause_pin(uint64_t fr, uint64_t cframe, uint64_t serial, int cvol, int flushed, int hash_all,
                                    unsigned period, unsigned decay, int pinned) {
    if (pinned) return flushed ? TEX_VOL_FLUSH : TEX_VOL_VOLATILE;
    return tex_vol_cause(fr, cframe, serial, cvol, flushed, hash_all, period, decay);
}
/* tex_vol_decays with the pin: a pinned texture never goes back to the audit. */
static inline int tex_vol_decays_pin(uint64_t fr, uint64_t cchanged, int cvol, unsigned decay, int pinned) {
    return !pinned && tex_vol_decays(fr, cchanged, cvol, decay);
}
