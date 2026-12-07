/* P6 line 4 host self-test: what the lifted code needs around it (stubs for the runtime, the log captured). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <pthread.h>
#include <semaphore.h>
#include <unistd.h>
#include <sys/wait.h>
#include "nvn_obj.h"

/* runtime/frame_lag.h */
static inline int runtime_frame_lag_requested(void) { const char *lag = getenv("TOTK_FRAME_LAG"); return lag && !strcmp(lag, "1"); }

/* the log, captured */
static char g_log[1 << 20]; static size_t g_logn; static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER; static int g_verbose;
static void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tlog(const char *fmt, ...) {
    char b[4096]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    pthread_mutex_lock(&g_log_mu);
    size_t n = strlen(b); if (g_logn + n + 2 < sizeof g_log) { memcpy(g_log + g_logn, b, n); g_logn += n; g_log[g_logn++] = '\n'; g_log[g_logn] = 0; }
    pthread_mutex_unlock(&g_log_mu);
    if (g_verbose) printf("  log| %s\n", b);
}
static void log_clear(void) { pthread_mutex_lock(&g_log_mu); g_logn = 0; g_log[0] = 0; pthread_mutex_unlock(&g_log_mu); }
#define LOG(...) tlog(__VA_ARGS__)
#define LOGV(...) tlog("[nvn-vk] " __VA_ARGS__)

/* loader.c */
static struct { uint8_t *base; } modules_ld[1];

/* nvn_vk.c */
static _Atomic int vk_lag_capture_state = -1;

/* hle_nvn.c */
static uint64_t g_frame;
static _Atomic uint64_t g_now;
static uint64_t now_ns(void) { return atomic_load(&g_now); }
static int nvn_dirty_lag_vma_pressure(void) { return 0; }
static int g_chains; static void guest_chain(const char *what) { g_chains++; tlog("[chain] %s <- (test)", what); }
static int g_lqt_flag, g_lqt_on, g_lqt_on_calls;   /* g_lqt_on_calls: trace lines asked for (each takes one of the budget) */
static int lqt_flag(void) { return g_lqt_flag; }
static int lqt_on(void) { g_lqt_on_calls++; return g_lqt_on; }
static void lqt_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void lqt_line(const char *fmt, ...) { char b[256]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a); tlog("[lqt] t=0.000 f=%llu %s", (unsigned long long)g_frame, b); }
#define LQT(...) do { if (__builtin_expect(lqt_flag(), 0) && lqt_on()) lqt_line(__VA_ARGS__); } while (0)
static int g_lq_on_v = 1, g_async_v;
static int lq_on(void) { return g_lq_on_v; }
static int async_replay(void) { return g_async_v; }
static int g_in_pass = -7;   /* vk_in_pass is defined after the lifted code declares it weak (t_line4_main.inc) */
