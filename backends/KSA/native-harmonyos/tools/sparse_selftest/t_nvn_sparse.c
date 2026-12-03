/* T2 (P3-phase1-plan.md 9; P3 6.11 items 2 and 7): nvn_sparse.c's physical registry, virtual pool modes, page table,
   change log, byte reads and hash, on fake pools in host memory. A model of the page table at 4 KiB (pool, page) is
   kept next to the real one and every query is checked against it after random mapping calls.
   argv[1] == "off": run with TOTK_OHOS_SPARSE=0 (run.py does): nothing gets sparse state. */
#include "nvn_sparse.h"
#include "selftest.h"
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

#define POOL_MAGIC MAGIC('P', 'O', 'O', 'L')
#define KB 1024ull
#define MB (1024ull * 1024ull)
#define GB (1024ull * MB)

/* backend hooks (weak in the header): the test records the calls */
static int g_phys_gone_n, g_vpool_gone_n; static uint32_t g_phys_gone_last;
void mtl_sparse_phys_gone(uint32_t handle) { g_phys_gone_n++; g_phys_gone_last = handle; }
void mtl_sparse_vpool_gone(const pool_t *v) { (void)v; g_vpool_gone_n++; }
int nvn_sparse_test_hash_both(const void *p, size_t n, uint64_t sw[2], uint64_t hw[2]);

static pool_t *mk_pool(uint32_t flags, uint64_t size, int with_mem, uint8_t fill) {
    pool_t *p = calloc(1, sizeof *p);
    p->magic = POOL_MAGIC; p->flags = flags; p->size = size;
    if (with_mem) { p->mem = aligned_alloc(65536, size); if (fill == 0xA5) fill_rnd(p->mem, size); else memset(p->mem, fill, size); }
    else p->mem = (uint8_t *)(uintptr_t)(0x7000000000ull + rnd_below(1024) * 0x100000000ull);   /* a virtual pool's reservation is never touched */
    return p;
}
static totk_mapping_request rq(const pool_t *p, uint64_t poff, uint64_t voff, uint64_t size) {
    totk_mapping_request r; memset(&r, 0, sizeof r);
    r.physical_pool = (const NVNmemoryPool *)(const void *)p; r.physical_offset = (int64_t)poff; r.virtual_offset = (int64_t)voff; r.size = size;
    return r;
}
static int do_map(pool_t *v, int n, const totk_mapping_request *r) { return nvn_sparse_check(v, n, r) && nvn_sparse_map(v, n, r); }

/* ---- the model ---- */
#define NPH 3
static pool_t *g_ph[NPH];                 /* 0, 1 readable; 2 CPU_NO_ACCESS */
static pool_t *g_v;                       /* the SPARSE virtual pool under test */
#define VSIZE (64 * MB)
#define VPAGES (VSIZE / 4096)
typedef struct { int pool; uint32_t ppage; } mpage;   /* pool -1: unmapped */
static mpage g_model[VPAGES];
static int pidx(const void *p) { for (int i = 0; i < NPH; i++) if (g_ph[i] == p) return i; return -1; }
static void model_apply(int n, const totk_mapping_request *r) {
    for (int i = 0; i < n; i++)
        for (uint64_t o = 0; o < r[i].size; o += 4096) {
            mpage *m = &g_model[(r[i].virtual_offset + o) >> 12];
            if (r[i].physical_pool) { m->pool = pidx(r[i].physical_pool); m->ppage = (uint32_t)((r[i].physical_offset + o) >> 12); }
            else { m->pool = -1; m->ppage = 0; }
        }
}
static totk_mapping_request rand_req(void) {
    int k = (int)rnd_below(5);
    uint64_t pages = rnd_below(4) == 0 ? 16 * (rnd_below(8) + 1) : rnd_below(40) + 1;
    uint64_t voff = rnd_below(4) ? (uint64_t)rnd_below(VPAGES - (uint32_t)pages) << 12 : ((uint64_t)rnd_below((uint32_t)(VSIZE >> 16) - 8) << 16);
    if (k >= NPH + 1) return rq(NULL, 0, voff, pages << 12);   /* unmap */
    const pool_t *p = g_ph[k % NPH];
    uint64_t pp = p->size >> 12, poff = rnd_below(2) ? (uint64_t)rnd_below((uint32_t)(pp - pages)) << 12 : ((uint64_t)rnd_below((uint32_t)((p->size - (pages << 12)) >> 16)) << 16);
    return rq(p, poff, voff, pages << 12);
}
static void verify_model(const char *when) {
    /* bytes */
    static uint8_t buf[VSIZE];
    uint64_t zeros = nvn_sparse_copy(g_v, buf, 0, VSIZE, 0), want_zeros = 0;
    for (uint64_t pg = 0; pg < VPAGES; pg++) {
        const mpage *m = &g_model[pg]; const uint8_t *want = NULL;
        if (m->pool >= 0 && !(g_ph[m->pool]->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) want = g_ph[m->pool]->mem + ((uint64_t)m->ppage << 12);
        if (!want) { want_zeros += 4096; static const uint8_t z[4096]; CHECK(!memcmp(buf + (pg << 12), z, 4096), "%s: page %#llx should read 0", when, (unsigned long long)pg); }
        else CHECK(!memcmp(buf + (pg << 12), want, 4096), "%s: page %#llx content (pool %d page %u)", when, (unsigned long long)pg, m->pool, m->ppage);
    }
    CHECK(zeros == want_zeros, "%s: copy says %llu zero bytes, model %llu", when, (unsigned long long)zeros, (unsigned long long)want_zeros);
    /* tiles */
    static nvn_sp_tile t[VSIZE >> 16];
    CHECK(nvn_sparse_tiles(g_v, 0, VSIZE >> 16, t) == VSIZE >> 16, "%s: tiles", when);
    uint64_t n_run = 0, n_sc = 0, n_pa = 0;
    for (uint32_t i = 0; i < VSIZE >> 16; i++) {
        uint16_t mask = 0; int readable = 1, run = 1; const mpage *m = &g_model[i * 16];
        for (int k = 0; k < 16; k++) {
            if (m[k].pool < 0) { run = 0; continue; }
            mask |= (uint16_t)(1 << k);
            if (g_ph[m[k].pool]->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) readable = 0;
            if (m[k].pool != m[0].pool || m[k].ppage != m[0].ppage + (uint32_t)k) run = 0;
        }
        int st = !mask ? NVN_SP_TILE_UNMAPPED : run ? NVN_SP_TILE_WHOLE : mask == 0xFFFF ? NVN_SP_TILE_SCATTER : NVN_SP_TILE_PARTIAL;
        CHECK(t[i].state == st && t[i].mask == mask && t[i].readable == readable, "%s: tile %u state %d mask %#x readable %d, model %d %#x %d", when, i, t[i].state, t[i].mask, t[i].readable, st, mask, readable);
        if (st == NVN_SP_TILE_WHOLE) {
            const pool_t *p = g_ph[m[0].pool];
            CHECK(t[i].key == NVN_SP_KEY(p->sp_phys, m[0].ppage) && t[i].cpu == p->mem + ((uint64_t)m[0].ppage << 12), "%s: tile %u key %#llx cpu %p", when, i, (unsigned long long)t[i].key, (const void *)t[i].cpu);
        } else CHECK(!t[i].key && !t[i].cpu, "%s: tile %u has a key but is not WHOLE", when, i);
        nvn_sp_pte e; nvn_sparse_test_pte(g_v, (uint64_t)i << 16, &e, NULL);
        CHECK((e.kind == NVN_SP_PTE_RUN) == (st == NVN_SP_TILE_WHOLE) && (e.kind == NVN_SP_PTE_UNMAPPED) == (st == NVN_SP_TILE_UNMAPPED), "%s: tile %u stored kind %d for state %d (normalisation)", when, i, e.kind, st);
        n_run += st == NVN_SP_TILE_WHOLE; n_sc += st == NVN_SP_TILE_SCATTER; n_pa += st == NVN_SP_TILE_PARTIAL;
    }
    nvn_sp_stats s; nvn_sparse_stats(&s);
    CHECK(s.tiles_run == n_run && s.tiles_scatter == n_sc && s.tiles_partial == n_pa, "%s: stats tiles %llu/%llu/%llu, model %llu/%llu/%llu", when,
          (unsigned long long)s.tiles_run, (unsigned long long)s.tiles_scatter, (unsigned long long)s.tiles_partial, (unsigned long long)n_run, (unsigned long long)n_sc, (unsigned long long)n_pa);
    /* physical page counters */
    uint64_t distinct = 0;
    for (int pi = 0; pi < NPH; pi++) {
        uint32_t n64 = (uint32_t)(g_ph[pi]->size >> 16);
        uint32_t *cnt = calloc(n64, 4);
        for (uint64_t pg = 0; pg < VPAGES; pg++) if (g_model[pg].pool == pi) cnt[g_model[pg].ppage >> 4]++;
        for (uint32_t k = 0; k < n64; k++) {
            CHECK(nvn_sparse_test_phys_refs(g_ph[pi]->sp_phys, k) == cnt[k], "%s: pool %d page %u: %u mappings, model %u", when, pi, k, nvn_sparse_test_phys_refs(g_ph[pi]->sp_phys, k), cnt[k]);
            distinct += cnt[k] != 0;
        }
        free(cnt);
    }
    CHECK(s.phys_pages_mapped == distinct, "%s: %llu physical pages mapped, model %llu", when, (unsigned long long)s.phys_pages_mapped, (unsigned long long)distinct);
}

/* ---- concurrency ---- */
static _Atomic int g_stop; static pool_t *g_cv, *g_cp;
static void *mapper(void *arg) {
    (void)arg; unsigned long n = 0;
    while (!atomic_load(&g_stop)) {
        uint64_t t = rnd_below(256), pt = rnd_below((uint32_t)(g_cp->size >> 16));
        totk_mapping_request r = (rnd() & 3) ? rq(g_cp, pt << 16, t << 16, 65536) : rq(NULL, 0, t << 16, 65536);
        do_map(g_cv, 1, &r); n++;
    }
    return (void *)(uintptr_t)n;
}

int main(int argc, char **argv) {
    char what[200];
    if (argc > 1 && !strcmp(argv[1], "off")) {
        item_begin();
        pool_t *v = mk_pool(0x2a1, 64 * MB, 0, 0), *p = mk_pool(0x18c, MB, 1, 0);
        CHECK(!nvn_sparse_on(), "TOTK_OHOS_SPARSE=0 not seen");
        CHECK(nvn_sparse_vpool_add(v) == 1 && !v->sp && nvn_sparse_mode(v) == NVN_SP_MODE_NONE, "virtual pool got state with sparse off");
        CHECK(nvn_sparse_phys_add(p) == 0 && !p->sp_phys, "physical pool registered with sparse off");
        totk_mapping_request r = rq(p, 0, 0, 65536);
        CHECK(nvn_sparse_decide(v, 1, &r) == NVN_SP_MODE_NONE, "decide on a pool without state");
        item_end("T2.0", "TOTK_OHOS_SPARSE=0: no virtual pool gets sparse state, no physical pool is registered (the old path)");
        return finish();
    }

    /* 1. modes */
    item_begin();
    {   pool_t *p = mk_pool(0x18c, 64 * MB, 1, 0);
        CHECK(nvn_sparse_on(), "sparse not on by default");
        CHECK(nvn_sparse_phys_add(p) && p->sp_phys, "physical pool not registered");
        pool_t *a = mk_pool(0x2a1, 64 * MB, 0, 0), *b = mk_pool(0x2a1, 64 * MB, 0, 0), *c = mk_pool(0x2a1, 64 * MB, 0, 0),
               *d = mk_pool(0x2a1, 64 * MB, 0, 0), *e = mk_pool(0x2a1, 64 * MB, 0, 0), *big = mk_pool(0x2a1, 10 * GB, 0, 0), *plain = mk_pool(0x0, MB, 1, 0),
               *f = mk_pool(0x2a1, 64 * MB, 0, 0), *u = mk_pool(0x2a1, 64 * MB, 0, 0);
        for (pool_t **q = (pool_t *[]){a, b, c, d, e, big, f, u, NULL}; *q; q++) CHECK(nvn_sparse_vpool_add(*q) && (*q)->sp, "vpool_add");
        CHECK(nvn_sparse_mode(a) == NVN_SP_MODE_UNDECIDED && nvn_sparse_mode(big) == NVN_SP_MODE_SPARSE && nvn_sparse_mode(plain) == NVN_SP_MODE_NONE, "initial modes %d %d %d", nvn_sparse_mode(a), nvn_sparse_mode(big), nvn_sparse_mode(plain));
        totk_mapping_request whole = rq(p, 0, 0, 64 * MB), two[2] = {rq(p, 0, 0, 32 * MB), rq(p, 32 * MB, 32 * MB, 32 * MB)}, part = rq(p, 0, 0, 32 * MB), un = rq(NULL, 0, 0, 64 * MB);
        totk_mapping_request bad_un = rq(NULL, 0, 0x800, 4096);
        CHECK(nvn_sparse_decide(a, 1, &whole) == NVN_SP_MODE_ALIAS, "one request mapping the whole pool from 0 -> ALIAS");
        CHECK(nvn_sparse_decide(a, 1, &part) == NVN_SP_MODE_ALIAS, "decided once");
        CHECK(nvn_sparse_decide(b, 2, two) == NVN_SP_MODE_SPARSE, "two requests -> SPARSE");
        CHECK(nvn_sparse_decide(c, 1, &part) == NVN_SP_MODE_SPARSE, "part of the pool -> SPARSE");
        /* review of the NVN side: an empty or unmap-only call maps nothing and decides nothing (nxnative decides when n > 0) */
        CHECK(nvn_sparse_decide(d, 0, NULL) == NVN_SP_MODE_UNDECIDED && nvn_sparse_check(d, 0, NULL), "empty call -> still UNDECIDED (and valid)");
        CHECK(nvn_sparse_decide(d, 1, &whole) == NVN_SP_MODE_ALIAS, "an empty call, then the whole pool -> ALIAS (probe C answered SPARSE)");
        CHECK(nvn_sparse_decide(e, 1, &un) == NVN_SP_MODE_UNDECIDED && nvn_sparse_check(e, 1, &un), "whole-pool unmap -> still UNDECIDED (and valid)");
        CHECK(!nvn_sparse_check(e, 1, &bad_un), "an unaligned unmap of an UNDECIDED pool is refused");
        CHECK(nvn_sparse_decide(e, 1, &part) == NVN_SP_MODE_SPARSE, "an unmap, then part of the pool -> SPARSE");
        CHECK(nvn_sparse_log_seq(u) == 0 && nvn_sparse_tiles(u, 0, 1, &(nvn_sp_tile){0}) == 0, "an UNDECIDED pool has no log or tiles");
        CHECK(nvn_sparse_check(a, 1, &part) == 0, "check refuses an ALIAS pool");
        CHECK(nvn_sparse_log_seq(a) == 0 && nvn_sparse_tiles(a, 0, 1, &(nvn_sp_tile){0}) == 0, "an ALIAS pool has no log or tiles");
        /* a sparse texture in an UNDECIDED pool makes it SPARSE (nvn_sparse_force); decided pools stay as they are */
        nvn_sp_stats s0; nvn_sparse_stats(&s0);
        CHECK(nvn_sparse_force(f, "test") == NVN_SP_MODE_SPARSE && nvn_sparse_mode(f) == NVN_SP_MODE_SPARSE, "force: UNDECIDED -> SPARSE");
        CHECK(nvn_sparse_force(a, "test") == NVN_SP_MODE_ALIAS && nvn_sparse_force(f, "test") == NVN_SP_MODE_SPARSE && nvn_sparse_force(plain, "test") == NVN_SP_MODE_NONE, "force leaves decided pools");
        CHECK(nvn_sparse_decide(f, 1, &whole) == NVN_SP_MODE_SPARSE && nvn_sparse_check(f, 1, &whole) && nvn_sparse_map(f, 1, &whole), "a forced pool maps the whole pool as SPARSE");
        nvn_sp_stats s; nvn_sparse_stats(&s);
        CHECK(s.forced == s0.forced + 1, "forced pools counted: %llu after %llu", (unsigned long long)s.forced, (unsigned long long)s0.forced);
        CHECK(s.vpools[NVN_SP_MODE_ALIAS] >= 2 && s.vpools[NVN_SP_MODE_SPARSE] >= 5 && s.vpools[NVN_SP_MODE_UNDECIDED] >= 1, "stats pools %llu alias %llu sparse %llu undecided",
              (unsigned long long)s.vpools[NVN_SP_MODE_ALIAS], (unsigned long long)s.vpools[NVN_SP_MODE_SPARSE], (unsigned long long)s.vpools[NVN_SP_MODE_UNDECIDED]);
        char buf[96]; CHECK(nvn_sparse_describe((uintptr_t)big->mem + 0x1234, buf, sizeof buf) && strstr(buf, "SPARSE"), "describe: %s", buf);
        CHECK(!nvn_sparse_describe((uintptr_t)plain->mem, buf, sizeof buf), "describe of a plain pool");
        int gone = g_vpool_gone_n;
        for (pool_t **q = (pool_t *[]){a, b, c, d, e, big, f, u, NULL}; *q; q++) { nvn_sparse_vpool_del(*q); CHECK(!(*q)->sp && nvn_sparse_mode(*q) == NVN_SP_MODE_NONE, "vpool_del"); }
        CHECK(g_vpool_gone_n - gone == 6, "mtl_sparse_vpool_gone for the SPARSE / UNDECIDED pools only (b c e big f u): %d", g_vpool_gone_n - gone);
        nvn_sparse_phys_del(p);
    }
    item_end("T2.1", "modes: one whole-pool request from 0 -> ALIAS; anything else that maps -> SPARSE; empty and unmap-only calls decide nothing; force; > 9 GiB SPARSE at Initialize; describe; vpool_gone hook");

    /* the pools of the model */
    g_ph[0] = mk_pool(0x18c, 16 * MB, 1, 0xA5); g_ph[1] = mk_pool(0x104, 8 * MB, 1, 0xA5); g_ph[2] = mk_pool(0x189, 8 * MB, 1, 0xCC);
    for (int i = 0; i < NPH; i++) nvn_sparse_phys_add(g_ph[i]);
    g_v = mk_pool(0x2a1, VSIZE, 0, 0); nvn_sparse_vpool_add(g_v);
    for (uint64_t i = 0; i < VPAGES; i++) g_model[i].pool = -1;
    { totk_mapping_request r = rq(g_ph[0], 0, 0, 4096); CHECK(nvn_sparse_decide(g_v, 1, &r) == NVN_SP_MODE_SPARSE, "model pool not SPARSE"); }

    /* 2. normalisation, fixed cases */
    item_begin();
    {   nvn_sp_pte e; nvn_sp_scatter sub;
        totk_mapping_request r[4];
        r[0] = rq(g_ph[0], 0x100000, 0x10000, 0x10000);   /* one whole tile -> RUN */
        CHECK(do_map(g_v, 1, r), "map"); model_apply(1, r);
        CHECK(nvn_sparse_test_pte(g_v, 0x10000, &e, NULL) && e.kind == NVN_SP_PTE_RUN && e.ppage == 0x100 && e.mask == 0xFFFF && e.phys == g_ph[0]->sp_phys, "RUN entry kind %d ppage %#x", e.kind, e.ppage);
        r[0] = rq(g_ph[1], 0x5000, 0x14000, 0x2000);   /* overwrite pages 4-5 with another pool -> SCATTER */
        CHECK(do_map(g_v, 1, r), "map"); model_apply(1, r);
        CHECK(nvn_sparse_test_pte(g_v, 0x10000, &e, &sub) && e.kind == NVN_SP_PTE_SCATTER && e.mask == 0xFFFF && sub.pg[4].phys == g_ph[1]->sp_phys && sub.pg[5].ppage == 6, "SCATTER kind %d", e.kind);
        r[0] = rq(g_ph[0], 0x104000, 0x14000, 0x2000);   /* put them back -> RUN again, sub-table recycled */
        CHECK(do_map(g_v, 1, r), "map"); model_apply(1, r);
        CHECK(nvn_sparse_test_pte(g_v, 0x10000, &e, NULL) && e.kind == NVN_SP_PTE_RUN && e.ppage == 0x100, "back to RUN kind %d ppage %#x", e.kind, e.ppage);
        r[0] = rq(NULL, 0, 0x18000, 0x3000);   /* partial unmap -> PARTIAL */
        CHECK(do_map(g_v, 1, r), "map"); model_apply(1, r);
        CHECK(nvn_sparse_test_pte(g_v, 0x10000, &e, NULL) && e.kind == NVN_SP_PTE_SCATTER && e.mask == (uint16_t)~0x0700, "PARTIAL mask %#x", e.mask);
        r[0] = rq(NULL, 0, 0x10000, 0x10000);   /* unmap the rest -> UNMAPPED */
        CHECK(do_map(g_v, 1, r), "map"); model_apply(1, r);
        CHECK(!nvn_sparse_test_pte(g_v, 0x10000, &e, NULL) && e.kind == NVN_SP_PTE_UNMAPPED && e.seq, "UNMAPPED kind %d seq %u", e.kind, e.seq);
        r[0] = rq(g_ph[0], 0x3000, 0x2F000, 0x22000);   /* across three tiles, physical not 64K aligned: RUN in the middle */
        CHECK(do_map(g_v, 1, r), "map"); model_apply(1, r);
        CHECK(nvn_sparse_test_pte(g_v, 0x30000, &e, NULL) && e.kind == NVN_SP_PTE_RUN && e.ppage == 0x4, "unaligned RUN ppage %#x", e.ppage);
        CHECK(nvn_sparse_test_pte(g_v, 0x20000, &e, NULL) && e.kind == NVN_SP_PTE_SCATTER && e.mask == 0x8000, "head tile mask %#x", e.mask);
        CHECK(nvn_sparse_test_pte(g_v, 0x40000, &e, NULL) && e.kind == NVN_SP_PTE_RUN && e.ppage == 0x14, "second whole tile ppage %#x", e.ppage);
        CHECK(nvn_sparse_test_pte(g_v, 0x50000, &e, NULL) && e.kind == NVN_SP_PTE_SCATTER && e.mask == 0x0001, "tail tile mask %#x", e.mask);
        r[0] = rq(g_ph[0], 0x200000, 0x60000, 0x10000); r[1] = rq(g_ph[0], 0x200000, 0x80000, 0x10000);   /* one page at two places */
        CHECK(do_map(g_v, 2, r), "map"); model_apply(2, r);
        nvn_sp_tile t2[3]; nvn_sparse_tiles(g_v, 0x60000, 3, t2);
        CHECK(t2[0].state == NVN_SP_TILE_WHOLE && t2[2].state == NVN_SP_TILE_WHOLE && t2[0].key == t2[2].key && t2[1].state == NVN_SP_TILE_UNMAPPED, "one page two places: keys %#llx %#llx", (unsigned long long)t2[0].key, (unsigned long long)t2[2].key);
        CHECK(nvn_sparse_test_phys_refs(g_ph[0]->sp_phys, 0x20) == 32, "that page has %u mappings, want 32", nvn_sparse_test_phys_refs(g_ph[0]->sp_phys, 0x20));
        uint8_t k1[65536]; CHECK(nvn_sparse_phys_read(t2[0].key, k1, 65536) == 0 && !memcmp(k1, g_ph[0]->mem + 0x200000, 65536), "phys_read by key");
        r[0] = rq(g_ph[2], 0, 0xA0000, 0x10000); CHECK(do_map(g_v, 1, r), "map"); model_apply(1, r);
        nvn_sparse_tiles(g_v, 0xA0000, 1, t2);
        CHECK(t2[0].state == NVN_SP_TILE_WHOLE && !t2[0].readable && nvn_sparse_phys_read(t2[0].key, k1, 4096) == -1, "CPU_NO_ACCESS: WHOLE, not readable, phys_read refuses");
        verify_model("fixed cases");
    }
    item_end("T2.2", "normalisation: RUN / SCATTER / PARTIAL / UNMAPPED incl. overwrite, back to RUN, partial unmap, a request across tiles; one page at two places has one key; phys_read");

    /* 3. random calls against the model */
    item_begin();
    {   unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 400;
        for (unsigned it = 0; it < rounds; it++) {
            totk_mapping_request r[24]; int n = 1 + (int)rnd_below(rnd_below(4) ? 4 : 24);
            for (int i = 0; i < n; i++) r[i] = rand_req();
            if (rnd_below(8) == 0 && n > 1 && (uint64_t)r[0].virtual_offset + r[1].size <= VSIZE) r[1].virtual_offset = r[0].virtual_offset;   /* overlapping requests: the later wins */
            CHECK(do_map(g_v, n, r), "random call %u refused", it);
            model_apply(n, r);
            if (it % 40 == 39) { char w[40]; snprintf(w, sizeof w, "random round %u", it); verify_model(w); }
        }
        verify_model("random end");
    }
    snprintf(what, sizeof what, "random mapping calls (4 KiB / 64 KiB, readable and CPU_NO_ACCESS pools, unmaps, overlaps) == model: copy, tiles, kinds, counters");
    item_end("T2.3", what);

    /* 4. refused calls change nothing */
    item_begin();
    {   static uint8_t before[VSIZE], after[VSIZE];
        nvn_sparse_copy(g_v, before, 0, VSIZE, 0);
        uint64_t seq = nvn_sparse_log_seq(g_v), ep = nvn_sparse_epoch();
        pool_t *fake = mk_pool(0x18c, MB, 1, 0); fake->magic = 0;
        pool_t *unreg = mk_pool(0x18c, MB, 1, 0);
        totk_mapping_request bad[][2] = {
            {rq(g_ph[0], 0, 0, 65536), rq(g_ph[0], 0x800, 0x10000, 4096)},          /* physical offset not 4 KiB aligned */
            {rq(g_ph[0], 0, 0, 65536), rq(g_ph[0], 0, VSIZE - 4096, 8192)},         /* beyond the virtual pool */
            {rq(g_ph[0], 0, 0, 65536), rq(g_ph[1], 8 * MB - 4096, 0, 8192)},        /* beyond the physical pool */
            {rq(g_ph[0], 0, 0, 65536), rq(fake, 0, 0, 4096)},                         /* not a pool */
            {rq(g_ph[0], 0, 0, 65536), rq(unreg, 0, 0, 4096)},                        /* not registered */
            {rq(g_ph[0], 0, 0, 65536), rq(g_ph[0], 0, 0x3000, 0)},                    /* empty */
            {rq(g_ph[0], 0, 0, 65536), rq(g_ph[0], 0, 0x100, 4096)},                  /* virtual offset not aligned */
        };
        for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(!nvn_sparse_check(g_v, 2, bad[i]), "bad call %u accepted", i);
        totk_mapping_request neg = rq(g_ph[0], 0, 0, 4096); neg.virtual_offset = -4096; CHECK(!nvn_sparse_check(g_v, 1, &neg), "negative offset accepted");
        CHECK(!nvn_sparse_check(g_v, -1, NULL), "negative count accepted");
        nvn_sparse_copy(g_v, after, 0, VSIZE, 0);
        CHECK(!memcmp(before, after, VSIZE) && nvn_sparse_log_seq(g_v) == seq && nvn_sparse_epoch() == ep, "a refused call changed the pool");
    }
    item_end("T2.4", "refused calls (alignment, bounds, not a pool, unregistered, empty, negative) change nothing");

    /* 5. change log */
    item_begin();
    {   uint64_t cur = nvn_sparse_log_seq(g_v); nvn_sp_range lr[64];
        CHECK(nvn_sparse_log_read(g_v, &cur, lr, 64) == 0, "nothing new");
        totk_mapping_request r[3] = {rq(g_ph[0], 0, 0x100000, 0x3000), rq(g_ph[0], 0x3000, 0x103000, 0x1000), rq(NULL, 0, 0x200000, 0x10000)};
        CHECK(do_map(g_v, 3, r), "map"); model_apply(3, r);
        int n = nvn_sparse_log_read(g_v, &cur, lr, 64);
        CHECK(n == 2 && lr[0].lo == 0x100000 && lr[0].hi == 0x104000 && lr[1].lo == 0x200000 && lr[1].hi == 0x210000, "coalesced log: %d entries [%#llx,%#llx)", n, (unsigned long long)lr[0].lo, (unsigned long long)lr[0].hi);
        CHECK(cur == nvn_sparse_log_seq(g_v), "cursor at the end");
        nvn_sp_pte e; nvn_sparse_test_pte(g_v, 0x100000, &e, NULL); CHECK(e.seq == (uint32_t)(cur - 1), "entry seq %u, its log entry %llu", e.seq, (unsigned long long)cur - 1);
        uint64_t old = cur;
        for (int i = 0; i < 3; i++) { totk_mapping_request q = rq(g_ph[0], 0, 0x300000 + 0x20000ull * i, 0x10000); do_map(g_v, 1, &q); model_apply(1, &q); }
        uint64_t c2 = old; CHECK(nvn_sparse_log_read(g_v, &c2, lr, 2) == -1 && c2 == old + 3, "more than max -> -1, cursor moved");
        for (unsigned i = 0; i < NVN_SP_LOG_N + 10; i++) { totk_mapping_request q = rq(g_ph[0], 0, 0x400000 + 0x20000ull * (i % 64), 0x10000); do_map(g_v, 1, &q); model_apply(1, &q); }
        static nvn_sp_range big[NVN_SP_LOG_N + 16];
        c2 = old + 3; CHECK(nvn_sparse_log_read(g_v, &c2, big, NVN_SP_LOG_N + 16) == -1, "overtaken reader -> -1");
        uint64_t c3 = nvn_sparse_log_seq(g_v) - 5; CHECK(nvn_sparse_log_read(g_v, &c3, big, 16) == 5, "a reader close behind reads 5");
        nvn_sp_stats s; nvn_sparse_stats(&s); CHECK(s.log_overflows >= 2, "overflow count %llu", (unsigned long long)s.log_overflows);
        verify_model("after the log tests");
    }
    item_end("T2.5", "change log: cursor, adjacent requests of a call coalesced, entry seq, more than max and overtaken readers get -1");

    /* 6. a physical pool finalized: stale handles, slot reuse */
    item_begin();
    {   pool_t *d = mk_pool(0x18c, MB, 1, 0x11);
        uint32_t hd = nvn_sparse_phys_add(d);
        totk_mapping_request r[2] = {rq(d, 0, 0x800000, 0x10000), rq(d, 0x10000, 0x810000, 0x10000)};
        CHECK(do_map(g_v, 2, r), "map d");
        nvn_sp_tile t[2]; nvn_sparse_tiles(g_v, 0x800000, 2, t);
        CHECK(t[0].state == NVN_SP_TILE_WHOLE && NVN_SP_KEY_HANDLE(t[0].key) == hd, "d mapped");
        int gone = g_phys_gone_n;
        nvn_sparse_phys_del(d);   /* still mapped: red, and its pages read as unmapped */
        CHECK(g_phys_gone_n == gone + 1 && g_phys_gone_last == hd, "mtl_sparse_phys_gone(%#x) not called", hd);
        nvn_sparse_tiles(g_v, 0x800000, 2, t);
        CHECK(t[0].state == NVN_SP_TILE_UNMAPPED && t[1].state == NVN_SP_TILE_UNMAPPED, "stale handle reads as unmapped: %d %d", t[0].state, t[1].state);
        nvn_sp_phys_info pi; CHECK(!nvn_sparse_phys_get(hd, &pi), "stale handle still found");
        pool_t *e2 = mk_pool(0x18c, MB, 0, 0); e2->mem = d->mem; memset(e2->mem, 0x22, MB);   /* a new pool on the same storage */
        uint32_t he = nvn_sparse_phys_add(e2);
        CHECK(he && NVN_SP_HANDLE_SLOT(he) != NVN_SP_HANDLE_SLOT(hd), "the slot of a pool finalized while mapped is retired, never reused: %#x after %#x", he, hd);
        {   /* a pool finalized unmapped gives its slot back (first in, first out) with the next generation */
            pool_t *q = mk_pool(0x18c, MB, 1, 0x33), *q2 = mk_pool(0x18c, MB, 1, 0x44);
            uint32_t hq = nvn_sparse_phys_add(q); nvn_sparse_phys_del(q);
            int back = 0;
            for (int i = 0; i < 4096 && !back; i++) {
                uint32_t h = nvn_sparse_phys_add(q2);
                if (NVN_SP_HANDLE_SLOT(h) == NVN_SP_HANDLE_SLOT(hq)) { back = 1; CHECK(NVN_SP_HANDLE_GEN(h) == ((NVN_SP_HANDLE_GEN(hq) + 1) & 0xFFF), "reused with generation %u after %u", NVN_SP_HANDLE_GEN(h), NVN_SP_HANDLE_GEN(hq)); }
                nvn_sparse_phys_del(q2);
            }
            CHECK(back, "the slot of a pool finalized unmapped came back");
            nvn_sp_stats st; nvn_sparse_stats(&st); CHECK(st.phys_retired >= 1, "retired slots %llu", (unsigned long long)st.phys_retired);
        }
        totk_mapping_request q = rq(e2, 0, 0x810000, 0x10000);
        CHECK(do_map(g_v, 1, &q), "map e");
        static uint8_t b[0x20000]; uint64_t z = nvn_sparse_copy(g_v, b, 0x800000, 0x20000, 0);
        int ok0 = 1, ok1 = 1; for (int i = 0; i < 0x10000; i++) { ok0 &= b[i] == 0; ok1 &= b[0x10000 + i] == 0x22; }
        CHECK(ok0 && ok1 && z == 0x10000, "old place reads 0 (%d), the new pool's place reads its own bytes (%d)", ok0, ok1);
        CHECK(!nvn_sparse_check(g_v, 1, (totk_mapping_request[]){rq(d, 0, 0x820000, 0x10000)}), "a request naming a finalized pool accepted");
        totk_mapping_request u = rq(NULL, 0, 0x800000, 0x20000); CHECK(do_map(g_v, 1, &u), "unmap"); model_apply(1, &u);
        CHECK(nvn_sparse_test_phys_refs(he, 0) == 0, "new pool's counter %u after unmapping", nvn_sparse_test_phys_refs(he, 0));
        nvn_sp_stats s; nvn_sparse_stats(&s); CHECK(s.stale_lookups > 0, "stale lookups not counted");
        nvn_sparse_phys_del(e2);
        verify_model("after finalize");
    }
    item_end("T2.6", "physical Finalize: hook called, old handle stale (reads 0, refused in requests), its slot retired while mapped; an unmapped one's slot reused with the next generation; a new pool on the same storage reads its own bytes");

    /* 7. hash */
    item_begin();
    {   uint64_t h[2], sw[2], hw[2];
        nvn_sparse_hash("123456789", 9, h);
        CHECK((uint32_t)(h[0] >> 32) == ~0xE3069283u, "CRC32C check value: lane 0 %#x, want %#x", (uint32_t)(h[0] >> 32), ~0xE3069283u);
        static uint8_t buf[65536 + 96]; fill_rnd(buf, sizeof buf);
        int have = 0;
        static const size_t sizes[] = {65536, 64, 4096, 96, 65536 + 32, 9, 0, 33};
        for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
            have = nvn_sparse_test_hash_both(buf + (i & 3), sizes[i], sw, hw);
            nvn_sparse_hash(buf + (i & 3), sizes[i], h);
            CHECK(h[0] == sw[0] && h[1] == sw[1], "nvn_sparse_hash != table version at %zu bytes", sizes[i]);
            if (have) CHECK(sw[0] == hw[0] && sw[1] == hw[1], "table %016llx%016llx != instructions %016llx%016llx at %zu bytes",
                            (unsigned long long)sw[0], (unsigned long long)sw[1], (unsigned long long)hw[0], (unsigned long long)hw[1], sizes[i]);
        }
        nvn_sparse_hash(buf, 65536, h); buf[12345] ^= 1; nvn_sparse_hash(buf, 65536, sw); CHECK(h[0] != sw[0] || h[1] != sw[1], "one bit flipped, same hash");
        snprintf(what, sizeof what, "hash: CRC32C check value; table version == %s on 8 sizes; a bit flip changes it", have ? "the CRC instructions (SSE4.2 here)" : "itself (no CRC instructions on this host)");
    }
    item_end("T2.7", what);

    /* 8. concurrency: one thread maps, this one queries */
    item_begin();
    {   g_cp = mk_pool(0x18c, 32 * MB, 1, 0xA5); nvn_sparse_phys_add(g_cp);
        g_cv = mk_pool(0x2a1, 16 * MB, 0, 0); nvn_sparse_vpool_add(g_cv);
        totk_mapping_request first = rq(g_cp, 0, 0, 65536); nvn_sparse_decide(g_cv, 1, &first);
        pthread_t th; atomic_store(&g_stop, 0); pthread_create(&th, NULL, mapper, NULL);
        static nvn_sp_tile t[256]; static uint8_t tile[65536]; uint64_t cur = 0, wholes = 0; nvn_sp_range lr[64];
        for (int round = 0; round < 10000; round++) {
            CHECK(nvn_sparse_tiles(g_cv, 0, 256, t) == 256, "tiles");
            for (int i = 0; i < 256; i++) {
                if (t[i].state == NVN_SP_TILE_WHOLE) {
                    wholes++;
                    uint32_t pp = NVN_SP_KEY_PPAGE(t[i].key);
                    CHECK(NVN_SP_KEY_HANDLE(t[i].key) == g_cp->sp_phys && pp % 16 == 0 && t[i].cpu == g_cp->mem + ((uint64_t)pp << 12) && t[i].mask == 0xFFFF, "inconsistent WHOLE tile");
                    if ((round & 63) == 0 && nvn_sparse_phys_read(t[i].key, tile, 65536) == 0) CHECK(!memcmp(tile, t[i].cpu, 65536), "phys_read of a key");
                } else CHECK(t[i].state == NVN_SP_TILE_UNMAPPED && !t[i].mask && !t[i].key, "only whole tiles are mapped here: state %d mask %#x", t[i].state, t[i].mask);
            }
            int n = nvn_sparse_log_read(g_cv, &cur, lr, 64);
            for (int i = 0; i < n; i++) CHECK(lr[i].lo % 65536 == 0 && lr[i].hi - lr[i].lo == 65536 && lr[i].hi <= 16 * MB, "log range");
        }
        atomic_store(&g_stop, 1); void *maps; pthread_join(th, &maps);
        snprintf(what, sizeof what, "concurrency: 10,000 batch queries of 256 tiles against %lu mapping calls on another thread, every answer consistent (%llu whole tiles seen)",
                 (unsigned long)(uintptr_t)maps, (unsigned long long)wholes);
        nvn_sparse_vpool_del(g_cv);
        CHECK(nvn_sparse_test_phys_refs(g_cp->sp_phys, 0) == 0, "counters left after vpool_del");
        nvn_sp_stats s; nvn_sparse_stats(&s);
    }
    item_end("T2.8", what);

    /* 10. review of the NVN side, probe E: a stale entry never comes alive again (12-bit generations, 4,096 reuses) */
    item_begin();
    {   pool_t *ph = mk_pool(0x18c, MB, 1, 0x11); uint32_t h0 = nvn_sparse_phys_add(ph);
        pool_t *v = mk_pool(0x2a1, MB, 0, 0); nvn_sparse_vpool_add(v);
        totk_mapping_request a = rq(ph, 0, 0, 65536); nvn_sparse_decide(v, 1, &a); CHECK(do_map(v, 1, &a), "map");
        nvn_sparse_phys_del(ph);   /* the game leaves the mapping */
        pool_t *q = mk_pool(0x18c, MB, 1, 0x77);
        int same = 0; nvn_sp_tile t;
        for (int i = 0; i < 5000; i++) {
            uint32_t h = nvn_sparse_phys_add(q);
            same += h == h0;
            nvn_sparse_tiles(v, 0, 1, &t);
            if (t.state != NVN_SP_TILE_UNMAPPED) { CHECK(0, "cycle %d: the stale entry reads state %d (handle %#x, old %#x)", i, t.state, h, h0); break; }
            nvn_sparse_phys_del(q);
        }
        CHECK(!same, "the old handle %#x was given out again %d times", h0, same);
        nvn_sparse_vpool_del(v);
    }
    item_end("T2.10", "5,000 Initialize / Finalize cycles after a pool was finalized while mapped: its handle never comes back, the stale entry stays unmapped");

    /* 11. probe D: a physical pool finalized between nvn_sparse_check and nvn_sparse_map fails the call, nothing changed */
    item_begin();
    {   pool_t *ph = mk_pool(0x18c, MB, 1, 0x11), *ok = mk_pool(0x18c, MB, 1, 0x22); nvn_sparse_phys_add(ph); nvn_sparse_phys_add(ok);
        pool_t *v = mk_pool(0x2a1, MB, 0, 0); nvn_sparse_vpool_add(v);
        totk_mapping_request first = rq(ok, 0, 0x10000, 65536); nvn_sparse_decide(v, 1, &first); CHECK(do_map(v, 1, &first), "map");
        totk_mapping_request two[2] = {rq(ok, 0x10000, 0x20000, 65536), rq(ph, 0, 0, 65536)};
        uint64_t seq = nvn_sparse_log_seq(v);
        CHECK(nvn_sparse_check(v, 2, two), "check");
        nvn_sparse_phys_del(ph);
        CHECK(nvn_sparse_map(v, 2, two) == 0, "map after the pool went: accepted");
        nvn_sp_pte e;
        CHECK(!nvn_sparse_test_pte(v, 0x20000, &e, NULL) && !nvn_sparse_test_pte(v, 0, &e, NULL), "a request of the refused call was applied");
        CHECK(nvn_sparse_test_pte(v, 0x10000, &e, NULL) && e.kind == NVN_SP_PTE_RUN, "the earlier mapping changed");
        CHECK(nvn_sparse_log_seq(v) == seq, "the refused call was logged");
        nvn_sparse_vpool_del(v); nvn_sparse_phys_del(ok);
    }
    item_end("T2.11", "a physical pool finalized between check and map: the whole call fails, nothing applied or logged (never an unmap)");

    /* 12. nvn_sparse_touch: a CPU write through the view of a CPU-visible SPARSE pool */
    item_begin();
    {   pool_t *ph = mk_pool(0x104, MB, 1, 0x11); nvn_sparse_phys_add(ph);
        pool_t *v = mk_pool(0x2a0, MB, 0, 0); nvn_sparse_vpool_add(v);
        totk_mapping_request m = rq(ph, 0, 0x10000, 0x20000); nvn_sparse_decide(v, 1, &m); CHECK(do_map(v, 1, &m), "map");
        nvn_sp_tile t0[3], t1[3]; nvn_sparse_tiles(v, 0, 3, t0);
        uint64_t cur = nvn_sparse_log_seq(v); nvn_sp_range lr[8];
        CHECK(nvn_sparse_touch(v, 0x13000, 0x1000), "touch");
        nvn_sparse_tiles(v, 0, 3, t1);
        CHECK(t1[1].state == NVN_SP_TILE_WHOLE && t1[1].key == t0[1].key && t1[1].seq != t0[1].seq, "the touched tile: same mapping, new sequence (%u -> %u)", t0[1].seq, t1[1].seq);
        CHECK(t1[2].seq == t0[2].seq && t1[0].seq == t0[0].seq, "other tiles' sequences moved");
        int n = nvn_sparse_log_read(v, &cur, lr, 8);
        CHECK(n == 1 && lr[0].lo == 0x13000 && lr[0].hi == 0x14000, "the touch logged [%#llx, %#llx) (%d entries)", (unsigned long long)lr[0].lo, (unsigned long long)lr[0].hi, n);
        CHECK(!nvn_sparse_touch(v, MB, 4096) && !nvn_sparse_touch(v, 0, 0), "a touch outside the pool or empty");
        pool_t *und = mk_pool(0x2a0, MB, 0, 0); nvn_sparse_vpool_add(und);
        CHECK(!nvn_sparse_touch(und, 0, 4096), "a touch of an UNDECIDED pool");
        nvn_sp_stats s; nvn_sparse_stats(&s); CHECK(s.touches >= 1, "touches counted");
        nvn_sparse_vpool_del(und); nvn_sparse_vpool_del(v); nvn_sparse_phys_del(ph);
    }
    item_end("T2.12", "nvn_sparse_touch: the range logged, the tiles' sequence moved, the mapping kept; nothing for an UNDECIDED pool, outside or empty");

    /* 13. nvn_sparse_copy_pages: which 4 KiB pages read 0 (the ASTC void-extent fill of vk_sparse.c) */
    item_begin();
    {   static uint8_t buf[VSIZE]; static uint8_t zero[VPAGES];
        memset(zero, 0, sizeof zero);
        uint64_t z = nvn_sparse_copy_pages(g_v, buf, 0, VSIZE, 0, zero), want = 0, bad = 0;
        for (uint64_t pg = 0; pg < VPAGES; pg++) {
            const mpage *m = &g_model[pg];
            int w = m->pool < 0 || (g_ph[m->pool]->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS);
            want += w; bad += zero[pg] != w;
        }
        CHECK(!bad && z == want * 4096, "zero pages: %llu wrong, %llu bytes said, model %llu pages", (unsigned long long)bad, (unsigned long long)z, (unsigned long long)want);
        memset(zero, 0, 16); nvn_sparse_copy_pages(g_v, buf, 0x123000, 0x3000, 0, zero);
        for (int k = 0; k < 3; k++) { const mpage *m = &g_model[0x123 + k]; int w = m->pool < 0 || (g_ph[m->pool]->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS); CHECK(zero[k] == w, "page %d of a short read", k); }
    }
    item_end("T2.13", "nvn_sparse_copy_pages: the pages read as 0 (unmapped, CPU_NO_ACCESS) are exactly the model's");

    /* 14. a reader holding a recycled state struct (read pool_t.sp before Finalize, used it after the struct served another pool) */
    item_begin();
    {   pool_t *ph = mk_pool(0x18c, MB, 1, 0x55); nvn_sparse_phys_add(ph);
        pool_t *a = mk_pool(0x2a1, MB, 0, 0), *b = mk_pool(0x2a1, MB, 0, 0);
        nvn_sparse_vpool_add(a);
        struct nvn_sp_vpool *stale = a->sp;
        nvn_sparse_vpool_del(a);
        nvn_sparse_vpool_add(b);
        CHECK(b->sp == stale, "the struct was not recycled (test premise)");
        totk_mapping_request m = rq(ph, 0, 0, 65536); nvn_sparse_decide(b, 1, &m); CHECK(do_map(b, 1, &m), "map b");
        a->sp = stale;   /* what a racing reader of a holds */
        nvn_sp_tile t; static uint8_t page[65536]; nvn_sp_range lr[4]; uint64_t cur = 0;
        CHECK(nvn_sparse_mode(a) == NVN_SP_MODE_NONE, "mode of a through b's struct: %d", nvn_sparse_mode(a));
        CHECK(nvn_sparse_log_seq(a) == 0 && nvn_sparse_tiles(a, 0, 1, &t) == 0 && nvn_sparse_log_read(a, &cur, lr, 4) == 0, "a reads b's log or tiles");
        memset(page, 0xEE, sizeof page);
        CHECK(nvn_sparse_copy(a, page, 0, 65536, 0) == 65536 && !page[0] && !page[65535], "a reads b's bytes");
        CHECK(!nvn_sparse_map(a, 1, &m) && !nvn_sparse_touch(a, 0, 4096), "a writes b's page table");
        a->sp = NULL;
        nvn_sparse_vpool_del(b); nvn_sparse_phys_del(ph);
    }
    item_end("T2.14", "a state struct recycled for another pool: a stale reader of the first pool sees no mode, log, tiles or bytes and changes nothing");

    /* 9. micro-benchmark (printed only): 47,000 places as one-tile calls, then 363 calls of 16 requests */
    {   pool_t *pp = mk_pool(0x189, 1 * GB, 0, 0); pp->mem = (uint8_t *)(uintptr_t)0x6000000000ull; nvn_sparse_phys_add(pp);
        pool_t *vv = mk_pool(0x2a1, 4 * GB, 0, 0); nvn_sparse_vpool_add(vv);
        totk_mapping_request f = rq(pp, 0, 0, 65536); nvn_sparse_decide(vv, 1, &f);
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        for (uint32_t i = 0; i < 47000; i++) { totk_mapping_request q = rq(pp, (uint64_t)rnd_below(16384) << 16, (uint64_t)i << 16, 65536); nvn_sparse_check(vv, 1, &q); nvn_sparse_map(vv, 1, &q); }
        clock_gettime(CLOCK_MONOTONIC, &b);
        double t1 = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (uint32_t c = 0; c < 363; c++) { totk_mapping_request q[16]; for (int i = 0; i < 16; i++) q[i] = rq(rnd_below(4) ? pp : NULL, (uint64_t)rnd_below(16384) << 16, (uint64_t)rnd_below(65536) << 16, 65536); nvn_sparse_check(vv, 16, q); nvn_sparse_map(vv, 16, q); }
        clock_gettime(CLOCK_MONOTONIC, &b);
        double t2 = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
        static nvn_sp_tile t[23300]; clock_gettime(CLOCK_MONOTONIC, &a); nvn_sparse_tiles(vv, 0, 23300, t); clock_gettime(CLOCK_MONOTONIC, &b);
        double t3 = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
        nvn_sp_stats s; nvn_sparse_stats(&s);
        printf("INFO T2.9 micro-benchmark: 47,000 one-tile calls %.1f ms (%.2f us each); 363 calls of 16 requests %.2f ms; one query of 23,300 tiles %.2f ms; page tables %.2f MiB\n",
               t1, t1 * 1e3 / 47000, t2, t3, s.pt_bytes / 1048576.0);
        nvn_sparse_vpool_del(vv); nvn_sparse_phys_del(pp);
    }
    nvn_sp_stats s; nvn_sparse_stats(&s);
    printf("INFO stats: calls %llu requests %llu unmaps %llu max %llu req_4k %llu phys %llu overflows %llu stale %llu\n", (unsigned long long)s.calls, (unsigned long long)s.requests,
           (unsigned long long)s.unmaps, (unsigned long long)s.max_requests, (unsigned long long)s.req_4k, (unsigned long long)s.phys, (unsigned long long)s.log_overflows, (unsigned long long)s.stale_lookups);
    return finish();
}
