/* P8 R3 host test (texmemo_gen.py, docs/design/p8-third/R3.md 6.1): the walk over the lifted lookup chain.

   The world. Six thousand texture IDs registered to texture objects (tex_t, a pure function of the serial: its pool, storage,
   target, format), in eight pools: a GPU-only one (images shared by storage), a CPU one (mirrored: a content check every
   submission), four virtual pools that start UNDECIDED and go SPARSE or ALIAS at a random frame, one ALIAS, one SPARSE (TEX,
   WHOLE and placeholder routes). tex_get_inner below stands in for vk_res.c's (the lines texmemo_gen.py asserts): it makes an
   object and its image under g_tex_mu, does an existing object's per-submission work (sparse sync / whole read, the late route
   of a texture made before its pool went SPARSE: WHOLE in place or dropped and made again, the mirrored content check), marks
   memo_sub as the real one, and makes a released image again. view_get's view is a hash of the image's incarnation and the
   view's inputs (a 3D slot over a 2D texture gives none, as view_get's RED branch). Released objects and images go when the
   walker's submission is past the one they were retired in (retire's `after`); T_TM_FREE_NOW=1 frees them at once (one thread:
   what a lookup that reads an object before its stamps would touch), T_TM_REUSE=1 hands a freed object's address to the next.

   Each frame: T_TM_SUBS submissions of T_TM_LOOKUPS lookups (a hot set with a skewed pick, each ID with its main shader target
   and sometimes another), the game's registrations at the frame's start (bytes changed under the same object, the view
   changed, another object, unregistered, identical), releases, and between submissions image upgrades and releases (evictions),
   GPU publications of mirrored textures, shared-storage switches, pool-bound changes, pool decisions (upgrades, evictions and
   switches each with odds 1 in T_TM_RARE at a submission); pool-bound changes every T_TM_POOLN_EVERY frames (25); T_TM_LIVE
   turns the memo off for frames 40-44. T_TM_EVENTS masks the kinds. T_TM_THREADS=n: n game threads register and release
   concurrently instead.

   Checks after every lookup: the answer is the model's truth (with game threads: the truth before or after the lookup, when at
   most one change overlapped it; the lookup's own changes count as one: an object it made, an image it made again, a late
   route it took. The final review: a game change on top of one of those can leave a right answer equal to neither truth, so
   such a lookup is skipped, not judged); a memo hit on a texture with per-submission work found that work done in this submission
   (as the memo allows: an entry filled before the texture's late WHOLE route in the same memo generation); a memo hit on a
   texture of a SPARSE pool that was not routed yet came from an entry filled in the current memo generation (what the memo
   allows; R3 must not keep such an entry); with the memo on exactly one of hits and misses moved. At each frame's end: no set
   holds a key twice (R3). T_TM_TRACE writes every answer and each frame's memo counts (the equivalence with HEAD).
   T_TM_SCENARIO=1: one empty view (vkCreateImageView failed) is not kept by a re-check. */
#ifndef T_TEXMEMO_HEAD
#define T_R3 1
#else
#define T_R3 0
#endif
static uint64_t g_t_rng;
static uint64_t t_next(uint64_t *s) { uint64_t x = *s; x ^= x >> 12; x ^= x << 25; x ^= x >> 27; *s = x; return x * 0x2545F4914F6CDD1Dull; }
static unsigned t_below(unsigned n) { return (unsigned)((t_next(&g_t_rng) >> 32) % n); }
static double t_unit(void) { return (double)(t_next(&g_t_rng) >> 11) * (1.0 / 9007199254740992.0); }
static uint64_t t_mix(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33; return x; }
static int t_env(const char *k, int d) { const char *e = getenv(k); return e && *e ? (int)strtol(e, NULL, 0) : d; }
enum { E_REG_BYTES = 1, E_REG_VIEW = 2, E_REG_OBJ = 4, E_UNREG = 8, E_RELEASE = 16, E_UPGRADE = 32, E_EVICT = 64, E_PUBLISH = 128,
       E_SWITCH = 256, E_POOLN = 512, E_DECIDE = 1024, E_SAME = 2048 };
static struct { int tids, hot, frames, subs, lookups, regs, threads, free_now, reuse, live, scenario, rare, poolevery; unsigned events; } C;
static struct {
    uint64_t lookups, hits, misses, bypassed, mismatches, skipped, skipped_self, per_sub, unrouted, dups, count_errors, checked;
    uint64_t objects, late_whole, late_rebuilt, released, freed, reused, images, upgraded, evicted, rebuilt, regs, view_failures, game_events, content_checks;
} S;
/* ---------- pools ---------- */
enum { T_POOLS = 8 };
static pool_t g_t_pool[T_POOLS]; static struct nvn_sp_vpool g_t_vp[T_POOLS]; static int g_t_decide_frame[T_POOLS];
static void t_pools(void) {
    for (int i = 0; i < T_POOLS; i++) {
        g_t_pool[i].magic = 0x4c4f4f50; g_t_pool[i].flags = i == 0 ? NVN_MEMORY_POOL_FLAGS_GPU_CACHED : i == 1 ? NVN_MEMORY_POOL_FLAGS_CPU_CACHED : NVN_MEMORY_POOL_FLAGS_VIRTUAL;
        if (i >= 2) {
            g_t_vp[i].pool = &g_t_pool[i]; g_t_pool[i].sp = &g_t_vp[i];
            atomic_init(&g_t_vp[i].mode, i <= 5 ? NVN_SP_MODE_UNDECIDED : i == 6 ? NVN_SP_MODE_ALIAS : NVN_SP_MODE_SPARSE);
        }
        g_t_decide_frame[i] = i >= 2 && i <= 5 ? 8 + (int)t_below((unsigned)(C.frames > 20 ? C.frames - 16 : 4)) : -1;
    }
}
static int t_sparse_pool(const tex_t *t) { return t->pool && (t->pool->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) && nvn_sparse_mode(t->pool) == NVN_SP_MODE_SPARSE; }
/* a texture object of the game: a pure function of its serial */
static void t_tex_of(uint64_t serial, tex_t *t) {
    memset(t, 0, sizeof *t);
    uint64_t h = t_mix(serial * 0x9E3779B97F4A7C15ull + 7); unsigned pk = (unsigned)(h % 100);
    int pool = pk < 50 ? 0 : pk < 70 ? 1 : pk < 82 ? 2 + (int)(h >> 8 & 3) : pk < 90 ? 6 : 7;
    t->magic = 0x54584554; t->pool = &g_t_pool[pool]; t->serial = serial;
    unsigned tk = (unsigned)(h >> 16) % 50;
    t->d.target = tk == 0 ? 10 : tk < 4 ? 2 : 1;
    t->d.format = 0x25 + (int)(h >> 24 & 7); t->d.width = 64u << (h >> 28 & 3); t->d.height = t->d.width; t->d.depth = 1; t->d.levels = 1;
    t->mem = (uint8_t *)(uintptr_t)(((uint64_t)pool + 1) << 32 | ((h >> 32) % 2600) << 16);
    t->L.size = 0x10000;
}
/* ---------- objects and images (g_tex_mu) ---------- */
static vk_tex **g_t_texs; static int g_t_ntexs, g_t_captexs;
static vk_img **g_t_imgs; static int g_t_nimgs, g_t_capimgs;
static nvn_hmap g_t_by_mem = {.klen = 8};
static vk_tex *g_t_retired_tex, *g_t_free_tex; static vk_img *g_t_retired_img;
static uint64_t g_t_inc, g_t_nobj;
static vk_tex *g_t_fail_view;   /* T_TM_SCENARIO: the next view of this object fails once */
static int g_t_fail_next;
static void t_add_tex(vk_tex *x) {
    if (g_t_ntexs == g_t_captexs) { g_t_captexs = g_t_captexs ? 2 * g_t_captexs : 1024; g_t_texs = realloc(g_t_texs, (size_t)g_t_captexs * sizeof *g_t_texs); }
    x->t_index = g_t_ntexs; g_t_texs[g_t_ntexs++] = x;
}
static void t_del_tex(vk_tex *x) { int i = x->t_index; g_t_texs[i] = g_t_texs[--g_t_ntexs]; g_t_texs[i]->t_index = i; x->t_index = -1; }
static vk_img *t_img_new(uint64_t mem, int shared) {
    vk_img *im = calloc(1, sizeof *im); if (!im) abort();
    im->identity = tex_stamp_new(); im->incarnation = ++g_t_inc; im->shared = shared; im->mem = mem;
    if (g_t_nimgs == g_t_capimgs) { g_t_capimgs = g_t_capimgs ? 2 * g_t_capimgs : 1024; g_t_imgs = realloc(g_t_imgs, (size_t)g_t_capimgs * sizeof *g_t_imgs); }
    im->t_index = g_t_nimgs; g_t_imgs[g_t_nimgs++] = im; S.images++;
    if (shared) nvn_hm_put(&g_t_by_mem, &im->mem, im);
    return im;
}
static void t_img_retire(vk_img *im) {   /* retire_img: the stamp dropped, the image gone after this submission */
    int i = im->t_index; g_t_imgs[i] = g_t_imgs[--g_t_nimgs]; g_t_imgs[i]->t_index = i; im->t_index = -1;
    if (im->shared && nvn_hm_get(&g_t_by_mem, &im->mem) == im) nvn_hm_del(&g_t_by_mem, &im->mem);
    tex_stamp_drop(im->identity);
    if (C.free_now) { free(im); return; }
    im->t_after = vk_submit_serial(); im->t_next = g_t_retired_img; g_t_retired_img = im;
}
static void t_img_unref(vk_img *im) { if (--im->refs == 0) t_img_retire(im); }
static void t_free_tex(vk_tex *x) {
    S.freed++;
    if (C.reuse) { x->t_next = g_t_free_tex; g_t_free_tex = x; } else free(x);
}
static void t_drop_locked(vk_tex *x) {   /* tex_drop_locked: the texture stamp dropped, the image unreferenced, the object retired */
    if (!x) return;
    tex_stamp_drop(x->identity);
    if (x->im) t_img_unref(x->im);
    t_del_tex(x);
    if (C.free_now) { t_free_tex(x); return; }
    x->t_after = vk_submit_serial(); x->t_next = g_t_retired_tex; g_t_retired_tex = x;
}
static void t_reap(uint64_t sub) {   /* the walker at a new submission: what was retired before it goes (g_tex_mu) */
    for (vk_tex **p = &g_t_retired_tex; *p;) { vk_tex *x = *p; if (x->t_after < sub) { *p = x->t_next; t_free_tex(x); } else p = &x->t_next; }
    for (vk_img **p = &g_t_retired_img; *p;) { vk_img *im = *p; if (im->t_after < sub) { *p = im->t_next; free(im); } else p = &im->t_next; }
}
static vk_tex *t_obj_new(const tex_t *t, uint64_t sub) {   /* tex_get_inner0's creation (g_tex_mu) */
    vk_tex *x = g_t_free_tex;
    if (x) { g_t_free_tex = x->t_next; memset(x, 0, sizeof *x); S.reused++; } else if (!(x = calloc(1, sizeof *x))) abort();
    x->serial = t->serial; x->t = *t; x->csub = sub; atomic_init(&x->memo_sub, sub);
    x->identity = tex_stamp_new(); x->t_id = ++g_t_nobj; x->t_done_sub = sub; x->sp_sub = sub;
    nvn_hm_put(&g_by_serial, &x->serial, x); t_add_tex(x); S.objects++;
    if (t->d.target == 10) return x;   /* a buffer texture: no image (vk_tbuf_by_id's) */
    x->mirrored = x->cpu_pool = t->pool == &g_t_pool[1];
    unsigned route = 9;
    if (t_sparse_pool(t)) { x->sp_routed = 1; x->mirrored = x->cpu_pool = 0; route = (unsigned)(t_mix(t->serial) >> 40 & 3); }
    uint64_t mem = (uint64_t)(uintptr_t)t->mem;
    if (route == 0) { x->im = t_img_new(mem, 0); x->im->sp = (void *)1; }       /* TEX: a native sparse image */
    else if (route == 2) { x->im = t_img_new(mem, 0); x->sp_retry = 1; }        /* a placeholder for want of budget */
    else {
        if (route == 1 || route == 3) x->sp_whole = 1;                           /* WHOLE */
        if (!x->mirrored) { vk_img *im = nvn_hm_get(&g_t_by_mem, &mem); x->im = im ? im : t_img_new(mem, 1); }
        else x->im = t_img_new(mem, 0);
    }
    x->im->refs++;
    return x;
}
static int t_sparse_lookup(vk_tex *x, uint64_t sub) {   /* sparse_lookup_locked: 1 when dropped to be made again */
    x->sp_sub = sub;
    if (!x->im) return 0;
    if (x->im->sp) { x->im->use_sub = sub; return 0; }
    if (x->sp_whole) return 0;
    if (x->sp_routed || x->t.d.target == 10 || !t_sparse_pool(&x->t)) return 0;
    x->sp_routed = 1;
    if (t_mix(x->serial) & 1) {   /* WHOLE: the image it has, its content through the page table from now on */
        __atomic_store_n(&x->mirrored, 0, __ATOMIC_RELAXED); x->cpu_pool = 0; x->sp_whole = 1;
        x->t_late_gen = T_texmemo ? T_texmemo->gen : 0; S.late_whole++;
        return 0;
    }
    nvn_hm_del(&g_by_serial, &x->serial); t_drop_locked(x); tex_epoch_bump(); S.late_rebuilt++;
    return 1;
}
static void t_rebuild(vk_img *im) {   /* alias_rebuild_locked */
    im->incarnation = ++g_t_inc; im->evicted = 0; tex_stamp_bump(&im->identity); tex_epoch_bump(); S.rebuilt++;
}
static vk_tex *tex_get_inner(const tex_t *t) {
    if (!t || !t->serial) return NULL;
    pthread_mutex_lock(&g_tex_mu);
    vk_tex *x = nvn_hm_get(&g_by_serial, &t->serial);
    uint64_t sub = vk_submit_serial(); int made = 0;
    if (x && x->sp_sub != sub && t_sparse_lookup(x, sub)) x = NULL;
    if (x && x->im && x->mirrored && x->csub != sub) { x->csub = sub; S.content_checks++; }
    if (x) x->t_done_sub = sub;
    if (x && vk_tex_memo_on() && atomic_load_explicit(&x->memo_sub, memory_order_relaxed) != sub)
        atomic_store_explicit(&x->memo_sub, sub, memory_order_release);
    if (!x) { x = t_obj_new(t, sub); made = 1; }
    pthread_mutex_unlock(&g_tex_mu);
    if (!x->im) return made ? x : NULL;
    pthread_mutex_lock(&g_tex_mu);
    if (x->im->evicted) t_rebuild(x->im);
    x->im->use_sub = vk_submit_serial();
    pthread_mutex_unlock(&g_tex_mu);
    return x;
}
static VkImageView t_view_of(const vk_tex *x, const view_t *v, int attach, int want_target) {
    int target = v && v->set_target ? v->target : x->t.d.target;
    if (attach == 0 && want_target == 2 && target != 2) return VK_NULL_HANDLE;   /* "a 3D texture slot holds a %d texture" */
    uint64_t h = t_mix(x->im->incarnation * 0x100000001b3ull ^ (uint64_t)(attach & 3) << 56 ^ (uint64_t)(want_target + 3) << 48 ^ (uint64_t)(uint32_t)x->t.d.format << 8);
    if (v) { uint64_t b[2]; memcpy(b, v, sizeof b); h = t_mix(h ^ b[0]) ^ t_mix(b[1] + 1); }
    return (VkImageView)(uintptr_t)(h | 1);
}
static VkImageView view_get(vk_tex *x, const view_t *v, int attach, int want_target) {   /* g_tex_mu */
    if (g_t_fail_next || (g_t_fail_view && g_t_fail_view == x)) { g_t_fail_next = 0; g_t_fail_view = NULL; S.view_failures++; return VK_NULL_HANDLE; }
    return t_view_of(x, v, attach, want_target);
}
/* ---------- the game's side ---------- */
static _Atomic uint64_t g_t_serial = 1, g_t_started, g_t_done;   /* serials; changes begun and ended (the concurrent truth) */
static _Atomic int g_t_stop;
static void t_reg(int tid, const tex_t *t, const view_t *v) {
    atomic_fetch_add_explicit(&g_t_started, 1, memory_order_seq_cst);
    mtl_reg_tex(tid, t, v);
    atomic_fetch_add_explicit(&g_t_done, 1, memory_order_seq_cst);
}
static void t_game_reg(uint64_t *rng, int tid, unsigned events) {
    vk_treg r; int ok = vk_treg_get(tid, &r); unsigned u = (unsigned)(t_next(rng) >> 32) % 100;
    __atomic_fetch_add(&S.regs, 1, __ATOMIC_RELAXED);
    if (ok && u < 5 && (events & E_SAME)) { t_reg(tid, &r.t, r.has_v ? &r.v : NULL); return; }   /* identical: kept every revision */
    if (ok && u < 40 && (events & E_REG_BYTES)) { r.t.off ^= 0x100; t_reg(tid, &r.t, r.has_v ? &r.v : NULL); return; }   /* bytes only */
    if (ok && u < 70 && (events & E_REG_VIEW)) {   /* the view: swizzle selectors */
        if (!r.has_v) { memset(&r.v, 0, sizeof r.v); r.has_v = 1; }
        r.v.set_swizzle = 1; r.v.swz[(t_next(rng) >> 40) & 3] ^= 1 + (uint8_t)((t_next(rng) >> 50) & 3);
        t_reg(tid, &r.t, &r.v); return;
    }
    if (u < 92 && (events & E_REG_OBJ)) {   /* another object: a new serial, or an old one again */
        uint64_t s = (t_next(rng) >> 40) % 4 ? atomic_fetch_add(&g_t_serial, 1) : 1 + (t_next(rng) >> 20) % atomic_load(&g_t_serial);
        tex_t t; t_tex_of(s, &t); t_reg(tid, &t, NULL); return;
    }
    if (events & E_UNREG) t_reg(tid, NULL, NULL);
}
static void t_release(uint64_t *rng) {   /* mtl_tex_release of a live object */
    atomic_fetch_add_explicit(&g_t_started, 1, memory_order_seq_cst);
    pthread_mutex_lock(&g_tex_mu);
    if (g_t_ntexs) {
        vk_tex *x = g_t_texs[(t_next(rng) >> 33) % (unsigned)g_t_ntexs];
        tex_t t = x->t;
        vk_tex *d = nvn_hm_del(&g_by_serial, &t.serial);
        t_drop_locked(d);
        tex_epoch_bump();
        S.released++;
    }
    pthread_mutex_unlock(&g_tex_mu);
    atomic_fetch_add_explicit(&g_t_done, 1, memory_order_seq_cst);
}
static void *t_game(void *arg) {
    uint64_t rng = 0x9E3779B97F4A7C15ull * (uintptr_t)arg + 12345;
    while (!atomic_load_explicit(&g_t_stop, memory_order_relaxed)) {
        if ((t_next(&rng) >> 32) % 8 == 0 && (C.events & E_RELEASE)) t_release(&rng);
        else t_game_reg(&rng, 1 + (int)((t_next(&rng) >> 33) % (unsigned)C.tids), C.events);
        __atomic_fetch_add(&S.game_events, 1, __ATOMIC_RELAXED);
        struct timespec ts = {0, 20000 + (long)((t_next(&rng) >> 40) % 40000)}; nanosleep(&ts, NULL);
    }
    return NULL;
}
/* ---------- the walker's side ---------- */
typedef struct { VkImageView v; vk_tex *x; } t_ans;
static t_ans t_truth(int tid, int want) {
    t_ans a = {0}; vk_treg r;
    if (!vk_treg_get(tid, &r)) return a;
    pthread_mutex_lock(&g_tex_mu);
    vk_tex *o = nvn_hm_get(&g_by_serial, &r.t.serial);
    if (o && o->im) { a.x = o; a.v = t_view_of(o, r.has_v ? &r.v : NULL, want == -2 ? 2 : 0, want == -2 ? -1 : want); }
    pthread_mutex_unlock(&g_tex_mu);
    return a;
}
static int t_per_sub(const vk_tex *x) { return __atomic_load_n(&x->mirrored, __ATOMIC_RELAXED) || (x->im && x->im->sp) || x->sp_whole || x->sp_retry; }
static int t_unrouted(const vk_tex *x) { return x->t.d.target != 10 && t_sparse_pool(&x->t) && !x->sp_routed; }
static uint32_t *g_t_miss_gen;   /* per key: the memo generation of its last miss */
static FILE *g_t_trace;
static int g_t_said;
static int t_memo_live(void) { int v = atomic_load(&g_t_live); return v < 0 ? g_tex_memo_launch : v; }
/* the walker's own changes of the model (only the walker writes these, under g_tex_mu): objects made, images made again, late routes */
static uint64_t t_self_changes(void) { return S.objects + S.rebuilt + S.late_rebuilt + S.late_whole; }
static void t_lookup(int tid, int want) {
    uint64_t s0 = 0, d0 = 0, self0 = 0; t_ans before = {0};
    if (C.threads) { d0 = atomic_load(&g_t_done); s0 = atomic_load(&g_t_started); self0 = t_self_changes(); before = t_truth(tid, want); }
    texmemo_t *m = T_texmemo; uint64_t h0 = m ? m->counts[0] : 0, m0 = m ? m->counts[1] : 0;
    int on = t_memo_live(), w = want; vk_tex *x = NULL;
    VkImageView v = vk_tex_by_id(tid, &w, &x);
    m = T_texmemo;
    int hit = m && m->counts[0] != h0, miss = m && m->counts[1] != m0;
    uint32_t gen = m ? m->gen : 0; size_t key = (size_t)tid * 5 + (size_t)(want + 2);
    S.lookups++; S.hits += hit; S.misses += miss; S.bypassed += !hit && !miss;
    if (on && hit + miss != 1) S.count_errors++;
    if (miss) g_t_miss_gen[key] = gen;
    t_ans after = t_truth(tid, want);
    int ok = 1;
    if (C.threads) {
        uint64_t s1 = atomic_load(&g_t_started), overlap = (s0 - d0) + (s1 - s0), self = t_self_changes() != self0;
        if (overlap + self > 1) { S.skipped++; S.skipped_self += overlap <= 1; }
        else { ok = (v == after.v && x == after.x) || (overlap && v == before.v && x == before.x); S.checked++; }
    } else { ok = v == after.v && x == after.x; S.checked++; }
    if (!ok) {
        S.mismatches++;
        if (g_t_said++ < 8) fprintf(stderr, "t_texmemo: truth mismatch #%llu: tid %d want %d: got %s object %llu view %p, truth object %llu view %p (%s, memo generation %u, submission %llu)\n",
                                    (unsigned long long)S.mismatches, tid, want, hit ? "memo hit" : miss ? "memo miss" : "uncached", x ? (unsigned long long)x->t_id : 0ull, (void *)(uintptr_t)v,
                                    after.x ? (unsigned long long)after.x->t_id : 0ull, (void *)(uintptr_t)after.v, x && x == after.x ? "same object" : "another object", gen, (unsigned long long)vk_submit_serial());
    }
    if (hit && x) {
        uint64_t sub = vk_submit_serial();
        if (t_per_sub(x) && x->t_done_sub != sub && !(x->t_late_gen && x->t_late_gen == gen && g_t_miss_gen[key] == gen)) {
            S.per_sub++;
            if (g_t_said++ < 8) fprintf(stderr, "t_texmemo: per-submission work not done: tid %d want %d object %llu (mirrored %d sparse image %d whole %d) last done in submission %llu, now %llu\n",
                                        tid, want, (unsigned long long)x->t_id, x->mirrored, x->im && x->im->sp, x->sp_whole, (unsigned long long)x->t_done_sub, (unsigned long long)sub);
        }
        if (t_unrouted(x) && g_t_miss_gen[key] != gen) {
            S.unrouted++;
            if (g_t_said++ < 8) fprintf(stderr, "t_texmemo: a texture of a SPARSE pool not routed yet, kept past a memo generation: tid %d want %d object %llu\n", tid, want, (unsigned long long)x->t_id);
        }
    }
    if (g_t_trace) {
        struct { uint8_t kind; uint8_t pad[7]; uint64_t id, view; } rec = {(uint8_t)(hit ? 1 : miss ? 2 : 3), {0}, x ? x->t_id : 0, (uint64_t)(uintptr_t)v};
        fwrite(&rec, sizeof rec, 1, g_t_trace);
    }
}
static void t_trace_frame(void) {   /* the memo's counts and causes, as [tex-memo] and [rec-m1] would print them */
    const texmemo_t *m = T_texmemo; if (!g_t_trace || !m) return;
    uint64_t rec[3 + 12]; memcpy(rec, m->counts, sizeof m->counts); memcpy(rec + 3, m->why, sizeof m->why);
    fwrite(rec, sizeof rec, 1, g_t_trace);
}
#if T_R3
static void t_dups(void) {   /* R3's uniqueness: a key in at most one way of its set */
    const texmemo3_t *t3 = T_texmemo3; if (!g_tex_r3 || !t3) return;
    for (unsigned s = 0; s < g_tex_r3_sets; s++) {
        const texmemo3_tag *tg = &t3->tag[(size_t)s * g_tex_r3_ways];
        for (unsigned i = 0; i < g_tex_r3_ways; i++) for (unsigned j = i + 1; j < g_tex_r3_ways; j++)
            if (tg[i].gen && tg[j].gen && tg[i].key == tg[j].key) S.dups++;
    }
}
#else
static void t_dups(void) {}
#endif
static int *g_t_hot, *g_t_want2; static int8_t *g_t_want;
static int t_want_of(int tid) { unsigned u = (unsigned)(t_mix((uint64_t)tid * 77) % 100); return u < 60 ? -1 : u < 85 ? 1 : u < 93 ? 2 : -2; }
static void t_walker_events(int frame, int at_start) {
    if (at_start) {
        for (int i = 0; i < C.regs && !C.threads; i++) t_game_reg(&g_t_rng, t_below(10) < 7 ? g_t_hot[t_below((unsigned)C.hot)] : 1 + (int)t_below((unsigned)C.tids), C.events);
        if (!C.threads && (C.events & E_RELEASE)) for (int i = 0; i < 4; i++) t_release(&g_t_rng);
        if ((C.events & E_POOLN) && frame && frame % C.poolevery == 0) { int n = (int)t_below(3); mtl_set_tex_pool_n(n == 0 ? 0 : n == 1 ? C.tids * 3 / 4 : C.tids + 1); }
        if (C.events & E_DECIDE) for (int i = 2; i <= 5; i++) if (g_t_decide_frame[i] == frame)
            atomic_store_explicit(&g_t_vp[i].mode, i == 5 ? NVN_SP_MODE_ALIAS : NVN_SP_MODE_SPARSE, memory_order_release);
        if (C.live) { if (frame == 40) atomic_store(&g_t_live, 0); if (frame == 45) atomic_store(&g_t_live, 1); }
        return;
    }
    int bump = 0;
    pthread_mutex_lock(&g_tex_mu);
    if ((C.events & E_UPGRADE) && g_t_nimgs && t_below((unsigned)C.rare) == 0) {   /* img_upgrade: a new image, the views gone */
        vk_img *im = g_t_imgs[t_below((unsigned)g_t_nimgs)]; im->incarnation = ++g_t_inc; tex_stamp_bump(&im->identity); bump = 1; S.upgraded++;
    }
    if ((C.events & E_EVICT) && g_t_nimgs && t_below((unsigned)C.rare) == 0) {   /* alias_evict_locked: released under its objects */
        vk_img *im = g_t_imgs[t_below((unsigned)g_t_nimgs)];
        if (!im->sp && !im->evicted) { im->evicted = 1; im->incarnation = ++g_t_inc; tex_stamp_bump(&im->identity); bump = 1; S.evicted++; }
    }
    if ((C.events & E_PUBLISH) && g_t_ntexs && t_below(15) == 0) {   /* tex_mark_gpu_written_inner's publication: no stamp, no revision */
        vk_tex *x = g_t_texs[t_below((unsigned)g_t_ntexs)];
        if (x->mirrored && x->im) __atomic_store_n(&x->mirrored, 0, __ATOMIC_RELAXED);
    }
    if ((C.events & E_SWITCH) && g_t_ntexs && t_below((unsigned)C.rare) == 0) {   /* tex_get_inner0's switch to the GPU image of its storage */
        vk_tex *x = g_t_texs[t_below((unsigned)g_t_ntexs)];
        if (x->mirrored && x->im) {
            uint64_t mem = (uint64_t)(uintptr_t)x->t.mem; vk_img *g = nvn_hm_get(&g_t_by_mem, &mem);
            if (!g) g = t_img_new(mem, 1);
            t_img_unref(x->im); x->im = g; g->refs++; __atomic_store_n(&x->mirrored, 0, __ATOMIC_RELAXED);
            tex_stamp_bump(&x->identity);
        }
    }
    pthread_mutex_unlock(&g_tex_mu);
    if (bump) tex_epoch_bump();
}
static int t_scenario_noview(void) {   /* an empty view from a failed vkCreateImageView is not kept by a re-check (R3 needs a view) */
    tex_t t; t_tex_of(1000003, &t); t.pool = &g_t_pool[0]; t.d.target = 1;
    mtl_reg_tex(5, &t, NULL); tex_t u; t_tex_of(1000005, &u); u.pool = &g_t_pool[0]; mtl_reg_tex(6, &u, NULL);
    g_t_fail_next = 1;
    int w = -1; vk_tex *x = NULL; VkImageView v = vk_tex_by_id(5, &w, &x);   /* made, its view fails: (object, no view) */
    texmemo_t *m = T_texmemo; uint64_t h0 = m->counts[0], m0 = m->counts[1];
    w = -1; vk_tex_by_id(5, &w, &x);   /* the same generation: a hit, as before */
    int same_gen_hit = m->counts[0] == h0 + 1;
    u.off ^= 0x100; mtl_reg_tex(6, &u, NULL);   /* a registration elsewhere: a global retirement */
    h0 = m->counts[0]; m0 = m->counts[1];
    w = -1; VkImageView v2 = vk_tex_by_id(5, &w, &x);
    int missed = m->counts[1] == m0 + 1 && m->counts[0] == h0;
    printf("t_texmemo scenario noview: first view %p (failures %llu), same-generation hit %d, after a retirement %s (view %p)\n", (void *)(uintptr_t)v,
           (unsigned long long)S.view_failures, same_gen_hit, missed ? "looked up again" : "kept", (void *)(uintptr_t)v2);
    return !v && same_gen_hit && missed ? 0 : 1;
}
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    C.tids = t_env("T_TM_TIDS", 6000); C.hot = t_env("T_TM_HOT", 1200); C.frames = t_env("T_TM_FRAMES", 120); C.subs = t_env("T_TM_SUBS", 15);
    C.lookups = t_env("T_TM_LOOKUPS", 800); C.regs = t_env("T_TM_REGS", 80); C.threads = t_env("T_TM_THREADS", 0); C.free_now = t_env("T_TM_FREE_NOW", 0);
    C.reuse = t_env("T_TM_REUSE", 0); C.live = t_env("T_TM_LIVE", 1); C.scenario = t_env("T_TM_SCENARIO", 0); C.events = (unsigned)t_env("T_TM_EVENTS", 0xfff); C.rare = t_env("T_TM_RARE", 30);
    C.poolevery = t_env("T_TM_POOLN_EVERY", 25); if (C.poolevery < 1) C.poolevery = 1;
    vk_rec_profile_on = t_env("T_TM_PROFILE", 0);
    g_t_rng = (uint64_t)strtoull(getenv("T_TM_SEED") ? getenv("T_TM_SEED") : "1", NULL, 0) * 0x9E3779B97F4A7C15ull | 1;
    const char *tr = getenv("T_TM_TRACE"); if (tr && *tr && !(g_t_trace = fopen(tr, "wb"))) { perror(tr); return 2; }
    setvbuf(stderr, NULL, _IONBF, 0);
    vk_tex_memo_init();
    t_pools();
    if (C.scenario == 1) return t_scenario_noview();
    g_t_miss_gen = calloc((size_t)(C.tids + 1) * 5, sizeof *g_t_miss_gen);
    g_t_hot = malloc((size_t)C.hot * sizeof *g_t_hot); g_t_want = malloc((size_t)C.tids + 1); g_t_want2 = malloc(((size_t)C.tids + 1) * sizeof *g_t_want2);
    for (int tid = 1; tid <= C.tids; tid++) {   /* every ID registered to an object of its own at first */
        tex_t t; t_tex_of(atomic_fetch_add(&g_t_serial, 1), &t); mtl_reg_tex(tid, &t, NULL);
        g_t_want[tid] = (int8_t)t_want_of(tid); g_t_want2[tid] = t_below(5) == 0 ? (t_want_of(tid + 7919) == g_t_want[tid] ? -2 : t_want_of(tid + 7919)) : 99;
    }
    for (int i = 0; i < C.hot; i++) g_t_hot[i] = 1 + (int)t_below((unsigned)C.tids);
    pthread_t game[8]; int ngame = C.threads > 8 ? 8 : C.threads;
    for (int i = 0; i < ngame; i++) pthread_create(&game[i], NULL, t_game, (void *)(uintptr_t)(i + 1));
    for (int frame = 0; frame < C.frames; frame++) {
        for (int i = 0; i < C.hot / 50; i++) g_t_hot[t_below((unsigned)C.hot)] = 1 + (int)t_below((unsigned)C.tids);   /* the hot set drifts */
        for (int s = 0; s < C.subs; s++) {
            uint64_t sub = atomic_fetch_add(&g_t_sub, 1) + 1;
            pthread_mutex_lock(&g_tex_mu); t_reap(sub); pthread_mutex_unlock(&g_tex_mu);
            t_walker_events(frame, s == 0);
            for (int i = 0; i < C.lookups; i++) {
                double u = t_unit(); int tid = g_t_hot[(int)(u * u * C.hot) % C.hot];
                int want = g_t_want2[tid] != 99 && t_below(3) == 0 ? g_t_want2[tid] : g_t_want[tid];
                t_lookup(tid, want);
            }
        }
        t_trace_frame(); t_dups();
    }
    atomic_store(&g_t_stop, 1);
    for (int i = 0; i < ngame; i++) pthread_join(game[i], NULL);
    texmemo_t *m = T_texmemo;
    uint64_t r3[64] = {0}; unsigned sets = 0, ways = 0; int r3on = 0;
#if T_R3
    if (m) texmemo_publish(m);
    if (T_texmemo3) { texmemo3_publish(T_texmemo3); for (int i = 0; i < R3C_N; i++) r3[i] = T_texmemo3->c[i]; }
    vk_tex_r3_report((uint64_t)C.frames);
    sets = g_tex_r3_sets; ways = g_tex_r3_ways; r3on = g_tex_r3;
    if (vk_rec_profile_on && T_texmemo3 && m) {   /* the profile's causes and R3's counts agree: cause 2 = every refusal */
        uint64_t refused = 0; for (int i = R3C_REJ_GEN; i <= R3C_NE_UNSETTLED; i++) refused += r3[i];
        if (refused != m->why[2]) { S.count_errors++; fprintf(stderr, "t_texmemo: R3 refusals %llu, the memo's cause 2 %llu\n", (unsigned long long)refused, (unsigned long long)m->why[2]); }
    }
    uint64_t refused = r3[R3C_REJ_GEN] + r3[R3C_REJ_POOL] + r3[R3C_REJ_TEX] + r3[R3C_REJ_IMG];
    uint64_t inelig = r3[R3C_NE_OFF] + r3[R3C_NE_EMPTY] + r3[R3C_NE_NOVIEW] + r3[R3C_NE_NOSTAMP] + r3[R3C_NE_UNSETTLED];
#else
    uint64_t refused = 0, inelig = 0;
    enum { R3C_PASS, R3C_REJ_GEN, R3C_REJ_POOL, R3C_REJ_TEX, R3C_REJ_IMG, R3C_NE_OFF, R3C_NE_EMPTY, R3C_NE_NOVIEW, R3C_NE_NOSTAMP, R3C_NE_UNSETTLED,
           R3C_LOWERED, R3C_EVICT_LIVE, R3C_CLASS, R3C_CLASS_SKIP, R3C_OLD, R3C_OLD_SKIP };
#endif
    if (g_t_trace) fclose(g_t_trace);
    uint64_t tl[3] = {0}; vk_tex_lookup_counters(tl);
    printf("t_texmemo: R3 %d (%u sets x %u ways) lookups %llu (memo hits %llu, misses %llu, uncached %llu) retirements %llu; "
           "truth mismatches %llu (checked %llu, concurrent skipped %llu, of them for the lookup's own change %llu); per-submission misses %llu; unrouted kept %llu; duplicate keys %llu; count errors %llu; "
           "r3 passed %llu refused %llu (generation %llu pool %llu texture %llu image %llu) not eligible %llu (off %llu empty %llu view %llu stamps %llu unsettled %llu) lowered %llu evicted-live %llu; "
           "oracle class %llu (skipped %llu) old %llu (skipped %llu); ID cache slow %llu checks %llu; objects %llu (late whole %llu, late rebuilt %llu, released %llu, freed %llu, reused %llu), "
           "images %llu (upgraded %llu, evicted %llu, rebuilt %llu), content checks %llu, registrations %llu, view failures %llu, game events %llu\n",
           r3on, sets, ways, (unsigned long long)S.lookups, (unsigned long long)S.hits, (unsigned long long)S.misses, (unsigned long long)S.bypassed, (unsigned long long)(m ? m->counts[2] : 0),
           (unsigned long long)S.mismatches, (unsigned long long)S.checked, (unsigned long long)S.skipped, (unsigned long long)S.skipped_self, (unsigned long long)S.per_sub, (unsigned long long)S.unrouted, (unsigned long long)S.dups, (unsigned long long)S.count_errors,
           (unsigned long long)r3[R3C_PASS], (unsigned long long)refused, (unsigned long long)r3[R3C_REJ_GEN], (unsigned long long)r3[R3C_REJ_POOL], (unsigned long long)r3[R3C_REJ_TEX], (unsigned long long)r3[R3C_REJ_IMG],
           (unsigned long long)inelig, (unsigned long long)r3[R3C_NE_OFF], (unsigned long long)r3[R3C_NE_EMPTY], (unsigned long long)r3[R3C_NE_NOVIEW], (unsigned long long)r3[R3C_NE_NOSTAMP], (unsigned long long)r3[R3C_NE_UNSETTLED],
           (unsigned long long)r3[R3C_LOWERED], (unsigned long long)r3[R3C_EVICT_LIVE], (unsigned long long)r3[R3C_CLASS], (unsigned long long)r3[R3C_CLASS_SKIP], (unsigned long long)r3[R3C_OLD], (unsigned long long)r3[R3C_OLD_SKIP],
           (unsigned long long)tl[1], (unsigned long long)tl[2], (unsigned long long)S.objects, (unsigned long long)S.late_whole, (unsigned long long)S.late_rebuilt, (unsigned long long)S.released,
           (unsigned long long)S.freed, (unsigned long long)S.reused, (unsigned long long)S.images, (unsigned long long)S.upgraded, (unsigned long long)S.evicted, (unsigned long long)S.rebuilt,
           (unsigned long long)S.content_checks, (unsigned long long)S.regs, (unsigned long long)S.view_failures, (unsigned long long)S.game_events);
    return S.mismatches || S.per_sub || S.unrouted || S.dups || S.count_errors ? 1 : 0;
}
