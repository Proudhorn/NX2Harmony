/* P8 R3 host test (texmemo_gen.py): what the lifted stamps, registry, ID cache, memo and R3 need before them. LOGV writes to
   stderr (red lines and abort messages are what the cases look for); the live switch, vk_off, the profile flag and the
   submission serial are the walk's own. Sparse pool modes are a field the walk sets (nvn_sparse_mode reads it as the real one
   reads its state: lock-free). */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include "nvn_obj.h"
#include "nvn_sparse.h"
#include "nvn_hmap.h"

#define LOGV(...) (fprintf(stderr, "[nvn-vk] " __VA_ARGS__), fputc('\n', stderr))
enum { VK_REC_S_RESOURCE = 15 };
#define VK_REC_DO(category, ...) do { (void)(category); __VA_ARGS__; } while (0)
#define VK_REC_VALUE(category, expression) ((void)(category), (expression))
static int vk_rec_profile_on;                     /* T_TM_PROFILE */
static uint64_t host_now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static _Atomic uint64_t g_t_sub = 1;              /* the walker's submission */
static uint64_t vk_submit_serial(void) { return atomic_load_explicit(&g_t_sub, memory_order_acquire); }
static int vk_off(const char *name) { const char *e = getenv("TOTK_VK_OFF"); return e && strstr(e, name) != NULL; }
static int vk_native_ui_enabled(void) { return 0; }
static void vk_draw_texture_read(int tid, void *p) { (void)tid; (void)p; }
/* runtime/live_ctl.h: TOTK_VK_TEX_MEMO turned off and on again by the walk (T_TM_LIVE) */
typedef struct { int unused; } totk_live_cache;
static _Atomic int g_t_live = -1;                 /* -1: the launch value */
static int totk_live_cached(totk_live_cache *c, const char *key, int fallback) {
    (void)c; (void)key; int v = atomic_load_explicit(&g_t_live, memory_order_relaxed); return v < 0 ? fallback : v;
}
/* nvn_sparse.h's pool mode, from the walk's pools */
struct nvn_sp_vpool { _Atomic int mode; const pool_t *pool; };
nvn_sp_mode nvn_sparse_mode(const pool_t *p) {
    const struct nvn_sp_vpool *s = p ? p->sp : NULL;
    return s ? (nvn_sp_mode)atomic_load_explicit(&s->mode, memory_order_acquire) : NVN_SP_MODE_NONE;
}
int vk_tex_memo_on(void);
