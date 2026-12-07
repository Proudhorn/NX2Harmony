/* Samurai Warriors 5's single-capability probes Q1-Q5 (docs/DESIGN-SW5.md section 10 P4, 8.1, 8.2, 8.4 item 1;
   docs/review/p0-platform.md section 12), shared by ohos/sw5_probe.inc (the switch SW5_PROBE, the JSON writer, the /proc
   readers, Q2 sleep precision, Q3 memory, Q4 ETC2 transcode), ohos/sw5_probe_q1.inc (Q1 the Vulkan pipeline cache, with an
   instance and device of its own) and ohos/sw5_probe_q5.inc (Q5 the present cadence of a synthetic 30 fps producer through
   hle_nvn.c's own window, queue and present entry points). ohos/totk_napi.c includes the three inside
   #if defined(TOTK_GAME_SW5): one compile unit with it, so no game gets a unit or a command line more and every other
   game's preprocessed totk_napi.c is what it was (tools/sparse_selftest/oot_same.py).
   The probes need no game data. They run instead of the game when SW5_PROBE names them and SW5_PROBE_RUN gives the run an
   id that has not run before (ohos/totk_napi.c; probe/runs.txt); unset, empty or 0, nothing is done, written or logged.
   Results go to <filesDir>/android/probe/ (q1a.json, q1b.json, q2.json, q2-samples.csv, q3.json with q3a.json, q3b.json,
   q3c.json and their -progress files, q4.json, q5.json, q5-progress.json, status.txt, runs.txt);
   native-harmonyos/sw5/probe_sw5.ps1 starts them and pulls them back, native-harmonyos/sw5/probe_sum_sw5.py reads them.
   Host tests: tests/host/run_sw5_probe.py (lavapipe). */
#pragma once
#if defined(TOTK_GAME_SW5)
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define SW5P_Q1 0x01
#define SW5P_Q2 0x02
#define SW5P_Q3 0x04
#define SW5P_Q4 0x08
#define SW5P_Q5 0x10

/* A small JSON writer: each value is written straight to the file; the file is <dir>/<name>.json.tmp until
   sw5p_js_close renames it to <name>.json, so a reader never sees half a file (a probe that kills the process leaves its
   last whole snapshot: sw5p_js_snapshot). */
typedef struct {
    FILE *f;
    int depth, after_key, failed;
    unsigned char first[48];
    char path[1100], tmp[1110];
} sw5p_js;
int sw5p_js_open(sw5p_js *j, const char *dir, const char *name);
int sw5p_js_close(sw5p_js *j);   /* 0: <name>.json is complete */
void sw5p_obj(sw5p_js *j);
void sw5p_end_obj(sw5p_js *j);
void sw5p_arr(sw5p_js *j);
void sw5p_end_arr(sw5p_js *j);
void sw5p_key(sw5p_js *j, const char *k);
void sw5p_str(sw5p_js *j, const char *s);
void sw5p_u64(sw5p_js *j, uint64_t v);
void sw5p_i64(sw5p_js *j, int64_t v);
void sw5p_f64(sw5p_js *j, double v);   /* not finite: null */
void sw5p_bool(sw5p_js *j, int v);
void sw5p_null(sw5p_js *j);
void sw5p_kobj(sw5p_js *j, const char *k);
void sw5p_karr(sw5p_js *j, const char *k);
void sw5p_kstr(sw5p_js *j, const char *k, const char *s);
void sw5p_ku64(sw5p_js *j, const char *k, uint64_t v);
void sw5p_ki64(sw5p_js *j, const char *k, int64_t v);
void sw5p_kf64(sw5p_js *j, const char *k, double v);
void sw5p_kbool(sw5p_js *j, const char *k, int v);
/* {"n", "min", "p50", "p90", "p95", "p99", "max", "mean"} of n samples in nanoseconds, written in `unit` nanoseconds
   (1e3: microseconds, 1e6: milliseconds); the samples are sorted in place. n 0: {"n": 0}. */
void sw5p_kstats(sw5p_js *j, const char *k, uint64_t *ns, size_t n, double unit);
double sw5p_pct(const uint64_t *sorted, size_t n, double p);   /* nearest-rank percentile of sorted samples */

/* the process's memory as the kernel tells it, KiB (-1: the line was not there) */
typedef struct { long mem_total, mem_free, mem_avail, cached, shmem, swap_total, swap_free; } sw5p_meminfo;
typedef struct { long vm_rss, rss_anon, rss_file, rss_shmem, vm_swap, vm_size; } sw5p_status;
int sw5p_meminfo_read(sw5p_meminfo *m);
int sw5p_status_read(sw5p_status *s);
void sw5p_kmem(sw5p_js *j, const char *k, uint64_t t0_ns);   /* {"t_ms", meminfo and status fields} now */

uint64_t sw5p_now_ns(void);
void sw5p_sleep_ns(uint64_t ns);
long sw5p_env_long(const char *name, long def, long lo, long hi);   /* out of range or not a number: def, with a log line */
void sw5p_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* "[sw5-probe] ..." to stderr (totk-native.log) */
void sw5p_note(const char *dir, const char *fmt, ...) __attribute__((format(printf, 2, 3)));   /* a line of status.txt */
uint64_t sw5p_rand64(uint64_t *state);   /* splitmix64 */
void sw5p_kdevice(sw5p_js *j);           /* {"machine", "cpus", "page_size", "kernel"} */
/* "probe", "version", "run" (SW5_PROBE_RUN: which launch wrote the file) and "device" */
void sw5p_khead(sw5p_js *j, const char *probe, unsigned version);
/* the probes ended before their thread did (Q5's watchdog): "<probe> end rc=<rc> <s> s (<why>)" and "end run=<id>" in
   status.txt, once; the probe thread then writes neither */
void sw5p_end_early(const char *probe, int rc, double seconds, const char *why);
/* the runtime's boot status (runtime/runtime.h; frontend_ohos.c shows it on the game page, frontend_headless.c logs it) */
void runtime_boot_status(const char *stage, const char *detail);

int sw5p_q1(const char *dir);   /* sw5_probe_q1.inc; 0 = its JSON is complete */
int sw5p_q2(const char *dir);
int sw5p_q3(const char *dir);
int sw5p_q4(const char *dir);
int sw5p_q5(const char *dir);   /* sw5_probe_q5.inc */
#endif
