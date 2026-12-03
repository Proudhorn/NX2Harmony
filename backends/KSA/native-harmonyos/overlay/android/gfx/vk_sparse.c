/* vk_sparse.c -- Vulkan native sparse images for the textures of SPARSE NVN virtual pools (Mario Kart World, P3 phase 1).
   The model, the threads and the locks are in vk_sparse.h; the plan is docs/design/P3-phase1-plan.md section 5 (V1).

   Pieces, in file order:
     entry points and switches  resolved at vk_sparse_init through the environment (no vk_int.h: the host tests link this
                                file with nvn_sparse.c and an environment of their own)
     format helpers             storage format (RT-F1), page classes, the zero page's bytes, SNORM clears
     device page pool           64 MiB VkDeviceMemory blocks of 1,024 pages of 64 KiB; shared pages keyed by (physical
                                memory key, format class) in a chained table; fullest block first; a cap on the whole pool
     zero pages                 one 64 KiB page per format class, filled through a buffer bound to it
     batches                    the binds, tail binds and image inits collected between two seals, grouped per image
     routes and images          vk_sparse_plan, vk_sparse_img_create (budget, requirements, tail memory)
     sync                       per image once per submission: change log -> tile states -> binds and uploads
     submissions                seal (zero page re-clears, memory line), queue (init submit, vkQueueBindSparse, timelines),
                                collect (deferred frees)
     hooks, statistics, tests

   Everything except vk_sparse_queue runs under g_sp_mu. vk_sparse_queue runs on the queue caller and touches only the
   batch it is handed and state no other thread uses (timeline values, the init command pool); its statistics are atomics. */
#ifdef TOTK_GAME_MKW
#define VK_NO_PROTOTYPES
#include "vk_sparse.h"
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define SP_PAGE 65536u
#define SP_BLOCK_PAGES 1024u                                    /* 64 MiB blocks */
#define SP_BLOCK_BYTES ((VkDeviceSize)SP_PAGE * SP_BLOCK_PAGES)
#define SP_MAX_BLOCKS 256u                                      /* 16 GiB: never reached under the cap */
#define SP_ZERO 0xFFFFFFFFu                                     /* a place bound to its class's zero page (VK_SP_TEST_ZERO) */
#define SP_NONE 0xFFFFFFFFu                                     /* no page */
#define SP_BUCKETS (1u << 16)
#define SP_TILES_CHUNK 2048u                                    /* tile states queried per nvn_sparse_tiles call */
#define SP_LOG_RANGES 512                                       /* change-log ranges read per sync before a rescan */
#define SP_MIN(a, b) ((a) < (b) ? (a) : (b))
#define SP_MAX(a, b) ((a) > (b) ? (a) : (b))

/* ---------- entry points ---------- */
#define SP_INSTANCE_FUNCS(X) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) \
    X(vkGetPhysicalDeviceSparseImageFormatProperties)
#define SP_DEVICE_FUNCS(X) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkGetImageSparseMemoryRequirements) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkQueueBindSparse) X(vkQueueSubmit2) X(vkQueueWaitIdle) X(vkCreateSemaphore) X(vkGetSemaphoreCounterValue) \
    X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandBuffer) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCmdPipelineBarrier2) X(vkCmdCopyBufferToImage) X(vkCmdCopyBuffer) X(vkCmdFillBuffer)
/* optional (Vulkan 1.1 core): the queries as the probe made them (sp_format_props, sp_image_props); the 1.0 ones without */
#define SP_INSTANCE_FUNCS2(X) X(vkGetPhysicalDeviceSparseImageFormatProperties2) X(vkGetPhysicalDeviceImageFormatProperties2)
static struct {
#define SP_F(name) PFN_##name name;
    SP_INSTANCE_FUNCS(SP_F) SP_DEVICE_FUNCS(SP_F) SP_INSTANCE_FUNCS2(SP_F)
#undef SP_F
} K;

static vk_sparse_env E;
static vk_sparse_caps g_caps;
static int g_ready;                                              /* vk_sparse_init succeeded and native sparse is usable */
static int g_inited;                                             /* vk_sparse_init ran (TOTK_OHOS_SPARSE != 0): statistics and the memory line */
static pthread_mutex_t g_sp_mu = PTHREAD_MUTEX_INITIALIZER;
static VkPhysicalDeviceMemoryProperties g_mp;

static struct {
    int vk, zero_all, astc_list, hash, log;
    uint64_t tex_min, mem_period_ns, rt_whole_cap;
    uint64_t share;      /* TOTK_OHOS_SPARSE_SHARE_MB: device page blocks + tails + whole render targets together (sp_share_used) */
    uint32_t spare;
    uint32_t bind_chunk; /* TOTK_OHOS_SPARSE_BIND_CHUNK: binds per VkBindSparseInfo (0: one) */
    int hole_skip;       /* TOTK_OHOS_SPARSE_HOLE_SKIP: a fresh shared page of untouched physical memory is not read */
    int rt_unbound;      /* TOTK_OHOS_SPARSE_RT_UNBOUND: 0 report, 1 skip, 2 zero (vk_sparse_rt_unbound_mode) */
    VkFormat deny_fmt;   /* host tests only (vk_sparse_test_deny_format) */
    int quirk;           /* host tests only (vk_sparse_test_quirk): SP_QUIRK_* */
    int fail_binds;      /* host tests only (vk_sparse_test_bind_chunk): vkQueueBindSparse calls to fail */
    int create_refuse;   /* host tests only (vk_sparse_test_create_refuse) */
} C;

static void sp_vlog(int red, const char *fmt, va_list ap) {
    char line[1536]; vsnprintf(line, sizeof line, fmt, ap);
    if (E.log) E.log(red, "%s", line); else fprintf(stderr, "[nvn-vk] %s%s\n", red ? "【红】" : "", line);
}
static void sp_log(int red, const char *fmt, ...) { va_list ap; va_start(ap, fmt); sp_vlog(red, fmt, ap); va_end(ap); }
#define SPLOG(...) sp_log(0, __VA_ARGS__)
#define SPRED(n, ...) do { static _Atomic int said_; if (atomic_fetch_add_explicit(&said_, 1, memory_order_relaxed) < (n)) sp_log(1, __VA_ARGS__); } while (0)

static uint64_t sp_now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static long env_long(const char *name, long def) { const char *e = getenv(name); return e && *e ? strtol(e, NULL, 0) : def; }
static uint32_t mipd(uint32_t v, uint32_t l) { v >>= l; return v ? v : 1; }
static void proc_mem(uint64_t *rss, uint64_t *shmem);   /* the process's VmRSS / RssShmem (submissions section) */

/* ---------- format helpers ---------- */
enum { FC_NONE, FC_RGBA8, FC_R8, FC_RG8, FC_R16, FC_RG16, FC_RGBA16, FC_R32, FC_RG32, FC_RGBA32, FC_BGRA8, FC_A2B10G10R10,
       FC_B10G11R11, FC_E5B9G9R9, FC_ASTC8, FC_N };
static const char *const g_fc_name[FC_N] = {"-", "RGBA8", "R8", "RG8", "R16", "RG16", "RGBA16", "R32", "RG32", "RGBA32", "BGRA8",
                                            "A2B10G10R10", "B10G11R11", "E5B9G9R9", "ASTC8x8"};
uint8_t vk_sparse_fmt_class(VkFormat f) {
    if (f >= VK_FORMAT_R8G8B8A8_UNORM && f <= VK_FORMAT_R8G8B8A8_SRGB) return FC_RGBA8;
    if (f >= VK_FORMAT_R8_UNORM && f <= VK_FORMAT_R8_SRGB) return FC_R8;
    if (f >= VK_FORMAT_R8G8_UNORM && f <= VK_FORMAT_R8G8_SRGB) return FC_RG8;
    if (f >= VK_FORMAT_R16_UNORM && f <= VK_FORMAT_R16_SFLOAT) return FC_R16;
    if (f >= VK_FORMAT_R16G16_UNORM && f <= VK_FORMAT_R16G16_SFLOAT) return FC_RG16;
    if (f >= VK_FORMAT_R16G16B16A16_UNORM && f <= VK_FORMAT_R16G16B16A16_SFLOAT) return FC_RGBA16;
    if (f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32_SFLOAT) return FC_R32;
    if (f >= VK_FORMAT_R32G32_UINT && f <= VK_FORMAT_R32G32_SFLOAT) return FC_RG32;
    if (f >= VK_FORMAT_R32G32B32A32_UINT && f <= VK_FORMAT_R32G32B32A32_SFLOAT) return FC_RGBA32;
    if (f >= VK_FORMAT_B8G8R8A8_UNORM && f <= VK_FORMAT_B8G8R8A8_SRGB) return FC_BGRA8;
    if (f >= VK_FORMAT_A2B10G10R10_UNORM_PACK32 && f <= VK_FORMAT_A2B10G10R10_SINT_PACK32) return FC_A2B10G10R10;
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32) return FC_B10G11R11;
    if (f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return FC_E5B9G9R9;
    if (f == VK_FORMAT_ASTC_8x8_UNORM_BLOCK || f == VK_FORMAT_ASTC_8x8_SRGB_BLOCK) return FC_ASTC8;
    return FC_NONE;
}
static int fmt_astc(VkFormat f) { return f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; }
VkFormat vk_sparse_storage_format(VkFormat f, VkFormat views[3], uint32_t *nviews) {
    *nviews = 0;
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB:
        /* RT-F1: SNORM is not renderable here (PROF:2593); stored as UNORM, sampled through SNORM. One storage format and one
           list for the class: the texture objects of a storage share its image (one stor_key class), whichever comes first */
        views[0] = VK_FORMAT_R8G8B8A8_UNORM; views[1] = VK_FORMAT_R8G8B8A8_SNORM; views[2] = VK_FORMAT_R8G8B8A8_SRGB; *nviews = 3;
        return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8G8_SNORM:
        /* RT-F1 for the 8-bit SNORM render targets of one and two channels (mkw-race3-pd: ser 34186, 512x512 R8 SNORM, "cannot be a
           render target (format 0x2, view VkFormat 10)"; review of the MDI replay): stored as UNORM, sampled through SNORM, drawn
           through UNORM by the snorm8 output (vk_draw.c begin_rendering). Only the SNORM format is moved: a storage whose UNORM
           texture object comes first stays UNORM with any view of its size (an RT is MUTABLE), which is the same image. */
        views[0] = f == VK_FORMAT_R8_SNORM ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8_UNORM; views[1] = f; *nviews = 2;
        return views[0];
    case VK_FORMAT_ASTC_8x8_UNORM_BLOCK: case VK_FORMAT_ASTC_8x8_SRGB_BLOCK:
        if (C.astc_list) { views[0] = VK_FORMAT_ASTC_8x8_UNORM_BLOCK; views[1] = VK_FORMAT_ASTC_8x8_SRGB_BLOCK; *nviews = 2; }
        return f;
    default: return f;
    }
}
static float srgb_encode(float v) {
    if (!(v > 0.0f)) return 0.0f;   /* NaN too */
    if (v >= 1.0f) return 1.0f;
    return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}
static float clamp01(float v) { return !(v > 0.0f) ? 0.0f : v > 1.0f ? 1.0f : v; }
int vk_sparse_rgba8_clear(VkFormat view, const float rgba[4], VkClearColorValue *out) {
    if (view == VK_FORMAT_R8G8B8A8_SNORM || view == VK_FORMAT_R8G8_SNORM || view == VK_FORMAT_R8_SNORM) { vk_sparse_snorm_clear(rgba, out); return 1; }   /* (R8 / RG8: the first channels) */
    if (view == VK_FORMAT_R8G8B8A8_SRGB) {
        for (int i = 0; i < 4; i++) out->float32[i] = (float)lrintf((i < 3 ? srgb_encode(rgba[i]) : clamp01(rgba[i])) * 255.0f) / 255.0f;
        return 1;
    }
    for (int i = 0; i < 4; i++) out->float32[i] = rgba[i];
    return 0;
}
/* The LDR void-extent block of colour 0: block mode 0x1FC, LDR, the reserved bits and all extent coordinates set (the
   "no extent" encoding), then RGBA 0. An all-zero ASTC block is a reserved encoding that decodes to the error colour. */
static const uint8_t g_astc_zero[16] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0};
void vk_sparse_zero_fill(VkFormat f, void *page, size_t n) {
    if (!fmt_astc(f)) { memset(page, 0, n); return; }
    uint8_t *p = page; size_t i = 0;
    for (; i + 16 <= n; i += 16) memcpy(p + i, g_astc_zero, 16);
    if (i < n) memset(p + i, 0, n - i);
}
void vk_sparse_astc_clear_block(VkFormat view, const float rgba[4], uint8_t out[16]) {
    memcpy(out, g_astc_zero, 8);   /* block mode 0x1FC, LDR, reserved bits, "no extent" coordinates */
    int srgb = view == VK_FORMAT_ASTC_8x8_SRGB_BLOCK || (view >= VK_FORMAT_ASTC_4x4_SRGB_BLOCK && view <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK && (view - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) % 2);
    for (int i = 0; i < 4; i++) {
        /* LDR: UNORM16 components; an sRGB texture decodes the top 8 bits as sRGB bytes: b * 257 keeps both bytes b */
        uint32_t u = srgb ? (uint32_t)lrintf((i < 3 ? srgb_encode(rgba[i]) : clamp01(rgba[i])) * 255.0f) * 257u : (uint32_t)lrintf(clamp01(rgba[i]) * 65535.0f);
        out[8 + 2 * i] = (uint8_t)u; out[9 + 2 * i] = (uint8_t)(u >> 8);
    }
}
void vk_sparse_snorm_clear(const float rgba[4], VkClearColorValue *unorm) {
    for (int i = 0; i < 4; i++) {
        float v = rgba[i];
        if (!(v >= -1.0f)) v = -1.0f;   /* NaN too */
        if (v > 1.0f) v = 1.0f;
        int8_t s = (int8_t)lrintf(v * 127.0f);
        unorm->float32[i] = (float)(uint8_t)s / 255.0f;
    }
}

/* ---------- device page pool ---------- */
typedef struct {
    uint64_t key;           /* shared: the physical memory key (NVN_SP_KEY); 0 for private pages */
    uint64_t hash[2];       /* content hash of the bytes last uploaded from the CPU */
    uint64_t free_after;    /* the submission after which the GPU is done with it (pending free, cached drawn page) */
    uint32_t refs;          /* places bound to it */
    uint32_t knext;         /* key table chain: page id + 1 */
    uint8_t fcls, used, priv, drawn, listed, hashed;
    uint8_t pending;        /* refs 0, freed once the GPU is past free_after (still listed: a place mapping it meanwhile revives it) */
    uint8_t cached;         /* refs 0, drawn: kept for its physical pool (NO:114) */
    uint8_t inpend;         /* its id is in g_pend */
} sp_page;
typedef struct {
    VkDeviceMemory mem;
    uint32_t used, nfree;
    uint16_t free[SP_BLOCK_PAGES];
    sp_page pg[SP_BLOCK_PAGES];
} sp_block;
static sp_block *g_blk[SP_MAX_BLOCKS];
static uint32_t g_nblk;                                         /* live blocks */
static uint32_t g_buckets[SP_BUCKETS];                          /* page id + 1 */
static uint32_t *g_pend; static size_t g_npend, g_cappend;      /* pages to free once their submission is done */
static int g_mtype = -1;                                        /* the memory type of every page, tail and zero page */
static uint64_t g_pool_cap;
static vk_sp_stats g_st;                                        /* g_sp_mu; the queue's counters are below */
static _Atomic uint64_t g_q_binds, g_q_batches, g_q_bind_ns, g_q_bind_ns_max, g_q_infos, g_q_retries;

static sp_page *pg_of(uint32_t id) { return &g_blk[id >> 16]->pg[id & 0xffffu]; }
static uint32_t key_bucket(uint64_t key, uint8_t f) {
    uint64_t x = key ^ (uint64_t)f << 58; x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 29;
    return (uint32_t)x & (SP_BUCKETS - 1);
}
static uint32_t page_find(uint64_t key, uint8_t f) {
    for (uint32_t i = g_buckets[key_bucket(key, f)]; i; i = pg_of(i - 1)->knext) {
        sp_page *p = pg_of(i - 1);
        if (p->key == key && p->fcls == f) return i - 1;
    }
    return SP_NONE;
}
static void page_list(uint32_t id) {
    sp_page *p = pg_of(id); uint32_t b = key_bucket(p->key, p->fcls);
    p->knext = g_buckets[b]; g_buckets[b] = id + 1; p->listed = 1;
}
static void page_unlist(uint32_t id) {
    sp_page *p = pg_of(id); if (!p->listed) return;
    uint32_t *at = &g_buckets[key_bucket(p->key, p->fcls)];
    while (*at && *at != id + 1) at = &pg_of(*at - 1)->knext;
    if (*at) *at = p->knext;
    p->knext = 0; p->listed = 0;
}
static void page_free_now(uint32_t id) {
    sp_block *b = g_blk[id >> 16]; sp_page *p = &b->pg[id & 0xffffu];
    page_unlist(id);
    if (p->cached) g_st.pages_cached--;
    if (p->drawn) g_st.pages_drawn--;
    if (p->priv) g_st.pages_private--; else g_st.pages_shared--;
    memset(p, 0, sizeof *p);
    b->free[b->nfree++] = (uint16_t)(id & 0xffffu); b->used--; g_st.pages_used--;
}
/* The share (mkw-boot8 review): device page blocks, tails and whole render targets (the RT allowance, rt_whole_take_locked)
   come out of one TOTK_OHOS_SPARSE_SHARE_MB (default the pool's cap + 683 = 1963). boot8 ran the title screen at GL ~4.35 GiB
   with 1,501 MiB of whole render targets and no device page; with the render targets native their pages come from the pool
   (cap 1280), and the allowance (default share - pool cap = 683: a pair of the 341 MiB R8 / RG16 targets; 320 at first, which
   held none, review of the boot8 fix) is what is left beside it: GL ~2.85 GiB of the rest + 1.96 = ~4.8 GiB at the title
   at most, under the 5,030 MiB peak of docs/review/gpu-leak-kill-2026-11-20.md 3.5 (and no whole render target is made past
   75 % of the kill line, ~4.7 GiB, rt_whole_take_locked). Render targets still fall back: the virtual budget leaves them
   7168 - 5824 = 1,344 MiB beside the four ASTC arrays, and boot8 asked ~3.5 GiB of RT. g_sp_mu. */
static uint64_t g_rtw_bytes;   /* whole render targets made (rt_whole_take_locked, below) */
static const char *g_blk_refusal = "";
static uint64_t sp_pool_bytes(void) { return (uint64_t)g_nblk * SP_BLOCK_BYTES + g_st.tail_bytes; }
static int block_new(void) {
    uint32_t i = 0; while (i < SP_MAX_BLOCKS && g_blk[i]) i++;
    if (i == SP_MAX_BLOCKS || g_mtype < 0) return -1;
    if ((uint64_t)(g_nblk + 1) * SP_BLOCK_BYTES > g_pool_cap) { g_blk_refusal = "TOTK_OHOS_SPARSE_POOL_MB"; return -1; }
    if (sp_pool_bytes() + SP_BLOCK_BYTES + g_rtw_bytes > C.share) { g_blk_refusal = "TOTK_OHOS_SPARSE_SHARE_MB (whole render targets hold part of it)"; return -1; }
    {   /* the GPU_LEAK_KILL line (32 % of MemTotal; docs/review/gpu-leak-kill-2026-11-20.md): no new block past 80 % of it, the
           peak budget (5,030 MiB on the device), by this process's GL or the system's GpuTotalUsed, whichever is higher. A page
           refused then reads the zero page (black patches) instead of the process being killed (review of the MDI replay: the
           geometry it brings back brings textures, lazy pool units and terrain pages). TOTK_OHOS_SPARSE_GL_GATE=0: off. */
        static int gate = -1; if (gate < 0) gate = (int)env_long("TOTK_OHOS_SPARSE_GL_GATE", 1) != 0;
        uint64_t k[4] = {0, 0, 0, 0};
        if (gate && E.gpu_memory && E.gpu_memory(k) && k[3]) {
            uint64_t used = SP_MAX(k[0], k[2]), line = k[3] * 32 / 100;   /* KiB */
            if (used + (SP_BLOCK_BYTES >> 10) > line / 5 * 4) {
                g_blk_refusal = k[2] >= k[0] ? "GpuTotalUsed would pass 80% of the GPU_LEAK_KILL line (TOTK_OHOS_SPARSE_GL_GATE)" : "GL would pass 80% of the GPU_LEAK_KILL line (TOTK_OHOS_SPARSE_GL_GATE)";
                g_st.gl_gate++;
                return -1;
            }
        }
    }
    sp_block *b = calloc(1, sizeof *b);
    if (!b) return -1;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = SP_BLOCK_BYTES, .memoryTypeIndex = (uint32_t)g_mtype};
    VkResult r = E.alloc(&mai, &b->mem);
    if (r) { free(b); SPRED(8, "[sparse] a 64 MiB block of device pages could not be allocated: %d (%u blocks live)", r, g_nblk); return -1; }
    for (uint32_t k = 0; k < SP_BLOCK_PAGES; k++) b->free[k] = (uint16_t)(SP_BLOCK_PAGES - 1 - k);
    b->nfree = SP_BLOCK_PAGES;
    g_blk[i] = b; g_nblk++; g_st.blocks = g_nblk; g_st.block_bytes = (uint64_t)g_nblk * SP_BLOCK_BYTES;
    return (int)i;
}
/* A drawn page no place maps, dropped at the cap: the oldest whose last submission is done. */
static int page_evict_cached(void) {
    uint32_t best = SP_NONE; uint64_t oldest = UINT64_MAX;
    for (uint32_t b = 0; b < SP_MAX_BLOCKS; b++) {
        if (!g_blk[b]) continue;
        for (uint32_t i = 0; i < SP_BLOCK_PAGES; i++) {
            sp_page *p = &g_blk[b]->pg[i];
            if (p->used && p->cached && !p->refs && p->free_after < oldest && E.completed(p->free_after)) { oldest = p->free_after; best = b << 16 | i; }
        }
    }
    if (best == SP_NONE) return 0;
    page_free_now(best);   /* a stale g_pend entry of it is dropped by vk_sparse_collect (not used, or not pending) */
    g_st.pages_evicted++;
    SPRED(8, "[sparse] device page pool at its cap (%llu MiB): a drawn page no place maps was dropped to make room (its GPU content is lost)",
          (unsigned long long)(g_pool_cap >> 20));
    return 1;
}
/* A new page (refs 0), fullest block first; SP_NONE at the cap or when no memory can be had (red). */
static uint32_t page_alloc(uint8_t f, uint64_t key, int priv) {
    for (int attempt = 0; attempt < 2; attempt++) {
        int best = -1;
        for (uint32_t b = 0; b < SP_MAX_BLOCKS; b++)
            if (g_blk[b] && g_blk[b]->nfree && (best < 0 || g_blk[b]->used > g_blk[best]->used)) best = (int)b;
        if (best < 0) best = block_new();
        if (best < 0 && !attempt && page_evict_cached()) continue;
        if (best < 0) break;
        sp_block *b = g_blk[best]; uint32_t i = b->free[--b->nfree]; b->used++;
        uint32_t id = (uint32_t)best << 16 | i; sp_page *p = &b->pg[i];
        memset(p, 0, sizeof *p); p->used = 1; p->fcls = f; p->priv = (uint8_t)priv; p->key = priv ? 0 : key;
        if (!priv) { page_list(id); g_st.pages_shared++; } else g_st.pages_private++;
        g_st.pages_used++;
        return id;
    }
    g_st.pages_refused++;
    SPRED(16, "[sparse] device page refused: the pool holds %u blocks (%llu MiB, cap %llu MiB = TOTK_OHOS_SPARSE_POOL_MB; share %llu of %llu MiB with %llu MiB of whole render targets; over %s; %llu pages used, %llu cached): the place reads the zero page",
          g_nblk, (unsigned long long)((uint64_t)g_nblk * SP_BLOCK_BYTES >> 20), (unsigned long long)(g_pool_cap >> 20),
          (unsigned long long)((sp_pool_bytes() + g_rtw_bytes) >> 20), (unsigned long long)(C.share >> 20), (unsigned long long)(g_rtw_bytes >> 20), g_blk_refusal,
          (unsigned long long)g_st.pages_used, (unsigned long long)g_st.pages_cached);
    return SP_NONE;
}
static void page_ref(uint32_t id) {
    sp_page *p = pg_of(id);
    if (!p->refs) {
        if (p->cached) { p->cached = 0; g_st.pages_cached--; }   /* a drawn page kept for its memory is mapped again */
        p->pending = 0;                                          /* a page on its way out is mapped again (still listed) */
    }
    p->refs++;
}
static void page_pend(uint32_t id, uint64_t after) {
    sp_page *p = pg_of(id);
    p->pending = 1; if (after > p->free_after) p->free_after = after;
    if (p->inpend) return;
    if (g_npend == g_cappend) { g_cappend = g_cappend ? 2 * g_cappend : 1024; g_pend = realloc(g_pend, g_cappend * sizeof *g_pend); if (!g_pend) abort(); }
    g_pend[g_npend++] = id; p->inpend = 1;
}
/* One place lets go of the page. A drawn shared page stays for its physical pool (NO:114: the GPU's content of that memory
   lives as long as the memory); anything else goes once the GPU is past `after`. */
static void page_unref(uint32_t id, uint64_t after) {
    sp_page *p = pg_of(id);
    if (!p->refs || --p->refs) return;
    if (!p->priv && p->listed && p->drawn) { p->cached = 1; p->free_after = after ? after : 1; g_st.pages_cached++; return; }
    page_pend(id, after);
}

/* ---------- zero pages ---------- */
/* pat / patbuf (ASTC only): a second page holding the void-extent pattern, the source that makes the zero page zero again at
   the end of a submission whose GPU writes reached it (the seal has no staging of its own: the slot is sealed) */
static struct { VkDeviceMemory mem, pat; VkBuffer buf, patbuf; int made, dirty; } g_zero[FC_N];
static void barrier_all(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    K.vkCmdPipelineBarrier2(cb, &di);
}
/* The zero page of class f, made at the first image of the class: 64 KiB of the pages' memory type and a buffer over it, filled
   in the pre command buffer of the submission being recorded (before any GPU read of it in that submission's main commands;
   the binds of that submission run before it, and no read happens there). */
static int zero_make(uint8_t f, VkFormat fmt) {
    if (g_zero[f].made) return g_zero[f].mem != VK_NULL_HANDLE;
    g_zero[f].made = 1;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = SP_PAGE, .memoryTypeIndex = (uint32_t)g_mtype};
    if (E.alloc(&mai, &g_zero[f].mem)) { g_zero[f].mem = VK_NULL_HANDLE; SPRED(4, "[sparse] zero page of class %s: allocation failed (unmapped places stay unbound)", g_fc_name[f]); return 0; }
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = SP_PAGE, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkMemoryRequirements req;
    if (!K.vkCreateBuffer(E.device, &bci, NULL, &g_zero[f].buf)) {
        K.vkGetBufferMemoryRequirements(E.device, g_zero[f].buf, &req);
        if (req.size > SP_PAGE || !(req.memoryTypeBits >> g_mtype & 1) || K.vkBindBufferMemory(E.device, g_zero[f].buf, g_zero[f].mem, 0)) {
            K.vkDestroyBuffer(E.device, g_zero[f].buf, NULL); g_zero[f].buf = VK_NULL_HANDLE;
        }
    } else g_zero[f].buf = VK_NULL_HANDLE;
    if (!g_zero[f].buf) { SPRED(4, "[sparse] zero page of class %s: no buffer over it (its content is undefined)", g_fc_name[f]); return 1; }
    if (fmt_astc(fmt)) {   /* the pattern page: a buffer over memory of its own, never bound to an image */
        VkMemoryAllocateInfo pai = mai;
        if (!E.alloc(&pai, &g_zero[f].pat)) {
            if (!K.vkCreateBuffer(E.device, &bci, NULL, &g_zero[f].patbuf)) {
                K.vkGetBufferMemoryRequirements(E.device, g_zero[f].patbuf, &req);
                if (req.size > SP_PAGE || !(req.memoryTypeBits >> g_mtype & 1) || K.vkBindBufferMemory(E.device, g_zero[f].patbuf, g_zero[f].pat, 0)) {
                    K.vkDestroyBuffer(E.device, g_zero[f].patbuf, NULL); g_zero[f].patbuf = VK_NULL_HANDLE;
                }
            } else g_zero[f].patbuf = VK_NULL_HANDLE;
            if (!g_zero[f].patbuf) { E.release(g_zero[f].pat); g_zero[f].pat = VK_NULL_HANDLE; }
        } else g_zero[f].pat = VK_NULL_HANDLE;
        if (!g_zero[f].patbuf) SPRED(4, "[sparse] zero page of class %s: no pattern page (GPU writes that reach it stay)", g_fc_name[f]);
    }
    VkCommandBuffer cb = E.pre_cb(); barrier_all(cb);
    if (fmt_astc(fmt)) {
        VkBuffer sb; VkDeviceSize so; uint8_t *p = E.stage(SP_PAGE, 16, &sb, &so);
        vk_sparse_zero_fill(fmt, p, SP_PAGE);
        VkBufferCopy c = {so, 0, SP_PAGE}; K.vkCmdCopyBuffer(cb, sb, g_zero[f].buf, 1, &c);
        if (g_zero[f].patbuf) K.vkCmdCopyBuffer(cb, sb, g_zero[f].patbuf, 1, &c);
    } else K.vkCmdFillBuffer(cb, g_zero[f].buf, 0, SP_PAGE, 0);
    barrier_all(cb);
    return 1;
}
/* The zero page of class f made zero again (main_cb, after a full barrier): filled with 0, or for ASTC copied from the pattern */
static int zero_again(VkCommandBuffer cb, uint8_t f) {
    if (!g_zero[f].buf) return 0;
    if (f == FC_ASTC8) {
        if (!g_zero[f].patbuf) return 0;
        VkBufferCopy c = {0, 0, SP_PAGE}; K.vkCmdCopyBuffer(cb, g_zero[f].patbuf, g_zero[f].buf, 1, &c);
    } else K.vkCmdFillBuffer(cb, g_zero[f].buf, 0, SP_PAGE, 0);
    return 1;
}

/* ---------- batches ---------- */
typedef struct { VkImage image; VkSparseImageMemoryBind *b; uint32_t n, cap; VkSparseMemoryBind *ob; uint32_t on, ocap; } sp_group;
typedef struct { VkImage image; uint32_t levels, layers; } sp_init;
struct vk_sp_batch {
    sp_group *g; uint32_t ng, capg;
    sp_init *init; uint32_t ninit, capinit;
    int waits_prev;
    uint32_t binds, zero, unbinds, rebinds, tails;
    uint64_t gen;
};
static vk_sp_batch *g_batch;                                     /* collected since the last seal */
static uint64_t g_batch_gen = 1;
static vk_sp_batch *batch_cur(void) {
    if (!g_batch) { g_batch = calloc(1, sizeof *g_batch); if (!g_batch) abort(); g_batch->gen = g_batch_gen++; }
    return g_batch;
}
static void batch_free(vk_sp_batch *b) {
    if (!b) return;
    for (uint32_t i = 0; i < b->ng; i++) { free(b->g[i].b); free(b->g[i].ob); }
    free(b->g); free(b->init); free(b);
}

/* ---------- images ---------- */
struct vk_sp_img {
    VkImage image;
    vk_sp_plan p;
    const pool_t *pool; uint64_t voff;                           /* its storage in the virtual pool */
    uint64_t serial;                                             /* the texture serial it was made for (logs) */
    uint32_t nplaces;
    uint32_t *place;                                             /* 0 unbound, SP_ZERO, else page id + 1 */
    uint32_t *pseq;                                              /* the tile's log sequence when the place was last brought in line */
    uint32_t *tseq;                                              /* per layer: the tail tiles' highest sequence at the last tail upload */
    uint8_t *tdirty;                                             /* per layer, during a sync: a tail tile is in a changed range */
    uint32_t nzero, nshared, npriv;
    uint64_t cursor, synced, va, retire_after;
    int scanned, rt, undrawn, red_zero, red_unbound, retired, synced_once;
    _Atomic int dead;
    VkDeviceMemory tail_mem; VkDeviceSize tail_off, tail_size, tail_stride, tail_mem_bytes; int single_tail;
    uint64_t bgen; uint32_t bidx;                                /* its group in the current batch */
    struct vk_sp_img *next, *prev;
};
static vk_sp_img *g_live, *g_dead_list;
static uint64_t g_va_tex, g_va_rt, g_va_pending;                 /* virtual bytes of live TEX / RT images; of retired ones until collected */
static _Atomic int g_sub_on;                                     /* a sparse image exists: every slot signals the submission timeline */

static sp_group *group_of(vk_sp_img *s) {
    vk_sp_batch *b = batch_cur();
    if (s->bgen == b->gen) return &b->g[s->bidx];
    if (b->ng == b->capg) { b->capg = b->capg ? 2 * b->capg : 8; b->g = realloc(b->g, b->capg * sizeof *b->g); if (!b->g) abort(); }
    memset(&b->g[b->ng], 0, sizeof *b->g); b->g[b->ng].image = s->image;
    s->bgen = b->gen; s->bidx = b->ng++;
    return &b->g[s->bidx];
}
static void place_bind(vk_sp_img *s, const nvn_sp_loc *l, uint32_t what) {
    sp_group *gr = group_of(s);
    const vk_sp_plan *p = &s->p;
    uint32_t lw = mipd(p->extent.width, l->level), lh = mipd(p->extent.height, l->level);
    uint32_t x0 = l->tx * p->geom.tw, y0 = l->ty * p->geom.th;
    VkSparseImageMemoryBind b = {.subresource = {VK_IMAGE_ASPECT_COLOR_BIT, l->level, l->layer}, .offset = {(int32_t)x0, (int32_t)y0, 0},
        .extent = {SP_MIN(p->geom.tw, lw - x0), SP_MIN(p->geom.th, lh - y0), 1}};
    if (what == SP_ZERO) { b.memory = g_zero[p->fcls].mem; b.memoryOffset = 0; }
    else { b.memory = g_blk[what >> 16]->mem; b.memoryOffset = (VkDeviceSize)(what & 0xffffu) * SP_PAGE; }
    if (gr->n == gr->cap) { gr->cap = gr->cap ? 2 * gr->cap : 256; gr->b = realloc(gr->b, gr->cap * sizeof *gr->b); if (!gr->b) abort(); }
    gr->b[gr->n++] = b;
}
/* The place's new binding, in the books (the image's and the totals' counts by kind). */
static void place_set(vk_sp_img *s, uint32_t p, uint32_t v) {
    uint32_t o = s->place[p];
    if (o == SP_ZERO) { s->nzero--; g_st.places_zero--; }
    else if (o) { if (pg_of(o - 1)->priv) { s->npriv--; g_st.places_private--; } else { s->nshared--; g_st.places_shared--; } }
    s->place[p] = v;
    if (v == SP_ZERO) { s->nzero++; g_st.places_zero++; }
    else if (v) { if (pg_of(v - 1)->priv) { s->npriv++; g_st.places_private++; } else { s->nshared++; g_st.places_shared++; } }
}

/* ---------- uploads (pre command buffer of the submission being recorded) ---------- */
static VkCommandBuffer g_up_cb;
static VkBufferImageCopy *g_up_r; static VkBuffer *g_up_b; static uint32_t g_up_n, g_up_cap;
static uint8_t g_tile[SP_PAGE] __attribute__((aligned(64)));
static uint8_t *g_tailbuf, *g_tailzero; static size_t g_tailcap;
static void up_add(VkBuffer buf, const VkBufferImageCopy *r) {
    if (!g_up_cb) { g_up_cb = E.pre_cb(); barrier_all(g_up_cb); }
    if (g_up_n == g_up_cap) {
        g_up_cap = g_up_cap ? 2 * g_up_cap : 256;
        g_up_r = realloc(g_up_r, g_up_cap * sizeof *g_up_r); g_up_b = realloc(g_up_b, g_up_cap * sizeof *g_up_b);
        if (!g_up_r || !g_up_b) abort();
    }
    g_up_r[g_up_n] = *r; g_up_b[g_up_n++] = buf;
}
static void up_flush(VkImage image) {
    if (!g_up_cb) return;
    for (uint32_t i = 0; i < g_up_n; ) {
        uint32_t j = i + 1; while (j < g_up_n && g_up_b[j] == g_up_b[i]) j++;
        K.vkCmdCopyBufferToImage(g_up_cb, g_up_b[i], image, VK_IMAGE_LAYOUT_GENERAL, j - i, g_up_r + i);
        i = j;
    }
    barrier_all(g_up_cb);
    g_up_cb = VK_NULL_HANDLE; g_up_n = 0;
}
/* One 64 KiB NVN tile (its own bytes) deswizzled into staging and copied to its block of the image. */
static void up_tile(vk_sp_img *s, const nvn_sp_loc *l, const uint8_t *tile) {
    const nvn_sp_geom *g = &s->p.geom;
    size_t pitch = (size_t)(g->tw / g->bw) * g->bpb; uint32_t rows = g->th / g->bh;
    VkBuffer buf; VkDeviceSize off; uint8_t *dst = E.stage(pitch * rows, 16, &buf, &off);
    uint32_t wb = 0, nr = 0;
    if (nvn_sparse_deswizzle_tile(g, l->level, l->tx, l->ty, tile, dst, pitch, &wb, &nr) || !wb || !nr) {
        SPRED(8, "[sparse] tile (layer %u level %u %u,%u) of image %llu was not deswizzled", l->layer, l->level, l->tx, l->ty, (unsigned long long)s->serial);
        return;
    }
    uint32_t lw = mipd(s->p.extent.width, l->level), lh = mipd(s->p.extent.height, l->level), x0 = l->tx * g->tw, y0 = l->ty * g->th;
    VkBufferImageCopy r = {.bufferOffset = off, .bufferRowLength = g->tw, .bufferImageHeight = g->th,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l->level, l->layer, 1}, .imageOffset = {(int32_t)x0, (int32_t)y0, 0},
        .imageExtent = {SP_MIN(g->tw, lw - x0), SP_MIN(g->th, lh - y0), 1}};
    up_add(buf, &r);
    g_st.uploads++; g_st.upload_bytes += SP_PAGE;
}
/* ---------- untouched physical memory (review of the boot8 fix) ----------
   A physical pool's bytes are the guest's shared anonymous memory: a page the game never wrote is a hole, and reading it
   allocates it (shmem: the probe read 64 MiB of holes and rss_shmem grew 64 MiB, sparse_platform.csv hole-shared-ro). The
   terrain's physical pools are CPU-visible (0x18c, boot8 :322) and filled by the GPU (>= 2,048 copies into the arrays at
   load, boot8 :2699-3237), so a first sync read up to ~944 MiB of holes (boot8 frame 1800: 15,113 physical pages) into
   memory outside GL and every budget. A fresh shared page whose 64 KiB run has none of its pages resident (mincore, as
   back_pool fills a pool's native buffer) is uploaded from its class's zero page (no read, no staging) and hashed as 64 KiB
   of zeros, so a later CPU write is seen. An ASTC page so gets the void-extent block of colour 0 (black, as an unmapped
   place reads), not 0 bytes (the reserved encoding, the error colour). A page swapped out (zram) also reads non-resident:
   only fresh pages and pages last uploaded as zeros are skipped (one uploaded with data is read, which swaps it in);
   TOTK_OHOS_SPARSE_HOLE_SKIP=0 reads every page as before. */
static uint64_t g_zero_hash[2]; static int g_zero_hashed;
static int run_untouched(const uint8_t *cpu) {
    if (!cpu || ((uintptr_t)cpu & 4095)) return 0;
    unsigned char v[SP_PAGE / 4096];   /* at most this many host pages */
    if (mincore((void *)(uintptr_t)cpu, SP_PAGE, v)) return 0;   /* not mapped (a pool gone meanwhile): the read below decides */
    long ps = sysconf(_SC_PAGESIZE); unsigned np = ps > 0 ? (unsigned)(SP_PAGE / (unsigned long)ps) : 16u;
    for (unsigned i = 0; i < np && i < sizeof v; i++) if (v[i] & 1) return 0;
    return 1;
}
static void up_zero(vk_sp_img *s, const nvn_sp_loc *l) {   /* the class's zero page into one tile: a standard tile is 64 KiB of rows */
    const nvn_sp_geom *g = &s->p.geom;
    uint32_t lw = mipd(s->p.extent.width, l->level), lh = mipd(s->p.extent.height, l->level), x0 = l->tx * g->tw, y0 = l->ty * g->th;
    VkBufferImageCopy r = {.bufferOffset = 0, .bufferRowLength = g->tw, .bufferImageHeight = g->th,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l->level, l->layer, 1}, .imageOffset = {(int32_t)x0, (int32_t)y0, 0},
        .imageExtent = {SP_MIN(g->tw, lw - x0), SP_MIN(g->th, lh - y0), 1}};
    up_add(g_zero[s->p.fcls].buf, &r);
}
/* A shared page's content from its physical memory, unless the GPU drew it: uploaded through this place when it is new, or
   when its bytes no longer hash to what was uploaded last (TOTK_OHOS_SPARSE_HASH=0: always). cpu: the run's host address
   (nvn_sp_tile cpu), for the untouched check above. */
static void refresh_shared(vk_sp_img *s, const nvn_sp_loc *l, uint32_t id, int fresh, const uint8_t *cpu) {
    sp_page *p = pg_of(id);
    if (p->drawn) return;
    if (C.hole_skip && g_zero[s->p.fcls].buf && s->p.geom.standard) {
        if (!g_zero_hashed) { memset(g_tile, 0, SP_PAGE); nvn_sparse_hash(g_tile, SP_PAGE, g_zero_hash); g_zero_hashed = 1; }
        int as_zero = p->hashed && p->hash[0] == g_zero_hash[0] && p->hash[1] == g_zero_hash[1];
        if ((fresh || !p->hashed || as_zero) && run_untouched(cpu)) {
            if (!fresh && C.hash && as_zero) { g_st.hash_reuses++; return; }
            up_zero(s, l);
            p->hash[0] = g_zero_hash[0]; p->hash[1] = g_zero_hash[1]; p->hashed = 1;
            g_st.hole_skips++;
            return;
        }
    }
    if (nvn_sparse_phys_read(p->key, g_tile, SP_PAGE)) return;   /* stale, or not CPU-readable: never read (P3 6.3.4) */
    uint64_t h[2] = {0, 0};
    nvn_sparse_hash(g_tile, SP_PAGE, h);
    if (!fresh && C.hash && p->hashed && h[0] == p->hash[0] && h[1] == p->hash[1]) { g_st.hash_reuses++; return; }
    up_tile(s, l, g_tile);
    p->hash[0] = h[0]; p->hash[1] = h[1]; p->hashed = 1;
}

/* ---------- routes ---------- */
static const char *const g_route_name[5] = {"NONE", "TEX", "RT", "PLACEHOLDER", "WHOLE"};
#define SP_MIB(x) ((uint64_t)(x) << 20)
static VkFormatFeatureFlags fmt_features(VkFormat f) {
    VkFormatProperties fp = {0}; K.vkGetPhysicalDeviceFormatProperties(E.physical, f, &fp); return fp.optimalTilingFeatures;
}
/* ---------- the device's sparse answer (docs/review/probe-results-2026-11-20.md 3.1; mkw-boot8: no native image at all) ----------
   The probe asked vkGetPhysicalDeviceSparseImageFormatProperties2 (format, 2D, 1 sample, the usage, OPTIMAL) and
   vkGetPhysicalDeviceImageFormatProperties2 with the MUTABLE_FORMAT list chained, and the phone said yes to all 13
   combinations. Its sparse_fmt.csv has the aspects column EMPTY in every row: the Maleoon's entry names no aspect at all
   (aspectMask 0; block shape and flags are filled in), while an image's own requirements do say COLOR (sparse_req.csv).
   native_check took only an entry with the COLOR bit, through the 1.0 entry point into an array it had not cleared, so the
   phone refused every format: boot8 :2696 ASTC "no sparse residency for the format and usage" (the list dropped, then a
   placeholder), every RGBA8 SNORM / RG16 / R8 / R16 render target not native (whole or a placeholder: 1,501 MiB whole of
   GL); where the stack happened to hold the COLOR bit, the entry was other bytes and read as "the Vulkan sparse block is
   not the NVN tile" (:3040, :3048, :5099). Now: the probe's calls (the 1.0 ones only where 2 is missing), arrays cleared
   first, and an entry that names no aspect is the colour entry of a colour format (sp_color_index); an entry naming only
   METADATA or depth / stencil still is not. The image's requirements at creation (vk_sparse_img_create) are checked by the
   same rule and stay the authority on the block shape and the tail. */
#define SP_QUIRK_PD_ASPECT0 1    /* host tests: the device's sparse entries name no aspect (the Maleoon's answer) */
#define SP_QUIRK_IMG_ASPECT0 2   /* host tests: the image's sparse requirements name none either */
#define SP_QUIRK_NO_V2 4         /* host tests: no vkGetPhysicalDevice*2 entry points (the 1.0 calls) */
#define SP_QUIRK_STRICT 8        /* host tests: the rule before mkw-boot8 (only an entry with the COLOR bit is the colour one) */
static _Atomic int g_aspect0_said;
/* the colour entry among n: the first with the COLOR bit, else the first naming no aspect; -1 when neither */
static int sp_color_index(const VkSparseImageFormatProperties *p, uint32_t n, size_t stride, int *bare) {
    int color = -1, none = -1;
    for (uint32_t i = 0; i < n; i++) {
        const VkSparseImageFormatProperties *q = (const VkSparseImageFormatProperties *)((const uint8_t *)p + i * stride);
        if ((q->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) && color < 0) color = (int)i;
        else if (!q->aspectMask && none < 0) none = (int)i;
    }
    if (bare) *bare = color < 0 && none >= 0;
    return color >= 0 ? color : none;
}
static uint32_t sp_format_props(VkFormat f, VkImageUsageFlags usage, VkSparseImageFormatProperties out[4]) {
    memset(out, 0, 4 * sizeof *out);
    uint32_t n = 0;
    if (K.vkGetPhysicalDeviceSparseImageFormatProperties2 && !(C.quirk & SP_QUIRK_NO_V2)) {
        VkPhysicalDeviceSparseImageFormatInfo2 si = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2, NULL, f, VK_IMAGE_TYPE_2D,
                                                     VK_SAMPLE_COUNT_1_BIT, usage, VK_IMAGE_TILING_OPTIMAL};
        VkSparseImageFormatProperties2 sp[4];
        memset(sp, 0, sizeof sp);
        for (int k = 0; k < 4; k++) sp[k].sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_FORMAT_PROPERTIES_2;
        K.vkGetPhysicalDeviceSparseImageFormatProperties2(E.physical, &si, &n, NULL);
        if (n > 4) n = 4;
        K.vkGetPhysicalDeviceSparseImageFormatProperties2(E.physical, &si, &n, sp);
        if (n > 4) n = 4;
        for (uint32_t k = 0; k < n; k++) out[k] = sp[k].properties;
    } else {
        K.vkGetPhysicalDeviceSparseImageFormatProperties(E.physical, f, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, usage, VK_IMAGE_TILING_OPTIMAL, &n, NULL);
        if (n > 4) n = 4;
        K.vkGetPhysicalDeviceSparseImageFormatProperties(E.physical, f, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, usage, VK_IMAGE_TILING_OPTIMAL, &n, out);
        if (n > 4) n = 4;
    }
    if (C.quirk & SP_QUIRK_PD_ASPECT0) for (uint32_t k = 0; k < n; k++) out[k].aspectMask = 0;
    return n;
}
/* the image format properties of the plan as vkCreateImage will see it: its usage, flags and format list */
static VkResult sp_image_props(const vk_sp_plan *o, VkImageFormatProperties *ip) {
    memset(ip, 0, sizeof *ip);
    if (K.vkGetPhysicalDeviceImageFormatProperties2 && !(C.quirk & SP_QUIRK_NO_V2)) {
        VkImageFormatListCreateInfo fl = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, NULL, o->nviews, o->views};
        VkPhysicalDeviceImageFormatInfo2 fi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, o->nviews ? &fl : NULL, o->format,
                                               VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, o->usage, o->flags};
        VkImageFormatProperties2 p; memset(&p, 0, sizeof p); p.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        VkResult r = K.vkGetPhysicalDeviceImageFormatProperties2(E.physical, &fi, &p);
        if (r == VK_SUCCESS) *ip = p.imageFormatProperties;
        return r;
    }
    return K.vkGetPhysicalDeviceImageFormatProperties(E.physical, o->format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, o->usage, o->flags, ip);
}
/* One try of a plan (usage, flags, list as they stand): NULL when the device accepts it, else the reason; `said` gets the
   device's answer for the refusal line. The image format query first, as the probe asked them: the sparse query is valid
   only for a format, usage and flags the image query accepts with this sample count (VUID samples of
   vkGetPhysicalDeviceSparseImageFormatProperties: review of the boot8 fix); a refused one is not asked at all. */
static const char *sp_try(const vk_sp_plan *o, const nvn_sp_geom *g, char *said, size_t n) {
    VkSparseImageFormatProperties sp[4]; memset(sp, 0, sizeof sp);
    VkImageFormatProperties ip; VkResult r = sp_image_props(o, &ip);
    int asked = !r && (ip.sampleCounts & VK_SAMPLE_COUNT_1_BIT);
    uint32_t ne = asked ? sp_format_props(o->format, o->usage, sp) : 0;
    int bare = 0, color = sp_color_index(sp, ne, sizeof *sp, &bare);
    if (bare && (C.quirk & SP_QUIRK_STRICT)) color = -1;      /* host tests: boot8's rule, to see the failure come back */
    if (C.deny_fmt && o->format == C.deny_fmt) color = -1;   /* host tests: a format the device has no sparse residency for */
    const char *why = NULL;
    if (r) why = "image format properties refuse the usage, flags and list";
    else if (!asked) why = "image format properties without the single sample count";
    else if (color < 0) why = "no sparse residency for the format and usage";
    else if (sp[color].imageGranularity.width != g->tw || sp[color].imageGranularity.height != g->th || sp[color].imageGranularity.depth != 1 ||
             (sp[color].flags & VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT)) why = "the Vulkan sparse block is not the NVN tile";
    else if (ip.maxArrayLayers < o->layers || ip.maxMipLevels < o->levels || ip.maxExtent.width < o->extent.width || ip.maxExtent.height < o->extent.height)
        why = "the image is larger than the format allows";
    else if (ip.maxResourceSize && ip.maxResourceSize < o->va_bytes) why = "over the format's maxResourceSize";
    if (said && n) {
        size_t k = (size_t)snprintf(said, n, "usage %#x flags %#x list %u: %u entr%s", o->usage, o->flags, o->nviews, ne, ne == 1 ? "y" : "ies");
        for (uint32_t i = 0; i < ne && k < n; i++)
            k += (size_t)snprintf(said + k, n - k, " [aspect %#x block %ux%ux%u flags %#x]", sp[i].aspectMask, sp[i].imageGranularity.width,
                                  sp[i].imageGranularity.height, sp[i].imageGranularity.depth, sp[i].flags);
        if (k < n) snprintf(said + k, n - k, ", image properties %d (max %ux%u, %u layers, %u levels, %llu MiB) -> %s", (int)r, ip.maxExtent.width,
                            ip.maxExtent.height, ip.maxArrayLayers, ip.maxMipLevels, (unsigned long long)(ip.maxResourceSize >> 20), why ? why : "ok");
    }
    if (!why && bare && !atomic_exchange_explicit(&g_aspect0_said, 1, memory_order_relaxed))
        SPLOG("[sparse] the device's sparse format entry names no aspect (format %d usage %#x: aspect %#x, block %ux%ux%u, flags %#x): taken as the colour entry (the Maleoon, probe sparse_fmt.csv)",
              (int)o->format, o->usage, sp[color].aspectMask, sp[color].imageGranularity.width, sp[color].imageGranularity.height,
              sp[color].imageGranularity.depth, sp[color].flags);
    return why;
}
/* The tries of a plan, in order: native_check asks the device each, vk_sparse_img_create gives vkCreateImage each from the
   one the device accepted.
     stage 0  the plan: the class's list (RGBA8 {UNORM, SNORM, SRGB}: RT-F1; ASTC {UNORM, SRGB}), MUTABLE;
     stage 1  the RGBA8 class: the texture format's own pair, {UNORM, SNORM} as the probe made it (SCTsd), or {UNORM, SRGB}
              (the other view of the storage is then refused, sparse_view_ok);
     stage 2  no list: a TEX (ASTC) without MUTABLE (an SRGB view of a UNORM array is then refused); an RT keeps MUTABLE
              (views of any format of its size);
     stage 3  an RT without MUTABLE (views of its own format only);
   then the four again without STORAGE (only where the plan has it: an RT whose format has the feature). Storage goes last
   (review of the boot8 fix): a sparse image is never made again with more usage (img_upgrade refuses it), so a compute
   write into an RT made without it is refused for good, where a view format the list lacks is one refused view; and an
   sRGB format has no storage, so the class's list with storage is the first thing a device refuses. 0: try k does not
   apply to this plan (nothing to narrow). */
#define SP_TRIES 8
static int plan_try(const vk_sp_plan *base, vk_sp_route route, int k, vk_sp_plan *o) {
    *o = *base;
    if (k >= 4) {
        if (!(base->usage & VK_IMAGE_USAGE_STORAGE_BIT)) return 0;
        o->usage &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;
    }
    switch (k & 3) {
    case 1:
        if (base->nviews != 3) return 0;
        o->views[1] = base->texfmt == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_SNORM;
        o->nviews = 2;
        break;
    case 2:
        if (!base->nviews) return 0;
        o->nviews = 0;
        if (route != VK_SP_ROUTE_RT) o->flags &= ~(VkImageCreateFlags)VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        break;
    case 3:
        if (route != VK_SP_ROUTE_RT || !(base->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) return 0;
        o->nviews = 0; o->flags &= ~(VkImageCreateFlags)VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        break;
    }
    return 1;
}
/* Everything a native image needs, checked; NULL when it can be made, else the reason. */
static const char *native_check(const tex_t *t, VkFormat fmt, vk_sp_route route, vk_sp_plan *o) {
    if (!g_ready) return C.vk ? "native sparse unusable on this device (caps)" : "TOTK_OHOS_SPARSE_VK=0";
    if (nvn_sparse_geom(&t->d, &o->geom)) return "no NVN sparse geometry";
    const nvn_sp_geom *g = &o->geom;
    if (!g->standard) return "the NVN tile is not the standard 64 KiB shape (packaged layout: atlas B / D2, phase 2)";
    /* the pool's bounds before the size: hle_nvn.c host_extent cuts L.size at the pool's end, which is this case, not a
       layout without the sparse rules (review of the boot7 fix) */
    if (((uint64_t)t->off & (SP_PAGE - 1)) || !t->pool || (uint64_t)t->off + g->L.size > t->pool->size) return "storage not 64 KiB aligned, or its layout runs past its pool's end";
    if (g->L.size != t->L.size) return "the texture's storage size differs from the sparse layout (nvn_tex.c without the sparse rules?)";
    o->va_bytes = g->L.size;
    o->texfmt = fmt;
    o->format = vk_sparse_storage_format(fmt, o->views, &o->nviews);
    o->fcls = vk_sparse_fmt_class(o->format);
    if (!o->fcls) return "format without a page class";
    o->extent = (VkExtent3D){t->d.width ? t->d.width : 1, t->d.height ? t->d.height : 1, 1};
    o->levels = g->levels; o->layers = g->layers;
    if (o->levels != (t->d.levels ? (uint32_t)t->d.levels : 1u)) return "levels differ from the geometry";
    VkFormatFeatureFlags ff = fmt_features(o->format);
    /* The usage, every bit for a reason (a sparse image is never remade with more: img_upgrade refuses it):
       TRANSFER_DST  uploads of CPU tiles and tails (up_tile, vkCmdCopyBufferToImage), the ASTC clears (void-extent block
                     copies) and the game's copies into it (vk_draw copy paths, sparse_region_refused);
       TRANSFER_SRC  the game's copies out of it (the same paths take a native image as the source);
       SAMPLED       textures are sampled (where the format can be);
       RT: COLOR_ATTACHMENT (draws into it) and STORAGE (compute writes; the first thing dropped when refused).
       Nothing else: no INPUT_ATTACHMENT, no EXTENDED_USAGE / BLOCK_TEXEL_VIEW_COMPATIBLE (vk_res's blk_rt is never set
       on a native image, sparse_img_make). TEX asks exactly what the probe asked for ASTC (S + s + d). */
    o->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) o->usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (route == VK_SP_ROUTE_RT) {
        if (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) o->usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) o->usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    o->flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT | VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
    if (o->nviews || route == VK_SP_ROUTE_RT) o->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;   /* RT: views of any format of its size, as vk_res's images */
    o->block = (VkExtent3D){g->tw, g->th, 1};
    /* The tries of plan_try in order; the reason given is the plan's, every try's answer from the device goes in one red line
       (24 at most) and the plan stays as planned. */
    const vk_sp_plan base = *o;
    const char *first = NULL; char said[SP_TRIES][320]; int nsaid = 0;
    for (int k = 0; k < SP_TRIES; k++) {
        vk_sp_plan v;
        if (!plan_try(&base, route, k, &v)) continue;
        const char *why = sp_try(&v, g, said[nsaid], sizeof said[0]);
        nsaid++;
        if (!why) {
            *o = v;
            if (k)
                SPRED(8, "[sparse] texture ser %llu fmt %d %ux%ux%u: the plan was refused (%s), native with usage %#x flags %#x and %u view formats (try %d)",
                      (unsigned long long)t->serial, (int)o->format, o->extent.width, o->extent.height, o->layers, first, o->usage, o->flags, o->nviews, k);
            return NULL;
        }
        if (!first) first = why;
    }
    char line[1800]; size_t k = 0; line[0] = 0;
    for (int i = 0; i < nsaid && k < sizeof line; i++) k += (size_t)snprintf(line + k, sizeof line - k, "%s%s", i ? "; " : "", said[i]);
    SPRED(24, "[sparse] texture ser %llu %ux%ux%u fmt %#x (VkFormat %d, route %s) not native: %s. The device per try: %s",
          (unsigned long long)t->serial, t->d.width, t->d.height, o->layers, t->d.format, (int)o->format, g_route_name[route], first, line);
    return first;
}
/* ---------- render targets that fall back whole (review of the boot7 fix) ----------
   A render target whose native image cannot be made: a placeholder skips every draw into it (32 x 32 zeros: the terrain's
   RG16 8192^2 targets seemed to have no sparse residency on the Maleoon, boot7 :2604, which was the aspect rule of
   sp_color_index, mkw-boot8). Up to TOTK_OHOS_SPARSE_RT_WHOLE_MB (default: TOTK_OHOS_SPARSE_SHARE_MB - TOTK_OHOS_SPARSE_POOL_MB,
   683, a pair of the largest; 1600 before mkw-boot8, when no render target was native) of such storage is made whole
   instead, an ordinary image as before P3 (real memory, in GL), and only while the system's GL
   reading leaves room for it under 75 % of the GPU_LEAK_KILL line (32 % of MemTotal). Counted once per storage (pool,
   offset), given back when its virtual pool is finalized (mtl_sparse_vpool_gone). The allowance also comes out of the
   share with the device page pool (TOTK_OHOS_SPARSE_SHARE_MB, block_new): what the pool's blocks and tails hold is not
   free for whole render targets (mkw-boot8 review). g_sp_mu. */
#define SP_RTW_MAX 64u
static struct { const pool_t *pool; uint64_t off, bytes; } g_rtw[SP_RTW_MAX];
static uint32_t g_nrtw;
static int rt_whole_take_locked(const tex_t *t, uint64_t bytes) {
    for (uint32_t i = 0; i < g_nrtw; i++) if (g_rtw[i].pool == t->pool && g_rtw[i].off == (uint64_t)t->off) return 1;   /* this storage: counted */
    uint64_t k[4] = {0, 0, 0, 0}; int gl = E.gpu_memory && E.gpu_memory(k) && k[0] && k[3];
    uint64_t line = k[3] * 32 / 100;   /* KiB */
    const char *why = g_nrtw == SP_RTW_MAX ? "its table of 64 storages is full" : g_rtw_bytes + bytes > C.rt_whole_cap ? "over TOTK_OHOS_SPARSE_RT_WHOLE_MB" :
                      sp_pool_bytes() + g_rtw_bytes + bytes > C.share ? "over TOTK_OHOS_SPARSE_SHARE_MB with the device page pool" :
                      gl && k[0] + (bytes >> 10) > line / 4 * 3 ? "GL would pass 75% of the GPU_LEAK_KILL line" : NULL;
    if (why) {
        SPRED(16, "[sparse] render target ser %llu %ux%ux%u fmt %#x (%llu MiB) not native and not made whole (%s: %llu of %llu MiB taken, device pages + tails %llu MiB, share %llu MiB, GL %s%llu MiB, kill line %llu MiB): placeholder, its draws are skipped",
              (unsigned long long)t->serial, t->d.width, t->d.height, t->d.target == 4 ? t->d.depth : 1u, t->d.format, (unsigned long long)(bytes >> 20), why,
              (unsigned long long)(g_rtw_bytes >> 20), (unsigned long long)(C.rt_whole_cap >> 20), (unsigned long long)(sp_pool_bytes() >> 20),
              (unsigned long long)(C.share >> 20), gl ? "" : "? ", (unsigned long long)(k[0] >> 10), (unsigned long long)(line >> 10));
        return 0;
    }
    g_rtw[g_nrtw].pool = t->pool; g_rtw[g_nrtw].off = (uint64_t)t->off; g_rtw[g_nrtw].bytes = bytes; g_nrtw++;
    g_rtw_bytes += bytes;
    static unsigned said; if (said++ < 32)
        SPLOG("[sparse] render target ser %llu %ux%ux%u fmt %#x (%llu MiB) not native: made whole (%llu of %llu MiB of TOTK_OHOS_SPARSE_RT_WHOLE_MB taken; GL %s%llu MiB, kill line %llu MiB)",
              (unsigned long long)t->serial, t->d.width, t->d.height, t->d.target == 4 ? t->d.depth : 1u, t->d.format, (unsigned long long)(bytes >> 20),
              (unsigned long long)(g_rtw_bytes >> 20), (unsigned long long)(C.rt_whole_cap >> 20), gl ? "" : "? ", (unsigned long long)(k[0] >> 10), (unsigned long long)(line >> 10));
    return 1;
}
static void rt_whole_release_locked(const pool_t *v) {
    for (uint32_t i = 0; i < g_nrtw; ) {
        if (g_rtw[i].pool != v) { i++; continue; }
        g_rtw_bytes -= g_rtw[i].bytes; g_rtw[i] = g_rtw[--g_nrtw];
    }
}
static int fmt_depth_stencil(VkFormat f) { return f >= VK_FORMAT_D16_UNORM && f <= VK_FORMAT_D32_SFLOAT_S8_UINT; }
vk_sp_route vk_sparse_plan(const tex_t *t, VkFormat fmt, VkFormatFeatureFlags ff, vk_sp_plan *out) {
    (void)ff;
    memset(out, 0, sizeof *out);
    const nvn_texdesc *d = &t->d;
    int bw = 1, bh = 1, bpb = nvn_fmt_bpb(d->format, &bw, &bh);
    int compressed = bw > 1 || bh > 1;
    int two_d = d->target == 1 || d->target == 4;   /* NVN_TEXTURE_TARGET_2D, _2D_ARRAY */
    int sparse = (d->flags & 0x20) && !(d->flags & 0x50);
    uint32_t layers = d->target == 4 ? (d->depth ? d->depth : 1) : 1;
    out->va_bytes = t->L.size;
    out->route = VK_SP_ROUTE_WHOLE;
    vk_sp_route want = VK_SP_ROUTE_NONE;
    if (!bpb) out->why = "unknown format";
    else if (!sparse) out->why = "not laid out sparse (no flag 0x20, or linear)";
    else if (!two_d || d->samples > 1) out->why = "not a single-sampled 2D texture or 2D array";
    else if (compressed) {
        if (fmt == VK_FORMAT_ASTC_8x8_UNORM_BLOCK || fmt == VK_FORMAT_ASTC_8x8_SRGB_BLOCK) {
            if (t->L.size >= C.tex_min) want = VK_SP_ROUTE_TEX;
            else out->why = "ASTC 8x8 under TOTK_OHOS_SPARSE_TEX_MIN_MB";
        } else if ((d->format == 0x4f || d->format == 0x50) && layers > 1 && t->L.size >= SP_MIB(64)) {
            out->route = VK_SP_ROUTE_PLACEHOLDER; out->why = "BC6H array (atlas B is P3 phase 2)";
        } else out->why = "compressed, not ASTC 8x8";
    } else if (fmt_depth_stencil(fmt)) {
        /* the D16 shadow arrays (boot7 :934, :938; boot5 had them whole): no page class, and the native path binds and
           creates colour aspects only; a placeholder would drop every depth pass into them (review of the boot7 fix) */
        out->why = "depth / stencil: no sparse page class, the native path binds colour only (whole, as before P3)";
    } else want = VK_SP_ROUTE_RT;
    out->want = (uint8_t)want;
    if (want) {
        const char *why = native_check(t, fmt, want, out);
        if (!why) { out->route = want; out->why = want == VK_SP_ROUTE_TEX ? "ASTC 8x8 sparse 2D, native" : "uncompressed sparse 2D, native (any size)"; }
        else { out->route = vk_sparse_fallback_take(t, out); out->why = why; }
    }
    nvn_sparse_census_texture(t, g_route_name[out->route], out->why);
    return out->route;
}
vk_sp_route vk_sparse_fallback(const vk_sp_plan *p) { return p->va_bytes >= SP_MIB(64) ? VK_SP_ROUTE_PLACEHOLDER : VK_SP_ROUTE_WHOLE; }
vk_sp_route vk_sparse_fallback_take(const tex_t *t, const vk_sp_plan *p) {
    vk_sp_route r = vk_sparse_fallback(p);
    if (r != VK_SP_ROUTE_PLACEHOLDER || p->want != VK_SP_ROUTE_RT) return r;
    pthread_mutex_lock(&g_sp_mu);
    int whole = rt_whole_take_locked(t, p->va_bytes);
    pthread_mutex_unlock(&g_sp_mu);
    return whole ? VK_SP_ROUTE_WHOLE : r;
}

/* ---------- native images ---------- */
static int pick_type(uint32_t bits) {
    int any = -1;
    for (uint32_t i = 0; i < g_mp.memoryTypeCount; i++) {
        if (!(bits >> i & 1)) continue;
        if (g_mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) return (int)i;
        if (any < 0) any = (int)i;
    }
    return any;
}
/* The virtual bytes in use as a plan of this route sees them: each class keeps its reserve from the other (TEX may not use
   the RT reserve, RT not the TEX reserve: review of the boot7 fix, RT first left the fourth ASTC array without room, and
   an RT that does not fit has a whole-image fallback now, an ASTC array none). */
static uint64_t budget_used(const vk_sp_plan *p) {
    uint64_t rt_hold = SP_MAX(g_va_rt, g_caps.va_rt_reserve), tex_hold = SP_MAX(g_va_tex, g_caps.va_tex_reserve);
    return (p->route == VK_SP_ROUTE_RT ? g_va_rt + tex_hold : g_va_tex + rt_hold) + g_va_pending;
}
static int budget_ok(const vk_sp_plan *p, uint64_t bytes) { return budget_used(p) + bytes <= g_caps.va_budget; }
static void img_free(vk_sp_img *s) {
    if (!s) return;
    free(s->place); free(s->pseq); free(s->tseq); free(s->tdirty); free(s);
}
static __thread int T_fail;   /* vk_sparse_img_failure */
static uint64_t g_budget_epoch;
int vk_sparse_img_failure(void) { return T_fail; }
uint64_t vk_sparse_budget_short(const vk_sp_plan *p) {
    if (!g_ready || (p->route != VK_SP_ROUTE_TEX && p->route != VK_SP_ROUTE_RT)) return 0;
    pthread_mutex_lock(&g_sp_mu);
    uint64_t used = budget_used(p) + p->va_bytes;
    uint64_t need = used > g_caps.va_budget ? used - g_caps.va_budget : 0;
    pthread_mutex_unlock(&g_sp_mu);
    return need;
}
uint64_t vk_sparse_budget_epoch(void) { return __atomic_load_n(&g_budget_epoch, __ATOMIC_ACQUIRE); }
vk_sp_img *vk_sparse_img_create(const tex_t *t, const vk_sp_plan *p, VkImage *image) {
    *image = VK_NULL_HANDLE;
    T_fail = VK_SP_FAIL_OTHER;
    if (!g_ready || (p->route != VK_SP_ROUTE_TEX && p->route != VK_SP_ROUTE_RT)) return NULL;
    pthread_mutex_lock(&g_sp_mu);
    vk_sp_img *s = NULL; VkImage img = VK_NULL_HANDLE; const char *why = NULL; VkResult r = VK_SUCCESS; int budget = 0;
    const nvn_sp_geom *g = &p->geom;
    vk_sp_plan pl = *p;   /* what the image is made with: vkCreateImage may refuse storage usage or the full format list */
    if (!budget_ok(p, p->va_bytes)) { why = "over the virtual budget (TOTK_OHOS_SPARSE_VA_MB / _RT_VA_MB)"; budget = 1; goto fail; }
    VkImageFormatListCreateInfo fl = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, .imageType = VK_IMAGE_TYPE_2D,
        .format = p->format, .extent = p->extent, .mipLevels = p->levels, .arrayLayers = p->layers, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    /* the plan the device accepted, then the narrower tries after it (plan_try: the texture format's own pair, no list (a TEX
       without MUTABLE: the ASTC list was never made on the phone, probe mutable_list 0), an RT without MUTABLE, then all of
       them without storage). Out of memory is not a refusal of the plan: no narrower try then (review of the boot8 fix). */
    VkResult first_r = VK_SUCCESS;
    for (int k = 0; k < SP_TRIES; k++) {
        if (!plan_try(p, p->route, k, &pl)) continue;
        fl.viewFormatCount = pl.nviews; fl.pViewFormats = pl.views;
        ci.pNext = pl.nviews ? &fl : NULL; ci.flags = pl.flags; ci.usage = pl.usage;
#ifdef VK_SPARSE_TESTS
        if ((C.create_refuse & 4) || ((C.create_refuse & 1) && pl.nviews) || ((C.create_refuse & 2) && (pl.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)))
            r = C.create_refuse & 4 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_FORMAT_NOT_SUPPORTED;
        else
#endif
        r = K.vkCreateImage(E.device, &ci, NULL, &img);
        if (!r) break;
        img = VK_NULL_HANDLE;
        if (!first_r) first_r = r;
        if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) break;
    }
    if (!img) {
        why = r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY ? "vkCreateImage out of memory" : "vkCreateImage refused every try";
        budget = r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY;   /* tried again once budget is given back */
        pl = *p; goto fail;
    }
    if (pl.usage != p->usage || pl.nviews != p->nviews || pl.flags != p->flags)
        SPRED(8, "[sparse] texture ser %llu fmt %d: vkCreateImage refused the plan (%d), made with usage %#x flags %#x and %u view formats%s (planned %#x %#x %u)",
              (unsigned long long)t->serial, (int)p->format, (int)first_r, pl.usage, pl.flags, pl.nviews,
              pl.nviews == 2 ? (pl.views[1] == VK_FORMAT_R8G8B8A8_SNORM ? " {UNORM, SNORM}: an sRGB view of it is refused" : " {UNORM, SRGB}: an SNORM view of it is refused")
                             : !pl.nviews && p->nviews ? ": views of other formats are refused" : "",
              p->usage, p->flags, p->nviews);
    VkMemoryRequirements req; K.vkGetImageMemoryRequirements(E.device, img, &req);
    if (!req.alignment || req.alignment > SP_PAGE || SP_PAGE % req.alignment) { why = "sparse alignment is not a divisor of 64 KiB"; goto fail; }
    if (g_mtype < 0) { g_mtype = pick_type(req.memoryTypeBits); g_caps.memory_types = req.memoryTypeBits; }
    if (g_mtype < 0 || !(req.memoryTypeBits >> g_mtype & 1)) { why = "memory types exclude the page pool's"; goto fail; }
    g_caps.memory_types &= req.memoryTypeBits;
    VkSparseImageMemoryRequirements sr[8]; uint32_t nsr = 0; memset(sr, 0, sizeof sr);
    K.vkGetImageSparseMemoryRequirements(E.device, img, &nsr, NULL);
    if (nsr > 8) nsr = 8;
    K.vkGetImageSparseMemoryRequirements(E.device, img, &nsr, sr);
    if (nsr > 8) nsr = 8;
    if (C.quirk & SP_QUIRK_IMG_ASPECT0) for (uint32_t i = 0; i < nsr; i++) sr[i].formatProperties.aspectMask = 0;
    for (uint32_t i = 0; i < nsr; i++)
        if (sr[i].formatProperties.aspectMask & VK_IMAGE_ASPECT_METADATA_BIT) { why = "a METADATA aspect is required"; goto fail; }
    /* the colour requirement by native_check's rule (sp_color_index): COLOR, else an entry naming no aspect */
    int color = sp_color_index(&sr[0].formatProperties, nsr, sizeof *sr, NULL);
    if (color < 0) { why = "no colour sparse requirement"; goto fail; }
    const VkSparseImageMemoryRequirements *q = &sr[color];
    if (q->formatProperties.imageGranularity.width != g->tw || q->formatProperties.imageGranularity.height != g->th) {
        static __thread char bw[128];
        snprintf(bw, sizeof bw, "the image's sparse block %ux%u is not the NVN tile %ux%u", q->formatProperties.imageGranularity.width,
                 q->formatProperties.imageGranularity.height, g->tw, g->th);
        why = bw; goto fail;
    }
    /* NVN's tail: levels [tiled, levels). Vulkan's mip tail starts at vfirst: the same level on the Maleoon (S1 sparse_req.csv:2);
       a driver whose tail starts later (lavapipe: none at all) binds the levels between as blocks of their own ("tail blocks",
       memory of the image's own like the tail). A Vulkan tail before NVN's last tiled level cannot be mapped. */
    int tail = g->tiled < p->levels;
    uint32_t vfirst = q->imageMipTailFirstLod < p->levels ? q->imageMipTailFirstLod : p->levels;
    if (vfirst < g->tiled) {
        static char tw[96]; snprintf(tw, sizeof tw, "the mip tail starts at level %u, before NVN's at %u", q->imageMipTailFirstLod, g->tiled);
        why = tw; goto fail;
    }
    if (!budget_ok(p, req.size)) { why = "over the virtual budget at its real size"; budget = 1; goto fail; }
    s = calloc(1, sizeof *s);
    if (!s) { why = "host allocation"; goto fail; }
    s->image = img; s->p = pl; s->pool = t->pool; s->voff = (uint64_t)t->off; s->serial = t->serial; s->va = req.size;
    s->rt = p->route == VK_SP_ROUTE_RT;
    s->nplaces = g->per_layer * g->layers;
    s->place = calloc(s->nplaces ? s->nplaces : 1, sizeof *s->place);
    s->pseq = calloc(s->nplaces ? s->nplaces : 1, sizeof *s->pseq);
    s->tseq = malloc(g->layers * sizeof *s->tseq);
    s->tdirty = calloc(g->layers, 1);
    if (!s->place || !s->pseq || !s->tseq || !s->tdirty) { why = "host allocation"; goto fail; }
    for (uint32_t z = 0; z < g->layers; z++) s->tseq[z] = UINT32_MAX;
    if (!zero_make(p->fcls, p->format)) SPRED(4, "[sparse] class %s has no zero page: unmapped places stay unbound (undefined reads)", g_fc_name[p->fcls]);
    if (tail) {
        int vtail = vfirst < p->levels;
        s->single_tail = (q->formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) || p->layers == 1;
        s->tail_off = q->imageMipTailOffset; s->tail_size = q->imageMipTailSize; s->tail_stride = q->imageMipTailStride;
        VkDeviceSize one = (s->tail_size + req.alignment - 1) / req.alignment * req.alignment;
        VkDeviceSize opaque = vtail ? (s->single_tail ? one : one * p->layers) : 0;
        opaque = (opaque + SP_PAGE - 1) & ~(VkDeviceSize)(SP_PAGE - 1);
        uint32_t nb = 0;   /* tail blocks of a layer */
        for (uint32_t l = g->tiled; l < vfirst; l++)
            nb += ((mipd(p->extent.width, l) + g->tw - 1) / g->tw) * ((mipd(p->extent.height, l) + g->th - 1) / g->th);
        s->tail_mem_bytes = opaque + (VkDeviceSize)nb * p->layers * SP_PAGE;
        VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = s->tail_mem_bytes, .memoryTypeIndex = (uint32_t)g_mtype};
        if ((r = E.alloc(&mai, &s->tail_mem))) {
            s->tail_mem = VK_NULL_HANDLE; why = "tail memory could not be allocated";
            budget = r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY;   /* tried again once budget is given back */
            goto fail;
        }
        sp_group *gr = group_of(s);
        if (vtail) {
            uint32_t n = s->single_tail ? 1 : p->layers;
            gr->ob = calloc(n, sizeof *gr->ob); if (!gr->ob) abort();
            for (uint32_t z = 0; z < n; z++)
                gr->ob[z] = (VkSparseMemoryBind){.resourceOffset = s->tail_off + (s->single_tail ? 0 : (VkDeviceSize)z * s->tail_stride), .size = s->tail_size,
                                                 .memory = s->tail_mem, .memoryOffset = (VkDeviceSize)z * one};
            gr->on = gr->ocap = n;
            batch_cur()->tails += n;
        }
        VkDeviceSize at = opaque;
        for (uint32_t z = 0; z < p->layers; z++)
            for (uint32_t l = g->tiled; l < vfirst; l++) {
                uint32_t lw = mipd(p->extent.width, l), lh = mipd(p->extent.height, l);
                for (uint32_t y = 0; y < lh; y += g->th)
                    for (uint32_t x = 0; x < lw; x += g->tw) {
                        if (gr->n == gr->cap) { gr->cap = gr->cap ? 2 * gr->cap : 256; gr->b = realloc(gr->b, gr->cap * sizeof *gr->b); if (!gr->b) abort(); }
                        gr->b[gr->n++] = (VkSparseImageMemoryBind){.subresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, z}, .offset = {(int32_t)x, (int32_t)y, 0},
                            .extent = {SP_MIN(g->tw, lw - x), SP_MIN(g->th, lh - y), 1}, .memory = s->tail_mem, .memoryOffset = at};
                        at += SP_PAGE; batch_cur()->tails++;
                    }
            }
        g_st.tail_bytes += s->tail_mem_bytes;
    }
    vk_sp_batch *b = batch_cur();
    if (b->ninit == b->capinit) { b->capinit = b->capinit ? 2 * b->capinit : 8; b->init = realloc(b->init, b->capinit * sizeof *b->init); if (!b->init) abort(); }
    b->init[b->ninit++] = (sp_init){img, p->levels, p->layers};
    if (s->rt) g_va_rt += s->va; else g_va_tex += s->va;
    s->next = g_live; if (g_live) g_live->prev = s; g_live = s;
    g_st.images[p->route]++; g_st.va_bytes = g_va_tex + g_va_rt; g_st.va_rt_bytes = g_va_rt;
    atomic_store_explicit(&g_sub_on, 1, memory_order_release);
    *image = img;
    SPLOG("[sparse-image] native %s ser %llu %ux%ux%u fmt %d levels %u layers %u: VA %llu MiB (now %llu / %llu MiB, RT %llu reserved %llu), block %ux%u, tail from level %u (Vulkan's from %u; %llu KiB%s)",
          g_route_name[p->route], (unsigned long long)t->serial, p->extent.width, p->extent.height, p->layers, (int)p->format, p->levels, p->layers,
          (unsigned long long)(s->va >> 20), (unsigned long long)((g_va_tex + g_va_rt) >> 20), (unsigned long long)(g_caps.va_budget >> 20),
          (unsigned long long)(g_va_rt >> 20), (unsigned long long)(g_caps.va_rt_reserve >> 20), g->tw, g->th, tail ? g->tiled : p->levels, vfirst,
          (unsigned long long)(s->tail_mem_bytes >> 10), !tail ? "" : vfirst >= p->levels ? ", as blocks" : vfirst > g->tiled ? ", blocks + Vulkan tail" :
          s->single_tail ? ", single" : ", per layer");
    pthread_mutex_unlock(&g_sp_mu);
    T_fail = VK_SP_FAIL_NONE;
    return s;
fail:
    if (s && s->tail_mem) E.release(s->tail_mem);
    img_free(s);
    if (img) K.vkDestroyImage(E.device, img, NULL);
    g_st.fallbacks++;
    T_fail = budget ? VK_SP_FAIL_BUDGET : VK_SP_FAIL_OTHER;
    {   /* GL and the backend's Vulkan memory beside the virtual budget: is the sparse address space the ordinary memory's? (16.4) */
        uint64_t k[4] = {0, 0, 0, 0}, im = 0, all = 0; int gl = E.gpu_memory && E.gpu_memory(k);
        if (E.memory) E.memory(&im, &all);
        SPRED(32, "[sparse] texture ser %llu %ux%ux%u fmt %d levels %u: not native (%s, result %d; VA TEX %llu RT %llu pending %llu of %llu MiB, reserves TEX %llu RT %llu; GL %s%llu MiB, Vulkan memory %s%llu MiB, device pages %llu MiB): %s",
          (unsigned long long)t->serial, p->extent.width, p->extent.height, p->layers, (int)p->format, p->levels, why, (int)r,
          (unsigned long long)(g_va_tex >> 20), (unsigned long long)(g_va_rt >> 20), (unsigned long long)(g_va_pending >> 20), (unsigned long long)(g_caps.va_budget >> 20),
          (unsigned long long)(g_caps.va_tex_reserve >> 20), (unsigned long long)(g_caps.va_rt_reserve >> 20),
          gl ? "" : "? ", (unsigned long long)(k[0] >> 10), E.memory ? "" : "? ", (unsigned long long)(all >> 20), (unsigned long long)(sp_pool_bytes() >> 20),
          vk_sparse_fallback(p) != VK_SP_ROUTE_PLACEHOLDER ? "whole" : p->route == VK_SP_ROUTE_RT ? "whole within TOTK_OHOS_SPARSE_RT_WHOLE_MB, else placeholder" :
          budget ? "placeholder until budget is given back" : "placeholder"); }
    pthread_mutex_unlock(&g_sp_mu);
    return NULL;
}
int vk_sparse_img_dead(const vk_sp_img *s) { return s && atomic_load_explicit(&((vk_sp_img *)s)->dead, memory_order_acquire); }
const vk_sp_plan *vk_sparse_img_plan(const vk_sp_img *s) { return &s->p; }
uint64_t vk_sparse_img_va(const vk_sp_img *s) { return s ? s->va : 0; }
uint64_t vk_sparse_img_last_sync(const vk_sp_img *s) { return s ? s->synced : 0; }

/* ---------- sync ---------- */
static nvn_sp_tile g_tiles[SP_TILES_CHUNK];
static int place_edge(const vk_sp_img *s, const nvn_sp_loc *l) {
    uint32_t lw = mipd(s->p.extent.width, l->level), lh = mipd(s->p.extent.height, l->level);
    return (l->tx + 1) * s->p.geom.tw > lw || (l->ty + 1) * s->p.geom.th > lh;
}
/* The 4 KiB pages of gathered NVN bytes that read as 0 (unmapped, stale or not CPU-readable), in an ASTC image: each 16-byte
   block there becomes the void-extent block of colour 0. All-zero ASTC blocks are a reserved encoding that decodes to the
   error colour (magenta), where hardware reads 0 texels for an unmapped page (0x3B answers 1). A 4 KiB page is 256 whole
   blocks in any GOB order, so this is done before the deswizzle. */
static void ast_zero_pages(VkFormat f, uint8_t *bytes, const uint8_t *zero, uint32_t npages) {
    if (!fmt_astc(f)) return;
    for (uint32_t k = 0; k < npages; k++) if (zero[k]) vk_sparse_zero_fill(f, bytes + (size_t)k * NVN_SP_PAGE, NVN_SP_PAGE);
}
/* The place lets go of what it holds and reads the zero page (an unmap, a refused page). */
static void place_to_zero(vk_sp_img *s, uint32_t p, const nvn_sp_loc *l, uint64_t rec) {
    uint32_t old = s->place[p];
    if (old == SP_ZERO) return;
    vk_sp_batch *b = batch_cur();
    if (old) { page_unref(old - 1, rec); b->waits_prev = 1; b->unbinds++; } else b->zero++;
    place_set(s, p, SP_ZERO); place_bind(s, l, SP_ZERO);
}
static void sync_place(vk_sp_img *s, uint32_t p, const nvn_sp_loc *l, const nvn_sp_tile *t, uint64_t toff, uint64_t rec) {
    uint32_t old = s->place[p]; int real = old && old != SP_ZERO;
    uint32_t oid = real ? old - 1 : SP_NONE;
    vk_sp_batch *b = batch_cur();
    if (t->state == NVN_SP_TILE_UNMAPPED) {
        s->pseq[p] = t->seq;
        if (real || (!old && (C.zero_all || (s->rt && C.rt_unbound == 2)))) place_to_zero(s, p, l, rec);   /* (TOTK_OHOS_SPARSE_RT_UNBOUND=zero) */
        return;
    }
    if (t->state == NVN_SP_TILE_WHOLE && !place_edge(s, l)) {
        sp_page *op = real ? pg_of(oid) : NULL;
        if (op && !op->priv && op->listed && op->key == t->key && op->fcls == s->p.fcls) {   /* the same memory as before */
            if (t->seq != s->pseq[p] && t->readable) refresh_shared(s, l, oid, 0, t->cpu);
            s->pseq[p] = t->seq;
            return;
        }
        uint32_t id = page_find(t->key, s->p.fcls); int fresh = 0;
        if (id == SP_NONE) {
            if ((id = page_alloc(s->p.fcls, t->key, 0)) == SP_NONE) { s->pseq[p] = t->seq; place_to_zero(s, p, l, rec); return; }
            fresh = 1;
        }
        page_ref(id);
        if (t->readable) refresh_shared(s, l, id, fresh, t->cpu);   /* not readable: its content comes from the GPU only */
        if (real) { page_unref(oid, rec); b->waits_prev = 1; b->rebinds++; } else b->binds++;
        place_set(s, p, id + 1); place_bind(s, l, id);
        s->undrawn = 1; s->pseq[p] = t->seq;
        return;
    }
    /* SCATTER / PARTIAL, or a WHOLE tile at the level's edge: a page of the place's own, its content gathered through the
       page table (unmapped and unreadable pages read 0) */
    uint32_t id;
    if (real && pg_of(oid)->priv) {
        id = oid;
        if (t->seq == s->pseq[p]) return;
    } else {
        if ((id = page_alloc(s->p.fcls, 0, 1)) == SP_NONE) { s->pseq[p] = t->seq; place_to_zero(s, p, l, rec); return; }
        page_ref(id);
        if (real) { page_unref(oid, rec); b->waits_prev = 1; b->rebinds++; } else b->binds++;
        place_set(s, p, id + 1); place_bind(s, l, id);
    }
    s->pseq[p] = t->seq;
    uint8_t zp[SP_PAGE / NVN_SP_PAGE];
    memset(zp, 0, sizeof zp);
    nvn_sparse_copy_pages(s->pool, g_tile, s->voff + toff, SP_PAGE, 0, zp);
    ast_zero_pages(s->p.format, g_tile, zp, SP_PAGE / NVN_SP_PAGE);
    up_tile(s, l, g_tile);
}
/* Layer z's mip tail: uploaded level by level when its NVN tail pages changed (all of them unmapped: zeros, as hardware reads). */
static void sync_tail(vk_sp_img *s, uint32_t z) {
    const nvn_sp_geom *g = &s->p.geom;
    if (!g->tail_bytes || !s->tail_mem) return;
    uint64_t toff = (uint64_t)z * g->L.layer_size + g->tail_off;
    uint32_t n = (uint32_t)(g->tail_bytes / SP_PAGE), mx = 0; int mapped = 0;
    for (uint32_t i = 0; i < n; i += SP_TILES_CHUNK) {
        uint32_t c = SP_MIN(SP_TILES_CHUNK, n - i);
        if (nvn_sparse_tiles(s->pool, s->voff + toff + (uint64_t)i * SP_PAGE, c, g_tiles) != c) return;
        for (uint32_t k = 0; k < c; k++) { if (g_tiles[k].state != NVN_SP_TILE_UNMAPPED) mapped = 1; if (g_tiles[k].seq > mx) mx = g_tiles[k].seq; }
    }
    if (s->tseq[z] == mx) return;
    s->tseq[z] = mx;
    if (g_tailcap < g->tail_bytes) {
        free(g_tailbuf); free(g_tailzero); g_tailcap = (size_t)g->tail_bytes;
        g_tailbuf = malloc(g_tailcap); g_tailzero = malloc(g_tailcap / NVN_SP_PAGE + 1); if (!g_tailbuf || !g_tailzero) abort();
    }
    uint32_t tpages = (uint32_t)(g->tail_bytes / NVN_SP_PAGE);
    if (mapped) memset(g_tailzero, 0, tpages);
    uint64_t zeros = mapped ? nvn_sparse_copy_pages(s->pool, g_tailbuf, s->voff + toff, g->tail_bytes, 0, g_tailzero) : g->tail_bytes;
    if (mapped && zeros && zeros < g->tail_bytes) ast_zero_pages(s->p.format, g_tailbuf, g_tailzero, tpages);   /* partly mapped (all unmapped: below) */
    for (uint32_t l = g->tiled; l < s->p.levels; l++) {
        uint32_t lw = mipd(s->p.extent.width, l), lh = mipd(s->p.extent.height, l);
        uint32_t bx = (lw + g->bw - 1) / g->bw, by = (lh + g->bh - 1) / g->bh;
        size_t pitch = (size_t)bx * g->bpb;
        VkBuffer buf; VkDeviceSize off; uint8_t *dst = E.stage(pitch * by, 16, &buf, &off);
        if (zeros >= g->tail_bytes) vk_sparse_zero_fill(s->p.format, dst, pitch * by);
        else if (nvn_sparse_deswizzle_tail(g, l, g_tailbuf, dst, pitch)) { SPRED(8, "[sparse] tail level %u of image %llu was not deswizzled", l, (unsigned long long)s->serial); continue; }
        VkBufferImageCopy r = {.bufferOffset = off, .bufferRowLength = bx * g->bw, .bufferImageHeight = by * g->bh,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, z, 1}, .imageExtent = {lw, lh, 1}};
        up_add(buf, &r);
        g_st.upload_bytes += pitch * by;
    }
    g_st.tail_uploads++;
}
/* Texture offsets [a, b) (64 KiB aligned) of the image: tile states in chunks, then each place; tail tiles mark their layer. */
static void sync_span(vk_sp_img *s, uint64_t a, uint64_t b, uint64_t rec) {
    const nvn_sp_geom *g = &s->p.geom;
    for (uint64_t at = a; at < b; ) {
        uint32_t n = (uint32_t)SP_MIN((uint64_t)SP_TILES_CHUNK, (b - at) / SP_PAGE);
        if (!n) break;
        if (nvn_sparse_tiles(s->pool, s->voff + at, n, g_tiles) != n) {
            SPRED(8, "[sparse] tile states of image %llu at %#llx (+%u tiles) could not be read", (unsigned long long)s->serial, (unsigned long long)at, n);
            return;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint64_t toff = at + (uint64_t)i * SP_PAGE; nvn_sp_loc l;
            if (nvn_sparse_locate(g, toff, &l)) continue;
            if (l.tail) { if (l.layer < g->layers) s->tdirty[l.layer] = 1; continue; }
            if (l.level >= g->tiled || l.tx >= g->tx[l.level] || l.ty >= g->ty[l.level]) continue;
            uint32_t p = l.layer * g->per_layer + g->first[l.level] + l.ty * g->tx[l.level] + l.tx;
            if (p < s->nplaces) sync_place(s, p, &l, &g_tiles[i], toff, rec);
        }
        at += (uint64_t)n * SP_PAGE;
    }
}
int vk_sparse_img_sync(vk_sp_img *s, const tex_t *t) {
    (void)t;
    if (!s || !g_ready) return 0;
    uint64_t rec = E.recording();
    pthread_mutex_lock(&g_sp_mu);
    if (s->synced == rec || s->retired || vk_sparse_img_dead(s)) { pthread_mutex_unlock(&g_sp_mu); return 0; }
    s->synced = rec;
    uint64_t before = g_st.uploads + g_st.tail_uploads, binds0 = g_batch ? g_batch->binds + g_batch->zero + g_batch->unbinds + g_batch->rebinds : 0;
    uint64_t size = s->p.geom.L.size, seq = nvn_sparse_log_seq(s->pool);
    if (!s->scanned) {
        /* the first native images' first syncs (review of the boot8 fix): the process's memory before and after, with what
           was uploaded, bound and left unread (untouched physical memory) */
        static int said; int say = said < 4 && !s->synced_once; uint64_t r0 = 0, m0 = 0, up0 = g_st.upload_bytes, sk0 = g_st.hole_skips;
        if (say) proc_mem(&r0, &m0);
        s->cursor = seq; s->scanned = 1;
        sync_span(s, 0, size, rec);
        for (uint32_t z = 0; z < s->p.geom.layers; z++) s->tdirty[z] = 1;
        if (say) {
            uint64_t r1 = 0, m1 = 0; proc_mem(&r1, &m1); said++;
            SPLOG("[sparse] first sync of native %s ser %llu (%ux%ux%u): VmRSS %llu -> %llu MiB, RssShmem %llu -> %llu MiB; %.1f MiB uploaded, %llu untouched pages not read, %u places bound so far in this batch",
                  g_route_name[s->p.route], (unsigned long long)s->serial, s->p.extent.width, s->p.extent.height, s->p.layers, (unsigned long long)(r0 >> 10),
                  (unsigned long long)(r1 >> 10), (unsigned long long)(m0 >> 10), (unsigned long long)(m1 >> 10), (g_st.upload_bytes - up0) / 1048576.0,
                  (unsigned long long)(g_st.hole_skips - sk0), g_batch ? g_batch->binds + g_batch->zero : 0u);
        }
        s->synced_once = 1;
    } else if (seq != s->cursor) {
        static nvn_sp_range r[SP_LOG_RANGES];
        int n = nvn_sparse_log_read(s->pool, &s->cursor, r, SP_LOG_RANGES);
        if (n < 0) { g_st.rescans++; sync_span(s, 0, size, rec); for (uint32_t z = 0; z < s->p.geom.layers; z++) s->tdirty[z] = 1; }
        else for (int i = 0; i < n; i++) {
            uint64_t lo = r[i].lo > s->voff ? r[i].lo - s->voff : 0, hi = r[i].hi > s->voff ? r[i].hi - s->voff : 0;
            if (hi > size) hi = size;
            if (lo >= hi) continue;
            sync_span(s, lo & ~(uint64_t)(SP_PAGE - 1), (hi + SP_PAGE - 1) & ~(uint64_t)(SP_PAGE - 1), rec);
        }
    }
    for (uint32_t z = 0; z < s->p.geom.layers; z++) if (s->tdirty[z]) { s->tdirty[z] = 0; sync_tail(s, z); }
    up_flush(s->image);
    uint64_t binds1 = g_batch ? g_batch->binds + g_batch->zero + g_batch->unbinds + g_batch->rebinds : 0;
    int did = g_st.uploads + g_st.tail_uploads != before || binds1 != binds0;
    pthread_mutex_unlock(&g_sp_mu);
    return did;
}
void vk_sparse_img_written(vk_sp_img *s) {
    if (!s) return;
    pthread_mutex_lock(&g_sp_mu);
    if (s->undrawn) {
        uint64_t marked = 0;
        for (uint32_t p = 0; p < s->nplaces; p++) {
            uint32_t v = s->place[p];
            if (!v || v == SP_ZERO) continue;
            sp_page *pg = pg_of(v - 1);
            if (!pg->priv && !pg->drawn) { pg->drawn = 1; g_st.pages_drawn++; marked++; }
        }
        s->undrawn = 0;
        if (marked) { g_st.drawn_marks += marked; g_st.drawn_writes++; }   /* coarse (NO:118): one write pins every shared page bound now */
    }
    if (s->rt && s->nzero && g_zero[s->p.fcls].buf) g_zero[s->p.fcls].dirty = 1;
    pthread_mutex_unlock(&g_sp_mu);
}
int vk_sparse_img_covers_zero(vk_sp_img *s, uint32_t layer, uint32_t layers, uint32_t level, VkOffset2D at, VkExtent2D size) {
    if (!s || !size.width || !size.height || at.x < 0 || at.y < 0) return 0;
    const nvn_sp_geom *g = &s->p.geom;
    if (level >= g->tiled) return 0;
    pthread_mutex_lock(&g_sp_mu);
    uint32_t tx0 = (uint32_t)at.x / g->tw, ty0 = (uint32_t)at.y / g->th;
    uint32_t tx1 = SP_MIN(((uint32_t)at.x + size.width - 1) / g->tw, g->tx[level] - 1), ty1 = SP_MIN(((uint32_t)at.y + size.height - 1) / g->th, g->ty[level] - 1);
    uint32_t hits = 0;
    for (uint32_t z = layer; z < layer + layers && z < g->layers; z++)
        for (uint32_t y = ty0; y <= ty1; y++)
            for (uint32_t x = tx0; x <= tx1; x++) {
                uint32_t p = z * g->per_layer + g->first[level] + y * g->tx[level] + x;
                if (p < s->nplaces && s->place[p] == SP_ZERO) hits++;
            }
    if (hits) {
        g_st.zero_writes++;
        if (!s->red_zero) {
            s->red_zero = 1;
            SPRED(64, "[sparse] GPU write into ser %llu (level %u layers %u+%u at %d,%d %ux%u) covers %u unmapped places (dropped on hardware): its zero page is made zero again at the end of the submission%s",
                  (unsigned long long)s->serial, level, layer, layers, at.x, at.y, size.width, size.height, hits,
                  g_zero[s->p.fcls].buf && (s->p.fcls != FC_ASTC8 || g_zero[s->p.fcls].patbuf) ? "" : " (no: this class has no way to, red above)");
        }
        if (g_zero[s->p.fcls].buf) g_zero[s->p.fcls].dirty = 1;
    }
    pthread_mutex_unlock(&g_sp_mu);
    return hits > 0;
}
uint32_t vk_sparse_img_covers_unbound(vk_sp_img *s, uint32_t layer, uint32_t layers, uint32_t level, VkOffset2D at, VkExtent2D size) {
    if (!s || !size.width || !size.height || at.x < 0 || at.y < 0) return 0;
    const nvn_sp_geom *g = &s->p.geom;
    if (level >= g->tiled) return 0;   /* the tail: bound whole with the image */
    pthread_mutex_lock(&g_sp_mu);
    uint32_t tx0 = (uint32_t)at.x / g->tw, ty0 = (uint32_t)at.y / g->th;
    uint32_t tx1 = SP_MIN(((uint32_t)at.x + size.width - 1) / g->tw, g->tx[level] - 1), ty1 = SP_MIN(((uint32_t)at.y + size.height - 1) / g->th, g->ty[level] - 1);
    uint32_t hits = 0, places = 0;
    for (uint32_t z = layer; z < layer + layers && z < g->layers; z++)
        for (uint32_t y = ty0; y <= ty1; y++)
            for (uint32_t x = tx0; x <= tx1; x++) {
                uint32_t p = z * g->per_layer + g->first[level] + y * g->tx[level] + x;
                if (p < s->nplaces) { places++; if (!s->place[p]) hits++; }
            }
    if (hits) {
        g_st.unbound_draws++;
        if (!s->red_unbound) {
            s->red_unbound = 1;
            SPRED(64, "[sparse] draw into native RT ser %llu (level %u layers %u+%u at %d,%d %ux%u) covers %u of %u places with no page (TOTK_OHOS_SPARSE_ZERO=%s; residencyNonResidentStrict %d): %s",
                  (unsigned long long)s->serial, level, layer, layers, at.x, at.y, size.width, size.height, hits, places, C.zero_all ? "all" : "unmap",
                  g_caps.nonresident_strict, C.rt_unbound == 1 ? "its draws there are skipped (TOTK_OHOS_SPARSE_RT_UNBOUND=skip)" :
                  "drawn (the driver decides what such writes do; TOTK_OHOS_SPARSE_RT_UNBOUND=skip / zero to compare)");
        }
    }
    pthread_mutex_unlock(&g_sp_mu);
    return hits;
}
int vk_sparse_rt_unbound_mode(void) { return C.rt_unbound; }
static void img_release_places(vk_sp_img *s, uint64_t rec) {
    for (uint32_t p = 0; p < s->nplaces; p++) {
        uint32_t v = s->place[p];
        if (!v) continue;
        if (v != SP_ZERO) page_unref(v - 1, rec);
        place_set(s, p, 0);
    }
}
void vk_sparse_img_retire(vk_sp_img *s) {
    if (!s) return;
    pthread_mutex_lock(&g_sp_mu);
    uint64_t rec = g_ready ? E.recording() : 0;
    if (!s->retired) {
        s->retired = 1;
        img_release_places(s, rec);
        if (s->prev) s->prev->next = s->next; else if (g_live == s) g_live = s->next;
        if (s->next) s->next->prev = s->prev;
        s->prev = NULL; s->next = g_dead_list; g_dead_list = s;
        s->retire_after = rec;
        if (s->rt) g_va_rt -= s->va; else g_va_tex -= s->va;
        g_va_pending += s->va;
        g_st.images[s->p.route]--; g_st.va_bytes = g_va_tex + g_va_rt; g_st.va_rt_bytes = g_va_rt;
    }
    pthread_mutex_unlock(&g_sp_mu);
}
void vk_sparse_img_describe(const vk_sp_img *s, char *buf, size_t n) {
    if (!s) { snprintf(buf, n, "-"); return; }
    snprintf(buf, n, "sparse %s VA %llu MiB, places shared %u private %u zero %u of %u%s%s", g_route_name[s->p.route], (unsigned long long)(s->va >> 20),
             s->nshared, s->npriv, s->nzero, s->nplaces, vk_sparse_img_dead(s) ? ", pool gone" : "", s->retired ? ", retired" : "");
}
void vk_sparse_img_region(vk_sp_img *s, uint32_t layer, uint32_t level, VkOffset2D at, VkExtent2D size, char *buf, size_t n,
                          uint32_t *places, uint32_t *unbound, uint32_t *zero) {
    uint32_t np = 0, nu = 0, nz = 0;
    if (!s) { if (buf && n) snprintf(buf, n, "-"); }
    else {
        pthread_mutex_lock(&g_sp_mu);
        if (buf && n) vk_sparse_img_describe(s, buf, n);
        const nvn_sp_geom *g = &s->p.geom;
        if (size.width && size.height && at.x >= 0 && at.y >= 0 && level < g->tiled && layer < g->layers) {
            uint32_t tx0 = (uint32_t)at.x / g->tw, ty0 = (uint32_t)at.y / g->th;
            uint32_t tx1 = SP_MIN(((uint32_t)at.x + size.width - 1) / g->tw, g->tx[level] - 1), ty1 = SP_MIN(((uint32_t)at.y + size.height - 1) / g->th, g->ty[level] - 1);
            for (uint32_t y = ty0; y <= ty1; y++)
                for (uint32_t x = tx0; x <= tx1; x++) {
                    uint32_t p = layer * g->per_layer + g->first[level] + y * g->tx[level] + x;
                    if (p < s->nplaces) { np++; if (!s->place[p]) nu++; else if (s->place[p] == SP_ZERO) nz++; }
                }
        }
        pthread_mutex_unlock(&g_sp_mu);
    }
    if (places) *places = np;
    if (unbound) *unbound = nu;
    if (zero) *zero = nz;
}

/* ---------- placeholder and whole routes ---------- */
void vk_sparse_placeholder_shape(const tex_t *t, uint32_t *w, uint32_t *h, uint32_t *levels, uint32_t *layers) {
    uint32_t tw = t->d.width ? t->d.width : 1, th = t->d.height ? t->d.height : 1;
    *w = SP_MIN(tw, 32u); *h = SP_MIN(th, 32u);
    uint32_t big = SP_MAX(*w, *h), most = 1; while (big > 1) { big >>= 1; most++; }
    *levels = SP_MIN(t->d.levels ? (uint32_t)t->d.levels : 1u, most);
    *layers = t->d.target == 4 ? (t->d.depth ? t->d.depth : 1) : 1;
    int bc6 = t->d.format == 0x4f || t->d.format == 0x50;
    SPRED(32, "[sparse] %s ser %llu %ux%ux%u fmt %#x (%llu MiB of storage): placeholder %ux%u, %u levels, %u layers, zeros%s",
          bc6 ? "BC6H array" : "texture", (unsigned long long)t->serial, t->d.width, t->d.height, *layers, t->d.format,
          (unsigned long long)(t->L.size >> 20), *w, *h, *levels, *layers, bc6 ? " (atlas B is P3 phase 2)" : " (native image not made)");
}
int vk_sparse_whole_changed(const tex_t *t, uint64_t *seq) {   /* *seq: the log cursor + 1 (0: never read) */
    if (!t->pool) return 0;
    uint64_t now = nvn_sparse_log_seq(t->pool);
    if (!*seq) { *seq = now + 1; return 1; }
    uint64_t cursor = *seq - 1;
    if (cursor == now) return 0;
    nvn_sp_range r[64];
    int n = nvn_sparse_log_read(t->pool, &cursor, r, 64);
    *seq = cursor + 1;
    if (n < 0) return 1;
    uint64_t lo = (uint64_t)t->off, hi = lo + t->L.size;
    for (int i = 0; i < n; i++) if (r[i].lo < hi && r[i].hi > lo) return 1;
    return 0;
}
uint64_t vk_sparse_whole_read(const tex_t *t, void *dst) {
    if (!t->pool) { memset(dst, 0, (size_t)t->L.size); return t->L.size; }
    return nvn_sparse_copy(t->pool, dst, (uint64_t)t->off, t->L.size, 0);
}

/* ---------- submissions ---------- */
static VkSemaphore g_bind_sem, g_sub_sem;
static uint64_t g_bind_val, g_bind_seen, g_sub_last;             /* the queue caller's: last bind value queued, last seen reached, last slot signalled */
static VkCommandPool g_init_pool;
static struct { VkCommandBuffer cb; uint64_t value; } *g_init_cbs; static uint32_t g_ninit_cbs;
static uint64_t g_mem_last_ns;
static _Atomic uint64_t g_mem_due_ns;   /* a memory line due then (3 s after the first batch of >= 1,000 zero-page binds) */
static _Atomic int g_zero_batch_seen;
/* ---------- whole images (mkw-boot8 review: what the title screen's GL 4.4 GiB is made of) ----------
   vk_res notes each ordinary image it makes for a WHOLE-route texture of a SPARSE pool (the whole render targets of the RT
   allowance, the depth arrays, the small textures) with its memory size, and its retirement; the memory line and the
   300-frame report give their total, the render targets' part and the largest. g_sp_mu. */
typedef struct { const void *key; uint64_t serial, bytes; uint32_t w, h, layers; int fmt, rt, fam; } sp_whole;
static sp_whole *g_whole; static uint32_t g_nwhole, g_capwhole;
static uint64_t g_whole_bytes, g_whole_rt_bytes, g_whole_fam_bytes;   /* own memory (RT part); on shared family memory, apart */
static void whole_count(const sp_whole *x, int sign) {
    uint64_t d = sign > 0 ? x->bytes : (uint64_t)0 - x->bytes;
    if (x->fam) g_whole_fam_bytes += d;
    else { g_whole_bytes += d; if (x->rt) g_whole_rt_bytes += d; }
}
/* add 1 for a key already noted: its size and kind are updated (vk_res img_upgrade made it again; review of the boot8 fix).
   rt bit 0: a render target; bit 1: on shared (alias family) memory, which GL counts once for all the images on it: shown
   apart, not added to the total. */
void vk_sparse_whole_note(const void *key, uint64_t serial, uint32_t w, uint32_t h, uint32_t layers, int nvn_fmt, uint64_t bytes, int rt, int add) {
    pthread_mutex_lock(&g_sp_mu);
    uint32_t i = 0; while (i < g_nwhole && g_whole[i].key != key) i++;
    sp_whole x = {key, serial, bytes, w, h, layers, nvn_fmt, rt & 1, !!(rt & 2)};
    if (add && i < g_nwhole) { whole_count(&g_whole[i], -1); g_whole[i] = x; whole_count(&x, 1); }
    else if (add) {
        if (g_nwhole == g_capwhole) {
            uint32_t cap = g_capwhole ? 2 * g_capwhole : 64; sp_whole *v = realloc(g_whole, cap * sizeof *v);
            if (!v) { pthread_mutex_unlock(&g_sp_mu); return; }
            g_whole = v; g_capwhole = cap;
        }
        g_whole[g_nwhole++] = x; whole_count(&x, 1);
    } else if (i < g_nwhole) {
        whole_count(&g_whole[i], -1);
        g_whole[i] = g_whole[--g_nwhole];
    }
    pthread_mutex_unlock(&g_sp_mu);
}
/* "whole images N MiB in K (render targets R MiB); largest: ser S WxHxL fmt F M MiB[ RT], ..." (the three largest);
   the share's parts after it. g_sp_mu. */
static void whole_text_locked(char *b, size_t n) {
    int top[3] = {-1, -1, -1}; uint32_t nfam = 0;
    for (uint32_t i = 0; i < g_nwhole; i++) {
        if (g_whole[i].fam) { nfam++; continue; }
        for (int k = 0; k < 3; k++)
            if (top[k] < 0 || g_whole[i].bytes > g_whole[top[k]].bytes) { for (int m = 2; m > k; m--) top[m] = top[m - 1]; top[k] = (int)i; break; }
    }
    size_t o = (size_t)snprintf(b, n, "whole images %llu MiB in %u (render targets %llu MiB; %u more on shared family memory, %llu MiB, not added)",
                                (unsigned long long)(g_whole_bytes >> 20), g_nwhole - nfam, (unsigned long long)(g_whole_rt_bytes >> 20), nfam,
                                (unsigned long long)(g_whole_fam_bytes >> 20));
    for (int k = 0; k < 3 && top[k] >= 0 && o < n; k++) {
        const sp_whole *w = &g_whole[top[k]];
        o += (size_t)snprintf(b + o, n - o, "%s ser %llu %ux%ux%u fmt %#x %llu MiB%s", k ? "," : "; largest:", (unsigned long long)w->serial, w->w, w->h,
                              w->layers, w->fmt, (unsigned long long)(w->bytes >> 20), w->rt ? " RT" : "");
    }
    if (o < n) snprintf(b + o, n - o, "; share %llu of %llu MiB (device pages %llu + tails %llu + whole render targets %llu of the RT allowance %llu)",
                        (unsigned long long)((sp_pool_bytes() + g_rtw_bytes) >> 20), (unsigned long long)(C.share >> 20),
                        (unsigned long long)(((uint64_t)g_nblk * SP_BLOCK_BYTES) >> 20), (unsigned long long)(g_st.tail_bytes >> 20),
                        (unsigned long long)(g_rtw_bytes >> 20), (unsigned long long)(C.rt_whole_cap >> 20));
}
/* The process's VmRSS and RssShmem (KiB, /proc/self/status; 0 unknown): the untouched pages a sync reads count there, not in
   GL (review of the boot8 fix). */
static void proc_mem(uint64_t *rss, uint64_t *shmem) {
    *rss = *shmem = 0;
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return;
    char line[160]; unsigned long long v;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "VmRSS: %llu", &v) == 1) *rss = v;
        else if (sscanf(line, "RssShmem: %llu", &v) == 1) *shmem = v;
    }
    fclose(f);
}
/* "process VmRSS .. RssShmem ..; guest mappings ..; untouched pages not read .., bind infos .., bind retries ..": the
   third memory line (review of the boot8 fix: what a first sync reads, the mappings finalized pools leave behind) */
static void proc_text(char *b, size_t n) {
    uint64_t rss, shm; proc_mem(&rss, &shm);
    static long mmc = -2;
    if (mmc == -2) { FILE *f = fopen("/proc/sys/vm/max_map_count", "r"); mmc = -1; if (f) { if (fscanf(f, "%ld", &mmc) != 1) mmc = -1; fclose(f); } }
    uint64_t gm[4] = {0, 0, 0, 0}; int have = E.guest_maps && E.guest_maps(gm);
    char mm[24]; if (mmc >= 0) snprintf(mm, sizeof mm, "%ld", mmc); else snprintf(mm, sizeof mm, "?");
    size_t o = (size_t)snprintf(b, n, "process VmRSS %llu MiB RssShmem %llu MiB", (unsigned long long)(rss >> 10), (unsigned long long)(shm >> 10));
    if (have && o < n)
        o += (size_t)snprintf(b + o, n - o, "; guest mappings %s%llu (vm.max_map_count %s), patches of finalized pools %llu in the table (%llu made), views remapped over a native buffer %llu",
                              gm[3] ? "" : "? ", (unsigned long long)gm[3], mm, (unsigned long long)gm[0], (unsigned long long)gm[1], (unsigned long long)gm[2]);
    if (o < n)
        snprintf(b + o, n - o, "; untouched pages not read %llu, bind infos %llu, bind retries %llu", (unsigned long long)g_st.hole_skips,
                 (unsigned long long)atomic_load_explicit(&g_q_infos, memory_order_relaxed), (unsigned long long)atomic_load_explicit(&g_q_retries, memory_order_relaxed));
}
static void memory_line(void) {
    uint64_t img = 0, total = 0; int have = E.memory != NULL;
    if (have) E.memory(&img, &total);
    uint64_t pending = g_npend; unsigned zero_kib = 0;
    for (int f = 0; f < FC_N; f++) zero_kib += (g_zero[f].mem ? SP_PAGE >> 10 : 0u) + (g_zero[f].pat ? SP_PAGE >> 10 : 0u);
    uint64_t k[4] = {0, 0, 0, 0}; char gl[200] = "";
    if (E.gpu_memory && E.gpu_memory(k))
        snprintf(gl, sizeof gl, "; GL %llu MiB graph %llu MiB, system GpuTotalUsed %llu MiB of the kill line %llu MiB (32%% of MemTotal)",
                 (unsigned long long)(k[0] >> 10), (unsigned long long)(k[1] >> 10), (unsigned long long)(k[2] >> 10), (unsigned long long)(k[3] * 32 / 100 >> 10));
    SPLOG("[sparse] memory: device pages %llu MiB in %u blocks (%llu pages used: shared %llu private %llu drawn %llu cached %llu pending %llu; cap %llu MiB, %llu refused, %llu blocks refused at 80%% of the kill line), tails %llu KiB, zero pages %u KiB (draws over never-bound places %llu); native images TEX %llu RT %llu, VA %llu MiB (RT %llu), placeholders %llu, whole %llu; other images %s%llu MiB, all Vulkan memory %s%llu MiB%s",
          (unsigned long long)((uint64_t)g_nblk * SP_BLOCK_BYTES >> 20), g_nblk, (unsigned long long)g_st.pages_used, (unsigned long long)g_st.pages_shared,
          (unsigned long long)g_st.pages_private, (unsigned long long)g_st.pages_drawn, (unsigned long long)g_st.pages_cached, (unsigned long long)pending,
          (unsigned long long)(g_pool_cap >> 20), (unsigned long long)g_st.pages_refused, (unsigned long long)g_st.gl_gate, (unsigned long long)(g_st.tail_bytes >> 10),
          zero_kib, (unsigned long long)g_st.unbound_draws,
          (unsigned long long)g_st.images[VK_SP_ROUTE_TEX], (unsigned long long)g_st.images[VK_SP_ROUTE_RT], (unsigned long long)((g_va_tex + g_va_rt) >> 20),
          (unsigned long long)(g_va_rt >> 20), (unsigned long long)g_st.images[VK_SP_ROUTE_PLACEHOLDER], (unsigned long long)g_st.images[VK_SP_ROUTE_WHOLE],
          have ? "" : "? ", (unsigned long long)(img >> 20), have ? "" : "? ", (unsigned long long)(total >> 20), gl);
    char wt[560]; whole_text_locked(wt, sizeof wt);
    SPLOG("[sparse] memory: %s", wt);
    char pm[400]; proc_text(pm, sizeof pm);
    SPLOG("[sparse] memory: %s", pm);
}
/* The zero-page guard (review of the boot7 fix). Does one zero page bound at thousands of places count once in the system's
   GL, or per place? The probe measured bound real memory and unbound images only, the default is ZERO=all, and per-place
   accounting would reach the GPU_LEAK_KILL line within seconds of the first ASTC array (23,188 places, 1.45 GiB of VA):
   a signal 9 with no crash record. The seal of the first batch with >= 1,000 zero binds takes a baseline (the monitor's
   GL, all Vulkan memory the backend holds) and counts the zero places of every batch after it; every 2 s (and with each
   memory line) the guard compares: GL grown by more than the Vulkan memory, by more than max(256 MiB, half the zero
   places' 64 KiB), is per-place accounting, and the guard turns TOTK_OHOS_SPARSE_ZERO to unmap (places not mapped yet
   stay unbound from then on; bound ones stay). The other answer ("count once") waits for 1 GiB of zero places (16,384:
   the first ASTC array) and 6 s more, so per-place accounting would show by then. g_sp_mu. */
#define SP_ZG_BIG 16384u
static struct { int taken, done; uint64_t places, gl_kib, vk_bytes, at_ns, big_ns; } g_zg;
static void zero_guard_base(uint64_t places, uint64_t gl_kib, uint64_t vk_bytes, uint64_t at_ns) {
    memset(&g_zg, 0, sizeof g_zg);
    g_zg.taken = 1; g_zg.places = places; g_zg.at_ns = at_ns; g_zg.gl_kib = gl_kib; g_zg.vk_bytes = vk_bytes;
    if (places >= SP_ZG_BIG) g_zg.big_ns = at_ns;
    if (!C.zero_all) g_zg.done = 1;
    else if (!gl_kib) { g_zg.done = 1; sp_log(1, "[sparse] zero-page guard off: no GL reading (TOTK_OHOS_SPARSE_GL_S, HiDebug) at the first large zero-page batch (%llu places)", (unsigned long long)places); }
}
static void zero_guard_seal(const vk_sp_batch *b, uint64_t now) {
    if (!b || !b->zero) return;
    if (!g_zg.taken) {
        if (b->zero < 1000) return;
        uint64_t k[4] = {0, 0, 0, 0}, img = 0, total = 0;
        if (E.memory) E.memory(&img, &total);
        zero_guard_base(b->zero, E.gpu_memory && E.gpu_memory(k) ? k[0] : 0, total, now);
        return;
    }
    if (g_zg.done) return;
    g_zg.places += b->zero;
    if (!g_zg.big_ns && g_zg.places >= SP_ZG_BIG) g_zg.big_ns = now;
}
static void zero_guard_check(uint64_t now) {
    if (!g_zg.taken || g_zg.done) return;
    if (!C.zero_all) { g_zg.done = 1; return; }
    uint64_t k[4] = {0, 0, 0, 0}, img = 0, total = 0;
    if (!E.gpu_memory || !E.gpu_memory(k) || !k[0]) return;
    if (E.memory) E.memory(&img, &total);
    int64_t dgl = ((int64_t)k[0] - (int64_t)g_zg.gl_kib) * 1024, dvk = (int64_t)total - (int64_t)g_zg.vk_bytes;
    int64_t excess = dgl - (dvk > 0 ? dvk : 0);
    uint64_t lim = SP_MAX(SP_MIB(256), g_zg.places * SP_PAGE / 2);
    if (excess > (int64_t)lim) {
        C.zero_all = 0; g_zg.done = 1;
        sp_log(1, "[sparse] zero-page guard: GL grew %+lld MiB, the Vulkan memory %+lld MiB, since the first large zero-page batch (%llu zero places since, %.1f s ago): zero pages count per place in GL; TOTK_OHOS_SPARSE_ZERO=unmap from now on (places not mapped yet stay unbound)",
               (long long)(dgl / 1048576), (long long)(dvk / 1048576), (unsigned long long)g_zg.places, (now - g_zg.at_ns) / 1e9);
    } else if (g_zg.big_ns && now - g_zg.big_ns >= 6000000000ull) {
        g_zg.done = 1;
        SPLOG("[sparse] zero-page guard: GL grew %+lld MiB, the Vulkan memory %+lld MiB, in %.1f s after the first large zero-page batch (%llu zero places since): zero pages count once, TOTK_OHOS_SPARSE_ZERO=all stays",
              (long long)(dgl / 1048576), (long long)(dvk / 1048576), (now - g_zg.at_ns) / 1e9, (unsigned long long)g_zg.places);
    }
}
vk_sp_batch *vk_sparse_seal(VkCommandBuffer main_cb) {
    if (!g_inited) return NULL;   /* TOTK_OHOS_SPARSE=0: never initialized, nothing at all (the boot4 control) */
    pthread_mutex_lock(&g_sp_mu);
    int any = 0;
    for (int f = 0; f < FC_N; f++) if (g_zero[f].dirty && g_zero[f].buf) any = 1;
    if (any && main_cb) {
        barrier_all(main_cb);
        for (int f = 0; f < FC_N; f++) if (g_zero[f].dirty && g_zero[f].buf) { g_st.zero_clears += (uint64_t)zero_again(main_cb, (uint8_t)f); g_zero[f].dirty = 0; }
        barrier_all(main_cb);
    }
    /* every TOTK_OHOS_SPARSE_MEM_S seconds (default 5): the line to hold against the system's GPU_LEAK_KILL (boot5: killed at
       31 s with 2-3.5 GB of live images); the zero-page guard checks with each of them in its 15 s, and every 2 s besides */
    uint64_t now = sp_now_ns(), due = atomic_load_explicit(&g_mem_due_ns, memory_order_relaxed);
    if (due && now >= due) { atomic_store_explicit(&g_mem_due_ns, 0, memory_order_relaxed); g_mem_last_ns = now; SPLOG("[sparse] memory 3 s after the first large zero-page batch:"); memory_line(); zero_guard_check(now); }
    else if (C.mem_period_ns && now - g_mem_last_ns >= C.mem_period_ns) { g_mem_last_ns = now; memory_line(); zero_guard_check(now); }
    else if (g_zg.taken && !g_zg.done && now - g_zg.at_ns >= 2000000000ull) {
        static uint64_t last; if (now - last >= 2000000000ull) { last = now; zero_guard_check(now); }
    }
    vk_sp_batch *b = g_batch; g_batch = NULL;
    if (b && !b->ng && !b->ninit) { batch_free(b); b = NULL; }
    zero_guard_seal(b, now);   /* before the queue binds them */
    pthread_mutex_unlock(&g_sp_mu);
    return b;
}
static VkCommandBuffer init_cb_get(uint64_t *slot) {
    uint64_t done = 0; K.vkGetSemaphoreCounterValue(E.device, g_bind_sem, &done);
    for (uint32_t i = 0; i < g_ninit_cbs; i++)
        if (g_init_cbs[i].value <= done) { K.vkResetCommandBuffer(g_init_cbs[i].cb, 0); *slot = i; return g_init_cbs[i].cb; }
    void *n = realloc(g_init_cbs, (g_ninit_cbs + 1) * sizeof *g_init_cbs); if (!n) abort();
    g_init_cbs = n;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_init_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (K.vkAllocateCommandBuffers(E.device, &ai, &cb)) return VK_NULL_HANDLE;
    g_init_cbs[g_ninit_cbs].cb = cb; g_init_cbs[g_ninit_cbs].value = UINT64_MAX; *slot = g_ninit_cbs++;
    return cb;
}
/* Step 1 of vk_sparse_queue: the new images' only layout transition, before anything is bound to them. */
static VkResult queue_init(vk_sp_batch *b, uint64_t *value) {
    uint64_t slot; VkCommandBuffer cb = init_cb_get(&slot);
    if (!cb) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkImageMemoryBarrier2 *ib = calloc(b->ninit, sizeof *ib); if (!ib) abort();
    for (uint32_t i = 0; i < b->ninit; i++)
        ib[i] = (VkImageMemoryBarrier2){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = b->init[i].image,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, b->init[i].levels, 0, b->init[i].layers}};
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkResult r = K.vkBeginCommandBuffer(cb, &bi);
    if (!r) {
        VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = b->ninit, .pImageMemoryBarriers = ib};
        K.vkCmdPipelineBarrier2(cb, &di);
        r = K.vkEndCommandBuffer(cb);
    }
    free(ib);
    if (r) { g_init_cbs[slot].value = 0; return r; }   /* the command buffer is free again (vk_sparse_queue may try once more) */
    uint64_t v = g_bind_val + 1;
    VkCommandBufferSubmitInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cb};
    VkSemaphoreSubmitInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = g_bind_sem, .value = v, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    VkSubmitInfo2 s = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &ci, .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &si};
    if ((r = K.vkQueueSubmit2(E.queue, 1, &s, VK_NULL_HANDLE))) { g_init_cbs[slot].value = 0; return r; }   /* nothing submitted, the value not used */
    g_bind_val = v;
    g_init_cbs[slot].value = v; *value = v;
    return VK_SUCCESS;
}
/* Step 2 of vk_sparse_queue: the batch's binds as bind infos of at most `chunk` binds (0: one bind info), in group order,
   chained on the bind timeline: the first waits for init_val and the previous slot (prev_sub) when they are set, each later
   one for the value the one before signals; each signals the next value after g_bind_val. One vkQueueBindSparse; on
   success g_bind_val is the last value. *ninfo: the bind infos made. */
static VkResult bind_submit(const vk_sp_batch *b, uint32_t chunk, uint64_t init_val, uint64_t prev_sub, uint32_t *ninfo) {
    if (!chunk) chunk = UINT32_MAX;
    uint32_t cap_i = 0, cap_o = 0;
    for (uint32_t i = 0; i < b->ng; i++) {   /* a group starts where the open bind info has room left: one piece more at most */
        if (b->g[i].n) cap_i += (uint32_t)(((uint64_t)b->g[i].n + chunk - 1) / chunk) + 1;
        if (b->g[i].on) cap_o += (uint32_t)(((uint64_t)b->g[i].on + chunk - 1) / chunk) + 1;
    }
    uint32_t cap_b = cap_i + cap_o + 1;
    VkSparseImageMemoryBindInfo *ii = calloc(cap_i ? cap_i : 1, sizeof *ii);
    VkSparseImageOpaqueMemoryBindInfo *oi = calloc(cap_o ? cap_o : 1, sizeof *oi);
    VkBindSparseInfo *bi = calloc(cap_b, sizeof *bi);
    VkTimelineSemaphoreSubmitInfo *ti = calloc(cap_b, sizeof *ti);
    VkSemaphore *ws = calloc(2 * (size_t)cap_b, sizeof *ws);
    uint64_t *wv = calloc(2 * (size_t)cap_b, sizeof *wv), *sv = calloc(cap_b, sizeof *sv);
    if (!ii || !oi || !bi || !ti || !ws || !wv || !sv) abort();
    uint32_t ki = 0, ko = 0, n = 0, in = 0;   /* image / opaque bind infos made, bind infos opened, binds in the open one */
    for (uint32_t i = 0; i < b->ng; i++)
        for (int opaque = 1; opaque >= 0; opaque--) {   /* tails first, as one bind info held them before */
            uint32_t cnt = opaque ? b->g[i].on : b->g[i].n;
            for (uint32_t off = 0; off < cnt; ) {
                if (!n || in == chunk) {   /* open the next bind info: its arrays start where the made ones end */
                    VkBindSparseInfo *x = &bi[n];
                    x->sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO; x->pImageBinds = ii + ki; x->pImageOpaqueBinds = oi + ko;
                    n++; in = 0;
                }
                uint32_t take = SP_MIN(chunk - in, cnt - off);
                VkBindSparseInfo *x = &bi[n - 1];
                if (opaque) { oi[ko++] = (VkSparseImageOpaqueMemoryBindInfo){b->g[i].image, take, b->g[i].ob + off}; x->imageOpaqueBindCount++; }
                else { ii[ki++] = (VkSparseImageMemoryBindInfo){b->g[i].image, take, b->g[i].b + off}; x->imageBindCount++; }
                in += take; off += take;
            }
        }
    for (uint32_t k = 0; k < n; k++) {
        VkSemaphore *w = ws + 2 * k; uint64_t *v = wv + 2 * k; uint32_t nw = 0;
        if (!k) {
            if (init_val) { w[nw] = g_bind_sem; v[nw++] = init_val; }
            if (prev_sub) { w[nw] = g_sub_sem; v[nw++] = prev_sub; }
        } else { w[nw] = g_bind_sem; v[nw++] = g_bind_val + k; }   /* the bind info before (bind infos of one call may run out of order) */
        sv[k] = g_bind_val + k + 1;
        ti[k] = (VkTimelineSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = nw, .pWaitSemaphoreValues = v,
                                                .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &sv[k]};
        bi[k].pNext = &ti[k]; bi[k].waitSemaphoreCount = nw; bi[k].pWaitSemaphores = w;
        bi[k].signalSemaphoreCount = 1; bi[k].pSignalSemaphores = &g_bind_sem;
    }
    VkResult r = VK_SUCCESS;
#ifdef VK_SPARSE_TESTS
    if (C.fail_binds > 0) { C.fail_binds--; r = VK_ERROR_OUT_OF_DEVICE_MEMORY; } else
#endif
    if (n) r = K.vkQueueBindSparse(E.queue, n, bi, VK_NULL_HANDLE);
    if (!r) g_bind_val += n;
    *ninfo = n;
    free(ii); free(oi); free(bi); free(ti); free(ws); free(wv); free(sv);
    return r;
}
static int sp_oom(VkResult r) { return r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY; }
VkResult vk_sparse_queue(vk_sp_batch *b, uint64_t slot_value, VkSemaphoreSubmitInfo wait[1], uint32_t *nwait, VkSemaphoreSubmitInfo signal[1], uint32_t *nsignal) {
    *nwait = 0; *nsignal = 0;
    if (!g_ready) { batch_free(b); return VK_SUCCESS; }
    VkResult r = VK_SUCCESS;
    if (b) {
        uint64_t init_val = 0;
        if (b->ninit && (r = queue_init(b, &init_val)) && sp_oom(r)) {   /* nothing was submitted: once more with the queue idle */
            sp_log(1, "[sparse] init of %u new sparse images for slot %llu failed (%d): tried again after vkQueueWaitIdle", b->ninit, (unsigned long long)slot_value, (int)r);
            K.vkQueueWaitIdle(E.queue); atomic_fetch_add_explicit(&g_q_retries, 1, memory_order_relaxed);
            r = queue_init(b, &init_val);
        }
        if (r) goto out;
        uint32_t nb = 0;
        for (uint32_t i = 0; i < b->ng; i++) nb += b->g[i].n + b->g[i].on;
        if (nb) {
            int waited_prev = b->waits_prev && g_sub_last;
            uint32_t ninfo = 0;
            uint64_t t0 = sp_now_ns();
            r = bind_submit(b, C.bind_chunk, init_val, waited_prev ? g_sub_last : 0, &ninfo);
            if (sp_oom(r)) {
                /* Out of memory: nothing was bound and no semaphore touched (the spec's failure of vkQueueBindSparse). The first
                   native images on the phone bind thousands of places in one batch where the probe bound 1,024 at most
                   (review of the boot8 fix): once more with the queue idle, in bind infos of 64. */
                uint64_t k[4] = {0, 0, 0, 0}, im = 0, all = 0; int gl = E.gpu_memory && E.gpu_memory(k);
                if (E.memory) E.memory(&im, &all);
                sp_log(1, "[sparse] vkQueueBindSparse of %u binds in %u bind infos for slot %llu failed (%d; GL %s%llu MiB, Vulkan memory %s%llu MiB): tried again after vkQueueWaitIdle in bind infos of 64",
                       nb, ninfo, (unsigned long long)slot_value, (int)r, gl ? "" : "? ", (unsigned long long)(k[0] >> 10), E.memory ? "" : "? ", (unsigned long long)(all >> 20));
                K.vkQueueWaitIdle(E.queue); atomic_fetch_add_explicit(&g_q_retries, 1, memory_order_relaxed);
                r = bind_submit(b, 64, init_val, waited_prev ? g_sub_last : 0, &ninfo);
            }
            uint64_t dt = sp_now_ns() - t0;
            if (r) sp_log(1, "[sparse] vkQueueBindSparse of %u binds (%u new, %u zero, %u unbind, %u rebind, %u tail) for slot %llu failed: %d",
                          nb, b->binds, b->zero, b->unbinds, b->rebinds, b->tails, (unsigned long long)slot_value, (int)r);
            atomic_fetch_add_explicit(&g_q_binds, nb, memory_order_relaxed); atomic_fetch_add_explicit(&g_q_batches, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_q_infos, ninfo, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_q_bind_ns, dt, memory_order_relaxed);
            uint64_t mx = atomic_load_explicit(&g_q_bind_ns_max, memory_order_relaxed);
            while (dt > mx && !atomic_compare_exchange_weak_explicit(&g_q_bind_ns_max, &mx, dt, memory_order_relaxed, memory_order_relaxed)) {}
            if (dt > 4000000u || C.log >= 1)
                SPLOG("[sparse] batch for slot %llu: %u binds (%u new, %u zero, %u unbind, %u rebind), %u tail, %u init; %u bind infos; waits prev %d; %.2f ms in vkQueueBindSparse%s",
                      (unsigned long long)slot_value, nb, b->binds, b->zero, b->unbinds, b->rebinds, b->tails, b->ninit, ninfo, waited_prev, dt / 1e6, r ? " (failed)" : "");
            /* the GL reading to watch (review of P3 phase 1): does binding one zero page at thousands of places count once? */
            if (b->zero >= 1000 && !atomic_exchange_explicit(&g_zero_batch_seen, 1, memory_order_relaxed)) {
                atomic_store_explicit(&g_mem_due_ns, sp_now_ns() + 3000000000ull, memory_order_relaxed);
                uint64_t k[4] = {0, 0, 0, 0};
                if (E.gpu_memory && E.gpu_memory(k))
                    SPLOG("[sparse] first large zero-page batch (%u places onto one page a class) queued: GL %llu MiB, GpuTotalUsed %llu MiB now; the memory line in 3 s shows the change",
                          b->zero, (unsigned long long)(k[0] >> 10), (unsigned long long)(k[2] >> 10));
            }
        }
    }
out:
    /* the slot waits for every bind queued so far, until the bind timeline is seen there (then no wait is attached any more) */
    if (g_bind_val > g_bind_seen) {
        uint64_t done = 0;
        if (!K.vkGetSemaphoreCounterValue(E.device, g_bind_sem, &done) && done > g_bind_seen) g_bind_seen = done;
    }
    if (g_bind_val > g_bind_seen) {
        wait[0] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = g_bind_sem, .value = g_bind_val, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
        *nwait = 1;
    }
    if (atomic_load_explicit(&g_sub_on, memory_order_acquire) && slot_value > g_sub_last) {
        signal[0] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = g_sub_sem, .value = slot_value, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
        *nsignal = 1; g_sub_last = slot_value;
    }
    batch_free(b);
    return r;
}
void vk_sparse_collect(void) {
    if (!g_ready) return;
    pthread_mutex_lock(&g_sp_mu);
    size_t k = 0;
    for (size_t i = 0; i < g_npend; i++) {
        uint32_t id = g_pend[i]; sp_page *p = pg_of(id);
        if (!p->used || !p->pending || p->refs) { p->inpend = 0; continue; }   /* mapped again meanwhile */
        if (E.completed(p->free_after)) { p->inpend = 0; page_free_now(id); } else g_pend[k++] = id;
    }
    g_npend = k;
    for (vk_sp_img **at = &g_dead_list; *at; ) {
        vk_sp_img *s = *at;
        if (!E.completed(s->retire_after)) { at = &s->next; continue; }
        *at = s->next;
        if (s->tail_mem) { E.release(s->tail_mem); g_st.tail_bytes -= s->tail_mem_bytes; }
        g_va_pending -= s->va;
        __atomic_add_fetch(&g_budget_epoch, 1, __ATOMIC_RELEASE);   /* placeholders over the budget may try again */
        img_free(s);
    }
    uint32_t empty = 0;
    for (uint32_t b = 0; b < SP_MAX_BLOCKS; b++) {
        if (!g_blk[b] || g_blk[b]->used) continue;
        if (++empty <= C.spare) continue;
        E.release(g_blk[b]->mem); free(g_blk[b]); g_blk[b] = NULL; g_nblk--;
        g_st.blocks = g_nblk; g_st.block_bytes = (uint64_t)g_nblk * SP_BLOCK_BYTES;
    }
    pthread_mutex_unlock(&g_sp_mu);
}

/* ---------- pool hooks (nvn_sparse.h; game threads, no nvn_sparse lock held) ---------- */
/* Game threads. The serial is read under g_sp_mu (the recording thread syncs under it, so no sync is half done), and one
   more than the submission being recorded: that one may be sealed and the next begun between the read and its use, and
   the next may have looked the image up already. */
void mtl_sparse_phys_gone(uint32_t handle) {
    if (!g_ready) return;
    pthread_mutex_lock(&g_sp_mu);
    uint64_t rec = E.recording() + 1;
    uint32_t dropped = 0, bound = 0;
    for (uint32_t b = 0; b < SP_MAX_BLOCKS; b++) {
        if (!g_blk[b]) continue;
        for (uint32_t i = 0; i < SP_BLOCK_PAGES; i++) {
            sp_page *p = &g_blk[b]->pg[i];
            if (!p->used || p->priv || !p->listed || NVN_SP_KEY_HANDLE(p->key) != handle) continue;
            uint32_t id = b << 16 | i;
            page_unlist(id);   /* never found again: its memory is gone */
            if (p->refs) { bound++; continue; }   /* still bound: freed when its places next see the tiles stale */
            if (p->cached) { p->cached = 0; g_st.pages_cached--; }
            page_pend(id, rec); dropped++;
        }
    }
    /* Pages still bound: the pool's Finalize writes no change-log entry into the virtual pools that map it, so their places
       would hold the pages (and show their old content) until a rescan. Every live image rescans its whole range at its
       next sync instead: its tiles of this handle read as stale = unmapped, and the pages go. */
    if (bound) for (vk_sp_img *s = g_live; s; s = s->next) s->scanned = 0;
    if (dropped || bound) SPLOG("[sparse] physical pool handle %#x gone: %u device pages to free, %u still bound until their places are synced (live images rescan)", handle, dropped, bound);
    pthread_mutex_unlock(&g_sp_mu);
}
void mtl_sparse_vpool_gone(const pool_t *v) {
    pthread_mutex_lock(&g_sp_mu);
    rt_whole_release_locked(v);   /* its storages' share of the whole-RT allowance (taken also without native sparse) */
    if (!g_ready) { pthread_mutex_unlock(&g_sp_mu); return; }
    uint64_t rec = E.recording() + 1;   /* as above; vk_res gives no view of a dead image from its next lookup on */
    uint32_t n = 0;
    for (vk_sp_img *s = g_live; s; s = s->next) {
        if (s->pool != v || vk_sparse_img_dead(s)) continue;
        atomic_store_explicit(&s->dead, 1, memory_order_release);
        img_release_places(s, rec); n++;
    }
    if (n) SPLOG("[sparse] virtual pool %p finalized: %u native images over it let go of their pages (retired when no texture holds them)", (const void *)v, n);
    pthread_mutex_unlock(&g_sp_mu);
}

/* ---------- init ---------- */
int vk_sparse_init(const vk_sparse_env *env) {
    E = *env;
    C.vk = (int)env_long("TOTK_OHOS_SPARSE_VK", 1) != 0;
    const char *z = getenv("TOTK_OHOS_SPARSE_ZERO"); C.zero_all = !(z && !strcmp(z, "unmap"));
    C.astc_list = (int)env_long("TOTK_OHOS_SPARSE_ASTC_LIST", 1) != 0;
    C.hash = (int)env_long("TOTK_OHOS_SPARSE_HASH", 1) != 0;
    C.log = (int)env_long("TOTK_OHOS_SPARSE_LOG", 0);
    C.tex_min = SP_MIB(env_long("TOTK_OHOS_SPARSE_TEX_MIN_MB", 64));
    C.spare = (uint32_t)SP_MAX(env_long("TOTK_OHOS_SPARSE_SPARE_BLOCKS", 1), 0);
    C.mem_period_ns = (uint64_t)SP_MAX(env_long("TOTK_OHOS_SPARSE_MEM_S", 5), 0) * 1000000000ull;
    memset(&g_caps, 0, sizeof g_caps);
    g_caps.va_budget = SP_MIB(SP_MAX(env_long("TOTK_OHOS_SPARSE_VA_MB", 7168), 0));
    g_caps.va_rt_reserve = SP_MIB(SP_MAX(env_long("TOTK_OHOS_SPARSE_RT_VA_MB", 1152), 0));
    /* 5824 = 4 x 1456: the four ASTC 8x8 terrain arrays at their Vulkan size (1,455.1 MiB each, probe sparse_req.csv:
       1,519,648,768 + 6,160,384 bytes), not NVN's 1,454; 5816 left the fourth one 4.5 MiB short once the render targets
       held their whole 1,352 (review of the boot8 fix). The render targets keep 7168 - 5824 = 1,344 MiB. */
    g_caps.va_tex_reserve = SP_MIB(SP_MAX(env_long("TOTK_OHOS_SPARSE_TEX_VA_MB", 5824), 0));
    /* 1280: the phase 1 budget of bound device pages, tails included (docs/review/gpu-leak-kill-2026-11-20.md 3.5) */
    g_caps.pool_cap = g_pool_cap = SP_MIB(SP_MAX(env_long("TOTK_OHOS_SPARSE_POOL_MB", 1280), 64));
    /* The share: device page blocks, tails and whole render targets together (block_new; mkw-boot8). Default the pool's cap
       + 683 MiB (1963): the whole-RT allowance defaults to what the share leaves beside the pool's cap, so the pool keeps its
       cap however early the render targets come (ASTC arrays have no whole fallback, an RT has), and 683 holds a pair of the
       largest render targets that may fall back (R8 16384^2 / RG16 8192^2, 341.25 MiB each: boot8 had three of them whole
       and drawn; 320 held none, review of the boot8 fix). A TOTK_OHOS_SPARSE_RT_WHOLE_MB set by hand may take more of the
       share while the pool does not hold it, and the pool then gets no block into it. */
    C.share = SP_MIB(SP_MAX(env_long("TOTK_OHOS_SPARSE_SHARE_MB", (long)(g_pool_cap >> 20) + 683), 64));
    {   long w = env_long("TOTK_OHOS_SPARSE_RT_WHOLE_MB", -1);
        C.rt_whole_cap = w >= 0 ? SP_MIB(w) : C.share > g_pool_cap ? C.share - g_pool_cap : 0; }
    /* 1024: what the probe bound in one call (sparse_bind.csv); a batch is cut into bind infos of this many (vk_sparse_queue) */
    C.bind_chunk = (uint32_t)SP_MAX(env_long("TOTK_OHOS_SPARSE_BIND_CHUNK", 1024), 0);
    C.hole_skip = (int)env_long("TOTK_OHOS_SPARSE_HOLE_SKIP", 1) != 0;
    {   const char *u = getenv("TOTK_OHOS_SPARSE_RT_UNBOUND");
        C.rt_unbound = u && (!strcmp(u, "skip") || !strcmp(u, "1")) ? 1 : u && (!strcmp(u, "zero") || !strcmp(u, "2")) ? 2 : 0; }
    g_caps.page_size = SP_PAGE;
    const char *missing = NULL;
#define SP_LI(name) if (!(K.name = (PFN_##name)E.get_instance_proc(E.instance, #name)) && !missing) missing = #name;
#define SP_LD(name) if (!(K.name = (PFN_##name)E.get_device_proc(E.device, #name)) && !missing) missing = #name;
    if (E.get_instance_proc && E.get_device_proc) { SP_INSTANCE_FUNCS(SP_LI) SP_DEVICE_FUNCS(SP_LD) }
    else missing = "vkGetInstanceProcAddr / vkGetDeviceProcAddr";
#define SP_LO(name) K.name = E.get_instance_proc ? (PFN_##name)E.get_instance_proc(E.instance, #name) : NULL;
    SP_INSTANCE_FUNCS2(SP_LO)   /* optional: the 1.0 queries where they are missing */
#undef SP_LO
#undef SP_LI
#undef SP_LD
    if (missing) { sp_log(1, "[sparse] native sparse off: no %s", missing); return 0; }
    VkPhysicalDeviceFeatures f; K.vkGetPhysicalDeviceFeatures(E.physical, &f);
    VkPhysicalDeviceProperties pp; K.vkGetPhysicalDeviceProperties(E.physical, &pp);
    K.vkGetPhysicalDeviceMemoryProperties(E.physical, &g_mp);
    uint32_t nq = 0; K.vkGetPhysicalDeviceQueueFamilyProperties(E.physical, &nq, NULL);
    VkQueueFamilyProperties *qf = calloc(nq ? nq : 1, sizeof *qf); if (!qf) abort();
    K.vkGetPhysicalDeviceQueueFamilyProperties(E.physical, &nq, qf);
    uint32_t qflags = E.queue_family < nq ? qf[E.queue_family].queueFlags : 0; free(qf);
    g_caps.binding = f.sparseBinding; g_caps.residency2d = f.sparseResidencyImage2D; g_caps.aliased = f.sparseResidencyAliased;
    g_caps.standard2d = pp.sparseProperties.residencyStandard2DBlockShape; g_caps.aligned_mip = pp.sparseProperties.residencyAlignedMipSize;
    g_caps.nonresident_strict = pp.sparseProperties.residencyNonResidentStrict; g_caps.address_space = pp.limits.sparseAddressSpaceSize;
    const char *why = !g_caps.binding ? "no sparseBinding" : !g_caps.residency2d ? "no sparseResidencyImage2D" : !g_caps.aliased ? "no sparseResidencyAliased" :
                      !g_caps.standard2d ? "no standard 2D block shapes" : !(qflags & VK_QUEUE_SPARSE_BINDING_BIT) ? "the queue family has no sparse binding" : NULL;
    if (!why) {
        VkSemaphoreTypeCreateInfo st = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = 0};
        VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st};
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = E.queue_family};
        if (K.vkCreateSemaphore(E.device, &sci, NULL, &g_bind_sem) || K.vkCreateSemaphore(E.device, &sci, NULL, &g_sub_sem)) why = "no timeline semaphores";
        else if (K.vkCreateCommandPool(E.device, &pci, NULL, &g_init_pool)) why = "no command pool";
    }
    g_caps.on = !why && C.vk;
    g_ready = g_caps.on; g_inited = 1;
    SPLOG("[sparse] on (Vulkan): %s; zero %s, VA %llu MiB (RT %llu, TEX %llu reserved), whole RT fallback %llu MiB, device page cap %llu MiB, share (pages + tails + whole RT) %llu MiB, TEX from %llu MiB, ASTC list %d, hash %d, spare blocks %u, memory line every %llu s, log %d; format queries %s; binds per bind info %u, hole skip %d; draws into never-bound RT places %s (TOTK_OHOS_SPARSE_RT_UNBOUND)",
          g_caps.on ? "native sparse images" : why ? why : "TOTK_OHOS_SPARSE_VK=0", C.zero_all ? "all" : "unmap",
          (unsigned long long)(g_caps.va_budget >> 20), (unsigned long long)(g_caps.va_rt_reserve >> 20), (unsigned long long)(g_caps.va_tex_reserve >> 20),
          (unsigned long long)(C.rt_whole_cap >> 20), (unsigned long long)(g_pool_cap >> 20), (unsigned long long)(C.share >> 20),
          (unsigned long long)(C.tex_min >> 20), C.astc_list, C.hash, C.spare, (unsigned long long)(C.mem_period_ns / 1000000000ull), C.log,
          K.vkGetPhysicalDeviceSparseImageFormatProperties2 && K.vkGetPhysicalDeviceImageFormatProperties2 ? "2 (as the probe)" : "1.0", C.bind_chunk, C.hole_skip,
          C.rt_unbound == 1 ? "skipped" : C.rt_unbound == 2 ? "zero page (under unmap too)" : "reported");
    SPLOG("[sparse] caps: binding %d residency2D %d aliased %d standard2D %d aligned mip %d strict %d address space %llu MiB, queue family %u flags %#x",
          g_caps.binding, g_caps.residency2d, g_caps.aliased, g_caps.standard2d, g_caps.aligned_mip, g_caps.nonresident_strict,
          (unsigned long long)(g_caps.address_space >> 20), E.queue_family, qflags);
    return g_caps.on;
}
const vk_sparse_caps *vk_sparse_caps_get(void) { return &g_caps; }

/* ---------- statistics ---------- */
void vk_sparse_stats(vk_sp_stats *out) {
    pthread_mutex_lock(&g_sp_mu);
    *out = g_st;
    pthread_mutex_unlock(&g_sp_mu);
    out->binds = atomic_load_explicit(&g_q_binds, memory_order_relaxed); out->batches = atomic_load_explicit(&g_q_batches, memory_order_relaxed);
    out->bind_ns = atomic_load_explicit(&g_q_bind_ns, memory_order_relaxed); out->bind_ns_max = atomic_load_explicit(&g_q_bind_ns_max, memory_order_relaxed);
    out->bind_infos = atomic_load_explicit(&g_q_infos, memory_order_relaxed); out->bind_retries = atomic_load_explicit(&g_q_retries, memory_order_relaxed);
}
void vk_sparse_count_route(vk_sp_route r, int delta) {
    if ((unsigned)r >= 5) return;
    pthread_mutex_lock(&g_sp_mu); g_st.images[r] += (uint64_t)(int64_t)delta; pthread_mutex_unlock(&g_sp_mu);
}
void vk_sparse_note_evicted(void) { pthread_mutex_lock(&g_sp_mu); g_st.evicted_images++; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_report(uint64_t frame) {
    vk_sp_stats s; vk_sparse_stats(&s);
    nvn_sp_stats n; memset(&n, 0, sizeof n); nvn_sparse_stats(&n);
    if (!g_ready && !n.vpools[NVN_SP_MODE_SPARSE] && !s.images[VK_SP_ROUTE_PLACEHOLDER] && !s.images[VK_SP_ROUTE_WHOLE]) return;
    { char wt[560], pm[400]; pthread_mutex_lock(&g_sp_mu); whole_text_locked(wt, sizeof wt); proc_text(pm, sizeof pm); pthread_mutex_unlock(&g_sp_mu);
      SPLOG("[sparse] frame %llu: %s", (unsigned long long)frame, wt);
      SPLOG("[sparse] frame %llu: %s", (unsigned long long)frame, pm); }
    SPLOG("[sparse] frame %llu: pools sparse %llu (%llu made so by a sparse texture) alias %llu undecided %llu; MapVirtual %llu calls %llu requests (%llu not 64K aligned, %llu unmaps, most %llu in a call), CPU texel writes logged %llu, physical slots retired %llu; tiles run %llu scatter %llu partial %llu, physical pages %llu; images TEX %llu RT %llu PH %llu WHOLE %llu, VA %llu MiB, unheld images retired for budget %llu; device pages %llu (shared %llu, private %llu, drawn %llu, cached %llu) in %llu blocks %llu MiB, tails %llu MiB; drawn by GPU writes %llu pages in %llu writes; places shared %llu private %llu zero %llu; binds %llu in %llu batches (max %.2f ms); uploads %llu (%.1f MiB, %llu hash reuses, %llu tails); rescans %llu, log overflows %llu, zero writes %llu (re-clears %llu); refused %llu evicted %llu, fallbacks %llu",
          (unsigned long long)frame, (unsigned long long)n.vpools[NVN_SP_MODE_SPARSE], (unsigned long long)n.forced, (unsigned long long)n.vpools[NVN_SP_MODE_ALIAS], (unsigned long long)n.vpools[NVN_SP_MODE_UNDECIDED],
          (unsigned long long)n.calls, (unsigned long long)n.requests, (unsigned long long)n.req_4k, (unsigned long long)n.unmaps, (unsigned long long)n.max_requests,
          (unsigned long long)n.touches, (unsigned long long)n.phys_retired,
          (unsigned long long)n.tiles_run, (unsigned long long)n.tiles_scatter, (unsigned long long)n.tiles_partial, (unsigned long long)n.phys_pages_mapped,
          (unsigned long long)s.images[VK_SP_ROUTE_TEX], (unsigned long long)s.images[VK_SP_ROUTE_RT], (unsigned long long)s.images[VK_SP_ROUTE_PLACEHOLDER],
          (unsigned long long)s.images[VK_SP_ROUTE_WHOLE], (unsigned long long)(s.va_bytes >> 20), (unsigned long long)s.evicted_images,
          (unsigned long long)s.pages_used, (unsigned long long)s.pages_shared, (unsigned long long)s.pages_private, (unsigned long long)s.pages_drawn, (unsigned long long)s.pages_cached,
          (unsigned long long)s.blocks, (unsigned long long)(s.block_bytes >> 20), (unsigned long long)(s.tail_bytes >> 20),
          (unsigned long long)s.drawn_marks, (unsigned long long)s.drawn_writes,
          (unsigned long long)s.places_shared, (unsigned long long)s.places_private, (unsigned long long)s.places_zero,
          (unsigned long long)s.binds, (unsigned long long)s.batches, s.bind_ns_max / 1e6,
          (unsigned long long)s.uploads, s.upload_bytes / 1048576.0, (unsigned long long)s.hash_reuses, (unsigned long long)s.tail_uploads,
          (unsigned long long)s.rescans, (unsigned long long)n.log_overflows, (unsigned long long)s.zero_writes, (unsigned long long)s.zero_clears,
          (unsigned long long)s.pages_refused, (unsigned long long)s.pages_evicted, (unsigned long long)s.fallbacks);
}

#ifdef VK_SPARSE_TESTS
uint32_t vk_sparse_test_place(const vk_sp_img *s, uint32_t layer, uint32_t level, uint32_t tx, uint32_t ty) {
    const nvn_sp_geom *g = &s->p.geom;
    if (layer >= g->layers || level >= g->tiled || tx >= g->tx[level] || ty >= g->ty[level]) return 0;
    pthread_mutex_lock(&g_sp_mu);
    uint32_t v = s->place[layer * g->per_layer + g->first[level] + ty * g->tx[level] + tx];
    pthread_mutex_unlock(&g_sp_mu);
    return v;
}
int vk_sparse_test_page(uint32_t page, vk_sp_test_page *out) {
    memset(out, 0, sizeof *out);
    if (!page || page == SP_ZERO || (page - 1) >> 16 >= SP_MAX_BLOCKS || !g_blk[(page - 1) >> 16]) return 0;
    pthread_mutex_lock(&g_sp_mu);
    sp_page *p = pg_of(page - 1);
    int ok = p->used;
    if (ok) { out->key = p->key; out->fcls = p->fcls; out->drawn = p->drawn; out->priv = p->priv; out->refs = p->refs; out->hash[0] = p->hash[0]; out->hash[1] = p->hash[1]; }
    pthread_mutex_unlock(&g_sp_mu);
    return ok;
}
void vk_sparse_test_batch(const vk_sp_batch *b, vk_sp_test_batch *out) {
    memset(out, 0, sizeof *out);
    if (!b) return;
    out->binds = b->binds + b->zero; out->unbinds = b->unbinds; out->rebinds = b->rebinds; out->tails = b->tails; out->inits = b->ninit; out->waits_prev = b->waits_prev;
}
void vk_sparse_test_budget(uint64_t va, uint64_t rt) { pthread_mutex_lock(&g_sp_mu); g_caps.va_budget = va; g_caps.va_rt_reserve = rt; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_tex_reserve(uint64_t tex) { pthread_mutex_lock(&g_sp_mu); g_caps.va_tex_reserve = tex; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_rt_whole(uint64_t cap) { pthread_mutex_lock(&g_sp_mu); C.rt_whole_cap = cap; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_deny_format(VkFormat f) { pthread_mutex_lock(&g_sp_mu); C.deny_fmt = f; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_quirk(int q) { pthread_mutex_lock(&g_sp_mu); C.quirk = q; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_share(uint64_t bytes) { pthread_mutex_lock(&g_sp_mu); C.share = bytes; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_limits(uint64_t *share, uint64_t *rt_whole, uint64_t *pool_cap) {
    pthread_mutex_lock(&g_sp_mu); *share = C.share; *rt_whole = C.rt_whole_cap; *pool_cap = g_pool_cap; pthread_mutex_unlock(&g_sp_mu);
}
int vk_sparse_test_block_try(char *why, size_t n) {
    pthread_mutex_lock(&g_sp_mu);
    g_blk_refusal = "";
    int b = block_new();
    if (b >= 0) { E.release(g_blk[b]->mem); free(g_blk[b]); g_blk[b] = NULL; g_nblk--; g_st.blocks = g_nblk; g_st.block_bytes = (uint64_t)g_nblk * SP_BLOCK_BYTES; }
    if (why && n) snprintf(why, n, "%s", g_blk_refusal);
    pthread_mutex_unlock(&g_sp_mu);
    return b >= 0;
}
uint64_t vk_sparse_test_share_used(uint64_t *pool, uint64_t *rt_whole) {
    pthread_mutex_lock(&g_sp_mu); uint64_t p = sp_pool_bytes(), w = g_rtw_bytes; pthread_mutex_unlock(&g_sp_mu);
    if (pool) *pool = p;
    if (rt_whole) *rt_whole = w;
    return p + w;
}
void vk_sparse_test_whole(uint64_t *bytes, uint64_t *rt_bytes, uint32_t *count, char *text, size_t n) {
    pthread_mutex_lock(&g_sp_mu);
    if (bytes) *bytes = g_whole_bytes;
    if (rt_bytes) *rt_bytes = g_whole_rt_bytes;
    if (count) *count = g_nwhole;
    if (text && n) whole_text_locked(text, n);
    pthread_mutex_unlock(&g_sp_mu);
}
void vk_sparse_test_zero_guard(uint32_t places, uint64_t gl_kib, uint64_t vk_bytes, uint64_t age_ns) {
    pthread_mutex_lock(&g_sp_mu); zero_guard_base(places, gl_kib, vk_bytes, sp_now_ns() - age_ns); pthread_mutex_unlock(&g_sp_mu);
}
int vk_sparse_test_zero_guard_check(void) { pthread_mutex_lock(&g_sp_mu); zero_guard_check(sp_now_ns()); int all = C.zero_all; pthread_mutex_unlock(&g_sp_mu); return all; }
void vk_sparse_test_zero_all(int all) { pthread_mutex_lock(&g_sp_mu); C.zero_all = all; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_pool_cap(uint64_t bytes) { pthread_mutex_lock(&g_sp_mu); g_caps.pool_cap = g_pool_cap = bytes; pthread_mutex_unlock(&g_sp_mu); }
uint64_t vk_sparse_test_tex_reserve_get(void) { pthread_mutex_lock(&g_sp_mu); uint64_t v = g_caps.va_tex_reserve; pthread_mutex_unlock(&g_sp_mu); return v; }
void vk_sparse_test_bind_chunk(uint32_t chunk, int fails) { pthread_mutex_lock(&g_sp_mu); C.bind_chunk = chunk; C.fail_binds = fails; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_hole_skip(int on) { pthread_mutex_lock(&g_sp_mu); C.hole_skip = on; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_create_refuse(int bits) { pthread_mutex_lock(&g_sp_mu); C.create_refuse = bits; pthread_mutex_unlock(&g_sp_mu); }
void vk_sparse_test_zero_pages(VkFormat f, uint8_t *bytes, const uint8_t *zero, uint32_t npages) { ast_zero_pages(f, bytes, zero, npages); }
#endif
#endif /* TOTK_GAME_MKW */
