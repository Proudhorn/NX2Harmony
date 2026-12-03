/* T21: TOTK_OHOS_CS_BARRIER=dedupe|nvn (docs/design/P10-gpu-cost-2026-12-01.md 2.1, 2.5; overlay android/gfx/vk_cs_barrier.h,
   which nvn_vk.c's entry-point wrappers, vk_barrier_all and the walker, and vk_draw.c's dispatch_bound run for Mario Kart
   World). A model of what the backend records: per command buffer, the commands today's code records (ref) and what the
   switch records (neu), both driven by the same events, as nvn_vk.c / vk_draw.c drive vk_cs_barrier.h:
     barrier     any vk_barrier_all (pass ends, uniform updates, copies, the game's barrier ...): ref a full barrier,
                 neu vk_csb_full;
     command     any command the wrappers see (copies, draws, passes, queries, other barriers): vk_csb_touch first;
     timestamp   the pass profile's (vk_draw.c pp_ts): the real entry point, no touch;
     event       a game event or counter: nothing recorded (posted at completion), the walker's vk_csb_op first; like the
                 game's barrier it orders the GPU work before it against the work after it (another logical queue may
                 wait for it: hle_nvn.c), so the check keeps the two actions around it apart;
     dispatch    dispatch_bound: barrier (vk_csb_pre), optional inner commands (a uniform flush between barriers, an
                 indirect dispatch's argument copy and its barrier), vk_csb_gate (nvn), timestamps, the dispatch,
                 barrier (vk_csb_post); "needs" is vk_draw.c csb_dispatch_needs (spill, extraction, profiler, pass dump);
     game op     the walker's hook before each op (vk_csb_op with vk_csb_op_kind's kind);
     begin / end vkBeginCommandBuffer (vk_csb_reset) / vkEndCommandBuffer (vk_csb_end).
   The check (check_all): the actions (commands, dispatches and the end) are the same in both, in the same order;
   for every two consecutive actions of a recording that ref separates by a full barrier, neu does too (separation
   composes, so every pair is covered), except, with nvn, two
   game dispatches in a row (only state, game state ops and timestamps between them) that the game did not separate
   (no game barrier or event between them), neither needing its barriers, in one game submission: those neu must NOT
   separate (the saving);
   neu never has more barriers than ref; the counters add up (requests = recorded + duplicates + dropped + discarded;
   owed = dropped + kept for the game + kept for the backend + discarded) and recorded is neu's barriers.
   Items:
   T21.1 the switch: "dedupe", "nvn"; unset, empty, "1", "Dedupe", "nvn " off; mode names.
   T21.2 vk_csb_op_kind for every op of nvn_obj.h against this file's table (state, barrier, other); values past
         OP_COUNT_ are other.
   T21.3 dedupe, a race frame's compute (2026-12-02 profile: 270 dispatches in runs of 11-49, profiled): one barrier
         between two dispatches in a row instead of two, every ordering kept, no two barriers left without an action
         between them, 1 duplicate per pair.
   T21.4 nvn, the same frame: no barrier between dispatches in a row; a game barrier, a dispatch that needs its
         barriers, a new game submission, an event, a copy, a draw, a uniform flush, an indirect argument copy, another
         path's vk_barrier_all, a command from another thread (the presenter) or the command buffer's end between two
         dispatches keep it; the counts by reason.
   T21.5 random sweeps, dedupe and nvn: 2-5 command buffers, the walker's, others' (pre, workers), a presenter recording
         into the walker's, begin / end, submissions, every event kind, profiled or not: the check, the counters.
   T21.6 threads (dedupe and nvn): two dispatching walkers, a presenter taking the walker's command buffer between its
         events, two recording workers on their own; mutexes per command buffer as Vulkan's external synchronization;
         the check and the counters (also run under ThreadSanitizer: t_cs_barrier_tsan).
   T21.7 negative controls: a command recorded without vk_csb_touch (dedupe), the walker without its op hook (nvn), the
         gate without the dispatch's needs (nvn): the check finds lost orderings in each.
   T21.8 the [cs-barrier] line: its text for known counts, the counts reset after it. */
#define VK_CSB_OPS
#include "nvn_obj.h"
#include "selftest.h"
#include "vk_cs_barrier.h"
#include <pthread.h>
#include <stdatomic.h>

enum { K_BAR = 1, K_CMD, K_DISP, K_EVT, K_TS, K_GBAR, K_END };
typedef struct { uint8_t kind, needs; uint32_t id; uint64_t sub; } ent;
typedef struct { ent *e; int n, cap; } stream;
enum { NCB = 8 };
typedef struct {
    vk_csb s;
    stream ref[NCB + 1], neu[NCB + 1];   /* by command buffer handle 1 .. NCB */
    int open[NCB + 1];
    _Atomic uint64_t requests, owed;
    _Atomic uint32_t next_id;
    int nc_untouched_cmd, nc_no_ophook, nc_ignore_needs;
} model;
static model M;
static pthread_mutex_t g_mu[NCB + 1];   /* a command buffer's external synchronization (T21.6) */

static void push(stream *s, int kind, uint32_t id, int needs, uint64_t sub) {
    if (s->n == s->cap) { s->cap = s->cap ? 2 * s->cap : 256; s->e = realloc(s->e, (size_t)s->cap * sizeof *s->e); if (!s->e) abort(); }
    s->e[s->n++] = (ent){(uint8_t)kind, (uint8_t)needs, id, sub};
}
static void both(uintptr_t cb, int kind, uint32_t id, int needs, uint64_t sub) { push(&M.ref[cb], kind, id, needs, sub); push(&M.neu[cb], kind, id, needs, sub); }
static uint32_t new_id(void) { return atomic_fetch_add(&M.next_id, 1) + 1; }
/* nvn_vk.c csb_record_full through the wrapped vkCmdPipelineBarrier2 */
static void rec_bar(void *ctx, uintptr_t cb) { model *m = ctx; vk_csb_touch(&m->s, cb); push(&m->neu[cb], K_BAR, 0, 0, 0); }

static void model_reset(int mode) {
    for (int i = 0; i <= NCB; i++) { free(M.ref[i].e); free(M.neu[i].e); }
    memset(&M, 0, sizeof M);
    M.s.mode = mode; M.s.record = rec_bar; M.s.ctx = &M;
}
/* ---- events (the caller holds cb's mutex in the threaded item) ---- */
static void ev_barrier(uintptr_t cb) { push(&M.ref[cb], K_BAR, 0, 0, 0); atomic_fetch_add(&M.requests, 1); vk_csb_full(&M.s, cb); }
static void ev_cmd(uintptr_t cb) {
    uint32_t id = new_id(); push(&M.ref[cb], K_CMD, id, 0, 0);
    if (!M.nc_untouched_cmd) vk_csb_touch(&M.s, cb);
    push(&M.neu[cb], K_CMD, id, 0, 0);
}
static void ev_ts(uintptr_t cb) { both(cb, K_TS, 0, 0, 0); }
static void ev_op(uintptr_t cb, int kind) { if (!M.nc_no_ophook && vk_csb_load(&M.s.pending)) vk_csb_op(&M.s, cb, kind); }
/* a game op other than a dispatch: 0 state, 1 the game's barrier, 2 an event / counter, 3 a copy (between barriers),
   4 a draw (a pass: begin, draw, end, its end barrier), 5 a uniform update recorded on the GPU (between barriers) */
static void ev_game(uintptr_t cb, int what) {
    switch (what) {
        case 0: ev_op(cb, VK_CSB_OP_STATE); break;
        case 1: ev_op(cb, VK_CSB_OP_BARRIER); both(cb, K_GBAR, 0, 0, 0); ev_barrier(cb); break;
        case 2: ev_op(cb, VK_CSB_OP_OTHER); both(cb, K_EVT, new_id(), 0, 0); break;
        case 3: ev_op(cb, VK_CSB_OP_OTHER); ev_barrier(cb); ev_cmd(cb); ev_barrier(cb); break;
        case 4: ev_op(cb, VK_CSB_OP_OTHER); ev_cmd(cb); ev_cmd(cb); ev_cmd(cb); ev_barrier(cb); break;
        default: ev_op(cb, VK_CSB_OP_STATE); ev_barrier(cb); ev_cmd(cb); ev_barrier(cb); break;   /* OP_UPDATE_UB, GPU path */
    }
}
/* dispatch_bound: inner 1 a uniform flush (barrier, update, barrier), 2 an indirect argument copy and its barrier */
static void ev_dispatch(uintptr_t cb, int needs, int inner, int prof, uint64_t sub) {
    ev_op(cb, VK_CSB_OP_STATE);   /* OP_DISPATCH */
    push(&M.ref[cb], K_BAR, 0, 0, 0); atomic_fetch_add(&M.requests, 1); vk_csb_pre(&M.s, cb);
    if (inner == 1) { ev_barrier(cb); ev_cmd(cb); ev_barrier(cb); }
    if (inner == 2) { ev_cmd(cb); ev_barrier(cb); }
    vk_csb_gate(&M.s, cb, needs && !M.nc_ignore_needs ? VK_CSB_WHY_DISPATCH : -1, sub);
    if (prof) ev_ts(cb);
    uint32_t id = new_id(); push(&M.ref[cb], K_DISP, id, needs, sub); vk_csb_touch(&M.s, cb); push(&M.neu[cb], K_DISP, id, needs, sub);
    push(&M.ref[cb], K_BAR, 0, 0, 0); atomic_fetch_add(&M.requests, 1);
    vk_csb_post(&M.s, cb, !needs, sub);
    if (vk_csb_load(&M.s.pending) == cb) atomic_fetch_add(&M.owed, 1);   /* only this thread holds cb: stable */
    if (prof) ev_ts(cb);
}
static void ev_begin(uintptr_t cb) { vk_csb_reset(&M.s, cb); M.open[cb] = 1; }
static void ev_end(uintptr_t cb) {
    uint32_t id = new_id();
    push(&M.ref[cb], K_END, id, 0, 0);
    vk_csb_end(&M.s, cb);
    push(&M.neu[cb], K_END, id, 0, 0);
    M.open[cb] = 0;
}

/* ---- the check ---- */
typedef struct { long violations, drops, keeps_expected_drop, extra_bars, mismatched, adjacent_bars; } verdict;
static int is_action(int k) { return k == K_CMD || k == K_DISP || k == K_END; }
static int is_order_mark(int k) { return k == K_GBAR || k == K_EVT; }   /* the game orders what is before against what is after */
static void check_segment(const ent *r, int nr, const ent *u, int nu, int mode, verdict *v) {
    int *ar = malloc(sizeof(int) * (size_t)(nr + 1)), *au = malloc(sizeof(int) * (size_t)(nu + 1));
    int *br = malloc(sizeof(int) * (size_t)(nr + 1)), *bu = malloc(sizeof(int) * (size_t)(nu + 1));
    int *gr = malloc(sizeof(int) * (size_t)(nr + 1));
    int na = 0, nb = 0, bars_r = 0, bars_u = 0;
    br[0] = gr[0] = 0; for (int i = 0; i < nr; i++) { br[i + 1] = br[i] + (r[i].kind == K_BAR); gr[i + 1] = gr[i] + is_order_mark(r[i].kind); if (is_action(r[i].kind)) ar[na++] = i; bars_r += r[i].kind == K_BAR; }
    bu[0] = 0; for (int i = 0; i < nu; i++) { bu[i + 1] = bu[i] + (u[i].kind == K_BAR); if (is_action(u[i].kind)) au[nb++] = i; bars_u += u[i].kind == K_BAR; }
    if (bars_u > bars_r) v->extra_bars++;
    if (na != nb) { v->mismatched++; goto done; }
    for (int i = 0; i < na; i++) if (r[ar[i]].kind != u[au[i]].kind || r[ar[i]].id != u[au[i]].id) { v->mismatched++; goto done; }
    /* consecutive actions suffice: a barrier between two actions is between two consecutive ones of them, so a pair ref
       separates is separated in neu unless every separated consecutive pair between them is a droppable one (dispatches
       the game left unordered, which may then all overlap) */
    for (int i = 0; i + 1 < na; i++) {
        int j = i + 1;
        int sr = br[ar[j]] - br[ar[i]] > 0, su = bu[au[j]] - bu[au[i]] > 0;
        const ent *a = &r[ar[i]], *b = &r[ar[j]];
        int adjacent_pair = a->kind == K_DISP && b->kind == K_DISP && !a->needs && !b->needs && a->sub == b->sub &&
                            gr[ar[j]] == gr[ar[i]] && br[ar[j]] - br[ar[i]] == 2;
        if (mode == VK_CSB_NVN && adjacent_pair) { if (su) v->keeps_expected_drop++; else v->drops++; continue; }
        if (sr && !su) v->violations++;
    }
    /* dedupe completeness is asked separately: two barriers in neu with no action between them */
    for (int i = 0, last_bar = -1; i < nu; i++) {
        if (is_action(u[i].kind)) last_bar = -1;
        else if (u[i].kind == K_BAR) { if (last_bar >= 0) v->adjacent_bars++; last_bar = i; }
    }
done:
    free(ar); free(au); free(br); free(bu); free(gr);
}
static verdict check_all(int mode) {
    verdict v = {0};
    for (int cb = 1; cb <= NCB; cb++) {
        const stream *r = &M.ref[cb], *u = &M.neu[cb];
        int r0 = 0, u0 = 0;
        while (r0 < r->n || u0 < u->n) {   /* recordings: up to and with each end */
            int r1 = r0, u1 = u0;
            while (r1 < r->n && r->e[r1].kind != K_END) r1++;
            while (u1 < u->n && u->e[u1].kind != K_END) u1++;
            int re = r1 < r->n ? r1 + 1 : r1, ue = u1 < u->n ? u1 + 1 : u1;
            check_segment(r->e + r0, re - r0, u->e + u0, ue - u0, mode, &v);
            r0 = re; u0 = ue;
        }
    }
    return v;
}
static long count_bars(void) { long n = 0; for (int cb = 1; cb <= NCB; cb++) for (int i = 0; i < M.neu[cb].n; i++) n += M.neu[cb].e[i].kind == K_BAR; return n; }
static uint64_t cnt(int k) { return atomic_load(&M.s.n[k]); }
static void check_counts(const char *what) {
    uint64_t rec = cnt(VK_CSB_N_RECORDED), dup = cnt(VK_CSB_N_DUP), nog = cnt(VK_CSB_N_NOGAME), game = cnt(VK_CSB_N_GAME),
             back = cnt(VK_CSB_N_BACKEND), disc = cnt(VK_CSB_N_DISCARDED), why = 0;
    for (int w = 0; w < VK_CSB_WHY_N; w++) why += cnt(VK_CSB_N_WHY + w);
    CHECK(vk_csb_load(&M.s.pending) == 0, "%s: a barrier still owed at the end", what);
    CHECK(rec == (uint64_t)count_bars(), "%s: recorded %llu, neu has %ld barriers", what, (unsigned long long)rec, count_bars());
    CHECK(atomic_load(&M.requests) == rec + dup + nog + disc, "%s: requests %llu != recorded %llu + duplicates %llu + dropped %llu + discarded %llu", what,
          (unsigned long long)atomic_load(&M.requests), (unsigned long long)rec, (unsigned long long)dup, (unsigned long long)nog, (unsigned long long)disc);
    CHECK(atomic_load(&M.owed) == nog + game + back + disc, "%s: owed %llu != dropped %llu + game %llu + backend %llu + discarded %llu", what,
          (unsigned long long)atomic_load(&M.owed), (unsigned long long)nog, (unsigned long long)game, (unsigned long long)back, (unsigned long long)disc);
    CHECK(why == back, "%s: backend reasons %llu != kept for the backend %llu", what, (unsigned long long)why, (unsigned long long)back);
    if (M.s.mode == VK_CSB_DEDUPE) CHECK(nog + game + back + disc == 0 && atomic_load(&M.owed) == 0, "%s: dedupe owed a barrier", what);
}

/* a race frame's compute: runs of 11-49 dispatches (the profile's D runs), 270 in all */
static void race_frame(uintptr_t cb, int prof, uint64_t sub) {
    static const int runs[] = {11, 15, 16, 20, 32, 49, 16, 11, 20, 15, 32, 33};
    int left = 270;
    for (int k = 0; left > 0; k++) {
        int n = runs[k % 12] < left ? runs[k % 12] : left;
        for (int i = 0; i < n; i++) ev_dispatch(cb, 0, 0, prof, sub);
        left -= n;
        ev_game(cb, 4);   /* a pass between runs */
    }
}

/* ---- random sweeps (single thread) ---- */
static void sweep(int mode, int rounds, int ncb, int presenter, verdict *tot, int *pairs) {
    uint64_t sub = 1; uintptr_t w = 1;
    model_reset(mode);
    for (int cb = 1; cb <= ncb; cb++) ev_begin((uintptr_t)cb);
    int prof = (int)rnd_below(2);
    for (int i = 0; i < rounds; i++) {
        uint32_t r = rnd_below(100);
        if (r < 45) {   /* a run of dispatches with what games and the backend put between them */
            int n = 1 + (int)rnd_below(12);
            for (int k = 0; k < n; k++) {
                uint32_t q = rnd_below(100);
                if (q < 6) ev_game(w, 1);
                else if (q < 9) ev_game(w, 2);
                else if (q < 11) ev_game(w, 3);
                else if (q < 13) ev_game(w, 5);
                else if (q < 16) ev_barrier(w);
                else if (q < 20) ev_game(w, 0);
                else if (q < 22 && presenter) ev_cmd(w);   /* the presenter between two of the walker's events */
                else if (q < 23) sub++;
                ev_dispatch(w, rnd_below(100) < 8, rnd_below(100) < 10 ? 1 + (int)rnd_below(2) : 0, prof, sub);
                (*pairs)++;
            }
        } else if (r < 55) ev_game(w, (int)rnd_below(6));
        else if (r < 75) {   /* another command buffer (the pre buffer, a worker) or, as the presenter, the walker's */
            uintptr_t cb = (uintptr_t)(1 + rnd_below((uint32_t)ncb));
            if (cb == w && !presenter) cb = cb % (uintptr_t)ncb + 1;
            if (cb == w && !presenter) continue;
            uint32_t q = rnd_below(3);
            if (q == 0) ev_cmd(cb); else if (q == 1) ev_barrier(cb); else ev_ts(cb);
        } else if (r < 77) {   /* a command buffer ends and a new recording of it begins */
            uintptr_t cb = (uintptr_t)(1 + rnd_below((uint32_t)ncb));
            ev_end(cb); ev_begin(cb);
        } else if (r < 80) {   /* the walker's buffer ends and the walker goes on in another (or the same) one */
            uintptr_t n = (uintptr_t)(1 + rnd_below((uint32_t)ncb));
            ev_end(w); if (n == w) ev_begin(n); else if (!M.open[n]) ev_begin(n);
            w = n;
        } else if (r < 83) sub++;
        else ev_ts(w);
    }
    for (int cb = 1; cb <= ncb; cb++) ev_end((uintptr_t)cb);
    verdict v = check_all(mode);
    tot->violations += v.violations; tot->drops += v.drops; tot->keeps_expected_drop += v.keeps_expected_drop;
    tot->extra_bars += v.extra_bars; tot->mismatched += v.mismatched; tot->adjacent_bars += v.adjacent_bars;
}

/* ---- threads ---- */
typedef struct { int role; uint64_t seed; int iters; } targ;
static _Atomic uintptr_t g_walker_cb;   /* walker 0's current command buffer, for the presenter */
static void lock(uintptr_t cb) { pthread_mutex_lock(&g_mu[cb]); }
static void unlock(uintptr_t cb) { pthread_mutex_unlock(&g_mu[cb]); }
static uint64_t trnd(uint64_t *s) { *s ^= *s >> 12; *s ^= *s << 25; *s ^= *s >> 27; return *s * 0x2545F4914F6CDD1Dull; }
static void *thread_main(void *p) {
    targ *a = p; uint64_t s = a->seed, sub = 1;
    if (a->role <= 1) {   /* walkers: walker 0 on buffers 1-2 (moving between them), walker 1 on 3 */
        uintptr_t w = a->role == 0 ? 1 : 3;
        for (int i = 0; i < a->iters; i++) {
            uint64_t r = trnd(&s) % 100;
            lock(w);
            if (r < 60) ev_dispatch(w, trnd(&s) % 100 < 5, trnd(&s) % 100 < 8 ? 1 + (int)(trnd(&s) % 2) : 0, (int)(trnd(&s) % 2), sub);
            else if (r < 80) ev_game(w, (int)(trnd(&s) % 6));
            else if (r < 85) ev_barrier(w);
            else if (r < 88) sub++;
            else if (r < 90 && a->role == 0) {   /* to the other buffer */
                uintptr_t n = w == 1 ? 2 : 1;
                ev_end(w); unlock(w); lock(n); ev_begin(n); atomic_store(&g_walker_cb, n); w = n;
            } else if (r < 90) { ev_end(w); ev_begin(w); }
            unlock(w);
        }
    } else if (a->role == 2) {   /* the presenter: into the walker's buffer, between its events */
        for (int i = 0; i < a->iters; i++) {
            uintptr_t w = atomic_load(&g_walker_cb);
            lock(w);
            if (M.open[w]) { uint64_t r = trnd(&s) % 3; if (r == 0) ev_cmd(w); else if (r == 1) ev_barrier(w); else { ev_barrier(w); ev_cmd(w); ev_barrier(w); } }
            unlock(w);
        }
    } else {   /* workers: their own buffers (secondaries), lots of commands, a barrier now and then, new recordings */
        uintptr_t own = (uintptr_t)(a->role == 3 ? 4 : 5);
        for (int i = 0; i < a->iters; i++) {
            uint64_t r = trnd(&s) % 100;
            lock(own);
            if (r < 80) ev_cmd(own); else if (r < 95) ev_barrier(own); else { ev_end(own); ev_begin(own); }
            unlock(own);
        }
    }
    return NULL;
}
static void threads(int mode, int iters, verdict *v) {
    model_reset(mode);
    for (uintptr_t cb = 1; cb <= 5; cb++) if (cb != 2) ev_begin(cb);
    atomic_store(&g_walker_cb, 1);
    pthread_t th[5]; targ a[5];
    for (int i = 0; i < 5; i++) { a[i] = (targ){i, 0x9E3779B97F4A7C15ull * (uint64_t)(i + 1) + (uint64_t)mode, iters}; pthread_create(&th[i], NULL, thread_main, &a[i]); }
    for (int i = 0; i < 5; i++) pthread_join(th[i], NULL);
    for (uintptr_t cb = 1; cb <= 5; cb++) if (M.open[cb]) ev_end(cb);
    *v = check_all(mode);
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 400;
    for (int i = 0; i <= NCB; i++) pthread_mutex_init(&g_mu[i], NULL);

    item_begin(); {   /* T21.1 */
        CHECK(vk_csb_switch("dedupe") == VK_CSB_DEDUPE && vk_csb_switch("nvn") == VK_CSB_NVN, "dedupe / nvn");
        const char *off[] = {NULL, "", "0", "1", "Dedupe", "NVN", "nvn ", " dedupe", "dedup", "off"};
        for (size_t i = 0; i < sizeof off / sizeof *off; i++) CHECK(vk_csb_switch(off[i]) == VK_CSB_OFF, "'%s' is not off", off[i] ? off[i] : "(unset)");
        CHECK(!strcmp(vk_csb_mode_name(VK_CSB_NVN), "nvn") && !strcmp(vk_csb_mode_name(VK_CSB_DEDUPE), "dedupe") && !strcmp(vk_csb_mode_name(0), "off"), "names");
    } item_end("T21.1", "TOTK_OHOS_CS_BARRIER: dedupe and nvn exactly, anything else off");

    item_begin(); {   /* T21.2 */
        static const uint32_t state[] = {OP_BEGIN, OP_JUMP, OP_CALL, OP_END, OP_UPDATE_UB, OP_SET_RT, OP_VIEWPORTS, OP_SCISSOR, OP_DEPTH_RANGE,
            OP_BIND_PROGRAM, OP_BIND_STATE, OP_BIND_VATTR, OP_BIND_VSTREAM, OP_BIND_VBUF, OP_BIND_UBO, OP_BIND_SSBO, OP_BIND_TEX, OP_BIND_SAMP,
            OP_BIND_IMG, OP_STENCIL, OP_POLY_OFFSET, OP_SET_TEX_POOL, OP_SET_SAMP_POOL, OP_COPY_STRIDE, OP_BLEND_COLOR, OP_DEPTH_CLAMP,
            OP_RENDER_ENABLE, OP_RASTER_DISCARD, OP_ALPHA_REF, OP_PUSH_CONST, OP_DISPATCH};
        static const uint32_t other[] = {OP_SIGNAL_EVENT, OP_WAIT_EVENT, OP_REPORT_COUNTER, OP_RESET_COUNTER, OP_COPY_B2B, OP_FILL_B, OP_COPY_B2T,
            OP_COPY_T2B, OP_COPY_T2T, OP_CLEAR_TEX, OP_CLEAR_COLOR, OP_CLEAR_DS, OP_DRAW, OP_DRAW_IDX, OP_RENDER_COND, OP_TF_BIND, OP_TF_STATE};
        int seen[OP_COUNT_] = {0};
        for (size_t i = 0; i < sizeof state / sizeof *state; i++) { CHECK(vk_csb_op_kind(state[i]) == VK_CSB_OP_STATE, "op %u is not state", state[i]); seen[state[i]]++; }
        for (size_t i = 0; i < sizeof other / sizeof *other; i++) { CHECK(vk_csb_op_kind(other[i]) == VK_CSB_OP_OTHER, "op %u is not other", other[i]); seen[other[i]]++; }
        CHECK(vk_csb_op_kind(OP_BARRIER) == VK_CSB_OP_BARRIER, "OP_BARRIER"); seen[OP_BARRIER]++;
        for (int op = 0; op < OP_COUNT_; op++) CHECK(seen[op] == 1, "op %d is in %d of this test's lists (every op exactly once)", op, seen[op]);
        CHECK(vk_csb_op_kind(OP_COUNT_) == VK_CSB_OP_OTHER && vk_csb_op_kind(OP_COUNT_ + 7) == VK_CSB_OP_OTHER && vk_csb_op_kind(0xffffffffu) == VK_CSB_OP_OTHER, "past OP_COUNT_");
    } item_end("T21.2", "the walker's ops: state, the game's barrier, everything else (and anything new) other");

    item_begin(); {   /* T21.3 */
        for (int prof = 0; prof < 2; prof++) {
            model_reset(VK_CSB_DEDUPE); ev_begin(1);
            race_frame(1, prof, 1); ev_end(1);
            verdict v = check_all(VK_CSB_DEDUPE);
            CHECK(!v.violations && !v.mismatched && !v.extra_bars && !v.adjacent_bars, "prof %d: violations %ld mismatched %ld extra %ld adjacent barriers %ld", prof, v.violations, v.mismatched, v.extra_bars, v.adjacent_bars);
            long ref = 0; for (int i = 0; i < M.ref[1].n; i++) ref += M.ref[1].e[i].kind == K_BAR;
            /* 270 dispatches: today 540 barriers + 12 pass ends. Duplicates: the 258 pairs inside the 12 runs share one, and
               runs 2-12 begin right after the previous pass's end barrier: 283 recorded = the first + 270 + 12 */
            CHECK(ref == 552 && count_bars() == 283 && cnt(VK_CSB_N_DUP) == 258 + 11, "prof %d: today %ld barriers, now %ld, duplicates %llu", prof, ref, count_bars(), (unsigned long long)cnt(VK_CSB_N_DUP));
            for (int i = 1; i < M.neu[1].n; i++) if (M.neu[1].e[i].kind == K_DISP) {   /* one barrier, nothing else but timestamps, before each dispatch */
                int bars = 0; for (int j = i - 1; j >= 0 && !is_action(M.neu[1].e[j].kind); j--) bars += M.neu[1].e[j].kind == K_BAR;
                CHECK(bars == 1, "prof %d: %d barriers before the dispatch at %d", prof, bars, i);
            }
            check_counts(prof ? "T21.3 profiled" : "T21.3");
        }
    } item_end("T21.3", "dedupe, a race frame (270 dispatches in runs of 11-49): one barrier between dispatches instead of two, orderings kept");

    item_begin(); {   /* T21.4 */
        model_reset(VK_CSB_NVN); ev_begin(1);
        race_frame(1, 1, 1); ev_end(1);
        verdict v = check_all(VK_CSB_NVN);
        CHECK(!v.violations && !v.mismatched && !v.extra_bars && !v.keeps_expected_drop && v.drops == 258, "frame: violations %ld mismatched %ld extra %ld kept %ld drops %ld", v.violations, v.mismatched, v.extra_bars, v.keeps_expected_drop, v.drops);
        CHECK(cnt(VK_CSB_N_NOGAME) == 258 && cnt(VK_CSB_N_GAME) == 0 && cnt(VK_CSB_N_WHY + VK_CSB_WHY_OP) == 12, "frame: dropped %llu game %llu ops %llu", (unsigned long long)cnt(VK_CSB_N_NOGAME), (unsigned long long)cnt(VK_CSB_N_GAME), (unsigned long long)cnt(VK_CSB_N_WHY + VK_CSB_WHY_OP));
        check_counts("T21.4 frame");
        /* each thing between two dispatches, alone: the barrier stays, counted where it belongs */
        struct { const char *what; int k; int counter; } cases[] = {
            {"the game's barrier", 1, VK_CSB_N_GAME}, {"an event", 2, VK_CSB_N_WHY + VK_CSB_WHY_OP}, {"a copy", 3, VK_CSB_N_WHY + VK_CSB_WHY_OP},
            {"a draw", 4, VK_CSB_N_WHY + VK_CSB_WHY_OP}, {"a uniform update on the GPU", 5, VK_CSB_N_WHY + VK_CSB_WHY_CALL},
            {"another path's vk_barrier_all", 6, VK_CSB_N_WHY + VK_CSB_WHY_CALL}, {"the presenter's command", 7, VK_CSB_N_WHY + VK_CSB_WHY_CMD},
            {"a new game submission", 8, VK_CSB_N_WHY + VK_CSB_WHY_SUBMIT}, {"a spill dispatch next", 9, VK_CSB_N_WHY + VK_CSB_WHY_DISPATCH},
            {"an indirect dispatch next", 10, VK_CSB_N_WHY + VK_CSB_WHY_CMD}, {"a uniform flush in the next dispatch", 11, VK_CSB_N_WHY + VK_CSB_WHY_CALL},
            {"the command buffer's end", 12, VK_CSB_N_WHY + VK_CSB_WHY_END}, {"state ops only (dropped)", 13, VK_CSB_N_NOGAME}};
        for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
            model_reset(VK_CSB_NVN); ev_begin(1);
            ev_dispatch(1, 0, 0, 1, 1);
            int k = cases[c].k; uint64_t sub = 1;
            if (k <= 5) ev_game(1, k);
            else if (k == 6) ev_barrier(1);
            else if (k == 7) ev_cmd(1);
            else if (k == 8) sub = 2;
            else if (k == 12) { ev_end(1); ev_begin(1); }
            else if (k == 13) { ev_game(1, 0); ev_game(1, 0); }
            ev_dispatch(1, k == 9, k == 10 ? 2 : k == 11 ? 1 : 0, 1, sub);
            ev_end(1);
            verdict cv = check_all(VK_CSB_NVN);
            CHECK(!cv.violations && !cv.mismatched && !cv.extra_bars && !cv.keeps_expected_drop, "%s: violations %ld mismatched %ld extra %ld kept-but-droppable %ld", cases[c].what, cv.violations, cv.mismatched, cv.extra_bars, cv.keeps_expected_drop);
            /* the final end keeps the second dispatch's owed barrier (not owed after a spill dispatch) */
            CHECK(cnt(cases[c].counter) == (k == 12 ? 2u : 1u), "%s: its counter is %llu", cases[c].what, (unsigned long long)cnt(cases[c].counter));
            CHECK(cnt(VK_CSB_N_WHY + VK_CSB_WHY_END) == (uint64_t)(k != 9) + (k == 12), "%s: ends %llu", cases[c].what, (unsigned long long)cnt(VK_CSB_N_WHY + VK_CSB_WHY_END));
            CHECK(k == 13 ? cv.drops == 1 : cv.drops == 0, "%s: %ld drops", cases[c].what, cv.drops);
            check_counts(cases[c].what);
        }
    } item_end("T21.4", "nvn, the race frame: no barrier between dispatches in a row; each reason between two keeps it");

    item_begin(); {   /* T21.5 */
        verdict tot = {0}; int pairs = 0;
        for (int mode = VK_CSB_DEDUPE; mode <= VK_CSB_NVN; mode++)
            for (int i = 0; i < rounds; i++) {
                int ncb = 2 + (int)rnd_below(4);
                sweep(mode, 40 + (int)rnd_below(200), ncb, (int)rnd_below(2), &tot, &pairs);
                check_counts(mode == VK_CSB_NVN ? "T21.5 nvn" : "T21.5 dedupe");
                if (g_fail_item > 12) break;
            }
        CHECK(!tot.violations && !tot.mismatched && !tot.extra_bars && !tot.keeps_expected_drop, "violations %ld mismatched %ld extra %ld kept-but-droppable %ld", tot.violations, tot.mismatched, tot.extra_bars, tot.keeps_expected_drop);
        CHECK(tot.drops > 0, "nvn dropped nothing in %d dispatch pairs", pairs);
        printf("    T21.5: %d dispatches, nvn dropped %ld barriers between dispatches\n", pairs, tot.drops);
    } item_end("T21.5", "random sweeps (both modes): command buffers, a presenter, begin / end, submissions, every event: orderings and counts");

    item_begin(); {   /* T21.6 */
        for (int mode = VK_CSB_DEDUPE; mode <= VK_CSB_NVN; mode++) {
            verdict v; threads(mode, 20000, &v);
            CHECK(!v.violations && !v.mismatched && !v.extra_bars, "%s: violations %ld mismatched %ld extra %ld", vk_csb_mode_name(mode), v.violations, v.mismatched, v.extra_bars);
            check_counts(mode == VK_CSB_NVN ? "T21.6 nvn" : "T21.6 dedupe");
            if (mode == VK_CSB_NVN) { CHECK(cnt(VK_CSB_N_NOGAME) > 0, "nvn: nothing dropped"); printf("    T21.6 nvn: dropped %llu, kept for the game %llu, for the backend %llu, duplicates %llu\n",
                (unsigned long long)cnt(VK_CSB_N_NOGAME), (unsigned long long)cnt(VK_CSB_N_GAME), (unsigned long long)cnt(VK_CSB_N_BACKEND), (unsigned long long)cnt(VK_CSB_N_DUP)); }
        }
    } item_end("T21.6", "threads: two walkers, a presenter on the walker's buffer, two workers: orderings and counts");

    item_begin(); {   /* T21.7 */
        long found[3] = {0};   /* T21.5 is the baseline: the same events find nothing without the controls */
        for (int c = 0; c < 3; c++) {
            for (int i = 0; i < 60; i++) {
                int mode = c == 0 ? VK_CSB_DEDUPE : VK_CSB_NVN;
                uint64_t sub = 1; model_reset(mode);
                M.nc_untouched_cmd = c == 0; M.nc_no_ophook = c == 1; M.nc_ignore_needs = c == 2;
                ev_begin(1);
                for (int k = 0; k < 200; k++) {
                    uint32_t q = rnd_below(100);
                    if (q < 10) ev_game(1, 2); else if (q < 18) ev_cmd(1); else if (q < 22) ev_game(1, 0);
                    ev_dispatch(1, rnd_below(100) < 15, 0, 0, sub);
                }
                ev_end(1);
                verdict v = check_all(mode); found[c] += v.violations;
            }
            M.nc_untouched_cmd = M.nc_no_ophook = M.nc_ignore_needs = 0;
        }
        CHECK(found[0] > 0, "a command without vk_csb_touch was not caught");
        CHECK(found[1] > 0, "nvn without the walker's op hook was not caught");
        CHECK(found[2] > 0, "the gate without the dispatch's needs was not caught");
        printf("    T21.7: lost orderings found: untouched command %ld, no op hook %ld, needs ignored %ld\n", found[0], found[1], found[2]);
    } item_end("T21.7", "negative controls: an untouched command, no op hook, needs ignored: each loses orderings the check finds");

    item_begin(); {   /* T21.8 */
        model_reset(VK_CSB_NVN);
        uint64_t vals[VK_CSB_N_] = {0};
        vals[VK_CSB_N_RECORDED] = 153000; vals[VK_CSB_N_DUP] = 40500; vals[VK_CSB_N_NOGAME] = 1200; vals[VK_CSB_N_GAME] = 30000;
        vals[VK_CSB_N_BACKEND] = 9000; vals[VK_CSB_N_WHY + VK_CSB_WHY_CMD] = 8000; vals[VK_CSB_N_WHY + VK_CSB_WHY_CALL] = 500;
        vals[VK_CSB_N_WHY + VK_CSB_WHY_OP] = 300; vals[VK_CSB_N_WHY + VK_CSB_WHY_SUBMIT] = 100; vals[VK_CSB_N_WHY + VK_CSB_WHY_DISPATCH] = 60;
        vals[VK_CSB_N_WHY + VK_CSB_WHY_END] = 40; vals[VK_CSB_N_DISCARDED] = 0;
        for (int i = 0; i < VK_CSB_N_; i++) atomic_store(&M.s.n[i], vals[i]);
        char line[768]; int n = vk_csb_report_line(&M.s, line, sizeof line, 6000, 300);
        const char *want = "[cs-barrier] mode nvn: full barriers recorded 153000, dropped as duplicates 40500, dropped (no game barrier) 1200, "
                           "kept for game barriers 30000, kept for backend reasons 9000 (last 300 presents to frame 6000; a frame: recorded 510.0, dropped 139.0; "
                           "backend: commands 8000, barrier calls 500, game ops 300, submissions 100, dispatch needs 60, ends 40; discarded 0)";
        CHECK(n > 0 && n < (int)sizeof line && !strcmp(line, want), "line:\n      %s\n    want:\n      %s", line, want);
        for (int i = 0; i < VK_CSB_N_; i++) CHECK(atomic_load(&M.s.n[i]) == 0, "count %d not reset", i);
        M.s.mode = VK_CSB_DEDUPE; vk_csb_report_line(&M.s, line, sizeof line, 300, 300);
        const char *pre = "[cs-barrier] mode dedupe: full barriers recorded 0, dropped as duplicates 0, dropped (no game barrier) 0, kept for game barriers 0, kept for backend reasons 0 (";
        CHECK(!strncmp(line, pre, strlen(pre)), "dedupe line: %s", line);
    } item_end("T21.8", "the [cs-barrier] line: text and reset");

    return finish();
}
