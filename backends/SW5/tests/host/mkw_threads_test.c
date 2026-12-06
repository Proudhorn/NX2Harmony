/* Host test: threads.c's two Mario Kart World changes (TOTK_GAME_MKW) through the real SVC dispatcher (svc_thread).
     1. runtime_thread_limit_used, which services.c's GetInfo 24 (FreeThreadCount) subtracts from the 96-thread limit
        (mkw_mem_accounting_test.c tests that side with a stub). It counts as Horizon does: a thread holds its slot from
        CreateThread until it is destroyed, after it exited and its handle was closed, in either order (KThread::Exit
        gives back only the hint, KThread::PostDestroy the value: yuzu/Citron k_thread.cpp:1184, :323-328). The one
        difference, a thread whose handle is closed before it was started, is pinned last.
     2. svc 0x36, SynchronizePreemptionState: handled, nothing done, no register written (no result, as on Horizon).

   threads.c is built as the CPU-only thread probes of the Android port build it (games/totk/tests/guest_waits: run.sh,
   host_support.c): DM_THREADS_HOST_TEST, a guest entry that is a C function called on the host thread, and ExitThread
   leaving through the host path. GAME_NS2 also includes host_tp.h for TLR+0x110 (tlr_set_id), whose runtime_host_slots
   reads TPIDR_EL0 and would clash with the host test's: it is included first under another name, never called, and
   runtime_slot_get gives each thread a zeroed region of its own.

   Build and run on Linux from the project root (the overlay first, then the Android port's runtime and headers, as
   build_ohos.py stages them); the tools image (nativegames-tools:1, gcc 14) builds it as is:
     cc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-format -Wno-misleading-indentation \
        -D_GNU_SOURCE -pthread -ffunction-sections -fdata-sections -I native-harmonyos/overlay/runtime \
        -I "$TOTK_UPSTREAM/games/totk/runtime" -I "$TOTK_UPSTREAM/games/totk/third_party/d2r_gfx/gfx/nvn/include" \
        tests/host/mkw_threads_test.c -Wl,--gc-sections -o mkw_threads_test && TOTK_ASYNC_PREEMPT=0 ./mkw_threads_test
   Exit status 0: every check passed. */
#if defined(TOTK_GAME_OOT) || defined(TOTK_GAME_ZA)
#error "this test is for the Mario Kart World build of threads.c"
#endif
#define TOTK_GAME_MKW 1
#define GAME_NS2 1
#define DM_THREADS_HOST_TEST 1
#define runtime_host_slots runtime_host_slots_tpidr   /* host_tp.h's (TPIDR_EL0): never called here */
#include "../../native-harmonyos/overlay/runtime/host_tp.h"
#undef runtime_host_slots
#include "../../native-harmonyos/overlay/runtime/threads.c"
#include <stdatomic.h>

/* ---- stubs for what threads.c calls outside this file (games/totk/tests/guest_waits/host_support.c and probes) ---- */
_Noreturn void runtime_fail(const char *message) { fprintf(stderr, "mkw_threads_test: runtime_fail: %s\n", message); exit(2); }
void *runtime_symbol(const char *name) { (void)name; runtime_fail("unexpected guest symbol"); }
void runtime_thread_init(void) {}   /* guest_thread_init (thread_compat.h) */
uint64_t runtime_now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
uint64_t runtime_hle_tsd_off;
int runtime_game_code_pc(uint64_t pc) { (void)pc; return 0; }
int runtime_guest_code_pc(uint64_t pc) { (void)pc; return 0; }
int host_safe_read(uint64_t address, void *out, size_t size) { (void)address; (void)out; (void)size; return 0; }
/* The loader creates its pthread keys before the scheduler, and g_keythr reads 0 as not yet created. */
__attribute__((constructor)) static void reserve_loader_key(void) { pthread_key_t key; if (pthread_key_create(&key, NULL)) abort(); }
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp, uint64_t *context) {
    (void)sp; (void)context;
    ((void (*)(uint64_t))(uintptr_t)entry)(arg);
    runtime_fail("test thread entry returned");
}
_Noreturn void runtime_thread_leave(const uint64_t *context, void *arg, void (*fn)(void *)) { (void)context; fn(arg); abort(); }
/* Slot 2 is the thread-local region (TLR); the loader makes one per thread, zeroed (loader.c runtime_thread_init). */
static _Thread_local _Alignas(16) uint8_t g_tlr[0x200];
void *runtime_slot_get(unsigned i) { return i == 2 ? g_tlr : NULL; }

/* ---- helpers ---- */
static int g_failed, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void kernel(unsigned id, uint64_t *r) { if (svc_thread((int)id, r) != 1) runtime_fail("svc not dispatched by threads.c"); }
static _Alignas(16) unsigned char g_stack[64];   /* CreateThread's stack top must be set and 16-aligned; the entry runs on the host stack */
static atomic_int g_ran;
/* The guest entry: wait on the event read handle in arg (0: none), then ExitThread. */
static void child(uint64_t arg) {
    atomic_fetch_add(&g_ran, 1);
    uint64_t r[32] = {0};
    if (arg) { uint32_t h = (uint32_t)arg; r[1] = (uintptr_t)&h; r[2] = 1; r[3] = (uint64_t)-1; kernel(0x18, r); if (r[0]) runtime_fail("child wait"); }
    memset(r, 0, sizeof r); kernel(0x0a, r);
    runtime_fail("ExitThread returned");
}
static uint32_t create(uint64_t arg) {
    uint64_t r[32] = {0};
    r[1] = (uintptr_t)child; r[2] = arg; r[3] = (uintptr_t)(g_stack + sizeof g_stack); r[4] = 44; r[5] = (uint64_t)-2;
    kernel(0x08, r); CHECK(r[0] == 0, "CreateThread %#llx", (unsigned long long)r[0]); return (uint32_t)r[1];
}
static uint64_t start(uint32_t h) { uint64_t r[32] = {h}; kernel(0x09, r); return r[0]; }
static uint64_t close_handle(uint32_t h) { uint64_t r[32] = {h}; kernel(0x16, r); return r[0]; }
static uint64_t wait_one(uint32_t h, int64_t ns) { uint64_t r[32] = {0}; r[1] = (uintptr_t)&h; r[2] = 1; r[3] = (uint64_t)ns; kernel(0x18, r); return r[0]; }
static int exited(uint32_t h) { pthread_mutex_lock(&G); thr_t *t = h_peek(h, O_THREAD); int e = t && t->exited; pthread_mutex_unlock(&G); return e; }
/* The count once a thread without a handle has exited and been freed (nothing to wait on). */
static int settle(int want) {
    for (int i = 0; i < 3000; i++) { if (runtime_thread_limit_used() == want) return 1; struct timespec s = {0, 1000000}; nanosleep(&s, NULL); }
    return 0;
}

/* ---- 1. runtime_thread_limit_used ---- */
static void limit_used(void) {
    uint32_t main_handle = svc_thread_main_init();
    CHECK(main_handle != 0, "main thread handle");
    CHECK(runtime_thread_limit_used() == 1, "the main thread alone: %d", runtime_thread_limit_used());
    CHECK(*(uint32_t *)(void *)(g_tlr + 0x110) != 0, "TLR+0x110 not set for the main thread");

    /* Created, not started: holds a slot. */
    uint32_t a = create(0);
    CHECK(runtime_thread_limit_used() == 2, "created, not started: %d", runtime_thread_limit_used());
    /* Started, exits at once: exited with its handle open still holds the slot (Horizon: KThread::Exit gives back the
       hint only). nxnative's count (not exited) would be 1 here. */
    CHECK(start(a) == 0, "StartThread");
    CHECK(wait_one(a, 2000000000) == 0, "the thread's exit");
    CHECK(exited(a), "thread not marked exited");
    CHECK(runtime_thread_limit_used() == 2, "exited, handle open: %d (Horizon still counts it)", runtime_thread_limit_used());
    /* Handle closed: destroyed, the slot is back. */
    CHECK(close_handle(a) == 0, "CloseHandle");
    CHECK(runtime_thread_limit_used() == 1, "exited and closed: %d", runtime_thread_limit_used());

    /* The other order: the handle closed while the thread runs, then it exits. */
    uint64_t r[32] = {0}; kernel(0x45, r); CHECK(r[0] == 0, "CreateEvent");
    uint32_t write = (uint32_t)r[1], read = (uint32_t)r[2];
    uint32_t b = create(read);
    CHECK(start(b) == 0, "StartThread");
    for (int i = 0; i < 2000 && atomic_load(&g_ran) < 2; i++) { struct timespec s = {0, 1000000}; nanosleep(&s, NULL); }
    CHECK(atomic_load(&g_ran) == 2, "second thread did not run");
    CHECK(close_handle(b) == 0, "CloseHandle of a running thread");
    CHECK(runtime_thread_limit_used() == 2, "running, handle closed: %d", runtime_thread_limit_used());
    memset(r, 0, sizeof r); r[0] = write; kernel(0x11, r); CHECK(r[0] == 0, "SignalEvent");
    CHECK(settle(1), "closed, then exited: %d", runtime_thread_limit_used());
    CHECK(close_handle(read) == 0 && close_handle(write) == 0, "event close");

    /* Several at once, then all gone. */
    uint32_t hs[8];
    for (unsigned i = 0; i < 8; i++) hs[i] = create(0);
    CHECK(runtime_thread_limit_used() == 9, "eight created: %d", runtime_thread_limit_used());
    for (unsigned i = 0; i < 8; i++) { CHECK(start(hs[i]) == 0, "StartThread %u", i); CHECK(wait_one(hs[i], 2000000000) == 0, "exit %u", i); }
    CHECK(runtime_thread_limit_used() == 9, "eight exited, handles open: %d", runtime_thread_limit_used());
    for (unsigned i = 0; i < 8; i++) CHECK(close_handle(hs[i]) == 0, "CloseHandle %u", i);
    CHECK(runtime_thread_limit_used() == 1, "eight closed: %d", runtime_thread_limit_used());

    /* The difference from Horizon (threads.c runtime_thread_limit_used): a thread whose handle is closed before it was
       started is destroyed there, but here it never exits and stays counted. Pinned so a change is noticed. */
    uint32_t c = create(0);
    CHECK(close_handle(c) == 0, "CloseHandle of a thread never started");
    CHECK(runtime_thread_limit_used() == 2, "closed before start: %d (stays counted, as documented)", runtime_thread_limit_used());
}

/* ---- 2. svc 0x36 SynchronizePreemptionState ---- */
static void preemption_state(void) {
    uint64_t r[32], before[32];
    for (unsigned i = 0; i < 32; i++) r[i] = 0x3600000000000000ull | i;
    memcpy(before, r, sizeof r);
    for (unsigned n = 0; n < 2; n++) {   /* the first call logs once, the second is silent: both handled */
        CHECK(svc_thread(0x36, r) == 1, "svc 0x36 not handled by threads.c (call %u)", n);
        CHECK(!memcmp(r, before, sizeof r), "svc 0x36 wrote a register (call %u)", n);
    }
}

/* ---- 3. NVN_BLOCKING's host waits (docs/design/P6-A1-async-lq.md 20.9) ----
   runtime_core_held says whether the calling guest thread holds a virtual core (hle_nvn.c's [a1-hold]); runtime_core_away
   gives it up for a host wait and runtime_core_back takes one back. Here the main thread gives its core up, six threads
   take the six cores and keep them (a host sleep, no SVC) for 80 ms, so taking one back waits for the first to exit. With
   TOTK_SVC_PROFILE=1 the wait is the thread's HostWait object time and the take-back its HostWait core time, with the
   holders; with TOTK_VCORE_STATS=1 [vcore-stats] has an nvn_blocking line. [svc-wait], reported from a host thread (no
   walking thread), prints the main thread (always listed: TOTK_SVC_PROFILE_THREADS defaults to 0x1001) with its host name
   and why, and the HostWait line. Review 1 of 20.9: sections 1-2 and 3a run with the diagnostics off (as shipped; the
   switches are read once per process), 3b in a child process (/proc/self/exe nvn-blocking) with them on. */
#include <unistd.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
/* 3a. the diagnostics off: the core given up and taken back, no clock read (away_ns stays 0), nothing counted */
static void nvn_blocking_off(void) {
    thr_t *me = me_or_null();
    CHECK(me && runtime_core_held() == 1, "(off) the main thread holds a virtual core");
    int away = runtime_core_away();
    CHECK(away == 1 && runtime_core_held() == 0 && me->away_ns == 0, "(off) runtime_core_away gives the core up without reading the clock");
    runtime_core_back(&away);
    CHECK(runtime_core_held() == 1, "(off) runtime_core_back takes it back");
    pthread_mutex_lock(&G);
    CHECK(!me->profile && g_vcore_counts.away_n == 0 && !g_vcore_stats && !svc_profile_on(), "(off) nothing profiled or counted");
    pthread_mutex_unlock(&G);
}
static atomic_int g_holding;
static void holder(uint64_t arg) {   /* keeps its core 80 ms, then ExitThread */
    (void)arg; atomic_fetch_add(&g_holding, 1);
    struct timespec s = {0, 80000000}; nanosleep(&s, NULL);
    uint64_t r[32] = {0}; kernel(0x0a, r);
    runtime_fail("ExitThread returned");
}
static void *report_from_host(void *u) { (void)u; runtime_svc_profile_frame(300); return NULL; }
static void nvn_blocking(void) {
    thr_t *me = me_or_null();
    CHECK(me && runtime_core_held() == 1, "the main thread holds a virtual core");
    int away = runtime_core_away();
    CHECK(away == 1 && runtime_core_held() == 0, "runtime_core_away gives the core up");
    pthread_mutex_lock(&G); int owned = 0; for (int c = 0; c < NCORE; c++) owned += g_core_owner[c] == me; pthread_mutex_unlock(&G);
    CHECK(owned == 0, "the core is not owned by the main thread while it is away");
    uint32_t hs[NCORE];
    for (int c = 0; c < NCORE; c++) {
        uint64_t r[32] = {0};
        r[1] = (uintptr_t)holder; r[3] = (uintptr_t)(g_stack + sizeof g_stack); r[4] = 44; r[5] = (uint64_t)c;
        kernel(0x08, r); CHECK(r[0] == 0, "CreateThread on core %d", c); hs[c] = (uint32_t)r[1];
        CHECK(start(hs[c]) == 0, "StartThread %d", c);
    }
    for (int i = 0; i < 3000 && atomic_load(&g_holding) < NCORE; i++) { struct timespec s = {0, 1000000}; nanosleep(&s, NULL); }
    CHECK(atomic_load(&g_holding) == NCORE, "the holders run (%d)", atomic_load(&g_holding));
    uint64_t t0 = runtime_now_ns();
    runtime_core_back(&away);   /* every core taken: waits for a holder to exit */
    uint64_t back_ns = runtime_now_ns() - t0;
    CHECK(runtime_core_held() == 1, "runtime_core_back takes a core back");
    CHECK(back_ns >= 20000000ull, "taking the core back waited for a holder: %.1f ms", back_ns / 1e6);
    pthread_mutex_lock(&G);
    const svc_profile_t *p = me->profile; int holder_seen = 0;
    for (int i = 0; p && i < 12; i++) for (int c = 0; c < NCORE; c++) holder_seen |= p->holder[i].handle && p->holder[i].handle == hs[c];
    CHECK(p && p->object[SP_HOST].n == 1, "HostWait object_n %llu", p ? (unsigned long long)p->object[SP_HOST].n : 0ull);
    CHECK(p && p->core[SP_HOST].n >= 1 && p->core[SP_HOST].ns >= 20000000ull, "HostWait core %llu / %.1f ms", p ? (unsigned long long)p->core[SP_HOST].n : 0ull, p ? p->core[SP_HOST].ns / 1e6 : 0.0);
    CHECK(p && p->core[SP_OTHER].n == 0, "the take-back is HostWait, not CoreOther");
    CHECK(holder_seen, "a holder is named");
    CHECK(g_vcore_counts.away_n == 1 && g_vcore_counts.away_reacquire_ns >= 20000000ull && g_vcore_counts.away_reacquire_max_ns >= 20000000ull,
          "[vcore-stats] nvn_blocking away_n %llu reacquire %.1f ms", (unsigned long long)g_vcore_counts.away_n, g_vcore_counts.away_reacquire_ns / 1e6);
    pthread_mutex_unlock(&G);
    for (int c = 0; c < NCORE; c++) { CHECK(wait_one(hs[c], 2000000000) == 0, "holder %d exit", c); CHECK(close_handle(hs[c]) == 0, "holder %d close", c); }
    /* the reports, stderr into a file */
    char path[] = "/tmp/mkw_threads_test_XXXXXX"; int fd = mkstemp(path); CHECK(fd >= 0, "mkstemp");
    fflush(stderr); int saved = dup(2); dup2(fd, 2);
    pthread_t th; pthread_create(&th, NULL, report_from_host, NULL); pthread_join(th, NULL);
    fflush(stderr); dup2(saved, 2); close(saved);
    FILE *f = fdopen(fd, "r"); rewind(f); char line[1024]; int head = 0, host = 0, cfg = 0, vs = 0;
    char want_head[64]; snprintf(want_head, sizeof want_head, "[svc-wait] thread=%#x ", me->handle);
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, want_head) && strstr(line, " name=") && !strstr(line, " name=? ") && strstr(line, " why=")) head = 1;
        if (strstr(line, "svc=HostWait object_n=1 ") && strstr(line, want_head + 11)) host = 1;
        if (strstr(line, "[svc-wait] config: always printed 1 handle range(s) from \"0x1001\"")) cfg = 1;
        if (strstr(line, "[vcore-stats] frame=300 window=300 nvn_blocking: away_n=1 ")) vs = 1;
        fputs(line, stdout);
    }
    fclose(f); unlink(path);
    CHECK(head, "[svc-wait] header of the main thread with name= and why=");
    CHECK(host, "[svc-wait] HostWait line of the main thread");
    CHECK(cfg, "[svc-wait] config line");
    CHECK(vs, "[vcore-stats] nvn_blocking line");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    setenv("TOTK_ASYNC_PREEMPT", "0", 0);
    if (argc > 1 && !strcmp(argv[1], "nvn-blocking")) {   /* 3b, the child: the diagnostics on */
        setenv("TOTK_SVC_PROFILE", "1", 1); setenv("TOTK_VCORE_STATS", "1", 1);
        CHECK(svc_thread_main_init() != 0, "main thread handle (child)");
        nvn_blocking();
        printf("section 3b (child, TOTK_SVC_PROFILE=1 TOTK_VCORE_STATS=1): %d checks, %d failed\n", g_checks, g_failed);
        return g_failed ? 1 : 0;
    }
    unsetenv("TOTK_SVC_PROFILE"); unsetenv("TOTK_VCORE_STATS");   /* 1, 2, 3a: off */
    limit_used();
    preemption_state();
    nvn_blocking_off();
    fflush(stdout); fflush(stderr);
    char *args[] = {argv[0], (char *)"nvn-blocking", NULL}; pid_t pid = 0; int st = -1;
    int rc = posix_spawn(&pid, "/proc/self/exe", NULL, NULL, args, environ);
    if (!rc && waitpid(pid, &st, 0) != pid) st = -1;
    CHECK(!rc && st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0, "section 3b (child) failed: spawn %d, status %#x", rc, st);
    printf("%s: %d checks, %d failed (section 3b's own count is on its line above)\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
