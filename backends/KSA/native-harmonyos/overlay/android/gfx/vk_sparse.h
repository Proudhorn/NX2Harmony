/* vk_sparse.h -- Vulkan native sparse images for the textures of SPARSE NVN virtual pools (Mario Kart World, P3 phase 1).

   Design: docs/design/P3-sparse-memory.md 6.3.6 (where the route is chosen), 6.3.9 (ASTC arrays: RESIDENCY + ALIASED,
   zero page, tail, binding), 6.4 (RGBA8 SNORM render targets: RT-F1 UNORM storage + SNORM view, RT-D1 aliased device
   pages), 6.6.3 layer 1 (mapping-driven uploads); plan: docs/design/P3-phase1-plan.md. The NVN side it reads is
   third_party/d2r_gfx/gfx/nvn/nvn_sparse.h. vk_sparse.c implements this; it is compiled for mkw917504 only
   (build_ohos.py adds it to that version's backend list), and vk_res.c / nvn_vk.c include this header and call it only
   inside #ifdef TOTK_GAME_MKW.

   Self-contained for the host tests: vk_sparse.c defines VK_NO_PROTOTYPES and calls Vulkan through its own table, resolved
   at vk_sparse_init from the entry points in vk_sparse_env; it needs nothing of vk_int.h. The lavapipe tests
   (native-harmonyos/tools/sparse_selftest) link it with nvn_sparse.c and a small host environment.

   What a native sparse image is.
   - One VkImage per NVN texture storage (pool, offset, shape, format class), shared by every texture object over it
     (vk_res registers it under a stor_key whose fcls is VK_SP_STOR_FCLS: block-compressed storage is otherwise one image
     per serial). Flags SPARSE_BINDING | SPARSE_RESIDENCY | SPARSE_ALIASED; no memory of its own.
   - Each NVN 64 KiB tile of a tiled level is one Vulkan sparse block of the image (the NVN tile and the Vulkan standard
     block have the same texel shape: ASTC 8x8 512x512, RGBA8 128x128, R8 256x256, S1 sparse_fmt.csv:2-14). A place
     (layer, level, block) is bound to one 64 KiB device page:
       WHOLE tile   -> the shared page of (physical memory key, format class): every place of that memory binds the same
                       page, so a GPU write through one place shows at the others, as on hardware (S1 sparse_alias.csv);
       SCATTER / PARTIAL / EDGE tile -> a page of the place's own, content gathered through the page table;
       UNMAPPED     -> the zero page of the format class (TOTK_OHOS_SPARSE_ZERO=all: every place from creation; =unmap:
                       only places the game unmapped), since residencyNonResidentStrict is false and 0x3B answers 1;
       the mip tail -> the image's SINGLE_MIPTAIL region bound whole to memory of the image's own at creation; a layer's
                       tail levels are uploaded when its NVN tail page changes (6.3.9 "tail"). A driver whose Vulkan tail
                       starts after NVN's (lavapipe: no tail at all) gets the levels between bound as blocks of that same
                       private memory ("tail blocks"); one starting before NVN's last tiled level is not native.
   - Device pages are cut from 64 MiB VkDeviceMemory blocks of the sparse images' memory type (0x3 on SGU-AL10: device
     local + host visible), taken from the fullest block first; a block is freed only when all its pages are free (bound
     memory counts toward GL until freed, S1 totk-native.log:140).
   - Content (phase 1: mapping-driven, 6.6.3 layer 1): a newly bound place whose physical pages are CPU-readable and whose
     page the GPU has not drawn is uploaded (deswizzled on the host, vkCmdCopyBufferToImage in the submission's pre command
     buffer). A shared page another place already holds is reused when its 128-bit hash is unchanged. Physical pages of
     CPU_NO_ACCESS pools are never read; their content comes only from GPU writes (copies, clears, attachments), which
     land in the shared device page and mark it drawn.
   - A drawn page stays while its physical pool lives even with no place mapping it (NO:114); others go back once the GPU
     is past the last submission that used them.
   - Images stay in VK_IMAGE_LAYOUT_GENERAL. The one UNDEFINED -> GENERAL transition of a new image runs in an init
     submission queued before the first bind batch that touches it, while the image has no page bound, so it can discard
     nothing another image wrote into a shared page (6.4.3: no UNDEFINED transitions on aliased content).
   - Binds of the places a submission's syncs changed are queued right before that submission (vk_sparse_queue): one
     vkQueueBindSparse on the submission queue that the submission waits for (bind timeline); a batch that unbinds or
     rebinds a place that held a real page also waits for the previous submission (submission timeline), since a bind
     without a semaphore does not wait for earlier work (S1 sparse_interleave.csv:2-7). Each bind costs 14.6-18.8 us
     (S1 sparse_bind.csv:3-4); the second queue / bind thread of 6.4.3 is phase 2 (6.10 item 14 not run).

   Threads and locks. Everything except vk_sparse_queue runs on the recording thread under the recording lock (vk_res's
   g_tex_mu may be held); vk_sparse_queue runs on the queue caller (walker or async submit worker) in slot order;
   mtl_sparse_phys_gone / mtl_sparse_vpool_gone (nvn_sparse.h) come from game threads. One internal mutex (g_sp_mu)
   orders them; lock order: g_tex_mu -> g_sp_mu -> nvn_sparse locks. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>   /* vk_sparse.c defines VK_NO_PROTOTYPES first; the backend's vk_load.h does too */
#include "nvn_sparse.h"

/* ---------- environment (the backend's, or a host test's) ---------- */
typedef struct vk_sparse_env {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;                 /* binds and init submissions; phase 1: the submission queue (V.queue), used only by the queue caller */
    uint32_t queue_family;         /* must have VK_QUEUE_SPARSE_BINDING_BIT (SGU-AL10: family 0, flags 0x1f) */
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkGetDeviceProcAddr get_device_proc;
    /* device memory with the backend's accounting (nvn_vk.c vk_memory_allocate / vk_memory_release, purpose VK_MEMORY_SPARSE) */
    VkResult (*alloc)(const VkMemoryAllocateInfo *info, VkDeviceMemory *mem);
    void (*release)(VkDeviceMemory mem);
    /* the submission being recorded: host-visible staging alive until it completes (vk_transient) and the command buffer that
       runs before the game's commands (vk_pre_cb), where uploads go */
    void *(*stage)(size_t size, size_t align, VkBuffer *buf, VkDeviceSize *off);
    VkCommandBuffer (*pre_cb)(void);
    uint64_t (*recording)(void);   /* serial of the submission being recorded (mtl_last_fence() + 1): what is released now retires after it */
    int (*completed)(uint64_t serial);   /* the GPU is past that submission (mtl_wait(serial, 0)) */
    void (*log)(int red, const char *fmt, ...);   /* "[nvn-vk] [sparse] ..."; red: the 【红】 prefix, rate-limited by the caller */
    /* optional (NULL: not reported): the backend's live image memory (image blocks + dedicated images) and all its Vulkan
       memory, for the periodic "[sparse] memory" line that is compared with the GPU_LEAK_KILL line on the device */
    void (*memory)(uint64_t *image_bytes, uint64_t *total_bytes);
    /* optional: the numbers of the system's GPU_LEAK_KILL check, KiB: kib[0] this process's GL and kib[1] its Graph (HiDebug),
       kib[2] GpuTotalUsed and kib[3] MemTotal (/proc/meminfo); 0 when unknown. Cached (a monitor thread reads them; the call
       never blocks): the memory line shows them, to tell on the device whether bound aliased zero pages count once or per
       binding (review of P3 phase 1: first run TOTK_OHOS_SPARSE_ZERO=unmap, then all). The zero-page guard switches to
       unmap by itself when GL outgrows the Vulkan memory after the first large zero-page batch; vk_sparse_fallback_take
       makes no whole render target that would bring GL past 75 % of the kill line (review of the boot7 fix) */
    int (*gpu_memory)(uint64_t kib[4]);
    /* optional (review of the boot8 fix): the guest's mappings for the memory line: v[0] patches in the table (vk_guest_map.h:
       finalized pools' ranges, each a mapping of its own), v[1] patches made, v[2] views remapped over a native buffer's
       mapping (unmapped first), v[3] the process's mappings (/proc/self/maps lines, 0 not counted yet). NULL: not shown. */
    int (*guest_maps)(uint64_t v[4]);
} vk_sparse_env;

typedef struct vk_sparse_caps {
    int on;                        /* native sparse usable (features, queue family, entry points, TOTK_OHOS_SPARSE_VK != 0) */
    int binding, residency2d, aliased;              /* VkPhysicalDeviceFeatures, enabled at device creation (nvn_vk.c enables every supported feature) */
    int standard2d, aligned_mip, nonresident_strict;   /* VkPhysicalDeviceSparseProperties (SGU-AL10: 1, 0, 0; PROF:640,643-644) */
    VkDeviceSize address_space;    /* sparseAddressSpaceSize as reported (2 GiB on SGU-AL10, not the real limit: S1 totk-native.log:209) */
    VkDeviceSize va_budget;        /* TOTK_OHOS_SPARSE_VA_MB, default 7168 MiB (6.3.9: 8,124 MiB measured, ~0.9 GiB margin) */
    VkDeviceSize va_rt_reserve;    /* TOTK_OHOS_SPARSE_RT_VA_MB, default 1152 MiB (plan 1.3 item 2: 6144^2 x 2 x 4 levels + two
                                      16384^2 R8): kept for render targets, TEX images may not use it */
    VkDeviceSize va_tex_reserve;   /* TOTK_OHOS_SPARSE_TEX_VA_MB, default 5816 MiB (the four ASTC 8x8 terrain arrays, 4 x 1,454):
                                      kept for TEX images, RT images may not use it (review of the boot7 fix: the census asks for
                                      ~2.7 GiB of RT and 5.8 GiB of ASTC; an RT has a whole-image fallback now, an ASTC array none) */
    VkDeviceSize page_size;        /* 65536: the sparse images' alignment must be this (else native sparse is off) */
    uint32_t memory_types;         /* memoryTypeBits common to the sparse images made so far */
    VkDeviceSize pool_cap;         /* TOTK_OHOS_SPARSE_POOL_MB, default 1280 (docs/review/gpu-leak-kill-2026-11-20.md 3.5: phase 1
                                      bound pages, tails included, <= 1,280 MiB): the device page pool never grows past this; a
                                      page it would need is refused red (the place reads the zero page) instead of growing toward
                                      the system's GPU_LEAK_KILL (mkw-p4-boot5-checkpoint: killed at 31 s) */
} vk_sparse_caps;

/* nvn_vk.c mtl_init, right after the device is created (MKW, TOTK_OHOS_SPARSE != 0): resolves the entry points, reads the
   features and sparse properties, creates the bind / submission timeline semaphores and the init command pool. Logs one
   line: caps, budget, switches. Returns caps.on; with 0 every texture keeps a non-native route (vk_sparse_plan). */
int vk_sparse_init(const vk_sparse_env *env);
const vk_sparse_caps *vk_sparse_caps_get(void);

/* ---------- which path a texture of a SPARSE pool takes (6.3.6, 6.4.1) ---------- */
typedef enum {
    VK_SP_ROUTE_NONE = 0,          /* not in a SPARSE pool (or sparse off): vk_res's ordinary path, unchanged */
    VK_SP_ROUTE_TEX,               /* native sparse, sampled: ASTC 2D / 2D array with flag SPARSE and >= TOTK_OHOS_SPARSE_TEX_MIN_MB (64) */
    VK_SP_ROUTE_RT,                /* native sparse, uncompressed 2D / 2D array with flag SPARSE, any size (6.4.1: not by size):
                                      the RGBA8 SNORM 3072^2 / 6144^2 arrays, the 16384^2 R8 target; RGBA8 SNORM stored as UNORM */
    VK_SP_ROUTE_PLACEHOLDER,       /* phase 1 only: BC6H arrays (atlas B is later), and a TEX texture of >= 64 MiB whose native image
                                      could not be made (an RT one only past the whole-RT allowance, vk_sparse_fallback_take): a
                                      small zero image with the texture's layers and format (red once) */
    VK_SP_ROUTE_WHOLE              /* everything else in a SPARSE pool: a whole image as today, its content (when it has CPU content)
                                      read through the page table (nvn_sparse_copy), never through t->mem */
} vk_sp_route;

typedef struct vk_sp_plan {
    vk_sp_route route;
    const char *why;               /* the rule that decided (static text; census line, nvn_sparse_census_texture) */
    nvn_sp_geom geom;              /* TEX / RT: the NVN tile geometry */
    VkFormat format;               /* the image's format: the texture's Vulkan format; the RGBA8 class (UNORM, SRGB, SNORM) is stored
                                      as RGBA8 UNORM whichever texture object of the storage comes first (RT-F1) */
    VkFormat views[3];             /* MUTABLE_FORMAT list: {UNORM, SNORM, SRGB} for the RGBA8 class (every texture object of one
                                      storage shares the image, so the list cannot depend on the first one's format), {UNORM, SRGB}
                                      for ASTC (6.3.9; ASTC with a list untested on the phone: 6.10 item 11,
                                      TOTK_OHOS_SPARSE_ASTC_LIST=0 drops it). vk_sparse_img_create may make the image with less
                                      (vkCreateImage refusing storage or the list): vk_sparse_img_plan has what it was made with */
    uint32_t nviews;               /* 0: not mutable */
    VkFormat texfmt;               /* the texture's own Vulkan format (the pair a retry narrows the list to) */
    VkImageUsageFlags usage;       /* every usage up front (a sparse image is never upgraded: img_upgrade refuses it): TEX sampled +
                                      transfer src/dst; RT also color attachment (UNORM) and storage where the format has them */
    VkImageCreateFlags flags;      /* SPARSE_BINDING | SPARSE_RESIDENCY | SPARSE_ALIASED [| MUTABLE_FORMAT] */
    VkExtent3D extent; uint32_t levels, layers;
    VkExtent3D block;              /* the format's standard sparse block (must equal geom.tw x geom.th x 1) */
    uint8_t fcls;                  /* format class of its device pages (vk_sparse_fmt_class): pages are shared only within one */
    uint8_t want;                  /* the native route the texture asked for (TEX / RT), also when it fell back (vk_sparse_fallback_take) */
    uint64_t va_bytes;             /* virtual size estimate (geom.L.size) for the budget; the image's real size replaces it at creation */
} vk_sp_plan;

/* vk_res.c img_create_usage, when nvn_sparse_mode(t->pool) == NVN_SP_MODE_SPARSE: the route and, for TEX / RT, everything to
   make the image. fmt / ff: the texture's Vulkan format (vk_fmt; E5B9G9R9 for BC6H) and its optimal-tiling features. No
   Vulkan objects, no virtual budget taken; a render target that cannot be native takes its share of the whole-RT
   allowance (vk_sparse_fallback_take). Depth / stencil formats are WHOLE (no page class, and the native path binds colour
   only: review of the boot7 fix, the two D16 shadow arrays). Also writes the census line for the texture (once per shape).
   The device is asked as the probe asked it (vkGetPhysicalDeviceSparseImageFormatProperties2, and ImageFormatProperties2
   with the format list), an entry that names no aspect counts as the colour one (the Maleoon: mkw-boot8 refused every
   format), and a refused plan is tried again narrower (storage, the list, MUTABLE) before giving up; a refusal is one red
   line with the device's answer to every try. */
vk_sp_route vk_sparse_plan(const tex_t *t, VkFormat fmt, VkFormatFeatureFlags ff, vk_sp_plan *out);
/* The stor_key fcls of a native sparse image's storage (vk_res g_by_storage): its own class, apart from every other key. */
#define VK_SP_STOR_FCLS(fcls) (0x5F000000u | (uint32_t)(fcls))

/* ---------- native sparse images ---------- */
typedef struct vk_sp_img vk_sp_img;
/* Makes the image of a TEX / RT plan: takes its virtual budget (each class keeps its reserve: an ASTC image may not use the
   RT reserve, an RT image not the TEX reserve), creates
   it, checks its requirements against the plan (alignment a divisor of 64 KiB, block == NVN tile, mip tail first LOD >=
   geom.tiled (the levels between as tail blocks), no METADATA aspect, size <= the format's maxResourceSize; a per-layer tail
   is bound per layer where SINGLE_MIPTAIL is missing), allocates and queues the binding of its tail memory, and queues its
   init (layout) for the next flush. Binds no place yet: its first sync does.
   NULL on any failure, with the reason logged and nothing left behind; the caller then uses vk_sparse_fallback(plan). */
vk_sp_img *vk_sparse_img_create(const tex_t *t, const vk_sp_plan *p, VkImage *image);
/* The plan the image was made with: p's, with the usage, flags and format list vkCreateImage accepted: it goes down the same
   tries as the device query (vk_sparse_plan: the texture format's own pair, no list (a TEX without MUTABLE), an RT without
   MUTABLE, then all of them without STORAGE) before giving up. */
const vk_sp_plan *vk_sparse_img_plan(const vk_sp_img *s);
/* Why the last vk_sparse_img_create of this thread failed: VK_SP_FAIL_BUDGET (the virtual budget, or the driver out of
   memory for the image or its tail (VK_ERROR_OUT_OF_*_MEMORY: review of the boot8 fix): retried once budget is given back,
   vk_sparse_budget_epoch) or VK_SP_FAIL_OTHER (the driver or the requirements: final). */
enum { VK_SP_FAIL_NONE = 0, VK_SP_FAIL_BUDGET = 1, VK_SP_FAIL_OTHER = 2 };
int vk_sparse_img_failure(void);
/* Virtual bytes a TEX / RT plan needs beyond what its budget has free now (0: it fits), counting what retired images still
   hold until they are collected: vk_res retires unheld native images, least recently used first, to make room. */
uint64_t vk_sparse_budget_short(const vk_sp_plan *p);
/* Counts each time vk_sparse_collect gives virtual budget back (a retired image's VkImage is gone): a texture that fell
   back to a placeholder over the budget tries its native route again when this has moved. */
uint64_t vk_sparse_budget_epoch(void);
/* The image's virtual size (its memory requirements' size) and the submission it was last synced in. */
uint64_t vk_sparse_img_va(const vk_sp_img *s);
uint64_t vk_sparse_img_last_sync(const vk_sp_img *s);
/* The route after vk_sparse_img_create failed: PLACEHOLDER for a texture of >= 64 MiB, else WHOLE. */
vk_sp_route vk_sparse_fallback(const vk_sp_plan *p);
/* The route a TEX / RT texture takes when its native image cannot be made (vk_sparse_plan's checks, or vk_sparse_img_create
   failed, the budget included): vk_sparse_fallback's, except that a render target (p->want RT) that would be a placeholder
   (every draw into it skipped) is WHOLE, an ordinary image as before P3, while the whole-RT allowance has room:
   TOTK_OHOS_SPARSE_RT_WHOLE_MB (default SHARE_MB - POOL_MB = 683, a pair of the 341 MiB targets; 1600 before mkw-boot8, 320 after it) of such storage, counted once per (pool, offset) until its virtual pool is
   finalized, and the system's GL reading (gpu_memory) plus its size under 75 % of the GPU_LEAK_KILL line. Review of the
   boot7 fix: the RG16 8192^2 terrain targets have no sparse residency on the Maleoon (boot7 :2604). The allowance shares
   TOTK_OHOS_SPARSE_SHARE_MB (default POOL_MB + 683 = 1963) with the device page pool's blocks and tails: a whole render target is not made
   on top of a pool that holds the share, and the pool does not grow into what whole render targets hold (mkw-boot8). */
vk_sp_route vk_sparse_fallback_take(const tex_t *t, const vk_sp_plan *p);
/* Brings the image in line with the pool, once per submission (vk_res tex_get_inner0's per-submission check; images are
   shared, so the image remembers the submission it last synced in and returns at once on a second call): reads the pool's
   change log from the image's cursor (the first sync and a log overflow rescan the image's whole range), and for each
   changed place binds / unbinds / rebinds its page (queued for this submission's flush) and records the uploads it needs
   into the pre command buffer. Returns 1 if it queued or recorded anything. */
int vk_sparse_img_sync(vk_sp_img *s, const tex_t *t);
/* The GPU writes the image in the submission being recorded (vk_res tex_mark_gpu_written_inner: attachment, copy or clear
   destination, storage image): every shared page it binds now becomes drawn (coarse, as NO:118 "once a texture is drawn
   into, every slot it maps then counts as drawn"); an RT with zero-page places gets its class's zero page cleared again
   at the end of the slot (vk_sparse_seal, 6.4.3). */
void vk_sparse_img_written(vk_sp_img *s);
/* A copy or clear into region (layer range, level, texel rectangle) of the image (vk_draw copy paths, before recording it):
   1 when the region covers places bound to the zero page (on hardware such writes are dropped; here they would land in the
   shared zero page). Counted and reported (red once per image); the class's zero page is made zero again at the end of the
   submission (RT classes: cleared; ASTC: void-extent blocks copied in again). */
int vk_sparse_img_covers_zero(vk_sp_img *s, uint32_t layer, uint32_t layers, uint32_t level, VkOffset2D at, VkExtent2D size);
/* A draw into a native sparse render target (vk_draw.c draw_inner, once per pass and rectangle; review of the MDI replay /
   snorm8 output: the first real draws into a native sparse colour attachment on the Maleoon): the places of region that
   were never bound (TOTK_OHOS_SPARSE_ZERO=unmap leaves them so; residencyNonResidentStrict is 0 here, so what a write there
   does is the driver's). Counted and reported (red once per image); the return value is that count. Places on the zero page
   are vk_sparse_img_covers_zero's (the caller asks both). */
uint32_t vk_sparse_img_covers_unbound(vk_sp_img *s, uint32_t layer, uint32_t layers, uint32_t level, VkOffset2D at, VkExtent2D size);
/* TOTK_OHOS_SPARSE_RT_UNBOUND: 0 (default) report only; 1 ("skip") such draws are skipped by the caller; 2 ("zero") a render
   target's never-mapped places are bound to the zero page under unmap too (sync_place), so its draws land in the zero page
   (made zero again at the end of the submission) */
int vk_sparse_rt_unbound_mode(void);
/* vk_res retire_img: the image goes (its VkImage is destroyed by vk_res's retire list once the GPU is past it). Its places'
   page references, its tail memory and its budget go back at vk_sparse_collect after that serial. */
void vk_sparse_img_retire(vk_sp_img *s);
/* What the image is, for logs and the [img] dump: route, VA bytes, places bound (shared / private / zero), pages drawn. */
void vk_sparse_img_describe(const vk_sp_img *s, char *buf, size_t n);
/* TOTK_OHOS_FLASH_DUMP (vk_draw.c vk_flash_dump.inc, vk_res.c vk_tex_peek_id): vk_sparse_img_describe read under the lock,
   and in a region of one level and layer (size 0: none) the places it covers, those bound to no page and those bound to the
   zero page. Nothing counted, nothing logged (vk_sparse_img_covers_unbound counts and reports a draw). The tail levels are
   bound whole: no places. What a submission binds takes effect when it is submitted: a copy recorded now reads that. */
void vk_sparse_img_region(vk_sp_img *s, uint32_t layer, uint32_t level, VkOffset2D at, VkExtent2D size, char *buf, size_t n,
                          uint32_t *places, uint32_t *unbound, uint32_t *zero);
/* Its virtual pool was finalized (mtl_sparse_vpool_gone): its pages are released (freed once the GPU is past the submission
   after the one being recorded then), it is never shared again and gives no view from then on (vk_res); vk_res retires it
   once no texture object holds it. Lock-free read. */
int vk_sparse_img_dead(const vk_sp_img *s);

/* ---------- placeholder and whole routes ---------- */
/* PLACEHOLDER: the shape of the small image that stands for the texture: 32 x 32, the texture's layers, levels log2(32) + 1 = 6
   (fewer than the texture's: a view asking for more levels is refused red by vk_tex_view, as today), the texture's Vulkan
   format. vk_res creates it as an ordinary image, clears it to zero in the pre command buffer and never uploads it. */
void vk_sparse_placeholder_shape(const tex_t *t, uint32_t *w, uint32_t *h, uint32_t *levels, uint32_t *layers);
/* WHOLE: the change log touched [t->mem, t->mem + L.size) since *seq (or the ring overflowed): its content must be read again.
   *seq starts at 0 (always "changed" the first time). */
int vk_sparse_whole_changed(const tex_t *t, uint64_t *seq);
/* WHOLE: the texture's storage gathered through the page table (unmapped and CPU_NO_ACCESS pages as 0) into dst (L.size bytes):
   the source upload_inner deswizzles instead of t->mem. Returns the bytes read as 0 (all of them: nothing to upload). */
uint64_t vk_sparse_whole_read(const tex_t *t, void *dst);

/* ---------- submissions ---------- */
typedef struct vk_sp_batch vk_sp_batch;
/* nvn_vk.c slot_submit_inner, under the recording lock, after the last pass and vk_wb_record and before
   vkEndCommandBuffer(s->cb): records the end-of-slot work into main_cb (zero pages an RT pass may have written are cleared
   again, after a full barrier) and takes the binds, tail binds and image inits collected since the previous seal. NULL when
   there are none. The slot keeps it until slot_queue. */
vk_sp_batch *vk_sparse_seal(VkCommandBuffer main_cb);
/* slot_queue, on the queue caller, in slot order, right before the slot's vkQueueSubmit2:
   1. if the batch has new images: vkQueueSubmit2 of the init command buffer (UNDEFINED -> GENERAL of each, while nothing
      is bound to it) signalling the bind timeline's next value;
   2. vkQueueBindSparse of the batch (opaque binds of tails, image binds of places, grouped per image): waits that value if
      step 1 ran, and the submission timeline at the previous slot's value when the batch unbinds or rebinds a place that
      held a real page; signals the bind timeline's next value;
   3. wait[0]: the bind timeline at its latest value (stage ALL_COMMANDS) while that value is not yet seen reached
      (vkGetSemaphoreCounterValue), also for a slot without a batch of its own (a later slot must not overtake binds an
      earlier one waited for); signal[0]: the submission timeline at slot_value once any sparse image exists (every slot
      then signals it, so a later unbinding batch can wait for the slot before it).
   Step 2 is cut into bind infos of at most TOTK_OHOS_SPARSE_BIND_CHUNK binds (default 1024, what the probe bound in one
   call, sparse_bind.csv; 0: one bind info), each waiting for the one before on the bind timeline (one vkQueueBindSparse;
   the waits of step 2 go on the first, the last one's value is what the slot waits for). A step that fails with
   VK_ERROR_OUT_OF_HOST_MEMORY / _DEVICE_MEMORY (nothing was done: the Vulkan spec) is tried once more after
   vkQueueWaitIdle, the binds in bind infos of 64 (review of the boot8 fix: the first native images on the phone).
   b may be NULL (only the signal is filled). Frees b. Returns VK_SUCCESS or the failing call's result (the caller dies as
   for vkQueueSubmit2; the red line before it gives the batch, GL and the Vulkan memory). Logs the batch (binds, places, ms
   in the call) at TOTK_OHOS_SPARSE_LOG >= 1 and when the call takes more than 4 ms. */
VkResult vk_sparse_queue(vk_sp_batch *b, uint64_t slot_value, VkSemaphoreSubmitInfo wait[1], uint32_t *nwait,
                         VkSemaphoreSubmitInfo signal[1], uint32_t *nsignal);
/* vk_res_sweep, after each commit: places, pages, tail memory and budgets whose last submission has completed go back;
   64 MiB blocks with no page in use are freed (keeping TOTK_OHOS_SPARSE_SPARE_BLOCKS, default 1, for churn). */
void vk_sparse_collect(void);

/* ---------- format helpers ---------- */
/* The storage format of a native sparse image of texture format f and its MUTABLE list: RGBA8 UNORM, SRGB and SNORM -> RGBA8
   UNORM with {UNORM, SNORM, SRGB} (RT-F1: SNORM has no colour-attachment support, PROF:2593; one list for the whole class
   because the texture objects of one storage share the image); R8 / RG8 SNORM -> R8 / RG8 UNORM with {UNORM, SNORM} (the
   same for the one- and two-channel SNORM render targets; their UNORM formats stay as they are); ASTC 8x8 UNORM <-> SRGB with
   {UNORM, SRGB}; others themselves with no list. */
VkFormat vk_sparse_storage_format(VkFormat f, VkFormat views[3], uint32_t *nviews);
/* NVN ClearTexture of an RGBA8-class texture stored as RGBA8 UNORM (or an R8 / RG8 SNORM one stored as R8 / RG8 UNORM, the
   first channels), cleared through the UNORM image (vkCmdClearColorImage,
   or a UNORM attachment view): the bytes the texture's format would store, as UNORM values. view: the clear's Vulkan format.
   SNORM: vk_sparse_snorm_clear; SRGB: the colour channels encoded to sRGB (alpha linear), b = round(255 * srgb(v)), out =
   b / 255; UNORM: unchanged. Returns 1 when the value was converted. */
int vk_sparse_rgba8_clear(VkFormat view, const float rgba[4], VkClearColorValue *out);
/* An ASTC clear (vkCmdClearColorImage is not allowed on compressed images, VUID-vkCmdClearColorImage-image-00007): the LDR
   void-extent block of a constant colour, written with buffer-to-image copies. view: the clear's format (ASTC UNORM or
   SRGB: an SRGB clear encodes the colour channels to sRGB first, as hardware would store them). Channels are clamped to
   [0, 1] and stored as UNORM16 (out[8..15], little endian; bytes 0-7 the void-extent header of vk_sparse_zero_fill). */
void vk_sparse_astc_clear_block(VkFormat view, const float rgba[4], uint8_t out[16]);
/* Device page format class: formats whose 64 KiB pages hold the same bytes for the same texels (UNORM / SNORM / SRGB twins
   share one; ASTC 8x8 one; RGBA8 one; R8 one ...). 0 = a format that is never native. */
uint8_t vk_sparse_fmt_class(VkFormat f);
/* The zero page's content for format f (n bytes): zero bytes, except ASTC, whose all-zero block is a reserved encoding that
   decodes to the error colour: there every 16-byte block is the LDR void-extent block of colour 0 (FC FD FF FF FF FF FF FF,
   then 8 zero bytes). [Spec: encoding to be checked, 6.10 item 11; host test compares a decode.] Filled on the host through a
   mapping of the page (the sparse memory type is host visible on SGU-AL10); a layout-independent pattern, since every block
   is the same. */
void vk_sparse_zero_fill(VkFormat f, void *page, size_t n);
/* RT-F1 clears: an NVN clear of an RGBA8 SNORM target goes through the UNORM view with the SNORM bytes as UNORM values,
   b = (uint8_t)(int8_t)round(clamp(v, -1, 1) * 127), out = b / 255 (6.4.3; never vkCmdClearColorImage on the SNORM view:
   S1 sparse_alias.csv:9). */
void vk_sparse_snorm_clear(const float rgba[4], VkClearColorValue *unorm);

/* ---------- statistics ---------- */
typedef struct vk_sp_stats {
    uint64_t images[5];            /* live images by vk_sp_route (PLACEHOLDER / WHOLE counted by vk_res through vk_sparse_count_route) */
    uint64_t va_bytes, va_rt_bytes;/* virtual bytes of live native images; of them render targets */
    uint64_t blocks, block_bytes;  /* 64 MiB device memory blocks */
    uint64_t pages_used, pages_shared, pages_private, pages_drawn, pages_cached;   /* cached: drawn pages no place maps (kept for their physical pool) */
    uint64_t places_shared, places_private, places_zero;   /* bound places by kind */
    uint64_t tail_bytes;           /* private tail memory */
    uint64_t binds, batches, bind_ns, bind_ns_max;         /* vkQueueBindSparse totals since start */
    uint64_t uploads, upload_bytes, hash_reuses, tail_uploads, rescans;
    uint64_t zero_writes;          /* vk_sparse_img_covers_zero hits */
    uint64_t fallbacks;            /* vk_sparse_img_create failures */
    uint64_t pages_refused;        /* pages not made: the pool cap (TOTK_OHOS_SPARSE_POOL_MB) or a failed allocation */
    uint64_t pages_evicted;        /* drawn pages no place maps, dropped at the cap to make room */
    uint64_t zero_clears;          /* zero pages cleared again after a GPU write may have reached them */
    uint64_t drawn_marks, drawn_writes;   /* pages vk_sparse_img_written marked drawn (coarse: every shared page the image binds),
                                             and the writes that marked any: the pages one write pins (phase 2: by region) */
    uint64_t evicted_images;       /* unheld native images vk_res retired to make room in the virtual budget */
    uint64_t hole_skips;           /* fresh shared pages whose physical memory the guest never touched (mincore: none of its
                                      16 pages resident): uploaded from the zero page, not read (reading allocates shmem) */
    uint64_t bind_infos, bind_retries;   /* VkBindSparseInfo queued (TOTK_OHOS_SPARSE_BIND_CHUNK); calls tried again after a failure */
    uint64_t gl_gate;              /* device page blocks refused at 80 % of the GPU_LEAK_KILL line (block_new, TOTK_OHOS_SPARSE_GL_GATE) */
    uint64_t unbound_draws;        /* draws into a native RT over places never bound (vk_sparse_img_covers_unbound, TOTK_OHOS_SPARSE_ZERO=unmap) */
} vk_sp_stats;
void vk_sparse_stats(vk_sp_stats *out);
void vk_sparse_count_route(vk_sp_route r, int delta);
void vk_sparse_note_evicted(void);   /* vk_res: an unheld native image retired for the virtual budget */
/* vk_res: the ordinary image of a WHOLE-route texture of a SPARSE pool is live (add 1: its memory size, whether it is a render
   target) or retired (add 0), keyed by its vk_img. The memory line and the 300-frame report give the total, the render
   targets' part and the three largest ("whole images ... MiB in ...; largest: ser ..."), and the share's parts (device
   pages, tails, whole render targets of TOTK_OHOS_SPARSE_SHARE_MB): mkw-boot8 review. */
void vk_sparse_whole_note(const void *key, uint64_t serial, uint32_t w, uint32_t h, uint32_t layers, int nvn_fmt, uint64_t bytes, int rt, int add);
/* The 300-present report (vk_draw.c, next to vk_upload_report): one "[sparse]" line with the stats above and nvn_sparse's
   (pools, requests, tiles, distinct physical pages, log overflows), and the deltas since the last report. */
void vk_sparse_report(uint64_t frame);

#ifdef VK_SPARSE_TESTS
/* Host tests only. A place's binding: 0 unbound, VK_SP_TEST_ZERO the zero page, else a page id (block << 16 | index) + 1. */
#define VK_SP_TEST_ZERO 0xFFFFFFFFu
uint32_t vk_sparse_test_place(const vk_sp_img *s, uint32_t layer, uint32_t level, uint32_t tx, uint32_t ty);
typedef struct { uint64_t key; uint8_t fcls, drawn, priv; uint32_t refs; uint64_t hash[2]; } vk_sp_test_page;
/* page: a place value as vk_sparse_test_place returns it (page id + 1). 0 when it names no page. */
int vk_sparse_test_page(uint32_t page, vk_sp_test_page *out);
/* The virtual budget (bytes) and its RT reserve, as TOTK_OHOS_SPARSE_VA_MB / _RT_VA_MB would set them at init. */
void vk_sparse_test_budget(uint64_t va, uint64_t rt);
/* The TEX reserve (bytes), as TOTK_OHOS_SPARSE_TEX_VA_MB; the whole-RT allowance (bytes), as TOTK_OHOS_SPARSE_RT_WHOLE_MB. */
void vk_sparse_test_tex_reserve(uint64_t tex);
void vk_sparse_test_rt_whole(uint64_t cap);
/* native_check answers "no sparse residency" for this Vulkan format (0: none), as the Maleoon does for R16G16_UNORM. */
void vk_sparse_test_deny_format(VkFormat f);
/* The Maleoon's answers (mkw-boot8; probe sparse_fmt.csv): bit 0 the device's sparse format entries name no aspect
   (aspectMask 0), bit 1 the image's sparse requirements name none either, bit 2 no vkGetPhysicalDevice*2 entry points (the
   1.0 queries); bit 3 the selection rule before the fix (only an entry with the COLOR bit: boot8's refusals come back).
   0: the device's own answers and the current rule. */
void vk_sparse_test_quirk(int q);
/* TOTK_OHOS_SPARSE_SHARE_MB (bytes); what it holds now: device page blocks + tails (*pool) and whole render targets
   (*rt_whole), their sum returned. */
void vk_sparse_test_share(uint64_t bytes);
uint64_t vk_sparse_test_share_used(uint64_t *pool, uint64_t *rt_whole);
/* TOTK_OHOS_SPARSE_SHARE_MB, _RT_WHOLE_MB and _POOL_MB as vk_sparse_init set them (bytes). */
void vk_sparse_test_limits(uint64_t *share, uint64_t *rt_whole, uint64_t *pool_cap);
/* Whether the device page pool could take one more 64 MiB block now (made and freed at once); why: the refusal's switch. */
int vk_sparse_test_block_try(char *why, size_t n);
/* The whole images noted (vk_sparse_whole_note): bytes, of them render targets, count, and the report's text. */
void vk_sparse_test_whole(uint64_t *bytes, uint64_t *rt_bytes, uint32_t *count, char *text, size_t n);
/* The zero-page guard: a baseline as the seal of a batch of `places` zero binds takes it (GL KiB, all Vulkan memory bytes),
   `age_ns` ago; then vk_sparse_test_zero_guard_check runs the check a memory line runs and returns TOTK_OHOS_SPARSE_ZERO's
   state (1 all, 0 unmap). vk_sparse_test_zero_all sets that state. */
void vk_sparse_test_zero_guard(uint32_t places, uint64_t gl_kib, uint64_t vk_bytes, uint64_t age_ns);
int vk_sparse_test_zero_guard_check(void);
void vk_sparse_test_zero_all(int all);
/* The device page pool cap (bytes), as TOTK_OHOS_SPARSE_POOL_MB. */
void vk_sparse_test_pool_cap(uint64_t bytes);
/* The TEX reserve as vk_sparse_init set it (bytes; T5.0 checks the default before the tests set their own). */
uint64_t vk_sparse_test_tex_reserve_get(void);
/* TOTK_OHOS_SPARSE_BIND_CHUNK (binds per bind info; 0 one); the next `fails` vkQueueBindSparse calls return
   VK_ERROR_OUT_OF_DEVICE_MEMORY without binding (the spec's failure: nothing done). */
void vk_sparse_test_bind_chunk(uint32_t chunk, int fails);
/* TOTK_OHOS_SPARSE_HOLE_SKIP (1: a fresh shared page of untouched physical memory is not read). */
void vk_sparse_test_hole_skip(int on);
/* vkCreateImage refuses a plan with a format list (bit 0) or with MUTABLE (bit 1), or fails with
   VK_ERROR_OUT_OF_DEVICE_MEMORY (bit 2): the tries of vk_sparse_img_create and its failure kinds. */
void vk_sparse_test_create_refuse(int bits);
/* The 4 KiB pages of gathered bytes that read 0 made void-extent blocks of colour 0 (ASTC formats only), as a sync does. */
void vk_sparse_test_zero_pages(VkFormat f, uint8_t *bytes, const uint8_t *zero, uint32_t npages);
/* The batch's content before vk_sparse_queue: places bound, unbound, rebound, inits, whether it waits for the previous slot. */
typedef struct { uint32_t binds, unbinds, rebinds, tails, inits; int waits_prev; } vk_sp_test_batch;
void vk_sparse_test_batch(const vk_sp_batch *b, vk_sp_test_batch *out);
#endif
