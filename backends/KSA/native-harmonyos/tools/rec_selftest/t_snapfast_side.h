/* P8 R6 host test (snapfast_gen.py): vk_record.c's side work as nvn_vk.c's sf_copy sees it, with real helper threads (0-2,
   T_SF helpers) that arrive after a random delay (0-30 us) or not at all. The fork protocol here is the test's own and
   simple (a helper registers under the mutex; the run waits for every registered helper before it returns), so what is
   tested is sf_copy's use of the API: every part handed out, run on any thread, done before the walker goes on.
   vk_record.c's protocol has its own test (t_vkrecord_q1.c Q1_SIDE). */
static pthread_mutex_t t_side_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t t_side_cv = PTHREAD_COND_INITIALIZER, t_side_out = PTHREAD_COND_INITIALIZER;
static struct {
    void (*fn)(void *, unsigned, unsigned); void *arg; unsigned parts; uint64_t epoch; int open, published, inside, stop, helpers, refuse;
    _Atomic unsigned next, done;
} t_side;
static _Atomic uint64_t t_side_runs, t_side_by_helpers, t_side_begins, t_side_refused;
static __thread uint64_t t_side_rng;
static uint64_t t_side_rand(void) {
    if (!t_side_rng) t_side_rng = (uint64_t)(uintptr_t)&t_side_rng * 0x9e3779b97f4a7c15ull | 1;
    t_side_rng ^= t_side_rng << 13; t_side_rng ^= t_side_rng >> 7; t_side_rng ^= t_side_rng << 17; return t_side_rng;
}
static void t_side_claim(unsigned who) {
    for (unsigned p; (p = atomic_fetch_add(&t_side.next, 1)) < t_side.parts; ) {
        t_side.fn(t_side.arg, p, who); atomic_fetch_add(&t_side.done, 1);
        if (who) atomic_fetch_add(&t_side_by_helpers, 1);
    }
}
static void *t_side_helper(void *argp) {
    unsigned who = (unsigned)(uintptr_t)argp; uint64_t seen = 0;
    pthread_mutex_lock(&t_side_mu);
    for (;;) {
        while (!t_side.stop && (!t_side.open || !t_side.published || t_side.epoch == seen || who > (unsigned)t_side.helpers)) pthread_cond_wait(&t_side_cv, &t_side_mu);
        if (t_side.stop) break;
        seen = t_side.epoch;
        uint64_t r = t_side_rand();
        if (r % 8 == 0) continue;   /* this one does not come */
        t_side.inside++;
        pthread_mutex_unlock(&t_side_mu);
        struct timespec d = {0, (long)(r >> 8) % 30000}; nanosleep(&d, NULL);
        t_side_claim(who);
        pthread_mutex_lock(&t_side_mu);
        if (!--t_side.inside) pthread_cond_broadcast(&t_side_out);
    }
    pthread_mutex_unlock(&t_side_mu);
    return NULL;
}
static pthread_t t_side_thr[2];
static void t_side_start(void) { for (unsigned i = 0; i < 2; i++) if (pthread_create(&t_side_thr[i], NULL, t_side_helper, (void *)(uintptr_t)(i + 1))) DIE("helper"); }
static void t_side_stop(void) {
    pthread_mutex_lock(&t_side_mu); t_side.stop = 1; pthread_cond_broadcast(&t_side_cv); pthread_mutex_unlock(&t_side_mu);
    for (unsigned i = 0; i < 2; i++) pthread_join(t_side_thr[i], NULL);
}
unsigned vk_record_side_begin(void) {
    atomic_fetch_add(&t_side_begins, 1);
    pthread_mutex_lock(&t_side_mu);
    int refuse = t_side.refuse && t_side_rand() % 4 == 0;
    if (t_side.open) DIE("vk_record_side_begin: a fork is still open (a begin without its run)");
    if (!refuse) { t_side.open = 1; t_side.published = 0; t_side.parts = 0; t_side.epoch++; atomic_store(&t_side.next, 0); atomic_store(&t_side.done, 0); }
    pthread_mutex_unlock(&t_side_mu);
    if (refuse) { atomic_fetch_add(&t_side_refused, 1); return 0; }
    return 1 + (unsigned)t_side.helpers;
}
static _Atomic uint64_t t_side_owns;
void vk_record_side_run_with(void (*fn)(void *, unsigned, unsigned), void *arg, unsigned parts, void (*own)(void *), void *own_arg) {
    pthread_mutex_lock(&t_side_mu);
    if (!t_side.open) DIE("vk_record_side_run_with without vk_record_side_begin");
    t_side.fn = fn; t_side.arg = arg; t_side.parts = parts; t_side.published = 1;
    pthread_cond_broadcast(&t_side_cv);
    pthread_mutex_unlock(&t_side_mu);
    if (own) { own(own_arg); atomic_fetch_add(&t_side_owns, 1); }   /* the walker's own share while the helpers take parts */
    t_side_claim(0);
    while (atomic_load(&t_side.done) < parts) sched_yield();
    pthread_mutex_lock(&t_side_mu);
    while (t_side.inside) pthread_cond_wait(&t_side_out, &t_side_mu);
    t_side.open = t_side.published = 0;
    pthread_mutex_unlock(&t_side_mu);
    atomic_fetch_add(&t_side_runs, 1);
}
void vk_record_side_run(void (*fn)(void *, unsigned, unsigned), void *arg, unsigned parts) { vk_record_side_run_with(fn, arg, parts, NULL, NULL); }
void vk_record_side_stats(uint64_t out[VK_SIDE_N]) { memset(out, 0, sizeof(uint64_t) * VK_SIDE_N); }
