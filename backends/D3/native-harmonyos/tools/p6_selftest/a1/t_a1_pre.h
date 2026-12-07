/* P6 A1 host self-test (docs/design/P6-A1-async-lq.md 14.1): what the lifted code (hle_nvn.c's logical queues, the A1
   section and submit_exec, as they are) needs around it. The backend is t_a1_main.inc's fake: a walker with nvn_vk.c's
   continuation stack, slots, and a GPU thread that lands event write-backs through nvn_a1_post_land as apply_posts does. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdatomic.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>
#include <malloc.h>
#include "nvn_obj.h"
static inline size_t malloc_size(const void *p) { return malloc_usable_size((void *)p); }   /* darwin_compat.h */

/* ---- the runtime ---- */
static inline int runtime_frame_lag_requested(void) { const char *lag = getenv("TOTK_FRAME_LAG"); return lag && !strcmp(lag, "1"); }
static int nvn_dirty_lag_vma_pressure(void) { return 0; }
int vk_lag_capture_init(void) { return 0; }
/* the virtual-core model (T25, docs/design/P6-A1-async-lq.md 20.9): a game thread holding a virtual core has t_vc set and
   *t_vc == 1. NVN_BLOCKING is threads.c's (nvn_impl.h): runtime_core_away gives the core up for the scope and
   runtime_core_back takes it back, both counted; a nested one does nothing (the core is already given up). Another thread
   reads *t_vc while the game thread waits. Threads without t_vc are host threads (no core: NVN_BLOCKING does nothing, as
   before this model). runtime_core_held / runtime_thread_current_handle are threads.c's, for [a1-hold]. */
static _Thread_local _Atomic int *t_vc;
static _Atomic uint64_t g_vc_puts, g_vc_takes;
static int runtime_core_away(void) { if (!t_vc || !atomic_load(t_vc)) return 0; atomic_store(t_vc, 0); atomic_fetch_add(&g_vc_puts, 1); return 1; }
static void runtime_core_back(int *away) { if (*away && t_vc) { atomic_store(t_vc, 1); atomic_fetch_add(&g_vc_takes, 1); } }
#define NVN_BLOCKING() __attribute__((cleanup(runtime_core_back))) int totk_core_away_ = runtime_core_away()
int runtime_core_held(void) { return t_vc && atomic_load(t_vc); }
uint32_t runtime_thread_current_handle(void) { return t_vc ? 0x1001u : 0u; }
static void totk_perf_thread(const char *name) { (void)name; }
static uint64_t totk_perf_wait_begin(void) { return 0; }
static void totk_perf_wait_end(uint64_t b) { (void)b; }
void set_time_constraint_comp_x(uint64_t a, uint64_t b) { (void)a; (void)b; }
#define pthread_setname_np(name) pthread_setname_np(pthread_self(), (name))
#define QOS_CLASS_USER_INTERACTIVE 0
#define pthread_attr_set_qos_class_np(a, q, p) ((void)(a), (void)(q), (void)(p))
#define totk_tl(...) ((void)0)
static uint64_t clock_gettime_nsec_np(clockid_t c) { struct timespec t; clock_gettime(c, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#define CLOCK_UPTIME_RAW CLOCK_MONOTONIC
static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }

/* ---- the log, captured ---- */
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER; static char *g_log; static size_t g_logn, g_logcap; static int g_verbose;
static void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tlog(const char *fmt, ...) {
    char b[4096]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    pthread_mutex_lock(&g_log_mu);
    size_t n = strlen(b);
    if (g_logn + n + 2 > g_logcap) { g_logcap = (g_logn + n + 2) * 2; g_log = realloc(g_log, g_logcap); }
    memcpy(g_log + g_logn, b, n); g_logn += n; g_log[g_logn++] = '\n'; g_log[g_logn] = 0;
    pthread_mutex_unlock(&g_log_mu);
    if (g_verbose) fprintf(stderr, "  log| %s\n", b);
}
static int log_has(const char *s) { pthread_mutex_lock(&g_log_mu); int r = g_log && strstr(g_log, s) != NULL; pthread_mutex_unlock(&g_log_mu); return r; }
#define LOG(...) tlog(__VA_ARGS__)
static void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void die(const char *fmt, ...) { va_list a; va_start(a, fmt); fprintf(stderr, "DIE: "); vfprintf(stderr, fmt, a); fprintf(stderr, "\n"); va_end(a); abort(); }

/* ---- hle_nvn.c around the lifted part ---- */
static uint64_t g_frame, g_frame_pub;
static _Thread_local int t_on_x_thread;
static pthread_mutex_t g_susp_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_susp_cv = PTHREAD_COND_INITIALIZER;
static int g_susp, g_inflight_api;
static void gfx_enter(void) { pthread_mutex_lock(&g_susp_mu); while (g_susp) pthread_cond_wait(&g_susp_cv, &g_susp_mu); g_inflight_api++; pthread_mutex_unlock(&g_susp_mu); }
static void gfx_leave(void) { pthread_mutex_lock(&g_susp_mu); g_inflight_api--; pthread_cond_broadcast(&g_susp_cv); pthread_mutex_unlock(&g_susp_mu); }
static int g_lqt_flag, g_lqt_on;
static int lqt_flag(void) { return g_lqt_flag; }
static int lqt_on(void) { return g_lqt_on; }
static void lqt_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void lqt_line(const char *fmt, ...) { char b[256]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a); tlog("[lqt] f=%llu %s", (unsigned long long)g_frame, b); }
#define LQT(...) do { if (__builtin_expect(lqt_flag(), 0) && lqt_on()) lqt_line(__VA_ARGS__); } while (0)
static int a1_on(void);
static int async_replay(void) { return a1_on(); }
static int evp_on(void) { return 0; }
static void evp_gpu(volatile uint32_t *val, uint32_t mode, uint32_t value) { (void)val; (void)mode; (void)value; }
static void guest_chain(const char *what) { (void)what; }
static uint64_t fence_now(int *token) { uint64_t mtl_last_fence(void); *token = 0; return mtl_last_fence(); }   /* the synchronous path (A1 assigns tokens in its ring) */
static const NVNsync *g_syncB;   /* the frame-end sync B (group 2) of a test */
static unsigned frame_end_group(const NVNsync *s) { return s && s == g_syncB ? 2 : 0; }
/* command-buffer fences go by the game's handles (T23: not a submission's own copy of a deferred-bind recording) */
static pthread_mutex_t g_zf_mu_t = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_zf_seen[256]; static int g_zf_nseen;
static void za_fence_submitted(int n, const NVNcommandHandle *hv) {
    pthread_mutex_lock(&g_zf_mu_t); for (int i = 0; i < n && g_zf_nseen < 256; i++) g_zf_seen[g_zf_nseen++] = (uint64_t)hv[i]; pthread_mutex_unlock(&g_zf_mu_t);
}
static void x_drain(void) {}   /* a1_obj_reset's TOTK_ASYNC_REPLAY=1 branch (not run here: async_replay() is A1) */
#if defined(__aarch64__)
static uint64_t guest_main_caller(void) { return 0; }
#endif
static int g_zf_any_v;
static int a1_zf_any(void) { return g_zf_any_v; }
static void present_exec(win_t *o, int idx, double period, const int crop[4], uint64_t frame);
void live_del_x(const tex_t *o);
void *mtl_protect_capture(void) __attribute__((weak));
void mtl_protect_release(void *c) __attribute__((weak));
void mtl_protect_begin(void *c) __attribute__((weak));
void mtl_protect_end(void) __attribute__((weak));
_Atomic int dm_submit_busy;
/* g_submits and the command copies (index, flatten_recording, release_copies, copy_drop, copy_free, retired_sweep) are
   lifted from hle_nvn.c (gen.py); the old translation thread's counters their xsub_pushed / xsub_replayed read: */
static pthread_mutex_t g_xq_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_xsub_in, g_xsub_done;
static void t_token_sweep(void);   /* t_a1_main.inc: the copy-mark sweep pin_step runs (pin_scan), for T22 with marks */
static void pin_step(uint64_t now) { (void)now; t_token_sweep(); }
static int cmdlog_env(void) { return 0; }
static uint64_t thr_sys_ns(void) { return 0; }
static void thr_counts(uint64_t *i, uint64_t *y) { *i = *y = 0; }
static _Atomic uint64_t g_nvn_ns, g_sub_wall_ns, g_cum_sub_cyc, g_cum_sub_sys_ns, g_cum_sub_wall_ns, g_sub_cpu_ns, g_cum_sub_cpu_ns, g_sub_instr, g_cum_sub_instr;
static uint64_t vk_fpcr_enter(void) { return 0; }
static void vk_fpcr_leave(uint64_t v) { (void)v; }
void vk_gpu_time_guest_submit(uint64_t ns, uint64_t origin_ticks, uint64_t frame) { (void)ns; (void)origin_ticks; (void)frame; }

/* ---- the backend (t_a1_main.inc) ---- */
uint64_t mtl_last_fence(void);
int mtl_wait(uint64_t fence, uint64_t timeout_ns);
void mtl_drain(void);
void mtl_finish(void);
void mtl_sub_begin(void);
uint64_t mtl_sub_commit(void);
void mtl_sub_index(const uint64_t *h, int n);
void mtl_exec_rest(const uint64_t *h, int n);
void mtl_exec(const uint8_t *p);
void mtl_sub_snapshot_ubos_cap(const uint64_t *h, int n, void *cap);
void mtl_reg_tex(int tid, const tex_t *t, const view_t *v);
void mtl_reg_samp(int sid, const samp_par *sp);
void mtl_tex_release(tex_t *t);
