/* P8 R6 host test of nvn_vk.c's side (snapfast_gen.py): what the lifted span index, capture, R6 memo and parallel copies
   and snapshot_ubos_inner need around them. Guest memory is one real allocation (direct copies read it); pools, views,
   aliases and lazy pools are ranges of it (t_snapfast_main.inc builds them under g_pool_mu, as nvn_vk.c does); the
   snapshot arena is heap memory poisoned at every reset; Vulkan handles are numbers. vk_record_side_begin / _run are
   t_snapfast_side.h's (real threads, random delays). */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>

#define VK_MALLOC malloc
#define VK_REALLOC realloc
#define VK_CALLOC calloc
#define DIE(...) do { fprintf(stderr, "DIE: " __VA_ARGS__); fputc('\n', stderr); fflush(stderr); abort(); } while (0)
#define LOGV(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
static uint64_t rec_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint64_t host_now_ns(void) { return rec_now(); }
/* the recording profile (M1) */
static int vk_rec_profile_on;
static __thread struct { int active; } T_rec;
static struct { uint64_t snapshot_bindings, snapshot_unique, snapshot_direct, snapshot_staged, snap_ns[8], snap_bytes[3]; } g_rec;
static _Thread_local int g_is_walker;
/* lookups: diagnostics and switches resolve_local reads */
static int g_lookup_stats;
static _Atomic uintptr_t g_lookup_thread;
enum { VK_LOOKUP_UBO, VK_LOOKUP_VBUF, VK_LOOKUP_TOUCH, VK_LOOKUP_OTHER };
static int t_vk_off_span;
static int vk_off(const char *name) { return !strcmp(name, "span") && t_vk_off_span; }
static int span_linear(void) { return t_vk_off_span; }
static _Atomic int g_nlazy_group = 1;
static int lazy_back(uintptr_t a, uintptr_t b);   /* t_snapfast_main.inc: backs a lazy pool holding [a, b) */
static int g_nskipped = 1;
static void skipped_hit(uintptr_t a);              /* t_snapfast_main.inc: logged */
static uintptr_t g_watch_len, g_watch_lo;
static _Atomic uint64_t t_watch_hits;
static void watch_hit(uintptr_t a) { if (a - g_watch_lo < g_watch_len) atomic_fetch_add_explicit(&t_watch_hits, 1, memory_order_relaxed); }
int vk_resolve(uint64_t addr, uint64_t len, VkBuffer *buf, uint64_t *off);   /* t_snapfast_main.inc: resolve_local, with the test's query hook */
/* GPU writes still in flight (gw_pending) and the private uniforms (off) */
static pthread_mutex_t g_gw_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_ngw;
static struct { uint64_t lo, hi, fence; } t_gw[16];
static int gw_pending(uint64_t lo, uint64_t hi, uint64_t done) {
    for (int i = 0; i < g_ngw; i++) if (t_gw[i].lo < hi && lo < t_gw[i].hi && (!t_gw[i].fence || t_gw[i].fence > done)) return 1;
    return 0;
}
static int ub_private_on(void) { return 0; }
static int ub_original_pending(uint64_t a, uint64_t n) { (void)a; (void)n; return 0; }
static uint64_t lag_physical(uint64_t addr, uint64_t size) { (void)size; return addr; }
static uint64_t g_stat_snap_skipped;
static _Atomic uint64_t g_done;
/* the snapshot arena: heap chunks, deterministic placement, poisoned at each reset (a copy left out shows) */
typedef struct { uint8_t *ptr[64]; size_t size[64], used[64]; int n, cur; } arena_t;
static void t_arena_reset(arena_t *a) { for (int i = 0; i < a->n; i++) { memset(a->ptr[i], 0xa5, a->size[i]); a->used[i] = 0; } a->cur = 0; }
static void *arena_alloc(arena_t *a, size_t size, size_t align, VkBuffer *buf, VkDeviceSize *off) {
    if (!align) align = 16;
    for (;;) {
        if (a->cur == a->n) {
            if (a->n == 64) DIE("test arena full");
            a->size[a->n] = size > (1u << 20) ? size : (1u << 20); a->ptr[a->n] = aligned_alloc(4096, a->size[a->n]);
            memset(a->ptr[a->n], 0xa5, a->size[a->n]); a->used[a->n++] = 0;
        }
        size_t at = (a->used[a->cur] + align - 1) / align * align;
        if (at + size <= a->size[a->cur]) {
            a->used[a->cur] = at + size; *buf = (VkBuffer)(uintptr_t)(0xa000 + a->cur); *off = at;
            return a->ptr[a->cur] + at;
        }
        a->cur++;
    }
}
static struct { arena_t ar; uint64_t release; } g_sar[4];
static int g_sar_cur = -1, g_sar_next;
static uint64_t g_sar_replay_until[4];
static _Atomic int g_external_enabled;
static uint64_t snapshot_owner_until(unsigned arena) { (void)arena; return 0; }
static uint64_t t_snap_arena_calls;
static arena_t *snap_arena(void) {   /* nvn_vk.c's: the first call of a submission waits for the arena and resets it */
    t_snap_arena_calls++;
    if (g_sar_cur < 0) { g_sar_cur = 0; t_arena_reset(&g_sar[0].ar); }
    return &g_sar[0].ar;
}
/* the rest of the snapshot's world */
static int t_recorder_on = 1;
static int vk_record_enabled(void) { return t_recorder_on; }
static int vk_lag_capture_on(void) { return 0; }
static int vk_fg_enabled(void) { return 0; }
typedef enum { VK_LAG_UNIFORM } vk_lag_kind;
static uint64_t t_ft_bytes;
static void ft_snapshot_allocation(uint64_t size) { t_ft_bytes += size; }
static void lag_snapshot_allocation(vk_lag_kind kind, uint64_t size) { (void)kind; ft_snapshot_allocation(size); }
static uint32_t t_sub_draws;
static void vk_record_submission_draws(uint32_t draws) { t_sub_draws = draws; }
static _Atomic uint64_t g_a1cap_uses, g_a1cap_drops;
static struct { struct { VkPhysicalDeviceLimits limits; } props; } V;
