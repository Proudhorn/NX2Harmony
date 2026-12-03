/* P6 A1 host self-test: the fake backend, the scenarios (docs/design/P6-A1-async-lq.md 14.1 T1-T18, 19.5 T19-T21, 20 T22-T23
   and the new T16: command copies released by the game's reuse of control memory while still logged or stopped) and the comparison.
   Every handle is a real recording copy (hle_nvn.c's flatten_recording, lifted with the copy index and the release path).
   Every scenario is a script of game calls (G_*) run in a child process per mode: the reference (the synchronous replay
   with logical queues, as nvnQueueSubmitCommands & co. call lq_submit / lq_queue_fence / lq_cpu_signal / lq_force on the
   game thread; TOTK_OHOS_MKW_LQ_LATEFIX=1, the wrap A1 fixes), A1 (TOTK_OHOS_MKW_ASYNC=1, lag 0 or 1) and lockstep (=2).
   A child writes what the backend received (X: walks, draws, waits passed, stops, signals encoded, slot commits, presents,
   registrations), the Vulkan value of every fence (F), the logical event values (L), the logical-queue counters (Q), and
   for some scenarios the event memory (E) and its own checks (K); the parent compares X/F/L/Q (and E) of each mode with
   the reference and wants every K to be 1. A watchdog (alarm) fails a run that hangs. */
#define NEV 16
static volatile uint32_t g_ev[NEV];
static queue_t g_q[8];
static sync_t g_s[256];
static win_t g_win;
static int evi(volatile uint32_t *v) { return (int)(v - g_ev); }

/* ---- the exec log ---- */
static pthread_mutex_t g_x_mu = PTHREAD_MUTEX_INITIALIZER; static char *g_x; static size_t g_xn, g_xcap; static unsigned g_xlines;
static void xlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void xlog(const char *fmt, ...) {
    char b[128]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof b, fmt, a); va_end(a);
    pthread_mutex_lock(&g_x_mu);
    if (g_xn + (size_t)n + 2 > g_xcap) { g_xcap = (g_xn + (size_t)n + 2) * 2; g_x = realloc(g_x, g_xcap); }
    memcpy(g_x + g_xn, b, (size_t)n); g_xn += (size_t)n; g_x[g_xn++] = '\n'; g_x[g_xn] = 0; g_xlines++;
    pthread_mutex_unlock(&g_x_mu);
}
static unsigned x_lines(void) { pthread_mutex_lock(&g_x_mu); unsigned n = g_xlines; pthread_mutex_unlock(&g_x_mu); return n; }
static int x_find(const char *line) {   /* the line number of the first exact line (-1) */
    pthread_mutex_lock(&g_x_mu);
    int at = -1, k = 0; size_t L = strlen(line);
    for (const char *p = g_x; p && *p; k++) { const char *e = strchr(p, '\n'); if ((size_t)(e - p) == L && !memcmp(p, line, L)) { at = k; break; } p = e + 1; }
    pthread_mutex_unlock(&g_x_mu);
    return at;
}
static uint64_t g_rel_serial[256]; static unsigned g_rel_at[256]; static int g_nrel;   /* texture releases and the exec line count then */

/* ---- the fake backend: one walker at a time, slots, a GPU ---- */
static pthread_mutex_t g_walk_mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { volatile uint32_t *val; uint32_t mode, v; } fpost;
static fpost g_cur[4096]; static int g_ncur;
typedef struct fslot { uint64_t value; int n; struct fslot *next; fpost p[]; } fslot;
static pthread_mutex_t g_gpu_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_gpu_cv = PTHREAD_COND_INITIALIZER;
static fslot *g_sq_head, *g_sq_tail; static uint64_t g_committed, g_done, g_target;
static int g_gpu_mode;   /* 0 lands at the commit (the reference), 1 lazy (a slot completes when something waits for it), 2 random delays */
static int g_gpu_stall; static unsigned g_gpu_seed = 1;
static void land(const fslot *s) {   /* apply_posts */
    for (int i = 0; i < s->n; i++) {
        const fpost *o = &s->p[i];
        if (nvn_a1_post_land(o->val, o->mode, o->v, s->value) >= 0) continue;
        uint32_t *p = (uint32_t *)(uintptr_t)o->val;
        __atomic_store_n(p, o->mode == NVN_EVENT_SIGNAL_MODE_ADD ? __atomic_load_n(p, __ATOMIC_RELAXED) + o->v : o->v, __ATOMIC_RELAXED);
    }
}
static void *gpu_thread(void *u) {
    (void)u;
    for (;;) {
        pthread_mutex_lock(&g_gpu_mu);
        while (!g_sq_head || g_gpu_stall || (g_gpu_mode == 1 && g_sq_head->value > g_target)) pthread_cond_wait(&g_gpu_cv, &g_gpu_mu);
        fslot *s = g_sq_head; g_sq_head = s->next; if (!g_sq_head) g_sq_tail = NULL;
        unsigned r = g_gpu_seed = g_gpu_seed * 1103515245u + 12345u;
        pthread_mutex_unlock(&g_gpu_mu);
        if (g_gpu_mode == 2 && (r >> 16) % 4 == 0) usleep((r >> 8) % 400);
        land(s);
        pthread_mutex_lock(&g_gpu_mu); g_done = s->value; pthread_cond_broadcast(&g_gpu_cv); pthread_mutex_unlock(&g_gpu_mu);
        free(s);
    }
    return NULL;
}
uint64_t mtl_last_fence(void) { pthread_mutex_lock(&g_gpu_mu); uint64_t v = g_committed; pthread_mutex_unlock(&g_gpu_mu); return v; }
int mtl_wait(uint64_t f, uint64_t timeout) {
    pthread_mutex_lock(&g_gpu_mu);
    int ok = g_done >= f;
    if (!ok && timeout) {
        if (f > g_target) { g_target = f; pthread_cond_broadcast(&g_gpu_cv); }
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
        uint64_t ns = (uint64_t)dl.tv_nsec + (timeout > 3600000000000ull ? 3600000000000ull : timeout); dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
        while (g_done < f) if (pthread_cond_timedwait(&g_gpu_cv, &g_gpu_mu, &dl)) break;
        ok = g_done >= f;
    }
    pthread_mutex_unlock(&g_gpu_mu);
    return ok;
}
void mtl_drain(void) { mtl_wait(mtl_last_fence(), 3600000000000ull); }
void mtl_finish(void) { mtl_drain(); }
/* the walk gate (T22, T23): with A1 (=1) a scenario holds the translation thread at its next walk while the game goes on,
   as a translation thread busy with pipelines did on the phone (S3 boot frames 160-171: 450-990 ms of recording a frame) */
static pthread_mutex_t g_gate_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_gate_cv = PTHREAD_COND_INITIALIZER; static int g_gate;
static void gate_close(void) { if (atomic_load(&g_a1_state) != 1) return; pthread_mutex_lock(&g_gate_mu); g_gate = 1; pthread_mutex_unlock(&g_gate_mu); }   /* not lockstep: it waits for each operation */
static void gate_open(void) { pthread_mutex_lock(&g_gate_mu); g_gate = 0; pthread_cond_broadcast(&g_gate_cv); pthread_mutex_unlock(&g_gate_mu); }
void mtl_sub_begin(void) {
    pthread_mutex_lock(&g_gate_mu); while (g_gate) pthread_cond_wait(&g_gate_cv, &g_gate_mu); pthread_mutex_unlock(&g_gate_mu);
    pthread_mutex_lock(&g_walk_mu); g_ncur = 0; xlog("B");
}
uint64_t mtl_sub_commit(void) {
    fslot *s = malloc(sizeof *s + (size_t)g_ncur * sizeof(fpost)); s->n = g_ncur; s->next = NULL; memcpy(s->p, g_cur, (size_t)g_ncur * sizeof(fpost));
    pthread_mutex_lock(&g_gpu_mu);
    uint64_t v = s->value = ++g_committed;   /* (the GPU thread may free s once it is queued) */
    if (g_gpu_mode) { if (g_sq_tail) g_sq_tail->next = s; else g_sq_head = s; g_sq_tail = s; pthread_cond_broadcast(&g_gpu_cv); }
    pthread_mutex_unlock(&g_gpu_mu);
    xlog("C%llu", (unsigned long long)v);
    if (!g_gpu_mode) { land(s); pthread_mutex_lock(&g_gpu_mu); g_done = v; pthread_cond_broadcast(&g_gpu_cv); pthread_mutex_unlock(&g_gpu_mu); free(s); }
    pthread_mutex_unlock(&g_walk_mu);
    return v;
}
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void mtl_exec_rest(const uint64_t *h, int n) { (void)h; (void)n; }
static int g_park, g_park_n; static const uint8_t *g_park_stack[18];
void mtl_exec(const uint8_t *p) {   /* nvn_vk.c mtl_exec_impl's control flow for the ops the logical queues meet */
    for (;;) {
        op_hdr h; memcpy(&h, p, sizeof h);
        if (h.size < 8 || (h.size & 7) || h.op >= OP_COUNT_) die("corrupt record at %p: op %u size %u", (const void *)p, h.op, h.size);
        const uint8_t *a = p + 8, *next = p + h.size;
        switch (h.op) {
        case OP_END: return;
        case OP_JUMP: memcpy(&next, a, 8); break;
        case OP_CALL: { const uint8_t *t; memcpy(&t, a, 8); mtl_exec(t); if (g_park) { if (g_park_n < 18) g_park_stack[g_park_n++] = next; return; } break; }
        case OP_WAIT_EVENT: {
            volatile uint32_t *val; uint32_t m, v; memcpy(&val, a, 8); memcpy(&m, a + 8, 4); memcpy(&v, a + 12, 4);
            if (!nvn_event_wait_ready(p, val, m, v)) { g_park = 1; g_park_n = 0; g_park_stack[g_park_n++] = p; xlog("P%d%s%u", evi(val), m == NVN_EVENT_WAIT_MODE_EQUAL ? "==" : ">=", v); return; }
            xlog("W%d%s%u", evi(val), m == NVN_EVENT_WAIT_MODE_EQUAL ? "==" : ">=", v);
            break;
        }
        case OP_SIGNAL_EVENT: {
            volatile uint32_t *val; uint32_t m, v; memcpy(&val, a, 8); memcpy(&m, a + 8, 4); memcpy(&v, a + 12, 4);
            if (g_ncur < 4096) g_cur[g_ncur++] = (fpost){val, m, v};
            nvn_event_encoded(val, m, v);
            xlog("S%d%s%u", evi(val), m == NVN_EVENT_SIGNAL_MODE_ADD ? "+=" : "=", v);
            break;
        }
        case OP_DRAW: { uint64_t id; memcpy(&id, a, 8); xlog("D%llu", (unsigned long long)id); break; }
        case OP_BIND_TEX: { int32_t first; uint64_t h0; memcpy(&first, a + 4, 4); memcpy(&h0, a + offsetof(p_bind_handles, h), 8); xlog("H%d:%llu", first, (unsigned long long)h0); break; }
        default: break;
        }
        p = next;
    }
}
int mtl_exec_cont(const uint8_t **pc, int *n) {   /* nvn_vk.c */
    for (int i = 0; i < *n; i++) {
        g_park = 0; mtl_exec(pc[i]);
        if (g_park) {
            const uint8_t *nc[18]; int k = 0;
            for (int j = 0; j < g_park_n && k < 18; j++) nc[k++] = g_park_stack[j];
            for (int j = i + 1; j < *n && k < 18; j++) nc[k++] = pc[j];
            for (int j = 0; j < k; j++) pc[j] = nc[j];
            *n = k; g_park = 0; return 1;
        }
    }
    *n = 0; return 0;
}
/* uniform captures: a fake with a magic, so a use after the release (or a double release) stops the run */
typedef struct { uint32_t magic; } fcap;
static _Atomic int g_caps_live, g_cap_uses;
void *mtl_sub_capture_ubos_hold(const uint64_t *h, int n) { (void)h; (void)n; fcap *c = malloc(sizeof *c); c->magic = 0xCA9u; atomic_fetch_add(&g_caps_live, 1); return c; }
void mtl_sub_snapshot_ubos_hold(const uint64_t *h, int n, void *cap) { (void)h; (void)n; if (((fcap *)cap)->magic != 0xCA9u) die("capture used after its release"); atomic_fetch_add(&g_cap_uses, 1); }
void mtl_ucap_release(void *cap) { fcap *c = cap; if (c->magic != 0xCA9u) die("capture released twice"); c->magic = 0; free(c); atomic_fetch_sub(&g_caps_live, 1); }
uint64_t mtl_ucap_bytes(const void *cap) { (void)cap; return 4096; }
void mtl_sub_snapshot_ubos_cap(const uint64_t *h, int n, void *cap) { (void)h; (void)n; if (cap) mtl_ucap_release(cap); }
void mtl_reg_tex(int tid, const tex_t *t, const view_t *v) { (void)v; xlog("T%d:%llu", tid, t ? (unsigned long long)t->serial : 0ull); }
void mtl_reg_samp(int sid, const samp_par *sp) { (void)sp; xlog("M%d", sid); }
void mtl_tex_release(tex_t *t) { pthread_mutex_lock(&g_x_mu); if (g_nrel < 256) { g_rel_serial[g_nrel] = t->serial; g_rel_at[g_nrel++] = g_xlines; } pthread_mutex_unlock(&g_x_mu); }
void live_del_x(const tex_t *o) { (void)o; }
/* nvn_vk.c's gpu_stat_draws (the walker's draw count): T27 gives each present's frame its draws (the walk of that frame
   counted them by the time the translation thread applies the present); 0 in every other scenario */
static _Atomic uint64_t g_t27_draws; static uint32_t g_t27_sched[512];
uint64_t gpu_stat_draws(void) { return atomic_load(&g_t27_draws); }
static void present_exec(win_t *o, int idx, double period, const int crop[4], uint64_t frame) {
    (void)period; (void)crop;
    if (frame < 512) atomic_fetch_add(&g_t27_draws, g_t27_sched[frame]);
    xlog("R%d", idx);
    if (idx >= 0 && idx < 4) o->ticket[idx] = mtl_last_fence() + 1;
}

/* ---- recordings: OP_BEGIN ... OP_END, made into recording copies by hle_nvn.c's flatten_recording (EndRecording) ---- */
typedef struct { uint8_t *b; size_t n, cap; } recb;
static void rb_put(recb *r, uint32_t op, const void *pl, uint32_t pn) {
    if (!r->n && op != OP_BEGIN) rb_put(r, OP_BEGIN, NULL, 0);
    uint32_t size = (8 + pn + 7) & ~7u;
    if (r->n + size > r->cap) { r->cap = (r->n + size) * 2 + 64; r->b = realloc(r->b, r->cap); }
    op_hdr h = {op, size}; memcpy(r->b + r->n, &h, 8); memset(r->b + r->n + 8, 0, size - 8); if (pn) memcpy(r->b + r->n + 8, pl, pn); r->n += size;
}
static void r_ev(recb *r, uint32_t op, int e, uint32_t mode, uint32_t v) { uint8_t pl[16]; volatile uint32_t *p = &g_ev[e]; memcpy(pl, &p, 8); memcpy(pl + 8, &mode, 4); memcpy(pl + 12, &v, 4); rb_put(r, op, pl, 16); }
#define R_WAIT(r, e, v) r_ev(r, OP_WAIT_EVENT, e, NVN_EVENT_WAIT_MODE_GEQUAL_WRAP, v)
#define R_WAITEQ(r, e, v) r_ev(r, OP_WAIT_EVENT, e, NVN_EVENT_WAIT_MODE_EQUAL, v)
#define R_SIG(r, e, v) r_ev(r, OP_SIGNAL_EVENT, e, NVN_EVENT_SIGNAL_MODE_WRITE, v)
#define R_ADD(r, e, v) r_ev(r, OP_SIGNAL_EVENT, e, NVN_EVENT_SIGNAL_MODE_ADD, v)
static void R_DRAW(recb *r, uint64_t id) { rb_put(r, OP_DRAW, &id, 8); }
static void R_CALL(recb *r, const uint8_t *t) { rb_put(r, OP_CALL, &t, 8); }
static uint8_t *R_END(recb *r) {   /* the handle: a copy as nvnCommandBufferEndRecording makes it (prefix, serial); kept unless a test releases it */
    rb_put(r, OP_END, NULL, 0);
    uint8_t *copy = flatten_recording(r->b);
    free(r->b); r->b = NULL; r->n = r->cap = 0;
    return copy;
}
/* rec("d1 w0>=1 s1=3 a1+2 e0==5 d2"): draws, waits (>= wraps, ==), signals (=, +=) */
static uint8_t *rec(const char *spec) {
    recb r = {0};
    for (const char *p = spec; *p;) {
        while (*p == ' ') p++;
        if (!*p) break;
        char k = *p++; unsigned long a = strtoul(p, (char **)&p, 10);
        if (k == 'd') R_DRAW(&r, a);
        else if (k == 'w' || k == 'e') { p += 2; unsigned long v = strtoul(p, (char **)&p, 0); if (k == 'w') R_WAIT(&r, (int)a, (uint32_t)v); else R_WAITEQ(&r, (int)a, (uint32_t)v); }
        else if (k == 's') { p += 1; unsigned long v = strtoul(p, (char **)&p, 0); R_SIG(&r, (int)a, (uint32_t)v); }
        else if (k == 'a') { p += 2; unsigned long v = strtoul(p, (char **)&p, 0); R_ADD(&r, (int)a, (uint32_t)v); }
        else die("rec spec %s", spec);
    }
    return R_END(&r);
}

/* ---- the game's calls, per mode ---- */
static int g_mode;   /* 0 the reference (synchronous, logical queues), 1 A1 (TOTK_OHOS_MKW_ASYNC=1 or 2) */
static uint8_t g_used_syncs[256];
static void G_sub(int q, int n, uint8_t *const *recs) {   /* nvnQueueSubmitCommands */
    uint64_t h[16]; for (int i = 0; i < n; i++) h[i] = (uint64_t)(uintptr_t)recs[i];
    { uint64_t now = __atomic_add_fetch(&g_submits, 1, __ATOMIC_RELAXED); for (int i = 0; i < n; i++) copy_touch(h[i], now); }   /* a released handle dies here */
    if (g_mode) { a1_submit(&g_q[q], n, h, now_ns(), 0, g_frame + 1); return; }   /* A1 reads the deferred binds itself */
    if (atomic_load(&g_def_on) > 0) for (int i = 0; i < n; i++) resolve_deferred((const uint8_t *)(uintptr_t)h[i], 0);
    if (!(lq_on() && lq_submit(&g_q[q], n, h, now_ns(), 0, g_frame + 1, NULL))) submit_exec(n, h, NULL, now_ns(), 0, g_frame + 1, NULL);
}
static void G_sub1(int q, const char *spec) { uint8_t *r = rec(spec); G_sub(q, 1, &r); }
static void G_fence(int q, int s) {
    g_used_syncs[s] = 1;
    if (g_mode) { a1_fence(&g_q[q], (NVNsync *)&g_s[s]); return; }
    if (lq_queue_fence(&g_q[q], (NVNsync *)&g_s[s])) return;
    int tok; uint64_t v = fence_now(&tok); g_s[s].fenced = tok ? 5 : 1; g_s[s].fence = v;
}
static int G_wait(int s, uint64_t timeout) {   /* nvnSyncWait */
    sync_t *o = &g_s[s];
    if (g_mode && (o->fenced & 8)) { uint64_t w; int imm; return a1_sync_wait((const NVNsync *)o, timeout, &w, &imm); }
    if (g_mode) { if (!o->fenced) a1_unfenced(); } else if (!o->fenced && lq_any_held()) lq_force("SyncWait");
    if (!o->fenced) return 0;
    return mtl_wait(o->fence, timeout);
}
static void G_signal(int e, int add, uint32_t v) {   /* nvnEventSignal */
    if (g_mode) { a1_event_signal(&g_ev[e], add ? NVN_EVENT_SIGNAL_MODE_ADD : NVN_EVENT_SIGNAL_MODE_WRITE, v); return; }
    /* ev_signal + lq_cpu_signal, with the store under g_lq_mu: the synchronous path's pump thread checks memory every 250 us
       and could otherwise let a wait go between the store and lq_cpu_signal (time-driven, exception a): the reference stays
       deterministic */
    uint32_t *p = (uint32_t *)(uintptr_t)&g_ev[e];
    if (!lq_on()) { __atomic_store_n(p, add ? __atomic_load_n(p, __ATOMIC_RELAXED) + v : v, __ATOMIC_RELAXED); return; }
    pthread_mutex_lock(&g_lq_mu);
    __atomic_store_n(p, add ? __atomic_load_n(p, __ATOMIC_RELAXED) + v : v, __ATOMIC_RELAXED);
    g_ev_set_cpu = 1; ev_set_logical(&g_ev[e], *p); g_ev_set_cpu = 0; g_lq_stats[5]++;
    if (atomic_load(&g_lq_held)) lq_pump(0, "");
    pthread_mutex_unlock(&g_lq_mu);
}
static uint32_t G_get(int e) { if (g_mode) a1_event_read(&g_ev[e]); return __atomic_load_n((uint32_t *)(uintptr_t)&g_ev[e], __ATOMIC_RELAXED); }   /* nvnEventGetValue */
static void G_present(int idx) {
    int crop[4] = {0};
    if (g_mode) a1_present(&g_win, idx, 1 / 60.0, crop, g_frame + 1);
    else { lq_force("present"); present_exec(&g_win, idx, 1 / 60.0, crop, 0); }
    __atomic_add_fetch(&g_frame, 1, __ATOMIC_RELAXED);
}
static void G_acquire(int idx) { if (g_mode) a1_acquire_wait(&g_win, idx); }
static void G_finish(void) { if (g_mode) a1_finish(); else lq_force("QueueFinish"); mtl_finish(); }
static void G_reg(int id, uint64_t serial) { tex_t t; memset(&t, 0, sizeof t); t.serial = serial; if (g_mode) a1_reg_tex(id, &t, NULL); else mtl_reg_tex(id, &t, NULL); }
static void G_sampreg(int id) { samp_par p; memset(&p, 0, sizeof p); if (g_mode) a1_reg_samp(id, &p); else mtl_reg_samp(id, &p); }
static void G_texrel(uint64_t serial) { tex_t t; memset(&t, 0, sizeof t); t.serial = serial; if (g_mode) a1_texrel(&t); else { live_del_x(&t); mtl_tex_release(&t); } }
static void G_quiesce(void) { if (g_mode) a1_quiesce(); }

/* ---- checks inside a run ---- */
static FILE *g_out;
static int g_kfail;
#define K(name, cond) do { int k_ = !!(cond); fprintf(g_out, "K %s %d\n", name, k_); if (!k_) g_kfail++; } while (0)
static uint64_t lq_stat(int k) { pthread_mutex_lock(&g_lq_mu); uint64_t v = g_lq_stats[k]; pthread_mutex_unlock(&g_lq_mu); return v; }
static int g_cmp_mem;   /* the scenario's event memory is compared too */

/* ---- command buffers: control memory, the copy index, its reuse (hle_nvn.c's own release_copies / copy_drop) ---- */
static uint8_t g_ctl[8][4096] __attribute__((aligned(4096))); static size_t g_ctl_used[8];
static uint8_t *T_index(int cb, uint8_t *copy) {   /* EndRecording on command buffer cb: the copy lives until that control memory is added again */
    uintptr_t lo = (uintptr_t)&g_ctl[cb][0] + g_ctl_used[cb], hi = lo + 1; uint32_t token = 0; g_ctl_used[cb] = (g_ctl_used[cb] + 64) % sizeof g_ctl[cb];
    pthread_mutex_lock(&g_copy_mu);
    { copy_bucket *b = cbk_get(lo >> COPY_PAGE_SHIFT, 1);
      if (b->empty) { b->empty = 0; g_cbk_empty--; }
      if (b->n == b->cap) { b->cap = b->cap ? b->cap * 2 : 8; b->v = realloc(b->v, b->cap * sizeof *b->v); if (!b->v) die("copy table"); }
      b->v[b->n++] = (cmd_copy){lo, hi, copy, 0, (uint32_t)token}; g_ncopies++; }   /* nvnCommandBufferEndRecording's line (gen.py checks it is still there) */
    pthread_mutex_unlock(&g_copy_mu);
    return copy;
}
static uint8_t *T_record(int cb, const char *spec) { return T_index(cb, rec(spec)); }
static void T_add_control(int cb) { release_copies((uintptr_t)&g_ctl[cb][0], (uintptr_t)&g_ctl[cb][0] + sizeof g_ctl[cb]); g_ctl_used[cb] = 0; }   /* nvnCommandBufferAddControlMemory */
/* the copy marks (TOTK_COPY_TOKEN, on with A1 since the review of the S3 fix): the game reuses a command buffer's control
   memory without adding it again, its next EndRecording overwrites the mark of the copy recorded there; the sweep pin_step
   runs at the next submit_exec (pin_scan, on the translation thread with A1) drops that copy (copy_drop(…, 1)) */
static pthread_mutex_t g_lost_mu = PTHREAD_MUTEX_INITIALIZER; static uint8_t *g_lost[256]; static int g_nlost;
static void T_mark_lost(int cb, uint8_t *copy) {
    pthread_mutex_lock(&g_lost_mu); if (g_nlost < 256) g_lost[g_nlost++] = copy; pthread_mutex_unlock(&g_lost_mu);
    g_ctl_used[cb] = 0;   /* the next recording goes where this one's mark was */
}
static void t_token_sweep(void) {   /* pin_step -> pin_scan: copies whose mark is gone */
    pthread_mutex_lock(&g_lost_mu);
    if (g_nlost) {
        pthread_mutex_lock(&g_copy_mu);
        for (int k = 0; k < g_nlost; k++)
            for (size_t j = 0; j < g_cbk_cap; j++) { copy_bucket *b = &g_cbk[j]; if (!b->used) continue;
                for (uint32_t i = 0; i < b->n; i++) if (b->v[i].copy == g_lost[k]) { copy_drop(b, i, 1); j = g_cbk_cap; break; } }
        pthread_mutex_unlock(&g_copy_mu);
        g_nlost = 0;
    }
    pthread_mutex_unlock(&g_lost_mu);
}
static size_t retired_now(void) { pthread_mutex_lock(&g_copy_mu); size_t n = g_nretired; pthread_mutex_unlock(&g_copy_mu); return n; }
static uint64_t retired_total(void) { pthread_mutex_lock(&g_copy_mu); uint64_t n = g_retired_total; pthread_mutex_unlock(&g_copy_mu); return n; }

/* ---- the scenarios ---- */
static void t1(void) {   /* a CPU signal lets a stopped queue go on */
    G_sub1(0, "d1 w0>=1 d2"); G_sub1(0, "d3"); G_signal(0, 0, 1); G_sub1(1, "d4");
}
static void t2(void) {   /* the consumer submitted before the producer, on another queue */
    G_sub1(1, "d10 e1==1 d11"); G_sub1(0, "d20 s1=1 d21"); G_sub1(1, "d12");
    K("t2-not-forced", lq_stat(2) == 0 || g_mode);
}
static void t3(void) {   /* queues 3 and 4 wait for queue 6, which first waits for them (oot-a51) */
    G_sub1(3, "w6>=1 d31 s3=1 w7>=1 d32");
    G_sub1(4, "w6>=1 d41 s4=1 w7>=1 d42");
    G_sub1(6, "s6=1 w3>=1 w4>=1 d60 s7=1");
}
static void t4(void) {   /* the CPU pulses 1 -> 0 before the stopped queue reaches its wait (oot-a53): ev_seen_since */
    G_sub1(0, "d1 e0==5 d2"); G_sub1(0, "e1==1 d3");
    G_signal(1, 0, 1); G_signal(1, 0, 0); G_signal(0, 0, 5);
}
static void t5(void) {   /* EQUAL, and greater-or-equal across 2^32 */
    G_signal(2, 0, 0xFFFFFFF0u);
    G_sub1(0, "w2>=0xFFFFFFF8 d1"); G_sub1(1, "s2=4 d2");
    G_sub1(2, "e3==7 d3"); G_sub1(3, "s3=6 d4 s3=7 d5");
}
static void t6(void) {   /* ADD from the GPU and from the CPU */
    g_cmp_mem = 1;
    G_sub1(0, "a0+=2 d1 a0+=3"); G_fence(0, 0); G_wait(0, 3600000000000ull);
    G_signal(0, 1, 10); G_sub1(1, "w0>=15 d2 a0+=1"); G_fence(1, 1); G_wait(1, 3600000000000ull);
}
static void t7(void) {   /* a stopped wait let go by the word's memory alone (an external write) */
    G_sub1(0, "d1 e0==9 d2"); G_quiesce();   /* stopped there first (A1: applied), then the write */
    __atomic_store_n((uint32_t *)(uintptr_t)&g_ev[0], 9u, __ATOMIC_RELAXED);
    for (int i = 0; i < 400 && x_find("D2") < 0; i++) usleep(1000);
    K("t7-external-write-resumes", x_find("D2") >= 0);
    /* a late write-back is not an external write: 3 lands after the CPU set 0, the queue waits for == 3 */
    G_sub1(1, "s5=3 d3"); G_signal(5, 0, 0); G_sub1(2, "e5==3 d4");
    G_fence(1, 2); G_wait(2, 3600000000000ull);   /* the write-back of 3 has landed (over the CPU's 0 in A1) */
    usleep(3000);
    K("t7-late-write-back-not-external", x_find("D4") < 0);
}
static void t8(void) {   /* a fence behind stopped work */
    G_sub1(0, "d1 e0==1 d2"); G_fence(0, 0); G_sub1(1, "d3"); G_fence(1, 1);
    if (g_mode) { K("t8-poll-times-out", G_wait(0, 0) == 0); K("t8-poll-forced-nothing", x_find("D2") < 0); }
    K("t8-other-queue", G_wait(1, 3600000000000ull) == 1);
    K("t8-blocking-forces", G_wait(0, 3600000000000ull) == 1 && x_find("D2") >= 0);
}
static void t9(void) {   /* a texture finalized while stopped work still uses it */
    G_reg(5, 77); G_sub1(0, "d1 e0==1 d2"); G_texrel(77); G_sampreg(3); G_signal(0, 0, 1); G_quiesce();
}
static void t9_check(void) {
    int d2 = x_find("D2"); unsigned at = 0; int found = 0;
    pthread_mutex_lock(&g_x_mu); for (int i = 0; i < g_nrel; i++) if (g_rel_serial[i] == 77) { at = g_rel_at[i]; found = 1; } pthread_mutex_unlock(&g_x_mu);
    if (g_mode) K("t9-release-after-the-stopped-item", found && d2 >= 0 && at > (unsigned)d2);
}
static int g_frames = 30;
static void t10(void) {   /* Mario Kart World's handshake (S0-9 8245-8284): two event groups by frame parity, the CPU resets the other */
    g_cmp_mem = 1; g_syncB = (const NVNsync *)&g_s[15];
    for (int f = 0; f < g_frames; f++) {
        int X = f & 1, Y = 1 - X, ea = 4 * X, eb = 4 * X + 1;
        if (f >= 3) G_acquire(f % 3);
        if (f >= 2) fprintf(g_out, "E f%d g%d %u %u\n", f, X, G_get(ea), G_get(eb));   /* reset in f-1, used in f-2 */
        char b[256]; unsigned d = 100u * (unsigned)f;
        snprintf(b, sizeof b, "d%u", d + 1); G_sub1(1, b);
        snprintf(b, sizeof b, "d%u", d + 2); G_sub1(2, b);
        snprintf(b, sizeof b, "d%u w%d>=1 d%u s%d=1 w%d>=3 d%u s%d=3 w%d>=5 d%u s%d=5", d + 3, ea, d + 4, eb, ea, d + 5, eb, ea, d + 6, eb); G_sub1(1, b);
        snprintf(b, sizeof b, "d%u s%d=1 w%d>=1 d%u s%d=3 w%d>=3 d%u s%d=5 w%d>=5 d%u", d + 7, ea, eb, d + 8, ea, eb, d + 9, ea, eb, d + 10); G_sub1(0, b);
        G_signal(4 * Y, 0, 0); G_signal(4 * Y + 1, 0, 0);
        G_fence(0, 15); G_present(f % 3);
        G_wait(15, 3600000000000ull);
    }
}
static void t11(void) {   /* the present after its submits; the acquire waits for the present's operation, its ticket is there */
    G_sub1(0, "d1"); G_present(0);
    G_sub1(0, "d2"); G_present(1);
    G_acquire(0); K("t11-ticket-0", g_win.ticket[0] != 0);
    G_acquire(1); K("t11-ticket-1", g_win.ticket[1] != 0);
    K("t11-present-after-submit", x_find("R0") > x_find("D1") && x_find("R1") > x_find("D2"));
}
static void t12(void) {   /* backpressure: everything stopped, the game goes on submitting and signalling (TOTK_OHOS_MKW_ASYNC_BACKLOG=4) */
    G_sub1(0, "d1 e0==1 d2");
    for (int i = 0; i < 40; i++) { char b[32]; snprintf(b, sizeof b, "d%d", 100 + i); G_sub1(0, b); G_signal(9, 1, 1); }
    G_signal(0, 0, 1);
    K("t12-done", 1);
}
static void t13(void) {   /* suspend with operations not applied yet (the old translation thread's deadlock) */
    for (int i = 0; i < 20; i++) { char b[32]; snprintf(b, sizeof b, "d%d", 1 + i); G_sub1(0, b); }
    if (g_mode) {
        a1_suspend(1);
        pthread_mutex_lock(&g_susp_mu); int s = g_susp; pthread_mutex_unlock(&g_susp_mu);
        K("t13-suspended", s == 1);
        a1_suspend(1);   /* review of A1: a second suspend before the resume returns at once (it used to wait behind the parked thread) */
        K("t13-second-suspend-returns", 1);
    }
    G_sub1(0, "d50");
    if (g_mode) { usleep(2000); K("t13-nothing-applied-while-suspended", x_find("D50") < 0); a1_suspend(0); }
    G_sub1(0, "d51");
}
static void t15(void) {   /* the late wrap: resumed, then stopped again in the same pump on a wait not met */
    G_sub1(0, "w0>=1 d1 w1>=1 d2"); G_signal(0, 0, 1);
    usleep(1000);
    fprintf(g_out, "N t15-forced %llu\n", (unsigned long long)lq_stat(2));
    fprintf(g_out, "N t15-d2-before-signal %d\n", x_find("D2") >= 0);
    G_signal(1, 0, 1);
}
static void t16(void) {   /* released command copies a stopped item still runs (its own and one it calls) stay until it is done (copy_free, retired_sweep; both modes) */
    recb rx = {0}; R_DRAW(&rx, 7); uint8_t *callee = T_index(6, R_END(&rx));
    recb r = {0}; R_DRAW(&r, 1); R_WAITEQ(&r, 0, 1); R_CALL(&r, callee); R_DRAW(&r, 2); uint8_t *top = T_index(5, R_END(&r));
    G_sub(0, 1, &top); G_quiesce();
    T_add_control(6); T_add_control(5);   /* the game adds both control memories again while the item is stopped */
    K("t16-kept-while-stopped", retired_now() == 2);
    G_signal(0, 0, 1); G_quiesce();
    T_add_control(7);   /* the next release sweeps (A1: the translation thread swept already when lwm moved) */
    K("t16-freed-after", retired_now() == 0);   /* (ASan: a walk of either after its release would have stopped the run) */
}
static void t17(void) {   /* F1: an event read after the frame end was told done waits until it is; a bounded wait */
    g_syncB = (const NVNsync *)&g_s[15];
    for (int f = 0; f < 4; f++) {
        char b[64]; snprintf(b, sizeof b, "d%d s7=%d", f + 1, f + 1); G_sub1(0, b);
        G_fence(0, 15); G_present(f % 3);
        G_wait(15, 3600000000000ull);
        if (f >= 1 && g_mode) { uint32_t v = G_get(7); fprintf(g_out, "N t17-f%d %u\n", f, v); K("t17-told-frame-visible", v == (uint32_t)f + 1); }
    }
    if (g_mode) K("t17-f1-waited", atomic_load(&g_a1_st.f1_event) > 0);
    G_sub1(0, "d9 s7=9"); G_fence(0, 15); G_present(0);
    if (g_mode) { pthread_mutex_lock(&g_gpu_mu); g_gpu_stall = 1; pthread_mutex_unlock(&g_gpu_mu); }
    G_wait(15, 3600000000000ull);   /* A1: waits for the previous frame end, already done: told := this one */
    if (g_mode) {
        uint64_t t0 = now_ns(); G_get(7); uint64_t dt = now_ns() - t0;
        K("t17-f1-timeout-bounded", atomic_load(&g_a1_st.f1_timeout) == 1 && dt >= 1900000000ull && dt < 4000000000ull);
        pthread_mutex_lock(&g_gpu_mu); g_gpu_stall = 0; pthread_cond_broadcast(&g_gpu_cv); pthread_mutex_unlock(&g_gpu_mu);
    }
}
/* T18: random scripts (CPU signals only SET, on any word; no CPU ADD, whose result depends on when GPU write-backs land) */
static unsigned g_seed;
static unsigned rnd(void) { g_seed = g_seed * 1664525u + 1013904223u; return g_seed >> 8; }
static int g_fuzz_ops = 2000;
static void t18(void) {
    int nq = 4 + (int)(rnd() % 3), frame = 0, nsync = 0; g_syncB = (const NVNsync *)&g_s[255];   /* each fence a sync of its own (A1 waits for the newest token of a sync fenced again while held) */
    uint64_t did = 1;
    for (int op = 0; op < g_fuzz_ops; op++) {
        unsigned k = rnd() % 100;
        if (k < 45) {
            recb r = {0}; int nop = 1 + (int)(rnd() % 5);
            for (int i = 0; i < nop; i++) {
                unsigned c = rnd() % 10;
                if (c < 4) R_DRAW(&r, did++);
                else if (c < 7) { int e = (int)(rnd() % 8); uint32_t v = rnd() % 4; if (rnd() % 3) R_WAIT(&r, e, v); else R_WAITEQ(&r, e, v); }
                else { int e = (int)(rnd() % 8); uint32_t v = rnd() % 5; if (rnd() % 4) R_SIG(&r, e, v); else R_ADD(&r, e, 1); }
            }
            uint8_t *h = R_END(&r); int n = 1; uint8_t *hs[2] = {h, NULL};
            if (rnd() % 5 == 0) { recb r2 = {0}; R_DRAW(&r2, did++); if (rnd() % 2) { int e = (int)(rnd() % 8); R_WAIT(&r2, e, rnd() % 3); } hs[1] = R_END(&r2); n = 2; }
            G_sub((int)(rnd() % (unsigned)nq), n, hs);
        } else if (k < 65) G_signal((int)(rnd() % 8), 0, rnd() % 5);
        else if (k < 72) { if (nsync < 250) G_fence((int)(rnd() % (unsigned)nq), nsync++); }
        else if (k < 77) { if (nsync) G_wait((int)(rnd() % (unsigned)nsync), 3600000000000ull); }
        else if (k < 82) { G_fence(0, 255); G_present(frame % 3); G_wait(255, 3600000000000ull); if (frame >= 2) G_acquire((frame + 1) % 3); frame++; }
        else if (k < 87) G_reg((int)(rnd() % 16), did++);
        else if (k < 90) G_texrel(did++);
        else if (k < 92) G_sampreg((int)(rnd() % 8));
        else if (k < 95) G_quiesce();
        else (void)G_get((int)(rnd() % 8));
    }
}
static void tlq0(void) { t1(); t2(); t4(); }   /* TOTK_LQ=0: waits ignored (the A1 control) */
/* T19 (review of A1): more event words than A1's table holds (1024). Quiet words are recycled for new ones (CPU writes,
   then signals the GPU encodes); the queues still stop and go on as in the reference afterwards. */
static volatile uint32_t g_big[1300];
static void G_signal_p(volatile uint32_t *w, uint32_t v) {   /* nvnEventSignal on any word (G_signal's reference path) */
    if (g_mode) { a1_event_signal(w, NVN_EVENT_SIGNAL_MODE_WRITE, v); return; }
    pthread_mutex_lock(&g_lq_mu);
    __atomic_store_n((uint32_t *)(uintptr_t)w, v, __ATOMIC_RELAXED);
    g_ev_set_cpu = 1; ev_set_logical(w, v); g_ev_set_cpu = 0; g_lq_stats[5]++;
    if (atomic_load(&g_lq_held)) lq_pump(0, "");
    pthread_mutex_unlock(&g_lq_mu);
}
static void t19(void) {
    for (int i = 0; i < 1300; i++) { G_signal_p(&g_big[i], (uint32_t)i + 1); if (i % 64 == 63) G_quiesce(); }
    G_sub1(0, "d1 w0>=1 d2 s1=3 s2=4"); G_signal(0, 0, 1); G_sub1(1, "w1>=3 d3 w2>=4 d4");
    G_quiesce();
    if (g_mode) K("t19-recycled-no-overflow", atomic_load(&g_a1_st.word_recycled) > 0 && atomic_load(&g_a1_st.word_overflow) == 0);
}
/* T20 (review of A1): the told guard. With the lag, MapVirtual after the frame end waits until the frame the game was told
   is done is done (no force, bounded); a texture initialization there is only counted. Without the lag it does nothing.
   The stream is the reference's either way. */
static void t20(void) {
    g_syncB = (const NVNsync *)&g_s[15];
    for (int f = 0; f < 4; f++) {
        char b[64]; snprintf(b, sizeof b, "d%d s7=%d", f + 1, f + 1); G_sub1(0, b);
        G_fence(0, 15); G_present(f % 3);
        G_wait(15, 3600000000000ull);
        if (g_mode) { nvn_a1_told_guard(A1G_TEXINIT); nvn_a1_told_guard(A1G_MAPV); }
    }
    if (g_mode && g_a1_lag_cfg) K("t20-lag-guard-waited", atomic_load(&g_a1_st.guard[A1G_MAPV]) >= 1 && atomic_load(&g_a1_st.guard_wait_n) >= 1 &&
                                  atomic_load(&g_a1_st.guard_timeout) == 0 && atomic_load(&g_a1_st.guard[A1G_TEXINIT]) >= 1 && atomic_load(&g_a1_st.forced_sync) == 0);
    if (g_mode && !g_a1_lag_cfg) K("t20-no-lag-no-guard", atomic_load(&g_a1_st.guard[A1G_MAPV]) == 0 && atomic_load(&g_a1_st.guard_wait_n) == 0);
}
/* T21 (review of A1; A1 with the lag only, no reference: the synchronous frame-end wait forces what A1 defers): the told
   token is held behind stopped work; a wait for it that F1 or the told guard makes only waits (no FORCE), is counted
   (f1_held), and the CPU signal that lets the work go ends it. */
static void *t21_release(void *u) { (void)u; usleep(150000); G_signal(0, 0, 1); return NULL; }
static void t21(void) {
    g_syncB = (const NVNsync *)&g_s[15];
    G_sub1(0, "d1 s7=0"); G_fence(0, 15); G_wait(15, 3600000000000ull);   /* frame 0: told := its B */
    G_sub1(0, "d2 w0>=1 d3 s7=1"); G_fence(0, 15);                     /* B of frame 1 behind the stopped item */
    G_wait(15, 3600000000000ull);                                        /* waits for frame 0's B: told := frame 1's B, held */
    uint64_t forced0 = lq_stat(2);
    pthread_t t; if (pthread_create(&t, NULL, t21_release, NULL)) die("t21 thread");
    uint64_t t0 = now_ns(); nvn_a1_told_guard(A1G_MAPV); uint64_t dt = now_ns() - t0;
    pthread_join(t, NULL);
    K("t21-not-forced", lq_stat(2) == forced0 && atomic_load(&g_a1_st.forced_sync) == 0);
    K("t21-held-counted", atomic_load(&g_a1_st.f1_held) >= 1);
    K("t21-released-by-the-signal", atomic_load(&g_a1_st.guard_timeout) == 0 && dt >= 100000000ull && dt < 1900000000ull);
    K("t21-value", G_get(7) == 1);
}

/* T22 (P6 A1 S3 boot crash, 2026-11-21: "corrupt command record" in a1_apply -> lq_submit -> submit_exec): Mario Kart
   World's real pattern. Every list is recorded into a command buffer whose control memory the game adds again right after
   the submit, to record its next list there; the released copy is still in the log (A1: the walk gate holds the
   translation thread as the pipelines did on the phone) or stopped on its logical queue (both modes: q1 waits for q0's
   signal). g-main's two small lists come from one command buffer, reset between them (malloc hands the first copy's
   memory to the second), the present thread's q1 n=2 and q0 n=1 from three more; T10's handshake (two event groups by
   frame parity, the CPU resets the other group), 12 frames. A copy freed early is an ASan error, or (no ASan: the TSan
   build) the replay of another list: the stream, the fences and the event memory differ from the reference. */
static int g_t22_marks;   /* t22tok: the copies go because their marks are gone (the sweep), not because the control memory is added again */
static void T22_reuse(int cb, uint8_t *copy) { if (g_t22_marks) T_mark_lost(cb, copy); else T_add_control(cb); }
static void t22(void) {
    g_cmp_mem = 1; g_syncB = (const NVNsync *)&g_s[15];
    for (int f = 0; f < 12; f++) {
        int X = f & 1, Y = 1 - X, ea = 4 * X, eb = 4 * X + 1; unsigned d = 100u * (unsigned)f; char b[256];
        gate_close();
        snprintf(b, sizeof b, "d%u", d + 1); uint8_t *l1 = T_record(0, b); G_sub(1, 1, &l1); T22_reuse(0, l1);
        snprintf(b, sizeof b, "d%u", d + 2); uint8_t *l2 = T_record(0, b); G_sub(2, 1, &l2); T22_reuse(0, l2);   /* the same size: the freed copy's memory is what malloc hands out next */
        uint8_t *c[2];
        snprintf(b, sizeof b, "d%u w%d>=1 d%u s%d=1 w%d>=3 d%u s%d=3", d + 3, ea, d + 4, eb, ea, d + 5, eb); c[0] = T_record(2, b);
        snprintf(b, sizeof b, "w%d>=5 d%u s%d=5", ea, d + 6, eb); c[1] = T_record(3, b);
        G_sub(1, 2, c); T22_reuse(2, c[0]); T22_reuse(3, c[1]);   /* q1 stops at its first wait: released while stopped (and, with A1, before its walk) */
        snprintf(b, sizeof b, "d%u s%d=1 w%d>=1 d%u s%d=3 w%d>=3 d%u s%d=5 w%d>=5 d%u", d + 7, ea, eb, d + 8, ea, eb, d + 9, ea, eb, d + 10);
        uint8_t *q0 = T_record(4, b); G_sub(0, 1, &q0); T22_reuse(4, q0);
        G_signal(4 * Y, 0, 0); G_signal(4 * Y + 1, 0, 0);
        G_fence(0, 15); G_present(f % 3);
        gate_open();
        G_wait(15, 3600000000000ull);
    }
}
static void t22_check(void) {   /* after the run (everything done): every copy released went once nothing could replay it any more */
    K("t22-copies-were-held", retired_total() > 0);   /* the path ran: q1 was stopped (both modes) or the log behind (A1) at a release */
    K("t22-not-forced", lq_stat(2) == 0);             /* the phone's symptom: queue 0 forced at the present, its signaller replayed from a reused copy */
    T_add_control(7);
    K("t22-retired-all-freed", retired_now() == 0);
    if (g_mode) K("t22-no-stale-copy", atomic_load(&g_a1_st.copy_stale) == 0 && atomic_load(&g_a1_st.copy_stale_cont) == 0);
    if (g_t22_marks) K("t22tok-released-by-marks", g_copy_drop_token > 0 && g_copy_drop_readd == 0);
}
static void t22tok(void) { g_t22_marks = 1; t22(); }
/* T24 (review of the S3 fix): the poll gate (TOTK_OHOS_MKW_ASYNC_POLL) for a reader that never submitted. Thread P submits
   q1's signal of word 5 while the translation thread is held at its walk; the main thread spins on the word. The gate looks
   at the whole log: the 8th read of the same value waits until the submission is applied and its slot done (the GPU here
   completes a slot only when something waits for it), and returns the value. The old gate looked at the reader's own
   submits (none) and let every read pass: the word never changes. A1 only (the reference has no gate). */
static void *t24_producer(void *u) { (void)u; G_sub1(1, "d1 s5=7"); return NULL; }
static void *t24_open(void *u) { (void)u; usleep(20000); gate_open(); return NULL; }
static void t24(void) {
    gate_close();
    pthread_t p, o; if (pthread_create(&p, NULL, t24_producer, NULL)) die("t24 thread"); pthread_join(p, NULL);
    if (pthread_create(&o, NULL, t24_open, NULL)) die("t24 thread");
    int at = -1; uint32_t v = 0;
    for (int i = 1; i <= 40 && at < 0; i++) if ((v = G_get(5)) == 7) at = i;
    pthread_join(o, NULL);
    fprintf(g_out, "N t24 seen at read %d (value %u), gated %llu\n", at, v, (unsigned long long)atomic_load(&g_a1_st.poll_n));
    K("t24-gated-once", atomic_load(&g_a1_st.poll_n) == 1);
    K("t24-the-8th-read-sees-the-write", at == 8);
}
/* T23: a deferred bind (NVN 55 *Deferred: the handles are read at the submit, resolve_deferred, into the recording copy)
   of a copy an earlier submission still has to replay. That one keeps the handles it was submitted with: A1 reads them
   into a copy of the submission's own (def_cow) while anything logged is not done, in place otherwise. */
static uint64_t g_t23_table[1];
static uint8_t *rec_deferred(uint64_t draw) {   /* BindTexturesDeferred(stage 0, first 3, 1, table) + a draw */
    recb r = {0}; uint8_t pl[offsetof(p_bind_handles, h) + 8]; int32_t f[4] = {0, 3, 1, 0}; uint64_t src = (uint64_t)(uintptr_t)g_t23_table;
    memcpy(pl, f, 16); memcpy(pl + offsetof(p_bind_handles, src), &src, 8); memcpy(pl + offsetof(p_bind_handles, h), &g_t23_table[0], 8);
    rb_put(&r, OP_BIND_TEX, pl, sizeof pl); R_DRAW(&r, draw);
    return R_END(&r);
}
static void t23(void) {
    g_t23_table[0] = 11; uint8_t *a = T_index(5, rec_deferred(1));
    gate_close();
    G_sub(0, 1, &a);                          /* A1: logged, its walk held back */
    g_t23_table[0] = 22; G_sub(0, 1, &a);     /* the game filled its table for the next submit */
    g_t23_table[0] = 33; G_sub(1, 1, &a);
    gate_open(); G_quiesce();
    if (atomic_load(&g_a1_state) == 1) K("t23-own-copies", atomic_load(&g_a1_st.def_cow) == 2);
    g_t23_table[0] = 44; G_sub(0, 1, &a);     /* nothing logged is pending: in place */
    G_quiesce();
    if (atomic_load(&g_a1_state) == 1) K("t23-in-place-when-idle", atomic_load(&g_a1_st.def_cow) == 2);
    T_add_control(5); T_add_control(7);
    K("t23-own-copies-freed", retired_now() == 0);
    /* review of the S3 fix: an own copy is another address; command-buffer fences (za_fence_submitted) go by the game's */
    pthread_mutex_lock(&g_zf_mu_t); int zf_ok = g_zf_nseen == 4; for (int i = 0; i < g_zf_nseen; i++) zf_ok &= g_zf_seen[i] == (uint64_t)(uintptr_t)a; pthread_mutex_unlock(&g_zf_mu_t);
    K("t23-fences-by-the-games-handle", zf_ok);
}

/* T25 (docs/design/P6-A1-async-lq.md 20.9; A1 lag 1 only, TOTK_OHOS_MKW_A1_HOLD=1, BACKLOG=2): A1's host waits give the
   game thread's virtual core up. The main thread holds a modelled virtual core (t_vc, t_a1_pre.h: NVN_BLOCKING is
   threads.c's runtime_core_away / runtime_core_back). Each wait is held open (a stalled GPU or the walk gate) while a
   prober thread reads the core state, then let go: the told guard's InvalidateMappedRange (a range with no counter
   report), the frame-end wait on B, backpressure, the acquire of an image whose present is not applied, a quiesce. Each
   must have given the core up while it waited and have it back after; core puts = takes. A lock another thread holds is
   waited for with the core held (A1's g_a1_mu in a1_event_signal: no NVN_BLOCKING there): [a1-hold] counts that one as
   held and the others as given up, by site, and a1_report prints [a1-hold] and [a1-guard]. */
static _Atomic int g_vc_main, g_t25_seen, g_t25_locked;
typedef struct { _Atomic uint64_t *ctr; uint64_t base; int how; } t25_arg;   /* how 0: let the GPU go, 1: open the walk gate, 2: hold g_a1_mu */
static void *t25_probe(void *u) {
    t25_arg *a = u;
    if (a->how == 2) {   /* the lock: taken first, the game thread then blocks on it */
        pthread_mutex_lock(&g_a1_mu); atomic_store(&g_t25_locked, 1);
        usleep(60000); atomic_store(&g_t25_seen, atomic_load(&g_vc_main));
        pthread_mutex_unlock(&g_a1_mu); return NULL;
    }
    if (a->ctr) for (int i = 0; i < 3000 && atomic_load(a->ctr) == a->base; i++) usleep(1000);   /* the game thread is in the wait */
    usleep(a->ctr ? 20000 : 100000);
    atomic_store(&g_t25_seen, atomic_load(&g_vc_main));
    if (a->how == 0) { pthread_mutex_lock(&g_gpu_mu); g_gpu_stall = 0; pthread_cond_broadcast(&g_gpu_cv); pthread_mutex_unlock(&g_gpu_mu); }
    else gate_open();
    return NULL;
}
static int t25_in(void (*fn)(void), _Atomic uint64_t *ctr, int how) {   /* the core state the prober saw while fn waited */
    t25_arg a = {ctr, ctr ? atomic_load(ctr) : 0, how}; pthread_t p;
    atomic_store(&g_t25_seen, -1); atomic_store(&g_t25_locked, 0);
    if (how == 0) { pthread_mutex_lock(&g_gpu_mu); g_gpu_stall = 1; pthread_mutex_unlock(&g_gpu_mu); }
    else if (how == 1) gate_close();
    if (pthread_create(&p, NULL, t25_probe, &a)) die("t25 thread");
    if (how == 2) while (!atomic_load(&g_t25_locked)) usleep(500);
    fn();
    pthread_join(p, NULL);
    return atomic_load(&g_t25_seen);
}
static uint8_t g_t25_mem[64] __attribute__((aligned(64)));
static void t25_guard(void) { nvn_a1_told_guard_range(A1G_INVAL, g_t25_mem, 16); }
static void t25_waitb(void) { G_wait(15, 3600000000000ull); }
static void t25_backlog(void) { G_sub1(0, "d20"); G_sub1(0, "d21"); G_sub1(0, "d22"); G_sub1(0, "d23"); }
static void t25_acquire(void) { G_sub1(0, "d30"); G_present(2); G_acquire(2); }
static void t25_quiesce(void) { G_sub1(0, "d40"); G_quiesce(); }
static void t25_lock(void) { G_signal(9, 0, 1); }
static uint64_t ah(int site, int held) { return atomic_load(held ? &g_ah[site].hn : &g_ah[site].fn); }
static void t25(void) {
    g_syncB = (const NVNsync *)&g_s[15];
    t_vc = &g_vc_main; atomic_store(&g_vc_main, 1);
    G_sub1(0, "d1"); G_fence(0, 15); G_present(0); G_wait(15, 3600000000000ull);   /* the first frame end with the lag: told := B0, not done (lazy GPU) */
    int s_guard = t25_in(t25_guard, &g_a1_st.guard[A1G_INVAL], 0);
    K("t25-guard-gives-the-core-up", s_guard == 0 && atomic_load(&g_vc_main) == 1);
    G_sub1(0, "d2"); G_fence(0, 15); G_present(1); G_wait(15, 3600000000000ull);   /* waits for B0 (done): told := B1, not done */
    G_sub1(0, "d3"); G_fence(0, 15);
    int s_waitb = t25_in(t25_waitb, NULL, 0);                                      /* waits for B1 on a stalled GPU */
    K("t25-frame-end-wait-gives-the-core-up", s_waitb == 0 && atomic_load(&g_vc_main) == 1);
    int s_bp = t25_in(t25_backlog, &g_a1_st.bp_n, 1);
    K("t25-backpressure-gives-the-core-up", s_bp == 0 && atomic_load(&g_vc_main) == 1 && atomic_load(&g_a1_st.bp_n) >= 1);
    int s_acq = t25_in(t25_acquire, NULL, 1);
    K("t25-acquire-gives-the-core-up", s_acq == 0 && atomic_load(&g_vc_main) == 1 && atomic_load(&g_a1_st.acq_n) >= 1);
    int s_q = t25_in(t25_quiesce, NULL, 1);
    K("t25-quiesce-gives-the-core-up", s_q == 0 && atomic_load(&g_vc_main) == 1);
    int s_lock = t25_in(t25_lock, NULL, 2);
    K("t25-a-contended-lock-is-waited-for-holding-the-core", s_lock == 1 && atomic_load(&g_vc_main) == 1);
    fprintf(g_out, "N t25 core puts %llu takes %llu; seen guard %d wait-B %d backpressure %d acquire %d quiesce %d lock %d\n",
            (unsigned long long)atomic_load(&g_vc_puts), (unsigned long long)atomic_load(&g_vc_takes), s_guard, s_waitb, s_bp, s_acq, s_q, s_lock);
    K("t25-core-puts-equal-takes", atomic_load(&g_vc_puts) == atomic_load(&g_vc_takes) && atomic_load(&g_vc_puts) >= 5);
    /* [a1-hold]: the waits that give the core up are counted so, by site; the lock wait as held, for about the prober's 60 ms */
    K("t25-hold-given-up-sites", ah(AH_GUARD_INVAL, 0) >= 1 && ah(AH_SYNC_B, 0) >= 1 && ah(AH_SUBMIT_BP, 0) >= 1 && ah(AH_ACQUIRE, 0) >= 1 && ah(AH_QUIESCE, 0) >= 1);
    K("t25-hold-nothing-held-there", !ah(AH_GUARD_INVAL, 1) && !ah(AH_SYNC_B, 1) && !ah(AH_SUBMIT_BP, 1) && !ah(AH_ACQUIRE, 1) && !ah(AH_QUIESCE, 1));
    K("t25-hold-lock-held", ah(AH_A1_MU, 1) >= 1 && atomic_load(&g_ah[AH_A1_MU].hns) >= 30000000ull && atomic_load(&g_ah[AH_A1_MU].hmax) >= 30000000ull);
    K("t25-guard-split", atomic_load(&g_a1_gs.gpu_ns) + atomic_load(&g_a1_gs.xl_ns) + atomic_load(&g_a1_gs.fv_ns) >= 15000000ull);
    a1_report(300);
    K("t25-report-lines", log_has("[a1-hold] 至帧 300") && log_has("持核阻塞 合计") && log_has("a1_mu ") && log_has("[a1-guard] 至帧 300") && log_has("guard_inval"));
    K("t25-report-resets", !ah(AH_A1_MU, 1) && !ah(AH_GUARD_INVAL, 0));
    t_vc = NULL;
}
/* T26 (20.9 and its two reviews): what the told guard's InvalidateMappedRange waits for (TOTK_OHOS_MKW_ASYNC_INVAL; default
   told). Recorded (as the NVN entries do: a1_note_counter, a1_note_gpu_write): in X (256 bytes) a TIMESTAMP_TOP at X and a
   TIMESTAMP at X + 16 (times 100 and 200 in their second 8 bytes), SAMPLES_PASSED at X + 64, a ReportValue at X + 128; in Y
   (4 KiB) a TIMESTAMP at Y + 512 under a 1 KiB copy into Y. After each frame end (lag 1: told := this frame's B, not done:
   the GPU completes a slot only when something waits for it) one InvalidateMappedRange:
     0 X..+32 timestamps (every slot)  1 X+64 samples          2 X+192 nothing known     3 X..+80 timestamps and samples
     4 X+128 ReportValue               5 Y..+4096 over the cap 6 Y+512 timestamp under the copy
     7 X..+32 after X's time became 300 (a begin of the told frame landed, its end still the earlier frame's)
     8 X+8..+8 one timestamp slot       9 X..+48 timestamps and a slot with nothing (not every slot)
   ts passes 0, 8, 9 and waits for the rest; told (the default) waits for all; 0 for none; lag 0 does nothing. The stream is
   the reference's. Then the table (review 1): timestamps fill it without loss and are compacted once, not on every new
   address; 1300 frames on they go and the samples / ReportValue entries stay; the big write stays; while full of recent
   timestamps another type makes room (all timestamps dropped); full of other types, one refused is lost, sticky: a range
   with a known timestamp is then "lost" (waits) and nothing compacts again. */
static uint8_t g_t26_mem[256] __attribute__((aligned(64)));
static uint8_t g_t26_big[4096] __attribute__((aligned(64)));
static void t26_time(int slot, uint64_t t) { memcpy(g_t26_mem + 16 * slot + 8, &t, 8); }
static int t26_cls(uint64_t a, uint64_t n) { int nts, noth, sl; uint64_t m; return a1_ctr_class(a, n, &nts, &noth, &m, &sl); }
static uint64_t t26_ctr(int which) {   /* 0 entries, 1 refused, 2 compactions, 3 lost, 4 big writes, 5 merged */
    pthread_mutex_lock(&g_a1_ctr_mu);
    uint64_t v = which == 0 ? g_a1_nctr : which == 1 ? g_a1_ctr_full : which == 2 ? g_a1_ctr_compacts : which == 3 ? (uint64_t)g_a1_ctr_lost :
                 which == 4 ? g_a1_nbigw : g_a1_bigw_merged;
    pthread_mutex_unlock(&g_a1_ctr_mu);
    return v;
}
static void t26(void) {
    g_syncB = (const NVNsync *)&g_s[15];
    uintptr_t X = (uintptr_t)g_t26_mem, Y = (uintptr_t)g_t26_big;
    if (g_mode) {
        a1_note_counter(NVN_COUNTER_TYPE_TIMESTAMP_TOP, X); a1_note_counter(NVN_COUNTER_TYPE_TIMESTAMP, X + 16);
        a1_note_counter(NVN_COUNTER_TYPE_SAMPLES_PASSED, X + 64); a1_note_gpu_write(X + 128, 4);
        a1_note_counter(NVN_COUNTER_TYPE_TIMESTAMP, Y + 512); a1_note_gpu_write(Y, 1024);
        t26_time(0, 100); t26_time(1, 200);
    }
    enum { NR = 10 };
    static const struct { int big; uint64_t at, n; int cls; } r[NR] = {
        {0, 0, 32, A1C_TS}, {0, 64, 16, A1C_OTHER}, {0, 192, 16, A1C_NONE}, {0, 0, 80, A1C_OTHER}, {0, 128, 16, A1C_OTHER},
        {1, 0, 4096, A1C_BIG}, {1, 512, 16, A1C_OTHER}, {0, 0, 32, A1C_TSMIX}, {0, 8, 8, A1C_TS}, {0, 0, 48, A1C_TS}};
    int waited[NR] = {0}, passed[NR] = {0};
    for (int f = 0; f < NR; f++) {
        char b[64]; snprintf(b, sizeof b, "d%d s7=%d", f + 1, f + 1); G_sub1(0, b);
        G_fence(0, 15); G_present(f % 3);
        G_wait(15, 3600000000000ull);
        if (!g_mode) continue;
        if (f == 7) t26_time(0, 300);
        if (f == 8) t26_time(0, 100);
        uint64_t w0 = atomic_load(&g_a1_st.guard_wait_n), p0 = atomic_load(&g_a1_gs.skip_ts) + atomic_load(&g_a1_gs.skip_off);
        nvn_a1_told_guard_range(A1G_INVAL, (const void *)((r[f].big ? Y : X) + (uintptr_t)r[f].at), r[f].n);
        waited[f] = (int)(atomic_load(&g_a1_st.guard_wait_n) - w0); passed[f] = (int)(atomic_load(&g_a1_gs.skip_ts) + atomic_load(&g_a1_gs.skip_off) - p0);
    }
    if (!g_mode) return;
    char ws[NR + 1], ps[NR + 1];
    for (int f = 0; f < NR; f++) { ws[f] = (char)('0' + waited[f]); ps[f] = (char)('0' + passed[f]); }
    ws[NR] = ps[NR] = 0;
    fprintf(g_out, "N t26 inval=%d lag=%d max=%llu waited %s passed %s\n", g_a1_inval, g_a1_lag_cfg, (unsigned long long)g_a1_inval_max, ws, ps);
    if (!g_a1_lag_cfg) { int any = 0; for (int f = 0; f < NR; f++) any |= waited[f] | passed[f]; K("t26-no-lag-no-guard", !any); return; }
    const char *want = getenv("T26_WANT_INVAL");   /* the mode the config asked for: the default is told (review 2 of 20.9) */
    K("t26-mode", want && g_a1_inval == (!strcmp(want, "ts") ? A1_INVAL_TS : !strcmp(want, "0") ? A1_INVAL_OFF : A1_INVAL_TOLD));
    int ok = 1;
    for (int f = 0; f < NR; f++) {
        int pass = g_a1_inval == A1_INVAL_OFF || (g_a1_inval == A1_INVAL_TS && r[f].cls == A1C_TS);
        ok &= waited[f] == !pass && passed[f] == pass;
    }
    K("t26-waits-as-the-mode-says", ok);
    K("t26-classes", atomic_load(&g_a1_gs.cls[A1C_TS]) == 3 && atomic_load(&g_a1_gs.cls[A1C_OTHER]) == 4 && atomic_load(&g_a1_gs.cls[A1C_NONE]) == 1 &&
                     atomic_load(&g_a1_gs.cls[A1C_BIG]) == 1 && atomic_load(&g_a1_gs.cls[A1C_TSMIX]) == 1 && atomic_load(&g_a1_gs.cls[A1C_FULL]) == 0);
    K("t26-every-slot-a-timestamp", atomic_load(&g_a1_gs.ts_cover) == 2);
    K("t26-calls-counted", atomic_load(&g_a1_gs.calls[1]) == NR && atomic_load(&g_a1_gs.told_calls[1]) == NR);
    K("t26-never-timed-out", atomic_load(&g_a1_st.guard_timeout) == 0);
    a1_report(300);
    K("t26-report-line", log_has("[a1-guard] 至帧 300") && log_has("InvalidateMappedRange 共 10 次、told 窗口里 10 次") && log_has("时间戳按地址倒序 1"));
    /* the table (review 1 of 20.9) */
    uint64_t f0 = __atomic_load_n(&g_frame, __ATOMIC_RELAXED), c0 = t26_ctr(2);
    for (unsigned i = 0; i < 3200; i++) a1_note_counter(NVN_COUNTER_TYPE_TIMESTAMP, 0x100000000ull + 64ull * i);
    K("t26-full-of-timestamps-not-lost", t26_ctr(1) > 0 && t26_ctr(0) <= A1_CTR * 3 / 4 && !t26_ctr(3) && t26_cls(0x200000000ull, 16) == A1C_NONE);
    K("t26-compacted-once-not-per-insert", t26_ctr(2) - c0 == 1);
    K("t26-recent-timestamps-kept", t26_cls(X, 32) == A1C_TS);
    __atomic_store_n(&g_frame, f0 + 1300, __ATOMIC_RELAXED);
    a1_note_counter(NVN_COUNTER_TYPE_TIMESTAMP, 0x300000000ull);
    K("t26-old-timestamps-go", t26_ctr(2) - c0 == 2 && t26_cls(0x300000000ull, 16) == A1C_TS && t26_cls(X, 32) == A1C_NONE && t26_ctr(0) == 3);
    K("t26-other-types-never-go", t26_cls(X + 64, 16) == A1C_OTHER && t26_cls(X + 128, 16) == A1C_OTHER && t26_cls(Y + 512, 16) == A1C_OTHER);
    for (unsigned i = 0; i < 70; i++) a1_note_gpu_write(0x500000000ull + 0x10000ull * i, 512);
    K("t26-big-writes-merged-not-forgotten", t26_ctr(4) == A1_BIGW && t26_ctr(5) >= 6 && t26_cls(Y + 512, 16) == A1C_OTHER &&
                                             t26_cls(0x500000000ull + 0x10000ull * 69 + 256, 16) == A1C_OTHER);
    uint64_t c1 = t26_ctr(2);
    for (unsigned i = 0; i < 3200; i++) a1_note_counter(NVN_COUNTER_TYPE_TIMESTAMP, 0x600000000ull + 64ull * i);   /* full: within 60 frames */
    K("t26-no-compaction-within-60-frames", t26_ctr(2) == c1 && t26_ctr(0) >= A1_CTR * 3 / 4);
    a1_note_counter(NVN_COUNTER_TYPE_SAMPLES_PASSED, 0x700000000ull);
    K("t26-another-type-makes-room", t26_ctr(2) == c1 + 1 && !t26_ctr(3) && t26_cls(0x700000000ull, 16) == A1C_OTHER && t26_ctr(0) < 16);
    a1_note_counter(NVN_COUNTER_TYPE_TIMESTAMP, X);   /* a known timestamp, then the table full of other types */
    for (unsigned i = 0; i < 3200; i++) a1_note_counter(NVN_COUNTER_TYPE_SAMPLES_PASSED, 0x800000000ull + 64ull * i);
    uint64_t c2 = t26_ctr(2);
    K("t26-other-refused-is-lost", t26_ctr(3) == 1 && t26_cls(X, 16) == A1C_FULL && t26_cls(0x200000000ull, 16) == A1C_FULL);
    a1_note_counter(NVN_COUNTER_TYPE_SAMPLES_PASSED, 0x900000000ull); a1_note_gpu_write(0x900000100ull, 4);
    K("t26-lost-compacts-no-more", t26_ctr(2) == c2 && t26_ctr(3) == 1);
    __atomic_store_n(&g_frame, f0, __ATOMIC_RELAXED);
}
/* T27 (TOTK_OHOS_MKW_ASYNC_LOW, hle_nvn.c a1_low_present): 300 frames of submit, B, present; A1 quiesces after each present
   (its decision is in) and checks a1_lag_live before the frame-end wait on B, and whether that wait was the lagged one.
   Draws per frame: 1500 x5, 200 x4, 1500, 800, 1500 x4, 200 x2, 1500, 300 x4, then 1500. After frame 21's present a hold
   as the memory guard writes it (a plain store, g_frame + 40 = 62). T27_WANT:
     on       600:3:1000:4 with lag 1: off from the start, back on at frame 4 (4 x 1500), off at 8 (3 x 200), the 800 restarts
              the back run, on at 15, the two-frame dip does nothing, off at 21 (3 x 300), back on at 26 but the other hold
              stays: lag 1 from frame 62; one summary at frame 300 (held off 15 presents, 5 transitions)
     refused  600:3:500:4 (back below low): the switch stays off; lag 1 from the start but for the hold (frames 22-61)
     nolag    600:3:1000:4 with lag 0: the switch does nothing
   The stream is the reference's in every case. */
static void t27(void) {
    g_syncB = (const NVNsync *)&g_s[15];
    enum { NF = 300 };
    for (int f = 0; f < NF; f++)   /* G_present gives frame f the present number f + 1 */
        g_t27_sched[f + 1] = f < 5 ? 1500 : f < 9 ? 200 : f == 9 ? 1500 : f == 10 ? 800 : f < 15 ? 1500 : f < 17 ? 200 : f == 17 ? 1500 : f < 22 ? 300 : 1500;
    char live[NF + 1], lagged[NF + 1];
    for (int f = 0; f < NF; f++) {
        char b[64]; snprintf(b, sizeof b, "d%d s7=%d", f + 1, f + 1); G_sub1(0, b);
        G_fence(0, 15); G_present(f % 3);
        if (g_mode) {
            G_quiesce();
            if (f == 21) atomic_store(&g_a1_lag_off_until, __atomic_load_n(&g_frame, __ATOMIC_RELAXED) + 40);   /* as a1_report's memory guard */
            live[f] = (char)('0' + a1_lag_live());
        }
        uint64_t w0 = atomic_load(&g_a1_st.waitb_lagged);
        G_wait(15, 3600000000000ull);
        lagged[f] = (char)('0' + (atomic_load(&g_a1_st.waitb_lagged) != w0));
    }
    if (!g_mode) return;
    live[NF] = lagged[NF] = 0;
    const char *want = getenv("T27_WANT"); if (!want) want = "?";
    char exp[NF + 1];
    for (int f = 0; f < NF; f++) {
        int on = !strcmp(want, "on") ? (f >= 3 && f <= 6) || (f >= 14 && f <= 19) || f >= 61 : !strcmp(want, "refused") ? !(f >= 21 && f <= 60) : 0;
        exp[f] = (char)('0' + on);
    }
    exp[NF] = 0;
    fprintf(g_out, "N t27 %s live %.64s\n", want, live);
    K("t27-lag-live-per-frame", !strcmp(live, exp));
    K("t27-frame-end-lagged-only-when-live", lagged[0] == '0' && !strcmp(lagged + 1, live + 1));   /* frame 0: the first frame end returns at once */
    if (!strcmp(want, "on")) {
        K("t27-config-line", log_has("[a1-low] TOTK_OHOS_MKW_ASYNC_LOW=600:3:1000:4: lag 0 from the start"));
        K("t27-transitions", log_has("[a1-low] frame 4: lag back on (draws >= 1000 for 4 frames, lowest 1500;") &&
                             log_has("[a1-low] frame 8: lag off (draws 200 < 600 for 3 frames;") &&
                             log_has("[a1-low] frame 15: lag back on (draws >= 1000 for 4 frames, lowest 1500;") &&
                             log_has("[a1-low] frame 21: lag off (draws 300 < 600 for 3 frames;") &&
                             log_has("[a1-low] frame 26: lag back on (draws >= 1000 for 4 frames, lowest 1500;"));
        K("t27-another-hold-kept", log_has("another hold (memory guard / a1-lag-off) keeps lag 0 until frame 62"));
        K("t27-no-flapping-on-a-short-dip", !log_has("[a1-low] frame 17: lag off") && !log_has("[a1-low] frame 18: lag off"));
        K("t27-summary", log_has("[a1-low] frame 300: last 300 presents: lag held off by this switch at 15, lag 1 live at ") &&
                         log_has("; transitions 5 (off 2, back on 3); draws/frame min 200 avg 1456 max 1500; now lag on (run 0 of 3)"));
    } else if (!strcmp(want, "refused")) {
        K("t27-refused-line", log_has("TOTK_OHOS_MKW_ASYNC_LOW=600:3:500:4 refused") && !log_has("[a1-low] frame "));
    } else if (!strcmp(want, "nolag")) {
        K("t27-nolag-line", log_has("TOTK_OHOS_MKW_ASYNC_LOW=600:3:1000:4 does nothing") && !log_has("[a1-low] frame "));
    } else K("t27-T27_WANT", 0);
}

/* ---- one run: a child process ---- */
typedef struct { const char *name; void (*fn)(void); void (*check)(void); int gpu; } scen;
static const scen g_scen[] = {
    {"t1", t1, NULL, 1}, {"t2", t2, NULL, 1}, {"t3", t3, NULL, 1}, {"t4", t4, NULL, 1}, {"t5", t5, NULL, 1}, {"t6", t6, NULL, 1},
    {"t7", t7, NULL, 1}, {"t8", t8, NULL, 1}, {"t9", t9, t9_check, 1}, {"t10", t10, NULL, 1}, {"t11", t11, NULL, 1}, {"t12", t12, NULL, 2},
    {"t13", t13, NULL, 2}, {"t15", t15, NULL, 1}, {"t16", t16, NULL, 1}, {"t17", t17, NULL, 1}, {"t18", t18, NULL, 2}, {"tlq0", tlq0, NULL, 1},
    {"t19", t19, NULL, 2}, {"t20", t20, NULL, 1}, {"t21", t21, NULL, 1}, {"t22", t22, t22_check, 1}, {"t23", t23, NULL, 1},
    {"t22tok", t22tok, t22_check, 1}, {"t24", t24, NULL, 1}, {"t25", t25, NULL, 1}, {"t26", t26, NULL, 1}, {"t27", t27, NULL, 1},
};
static const scen *scen_find(const char *n) { for (size_t i = 0; i < sizeof g_scen / sizeof *g_scen; i++) if (!strcmp(g_scen[i].name, n)) return &g_scen[i]; return NULL; }
static void dump(void) {
    pthread_mutex_lock(&g_x_mu);
    for (const char *p = g_x; p && *p;) { const char *e = strchr(p, '\n'); fprintf(g_out, "X %.*s\n", (int)(e - p), p); p = e + 1; }
    pthread_mutex_unlock(&g_x_mu);
    for (int s = 0; s < 256; s++) if (g_used_syncs[s]) {
        const sync_t *o = &g_s[s]; uint64_t vk = 0; int st = 0;
        if (o->fenced & 8) { pthread_mutex_lock(&g_a1_mu); st = a1_fr_get(o->fence, &vk); pthread_mutex_unlock(&g_a1_mu); }
        else if (o->fenced) { st = 2; vk = o->fence; }
        fprintf(g_out, "F %d %d %llu\n", s, st, (unsigned long long)vk);
    }
    pthread_mutex_lock(&g_lq_mu);
    for (int e = 0; e < NEV; e++) { int i = ev_find(&g_ev[e]); if (i >= 0) fprintf(g_out, "L %d %u\n", e, g_ev_log[i].logical); }
    for (int k = 0; k < 7; k++) fprintf(g_out, "Q %d %llu\n", k, (unsigned long long)g_lq_stats[k]);
    int held = atomic_load(&g_lq_held);
    pthread_mutex_unlock(&g_lq_mu);
    fprintf(g_out, "K nothing-held-at-the-end %d\n", held == 0);
    if (g_cmp_mem) for (int e = 0; e < NEV; e++) fprintf(g_out, "E end %d %u\n", e, __atomic_load_n((uint32_t *)(uintptr_t)&g_ev[e], __ATOMIC_RELAXED));
    if (g_mode) {
        fprintf(g_out, "K captures-released %d\n", atomic_load(&g_caps_live) == 0);
        fprintf(g_out, "N a1 h2_skip=%llu h2_would=%llu h2_untold=%llu h2_add=%llu f1_event=%llu f1_sync=%llu f1_timeout=%llu ext_write=%llu forced=%llu/%llu/%llu ticks=%llu bp=%llu cap_uses=%d\n",
            (unsigned long long)atomic_load(&g_a1_st.h2_skip), (unsigned long long)atomic_load(&g_a1_st.h2_would), (unsigned long long)atomic_load(&g_a1_st.h2_untold),
            (unsigned long long)atomic_load(&g_a1_st.h2_add), (unsigned long long)atomic_load(&g_a1_st.f1_event), (unsigned long long)atomic_load(&g_a1_st.f1_sync),
            (unsigned long long)atomic_load(&g_a1_st.f1_timeout), (unsigned long long)atomic_load(&g_a1_st.ext_write), (unsigned long long)atomic_load(&g_a1_st.forced_present),
            (unsigned long long)atomic_load(&g_a1_st.forced_sync), (unsigned long long)atomic_load(&g_a1_st.forced_finish), (unsigned long long)atomic_load(&g_a1_st.ticks),
            (unsigned long long)atomic_load(&g_a1_st.bp_n), atomic_load(&g_cap_uses));
    }
}
/* child: argv = <scenario> <mode 0|1> <out file> [<seed>]; the environment carries TOTK_* */
static int child(const char *name, int mode, const char *outp, unsigned seed) {
    const scen *sc = scen_find(name); if (!sc) die("no scenario %s", name);
    g_out = fopen(outp, "w"); if (!g_out) die("open %s", outp);
    g_mode = mode; g_seed = seed ? seed : 1; g_gpu_seed = seed ? seed * 7u + 1u : 1;
    const char *e;
    if (getenv("T_VERBOSE")) { g_verbose = 1; g_lqt_flag = g_lqt_on = 1; }   /* the log and the LQT lines on stderr */
    if ((e = getenv("T_FRAMES"))) g_frames = atoi(e);
    if ((e = getenv("T_FUZZ_OPS"))) g_fuzz_ops = atoi(e);
    g_gpu_mode = mode ? sc->gpu : 0;
    atomic_store(&g_def_on, 1);   /* deferred binds read at the submit (nvnQueueSubmitCommands' default, TOTK_DEFERRED_BINDS) */
    pthread_t gt; if (pthread_create(&gt, NULL, gpu_thread, NULL)) die("gpu thread"); pthread_detach(gt);
    alarm(seed ? 60 : 30);
    if (mode && !a1_on()) die("A1 did not start (TOTK_OHOS_MKW_ASYNC)");   /* the NVN entries read the switch first; the scenarios call a1_* directly */
    sc->fn();
    G_finish(); G_quiesce(); mtl_drain();
    if (sc->check) sc->check();
    dump();
    fprintf(g_out, "END\n"); fclose(g_out);
    fflush(stdout); fflush(stderr);
    _exit(0);
}

/* ---- the parent: runs, comparisons ---- */
static int g_fail, g_pass;
static char *slurp(const char *p) { FILE *f = fopen(p, "rb"); if (!f) return NULL; fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); char *b = malloc((size_t)n + 1); size_t got = fread(b, 1, (size_t)n, f); b[got] = 0; fclose(f); return b; }
static int run(const char *self, const char *name, int mode, const char *env, unsigned seed, const char *outp) {
    pid_t p = fork();
    if (p < 0) die("fork");
    if (!p) {
        char buf[1024]; snprintf(buf, sizeof buf, "%s", env ? env : "");
        for (char *s = strtok(buf, " "); s; s = strtok(NULL, " ")) putenv(strdup(s));
        char sm[8], ss[16]; snprintf(sm, sizeof sm, "%d", mode); snprintf(ss, sizeof ss, "%u", seed);
        execl(self, self, "--child", name, sm, outp, ss, (char *)NULL);
        _exit(127);
    }
    int st = 0; waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}
static int keep_line(const char *l, int mem) { return l[0] == 'X' || l[0] == 'F' || l[0] == 'L' || l[0] == 'Q' || (mem && l[0] == 'E'); }
static char *filtered(const char *txt, int mem, int *nlines) {
    size_t n = strlen(txt); char *o = malloc(n + 1); size_t k = 0; *nlines = 0;
    for (const char *p = txt; *p;) { const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p); if (keep_line(p, mem)) { memcpy(o + k, p, (size_t)(e - p)); k += (size_t)(e - p); o[k++] = '\n'; (*nlines)++; } p = *e ? e + 1 : e; }
    o[k] = 0; return o;
}
static int first_diff(const char *a, const char *b, char *msg, size_t mn) {   /* 0 same */
    int line = 1; const char *pa = a, *pb = b;
    while (*pa || *pb) {
        const char *ea = strchr(pa, '\n'), *eb = strchr(pb, '\n'); if (!ea) ea = pa + strlen(pa); if (!eb) eb = pb + strlen(pb);
        if (ea - pa != eb - pb || memcmp(pa, pb, (size_t)(ea - pa))) { snprintf(msg, mn, "line %d: reference \"%.*s\" / A1 \"%.*s\"", line, (int)(ea - pa > 60 ? 60 : ea - pa), pa, (int)(eb - pb > 60 ? 60 : eb - pb), pb); return 1; }
        pa = *ea ? ea + 1 : ea; pb = *eb ? eb + 1 : eb; line++;
    }
    return 0;
}
static int ks_ok(const char *txt, char *bad, size_t bn) {
    if (!strstr(txt, "\nEND\n") && strncmp(txt, "END\n", 4)) { snprintf(bad, bn, "no END (the run did not finish)"); return 0; }
    for (const char *p = txt; *p;) { const char *e = strchr(p, '\n'); if (!e) break; if (p[0] == 'K' && e[-1] != '1') { snprintf(bad, bn, "%.*s", (int)(e - p), p); return 0; } p = e + 1; }
    return 1;
}
static const char *g_self, *g_dir;
/* the reference once, then each A1 configuration; want_diff: the comparison must find a difference (a negative control) */
typedef struct { const char *label; int mode; const char *env; int mem; int want_diff; } cfg;
static void check(const char *name, const char *ref_env, const cfg *cs, int nc, unsigned seed, int quiet) {
    char rp[512], ap[512], bad[256], msg[256];
    snprintf(rp, sizeof rp, "%s/%s-%u-ref.txt", g_dir, name, seed);
    int rc = run(g_self, name, 0, ref_env, seed, rp);
    char *rt = slurp(rp);
    if (rc || !rt || !ks_ok(rt, bad, sizeof bad)) { printf("FAIL %s seed %u reference: exit %d %s\n", name, seed, rc, rt ? bad : "no output"); g_fail++; free(rt); return; }
    for (int i = 0; i < nc; i++) {
        snprintf(ap, sizeof ap, "%s/%s-%u-%s.txt", g_dir, name, seed, cs[i].label);
        rc = run(g_self, name, cs[i].mode, cs[i].env, seed, ap);
        char *at = slurp(ap);
        if (rc || !at || !ks_ok(at, bad, sizeof bad)) { printf("FAIL %s seed %u %s: exit %d %s (%s)\n", name, seed, cs[i].label, rc, at ? bad : "no output", ap); g_fail++; free(at); continue; }
        int nr, na; char *fr = filtered(rt, cs[i].want_diff ? 0 : cs[i].mem, &nr), *fa = filtered(at, cs[i].want_diff ? 0 : cs[i].mem, &na);
        int d = first_diff(fr, fa, msg, sizeof msg);
        if (!d && cs[i].want_diff) {   /* the same stream, but the event memory must differ (a negative control) */
            free(fr); free(fa); int m1, m2; fr = filtered(rt, 1, &m1); fa = filtered(at, 1, &m2);
            if (!first_diff(fr, fa, msg, sizeof msg)) { d = 1; snprintf(msg, sizeof msg, "the event memory is the same: the negative control shows nothing"); }
        }
        if (d) { printf("FAIL %s seed %u %s: %s (%s, %s)\n", name, seed, cs[i].label, msg, rp, ap); g_fail++; }
        else {
            g_pass++;
            if (!quiet) {
                const char *nl = strstr(at, "\nN a1 "); int w = 0; if (nl) { nl += 6; w = (int)(strchr(nl, '\n') - nl); }
                printf("ok   %s %s: %d lines the same as the reference%s%s%s | %.*s\n", name, cs[i].label, nr, cs[i].want_diff ? "; event memory differs as it must without H2: " : "",
                    cs[i].want_diff ? msg : "", "", nl ? w : 0, nl ? nl : "");
            }
        }
        free(fr); free(fa); free(at);
    }
    free(rt);
}
int main(int argc, char **argv) {
    if (argc >= 5 && !strcmp(argv[1], "--child")) return child(argv[2], atoi(argv[3]), argv[4], argc > 5 ? (unsigned)strtoul(argv[5], NULL, 10) : 0);
    g_self = argv[0]; g_dir = argc > 1 ? argv[1] : "/tmp/a1t";
    int seeds = argc > 2 ? atoi(argv[2]) : 200;
    const char *only = argc > 3 ? argv[3] : NULL;
    char mk[600]; snprintf(mk, sizeof mk, "mkdir -p %s", g_dir); if (system(mk)) die("mkdir");
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *REF = "TOTK_OHOS_MKW_LQ_LATEFIX=1";
    const cfg base[] = {
        {"a1", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=0", 0, 0},
        {"a1lag", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1", 0, 0},
        {"lockstep", 1, "TOTK_OHOS_MKW_ASYNC=2", 0, 0},
    };
    const char *simple[] = {"t1", "t2", "t3", "t4", "t5", "t7", "t8", "t9", "t11", "t16"};
    for (size_t i = 0; i < sizeof simple / sizeof *simple; i++) if (!only || !strcmp(only, simple[i])) check(simple[i], REF, base, 3, 0, 0);
    if (!only || !strcmp(only, "t6")) {   /* memory too */
        const cfg c[] = {{"a1", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=0", 1, 0}, {"lockstep", 1, "TOTK_OHOS_MKW_ASYNC=2", 1, 0}};
        check("t6", REF, c, 2, 0, 0);
    }
    if (!only || !strcmp(only, "t10")) {   /* the handshake: memory too; H2=0 must reproduce the late write-back over the reset */
        const cfg c[] = {{"a1", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=0", 1, 0}, {"a1lag", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1", 1, 0},
                         {"lockstep", 1, "TOTK_OHOS_MKW_ASYNC=2", 1, 0}, {"a1lag-h2off", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_OHOS_MKW_ASYNC_H2=0", 1, 1}};
        check("t10", REF, c, 4, 0, 0);
    }
    if (!only || !strcmp(only, "t12")) { const cfg c[] = {{"a1-backlog4", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_BACKLOG=4", 0, 0}}; check("t12", REF, c, 1, 0, 0); }
    if (!only || !strcmp(only, "t13")) { const cfg c[] = {{"a1", 1, "TOTK_OHOS_MKW_ASYNC=1", 0, 0}}; check("t13", REF, c, 1, 0, 0); }
    if (!only || !strcmp(only, "t15")) {   /* the synchronous wrap (LATEFIX=0) forces; LATEFIX=1 and A1 do not */
        char rp[512], bad[256]; snprintf(rp, sizeof rp, "%s/t15-old.txt", g_dir);
        int rc = run(g_self, "t15", 0, "TOTK_OHOS_MKW_LQ_LATEFIX=0", 0, rp); char *t = slurp(rp);
        int shows = t && strstr(t, "N t15-forced 1\n") && strstr(t, "N t15-d2-before-signal 1\n");
        if (rc || !t || !ks_ok(t, bad, sizeof bad) || !shows) { printf("FAIL t15 old: the wrap does not show (exit %d)\n", rc); g_fail++; } else { printf("ok   t15 old code: resumed and stopped again in one pump -> forced at once (the wrap)\n"); g_pass++; }
        free(t);
        const cfg c[] = {{"a1", 1, "TOTK_OHOS_MKW_ASYNC=1", 0, 0}, {"lockstep", 1, "TOTK_OHOS_MKW_ASYNC=2", 0, 0}};
        check("t15", REF, c, 2, 0, 0);
        snprintf(rp, sizeof rp, "%s/t15-0-ref.txt", g_dir); t = slurp(rp);
        if (!t || !strstr(t, "N t15-forced 0\n") || !strstr(t, "N t15-d2-before-signal 0\n")) { printf("FAIL t15 LATEFIX=1: still forced\n"); g_fail++; } else { printf("ok   t15 LATEFIX=1: not forced\n"); g_pass++; }
        free(t);
    }
    if (!only || !strcmp(only, "t17")) { const cfg c[] = {{"a1lag", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1", 0, 0}}; check("t17", REF, c, 1, 0, 0); }
    if (!only || !strcmp(only, "t19")) check("t19", REF, base, 3, 0, 0);
    if (!only || !strcmp(only, "t20")) {
        const cfg c[] = {{"a1", 1, "TOTK_OHOS_MKW_ASYNC=1", 0, 0}, {"a1lag", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1", 0, 0}};
        check("t20", REF, c, 2, 0, 0);
    }
    if (!only || !strcmp(only, "t21")) {   /* A1 with the lag only: its own checks (the reference forces at the frame end) */
        char rp[512], bad[256]; snprintf(rp, sizeof rp, "%s/t21-a1lag.txt", g_dir);
        int rc = run(g_self, "t21", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1", 0, rp); char *t = slurp(rp);
        if (rc || !t || !ks_ok(t, bad, sizeof bad)) { printf("FAIL t21 a1lag: exit %d %s (%s)\n", rc, t ? bad : "no output", rp); g_fail++; }
        else { printf("ok   t21 a1lag: a wait for a told token held behind stopped work only waits (no force), counted, released by the CPU signal\n"); g_pass++; }
        free(t);
    }
    if (!only || !strcmp(only, "t22")) {   /* the S3 boot crash: copies released right after the submit; memory too */
        const cfg c[] = {{"a1", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=0", 1, 0}, {"a1lag", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1", 1, 0},
                         {"lockstep", 1, "TOTK_OHOS_MKW_ASYNC=2", 1, 0}};
        check("t22", REF, c, 3, 0, 0);
    }
    if (!only || !strcmp(only, "t22tok")) {   /* the same, the copies released by the mark sweep (copy marks on with A1) */
        const cfg c[] = {{"a1", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=0", 1, 0}, {"a1lag", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1", 1, 0},
                         {"lockstep", 1, "TOTK_OHOS_MKW_ASYNC=2", 1, 0}};
        check("t22tok", REF, c, 3, 0, 0);
    }
    if (!only || !strcmp(only, "t23")) check("t23", REF, base, 3, 0, 0);
    if (!only || !strcmp(only, "t24")) {   /* A1 only: the poll gate for a reader that never submitted */
        char rp[512], bad[256]; snprintf(rp, sizeof rp, "%s/t24-a1poll.txt", g_dir);
        int rc = run(g_self, "t24", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_POLL=1000", 0, rp); char *t = slurp(rp);
        if (rc || !t || !ks_ok(t, bad, sizeof bad)) { printf("FAIL t24 a1poll: exit %d %s (%s)\n", rc, t ? bad : "no output", rp); g_fail++; }
        else { const char *nl = strstr(t, "N t24 "); int w = nl ? (int)(strchr(nl, '\n') - nl) : 0;
            printf("ok   t24 a1poll: a reader that never submitted is gated on the whole log (%.*s)\n", w, nl ? nl : ""); g_pass++; }
        free(t);
    }
    if (!only || !strcmp(only, "t25")) {   /* A1 lag 1 only: the host waits give the modelled virtual core up; [a1-hold] by site */
        char rp[512], bad[256]; snprintf(rp, sizeof rp, "%s/t25-a1lag.txt", g_dir);
        int rc = run(g_self, "t25", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_OHOS_MKW_A1_HOLD=1 TOTK_OHOS_MKW_ASYNC_BACKLOG=2 "
                     "TOTK_OHOS_MKW_ASYNC_GL_MB=0 TOTK_OHOS_MKW_ASYNC_AVAIL_MB=0", 0, rp); char *t = slurp(rp);
        if (rc || !t || !ks_ok(t, bad, sizeof bad)) { printf("FAIL t25 a1lag: exit %d %s (%s)\n", rc, t ? bad : "no output", rp); g_fail++; }
        else { const char *nl = strstr(t, "N t25 "); int w = nl ? (int)(strchr(nl, '\n') - nl) : 0;
            printf("ok   t25 a1lag: A1's host waits give the virtual core up, a contended lock is held, [a1-hold] by site (%.*s)\n", w, nl ? nl : ""); g_pass++; }
        free(t);
    }
    if (!only || !strcmp(only, "t26")) {   /* the told guard's InvalidateMappedRange by TOTK_OHOS_MKW_ASYNC_INVAL; the stream is the reference's */
        /* the default is told (review 2 of 20.9); the memory guard off so a1_report keeps the lag */
#define T26_ENV "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_GL_MB=0 TOTK_OHOS_MKW_ASYNC_AVAIL_MB=0 "
        const cfg c[] = {{"a1", 1, T26_ENV "TOTK_OHOS_MKW_ASYNC_LAG=0", 0, 0},
                         {"a1lag", 1, T26_ENV "TOTK_OHOS_MKW_ASYNC_LAG=1 T26_WANT_INVAL=told", 0, 0},
                         {"a1lag-told", 1, T26_ENV "TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_OHOS_MKW_ASYNC_INVAL=told T26_WANT_INVAL=told", 0, 0},
                         {"a1lag-ts", 1, T26_ENV "TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_OHOS_MKW_ASYNC_INVAL=ts T26_WANT_INVAL=ts", 0, 0},
                         {"a1lag-off", 1, T26_ENV "TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_OHOS_MKW_ASYNC_INVAL=0 T26_WANT_INVAL=0", 0, 0}};
#undef T26_ENV
        check("t26", REF, c, 5, 0, 0);
    }
    if (!only || !strcmp(only, "t27")) {   /* TOTK_OHOS_MKW_ASYNC_LOW: lag 1 by the draws each present replayed; the stream is the reference's */
#define T27_ENV "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_GL_MB=0 TOTK_OHOS_MKW_ASYNC_AVAIL_MB=0 "
        const cfg c[] = {{"a1lag-low", 1, T27_ENV "TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_OHOS_MKW_ASYNC_LOW=600:3:1000:4 T27_WANT=on", 0, 0},
                         {"a1lag-low-refused", 1, T27_ENV "TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_OHOS_MKW_ASYNC_LOW=600:3:500:4 T27_WANT=refused", 0, 0},
                         {"a1-low-nolag", 1, T27_ENV "TOTK_OHOS_MKW_ASYNC_LAG=0 TOTK_OHOS_MKW_ASYNC_LOW=600:3:1000:4 T27_WANT=nolag", 0, 0}};
#undef T27_ENV
        check("t27", REF, c, 3, 0, 0);
    }
    if (!only || !strcmp(only, "tlq0")) { const cfg c[] = {{"a1-lq0", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_LQ=0", 0, 0}}; check("tlq0", "TOTK_OHOS_MKW_LQ_LATEFIX=1 TOTK_LQ=0", c, 1, 0, 0); }
    if (!only || !strcmp(only, "t18")) {
        const cfg c[] = {
            {"a1", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=0 TOTK_LQ_MAX_MS=600000", 0, 0},
            {"a1lag", 1, "TOTK_OHOS_MKW_ASYNC=1 TOTK_OHOS_MKW_ASYNC_LAG=1 TOTK_LQ_MAX_MS=600000", 0, 0},
            {"lockstep", 1, "TOTK_OHOS_MKW_ASYNC=2 TOTK_LQ_MAX_MS=600000", 0, 0}};
        int f0 = g_fail;
        for (int s = 1; s <= seeds; s++) check("t18", "TOTK_OHOS_MKW_LQ_LATEFIX=1 TOTK_LQ_MAX_MS=600000", c, 3, (unsigned)s, 1);
        printf("%s t18 random: %d seeds x 3 configurations (%d ops each)%s\n", g_fail == f0 ? "ok  " : "FAIL", seeds, g_fuzz_ops, g_fail == f0 ? ", all the same as the reference" : "");
    }
    printf("== %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
