/* Host driver for Samurai Warriors 5's probes (ohos/sw5_probe.inc, sw5_probe_q1.inc, sw5_probe_q5.inc; run_sw5_probe.py builds
   and runs it in the mng-vk-host:lavapipe container). It calls sw5_probe_start(<work dir>) as ohos/totk_napi.c does,
   prints "START <its answer>", and when the probes run waits until their status.txt says "end run=" in a line added
   after this start (or the time given runs out) and prints "DONE" or "TIMEOUT".
   Q5 needs hle_nvn.c, which does not build here: nvn_slot_fn below answers every entry point Q5 asks for with a stand-in
   of the same type (nvn_protos.h), and an unknown name stops the test as hle_nvn.c's die would. The stand-in window
   keeps a texture until FAKE_Q5_HOLD_MS (16.7, interval 1 at 60 Hz) after its last present, as hle_nvn.c's acquire does
   with o->avail; FAKE_Q5_ACQ_MS adds a delay to every acquire (a host that holds the producer up: the reverse control of
   q5), FAKE_Q5_SHOW_AFTER_MS (200) is when the stand-in presenter starts to "show" frames (frontend_ohos.c's counter,
   totk_ohos_boot_status). FAKE_Q5_NOSHOW=1: it never shows any. FAKE_Q5_HANG_AT=<n>: the n-th present never comes back
   (Q5's watchdog). runtime_boot_status (the game page's status) prints "[boot-status] <stage>: <detail>" to stderr.
   FAKE_KILL_ON=<file>: the process kills itself (SIGKILL, as the system's memory killer) as soon as probe/<file> exists,
   to show what Q3 leaves when it is killed in (a) or (c). */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "nvn_protos.h"

int sw5_probe_start(const char *work_dir);

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void sleep_until(uint64_t t) {
    for (;;) { uint64_t n = now_ns(); if (n >= t) return; uint64_t d = t - n; struct timespec s = {(time_t)(d / 1000000000ull), (long)(d % 1000000000ull)}; nanosleep(&s, NULL); }
}
static double env_ms(const char *n, double def) { const char *e = getenv(n); return e && *e ? atof(e) : def; }

/* ---- the stand-in NVN ---- */
static struct {
    int ntex, next, interval; uint64_t avail[4], first_present, presents, shown_base; atomic_uint_fast64_t shown;
    uint64_t hold_ns, acq_ns, show_after_ns; int noshow, hang_at; int inited;
    unsigned calls_submit, calls_clear, calls_fence, calls_present;
} FK;
static void fk_init(void) {
    if (FK.inited) return;
    FK.inited = 1;
    FK.hold_ns = (uint64_t)(env_ms("FAKE_Q5_HOLD_MS", 1000.0 / 60) * 1e6);
    FK.acq_ns = (uint64_t)(env_ms("FAKE_Q5_ACQ_MS", 0) * 1e6);
    FK.show_after_ns = (uint64_t)(env_ms("FAKE_Q5_SHOW_AFTER_MS", 200) * 1e6);
    FK.noshow = getenv("FAKE_Q5_NOSHOW") && atoi(getenv("FAKE_Q5_NOSHOW"));
    FK.hang_at = getenv("FAKE_Q5_HANG_AT") ? atoi(getenv("FAKE_Q5_HANG_AT")) : 0;
}
static void f_devdefaults(NVNdeviceBuilder *b) { memset(b, 0, sizeof *b); }
static void f_devflags(NVNdeviceBuilder *b, int f) { (void)b; (void)f; }
static NVNboolean f_devinit(NVNdevice *d, const NVNdeviceBuilder *b) { (void)d; (void)b; fk_init(); return 1; }
static void f_qbdefaults(NVNqueueBuilder *b) { memset(b, 0, sizeof *b); }
static void f_qbdevice(NVNqueueBuilder *b, NVNdevice *d) { (void)b; (void)d; }
static NVNboolean f_qinit(NVNqueue *q, const NVNqueueBuilder *b) { (void)q; (void)b; return 1; }
static void f_pbdefaults(NVNmemoryPoolBuilder *b) { memset(b, 0, sizeof *b); }
static void f_pbdevice(NVNmemoryPoolBuilder *b, NVNdevice *d) { (void)b; (void)d; }
static void f_pbflags(NVNmemoryPoolBuilder *b, int f) { (void)b; (void)f; }
static struct { void *mem; size_t size; } PB;
static void f_pbstorage(NVNmemoryPoolBuilder *b, void *m, size_t n) { (void)b; PB.mem = m; PB.size = n; }
static NVNboolean f_poolinit(NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) {
    (void)p; (void)b;
    if (!PB.mem || ((uintptr_t)PB.mem & 4095) || (PB.size & 4095)) { fprintf(stderr, "FAIL [q5-fake] pool storage not 4 KiB aligned\n"); return 0; }
    return 1;
}
static struct { int w, h, fmt, flags, target; } TB;
static void f_tbdefaults(NVNtextureBuilder *b) { (void)b; memset(&TB, 0, sizeof TB); }
static void f_tbdevice(NVNtextureBuilder *b, NVNdevice *d) { (void)b; (void)d; }
static void f_tbflags(NVNtextureBuilder *b, int f) { (void)b; TB.flags = f; }
static void f_tbtarget(NVNtextureBuilder *b, NVNtextureTarget t) { (void)b; TB.target = (int)t; }
static void f_tbformat(NVNtextureBuilder *b, NVNformat f) { (void)b; TB.fmt = (int)f; }
static void f_tbsize(NVNtextureBuilder *b, int w, int h) { (void)b; TB.w = w; TB.h = h; }
static size_t f_tbsizeq(const NVNtextureBuilder *b) { (void)b; return (size_t)TB.w * TB.h * 4; }
static size_t f_tbalign(const NVNtextureBuilder *b) { (void)b; return 0x20000; }
static ptrdiff_t TB_off;
static void f_tbstorage(NVNtextureBuilder *b, NVNmemoryPool *p, ptrdiff_t off) { (void)b; (void)p; TB_off = off; }
static NVNboolean f_texinit(NVNtexture *t, const NVNtextureBuilder *b) {
    (void)t; (void)b;
    if (TB_off % 0x20000) { fprintf(stderr, "FAIL [q5-fake] texture storage offset %#lx not aligned\n", (long)TB_off); return 0; }
    if (TB.fmt != NVN_FORMAT_RGBA8 || TB.target != NVN_TEXTURE_TARGET_2D || !(TB.flags & NVN_TEXTURE_FLAGS_DISPLAY)) { fprintf(stderr, "FAIL [q5-fake] window texture description\n"); return 0; }
    return 1;
}
static void f_wbdefaults(NVNwindowBuilder *b) { (void)b; FK.interval = 1; }
static void f_wbdevice(NVNwindowBuilder *b, NVNdevice *d) { (void)b; (void)d; }
static void f_wbtextures(NVNwindowBuilder *b, int n, NVNtexture *const *t) { (void)b; (void)t; FK.ntex = n; }
static void f_wbinterval(NVNwindowBuilder *b, int v) { (void)b; FK.interval = v; }
static NVNboolean f_wininit(NVNwindow *w, const NVNwindowBuilder *b) { (void)w; (void)b; return FK.ntex >= 2 && FK.ntex <= 4; }
static NVNboolean f_syncinit(NVNsync *s, NVNdevice *d) { (void)d; memset(s, 0, sizeof *s); return 1; }
static NVNboolean f_cbinit(NVNcommandBuffer *c, NVNdevice *d) { (void)c; (void)d; return 1; }
static void f_cbcmdmem(NVNcommandBuffer *c, const NVNmemoryPool *p, ptrdiff_t off, size_t n) { (void)c; (void)p; (void)off; (void)n; }
static void f_cbctlmem(NVNcommandBuffer *c, void *m, size_t n) { (void)c; (void)m; (void)n; }
static int recording;
static void f_cbbegin(NVNcommandBuffer *c) { (void)c; recording = 1; }
static void f_cbrt(NVNcommandBuffer *c, int n, const NVNtexture *const *ct, const NVNtextureView *const *cv, const NVNtexture *dt, const NVNtextureView *dv) {
    (void)c; (void)cv; (void)dt; (void)dv;
    if (!recording || n != 1 || !ct || !ct[0]) fprintf(stderr, "FAIL [q5-fake] render targets outside a recording\n");
}
static void f_cbclear(NVNcommandBuffer *c, int i, const float *rgba, int mask) {
    (void)c; (void)i; FK.calls_clear++;
    if (mask != NVN_CLEAR_COLOR_MASK_RGBA || (rgba[0] >= 0.99f && rgba[1] >= 0.99f && rgba[2] >= 0.99f)) fprintf(stderr, "FAIL [q5-fake] clear colour\n");
}
static NVNcommandHandle f_cbend(NVNcommandBuffer *c) { (void)c; recording = 0; return 0x1234; }
static void f_submit(NVNqueue *q, int n, const NVNcommandHandle *h) { (void)q; FK.calls_submit++; if (n != 1 || !h || *h != 0x1234) fprintf(stderr, "FAIL [q5-fake] submit\n"); }
static void f_flush(NVNqueue *q) { (void)q; }
static NVNwindowAcquireTextureResult f_acquire(NVNwindow *w, NVNsync *s, int *idx) {
    (void)w; (void)s;
    *idx = FK.next++ % FK.ntex;
    if (FK.avail[*idx]) sleep_until(FK.avail[*idx]);   /* hle_nvn.c: until the texture's last present + its period */
    if (FK.acq_ns) sleep_until(now_ns() + FK.acq_ns);
    return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS;
}
static NVNsyncWaitResult f_syncwait(const NVNsync *s, uint64_t timeout) { (void)s; (void)timeout; return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }
static void f_present(NVNqueue *q, NVNwindow *w, int idx) {
    (void)q; (void)w;
    uint64_t t = now_ns(); FK.calls_present++;
    if (FK.hang_at && (int)FK.calls_present == FK.hang_at) for (;;) sleep(1);   /* a present that never comes back */
    if (!FK.first_present) FK.first_present = t;
    FK.avail[idx] = t + FK.hold_ns * (uint64_t)(FK.interval > 0 ? FK.interval : 1);
    if (!FK.noshow && t - FK.first_present >= FK.show_after_ns) atomic_fetch_add(&FK.shown, 1);
}
static void f_fence(NVNqueue *q, NVNsync *s, NVNsyncCondition c, int f) { (void)q; (void)s; (void)c; (void)f; FK.calls_fence++; }

void *nvn_slot_fn(const char *name) {
    static const struct { const char *n; void *f; } t[] = {
        {"nvnDeviceBuilderSetDefaults", (void *)f_devdefaults}, {"nvnDeviceBuilderSetFlags", (void *)f_devflags}, {"nvnDeviceInitialize", (void *)f_devinit},
        {"nvnQueueBuilderSetDefaults", (void *)f_qbdefaults}, {"nvnQueueBuilderSetDevice", (void *)f_qbdevice}, {"nvnQueueInitialize", (void *)f_qinit},
        {"nvnMemoryPoolBuilderSetDefaults", (void *)f_pbdefaults}, {"nvnMemoryPoolBuilderSetDevice", (void *)f_pbdevice},
        {"nvnMemoryPoolBuilderSetFlags", (void *)f_pbflags}, {"nvnMemoryPoolBuilderSetStorage", (void *)f_pbstorage}, {"nvnMemoryPoolInitialize", (void *)f_poolinit},
        {"nvnTextureBuilderSetDefaults", (void *)f_tbdefaults}, {"nvnTextureBuilderSetDevice", (void *)f_tbdevice}, {"nvnTextureBuilderSetFlags", (void *)f_tbflags},
        {"nvnTextureBuilderSetTarget", (void *)f_tbtarget}, {"nvnTextureBuilderSetFormat", (void *)f_tbformat}, {"nvnTextureBuilderSetSize2D", (void *)f_tbsize},
        {"nvnTextureBuilderGetStorageSize", (void *)f_tbsizeq}, {"nvnTextureBuilderGetStorageAlignment", (void *)f_tbalign},
        {"nvnTextureBuilderSetStorage", (void *)f_tbstorage}, {"nvnTextureInitialize", (void *)f_texinit},
        {"nvnWindowBuilderSetDefaults", (void *)f_wbdefaults}, {"nvnWindowBuilderSetDevice", (void *)f_wbdevice}, {"nvnWindowBuilderSetTextures", (void *)f_wbtextures},
        {"nvnWindowBuilderSetPresentInterval", (void *)f_wbinterval}, {"nvnWindowInitialize", (void *)f_wininit},
        {"nvnSyncInitialize", (void *)f_syncinit}, {"nvnCommandBufferInitialize", (void *)f_cbinit}, {"nvnCommandBufferAddCommandMemory", (void *)f_cbcmdmem},
        {"nvnCommandBufferAddControlMemory", (void *)f_cbctlmem}, {"nvnCommandBufferBeginRecording", (void *)f_cbbegin},
        {"nvnCommandBufferSetRenderTargets", (void *)f_cbrt}, {"nvnCommandBufferClearColor", (void *)f_cbclear}, {"nvnCommandBufferEndRecording", (void *)f_cbend},
        {"nvnQueueSubmitCommands", (void *)f_submit}, {"nvnQueueFlush", (void *)f_flush}, {"nvnWindowAcquireTexture", (void *)f_acquire},
        {"nvnSyncWait", (void *)f_syncwait}, {"nvnQueuePresentTexture", (void *)f_present}, {"nvnQueueFenceSync", (void *)f_fence}};
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, name)) return t[i].f;
    fprintf(stderr, "FAIL [q5-fake] nvn_slot_fn: unknown %s\n", name);
    abort();   /* hle_nvn.c: die("nvn_slot_fn: unknown %s") */
}
void totk_ohos_boot_status(char *stage, size_t stage_cap, char *detail, size_t detail_cap, double *done, double *total, int *items, double *frames, double *elapsed) {
    if (stage_cap) stage[0] = 0;
    if (detail_cap) detail[0] = 0;
    *done = *total = *elapsed = 0; *items = 0; *frames = (double)atomic_load(&FK.shown);
}

void runtime_boot_status(const char *stage, const char *detail) { fprintf(stderr, "[boot-status] %s: %s\n", stage, detail ? detail : ""); }

static char kill_path[4200];
static void *kill_watch(void *arg) {   /* FAKE_KILL_ON: as the memory killer, once the file is there */
    (void)arg;
    for (;;) { if (!access(kill_path, F_OK)) { fprintf(stderr, "[fake] %s exists: SIGKILL\n", kill_path); kill(getpid(), SIGKILL); } usleep(1000); }
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <work dir> [timeout s]\n", argv[0]); return 2; }
    char path[4200]; snprintf(path, sizeof path, "%s/probe/status.txt", argv[1]);
    long seen = 0;   /* status.txt of an earlier start in the same folder (Q1's phase a) does not count */
    { FILE *f = fopen(path, "r"); if (f) { fseek(f, 0, SEEK_END); seen = ftell(f); fclose(f); } }
    const char *ko = getenv("FAKE_KILL_ON");
    if (ko && *ko) { pthread_t kt; snprintf(kill_path, sizeof kill_path, "%s/probe/%s", argv[1], ko); pthread_create(&kt, NULL, kill_watch, NULL); pthread_detach(kt); }
    int r = sw5_probe_start(argv[1]);
    printf("START %d\n", r); fflush(stdout);
    if (!r) return 0;
    double limit = argc > 2 ? atof(argv[2]) : 600;
    uint64_t t0 = now_ns();
    for (;;) {
        FILE *f = fopen(path, "r"); int done = 0;
        if (f) { char line[512]; fseek(f, seen, SEEK_SET); while (fgets(line, sizeof line, f)) if (strstr(line, " end run=")) done = 1; fclose(f); }
        if (done) break;
        if ((now_ns() - t0) / 1e9 > limit) { printf("TIMEOUT\n"); return 3; }
        struct timespec s = {0, 50000000}; nanosleep(&s, NULL);
    }
    printf("DONE submits %u clears %u fences %u presents %u\n", FK.calls_submit, FK.calls_clear, FK.calls_fence, FK.calls_present);
    return 0;
}
