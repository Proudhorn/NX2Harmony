/* ---------- flash dump (TOTK_OHOS_FLASH_DUMP=<first>-<last>[,<min width>], Mario Kart World, off by default) ----------
   For the one-frame flashes at the race start (mkw-play-rec3: the whole picture red, a pale pink-white block over the left
   half, the picture blue, black with only a strip of the scene left; 20-30 times more with three recorder threads): in
   frames <first>-1 .. <last>+1 every pass at least <min width> wide (default 256) has each colour target copied after the
   pass, shrunk to 1/4 a side (at most 640; 1/8 once a frame did not fit the budget), and the presented picture too, which
   vk_flash_detect.h judges (brightness as black_check, a block of one colour, one half jumping, a colour cast; the frame
   before and the frame after as references). A frame judged a flash is written by a writer thread to
   <TOTK_VK_SHOT_DIR, default shots>/flashdump/<run>/<frame>/ with the frame before it (a_*) and the frame after it (c_*):
   b_* the flash's pass copies, {a,b,c}_final.png the presented pictures, index.txt (every pass and the dispatches between
   passes: size, formats, draws, skipped draws by reason and the skipped shader keys, shader keys, the recorder's chunks,
   the textures and images bound with serial, size, format, placeholder / native sparse / zero-page state and the pass or
   dispatches that wrote them earlier in the frame; every colour target: serial, formats, level / layer, unbound and
   zero-page places of a native sparse one, NaN / infinity of a float one; for the flash each copy against the frame before
   and after, and the first copy that changes for the flash frame only).
   Options: TOTK_OHOS_FLASH_DUMP_MAX (dumps, default 8), _PER (dumps of one kind: black, block, half, cast, bright; default
   2), _SPAN=2 (also flashes of two frames), _SLOTS (frames held, 3..8, default 4), _MB (budget of the GPU memory it makes:
   copy buffers, atlases, presented pictures; default 64), _GL (no copy buffer past this % of the GPU_LEAK_KILL line by GL
   or GpuTotalUsed, default 78: a sparse block's 64 MiB and 64 MiB more under the 80 % gate of vk_sparse.c block_new),
   _TEX=0 (no texture lists: less walker work), _ALL=1 (every copy of a and c written, not only the ones that differ),
   _UNBOUND=skip (no copy of a native sparse target with places bound to no page in the copied level).
   Walker side, under the recording lock (the recorder threads are untouched: their count is the thing under test): the
   copies after each pass's end barrier on the primary command buffer (vk_flash_gpu.h), the records of the pass, the
   presented picture's copy at each present; nothing waits (a frame's copies are read once its fence is done, polled at
   each present). Unset: a pointer test per pass end, draw, skipped draw and dispatch, an int test per present. */
#include "vk_flash_detect.h"
#include "vk_flash_ring.h"
#include "vk_flash_gpu.h"
#include <dlfcn.h>
#include <sys/resource.h>
#include <unistd.h>

extern int vk_mkw_memory(uint64_t m[6]);              /* nvn_vk.c: MiB of GL, Graph, GpuTotalUsed, the GPU_LEAK_KILL line, images; lazy units */
extern void vk_record_chunk_counts(uint64_t out[2]);  /* vk_record.c: chunks to the recorder threads / inline since the last report */

enum { FD_CHUNK = 4u << 20, FD_FINALS = 6, FD_FIN_W = 640, FD_FIN_H = 360, FD_FIN_BYTES = FD_FIN_W * FD_FIN_H * 4,
       FD_KEYS = 16, FD_SKIPKEYS = 8, FD_NKEY = 2 * FD_KEYS + FD_SKIPKEYS, FD_USES = 64, FD_PHASH = 256, FD_FHASH = 2048,
       FD_NSKIP = 16, FD_QUEUE = 2, FD_CTR = 10, FD_MISS_LOG = 24 };
static const char *const fd_end_name[] = {"other", "nvn barrier", "texture barrier", "attachments", "clear", "copy", "query", "compute",
                                          "cpu wait", "submission", "uniform", "present", "diagnostic", "merge hazard", "split"};
static const char *const fd_skip_name[FD_NSKIP] = {"no program", "rendering off / discard", "culled both faces", "primitive", "shader missing / sparse target / snorm",
                                                   "no pass", "empty scissor", "no pipeline", "indirect or index data", "dispatch", "pipeline compiling",
                                                   "#11", "#12", "#13", "#14", "#15"};
static const char *const fd_ctr_name[FD_CTR] = {"draws", "passes", "skipped", "images made", "shared reuses", "uploads", "re-uploads", "swept", "CPU-pool images shared", "serials switched"};
static const char *fd_route_name(int r) { return r == VK_SP_ROUTE_TEX ? "native sparse TEX" : r == VK_SP_ROUTE_RT ? "native sparse RT" : r == VK_SP_ROUTE_PLACEHOLDER ? "PLACEHOLDER (zeros)" : r == VK_SP_ROUTE_WHOLE ? "sparse pool, whole image" : ""; }

typedef struct {   /* one colour target of a pass, after the pass */
    int rec, pass; uint8_t att, atlas, nch; const char *skip;   /* skip: why it was not copied (NULL: copied) */
    uint64_t serial; VkImage image; VkFormat fmt, view_fmt; int nvn_fmt, route;
    uint32_t w, h, level, layer, tw, th, scale, off; int chunk;
    uint32_t places, unbound, zero;   /* a native sparse image: its places in the copied level, bound to no page, to the zero page */
    char sparse[112];
} fd_img;
typedef struct { char key[17]; uint8_t stage, reason; uint32_t count; } fd_key;   /* stage 0 vs, 1 fs, 5 cs; reason: 0 drawn / run, else why skipped */
typedef struct { uint32_t ftex; uint8_t stage_mask, storage; } fd_use;            /* stage_mask: 1 vertex, 2 fragment, 4 compute */
typedef struct { int tid, registered; vk_tex_peek t; } fd_ftex;                  /* a texture-pool id, once a frame */
typedef struct {
    uint8_t kind;   /* 0 a render pass; 1 the dispatches between the pass before it and the next pass (or the present) */
    int pass;       /* kind 0: its number in the frame; kind 1: the number of the pass after it */
    uint32_t w, h, ncolor, layers, draws, cleared, dispatches, cs_skipped; VkFormat dfmt; int samples, native, secondary, reason;
    uint32_t chunks_par, chunks_inl, bindless, key_more, use_more;
    uint32_t img0, nimg, key0, nkey, use0, nuse;
    uint32_t skips[FD_NSKIP];
} fd_rec;
typedef struct {   /* what a frame's slot holds besides its copies */
    fd_rec *rec; int nrec, caprec; fd_img *img; int nimg, capimg; fd_key *key; int nkey, capkey; fd_use *use; int nuse, capuse;
    fd_ftex *ftex; int nftex, capftex;
    int npass, short_meta; uint32_t missing, copied; uint64_t bytes;
    uint64_t ctr0[FD_CTR], ctr1[FD_CTR];
} fd_meta;
typedef struct {   /* the open pass's draws ([0]) or the dispatches since the last pass end ([1]) */
    fd_key key[FD_NKEY]; const void *kp[FD_NKEY]; int nkey, last; uint32_t key_more;
    fd_use use[FD_USES]; int nuse; uint32_t use_more, bindless, dispatches, cs_skipped;
    uint32_t hk[FD_PHASH], hg[FD_PHASH], gen; uint8_t hi[FD_PHASH];
} fd_acc;
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; int coherent; } fd_hbuf;
typedef struct {   /* a frame of a dump, as the writer copied it out */
    uint64_t frame; int have; fd_meta m;
    uint8_t **px; vk_fd_grid *grid; uint64_t *nan, *inf; const char **fs;
} fd_frame;
typedef struct fd_job {
    uint64_t frame; vk_fd_verdict v; int kind; char why[640], dir[640];
    int slot[3]; fd_meta snap[3]; uint64_t sframe[3]; int nck[3]; int ckid[3][VK_FDR_SLOT_CHUNKS]; fd_hbuf *ckh[3][VK_FDR_SLOT_CHUNKS];
    fd_frame f[3];                                         /* a: the frame before, b: the flash, c: the frame after it */
    uint8_t *fin[4]; uint32_t fw[4], fh[4]; uint64_t fframe[4];   /* presented pictures: a, b, b2 (the second frame of a two-frame flash), c */
    uint64_t mem[6]; int mem_have; vk_sp_stats sp;
    int copied;
    struct fd_job *next;
} fd_job;

static struct {
    int on;   /* -1 not read, 0 off, 1 on */
    uint64_t first, last, started, next_final, last_fence, copy_fence;   /* copy_fence: the last frame with pass copies */
    uint32_t minw, scale; int tex_on, unbound_skip, write_all, gl_pct, budget_mib, max_dumps, per_kind, copying, logged_frame, range_logged;
    vk_fdr ring; fd_meta meta[VK_FDR_MAX_SLOTS];
    VkImage atlas[VK_FDG_ATLASES]; vk_alloc atlas_mem[VK_FDG_ATLASES]; int atlas_state;
    fd_hbuf fin_buf; int fin_state; VkDeviceSize atom;
    struct { uint64_t frame, fence; uint32_t w, h; } fin[FD_FINALS];
    vk_fd_sched sch;
    int dumps, kind_dumps[VK_FD_KINDS], kind_found[VK_FD_KINDS], flagged, finished, trimmed;
    uint64_t captured, missed, partial, misses, gl_refused, alloc_mib, fixed_mib;
    uint64_t skip_base[FD_NSKIP], ck_base[2];
    struct { int tid; uint32_t gen; int idx; } *fhash; uint32_t fgen; int fhash_n;
    uint64_t mem0[6]; int mem0_have; vk_sp_stats sp0;
    char dir[512], run[64];
    pthread_mutex_t mu; pthread_cond_t cv; fd_job *q; int nq, writer, quit, busy, written;
} FD = {.on = -1, .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};
static vk_fdr_slot *g_fd_cur;   /* the ring slot of the frame being recorded; NULL: nothing copied (always NULL when unset) */
static fd_acc g_fd_acc[2];
static fd_meta *fd_meta_of(const vk_fdr_slot *s) { return &FD.meta[s - FD.ring.slot]; }
#define FD_GROW(arr, n, cap) fd_grow((void **)&(arr), (n), &(cap), sizeof *(arr))
static int fd_grow(void **arr, int n, int *cap, size_t size) {   /* 0: no memory (the diagnostic gives up the record, never the game) */
    if (n < *cap) return 1;
    int c = *cap ? 2 * *cap : 64; void *p = realloc(*arr, (size_t)c * size);
    if (!p) return 0;
    *arr = p; *cap = c; return 1;
}

/* ---------- memory: host-visible buffers, the budget and the GL gate ---------- */
static int fd_host_buffer(VkDeviceSize size, fd_hbuf *b) {
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    memset(b, 0, sizeof *b);
    if (vkCreateBuffer(V.dev, &bci, NULL, &b->buf)) { b->buf = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b->buf, &req);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, hc = VK_MEMORY_PROPERTY_HOST_CACHED_BIT, co = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int t = vk_pick_type(req.memoryTypeBits, hv | hc | co);   /* the CPU reads every byte: cached first */
    if (t < 0) t = vk_pick_type(req.memoryTypeBits, hv | hc);
    if (t < 0) t = vk_pick_type(req.memoryTypeBits, hv | co);
    if (t < 0) t = vk_pick_type(req.memoryTypeBits, hv);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = (uint32_t)(t < 0 ? 0 : t)};
    if (t < 0 || vk_memory_allocate(&mai, &b->mem, VK_MEMORY_DIAGNOSTIC)) { vkDestroyBuffer(V.dev, b->buf, NULL); memset(b, 0, sizeof *b); return 0; }
    if (vkBindBufferMemory(V.dev, b->buf, b->mem, 0) || vkMapMemory(V.dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void **)&b->ptr)) {
        vkDestroyBuffer(V.dev, b->buf, NULL); vk_memory_release(b->mem, VK_MEMORY_DIAGNOSTIC); memset(b, 0, sizeof *b); return 0;
    }
    b->coherent = !!(V.mp.memoryTypes[t].propertyFlags & co);
    return 1;
}
static void fd_host_free(fd_hbuf *b) {
    if (b->ptr) vkUnmapMemory(V.dev, b->mem);
    if (b->buf) vkDestroyBuffer(V.dev, b->buf, NULL);
    if (b->mem) vk_memory_release(b->mem, VK_MEMORY_DIAGNOSTIC);
    memset(b, 0, sizeof *b);
}
static void fd_invalidate(const fd_hbuf *b, VkDeviceSize off, VkDeviceSize size) {   /* the range only (aligned to nonCoherentAtomSize) */
    if (b->coherent || !b->mem) return;
    VkDeviceSize a = FD.atom ? FD.atom : 64, o = off / a * a, e = (off + size + a - 1) / a * a;
    VkMappedMemoryRange r = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = b->mem, .offset = o, .size = e - o};
    vkInvalidateMappedMemoryRanges(V.dev, 1, &r);
}
/* 1 when `mib` more GPU memory keeps GL and GpuTotalUsed (whichever is higher) under TOTK_OHOS_FLASH_DUMP_GL % of the
   GPU_LEAK_KILL line. The GL monitor reads every 2 s: what this tool made since its reading last moved is added. */
static int fd_gl_ok(uint64_t mib, const char *what) {
    uint64_t m[6] = {0}; static uint64_t last_gl, alloc_at; static int said_none;
    if (!vk_mkw_memory(m) || !m[3]) { if (!said_none++) LOGV("[flashdump] no GL reading (TOTK_OHOS_SPARSE_GL_S): the GL gate (TOTK_OHOS_FLASH_DUMP_GL) is not applied"); return 1; }
    if (m[0] != last_gl) { last_gl = m[0]; alloc_at = FD.alloc_mib; }
    uint64_t used = MAXV(m[0], m[2]) + (FD.alloc_mib - alloc_at), gate = m[3] * (uint64_t)FD.gl_pct / 100;
    if (used + mib <= gate) return 1;
    uint64_t k = ++FD.gl_refused;
    if (k <= 4 || !(k & (k - 1)))
        LOGV("【红】[flashdump] %s (%llu MiB) not made: GL %llu / GpuTotalUsed %llu MiB (+%llu made since the reading) would pass %d%% of the GPU_LEAK_KILL line %llu MiB (TOTK_OHOS_FLASH_DUMP_GL); %llu refused so far",
             what, (unsigned long long)mib, (unsigned long long)m[0], (unsigned long long)m[2], (unsigned long long)(FD.alloc_mib - alloc_at), FD.gl_pct,
             (unsigned long long)m[3], (unsigned long long)k);
    return 0;
}
static int fd_chunk_alloc(void *ctx, uint32_t bytes, void **h, uint8_t **ptr) {   /* vk_flash_ring.h: a copy buffer */
    (void)ctx;
    if (!fd_gl_ok(bytes >> 20, "a copy buffer")) return 0;
    fd_hbuf *b = calloc(1, sizeof *b);
    if (!b) return 0;
    if (!fd_host_buffer(bytes, b)) { free(b); static int said; if (!said++) LOGV("【红】[flashdump] no host-visible memory for a %u MiB copy buffer", bytes >> 20); return 0; }
    FD.alloc_mib += bytes >> 20;
    *h = b; *ptr = b->ptr; return 1;
}
static void fd_chunk_free(void *ctx, void *h) { (void)ctx; fd_hbuf *b = h; fd_host_free(b); free(b); FD.alloc_mib -= FD_CHUNK >> 20; }
static int fd_needed(void *ctx, uint64_t f) { (void)ctx; return vk_fd_sched_needed(&FD.sch, f); }

/* the three atlases the blits shrink into (vk_flash_gpu.h), device-local; RGBA16F only where it takes blits */
static int fd_atlas(VkCommandBuffer cb) {
    if (FD.atlas_state) return FD.atlas_state > 0;
    FD.atlas_state = -1;
    uint64_t mib = 0; for (int i = 0; i < VK_FDG_ATLASES; i++) mib += (uint64_t)VK_FDG_W * vk_fdg_height[i] * vk_fdg_bpp(i);
    mib = (mib + (1 << 20) - 1) >> 20;
    if (!fd_gl_ok(mib, "the atlases")) return 0;
    for (int i = 0; i < VK_FDG_ATLASES; i++) {
        VkFormatProperties fp; V.get_format_props(V.pd, vk_fdg_format[i], &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
        if ((fp.optimalTilingFeatures & need) != need) { if (i == VK_FDG_F16) { LOGV("[flashdump] no blits into RGBA16F here: float targets shown clamped through the sRGB atlas (NaN not seen)"); continue; } LOGV("【红】[flashdump] no blits into %s: off", vk_fdg_name[i]); return 0; }
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = vk_fdg_format[i], .extent = {VK_FDG_W, vk_fdg_height[i], 1},
            .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        if (vkCreateImage(V.dev, &ci, NULL, &FD.atlas[i])) { FD.atlas[i] = VK_NULL_HANDLE; LOGV("【红】[flashdump] no atlas image"); return 0; }
        VkMemoryRequirements req; vkGetImageMemoryRequirements(V.dev, FD.atlas[i], &req);
        if (!vk_mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &FD.atlas_mem[i])) { vkDestroyImage(V.dev, FD.atlas[i], NULL); FD.atlas[i] = VK_NULL_HANDLE; LOGV("【红】[flashdump] no atlas memory"); return 0; }
        vkBindImageMemory(V.dev, FD.atlas[i], FD.atlas_mem[i].mem, FD.atlas_mem[i].off);
    }
    FD.alloc_mib += mib;
    vk_fdg_atlas_init(cb, FD.atlas);
    FD.atlas_state = 1;
    return 1;
}
/* why x (level, layer) cannot be copied, or NULL; the atlas and filter it takes (the atlases are made) */
static const char *fd_copyable(vk_tex *x, unsigned level, unsigned layer, int samples, int *atlas, VkFilter *filter) {
    if (!x) return "no texture";
    if (samples > 1 || vk_tex_samples(x) > 1) return "multisampled";
    if (vk_tex_is3d(x)) return "3D";
    if (!(vk_tex_aspect(x) & VK_IMAGE_ASPECT_COLOR_BIT)) return "not colour";
    if (vk_tex_sparse_route(x) == VK_SP_ROUTE_PLACEHOLDER) return "placeholder (zeros)";
    if (level >= vk_tex_levels(x) || layer >= vk_tex_layers(x)) return "level / layer outside the image";
    { int bw, bh; nvn_fmt_bpb(vk_tex_nvn_format(x), &bw, &bh); if (bw > 1 || bh > 1) return "block-compressed"; }
    VkFormat f = vk_tex_format(x);
    if (vk_fdg_is_int(f)) return "integer format";
    VkFormatProperties fp; V.get_format_props(V.pd, f, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return "no blit from this format";
    *filter = fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    int a = vk_fdg_atlas_of(f);
    if (a == VK_FDG_F16 && !FD.atlas[VK_FDG_F16]) a = VK_FDG_SRGB;
    *atlas = a;
    return NULL;
}
static void fd_flush(VkCommandBuffer cb, const vk_fdg_copy *j, int n, int full) {
    if (n <= 0) return;
    if (vk_gpuprof_on) vk_gpuprof_scope_begin(cb, "transfer");
    vk_fdg_record(cb, FD.atlas, j, n, full);
    if (vk_gpuprof_on) vk_gpuprof_scope_end(cb);
}

/* ---------- what the draws and dispatches of a record use (walker; frames being copied only) ---------- */
static uint32_t fd_ftex_of(int tid) {   /* the frame's entry for a texture-pool id (vk_tex_peek_id once a frame) */
    fd_meta *m = fd_meta_of(g_fd_cur);
    uint32_t h = ((uint32_t)tid * 2654435761u) >> 21;   /* 11 bits: FD_FHASH */
    if (FD.fhash) for (int i = 0; i < FD_FHASH; i++, h = (h + 1) & (FD_FHASH - 1)) {
        if (FD.fhash[h].gen != FD.fgen) break;
        if (FD.fhash[h].tid == tid) return (uint32_t)FD.fhash[h].idx;
    }
    if (!FD_GROW(m->ftex, m->nftex, m->capftex)) { m->short_meta = 1; return UINT32_MAX; }
    fd_ftex *t = &m->ftex[m->nftex]; memset(t, 0, sizeof *t);
    t->tid = tid; t->registered = vk_tex_peek_id(tid, &t->t);
    if (FD.fhash && FD.fhash_n < FD_FHASH * 3 / 4 && FD.fhash[h].gen != FD.fgen) { FD.fhash[h].gen = FD.fgen; FD.fhash[h].tid = tid; FD.fhash[h].idx = m->nftex; FD.fhash_n++; }
    return (uint32_t)m->nftex++;
}
static void fd_note_shader(fd_acc *a, const vk_shader *x, int stage, int reason) {
    if (!x) return;
    if (a->last >= 0 && a->last < a->nkey && a->kp[a->last] == x && a->key[a->last].stage == stage && a->key[a->last].reason == reason) { a->key[a->last].count++; return; }
    for (int i = 0; i < a->nkey; i++) if (a->kp[i] == x && a->key[i].stage == stage && a->key[i].reason == reason) { a->key[i].count++; a->last = i; return; }
    int same = 0; for (int i = 0; i < a->nkey; i++) same += (a->key[i].reason != 0) == (reason != 0);
    if (a->nkey == FD_NKEY || same >= (reason ? FD_SKIPKEYS : 2 * FD_KEYS)) { a->key_more++; return; }
    fd_key *k = &a->key[a->nkey]; snprintf(k->key, sizeof k->key, "%.16s", x->key); k->stage = (uint8_t)stage; k->reason = (uint8_t)reason; k->count = 1;
    a->kp[a->nkey] = x; a->last = a->nkey++;
}
static void fd_note_binds(fd_acc *a, const vk_shader *x, int st) {
    if (!x || !FD.tex_on) return;
    uint8_t bit = (uint8_t)(st == 5 ? 4 : 1u << st);
    for (int i = 0; i < x->nb; i++) {
        const vk_bind *b = &x->b[i];
        int storage = b->dtype == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        if (!storage && b->dtype != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && b->dtype != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) continue;
        uint64_t hd = b->kind == RB_IMG ? (b->reg >= 0 && b->reg < 32 ? S.img[st][b->reg] : 0) : (b->reg >= 0 && b->reg < 128 ? S.tex[st][b->reg] : 0);
        int tid = (int)(hd & 0xfffff); if (!tid) continue;
        uint32_t key = (uint32_t)tid | (uint32_t)storage << 20, h = (key * 2654435761u) >> 24, found = 0;
        for (int n = 0; n < FD_PHASH && a->hg[h] == a->gen; n++, h = (h + 1) & (FD_PHASH - 1))
            if (a->hk[h] == key) { a->use[a->hi[h]].stage_mask |= bit; found = 1; break; }
        if (found) continue;
        if (a->nuse == FD_USES) { a->use_more++; continue; }
        a->hg[h] = a->gen; a->hk[h] = key; a->hi[h] = (uint8_t)a->nuse;
        a->use[a->nuse++] = (fd_use){fd_ftex_of(tid), bit, (uint8_t)storage};
    }
}
static void fd_acc_reset(fd_acc *a) { a->nkey = 0; a->last = -1; a->key_more = 0; a->nuse = 0; a->use_more = a->bindless = a->dispatches = a->cs_skipped = 0; if (!++a->gen) { memset(a->hg, 0, sizeof a->hg); a->gen = 1; } }
/* draw_inner, before a draw (or a draw skipped for its pipeline: reason 10 compiling, 7 failed) */
static void fd_draw(vk_shader *const sh[6]) {
    fd_acc *a = &g_fd_acc[0];
    for (int st = 0; st < 2; st++) if (sh[st]) { fd_note_shader(a, sh[st], st, 0); if (sh[st]->bindless) a->bindless++; fd_note_binds(a, sh[st], st); }
}
static void fd_skip(vk_shader *const sh[6], int reason) { for (int st = 0; st < 2; st++) fd_note_shader(&g_fd_acc[0], sh[st], st, reason); }
/* dispatch_inner, after the pass end it causes (skipped: its pipeline is not built) */
static void fd_dispatch(const vk_shader *cs, int skipped) {
    fd_acc *a = &g_fd_acc[1];
    if (skipped) { a->cs_skipped++; fd_note_shader(a, cs, 5, 9); return; }
    a->dispatches++; fd_note_shader(a, cs, 5, 0); fd_note_binds(a, cs, 5);
}
/* the record of a pass (kind 0) or of the dispatches before it (kind 1) from the accumulator */
static fd_rec *fd_emit(int kind, int reason) {
    fd_meta *m = fd_meta_of(g_fd_cur); fd_acc *a = &g_fd_acc[kind];
    if (!FD_GROW(m->rec, m->nrec, m->caprec)) { m->short_meta = 1; fd_acc_reset(a); return NULL; }
    fd_rec *r = &m->rec[m->nrec]; memset(r, 0, sizeof *r);
    r->kind = (uint8_t)kind; r->pass = m->npass;
    if (!kind) {
        r->w = R.w; r->h = R.h; r->ncolor = R.ncolor; r->layers = R.layers; r->draws = (uint32_t)(g_stat_draws - R.draws0); r->cleared = R.cleared;
        r->dfmt = R.dfmt != VK_FORMAT_UNDEFINED ? R.dfmt : R.sfmt; r->samples = (int)R.samples; r->native = R.native; r->secondary = R.secondary; r->reason = reason;
        uint64_t ck[2]; vk_record_chunk_counts(ck);
        for (int i = 0; i < 2; i++) { uint64_t d = ck[i] >= FD.ck_base[i] ? ck[i] - FD.ck_base[i] : ck[i]; if (i) r->chunks_inl = (uint32_t)d; else r->chunks_par = (uint32_t)d; FD.ck_base[i] = ck[i]; }
        for (int i = 0; i < FD_NSKIP; i++) if (i != 9) { r->skips[i] = (uint32_t)(g_stat_skips[i] - FD.skip_base[i]); FD.skip_base[i] = g_stat_skips[i]; }
    } else {
        r->dispatches = a->dispatches; r->cs_skipped = a->cs_skipped;
        r->skips[9] = (uint32_t)(g_stat_skips[9] - FD.skip_base[9]); FD.skip_base[9] = g_stat_skips[9];
    }
    r->bindless = a->bindless; r->key_more = a->key_more; r->use_more = a->use_more;
    r->key0 = (uint32_t)m->nkey;
    for (int i = 0; i < a->nkey; i++) { if (!FD_GROW(m->key, m->nkey, m->capkey)) { m->short_meta = 1; break; } m->key[m->nkey++] = a->key[i]; }
    r->nkey = (uint32_t)m->nkey - r->key0; r->use0 = (uint32_t)m->nuse;
    for (int i = 0; i < a->nuse; i++) { if (!FD_GROW(m->use, m->nuse, m->capuse)) { m->short_meta = 1; break; } m->use[m->nuse++] = a->use[i]; }
    r->nuse = (uint32_t)m->nuse - r->use0; r->img0 = (uint32_t)m->nimg;
    fd_acc_reset(a);
    m->nrec++;
    return &m->rec[m->nrec - 1];
}
static int fd_cs_pending(void) { return g_fd_acc[1].dispatches || g_fd_acc[1].cs_skipped || g_fd_acc[1].nkey || g_stat_skips[9] != FD.skip_base[9]; }

/* After a pass's end barrier (end_rendering_inner), frames being copied only: its records and its colour copies */
static void fd_pass_end(VkCommandBuffer cb, int reason) {
    fd_meta *m = fd_meta_of(g_fd_cur);
    if (fd_cs_pending()) fd_emit(1, 0);
    fd_rec *p = fd_emit(0, reason);
    if (!p) return;
    int ri = m->nrec - 1, pass = m->npass++;
    vk_fdg_copy job[8]; int nj = 0; uint32_t y[VK_FDG_ATLASES] = {0, 0, 0};
    for (uint32_t i = 0; i < R.ncolor && i < 8; i++) {
        vk_tex *x = R.ctex[i];
        if (!x && !R.cfmt[i]) continue;   /* a hole in the attachment list */
        if (!FD_GROW(m->img, m->nimg, m->capimg)) { m->short_meta = 1; break; }
        fd_img *g = &m->img[m->nimg++]; memset(g, 0, sizeof *g);
        g->rec = ri; g->pass = pass; g->att = (uint8_t)i; g->serial = R.c_serial[i]; g->nvn_fmt = R.c_nvnfmt[i]; g->view_fmt = R.cfmt[i]; g->level = R.clevel[i]; g->layer = R.clayer[i];
        g->chunk = -1;
        if (x) {
            g->image = vk_tex_image(x); g->fmt = vk_tex_format(x); g->route = vk_tex_sparse_route(x); g->nch = (uint8_t)vk_fdg_channels(g->fmt);
            g->w = vk_tex_width(x, MINV(g->level, vk_tex_levels(x) - 1)); g->h = vk_tex_height(x, MINV(g->level, vk_tex_levels(x) - 1));
            struct vk_sp_img *sp = vk_tex_sparse_img(x);
            if (sp) vk_sparse_img_region(sp, g->layer, g->level, (VkOffset2D){0, 0}, (VkExtent2D){g->w, g->h}, g->sparse, sizeof g->sparse, &g->places, &g->unbound, &g->zero);
        }
        int atlas = 0; VkFilter filter = VK_FILTER_NEAREST;
        if (R.w < FD.minw) { g->skip = "pass narrower than the minimum width"; continue; }
        if (R.native) { g->skip = "native UI pass"; continue; }
        if (!fd_atlas(cb)) { g->skip = "no atlas"; continue; }
        if ((g->skip = fd_copyable(x, g->level, g->layer, (int)R.samples, &atlas, &filter))) continue;
        if (g->unbound && FD.unbound_skip) { g->skip = "native sparse target with places bound to no page (TOTK_OHOS_FLASH_DUMP_UNBOUND=skip)"; continue; }
        g->scale = FD.scale; g->atlas = (uint8_t)atlas;
        vk_fdg_thumb(g->w, g->h, FD.scale, atlas, &g->tw, &g->th);
        if (y[atlas] + g->th > vk_fdg_height[atlas]) { fd_flush(cb, job, nj, 0); nj = 0; y[0] = y[1] = y[2] = 0; }
        int ck; uint32_t off, bytes = g->tw * g->th * vk_fdg_bpp(atlas);
        if (!vk_fdr_space(&FD.ring, g_fd_cur, bytes, &ck, &off)) { g->skip = "no room: the copy budget (TOTK_OHOS_FLASH_DUMP_MB) or the GL gate"; m->missing++; continue; }
        g->chunk = ck; g->off = off; m->copied++; m->bytes += bytes;
        job[nj++] = (vk_fdg_copy){g->image, g->level, g->layer, 0, 0, g->w, g->h, g->tw, g->th, y[atlas], atlas, filter, ((fd_hbuf *)FD.ring.ck[ck].handle)->buf, off};
        y[atlas] += g->th;
    }
    fd_flush(cb, job, nj, 0);
    m->rec[ri].nimg = (uint32_t)m->nimg - m->rec[ri].img0;
}

/* The presented picture of frame n, shrunk (at most FD_FIN_W x FD_FIN_H) into its entry of the final ring */
static void fd_final(uint64_t n, const tex_t *t, const int crop[4]) {
    int e = (int)(n % FD_FINALS);
    FD.fin[e].frame = 0;
    if (!t || FD.fin_state < 0) return;
    vk_tex *x = vk_tex_get(t); if (!x) return;
    VkCommandBuffer cb = vk_cb();
    if (!fd_atlas(cb)) return;
    int atlas = 0; VkFilter filter = VK_FILTER_NEAREST;
    if (fd_copyable(x, 0, 0, 1, &atlas, &filter)) return;
    if (atlas == VK_FDG_F16) atlas = VK_FDG_SRGB;   /* the ring holds RGBA8 */
    uint32_t w = vk_tex_width(x, 0), h = vk_tex_height(x, 0); int32_t cx = 0, cy = 0;
    if (crop && crop[2] > 0 && crop[3] > 0 && crop[0] >= 0 && crop[1] >= 0 && (uint32_t)(crop[0] + crop[2]) <= w && (uint32_t)(crop[1] + crop[3]) <= h) { cx = crop[0]; cy = crop[1]; w = (uint32_t)crop[2]; h = (uint32_t)crop[3]; }
    uint32_t tw = MINV(MAXV(w / 4, 8u), (uint32_t)FD_FIN_W), th = (uint32_t)((uint64_t)h * tw / w);
    if (th > FD_FIN_H) { th = FD_FIN_H; tw = (uint32_t)((uint64_t)w * th / h); }
    if (tw < 8 || th < 8) return;
    if (!FD.fin_buf.buf) {
        uint64_t mib = ((uint64_t)FD_FINALS * FD_FIN_BYTES + (1 << 20) - 1) >> 20;
        if (!fd_gl_ok(mib, "the presented pictures' ring") || !fd_host_buffer((VkDeviceSize)FD_FINALS * FD_FIN_BYTES, &FD.fin_buf)) {
            FD.fin_state = -1; LOGV("【红】[flashdump] no memory for the presented pictures: nothing is judged"); return;
        }
        FD.alloc_mib += mib;
    }
    vk_fdg_copy j = {vk_tex_image(x), 0, 0, cx, cy, w, h, tw, th, 0, atlas, filter, FD.fin_buf.buf, (VkDeviceSize)e * FD_FIN_BYTES};
    fd_flush(cb, &j, 1, 1);
    FD.fin[e].frame = n; FD.fin[e].w = tw; FD.fin[e].h = th;
}

/* ---------- PNG (zlib through dlopen when the system has it, stored blocks otherwise) ---------- */
static uint32_t fd_crc(uint32_t c, const uint8_t *p, size_t n) {
    static uint32_t t[256]; static int ready;
    if (!ready) { for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = v & 1 ? 0xedb88320u ^ (v >> 1) : v >> 1; t[i] = v; } ready = 1; }
    c = ~c; for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 255] ^ (c >> 8); return ~c;
}
static void fd_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void fd_chunk_out(FILE *f, const char *type, const uint8_t *d, size_t n) {
    uint8_t h[8]; fd_be32(h, (uint32_t)n); memcpy(h + 4, type, 4); fwrite(h, 1, 8, f); if (n) fwrite(d, 1, n, f);
    uint32_t c = fd_crc(0, h + 4, 4); c = fd_crc(c, d, n); fd_be32(h, c); fwrite(h, 1, 4, f);
}
static int (*fd_compress2)(uint8_t *, unsigned long *, const uint8_t *, unsigned long, int);
static unsigned long (*fd_compress_bound)(unsigned long);
static const char *fd_png_kind = "stored";
/* writer thread only; returns the file's bytes (0: not written) */
static size_t fd_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    static int looked;
    if (!looked) {
        looked = 1;
        void *z = dlopen("libz.so", RTLD_NOW | RTLD_LOCAL); if (!z) z = dlopen("libz.so.1", RTLD_NOW | RTLD_LOCAL);
        if (z) { fd_compress2 = (int (*)(uint8_t *, unsigned long *, const uint8_t *, unsigned long, int))dlsym(z, "compress2"); fd_compress_bound = (unsigned long (*)(unsigned long))dlsym(z, "compressBound"); }
        if (fd_compress2 && fd_compress_bound) fd_png_kind = "zlib level 1"; else fd_compress2 = NULL;
    }
    size_t row = (size_t)w * 4 + 1, raw_n = row * h;
    uint8_t *raw = malloc(raw_n); if (!raw) return 0;
    for (uint32_t y = 0; y < h; y++) { raw[y * row] = 0; memcpy(raw + y * row + 1, rgba + (size_t)y * w * 4, (size_t)w * 4); }
    uint8_t *z = NULL; size_t zn = 0;
    if (fd_compress2) {
        unsigned long cap = fd_compress_bound((unsigned long)raw_n); z = malloc(cap);
        if (z && fd_compress2(z, &cap, raw, (unsigned long)raw_n, 1) == 0) zn = cap; else { free(z); z = NULL; }
    }
    if (!z) {   /* zlib stream of stored blocks */
        size_t blocks = (raw_n + 65534) / 65535; zn = 2 + raw_n + blocks * 5 + 4; z = malloc(zn);
        if (!z) { free(raw); return 0; }
        uint8_t *o = z; *o++ = 0x78; *o++ = 0x01;
        uint32_t s1 = 1, s2 = 0;
        for (size_t at = 0; at < raw_n; ) {
            size_t n = MINV(raw_n - at, (size_t)65535);
            *o++ = at + n == raw_n; *o++ = (uint8_t)n; *o++ = (uint8_t)(n >> 8); *o++ = (uint8_t)~n; *o++ = (uint8_t)(~n >> 8);
            memcpy(o, raw + at, n); o += n;
            for (size_t i = 0; i < n; ) { size_t k = MINV(n - i, (size_t)5552); for (size_t e = i + k; i < e; i++) { s1 += raw[at + i]; s2 += s1; } s1 %= 65521; s2 %= 65521; }
            at += n;
        }
        fd_be32(o, s2 << 16 | s1); o += 4; zn = (size_t)(o - z);
    }
    free(raw);
    FILE *f = fopen(path, "wb");
    if (!f) { free(z); return 0; }
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t ihdr[13]; fd_be32(ihdr, w); fd_be32(ihdr + 4, h); ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    fwrite(sig, 1, 8, f); fd_chunk_out(f, "IHDR", ihdr, 13); fd_chunk_out(f, "IDAT", z, zn); fd_chunk_out(f, "IEND", NULL, 0);
    fclose(f); free(z);
    return zn + 57;
}

/* ---------- a dump: queued by the walker with its slots held; the writer copies them out, lets them go, then writes ---------- */
static void fd_opaque(const uint8_t *src, uint32_t w, uint32_t h, int nch, uint8_t *dst) {   /* alpha shown opaque, 1- and 2-channel targets as grey / RG */
    for (size_t i = 0; i < (size_t)w * h; i++) {
        uint8_t r = src[i * 4], g = src[i * 4 + 1], b = src[i * 4 + 2];
        if (nch == 1) g = b = r; else if (nch == 2) b = 0;
        dst[i * 4] = r; dst[i * 4 + 1] = g; dst[i * 4 + 2] = b; dst[i * 4 + 3] = 255;
    }
}
static void *fd_dup(const void *p, size_t n) { if (!n) return NULL; void *q = malloc(n); if (q) memcpy(q, p, n); return q; }
static void fd_frame_free(fd_frame *f) {
    if (f->px) for (int i = 0; i < f->m.nimg; i++) free(f->px[i]);
    free(f->px); free(f->grid); free(f->nan); free(f->inf); free(f->fs);
    free(f->m.rec); free(f->m.img); free(f->m.key); free(f->m.use); free(f->m.ftex);
    memset(f, 0, sizeof *f);
}
/* writer: frame k of the job out of its held slot into the writer's memory (shown as RGBA8), then the slot is let go */
static void fd_copy_frame(fd_job *jb, int k) {
    fd_frame *f = &jb->f[k]; const fd_meta *s = &jb->snap[k];
    f->frame = jb->sframe[k];
    if (jb->slot[k] < 0) return;
    f->m = *s;
    f->m.rec = fd_dup(s->rec, (size_t)s->nrec * sizeof *s->rec); f->m.img = fd_dup(s->img, (size_t)s->nimg * sizeof *s->img);
    f->m.key = fd_dup(s->key, (size_t)s->nkey * sizeof *s->key); f->m.use = fd_dup(s->use, (size_t)s->nuse * sizeof *s->use);
    f->m.ftex = fd_dup(s->ftex, (size_t)s->nftex * sizeof *s->ftex);
    f->m.caprec = s->nrec; f->m.capimg = s->nimg; f->m.capkey = s->nkey; f->m.capuse = s->nuse; f->m.capftex = s->nftex;
    int n = s->nimg;
    f->px = calloc((size_t)(n ? n : 1), sizeof *f->px); f->grid = calloc((size_t)(n ? n : 1), sizeof *f->grid);
    f->nan = calloc((size_t)(n ? n : 1), sizeof *f->nan); f->inf = calloc((size_t)(n ? n : 1), sizeof *f->inf); f->fs = calloc((size_t)(n ? n : 1), sizeof *f->fs);
    int ok = f->px && f->grid && f->nan && f->inf && f->fs && (!s->nrec || f->m.rec) && (!n || f->m.img) && (!s->nkey || f->m.key) && (!s->nuse || f->m.use) && (!s->nftex || f->m.ftex);
    if (ok) {
        for (int c = 0; c < jb->nck[k]; c++) fd_invalidate(jb->ckh[k][c], 0, FD_CHUNK);
        for (int i = 0; i < n; i++) {
            const fd_img *g = &f->m.img[i]; if (g->skip || g->chunk < 0) continue;
            const uint8_t *src = NULL;
            for (int c = 0; c < jb->nck[k]; c++) if (jb->ckid[k][c] == g->chunk) src = jb->ckh[k][c]->ptr + g->off;
            uint8_t *d = src ? malloc((size_t)g->tw * g->th * 4) : NULL;
            if (!d) continue;
            if (g->atlas == VK_FDG_F16) vk_fd_f16_rgba8((const uint16_t *)src, g->tw, g->th, g->nch, d, &f->nan[i], &f->inf[i]);
            else fd_opaque(src, g->tw, g->th, g->nch, d);
            f->px[i] = d;
        }
        f->have = 1;
    } else LOGV("【红】[flashdump] frame %llu: no memory to copy frame %llu out: written without it", (unsigned long long)jb->frame, (unsigned long long)f->frame);
    vk_fdr_release(&FD.ring.slot[jb->slot[k]]);
    jb->slot[k] = -1;
}
static void fd_copy_job(fd_job *jb) {
    for (int k = 0; k < 3; k++) fd_copy_frame(jb, k);
    pthread_mutex_lock(&FD.mu); jb->copied = 1; pthread_mutex_unlock(&FD.mu);
}
static void fd_service(void) {   /* writer, between files: copy out the jobs queued since, so their slots go back soon */
    for (;;) {
        pthread_mutex_lock(&FD.mu);
        fd_job *j = FD.q; while (j && j->copied) j = j->next;
        pthread_mutex_unlock(&FD.mu);
        if (!j) return;
        fd_copy_job(j);
    }
}
static int fd_near(uint32_t a, uint32_t b) { uint32_t d = a > b ? a - b : b - a, m = MAXV(a, b); return d <= MAXV(2u, m / 32); }
static const char *fd_first_fs(const fd_meta *m, int rec) {
    if (rec < 0 || rec >= m->nrec) return NULL;
    const fd_rec *r = &m->rec[rec];
    for (uint32_t i = 0; i < r->nkey; i++) { const fd_key *k = &m->key[r->key0 + i]; if (k->stage == 1 && !k->reason) return k->key; }
    return NULL;
}
/* the same target in two frames: format and attachment, and the same serial, or a size within 1/32 (dynamic resolution
   moves the scene targets by a few texels) drawn by the same first fragment shader */
static int fd_same(const fd_frame *A, int ia, const fd_frame *B, int ib) {
    const fd_img *a = &A->m.img[ia], *b = &B->m.img[ib];
    if (a->fmt != b->fmt || a->att != b->att) return 0;
    if (a->serial && a->serial == b->serial) return 1;
    const char *fa = A->fs[ia], *fb = B->fs[ib];
    return fd_near(a->w, b->w) && fd_near(a->h, b->h) && fa && fb && !strcmp(fa, fb);
}
/* pair[i] for each copy i of B: its counterpart in A (longest common subsequence in pass order), -1 if none */
static void fd_pair(const fd_frame *A, const fd_frame *B, int *pair) {
    for (int i = 0; i < B->m.nimg; i++) pair[i] = -1;
    if (!A->have || !B->have) return;
    int na = 0, nb = 0, *ia = malloc(sizeof(int) * (size_t)(A->m.nimg + 1)), *ib = malloc(sizeof(int) * (size_t)(B->m.nimg + 1));
    uint16_t *L = NULL;
    if (ia && ib) {
        for (int i = 0; i < A->m.nimg; i++) if (A->px[i]) ia[na++] = i;
        for (int i = 0; i < B->m.nimg; i++) if (B->px[i]) ib[nb++] = i;
        L = calloc((size_t)(na + 1) * (size_t)(nb + 1), sizeof *L);
    }
    if (L) {
        #define FD_L(i, j) L[(size_t)(i) * (size_t)(nb + 1) + (size_t)(j)]
        for (int i = na - 1; i >= 0; i--) for (int j = nb - 1; j >= 0; j--)
            FD_L(i, j) = fd_same(A, ia[i], B, ib[j]) ? (uint16_t)(FD_L(i + 1, j + 1) + 1) : MAXV(FD_L(i + 1, j), FD_L(i, j + 1));
        for (int i = 0, j = 0; i < na && j < nb; ) {
            if (fd_same(A, ia[i], B, ib[j])) { pair[ib[j]] = ia[i]; i++; j++; }
            else if (FD_L(i + 1, j) >= FD_L(i, j + 1)) i++; else j++;
        }
        #undef FD_L
    }
    free(L); free(ia); free(ib);
}
static void fd_name(char *out, size_t n, char tag, const fd_img *g) { snprintf(out, n, "%c_p%04d_c%u.png", tag, g->pass, g->att); }
/* the record of frame f before record `before` that last wrote image `img`: a colour target, or a storage image */
static const char *fd_writer_of(const fd_frame *f, int before, VkImage img, char *buf, size_t n) {
    if (!img) return NULL;
    for (int ri = before - 1; ri >= 0; ri--) {
        const fd_rec *r = &f->m.rec[ri];
        for (uint32_t q = 0; q < r->nimg; q++) if (f->m.img[r->img0 + q].image == img) { snprintf(buf, n, "drawn in p%04d", r->pass); return buf; }
        for (uint32_t q = 0; q < r->nuse; q++) {
            const fd_use *u = &f->m.use[r->use0 + q];
            if (u->storage && u->ftex < (uint32_t)f->m.nftex && f->m.ftex[u->ftex].t.made && f->m.ftex[u->ftex].t.image == img) {
                if (r->kind) snprintf(buf, n, "written by the dispatches before p%04d", r->pass); else snprintf(buf, n, "image store in p%04d", r->pass);
                return buf;
            }
        }
    }
    return NULL;
}
static void fd_rec_lines(FILE *f, const fd_frame *fr, int ri, char tag, const int *pa, const int *pc, const fd_frame *A, const fd_frame *C, const unsigned char *odd) {
    const fd_rec *r = &fr->m.rec[ri]; const fd_meta *m = &fr->m;
    if (r->kind) { if (r->pass >= fr->m.npass) fprintf(f, "cs after the last pass: %u dispatches", r->dispatches); else fprintf(f, "cs before p%04d: %u dispatches", r->pass, r->dispatches); }
    else {
        fprintf(f, "p%04d %ux%u colour %u depth %d draws %u cleared %#x end %s", r->pass, r->w, r->h, r->ncolor, (int)r->dfmt, r->draws, r->cleared,
                r->reason >= 0 && r->reason < (int)(sizeof fd_end_name / sizeof *fd_end_name) ? fd_end_name[r->reason] : "?");
        if (r->secondary) fprintf(f, " rec(%u chunks on the recorder threads, %u inline)", r->chunks_par, r->chunks_inl); else fprintf(f, " walker-inline");
        if (r->native) fprintf(f, " native-UI");
        if (r->samples > 1) fprintf(f, " multisampled");
        if (r->layers > 1) fprintf(f, " layers %u", r->layers);
    }
    for (int st = 0; st < 6; st++) {
        if (st > 1 && st < 5) continue;
        int n = 0;
        for (uint32_t i = 0; i < r->nkey; i++) { const fd_key *k = &m->key[r->key0 + i]; if (k->stage != st || k->reason) continue;
            fprintf(f, "%s %s", n++ ? "" : st == 0 ? " vs" : st == 1 ? " fs" : " cs", k->key); if (k->count > 1) fprintf(f, "(%u)", k->count); }
    }
    if (r->key_more) fprintf(f, " (+%u more keys)", r->key_more);
    if (r->bindless) fprintf(f, " | %u draws index the bindless pools", r->bindless);
    fputc('\n', f);
    {   /* what was skipped */
        int any = 0; for (int i = 0; i < FD_NSKIP; i++) any |= r->skips[i] != 0;
        int keys = 0; for (uint32_t i = 0; i < r->nkey; i++) keys |= m->key[r->key0 + i].reason != 0;
        if (any || keys || r->cs_skipped) {
            fprintf(f, "    skipped:");
            for (int i = 0; i < FD_NSKIP; i++) if (r->skips[i]) fprintf(f, " %s %u;", fd_skip_name[i], r->skips[i]);
            if (r->cs_skipped) fprintf(f, " dispatches whose pipeline is not built %u;", r->cs_skipped);
            for (uint32_t i = 0; i < r->nkey; i++) { const fd_key *k = &m->key[r->key0 + i]; if (!k->reason) continue;
                fprintf(f, " %s %s %s x%u;", k->reason == 10 ? "compiling" : k->reason == 7 ? "failed" : "not built", k->stage == 0 ? "vs" : k->stage == 1 ? "fs" : "cs", k->key, k->count); }
            fputc('\n', f);
        }
    }
    for (uint32_t q = 0; q < r->nimg; q++) {
        int i = (int)(r->img0 + q); const fd_img *g = &m->img[i]; char nm[48];
        fprintf(f, "  c%u ser %llu VkFormat %d/%d nvn %#x %ux%u L%u/%u", g->att, (unsigned long long)g->serial, (int)g->fmt, (int)g->view_fmt, g->nvn_fmt, g->w, g->h, g->level, g->layer);
        if (g->route) fprintf(f, " %s", fd_route_name(g->route));
        if (g->sparse[0]) fprintf(f, " [%s]", g->sparse);
        if (g->places) fprintf(f, " copied level: %u places, %u bound to no page%s, %u to the zero page", g->places, g->unbound, g->unbound ? " (what the copy reads there is the driver's)" : "", g->zero);
        if (g->skip) { fprintf(f, ": not copied (%s)\n", g->skip); continue; }
        fd_name(nm, sizeof nm, tag, g);
        fprintf(f, " -> %s %ux%u (1/%u, %s atlas)", nm, g->tw, g->th, g->scale, vk_fdg_name[g->atlas]);
        if (!fr->px || !fr->px[i]) { fprintf(f, ", not copied out\n"); continue; }
        if (fr->nan[i] || fr->inf[i]) fprintf(f, ", NaN %llu texels (magenta) infinity %llu (cyan)", (unsigned long long)fr->nan[i], (unsigned long long)fr->inf[i]);
        if (pa) {
            int a = pa[i], c = pc ? pc[i] : -1;
            if (a < 0) fprintf(f, ", no counterpart in the frame before");
            else fprintf(f, ", against a_p%04d_c%u %.1f", A->m.img[a].pass, A->m.img[a].att, vk_fd_diff(&fr->grid[i], &A->grid[a], 0));
            if (C && C->have) { if (c < 0) fprintf(f, ", no counterpart in the frame after"); else fprintf(f, ", against c_p%04d_c%u %.1f", C->m.img[c].pass, C->m.img[c].att, vk_fd_diff(&fr->grid[i], &C->grid[c], 0)); }
            if (a >= 0 && c >= 0) fprintf(f, " (a against c %.1f)", vk_fd_diff(&A->grid[a], &C->grid[c], 0));
            if (odd && odd[i]) fprintf(f, ", CHANGED FOR THIS FRAME ONLY");
        }
        vk_fd_params prm = VK_FD_PARAMS_DEFAULT;
        if (fr->grid[i].ok) for (int rg = 0; rg < VK_FD_REGIONS; rg++) { float c[3]; if (vk_fd_solid(&fr->grid[i], rg, &prm, c)) { fprintf(f, ", ONE COLOUR: %s rgb(%.0f,%.0f,%.0f)", vk_fd_region_name[rg], c[0], c[1], c[2]); break; } }
        fputc('\n', f);
    }
    if (r->nuse || r->use_more) {
        fprintf(f, "    %s:", r->kind ? "images and textures" : "textures");
        for (uint32_t q = 0; q < r->nuse; q++) {
            const fd_use *u = &m->use[r->use0 + q];
            fprintf(f, "%s %s%s%s%s", q ? " |" : "", u->storage ? "image " : "", u->stage_mask & 1 ? "v" : "", u->stage_mask & 2 ? "f" : "", u->stage_mask & 4 ? "c" : "");
            if (u->ftex >= (uint32_t)m->nftex) { fprintf(f, " (not recorded)"); continue; }
            const fd_ftex *t = &m->ftex[u->ftex];
            fprintf(f, " id %d", t->tid);
            if (!t->registered) { fprintf(f, " NOT REGISTERED (a dummy is bound)"); continue; }
            fprintf(f, " ser %llu %ux%u", (unsigned long long)t->t.serial, t->t.w, t->t.h);
            if (t->t.depth > 1) fprintf(f, "x%u", t->t.depth);
            fprintf(f, " fmt %#x target %d", t->t.fmt, t->t.target);
            if (!t->t.made) { fprintf(f, " (no image made yet)"); continue; }
            if (t->t.route) fprintf(f, " %s", fd_route_name(t->t.route));
            if (t->t.route == VK_SP_ROUTE_PLACEHOLDER) fprintf(f, " %ux%u", t->t.img_w, t->t.img_h);
            if (t->t.sparse[0]) fprintf(f, " [%s]", t->t.sparse);
            char wb[64]; const char *w = fd_writer_of(fr, ri, t->t.image, wb, sizeof wb);
            if (w) fprintf(f, " (%s)", w);
        }
        if (r->use_more) fprintf(f, " | %u more bindings not listed", r->use_more);
        fputc('\n', f);
    }
}
/* writer: the job's PNGs and index.txt */
static void fd_write_job(fd_job *jb) {
    fd_frame *A = &jb->f[0], *B = &jb->f[1], *C = &jb->f[2];
    static const char tag[3] = {'a', 'b', 'c'};
    char path[800], d[700];
    snprintf(d, sizeof d, "%s", FD.dir); mkdir(d, 0755);
    snprintf(d, sizeof d, "%s/flashdump", FD.dir); mkdir(d, 0755);
    snprintf(d, sizeof d, "%s/flashdump/%s", FD.dir, FD.run); mkdir(d, 0755);
    mkdir(jb->dir, 0755);
    size_t bytes = 0; int files = 0;
    static const char *const fin_name[4] = {"a_final.png", "b_final.png", "b2_final.png", "c_final.png"};
    for (int k = 0; k < 4; k++) if (jb->fin[k]) {
        fd_opaque(jb->fin[k], jb->fw[k], jb->fh[k], 4, jb->fin[k]);
        snprintf(path, sizeof path, "%s/%s", jb->dir, fin_name[k]); size_t n = fd_png(path, jb->fin[k], jb->fw[k], jb->fh[k]); bytes += n; files += n != 0;
        fd_service();
    }
    for (int k = 0; k < 3; k++) {
        fd_frame *f = &jb->f[k]; if (!f->have) continue;
        for (int i = 0; i < f->m.nimg; i++) {
            if (f->px[i]) vk_fd_grid_rgba8(f->px[i], f->m.img[i].tw, f->m.img[i].th, (size_t)f->m.img[i].tw * 4, &f->grid[i]);
            f->fs[i] = fd_first_fs(&f->m, f->m.img[i].rec);
        }
    }
    int nb = B->m.nimg;
    int *pa = malloc(sizeof(int) * (size_t)(nb + 1)), *pc = malloc(sizeof(int) * (size_t)(nb + 1)); unsigned char *odd = calloc((size_t)(nb + 1), 1);
    if (!pa || !pc || !odd) { free(pa); free(pc); free(odd); pa = pc = NULL; odd = NULL; LOGV("【红】[flashdump] frame %llu: no memory to compare the copies", (unsigned long long)jb->frame); }
    vk_fd_params prm = VK_FD_PARAMS_DEFAULT;
    int first_odd = -1, odd_r = -1, first_diff = -1, first_solid = -1, solid_r = -1, n_odd = 0, unpaired = 0; float odd_d[3] = {0, 0, 0}, diff_v = 0, solid_rgb[3] = {0, 0, 0};
    if (pa) {
        fd_pair(A, B, pa); fd_pair(C, B, pc);
        for (int i = 0; i < nb; i++) {
            if (!B->px[i] || !B->grid[i].ok) continue;
            int a = pa[i], c = pc[i];
            unpaired += a < 0;
            int r; float dd[3];
            if (a >= 0 && c >= 0 && A->grid[a].ok && C->grid[c].ok && vk_fd_odd(&A->grid[a], &B->grid[i], &C->grid[c], &prm, &r, dd)) {
                odd[i] = 1; n_odd++;
                if (first_odd < 0) { first_odd = i; odd_r = r; memcpy(odd_d, dd, sizeof dd); }
            }
            if (a >= 0 && A->grid[a].ok && first_diff < 0) { float v = vk_fd_diff(&B->grid[i], &A->grid[a], 0); if (v > prm.diff) { first_diff = i; diff_v = v; } }
            if (first_solid < 0) for (int rg = 0; rg < VK_FD_REGIONS; rg++) {
                float c3[3], c0[3];
                if (!vk_fd_solid(&B->grid[i], rg, &prm, c3)) continue;
                if (a >= 0 && A->grid[a].ok && vk_fd_solid(&A->grid[a], rg, &prm, c0) && fabsf(c3[0] - c0[0]) <= prm.solid_tol && fabsf(c3[1] - c0[1]) <= prm.solid_tol && fabsf(c3[2] - c0[2]) <= prm.solid_tol) continue;
                first_solid = i; solid_r = rg; memcpy(solid_rgb, c3, sizeof c3); break;
            }
        }
    }
    /* the pictures: every copy of the flash; of the frames before and after, the counterparts of copies that differ, are
       one colour, have NaN, or every one (TOTK_OHOS_FLASH_DUMP_ALL=1) */
    for (int k = 0; k < 3; k++) {
        fd_frame *f = &jb->f[k]; if (!f->have) continue;
        unsigned char *want = calloc((size_t)(f->m.nimg + 1), 1); if (!want) continue;
        for (int i = 0; i < f->m.nimg; i++) if (f->px[i] && (k == 1 || FD.write_all)) want[i] = 1;
        if (k != 1 && pa) for (int i = 0; i < nb; i++) {
            int o = k == 0 ? pa[i] : pc[i]; if (o < 0 || !B->px[i] || !f->px[o]) continue;
            float v = vk_fd_diff(&B->grid[i], &f->grid[o], 0);
            if (v > 8 || odd[i] || B->nan[i] || i == first_solid) want[o] = 1;
        }
        for (int i = 0; i < f->m.nimg; i++) if (want[i]) {
            char nm[48]; fd_name(nm, sizeof nm, tag[k], &f->m.img[i]);
            snprintf(path, sizeof path, "%s/%s", jb->dir, nm);
            size_t n = fd_png(path, f->px[i], f->m.img[i].tw, f->m.img[i].th); bytes += n; files += n != 0;
            fd_service();
        }
        free(want);
    }
    snprintf(path, sizeof path, "%s/index.txt", jb->dir);
    FILE *f = fopen(path, "w");
    if (f) {
        const char *thr = getenv("TOTK_VK_REC_THREADS"), *e = getenv("TOTK_OHOS_FLASH_DUMP");
        fprintf(f, "flash dump of frame %llu, run %s (TOTK_OHOS_FLASH_DUMP=%s; recorder threads TOTK_VK_REC_THREADS=%s; span %d, %d slots, budget %d MiB, GL gate %d%%)\n",
                (unsigned long long)jb->frame, FD.run, e ? e : "?", thr ? thr : "(unset: the default)", FD.sch.p.span, FD.ring.nslots, FD.budget_mib, FD.gl_pct);
        fprintf(f, "verdict (%s): %s\n", vk_fd_kind_name[jb->kind], jb->why);
        fprintf(f, "judged on the game's presented picture (before SGSR, the window copy and the presenter): a black_check / bright flash line for a frame with no\n"
                   "  flashdump verdict points after the game's last pass (post-processing, window copy, presenter), where these copies do not reach\n");
        fprintf(f, "frames: a = %llu (the frame before)%s, b = %llu (the flash)%s, c = %llu (the frame after, back to normal)%s\n",
                (unsigned long long)A->frame, A->have ? "" : " [passes not copied]", (unsigned long long)B->frame, B->have ? "" : " [passes not copied]",
                (unsigned long long)C->frame, C->have ? "" : " [passes not copied: no slot or not done]");
        fprintf(f, "presented pictures: a_final.png b_final.png%s c_final.png (frames %llu..%llu)\n", jb->v.span > 1 ? " b2_final.png (the second frame of the flash)" : "",
                (unsigned long long)jb->fframe[0], (unsigned long long)jb->fframe[3]);
        if (jb->mem_have) fprintf(f, "memory at the verdict: GL %llu MiB, GpuTotalUsed %llu MiB, kill line %llu MiB (this tool %llu MiB); since the range began: sparse blocks refused at 80%% %llu, pages refused %llu\n",
                                  (unsigned long long)jb->mem[0], (unsigned long long)jb->mem[2], (unsigned long long)jb->mem[3], (unsigned long long)FD.alloc_mib,
                                  (unsigned long long)(jb->sp.gl_gate - FD.sp0.gl_gate), (unsigned long long)(jb->sp.pages_refused - FD.sp0.pages_refused));
        fprintf(f, "culprit hints (pass order; a copy is the colour target after its pass):\n");
        if (first_odd >= 0) { const fd_img *g = &B->m.img[first_odd]; fprintf(f, "  first copy that changed for this frame only (|b-a| and |b-c| over %.0f, |a-c| under half of that): b_p%04d_c%u.png, %s: |b-a| %.1f |b-c| %.1f |a-c| %.1f (%d such copies)\n",
                                                           prm.diff, g->pass, g->att, vk_fd_region_name[odd_r], odd_d[0], odd_d[1], odd_d[2], n_odd); }
        else fprintf(f, "  no copy changed for this frame only%s\n", C->have ? "" : " (no copies of the frame after: only the two hints below)");
        if (first_solid >= 0) { const fd_img *g = &B->m.img[first_solid]; fprintf(f, "  first copy with a block of one colour the frame before does not have: b_p%04d_c%u.png, %s rgb(%.0f,%.0f,%.0f)\n", g->pass, g->att, vk_fd_region_name[solid_r], solid_rgb[0], solid_rgb[1], solid_rgb[2]); }
        else fprintf(f, "  no copy has a new block of one colour\n");
        if (first_diff >= 0) { const fd_img *g = &B->m.img[first_diff]; fprintf(f, "  first copy that differs from the frame before by more than %.0f: b_p%04d_c%u.png by %.1f (camera moves at the race start make this one early)\n", prm.diff, g->pass, g->att, diff_v); }
        { int nn = 0; for (int i = 0; i < nb; i++) if (B->px && B->px[i] && (B->nan[i] || B->inf[i])) { if (!nn++) fprintf(f, "  float copies with NaN / infinity:"); fprintf(f, " b_p%04d_c%u (%llu / %llu)", B->m.img[i].pass, B->m.img[i].att, (unsigned long long)B->nan[i], (unsigned long long)B->inf[i]); }
          if (nn) fputc('\n', f); }
        if (unpaired) fprintf(f, "  %d copies of the flash have no counterpart in the frame before (another pass list)\n", unpaired);
        for (int k = 0; k < 3; k++) {
            const fd_frame *fr = &jb->f[k]; if (!fr->have) continue;
            fprintf(f, "frame %llu counters, its first pass to its present:", (unsigned long long)fr->frame);
            for (int i = 0; i < FD_CTR; i++) fprintf(f, "%s %s %llu", i ? "," : "", fd_ctr_name[i], (unsigned long long)(fr->m.ctr1[i] - fr->m.ctr0[i]));
            fputc('\n', f);
        }
        fprintf(f, "legend: p<pass> <w>x<h> colour <n> depth <VkFormat> draws <n> cleared <bits> end <why> rec(<chunks to the recorder threads>, <inline>) | walker-inline;\n"
                   "        vs/fs/cs <shader key>(<draws>) (first %d of each kind); skipped: draws skipped by reason since the record before, and the keys of draws skipped for their pipeline;\n"
                   "        cs before p<n>: the dispatches between the pass before and p<n> (images: storage images they write);\n"
                   "        c<i> ser <serial> VkFormat <image>/<view> nvn <format> <w>x<h> L<level>/<layer> -> <png> (1/<shrink>, atlas): against a / c: mean |cell - cell'| of 8 x 8 cells, 0..255;\n"
                   "        textures: v/f/c stage, id <texture pool id> ser <serial> <w>x<h> fmt <NVN format> target, NOT REGISTERED / PLACEHOLDER / native sparse [places], (drawn in p<n> / written by ...)\n",
                FD_KEYS);
        for (int k = 0; k < 3; k++) {
            const fd_frame *fr = &jb->f[k]; if (!fr->have) continue;
            int copied = 0; for (int i = 0; i < fr->m.nimg; i++) copied += !fr->m.img[i].skip;
            fprintf(f, "\n== frame %llu (%c: %s): %d passes, %d records, %d colour targets, %d copied, %u without room%s\n", (unsigned long long)fr->frame, tag[k],
                    k == 0 ? "the frame before" : k == 1 ? "the flash" : "the frame after", fr->m.npass, fr->m.nrec, fr->m.nimg, copied, fr->m.missing,
                    fr->m.short_meta ? " (records cut short: no memory)" : "");
            for (int ri = 0; ri < fr->m.nrec; ri++) fd_rec_lines(f, fr, ri, tag[k], k == 1 ? pa : NULL, k == 1 ? pc : NULL, A, C, odd);
        }
        fclose(f); files++;
    }
    char od[48] = "none", sd[48] = "none";
    if (first_odd >= 0) snprintf(od, sizeof od, "b_p%04d_c%u", B->m.img[first_odd].pass, B->m.img[first_odd].att);
    if (first_solid >= 0) snprintf(sd, sizeof sd, "b_p%04d_c%u", B->m.img[first_solid].pass, B->m.img[first_solid].att);
    LOGV("[flashdump] frame %llu written to %s: first copy changed for this frame only %s, first new one-colour copy %s; %d files, %.1f MiB (PNG %s)",
         (unsigned long long)jb->frame, jb->dir, od, sd, files, bytes / 1048576.0, fd_png_kind);
    free(pa); free(pc); free(odd);
}
static void fd_job_free(fd_job *jb) { for (int k = 0; k < 3; k++) fd_frame_free(&jb->f[k]); for (int k = 0; k < 4; k++) free(jb->fin[k]); free(jb); }
/* the writer's loop: copy out the oldest job not copied yet, else write the oldest; returns when the queue is empty and
   FD.quit is set */
static void fd_writer_loop(void) {
    for (;;) {
        pthread_mutex_lock(&FD.mu);
        fd_job *j = NULL;
        for (;;) {
            j = FD.q; while (j && j->copied) j = j->next;
            if (!j) j = FD.q;
            if (j || FD.quit) break;
            pthread_cond_wait(&FD.cv, &FD.mu);
        }
        if (!j) { FD.writer = 0; pthread_mutex_unlock(&FD.mu); return; }
        int copy = !j->copied;
        FD.busy = 1;
        pthread_mutex_unlock(&FD.mu);
        if (copy) { fd_copy_job(j); pthread_mutex_lock(&FD.mu); FD.busy = 0; pthread_mutex_unlock(&FD.mu); continue; }
        fd_write_job(j);
        pthread_mutex_lock(&FD.mu);
        fd_job **at = &FD.q; while (*at && *at != j) at = &(*at)->next;
        if (*at) *at = j->next;
        FD.nq--; FD.busy = 0; FD.written++;
        pthread_mutex_unlock(&FD.mu);
        fd_job_free(j);
    }
}
static void *fd_writer(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "totk-fdump");   /* not "totk-walk" (inherited): ohos_sched.c leaves it alone, it is no walker */
#ifdef TOTK_OHOS
    totk_thread_ohos_unpin();   /* off the walker's CPUs: the startup set */
    (void)totk_thread_uclamp_set(0);
    (void)OH_QoS_SetThreadQoS(QOS_BACKGROUND);
#endif
    setpriority(PRIO_PROCESS, 0, 10);
    fd_writer_loop();
    return NULL;
}
/* frame j was judged a flash (vk_fd_sched_final, at the present after the frame after it was read) */
static void fd_flash(uint64_t j, const vk_fd_verdict *v) {
    FD.flagged++;
    int kind = vk_fd_kind(v); FD.kind_found[kind]++;
    char why[600]; vk_fd_verdict_text(v, why, sizeof why);
    uint64_t c = j + (uint64_t)(v->span > 1 ? 2 : 1);
    vk_fdr_slot *sa = vk_fdr_slot_of(&FD.ring, j - 1), *sb = vk_fdr_slot_of(&FD.ring, j), *sc = vk_fdr_slot_of(&FD.ring, c);
    const vk_fd_rec *ra = vk_fd_rec_get(&FD.sch, j - 1), *rb = vk_fd_rec_get(&FD.sch, j);
    pthread_mutex_lock(&FD.mu); int queued = FD.nq; pthread_mutex_unlock(&FD.mu);
    const char *no = NULL; char nob[160];
    if (FD.dumps >= FD.max_dumps) no = "all dumps written (TOTK_OHOS_FLASH_DUMP_MAX)";
    else if (FD.kind_dumps[kind] >= FD.per_kind) { snprintf(nob, sizeof nob, "%d %s dumps written already (TOTK_OHOS_FLASH_DUMP_PER)", FD.kind_dumps[kind], vk_fd_kind_name[kind]); no = nob; }
    else if (!rb || !rb->captured || !sb) no = "its passes were not copied (no free slot when it began: TOTK_OHOS_FLASH_DUMP_SLOTS)";
    else if (!ra || !ra->captured || !sa) no = "the frame before was not copied";
    else if (!mtl_wait(sa->fence, 0) || !mtl_wait(sb->fence, 0)) no = "their copies are not done on the GPU";
    else if (queued >= FD_QUEUE) no = "the writer still has 2 dumps to write";
    if (no) { LOGV("【红】[flashdump] frame %llu (%s): %s; not dumped: %s", (unsigned long long)j, vk_fd_kind_name[kind], why, no); return; }
    if (sc && !mtl_wait(sc->fence, 0)) sc = NULL;
    fd_job *jb = calloc(1, sizeof *jb);
    if (!jb) { LOGV("【红】[flashdump] frame %llu: no memory for the dump", (unsigned long long)j); return; }
    jb->frame = j; jb->v = *v; jb->kind = kind; snprintf(jb->why, sizeof jb->why, "%s", why);
    vk_fdr_slot *s3[3] = {sa, sb, sc}; uint64_t f3[3] = {j - 1, j, c};
    for (int k = 0; k < 3; k++) {
        jb->sframe[k] = f3[k]; jb->slot[k] = -1;
        if (!s3[k]) continue;
        jb->slot[k] = (int)(s3[k] - FD.ring.slot); jb->snap[k] = *fd_meta_of(s3[k]); jb->nck[k] = s3[k]->nck;
        for (int i = 0; i < s3[k]->nck; i++) { jb->ckid[k][i] = s3[k]->ck[i]; jb->ckh[k][i] = FD.ring.ck[s3[k]->ck[i]].handle; }
        vk_fdr_hold(s3[k]);
    }
    uint64_t ff[4] = {j - 1, j, v->span > 1 ? j + 1 : 0, c};
    for (int k = 0; k < 4; k++) {
        jb->fframe[k] = ff[k]; if (!ff[k]) continue;
        int e = (int)(ff[k] % FD_FINALS);
        if (FD.fin[e].frame != ff[k] || !mtl_wait(FD.fin[e].fence, 0)) continue;
        size_t n = (size_t)FD.fin[e].w * FD.fin[e].h * 4;
        fd_invalidate(&FD.fin_buf, (VkDeviceSize)e * FD_FIN_BYTES, n);
        if ((jb->fin[k] = malloc(n))) { memcpy(jb->fin[k], FD.fin_buf.ptr + (size_t)e * FD_FIN_BYTES, n); jb->fw[k] = FD.fin[e].w; jb->fh[k] = FD.fin[e].h; }
    }
    jb->mem_have = vk_mkw_memory(jb->mem); vk_sparse_stats(&jb->sp);
    snprintf(jb->dir, sizeof jb->dir, "%s/flashdump/%s/%llu", FD.dir, FD.run, (unsigned long long)j);
    FD.dumps++; FD.kind_dumps[kind]++;
    LOGV("【红】[flashdump] frame %llu (%s): %s; dumping frames %llu, %llu, %llu (%d + %d + %d passes) to %s (%d of %d)", (unsigned long long)j, vk_fd_kind_name[kind], why,
         (unsigned long long)(j - 1), (unsigned long long)j, (unsigned long long)c, jb->snap[0].npass, jb->snap[1].npass, sc ? jb->snap[2].npass : 0, jb->dir, FD.dumps, FD.max_dumps);
    pthread_mutex_lock(&FD.mu);
    fd_job **at = &FD.q; while (*at) at = &(*at)->next; *at = jb; FD.nq++;
    int make = !FD.writer; if (make) FD.writer = 1;
    pthread_cond_signal(&FD.cv);
    pthread_mutex_unlock(&FD.mu);
    if (make) {
        pthread_attr_t at2; pthread_attr_init(&at2); pthread_attr_setdetachstate(&at2, PTHREAD_CREATE_DETACHED);
        pthread_t th;
        if (pthread_create(&th, &at2, fd_writer, NULL)) {   /* no thread: written here, once (the walker waits for it) */
            LOGV("【红】[flashdump] no writer thread: the dump is written on the walker");
            pthread_mutex_lock(&FD.mu); FD.quit = 1; pthread_mutex_unlock(&FD.mu);
            fd_writer_loop();
            pthread_mutex_lock(&FD.mu); FD.quit = 0; FD.writer = 0; pthread_mutex_unlock(&FD.mu);
        }
        pthread_attr_destroy(&at2);
    }
}
/* the presented pictures done on the GPU, in frame order, to the schedule; verdicts may come out of each */
static void fd_poll(uint64_t n) {
    while (FD.next_final <= n && FD.next_final <= FD.last + 2) {
        uint64_t f = FD.next_final; int e = (int)(f % FD_FINALS);
        vk_fd_grid g; int have = 0;
        if (FD.fin[e].frame == f) {
            if (!mtl_wait(FD.fin[e].fence, 0)) break;   /* not done: the next present looks again */
            fd_invalidate(&FD.fin_buf, (VkDeviceSize)e * FD_FIN_BYTES, (VkDeviceSize)FD.fin[e].w * FD.fin[e].h * 4);
            vk_fd_grid_rgba8_step(FD.fin_buf.ptr + (size_t)e * FD_FIN_BYTES, FD.fin[e].w, FD.fin[e].h, (size_t)FD.fin[e].w * 4, 2, &g); have = g.ok;
        }
        uint64_t j[2], miss; unsigned bits; vk_fd_verdict v[2];
        int nj = vk_fd_sched_final(&FD.sch, f, have ? &g : NULL, j, v, &miss, &bits);
        FD.next_final++;
        if (miss) {
            FD.misses++;
            if (FD.misses <= FD_MISS_LOG)
                LOGV("[flashdump] frame %llu jumped (%s%s%s%s%s) and was not back in the next frame: a cut, or a flash of more frames%s",
                     (unsigned long long)miss, bits & VK_FD_DARK ? " dark" : "", bits & VK_FD_BRIGHT ? " bright" : "", bits & VK_FD_SOLID ? " solid" : "",
                     bits & VK_FD_HALF ? " half" : "", bits & VK_FD_CAST ? " cast" : "", FD.sch.p.span < 2 ? " (TOTK_OHOS_FLASH_DUMP_SPAN=2 judges flashes of two frames)" : "");
        }
        for (int k = 0; k < nj; k++) fd_flash(j[k], &v[k]);
    }
}
static void fd_meta_reset(fd_meta *m) { m->nrec = m->nimg = m->nkey = m->nuse = m->nftex = 0; m->npass = m->short_meta = 0; m->missing = m->copied = 0; m->bytes = 0; }
static void fd_ctr(uint64_t c[FD_CTR]) {   /* black_check's counters (pres_buf ctr) */
    uint64_t skipped = 0; for (int k = 0; k < 16; k++) skipped += g_stat_skips[k];
    c[0] = g_stat_draws; c[1] = g_stat_passes; c[2] = skipped; vk_res_counters(c + 3);
}
static void fd_free_all(void) {   /* the range is over, no writer: everything this tool made */
    vk_fdr_trim(&FD.ring, 1);
    for (int k = 0; k < VK_FDR_MAX_SLOTS; k++) { fd_meta *m = &FD.meta[k]; free(m->rec); free(m->img); free(m->key); free(m->use); free(m->ftex); memset(m, 0, sizeof *m); }
    for (int i = 0; i < VK_FDG_ATLASES; i++) if (FD.atlas[i]) { vkDestroyImage(V.dev, FD.atlas[i], NULL); vk_mem_free(&FD.atlas_mem[i]); FD.atlas[i] = VK_NULL_HANDLE; }
    FD.atlas_state = 0;
    fd_host_free(&FD.fin_buf);
    free(FD.fhash); FD.fhash = NULL;
}
static int fd_env_int(const char *name, int dflt, int lo, int hi) { const char *e = getenv(name); int v = e && *e ? atoi(e) : dflt; return v < lo ? lo : v > hi ? hi : v; }
static int fd_quota_left(void) {
    if (FD.dumps >= FD.max_dumps) return 0;
    for (int k = 0; k < VK_FD_KINDS; k++) if (FD.kind_dumps[k] < FD.per_kind) return 1;
    return 0;
}
/* At each present (mtl_present, under the recording lock, before the window copy): frame n ends here */
static void fd_present(uint64_t n, const tex_t *t, const int crop[4]) {
    if (FD.on < 0) {
        const char *e = getenv("TOTK_OHOS_FLASH_DUMP"); unsigned long long a = 0, b = 0; unsigned w = 256; FD.on = 0;
        if (!e || !*e || !strcmp(e, "0")) return;
        int k = sscanf(e, "%llu-%llu,%u", &a, &b, &w);
        if (k < 2) { k = sscanf(e, "%llu,%u", &a, &w); b = a; if (k < 1) { LOGV("TOTK_OHOS_FLASH_DUMP=%s: not <first>-<last>[,<min width>]: off", e); return; } }
        if (a < 3) a = 3;
        if (b < a) b = a;
        FD.first = a; FD.last = b; FD.minw = w; FD.scale = 4;
        FD.started = n + 1; FD.next_final = MAXV(FD.first - 1, FD.started);
        FD.max_dumps = fd_env_int("TOTK_OHOS_FLASH_DUMP_MAX", 8, 1, 64); FD.per_kind = fd_env_int("TOTK_OHOS_FLASH_DUMP_PER", 2, 1, 64);
        FD.budget_mib = fd_env_int("TOTK_OHOS_FLASH_DUMP_MB", 64, 24, 512); FD.gl_pct = fd_env_int("TOTK_OHOS_FLASH_DUMP_GL", 78, 10, 95);
        FD.tex_on = fd_env_int("TOTK_OHOS_FLASH_DUMP_TEX", 1, 0, 1); FD.write_all = fd_env_int("TOTK_OHOS_FLASH_DUMP_ALL", 0, 0, 1);
        { const char *u = getenv("TOTK_OHOS_FLASH_DUMP_UNBOUND"); FD.unbound_skip = u && !strcmp(u, "skip"); }
        vk_fd_params p = VK_FD_PARAMS_DEFAULT; p.span = fd_env_int("TOTK_OHOS_FLASH_DUMP_SPAN", 1, 1, 2);
        int slots = fd_env_int("TOTK_OHOS_FLASH_DUMP_SLOTS", p.span > 1 ? 5 : 4, 3, VK_FDR_MAX_SLOTS);
        /* the budget: atlases and the presented pictures first, copy buffers of 4 MiB with the rest */
        uint64_t fixed = 0; for (int i = 0; i < VK_FDG_ATLASES; i++) fixed += (uint64_t)VK_FDG_W * vk_fdg_height[i] * vk_fdg_bpp(i);
        fixed += (uint64_t)FD_FINALS * FD_FIN_BYTES; FD.fixed_mib = (fixed + (1 << 20) - 1) >> 20;
        int chunks = (int)(((uint64_t)FD.budget_mib - MINV((uint64_t)FD.budget_mib, FD.fixed_mib)) / (FD_CHUNK >> 20)); if (chunks < 2) chunks = 2;
        vk_fdr_init(&FD.ring, slots, FD_CHUNK, chunks, fd_chunk_alloc, fd_chunk_free, NULL);
        FD.fhash = calloc(FD_FHASH, sizeof *FD.fhash); FD.fgen = 1;
        FD.atom = V.props.limits.nonCoherentAtomSize ? V.props.limits.nonCoherentAtomSize : 64;
        g_fd_acc[0].gen = g_fd_acc[1].gen = 1; fd_acc_reset(&g_fd_acc[0]); fd_acc_reset(&g_fd_acc[1]);
        const char *d = getenv("TOTK_VK_SHOT_DIR"); snprintf(FD.dir, sizeof FD.dir, "%s", d && *d ? d : "shots");
        { time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm); snprintf(FD.run, sizeof FD.run, "%04d%02d%02d-%02d%02d%02d-%d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (int)getpid()); }
        vk_fd_sched_init(&FD.sch, FD.first, FD.last, &p);
        FD.copying = 1; FD.on = 1;
        LOGV("[flashdump] TOTK_OHOS_FLASH_DUMP=%s: frames %llu-%llu judged on the presented picture (brightness as black_check, a block of one colour, one half jumping, a colour cast; "
             "flashes of %s, TOTK_OHOS_FLASH_DUMP_SPAN); colour targets of passes at least %u wide copied at 1/4 a side (at most %d) after each pass in frames %llu-%llu; %d slots, budget %d MiB "
             "(%d copy buffers of 4 MiB + %llu MiB atlases and presented pictures), no copy buffer past %d%% of the GPU_LEAK_KILL line; dumps to %s/flashdump/%s/<frame> "
             "(at most %d, %d of a kind; textures listed %s); recorder threads unchanged",
             e, a, b, p.span > 1 ? "one or two frames" : "one frame", w, VK_FDG_W, a - 1, b + 1, slots, FD.budget_mib, chunks, (unsigned long long)FD.fixed_mib, FD.gl_pct, FD.dir, FD.run,
             FD.max_dumps, FD.per_kind, FD.tex_on ? "yes" : "no (TOTK_OHOS_FLASH_DUMP_TEX=0)");
    }
    if (!FD.on || FD.finished) return;
    if (n + 2 < FD.first) return;
    if (!FD.range_logged) {
        FD.range_logged = 1; FD.mem0_have = vk_mkw_memory(FD.mem0); vk_sparse_stats(&FD.sp0);
        LOGV("[flashdump] range begins at frame %llu: GL %llu MiB, GpuTotalUsed %llu MiB, kill line %llu MiB (80%%: %llu); sparse blocks refused at 80%% so far %llu",
             (unsigned long long)n, (unsigned long long)FD.mem0[0], (unsigned long long)FD.mem0[2], (unsigned long long)FD.mem0[3], (unsigned long long)(FD.mem0[3] * 4 / 5), (unsigned long long)FD.sp0.gl_gate);
    }
    if (n <= FD.last + 2) {
        /* the last pass belongs to this frame: the uniform flush and pass end present_window does next, done here first */
        if (t) { if (vk_lag_uniform_private()) vk_ub_touch((uint64_t)(uintptr_t)t->mem, t->L.size); else vk_ub_flush(); }
        vk_end_rendering_at(VK_PASS_END_PRESENT, 2);
        if (g_fd_cur && fd_cs_pending()) fd_emit(1, 0);   /* the dispatches after the last pass */
        int want_final = n + 1 >= FD.first && n >= FD.started && FD.next_final <= FD.last + 2;
        if (want_final) fd_final(n, t, crop);
        uint64_t fence = mtl_last_fence() + 1;   /* the submission being recorded: these copies and the frame's passes */
        if (want_final && FD.fin[n % FD_FINALS].frame == n) FD.fin[n % FD_FINALS].fence = fence;
        if (g_fd_cur) {
            vk_fdr_slot *s = g_fd_cur; fd_meta *m = fd_meta_of(s); g_fd_cur = NULL;
            s->fence = fence; s->state = 2; FD.captured++; fd_ctr(m->ctr1); FD.copy_fence = fence;
            if (m->missing) {
                FD.partial++;
                if (FD.scale < 8) { FD.scale = 8; LOGV("【红】[flashdump] frame %llu: %u of its copies found no room (budget %d MiB TOTK_OHOS_FLASH_DUMP_MB, GL gate %d%%): copies of later frames are 1/8 a side",
                                                       (unsigned long long)n, m->missing, FD.budget_mib, FD.gl_pct); }
            }
            if (!FD.logged_frame && m->nrec) {
                FD.logged_frame = 1;
                LOGV("[flashdump] frame %llu (first copied): %d passes, %d records, %d colour targets, %u copied (%.1f MiB at 1/%u), %u without room; %d of %d copy buffers made",
                     (unsigned long long)n, m->npass, m->nrec, m->nimg, m->copied, m->bytes / 1048576.0, FD.scale, m->missing, vk_fdr_live(&FD.ring), FD.ring.max_chunks);
            }
        }
        FD.last_fence = fence;   /* every copy so far is in it or before it */
    }
    fd_poll(n);
    if (FD.copying && !fd_quota_left()) {   /* every dump written or queued: no more copies; their memory once the writer let go */
        FD.copying = 0;
        LOGV("[flashdump] frame %llu: %d dumps (%s %d, %s %d, %s %d, %s %d, %s %d): no more pass copies; flashes are still judged and logged", (unsigned long long)n, FD.dumps,
             vk_fd_kind_name[0], FD.kind_dumps[0], vk_fd_kind_name[1], FD.kind_dumps[1], vk_fd_kind_name[2], FD.kind_dumps[2], vk_fd_kind_name[3], FD.kind_dumps[3], vk_fd_kind_name[4], FD.kind_dumps[4]);
    }
    if (!FD.copying && !FD.trimmed && !g_fd_cur && !vk_fdr_any_held(&FD.ring) && mtl_wait(FD.copy_fence, 0)) {   /* the GPU is past the last copies */
        int k = vk_fdr_trim(&FD.ring, 1); FD.trimmed = 1;
        LOGV("[flashdump] %d copy buffers (%d MiB) freed", k, k * (int)(FD_CHUNK >> 20));
    }
    uint64_t f1 = n + 1;
    if (f1 + 1 >= FD.first && f1 <= FD.last + 1 && f1 >= FD.started) {
        vk_fdr_slot *s = NULL;
        if (FD.copying) { s = vk_fdr_take(&FD.ring, f1, fd_needed, NULL); if (!s) FD.missed++; }
        vk_fd_sched_begin(&FD.sch, f1, s != NULL);
        fd_acc_reset(&g_fd_acc[0]); fd_acc_reset(&g_fd_acc[1]);
        if (s) {
            fd_meta *m = fd_meta_of(s); fd_meta_reset(m); fd_ctr(m->ctr0);
            for (int i = 0; i < FD_NSKIP; i++) FD.skip_base[i] = g_stat_skips[i];
            vk_record_chunk_counts(FD.ck_base);
            if (!++FD.fgen) FD.fgen = 1;
            FD.fhash_n = 0;
        }
        g_fd_cur = s;
    } else if (g_fd_cur) g_fd_cur = NULL;
    if (n > FD.last + 2 && FD.next_final > FD.last + 2 && mtl_wait(FD.last_fence, 0)) {
        pthread_mutex_lock(&FD.mu); int idle = !FD.nq && !FD.busy; if (idle) { FD.quit = 1; pthread_cond_signal(&FD.cv); } pthread_mutex_unlock(&FD.mu);
        if (!idle || vk_fdr_any_held(&FD.ring)) return;
        uint64_t m1[6] = {0}; int have = vk_mkw_memory(m1); vk_sp_stats sp1; vk_sparse_stats(&sp1);
        LOGV("[flashdump] frames %llu-%llu done: %llu frames copied, %llu not (no free slot: TOTK_OHOS_FLASH_DUMP_SLOTS), %llu with copies short of room (TOTK_OHOS_FLASH_DUMP_MB); "
             "%d flashes found (black %d, block %d, half %d, cast %d, bright %d), %d dumped to %s/flashdump/%s, %d written; %llu jumps not back in the next frame; "
             "copy buffers at most %d x 4 MiB + %llu MiB, %llu refused by the GL gate; GL %llu -> %s%llu MiB, GpuTotalUsed %llu -> %llu MiB; "
             "in the range: sparse blocks refused at 80%% %llu, pages refused %llu (not 0: the run is not clean, see the review notes)",
             (unsigned long long)FD.first, (unsigned long long)FD.last, (unsigned long long)FD.captured, (unsigned long long)FD.missed, (unsigned long long)FD.partial,
             FD.flagged, FD.kind_found[0], FD.kind_found[1], FD.kind_found[2], FD.kind_found[3], FD.kind_found[4], FD.dumps, FD.dir, FD.run, FD.written,
             (unsigned long long)FD.misses, FD.ring.peak, (unsigned long long)FD.fixed_mib, (unsigned long long)FD.gl_refused,
             (unsigned long long)FD.mem0[0], have ? "" : "? ", (unsigned long long)m1[0], (unsigned long long)FD.mem0[2], (unsigned long long)m1[2],
             (unsigned long long)(sp1.gl_gate - FD.sp0.gl_gate), (unsigned long long)(sp1.pages_refused - FD.sp0.pages_refused));
        fd_free_all(); FD.finished = 1; g_fd_cur = NULL;
    }
}
