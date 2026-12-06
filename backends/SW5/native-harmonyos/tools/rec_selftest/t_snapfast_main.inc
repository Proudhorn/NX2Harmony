/* P8 R6 host test (snapfast_gen.py): the driver. Usage: t_snapfast <seed> <captures>; T_SF_CASES (default "abc"):
     a  merge: random worlds (owner pools, nested and straddling views, aliases, touching pools, lazy pools backed at their
        first miss) and captures (bindings in, across, between and past the pools, repeats, calls, jumps, draws, sizes 16 B -
        64 KiB, ranges past the top of the address space): ucap_build the old way, with TOTK_VK_SNAP_FAST=1 and with its loop
        through vk_resolve (the test's reference) give the same ranges, draw counts, lazy-backing and skipped-pool calls in
        the same order, and the same lookup notes (watch_hit); TOTK_VK_SNAP_FAST_CHECK=1 on some finds nothing.
     b  merge while the pools change: at a random query of the merge a pool goes (the one holding the query) or comes;
        both paths see it at the same query and must still agree.
     c  copies: random inline-update logs (fences on both sides of the capture's done mark), GPU writes in flight, staged
        and direct captures, A1-held captures with drops, 0-2 helpers that come late or not at all, begins refused, M1
        counts on: snapshot_ubos_inner the old way and with TOTK_VK_SNAP_FAST=3 give the same snapshot table (ranges,
        buffers, offsets), the same arena bytes, statistics and M1 counts; CHECK=1 and CHECK=3 find nothing; plain ranges
        over 16 KiB were cut into pieces and the walker's own share (the copies with overlays) ran after the publication.
     d  threads (for TSan): two game threads capturing (A1, memo on), one thread changing the pools under g_pool_mu, the
        walker snapshotting with parallel copies and 2 helpers.
   T_SF_FAULT=memogen|memoend (cases a, b) or overlay|droppart (case c, with CHECK=1): the fault must be seen (a difference,
   and the check's count); T_SF_ABORT=overlay|droppart: case c with CHECK=2 must abort at the first mismatch. */
enum { T_MEM = 48u << 20 };
static uint8_t *g_mem;
static uint64_t TA(uint64_t off) { return (uint64_t)(uintptr_t)g_mem + off; }
static unsigned t_fail;
#define T_CHECK(cond, ...) do { if (!(cond)) { if (t_fail++ < 20) { fprintf(stderr, "CHECK: " __VA_ARGS__); fputc('\n', stderr); } } } while (0)
static __thread uint64_t w_rng = 1;   /* per thread: case d's game threads make captures too */
static uint64_t wr(void) { w_rng ^= w_rng << 13; w_rng ^= w_rng >> 7; w_rng ^= w_rng << 17; return w_rng; }
static uint64_t wrn(uint64_t n) { return n ? wr() % n : 0; }

/* ---------- the world (g_pool_mu) ---------- */
typedef struct { uint64_t lo, hi; int backed; } t_lazy;
enum { T_POOLS = 96 };
static pool_ent t_pools[T_POOLS]; static int t_npools;
static t_lazy t_lazies[6]; static int t_nlazy;
static pool_ent t_extra[4]; static int t_extra_on[4];   /* case d: pools the changer adds and removes */
static pool_ent *t_add(pool_ent *p, int kind, uint64_t base, uint64_t end, pool_ent *owner, uint64_t off, unsigned id) {   /* g_pool_mu held */
    memset(p, 0, sizeof *p);
    p->lo = p->base = base; p->hi = p->end = end; p->kind = kind; p->fd = -1; p->owner = owner; p->off = off;
    p->buf = (VkBuffer)(uintptr_t)(0x100000 + id);
    if (g_npool == g_cappool) { g_cappool = g_cappool ? 2 * g_cappool : 64; g_pools = realloc(g_pools, (size_t)g_cappool * sizeof *g_pools); }
    g_pools[g_npool++] = p;
    return p;
}
static pool_ent *t_pool(int kind, uint64_t base, uint64_t end, pool_ent *owner, uint64_t off) {
    if (t_npools == T_POOLS) DIE("test pools");
    pool_ent *p = &t_pools[t_npools]; return t_add(p, kind, base, end, owner, off, (unsigned)t_npools++);
}
static void t_alias(uint64_t va, uint64_t end, pool_ent *owner, uint64_t off) {
    if (g_nalias == g_capalias) { g_capalias = g_capalias ? 2 * g_capalias : 64; g_alias = realloc(g_alias, (size_t)g_capalias * sizeof *g_alias); }
    g_alias[g_nalias++] = (alias_ent){va, end, owner, off};
}
static void world_make(uint64_t seed) {
    pthread_mutex_lock(&g_pool_mu);
    w_rng = seed * 0x9e3779b97f4a7c15ull | 1; for (int i = 0; i < 4; i++) wr();
    t_npools = 0; g_npool = 0; g_nalias = 0; t_nlazy = 0;
    uint64_t at = 4096 * (1 + wrn(16));
    pool_ent *own[16]; int nown = 0;
    for (int i = 0, n = 3 + (int)wrn(6); i < n; i++) {
        uint64_t size = 4096 * (8 + wrn(wrn(4) ? 256 : 1024));
        if (at + size > T_MEM / 2 - (1u << 20)) break;
        own[nown++] = t_pool(K_OWN, TA(at), TA(at + size), NULL, 0);
        uint64_t gap = wrn(3) == 0 ? 0 : 4096 * (1 + wrn(48));   /* a third touch the next pool */
        if (gap && wrn(3) == 0 && t_nlazy < 6) t_lazies[t_nlazy++] = (t_lazy){TA(at + size), TA(at + size + gap), 0};   /* a lazy pool in the gap */
        at += size + gap;
    }
    for (int i = 0, n = (int)wrn(4); i < n && nown; i++) {   /* views: inside an owner, or past its end (a different winner there) */
        pool_ent *o = own[wrn((uint64_t)nown)]; uint64_t osz = o->end - o->base;
        uint64_t off = 4096 * wrn(osz / 4096), size = 4096 * (1 + wrn(wrn(2) ? osz / 4096 : 64));
        if (o->base + off + size > TA(T_MEM / 2)) size = TA(T_MEM / 2) - o->base - off;
        if (size) t_pool(K_VIEW, o->base + off, o->base + off + size, o, off);
    }
    for (int i = 0, n = (int)wrn(5); i < n && nown; i++) {   /* aliases: in the upper half, some touching, one in a while over a pool */
        pool_ent *o = own[wrn((uint64_t)nown)]; uint64_t size = 4096 * (1 + wrn(64));
        uint64_t va = wrn(6) ? TA(T_MEM / 2 + 4096 * wrn((T_MEM / 2 - size - 4096) / 4096)) : o->base + 4096 * wrn((o->end - o->base) / 4096);
        if (va + size > TA(T_MEM)) continue;
        t_alias(va, va + size, o, 4096 * wrn((o->end - o->base) / 4096 + 1));
        if (wrn(2)) { uint64_t v2 = va + size, s2 = 4096 * (1 + wrn(16)); if (v2 + s2 <= TA(T_MEM)) t_alias(v2, v2 + s2, o, 0); }
    }
    for (int i = 0; i < 4; i++) t_extra_on[i] = 0;
    span_changed();
    pthread_mutex_unlock(&g_pool_mu);
}
static int lazy_back(uintptr_t a, uintptr_t b);
static void world_change(uint64_t a) {   /* case b: the pool holding a goes, or (none) a pool comes over a */
    pthread_mutex_lock(&g_pool_mu);
    int gone = 0;
    for (int i = 0; i < g_npool && !gone; i++) if (g_pools[i]->base <= a && a < g_pools[i]->end) { g_pools[i] = g_pools[--g_npool]; gone = 1; }
    for (int i = 0; i < g_nalias && !gone; i++) if (g_alias[i].va <= a && a < g_alias[i].end) { g_alias[i] = g_alias[--g_nalias]; gone = 1; }
    if (!gone && a >= TA(0) && a < TA(T_MEM / 2) && t_npools < T_POOLS) { uint64_t lo = a & ~(uint64_t)4095; t_pool(K_OWN, lo, lo + 65536, NULL, 0); }
    span_changed();
    pthread_mutex_unlock(&g_pool_mu);
}

/* ---------- the calls the merge makes besides the index: logged per thread, compared between paths ---------- */
typedef struct { uint64_t kind, a, b; } t_note;
static __thread t_note *t_log; static __thread int t_nlog, t_caplog;
static void t_note_add(uint64_t kind, uint64_t a, uint64_t b) {
    if (t_nlog == t_caplog) { t_caplog = t_caplog ? 2 * t_caplog : 256; t_log = realloc(t_log, (size_t)t_caplog * sizeof *t_log); }
    t_log[t_nlog++] = (t_note){kind, a, b};
}
static int lazy_back(uintptr_t a, uintptr_t b) {
    t_note_add(1, a, b);
    pthread_mutex_lock(&g_pool_mu);
    int ok = 0;
    for (int i = 0; i < t_nlazy && !ok; i++) if (!t_lazies[i].backed && t_lazies[i].lo <= a && b <= t_lazies[i].hi && t_npools < T_POOLS) {
        t_lazies[i].backed = 1; t_pool(K_OWN, t_lazies[i].lo, t_lazies[i].hi, NULL, 0); span_changed(); ok = 1;
    }
    pthread_mutex_unlock(&g_pool_mu);
    return ok;
}
static void skipped_hit(uintptr_t a) { t_note_add(2, a, 0); }
/* every pool query of a merge, the same in both paths: the memo path's sf_in_pool says so first (g_sf_test_query), so its
   own vk_resolve of that query is not counted again */
static __thread int t_skip_hook;
static __thread uint64_t t_queries, t_change_at;
static void t_query(uint64_t a, uint64_t b) {
    (void)b;
    if (++t_queries == t_change_at) world_change(a);
}
static void t_memo_query(uint64_t a, uint64_t b) { t_skip_hook = 1; t_query(a, b); }
int vk_resolve(uint64_t addr, uint64_t len, VkBuffer *buf, uint64_t *off) {
    if (t_skip_hook) t_skip_hook = 0; else t_query(addr, addr + len);
    return resolve_local(addr, len, buf, off, NULL, VK_LOOKUP_OTHER);
}

/* ---------- command streams ---------- */
typedef struct { uint8_t *p; size_t n, cap; } t_stream;
static void st_put(t_stream *s, uint32_t op, const void *pl, uint32_t pn) {
    uint32_t size = 8 + ((pn + 7) & ~7u);
    if (s->n + size > s->cap) { s->cap = (s->n + size) * 2 + 256; s->p = realloc(s->p, s->cap); }
    op_hdr h = {op, size}; memcpy(s->p + s->n, &h, 8); memset(s->p + s->n + 8, 0, size - 8); if (pn && pl) memcpy(s->p + s->n + 8, pl, pn);
    s->n += size;
}
typedef struct { uint64_t a, n; } t_bind;
static __thread t_bind t_binds[8192]; static __thread int t_nbind;
static t_bind t_target(void) {   /* a uniform binding's range */
    uint64_t r = wrn(100), size = wrn(4) ? 16 * (1 + wrn(256)) : 16 * (1 + wrn(4096)), a;
    if (r < 8 && t_nbind) return t_binds[wrn((uint64_t)t_nbind)];   /* the same binding again */
    pthread_mutex_lock(&g_pool_mu);
    if (r < 70 && g_npool) {
        const pool_ent *p = g_pools[wrn((uint64_t)g_npool)]; uint64_t sz = p->end - p->base, align = wrn(2) ? 256 : 16;
        a = p->base + (wrn(sz) / align) * align;
        if (wrn(6) == 0) a = p->end - 16 * (1 + wrn(64));   /* across the end, into a neighbour or a gap */
    } else if (r < 80 && g_nalias) { const alias_ent *x = &g_alias[wrn((uint64_t)g_nalias)]; a = x->va + 16 * wrn((x->end - x->va) / 16); }
    else if (r < 92) a = TA(16 * wrn(T_MEM / 16 - 4096));   /* anywhere: pools, gaps, lazy pools */
    else if (r < 95) { a = UINT64_MAX - 16 * wrn(256); size = 4096; }   /* past the top of the address space */
    else { a = TA(16 * wrn(T_MEM / 32)); size = wrn(2) ? 0 : 65536 + 16; }   /* not a binding collect_ubos takes */
    pthread_mutex_unlock(&g_pool_mu);
    if (size <= 65536 && a + size >= a && a + size > TA(T_MEM)) size = TA(T_MEM) - a;   /* stays in the guest memory */
    t_bind b = {a, size};
    if (t_nbind < 8192) t_binds[t_nbind++] = b;
    return b;
}
static __thread uint32_t t_draw_ops;
static void st_fill(t_stream *s, int ops, int depth, t_stream *subs, int *nsub) {
    for (int i = 0; i < ops; i++) {
        uint64_t r = wrn(100);
        if (r < 55) { t_bind b = t_target(); p_bind_buf pb = {(int32_t)wrn(5), (int32_t)wrn(14), b.a, b.n}; st_put(s, OP_BIND_UBO, &pb, sizeof pb); }
        else if (r < 75) { st_put(s, wrn(2) ? OP_DRAW : OP_DRAW_IDX, NULL, 24); t_draw_ops++; }
        else if (r < 78 && depth < 2 && *nsub < 15) {
            t_stream *sub = &subs[(*nsub)++]; sub->n = 0;
            st_fill(sub, 5 + (int)wrn(40), depth + 1, subs, nsub); st_put(sub, OP_END, NULL, 0);
            const uint8_t *target = sub->p; st_put(s, OP_CALL, &target, 8);
        } else st_put(s, wrn(2) ? OP_BARRIER : OP_SCISSOR, NULL, 8 * wrn(4));
    }
}
typedef struct { t_stream main[3], tail[3], subs[16]; uint64_t h[3]; int n; uint32_t draws; } t_capture_in;
static void capture_make(t_capture_in *c, int ops) {
    c->n = 1 + (int)wrn(3); t_draw_ops = 0; t_nbind = 0; int nsub = 0;
    for (int k = 0; k < c->n; k++) {
        c->main[k].n = 0; c->tail[k].n = 0;
        st_fill(&c->main[k], ops / c->n + (int)wrn(20), 0, c->subs, &nsub);
        if (wrn(3) == 0) {   /* the stream goes on elsewhere */
            st_fill(&c->tail[k], 1 + (int)wrn(30), 0, c->subs, &nsub); st_put(&c->tail[k], OP_END, NULL, 0);
            const uint8_t *to = c->tail[k].p; st_put(&c->main[k], OP_JUMP, &to, 8);
        } else st_put(&c->main[k], OP_END, NULL, 0);
    }
    for (int k = 0; k < c->n; k++) c->h[k] = (uint64_t)(uintptr_t)c->main[k].p;   /* after every stream is complete (no realloc after) */
    c->draws = t_draw_ops;
}

/* ---------- a and b: the merge ---------- */
typedef struct { int n; uint64_t lo[4096], hi[4096]; uint32_t draws; int nlog; t_note log[4096]; uint64_t watch; } t_merge_out;
static t_merge_out t_mo[3];
static void merge_run(t_capture_in *in, uint64_t seed, int path, uint64_t change_at, t_merge_out *o) {
    world_make(seed);
    t_nlog = 0; t_skip_hook = 0; t_queries = 0; t_change_at = change_at;
    uint64_t w0 = atomic_load(&t_watch_hits);
    g_sf_mode = path ? SF_MEMO : 0; g_sf_test_ref = path == 2; g_sf_test_query = path == 1 ? t_memo_query : NULL;
    ucap_t *u = ucap_build(in->h, in->n, 0);
    o->n = u->n < 4096 ? u->n : 4096; for (int i = 0; i < o->n; i++) { o->lo[i] = u->lo[i]; o->hi[i] = u->hi[i]; }
    o->draws = u->draws; o->nlog = t_nlog < 4096 ? t_nlog : 4096; memcpy(o->log, t_log, (size_t)o->nlog * sizeof *t_log);
    o->watch = atomic_load(&t_watch_hits) - w0;
    ucap_free(u);
    g_sf_test_query = NULL; g_sf_test_ref = 0; t_change_at = 0;
}
static int merge_same(const t_merge_out *x, const t_merge_out *y) {
    if (x->n != y->n || x->draws != y->draws || x->nlog != y->nlog || x->watch != y->watch) return 0;
    for (int i = 0; i < x->n; i++) if (x->lo[i] != y->lo[i] || x->hi[i] != y->hi[i]) return 0;
    for (int i = 0; i < x->nlog; i++) if (x->log[i].kind != y->log[i].kind || x->log[i].a != y->log[i].a || x->log[i].b != y->log[i].b) return 0;
    return 1;
}
static void case_merge(uint64_t seed, int captures, int changes, int want_diff, const char *name) {
    t_capture_in in; memset(&in, 0, sizeof in);
    uint64_t diff = 0, ranges = 0, cands = 0, hits0 = atomic_load(&g_sf_n[SFC_HIT]), look0 = atomic_load(&g_sf_n[SFC_LOOK]), lazies = 0, notes = 0, checked = 0;
    for (int c = 0; c < captures; c++) {
        uint64_t s = seed * 1000003 + (uint64_t)c;
        world_make(s); capture_make(&in, 40 + (int)wrn(c % 7 == 0 ? 2000 : 400));
        uint64_t at = changes ? 1 + wrn(80) : 0;
        for (int p = 0; p < 3; p++) merge_run(&in, s, p, at, &t_mo[p]);
        int same = merge_same(&t_mo[0], &t_mo[1]) && merge_same(&t_mo[0], &t_mo[2]);
        if (!same) { diff++; if (!want_diff) T_CHECK(0, "%s: capture %d (seed %llu): old %d ranges, memo %d, reference %d; notes %d / %d / %d, watch %llu / %llu", name, c,
                                                     (unsigned long long)s, t_mo[0].n, t_mo[1].n, t_mo[2].n, t_mo[0].nlog, t_mo[1].nlog, t_mo[2].nlog,
                                                     (unsigned long long)t_mo[0].watch, (unsigned long long)t_mo[1].watch); }
        if (t_mo[0].draws != in.draws) T_CHECK(0, "%s: capture %d: %u draws counted, %u in the streams", name, c, t_mo[0].draws, in.draws);
        ranges += (uint64_t)t_mo[0].n; cands += (uint64_t)t_nbind; notes += (uint64_t)t_mo[0].nlog;
        for (int i = 0; i < t_mo[0].nlog; i++) lazies += t_mo[0].log[i].kind == 1;
        if (!changes && !want_diff && c % 16 == 0) {   /* TOTK_VK_SNAP_FAST_CHECK=1: the memo path checks itself */
            uint64_t bad0 = atomic_load(&g_sf_n[SFC_CHK_MERGE_BAD]) + atomic_load(&g_sf_n[SFC_CHK_MEMO_BAD]);
            g_sf_check = 1; merge_run(&in, s, 1, 0, &t_mo[1]); g_sf_check = 0; checked++;
            T_CHECK(atomic_load(&g_sf_n[SFC_CHK_MERGE_BAD]) + atomic_load(&g_sf_n[SFC_CHK_MEMO_BAD]) == bad0, "%s: capture %d: the check found a mismatch", name, c);
        }
    }
    uint64_t hits = atomic_load(&g_sf_n[SFC_HIT]) - hits0, look = atomic_load(&g_sf_n[SFC_LOOK]) - look0;
    if (want_diff) printf("%s %s: %llu of %d captures differ from the old merge\n", diff ? "PASS" : "FAIL", name, (unsigned long long)diff, captures);
    else printf("%s %s: %d captures, %llu candidates, %llu ranges, %llu lazy-backing / skipped notes (%llu backings tried), the same in all three paths; "
                "memo queries %llu, hits %llu (%.1f%%); %llu captures with CHECK=1, nothing found\n", diff || t_fail ? "FAIL" : "PASS", name, captures,
                (unsigned long long)cands, (unsigned long long)ranges, (unsigned long long)notes, (unsigned long long)lazies,
                (unsigned long long)(hits + look), (unsigned long long)hits, hits + look ? 100.0 * hits / (hits + look) : 0, (unsigned long long)checked);
}

/* ---------- c: the copies ---------- */
static void ublog_make(int n, uint64_t done) {
    static ub_ent ents[64]; static uint8_t data[64][1024]; static uint64_t maxhi[64];
    g_nub = 0; g_ub = ents; g_ub_maxhi = maxhi; g_ub_lo = UINT64_MAX; g_ub_hi = 0; g_ub_maxlen = 0;
    for (int i = 0; i < n && t_nbind; i++) {
        t_bind b = t_binds[wrn((uint64_t)t_nbind)];
        if (!b.n || b.n > 65536 || b.a + b.n < b.a || b.a < TA(0) || b.a + b.n > TA(T_MEM)) continue;
        uint64_t lo = b.a + 4 * wrn(b.n / 4 + 1), len = 4 * (1 + wrn(256));
        if (lo > TA(0) + 64 && wrn(4) == 0) lo -= 64;   /* starting before the binding */
        if (lo + len > TA(T_MEM)) continue;
        uint64_t fr = wrn(4), fence = fr == 0 ? 0 : fr == 1 ? done : fr == 2 ? done - 1 : done + 1 + wrn(3);
        for (uint64_t k = 0; k < len; k++) data[i][k] = (uint8_t)wr();
        ub_ent e = {lo, lo + len, 1 + wrn(1000), fence, 0, data[i]};
        int j = g_nub++; while (j && ents[j - 1].lo > lo) { ents[j] = ents[j - 1]; j--; }
        ents[j] = e;
    }
    for (int i = 0; i < g_nub; i++) {
        maxhi[i] = i && maxhi[i - 1] > ents[i].hi ? maxhi[i - 1] : ents[i].hi;
        if (ents[i].lo < g_ub_lo) g_ub_lo = ents[i].lo;
        if (ents[i].hi > g_ub_hi) g_ub_hi = ents[i].hi;
        if (ents[i].hi - ents[i].lo > g_ub_maxlen) g_ub_maxlen = ents[i].hi - ents[i].lo;
    }
}
typedef struct { int n; snap_t s[4096]; uint8_t *bytes; size_t nbytes, cap; uint64_t stat_bytes, ranges, m1[3], ft, draws; } t_snap_out;
static t_snap_out t_so[2];
static void snap_run(t_capture_in *in, ucap_t *held, int mode, t_snap_out *o) {
    g_sf_mode = mode; g_sar_cur = -1; g_m1_snap_frame++;
    uint64_t sb = g_stat_snap_bytes, sr = g_stat_snap_ranges, m1[3] = {g_rec.snap_bytes[0], g_rec.snap_bytes[1], g_rec.snap_bytes[2]}, ft = t_ft_bytes;
    if (held) g_a1_snap_hold = 1;
    snapshot_ubos_inner(in->h, in->n, held);
    o->n = g_nsnap < 4096 ? g_nsnap : 4096; o->nbytes = 0;
    for (int i = 0; i < o->n; i++) {
        o->s[i] = g_snap[i]; size_t sz = (size_t)(g_snap[i].hi - g_snap[i].lo);
        if (o->nbytes + sz > o->cap) { o->cap = (o->nbytes + sz) * 2; o->bytes = realloc(o->bytes, o->cap); }
        memcpy(o->bytes + o->nbytes, g_snap[i].cpu, sz); o->nbytes += sz;
    }
    o->stat_bytes = g_stat_snap_bytes - sb; o->ranges = g_stat_snap_ranges - sr; o->ft = t_ft_bytes - ft; o->draws = t_sub_draws;
    for (int k = 0; k < 3; k++) o->m1[k] = g_rec.snap_bytes[k] - m1[k];
}
static int snap_same(const t_snap_out *x, const t_snap_out *y, char *why, size_t nwhy) {
    if (x->n != y->n) { snprintf(why, nwhy, "%d entries against %d", x->n, y->n); return 0; }
    for (int i = 0; i < x->n; i++)
        if (x->s[i].lo != y->s[i].lo || x->s[i].hi != y->s[i].hi || x->s[i].buf != y->s[i].buf || x->s[i].off != y->s[i].off || x->s[i].dead != y->s[i].dead) {
            snprintf(why, nwhy, "entry %d differs", i); return 0; }
    if (x->nbytes != y->nbytes || memcmp(x->bytes, y->bytes, x->nbytes)) { snprintf(why, nwhy, "arena bytes differ"); return 0; }
    if (x->stat_bytes != y->stat_bytes || x->ranges != y->ranges || x->ft != y->ft || x->draws != y->draws) { snprintf(why, nwhy, "statistics differ"); return 0; }
    for (int k = 0; k < 3; k++) if (x->m1[k] != y->m1[k]) { snprintf(why, nwhy, "M1 count %d differs (%llu / %llu)", k, (unsigned long long)x->m1[k], (unsigned long long)y->m1[k]); return 0; }
    return 1;
}
static void case_copy(uint64_t seed, int captures, int check, int want_diff, const char *name) {
    t_capture_in in; memset(&in, 0, sizeof in);
    uint64_t diff = 0, forks0 = atomic_load(&g_sf_n[SFC_FORK]), over0 = atomic_load(&g_sf_n[SFC_OVERLAID]), helped0 = atomic_load(&t_side_by_helpers);
    uint64_t cut0 = atomic_load(&g_sf_n[SFC_CUT]), owns0 = atomic_load(&t_side_owns);
    uint64_t chk0 = atomic_load(&g_sf_n[SFC_CHK_CAPS]), bad0 = atomic_load(&g_sf_n[SFC_CHK_BYTES_BAD]) + atomic_load(&g_sf_n[SFC_CHK_STRUCT_BAD]) +
             atomic_load(&g_sf_n[SFC_CHK_MERGE_BAD]) + atomic_load(&g_sf_n[SFC_CHK_REREAD]), refused0 = atomic_load(&t_side_refused);
    uint64_t held_n = 0, staged_n = 0, bytes = 0, segs = 0;
    for (int c = 0; c < captures; c++) {
        uint64_t s = seed * 7919 + (uint64_t)c;
        world_make(s); capture_make(&in, 60 + (int)wrn(c % 5 == 0 ? 3000 : 600));
        atomic_store(&g_done, 1000);
        pthread_mutex_lock(&g_gw_mu);
        g_ngw = (int)wrn(3);
        if (!t_nbind) g_ngw = 0;
        for (int i = 0; i < g_ngw; i++) { t_bind b = t_binds[wrn((uint64_t)t_nbind)]; t_gw[i].lo = b.a; t_gw[i].hi = b.a + 64; t_gw[i].fence = wrn(2) ? 0 : 1000 + wrn(2); }
        pthread_mutex_unlock(&g_gw_mu);
        ublog_make((int)wrn(14), 1000);
        g_sar[0].release = wrn(3) == 0 ? 2000 : 0;   /* the arena still in use on the GPU: the capture is staged */
        staged_n += g_sar[0].release > 1000;
        vk_rec_profile_on = wrn(2); T_rec.active = vk_rec_profile_on;
        ucap_t *held = NULL;
        if (wrn(4) == 0) {   /* A1: captured earlier (at the game's submit), GPU writes logged since drop ranges at its use */
            g_sf_mode = SF_MEMO; held = ucap_build(in.h, in.n, 1); held_n++;
            pthread_mutex_lock(&g_gw_mu);
            if (g_ngw < 16 && held->n) { int i = (int)wrn((uint64_t)held->n); t_gw[g_ngw].lo = held->lo[i]; t_gw[g_ngw].hi = held->lo[i] + 16; t_gw[g_ngw++].fence = 0; }
            pthread_mutex_unlock(&g_gw_mu);
        }
        snap_run(&in, held, 0, &t_so[0]);
        pthread_mutex_lock(&t_side_mu); t_side.helpers = (int)wrn(3); t_side.refuse = wrn(5) == 0; pthread_mutex_unlock(&t_side_mu);
        g_sf_min = wrn(2) ? 16 << 10 : 64 << 10; g_sf_check = check;
        snap_run(&in, held, SF_MEMO | SF_FORK, &t_so[1]);
        g_sf_check = 0;
        char why[160] = "";
        if (!snap_same(&t_so[0], &t_so[1], why, sizeof why)) {
            diff++;
            if (!want_diff) T_CHECK(0, "%s: capture %d (seed %llu, %s, %d helpers): %s", name, c, (unsigned long long)s, held ? "A1-held" : g_sar[0].release > 1000 ? "staged" : "direct",
                                    t_side.helpers, why);
        }
        bytes += t_so[0].nbytes; segs += (uint64_t)t_so[0].n;
        if (held) ucap_free(held);
        vk_rec_profile_on = 0; T_rec.active = 0;
    }
    uint64_t forks = atomic_load(&g_sf_n[SFC_FORK]) - forks0, over = atomic_load(&g_sf_n[SFC_OVERLAID]) - over0, helped = atomic_load(&t_side_by_helpers) - helped0;
    uint64_t cut = atomic_load(&g_sf_n[SFC_CUT]) - cut0, owns = atomic_load(&t_side_owns) - owns0;
    uint64_t chk = atomic_load(&g_sf_n[SFC_CHK_CAPS]) - chk0, bad = atomic_load(&g_sf_n[SFC_CHK_BYTES_BAD]) + atomic_load(&g_sf_n[SFC_CHK_STRUCT_BAD]) +
             atomic_load(&g_sf_n[SFC_CHK_MERGE_BAD]) + atomic_load(&g_sf_n[SFC_CHK_REREAD]) - bad0, refused = atomic_load(&t_side_refused) - refused0;
    if (want_diff) printf("%s %s: %llu of %d captures differ from the old copies; the check (CHECK=%d) counted %llu mismatches\n",
                          diff && (!check || bad) ? "PASS" : "FAIL", name, (unsigned long long)diff, captures, check, (unsigned long long)bad);
    else {
        int ok = !diff && !t_fail && forks && over && helped && cut && owns && (!check || (chk && !bad));
        printf("%s %s: %d captures (%llu A1-held, %llu staged), %llu entries, %.1f MiB; %llu forks, %llu copies with overlays by the walker (its own share "
               "after the publication in %llu forks), %llu plain ranges over 16 KiB cut into pieces, %llu parts by helpers, %llu begins refused; snapshot "
               "table, arena bytes, statistics and M1 counts the same%s\n", ok ? "PASS" : "FAIL", name, captures,
               (unsigned long long)held_n, (unsigned long long)staged_n, (unsigned long long)segs, bytes / 1048576.0, (unsigned long long)forks,
               (unsigned long long)over, (unsigned long long)owns, (unsigned long long)cut, (unsigned long long)helped, (unsigned long long)refused, "");
        if (check) printf("     (CHECK=%d: %llu forks checked, %llu mismatches)\n", check, (unsigned long long)chk, (unsigned long long)bad);
    }
}

/* ---------- d: threads ---------- */
static _Atomic int t_stop;
static _Atomic uint64_t t_game_caps, t_changes, t_walker_snaps;
static void *t_game(void *arg) {
    uint64_t seed = (uint64_t)(uintptr_t)arg; w_rng = seed | 1;
    t_capture_in *in = calloc(1, sizeof *in);
    while (!atomic_load(&t_stop)) {
        /* bindings over the initial world's pools (read under g_pool_mu by t_target) */
        capture_make(in, 200 + (int)wrn(400));
        ucap_t *u = ucap_build(in->h, in->n, 1);
        for (int i = 0; i < u->n; i++) if (u->hi[i] <= u->lo[i]) DIE("a capture range [%llx, %llx)", (unsigned long long)u->lo[i], (unsigned long long)u->hi[i]);
        ucap_free(u); atomic_fetch_add(&t_game_caps, 1);
    }
    return NULL;
}
static void *t_changer(void *arg) {
    (void)arg; uint64_t k = 0;
    while (!atomic_load(&t_stop)) {
        pthread_mutex_lock(&g_pool_mu);
        int i = (int)(k++ % 4);
        if (t_extra_on[i]) { for (int j = 0; j < g_npool; j++) if (g_pools[j] == &t_extra[i]) { g_pools[j] = g_pools[--g_npool]; break; } t_extra_on[i] = 0; }
        else { t_add(&t_extra[i], K_OWN, TA(T_MEM / 2 - (uint64_t)(4 - i) * (256u << 10)), TA(T_MEM / 2 - (uint64_t)(3 - i) * (256u << 10)), NULL, 0, 900 + (unsigned)i); t_extra_on[i] = 1; }
        span_changed();
        pthread_mutex_unlock(&g_pool_mu);
        atomic_fetch_add(&t_changes, 1);
        struct timespec d = {0, 30000}; nanosleep(&d, NULL);
    }
    return NULL;
}
static void case_threads(uint64_t seed, int snaps) {
    world_make(seed);
    pthread_mutex_lock(&g_gw_mu); g_ngw = 0; pthread_mutex_unlock(&g_gw_mu);
    g_sf_mode = SF_MEMO | SF_FORK; g_sf_min = 16 << 10;
    pthread_mutex_lock(&t_side_mu); t_side.helpers = 2; t_side.refuse = 0; pthread_mutex_unlock(&t_side_mu);
    pthread_t g[2], ch;
    for (int i = 0; i < 2; i++) if (pthread_create(&g[i], NULL, t_game, (void *)(uintptr_t)(seed * 31 + (uint64_t)i))) DIE("thread");
    if (pthread_create(&ch, NULL, t_changer, NULL)) DIE("thread");
    t_capture_in *in = calloc(1, sizeof *in);
    uint64_t forks0 = atomic_load(&g_sf_n[SFC_FORK]);
    g_is_walker = 1;
    for (int i = 0; i < snaps; i++) {
        capture_make(in, 300 + (int)wrn(1500));
        ublog_make((int)wrn(10), 1000); atomic_store(&g_done, 1000); g_sar[0].release = 0;
        g_sar_cur = -1; snapshot_ubos_inner(in->h, in->n, NULL);
        for (int k = 1; k < g_nsnap; k++) if (g_snap[k].lo < g_snap[k - 1].hi) DIE("snapshot entries overlap");
        atomic_fetch_add(&t_walker_snaps, 1);
    }
    g_is_walker = 0;
    atomic_store(&t_stop, 1);
    for (int i = 0; i < 2; i++) pthread_join(g[i], NULL);
    pthread_join(ch, NULL);
    uint64_t forks = atomic_load(&g_sf_n[SFC_FORK]) - forks0;
    printf("%s threads: %llu walker snapshots (%llu forks, %llu parts by helpers), %llu game-thread captures, %llu pool changes\n",
           forks && atomic_load(&t_game_caps) && atomic_load(&t_changes) ? "PASS" : "FAIL", (unsigned long long)atomic_load(&t_walker_snaps),
           (unsigned long long)forks, (unsigned long long)atomic_load(&t_side_by_helpers), (unsigned long long)atomic_load(&t_game_caps),
           (unsigned long long)atomic_load(&t_changes));
}

int main(int argc, char **argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 1; int scale = argc > 2 ? atoi(argv[2]) : 20000;
    const char *cases = getenv("T_SF_CASES"), *fault = getenv("T_SF_FAULT"), *abort_on = getenv("T_SF_ABORT");
    if (!cases) cases = "abc";
    g_mem = aligned_alloc(4096, T_MEM); if (!g_mem) DIE("guest memory");
    w_rng = seed * 0x2545f4914f6cdd1dull | 1; for (size_t i = 0; i < T_MEM / 8; i++) { uint64_t v = wr(); memcpy(g_mem + 8 * i, &v, 8); }
    g_watch_lo = (uintptr_t)g_mem; g_watch_len = T_MEM / 3;
    V.props.limits.minUniformBufferOffsetAlignment = 256;
    sf_init();   /* no TOTK_VK_SNAP_FAST in the environment: everything off; the cases set the switches themselves */
    if (g_sf_mode || g_sf_check) DIE("sf_init: switches on without the environment");
    t_side_start();
    if (abort_on) {   /* the copy check with CHECK=2 must stop at the first mismatch (run.py expects the abort) */
        g_sf_inject = !strcmp(abort_on, "overlay") ? SFI_OVERLAY : SFI_DROPPART;
        case_copy(seed, scale, 2, 1, "abort");
        printf("FAIL abort: CHECK=2 did not stop\n"); return 1;
    }
    if (fault) {
        g_sf_inject = !strcmp(fault, "memogen") ? SFI_MEMOGEN : !strcmp(fault, "memoend") ? SFI_MEMOEND : !strcmp(fault, "overlay") ? SFI_OVERLAY : SFI_DROPPART;
        if (g_sf_inject == SFI_MEMOGEN) case_merge(seed + 1, scale, 1, 1, "fault memogen (a memo hit under any generation), merge while the pools change");
        else if (g_sf_inject == SFI_MEMOEND) case_merge(seed, scale, 0, 1, "fault memoend (a memo end the next segment's), merge"); else { char n[64]; snprintf(n, sizeof n, "fault %s, copies with CHECK=1", fault); case_copy(seed, scale, 1, 1, n); }
    } else {
        if (strchr(cases, 'a')) case_merge(seed, scale, 0, 0, "merge: old = memo = reference");
        if (strchr(cases, 'b')) case_merge(seed + 1, scale / 2, 1, 0, "merge while the pools change: old = memo = reference");
        if (strchr(cases, 'c')) {
            case_copy(seed + 2, scale / 10, 0, 0, "copies: old = parallel");
            case_copy(seed + 3, scale / 20, 1, 0, "copies: old = parallel, CHECK=1");
            case_copy(seed + 4, scale / 20, 3, 0, "copies: old = parallel, CHECK=3 (direct, re-read)");
        }
        if (strchr(cases, 'd')) case_threads(seed + 5, scale / 10);
    }
    t_side_stop();
    fflush(stdout);
    return t_fail ? 1 : 0;
}
