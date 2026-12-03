#include <mach/mach_time.h>
// TOTK: NVN entry points beyond the donor implementation that only report stored object state,
// attach debugging metadata, or convert timestamps. None of them changes rendering results.
#include "../../host/hle.h"
#include "nvn_impl.h"
#include "nvn_obj.h"
#ifdef GPU_VK
#include "../../../../runtime/guest_clock.h"
#endif
#include "nvn_tex.h"
#include "totk_lifelog.h"
#include "game_ns2_epd.h"   /* GAME_NS2_EPD: hle_nvn.c's view depth-stencil mode (docs/review/p1-oot-conditionals.md) */
#include <string.h>
#include <time.h>

// ---------- Debug labels, markers, groups, checkpoints: meaningful only to NVN debugging tools ----------
NVN(nvnDeviceSetDebugLabel, void, NVNdevice *o, const char *s) { (void)o; (void)s; }
NVN(nvnQueueSetDebugLabel, void, NVNqueue *o, const char *s) { (void)o; (void)s; }
NVN(nvnWindowSetDebugLabel, void, NVNwindow *o, const char *s) { (void)o; (void)s; }
NVN(nvnProgramSetDebugLabel, void, NVNprogram *o, const char *s) { (void)o; (void)s; }
NVN(nvnMemoryPoolSetDebugLabel, void, NVNmemoryPool *o, const char *s) { (void)o; (void)s; }
NVN(nvnTexturePoolSetDebugLabel, void, NVNtexturePool *o, const char *s) { (void)o; (void)s; }
NVN(nvnSamplerPoolSetDebugLabel, void, NVNsamplerPool *o, const char *s) { (void)o; (void)s; }
NVN(nvnBufferSetDebugLabel, void, NVNbuffer *o, const char *s) { (void)o; (void)s; }
NVN(nvnTextureSetDebugLabel, void, NVNtexture *o, const char *s) { (void)o; (void)s; }
NVN(nvnSamplerSetDebugLabel, void, NVNsampler *o, const char *s) { (void)o; (void)s; }
NVN(nvnCommandBufferSetDebugLabel, void, NVNcommandBuffer *o, const char *s) { (void)o; (void)s; }
NVN(nvnSyncSetDebugLabel, void, NVNsync *o, const char *s) { (void)o; (void)s; }
NVN(nvnCommandBufferPushDebugGroupStatic, void, NVNcommandBuffer *c, uint32_t id, const char *s) { (void)c; (void)id; (void)s; }
NVN(nvnCommandBufferPushDebugGroupDynamic, void, NVNcommandBuffer *c, uint32_t id, const char *s) { (void)c; (void)id; (void)s; }
NVN(nvnCommandBufferPushDebugGroup, void, NVNcommandBuffer *c, uint32_t id, const char *s) { (void)c; (void)id; (void)s; }
NVN(nvnCommandBufferPopDebugGroup, void, NVNcommandBuffer *c) { (void)c; }
NVN(nvnCommandBufferPopDebugGroupId, void, NVNcommandBuffer *c, uint32_t id) { (void)c; (void)id; }
NVN(nvnCommandBufferInsertDebugMarkerStatic, void, NVNcommandBuffer *c, uint32_t id, const char *s) { (void)c; (void)id; (void)s; }
NVN(nvnCommandBufferInsertDebugMarkerDynamic, void, NVNcommandBuffer *c, uint32_t id, const char *s) { (void)c; (void)id; (void)s; }
NVN(nvnCommandBufferInsertDebugMarker, void, NVNcommandBuffer *c, const char *s) { (void)c; (void)s; }
NVN_NOPROTO(nvnCommandBufferInsertCheckpointStatic, void, NVNcommandBuffer *c, uint32_t id, const char *s) { (void)c; (void)id; (void)s; }
NVN_NOPROTO(nvnCommandBufferInsertCheckpointDynamic, void, NVNcommandBuffer *c, uint32_t id, const char *s) { (void)c; (void)id; (void)s; }
NVN(nvnDeviceIsExternalDebuggerAttached, NVNboolean, const NVNdevice *d) { (void)d; return 0; }

// ---------- Timestamps: counters are written in Tegra 19.2 MHz ticks (gpu_ticks in nvn_mtl.m) ----------
NVN(nvnDeviceGetCurrentTimestampInNanoseconds, uint64_t, const NVNdevice *d) {
#ifdef GPU_VK
    (void)d; return runtime_now_ns();
#else
    (void)d; mach_timebase_info_data_t tb; mach_timebase_info(&tb); return (uint64_t)((__uint128_t)mach_absolute_time() * tb.numer / tb.denom);   // TOTK: GetSystemTick's base (mach_absolute_time, no sleep), see gpu_ticks
#endif
}
NVN(nvnDeviceGetTimestampInNanoseconds, uint64_t, const NVNdevice *d, const NVNcounterData *c) {
#ifdef GPU_VK
    extern int vk_gpu_time_hardware(void);
    extern int nvn_gpu_time_controller_origin(uint64_t *origin);
    extern uint64_t vk_gpu_time_controller_end(uint64_t addr, uint64_t timestamp, uint64_t origin);
    (void)d;
    uint64_t timestamp = c->timestamp, origin;
    if (vk_gpu_time_hardware() && nvn_gpu_time_controller_origin(&origin))
        return vk_gpu_time_controller_end((uint64_t)(uintptr_t)c, timestamp, origin);
    return guest_clock_ticks_to_ns(timestamp);
#else
    (void)d; return guest_clock_ticks_to_ns(c->timestamp);   /* the console's counter rate (runtime/guest_clock.h: 19.2 or 31.25 MHz) */
#endif
}

// ---------- Memory pools and buffers: unified memory, CPU and GPU views are coherent ----------
NVN(nvnMemoryPoolGetSize, size_t, const NVNmemoryPool *p) { return (size_t)((const pool_t *)p)->size; }
// The CPU is about to read what the GPU wrote: GPU renderings into this pool's textures are written back (nvn_mtl.m).
void mtl_pool_invalidate(const pool_t *p, uint64_t off, uint64_t n);
#if defined(TOTK_GAME_MKW)
void nvn_a1_told_guard_range(int kind, const void *addr, uint64_t n);   /* hle_nvn.c, P6 A1 (P6-A1-async-lq.md 20.9) */
void nvn_a1_told_guard_buffer(const NVNbuffer *b, ptrdiff_t off, size_t n);
uint64_t nvn_a1_hold_t0(void);   /* [a1-hold]: 0 unless TOTK_OHOS_MKW_A1_HOLD=1 with A1 */
void nvn_a1_hold_pool(uint64_t t0);
#endif
#if defined(TOTK_GAME_MKW)
/* MKW (docs/design/Q-start-flicker-2026-11-24.md): TOTK_OHOS_MKW_RBLOG=<first>-<last> logs each pool InvalidateMappedRange
   while the presented-frame count is in that range (at most 40000 lines): the game caller, the range, an FNV-1a hash of what
   the game then reads (after the backend's write-back), its first four words, and the frame stamps of the per-view blocks of
   docs/design/P9-lag1-readback.md 1.4 (V1 +0x58e4 in a 0x5ac0 range, V2 +0x14c0 in a 0x1500 / 0x14d0 one). In bad race-start
   runs the game draws half every 15 frames: the reader behind that decision should show the same period. Off unless set. */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
uint64_t vk_present_count(void) __attribute__((weak));
static void mkw_rblog(const pool_t *p, ptrdiff_t off, size_t n) {
    static long lo = -1, hi = -1; static _Atomic long budget = 40000;
    if (lo < 0) {
        const char *e = getenv("TOTK_OHOS_MKW_RBLOG"); long a = 0, z = -1;
        if (e && *e) { char *end = NULL; a = strtol(e, &end, 10); z = end && *end == '-' ? strtol(end + 1, NULL, 10) : a + 300;
                       fprintf(stderr, "[rblog] TOTK_OHOS_MKW_RBLOG: presents %ld-%ld\n", a, z); }
        hi = z; lo = a;
    }
    if (hi < lo || !vk_present_count || off < 0 || !p->mem) return;
    uint64_t f = vk_present_count();
    if ((long)f < lo || (long)f > hi || atomic_fetch_sub(&budget, 1) <= 0) return;
    const uint8_t *q = p->mem + off; uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n && i < (1u << 20); i++) { h ^= q[i]; h *= 1099511628211ull; }
    uint32_t w[4] = {0, 0, 0, 0}; memcpy(w, q, n < 16 ? n : 16);
    long stamp = -1;
    if (n == 0x5ac0) memcpy(&stamp, q + 0x58e4, 4), stamp &= 0xffffffffl;
    else if ((n == 0x1500 || n == 0x14d0) ) memcpy(&stamp, q + 0x14c0, 4), stamp &= 0xffffffffl;
    fprintf(stderr, "[rblog] present %llu caller main+%#llx at %p+%#zx hash %016llx first %08x %08x %08x %08x stamp %ld\n",
            (unsigned long long)f, (unsigned long long)totk_texcopy_caller(), (const void *)q, n, (unsigned long long)h, w[0], w[1], w[2], w[3], stamp);
}
/* MKW (docs/design/Q-start-flicker-2026-11-24.md 7.7): the buffer's InvalidateMappedRange. TOTK_OHOS_MKW_BUFLOG=<first>-<last>
   logs each call in that present range as RBLOG does a pool's (at most 40000 lines; "[buflog]"). The pool's call writes
   GPU renderings over the range back first (mtl_pool_invalidate); the buffer's never did: TOTK_OHOS_MKW_BUF_INVAL_WB=1 does
   the same for it (experiment: the bad runs' half frames are a CPU-side culling decision whose GPU input is not in the
   pool readbacks RBLOG saw). Both off unless set. */
typedef struct { uint32_t magic; pool_t *pool; int64_t off; uint64_t size; } mkw_buffer;   /* hle_nvn.c totk_buffer's layout */
static void mkw_buf_inval(const NVNbuffer *b, ptrdiff_t off, size_t n) {
    static int wb = -1; static long lo = -1, hi = -1; static _Atomic long budget = 40000;
    if (wb < 0) {
        const char *e = getenv("TOTK_OHOS_MKW_BUF_INVAL_WB"); wb = e && *e == '1';
        if (wb) fprintf(stderr, "[buflog] TOTK_OHOS_MKW_BUF_INVAL_WB=1: nvnBufferInvalidateMappedRange writes GPU renderings over its range back first, as the pool's does\n");
        e = getenv("TOTK_OHOS_MKW_BUFLOG"); long a = 0, z = -1;
        if (e && *e) { char *end = NULL; a = strtol(e, &end, 10); z = end && *end == '-' ? strtol(end + 1, NULL, 10) : a + 300;
                       fprintf(stderr, "[buflog] TOTK_OHOS_MKW_BUFLOG: presents %ld-%ld\n", a, z); }
        hi = z; lo = a;
    }
    const mkw_buffer *v = (const mkw_buffer *)(const void *)b;
    if (!v || !v->pool || !v->pool->mem || off < 0) return;
    if (wb) mtl_pool_invalidate(v->pool, (uint64_t)v->off + (uint64_t)off, n);
    if (hi < lo || !vk_present_count) return;
    uint64_t f = vk_present_count();
    if ((long)f < lo || (long)f > hi || atomic_fetch_sub(&budget, 1) <= 0) return;
    const uint8_t *q = v->pool->mem + v->off + off; uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n && i < (1u << 20); i++) { h ^= q[i]; h *= 1099511628211ull; }
    uint32_t w[4] = {0, 0, 0, 0}; memcpy(w, q, n < 16 ? n : 16);
    fprintf(stderr, "[buflog] present %llu caller main+%#llx at %p+%#zx (buffer %p size %#llx pool flags %#x) hash %016llx first %08x %08x %08x %08x\n",
            (unsigned long long)f, (unsigned long long)totk_texcopy_caller(), (const void *)q, n, (const void *)(v->pool->mem + v->off),
            (unsigned long long)v->size, v->pool->flags, (unsigned long long)h, w[0], w[1], w[2], w[3]);
}
/* MKW (docs/design/Q-start-flicker-2026-11-24.md 7.13): the game's CPU HiZ occlusion test, the prime suspect of the start
   flicker. Every frame the DepthBufferEx capture compute writes a depth grid into a slot of a CPU_CACHED pool; the game reads
   it back through this call at main+0x237f90 (return address 0x237f94, "V2"), accepts the slot when its stamp u32[p+5312]
   equals D[20]-1 and copies the W x H texel pairs at p+448 into the view's HiZ G (0x2dfb60 / 0x2dfec0), which every renderer
   and the main-pass list builder test objects against (cam+720 = G). Only the stamp is checked, never the texels.
   TOTK_OHOS_MKW_OCCLOG=<first>-<last> (game frames, g_frame_pub; last defaults to first + 1500): one row per such call into
   TOTK_OHOS_MKW_OCCLOG_TSV (default occlog.tsv in the work folder): the stamp against D[20]-1, the grid size, statistics
   of the depth b = f32 p+452+8k (min / median / max of |b|, negatives, non-finite, |b| < 1, FNV-64 of the texels), the
   capture matrix's L1 change (16 floats at p+0 against D+11480, the previously accepted one) and the previous HiZ (G+0,
   near G+1696, far G+1700, G+1704, levels G+1754, min / max / non-finite of the f32 grid at *(G+1616), sum of the u8
   grid at *(G+1624)). Read only. The pointer chain (static RE, workflow wf_6c0475d5-684): sc = *(*(main+0x37c9380)+376),
   views nv = s32 sc+328 at vw = *(sc+336) (11728 B each), captures D = *(*(sc+7760)+16) + i*17512 + 440 (count
   min(nv, u32 *(sc+7760)+8)) with vtable main+0x3643118, slot s = D + 11176 + 144*u8 D[18] whose pool *(s+48) is this
   call's, data p = *(s+24) + u32[**(s+16) + 4]. Every pointer is checked for null and alignment, D by its vtable. */
uint8_t *runtime_module_base(const char *name) __attribute__((weak));
extern uint64_t g_frame_pub;
static int occ_ptr(uint64_t a) { return a >= 0x10000 && !(a & 7); }
static int occ_cmp(const void *x, const void *y) { float a = *(const float *)x, c = *(const float *)y; return (a > c) - (a < c); }
void vk_pass_dump_arm(long first, long last) __attribute__((weak));   /* vk_draw.c (MKW) */
static void mkw_occlog(const NVNmemoryPool *pp) {
    static int on = -1; static uint64_t lo, hi, m; static FILE *f;
    if (on < 0) {
        on = 0;
        const char *e = getenv("TOTK_OHOS_MKW_OCCLOG");
        if (!e || !*e) return;
        char *end = NULL; lo = strtoull(e, &end, 10); hi = end && *end == '-' ? strtoull(end + 1, NULL, 10) : lo + 1500;
        m = runtime_module_base ? (uint64_t)(uintptr_t)runtime_module_base("main") : 0;
        const char *path = getenv("TOTK_OHOS_MKW_OCCLOG_TSV"); if (!path || !*path) path = "occlog.tsv";
        if (!m || !(f = fopen(path, "w"))) { fprintf(stderr, "[occlog] off: %s\n", m ? "the file could not be opened" : "no main base"); return; }
        fprintf(f, "frame\tpresent\tview\td8\td16\td17\td18\td20\tstamp\tw\th\tbmin\tbmed\tbmax\tneg\tnonfin\tsmall\tfnv\tmatl1\tg0\tgnear\tgfar\tg1704\tglev\tgmin\tgmax\tgnonfin\tgsum\tstamp0\tstamp1\tbmax0\tbmax1\tfixed\n");
        fprintf(stderr, "[occlog] TOTK_OHOS_MKW_OCCLOG=%llu-%llu: the HiZ capture readback (main+0x237f94) per frame into %s (read only)\n",
                (unsigned long long)lo, (unsigned long long)hi, path);
        on = 1;
    }
    /* TOTK_OHOS_MKW_OCCGUARD=1|2 (diagnostic, default off; Q-start-flicker 7.14): 1: the capture 0x237ea0 is about to accept (the current slot whose stamp
       is D[20]-1, else the other one whose stamp is D[20]-2) is refused when it collapsed: its largest depth |b| below a tenth of the capture seen
       the frame before, which held the far plane (>= 0.25). The collapsed captures (no sky, far 15-500 instead of 10000)
       are what the start flicker culls by; refused, the HiZ is off for that frame (0x2dfb94: D[16] bit 1 clear -> far),
       so the game draws everything instead. The stamp is set to one the game never expects (the expected one with bit 31 flipped).
       2: every capture refused (the HiZ off). Results 2026-12-01: 1 left 4 of 6 races bad; 2 removed the half frames but showed
       one-frame screen-covering flat cyan planes in 2-3 of 6 races: neither is a fix (7.14). */
    static int fix = -1; static uint64_t nfix, ncalls; static float prevmax[8];
    /* TOTK_OHOS_MKW_OCCDUMP=1 (diagnostic, default off; Q-start-flicker 7.16): view 0's accepted capture collapsing twice,
       exactly 15 or 3 presents apart (the bad runs' period), arms a pass dump (TOTK_VK_PASS_DUMP=go,<min width>) of the
       presents P-1 .. P+<n> after the second one, around the next collapsed capture; 4 collapsed captures in a row (a lasting
       collapse, 7.17) arm the presents +2 .. +2+<n>; game frames 4600-6200; once a run. */
    static int dumpon = -1, od_done, od_run; static float od_prev = -1.f; static long od_last = -1;
    if (dumpon < 0) {
        const char *e = getenv("TOTK_OHOS_MKW_OCCDUMP"); dumpon = e && *e >= '1' && *e <= '9' && vk_pass_dump_arm && vk_present_count ? *e - '0' : 0;   /* the frames dumped after the predicted one */
        if (dumpon) { if (!m) m = runtime_module_base ? (uint64_t)(uintptr_t)runtime_module_base("main") : 0;
                      fprintf(stderr, "[occdump] TOTK_OHOS_MKW_OCCDUMP=%d: two collapsed HiZ captures 15 or 3 presents apart arm a pass dump of the next one; 4 in a row arm one from the present after next\n", dumpon); }
    }
    if (fix < 0) {
        const char *e = getenv("TOTK_OHOS_MKW_OCCGUARD"); fix = e && (*e == '1' || *e == '2') ? *e - '0' : 0;   /* 2: refuse every capture (HiZ off) */
        if (fix) {
            if (!m) m = runtime_module_base ? (uint64_t)(uintptr_t)runtime_module_base("main") : 0;
            fprintf(stderr, "[occguard] TOTK_OHOS_MKW_OCCGUARD=1: a HiZ capture whose far depth collapsed (largest |depth| < 1/10 of the "
                            "frame before's, which held >= 0.25) is refused at the readback (main+0x237f94): no occlusion that frame instead of culling the far scene\n");
        }
    }
    if (on != 1 && !fix && !dumpon) return;
    uint64_t fr = g_frame_pub;
    int logging = on == 1 && fr >= lo;
    if (on == 1 && fr > hi) { fclose(f); f = NULL; on = 2; logging = 0; fprintf(stderr, "[occlog] done at frame %llu\n", (unsigned long long)fr); }
    if (!logging && !fix && !dumpon) return;
    if (!m || totk_texcopy_caller() != 0x237f94) return;
    uint64_t t1 = *(const uint64_t *)(uintptr_t)(m + 0x37c9380);
    if (!occ_ptr(t1)) return;
    uint64_t sc = *(const uint64_t *)(uintptr_t)(t1 + 376);
    if (!occ_ptr(sc)) return;
    int32_t nv = *(const int32_t *)(uintptr_t)(sc + 328);
    uint64_t vw = *(const uint64_t *)(uintptr_t)(sc + 336), ra = *(const uint64_t *)(uintptr_t)(sc + 7760);
    if (nv <= 0 || !occ_ptr(vw) || !occ_ptr(ra)) return;
    uint32_t cnt = *(const uint32_t *)(uintptr_t)(ra + 8); uint64_t dbase = *(const uint64_t *)(uintptr_t)(ra + 16);
    if (!occ_ptr(dbase)) return;
    if ((int32_t)cnt > nv) cnt = (uint32_t)nv;
    if (cnt > 8) cnt = 8;
    for (uint32_t i = 0; i < cnt; i++) {
        uint64_t D = dbase + (uint64_t)i * 17512 + 440;
        if (*(const uint64_t *)(uintptr_t)D != m + 0x3643118) continue;
        uint8_t d18 = *(const uint8_t *)(uintptr_t)(D + 18);
        uint64_t s = D + 11176 + 144ull * d18;
        if (*(const uint64_t *)(uintptr_t)(s + 48) != (uint64_t)(uintptr_t)pp) continue;
        uint64_t x16 = *(const uint64_t *)(uintptr_t)(s + 16), base = *(const uint64_t *)(uintptr_t)(s + 24);
        if (!occ_ptr(x16) || !base) continue;
        uint64_t y = *(const uint64_t *)(uintptr_t)x16;
        if (!occ_ptr(y)) continue;
        uint64_t P = base + *(const uint32_t *)(uintptr_t)(y + 4);
        if (P & 3) continue;
        uint32_t stamp = *(const uint32_t *)(uintptr_t)(P + 5312), d20 = *(const uint32_t *)(uintptr_t)(D + 20), d8 = *(const uint32_t *)(uintptr_t)(D + 8);
        int32_t W = *(const int32_t *)(uintptr_t)(D + 13232), H = *(const int32_t *)(uintptr_t)(D + 13236);
        int nk = W > 0 && H > 0 && (int64_t)W * H <= 608 ? W * H : 0;
        /* both slots (D+11176 + 144 k), as 0x237ea0 tries the current one and then the other */
        uint64_t Pk[2] = {0, 0}; uint32_t sk[2] = {0, 0}; float bk[2] = {0, 0};
        for (int k = 0; k < 2; k++) {
            uint64_t sl = D + 11176 + 144ull * k;
            if (*(const uint64_t *)(uintptr_t)(sl + 48) != (uint64_t)(uintptr_t)pp) continue;
            uint64_t a16 = *(const uint64_t *)(uintptr_t)(sl + 16), a24 = *(const uint64_t *)(uintptr_t)(sl + 24);
            if (!occ_ptr(a16) || !a24) continue;
            uint64_t yy = *(const uint64_t *)(uintptr_t)a16;
            if (!occ_ptr(yy)) continue;
            uint64_t Q = a24 + *(const uint32_t *)(uintptr_t)(yy + 4);
            if (Q & 3) continue;
            Pk[k] = Q; sk[k] = *(const uint32_t *)(uintptr_t)(Q + 5312);
            for (int q = 0; q < nk; q++) { float bv; memcpy(&bv, (const uint8_t *)(uintptr_t)(Q + 452 + 8 * q), 4); if (isfinite(bv) && fabsf(bv) > bk[k]) bk[k] = fabsf(bv); }
        }
        int fixed = -1;
        if (dumpon && i == 0 && d20 >= 3 && nk && !od_done && fr >= 4600 && fr <= 6200) {   /* the race: the boot's collapses are not the start flicker's */
            int ac = Pk[d18 & 1] && sk[d18 & 1] == d20 - 1 ? (int)(d18 & 1) : Pk[!(d18 & 1)] && sk[!(d18 & 1)] == d20 - 2 ? (int)!(d18 & 1) : -1;
            if (ac >= 0) {
                float cu = bk[ac]; long pnow = (long)vk_present_count();
                if (od_prev >= 0.25f && cu < 0.1f) {
                    long P = od_last >= 0 ? pnow - od_last : 0;
                    if (P == 15 || P == 3) {
                        /* the next collapsed capture is read back at pnow + P and was recorded the present before: one each side */
                        vk_pass_dump_arm(pnow + P - 1, pnow + P + dumpon); od_done = 1;
                        fprintf(stderr, "[occdump] collapsed captures at presents %ld and %ld (largest depth %g): pass dump armed for %ld-%ld\n",
                                od_last, pnow, cu, pnow + P - 1, pnow + P + dumpon);
                    }
                    od_last = pnow;
                }
                od_run = cu < 0.1f ? od_run + 1 : 0;
                if (od_run == 4 && !od_done) {   /* a lasting collapse (mkw-ue-1: 50 presents in a row): the frames from the present after next */
                    vk_pass_dump_arm(pnow + 2, pnow + 2 + dumpon); od_done = 1;
                    fprintf(stderr, "[occdump] 4 collapsed captures in a row up to present %ld (largest depth %g): pass dump armed for %ld-%ld\n", pnow, cu, pnow + 2, pnow + 2 + dumpon);
                }
                od_prev = cu;
            }
        }
        if (fix && d20 && nk) {
            /* 0x237fec: the current slot when its stamp is D[20]-1; else 0x2383a4: the other one when its stamp is D[20]-2 (here
               the current slot always holds D[20]-3, so the game takes the other one every frame) */
            int acc = Pk[d18 & 1] && sk[d18 & 1] == d20 - 1 ? (int)(d18 & 1) : Pk[!(d18 & 1)] && sk[!(d18 & 1)] == d20 - 2 ? (int)!(d18 & 1) : -1;
            float cur = acc >= 0 ? bk[acc] : -1.f;
            if (acc >= 0 && i < 8) {
                if (fix == 2 || (prevmax[i] >= 0.25f && cur < prevmax[i] * 0.1f)) {
                    *(volatile uint32_t *)(uintptr_t)(Pk[acc] + 5312) = (d20 - 1 - (uint32_t)(acc != (int)(d18 & 1))) ^ 0x80000000u;
                    fixed = acc; nfix++;
                    if (nfix <= 8 && fix == 1) fprintf(stderr, "[occguard] frame %llu view %u: capture in slot %d collapsed (largest depth %g, the frame before %g): refused\n",
                                           (unsigned long long)fr, i, acc, cur, prevmax[i]);
                }
                if (fixed < 0) prevmax[i] = cur;   /* a refused capture is not the reference for the next one */
            }
        }
        ncalls++;
        if (fix && ncalls % 3000 == 0)
            fprintf(stderr, "[occguard] %llu readbacks, %llu collapsed captures refused\n", (unsigned long long)ncalls, (unsigned long long)nfix);
        if (!logging) continue;
        float bs[608]; int neg = 0, nonfin = 0, small = 0, nb = 0; uint64_t h = 1469598103934665603ull;
        const uint8_t *tx = (const uint8_t *)(uintptr_t)(P + 448);
        for (int k = 0; k < nk; k++) {
            float bv; memcpy(&bv, tx + 8 * k + 4, 4);
            for (int q = 0; q < 8; q++) { h ^= tx[8 * k + q]; h *= 1099511628211ull; }
            if (!isfinite(bv)) { nonfin++; continue; }
            if (bv < 0) neg++;
            float a = fabsf(bv); if (a < 1.f) small++;
            bs[nb++] = a;
        }
        if (nb) qsort(bs, (size_t)nb, sizeof bs[0], occ_cmp);
        double l1 = 0; const float *ma = (const float *)(uintptr_t)P, *mb = (const float *)(uintptr_t)(D + 11480);
        for (int k = 0; k < 16; k++) l1 += fabs((double)ma[k] - (double)mb[k]);
        uint64_t G = vw + (uint64_t)i * 11728 + 1552;
        float gnear, gfar; memcpy(&gnear, (const void *)(uintptr_t)(G + 1696), 4); memcpy(&gfar, (const void *)(uintptr_t)(G + 1700), 4);
        uint64_t g1 = *(const uint64_t *)(uintptr_t)(G + 1616), g2 = *(const uint64_t *)(uintptr_t)(G + 1624);
        float gmin = 0, gmax = 0; int gnf = 0; uint64_t gsum = 0;
        if (nk && occ_ptr(g1)) {
            const float *gv = (const float *)(uintptr_t)g1; int first = 1;
            for (int k = 0; k < nk; k++) { float v = gv[k]; if (!isfinite(v)) { gnf++; continue; } if (first || v < gmin) gmin = v; if (first || v > gmax) gmax = v; first = 0; }
        }
        if (nk && g2 >= 0x10000) { const uint8_t *gu = (const uint8_t *)(uintptr_t)g2; for (int k = 0; k < nk; k++) gsum += gu[k]; }
        fprintf(f, "%llu\t%llu\t%u\t%#x\t%u\t%u\t%u\t%u\t%u\t%d\t%d\t%g\t%g\t%g\t%d\t%d\t%d\t%016llx\t%g\t%#x\t%g\t%g\t%u\t%d\t%g\t%g\t%d\t%llu\t%u\t%u\t%g\t%g\t%d\n",
                (unsigned long long)fr, vk_present_count ? (unsigned long long)vk_present_count() : 0ull, i, d8,
                *(const uint8_t *)(uintptr_t)(D + 16), *(const uint8_t *)(uintptr_t)(D + 17), d18, d20, stamp, W, H,
                nb ? bs[0] : 0.f, nb ? bs[nb / 2] : 0.f, nb ? bs[nb - 1] : 0.f, neg, nonfin, small, (unsigned long long)h, l1,
                *(const uint32_t *)(uintptr_t)G, gnear, gfar, *(const uint8_t *)(uintptr_t)(G + 1704), *(const int8_t *)(uintptr_t)(G + 1754),
                gmin, gmax, gnf, (unsigned long long)gsum, sk[0], sk[1], bk[0], bk[1], fixed);
        if (fr % 60 == 0) fflush(f);
    }
}
#endif
NVN(nvnMemoryPoolInvalidateMappedRange, void, const NVNmemoryPool *p, ptrdiff_t off, size_t n) {
#if defined(TOTK_GAME_MKW)
    /* A1G_INVAL: with the lag, the GPU writes of the frame the game was told is done are translated first, unless the range
       holds timestamp reports only (TOTK_OHOS_MKW_ASYNC_INVAL, default ts) */
    nvn_a1_told_guard_range(1, off >= 0 && ((const pool_t *)p)->mem ? ((const pool_t *)p)->mem + off : NULL, off >= 0 ? n : 0);
    uint64_t ah0 = nvn_a1_hold_t0();
#endif
    int trace = totk_texcopy_on();
    uint64_t caller = trace ? totk_texcopy_caller() : 0;
    if (trace) totk_texcopy_pool("nvnMemoryPoolInvalidateMappedRange", "call", caller, (const pool_t *)p, off, n,
                                off >= 0 ? "pending" : "negative-offset");
    if (off >= 0) mtl_pool_invalidate((const pool_t *)p, (uint64_t)off, n);
#if defined(TOTK_GAME_MKW)
    mkw_rblog((const pool_t *)p, off, n);
    mkw_occlog(p);
#endif
#if defined(TOTK_GAME_MKW)
    nvn_a1_hold_pool(ah0);   /* the backend's part on this thread, its virtual core held (vk_rec_service_call) */
#endif
    if (trace) totk_texcopy_pool("nvnMemoryPoolInvalidateMappedRange", "result", caller, (const pool_t *)p, off, n,
                                off >= 0 ? "backend-returned" : "skipped-negative-offset");
}
#if defined(TOTK_GAME_MKW)
NVN(nvnBufferInvalidateMappedRange, void, const NVNbuffer *b, ptrdiff_t off, size_t n) { nvn_a1_told_guard_buffer(b, off, n); mkw_buf_inval(b, off, n); }   /* P6 A1 lag: as the pool's */
#else
NVN(nvnBufferInvalidateMappedRange, void, const NVNbuffer *b, ptrdiff_t off, size_t n) { (void)b; (void)off; (void)n; }
#endif

// ---------- Texture builder and texture queries ----------
#define CTB(b) ((const tex_builder_t *)(b))
#define CTX(t) ((const tex_t *)(t))
static void get_swizzle(const nvn_texdesc *d, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *b, NVNtextureSwizzle *a) {
    *r = (NVNtextureSwizzle)d->swizzle_r; *g = (NVNtextureSwizzle)d->swizzle_g; *b = (NVNtextureSwizzle)d->swizzle_b; *a = (NVNtextureSwizzle)d->swizzle_a;
}
NVN_NOPROTO(nvnTextureBuilderGetDevice, NVNdevice *, const NVNtextureBuilder *b) { return CTB(b)->dev; }
NVN(nvnTextureBuilderGetTarget, NVNtextureTarget, const NVNtextureBuilder *b) { return (NVNtextureTarget)CTB(b)->d.target; }
NVN(nvnTextureBuilderGetWidth, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.width; }
NVN(nvnTextureBuilderGetHeight, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.height; }
NVN(nvnTextureBuilderGetDepth, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.depth; }
NVN(nvnTextureBuilderGetLevels, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.levels; }
NVN(nvnTextureBuilderGetFormat, NVNformat, const NVNtextureBuilder *b) { return (NVNformat)CTB(b)->d.format; }
NVN(nvnTextureBuilderGetSamples, int, const NVNtextureBuilder *b) { return CTB(b)->d.samples; }
NVN(nvnTextureBuilderGetSwizzle, void, const NVNtextureBuilder *b, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *bl, NVNtextureSwizzle *a) { get_swizzle(&CTB(b)->d, r, g, bl, a); }
NVN(nvnTextureBuilderGetDepthStencilMode, NVNtextureDepthStencilMode, const NVNtextureBuilder *b) { (void)b; return NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH; }
NVN(nvnTextureBuilderGetStride, ptrdiff_t, const NVNtextureBuilder *b) { return (ptrdiff_t)CTB(b)->d.stride; }
NVN_NOPROTO(nvnTextureBuilderGetMemoryPool, const NVNmemoryPool *, const NVNtextureBuilder *b) { return (const NVNmemoryPool *)(const void *)CTB(b)->pool; }
NVN(nvnTextureBuilderGetMemoryOffset, ptrdiff_t, const NVNtextureBuilder *b) { return (ptrdiff_t)CTB(b)->off; }
NVN(nvnTextureGetTarget, NVNtextureTarget, const NVNtexture *t) { return (NVNtextureTarget)CTX(t)->d.target; }
NVN(nvnTextureGetLevels, int, const NVNtexture *t) { return (int)CTX(t)->d.levels; }
NVN(nvnTextureGetFormat, NVNformat, const NVNtexture *t) { return (NVNformat)CTX(t)->d.format; }
NVN(nvnTextureGetSamples, int, const NVNtexture *t) { return CTX(t)->d.samples; }
NVN(nvnTextureGetSwizzle, void, const NVNtexture *t, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *b, NVNtextureSwizzle *a) { get_swizzle(&CTX(t)->d, r, g, b, a); }
NVN(nvnTextureGetDepthStencilMode, NVNtextureDepthStencilMode, const NVNtexture *t) { (void)t; return NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH; }
NVN(nvnTextureGetStride, ptrdiff_t, const NVNtexture *t) { return (ptrdiff_t)CTX(t)->d.stride; }
NVN(nvnTextureGetTextureAddress, NVNtextureAddress, const NVNtexture *t) { return (NVNtextureAddress)(uintptr_t)CTX(t)->mem; }
NVN_NOPROTO(nvnTextureGetMemoryPool, const NVNmemoryPool *, const NVNtexture *t) { return (const NVNmemoryPool *)(const void *)CTX(t)->pool; }
NVN(nvnTextureGetMemoryOffset, ptrdiff_t, const NVNtexture *t) { return (ptrdiff_t)CTX(t)->off; }
NVN(nvnTextureGetDebugID, uint64_t, const NVNtexture *t) { return CTX(t)->serial; }

// ---------- Window queries ----------
#define CWIN(w) ((const win_t *)(w))
#define CWB(b) ((const win_builder_t *)(b))
NVN_NOPROTO(nvnWindowBuilderGetDevice, NVNdevice *, const NVNwindowBuilder *b) { return CWB(b)->dev; }
NVN(nvnWindowBuilderGetNativeWindow, NVNnativeWindow, const NVNwindowBuilder *b) { return (NVNnativeWindow)CWB(b)->native; }
NVN(nvnWindowBuilderGetPresentInterval, int, const NVNwindowBuilder *b) { return CWB(b)->interval; }
NVN_NOPROTO(nvnWindowBuilderGetNumTextures, int, const NVNwindowBuilder *b) { return CWB(b)->ntex; }
NVN_NOPROTO(nvnWindowBuilderGetTexture, NVNtexture *, const NVNwindowBuilder *b, int i) { return i >= 0 && i < CWB(b)->ntex ? CWB(b)->tex[i] : NULL; }
NVN(nvnWindowGetNativeWindow, NVNnativeWindow, const NVNwindow *w) { return (NVNnativeWindow)CWIN(w)->native; }
NVN(nvnWindowGetPresentInterval, int, const NVNwindow *w) { return CWIN(w)->interval; }
NVN_NOPROTO(nvnWindowGetNumTextures, int, const NVNwindow *w) { return CWIN(w)->ntex; }
NVN(nvnWindowGetCrop, void, const NVNwindow *w, NVNrectangle *r) {
    const win_t *o = CWIN(w);
    if (!o->crop[2] && !o->crop[3] && o->ntex) { *r = (NVNrectangle){0, 0, (int)CTX(o->tex[0])->d.width, (int)CTX(o->tex[0])->d.height}; return; }   // default crop: whole image
    r->x = o->crop[0]; r->y = o->crop[1]; r->width = o->crop[2]; r->height = o->crop[3];
}

// ---------- Texture views ----------
#define VW(v) ((view_t *)(v))
#define CVW(v) ((const view_t *)(v))
NVN(nvnTextureViewSetSwizzle, void, NVNtextureView *v, NVNtextureSwizzle r, NVNtextureSwizzle g, NVNtextureSwizzle b, NVNtextureSwizzle a) {
    if ((unsigned)r > 5 || (unsigned)g > 5 || (unsigned)b > 5 || (unsigned)a > 5) die("invalid NVN texture view swizzle");
    VW(v)->set_swizzle = 1; VW(v)->swz[0] = (uint8_t)r; VW(v)->swz[1] = (uint8_t)g; VW(v)->swz[2] = (uint8_t)b; VW(v)->swz[3] = (uint8_t)a;
}
// Only depth-plane sampling is implemented (same restriction as the texture builder).
#if !defined(TOTK_GAME_ZA) && !defined(GAME_NS2_EPD)   /* Z-A: hle_nvn.c keeps the mode for stencil-plane views */
NVN(nvnTextureViewSetDepthStencilMode, void, NVNtextureView *v, NVNtextureDepthStencilMode m) { (void)v; if (m != NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH) die("stencil-plane texture view sampling is not implemented"); }
#endif
NVN(nvnTextureViewGetLevels, NVNboolean, const NVNtextureView *v, int *base, int *n) { *base = CVW(v)->base_level; *n = CVW(v)->nlevels; return CVW(v)->set_levels; }
NVN(nvnTextureViewGetFormat, NVNboolean, const NVNtextureView *v, NVNformat *f) { *f = (NVNformat)CVW(v)->format; return CVW(v)->set_format; }
NVN(nvnTextureViewGetTarget, NVNboolean, const NVNtextureView *v, NVNtextureTarget *t) { *t = (NVNtextureTarget)CVW(v)->target; return CVW(v)->set_target; }
NVN(nvnTextureViewGetSwizzle, NVNboolean, const NVNtextureView *v, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *b, NVNtextureSwizzle *a) {
    const view_t *o = CVW(v);
    *r = (NVNtextureSwizzle)o->swz[0]; *g = (NVNtextureSwizzle)o->swz[1]; *b = (NVNtextureSwizzle)o->swz[2]; *a = (NVNtextureSwizzle)o->swz[3];
    return o->set_swizzle;
}
#if !defined(TOTK_GAME_ZA) && !defined(GAME_NS2_EPD)   /* Z-A: hle_nvn.c keeps the mode for stencil-plane views */
NVN(nvnTextureViewGetDepthStencilMode, NVNboolean, const NVNtextureView *v, NVNtextureDepthStencilMode *m) { (void)v; *m = NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH; return 0; }
#endif
NVN(nvnTextureViewCompare, NVNboolean, const NVNtextureView *a, const NVNtextureView *b) {
    const view_t *x = CVW(a), *y = CVW(b);
    if (x->set_levels != y->set_levels || x->set_layers != y->set_layers || x->set_format != y->set_format || x->set_target != y->set_target || x->set_swizzle != y->set_swizzle) return 0;
    if (x->set_levels && (x->base_level != y->base_level || x->nlevels != y->nlevels)) return 0;
    if (x->set_layers && (x->min_layer != y->min_layer || x->nlayers != y->nlayers)) return 0;
    if (x->set_format && x->format != y->format) return 0;
    if (x->set_target && x->target != y->target) return 0;
    return !x->set_swizzle || !memcmp(x->swz, y->swz, 4);
}


// ---------- Sampler queries ----------
#define CSB(b) (&((const samp_builder_t *)(b))->p)
#define CSP(s) (&((const samp_t *)(s))->p)
#define MSB(b) (&((samp_builder_t *)(b))->p)
static void border_from_int(samp_par *p, const int32_t *c, int is_signed) { for (int i = 0; i < 4; i++) p->border[i] = is_signed ? (float)c[i] : (float)(uint32_t)c[i]; }
NVN(nvnSamplerBuilderSetBorderColori, void, NVNsamplerBuilder *b, const int *c) { border_from_int(MSB(b), c, 1); }
NVN(nvnSamplerBuilderSetBorderColorui, void, NVNsamplerBuilder *b, const uint32_t *c) { border_from_int(MSB(b), (const int32_t *)c, 0); }
NVN_NOPROTO(nvnSamplerBuilderGetDevice, NVNdevice *, const NVNsamplerBuilder *b) { return ((const samp_builder_t *)b)->dev; }
static void lod_clamp(const samp_par *p, float *lo, float *hi) { *lo = p->lod_min; *hi = p->lod_max; }
static void compare(const samp_par *p, NVNcompareMode *m, NVNcompareFunc *f) { *m = (NVNcompareMode)p->cmp_mode; *f = (NVNcompareFunc)p->cmp_func; }
static void border_i(const samp_par *p, int *c) { for (int i = 0; i < 4; i++) c[i] = (int)p->border[i]; }
static void border_ui(const samp_par *p, uint32_t *c) { for (int i = 0; i < 4; i++) c[i] = (uint32_t)p->border[i]; }
NVN(nvnSamplerBuilderGetLodClamp, void, const NVNsamplerBuilder *b, float *lo, float *hi) { lod_clamp(CSB(b), lo, hi); }
NVN(nvnSamplerBuilderGetLodBias, float, const NVNsamplerBuilder *b) { return CSB(b)->lod_bias; }
NVN(nvnSamplerBuilderGetCompare, void, const NVNsamplerBuilder *b, NVNcompareMode *m, NVNcompareFunc *f) { compare(CSB(b), m, f); }
NVN(nvnSamplerBuilderGetBorderColor, void, const NVNsamplerBuilder *b, float *c) { memcpy(c, CSB(b)->border, 16); }
NVN(nvnSamplerBuilderGetBorderColori, void, const NVNsamplerBuilder *b, int *c) { border_i(CSB(b), c); }
NVN(nvnSamplerBuilderGetBorderColorui, void, const NVNsamplerBuilder *b, uint32_t *c) { border_ui(CSB(b), c); }
NVN(nvnSamplerBuilderGetMaxAnisotropy, float, const NVNsamplerBuilder *b) { return CSB(b)->aniso; }
NVN(nvnSamplerBuilderGetLodSnap, float, const NVNsamplerBuilder *b) { return CSB(b)->lod_snap; }
NVN(nvnSamplerGetMinMagFilter, void, const NVNsampler *s, NVNminFilter *mi, NVNmagFilter *ma) { *mi = (NVNminFilter)CSP(s)->minf; *ma = (NVNmagFilter)CSP(s)->magf; }
NVN(nvnSamplerGetWrapMode, void, const NVNsampler *s, NVNwrapMode *a, NVNwrapMode *b, NVNwrapMode *c) { *a = (NVNwrapMode)CSP(s)->ws; *b = (NVNwrapMode)CSP(s)->wt; *c = (NVNwrapMode)CSP(s)->wr; }
NVN(nvnSamplerGetLodClamp, void, const NVNsampler *s, float *lo, float *hi) { lod_clamp(CSP(s), lo, hi); }
NVN(nvnSamplerGetLodBias, float, const NVNsampler *s) { return CSP(s)->lod_bias; }
NVN(nvnSamplerGetCompare, void, const NVNsampler *s, NVNcompareMode *m, NVNcompareFunc *f) { compare(CSP(s), m, f); }
NVN(nvnSamplerGetBorderColor, void, const NVNsampler *s, float *c) { memcpy(c, CSP(s)->border, 16); }
NVN(nvnSamplerGetBorderColori, void, const NVNsampler *s, int *c) { border_i(CSP(s), c); }
NVN(nvnSamplerGetBorderColorui, void, const NVNsampler *s, uint32_t *c) { border_ui(CSP(s), c); }
NVN(nvnSamplerGetMaxAnisotropy, float, const NVNsampler *s) { return CSP(s)->aniso; }
NVN(nvnSamplerCompare, NVNboolean, const NVNsampler *a, const NVNsampler *b) { return !memcmp(CSP(a), CSP(b), sizeof(samp_par)); }
NVN(nvnSamplerGetDebugID, uint64_t, const NVNsampler *s) { return (uint64_t)(uintptr_t)s; }

// ---------- Fixed-function state objects: setters without a Metal equivalent store the value, and the
// replay reports any non-default use (nvn_mtl.m draw); getters return what was set. ----------
#define CS(T, s) ((const T *)(const void *)(s))
#define MS(T, s) ((T *)(void *)(s))
NVN(nvnColorStateSetLogicOp, void, NVNcolorState *s, NVNlogicOp op) { if ((unsigned)op > 15) die("logic op %d", (int)op); MS(color_st, s)->logic_op = op; }
NVN(nvnColorStateSetAlphaTest, void, NVNcolorState *s, NVNalphaFunc f) { if ((unsigned)f > 15) die("alpha func %d", (int)f); MS(color_st, s)->alpha_func = f; }
NVN(nvnColorStateGetBlendEnable, NVNboolean, const NVNcolorState *s, int i) { return i >= 0 && i < 8 && (CS(color_st, s)->blend_en >> i & 1); }
NVN(nvnColorStateGetLogicOp, NVNlogicOp, const NVNcolorState *s) { return (NVNlogicOp)CS(color_st, s)->logic_op; }
NVN(nvnColorStateGetAlphaTest, NVNalphaFunc, const NVNcolorState *s) { return (NVNalphaFunc)CS(color_st, s)->alpha_func; }
NVN(nvnChannelMaskStateGetChannelMask, void, const NVNchannelMaskState *s, int i, NVNboolean *r, NVNboolean *g, NVNboolean *b, NVNboolean *a) {
    uint32_t m = i >= 0 && i < 8 ? CS(chmask_st, s)->mask >> (4 * i) : 0; *r = m & 1; *g = m >> 1 & 1; *b = m >> 2 & 1; *a = m >> 3 & 1;
}
NVN(nvnBlendStateGetBlendTarget, int, const NVNblendState *s) { return (int)CS(blend_st, s)->target; }
NVN(nvnBlendStateGetBlendFunc, void, const NVNblendState *s, NVNblendFunc *sr, NVNblendFunc *dr, NVNblendFunc *sa, NVNblendFunc *da) {
    const blend_st *b = CS(blend_st, s); *sr = (NVNblendFunc)b->src_rgb; *dr = (NVNblendFunc)b->dst_rgb; *sa = (NVNblendFunc)b->src_a; *da = (NVNblendFunc)b->dst_a;
}
NVN(nvnBlendStateGetBlendEquation, void, const NVNblendState *s, NVNblendEquation *rgb, NVNblendEquation *a) { *rgb = (NVNblendEquation)CS(blend_st, s)->eq_rgb; *a = (NVNblendEquation)CS(blend_st, s)->eq_a; }
NVN(nvnBlendStateSetAdvancedMode, void, NVNblendState *s, NVNblendAdvancedMode m) { (void)s; if (m) die("advanced blend mode %d not implemented", (int)m); }
NVN(nvnBlendStateSetAdvancedOverlap, void, NVNblendState *s, NVNblendAdvancedOverlap o) { (void)s; (void)o; }   /* only meaningful with an advanced mode */
NVN(nvnBlendStateSetAdvancedPremultipliedSrc, void, NVNblendState *s, uint32_t v) { (void)s; (void)v; }
NVN(nvnBlendStateSetAdvancedNormalizedDst, void, NVNblendState *s, uint32_t v) { (void)s; (void)v; }
NVN(nvnMultisampleStateGetMultisampleEnable, NVNboolean, const NVNmultisampleState *s) { return CS(ms_st, s)->enable; }
NVN(nvnMultisampleStateGetSamples, int, const NVNmultisampleState *s) { return CS(ms_st, s)->samples; }
NVN(nvnMultisampleStateGetAlphaToCoverageEnable, NVNboolean, const NVNmultisampleState *s) { return CS(ms_st, s)->a2c; }
NVN(nvnMultisampleStateGetRasterSamples, int, NVNmultisampleState *s) { return CS(ms_st, s)->raster_samples; }
NVN(nvnMultisampleStateSetRasterSamples, void, NVNmultisampleState *s, int n) { if (n < 0 || n > 16) die("raster samples %d", n); MS(ms_st, s)->raster_samples = (uint8_t)n; }
NVN(nvnMultisampleStateSetAlphaToCoverageDither, void, NVNmultisampleState *s, uint32_t e) { MS(ms_st, s)->a2c_dither = (e & 0xff) != 0; }
NVN(nvnPolygonStateGetCullFace, NVNface, const NVNpolygonState *s) { return (NVNface)CS(poly_st, s)->cull; }
NVN(nvnPolygonStateGetFrontFace, NVNfrontFace, const NVNpolygonState *s) { return (NVNfrontFace)CS(poly_st, s)->front; }
NVN(nvnPolygonStateGetPolygonMode, NVNpolygonMode, const NVNpolygonState *s) { return (NVNpolygonMode)CS(poly_st, s)->mode; }
NVN(nvnPolygonStateGetPolygonOffsetEnables, NVNpolygonOffsetEnable, const NVNpolygonState *s) { return (NVNpolygonOffsetEnable)CS(poly_st, s)->offset_en; }
NVN(nvnDepthStencilStateGetDepthTestEnable, NVNboolean, const NVNdepthStencilState *s) { return CS(ds_st, s)->dt; }
NVN(nvnDepthStencilStateGetDepthWriteEnable, NVNboolean, const NVNdepthStencilState *s) { return CS(ds_st, s)->dw; }
NVN(nvnDepthStencilStateGetDepthFunc, NVNdepthFunc, const NVNdepthStencilState *s) { return (NVNdepthFunc)CS(ds_st, s)->df; }
NVN(nvnDepthStencilStateGetStencilTestEnable, NVNboolean, const NVNdepthStencilState *s) { return CS(ds_st, s)->st; }
NVN(nvnDepthStencilStateGetStencilFunc, NVNstencilFunc, const NVNdepthStencilState *s, NVNface f) { return (NVNstencilFunc)(f == NVN_FACE_BACK ? CS(ds_st, s)->sf_b : CS(ds_st, s)->sf_f); }
NVN(nvnDepthStencilStateGetStencilOp, void, const NVNdepthStencilState *s, NVNface f, NVNstencilOp *fail, NVNstencilOp *zf, NVNstencilOp *zp) {
    const ds_st *d = CS(ds_st, s); int back = f == NVN_FACE_BACK;
    *fail = (NVNstencilOp)(back ? d->fail_b : d->fail_f); *zf = (NVNstencilOp)(back ? d->zfail_b : d->zfail_f); *zp = (NVNstencilOp)(back ? d->zpass_b : d->zpass_f);
}
NVN(nvnVertexAttribStateGetFormat, void, const NVNvertexAttribState *s, NVNformat *f, ptrdiff_t *off) { *f = (NVNformat)CS(va_st, s)->fmt; *off = (ptrdiff_t)CS(va_st, s)->offset; }
NVN(nvnVertexAttribStateGetStreamIndex, int, const NVNvertexAttribState *s) { return (int)CS(va_st, s)->stream; }
NVN(nvnVertexStreamStateGetStride, ptrdiff_t, const NVNvertexStreamState *s) { return (ptrdiff_t)CS(vs_st, s)->stride; }
NVN(nvnVertexStreamStateGetDivisor, int, const NVNvertexStreamState *s) { return (int)CS(vs_st, s)->divisor; }

// ---------- Rasterisation state without a Metal equivalent: lines are 1 pixel wide and point size comes from
// the vertex shader on Metal. Non-default values are reported once (the drawing proceeds without them). ----------
NVN(nvnCommandBufferSetLineWidth, void, NVNcommandBuffer *c, float w) {
    (void)c; if (w != 1.0f) { static int once; if (!once++) LOG("【红】SetLineWidth %g: Metal draws 1-pixel lines", w); }
}
NVN(nvnCommandBufferSetPointSize, void, NVNcommandBuffer *c, float sz) {
    (void)c; if (sz != 1.0f) { static int once; if (!once++) LOG("【红】SetPointSize %g: Metal takes point size from the vertex shader", sz); }
}

// ---------- Entry points outside main's name table (NVN 55 inline fast-path fallbacks and newer queries) ----------
// The *Deferred binds are what the inline fast paths call when the command write pointer has no room
// (always, see cmd_t.inline_cur). Texture / image / separate handle binds read the game's handle array at submit,
// as the original driver does (hle_nvn.c nvn_bind_handles_deferred); buffer ranges still bind at record time.
#define CALL_SLOT(name) ((NVNT_##name)nvn_slot_fn(#name))
void *nvn_slot_fn(const char *name);
void nvn_bind_handles_deferred(NVNcommandBuffer *c, int op, int st, int first, int n, const uint64_t *h, size_t hw_bytes);
NVN_EXTRA(nvnCommandBufferBindTexturesDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNtextureHandle *h) { nvn_bind_handles_deferred(c, OP_BIND_TEX, st, first, n, (const uint64_t *)h, 0); }
NVN_EXTRA(nvnCommandBufferBindUniformBuffersDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *r) { static int once; if (!once++) LOG("[nvn] BindUniformBuffersDeferred 首次调用（缓冲范围仍按录制时绑定）"); CALL_SLOT(nvnCommandBufferBindUniformBuffers)(c, st, first, n, r); }
NVN_EXTRA(nvnCommandBufferBindStorageBuffersDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *r) { static int once; if (!once++) LOG("[nvn] BindStorageBuffersDeferred 首次调用（缓冲范围仍按录制时绑定）"); CALL_SLOT(nvnCommandBufferBindStorageBuffers)(c, st, first, n, r); }
NVN_EXTRA(nvnCommandBufferBindImagesDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNimageHandle *h) { nvn_bind_handles_deferred(c, OP_BIND_IMG, st, first, n, (const uint64_t *)h, 16 + 8 * (size_t)n); }
NVN_EXTRA(nvnCommandBufferBindSeparateTexturesDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateTextureHandle *h) { nvn_bind_handles_deferred(c, OP_BIND_TEX, st, first, n, (const uint64_t *)h, 16 + 8 * (size_t)n); }
NVN_EXTRA(nvnCommandBufferBindSeparateSamplersDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateSamplerHandle *h) { nvn_bind_handles_deferred(c, OP_BIND_SAMP, st, first, n, (const uint64_t *)h, 16 + 8 * (size_t)n); }
/* Memory callbacks are never needed: records live in host memory (hle_nvn.c cmd_reserve). */
NVN_EXTRA(nvnCommandBufferSetControlMemoryCallbackEnabled, void, NVNcommandBuffer *c, NVNboolean e) { (void)c; (void)e; }
NVN_NOPROTO(nvnCommandBufferSetCommandMemoryCallbackEnabled, void, NVNcommandBuffer *c, NVNboolean e) { (void)c; (void)e; }
/* Tiled-cache subtile size, ZCull compression and debug checkpoints are hardware tuning / debugging hints. */
NVN_EXTRA(nvnCommandBufferOverrideSubtileSize, void, NVNcommandBuffer *c) { (void)c; }
NVN_EXTRA(nvnCommandBufferSetZCullZF32CompressionEnable, void, NVNcommandBuffer *c, NVNboolean e) { (void)c; (void)e; }
NVN_EXTRA(nvnDeviceSetAutomaticCheckpointsMask, void, NVNdevice *d, uint32_t m) { (void)d; (void)m; }
/* NVN default provoking vertex is the last vertex (GL convention); Metal uses the first. Only the default is accepted. */
NVN_EXTRA(nvnCommandBufferSetProvokingVertexMode, void, NVNcommandBuffer *c, int mode) {
    (void)c; if (mode != 0) { static int once; if (!once++) LOG("【红】SetProvokingVertexMode %d: provoking-vertex conversion not implemented", mode); }
}
NVN_EXTRA(nvnTextureBuilderGetViewOffset, ptrdiff_t, const NVNtextureBuilder *b, const NVNtextureView *v) {
    const tex_builder_t *o = CTB(b); const view_t *w = CVW(v);
    if (!w) return 0;
    nvn_texlayout L; nvn_tex_layout(&o->d, &L);
    uint64_t off = w->set_levels ? nvn_tex_level_offset(&o->d, w->base_level) : 0;
    if (w->set_layers) off += (uint64_t)w->min_layer * L.layer_size;
    return (ptrdiff_t)off;
}
NVN_EXTRA(nvnProgramGetSubtileSize, void, const NVNprogram *p) { (void)p; die("nvnProgramGetSubtileSize: signature not identified"); }

// ---------- ZCull (Tegra depth-cull cache): no Metal equivalent; zero storage is needed and save/restore have nothing to move ----------
NVN(nvnTextureBuilderGetZCullStorageSize, size_t, const NVNtextureBuilder *b) { (void)b; return 0; }
NVN(nvnTextureGetZCullStorageSize, size_t, const NVNtexture *t) { (void)t; return 0; }
NVN(nvnCommandBufferSaveZCullData, void, NVNcommandBuffer *c, NVNbufferAddress a, size_t n) { (void)c; (void)a; (void)n; }
NVN(nvnCommandBufferRestoreZCullData, void, NVNcommandBuffer *c, NVNbufferAddress a, size_t n) { (void)c; (void)a; (void)n; }

// ---------- Tegra tiled-cache and rasterisation hints ----------
NVN(nvnCommandBufferSetTiledCacheAction, void, NVNcommandBuffer *c, NVNtiledCacheAction a) { (void)c; (void)a; }        /* tiled-cache flush/enable hint */
NVN(nvnCommandBufferSetTiledCacheTileSize, void, NVNcommandBuffer *c, int w, int h) { (void)c; (void)w; (void)h; }
NVN(nvnCommandBufferSetSubpixelPrecisionBias, void, NVNcommandBuffer *c, int x, int y) { (void)c; (void)x; (void)y; }
NVN(nvnCommandBufferDiscardColor, void, NVNcommandBuffer *c, int i) { (void)c; (void)i; }          /* contents become undefined: keeping them is valid */
NVN(nvnCommandBufferDiscardDepthStencil, void, NVNcommandBuffer *c) { (void)c; }
NVN(nvnCommandBufferSetConservativeRasterEnable, void, NVNcommandBuffer *c, uint32_t e) {
    (void)c; if (e & 0xff) { static int once; if (!once++) LOG("【红】conservative rasterisation requested: not available on Metal (drawn normally)"); }
}
NVN(nvnCommandBufferSetConservativeRasterDilate, void, NVNcommandBuffer *c, float d) { (void)c; (void)d; }
NVN(nvnCommandBufferSetSampleMask, void, NVNcommandBuffer *c, int m) {
    (void)c; if ((m & 0xffff) != 0xffff) { static int once; if (!once++) LOG("【红】SetSampleMask %#x: fixed-function sample mask not applied", m); }
}
/* Metal always restarts strips at the all-ones index; other restart indices are reported. */
NVN(nvnCommandBufferSetPrimitiveRestart, void, NVNcommandBuffer *c, uint32_t e, int index) {
    (void)c; if ((e & 0xff) && index != -1 && index != 0xffff) { static int once; if (!once++) LOG("【红】SetPrimitiveRestart index %#x: Metal restarts only at the all-ones index", index); }
}
/* Metal has no depth-bounds test. Disabling is exact; an enabled range is drawn without the test and reported. */
NVN(nvnCommandBufferSetDepthBounds, void, NVNcommandBuffer *c, uint32_t e, float lo, float hi) {
    (void)c; if ((e & 0xff) && (lo > 0.0f || hi < 1.0f)) { static int once; if (!once++) LOG("【红】SetDepthBounds [%g, %g]: depth-bounds test not available on Metal (fragments outside the range are kept)", lo, hi); }
}
