/* nvn_sparse.c -- the NVN side of sparse virtual memory pools (Mario Kart World, P3 phase 1): see nvn_sparse.h for the
   model, the threads and the locks; docs/design/P3-phase1-plan.md N3 for the plan.

   Mario Kart World only: the whole file is inside #ifdef TOTK_GAME_MKW (build_ohos.py compiles every .c file of gfx/nvn
   for every game; the others get an empty object). Host tests (native-harmonyos/tools/sparse_selftest) build it with
   -DNVN_SPARSE_TESTS: logging goes to stderr without the runtime's hle.h, and the nvn_sparse_test_* hooks exist.

   State.
   - Physical registry: slots in chunks that are never freed (a stale handle always names readable memory), each with
     an atomic state word (generation << 1 | live), the pool's identity, host bytes, size, flags and a counter per 64 KiB
     physical page (4 KiB mappings of it). Freed slots are reused first-in first-out, so a slot's 12-bit generation turns
     over as slowly as possible; a slot whose pool was finalized while still mapped is never reused (its stale entries
     could otherwise come alive again after 4,096 reuses). Writers (add / del) hold the reader-writer lock exclusive and
     write the slot's fields and pool_t.sp_phys only then; whoever reads them, physical bytes or the counters holds it
     shared.
   - Virtual pools: one nvn_sp_vpool each, allocated from chunks that are never freed and recycled through a free list,
     so a racing lock-free reader of pool_t.sp (nvn_sparse_mode) never touches freed memory, and nvn_sparse_describe (a
     signal handler) can walk them without a lock. A struct is filled under its mutex, and every reader that locks it
     checks that it still belongs to its pool (vp_lock): one that read pool_t.sp before the pool's Finalize and locks
     after the struct was recycled sees another pool's identity and treats the pool as gone. Page-table leaves of 512
     entries and the change log are allocated on demand; SCATTER sub-tables live in one growable array per pool.
   - Change log: entry k (0-based) of a pool has sequence number k + 1; pool.nlog is the count, published with a
     release store at the end of each MapVirtual call (the entries themselves are written under the pool mutex, which
     log_read takes too). A page-table entry's seq is the low 32 bits of the number of the entry its request went into. */
#ifdef TOTK_GAME_MKW
#include "nvn_sparse.h"
#include "../tex/nvn_deswizzle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#ifndef HWCAP_CRC32
#define HWCAP_CRC32 (1 << 7)
#endif
#endif

#ifdef NVN_SPARSE_TESTS
#define LOG(...) do { fprintf(stderr, "[totk-gfx] " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define die(...) do { LOG(__VA_ARGS__); abort(); } while (0)
#else
#include "../../host/hle.h"
#endif

#define F_CPU_NO_ACCESS NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS
#define F_PHYSICAL NVN_MEMORY_POOL_FLAGS_PHYSICAL
#define POOL_MAGIC_SP MAGIC('P', 'O', 'O', 'L')
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"   /* 【红】 */
#define LOG_LINES_L2 4000u                             /* TOTK_OHOS_SPARSE_LOG=2: request lines in all (as MM's MKW_VMAP_LOG) */
#define LOG_CALLS_L1 64u                               /* TOTK_OHOS_SPARSE_LOG=1: MapVirtual calls logged per pool */
#define COPY_CHUNK (8ull << 20)                        /* nvn_sparse_copy drops the locks between chunks of this size */

typedef unsigned long long ull;
static uint32_t mip_of(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }
static uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
static int red_ok(_Atomic unsigned *n, unsigned cap) { return atomic_fetch_add_explicit(n, 1, memory_order_relaxed) < cap; }
static long thread_id(void) {
#if defined(__linux__)
    return (long)syscall(SYS_gettid);
#else
    return (long)(uintptr_t)pthread_self();
#endif
}

/* ---------- switches ---------- */
static _Atomic int g_on = -1, g_loglvl = -1;
int nvn_sparse_log_level(void) {
    int v = atomic_load_explicit(&g_loglvl, memory_order_relaxed);
    if (v < 0) { const char *e = getenv("TOTK_OHOS_SPARSE_LOG"); v = e && *e ? atoi(e) : 0; if (v < 0) v = 0; atomic_store(&g_loglvl, v); }
    return v;
}
int nvn_sparse_on(void) {
    int v = atomic_load_explicit(&g_on, memory_order_acquire);
    if (v >= 0) return v;
    const char *e = getenv("TOTK_OHOS_SPARSE");
    v = !(e && *e == '0');
    int expect = -1;
    if (atomic_compare_exchange_strong(&g_on, &expect, v)) {
        const char *r = getenv("TOTK_OHOS_SPARSE_RESERVE");
        if (v) LOG("[sparse] on: eager > %llu GiB, reserve %s, log %d (NVN side: page tables, change logs, physical registry)",
                   (ull)(NVN_SP_EAGER_SIZE >> 30), r && *r ? r : "none", nvn_sparse_log_level());
        else LOG("[sparse] off (TOTK_OHOS_SPARSE=0): every virtual pool keeps the old totk_vpool path");
        return v;
    }
    return expect;
}

/* ---------- statistics ---------- */
static struct {
    _Atomic uint64_t phys, phys_bytes, calls, requests, unmaps, max_requests, req_4k;
    _Atomic int64_t tiles_run, tiles_scatter, tiles_partial;
    _Atomic int64_t phys_pages_mapped, pt_bytes;
    _Atomic uint64_t log_overflows, stale_lookups;
    _Atomic uint64_t phys_retired, forced, touches;
} g_st;
static _Atomic uint64_t g_epoch;
static _Atomic unsigned g_red_check, g_red_phys, g_red_alloc, g_red_refs, g_l2_lines;

/* ---------- physical registry ---------- */
#define PH_CHUNK 1024u
#define PH_MAX_CHUNKS 1024u                    /* 1M slots: the 20 slot bits of a handle (slot 0 is "none") */
typedef struct ph_slot {
    _Atomic uint32_t state;                    /* generation << 1 | live; generation 12 bits */
    const pool_t *pool;                        /* written only while the slot is dead (registry lock exclusive) */
    uint8_t *cpu;
    uint64_t size;
    uint32_t flags, npg;                       /* npg: 64 KiB physical pages */
    _Atomic uint32_t *refs;                    /* 4 KiB mappings per 64 KiB physical page */
    uint32_t next_free;                        /* free FIFO (slot number, 0 = end) */
} ph_slot;
static _Atomic(ph_slot *) g_ph[PH_MAX_CHUNKS];
static uint32_t g_ph_n, g_ph_free_head, g_ph_free_tail;   /* under the exclusive lock */
static pthread_rwlock_t g_ph_lock = PTHREAD_RWLOCK_INITIALIZER;

static ph_slot *ph_at(uint32_t slot) {
    if (!slot || slot > PH_CHUNK * PH_MAX_CHUNKS) return NULL;
    ph_slot *c = atomic_load_explicit(&g_ph[(slot - 1) / PH_CHUNK], memory_order_acquire);
    return c ? &c[(slot - 1) % PH_CHUNK] : NULL;
}
/* The live slot a handle names, NULL when stale. Exact under the registry lock (shared or exclusive). */
static ph_slot *ph_live(uint32_t h) {
    ph_slot *s = ph_at(NVN_SP_HANDLE_SLOT(h));
    if (!s) return NULL;
    uint32_t st = atomic_load_explicit(&s->state, memory_order_acquire);
    return (st & 1) && (st >> 1) == NVN_SP_HANDLE_GEN(h) ? s : NULL;
}
static int ph_readable(const ph_slot *s) { return !(s->flags & F_CPU_NO_ACCESS); }

uint32_t nvn_sparse_phys_add(pool_t *p) {
    __atomic_store_n(&p->sp_phys, 0, __ATOMIC_RELAXED);
    if (!nvn_sparse_on() || !p->mem || !p->size) return 0;
    uint32_t npg = (uint32_t)((p->size + NVN_SP_TILE - 1) >> NVN_SP_TILE_SHIFT);
    _Atomic uint32_t *refs = calloc(npg ? npg : 1, sizeof *refs);
    if (!refs) { if (red_ok(&g_red_alloc, 8)) LOG(RED "[sparse] physical pool %p: no memory for its page counters; never a sparse source", (void *)p); return 0; }
    pthread_rwlock_wrlock(&g_ph_lock);
    uint32_t slot = 0; ph_slot *s = NULL;
    if (g_ph_free_head) {
        slot = g_ph_free_head; s = ph_at(slot);
        g_ph_free_head = s->next_free; if (!g_ph_free_head) g_ph_free_tail = 0;
    } else if (g_ph_n < PH_CHUNK * PH_MAX_CHUNKS) {
        uint32_t c = g_ph_n / PH_CHUNK;
        if (!atomic_load_explicit(&g_ph[c], memory_order_relaxed)) {
            ph_slot *chunk = calloc(PH_CHUNK, sizeof *chunk);
            if (chunk) { atomic_store_explicit(&g_ph[c], chunk, memory_order_release); atomic_fetch_add(&g_st.pt_bytes, (int64_t)(PH_CHUNK * sizeof *chunk)); }
        }
        if (atomic_load_explicit(&g_ph[c], memory_order_relaxed)) { slot = ++g_ph_n; s = ph_at(slot); }
    }
    if (!s) {
        pthread_rwlock_unlock(&g_ph_lock); free(refs);
        if (red_ok(&g_red_alloc, 8)) LOG(RED "[sparse] physical pool %p: the registry is full; never a sparse source", (void *)p);
        return 0;
    }
    s->pool = p; s->cpu = p->mem; s->size = p->size; s->flags = p->flags; s->npg = npg; s->refs = refs; s->next_free = 0;
    uint32_t gen = (atomic_load_explicit(&s->state, memory_order_relaxed) >> 1) & 0xFFFu;
    atomic_store_explicit(&s->state, gen << 1 | 1u, memory_order_release);
    uint32_t h = slot | gen << 20;
    __atomic_store_n(&p->sp_phys, h, __ATOMIC_RELAXED);   /* under the lock: nvn_sparse_map reads it under the shared lock */
    pthread_rwlock_unlock(&g_ph_lock);
    atomic_fetch_add(&g_st.phys, 1); atomic_fetch_add(&g_st.phys_bytes, p->size);
    atomic_fetch_add(&g_st.pt_bytes, (int64_t)npg * 4);
    if (nvn_sparse_log_level() >= 1)
        LOG("[sparse] physical pool %p mem %p size %#llx flags %#x: handle %#x", (void *)p, (void *)p->mem, (ull)p->size, p->flags, h);
    return h;
}

void nvn_sparse_phys_del(pool_t *p) {
    uint32_t h = __atomic_load_n(&p->sp_phys, __ATOMIC_RELAXED);
    if (!h) return;
    pthread_rwlock_wrlock(&g_ph_lock);
    __atomic_store_n(&p->sp_phys, 0, __ATOMIC_RELAXED);   /* under the lock: nvn_sparse_map reads it under the shared lock */
    ph_slot *s = ph_live(h);
    if (!s || s->pool != p) { pthread_rwlock_unlock(&g_ph_lock); return; }
    uint64_t mapped = 0;
    for (uint32_t i = 0; i < s->npg; i++) mapped += atomic_load_explicit(&s->refs[i], memory_order_relaxed) != 0;
    _Atomic uint32_t *refs = s->refs; uint64_t size = s->size; uint32_t npg = s->npg;
    atomic_store_explicit(&s->state, ((NVN_SP_HANDLE_GEN(h) + 1) & 0xFFFu) << 1, memory_order_release);   /* dead, next generation */
    s->refs = NULL; s->pool = NULL; s->cpu = NULL; s->size = 0; s->npg = 0; s->next_free = 0;
    uint32_t slot = NVN_SP_HANDLE_SLOT(h);
    /* A pool still mapped leaves entries naming its handle: its slot is retired for good, so no later pool's handle can
       ever equal it (the 12-bit generation would come round after 4,096 reuses and wake those entries on the new pool's
       bytes). 1M slots: retiring one per misuse never runs out. Otherwise the slot is reused, first in first out. */
    if (!mapped) {
        if (g_ph_free_tail) ph_at(g_ph_free_tail)->next_free = slot; else g_ph_free_head = slot;
        g_ph_free_tail = slot;
    }
    pthread_rwlock_unlock(&g_ph_lock);   /* no reader is in its bytes from here on: the caller may release them */
    free(refs);
    atomic_fetch_sub(&g_st.phys, 1); atomic_fetch_sub(&g_st.phys_bytes, size);
    atomic_fetch_sub(&g_st.phys_pages_mapped, (int64_t)mapped); atomic_fetch_sub(&g_st.pt_bytes, (int64_t)npg * 4);
    if (mapped) atomic_fetch_add(&g_st.phys_retired, 1);
    if (mapped && red_ok(&g_red_phys, 16))
        LOG(RED "[sparse] physical pool %p finalized with %llu pages still mapped (handle %#x: those mappings read as unmapped from now on; its registry slot is retired)", (void *)p, (ull)mapped, h);
    else if (nvn_sparse_log_level() >= 1) LOG("[sparse] physical pool %p finalized (handle %#x)", (void *)p, h);
    if (mtl_sparse_phys_gone) mtl_sparse_phys_gone(h);
}

int nvn_sparse_phys_get(uint32_t h, nvn_sp_phys_info *out) {
    pthread_rwlock_rdlock(&g_ph_lock);   /* add / del write the slot only under the exclusive lock */
    ph_slot *s = ph_live(h);
    if (s) {
        nvn_sp_phys_info i;
        i.handle = h; i.flags = s->flags; i.pool = s->pool; i.cpu = s->cpu; i.size = s->size;
        i.cpu_readable = !(i.flags & F_CPU_NO_ACCESS);
        i.gpu_visible = !(i.flags & NVN_MEMORY_POOL_FLAGS_GPU_NO_ACCESS);
        *out = i;
    }
    pthread_rwlock_unlock(&g_ph_lock);
    return s != NULL;
}

/* Page counters, under the registry lock (shared): `delta` 4 KiB mappings of physical page ppage of handle h. A stale
   handle's counters left with its pool (phys_del counted them out). */
static void ref_add(uint32_t h, uint32_t ppage, int delta) {
    ph_slot *s = ph_live(h);
    if (!s || !delta) return;
    uint32_t p64 = ppage >> 4;
    if (p64 >= s->npg) return;
    if (delta > 0) {
        if (atomic_fetch_add_explicit(&s->refs[p64], (uint32_t)delta, memory_order_relaxed) == 0) atomic_fetch_add(&g_st.phys_pages_mapped, 1);
    } else {
        uint32_t old = atomic_fetch_sub_explicit(&s->refs[p64], (uint32_t)-delta, memory_order_relaxed);
        if (old == (uint32_t)-delta) atomic_fetch_sub(&g_st.phys_pages_mapped, 1);
        else if (old < (uint32_t)-delta) {   /* cannot happen: put it back and say so */
            atomic_fetch_add_explicit(&s->refs[p64], (uint32_t)-delta, memory_order_relaxed);
            if (red_ok(&g_red_refs, 4)) LOG(RED "[sparse] physical page counter underflow (handle %#x page %u)", h, p64);
        }
    }
}
/* Counter changes collected per (handle, 64 KiB page) so a run of one page costs one atomic */
typedef struct { uint32_t h, p64; int d; uint32_t ppage; } ref_acc;
static void acc_flush(ref_acc *a) { if (a->d) ref_add(a->h, a->ppage, a->d); a->d = 0; }
static void acc_page(ref_acc *a, uint32_t h, uint32_t ppage, int d) {
    if (a->d && (a->h != h || a->p64 != ppage >> 4)) acc_flush(a);
    if (!a->d) { a->h = h; a->p64 = ppage >> 4; a->ppage = ppage; }
    a->d += d;
    if (!a->d) a->h = 0;   /* +1 -1 cancelled */
}

/* ---------- virtual pools ---------- */
struct nvn_sp_vpool {
    _Atomic int mode;                          /* nvn_sp_mode */
    pthread_mutex_t mu;                        /* initialised once, never destroyed (the struct is recycled) */
    _Atomic(const pool_t *) pool;              /* identity (describe, census); NULL while free */
    _Atomic uintptr_t base;                    /* the host reservation (pool->mem) and its length, for describe */
    _Atomic uint64_t span;
    uint64_t size;
    uint32_t flags, nleaf;
    nvn_sp_pte **leaf;                         /* nleaf leaves of NVN_SP_LEAF_TILES entries, allocated on first use */
    nvn_sp_scatter *sub;                       /* SCATTER sub-tables: pte.phys = index + 1 */
    uint32_t nsub, csub;
    uint32_t *subfree, nsubfree, csubfree;
    nvn_sp_range *log;                         /* NVN_SP_LOG_N ranges once the pool is SPARSE */
    _Atomic uint64_t nlog;
    uint64_t ncalls;                           /* MapVirtual calls (census) */
    int64_t tiles[3];                          /* stored RUN, SCATTER (16 pages), PARTIAL (1-15 pages) entries */
    struct nvn_sp_vpool *next_free;
};
#define VP_CHUNK 256u
#define VP_MAX_CHUNKS 256u
static _Atomic(nvn_sp_vpool *) g_vp[VP_MAX_CHUNKS];
static _Atomic uint32_t g_vp_n;                /* structs ever made (lock-free walkers read it) */
static nvn_sp_vpool *g_vp_free;
static pthread_mutex_t g_vp_mu = PTHREAD_MUTEX_INITIALIZER;
static nvn_sp_vpool *vp_at(uint32_t i) {
    nvn_sp_vpool *c = atomic_load_explicit(&g_vp[i / VP_CHUNK], memory_order_acquire);
    return c ? &c[i % VP_CHUNK] : NULL;
}
static nvn_sp_vpool *vp_alloc(void) {
    pthread_mutex_lock(&g_vp_mu);
    nvn_sp_vpool *s = g_vp_free;
    if (s) g_vp_free = s->next_free;
    else {
        uint32_t n = atomic_load_explicit(&g_vp_n, memory_order_relaxed), c = n / VP_CHUNK;
        if (c < VP_MAX_CHUNKS) {
            nvn_sp_vpool *chunk = atomic_load_explicit(&g_vp[c], memory_order_relaxed);
            if (!chunk && (chunk = calloc(VP_CHUNK, sizeof *chunk))) {
                for (uint32_t i = 0; i < VP_CHUNK; i++) pthread_mutex_init(&chunk[i].mu, NULL);
                atomic_store_explicit(&g_vp[c], chunk, memory_order_release);
                atomic_fetch_add(&g_st.pt_bytes, (int64_t)(VP_CHUNK * sizeof *chunk));
            }
            if (chunk) { s = &chunk[n % VP_CHUNK]; atomic_store_explicit(&g_vp_n, n + 1, memory_order_release); }
        }
    }
    pthread_mutex_unlock(&g_vp_mu);
    if (s) s->next_free = NULL;
    return s;
}
static void vp_free(nvn_sp_vpool *s) {
    pthread_mutex_lock(&g_vp_mu); s->next_free = g_vp_free; g_vp_free = s; pthread_mutex_unlock(&g_vp_mu);
}
static nvn_sp_vpool *vp_of(const pool_t *p) { return p ? __atomic_load_n(&p->sp, __ATOMIC_ACQUIRE) : NULL; }
/* The state of v with its mutex held, or NULL (nothing held) when v has none, or when the struct read from v->sp was
   recycled for another pool before the lock was taken (nvn_sparse_vpool_del, then nvn_sparse_vpool_add elsewhere). */
static nvn_sp_vpool *vp_lock(const pool_t *v) {
    nvn_sp_vpool *s = vp_of(v);
    if (!s) return NULL;
    pthread_mutex_lock(&s->mu);
    if (atomic_load_explicit(&s->pool, memory_order_relaxed) != v) { pthread_mutex_unlock(&s->mu); return NULL; }
    return s;
}
static const char *mode_name(int m) { return m == NVN_SP_MODE_SPARSE ? "SPARSE" : m == NVN_SP_MODE_ALIAS ? "ALIAS" : m == NVN_SP_MODE_UNDECIDED ? "UNDECIDED" : "NONE"; }

static int log_alloc(nvn_sp_vpool *s) {   /* under s->mu (or before the pool is published) */
    if (s->log) return 1;
    s->log = calloc(NVN_SP_LOG_N, sizeof *s->log);
    if (!s->log) return 0;
    atomic_fetch_add(&g_st.pt_bytes, (int64_t)(NVN_SP_LOG_N * sizeof *s->log));
    return 1;
}

int nvn_sparse_vpool_add(pool_t *v) {
    v->sp = NULL;
    if (!nvn_sparse_on()) return 1;   /* off: no state, mode NONE, the old path */
    uint32_t nleaf = (uint32_t)((v->size + ((uint64_t)NVN_SP_LEAF_TILES << NVN_SP_TILE_SHIFT) - 1) >> (NVN_SP_TILE_SHIFT + 9));
    int eager = v->size > NVN_SP_EAGER_SIZE;
    nvn_sp_pte **leaf = calloc(nleaf ? nleaf : 1, sizeof *leaf);
    nvn_sp_range *lg = eager ? calloc(NVN_SP_LOG_N, sizeof *lg) : NULL;
    nvn_sp_vpool *s = leaf && (lg || !eager) ? vp_alloc() : NULL;
    if (!s) {
        free(leaf); free(lg);
        if (red_ok(&g_red_alloc, 8)) LOG(RED "[sparse] virtual pool %p: no memory for its sparse state; old path", (void *)v);
        return 0;
    }
    /* filled under its mutex: a reader still holding this struct from the pool it served before locks it and finds
       another pool (vp_lock) */
    pthread_mutex_lock(&s->mu);
    s->leaf = leaf; s->log = lg;
    s->size = v->size; s->flags = v->flags; s->nleaf = nleaf;
    s->sub = NULL; s->nsub = s->csub = 0; s->subfree = NULL; s->nsubfree = s->csubfree = 0;
    atomic_store_explicit(&s->nlog, 0, memory_order_relaxed);
    s->ncalls = 0; s->tiles[0] = s->tiles[1] = s->tiles[2] = 0;
    atomic_store_explicit(&s->base, (uintptr_t)v->mem, memory_order_relaxed);
    atomic_store_explicit(&s->span, v->span ? v->span : v->size, memory_order_relaxed);
    atomic_store_explicit(&s->pool, v, memory_order_relaxed);
    atomic_store_explicit(&s->mode, eager ? NVN_SP_MODE_SPARSE : NVN_SP_MODE_UNDECIDED, memory_order_release);   /* after pool: nvn_sparse_mode */
    pthread_mutex_unlock(&s->mu);
    atomic_fetch_add(&g_st.pt_bytes, (int64_t)nleaf * (int64_t)sizeof *s->leaf + (lg ? (int64_t)(NVN_SP_LOG_N * sizeof *lg) : 0));
    __atomic_store_n(&v->sp, s, __ATOMIC_RELEASE);
    if (eager) LOG("[sparse] virtual pool %p size %#llx flags %#x: SPARSE at Initialize (larger than %llu GiB)", (void *)v, (ull)v->size, v->flags, (ull)(NVN_SP_EAGER_SIZE >> 30));
    else if (nvn_sparse_log_level() >= 1) LOG("[sparse] virtual pool %p mem %p size %#llx flags %#x: UNDECIDED until its first MapVirtual", (void *)v, (void *)v->mem, (ull)v->size, v->flags);
    return 1;
}

/* Stored kind of an entry for the statistics: -1 unmapped, 0 RUN, 1 SCATTER (16 pages), 2 PARTIAL */
static int pte_class(const nvn_sp_pte *e) {
    return !e || e->kind == NVN_SP_PTE_UNMAPPED ? -1 : e->kind == NVN_SP_PTE_RUN ? 0 : e->mask == 0xFFFF ? 1 : 2;
}
static void class_move(nvn_sp_vpool *s, int from, int to) {
    static _Atomic int64_t *const g[3] = {&g_st.tiles_run, &g_st.tiles_scatter, &g_st.tiles_partial};
    if (from == to) return;
    if (from >= 0) { s->tiles[from]--; atomic_fetch_sub_explicit(g[from], 1, memory_order_relaxed); }
    if (to >= 0) { s->tiles[to]++; atomic_fetch_add_explicit(g[to], 1, memory_order_relaxed); }
}

void nvn_sparse_vpool_del(pool_t *v) {
    nvn_sp_vpool *s = vp_of(v);
    if (!s) return;
    int m = atomic_load_explicit(&s->mode, memory_order_acquire);
    if ((m == NVN_SP_MODE_SPARSE || m == NVN_SP_MODE_UNDECIDED) && mtl_sparse_vpool_gone) mtl_sparse_vpool_gone(v);
    pthread_mutex_lock(&s->mu);
    pthread_rwlock_rdlock(&g_ph_lock);
    ref_acc a = {0};
    for (uint32_t l = 0; l < s->nleaf; l++) {
        nvn_sp_pte *leaf = s->leaf[l];
        if (!leaf) continue;
        for (uint32_t i = 0; i < NVN_SP_LEAF_TILES; i++) {
            const nvn_sp_pte *e = &leaf[i];
            if (e->kind == NVN_SP_PTE_RUN) for (uint32_t k = 0; k < NVN_SP_TILE_PAGES; k++) acc_page(&a, e->phys, e->ppage + k, -1);
            else if (e->kind == NVN_SP_PTE_SCATTER) {
                const nvn_sp_pg *pg = s->sub[e->phys - 1].pg;
                for (uint32_t k = 0; k < NVN_SP_TILE_PAGES; k++) if (pg[k].phys) acc_page(&a, pg[k].phys, pg[k].ppage, -1);
            }
            class_move(s, pte_class(e), -1);
        }
        free(leaf);
        atomic_fetch_sub(&g_st.pt_bytes, (int64_t)(NVN_SP_LEAF_TILES * sizeof *leaf));
    }
    acc_flush(&a);
    pthread_rwlock_unlock(&g_ph_lock);
    int64_t bytes = (int64_t)s->nleaf * (int64_t)sizeof *s->leaf + (int64_t)s->csub * (int64_t)sizeof *s->sub +
                    (int64_t)s->csubfree * 4 + (s->log ? (int64_t)(NVN_SP_LOG_N * sizeof *s->log) : 0);
    free(s->leaf); free(s->sub); free(s->subfree); free(s->log);
    s->leaf = NULL; s->sub = NULL; s->subfree = NULL; s->log = NULL;
    s->nleaf = s->nsub = s->csub = s->nsubfree = s->csubfree = 0;
    atomic_store_explicit(&s->mode, NVN_SP_MODE_NONE, memory_order_release);
    atomic_store_explicit(&s->pool, NULL, memory_order_relaxed);
    atomic_store_explicit(&s->base, 0, memory_order_relaxed);
    atomic_store_explicit(&s->span, 0, memory_order_relaxed);
    pthread_mutex_unlock(&s->mu);
    atomic_fetch_sub(&g_st.pt_bytes, bytes);
    __atomic_store_n(&v->sp, NULL, __ATOMIC_RELEASE);
    if (nvn_sparse_log_level() >= 1) LOG("[sparse] virtual pool %p finalized (%s)", (void *)v, mode_name(m));
    vp_free(s);
}

nvn_sp_mode nvn_sparse_mode(const pool_t *p) {
    nvn_sp_vpool *s = vp_of(p);
    if (!s) return NVN_SP_MODE_NONE;
    int m = atomic_load_explicit(&s->mode, memory_order_acquire);
    /* the struct may serve another pool by now (recycled): vpool_add stores the pool before the mode */
    return atomic_load_explicit(&s->pool, memory_order_relaxed) == p ? (nvn_sp_mode)m : NVN_SP_MODE_NONE;
}

nvn_sp_mode nvn_sparse_decide(pool_t *v, int n, const totk_mapping_request *r) {
    int m = nvn_sparse_mode(v);
    if (m != NVN_SP_MODE_UNDECIDED) return (nvn_sp_mode)m;
    /* An empty call or one of unmaps only maps nothing: it decides nothing (NX-H:2401 decides only when n > 0), so a
       game's clean-up call before the first real mapping cannot take ALIAS from a pool it then maps whole. */
    int maps = 0;
    for (int i = 0; r && i < n; i++) maps += r[i].physical_pool != NULL;
    if (!maps) {
        if (nvn_sparse_log_level() >= 1) LOG("[sparse] virtual pool %p: a MapVirtual of %d request%s mapping nothing: still UNDECIDED", (void *)v, n, n == 1 ? "" : "s");
        return NVN_SP_MODE_UNDECIDED;
    }
    nvn_sp_vpool *s = vp_lock(v);
    if (!s) return NVN_SP_MODE_NONE;
    m = atomic_load_explicit(&s->mode, memory_order_relaxed);
    int decided = 0;
    if (m == NVN_SP_MODE_UNDECIDED) {
        int whole = n == 1 && r[0].physical_pool && r[0].virtual_offset == 0 && r[0].size == v->size;
        m = whole ? NVN_SP_MODE_ALIAS : NVN_SP_MODE_SPARSE;
        if (m == NVN_SP_MODE_SPARSE && !log_alloc(s)) die("[sparse] virtual pool %p: no memory for its change log", (void *)v);
        atomic_store_explicit(&s->mode, m, memory_order_release);
        decided = 1;
    }
    pthread_mutex_unlock(&s->mu);
    if (decided) {
        const pool_t *p = (const pool_t *)(const void *)r[0].physical_pool;
        LOG("[sparse] virtual pool %p size %#llx flags %#x: %s (first request voff %#llx size %#llx phys %p+%#llx flags %#x; %d request%s)",
            (void *)v, (ull)v->size, v->flags, mode_name(m), (ull)r[0].virtual_offset, (ull)r[0].size, (const void *)p,
            (ull)r[0].physical_offset, p ? p->flags : 0, n, n == 1 ? "" : "s");
    }
    return (nvn_sp_mode)m;
}

nvn_sp_mode nvn_sparse_force(pool_t *v, const char *why) {
    nvn_sp_vpool *s = vp_lock(v);
    if (!s) return NVN_SP_MODE_NONE;
    int m = atomic_load_explicit(&s->mode, memory_order_relaxed), decided = 0;
    if (m == NVN_SP_MODE_UNDECIDED) {
        if (!log_alloc(s)) die("[sparse] virtual pool %p: no memory for its change log", (void *)v);
        m = NVN_SP_MODE_SPARSE;
        atomic_store_explicit(&s->mode, m, memory_order_release);
        decided = 1;
    }
    pthread_mutex_unlock(&s->mu);
    if (decided) {
        atomic_fetch_add(&g_st.forced, 1);
        LOG("[sparse] virtual pool %p size %#llx flags %#x: SPARSE before its first mapping (%s)", (void *)v, (ull)v->size, v->flags, why ? why : "forced");
    }
    return (nvn_sp_mode)m;
}

static void check_red(const pool_t *v, int i, const totk_mapping_request *r, const char *why) {
    if (red_ok(&g_red_check, 64))
        LOG(RED "[sparse] request %d of pool %p: %s (voff %#llx poff %#llx size %#llx phys %p)", i, (const void *)v, why,
            (ull)r->virtual_offset, (ull)r->physical_offset, (ull)r->size, (const void *)r->physical_pool);
}
int nvn_sparse_check(const pool_t *v, int n, const totk_mapping_request *r) {
    nvn_sp_mode m = nvn_sparse_mode(v);
    if (m != NVN_SP_MODE_SPARSE && m != NVN_SP_MODE_UNDECIDED) return 0;
    if (n < 0 || (n && !r)) { if (red_ok(&g_red_check, 64)) LOG(RED "[sparse] pool %p: invalid request count %d", (const void *)v, n); return 0; }
    for (int i = 0; i < n; i++) {
        const totk_mapping_request *q = &r[i];
        if (q->virtual_offset < 0 || q->physical_offset < 0 || !q->size) { check_red(v, i, q, "negative or empty range"); return 0; }
        if (((uint64_t)q->virtual_offset | (uint64_t)q->physical_offset | q->size) & (NVN_SP_PAGE - 1)) { check_red(v, i, q, "not 4 KiB aligned"); return 0; }
        uint64_t end = (uint64_t)q->virtual_offset + q->size;
        if (end < q->size || end > v->size) { check_red(v, i, q, "beyond the virtual pool"); return 0; }
        if (!q->physical_pool) continue;   /* unmap */
        const pool_t *p = (const pool_t *)(const void *)q->physical_pool;
        if (p->magic != POOL_MAGIC_SP || !(p->flags & F_PHYSICAL)) { check_red(v, i, q, "the source is not a physical pool"); return 0; }
        nvn_sp_phys_info pi; uint32_t ph = __atomic_load_n(&p->sp_phys, __ATOMIC_RELAXED);
        if (!ph || !nvn_sparse_phys_get(ph, &pi) || pi.pool != p) { check_red(v, i, q, "the physical pool is not registered or finalized"); return 0; }
        uint64_t pend = (uint64_t)q->physical_offset + q->size;
        if (pend < q->size || pend > p->size || (pend - 1) >> NVN_SP_PAGE_SHIFT > UINT32_MAX) { check_red(v, i, q, "beyond the physical pool"); return 0; }
    }
    return 1;
}

/* ---------- page table ---------- */
static nvn_sp_pte *pte_get(const nvn_sp_vpool *s, uint64_t tile) {
    uint64_t l = tile / NVN_SP_LEAF_TILES;
    if (l >= s->nleaf || !s->leaf[l]) return NULL;
    return &s->leaf[l][tile % NVN_SP_LEAF_TILES];
}
static nvn_sp_pte *pte_make(nvn_sp_vpool *s, uint64_t tile) {
    uint64_t l = tile / NVN_SP_LEAF_TILES;
    if (!s->leaf[l]) {
        if (!(s->leaf[l] = calloc(NVN_SP_LEAF_TILES, sizeof **s->leaf))) die("[sparse] page-table leaf allocation failed (pool %p)", (const void *)atomic_load(&s->pool));
        atomic_fetch_add(&g_st.pt_bytes, (int64_t)(NVN_SP_LEAF_TILES * sizeof **s->leaf));
    }
    return &s->leaf[l][tile % NVN_SP_LEAF_TILES];
}
static void pte_pages(const nvn_sp_vpool *s, const nvn_sp_pte *e, nvn_sp_pg pg[NVN_SP_TILE_PAGES]) {
    if (!e || e->kind == NVN_SP_PTE_UNMAPPED) memset(pg, 0, NVN_SP_TILE_PAGES * sizeof *pg);
    else if (e->kind == NVN_SP_PTE_RUN) for (uint32_t k = 0; k < NVN_SP_TILE_PAGES; k++) pg[k] = (nvn_sp_pg){e->phys, e->ppage + k};
    else memcpy(pg, s->sub[e->phys - 1].pg, NVN_SP_TILE_PAGES * sizeof *pg);
}
static uint32_t sub_alloc(nvn_sp_vpool *s) {   /* -> index + 1 */
    if (s->nsubfree) return s->subfree[--s->nsubfree];
    if (s->nsub == s->csub) {
        uint32_t c = s->csub ? s->csub * 2 : 64;
        nvn_sp_scatter *n = realloc(s->sub, (size_t)c * sizeof *n);
        if (!n) die("[sparse] scatter sub-table allocation failed (%u)", c);
        atomic_fetch_add(&g_st.pt_bytes, (int64_t)(c - s->csub) * (int64_t)sizeof *n);
        s->sub = n; s->csub = c;
    }
    return ++s->nsub;
}
static void sub_free(nvn_sp_vpool *s, uint32_t idx1) {
    if (s->nsubfree == s->csubfree) {
        uint32_t c = s->csubfree ? s->csubfree * 2 : 64;
        uint32_t *n = realloc(s->subfree, (size_t)c * sizeof *n);
        if (!n) die("[sparse] scatter free list allocation failed (%u)", c);
        atomic_fetch_add(&g_st.pt_bytes, (int64_t)(c - s->csubfree) * 4);
        s->subfree = n; s->csubfree = c;
    }
    s->subfree[s->nsubfree++] = idx1;
}
/* Normalises 16 pages into the entry: one contiguous run of one pool -> RUN; none -> UNMAPPED; anything else -> SCATTER */
static void pte_store(nvn_sp_vpool *s, nvn_sp_pte *e, const nvn_sp_pg pg[NVN_SP_TILE_PAGES], uint32_t seq) {
    uint16_t mask = 0;
    for (uint32_t k = 0; k < NVN_SP_TILE_PAGES; k++) if (pg[k].phys) mask |= (uint16_t)(1u << k);
    int run = mask == 0xFFFF;
    for (uint32_t k = 1; run && k < NVN_SP_TILE_PAGES; k++) run = pg[k].phys == pg[0].phys && pg[k].ppage == pg[0].ppage + k;
    int from = pte_class(e);
    if (e->kind == NVN_SP_PTE_SCATTER && (run || !mask)) sub_free(s, e->phys);
    if (!mask) *e = (nvn_sp_pte){0, 0, seq, 0, NVN_SP_PTE_UNMAPPED, 0};
    else if (run) *e = (nvn_sp_pte){pg[0].phys, pg[0].ppage, seq, 0xFFFF, NVN_SP_PTE_RUN, 0};
    else {
        uint32_t idx = e->kind == NVN_SP_PTE_SCATTER ? e->phys : sub_alloc(s);
        memcpy(s->sub[idx - 1].pg, pg, NVN_SP_TILE_PAGES * sizeof *pg);
        *e = (nvn_sp_pte){idx, 0, seq, mask, NVN_SP_PTE_SCATTER, 0};
    }
    class_move(s, from, pte_class(e));
}
/* [lo, hi) of the pool now maps pages of handle h from 4 KiB page ppage0 on (h 0: unmapped). Pool mutex + registry
   lock (shared) held. */
static void apply_range(nvn_sp_vpool *s, uint64_t lo, uint64_t hi, uint32_t h, uint32_t ppage0, uint32_t seq) {
    ref_acc a = {0}, b = {0};   /* pages unmapped, pages mapped */
    for (uint64_t t = lo >> NVN_SP_TILE_SHIFT; t <= (hi - 1) >> NVN_SP_TILE_SHIFT; t++) {
        uint64_t tb = t << NVN_SP_TILE_SHIFT;
        nvn_sp_pte *e = pte_get(s, t);
        if (!h && !e && !s->leaf[t / NVN_SP_LEAF_TILES]) {   /* unmapping a leaf that was never mapped: skip it whole */
            t = (t / NVN_SP_LEAF_TILES + 1) * NVN_SP_LEAF_TILES - 1;
            continue;
        }
        if (!h && (!e || e->kind == NVN_SP_PTE_UNMAPPED)) continue;   /* nothing to unmap */
        if (!e) e = pte_make(s, t);
        uint32_t p0 = tb < lo ? (uint32_t)((lo - tb) >> NVN_SP_PAGE_SHIFT) : 0;
        uint32_t p1 = tb + NVN_SP_TILE > hi ? (uint32_t)((hi - tb) >> NVN_SP_PAGE_SHIFT) : NVN_SP_TILE_PAGES;
        nvn_sp_pg pg[NVN_SP_TILE_PAGES];
        pte_pages(s, e, pg);
        for (uint32_t k = p0; k < p1; k++) {
            if (pg[k].phys) acc_page(&a, pg[k].phys, pg[k].ppage, -1);
            if (h) {
                pg[k] = (nvn_sp_pg){h, ppage0 + (uint32_t)((tb + ((uint64_t)k << NVN_SP_PAGE_SHIFT) - lo) >> NVN_SP_PAGE_SHIFT)};
                acc_page(&b, h, pg[k].ppage, +1);
            } else pg[k] = (nvn_sp_pg){0, 0};
        }
        pte_store(s, e, pg, seq);
    }
    acc_flush(&a);
    acc_flush(&b);
}

static void log_call(const pool_t *v, nvn_sp_vpool *s, int n, const totk_mapping_request *r) {
    int lvl = nvn_sparse_log_level();
    if (lvl >= 1 && s->ncalls < LOG_CALLS_L1) {
        uint64_t un = 0, odd = 0;
        for (int i = 0; i < n; i++) { un += !r[i].physical_pool; odd += (((uint64_t)r[i].virtual_offset | (uint64_t)r[i].physical_offset | r[i].size) & (NVN_SP_TILE - 1)) != 0; }
        LOG("[sparse] MapVirtual #%llu on pool %p (thread %ld): %d requests, %llu unmaps, %llu not 64 KiB aligned",
            (ull)s->ncalls + 1, (const void *)v, thread_id(), n, (ull)un, (ull)odd);
        for (int i = 0; i < n && (lvl >= 2 || i < 8); i++)
            if (lvl < 2 || red_ok(&g_l2_lines, LOG_LINES_L2))
                LOG("[sparse]   req %d: voff %#llx size %#llx -> %p+%#llx (%s)", i, (ull)r[i].virtual_offset, (ull)r[i].size,
                    (const void *)r[i].physical_pool, (ull)r[i].physical_offset,
                    (((uint64_t)r[i].virtual_offset | (uint64_t)r[i].physical_offset | r[i].size) & (NVN_SP_TILE - 1)) ? "4K" : "64K");
    } else if (lvl >= 2) {
        for (int i = 0; i < n; i++) if (red_ok(&g_l2_lines, LOG_LINES_L2))
            LOG("[sparse] pool %p call %llu req %d/%d: voff %#llx size %#llx -> %p+%#llx", (const void *)v, (ull)s->ncalls + 1, i, n,
                (ull)r[i].virtual_offset, (ull)r[i].size, (const void *)r[i].physical_pool, (ull)r[i].physical_offset);
    }
}

int nvn_sparse_map(pool_t *v, int n, const totk_mapping_request *r) {
    if (n < 0 || (n && !r)) return 0;
    nvn_sp_vpool *s = vp_lock(v);
    if (!s) return 0;
    if (atomic_load_explicit(&s->mode, memory_order_relaxed) != NVN_SP_MODE_SPARSE || !s->log) { pthread_mutex_unlock(&s->mu); return 0; }
    if (nvn_sparse_log_level() >= 1) log_call(v, s, n, r);
    uint32_t hs_small[64], *hs = n <= 64 ? hs_small : malloc((size_t)n * sizeof *hs);
    if (!hs) die("[sparse] MapVirtual of %d requests: no memory", n);
    pthread_rwlock_rdlock(&g_ph_lock);
    /* The physical pools again, under the registry lock this time (nvn_sparse_check looked without it): one finalized
       since, or made again smaller, fails the whole call with nothing changed. Applied as an unmap it would silently
       change what the game asked for. */
    for (int i = 0; i < n; i++) {
        const pool_t *p = (const pool_t *)(const void *)r[i].physical_pool;
        hs[i] = 0;
        if (!p) continue;
        uint32_t h = __atomic_load_n(&p->sp_phys, __ATOMIC_RELAXED);
        ph_slot *ps = h ? ph_live(h) : NULL;
        if (!ps || ps->pool != p || (uint64_t)r[i].physical_offset + r[i].size > ps->size) {
            pthread_rwlock_unlock(&g_ph_lock); pthread_mutex_unlock(&s->mu);
            if (hs != hs_small) free(hs);
            check_red(v, i, &r[i], "the physical pool was finalized between the check and the mapping: the call fails, nothing changed");
            return 0;
        }
        hs[i] = h;
    }
    uint64_t seq = atomic_load_explicit(&s->nlog, memory_order_relaxed), seq0 = seq, last_hi = 0;
    uint64_t un = 0, odd = 0;
    for (int i = 0; i < n; i++) {
        const totk_mapping_request *q = &r[i];
        uint64_t lo = (uint64_t)q->virtual_offset, hi = lo + q->size;
        if (seq > seq0 && lo == last_hi) s->log[(seq - 1) % NVN_SP_LOG_N].hi = hi;   /* adjacent to the previous request of this call */
        else { s->log[seq % NVN_SP_LOG_N] = (nvn_sp_range){lo, hi}; seq++; }
        last_hi = hi;
        apply_range(s, lo, hi, hs[i], (uint32_t)((uint64_t)q->physical_offset >> NVN_SP_PAGE_SHIFT), (uint32_t)seq);
        un += !q->physical_pool;
        odd += (((uint64_t)q->virtual_offset | (uint64_t)q->physical_offset | q->size) & (NVN_SP_TILE - 1)) != 0;
    }
    pthread_rwlock_unlock(&g_ph_lock);
    if (hs != hs_small) free(hs);
    atomic_store_explicit(&s->nlog, seq, memory_order_release);
    s->ncalls++;
    pthread_mutex_unlock(&s->mu);
    atomic_fetch_add(&g_epoch, 1);
    atomic_fetch_add(&g_st.calls, 1); atomic_fetch_add(&g_st.requests, (uint64_t)n);
    atomic_fetch_add(&g_st.unmaps, un); atomic_fetch_add(&g_st.req_4k, odd);
    uint64_t mx = atomic_load(&g_st.max_requests);
    while ((uint64_t)n > mx && !atomic_compare_exchange_weak(&g_st.max_requests, &mx, (uint64_t)n)) {}
    return 1;
}

int nvn_sparse_touch(pool_t *v, uint64_t voff, uint64_t n) {
    if (!n) return 0;
    nvn_sp_vpool *s = vp_lock(v);
    if (!s) return 0;
    if (atomic_load_explicit(&s->mode, memory_order_relaxed) != NVN_SP_MODE_SPARSE || !s->log || voff >= s->size) { pthread_mutex_unlock(&s->mu); return 0; }
    uint64_t lo = voff & ~(uint64_t)(NVN_SP_PAGE - 1), hi = voff + n < voff || voff + n > s->size ? s->size : voff + n;
    hi = (hi + NVN_SP_PAGE - 1) & ~(uint64_t)(NVN_SP_PAGE - 1);
    if (hi > s->size) hi = s->size;
    uint64_t seq = atomic_load_explicit(&s->nlog, memory_order_relaxed);
    s->log[seq % NVN_SP_LOG_N] = (nvn_sp_range){lo, hi}; seq++;
    for (uint64_t t = lo >> NVN_SP_TILE_SHIFT; t <= (hi - 1) >> NVN_SP_TILE_SHIFT; t++) {   /* the mapping stays; its sequence moves on */
        nvn_sp_pte *e = pte_get(s, t);
        if (e && e->kind != NVN_SP_PTE_UNMAPPED) e->seq = (uint32_t)seq;
    }
    atomic_store_explicit(&s->nlog, seq, memory_order_release);
    pthread_mutex_unlock(&s->mu);
    atomic_fetch_add(&g_epoch, 1); atomic_fetch_add(&g_st.touches, 1);
    return 1;
}

/* ---------- change log ---------- */
uint64_t nvn_sparse_log_seq(const pool_t *v) {
    nvn_sp_vpool *s = vp_of(v);
    if (!s || atomic_load_explicit(&s->mode, memory_order_acquire) != NVN_SP_MODE_SPARSE) return 0;
    uint64_t n = atomic_load_explicit(&s->nlog, memory_order_acquire);
    return atomic_load_explicit(&s->pool, memory_order_relaxed) == v ? n : 0;   /* not a recycled struct's */
}
int nvn_sparse_log_read(const pool_t *v, uint64_t *seq, nvn_sp_range *out, int max) {
    nvn_sp_vpool *s = vp_lock(v);
    if (!s) { *seq = 0; return 0; }
    if (atomic_load_explicit(&s->mode, memory_order_relaxed) != NVN_SP_MODE_SPARSE || !s->log) { pthread_mutex_unlock(&s->mu); *seq = 0; return 0; }
    uint64_t end = atomic_load_explicit(&s->nlog, memory_order_relaxed), from = *seq;
    int got;
    if (from > end || end - from > NVN_SP_LOG_N || end - from > (uint64_t)(max > 0 ? max : 0)) got = -1;   /* overtaken (or a cursor of a recycled pool) */
    else {
        got = (int)(end - from);
        for (int i = 0; i < got; i++) out[i] = s->log[(from + (uint64_t)i) % NVN_SP_LOG_N];
    }
    *seq = end;
    pthread_mutex_unlock(&s->mu);
    if (got < 0) atomic_fetch_add(&g_st.log_overflows, 1);
    return got;
}
uint64_t nvn_sparse_epoch(void) { return atomic_load_explicit(&g_epoch, memory_order_acquire); }

/* ---------- tile queries ---------- */
uint32_t nvn_sparse_tiles(const pool_t *v, uint64_t voff, uint32_t n, nvn_sp_tile *out) {
    if (!n || (voff & (NVN_SP_TILE - 1))) return 0;
    nvn_sp_vpool *s = vp_lock(v);
    if (!s) return 0;
    if (atomic_load_explicit(&s->mode, memory_order_relaxed) != NVN_SP_MODE_SPARSE || voff > s->size ||
        (uint64_t)n > (s->size - voff) >> NVN_SP_TILE_SHIFT) { pthread_mutex_unlock(&s->mu); return 0; }
    pthread_rwlock_rdlock(&g_ph_lock);
    uint32_t ch = 0; ph_slot *cs = NULL; uint64_t stale = 0;   /* last handle looked up */
#define LIVE(h) ((h) == ch ? cs : (ch = (h), cs = ph_live(h)))
    for (uint32_t i = 0; i < n; i++) {
        const nvn_sp_pte *e = pte_get(s, (voff >> NVN_SP_TILE_SHIFT) + i);
        nvn_sp_tile o = {NVN_SP_TILE_UNMAPPED, 1, 0, e ? e->seq : 0, 0, NULL};
        if (e && e->kind == NVN_SP_PTE_RUN) {
            ph_slot *p = LIVE(e->phys);
            if (p) { o.state = NVN_SP_TILE_WHOLE; o.mask = 0xFFFF; o.readable = (uint8_t)ph_readable(p); o.key = NVN_SP_KEY(e->phys, e->ppage); o.cpu = p->cpu + ((uint64_t)e->ppage << NVN_SP_PAGE_SHIFT); }
            else stale++;
        } else if (e && e->kind == NVN_SP_PTE_SCATTER) {
            const nvn_sp_pg *pg = s->sub[e->phys - 1].pg;
            for (uint32_t k = 0; k < NVN_SP_TILE_PAGES; k++) {
                if (!pg[k].phys) continue;
                ph_slot *p = LIVE(pg[k].phys);
                if (!p) { stale++; continue; }
                o.mask |= (uint16_t)(1u << k);
                if (!ph_readable(p)) o.readable = 0;
            }
            o.state = !o.mask ? NVN_SP_TILE_UNMAPPED : o.mask == 0xFFFF ? NVN_SP_TILE_SCATTER : NVN_SP_TILE_PARTIAL;
        }
        out[i] = o;
    }
#undef LIVE
    pthread_rwlock_unlock(&g_ph_lock);
    pthread_mutex_unlock(&s->mu);
    if (stale) atomic_fetch_add(&g_st.stale_lookups, stale);
    return n;
}

/* ---------- bytes ---------- */
uint64_t nvn_sparse_copy(const pool_t *v, void *dst, uint64_t voff, uint64_t n, unsigned flags) {
    return nvn_sparse_copy_pages(v, dst, voff, n, flags, NULL);
}
uint64_t nvn_sparse_copy_pages(const pool_t *v, void *dst, uint64_t voff, uint64_t n, unsigned flags, uint8_t *zero) {
    uint8_t *d = dst;
    uint64_t pos = voff, end = voff + n, zeros = 0, stale = 0, page0 = voff & ~(uint64_t)(NVN_SP_PAGE - 1);
#define ZERO_FROM(a, b) do { if (zero) for (uint64_t zp = ((a) - page0) >> NVN_SP_PAGE_SHIFT; zp <= ((b) - 1 - page0) >> NVN_SP_PAGE_SHIFT; zp++) zero[zp] = 1; } while (0)
    if (!vp_of(v) || end < voff) { memset(dst, 0, n); if (n && end >= voff) ZERO_FROM(voff, end); return n; }
    while (pos < end) {
        uint64_t cend = (pos & ~(COPY_CHUNK - 1)) + COPY_CHUNK;
        if (cend > end || cend < pos) cend = end;
        nvn_sp_vpool *s = vp_lock(v);
        if (!s || atomic_load_explicit(&s->mode, memory_order_relaxed) != NVN_SP_MODE_SPARSE) {
            if (s) pthread_mutex_unlock(&s->mu);
            memset(d, 0, end - pos); zeros += end - pos; ZERO_FROM(pos, end); break;
        }
        pthread_rwlock_rdlock(&g_ph_lock);
        while (pos < cend) {
            uint64_t in = pos & (NVN_SP_PAGE - 1), len = NVN_SP_PAGE - in;
            if (len > cend - pos) len = cend - pos;
            const uint8_t *src = NULL;
            const nvn_sp_pte *e = pos < s->size ? pte_get(s, pos >> NVN_SP_TILE_SHIFT) : NULL;
            if (e && e->kind != NVN_SP_PTE_UNMAPPED) {
                uint32_t k = (uint32_t)(pos >> NVN_SP_PAGE_SHIFT) & (NVN_SP_TILE_PAGES - 1), h, pp;
                if (e->kind == NVN_SP_PTE_RUN) { h = e->phys; pp = e->ppage + k; }
                else { h = s->sub[e->phys - 1].pg[k].phys; pp = s->sub[e->phys - 1].pg[k].ppage; }
                ph_slot *p = h ? ph_live(h) : NULL;
                if (p && (ph_readable(p) || (flags & NVN_SP_READ_UNREADABLE))) src = p->cpu + ((uint64_t)pp << NVN_SP_PAGE_SHIFT) + in;
                else if (h && !p) stale++;
            }
            if (src) memcpy(d, src, (size_t)len); else { memset(d, 0, (size_t)len); zeros += len; ZERO_FROM(pos, pos + len); }
            d += len; pos += len;
        }
        pthread_rwlock_unlock(&g_ph_lock);
        pthread_mutex_unlock(&s->mu);
    }
#undef ZERO_FROM
    if (stale) atomic_fetch_add(&g_st.stale_lookups, stale);
    return zeros;
}

int nvn_sparse_phys_read(uint64_t key, void *dst, uint32_t n) {
    if (n > NVN_SP_TILE) return -1;
    uint32_t h = NVN_SP_KEY_HANDLE(key), pp = NVN_SP_KEY_PPAGE(key);
    pthread_rwlock_rdlock(&g_ph_lock);
    ph_slot *p = ph_live(h);
    int ok = p && ph_readable(p) && ((uint64_t)pp << NVN_SP_PAGE_SHIFT) + n <= p->size;
    if (ok) memcpy(dst, p->cpu + ((uint64_t)pp << NVN_SP_PAGE_SHIFT), n);
    pthread_rwlock_unlock(&g_ph_lock);
    return ok ? 0 : -1;
}

/* ---------- content hash: CRC32C (Castagnoli, reflected, no pre/post inversion) in four lanes ---------- */
static uint32_t g_crc_tab[8][256];
static pthread_once_t g_crc_once = PTHREAD_ONCE_INIT;
static void crc_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        g_crc_tab[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; i++)
        for (int t = 1; t < 8; t++) g_crc_tab[t][i] = (g_crc_tab[t - 1][i] >> 8) ^ g_crc_tab[0][g_crc_tab[t - 1][i] & 0xFF];
}
static uint32_t crc_u64_sw(uint32_t c, uint64_t v) {   /* the 8 bytes of v in little-endian order, as crc32cx */
    v ^= c;
    return g_crc_tab[7][v & 0xFF] ^ g_crc_tab[6][(v >> 8) & 0xFF] ^ g_crc_tab[5][(v >> 16) & 0xFF] ^ g_crc_tab[4][(v >> 24) & 0xFF] ^
           g_crc_tab[3][(v >> 32) & 0xFF] ^ g_crc_tab[2][(v >> 40) & 0xFF] ^ g_crc_tab[1][(v >> 48) & 0xFF] ^ g_crc_tab[0][v >> 56];
}
static uint32_t crc_u8_sw(uint32_t c, uint8_t b) { return g_crc_tab[0][(c ^ b) & 0xFF] ^ (c >> 8); }
static uint64_t load_le64(const uint8_t *p) {
    uint64_t w; memcpy(&w, p, 8);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    w = __builtin_bswap64(w);
#endif
    return w;
}
static const uint32_t k_lane0[4] = {0xFFFFFFFFu, 0x12345678u, 0x9ABCDEF0u, 0x0F1E2D3Cu};   /* the probe's seeds (hash_crc4) */
static void hash_sw(const void *p, size_t n, uint32_t c[4]) {
    pthread_once(&g_crc_once, crc_init);
    const uint8_t *b = p;
    memcpy(c, k_lane0, sizeof k_lane0);
    for (size_t i = 0; i < n / 32; i++, b += 32) {
        c[0] = crc_u64_sw(c[0], load_le64(b)); c[1] = crc_u64_sw(c[1], load_le64(b + 8));
        c[2] = crc_u64_sw(c[2], load_le64(b + 16)); c[3] = crc_u64_sw(c[3], load_le64(b + 24));
    }
    for (size_t j = 0; j < (n & 31); j++) c[0] = crc_u8_sw(c[0], b[j]);
}
#if defined(__aarch64__)
#if defined(__clang__)
#define SP_TARGET_CRC __attribute__((target("crc")))
#else
#define SP_TARGET_CRC __attribute__((target("+crc")))
#endif
SP_TARGET_CRC static void hash_hw(const void *p, size_t n, uint32_t c[4]) {
    const uint8_t *b = p;
    uint32_t c0 = k_lane0[0], c1 = k_lane0[1], c2 = k_lane0[2], c3 = k_lane0[3];
    for (size_t i = 0; i < n / 32; i++, b += 32) {
        uint64_t w[4]; memcpy(w, b, 32);
#if defined(__clang__)
        c0 = __builtin_arm_crc32cd(c0, w[0]); c1 = __builtin_arm_crc32cd(c1, w[1]);
        c2 = __builtin_arm_crc32cd(c2, w[2]); c3 = __builtin_arm_crc32cd(c3, w[3]);
#else
        c0 = __builtin_aarch64_crc32cx(c0, w[0]); c1 = __builtin_aarch64_crc32cx(c1, w[1]);
        c2 = __builtin_aarch64_crc32cx(c2, w[2]); c3 = __builtin_aarch64_crc32cx(c3, w[3]);
#endif
    }
#if defined(__clang__)
    for (size_t j = 0; j < (n & 31); j++) c0 = __builtin_arm_crc32cb(c0, b[j]);
#else
    for (size_t j = 0; j < (n & 31); j++) c0 = __builtin_aarch64_crc32cb(c0, b[j]);
#endif
    c[0] = c0; c[1] = c1; c[2] = c2; c[3] = c3;
}
static int hw_crc(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
#if defined(__linux__)
    if (v < 0) { v = (getauxval(AT_HWCAP) & HWCAP_CRC32) != 0; atomic_store(&on, v); }
#else
    if (v < 0) { v = 1; atomic_store(&on, v); }
#endif
    return v;
}
#elif defined(__x86_64__)
/* SSE4.2's crc32 is CRC32C too: the host tests compare it with the table version */
__attribute__((target("sse4.2"))) static void hash_hw(const void *p, size_t n, uint32_t c[4]) {
    const uint8_t *b = p;
    uint64_t c0 = k_lane0[0], c1 = k_lane0[1], c2 = k_lane0[2], c3 = k_lane0[3];
    for (size_t i = 0; i < n / 32; i++, b += 32) {
        uint64_t w[4]; memcpy(w, b, 32);
        c0 = __builtin_ia32_crc32di(c0, w[0]); c1 = __builtin_ia32_crc32di(c1, w[1]);
        c2 = __builtin_ia32_crc32di(c2, w[2]); c3 = __builtin_ia32_crc32di(c3, w[3]);
    }
    uint32_t t0 = (uint32_t)c0;
    for (size_t j = 0; j < (n & 31); j++) t0 = __builtin_ia32_crc32qi(t0, b[j]);
    c[0] = t0; c[1] = (uint32_t)c1; c[2] = (uint32_t)c2; c[3] = (uint32_t)c3;
}
static int hw_crc(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) { __builtin_cpu_init(); v = __builtin_cpu_supports("sse4.2") != 0; atomic_store(&on, v); }
    return v;
}
#else
static void hash_hw(const void *p, size_t n, uint32_t c[4]) { hash_sw(p, n, c); }
static int hw_crc(void) { return 0; }
#endif
void nvn_sparse_hash(const void *p, size_t n, uint64_t out[2]) {
    uint32_t c[4];
    if (hw_crc()) hash_hw(p, n, c); else hash_sw(p, n, c);
    out[0] = (uint64_t)c[0] << 32 | c[1];
    out[1] = (uint64_t)c[2] << 32 | c[3];
}

/* ---------- geometry ---------- */
static int std_tile_h(uint32_t bpb) { return bpb == 1 ? 5 : bpb == 2 || bpb == 4 ? 4 : bpb == 8 || bpb == 16 ? 3 : -1; }   /* nvn_tex.c sparse_tile_h */
int nvn_sparse_geom(const nvn_texdesc *d, nvn_sp_geom *g) {
    memset(g, 0, sizeof *g);
    if (!(d->flags & 0x20) || (d->flags & 0x50) || (d->target != NVN_TEXTURE_TARGET_2D && d->target != NVN_TEXTURE_TARGET_2D_ARRAY) || d->samples > 1) return -1;
    int bw, bh, bpb = nvn_fmt_bpb(d->format, &bw, &bh);
    unsigned levels = d->levels ? d->levels : 1;
    if (bpb <= 0 || levels > NVN_SP_MAX_LEVELS || !d->width || !d->height) return -1;
    g->d = *d;
    nvn_tex_layout(d, &g->L);
    if (!g->L.size || !g->L.layer_size || g->L.layer_size & (NVN_SP_TILE - 1)) return -1;
    uint32_t tw, th, td;
    int tiled = nvn_tex_sparse_tiles(d, &tw, &th, &td);
    if (tiled < 0 || !tw || !th || th % (uint32_t)bh) return -1;
    uint32_t hrows = th / (uint32_t)bh;   /* 8 << sh block rows */
    unsigned sh = 0;
    while ((8u << sh) < hrows && sh < 8) sh++;
    if ((8u << sh) != hrows) return -1;
    g->layers = g->L.layers; g->levels = levels; g->tiled = (uint32_t)tiled;
    g->tw = tw; g->th = th; g->bw = (uint32_t)bw; g->bh = (uint32_t)bh; g->bpb = (uint32_t)bpb; g->sh = sh;
    uint32_t tb = (128u >> sh) * 64;   /* bytes of a tile row */
    uint32_t first = 0;
    for (uint32_t l = 0; l < g->tiled; l++) {
        uint32_t lwb = ceil_div(mip_of(d->width, l), (uint32_t)bw) * (uint32_t)bpb, lhb = ceil_div(mip_of(d->height, l), (uint32_t)bh);
        g->tx[l] = ceil_div(lwb, tb); g->ty[l] = ceil_div(lhb, 8u << sh);
        g->first[l] = first; first += g->tx[l] * g->ty[l];
        if (mip_of(d->width, l) % tw || mip_of(d->height, l) % th) g->edge = 1;
    }
    g->per_layer = first;
    for (uint32_t l = g->tiled; l < NVN_SP_MAX_LEVELS; l++) g->first[l] = first;
    for (uint32_t l = 0; l <= levels; l++) g->loff[l] = nvn_tex_level_offset(d, l);
    for (uint32_t l = 0; l <= g->tiled; l++)   /* the tiled levels are whole tiles: the layout and the tile counts agree */
        if (g->loff[l] != (uint64_t)(l < g->tiled ? g->first[l] : first) * NVN_SP_TILE) return -1;
    g->tail_off = g->loff[g->tiled];
    g->tail_bytes = g->L.layer_size > g->tail_off ? g->L.layer_size - g->tail_off : 0;
    int sth = std_tile_h((uint32_t)bpb);
    g->standard = sth >= 0 && (int)sh == sth;
    return 0;
}

int nvn_sparse_locate(const nvn_sp_geom *g, uint64_t toff, nvn_sp_loc *loc) {
    memset(loc, 0, sizeof *loc);
    if (!g->L.layer_size || toff >= g->L.size || (toff & (NVN_SP_TILE - 1))) return -1;
    loc->layer = (uint32_t)(toff / g->L.layer_size);
    uint64_t r = toff % g->L.layer_size;
    if (r >= g->tail_off) { loc->tail = 1; loc->level = g->tiled; return 0; }
    uint32_t k = (uint32_t)(r >> NVN_SP_TILE_SHIFT), l = 0;
    while (l + 1 < g->tiled && k >= g->first[l + 1]) l++;
    uint32_t i = k - g->first[l];
    loc->level = l; loc->tx = i % g->tx[l]; loc->ty = i / g->tx[l];
    return 0;
}
uint64_t nvn_sparse_tile_offset(const nvn_sp_geom *g, uint32_t layer, uint32_t level, uint32_t tx, uint32_t ty) {
    uint64_t base = (uint64_t)layer * g->L.layer_size;
    if (level >= g->tiled) return base + g->tail_off;
    return base + g->loff[level] + ((uint64_t)ty * g->tx[level] + tx) * NVN_SP_TILE;
}

/* The standard tile of a descriptor's block size, as P1 answered (MacNativeGames games/mkw hle_nvn.c:541-562): 2D 1 B
   256x256 .. 16 B 64x64 blocks, 3D 1 B 64x32x32 .. 16 B 16x16x16, times the block size of compressed formats; the levels
   at least one tile wide, high (and deep) are tiled. */
static void p1_tile_layout(const nvn_texdesc *d, int32_t out[8]);
typedef struct { int target, format, flags, pkg; uint32_t w, h, z, levels; } tl_key;
static tl_key g_tl_seen[64];
static unsigned g_tl_nseen;
static pthread_mutex_t g_tl_mu = PTHREAD_MUTEX_INITIALIZER;
static void tile_layout_census(const nvn_texdesc *d, const int32_t out[8], const char *how) {
    tl_key k; memset(&k, 0, sizeof k);
    k.target = d->target; k.format = d->format; k.flags = d->flags; k.pkg = d->pkg_block_h; k.w = d->width; k.h = d->height; k.z = d->depth; k.levels = d->levels;
    pthread_mutex_lock(&g_tl_mu);
    unsigned i = 0;
    while (i < g_tl_nseen && memcmp(&g_tl_seen[i], &k, sizeof k)) i++;
    int fresh = i == g_tl_nseen && g_tl_nseen < sizeof g_tl_seen / sizeof *g_tl_seen;
    if (fresh) g_tl_seen[g_tl_nseen++] = k;
    pthread_mutex_unlock(&g_tl_mu);
    if (fresh)
        LOG("[sparse] tile layout of a %s %ux%ux%u fmt %#x levels %u flags %#x pkg %d: {%d, %d, %d, %d} (%s)",
            d->target == NVN_TEXTURE_TARGET_3D ? "3D" : d->target == NVN_TEXTURE_TARGET_2D_ARRAY ? "2D array" : d->target == NVN_TEXTURE_TARGET_2D ? "2D" : "target",
            d->width, d->height, d->depth, d->format, d->levels, d->flags, d->pkg_block_h, out[0], out[1], out[2], out[3], how);
}
void nvn_sparse_tile_layout(const nvn_texdesc *d, int32_t out[8]) {
    memset(out, 0, 8 * sizeof *out);
    const char *how = "not sparse: the standard tile of its block size";
    if ((d->flags & 0x20) && !(d->flags & 0x50) && d->target != NVN_TEXTURE_TARGET_BUFFER) {   /* sparse: the storage layout's own tiles */
        uint32_t tw, th, td;
        int n = nvn_tex_sparse_tiles(d, &tw, &th, &td);
        int32_t std[8]; p1_tile_layout(d, std);
        if (!tw || !th || !td) {   /* never 0: a game divides by it (6.2.1; nxnative: UE4 took a whole texture for its mip tail) */
            memcpy(out, std, sizeof std); how = "sparse, but its format has no storage layout here: the standard tile";
        } else if (d->target == NVN_TEXTURE_TARGET_3D && !d->pkg_block_h && ((int32_t)tw != std[1] || (int32_t)th != std[2] || (int32_t)td != std[3])) {
            /* a 3D texture smaller than the standard 3D tile keeps the automatic block shape and is all mip tail: the standard
               tile with no tiled level, which is what a game expects of hardware (nxnative's sparse 3D rule, issue #783) */
            memcpy(out, std, sizeof std); how = "sparse 3D smaller than one tile: the standard tile, all mip tail";
        } else {
            out[0] = n; out[1] = (int32_t)tw; out[2] = (int32_t)th; out[3] = (int32_t)td;
            how = "sparse: the storage layout's tiles";
        }
    } else p1_tile_layout(d, out);
    tile_layout_census(d, out, how);
}
static void p1_tile_layout(const nvn_texdesc *d, int32_t out[8]) {
    memset(out, 0, 8 * sizeof *out);
    int bw = 1, bh = 1, bpb = nvn_fmt_bpb(d->format, &bw, &bh), k = 0;
    while (k < 4 && bpb > (1 << k)) k++;
    static const int w2[5] = {256, 256, 128, 128, 64}, h2[5] = {256, 128, 128, 64, 64};
    static const int w3[5] = {64, 32, 32, 32, 16}, h3[5] = {32, 32, 32, 16, 16}, z3[5] = {32, 32, 16, 16, 16};
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    out[1] = (is3d ? w3[k] : w2[k]) * bw; out[2] = (is3d ? h3[k] : h2[k]) * bh; out[3] = is3d ? z3[k] : 1;
    for (unsigned l = 0; l < (d->levels ? d->levels : 1); l++) {
        uint32_t w = d->width >> l, h = d->height >> l, z = is3d ? d->depth >> l : 1;
        if ((int)(w ? w : 1) < out[1] || (int)(h ? h : 1) < out[2] || (int)(z ? z : 1) < out[3]) break;
        out[0]++;
    }
}

/* ---------- deswizzle ---------- */
static uint16_t g_gob16[32];   /* offset in a GOB of its 16-byte piece (x / 16, y): this build's GOB order (nvn_bl_offset) */
static pthread_once_t g_gob_once = PTHREAD_ONCE_INIT;
static void gob_init(void) {
    for (uint32_t y = 0; y < 8; y++) for (uint32_t q = 0; q < 4; q++) g_gob16[y * 4 + q] = (uint16_t)nvn_bl_offset(q * 16, y, 0, 64, 8, 0, 0);
}
/* The part of tile (tx, ty) of level `level` inside the level: bytes across, block rows down */
static int tile_extent(const nvn_sp_geom *g, uint32_t level, uint32_t tx, uint32_t ty, uint32_t *wb, uint32_t *rows) {
    if (level >= g->tiled || tx >= g->tx[level] || ty >= g->ty[level]) return -1;
    uint32_t tb = (128u >> g->sh) * 64, tr = 8u << g->sh;
    uint32_t lwb = ceil_div(mip_of(g->d.width, level), g->bw) * g->bpb, lhb = ceil_div(mip_of(g->d.height, level), g->bh);
    uint32_t x0 = tx * tb, y0 = ty * tr;
    *wb = lwb - x0 < tb ? lwb - x0 : tb;
    *rows = lhb - y0 < tr ? lhb - y0 : tr;
    return 0;
}
static void tile_move(const nvn_sp_geom *g, uint8_t *tile, uint8_t *lin, size_t pitch, uint32_t wb, uint32_t rows, int to_linear) {
    pthread_once(&g_gob_once, gob_init);
    uint32_t block = 512u << g->sh;   /* a GOB column of the tile */
    for (uint32_t y = 0; y < rows; y++) {
        uint8_t *row = lin + (size_t)y * pitch;
        uint32_t gy = (y / 8) * 512u;
        const uint16_t *piece = &g_gob16[(y % 8) * 4];
        for (uint32_t x = 0; x < wb; x += 16) {
            uint32_t n = wb - x < 16 ? wb - x : 16;
            uint8_t *p = tile + (x / 64) * block + gy + piece[(x % 64) / 16];
            if (to_linear) memcpy(row + x, p, n); else memcpy(p, row + x, n);
        }
    }
}
int nvn_sparse_deswizzle_tile(const nvn_sp_geom *g, uint32_t level, uint32_t tx, uint32_t ty, const void *tile,
                              void *dst, size_t pitch, uint32_t *wb, uint32_t *rows) {
    uint32_t w, r;
    if (tile_extent(g, level, tx, ty, &w, &r) || pitch < w) return -1;
    tile_move(g, (uint8_t *)tile, dst, pitch, w, r, 1);
    if (wb) *wb = w;
    if (rows) *rows = r;
    return 0;
}
int nvn_sparse_swizzle_tile(const nvn_sp_geom *g, uint32_t level, uint32_t tx, uint32_t ty, const void *src, size_t pitch,
                            void *tile) {
    uint32_t w, r;
    if (tile_extent(g, level, tx, ty, &w, &r) || pitch < w) return -1;
    tile_move(g, tile, (uint8_t *)src, pitch, w, r, 0);
    return 0;
}
int nvn_sparse_deswizzle_tail(const nvn_sp_geom *g, uint32_t level, const void *tail, void *dst, size_t pitch) {
    if (level < g->tiled || level >= g->levels) return -1;
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(&g->d, level, 0, &row_bytes, &rows, &slices, &base, &th, &td, &bpb) || pitch < row_bytes || base < g->tail_off) return -1;
    uint32_t gx = nvn_tex_level_gobs(&g->d, level), need = (row_bytes + 63) / 64;
    if (gx < need) gx = need;
    uint64_t off0 = base - g->tail_off, bytes = (uint64_t)gx * ((rows + (8u << th) - 1) / (8u << th)) * (512ull << th);
    if (off0 + bytes > g->tail_bytes) return -1;
    const uint8_t *src = (const uint8_t *)tail + off0;
    for (uint32_t y = 0; y < rows; y++) {
        uint8_t *row = (uint8_t *)dst + (size_t)y * pitch;
        for (uint32_t x = 0; x < row_bytes; x += 16) {
            uint32_t n = row_bytes - x < 16 ? row_bytes - x : 16;
            memcpy(row + x, src + nvn_bl_offset(x, y, 0, gx * 64, rows, th, 0), n);
        }
    }
    return 0;
}

/* ---------- statistics, census, diagnostics ---------- */
void nvn_sparse_stats(nvn_sp_stats *o) {
    memset(o, 0, sizeof *o);
    uint32_t n = atomic_load_explicit(&g_vp_n, memory_order_acquire);
    for (uint32_t i = 0; i < n; i++) {
        nvn_sp_vpool *s = vp_at(i);
        if (!s || !atomic_load_explicit(&s->pool, memory_order_relaxed)) continue;
        int m = atomic_load_explicit(&s->mode, memory_order_relaxed);
        if (m >= 0 && m < 4) o->vpools[m]++;
        if (m == NVN_SP_MODE_SPARSE) o->vbytes_sparse += s->size;
    }
    o->phys = atomic_load(&g_st.phys); o->phys_bytes = atomic_load(&g_st.phys_bytes);
    o->phys_retired = atomic_load(&g_st.phys_retired); o->forced = atomic_load(&g_st.forced); o->touches = atomic_load(&g_st.touches);
    o->calls = atomic_load(&g_st.calls); o->requests = atomic_load(&g_st.requests); o->unmaps = atomic_load(&g_st.unmaps);
    o->max_requests = atomic_load(&g_st.max_requests); o->req_4k = atomic_load(&g_st.req_4k);
    int64_t t;
    t = atomic_load(&g_st.tiles_run); o->tiles_run = t > 0 ? (uint64_t)t : 0;
    t = atomic_load(&g_st.tiles_scatter); o->tiles_scatter = t > 0 ? (uint64_t)t : 0;
    t = atomic_load(&g_st.tiles_partial); o->tiles_partial = t > 0 ? (uint64_t)t : 0;
    t = atomic_load(&g_st.phys_pages_mapped); o->phys_pages_mapped = t > 0 ? (uint64_t)t : 0;
    o->log_overflows = atomic_load(&g_st.log_overflows); o->stale_lookups = atomic_load(&g_st.stale_lookups);
    t = atomic_load(&g_st.pt_bytes); o->pt_bytes = t > 0 ? (uint64_t)t : 0;
}

typedef struct { int format, flags, pkg; uint32_t w, h, z, levels; char route[16]; } census_key;
static census_key g_census[512];
static unsigned g_ncensus;
static pthread_mutex_t g_census_mu = PTHREAD_MUTEX_INITIALIZER;
void nvn_sparse_census_texture(const tex_t *t, const char *route, const char *why) {
    if (!t) return;
    census_key k;
    memset(&k, 0, sizeof k);
    k.format = t->d.format; k.flags = t->d.flags; k.pkg = t->d.pkg_block_h;
    k.w = t->d.width; k.h = t->d.height; k.z = t->d.depth; k.levels = t->d.levels;
    snprintf(k.route, sizeof k.route, "%s", route ? route : "?");
    pthread_mutex_lock(&g_census_mu);
    unsigned i = 0;
    for (; i < g_ncensus; i++) if (!memcmp(&g_census[i], &k, sizeof k)) break;
    int fresh = i == g_ncensus;
    if (fresh && g_ncensus < sizeof g_census / sizeof *g_census) g_census[g_ncensus++] = k;
    pthread_mutex_unlock(&g_census_mu);
    if (!fresh) return;
    LOG("[sparse-tex] ser %llu %ux%ux%u fmt %#x levels %u flags %#x pkg %d pool %p+%#llx size %#llx: route %s (%s)",
        (ull)t->serial, t->d.width, t->d.height, t->d.depth, t->d.format, t->d.levels, t->d.flags, t->d.pkg_block_h,
        (const void *)t->pool, (ull)t->off, (ull)t->L.size, k.route, why ? why : "");
}

int nvn_sparse_describe(uintptr_t addr, char *buf, size_t n) {
    uint32_t cnt = atomic_load_explicit(&g_vp_n, memory_order_acquire);
    for (uint32_t i = 0; i < cnt; i++) {
        nvn_sp_vpool *s = vp_at(i);
        if (!s) continue;
        uintptr_t b = atomic_load_explicit(&s->base, memory_order_relaxed);
        uint64_t len = atomic_load_explicit(&s->span, memory_order_relaxed);
        if (!b || addr < b || addr - b >= len) continue;
        const pool_t *p = atomic_load_explicit(&s->pool, memory_order_relaxed);
        if (buf && n) snprintf(buf, n, "virtual pool %p +%#llx (%s)", (const void *)p, (ull)(addr - b), mode_name(atomic_load_explicit(&s->mode, memory_order_relaxed)));
        return 1;
    }
    return 0;
}

#ifdef NVN_SPARSE_TESTS
int nvn_sparse_test_pte(const pool_t *v, uint64_t voff, nvn_sp_pte *pte, nvn_sp_scatter *sub) {
    memset(pte, 0, sizeof *pte);
    if (sub) memset(sub, 0, sizeof *sub);
    nvn_sp_vpool *s = vp_lock(v);
    if (!s) return 0;
    const nvn_sp_pte *e = voff < s->size ? pte_get(s, voff >> NVN_SP_TILE_SHIFT) : NULL;
    int r = 0;
    if (e) { *pte = *e; r = e->kind != NVN_SP_PTE_UNMAPPED; if (sub && e->kind == NVN_SP_PTE_SCATTER) *sub = s->sub[e->phys - 1]; }
    pthread_mutex_unlock(&s->mu);
    return r;
}
uint32_t nvn_sparse_test_phys_refs(uint32_t handle, uint32_t page64) {
    pthread_rwlock_rdlock(&g_ph_lock);
    ph_slot *p = ph_live(handle);
    uint32_t r = p && page64 < p->npg ? atomic_load(&p->refs[page64]) : 0;
    pthread_rwlock_unlock(&g_ph_lock);
    return r;
}
/* both hash implementations: 1 when this host has the instruction one (hw filled), 0 otherwise */
int nvn_sparse_test_hash_both(const void *p, size_t n, uint64_t sw[2], uint64_t hw[2]) {
    uint32_t c[4];
    hash_sw(p, n, c); sw[0] = (uint64_t)c[0] << 32 | c[1]; sw[1] = (uint64_t)c[2] << 32 | c[3];
    if (!hw_crc()) { hw[0] = hw[1] = 0; return 0; }
    hash_hw(p, n, c); hw[0] = (uint64_t)c[0] << 32 | c[1]; hw[1] = (uint64_t)c[2] << 32 | c[3];
    return 1;
}
#endif
#endif /* TOTK_GAME_MKW */
