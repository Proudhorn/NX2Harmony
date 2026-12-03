/* Mario Kart World: NVN's indirect draws whose records the GPU writes, replayed on the GPU.
   nvnCommandBufferMultiDrawElementsIndirectCount / MultiDrawArraysIndirectCount (a 32-bit draw count read from GPU
   memory, at most maxDrawCount records, stride bytes apart) and DrawArraysIndirect are recorded as OP_DRAW_IDX
   (nvn_obj.h nvn_mdi_rec, hle_nvn.c); vk_draw.c mdi_buffers resolves their guest addresses into Vulkan buffers and this
   header plans and records the Vulkan draw, for the walker's command buffer (vk_draw.c draw_buffers) and the recorder's
   workers (vk_record.c) alike.

   NVN's records are Vulkan's: {count, instances, first index, base vertex, base instance} is VkDrawIndexedIndirectCommand
   (20 bytes), {count, instances, first vertex, base instance} VkDrawIndirectCommand (16 bytes). Each record's base
   instance reaches the shaders as Vulkan's BaseInstance (the translator's TOTK_XLATE_DRAW_PARAMS=1 replaced NVN's
   c0 + 0x644 with it; its InstanceID is InstanceIndex - BaseInstance). NVN's draw index (c0 + 0x648) is read by no Mario
   Kart World shader (mkw/drv_reads_mkw.py over the seed: no read of c0 + 0x640 / 0x648), so DrawIndex is not needed.

   The count: vkCmdDraw[Indexed]IndirectCount where the device has drawIndirectCount (Vulkan 1.2; Maleoon has it,
   maxDrawIndirectCount 4294967295; so has lavapipe). Without it the count is read on the CPU when the walker records
   the draw (vk_draw.c: refused, a red line, when a GPU writer of the count is still pending: for Mario Kart World's
   culled draws always, see VK_MDI_CPU), and that many records are drawn: in one vkCmdDraw[Indexed]Indirect with
   multiDrawIndirect, else one call a record. TOTK_OHOS_MDI picks (VK_MDI_* below).

   No runtime state here: the host tests (tools/sparse_selftest/t_mdi.c) run vk_mdi_plan_make and vk_mdi_emit on
   lavapipe. The includer brings <vulkan/vulkan.h> (the backend through vk_load.h, with its function pointers). */
#pragma once
#include <stdint.h>

enum { VK_MDI_RECORD_INDEXED = 20, VK_MDI_RECORD_ARRAYS = 16 };
/* TOTK_OHOS_MDI (vk_draw.c mdi_mode): what a counted multi-draw's count becomes.
     VK_MDI_GPU     (1, default) the GPU's count: vkCmdDraw[Indexed]IndirectCount (drawIndirectCount);
     VK_MDI_CPU     (2, and 1 without drawIndirectCount) the count read on the CPU when the walker records the draw. Mario Kart
                    World's counts are written by its culling kernels in the same submission: such a count is not readable
                    then (vk_ub_replay_read), so for this game it skips those draws: it is NOT a fallback that draws them;
     VK_MDI_NOCOUNT (3) the count ignored: every record up to maxDrawCount drawn (one vkCmdDraw[Indexed]Indirect; a record the
                    culling left with 0 instances draws nothing). Only right where the game writes every record each frame
                    (mkw-race3-pd sbuf_4a7e38040.bin: all 384 written, the culled ones with 0 instances); a comparison for a
                    driver whose counted draws misbehave;
     VK_MDI_DROP    (0) dropped already when recorded (hle_nvn.c, as before the replay: "MultiDrawElementsIndirectCount
                    dropped"), so the walker never sees them. */
enum { VK_MDI_DROP = 0, VK_MDI_GPU = 1, VK_MDI_CPU = 2, VK_MDI_NOCOUNT = 3 };
static inline int vk_mdi_mode_pick(int want, int has_draw_indirect_count) {
    if (want == VK_MDI_DROP || want == VK_MDI_NOCOUNT) return want;
    return want == VK_MDI_CPU || !has_draw_indirect_count ? VK_MDI_CPU : VK_MDI_GPU;
}
static inline const char *vk_mdi_mode_name(int mode) {
    return mode == VK_MDI_GPU ? "the GPU's count" : mode == VK_MDI_CPU ? "the CPU's count" : mode == VK_MDI_NOCOUNT ? "the count ignored (maxDrawCount records)" : "dropped";
}
/* Writers skipped in this submission (review of the MDI replay): a compute dispatch the walker skips (its pipeline still
   building in the background, its spill not ready, no shader in the seed) leaves the records / count it writes as they
   were: last frame's, or never written. The ranges of its writable storage bindings are noted here; a counted multi-draw
   whose records or count lie in one is skipped (vk_draw.c mdi_buffers) instead of letting the GPU index with them. Reset
   when the submission changes; full: further ranges are not kept (counted, never a false skip). */
enum { VK_MDI_WS_N = 64 };
typedef struct {
    uint64_t lo[VK_MDI_WS_N], hi[VK_MDI_WS_N]; const char *why[VK_MDI_WS_N];
    uint64_t serial, lost; uint32_t n;
} vk_mdi_ws;
static inline void vk_mdi_ws_begin(vk_mdi_ws *t, uint64_t serial) { if (t->serial != serial) { t->serial = serial; t->n = 0; t->lost = 0; } }
static inline void vk_mdi_ws_note(vk_mdi_ws *t, uint64_t a, uint64_t n, const char *why) {
    if (!a || !n) return;
    uint64_t hi = a + n < a ? UINT64_MAX : a + n;
    for (uint32_t i = 0; i < t->n; i++) if (t->lo[i] <= a && hi <= t->hi[i]) return;   /* held already */
    if (t->n == VK_MDI_WS_N) { t->lost++; return; }
    t->lo[t->n] = a; t->hi[t->n] = hi; t->why[t->n] = why; t->n++;
}
static inline const char *vk_mdi_ws_hit(const vk_mdi_ws *t, uint64_t a, uint64_t n) {
    uint64_t hi = a + n < a ? UINT64_MAX : a + n;
    for (uint32_t i = 0; i < t->n; i++) if (a < t->hi[i] && t->lo[i] < hi) return t->why[i] ? t->why[i] : "?";
    return NULL;
}
/* why a draw is not recorded (vk_mdi_plan.why) */
enum { VK_MDI_OK, VK_MDI_EMPTY, VK_MDI_STRIDE_SHORT, VK_MDI_STRIDE_ALIGN, VK_MDI_RECORD_ALIGN, VK_MDI_COUNT_ALIGN, VK_MDI_NO_ROOM, VK_MDI_WHY_N };
static inline const char *vk_mdi_why(int why) {
    switch (why) {
        case VK_MDI_OK: return "ok";
        case VK_MDI_EMPTY: return "maxDrawCount 0";
        case VK_MDI_STRIDE_SHORT: return "stride shorter than a record";
        case VK_MDI_STRIDE_ALIGN: return "stride not a multiple of 4";
        case VK_MDI_RECORD_ALIGN: return "records not 4-byte aligned";
        case VK_MDI_COUNT_ALIGN: return "count not 4-byte aligned";
        case VK_MDI_NO_ROOM: return "no whole record in the buffer";
        default: return "?";
    }
}
typedef struct {
    uint32_t record;   /* bytes of one record: VK_MDI_RECORD_INDEXED or VK_MDI_RECORD_ARRAYS */
    uint32_t stride;   /* bytes from one record to the next (NVN's 0: back to back) */
    uint32_t max;      /* records that may be drawn: maxDrawCount, less those past the buffer or the device's limit */
    uint64_t cut;      /* records of maxDrawCount not drawable (past the end of the records' buffer, or the limit) */
    uint64_t bytes;    /* bytes the GPU may read from the first record: stride * (max - 1) + record */
    int why;           /* VK_MDI_OK, or why nothing is drawn */
} vk_mdi_plan;
/* indexed: elements (else arrays); stride: NVN's; max: maxDrawCount (1 for one record); records_offset: the first
   record's offset in its Vulkan buffer, room: the buffer's bytes from there; has_count, count_offset: a count the GPU
   reads, at that offset of its buffer; limit: maxDrawIndirectCount (0: none). Vulkan's rules for the call: offsets
   multiples of 4; a stride a multiple of 4 and at least a record (also for several records in one call without a count);
   stride * (max - 1) + record bytes inside the buffer. */
static inline vk_mdi_plan vk_mdi_plan_make(int indexed, int64_t stride, int64_t max, uint64_t records_offset, uint64_t room,
                                           int has_count, uint64_t count_offset, uint32_t limit) {
    vk_mdi_plan p = {indexed ? VK_MDI_RECORD_INDEXED : VK_MDI_RECORD_ARRAYS, 0, 0, 0, 0, VK_MDI_OK};
    if (max <= 0) { p.why = VK_MDI_EMPTY; return p; }
    if (stride == 0 || max == 1) stride = p.record;   /* one record: no stride is read */
    if (stride < (int64_t)p.record) { p.why = VK_MDI_STRIDE_SHORT; return p; }
    if (stride % 4 || stride > UINT32_MAX) { p.why = VK_MDI_STRIDE_ALIGN; return p; }
    if (records_offset % 4) { p.why = VK_MDI_RECORD_ALIGN; return p; }
    if (has_count && count_offset % 4) { p.why = VK_MDI_COUNT_ALIGN; return p; }
    if (room < p.record) { p.why = VK_MDI_NO_ROOM; return p; }
    uint64_t fit = (room - p.record) / (uint64_t)stride + 1, m = (uint64_t)max;
    if (m > fit) { p.cut = m - fit; m = fit; }
    if (limit && m > limit) { p.cut += m - limit; m = limit; }
    p.stride = (uint32_t)stride; p.max = (uint32_t)m; p.bytes = (uint64_t)p.stride * (m - 1) + p.record;
    return p;
}
/* One resolved indirect draw. count: the GPU's count at count_offset (draws = the planned max); VK_NULL_HANDLE: draws is
   how many records to draw (one record, or a count read on the CPU). multi: the device's multiDrawIndirect. */
typedef struct {
    VkBuffer records; VkDeviceSize records_offset;
    VkBuffer count; VkDeviceSize count_offset;
    uint32_t draws, stride;
    uint8_t indexed, multi;
} vk_mdi_cmd;
/* Records the draw into cb (the pipeline, vertex buffers and, indexed, the index buffer bound by the caller). Returns the
   Vulkan draw calls recorded. */
static inline uint32_t vk_mdi_emit(VkCommandBuffer cb, const vk_mdi_cmd *c) {
    if (!c->records || !c->draws) return 0;
    uint32_t record = c->indexed ? VK_MDI_RECORD_INDEXED : VK_MDI_RECORD_ARRAYS;
    if (c->count) {
        if (c->indexed) vkCmdDrawIndexedIndirectCount(cb, c->records, c->records_offset, c->count, c->count_offset, c->draws, c->stride);
        else vkCmdDrawIndirectCount(cb, c->records, c->records_offset, c->count, c->count_offset, c->draws, c->stride);
        return 1;
    }
    if (c->draws == 1 || c->multi) {
        uint32_t stride = c->draws > 1 ? c->stride : record;
        if (c->indexed) vkCmdDrawIndexedIndirect(cb, c->records, c->records_offset, c->draws, stride);
        else vkCmdDrawIndirect(cb, c->records, c->records_offset, c->draws, stride);
        return 1;
    }
    for (uint32_t i = 0; i < c->draws; i++) {
        VkDeviceSize at = c->records_offset + (VkDeviceSize)i * c->stride;
        if (c->indexed) vkCmdDrawIndexedIndirect(cb, c->records, at, 1, record);
        else vkCmdDrawIndirect(cb, c->records, at, 1, record);
    }
    return c->draws;
}
