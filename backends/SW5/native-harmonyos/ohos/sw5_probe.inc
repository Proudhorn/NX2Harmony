/* Samurai Warriors 5's single-capability probes (docs/DESIGN-SW5.md section 10 P4, Q1-Q5; docs/review/p0-platform.md
   section 12; ohos/sw5_probe.h): the switch, the JSON writer, the /proc readers, and three of the five probes.

   SW5_PROBE=<list> (env.txt / env-dev*.txt, read by ohos/totk_napi.c before it starts the runtime): q1, q2, q3, q4, q5, or
   all (= q1 q2 q3 q4; q5 needs the game page's window, native-harmonyos/sw5/probe_sw5.ps1 starts it on its own), separated
   by commas or spaces, and SW5_PROBE_RUN=<id>: a run id of its own for each launch. One id runs once: it is added to
   <filesDir>/android/probe/runs.txt before the probes start, and a start that finds its id there (an env file left on the
   phone, a launch killed in Q3) logs one line and starts the game as usual; without SW5_PROBE_RUN the same. With a probe
   named and a new id, totk_napi.c calls sw5_probe_start instead of starting the game: the probes run one after another on
   a thread of their own (q1, q2, q4, q3, q5: the one most likely to have the process killed, q3's memory, comes after the
   ones that cannot be), each writing <filesDir>/android/probe/<q>.json with the run id in it, the game page's boot status
   says which probe runs (runtime_boot_status), and the game never starts (no game data is read). Unset, empty or 0:
   sw5_probe_start returns 0 at once and nothing is done, written or logged. status.txt in that folder gets a line as each
   probe starts and ends, and "end run=<SW5_PROBE_RUN>" last.

   Q2 sleep precision: nanosleep of 1 us, 30 us, 1 ms and 2 ms (SW5_PROBE_Q2_US), SW5_PROBE_Q2_N times each (1000), on a
     plain thread and on a QoS 5 thread (OH_QoS_SetThreadQoS(QOS_USER_INTERACTIVE), libqos looked up at run time), with
     the thread's inherited timer slack and again with each slack of SW5_PROBE_Q2_SLACK_NS (1000; the runtime's lever
     TOTK_TIMER_SLACK_NS, runtime/thread_place.h). KTGL's KIDS frame task sleeps 1 ms at a time while 1 ms or more of the
     frame is left (docs/DESIGN-SW5.md 8.2). This is the OS timer only: the host's guest SleepThread (runtime/threads.c
     case 0x0B) gives its virtual core up (core_put), sleeps with nanosleep and then waits in core_take until a core is
     handed back, and a yield may hand the core to a waiting thread; that layer needs the runtime's own threads and is
     measured in P5 (TOTK_SVC_PROFILE, the core-wait counts), not here. The groups run one after another. q2.json: per
     group and target the distribution in microseconds and the count by overshoot; q2-samples.csv: every sample.
   Q3 memory, in the order b, a, c, each part written to a file of its own as soon as it is done, so a process the system
     kills in (a) or (c) still leaves what came before (q3.json, last, only says which parts there are):
     (b) q3b.json: OH_HiDebug_GetAppMemoryLimit (API 12, libohhidebug looked up at run time): the resident-set and
     virtual limits the system holds this app to, and OH_HiDebug_GetSystemMemInfo; also one log line (totk-native.log).
     (a) q3a.json: SW5_PROBE_Q3_MB (3218, the KTGL heap SW5 gets, docs/DESIGN-SW5.md 8.1; at most 4096) of MAP_SHARED |
     MAP_ANONYMOUS | MAP_NORESERVE memory (as the guest heap is shared memory) written page by page, a MiB at a time;
     every SW5_PROBE_Q3_STEP_MB (256) MemAvailable / MemFree / Cached / SwapFree (/proc/meminfo) and VmRSS / RssAnon /
     RssFile / RssShmem / VmSwap (/proc/self/status), each step also into q3a-progress.json. Every 16 MiB two guards: it
     stops ("floor") when MemAvailable falls under SW5_PROBE_Q3_FLOOR_MB (2048; under 1024 refused, as the system killed
     MKW near 1.0 GB, unless SW5_PROBE_Q3_UNSAFE=1) and ("rss_limit") when VmRSS reaches 0.8 x the resident-set limit of
     (b) (docs/DESIGN-SW5.md 8.1: resident <= limit x 0.8; without (b) the floor alone); a stop unmaps at once. Done
     without a stop it is held 2 s (the guards still read every 100 ms), then unmapped.
     (c) q3c.json: a file of SW5_PROBE_Q3_FILE_MB (6144, the seed v1 is 6.0 GiB; 0: skipped; shrunk to leave 2 GiB free)
     written with pseudo-random bytes next to the results, dropped from the page cache, then read at random for
     SW5_PROBE_Q3_READ_S (15) seconds at each rate of SW5_PROBE_Q3_RATE (400,1600 reads a second) and each mode, reads of
     SW5_PROBE_Q3_READ_KB (36, the seed's mean module): "mmap" through a read-only MAP_PRIVATE mapping (as vk_seed_pack.h
     maps the pack), its pages dropped every SW5_PROBE_Q3_DROP_S (5) seconds with madvise(MADV_DONTNEED) as nvn_vk.c's
     seed_pages_drop_ranges does, and "pread" (as vk_seed_io.c reads module payloads); RssFile and Cached before and every
     100 ms, the peak of each drop period. The rates bracket the first battle: about 2 x 8,705 programs' stage modules
     (docs/DESIGN-SW5.md 8.3) read in 45 s (400/s) to 11 s (1600/s); peak RssFile grows with the rate, so the summary gives
     it per 100 reads a second. q3c-progress.json names the step running. The file is deleted after (and before, a run
     killed earlier may have left it). SW5_PROBE_Q3C picks the modes (mmap,pread).
   Q4 ETC2 transcode (the stack's own: etcpak through ohos/etc_encode.cpp totk_etc_encode, BC decode through gfx/tex
     nvn_bc_decode): a synthetic SW5_PROBE_Q4_PX square (1024) RGBA8 picture encoded as ETC2 RGB8 (kind 0) and RGBA8
     (kind 1), quality 0 (fast, TOTK_OHOS_ETC_QUALITY's default) and 1 (high), in bands of 32 rows on 1, 3 and 4 threads
     (SW5_PROBE_Q4_THREADS; vk_res.c runs the bands on the caller and TOTK_VK_UPLOAD_THREADS=3 helpers); and the whole
     transcode of vk_res.c etc_band (decode, swap to B,G,R,A, encode) for synthetic BC1 (0x41), BC3 (0x44) and BC7 (0x4d)
     blocks. Each configuration repeats for at least SW5_PROBE_Q4_MS (500) ms. q4.json: MiB/s of RGBA8 texels in.
   Q1 (ohos/sw5_probe_q1.inc) and Q5 (ohos/sw5_probe_q5.inc) say what they do there. */
#if defined(TOTK_GAME_SW5)
#include "sw5_probe.h"
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

/* ---------- small helpers ---------- */
uint64_t sw5p_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void sw5p_sleep_ns(uint64_t ns) {
    struct timespec t = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}
void sw5p_log(const char *fmt, ...) {
    char line[1024]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    fprintf(stderr, "[sw5-probe] %s\n", line);
}
static uint64_t sw5p_g_t0;
static char sw5p_g_dir[1100], sw5p_g_run[40], sw5p_g_list[128];
static int sw5p_g_mask;
static atomic_int sw5p_g_ended;   /* the end lines are written (by the probe thread or early by Q5's watchdog) */
void sw5p_note(const char *dir, const char *fmt, ...) {
    char line[512]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    char path[1200]; snprintf(path, sizeof path, "%s/status.txt", dir);
    FILE *f = fopen(path, "a");
    if (f) { fprintf(f, "%.3f %s\n", sw5p_g_t0 ? (sw5p_now_ns() - sw5p_g_t0) / 1e9 : 0.0, line); fclose(f); }
    sw5p_log("%s", line);
}
void sw5p_end_early(const char *probe, int rc, double seconds, const char *why) {
    if (atomic_exchange(&sw5p_g_ended, 1)) return;
    sw5p_note(sw5p_g_dir, "%s end rc=%d %.1f s (%s)", probe, rc, seconds, why);
    sw5p_note(sw5p_g_dir, "end run=%s", sw5p_g_run);
    runtime_boot_status("SW5 probes ended", why);
}
long sw5p_env_long(const char *name, long def, long lo, long hi) {
    const char *e = getenv(name);
    if (!e || !*e) return def;
    char *end; errno = 0; long v = strtol(e, &end, 0);
    if (errno || *end || v < lo || v > hi) { sw5p_log("%s=%s ignored: a number in %ld..%ld; %ld", name, e, lo, hi, def); return def; }
    return v;
}
uint64_t sw5p_rand64(uint64_t *s) {
    uint64_t z = (*s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
/* "1,30,1000" into at most cap positive numbers in lo..hi; the count (0: none valid) */
static int sw5p_parse_list(const char *s, long *out, int cap, long lo, long hi) {
    int n = 0;
    while (s && *s && n < cap) {
        while (*s == ',' || *s == ' ' || *s == ';') s++;
        if (!*s) break;
        char *end; long v = strtol(s, &end, 10);
        if (end == s) { while (*s && *s != ',' && *s != ' ' && *s != ';') s++; continue; }
        if (v >= lo && v <= hi) out[n++] = v;
        s = end;
    }
    return n;
}

/* ---------- JSON ---------- */
static void sw5p_js_nl(sw5p_js *j) { if (j->depth <= 2) { fputc('\n', j->f); for (int i = 0; i < j->depth; i++) fputc(' ', j->f); } }
static void sw5p_js_sep(sw5p_js *j) {
    if (j->after_key) { j->after_key = 0; return; }
    if (j->depth > 0) { if (!j->first[j->depth]) fputc(',', j->f); j->first[j->depth] = 0; sw5p_js_nl(j); }
}
static void sw5p_js_raw_str(sw5p_js *j, const char *s) {
    fputc('"', j->f);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { fputc('\\', j->f); fputc(c, j->f); }
        else if (c < 0x20) fprintf(j->f, "\\u%04x", c);
        else fputc(c, j->f);
    }
    fputc('"', j->f);
}
int sw5p_js_open(sw5p_js *j, const char *dir, const char *name) {
    memset(j, 0, sizeof *j);
    snprintf(j->path, sizeof j->path, "%s/%s.json", dir, name);
    snprintf(j->tmp, sizeof j->tmp, "%s.tmp", j->path);
    j->f = fopen(j->tmp, "w");
    if (!j->f) { sw5p_log("【红】cannot write %s: %s", j->tmp, strerror(errno)); j->failed = 1; return -1; }
    return 0;
}
int sw5p_js_close(sw5p_js *j) {
    if (!j->f) return -1;
    fputc('\n', j->f);
    int bad = ferror(j->f) || j->depth != 0;
    fflush(j->f); fsync(fileno(j->f));
    bad |= fclose(j->f) != 0; j->f = NULL;
    if (!bad && rename(j->tmp, j->path)) bad = 1;
    if (bad) sw5p_log("【红】%s not written whole", j->path);
    return bad ? -1 : 0;
}
static void sw5p_js_begin(sw5p_js *j, int c) { sw5p_js_sep(j); fputc(c, j->f); if (j->depth < (int)sizeof j->first - 1) j->depth++; j->first[j->depth] = 1; }
static void sw5p_js_end(sw5p_js *j, int c) { int empty = j->first[j->depth]; j->depth--; if (!empty) sw5p_js_nl(j); fputc(c, j->f); }
void sw5p_obj(sw5p_js *j) { sw5p_js_begin(j, '{'); }
void sw5p_end_obj(sw5p_js *j) { sw5p_js_end(j, '}'); }
void sw5p_arr(sw5p_js *j) { sw5p_js_begin(j, '['); }
void sw5p_end_arr(sw5p_js *j) { sw5p_js_end(j, ']'); }
void sw5p_key(sw5p_js *j, const char *k) { sw5p_js_sep(j); sw5p_js_raw_str(j, k); fputc(':', j->f); j->after_key = 1; }
void sw5p_str(sw5p_js *j, const char *s) { sw5p_js_sep(j); sw5p_js_raw_str(j, s); }
void sw5p_u64(sw5p_js *j, uint64_t v) { sw5p_js_sep(j); fprintf(j->f, "%llu", (unsigned long long)v); }
void sw5p_i64(sw5p_js *j, int64_t v) { sw5p_js_sep(j); fprintf(j->f, "%lld", (long long)v); }
void sw5p_f64(sw5p_js *j, double v) { sw5p_js_sep(j); if (isfinite(v)) fprintf(j->f, "%.6g", v); else fputs("null", j->f); }
void sw5p_bool(sw5p_js *j, int v) { sw5p_js_sep(j); fputs(v ? "true" : "false", j->f); }
void sw5p_null(sw5p_js *j) { sw5p_js_sep(j); fputs("null", j->f); }
void sw5p_kobj(sw5p_js *j, const char *k) { sw5p_key(j, k); sw5p_obj(j); }
void sw5p_karr(sw5p_js *j, const char *k) { sw5p_key(j, k); sw5p_arr(j); }
void sw5p_kstr(sw5p_js *j, const char *k, const char *s) { sw5p_key(j, k); if (s) sw5p_str(j, s); else sw5p_null(j); }
void sw5p_ku64(sw5p_js *j, const char *k, uint64_t v) { sw5p_key(j, k); sw5p_u64(j, v); }
void sw5p_ki64(sw5p_js *j, const char *k, int64_t v) { sw5p_key(j, k); sw5p_i64(j, v); }
void sw5p_kf64(sw5p_js *j, const char *k, double v) { sw5p_key(j, k); sw5p_f64(j, v); }
void sw5p_kbool(sw5p_js *j, const char *k, int v) { sw5p_key(j, k); sw5p_bool(j, v); }

static int sw5p_u64cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
double sw5p_pct(const uint64_t *s, size_t n, double p) {
    if (!n) return NAN;
    size_t r = (size_t)ceil(p / 100.0 * (double)n); if (r < 1) r = 1; if (r > n) r = n;
    return (double)s[r - 1];
}
void sw5p_kstats(sw5p_js *j, const char *k, uint64_t *ns, size_t n, double unit) {
    sw5p_kobj(j, k); sw5p_ku64(j, "n", n);
    if (n) {
        qsort(ns, n, sizeof *ns, sw5p_u64cmp);
        double sum = 0; for (size_t i = 0; i < n; i++) sum += (double)ns[i];
        sw5p_kf64(j, "min", ns[0] / unit); sw5p_kf64(j, "p50", sw5p_pct(ns, n, 50) / unit); sw5p_kf64(j, "p90", sw5p_pct(ns, n, 90) / unit);
        sw5p_kf64(j, "p95", sw5p_pct(ns, n, 95) / unit); sw5p_kf64(j, "p99", sw5p_pct(ns, n, 99) / unit);
        sw5p_kf64(j, "max", ns[n - 1] / unit); sw5p_kf64(j, "mean", sum / (double)n / unit);
    }
    sw5p_end_obj(j);
}

/* ---------- /proc ---------- */
static long sw5p_field_kib(const char *line, const char *name) {
    size_t n = strlen(name);
    if (strncmp(line, name, n) || line[n] != ':') return -2;
    return strtol(line + n + 1, NULL, 10);
}
int sw5p_meminfo_read(sw5p_meminfo *m) {
    m->mem_total = m->mem_free = m->mem_avail = m->cached = m->shmem = m->swap_total = m->swap_free = -1;
    FILE *f = fopen("/proc/meminfo", "r"); if (!f) return -1;
    char line[256]; long v;
    while (fgets(line, sizeof line, f)) {
        if ((v = sw5p_field_kib(line, "MemTotal")) > -2) m->mem_total = v;
        else if ((v = sw5p_field_kib(line, "MemFree")) > -2) m->mem_free = v;
        else if ((v = sw5p_field_kib(line, "MemAvailable")) > -2) m->mem_avail = v;
        else if ((v = sw5p_field_kib(line, "Cached")) > -2) m->cached = v;
        else if ((v = sw5p_field_kib(line, "Shmem")) > -2) m->shmem = v;
        else if ((v = sw5p_field_kib(line, "SwapTotal")) > -2) m->swap_total = v;
        else if ((v = sw5p_field_kib(line, "SwapFree")) > -2) m->swap_free = v;
    }
    fclose(f); return 0;
}
int sw5p_status_read(sw5p_status *s) {
    s->vm_rss = s->rss_anon = s->rss_file = s->rss_shmem = s->vm_swap = s->vm_size = -1;
    FILE *f = fopen("/proc/self/status", "r"); if (!f) return -1;
    char line[256]; long v;
    while (fgets(line, sizeof line, f)) {
        if ((v = sw5p_field_kib(line, "VmRSS")) > -2) s->vm_rss = v;
        else if ((v = sw5p_field_kib(line, "RssAnon")) > -2) s->rss_anon = v;
        else if ((v = sw5p_field_kib(line, "RssFile")) > -2) s->rss_file = v;
        else if ((v = sw5p_field_kib(line, "RssShmem")) > -2) s->rss_shmem = v;
        else if ((v = sw5p_field_kib(line, "VmSwap")) > -2) s->vm_swap = v;
        else if ((v = sw5p_field_kib(line, "VmSize")) > -2) s->vm_size = v;
    }
    fclose(f); return 0;
}
typedef struct { uint64_t t_ns; sw5p_meminfo m; sw5p_status s; long mib; } sw5p_mem_sample;
static void sw5p_mem_take(sw5p_mem_sample *x, long mib) { x->t_ns = sw5p_now_ns(); sw5p_meminfo_read(&x->m); sw5p_status_read(&x->s); x->mib = mib; }
static void sw5p_mem_write(sw5p_js *j, const sw5p_mem_sample *x, uint64_t t0) {
    if (x->mib >= 0) sw5p_ki64(j, "mib", x->mib);
    sw5p_kf64(j, "t_ms", (x->t_ns - t0) / 1e6);
    sw5p_ki64(j, "mem_available_kib", x->m.mem_avail); sw5p_ki64(j, "mem_free_kib", x->m.mem_free);
    sw5p_ki64(j, "cached_kib", x->m.cached); sw5p_ki64(j, "shmem_kib", x->m.shmem); sw5p_ki64(j, "swap_free_kib", x->m.swap_free);
    sw5p_ki64(j, "vm_rss_kib", x->s.vm_rss); sw5p_ki64(j, "rss_anon_kib", x->s.rss_anon); sw5p_ki64(j, "rss_file_kib", x->s.rss_file);
    sw5p_ki64(j, "rss_shmem_kib", x->s.rss_shmem); sw5p_ki64(j, "vm_swap_kib", x->s.vm_swap);
}
void sw5p_kmem(sw5p_js *j, const char *k, uint64_t t0) { sw5p_mem_sample x; sw5p_mem_take(&x, -1); sw5p_kobj(j, k); sw5p_mem_write(j, &x, t0); sw5p_end_obj(j); }
void sw5p_kdevice(sw5p_js *j) {
    struct utsname u; sw5p_meminfo m; sw5p_meminfo_read(&m);
    sw5p_kobj(j, "device");
    if (!uname(&u)) { sw5p_kstr(j, "machine", u.machine); sw5p_kstr(j, "kernel", u.release); }
    sw5p_ki64(j, "cpus", sysconf(_SC_NPROCESSORS_CONF)); sw5p_ki64(j, "cpus_online", sysconf(_SC_NPROCESSORS_ONLN));
    sw5p_ki64(j, "page_size", sysconf(_SC_PAGESIZE)); sw5p_ki64(j, "mem_total_kib", m.mem_total);
    sw5p_ki64(j, "pid", getpid());
    sw5p_end_obj(j);
}
void sw5p_khead(sw5p_js *j, const char *probe, unsigned version) {
    sw5p_kstr(j, "probe", probe); sw5p_ku64(j, "version", version); sw5p_kstr(j, "run", sw5p_g_run); sw5p_kdevice(j);
}

/* ---------- Q2: sleep precision ---------- */
typedef int (*sw5p_qos_set_fn)(int level);
typedef int (*sw5p_qos_get_fn)(int *level);
static void sw5p_qos_syms(sw5p_qos_set_fn *set, sw5p_qos_get_fn *get) {
    static void *h; static int tried;
    if (!tried) { tried = 1; h = dlopen("libqos.so", RTLD_NOW | RTLD_LOCAL); }
    *set = h ? (sw5p_qos_set_fn)dlsym(h, "OH_QoS_SetThreadQoS") : NULL;
    *get = h ? (sw5p_qos_get_fn)dlsym(h, "OH_QoS_GetThreadQoS") : NULL;
}
enum { Q2_MAXT = 8, Q2_MAXG = 8 };
typedef struct {
    char name[32]; int qos; long slack;   /* slack 0: the thread's inherited one */
    int n, nt; const long *us; uint64_t *ns;
    int qos_rc, qos_level; long slack_seen; uint64_t cpus;
} q2_group;
static void *q2_run(void *arg) {
    q2_group *g = arg;
    char nm[16]; snprintf(nm, sizeof nm, "sw5p-%.10s", g->name); pthread_setname_np(pthread_self(), nm);
    g->qos_rc = -2; g->qos_level = -1;   /* -2: not asked (or libqos missing) */
    sw5p_qos_set_fn set; sw5p_qos_get_fn get; sw5p_qos_syms(&set, &get);
    if (g->qos && set) g->qos_rc = set(5);   /* QOS_USER_INTERACTIVE */
    if (get) { int lv = -1; if (!get(&lv)) g->qos_level = lv; }
    if (g->slack > 0) prctl(PR_SET_TIMERSLACK, (unsigned long)g->slack, 0, 0, 0);
    g->slack_seen = (long)prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0);
    struct timespec warm = {0, 30000};
    for (int i = 0; i < 20; i++) nanosleep(&warm, NULL);
    for (int t = 0; t < g->nt; t++) {
        struct timespec ts = {(time_t)(g->us[t] / 1000000), (long)(g->us[t] % 1000000) * 1000};
        for (int i = 0; i < g->n; i++) {
            uint64_t t0 = sw5p_now_ns();
            nanosleep(&ts, NULL);   /* the OS timer of runtime/threads.c SleepThread (one call, an interrupted sleep counts
                                       as it ended), without its core_put / core_take around it */
            g->ns[(size_t)t * g->n + i] = sw5p_now_ns() - t0;
            int c = sched_getcpu(); if (c >= 0 && c < 64) g->cpus |= 1ull << c;
        }
    }
    return NULL;
}
int sw5p_q2(const char *dir) {
    long us[Q2_MAXT], slacks[3];
    const char *ue = getenv("SW5_PROBE_Q2_US");
    int nt = sw5p_parse_list(ue && *ue ? ue : "1,30,1000,2000", us, Q2_MAXT, 1, 100000);
    if (!nt) nt = sw5p_parse_list("1,30,1000,2000", us, Q2_MAXT, 1, 100000);
    const char *se = getenv("SW5_PROBE_Q2_SLACK_NS");
    int ns_ = sw5p_parse_list(se ? se : "1000", slacks, 3, 1, 50000);   /* with the default group, at most 8 groups */
    int n = (int)sw5p_env_long("SW5_PROBE_Q2_N", 1000, 10, 100000);
    q2_group g[Q2_MAXG]; int ng = 0;
    for (int s = -1; s < ns_; s++) for (int q = 0; q < 2 && ng < Q2_MAXG; q++) {
        q2_group *x = &g[ng++]; memset(x, 0, sizeof *x);
        x->qos = q; x->slack = s < 0 ? 0 : slacks[s]; x->n = n; x->nt = nt; x->us = us;
        if (s < 0) snprintf(x->name, sizeof x->name, "%s", q ? "qos5" : "normal");
        else snprintf(x->name, sizeof x->name, "%s-slack%ld", q ? "qos5" : "normal", slacks[s]);
        x->ns = calloc((size_t)n * nt, sizeof *x->ns);
        if (!x->ns) { sw5p_log("【红】q2: no memory"); return -1; }
    }
    for (int i = 0; i < ng; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, q2_run, &g[i])) { sw5p_log("【红】q2: no thread"); return -1; }
        pthread_join(t, NULL);
    }
    char csv[1200]; snprintf(csv, sizeof csv, "%s/q2-samples.csv", dir);
    FILE *c = fopen(csv, "w");
    if (c) {
        fprintf(c, "group,target_us,ns\n");
        for (int i = 0; i < ng; i++) for (int t = 0; t < nt; t++) for (int k = 0; k < n; k++)
            fprintf(c, "%s,%ld,%llu\n", g[i].name, us[t], (unsigned long long)g[i].ns[(size_t)t * n + k]);
        fclose(c);
    }
    sw5p_js j; if (sw5p_js_open(&j, dir, "q2")) return -1;
    sw5p_obj(&j);
    sw5p_khead(&j, "q2", 2);
    sw5p_kstr(&j, "measures", "nanosleep only: no virtual core (SleepThread's core_put / core_take) around it");
    sw5p_ki64(&j, "n", n);
    sw5p_karr(&j, "groups");
    for (int i = 0; i < ng; i++) {
        q2_group *x = &g[i];
        sw5p_obj(&j);
        sw5p_kstr(&j, "name", x->name); sw5p_kbool(&j, "qos_requested", x->qos); sw5p_ki64(&j, "qos_set_rc", x->qos_rc);
        sw5p_ki64(&j, "qos_level", x->qos_level); sw5p_ki64(&j, "slack_requested_ns", x->slack); sw5p_ki64(&j, "timer_slack_ns", x->slack_seen);
        { char cpus[80]; snprintf(cpus, sizeof cpus, "%#llx", (unsigned long long)x->cpus); sw5p_kstr(&j, "cpus_mask", cpus); }
        sw5p_karr(&j, "targets");
        for (int t = 0; t < nt; t++) {
            uint64_t *v = x->ns + (size_t)t * n, target = (uint64_t)us[t] * 1000;
            static const uint64_t edges[] = {10000, 50000, 100000, 500000, 1000000};
            static const char *names[] = {"le10us", "le50us", "le100us", "le500us", "le1ms", "gt1ms"};
            uint64_t cnt[6] = {0};
            for (int k = 0; k < n; k++) { uint64_t over = v[k] > target ? v[k] - target : 0; int b = 0; while (b < 5 && over > edges[b]) b++; cnt[b]++; }
            sw5p_obj(&j);
            sw5p_ki64(&j, "target_us", us[t]);
            sw5p_kstats(&j, "actual_us", v, (size_t)n, 1e3);
            sw5p_kobj(&j, "overshoot");
            for (int b = 0; b < 6; b++) sw5p_ku64(&j, names[b], cnt[b]);
            sw5p_end_obj(&j);
            sw5p_end_obj(&j);
        }
        sw5p_end_arr(&j);
        sw5p_end_obj(&j);
        free(x->ns);
    }
    sw5p_end_arr(&j);
    sw5p_end_obj(&j);
    return sw5p_js_close(&j);
}

/* ---------- Q3: memory ---------- */
typedef struct { uint64_t rssLimit, vssLimit; } sw5p_hd_limit;               /* HiDebug_MemoryLimit (KiB) */
typedef struct { uint32_t totalMem, freeMem, availableMem; } sw5p_hd_sysmem;  /* HiDebug_SystemMemInfo (KiB) */
enum { Q3_MB_MAX = 4096, Q3_FLOOR_DEFAULT = 2048, Q3_FLOOR_SAFE = 1024, Q3_CHECK_MB = 16 };
/* (b), first (it only asks): q3b.json and a log line at once, before (a) and (c) can get the process killed; the
   resident-set limit in KiB (0: none known) */
static uint64_t q3b(const char *dir) {
    void *h = dlopen("libohhidebug.so", RTLD_NOW | RTLD_LOCAL);
    void (*lim)(sw5p_hd_limit *) = h ? (void (*)(sw5p_hd_limit *))dlsym(h, "OH_HiDebug_GetAppMemoryLimit") : NULL;
    void (*sys)(sw5p_hd_sysmem *) = h ? (void (*)(sw5p_hd_sysmem *))dlsym(h, "OH_HiDebug_GetSystemMemInfo") : NULL;
    const char *why = h ? "no OH_HiDebug_GetAppMemoryLimit" : "no libohhidebug.so";
    sw5p_hd_limit l = {0, 0}; sw5p_hd_sysmem m = {0, 0, 0};
    if (lim) {
        lim(&l);
        sw5p_log("q3b: app memory limit (hidebug): resident set %llu MiB, virtual %llu MiB", (unsigned long long)(l.rssLimit >> 10), (unsigned long long)(l.vssLimit >> 10));
    } else sw5p_log("q3b: no app memory limit (hidebug): %s", why);
    if (sys) sys(&m);
    sw5p_js j;
    if (!sw5p_js_open(&j, dir, "q3b")) {
        sw5p_obj(&j); sw5p_khead(&j, "q3b", 2);
        sw5p_kbool(&j, "available", lim != NULL);
        if (!lim) sw5p_kstr(&j, "why", why);
        else { sw5p_ku64(&j, "rss_limit_kib", l.rssLimit); sw5p_ku64(&j, "vss_limit_kib", l.vssLimit); }
        if (sys) { sw5p_kobj(&j, "system"); sw5p_ku64(&j, "total_kib", m.totalMem); sw5p_ku64(&j, "free_kib", m.freeMem); sw5p_ku64(&j, "available_kib", m.availableMem); sw5p_end_obj(&j); }
        sw5p_end_obj(&j); sw5p_js_close(&j);
    }
    return lim ? l.rssLimit : 0;
}
typedef struct {
    long req, req_asked, step, floor_mib, floor_asked; int unsafe;
    uint64_t rss_limit_kib, rss_guard_kib; size_t page;
} q3a_cfg;
typedef struct {
    const sw5p_mem_sample *s; int ns; long touched; const char *stopped, *state, *hold_cut;
    uint64_t t0, t_end; const sw5p_mem_sample *at_stop, *hold, *unmapped; double hold_s;
} q3a_state;
/* q3a.json (the end) or q3a-progress.json (every step, and the state after the touching) */
static void q3a_file(const char *dir, const char *name, const q3a_cfg *c, const q3a_state *x) {
    sw5p_js j; if (sw5p_js_open(&j, dir, name)) return;
    sw5p_obj(&j); sw5p_khead(&j, name, 2);
    sw5p_ki64(&j, "requested_mib", c->req); if (c->req_asked != c->req) sw5p_ki64(&j, "requested_mib_asked", c->req_asked);
    sw5p_ki64(&j, "step_mib", c->step); sw5p_ki64(&j, "check_mib", Q3_CHECK_MB);
    sw5p_ki64(&j, "floor_mib", c->floor_mib); if (c->floor_asked != c->floor_mib) sw5p_ki64(&j, "floor_mib_refused", c->floor_asked);
    sw5p_kbool(&j, "unsafe", c->unsafe);
    sw5p_ku64(&j, "rss_limit_kib", c->rss_limit_kib); sw5p_ku64(&j, "rss_guard_kib", c->rss_guard_kib);
    sw5p_ki64(&j, "page_size", (int64_t)c->page); sw5p_kstr(&j, "flags", "MAP_SHARED|MAP_ANONYMOUS|MAP_NORESERVE");
    sw5p_ki64(&j, "touched_mib", x->touched); sw5p_kstr(&j, "stopped", x->stopped); sw5p_kstr(&j, "state", x->state);
    sw5p_kf64(&j, "touch_seconds", x->t_end > x->t0 ? (x->t_end - x->t0) / 1e9 : 0);
    sw5p_karr(&j, "steps");
    for (int i = 0; i < x->ns; i++) { sw5p_obj(&j); sw5p_mem_write(&j, &x->s[i], x->t0); sw5p_end_obj(&j); }
    sw5p_end_arr(&j);
    if (x->at_stop) { sw5p_kobj(&j, "at_stop"); sw5p_mem_write(&j, x->at_stop, x->t0); sw5p_end_obj(&j); }
    if (x->hold) { sw5p_kobj(&j, "after_hold"); sw5p_kf64(&j, "hold_s", x->hold_s); sw5p_mem_write(&j, x->hold, x->t0); sw5p_end_obj(&j); }
    if (x->hold_cut) sw5p_kstr(&j, "hold_cut_by", x->hold_cut);
    if (x->unmapped) { sw5p_kobj(&j, "after_unmap"); sw5p_mem_write(&j, x->unmapped, x->t0); sw5p_end_obj(&j); }
    sw5p_end_obj(&j); sw5p_js_close(&j);
}
/* the guards of (a) on a fresh reading: NULL, or why the touching stops */
static const char *q3a_guard(const q3a_cfg *c, sw5p_mem_sample *x, long mib) {
    sw5p_mem_take(x, mib);
    if (c->floor_mib && x->m.mem_avail >= 0 && x->m.mem_avail < c->floor_mib * 1024) return "floor";
    long rss = x->s.vm_rss;
    if (rss < 0 && x->s.rss_anon >= 0 && x->s.rss_file >= 0 && x->s.rss_shmem >= 0) rss = x->s.rss_anon + x->s.rss_file + x->s.rss_shmem;
    if (c->rss_guard_kib && rss >= 0 && (uint64_t)rss >= c->rss_guard_kib) return "rss_limit";
    return NULL;
}
/* (a): q3a.json; how the touching ended ("done", "floor", "rss_limit", "map_failed", "no_memory") */
static const char *q3a(const char *dir, uint64_t rss_limit_kib) {
    q3a_cfg c; memset(&c, 0, sizeof c);
    c.unsafe = sw5p_env_long("SW5_PROBE_Q3_UNSAFE", 0, 0, 1) == 1;
    c.req_asked = c.req = sw5p_env_long("SW5_PROBE_Q3_MB", 3218, 16, 65536);
    if (c.req > Q3_MB_MAX) { c.req = Q3_MB_MAX; sw5p_log("SW5_PROBE_Q3_MB=%ld: at most %d MiB; %d", c.req_asked, Q3_MB_MAX, Q3_MB_MAX); }
    c.step = sw5p_env_long("SW5_PROBE_Q3_STEP_MB", 256, 16, 4096);
    c.floor_asked = c.floor_mib = sw5p_env_long("SW5_PROBE_Q3_FLOOR_MB", Q3_FLOOR_DEFAULT, 0, 65536);
    if (c.floor_mib < Q3_FLOOR_SAFE && !c.unsafe) {
        c.floor_mib = Q3_FLOOR_DEFAULT;
        sw5p_log("SW5_PROBE_Q3_FLOOR_MB=%ld refused: under %d MiB of MemAvailable the system kills apps (MKW near 1.0 GB); %d MiB (SW5_PROBE_Q3_UNSAFE=1 allows it)",
                 c.floor_asked, Q3_FLOOR_SAFE, Q3_FLOOR_DEFAULT);
    }
    c.rss_limit_kib = rss_limit_kib; c.rss_guard_kib = rss_limit_kib / 5 * 4;   /* docs/DESIGN-SW5.md 8.1: resident <= limit x 0.8 */
    c.page = (size_t)sysconf(_SC_PAGESIZE);
    size_t size = (size_t)c.req << 20;
    int cap = (int)(c.req / c.step) + 4;
    sw5p_mem_sample *s = calloc((size_t)cap, sizeof *s);
    if (!s) return "no_memory";
    q3a_state x = {.s = s, .stopped = "done", .state = "touching"};
    x.t0 = sw5p_now_ns();
    sw5p_mem_take(&s[x.ns++], 0);
    uint8_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        sw5p_log("【红】q3a: mmap of %ld MiB: %s", c.req, strerror(errno));
        x.stopped = "map_failed"; x.state = "unmapped"; x.t_end = x.t0;
        q3a_file(dir, "q3a", &c, &x);
        free(s); return "map_failed";
    }
    sw5p_mem_sample g, hold, unmapped;
    for (long mib = 0; mib < c.req; mib++) {
        uint8_t *m = p + ((size_t)mib << 20);
        for (size_t off = 0; off < (1u << 20); off += c.page) m[off] = (uint8_t)(mib + off / c.page + 1);
        x.touched = mib + 1;
        if (x.touched % Q3_CHECK_MB == 0) {
            const char *why = q3a_guard(&c, &g, x.touched);
            if (why) { x.stopped = why; break; }
        }
        if (x.touched % c.step == 0 && x.ns < cap - 2) {
            sw5p_mem_take(&s[x.ns++], x.touched);
            x.t_end = s[x.ns - 1].t_ns;
            q3a_file(dir, "q3a-progress", &c, &x);   /* every step so far, in case the system kills the process */
        }
    }
    x.t_end = sw5p_now_ns();
    if (strcmp(x.stopped, "done")) {   /* a guard: the memory goes back at once, the files after */
        munmap(p, size);
        x.at_stop = &g; x.state = "unmapped";
        sw5p_log("q3a: stopped at %ld of %ld MiB (%s: MemAvailable %ld MiB, floor %ld; VmRSS %ld MiB, guard %llu): unmapped at once",
                 x.touched, c.req, x.stopped, g.m.mem_avail >> 10, c.floor_mib, g.s.vm_rss >> 10, (unsigned long long)(c.rss_guard_kib >> 10));
        q3a_file(dir, "q3a-progress", &c, &x);
    } else {
        if (s[x.ns - 1].mib != x.touched) sw5p_mem_take(&s[x.ns++], x.touched);
        x.state = "holding"; q3a_file(dir, "q3a-progress", &c, &x);
        uint64_t h0 = sw5p_now_ns();
        for (int i = 0; i < 20 && !x.hold_cut; i++) {   /* 2 s held, the guards read every 100 ms */
            sw5p_sleep_ns(100000000ull);
            x.hold_cut = q3a_guard(&c, &hold, x.touched);
        }
        x.hold_s = (sw5p_now_ns() - h0) / 1e9; x.hold = &hold;
        munmap(p, size);
        x.state = "unmapped";
        q3a_file(dir, "q3a-progress", &c, &x);
    }
    sw5p_sleep_ns(1000000000ull);
    sw5p_mem_take(&unmapped, 0); x.unmapped = &unmapped;
    q3a_file(dir, "q3a", &c, &x);
    sw5p_log("q3a: %ld MiB touched in %.1f s (%s%s%s); MemAvailable %ld -> %ld MiB, RssShmem %ld MiB", x.touched, (x.t_end - x.t0) / 1e9, x.stopped,
             x.hold_cut ? ", hold cut by " : "", x.hold_cut ? x.hold_cut : "", s[0].m.mem_avail / 1024,
             (x.at_stop ? g.m.mem_avail : s[x.ns - 1].m.mem_avail) / 1024, (x.at_stop ? g.s.rss_shmem : s[x.ns - 1].s.rss_shmem) / 1024);
    free(s);
    return x.stopped;
}
typedef struct { uint64_t t_ns; long rss_file, cached; } q3c_point;
static void q3c_progress(const char *dir, const char *step, long rate, uint64_t t0) {
    sw5p_js j; if (sw5p_js_open(&j, dir, "q3c-progress")) return;
    sw5p_obj(&j); sw5p_khead(&j, "q3c-progress", 2);
    sw5p_kstr(&j, "step", step); sw5p_ki64(&j, "rate_per_s", rate); sw5p_kf64(&j, "t_ms", (sw5p_now_ns() - t0) / 1e6); sw5p_kmem(&j, "mem", t0);
    sw5p_end_obj(&j); sw5p_js_close(&j);
}
static int q3c_mode(sw5p_js *out, const char *mode, long rate, int fd, uint8_t *map, size_t size) {
    long secs = sw5p_env_long("SW5_PROBE_Q3_READ_S", 15, 1, 600);
    long kib = sw5p_env_long("SW5_PROBE_Q3_READ_KB", 36, 4, 65536), drop_s = sw5p_env_long("SW5_PROBE_Q3_DROP_S", 5, 0, 600);
    size_t page = (size_t)sysconf(_SC_PAGESIZE), len = (size_t)kib << 10;
    if (len > size) len = size;
    int cap = (int)(secs * 10 + 16), np = 0, ncyc = 0, cyc_cap = (int)(drop_s ? secs / drop_s + 2 : 2);
    q3c_point *pt = calloc((size_t)cap, sizeof *pt);
    struct { long peak, after_drop; } *cyc = calloc((size_t)cyc_cap, sizeof *cyc);
    uint8_t *buf = malloc(len);
    if (!pt || !cyc || !buf) { free(pt); free(cyc); free(buf); return -1; }
    sw5p_status st0; sw5p_meminfo mi0; sw5p_status_read(&st0); sw5p_meminfo_read(&mi0);   /* before: the baseline the peaks are read against */
    uint64_t rs = 0x5357355033ull ^ (uint64_t)getpid() ^ (uint64_t)rate, sum = 0, reads = 0, skipped = 0, bytes = 0;
    uint64_t t0 = sw5p_now_ns(), end = t0 + (uint64_t)secs * 1000000000ull, period = 1000000000ull / (uint64_t)rate, next = t0;
    uint64_t next_sample = t0, next_drop = drop_s ? t0 + (uint64_t)drop_s * 1000000000ull : UINT64_MAX;
    long cur_peak = 0;
    for (;;) {
        uint64_t now = sw5p_now_ns();
        if (now >= end) break;
        if (now >= next_sample) {
            sw5p_status st; sw5p_meminfo mi; sw5p_status_read(&st); sw5p_meminfo_read(&mi);
            if (np < cap) pt[np++] = (q3c_point){now, st.rss_file, mi.cached};
            if (st.rss_file > cur_peak) cur_peak = st.rss_file;
            next_sample += 100000000ull;
        }
        if (now >= next_drop) {
            if (map) madvise(map, size, MADV_DONTNEED);   /* nvn_vk.c seed_pages_drop_ranges */
            sw5p_status st; sw5p_status_read(&st);
            if (ncyc < cyc_cap) { cyc[ncyc].peak = cur_peak; cyc[ncyc].after_drop = st.rss_file; ncyc++; }
            cur_peak = st.rss_file; next_drop += (uint64_t)drop_s * 1000000000ull;
        }
        if (now >= next) {
            if (now > next + 100000000ull) { skipped += (now - next) / period; next = now; }   /* behind by 100 ms: no burst to catch up */
            size_t off = (size_t)(sw5p_rand64(&rs) % (uint64_t)(size - len + 1)) & ~(page - 1);
            if (map) { for (size_t k = 0; k < len; k += page) sum += map[off + k]; sum += map[off + len - 1]; }
            else { ssize_t r = pread(fd, buf, len, (off_t)off); if (r > 0) sum += buf[0]; }
            reads++; bytes += len; next += period;
            continue;
        }
        uint64_t wake = next < next_sample ? next : next_sample; if (next_drop < wake) wake = next_drop;
        now = sw5p_now_ns(); if (wake > now) sw5p_sleep_ns(wake - now);
    }
    if (ncyc < cyc_cap) { cyc[ncyc].peak = cur_peak; cyc[ncyc].after_drop = -1; ncyc++; }   /* the last, unfinished period */
    long peak = 0, peak_cached = 0;
    for (int i = 0; i < np; i++) { if (pt[i].rss_file > peak) peak = pt[i].rss_file; if (pt[i].cached > peak_cached) peak_cached = pt[i].cached; }
    sw5p_obj(out);
    sw5p_kstr(out, "mode", mode); sw5p_ki64(out, "seconds", secs); sw5p_ki64(out, "rate_per_s", rate); sw5p_ki64(out, "read_kib", kib);
    sw5p_ki64(out, "drop_s", drop_s); sw5p_ku64(out, "reads", reads); sw5p_ku64(out, "reads_skipped_behind", skipped);
    sw5p_kf64(out, "read_mib", bytes / 1048576.0); sw5p_ku64(out, "checksum", sum & 0xffff);
    sw5p_ki64(out, "rss_file_before_kib", st0.rss_file); sw5p_ki64(out, "cached_before_kib", mi0.cached);
    sw5p_ki64(out, "peak_rss_file_kib", peak); sw5p_ki64(out, "peak_cached_kib", peak_cached);
    sw5p_karr(out, "periods");
    for (int i = 0; i < ncyc; i++) { sw5p_obj(out); sw5p_ki64(out, "peak_rss_file_kib", cyc[i].peak); sw5p_ki64(out, "after_drop_rss_file_kib", cyc[i].after_drop); sw5p_end_obj(out); }
    sw5p_end_arr(out);
    sw5p_karr(out, "samples");   /* [t_ms, RssFile KiB, Cached KiB] every 100 ms */
    for (int i = 0; i < np; i++) { sw5p_arr(out); sw5p_f64(out, (pt[i].t_ns - t0) / 1e6); sw5p_i64(out, pt[i].rss_file); sw5p_i64(out, pt[i].cached); sw5p_end_arr(out); }
    sw5p_end_arr(out);
    sw5p_end_obj(out);
    sw5p_log("q3c %s at %ld/s: %llu reads of %ld KiB in %ld s, RssFile %ld -> peak %ld MiB", mode, rate, (unsigned long long)reads, kib, secs, st0.rss_file / 1024, peak / 1024);
    free(pt); free(cyc); free(buf);
    return 0;
}
/* (c): q3c.json (q3c.json.tmp while it runs; q3c-progress.json names the step); "done", or why not */
static const char *q3c(const char *dir) {
    long mib = sw5p_env_long("SW5_PROBE_Q3_FILE_MB", 6144, 0, 65536);
    long rates[4]; const char *re = getenv("SW5_PROBE_Q3_RATE");
    int nr = sw5p_parse_list(re && *re ? re : "400,1600", rates, 4, 1, 100000); if (!nr) nr = sw5p_parse_list("400,1600", rates, 4, 1, 100000);
    char path[1200]; snprintf(path, sizeof path, "%s/q3-file.bin", dir);
    unlink(path);   /* a run killed earlier may have left it */
    uint64_t tc = sw5p_now_ns();
    sw5p_js jj, *out = &jj;
    if (sw5p_js_open(out, dir, "q3c")) return "no_file";
    sw5p_obj(out); sw5p_khead(out, "q3c", 2);
    sw5p_ki64(out, "requested_mib", mib);
    const char *res = "done";
    if (!mib) { res = "skipped"; sw5p_kstr(out, "skipped", "SW5_PROBE_Q3_FILE_MB=0"); goto finish; }
    struct statvfs vf; long free_mib = -1;
    if (!statvfs(dir, &vf)) free_mib = (long)((uint64_t)vf.f_bavail * vf.f_frsize >> 20);
    sw5p_ki64(out, "free_mib_before", free_mib);
    if (free_mib >= 0 && mib > free_mib - 2048) mib = ((free_mib - 2048) / 256) * 256;
    if (mib < 256) { res = "skipped"; sw5p_kstr(out, "skipped", "less than 2.25 GiB free"); goto finish; }
    sw5p_ki64(out, "file_mib", mib);
    q3c_progress(dir, "write", 0, tc);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { res = "skipped"; sw5p_kstr(out, "skipped", strerror(errno)); goto finish; }
    size_t chunk = 8u << 20, size = (size_t)mib << 20, page = (size_t)sysconf(_SC_PAGESIZE);
    uint64_t *buf = malloc(chunk), rs = 0x9e5b0c0ffeeull, t0 = sw5p_now_ns(); int bad = !buf;
    for (size_t i = 0; buf && i < chunk / 8; i++) buf[i] = sw5p_rand64(&rs);
    for (size_t off = 0; !bad && off < size; off += chunk) {
        for (size_t k = 0; k < chunk; k += page) buf[k / 8] ^= (uint64_t)(off + k);   /* every page its own bytes */
        size_t done = 0;
        while (done < chunk) { ssize_t w = pwrite(fd, (uint8_t *)buf + done, chunk - done, (off_t)(off + done)); if (w <= 0) { if (w < 0 && errno == EINTR) continue; bad = 1; break; } done += (size_t)w; }
    }
    if (!bad) bad = fsync(fd) != 0;
    uint64_t t1 = sw5p_now_ns();
    free(buf);
    sw5p_kf64(out, "write_seconds", (t1 - t0) / 1e9); sw5p_kf64(out, "write_mib_per_s", (t1 - t0) ? mib / ((t1 - t0) / 1e9) : 0);
    if (bad) { res = "write_failed"; sw5p_kstr(out, "skipped", "write failed"); close(fd); sw5p_kbool(out, "deleted", unlink(path) == 0); goto finish; }
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);   /* the reads start from storage, as a pack the process has not read */
    sw5p_log("q3c: %ld MiB written in %.1f s", mib, (t1 - t0) / 1e9);
    const char *me = getenv("SW5_PROBE_Q3C");
    const char *modes = me && *me ? me : "mmap,pread";
    sw5p_karr(out, "rates"); for (int r = 0; r < nr; r++) sw5p_i64(out, rates[r]); sw5p_end_arr(out);
    sw5p_karr(out, "modes");
    for (int r = 0; r < nr; r++) {
        if (strstr(modes, "mmap")) {
            q3c_progress(dir, "mmap", rates[r], tc);
            uint8_t *m = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);   /* as vk_seed_pack.h maps the pack */
            if (m == MAP_FAILED) sw5p_log("【红】q3c: mmap: %s", strerror(errno));
            else { q3c_mode(out, "mmap", rates[r], fd, m, size); munmap(m, size); }
            posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
        }
        if (strstr(modes, "pread")) {
            q3c_progress(dir, "pread", rates[r], tc);
            q3c_mode(out, "pread", rates[r], fd, NULL, size);
            posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
        }
    }
    sw5p_end_arr(out);
    close(fd);
    sw5p_kbool(out, "deleted", unlink(path) == 0);
finish:
    sw5p_end_obj(out);
    q3c_progress(dir, res, 0, tc);
    return sw5p_js_close(out) ? "no_file" : res;
}
int sw5p_q3(const char *dir) {
    static const char *const old[] = {"q3.json", "q3a.json", "q3b.json", "q3c.json", "q3a-progress.json", "q3c-progress.json"};
    for (unsigned i = 0; i < sizeof old / sizeof *old; i++) {   /* an earlier run's parts would read as this run's */
        char p[1200]; snprintf(p, sizeof p, "%s/%s", dir, old[i]); unlink(p);
    }
    uint64_t t0 = sw5p_now_ns();
    sw5p_mem_sample start; sw5p_mem_take(&start, -1);
    uint64_t lim = q3b(dir);
    const char *a = q3a(dir, lim);
    const char *c = q3c(dir);
    sw5p_js j; if (sw5p_js_open(&j, dir, "q3")) return -1;
    sw5p_obj(&j);
    sw5p_khead(&j, "q3", 2);
    sw5p_kobj(&j, "start"); sw5p_mem_write(&j, &start, t0); sw5p_end_obj(&j);
    sw5p_kobj(&j, "parts");   /* the parts are files of their own: q3b.json, q3a.json, q3c.json */
    sw5p_ku64(&j, "b_rss_limit_kib", lim); sw5p_kstr(&j, "a", a); sw5p_kstr(&j, "c", c);
    sw5p_end_obj(&j);
    sw5p_kmem(&j, "end", t0);
    sw5p_end_obj(&j);
    return sw5p_js_close(&j) || !strcmp(a, "map_failed") || !strcmp(a, "no_memory") || !strcmp(c, "no_file") || !strcmp(c, "write_failed");
}

/* ---------- Q4: ETC2 transcode ---------- */
extern size_t totk_etc_encode(int kind, const uint32_t *rgba, uint32_t w, uint32_t h, uint64_t *dst, int quality);   /* ohos/etc_encode.cpp */
extern int nvn_bc_decode(uint32_t nvn_fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint8_t *dst, size_t dpitch);   /* gfx/tex/nvn_bcdec.c */
enum { Q4_BAND = 32 };   /* texel rows a band: vk_res.c bc_to_etc */
typedef struct {
    int kind, quality; uint32_t fmt;   /* fmt 0: RGBA8 picture in; else BC blocks of that NVN format */
    const uint32_t *rgba; const uint8_t *blocks; size_t pitch;
    uint32_t w, h; uint8_t *out; size_t bb;
    atomic_uint next; atomic_int bad;
} q4_job;
static void q4_band(q4_job *j, unsigned i) {
    uint32_t y0 = i * Q4_BAND;
    uint64_t *dst = (uint64_t *)(j->out + (size_t)(y0 / 4) * (j->w / 4) * j->bb);
    if (!j->fmt) {
        if (totk_etc_encode(j->kind, j->rgba + (size_t)y0 * j->w, j->w, Q4_BAND, dst, j->quality) != (size_t)(j->w / 4) * (Q4_BAND / 4) * j->bb) atomic_store(&j->bad, 1);
        return;
    }
    /* vk_res.c etc_band: decode the band's blocks, swap to etcpak's B,G,R,A, encode */
    uint32_t *rgba = malloc((size_t)j->w * Q4_BAND * 4);
    if (!rgba || nvn_bc_decode(j->fmt, j->blocks + (size_t)(y0 / 4) * j->pitch, j->pitch, j->w, Q4_BAND, (uint8_t *)rgba, (size_t)j->w * 4)) { free(rgba); atomic_store(&j->bad, 1); return; }
    for (size_t k = 0, n = (size_t)j->w * Q4_BAND; k < n; k++) { uint32_t p = rgba[k]; rgba[k] = (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu); }
    if (totk_etc_encode(j->kind, rgba, j->w, Q4_BAND, dst, j->quality) != (size_t)(j->w / 4) * (Q4_BAND / 4) * j->bb) atomic_store(&j->bad, 1);
    free(rgba);
}
static void *q4_worker(void *arg) {
    q4_job *j = arg; unsigned bands = j->h / Q4_BAND;
    for (unsigned i; (i = atomic_fetch_add(&j->next, 1)) < bands;) q4_band(j, i);
    return NULL;
}
/* one configuration: whole pictures until at least min_ns have passed; the seconds of those */
static double q4_time(q4_job *j, int threads, uint64_t min_ns, unsigned *reps_out) {
    unsigned reps = 0; uint64_t t0 = sw5p_now_ns(), now;
    do {
        atomic_store(&j->next, 0);
        pthread_t t[8]; int nt = 0;
        for (int k = 1; k < threads && k < 8; k++) if (!pthread_create(&t[nt], NULL, q4_worker, j)) nt++;
        q4_worker(j);
        for (int k = 0; k < nt; k++) pthread_join(t[k], NULL);
        reps++; now = sw5p_now_ns();
    } while (now - t0 < min_ns && reps < 100000);
    *reps_out = reps;
    return (now - t0) / 1e9;
}
int sw5p_q4(const char *dir) {
    long px = sw5p_env_long("SW5_PROBE_Q4_PX", 1024, 64, 4096) & ~31L; if (px < 64) px = 64;
    uint64_t min_ns = (uint64_t)sw5p_env_long("SW5_PROBE_Q4_MS", 500, 1, 60000) * 1000000ull;
    long threads[4]; const char *te = getenv("SW5_PROBE_Q4_THREADS");
    int nth = sw5p_parse_list(te && *te ? te : "1,3,4", threads, 4, 1, 8); if (!nth) nth = sw5p_parse_list("1,3,4", threads, 4, 1, 8);
    uint32_t w = (uint32_t)px, h = (uint32_t)px;
    size_t texels = (size_t)w * h;
    uint32_t *rgba = malloc(texels * 4); uint8_t *out = malloc(texels);   /* ETC2 RGBA8: one byte a texel */
    uint8_t *blocks = malloc(texels);                                      /* BC3 / BC7: one byte a texel, BC1 half */
    if (!rgba || !out || !blocks) { free(rgba); free(out); free(blocks); return -1; }
    /* the picture: gradients, a soft wave, hard edges and noise (etcpak's fast paths see neither flat blocks only nor
       noise only); alpha a gradient with steps */
    uint64_t rs = 0x5357355f5134ull;
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        uint32_t n = (uint32_t)sw5p_rand64(&rs);
        uint32_t r = (x * 255 / w + (n & 15)) & 255, g = (uint32_t)(127.5 + 120 * sin((x + 2.0 * y) * 0.031)) & 255;
        uint32_t b = ((x / 37 + y / 29) & 1) ? 200 + (n >> 8 & 31) : 40 + (n >> 13 & 31);
        uint32_t a = ((x + y) * 255 / (w + h)) & 0xf0;
        rgba[(size_t)y * w + x] = r | g << 8 | b << 16 | a << 24;
    }
    sw5p_js j; if (sw5p_js_open(&j, dir, "q4")) { free(rgba); free(out); free(blocks); return -1; }
    sw5p_obj(&j);
    sw5p_khead(&j, "q4", 2);
    sw5p_kobj(&j, "image"); sw5p_ku64(&j, "w", w); sw5p_ku64(&j, "h", h); sw5p_ku64(&j, "rgba_bytes", texels * 4); sw5p_ku64(&j, "band_rows", Q4_BAND); sw5p_end_obj(&j);
    sw5p_kf64(&j, "min_seconds", min_ns / 1e9);
    int bad = 0;
    sw5p_karr(&j, "encode");
    for (int kind = 0; kind < 2; kind++) for (int q = 0; q < 2; q++) for (int t = 0; t < nth; t++) {
        q4_job jb = {.kind = kind, .quality = q, .rgba = rgba, .w = w, .h = h, .out = out, .bb = kind ? 16 : 8};
        atomic_init(&jb.next, 0); atomic_init(&jb.bad, 0);
        unsigned reps; double s = q4_time(&jb, (int)threads[t], min_ns, &reps);
        double mib = (double)texels * 4 * reps / 1048576.0;
        sw5p_obj(&j);
        sw5p_kstr(&j, "format", kind ? "ETC2_RGBA8" : "ETC2_RGB8"); sw5p_ki64(&j, "kind", kind); sw5p_ki64(&j, "quality", q);
        sw5p_ki64(&j, "threads", threads[t]); sw5p_ku64(&j, "reps", reps); sw5p_kf64(&j, "seconds", s);
        sw5p_kf64(&j, "mib_per_s", mib / s); sw5p_kf64(&j, "mpx_per_s", (double)texels * reps / 1e6 / s);
        sw5p_kbool(&j, "ok", !atomic_load(&jb.bad));
        sw5p_end_obj(&j);
        bad |= atomic_load(&jb.bad);
        sw5p_log("q4 encode kind %d quality %d threads %ld: %.1f MiB/s", kind, q, threads[t], mib / s);
    }
    sw5p_end_arr(&j);
    /* BC1 (RGB, 0x41: ETC2 RGB8), BC3 (0x44: ETC2 RGBA8), BC7 (0x4d: ETC2 RGBA8), as vk_fmt.c vk_fmt_bc_etc */
    static const struct { uint32_t fmt; const char *name; int bpb, kind; } bc[] = {{0x41, "BC1_RGB", 8, 0}, {0x44, "BC3", 16, 1}, {0x4d, "BC7", 16, 1}};
    sw5p_karr(&j, "transcode");
    for (int f = 0; f < 3; f++) {
        size_t nb = (size_t)(w / 4) * (h / 4);
        for (size_t i = 0; i < nb; i++) {
            uint8_t *b = blocks + i * bc[f].bpb;
            for (int k = 0; k < bc[f].bpb; k += 8) { uint64_t v = sw5p_rand64(&rs); memcpy(b + k, &v, 8); }
            if (bc[f].fmt == 0x4d) { int m = (int)(b[1] & 7); b[0] = (uint8_t)((b[0] & ~((2u << m) - 1)) | (1u << m)); }   /* a BC7 mode bit, never the reserved 0 */
        }
        for (int q = 0; q < 2; q++) for (int t = 0; t < nth; t++) {
            q4_job jb = {.kind = bc[f].kind, .quality = q, .fmt = bc[f].fmt, .blocks = blocks, .pitch = (size_t)(w / 4) * bc[f].bpb, .w = w, .h = h, .out = out, .bb = bc[f].kind ? 16 : 8};
            atomic_init(&jb.next, 0); atomic_init(&jb.bad, 0);
            unsigned reps; double s = q4_time(&jb, (int)threads[t], min_ns, &reps);
            double mib = (double)texels * 4 * reps / 1048576.0;
            sw5p_obj(&j);
            char fx[8]; snprintf(fx, sizeof fx, "%#x", bc[f].fmt);
            sw5p_kstr(&j, "source", bc[f].name); sw5p_kstr(&j, "nvn_format", fx); sw5p_ki64(&j, "kind", bc[f].kind); sw5p_ki64(&j, "quality", q);
            sw5p_ki64(&j, "threads", threads[t]); sw5p_ku64(&j, "reps", reps); sw5p_kf64(&j, "seconds", s);
            sw5p_kf64(&j, "mib_per_s", mib / s); sw5p_kf64(&j, "bc_mib_per_s", (double)nb * bc[f].bpb * reps / 1048576.0 / s);
            sw5p_kf64(&j, "mpx_per_s", (double)texels * reps / 1e6 / s);
            sw5p_kbool(&j, "ok", !atomic_load(&jb.bad));
            sw5p_end_obj(&j);
            bad |= atomic_load(&jb.bad);
            sw5p_log("q4 transcode %s quality %d threads %ld: %.1f MiB/s", bc[f].name, q, threads[t], mib / s);
        }
    }
    sw5p_end_arr(&j);
    sw5p_end_obj(&j);
    free(rgba); free(out); free(blocks);
    return sw5p_js_close(&j) || bad;
}

/* ---------- the switch ---------- */
static void *sw5p_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "sw5-probe");
    sw5p_note(sw5p_g_dir, "begin run=%s probes=%s pid=%d", sw5p_g_run, sw5p_g_list, (int)getpid());
    static const struct { int bit; const char *name; int (*fn)(const char *); } order[] = {
        {SW5P_Q1, "q1", sw5p_q1}, {SW5P_Q2, "q2", sw5p_q2}, {SW5P_Q4, "q4", sw5p_q4}, {SW5P_Q3, "q3", sw5p_q3}, {SW5P_Q5, "q5", sw5p_q5}};
    int total = 0, k = 0;
    for (unsigned i = 0; i < sizeof order / sizeof *order; i++) total += !!(sw5p_g_mask & order[i].bit);
    for (unsigned i = 0; i < sizeof order / sizeof *order; i++) {
        if (!(sw5p_g_mask & order[i].bit)) continue;
        char detail[200];
        snprintf(detail, sizeof detail, "%s (%d of %d), run %s; the game does not start (SW5_PROBE, results in files/android/probe)", order[i].name, ++k, total, sw5p_g_run);
        runtime_boot_status("SW5 probes running", detail);   /* the game page shows which probe runs */
        uint64_t t = sw5p_now_ns();
        sw5p_note(sw5p_g_dir, "%s start", order[i].name);
        int rc = order[i].fn(sw5p_g_dir);
        if (!atomic_load(&sw5p_g_ended)) sw5p_note(sw5p_g_dir, "%s end rc=%d %.1f s", order[i].name, rc, (sw5p_now_ns() - t) / 1e9);
    }
    if (!atomic_exchange(&sw5p_g_ended, 1)) {
        sw5p_note(sw5p_g_dir, "end run=%s", sw5p_g_run);
        runtime_boot_status("SW5 probes done", "results in files/android/probe; the game does not start (SW5_PROBE)");
    }
    return NULL;
}
/* totk_napi.c: 1 when SW5_PROBE named a probe and SW5_PROBE_RUN a run id that has not run here (the probes run on their
   own thread and the game is not started), else 0: nothing done when SW5_PROBE is unset, empty or 0, one log line
   otherwise */
int sw5_probe_start(const char *wdir) {
    const char *e = getenv("SW5_PROBE");
    if (!e || !*e || !strcmp(e, "0")) return 0;
    int mask = 0; char bad[96] = ""; size_t nb = 0;
    for (const char *s = e; *s;) {
        while (*s == ',' || *s == ' ' || *s == ';') s++;
        const char *t = s; while (*s && *s != ',' && *s != ' ' && *s != ';') s++;
        size_t n = (size_t)(s - t);
        if (!n) continue;
        if (n == 2 && t[0] == 'q' && t[1] >= '1' && t[1] <= '5') mask |= 1 << (t[1] - '1');
        else if (n == 3 && !strncmp(t, "all", 3)) mask |= SW5P_Q1 | SW5P_Q2 | SW5P_Q3 | SW5P_Q4;
        else if (nb + n + 2 < sizeof bad) { nb += (size_t)snprintf(bad + nb, sizeof bad - nb, "%s%.*s", nb ? " " : "", (int)n, t); }
    }
    if (bad[0]) sw5p_log("SW5_PROBE=%s: not a probe: %s (q1-q5, all)", e, bad);
    if (!mask) { sw5p_log("SW5_PROBE=%s names no probe (q1-q5, all): the game starts as usual", e); return 0; }
    const char *r = getenv("SW5_PROBE_RUN"); size_t k = 0;
    for (; r && r[k] && k < sizeof sw5p_g_run - 1; k++) sw5p_g_run[k] = (char)(isalnum((unsigned char)r[k]) || r[k] == '-' || r[k] == '_' ? r[k] : '_');
    sw5p_g_run[k] = 0;
    if (!k) { sw5p_log("SW5_PROBE=%s without SW5_PROBE_RUN: the probes run only under a run id of their own (native-harmonyos/sw5/probe_sw5.ps1 gives each launch one); the game starts as usual", e); return 0; }
    snprintf(sw5p_g_dir, sizeof sw5p_g_dir, "%s/probe", wdir);
    if (mkdir(sw5p_g_dir, 0770) && errno != EEXIST) sw5p_log("【红】cannot make %s: %s", sw5p_g_dir, strerror(errno));
    /* one id runs once: an env file left on the phone (a launch the system killed, a script stopped halfway) starts the
       game the next time, not the probes again */
    char rp[1200]; snprintf(rp, sizeof rp, "%s/runs.txt", sw5p_g_dir);
    FILE *f = fopen(rp, "r");
    if (f) {
        char line[96]; int seen = 0;
        while (fgets(line, sizeof line, f)) { line[strcspn(line, "\r\n")] = 0; seen |= !strcmp(line, sw5p_g_run); }
        fclose(f);
        if (seen) { sw5p_log("SW5_PROBE_RUN=%s already ran (%s): the game starts as usual; delete the env file that names SW5_PROBE", sw5p_g_run, rp); return 0; }
    }
    if (!(f = fopen(rp, "a"))) { sw5p_log("【红】cannot write %s: %s; the probes do not run, the game starts as usual", rp, strerror(errno)); return 0; }
    fprintf(f, "%s\n", sw5p_g_run); fflush(f); fsync(fileno(f)); fclose(f);
    sw5p_g_mask = mask; sw5p_g_t0 = sw5p_now_ns();
    size_t o = 0; sw5p_g_list[0] = 0;
    for (int b = 0; b < 5; b++) if (mask & (1 << b)) o += (size_t)snprintf(sw5p_g_list + o, sizeof sw5p_g_list - o, "%sq%d", o ? "," : "", b + 1);
    sw5p_log("SW5_PROBE=%s run %s: probes %s run instead of the game (results in %s; docs/DESIGN-SW5.md section 10 P4); the game does not start", e, sw5p_g_run, sw5p_g_list, sw5p_g_dir);
    runtime_boot_status("SW5 probes starting", sw5p_g_list);
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 8u << 20);
    pthread_t t; int rc = pthread_create(&t, &a, sw5p_thread, NULL);
    pthread_attr_destroy(&a);
    if (rc) sw5p_log("【红】the probe thread could not start (%d); nothing runs", rc);
    else pthread_detach(t);
    return 1;
}
#endif
