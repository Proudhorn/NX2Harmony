/* Mario Kart World, TOTK_OHOS_FLASH_DUMP (vk_flash_dump.inc): the ring of frame slots the pass copies go into, the copy
   buffers they share under one budget, and the holds a dump's writer keeps on the slots it reads.

   Walker side (the recording thread, one at a time): vk_fdr_take gives frame f a free slot (first freeing the recorded
   slots no verdict needs any more, never one that is held), vk_fdr_space finds room for a copy in the slot's buffers, the
   frame is marked recorded (state 2) at its present, vk_fdr_hold holds a recorded slot for a dump job.
   Writer side (one thread): reads a held slot's buffers and records (the job reached it through a mutex, so everything the
   walker wrote before the hold is visible), copies them out, vk_fdr_release. A slot is reused only when no job holds it:
   holds is a count, so two dump jobs may hold the same slot (two flashes in a row share a frame) and the first one done
   does not free it under the second (review of the flash dump, item 1).
   Buffers: chunks of chunk_bytes, made on demand through the alloc callback (which may refuse: the budget is max_chunks,
   the callback adds the GPU memory gate), owned by one slot at a time, back in the pool when the slot is freed; the pool
   keeps them (made memory) until vk_fdr_trim. Self-contained for the host tests (tools/sparse_selftest/t_flash_ring.c). */
#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

enum { VK_FDR_MAX_SLOTS = 8, VK_FDR_MAX_CHUNKS = 64, VK_FDR_SLOT_CHUNKS = 48 };
typedef int (*vk_fdr_alloc_fn)(void *ctx, uint32_t bytes, void **handle, uint8_t **ptr);   /* 1: made */
typedef void (*vk_fdr_free_fn)(void *ctx, void *handle);
typedef int (*vk_fdr_needed_fn)(void *ctx, uint64_t frame);   /* 1 while a verdict may still dump that frame */
typedef struct { void *handle; uint8_t *ptr; int owner; } vk_fdr_chunk;   /* owner: the slot, -1 free (made) */
typedef struct {
    uint64_t frame, fence;
    int state;                       /* 0 free, 1 recording, 2 recorded */
    _Atomic int holds;               /* dump jobs that still read it */
    uint8_t ck[VK_FDR_SLOT_CHUNKS];  /* its chunks, in the order taken */
    int nck; uint32_t used;          /* bytes used in the last one */
} vk_fdr_slot;
typedef struct {
    int nslots; vk_fdr_slot slot[VK_FDR_MAX_SLOTS];
    uint32_t chunk_bytes; int max_chunks, nmade;
    vk_fdr_chunk ck[VK_FDR_MAX_CHUNKS];
    vk_fdr_alloc_fn alloc; vk_fdr_free_fn release; void *ctx;
    uint64_t refused;                /* chunks the callback did not make (budget gate, memory) */
    int peak;                        /* most chunks made at once */
} vk_fdr;

static void vk_fdr_init(vk_fdr *r, int nslots, uint32_t chunk_bytes, int max_chunks, vk_fdr_alloc_fn alloc, vk_fdr_free_fn release, void *ctx) {
    memset(r, 0, sizeof *r);
    r->nslots = nslots < 1 ? 1 : nslots > VK_FDR_MAX_SLOTS ? VK_FDR_MAX_SLOTS : nslots;
    r->chunk_bytes = chunk_bytes; r->max_chunks = max_chunks < 0 ? 0 : max_chunks > VK_FDR_MAX_CHUNKS ? VK_FDR_MAX_CHUNKS : max_chunks;
    r->alloc = alloc; r->release = release; r->ctx = ctx;
    for (int k = 0; k < r->nslots; k++) atomic_init(&r->slot[k].holds, 0);
}
static int vk_fdr_held(const vk_fdr_slot *s) { return atomic_load_explicit((_Atomic int *)&s->holds, memory_order_acquire) > 0; }
static void vk_fdr_drop(vk_fdr *r, vk_fdr_slot *s) {   /* walker: the slot is free again, its chunks back in the pool */
    for (int i = 0; i < s->nck; i++) r->ck[s->ck[i]].owner = -1;
    s->nck = 0; s->used = 0; s->state = 0; s->frame = 0; s->fence = 0;
}
/* walker: a slot for frame f, or NULL (every slot recording, held or still needed) */
static vk_fdr_slot *vk_fdr_take(vk_fdr *r, uint64_t f, vk_fdr_needed_fn needed, void *ctx) {
    vk_fdr_slot *got = NULL;
    for (int k = 0; k < r->nslots; k++) {
        vk_fdr_slot *s = &r->slot[k];
        if (vk_fdr_held(s)) continue;
        if (s->state == 2 && !(needed && needed(ctx, s->frame))) vk_fdr_drop(r, s);
        if (!s->state && !got) got = s;
    }
    if (got) { vk_fdr_drop(r, got); got->state = 1; got->frame = f; }
    return got;
}
/* walker: n bytes (rounded up to 16) in slot s's buffers; 0 when no chunk has room and none can be made */
static int vk_fdr_space(vk_fdr *r, vk_fdr_slot *s, uint32_t n, int *chunk, uint32_t *off) {
    n = (n + 15) & ~15u;
    if (!n || n > r->chunk_bytes) return 0;
    if (!s->nck || s->used + n > r->chunk_bytes) {
        if (s->nck == VK_FDR_SLOT_CHUNKS) return 0;
        int c = -1;
        for (int i = 0; i < r->nmade && c < 0; i++) if (r->ck[i].owner < 0 && r->ck[i].ptr) c = i;
        if (c < 0) {
            int i = 0; while (i < r->nmade && r->ck[i].ptr) i++;   /* a hole vk_fdr_trim left, or the next one */
            if (i >= r->max_chunks) return 0;
            if (!r->alloc(r->ctx, r->chunk_bytes, &r->ck[i].handle, &r->ck[i].ptr) || !r->ck[i].ptr) { r->ck[i].handle = NULL; r->ck[i].ptr = NULL; r->refused++; return 0; }
            if (i == r->nmade) r->nmade++;
            c = i;
            int live = 0; for (int k = 0; k < r->nmade; k++) live += r->ck[k].ptr != NULL;
            if (live > r->peak) r->peak = live;
        }
        r->ck[c].owner = (int)(s - r->slot); s->ck[s->nck++] = (uint8_t)c; s->used = 0;
    }
    *chunk = s->ck[s->nck - 1]; *off = s->used; s->used += n;
    return 1;
}
static uint8_t *vk_fdr_ptr(const vk_fdr *r, int chunk, uint32_t off) { return r->ck[chunk].ptr + off; }
static vk_fdr_slot *vk_fdr_slot_of(vk_fdr *r, uint64_t f) {   /* walker: the recorded slot of frame f */
    for (int k = 0; k < r->nslots; k++) if (r->slot[k].state == 2 && r->slot[k].frame == f) return &r->slot[k];
    return NULL;
}
static void vk_fdr_hold(vk_fdr_slot *s) { atomic_fetch_add_explicit(&s->holds, 1, memory_order_relaxed); }      /* walker, before the job is queued */
static void vk_fdr_release(vk_fdr_slot *s) { atomic_fetch_sub_explicit(&s->holds, 1, memory_order_release); }   /* writer, after it copied the slot out */
static int vk_fdr_any_held(const vk_fdr *r) { for (int k = 0; k < r->nslots; k++) if (vk_fdr_held(&r->slot[k])) return 1; return 0; }
/* walker: free every made chunk no slot owns (all: also drop every slot that is not held first). Returns chunks freed. */
static int vk_fdr_trim(vk_fdr *r, int all) {
    if (all) for (int k = 0; k < r->nslots; k++) if (!vk_fdr_held(&r->slot[k])) vk_fdr_drop(r, &r->slot[k]);
    int n = 0;
    for (int i = 0; i < r->nmade; i++) if (r->ck[i].ptr && r->ck[i].owner < 0) {
        r->release(r->ctx, r->ck[i].handle); r->ck[i].handle = NULL; r->ck[i].ptr = NULL; n++;
    }
    while (r->nmade && !r->ck[r->nmade - 1].ptr) r->nmade--;
    return n;
}
static int vk_fdr_live(const vk_fdr *r) { int n = 0; for (int i = 0; i < r->nmade; i++) n += r->ck[i].ptr != NULL; return n; }
