/* P6 C9 host test of nvn_vk.c's side (c9nv_gen.py): what the lifted uniform log, snapshot and rename code and vk_c9_nv.inc
   need around them. Guest memory is a real allocation (renames and snapshots copy from it); the "pools" are ranges of it,
   resolved through a fake span table that stands in for both the live lookup (vk_resolve_for, vk_resolve) and the draw's
   frozen spans; Vulkan handles are numbers. Single-threaded: it is the walker. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>

#define MINV(a, b) ((a) < (b) ? (a) : (b))
#define VK_MALLOC malloc
#define VK_REALLOC realloc
#define VK_CALLOC calloc
#define DIE(...) do { fprintf(stderr, "DIE: " __VA_ARGS__); fputc('\n', stderr); abort(); } while (0)
#define LOGV(...) ((void)0)
enum { VK_REC_S_UNIFORM, VK_REC_S_SNAPSHOT, VK_REC_S_WRITE };
#define VK_REC_DO(stage, expr) do { (void)(stage); expr; } while (0)
static struct { struct { VkPhysicalDeviceLimits limits; } props; } V;
static _Atomic uint64_t g_done;
static int vk_record_enabled(void) { return 1; }
static int vk_lag_capture_on(void) { return 0; }
static uint64_t lag_physical(uint64_t addr, uint64_t size) { (void)size; return addr; }
static int vk_rec_profile_on;
static struct { int active; } T_rec;
static struct { uint64_t ub_reused, ub_allocated, snapshot_staged, snapshot_direct; } g_rec;
static uint64_t g_stat_ub_renamed;
/* the lag publication (ub_publish): no protection here, the store is the test's business */
static const char *nvn_dirty_lag_thread_role_get(void) { return ""; }
static void nvn_dirty_lag_thread_role(const char *role) { (void)role; }
static int nvn_dirty_lag_store(void *dst, const void *src, size_t n) { memcpy(dst, src, n); return 1; }
#define NVN_DIRTY_LAG_WRITABLE 1u
#define NVN_DIRTY_LAG_GPU 2u
static void lag_guard_mark(uint64_t a, uint64_t n, unsigned reason) { (void)a; (void)n; (void)reason; }
static void lag_producer_changed(uint64_t a, uint64_t n) { (void)a; (void)n; }
/* the flush's command recording */
enum { VK_PASS_END_UNIFORM = 1 };
static void vk_end_rendering_at(int why, int x) { (void)why; (void)x; }
static VkCommandBuffer vk_cb(void) { return VK_NULL_HANDLE; }
static void vk_barrier_all(VkCommandBuffer cb) { (void)cb; }
#define vkCmdPipelineBarrier2(cb, di) ((void)(cb), (void)(di))
#define vkCmdUpdateBuffer(cb, b, o, n, d) ((void)(cb), (void)(b), (void)(o), (void)(n), (void)(d))
static int g_ic_k;
static int ic_gw_window(void) { return 0; }
static void ic_gpu_wrote(uint64_t a, uint64_t n, int k) { (void)a; (void)n; (void)k; }
#define VK_INFLIGHT_GW_UNIFORM 0
/* the walker's world: guest memory, pools (the span table), the submission serial, transient copies */
enum { T_MEM = 32 << 20, T_POOLS = 6 };
static uint8_t *g_mem;   /* T_MEM bytes of "guest memory" */
typedef struct { uint64_t lo, hi; VkBuffer buf; uint64_t off; } t_pool;
static t_pool g_pool[T_POOLS];
static int t_pool_find(uint64_t a, uint64_t n, VkBuffer *b, uint64_t *off, uint64_t *avail) {
    for (int i = 0; i < T_POOLS; i++) if (g_pool[i].lo <= a && a + n <= g_pool[i].hi && a + n >= a) {
        *b = g_pool[i].buf; *off = g_pool[i].off + (a - g_pool[i].lo); if (avail) *avail = g_pool[i].hi - a; return 1;
    }
    return 0;
}
enum { VK_LOOKUP_UBO = 0 };
static int vk_resolve_for(uint64_t a, uint64_t n, VkBuffer *b, uint64_t *off, uint64_t *avail, int kind) { (void)kind; return t_pool_find(a, n, b, off, avail); }
static int vk_resolve(uint64_t a, uint64_t n, VkBuffer *b, uint64_t *off) { return t_pool_find(a, n, b, off, NULL); }
static uint64_t g_submission = 1;
static uint64_t vk_submit_serial(void) { return g_submission; }
#define T_COPYBUF ((VkBuffer)(uintptr_t)0xc0b1)
static uint8_t g_transient[1 << 20]; static uint64_t g_transient_at;
static void *vk_transient(uint64_t size, uint64_t align, VkBuffer *b, VkDeviceSize *off) {   /* a rename's private copy */
    if (size > sizeof g_transient) DIE("transient %llu", (unsigned long long)size);
    uint64_t at = (g_transient_at + align - 1) / align * align; if (at + size > sizeof g_transient) at = 0;
    g_transient_at = at + size; *b = T_COPYBUF; *off = at; return g_transient + at;
}
static void ft_snapshot_allocation(uint64_t size) { (void)size; }
/* vk_c9_nv.inc's own needs (vk_record.h, nvn_vk.c's frozen spans) */
typedef struct vk_record_spans { uint64_t bias_bits; } vk_record_spans;
typedef struct vk_record_snaps vk_record_snaps;
