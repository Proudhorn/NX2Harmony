/* P6 C4 host check: one ohos_sched.c (SRC) driven on a fake Kirin 9030 Pro (14 CPUs: little 0-3, middle 4-11, Prime
   12-13, two hardware threads per middle / Prime core; affinity read back in physical core numbers as on the phone) with
   a fake clock and fake threads. Every affinity request the file makes, its frequency keeper CPU and the threads it would
   start are printed as EV lines; the file's own log goes to stderr. Built three times (the new file, the file at HEAD,
   Tears of the Kingdom's) and the EV lines compared. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <qos/qos.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static FILE *test_fopen(const char *path, const char *mode);
static DIR *test_opendir(const char *path);
static struct dirent *test_readdir(DIR *d);
static int test_closedir(DIR *d);
static long test_sysconf(int name);
static int test_clock_gettime(clockid_t id, struct timespec *t);
static int test_setaff(pid_t tid, size_t n, const cpu_set_t *s);
static int test_getaff(pid_t tid, size_t n, cpu_set_t *s);
static long test_syscall(long n, ...);
static int test_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
static int test_pthread_detach(pthread_t t);
#define fopen test_fopen
#define opendir test_opendir
#define readdir test_readdir
#define closedir test_closedir
#define sysconf test_sysconf
#define clock_gettime test_clock_gettime
#define sched_setaffinity test_setaff
#define sched_getaffinity test_getaff
#define syscall test_syscall
#define pthread_create test_pthread_create
#define pthread_detach test_pthread_detach
#include SRC
#undef fopen
#undef opendir
#undef readdir
#undef closedir
#undef sysconf
#undef clock_gettime
#undef sched_setaffinity
#undef sched_getaffinity
#undef syscall
#undef pthread_create
#undef pthread_detach

void ohos_fault_stats(uint64_t out[3]) { out[0] = out[1] = out[2] = 0; }
int OH_QoS_SetThreadQoS(QoS_Level level) { (void)level; return 0; }
int OH_QoS_GetThreadQoS(QoS_Level *level) { *level = QOS_USER_INTERACTIVE; return 0; }

static uint64_t fake_ns = 5000000000ull;
static int test_clock_gettime(clockid_t id, struct timespec *t) { (void)id; t->tv_sec = (time_t)(fake_ns / 1000000000ull); t->tv_nsec = (long)(fake_ns % 1000000000ull); return 0; }
static long test_sysconf(int name) { return name == _SC_NPROCESSORS_CONF ? 14 : sysconf(name); }

typedef struct { int tid; const char *name; uint64_t mask; } fthread;
static fthread T[64]; static int NT;
static __thread int cur_tid;
static const uint64_t PROC = 0x3fff;   /* the process's set: every logical CPU */
static int phys(int c) { return c < 4 ? c : 4 + (c - 4) / 2; }
static uint64_t readback(uint64_t m) { uint64_t r = 0; for (int c = 0; c < 64; c++) if (m >> c & 1) r |= 1ull << phys(c); return r; }
static fthread *find(int tid) { for (int i = 0; i < NT; i++) if (T[i].tid == tid) return &T[i]; return NULL; }
static const char *mtext(uint64_t m) {
    static __thread char b[4][96]; static __thread int k; char *o = b[k++ & 3]; size_t n = 0; o[0] = 0;
    for (int c = 0; c < 64; c++) if (m >> c & 1) n += (size_t)snprintf(o + n, 96 - n, "%s%d", n ? "," : "", c);
    return n ? o : "none";
}
static double tsec(void) { return (double)(fake_ns - 5000000000ull) / 1e9; }

static int test_setaff(pid_t tid, size_t n, const cpu_set_t *s) {
    (void)n; int t = tid ? tid : cur_tid; uint64_t m = 0;
    for (int c = 0; c < 64; c++) if (CPU_ISSET(c, s)) m |= 1ull << c;
    fthread *f = find(t); if (!f) { errno = ESRCH; return -1; }
    printf("EV t=%.2f setaff %s(%d) <- %s\n", tsec(), f->name, t, mtext(m));
    f->mask = m; return 0;
}
static int test_getaff(pid_t tid, size_t n, cpu_set_t *s) {
    (void)n; uint64_t m;
    if (tid == getpid()) m = PROC;
    else { fthread *f = find(tid ? tid : cur_tid); if (!f) { errno = ESRCH; return -1; } m = f->mask; }
    uint64_t r = readback(m); CPU_ZERO(s); for (int c = 0; c < 64; c++) if (r >> c & 1) CPU_SET(c, s);
    return 0;
}
static long test_syscall(long n, ...) {
    va_list ap; va_start(ap, n); long r = -1;
    if (n == SYS_gettid) r = cur_tid;
    else if (n == SYS_sched_setattr) r = 0;   /* accepted, but uclamp.min does not stick: */
    else if (n == SYS_sched_getattr) {
        (void)va_arg(ap, int); sattr *a = va_arg(ap, sattr *);
        memset(a, 0, sizeof *a); a->size = sizeof *a; a->nice = -20; a->util_min = 0; a->util_max = 1024; r = 0;
    }
    va_end(ap); return r;
}
static int test_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    (void)a; (void)arg; memset(t, 0, sizeof *t);
    printf("EV start thread %s (frequency keeper cpu %d)\n", fn == spinner ? "spinner" : fn == keeper ? "keeper" : "?", g_spin_cpu);
    return 0;
}
static int test_pthread_detach(pthread_t t) { (void)t; return 0; }

/* the phone's sysfs and the fake /proc/self/task */
static const unsigned CAP[14] = {245, 245, 245, 245, 723, 723, 723, 723, 723, 723, 723, 723, 1024, 1024};
static const unsigned MAXF[14] = {1720000, 1720000, 1720000, 1720000, 2270000, 2270000, 2270000, 2270000, 2270000, 2270000, 2270000, 2270000, 2750000, 2750000};
static const char *SIB[14] = {"0", "1", "2", "3", "4-5", "4-5", "6-7", "6-7", "8-9", "8-9", "10-11", "10-11", "12-13", "12-13"};
static char membuf[16][256]; static int memk;
static FILE *mem(const char *s) { char *b = membuf[memk++ & 15]; snprintf(b, 256, "%s", s); return fmemopen(b, strlen(b), "r"); }
static FILE *test_fopen(const char *path, const char *mode) {
    int c, t; char tail[64], v[64];
    if (sscanf(path, "/sys/devices/system/cpu/cpu%d/%63s", &c, tail) == 2 && c >= 0 && c < 14) {
        if (!strcmp(tail, "cpu_capacity")) snprintf(v, sizeof v, "%u\n", CAP[c]);
        else if (!strcmp(tail, "cpufreq/cpuinfo_max_freq")) snprintf(v, sizeof v, "%u\n", MAXF[c]);
        else if (!strcmp(tail, "topology/thread_siblings_list")) snprintf(v, sizeof v, "%s\n", SIB[c]);
        else return NULL;
        return mem(v);
    }
    if (sscanf(path, "/proc/self/task/%d/%63s", &t, tail) == 2) {
        fthread *f = find(t); if (!f) return NULL;
        if (!strcmp(tail, "comm")) { snprintf(v, sizeof v, "%s\n", f->name); return mem(v); }
        return NULL;
    }
    return fopen(path, mode);
}
static struct { int i; struct dirent e; } g_dir;
static DIR *test_opendir(const char *path) { if (strcmp(path, "/proc/self/task")) return NULL; g_dir.i = -2; return (DIR *)&g_dir; }
static struct dirent *test_readdir(DIR *d) {
    (void)d; int i = g_dir.i++;
    if (i == -2) snprintf(g_dir.e.d_name, sizeof g_dir.e.d_name, ".");
    else if (i == -1) snprintf(g_dir.e.d_name, sizeof g_dir.e.d_name, "..");
    else if (i < NT) snprintf(g_dir.e.d_name, sizeof g_dir.e.d_name, "%d", T[i].tid);
    else return NULL;
    return &g_dir.e;
}
static int test_closedir(DIR *d) { (void)d; return 0; }

/* critical threads: one real thread each (ohos_sched_self keeps per-thread state), run one step at a time */
typedef struct { int tid, role, go, done; pthread_t th; } crit_t;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static void *crit_main(void *arg) {
    crit_t *c = arg; cur_tid = c->tid;
    for (;;) {
        pthread_mutex_lock(&mu); while (!c->go) pthread_cond_wait(&cv, &mu); c->go = 0; pthread_mutex_unlock(&mu);
        if (c->role < 0) break;
        ohos_sched_self(c->role);
        pthread_mutex_lock(&mu); c->done = 1; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu);
    }
    return NULL;
}
static void crit_step(crit_t *c) {
    pthread_mutex_lock(&mu); c->done = 0; c->go = 1; pthread_cond_broadcast(&cv);
    while (!c->done) pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
}

int main(void) {
    static const char *names[] = {"g-main", "totk-walk", "g-82", "g-90", "g-100", "g-101", "totk-recw0", "totk-recw1", "totk-recw2",
        "totk-submit", "totk-post", "totk-compute", "gpu-work-server", "totk-present", "totk-gpufence", "totk-audio", "totk-upload0",
        "totk-upload2", "totk-pcache", "totk-seed-io", "totk-seed-drop", "totk-pipe0", "totk-pipe1", "totk-auddev", "totk-audcap",
        "totk-translate", "totk-prewarm", "totk-pin", "totk-spin", "ohos-other"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) T[NT++] = (fthread){1000 + (int)i, names[i], PROC};
    cur_tid = 999;
    ohos_sched_start();
    printf("EV main_core %d, frequency keeper cpu %d\n", main_core(), g_spin_cpu);
    crit_t cr[] = {{1000, 2}, {1001, 1}, {1002, 1}, {1003, 3}};
    enum { NC = sizeof cr / sizeof *cr };
    for (int i = 0; i < NC; i++) pthread_create(&cr[i].th, NULL, crit_main, &cr[i]);
    /* self maintenance at these times (s) and the keeper's worker scan at these */
    static const double steps[] = {0, 0.004, 0.012, 0.03, 0.06, 0.2, 0.9, 1.05, 1.5, 2.2, 3.3, 6.1, 12.4};
    for (unsigned s = 0; s < sizeof steps / sizeof *steps; s++) {
        fake_ns = 5000000000ull + (uint64_t)(steps[s] * 1e9);
        for (int i = 0; i < NC; i++) crit_step(&cr[i]);
        keep_workers();
    }
    for (int i = 0; i < NT; i++) printf("EV end %s(%d) mask %s\n", T[i].name, T[i].tid, mtext(T[i].mask));
    for (int i = 0; i < NC; i++) { pthread_mutex_lock(&mu); cr[i].role = -1; cr[i].go = 1; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu); pthread_join(cr[i].th, NULL); }
    return 0;
}
