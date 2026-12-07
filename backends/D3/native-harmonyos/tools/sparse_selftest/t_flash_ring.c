/* T11.r: TOTK_OHOS_FLASH_DUMP's ring of frame slots and their holds (overlay android/gfx/vk_flash_ring.h), the code
   vk_flash_dump.inc runs on the walker (vk_fdr_take / vk_fdr_space / vk_fdr_hold) and on the writer (vk_fdr_release after
   copying a held slot out). Review of the flash dump, item 1: two dumps of flashes in a row hold the same slot; with a
   flag, the first one done freed it under the second (its records reallocated, its buffers written by a new frame).
   Items: T11.r1 two holds on one slot: it is not reused until both are let go; T11.r2 the budget: no more chunks than
   max_chunks, a refused allocation is counted and the copy fails, chunks go back to the pool with their slot, vk_fdr_trim
   frees the unowned ones; T11.r3 a walker thread and a writer thread as the dump runs them (jobs of two or three frames,
   consecutive flashes sharing frames, a queue of at most two): every byte the writer reads is the frame's own, no slot
   is taken while held (run under ThreadSanitizer by run.py too).
   argv[1]: frames for T11.r3 (default 20000). */
#include "selftest.h"
#include "vk_flash_ring.h"
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

static _Atomic int g_made, g_live_allocs; static int g_refuse_after = 1 << 30;
static int alloc_cb(void *ctx, uint32_t bytes, void **h, uint8_t **ptr) {
    (void)ctx;
    if (atomic_load(&g_made) >= g_refuse_after) return 0;
    uint8_t *p = malloc(bytes); if (!p) return 0;
    memset(p, 0xee, bytes); atomic_fetch_add(&g_made, 1); atomic_fetch_add(&g_live_allocs, 1);
    *h = p; *ptr = p; return 1;
}
static void free_cb(void *ctx, void *h) { (void)ctx; free(h); atomic_fetch_sub(&g_live_allocs, 1); }

static uint64_t g_now;   /* the frame being begun (walker only) */
static int needed_cb(void *ctx, uint64_t f) { (void)ctx; return f + 2 > g_now; }   /* the last two frames stay */

static void t_holds(void) {
    item_begin();
    vk_fdr r; vk_fdr_init(&r, 3, 4096, 8, alloc_cb, free_cb, NULL);
    vk_fdr_slot *s[3];
    for (int f = 1; f <= 3; f++) {
        g_now = 1; s[f - 1] = vk_fdr_take(&r, (uint64_t)f, needed_cb, NULL);   /* every frame still needed */
        CHECK(s[f - 1], "frame %d: no slot", f);
        int c; uint32_t o; CHECK(vk_fdr_space(&r, s[f - 1], 100, &c, &o), "frame %d: no space", f);
        s[f - 1]->state = 2;
    }
    /* frames 1 and 2 flash in a row: two jobs hold frame 2's slot (1+2 and 2+3) */
    vk_fdr_hold(s[0]); vk_fdr_hold(s[1]); vk_fdr_hold(s[1]); vk_fdr_hold(s[2]);
    g_now = 10;   /* nothing needed any more */
    CHECK(!vk_fdr_take(&r, 10, needed_cb, NULL), "a slot taken while all are held");
    vk_fdr_release(s[0]); vk_fdr_release(s[1]);   /* the first job is done */
    vk_fdr_slot *t = vk_fdr_take(&r, 10, needed_cb, NULL);
    CHECK(t == s[0], "the slot freed by the first job: got %d, wanted 0", t ? (int)(t - r.slot) : -1);
    CHECK(s[1]->state == 2 && s[1]->frame == 2 && s[1]->nck == 1, "frame 2's slot (still held by the second job) was changed: state %d frame %llu", s[1]->state, (unsigned long long)s[1]->frame);
    t->state = 2; g_now = 11;
    CHECK(!vk_fdr_take(&r, 11, needed_cb, NULL), "a held slot taken (frame 2 or 3)");
    vk_fdr_release(s[1]); vk_fdr_release(s[2]);
    CHECK(!vk_fdr_any_held(&r), "holds left");
    vk_fdr_slot *u = vk_fdr_take(&r, 11, needed_cb, NULL);
    CHECK(u && u != t, "after both jobs: no slot");
    vk_fdr_trim(&r, 1);
    CHECK(vk_fdr_live(&r) == 0, "%d chunks live after trim", vk_fdr_live(&r));
    item_end("T11.r1", "a slot held by two dump jobs (flashes in a row) is not reused until both let it go; the first one done frees only its own");
}

static void t_budget(void) {
    item_begin();
    int made0 = atomic_load(&g_made);
    vk_fdr r; vk_fdr_init(&r, 4, 1024, 3, alloc_cb, free_cb, NULL);
    g_now = 1; vk_fdr_slot *a = vk_fdr_take(&r, 1, needed_cb, NULL);
    int c, ok = 0; uint32_t o;
    for (int i = 0; i < 10; i++) ok += vk_fdr_space(&r, a, 600, &c, &o);
    CHECK(ok == 3, "600-byte copies into 3 chunks of 1 KiB: %d fitted, wanted 3", ok);
    CHECK(vk_fdr_live(&r) == 3 && atomic_load(&g_made) - made0 == 3, "%d chunks live, %d made", vk_fdr_live(&r), atomic_load(&g_made) - made0);
    CHECK(!vk_fdr_space(&r, a, 2000, &c, &o), "a copy larger than a chunk fitted");
    a->state = 2; g_now = 5;
    vk_fdr_slot *b = vk_fdr_take(&r, 5, needed_cb, NULL);   /* frame 1 is not needed: its chunks back in the pool */
    ok = 0; for (int i = 0; i < 4; i++) ok += vk_fdr_space(&r, b, 1000, &c, &o);
    CHECK(ok == 3 && atomic_load(&g_made) - made0 == 3, "frame 5 reused %d chunks (3), %d made (3)", ok, atomic_load(&g_made) - made0);
    b->state = 2;
    /* a refused allocation */
    vk_fdr r2; vk_fdr_init(&r2, 2, 1024, 8, alloc_cb, free_cb, NULL); g_refuse_after = atomic_load(&g_made) + 1;
    g_now = 1; vk_fdr_slot *d = vk_fdr_take(&r2, 1, needed_cb, NULL);
    ok = 0; for (int i = 0; i < 4; i++) ok += vk_fdr_space(&r2, d, 1000, &c, &o);
    CHECK(ok == 1 && r2.refused == 3, "with one allocation allowed: %d fitted (1), %llu refused (3)", ok, (unsigned long long)r2.refused);
    g_refuse_after = 1 << 30;
    vk_fdr_trim(&r, 1); vk_fdr_trim(&r2, 1);
    CHECK(vk_fdr_live(&r) == 0 && vk_fdr_live(&r2) == 0 && atomic_load(&g_live_allocs) == 0, "allocations left: %d", atomic_load(&g_live_allocs));
    /* trim keeps what a held slot owns */
    vk_fdr r3; vk_fdr_init(&r3, 2, 1024, 4, alloc_cb, free_cb, NULL);
    g_now = 1; vk_fdr_slot *e = vk_fdr_take(&r3, 1, needed_cb, NULL); vk_fdr_space(&r3, e, 100, &c, &o); e->state = 2; vk_fdr_hold(e);
    int freed = vk_fdr_trim(&r3, 1);
    CHECK(!freed && vk_fdr_live(&r3) == 1 && e->state == 2, "trim of a held slot: %d freed, %d live, state %d", freed, vk_fdr_live(&r3), e->state);
    vk_fdr_release(e); vk_fdr_trim(&r3, 1);
    CHECK(vk_fdr_live(&r3) == 0, "after the hold: %d live", vk_fdr_live(&r3));
    item_end("T11.r2", "the budget: at most max_chunks made, larger copies and refused allocations fail (counted), chunks go back to the pool with their slot, trim frees only what no held slot owns");
}

/* ---------- T11.r3: walker and writer threads ---------- */
enum { MAXC = 24 };
typedef struct { int n; int chunk[MAXC]; uint32_t off[MAXC], size[MAXC]; } meta_t;
static meta_t g_meta[VK_FDR_MAX_SLOTS];
typedef struct job { int slot[3]; uint64_t frame[3]; meta_t snap[3]; uint8_t *ptr[3][VK_FDR_SLOT_CHUNKS]; int ckid[3][VK_FDR_SLOT_CHUNKS], nck[3]; struct job *next; } job;
static vk_fdr g_r;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static job *g_q; static int g_nq, g_quit; static uint64_t g_bad, g_checked, g_jobs;
static uint8_t pattern(uint64_t f, int k) { return (uint8_t)(f * 31 + (uint64_t)k * 7 + 1); }
static uint32_t w_rnd(uint64_t *s, uint32_t n) { *s ^= *s >> 12; *s ^= *s << 25; *s ^= *s >> 27; return (uint32_t)((*s * 0x2545F4914F6CDD1Dull) >> 33) % n; }   /* the writer's own */
static void *writer(void *arg) {
    (void)arg; uint64_t rs = 0x1234567887654321ull;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!g_q && !g_quit) pthread_cond_wait(&g_cv, &g_mu);
        job *j = g_q; if (j) { g_q = j->next; }
        pthread_mutex_unlock(&g_mu);
        if (!j) return NULL;
        if (w_rnd(&rs, 4) == 0) usleep(w_rnd(&rs, 300));
        for (int k = 0; k < 3; k++) {
            if (j->slot[k] < 0) continue;
            const meta_t *m = &j->snap[k];
            for (int i = 0; i < m->n; i++) {
                const uint8_t *p = NULL;
                for (int c = 0; c < j->nck[k]; c++) if (j->ckid[k][c] == m->chunk[i]) p = j->ptr[k][c] + m->off[i];
                g_checked++;
                if (!p) { g_bad++; continue; }
                uint8_t want = pattern(j->frame[k], i);
                for (uint32_t b = 0; b < m->size[i]; b++) if (p[b] != want) { if (g_bad++ < 4) fprintf(stderr, "    frame %llu copy %d byte %u: %#x, wanted %#x\n", (unsigned long long)j->frame[k], i, b, p[b], want); break; }
            }
            vk_fdr_release(&g_r.slot[j->slot[k]]);
        }
        if (w_rnd(&rs, 3) == 0) usleep(w_rnd(&rs, 500));   /* encoding: the slots are let go already */
        pthread_mutex_lock(&g_mu); g_nq--; g_jobs++; pthread_mutex_unlock(&g_mu);
        free(j);
    }
}
static void t_threads(int frames) {
    item_begin();
    vk_fdr_init(&g_r, 4, 8192, 10, alloc_cb, free_cb, NULL);
    pthread_t th; pthread_create(&th, NULL, writer, NULL);
    uint64_t missed = 0, lost = 0, queued = 0, shared = 0; uint64_t last_job_b = 0;
    for (int f = 1; f <= frames; f++) {
        usleep(20 + rnd_below(60));   /* a frame's time: the writer gets to run, as in the game */
        g_now = (uint64_t)f;
        vk_fdr_slot *s = vk_fdr_take(&g_r, (uint64_t)f, needed_cb, NULL);
        if (!s) { missed++; continue; }
        CHECK(!vk_fdr_held(s), "frame %d took a held slot", f);
        meta_t *m = &g_meta[s - g_r.slot]; m->n = 0;
        int n = 1 + (int)rnd_below(MAXC - 1);
        for (int i = 0; i < n; i++) {
            uint32_t sz = 64 + rnd_below(3000), off; int c;
            if (!vk_fdr_space(&g_r, s, sz, &c, &off)) { lost++; continue; }
            memset(vk_fdr_ptr(&g_r, c, off), pattern((uint64_t)f, m->n), sz);
            m->chunk[m->n] = c; m->off[m->n] = off; m->size[m->n] = sz; m->n++;
        }
        s->state = 2;
        /* a flash at f - 1 (its frame before f - 2, after f), now and then two in a row */
        if (f > 3 && (rnd_below(5) == 0 || (last_job_b + 1 == (uint64_t)f - 1 && rnd_below(2) == 0))) {
            pthread_mutex_lock(&g_mu); int full = g_nq >= 2; pthread_mutex_unlock(&g_mu);
            if (full) continue;
            job *j = calloc(1, sizeof *j); int any = 0;
            for (int k = 0; k < 3; k++) {
                uint64_t fr = (uint64_t)f - 2 + (uint64_t)k; vk_fdr_slot *x = vk_fdr_slot_of(&g_r, fr);
                j->frame[k] = fr; j->slot[k] = -1;
                if (!x) continue;
                j->slot[k] = (int)(x - g_r.slot); j->snap[k] = g_meta[j->slot[k]]; j->nck[k] = x->nck;
                for (int c = 0; c < x->nck; c++) { j->ckid[k][c] = x->ck[c]; j->ptr[k][c] = g_r.ck[x->ck[c]].ptr; }
                shared += vk_fdr_held(x);
                vk_fdr_hold(x); any = 1;
            }
            if (!any) { free(j); continue; }
            last_job_b = (uint64_t)f - 1;
            pthread_mutex_lock(&g_mu); job **at = &g_q; while (*at) at = &(*at)->next; *at = j; g_nq++; queued++; pthread_cond_signal(&g_cv); pthread_mutex_unlock(&g_mu);
        }
    }
    pthread_mutex_lock(&g_mu); g_quit = 1; pthread_cond_signal(&g_cv); pthread_mutex_unlock(&g_mu);
    pthread_join(th, NULL);
    CHECK(!g_bad, "%llu of %llu copies read by the writer were not their frame's", (unsigned long long)g_bad, (unsigned long long)g_checked);
    CHECK(g_jobs == queued, "%llu jobs written of %llu queued", (unsigned long long)g_jobs, (unsigned long long)queued);
    CHECK(!vk_fdr_any_held(&g_r), "holds left after the writer");
    CHECK(g_r.peak <= 10, "%d chunks made at once (budget 10)", g_r.peak);
    CHECK(shared > 0, "no job held a slot another job held (the case of review item 1 not exercised)");
    CHECK(queued > (uint64_t)frames / 20 && missed < (uint64_t)frames / 2, "the ring hardly ran: %llu jobs, %llu frames without a slot", (unsigned long long)queued, (unsigned long long)missed);
    vk_fdr_trim(&g_r, 1);
    CHECK(vk_fdr_live(&g_r) == 0 && atomic_load(&g_live_allocs) == 0, "allocations left: %d", atomic_load(&g_live_allocs));
    char what[240]; snprintf(what, sizeof what, "%d frames, walker and writer threads: %llu jobs (%llu holds on a slot already held), %llu copies checked byte for byte, %llu frames without a slot, %llu copies without room",
                             frames, (unsigned long long)queued, (unsigned long long)shared, (unsigned long long)g_checked, (unsigned long long)missed, (unsigned long long)lost);
    item_end("T11.r3", what);
}

int main(int argc, char **argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 20000;
    t_holds();
    t_budget();
    t_threads(frames);
    return finish();
}
