/* Mario Kart World, P10 2.4 TOTK_OHOS_PRESENT=direct (docs/design/P10-gpu-cost-2026-12-01.md 2.4 and 6.3; the GPU
   track's design and its review, 2026-12-01). vk_draw.c's present_window (mtl_present's window copy path) uses these
   for its present-copy block; tools/sparse_selftest/t_present_direct.c (T13) runs them on the host,
   t_present_direct_gpu.c (T13.g) on lavapipe.

   Today's present-copy (switch off): clear the whole window-sized image g_pimg black (2848x1320 in a race, 15 MB), blit
   the SGSR1 result 1:1 (LINEAR) into the fitted rectangle, draw the overlay panel at the window's corner, copy all of
   g_pimg into the presenter buffer: about 70 MB of traffic, 1.67 ms (1.50-1.92) of GPU time in mkw-gprof1.
   Direct: SGSR1 already wrote this slot's picture at the fitted size (vk_post_run's output is dw x dh), so it is copied
   straight into the fitted rectangle of the presenter buffer (bufferOffset (dy*ow+dx)*4, bufferRowLength = the window
   width), about 25 MB. The black borders are filled once per presenter buffer and geometry: the buffer is kept across
   frames (pres_alloc) and the CPU only reads it (the presenter's copy into the window, the white-frame and flicker
   checks), so borders written once stay. Anything else that writes the whole buffer (the copy path of a frame that
   cannot go direct, a generated frame, a new buffer) forgets the geometry, and the next direct frame fills again.
   The overlay panel is drawn into the SGSR1 image (the picture's corner, not the window's) when the switch is on.

   Header-only and free of Vulkan types so the host test can include it. */
#pragma once
#include <stdint.h>
#include <string.h>

/* TOTK_OHOS_PRESENT's value: "direct" turns it on; unset, empty or anything else: off (today's present-copy). */
static inline int vk_present_direct_parse(const char *e) {
    return e && !strcmp(e, "direct");
}

/* Why a frame takes the copy path with the switch on (counted for the 300-frame line), or VK_PD_DIRECT. The order is
   the order of the checks; the first that fails is the reason. */
enum {
    VK_PD_DIRECT,      /* direct */
    VK_PD_NO_POST,     /* no post result this frame (post off, or vk_post_run refused) */
    VK_PD_NOT_SGSR,    /* the result is not this slot's SGSR1 image written by vk_post_run this frame (FSR1, XEngine,
                          a native-UI game texture): those have no TRANSFER_DST for the overlay, or are game data */
    VK_PD_FRAMEGEN,    /* frame generation on: generated frames share the presenter buffers and the post slots */
    VK_PD_NATIVE_UI,   /* native UI: not measured with this path (off in Mario Kart World's runs) */
    VK_PD_FORMAT,      /* the result's format is not the presenter's (RGBA8 UNORM / SRGB as the game image) */
    VK_PD_SIZE,        /* a crop, a scaled picture or a rectangle outside the window: the blit is not a 1:1 copy */
    VK_PD_REASONS
};
static inline int vk_present_direct_reason(int post, int sgsr, int framegen, int native_ui, int format_ok, int fits) {
    if (!post) return VK_PD_NO_POST;
    if (!sgsr) return VK_PD_NOT_SGSR;
    if (framegen) return VK_PD_FRAMEGEN;
    if (native_ui) return VK_PD_NATIVE_UI;
    if (!format_ok) return VK_PD_FORMAT;
    if (!fits) return VK_PD_SIZE;
    return VK_PD_DIRECT;
}

/* 1 when today's blit would be a plain copy of the whole post image into the fitted rectangle, inside the window:
   the crop starts at the origin and is the whole image, the image is exactly the rectangle (no scaling), the rectangle
   is not empty and lies within the ow x oh window. (cx, cy, w, h): the blit's source rectangle after vk_post_run;
   img_w x img_h: the post image; (dx, dy, dw, dh): the fitted rectangle; ow x oh: the window (the presenter buffer). */
static inline int vk_present_direct_fits(int32_t cx, int32_t cy, uint32_t w, uint32_t h, uint32_t img_w, uint32_t img_h,
                                         int32_t dx, int32_t dy, int32_t dw, int32_t dh, uint32_t ow, uint32_t oh) {
    if (cx || cy || dw <= 0 || dh <= 0 || dx < 0 || dy < 0 || !ow || !oh) return 0;
    if (w != (uint32_t)dw || h != (uint32_t)dh || img_w != (uint32_t)dw || img_h != (uint32_t)dh) return 0;
    return (uint64_t)(uint32_t)dx + (uint32_t)dw <= ow && (uint64_t)(uint32_t)dy + (uint32_t)dh <= oh;
}

/* The vkCmdCopyImageToBuffer region of the picture (the post image's whole extent) into the presenter buffer, which is
   laid out as the window: row y of the window at byte y*ow*4. Only for a geometry vk_present_direct_fits accepted; the
   last byte written is then at most ow*oh*4. */
typedef struct { uint64_t offset; uint32_t row_length, image_height, w, h; } vk_present_direct_region;
static inline vk_present_direct_region vk_present_direct_copy(int32_t dx, int32_t dy, uint32_t dw, uint32_t dh, uint32_t ow, uint32_t oh) {
    vk_present_direct_region r = {((uint64_t)(uint32_t)dy * ow + (uint32_t)dx) * 4, ow, oh, dw, dh};
    return r;
}
/* One past the last byte the region writes. */
static inline uint64_t vk_present_direct_end(const vk_present_direct_region *r) {
    return r->w && r->h ? r->offset + ((uint64_t)(r->h - 1) * r->row_length + r->w) * 4 : r->offset;
}

/* 1 when the fitted rectangle leaves borders in the window. */
static inline int vk_present_direct_border(uint32_t dw, uint32_t dh, uint32_t ow, uint32_t oh) {
    return dw < ow || dh < oh;
}

/* The geometry a presenter buffer's borders were last filled black for. valid 0: unknown (never filled, or a frame
   since wrote the whole buffer another way: the copy path, a generated frame, a new buffer). buf: the VkBuffer handle
   (a handle value can come back after a destroy, so pres_alloc also clears the key when it makes a new buffer). */
typedef struct { uint32_t ow, oh, dw, dh; int32_t dx, dy; uint64_t buf; int valid; } vk_present_direct_key;
static inline vk_present_direct_key vk_present_direct_key_make(uint32_t ow, uint32_t oh, int32_t dx, int32_t dy,
                                                               uint32_t dw, uint32_t dh, uint64_t buf) {
    vk_present_direct_key k = {ow, oh, dw, dh, dx, dy, buf, 1};
    return k;
}
static inline void vk_present_direct_key_clear(vk_present_direct_key *k) {
    memset(k, 0, sizeof *k);
}
static inline int vk_present_direct_key_same(const vk_present_direct_key *a, const vk_present_direct_key *b) {
    return a->valid && b->valid && a->ow == b->ow && a->oh == b->oh && a->dw == b->dw && a->dh == b->dh &&
           a->dx == b->dx && a->dy == b->dy && a->buf == b->buf;
}
/* 1 when this direct frame must fill the buffer black first: it has borders and they were not filled for exactly
   this geometry and buffer. Without borders the picture copy writes every byte of the window. */
static inline int vk_present_direct_need_fill(const vk_present_direct_key *have, const vk_present_direct_key *now) {
    return vk_present_direct_border(now->dw, now->dh, now->ow, now->oh) && !vk_present_direct_key_same(have, now);
}
