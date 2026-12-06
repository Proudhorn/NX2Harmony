/* T13.6 (SW5 P1b): the walker's side of the quad expansion, as it is in vk_draw.c. run_p1b.py lifts, from the staged
   overlay vk_draw.c, the SW5 block before record_buffers (g_qx, the [quad] counters and line, quad_xp_same_submission,
   quad_xp_fill, quad_xp_emit), quad_xp_draw, and draw()'s SW5 hook (as draw_sw5: the hook, then draw_body as the rest of
   draw()), into qx_walk_lifted.inc, and checks on the text that the hook comes before draw()'s draw_body and that
   record_buffers / draw_buffers hand g_qx.on draws to quad_xp_fill / quad_xp_emit. Every case goes in through draw_sw5,
   so the hook is proved by what is drawn. This file is the rest of the walker as stubs around them, on the fake Vulkan
   of t_quad_xp_fake.h:
     - mdi_buffers: the records at guest addresses of one pool (fake buffer at QX_POOL), planned by the real vk_mdi.h
       vk_mdi_plan_make as mdi_buffers plans them (a GPU count, a count read on the CPU, one record), -1 outside the pool;
     - draw_body: the draw's path through draw_inner: a draw of primitive 7 is "indexed quads not drawn"; any other opens
       the pass and is recorded either the walker's way (draw_buffers: quad_xp_emit) or the recorder's (record_buffers:
       quad_xp_fill, then vk_record.c's indexed branch: the packet's index buffer, vk_mdi_emit of d->mdi);
     - the pass, the chunk boundary, the barriers, the transient arena, the descriptor sets: logged in order;
     - TOTK_VK_PASS_DUMP's pd_note / pd_sb_add: what quad_xp_draw saves.
   Each case: a DrawArraysIndirect / MultiDrawArraysIndirectCount of quads goes through quad_xp_draw; what the fake GPU
   draws ((instance, vertex) through the shared quad index buffer) must be the quads the records ask for
   ({count, instances, first, base instance}, counts not a multiple of 4 and 0 among them), the dispatch must come after
   the pass ended and between two barriers, the compute set cache must be cleared, a chunk boundary must come before the
   conversion, and a draw recorded in another submission than its conversion must be skipped, not drawn; a plan the
   conversion refuses takes no transient; with the pass dump on, the game's records and count are saved; a triangle
   DrawArraysIndirect and an indexed quad DrawElementsIndirect are not converted.
     t_quad_xp_walk            the cases above
     t_quad_xp_walk off        with TOTK_OHOS_QUAD_XP=0: no conversion, the draws reach draw_inner as quads (not drawn) */
#include <vulkan/vulkan.h>
#include "t_quad_xp_fake.h"
#include "vk_mdi.h"
#include "vk_quad_xp.h"
#include "nvn_obj.h"
#include "selftest.h"
#include <stdarg.h>

/* ---------- the walker around the lifted code ---------- */
#define LOGV(...) do { if (getenv("QX_VERBOSE")) { printf("    log: "); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define RED(n, ...) do { g_red++; if (getenv("QX_VERBOSE")) { printf("    red: "); printf(__VA_ARGS__); printf("\n"); } } while (0)
static unsigned g_red;
static uint64_t g_stat_skips[16], g_present_n, g_serial = 1, g_chunk_draws, g_split_reopen; static int g_split_submit;
static long g_chunk_limit;
static uint64_t host_now_ns(void) { static uint64_t t; return t += 1000000; }
static uint64_t vk_submit_serial(void) { return g_serial; }
static struct { const void *prog; int render_disabled, raster_discard; struct { int cull; } poly; } S;
static struct { int open; } R;
static struct { VkDevice dev; struct { VkPhysicalDeviceLimits limits; } props; } V;
enum { VK_PASS_END_COMPUTE = 7 };
static char g_log[64][24]; static int g_nlog;
static void note(const char *what) { if (g_nlog < 64) snprintf(g_log[g_nlog++], sizeof g_log[0], "%s", what); }
static void vk_end_rendering_at(int reason, uint32_t detail) { (void)reason; (void)detail; if (R.open) note("end"); R.open = 0; FK.pass_open = 0; }
static long vk_frame_chunk_limit(void) { return g_chunk_limit; }
static int mesh_run_pending(void) { return 0; }
static void vk_submit_chunk(void) { note("chunk"); g_serial++; }
static int vk_lag_uniform_private(void) { return 0; }
static void vk_ub_flush(void) {}
static unsigned g_touch; static void vk_ub_touch(uint64_t a, uint64_t n) { (void)a; (void)n; g_touch++; }
/* the pool: guest addresses QX_POOL.. map to the fake buffer g_pool */
enum { QX_POOL = 0x10000000, QX_POOL_BYTES = 1 << 16 };
static VkBuffer g_pool, g_arena, g_quad_ib; static uint32_t g_quad_max; static VkDeviceSize g_arena_used;
static int g_mode = VK_MDI_GPU, g_has_multi = 1;
typedef struct { VkBuffer buffer; uint64_t offset; VkIndexType type; } mdi_ib;
static int mdi_buffers(const p_draw_idx *di, const void *spans, vk_mdi_cmd *c, mdi_ib *ib) {   /* vk_draw.c mdi_buffers, for arrays */
    (void)spans; memset(c, 0, sizeof *c); memset(ib, 0, sizeof *ib);
    if (di->itype != NVN_MDI_ARRAYS) { CHECK(0, "mdi_buffers: not an arrays draw (itype %d)", di->itype); return -1; }
    int multi = di->cnt != 0;
    if (di->ind < QX_POOL || di->ind + 16 > QX_POOL + QX_POOL_BYTES) return -1;   /* not in a memory pool */
    uint64_t ro = di->ind - QX_POOL, room = QX_POOL_BYTES - ro, co = multi ? di->cnt - QX_POOL : 0;
    int gpu = multi && g_mode == VK_MDI_GPU;
    vk_mdi_plan p = vk_mdi_plan_make(0, multi ? di->mdi_stride : 0, multi ? di->mdi_max : 1, ro, room, gpu, co, 0);
    if (p.why) return -1;
    c->records = g_pool; c->records_offset = ro; c->stride = p.stride; c->indexed = 0; c->multi = (uint8_t)g_has_multi;
    if (!multi) c->draws = 1;
    else if (gpu) { c->count = g_pool; c->count_offset = co; c->draws = p.max; }
    else { uint32_t n; memcpy(&n, g_pool->p + co, 4); c->draws = n < p.max ? n : p.max; if (!c->draws) { memset(c, 0, sizeof *c); return 0; } }
    return 1;
}
static void quad_indices(uint32_t quads) { if (quads > g_quad_max) CHECK(0, "quad_indices(%u): the fake index buffer holds %u", quads, g_quad_max); }
static void *vk_transient(size_t size, size_t align, VkBuffer *buf, VkDeviceSize *off) {
    VkDeviceSize at = (g_arena_used + align - 1) / align * align;
    if (at + size > g_arena->size) { CHECK(0, "fake arena full"); at = 0; }
    g_arena_used = at + size; *buf = g_arena; *off = at; return g_arena->p + at;
}
static VkCommandBuffer vk_cb(void) { return (VkCommandBuffer)(uintptr_t)1; }
static VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l) { (void)l; static struct VkDescriptorSet_T sets[256]; static unsigned n; VkDescriptorSet s = &sets[n++ % 256]; memset(s, 0, sizeof *s); return s; }
static unsigned g_barriers; static void vk_barrier_all(VkCommandBuffer cb) { (void)cb; g_barriers++; note(FK.dispatches ? "barrier+" : "barrier"); }   /* "barrier+": after a dispatch */
static struct { uint64_t sub; VkPipelineLayout layout; VkDescriptorSet set; } g_bound_set[2][6];
static VkPipeline g_bound_pipe;
#define VK_REC_DO(category, ...) do { __VA_ARGS__; } while (0)
#define DC_IB_FORGET() ((void)0)
#define totk_ft_count(k, n) ((void)0)
typedef struct {   /* vk_record.h vk_record_draw: the fields quad_xp_fill writes and vk_record.c's indexed branch reads */
    VkBuffer index; VkDeviceSize index_offset; VkIndexType index_type; uint64_t index_address; int32_t vertex_offset;
    VkBuffer indirect; VkDeviceSize indirect_offset; vk_mdi_cmd mdi;
} vk_record_draw;
static int g_recorder, g_chunk_at_open, g_quads_not_drawn, g_draws_seen;
static int quad_xp_fill(vk_record_draw *d); static int quad_xp_emit(VkCommandBuffer cb);
static struct { int active; } PD;   /* TOTK_VK_PASS_DUMP (vk_draw.c): the notes and the guest ranges saved */
static unsigned g_pd_notes; static struct { uint64_t addr, size; } g_pd_sb[8]; static int g_pd_nsb;
static void pd_note(const char *line, int n) { (void)line; if (n > 0) g_pd_notes++; }
static void pd_sb_add(uint64_t addr, uint64_t size) { if (addr && g_pd_nsb < 8) { g_pd_sb[g_pd_nsb].addr = addr; g_pd_sb[g_pd_nsb].size = size; g_pd_nsb++; } }
static void vk_walker_keep(void) {}
static void draw_body(const p_draw *dw, const p_draw_idx *di);
#include "qx_walk_lifted.inc"
/* draw_inner: the state checks, primitive 7 refused, the pass opened, then draw_buffers / record_buffers */
static void draw_body(const p_draw *dw, const p_draw_idx *di) {
    g_draws_seen++;
    if (!S.prog || S.render_disabled || S.raster_discard || S.poly.cull == NVN_FACE_FRONT_AND_BACK) { note("state-skip"); return; }
    int prim = dw ? dw->prim : di->prim;
    if (di && prim == 7) { g_quads_not_drawn++; note("quads-not-drawn"); return; }
    if (!g_qx.on) { note("plain-draw"); return; }   /* another indirect draw: the MDI replay's (not this test's) */
    CHECK(di && !dw && di->prim == 4 && di->itype == 2 && di->count == 1 && di->instances == 1 && !di->cnt, "the expanded draw's record: prim %d itype %d count %d", di ? di->prim : -1, di ? di->itype : -9, di ? di->count : -1);
    if (g_chunk_at_open) vk_submit_chunk();   /* begin_rendering takes a chunk boundary (TOTK_VK_SPLIT_PASS_DRAWS): another submission */
    R.open = 1; FK.pass_open = 1; note("open");
    VkCommandBuffer cb = vk_cb();
    if (g_recorder) {   /* record_buffers -> the worker (vk_record.c): index buffer, then d->mdi */
        vk_record_draw d; memset(&d, 0, sizeof d);
        CHECK(g_qx.on, "record_buffers: g_qx.on not set for the expanded draw");
        if (!g_qx.on || !quad_xp_fill(&d)) { note("skipped"); return; }
        CHECK(d.index && !d.index_address && d.index_type == VK_INDEX_TYPE_UINT32 && d.mdi.records && d.mdi.indexed, "the packet: index %p mdi %p indexed %u", (void *)d.index, (void *)d.mdi.records, d.mdi.indexed);
        vkCmdBindIndexBuffer(cb, d.index, d.index_offset, d.index_type);
        if (d.mdi.records) vk_mdi_emit(cb, &d.mdi); else if (d.indirect) vkCmdDrawIndexedIndirect(cb, d.indirect, d.indirect_offset, 1, 20);
    } else {
        CHECK(g_qx.on, "draw_buffers: g_qx.on not set for the expanded draw");
        if (!g_qx.on || !quad_xp_emit(cb)) { note("skipped"); return; }
    }
    note("draw");
}

/* ---------- cases ---------- */
enum { Q = 400 };
static void put(const uint32_t (*rec)[4], uint32_t n, uint64_t off, uint32_t stride) {
    memset(g_pool->p, 0x33, g_pool->size);
    for (uint32_t d = 0; d < n; d++) memcpy(g_pool->p + off + (uint64_t)d * stride, rec[d], 16);
}
static void reset(void) {
    fake_reset_draws(); FK.rule_breaks = 0; FK.dispatches = 0; g_nlog = 0; g_barriers = 0; g_red = 0; g_draws_seen = 0; g_quads_not_drawn = 0;
    g_pd_notes = 0; g_pd_nsb = 0;
    memset(g_bound_set, 0x5a, sizeof g_bound_set); g_bound_pipe = (VkPipeline)(uintptr_t)7; g_arena_used = 64;
    memset(g_stat_skips, 0, sizeof g_stat_skips);
}
static int order_is(const char *const *want, int n) {
    if (g_nlog != n) return 0;
    for (int i = 0; i < n; i++) if (strcmp(g_log[i], want[i])) return 0;
    return 1;
}
static void show_log(const char *what) { fprintf(stderr, "    %s: log", what); for (int i = 0; i < g_nlog; i++) fprintf(stderr, " %s", g_log[i]); fputc('\n', stderr); }
/* one call: mode 0 DrawArraysIndirect (one record), 1 a GPU count, 2 a CPU count; expect: draws as the records ask */
static void walk(const char *what, const uint32_t (*rec)[4], uint32_t n, uint64_t off, uint32_t stride, int mode, uint32_t count, int pass_open) {
    put(rec, n, off, stride);
    memcpy(g_pool->p + 0x8000, &count, 4);
    reset(); R.open = pass_open; FK.pass_open = pass_open;
    g_mode = mode == 2 ? VK_MDI_CPU : VK_MDI_GPU;
    p_draw_idx di; int ok = nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, QX_POOL + off, mode != 0, mode ? QX_POOL + 0x8000 : 0, n, mode ? stride : 0);
    CHECK(ok == 1, "%s: nvn_mdi_rec %d", what, ok);
    uint64_t splits0 = g_qx_stat.splits;
    draw_sw5(NULL, &di);
    uint32_t ndraw = mode == 0 ? 1 : count < n ? count : n;
    static fake_vtx want[1 << 20]; size_t nw = fake_expect(want, sizeof want / sizeof want[0], rec, ndraw, Q);
    int drawn = !(mode == 2 && !ndraw);
    CHECK(!FK.rule_breaks, "%s: %u breaches of Vulkan's rules (last: %s)", what, FK.rule_breaks, FK.last_rule);
    CHECK(FK.dispatches == (unsigned)drawn, "%s: %u dispatches", what, FK.dispatches);
    CHECK(FK.ndrawn == nw && !FK.too_many && !FK.draws_arrays, "%s: %zu vertices drawn, %zu expected (arrays draws %u)", what, FK.ndrawn, nw, FK.draws_arrays);
    for (size_t i = 0, bad = 0; i < FK.ndrawn && i < nw; i++) if (FK.drawn[i].instance != want[i].instance || FK.drawn[i].vertex != want[i].vertex) {
        if (bad++ < 3) CHECK(0, "%s: vertex %zu (instance %u, vertex %u), expected (%u, %u)", what, i, FK.drawn[i].instance, FK.drawn[i].vertex, want[i].instance, want[i].vertex);
    }
    if (drawn) {
        static const char *const open_order[] = {"end", "barrier", "barrier+", "open", "draw"}, *const closed_order[] = {"barrier", "barrier+", "open", "draw"};
        int good = pass_open ? order_is(open_order, 5) : order_is(closed_order, 4);
        CHECK(good, "%s: not end, barrier, (dispatch), barrier, open, draw", what); if (!good) show_log(what);
        CHECK(g_qx_stat.splits == splits0 + (uint64_t)pass_open, "%s: splits %llu", what, (unsigned long long)g_qx_stat.splits);
        int cleared = 1; for (int s = 0; s < 6; s++) if (g_bound_set[1][s].sub || g_bound_set[1][s].set) cleared = 0;
        CHECK(cleared && !g_bound_pipe, "%s: the compute bind point's set cache or the bound pipeline not forgotten", what);
        CHECK(g_bound_set[0][0].sub == 0x5a5a5a5a5a5a5a5aull, "%s: the graphics set cache touched", what);
    }
    CHECK(!g_qx.on, "%s: g_qx.on left set", what);
}
int main(int argc, char **argv) {
    int off_mode = argc > 1 && !strcmp(argv[1], "off");
    g_pool = fake_buf(QX_POOL_BYTES); g_arena = fake_buf(1 << 20); g_quad_ib = fake_quad_ib(Q); g_quad_max = Q;
    V.dev = (VkDevice)(uintptr_t)1; V.props.limits.minStorageBufferOffsetAlignment = 64; V.props.limits.maxStorageBufferRange = 1u << 27;
    FK.storage_align = 64;
    S.prog = (const void *)1; S.poly.cull = NVN_FACE_NONE;
    static const uint32_t r[][4] = {{4, 1, 0, 0}, {5, 2, 3, 1}, {0, 1, 0, 0}, {3, 1, 9, 0}, {7, 3, 100, 2}, {13, 1, 37, 0}, {64, 2, 4, 3}, {22, 0, 0, 0},
                                    {1601, 1, 0, 9}, {9, 1, 1, 0x10000}};
    uint32_t n = sizeof r / sizeof r[0];
    char what[96];
    if (off_mode) {
        item_begin();
        for (uint32_t i = 0; i < n; i++) {
            put(&r[i], 1, 0x100, 16); reset(); R.open = 1;
            p_draw_idx di; (void)nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, QX_POOL + 0x100, 0, 0, 1, 0);
            draw_sw5(NULL, &di);
            CHECK(!FK.dispatches && !FK.ndrawn && g_quads_not_drawn == 1 && R.open, "TOTK_OHOS_QUAD_XP=0, record %u: dispatches %u drawn %zu not-drawn %d pass %d", i, FK.dispatches, FK.ndrawn, g_quads_not_drawn, R.open);
        }
        item_end("T13.6off", "TOTK_OHOS_QUAD_XP=0: no conversion, the pass left open, the quads reach draw_inner and are not drawn (as before)");
        return finish();
    }
    for (g_recorder = 0; g_recorder < 2; g_recorder++) {
        item_begin();
        for (uint32_t i = 0; i < n; i++) for (int open = 0; open < 2; open++) {
            snprintf(what, sizeof what, "%s, one record {%u,%u,%u,%u}, pass %s", g_recorder ? "recorder" : "walker", r[i][0], r[i][1], r[i][2], r[i][3], open ? "open" : "closed");
            walk(what, &r[i], 1, 0x104 + 4 * (uint64_t)i, 16, 0, 0, open);
        }
        for (int mode = 1; mode <= 2; mode++) for (uint32_t count = 0; count <= n + 1; count++) {
            snprintf(what, sizeof what, "%s, %u records, %s %u", g_recorder ? "recorder" : "walker", n, mode == 1 ? "GPU count" : "CPU count", count);
            walk(what, r, n, 0x204, 20, mode, count, (int)(count & 1));
        }
        item_end(g_recorder ? "T13.6b" : "T13.6a", g_recorder ? "quad_xp_draw through the recorder's packet (quad_xp_fill, vk_record.c's indexed branch): the quads the records ask for, in order"
                                                              : "quad_xp_draw through the walker's command buffer (quad_xp_emit): the quads the records ask for, after the pass ended, between barriers");
    }
    g_recorder = 0;
    item_begin();
    {   /* a chunk boundary due: taken before the conversion, the draw in the conversion's submission */
        put(&r[4], 1, 0x100, 16); reset(); R.open = 1; g_chunk_limit = 5; g_chunk_draws = 9;
        p_draw_idx di; (void)nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, QX_POOL + 0x100, 0, 0, 1, 0);
        uint64_t s0 = g_serial; draw_sw5(NULL, &di);
        static const char *const order[] = {"end", "chunk", "barrier", "barrier+", "open", "draw"};
        CHECK(order_is(order, 6) && g_serial == s0 + 1 && !g_chunk_draws && FK.ndrawn == 6 * 3, "chunk first: serial %llu, drawn %zu", (unsigned long long)g_serial, FK.ndrawn);
        if (!order_is(order, 6)) show_log("chunk first");
        g_chunk_limit = 0;
    }
    {   /* the pass start takes a boundary after the conversion (not expected): the draw is skipped, not drawn from another submission's arena */
        put(&r[4], 1, 0x100, 16); reset(); R.open = 0; g_chunk_at_open = 1;
        p_draw_idx di; (void)nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, QX_POOL + 0x100, 0, 0, 1, 0);
        uint64_t skip0 = g_qx_stat.skip_sub; draw_sw5(NULL, &di);
        CHECK(!FK.ndrawn && g_qx_stat.skip_sub == skip0 + 1 && g_stat_skips[8] == 1 && g_red, "another submission: drawn %zu, skip_sub %llu", FK.ndrawn, (unsigned long long)g_qx_stat.skip_sub);
        g_chunk_at_open = 0;
    }
    {   /* records outside the pools: skipped, counted, no conversion */
        reset(); R.open = 1;
        p_draw_idx di; (void)nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, 0x20000000, 0, 0, 1, 0);
        draw_sw5(NULL, &di);
        CHECK(!FK.dispatches && !FK.ndrawn && g_stat_skips[8] == 1, "records in no pool: dispatches %u", FK.dispatches);
    }
    {   /* no program: draw_inner's state check, no conversion and the pass left as it was */
        put(&r[0], 1, 0x100, 16); reset(); R.open = 1; S.prog = NULL;
        p_draw_idx di; (void)nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, QX_POOL + 0x100, 0, 0, 1, 0);
        draw_sw5(NULL, &di);
        CHECK(!FK.dispatches && !FK.ndrawn && R.open && g_nlog == 1 && !strcmp(g_log[0], "state-skip"), "no program: dispatches %u pass %d", FK.dispatches, R.open);
        S.prog = (const void *)1;
    }
    {   /* misaligned arguments' alignment: a records offset only 4-aligned under storage alignment 256 */
        V.props.limits.minStorageBufferOffsetAlignment = 256; FK.storage_align = 256;
        walk("storage alignment 256, records at 0x1f4", &r[6], 1, 0x1f4, 16, 0, 0, 1);
        V.props.limits.minStorageBufferOffsetAlignment = 64; FK.storage_align = 64;
    }
    {   /* a plan the conversion refuses (records past maxStorageBufferRange) takes no transient and draws nothing */
        put(r, n, 0x204, 20); reset(); R.open = 1; V.props.limits.maxStorageBufferRange = 64; g_mode = VK_MDI_GPU;
        p_draw_idx di; (void)nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, QX_POOL + 0x204, 1, QX_POOL + 0x8000, n, 20);
        uint64_t plan0 = g_qx_stat.skip_plan; VkDeviceSize used0 = g_arena_used; draw_sw5(NULL, &di);
        CHECK(g_qx_stat.skip_plan == plan0 + 1 && g_arena_used == used0 && !FK.dispatches && !FK.ndrawn && g_stat_skips[8] == 1,
              "refused plan: skip_plan %llu, arena %llu -> %llu, dispatches %u", (unsigned long long)(g_qx_stat.skip_plan - plan0), (unsigned long long)used0, (unsigned long long)g_arena_used, FK.dispatches);
        V.props.limits.maxStorageBufferRange = 1u << 27;
    }
    {   /* TOTK_VK_PASS_DUMP: the game's records (stride * (max - 1) + 16 bytes) and its count are saved, with a note */
        uint32_t cnt = 3; put(r, n, 0x204, 24); memcpy(g_pool->p + 0x8000, &cnt, 4); reset(); R.open = 0; PD.active = 1; g_mode = VK_MDI_GPU;
        p_draw_idx di; (void)nvn_mdi_rec(&di, 7, NVN_MDI_ARRAYS, 0, QX_POOL + 0x204, 1, QX_POOL + 0x8000, n, 24);
        draw_sw5(NULL, &di);
        int rec_saved = 0, cnt_saved = 0;
        for (int i = 0; i < g_pd_nsb; i++) { rec_saved |= g_pd_sb[i].addr == QX_POOL + 0x204 && g_pd_sb[i].size == 24ull * (n - 1) + 16; cnt_saved |= g_pd_sb[i].addr == QX_POOL + 0x8000 && g_pd_sb[i].size == 4; }
        CHECK(rec_saved && cnt_saved && g_pd_notes == 1 && FK.dispatches == 1, "pass dump: records saved %d, count saved %d, notes %u", rec_saved, cnt_saved, g_pd_notes);
        PD.active = 0; reset(); draw_sw5(NULL, &di);
        CHECK(!g_pd_nsb && !g_pd_notes, "pass dump off: %d ranges saved", g_pd_nsb);
    }
    {   /* draw()'s hook takes quads of arrays draws only: a triangle DrawArraysIndirect and an indexed quad DrawElementsIndirect pass on */
        put(&r[0], 1, 0x100, 16); reset(); R.open = 1;
        p_draw_idx di; (void)nvn_mdi_rec(&di, 4, NVN_MDI_ARRAYS, 0, QX_POOL + 0x100, 0, 0, 1, 0);
        draw_sw5(NULL, &di);
        CHECK(!FK.dispatches && g_nlog == 1 && !strcmp(g_log[0], "plain-draw") && R.open, "triangles: dispatches %u", FK.dispatches);
        reset(); R.open = 1; (void)nvn_mdi_rec(&di, 7, 2, QX_POOL + 0x4000, QX_POOL + 0x100, 0, 0, 1, 0);
        draw_sw5(NULL, &di);
        CHECK(!FK.dispatches && g_quads_not_drawn == 1 && R.open, "indexed quads: dispatches %u, not drawn %d", FK.dispatches, g_quads_not_drawn);
    }
    item_end("T13.6c", "a chunk boundary before the conversion; a draw in another submission skipped; records in no pool; no program; storage alignment 256; "
                       "a refused plan takes no transient; the pass dump saves the records and the count; only arrays draws of quads are converted");
    return finish();
}
