/* Samurai Warriors 5's probe Q5: what the host's own present path makes of a steady 30 fps producer (docs/DESIGN-SW5.md
   section 10 P4 Q5, 8.2 "限帧器和帧末"; docs/review/p0-platform.md 3.3 and section 12 P5; ohos/sw5_probe.h). The design
   rules out the two pacing layers adding up (KTGL waits out 1/fps itself, the host holds a frame 1/60 s), and keeps this
   probe to tell a host-made 28-29 fps from the game's own before P5 reads its title frame times.

   The producer is a small NVN client of hle_nvn.c's own entry points (looked up by name with nvn_slot_fn, called on this
   thread as the game's threads call them, no guest code): a device, a queue, SW5_PROBE_Q5_TEX (2) window textures of
   SW5_PROBE_Q5_W x SW5_PROBE_Q5_H (1920 x 1080, the game's fixed window, docs/DESIGN-SW5.md 8.2) RGBA8 in a GPU-only
   compressible pool, a window with present interval 1 (SW5's, docs/DESIGN-SW5.md 8.2), a command buffer. Each frame, as
   SW5's frame (P1a O4, docs/DESIGN-SW5.md 8.2):
     wait      KIDS' frame task: until 1/SW5_PROBE_Q5_FPS (30) after the last frame's start, sleeping 1 ms at a time
               (nanosleep: the OS timer of the host's SleepThread, without its virtual core) while 1 ms or more is
               left, spinning for the rest;
     acquire   nvnWindowAcquireTexture, then nvnSyncWait on its sync;
     GPU work  with SW5_PROBE_Q5_GPU=1 (default) a recording that clears the texture to a colour of the frame
               (nvnCommandBufferSetRenderTargets + ClearColor), submitted with nvnQueueSubmitCommands;
     present   nvnQueuePresentTexture (hle_nvn.c: the hold of interval / DM_PRESENT_HZ, then vk_draw.c mtl_present and the
               presenter's window copy);
     frame end with SW5_PROBE_Q5_FRAMEEND=1 (default) nvnQueueFenceSync for this frame and nvnSyncWait(previous, 0) with
               sched_yield until it is done: one frame in flight, as SW5's device present polls (main+0x7ebe4c).
   The window is the game page's (probe_sw5.ps1 starts the app with --ps view game): frames go on until the presenter shows
   one (frontend_ohos.c's frame counter, read through totk_ohos_boot_status) or SW5_PROBE_Q5_WAIT_S (15) pass, then
   SW5_PROBE_Q5_WARM (60) more, then SW5_PROBE_Q5_FRAMES (900, 30 s) measured. q5.json: the intervals between present calls
   and between frame starts (ms), the producer's frame rate, the time each step took, frames shown by the presenter in
   the window and their rate, every measured present time.
   What it does not measure: the runtime's virtual cores (a guest SleepThread gives its core up and waits in core_take
   for one after the sleep; a YieldThread may hand it over, runtime/threads.c case 0x0B) and the scheduler helpers
   (ohos_sched.c, ohos_gameperf.c) do not run: the game is not started (the game page still reports its game scene to the
   system). So a "not slower" here clears the present path only; P5's TOTK_SVC_PROFILE and core-wait counts clear the
   virtual-core layer.
   A watchdog thread writes q5-progress.json every 2 s (frames so far, their statistics, the step the producer is in);
   when one call does not come back within SW5_PROBE_Q5_STUCK_S (10) or the run passes SW5_PROBE_Q5_DEADLINE_S
   (SW5_PROBE_Q5_WAIT_S + 2 x (warm + measured frames) / fps + 30), it writes q5.json from what was measured with
   "error": "timeout in <step>" (or "deadline"), and ends the run in status.txt, so a hang leaves a result. */
#if defined(TOTK_GAME_SW5)
#include "sw5_probe.h"
#include "nvn_protos.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

void *nvn_slot_fn(const char *name);   /* hle_nvn.c: the implementation of an entry point, by name */
/* frontend_ohos.c (window builds): frames > 0 once the presenter showed one */
__attribute__((weak)) void totk_ohos_boot_status(char *stage, size_t stage_cap, char *detail, size_t detail_cap,
                                                 double *done, double *total, int *items, double *frames, double *elapsed);
static double q5_shown_frames(void) {
    if (!totk_ohos_boot_status) return -1;
    char st[8], de[8]; double d = 0, t = 0, f = 0, e = 0; int it = 0;
    totk_ohos_boot_status(st, sizeof st, de, sizeof de, &d, &t, &it, &f, &e);
    return f;
}

#define Q5_FNS(X) X(nvnDeviceBuilderSetDefaults) X(nvnDeviceBuilderSetFlags) X(nvnDeviceInitialize) \
    X(nvnQueueBuilderSetDefaults) X(nvnQueueBuilderSetDevice) X(nvnQueueInitialize) \
    X(nvnMemoryPoolBuilderSetDefaults) X(nvnMemoryPoolBuilderSetDevice) X(nvnMemoryPoolBuilderSetFlags) X(nvnMemoryPoolBuilderSetStorage) \
    X(nvnMemoryPoolInitialize) \
    X(nvnTextureBuilderSetDefaults) X(nvnTextureBuilderSetDevice) X(nvnTextureBuilderSetFlags) X(nvnTextureBuilderSetTarget) \
    X(nvnTextureBuilderSetFormat) X(nvnTextureBuilderSetSize2D) X(nvnTextureBuilderGetStorageSize) X(nvnTextureBuilderGetStorageAlignment) \
    X(nvnTextureBuilderSetStorage) X(nvnTextureInitialize) \
    X(nvnWindowBuilderSetDefaults) X(nvnWindowBuilderSetDevice) X(nvnWindowBuilderSetTextures) X(nvnWindowBuilderSetPresentInterval) \
    X(nvnWindowInitialize) \
    X(nvnSyncInitialize) X(nvnCommandBufferInitialize) X(nvnCommandBufferAddCommandMemory) X(nvnCommandBufferAddControlMemory) \
    X(nvnCommandBufferBeginRecording) X(nvnCommandBufferSetRenderTargets) X(nvnCommandBufferClearColor) X(nvnCommandBufferEndRecording) \
    X(nvnQueueSubmitCommands) X(nvnQueueFlush) X(nvnWindowAcquireTexture) X(nvnSyncWait) X(nvnQueuePresentTexture) X(nvnQueueFenceSync)
#define Q5_FIELD(n) NVNT_##n n;
typedef struct { Q5_FNS(Q5_FIELD) } q5_nvn;
#define Q5_LOOK(n) f->n = (NVNT_##n)nvn_slot_fn(#n);
static void q5_resolve(q5_nvn *f) { Q5_FNS(Q5_LOOK) }

enum { Q5_CMD = 64 << 10, Q5_CTL = 16 << 10, Q5_RING = 2 };
typedef struct {
    _Alignas(64) NVNdevice dev; _Alignas(64) NVNdeviceBuilder db;
    _Alignas(64) NVNqueue q; _Alignas(64) NVNqueueBuilder qb;
    _Alignas(64) NVNmemoryPool tpool; _Alignas(64) NVNmemoryPool cpool; _Alignas(64) NVNmemoryPoolBuilder pb;
    _Alignas(64) NVNtexture tex[4]; _Alignas(64) NVNtextureBuilder tb;
    _Alignas(64) NVNwindow win; _Alignas(64) NVNwindowBuilder wb;
    _Alignas(64) NVNcommandBuffer cb;
    _Alignas(64) NVNsync acq; _Alignas(64) NVNsync fend[Q5_RING];
    _Alignas(64) uint8_t ctl[Q5_RING][Q5_CTL];
    NVNtexture *texp[4];
} q5_objs;
typedef struct { uint64_t start, acquired, submitted, present_end, end; double shown; int idx, yields; } q5_frame;
/* the step the producer is in: the watchdog names it when a call does not come back */
enum { Q5S_SETUP, Q5S_WAIT, Q5S_ACQUIRE, Q5S_SYNC, Q5S_RECORD, Q5S_SUBMIT, Q5S_PRESENT, Q5S_FENCE, Q5S_FRAME_END, Q5S_STATUS, Q5S_N };
static const char *const q5_step_name[Q5S_N] = {"setup", "kids_wait", "acquire", "acquire_sync_wait", "record", "submit", "present", "fence",
                                                "frame_end_wait", "boot_status"};
typedef struct {
    const char *dir; int ntex, fps, w, h, frames, warm, gpu, frame_end; long wait_s, stuck_s, deadline_s;
    uint64_t t_begin, stuck_ns, deadline_ns;
    pthread_mutex_t mu;   /* the producer's results below; the watchdog copies them */
    q5_frame *fr; int measured, total, window; uint64_t window_at, slept, sync_timeouts, end_timeouts; double shown0;
    char err[200];
    atomic_int step; _Atomic uint64_t step_t0;
    atomic_int reported, finished;   /* reported: q5.json is (being) written, by the producer or the watchdog */
} q5_state;
typedef struct { int measured, total, window, step; uint64_t window_at, slept, sync_timeouts, end_timeouts, step_ns; double shown0; char err[200]; q5_frame *fr; } q5_snap;
static void q5_step(q5_state *S, int step) {
    atomic_store_explicit(&S->step_t0, sw5p_now_ns(), memory_order_relaxed); atomic_store_explicit(&S->step, step, memory_order_relaxed);
}
static void q5_snap_take(q5_state *S, q5_snap *x) {
    memset(x, 0, sizeof *x);
    pthread_mutex_lock(&S->mu);
    x->measured = S->measured; x->total = S->total; x->window = S->window; x->window_at = S->window_at; x->slept = S->slept;
    x->sync_timeouts = S->sync_timeouts; x->end_timeouts = S->end_timeouts; x->shown0 = S->shown0;
    snprintf(x->err, sizeof x->err, "%s", S->err);
    x->fr = malloc(((size_t)x->measured + 1) * sizeof *x->fr);
    if (x->fr) memcpy(x->fr, S->fr, (size_t)x->measured * sizeof *x->fr); else x->measured = 0;
    pthread_mutex_unlock(&S->mu);
    x->step = atomic_load(&S->step);
    uint64_t t = atomic_load(&S->step_t0), now = sw5p_now_ns(); x->step_ns = t && now > t ? now - t : 0;
}

static void q5_kids_wait(uint64_t until, uint64_t *slept) {
    for (;;) {
        uint64_t now = sw5p_now_ns();
        if (now >= until) return;
        if (until - now >= 1000000) { struct timespec ms = {0, 1000000}; nanosleep(&ms, NULL); (*slept)++; }   /* SleepThread(1 ms)'s OS timer */
        /* under 1 ms left: KIDS runs its tasks; here the time is spun away */
    }
}
static void q5_write_bins(sw5p_js *j, const char *k, const uint64_t *ns, size_t n) {
    static const double edges[] = {30, 32, 33, 33.6, 34, 35, 40, 50};   /* ms */
    static const char *names[] = {"lt30", "30_32", "32_33", "33_33.6", "33.6_34", "34_35", "35_40", "40_50", "ge50"};
    uint64_t c[9] = {0};
    for (size_t i = 0; i < n; i++) { double ms = ns[i] / 1e6; int b = 0; while (b < 8 && ms >= edges[b]) b++; c[b]++; }
    sw5p_kobj(j, k); for (int b = 0; b < 9; b++) sw5p_ku64(j, names[b], c[b]); sw5p_end_obj(j);
}
/* q5.json (the end, or the watchdog's partial one) or q5-progress.json (every 2 s) from a copy of the results */
static int q5_write(const q5_state *S, const char *name, const q5_snap *x) {
    const q5_frame *fr = x->fr;
    size_t n = (size_t)x->measured, ni = n > 1 ? n - 1 : 0;
    uint64_t *pi = calloc(ni + 1, sizeof *pi), *si = calloc(ni + 1, sizeof *si), *acq = calloc(n + 1, sizeof *acq), *sub = calloc(n + 1, sizeof *sub),
             *pre = calloc(n + 1, sizeof *pre), *end = calloc(n + 1, sizeof *end), *yl = calloc(n + 1, sizeof *yl);
    int rc = -1;
    if (!pi || !si || !acq || !sub || !pre || !end || !yl) goto out;
    uint64_t over34 = 0, over50 = 0;
    for (size_t i = 0; i < n; i++) {
        acq[i] = fr[i].acquired - fr[i].start; sub[i] = fr[i].submitted - fr[i].acquired; pre[i] = fr[i].present_end - fr[i].submitted;
        end[i] = fr[i].end - fr[i].present_end; yl[i] = (uint64_t)fr[i].yields;
        if (i) { pi[i - 1] = fr[i].submitted - fr[i - 1].submitted; si[i - 1] = fr[i].start - fr[i - 1].start;
                 over34 += pi[i - 1] > 34000000; over50 += pi[i - 1] > 50000000; }
    }
    double span = n > 1 ? (fr[n - 1].submitted - fr[0].submitted) / 1e9 : 0;
    double shown = n && x->shown0 >= 0 ? fr[n - 1].shown - x->shown0 : -1;
    sw5p_js j; if (sw5p_js_open(&j, S->dir, name)) goto out;
    sw5p_obj(&j);
    sw5p_khead(&j, name, 2);
    sw5p_kstr(&j, "measures", "hle_nvn.c's present path and the presenter, without the runtime's virtual cores (SleepThread / YieldThread core_put, core_take) and ohos_sched.c");
    sw5p_kobj(&j, "config");
    sw5p_ki64(&j, "fps", S->fps); sw5p_ki64(&j, "textures", S->ntex); sw5p_ki64(&j, "w", S->w); sw5p_ki64(&j, "h", S->h); sw5p_ki64(&j, "present_interval", 1);
    sw5p_kbool(&j, "gpu_work", S->gpu); sw5p_kbool(&j, "frame_end_wait", S->frame_end); sw5p_ki64(&j, "warm_frames", S->warm); sw5p_ki64(&j, "frames", S->frames);
    sw5p_ki64(&j, "wait_s", S->wait_s); sw5p_ki64(&j, "stuck_s", S->stuck_s); sw5p_ki64(&j, "deadline_s", S->deadline_s);
    { const char *e = getenv("DM_PRESENT_HZ"); sw5p_kstr(&j, "DM_PRESENT_HZ", e); }
    { const char *e = getenv("TOTK_OHOS_FPS_CAP"); sw5p_kstr(&j, "TOTK_OHOS_FPS_CAP", e); }
    { const char *e = getenv("TOTK_ASYNC_REPLAY"); sw5p_kstr(&j, "TOTK_ASYNC_REPLAY", e); }
    sw5p_end_obj(&j);
    sw5p_kstr(&j, "error", x->err[0] ? x->err : NULL);
    sw5p_kstr(&j, "step", q5_step_name[x->step]); sw5p_kf64(&j, "step_ms", x->step_ns / 1e6);   /* where the producer is (was) */
    sw5p_kf64(&j, "elapsed_s", (sw5p_now_ns() - S->t_begin) / 1e9);
    sw5p_kstr(&j, "window", x->window > 0 ? "shown" : x->window < 0 ? "none" : totk_ohos_boot_status ? "never" : "headless build");
    sw5p_kf64(&j, "window_after_s", x->window > 0 ? (x->window_at - S->t_begin) / 1e9 : -1);
    sw5p_ki64(&j, "frames_total", x->total); sw5p_ki64(&j, "frames_measured", x->measured);
    sw5p_kf64(&j, "seconds", span);
    sw5p_kf64(&j, "producer_fps", span > 0 ? (double)ni / span : 0);
    sw5p_kf64(&j, "shown_frames", shown); sw5p_kf64(&j, "shown_fps", span > 0 && shown >= 0 ? shown / span : -1);
    sw5p_ku64(&j, "present_intervals_over_34ms", over34); sw5p_ku64(&j, "present_intervals_over_50ms", over50);
    sw5p_ku64(&j, "kids_sleeps", x->slept); sw5p_ku64(&j, "acquire_sync_timeouts", x->sync_timeouts); sw5p_ku64(&j, "frame_end_timeouts", x->end_timeouts);
    q5_write_bins(&j, "present_interval_bins", pi, ni);
    sw5p_karr(&j, "present_ms");   /* every measured present call, ms from the first */
    for (size_t i = 0; i < n; i++) sw5p_f64(&j, (fr[i].submitted - fr[0].submitted) / 1e6);
    sw5p_end_arr(&j);
    sw5p_kstats(&j, "start_interval_ms", si, ni, 1e6);
    sw5p_kstats(&j, "acquire_us", acq, n, 1e3);
    sw5p_kstats(&j, "submit_us", sub, n, 1e3);
    sw5p_kstats(&j, "present_call_us", pre, n, 1e3);
    sw5p_kstats(&j, "frame_end_us", end, n, 1e3);
    sw5p_kstats(&j, "frame_end_yields", yl, n, 1);
    sw5p_kstats(&j, "present_interval_ms", pi, ni, 1e6);   /* last: it sorts pi */
    sw5p_end_obj(&j);
    rc = sw5p_js_close(&j);
    if (!strcmp(name, "q5"))
        sw5p_log("q5: %zu frames in %.1f s: producer %.2f fps, shown %.2f fps; present interval p50 %.2f ms, %llu over 34 ms%s%s", n, span,
                 span > 0 ? (double)ni / span : 0, span > 0 && shown >= 0 ? shown / span : -1, ni ? sw5p_pct(pi, ni, 50) / 1e6 : 0,
                 (unsigned long long)over34, x->err[0] ? "; " : "", x->err);
out:
    free(pi); free(si); free(acq); free(sub); free(pre); free(end); free(yl);
    return rc;
}
/* Q5's watchdog: q5-progress.json every 2 s; when a call of the producer does not come back in SW5_PROBE_Q5_STUCK_S, or
   the whole run passes SW5_PROBE_Q5_DEADLINE_S, it writes q5.json from what was measured, with "error" naming the step,
   and ends the run in status.txt (sw5p_end_early), so the script does not wait out its own time and finds a result */
static void *q5_watchdog(void *arg) {
    q5_state *S = arg;
    pthread_setname_np(pthread_self(), "sw5p-q5-dog");
    uint64_t next_progress = sw5p_now_ns() + 2000000000ull;
    while (!atomic_load(&S->finished)) {
        sw5p_sleep_ns(100000000ull);
        uint64_t now = sw5p_now_ns(), t = atomic_load(&S->step_t0);
        int step = atomic_load(&S->step);
        int stuck = step != Q5S_WAIT && t && now > t && now - t > S->stuck_ns, late = now > S->deadline_ns;
        if ((stuck || late) && !atomic_load(&S->finished) && !atomic_exchange(&S->reported, 1)) {
            q5_snap x; q5_snap_take(S, &x);
            char why[200];
            if (stuck) snprintf(why, sizeof why, "timeout in %s: no return for %.1f s", q5_step_name[x.step], x.step_ns / 1e9);
            else snprintf(why, sizeof why, "deadline: %ld s passed, in %s", S->deadline_s, q5_step_name[x.step]);
            if (!x.err[0]) snprintf(x.err, sizeof x.err, "%s", why);
            int rc = q5_write(S, "q5", &x);
            sw5p_note(S->dir, "q5 %s: q5.json written by the watchdog (%d frames measured, rc %d)", why, x.measured, rc);
            sw5p_end_early("q5", -3, (now - S->t_begin) / 1e9, why);
            free(x.fr);
            return NULL;
        }
        if (now >= next_progress) {
            q5_snap x; q5_snap_take(S, &x); q5_write(S, "q5-progress", &x); free(x.fr);
            next_progress = now + 2000000000ull;
        }
    }
    return NULL;
}
int sw5p_q5(const char *dir) {
    q5_state *S = calloc(1, sizeof *S);
    if (!S) return -1;
    S->dir = dir;
    S->ntex = (int)sw5p_env_long("SW5_PROBE_Q5_TEX", 2, 2, 4); S->fps = (int)sw5p_env_long("SW5_PROBE_Q5_FPS", 30, 1, 120);
    S->w = (int)sw5p_env_long("SW5_PROBE_Q5_W", 1920, 64, 4096); S->h = (int)sw5p_env_long("SW5_PROBE_Q5_H", 1080, 64, 4096);
    S->frames = (int)sw5p_env_long("SW5_PROBE_Q5_FRAMES", 900, 10, 100000); S->warm = (int)sw5p_env_long("SW5_PROBE_Q5_WARM", 60, 0, 10000);
    S->gpu = (int)sw5p_env_long("SW5_PROBE_Q5_GPU", 1, 0, 1); S->frame_end = (int)sw5p_env_long("SW5_PROBE_Q5_FRAMEEND", 1, 0, 1);
    S->wait_s = sw5p_env_long("SW5_PROBE_Q5_WAIT_S", 15, 0, 600);
    S->stuck_s = sw5p_env_long("SW5_PROBE_Q5_STUCK_S", 10, 1, 600);
    S->deadline_s = sw5p_env_long("SW5_PROBE_Q5_DEADLINE_S", S->wait_s + 2L * (S->warm + S->frames) / S->fps + 30, 5, 36000);
    S->stuck_ns = (uint64_t)S->stuck_s * 1000000000ull; S->shown0 = -1;
    pthread_mutex_init(&S->mu, NULL);
    q5_nvn F; q5_resolve(&F);
    q5_objs *o = calloc(1, sizeof *o);
    S->fr = calloc((size_t)S->frames, sizeof *S->fr);
    if (!o || !S->fr) { free(o); free(S->fr); free(S); return -1; }
    int ntex = S->ntex, w = S->w, h = S->h;
    char *err = S->err; size_t errsz = sizeof S->err;
    q5_step(S, Q5S_SETUP);
    /* device, queue */
    F.nvnDeviceBuilderSetDefaults(&o->db); F.nvnDeviceBuilderSetFlags(&o->db, 0);
    if (!F.nvnDeviceInitialize(&o->dev, &o->db)) snprintf(err, errsz, "nvnDeviceInitialize");
    F.nvnQueueBuilderSetDefaults(&o->qb); F.nvnQueueBuilderSetDevice(&o->qb, &o->dev);
    if (!err[0] && !F.nvnQueueInitialize(&o->q, &o->qb)) snprintf(err, errsz, "nvnQueueInitialize");
    /* window textures in a GPU-only compressible pool (as render targets are kept) */
    F.nvnTextureBuilderSetDefaults(&o->tb); F.nvnTextureBuilderSetDevice(&o->tb, &o->dev);
    F.nvnTextureBuilderSetFlags(&o->tb, NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    F.nvnTextureBuilderSetTarget(&o->tb, NVN_TEXTURE_TARGET_2D); F.nvnTextureBuilderSetFormat(&o->tb, NVN_FORMAT_RGBA8);
    F.nvnTextureBuilderSetSize2D(&o->tb, w, h);
    size_t tsize = F.nvnTextureBuilderGetStorageSize(&o->tb), talign = F.nvnTextureBuilderGetStorageAlignment(&o->tb);
    if (!talign) talign = 4096;
    size_t stride = (tsize + talign - 1) / talign * talign, tpool_size = ((size_t)ntex * stride + 0xffff) & ~(size_t)0xffff;
    uint8_t *tmem = mmap(NULL, tpool_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *cmem = mmap(NULL, (size_t)Q5_RING * Q5_CMD, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (!err[0] && (tmem == MAP_FAILED || cmem == MAP_FAILED || !tsize)) snprintf(err, errsz, "pool memory (texture storage %zu)", tsize);
    if (!err[0]) {
        F.nvnMemoryPoolBuilderSetDefaults(&o->pb); F.nvnMemoryPoolBuilderSetDevice(&o->pb, &o->dev);
        F.nvnMemoryPoolBuilderSetFlags(&o->pb, NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED | NVN_MEMORY_POOL_FLAGS_COMPRESSIBLE);
        F.nvnMemoryPoolBuilderSetStorage(&o->pb, tmem, tpool_size);
        if (!F.nvnMemoryPoolInitialize(&o->tpool, &o->pb)) snprintf(err, errsz, "nvnMemoryPoolInitialize (textures)");
    }
    for (int k = 0; !err[0] && k < ntex; k++) {
        F.nvnTextureBuilderSetStorage(&o->tb, &o->tpool, (ptrdiff_t)((size_t)k * stride));
        if (!F.nvnTextureInitialize(&o->tex[k], &o->tb)) snprintf(err, errsz, "nvnTextureInitialize %d", k);
        o->texp[k] = &o->tex[k];
    }
    if (!err[0]) {   /* command memory: CPU-written, GPU-read */
        F.nvnMemoryPoolBuilderSetDefaults(&o->pb); F.nvnMemoryPoolBuilderSetDevice(&o->pb, &o->dev);
        F.nvnMemoryPoolBuilderSetFlags(&o->pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
        F.nvnMemoryPoolBuilderSetStorage(&o->pb, cmem, (size_t)Q5_RING * Q5_CMD);
        if (!F.nvnMemoryPoolInitialize(&o->cpool, &o->pb)) snprintf(err, errsz, "nvnMemoryPoolInitialize (commands)");
    }
    if (!err[0]) {
        F.nvnWindowBuilderSetDefaults(&o->wb); F.nvnWindowBuilderSetDevice(&o->wb, &o->dev);
        F.nvnWindowBuilderSetTextures(&o->wb, ntex, o->texp); F.nvnWindowBuilderSetPresentInterval(&o->wb, 1);
        if (!F.nvnWindowInitialize(&o->win, &o->wb)) snprintf(err, errsz, "nvnWindowInitialize");
    }
    if (!err[0]) {
        F.nvnSyncInitialize(&o->acq, &o->dev);
        for (int k = 0; k < Q5_RING; k++) F.nvnSyncInitialize(&o->fend[k], &o->dev);
        if (!F.nvnCommandBufferInitialize(&o->cb, &o->dev)) snprintf(err, errsz, "nvnCommandBufferInitialize");
    }
    if (err[0]) sw5p_log("【红】q5: %s failed; no frames", err);
    else sw5p_log("q5: %d window textures %dx%d (storage %zu, alignment %zu), interval 1, %d fps producer, GPU work %s, frame-end wait %s; watchdog %ld s a call, %ld s in all",
                  ntex, w, h, tsize, talign, S->fps, S->gpu ? "on" : "off", S->frame_end ? "on" : "off", S->stuck_s, S->deadline_s);
    uint64_t period = 1000000000ull / (uint64_t)S->fps, prev = 0, slept = 0, sync_timeouts = 0, end_timeouts = 0;
    S->t_begin = sw5p_now_ns(); S->deadline_ns = S->t_begin + (uint64_t)S->deadline_s * 1000000000ull;
    int warm_left = S->warm, total = 0, measured = 0;
    pthread_t dog; memset(&dog, 0, sizeof dog);
    int dog_up = !err[0] && !pthread_create(&dog, NULL, q5_watchdog, S);
    while (!err[0] && measured < S->frames && !atomic_load(&S->reported)) {
        q5_step(S, Q5S_WAIT);
        if (prev) q5_kids_wait(prev + period, &slept);
        q5_frame x = {0};
        x.start = sw5p_now_ns(); prev = x.start;
        int idx = 0;
        q5_step(S, Q5S_ACQUIRE);
        F.nvnWindowAcquireTexture(&o->win, &o->acq, &idx);
        q5_step(S, Q5S_SYNC);
        if (F.nvnSyncWait(&o->acq, 1000000000ull) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED) sync_timeouts++;
        x.acquired = sw5p_now_ns(); x.idx = idx;
        if (idx < 0 || idx >= ntex) { pthread_mutex_lock(&S->mu); snprintf(err, errsz, "nvnWindowAcquireTexture gave texture %d", idx); pthread_mutex_unlock(&S->mu); break; }
        if (S->gpu) {
            int r = total % Q5_RING;
            q5_step(S, Q5S_RECORD);
            F.nvnCommandBufferAddCommandMemory(&o->cb, &o->cpool, (ptrdiff_t)r * Q5_CMD, Q5_CMD);
            F.nvnCommandBufferAddControlMemory(&o->cb, o->ctl[r], Q5_CTL);
            F.nvnCommandBufferBeginRecording(&o->cb);
            const NVNtexture *rt = o->texp[idx];
            F.nvnCommandBufferSetRenderTargets(&o->cb, 1, &rt, NULL, NULL, NULL);
            float c[4] = {0.10f + 0.40f * (float)(total % 30) / 30.0f, 0.20f, 0.35f, 1.0f};   /* never white: TOTK_OHOS_BLOB_DROP */
            F.nvnCommandBufferClearColor(&o->cb, 0, c, NVN_CLEAR_COLOR_MASK_RGBA);
            NVNcommandHandle hd = F.nvnCommandBufferEndRecording(&o->cb);
            q5_step(S, Q5S_SUBMIT);
            F.nvnQueueSubmitCommands(&o->q, 1, &hd);
            F.nvnQueueFlush(&o->q);
        }
        x.submitted = sw5p_now_ns();
        q5_step(S, Q5S_PRESENT);
        F.nvnQueuePresentTexture(&o->q, &o->win, idx);
        x.present_end = sw5p_now_ns();
        if (S->frame_end) {
            q5_step(S, Q5S_FENCE);
            F.nvnQueueFenceSync(&o->q, &o->fend[total % Q5_RING], NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
            if (total) {   /* the frame before: polled, as SW5's device present does (nvnSyncWait(sync, 0) and YieldThread) */
                q5_step(S, Q5S_FRAME_END);
                uint64_t until = sw5p_now_ns() + 1000000000ull;
                while (F.nvnSyncWait(&o->fend[(total - 1) % Q5_RING], 0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED) {
                    if (sw5p_now_ns() > until) { end_timeouts++; break; }
                    sched_yield(); x.yields++;
                }
            }
        }
        x.end = sw5p_now_ns();
        q5_step(S, Q5S_STATUS);
        x.shown = q5_shown_frames();
        total++;
        int first_shown = 0, gave_up = 0;
        pthread_mutex_lock(&S->mu);
        S->total = total; S->slept = slept; S->sync_timeouts = sync_timeouts; S->end_timeouts = end_timeouts;
        if (!S->window) {
            if (x.shown > 0) { S->window = 1; S->window_at = x.end; first_shown = 1; }
            else if (x.end - S->t_begin > (uint64_t)S->wait_s * 1000000000ull) { S->window = -1; gave_up = 1; }
        } else if (warm_left > 0) warm_left--;
        else { if (!S->measured) S->shown0 = x.shown; S->fr[S->measured++] = x; }
        measured = S->measured;
        pthread_mutex_unlock(&S->mu);
        if (first_shown) sw5p_log("q5: the presenter showed its first frame after %d frames (%.1f s)", total, (x.end - S->t_begin) / 1e9);
        if (gave_up) sw5p_log("q5: nothing shown after %ld s: measuring without a window", S->wait_s);
    }
    atomic_store(&S->finished, 1);
    if (dog_up) pthread_join(dog, NULL);
    int rc = -3;   /* the watchdog wrote q5.json (the run passed its deadline) */
    if (!atomic_exchange(&S->reported, 1)) {
        if (err[0]) sw5p_log("【红】q5: %s", err);
        q5_snap x; q5_snap_take(S, &x);
        rc = q5_write(S, "q5", &x) || x.err[0];
        free(x.fr);
    }
    free(S->fr); pthread_mutex_destroy(&S->mu); free(S);
    /* the NVN objects stay: the presenter may still hold the textures; the app is stopped from outside */
    return rc;
}
#endif
