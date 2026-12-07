/* T13 (SW5 P1b, docs/DESIGN-SW5.md 5.14 and section 10 P1b): DrawArraysIndirect / MultiDrawArraysIndirectCount of quads,
   expanded on the GPU (overlay android/gfx/vk_quad_xp.h, the kernel ohos/shaders/sw5_quad_xp.comp as sw5_quad_xp_spv.h).
   Two builds of this file (run_p1b.py):
     -DQX_FAKE, against the fake Vulkan of t_quad_xp_fake.h (no GPU; plain and AddressSanitizer + UBSan):
       T13.1 vk_qx_ref: each record {count, instances, first, base instance}, counts not a multiple of 4, 0, below 4, past
             the quad index buffer, near 2^32;
       T13.2 vk_qx_plan: the records' descriptor from an aligned offset and the lead in words, strides, how many groups,
             the draw it makes (the arguments, 20 bytes apart, indexed, the count kept), refused calls;
       T13.3 vk_qx_plan + vk_qx_record + vk_mdi_emit (the replay's calls) end to end: the (instance, vertex) list the
             expanded indexed indirect draws give through the shared quad index buffer, against the quads the records ask
             for, for one record (DrawArraysIndirect), a GPU count below / at / above the records and 0, a count read on the
             CPU with and without multiDrawIndirect; random sweeps of offsets, strides and record counts, with the storage
             alignments 16, 64, 256;
     plain, on lavapipe (mng-vk-host:lavapipe; argv: the gpu-path and reference vertex shaders and the fragment shader),
     with Khronos validation and its synchronization validation on (an error or a hazard fails the item):
       T13.4 the embedded kernel: the arguments it writes, word for word, against vk_qx_ref (records at unaligned offsets,
             strides 16..64, 1..300 records);
       T13.5 pixel for pixel: the expanded draw (the records and the count written on the GPU first, the kernel between
             two vk_barrier_all as quad_xp_draw has them, the quad index buffer of vk_draw.c quad_indices' split,
             vk_mdi_emit) against the CPU's expansion of the same records drawn as a plain triangle list, into a 256x256
             R32_UINT target where every quad of every instance fills a 4x4 cell with the value of its provoking corner
             (each corner has its own: t_quad_xp.vert); a: one record, b: GPU counts, CPU counts, a cut index buffer
             (corner 0 provokes: SW5's first-vertex convention); c: Mario Kart World's last-vertex split drawn with
             VK_EXT_provoking_vertex's last vertex (corner 3). Counts of 0 and not a multiple of 4, instances 0..3, base
             instances (drawIndirectFirstInstance enabled).
       vk_barrier_all (nvn_vk.c) and quad_indices' split (vk_draw.c) are lifted as they are by run_p1b.py
       (qx_gpu_lifted.inc), so a narrower barrier or another split fails here.
   A reverse control (run_p1b.py) takes the conversion out (the dispatch, the lead, the group count, the arguments'
   stride, the kernel's / 4 * 6), a barrier, or changes the barrier's stages or the split: these items must then fail. */
#include <vulkan/vulkan.h>
#ifdef QX_FAKE
#include "t_quad_xp_fake.h"
#endif
#include "vk_mdi.h"
#include "vk_quad_xp.h"
#include "selftest.h"

/* ---------- T13.1 ---------- */
static void t_ref(void) {
    item_begin();
    static const struct { uint32_t rec[4], quads, out[5]; } c[] = {
        {{0, 1, 0, 0}, 100, {0, 1, 0, 0, 0}},          /* count 0: nothing */
        {{1, 1, 5, 0}, 100, {0, 1, 0, 5, 0}},          /* below 4: nothing */
        {{3, 2, 5, 1}, 100, {0, 2, 0, 5, 1}},
        {{4, 1, 0, 0}, 100, {6, 1, 0, 0, 0}},          /* one quad */
        {{5, 1, 7, 2}, 100, {6, 1, 0, 7, 2}},          /* not a multiple of 4: whole quads only */
        {{6, 3, 9, 3}, 100, {6, 3, 0, 9, 3}},
        {{7, 0, 1, 4}, 100, {6, 0, 0, 1, 4}},          /* no instances: kept (draws nothing) */
        {{8, 1, 0, 0}, 100, {12, 1, 0, 0, 0}},
        {{4001, 2, 100, 9}, 2000, {6000, 2, 0, 100, 9}},
        {{400, 1, 0, 0}, 100, {600, 1, 0, 0, 0}},      /* exactly the index buffer */
        {{404, 1, 0, 0}, 100, {600, 1, 0, 0, 0}},      /* past it: cut */
        {{0xffffffffu, 1, 0, 0}, 65536, {65536 * 6, 1, 0, 0, 0}},   /* no wrap around 32 bits */
        {{0xfffffffcu, 7, 0xfffffff0u, 0xffffffffu}, 0x2aaaaaaau, {0x2aaaaaaau * 6u, 7, 0, 0xfffffff0u, 0xffffffffu}},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint32_t o[5]; memset(o, 0xa5, sizeof o); vk_qx_ref(c[i].rec, c[i].quads, o);
        CHECK(!memcmp(o, c[i].out, sizeof o), "case %zu: {%u,%u,%u,%u} quads %u -> {%u,%u,%u,%d,%u}", i, c[i].rec[0], c[i].rec[1], c[i].rec[2], c[i].rec[3], c[i].quads,
              o[0], o[1], o[2], (int)o[3], o[4]);
    }
    item_end("T13.1", "vk_qx_ref: {count, instances, first, base instance} -> {min(count / 4, quads) * 6, instances, 0, first, base instance}");
}

/* ---------- T13.2 ---------- */
#ifdef QX_FAKE
#define BUF(n) fake_buf(n)
#else
#define BUF(n) ((VkBuffer)(uintptr_t)0x1000)
#endif
static void t_plan(void) {
    item_begin();
    VkBuffer rb = (VkBuffer)(uintptr_t)0x2000, ab = (VkBuffer)(uintptr_t)0x3000, cbuf = (VkBuffer)(uintptr_t)0x4000;
    vk_mdi_cmd a = {rb, 0x104, VK_NULL_HANDLE, 0, 1, 16, 0, 1};
    vk_qx_job j = vk_qx_plan(&a, ab, 0x200, 65536, 64, 1u << 27);
    CHECK(!j.why && j.src.buffer == rb && j.src.offset == 0x100 && j.src.range == 4 + 16 && j.dst.buffer == ab && j.dst.offset == 0x200 && j.dst.range == 20,
          "one record at 0x104: why %d src %#llx+%#llx", j.why, (unsigned long long)j.src.offset, (unsigned long long)j.src.range);
    CHECK(j.push.n == 1 && j.push.stride_w == 4 && j.push.src_w == 1 && j.push.quads == 65536 && j.groups == 1, "push %u %u %u %u groups %u", j.push.n, j.push.stride_w, j.push.src_w, j.push.quads, j.groups);
    CHECK(j.draw.records == ab && j.draw.records_offset == 0x200 && j.draw.stride == 20 && j.draw.indexed == 1 && j.draw.draws == 1 && !j.draw.count && j.draw.multi == 1,
          "draw: stride %u indexed %u draws %u", j.draw.stride, j.draw.indexed, j.draw.draws);
    a = (vk_mdi_cmd){rb, 0x40, cbuf, 0x8, 65, 32, 0, 0};   /* a GPU count, 65 records 32 bytes apart */
    j = vk_qx_plan(&a, ab, 0x100, 1000, 16, 1u << 27);
    CHECK(!j.why && j.src.offset == 0x40 && j.src.range == 32 * 64 + 16 && j.push.n == 65 && j.push.stride_w == 8 && j.push.src_w == 0 && j.groups == 2,
          "65 records: why %d range %llu groups %u", j.why, (unsigned long long)j.src.range, j.groups);
    CHECK(j.draw.count == cbuf && j.draw.count_offset == 0x8 && j.draw.draws == 65 && j.draw.stride == 20 && j.dst.range == 65 * 20 && !j.draw.multi, "65 records: the count kept");
    a = (vk_mdi_cmd){rb, 0x4c, VK_NULL_HANDLE, 0, 64, 20, 0, 1};
    j = vk_qx_plan(&a, ab, 0x100, 1000, 256, 1u << 27);
    CHECK(!j.why && j.src.offset == 0 && j.push.src_w == 0x4c / 4 && j.push.stride_w == 5 && j.groups == 1 && j.src.range == 0x4c + 20 * 63 + 16, "stride 20 at 0x4c, align 256: src_w %u", j.push.src_w);
    a = (vk_mdi_cmd){rb, 0, VK_NULL_HANDLE, 0, 0, 16, 0, 1};      j = vk_qx_plan(&a, ab, 0, 10, 16, 1u << 27); CHECK(j.why == VK_QX_EMPTY, "no record: why %d", j.why);
    a = (vk_mdi_cmd){VK_NULL_HANDLE, 0, VK_NULL_HANDLE, 0, 1, 16, 0, 1}; j = vk_qx_plan(&a, ab, 0, 10, 16, 1u << 27); CHECK(j.why == VK_QX_EMPTY, "no buffer: why %d", j.why);
    a = (vk_mdi_cmd){rb, 0, VK_NULL_HANDLE, 0, 2, 12, 0, 1};      j = vk_qx_plan(&a, ab, 0, 10, 16, 1u << 27); CHECK(j.why == VK_QX_STRIDE, "stride 12: why %d", j.why);
    a = (vk_mdi_cmd){rb, 0, VK_NULL_HANDLE, 0, 2, 18, 0, 1};      j = vk_qx_plan(&a, ab, 0, 10, 16, 1u << 27); CHECK(j.why == VK_QX_STRIDE, "stride 18: why %d", j.why);
    a = (vk_mdi_cmd){rb, 0, VK_NULL_HANDLE, 0, 1, 7, 0, 1};       j = vk_qx_plan(&a, ab, 0, 10, 16, 1u << 27); CHECK(!j.why && j.push.stride_w == 4, "one record: its stride is not read: why %d", j.why);
    a = (vk_mdi_cmd){rb, 2, VK_NULL_HANDLE, 0, 1, 16, 0, 1};      j = vk_qx_plan(&a, ab, 0, 10, 16, 1u << 27); CHECK(j.why == VK_QX_ALIGN, "records at 2: why %d", j.why);
    a = (vk_mdi_cmd){rb, 0, VK_NULL_HANDLE, 0, 1, 16, 0, 1};      j = vk_qx_plan(&a, ab, 8, 10, 16, 1u << 27); CHECK(j.why == VK_QX_ALIGN, "arguments at 8 with align 16: why %d", j.why);
    a = (vk_mdi_cmd){rb, 0, VK_NULL_HANDLE, 0, 3, 1u << 26, 0, 1}; j = vk_qx_plan(&a, ab, 0, 10, 16, 1u << 27); CHECK(j.why == VK_QX_RANGE, "past maxStorageBufferRange: why %d", j.why);
    item_end("T13.2", "vk_qx_plan: the records' descriptor (aligned offset, lead), push constants, groups, the indexed draw it makes, refused calls");
}

#ifdef QX_FAKE
/* ---------- T13.3 ---------- */
static VkBuffer g_rb, g_cb, g_ab, g_qib;
enum { RB_BYTES = 1 << 16, AB_BYTES = 1 << 16 };
/* one case: n records at roff, stride bytes apart, through plan + record + emit; mode 0 one record (DrawArraysIndirect),
   1 the GPU's count (count), 2 a count read on the CPU (draws = min(count, n)), 3 the same without multiDrawIndirect */
static void fake_case(const char *what, const uint32_t (*rec)[4], uint32_t n, VkDeviceSize roff, uint32_t stride, int mode, uint32_t count, uint32_t quads, VkDeviceSize align) {
    memset(g_rb->p, 0x77, g_rb->size);   /* junk between records: a record read at the wrong place draws something else */
    for (uint32_t d = 0; d < n; d++) memcpy(g_rb->p + roff + (VkDeviceSize)d * stride, rec[d], 16);
    memset(g_ab->p, 0xcd, g_ab->size);
    memcpy(g_cb->p + 4, &count, 4);
    FK.storage_align = align; fake_reset_draws(); FK.rule_breaks = 0;
    uint32_t drawn_n = mode == 0 ? 1 : count < n ? count : n;
    vk_mdi_cmd a = {g_rb, roff, VK_NULL_HANDLE, 0, mode == 0 ? 1 : mode == 1 ? n : drawn_n, stride, 0, (uint8_t)(mode != 3)};
    if (mode == 1) { a.count = g_cb; a.count_offset = 4; }
    VkDeviceSize ao = (VkDeviceSize)(align * 3);   /* the arguments' room: aligned, not at 0 */
    vk_qx_job j = vk_qx_plan(&a, g_ab, ao, quads, align, 1u << 27);
    if (!a.draws) { CHECK(j.why == VK_QX_EMPTY, "%s: nothing to convert, why %d", what, j.why); return; }
    CHECK(!j.why, "%s: plan refused: %s", what, vk_qx_why(j.why));
    static vk_qx_pipe pipe; static int made; if (!made) made = vk_qx_pipe_make((VkDevice)(uintptr_t)1, &pipe);
    CHECK(made, "%s: no pipeline", what);
    struct VkDescriptorSet_T set; memset(&set, 0, sizeof set);
    vk_qx_record((VkCommandBuffer)(uintptr_t)1, (VkDevice)(uintptr_t)1, &pipe, &set, &j);
    vkCmdBindIndexBuffer((VkCommandBuffer)(uintptr_t)1, g_qib, 0, VK_INDEX_TYPE_UINT32);
    uint32_t calls = vk_mdi_emit((VkCommandBuffer)(uintptr_t)1, &j.draw);
    static fake_vtx want[1 << 20]; size_t nw = fake_expect(want, sizeof want / sizeof want[0], rec, mode == 0 ? 1 : drawn_n, quads);
    CHECK(nw != (size_t)-1, "%s: the case is too big for the model", what);
    CHECK(!FK.rule_breaks, "%s: %u breaches of Vulkan's rules (last: %s)", what, FK.rule_breaks, FK.last_rule);
    CHECK(!FK.draws_arrays, "%s: a non-indexed draw for quads", what);
    CHECK(calls >= 1, "%s: no draw call", what);
    CHECK(FK.ndrawn == nw && !FK.too_many, "%s: %zu vertices drawn, %zu expected", what, FK.ndrawn, nw);
    size_t bad = 0;
    for (size_t i = 0; i < FK.ndrawn && i < nw; i++) if (FK.drawn[i].instance != want[i].instance || FK.drawn[i].vertex != want[i].vertex) {
        if (bad++ < 3) CHECK(0, "%s: vertex %zu is (instance %u, vertex %u), expected (%u, %u)", what, i, FK.drawn[i].instance, FK.drawn[i].vertex, want[i].instance, want[i].vertex);
    }
}
static void t_fake(void) {
    g_rb = fake_buf(RB_BYTES); g_cb = fake_buf(64); g_ab = fake_buf(AB_BYTES);
    item_begin();
    enum { Q = 300 };   /* the fake quad index buffer: 300 quads (counts past 1200 are cut) */
    g_qib = fake_quad_ib(Q);
    static const uint32_t r1[][4] = {{0, 1, 0, 0}, {1, 1, 3, 0}, {2, 2, 3, 1}, {3, 1, 0, 0}, {4, 1, 0, 0}, {5, 1, 10, 0}, {6, 2, 11, 5}, {7, 1, 12, 6},
                                     {8, 3, 13, 7}, {9, 1, 0, 0}, {10, 1, 0, 0}, {11, 2, 7, 1}, {12, 1, 99, 2}, {4000, 1, 0, 0}, {1203, 2, 5, 1},
                                     {0xffffffffu, 1, 0, 0}, {16, 0, 0, 0}, {16, 4, 0x7fffff00u, 0x10000}};
    char what[96];
    for (size_t i = 0; i < sizeof r1 / sizeof r1[0]; i++) {   /* one record each (DrawArraysIndirect), at an unaligned offset */
        snprintf(what, sizeof what, "one record {%u,%u,%u,%u}", r1[i][0], r1[i][1], r1[i][2], r1[i][3]);
        fake_case(what, &r1[i], 1, 4 + 8 * (VkDeviceSize)i, 16, 0, 0, Q, 16);
    }
    item_end("T13.3a", "one DrawArraysIndirect record: counts 0..12 (not multiples of 4, below 4), past the index buffer, near 2^32, no instances, base instances");
    item_begin();
    uint32_t n = sizeof r1 / sizeof r1[0];
    for (int mode = 1; mode <= 3; mode++) for (uint32_t count = 0; count <= n + 2; count += (count < 4 ? 1 : 5)) {
        snprintf(what, sizeof what, "%u records, %s %u", n, mode == 1 ? "GPU count" : mode == 2 ? "CPU count" : "CPU count, no multiDrawIndirect", count);
        fake_case(what, r1, n, 36, 24, mode, count, Q, 16);
    }
    item_end("T13.3b", "MultiDrawArraysIndirectCount: the GPU's count below / at / above the records and 0, a CPU count with and without multiDrawIndirect");
    item_begin();
    static uint32_t rr[300][4];
    static const VkDeviceSize aligns[3] = {16, 64, 256};
    for (int k = 0; k < 3000; k++) {
        uint32_t nn = 1 + rnd_below(k % 10 == 0 ? 300 : 70), stride = 16 + 4 * rnd_below(8);
        VkDeviceSize roff = 4 * (VkDeviceSize)rnd_below(64);
        for (uint32_t d = 0; d < nn; d++) {
            rr[d][0] = rnd_below(5) ? rnd_below(40) : rnd_below(3) ? rnd_below(1300) : (uint32_t)rnd();
            rr[d][1] = rnd_below(4); rr[d][2] = rnd_below(3) ? rnd_below(100) : (uint32_t)rnd(); rr[d][3] = rnd_below(2) ? 0 : (uint32_t)rnd() >> 8;
        }
        int mode = nn == 1 && rnd_below(2) ? 0 : 1 + (int)rnd_below(3);
        uint32_t count = rnd_below(nn + 3);
        snprintf(what, sizeof what, "sweep %d: %u records at %llu, stride %u, mode %d, count %u", k, nn, (unsigned long long)roff, stride, mode, count);
        size_t before = g_fail_item;
        fake_case(what, rr, nn, roff, stride, mode, count, Q, aligns[rnd_below(3)]);
        if (g_fail_item != before && g_fail_item > 12) break;
    }
    item_end("T13.3c", "3000 random cases: offsets, strides 16..44, 1..300 records, the three count modes, storage alignments 16 / 64 / 256");
}
#else
/* ---------- T13.4 / T13.5: lavapipe ---------- */
/* run_p1b.py lifts, as they are, nvn_vk.c's vk_barrier_all (the barrier quad_xp_draw puts around the conversion) and
   vk_draw.c quad_indices' split of quad q (qx_split: {v, v+1, v+2, v, v+2, v+3}, and Mario Kart World's last-vertex form
   {v, v+1, v+3, v+1, v+2, v+3}) */
#include "qx_gpu_lifted.inc"
enum { W = 256, H = 256, CELL = 4 };
static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam;
static VkPhysicalDeviceMemoryProperties memp; static VkPhysicalDeviceLimits lim;
static VkCommandPool cpool; static VkPipeline gpipe[2][2]; static VkPipelineLayout glayout;   /* [last-vertex convention][0 the expanded draw, 1 the reference] */
static VkImage img; static VkImageView view; static VkDeviceMemory img_mem;
static VkDescriptorPool dpool;
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; VkDeviceSize size; } buf_t;
static buf_t records, counts, args, qib[2], vids, readback;
static int has_multi, has_last; static unsigned g_vk_errors; static int g_validation, g_sync, g_sync_shader;
enum { QUADS = 4096, REC_BYTES = 1 << 16, CNT_BYTES = 256 };
/* the records and the count as the game's kernels leave them: written on the GPU (vkCmdUpdateBuffer) at the start of the
   command buffer that converts them, so the barrier before the conversion has a writer to order (synchronization
   validation sees a missing one) */
static uint32_t g_rec_host[REC_BYTES / 4], g_cnt_host[CNT_BYTES / 4];

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memp.memoryTypeCount; i++) if ((bits >> i & 1) && (memp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static int mkbuf(buf_t *o, VkDeviceSize size, VkBufferUsageFlags use) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    if (vkCreateBuffer(dev, &bi, NULL, &o->b)) return 0;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, o->b, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size,
                               .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &ai, NULL, &o->m) || vkBindBufferMemory(dev, o->b, o->m, 0) || vkMapMemory(dev, o->m, 0, size, 0, &o->p)) return 0;
    o->size = size; memset(o->p, 0, size);
    return 1;
}
static VkShaderModule load_spv(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return VK_NULL_HANDLE;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc((size_t)n); size_t got = fread(w, 1, (size_t)n, f); fclose(f);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = got, .pCode = w};
    VkShaderModule m = VK_NULL_HANDLE; if (vkCreateShaderModule(dev, &ci, NULL, &m)) m = VK_NULL_HANDLE;
    free(w); return m;
}
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { g_vk_errors++; if (g_vk_errors <= 8) fprintf(stderr, "    validation: %.600s\n", d->pMessage); }
    return VK_FALSE;
}
static int has_name(const VkExtensionProperties *e, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1; return 0; }
static const char *vk_setup(const char *vs_gpu, const char *vs_ref, const char *fs_path) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    uint32_t nl = 0; vkEnumerateInstanceLayerProperties(&nl, NULL);
    VkLayerProperties *lp = calloc(nl ? nl : 1, sizeof *lp); vkEnumerateInstanceLayerProperties(&nl, lp);
    for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) g_validation = 1;
    free(lp);
    static const char *layer = "VK_LAYER_KHRONOS_validation";
    int has_settings = 0;
    if (g_validation) {   /* synchronization validation: VK_EXT_validation_features, which the layer offers; VK_EXT_layer_settings for its options */
        uint32_t ne = 0; vkEnumerateInstanceExtensionProperties(layer, &ne, NULL);
        VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep); vkEnumerateInstanceExtensionProperties(layer, &ne, ep);
        g_sync = has_name(ep, ne, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME); has_settings = g_sync && has_name(ep, ne, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME); free(ep);
    }
    static const char *iext[3] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME};
    static const VkValidationFeatureEnableEXT enable[1] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    /* The layer's synchronization validation sees the storage buffers a shader reads and writes only with
       syncval_shader_accesses_heuristic (off by default in 1.4.309: the conversion kernel's accesses would go unseen and
       the barriers around it untested; with it, removing either barrier is a hazard here), and reports a message 10 times
       at most (enable_message_limit off: every item sees its own). */
    static const VkBool32 on = VK_TRUE, off = VK_FALSE;
    static const VkLayerSettingEXT settings[2] = {{"VK_LAYER_KHRONOS_validation", "syncval_shader_accesses_heuristic", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &on},
                                                  {"VK_LAYER_KHRONOS_validation", "enable_message_limit", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &off}};
    VkLayerSettingsCreateInfoEXT lsci = {VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT, .settingCount = 2, .pSettings = settings};
    VkValidationFeaturesEXT vf = {VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT, has_settings ? &lsci : NULL, .enabledValidationFeatureCount = 1, .pEnabledValidationFeatures = enable};
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, g_sync ? &vf : NULL,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, .pfnUserCallback = on_message};
    if (g_validation) { ici.pNext = &mci; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer; ici.enabledExtensionCount = g_sync ? (has_settings ? 3u : 2u) : 1u; ici.ppEnabledExtensionNames = iext; }
    g_sync_shader = has_settings;
    if (vkCreateInstance(&ici, NULL, &inst)) return "no Vulkan instance";
    if (g_validation) {
        PFN_vkCreateDebugUtilsMessengerEXT make = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
        static VkDebugUtilsMessengerEXT messenger; mci.pNext = NULL;
        if (!make || make(inst, &mci, NULL, &messenger)) g_validation = g_sync = g_sync_shader = 0;
    }
    printf("  Khronos validation: %s%s%s\n", g_validation ? "on (an error fails the item)" : "not in this container",
           g_sync ? "; synchronization validation on (a hazard fails the item)" : g_validation ? "; NO synchronization validation" : "",
           g_sync_shader ? ", shader accesses included (syncval_shader_accesses_heuristic)" : g_sync ? ", shader accesses NOT seen (no VK_EXT_layer_settings)" : "");
    uint32_t n = 8; VkPhysicalDevice pds[8]; if (vkEnumeratePhysicalDevices(inst, &n, pds) || !n) return "no Vulkan device";
    pd = pds[0];
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props); lim = props.limits;
    if (props.apiVersion < VK_API_VERSION_1_3) return "the device is not Vulkan 1.3";
    uint32_t nde = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, NULL);
    VkExtensionProperties *de = calloc(nde ? nde : 1, sizeof *de); vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, de);
    int pv_ext = has_name(de, nde, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME); free(de);
    VkPhysicalDeviceProvokingVertexFeaturesEXT fpv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, pv_ext ? &fpv : NULL};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    if (!f12.drawIndirectCount || !f13.dynamicRendering || !f13.synchronization2) return "no drawIndirectCount / dynamicRendering / synchronization2";
    /* drawIndirectFirstInstance: the records' base instances (VUID-VkDrawIndexedIndirectCommand-firstInstance-00554);
       shaderDrawParameters: gl_BaseVertex in t_quad_xp.vert */
    if (!f2.features.drawIndirectFirstInstance || !f11.shaderDrawParameters) return "no drawIndirectFirstInstance / shaderDrawParameters";
    has_multi = f2.features.multiDrawIndirect; has_last = pv_ext && fpv.provokingVertexLast;
    printf("  device %s, drawIndirectCount %d, multiDrawIndirect %d, drawIndirectFirstInstance %d, provokingVertexLast %d, minStorageBufferOffsetAlignment %llu, maxStorageBufferRange %u\n",
           props.deviceName, f12.drawIndirectCount, has_multi, f2.features.drawIndirectFirstInstance, has_last, (unsigned long long)lim.minStorageBufferOffsetAlignment, lim.maxStorageBufferRange);
    VkPhysicalDeviceProvokingVertexFeaturesEXT epv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT, .provokingVertexLast = 1};
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, has_last ? &epv : NULL, .dynamicRendering = 1, .synchronization2 = 1};
    VkPhysicalDeviceVulkan12Features e12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &e13, .drawIndirectCount = 1};
    VkPhysicalDeviceVulkan11Features e11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &e12, .shaderDrawParameters = 1};
    VkPhysicalDeviceFeatures2 e2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &e11};
    e2.features.multiDrawIndirect = (VkBool32)has_multi; e2.features.drawIndirectFirstInstance = VK_TRUE;
    static const char *dext[1] = {VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME};
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no graphics and compute queue";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = has_last ? 1u : 0u, .ppEnabledExtensionNames = dext};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    if (vkCreateCommandPool(dev, &cpi, NULL, &cpool)) return "no command pool";
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, .maxSets = 2048, .poolSizeCount = 1, .pPoolSizes = &ps};
    if (vkCreateDescriptorPool(dev, &dpi, NULL, &dpool)) return "no descriptor pool";
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R32_UINT, .extent = {W, H, 1}, .mipLevels = 1,
                            .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    if (vkCreateImage(dev, &ii, NULL, &img)) return "no image";
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, img, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, 0)};
    if (vkAllocateMemory(dev, &ai, NULL, &img_mem) || vkBindImageMemory(dev, img, img_mem, 0)) return "no image memory";
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R32_UINT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(dev, &vi, NULL, &view)) return "no image view";
    /* the pool-like buffers of the replay: storage + indirect (vk_draw.c POOL_USAGE has both) */
    VkBufferUsageFlags pool = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (!mkbuf(&records, REC_BYTES, pool) || !mkbuf(&counts, CNT_BYTES, pool) || !mkbuf(&args, 1 << 16, pool) ||
        !mkbuf(&qib[0], (VkDeviceSize)QUADS * 24, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) || !mkbuf(&qib[1], (VkDeviceSize)QUADS * 24, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) ||
        !mkbuf(&vids, 1 << 22, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) || !mkbuf(&readback, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return "no buffers";
    for (int pv = 0; pv < 2; pv++) {   /* vk_draw.c quad_indices' split, as SW5 has it (0) and as Mario Kart World's last-vertex form (1) */
        uint32_t *ix = qib[pv].p;
        for (uint32_t q = 0; q < QUADS; q++) { uint32_t t[6]; qx_split(4 * q, pv, t); memcpy(ix + 6 * q, t, 24); }
    }
    VkShaderModule vg = load_spv(vs_gpu), vr = load_spv(vs_ref), fs = load_spv(fs_path);
    if (!vg || !vr || !fs) return "shader modules (argv: gpu vertex.spv, reference vertex.spv, fragment.spv)";
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if (vkCreatePipelineLayout(dev, &li, NULL, &glayout)) return "no pipeline layout";
    for (int pv = 0; pv < 1 + has_last; pv++) for (int k = 0; k < 2; k++) {
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = k ? vr : vg, .pName = "main"},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
        VkVertexInputBindingDescription vb = {0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription va = {0, 0, VK_FORMAT_R32G32B32A32_UINT, 0};
        VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = (uint32_t)k, .pVertexBindingDescriptions = &vb, .vertexAttributeDescriptionCount = (uint32_t)k, .pVertexAttributeDescriptions = &va};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkViewport vp = {0, 0, W, H, 0, 1}; VkRect2D sc = {{0, 0}, {W, H}};
        VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
        VkPipelineRasterizationProvokingVertexStateCreateInfoEXT rpv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT,
                                                                         .provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, pv ? &rpv : NULL, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
        VkFormat fmt = VK_FORMAT_R32_UINT;
        VkPipelineRenderingCreateInfo pr = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt};
        VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr, .stageCount = 2, .pStages = st, .pVertexInputState = &vin,
                                           .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
                                           .pColorBlendState = &cb, .layout = glayout};
        if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &gpipe[pv][k])) return "no graphics pipeline";
    }
    return NULL;
}
static VkCommandBuffer begin(void) {
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb; if (vkAllocateCommandBuffers(dev, &ai, &cb)) return VK_NULL_HANDLE;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}
static int finish_cb(VkCommandBuffer cb) {
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    int ok = !vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE) && !vkQueueWaitIdle(queue);
    vkFreeCommandBuffers(dev, cpool, 1, &cb);
    return ok;
}
static void gpu_writes(VkCommandBuffer cb) {   /* the game's kernels writing the records and the count */
    vkCmdUpdateBuffer(cb, records.b, 0, REC_BYTES, g_rec_host);
    vkCmdUpdateBuffer(cb, counts.b, 0, CNT_BYTES, g_cnt_host);
}
static vk_qx_pipe g_pipe;
static VkDescriptorSet new_set(void) {
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &g_pipe.dsl};
    VkDescriptorSet s = VK_NULL_HANDLE; if (vkAllocateDescriptorSets(dev, &ai, &s)) s = VK_NULL_HANDLE;
    return s;
}
static VkDeviceSize storage_align(void) { return lim.minStorageBufferOffsetAlignment > 16 ? lim.minStorageBufferOffsetAlignment : 16; }
/* the records at roff, stride apart, converted by the embedded kernel into args at aoff, between the two barriers
   quad_xp_draw puts around it: returns the job */
static vk_qx_job convert(VkCommandBuffer cb, const vk_mdi_cmd *a, VkDeviceSize aoff, uint32_t quads, VkDescriptorSet *ds) {
    vk_qx_job j = vk_qx_plan(a, args.b, aoff, quads, storage_align(), lim.maxStorageBufferRange);
    if (j.why) return j;
    *ds = new_set();
    vk_barrier_all(cb);   /* the records' writers before the conversion reads them */
    vk_qx_record(cb, dev, &g_pipe, *ds, &j);
    vk_barrier_all(cb);   /* the converted records before the draw reads them as indirect commands */
    return j;
}
static void put(const uint32_t (*rec)[4], uint32_t n, VkDeviceSize roff, uint32_t stride) {
    /* junk between records: words of 9, so a record read at the wrong place is {9, 9, 9, 9} (two quads, nine instances): it
       draws, and small (other bytes made draws of billions of indices and instances in the reverse controls: a hung test) */
    for (size_t i = 0; i < REC_BYTES / 4; i++) g_rec_host[i] = 9;
    for (uint32_t d = 0; d < n; d++) memcpy((uint8_t *)g_rec_host + roff + (VkDeviceSize)d * stride, rec[d], 16);
}
static void t_kernel(void) {
    item_begin();
    static uint32_t rr[300][4];
    unsigned cases = 0;
    int sweep = getenv("QX_QUICK") ? 40 : 400;   /* QX_QUICK: the reverse controls' smaller sweep (run_p1b.py) */
    for (int k = 0; k < sweep; k++) {
        uint32_t n = 1 + rnd_below(k % 8 == 0 ? 300 : 40), stride = 16 + 4 * rnd_below(13);
        VkDeviceSize roff = 4 * (VkDeviceSize)rnd_below(200);
        for (uint32_t d = 0; d < n; d++) {
            rr[d][0] = rnd_below(4) ? rnd_below(60) : (uint32_t)rnd(); rr[d][1] = rnd_below(5);
            rr[d][2] = rnd_below(3) ? rnd_below(1000) : (uint32_t)rnd(); rr[d][3] = rnd_below(2) ? 0 : (uint32_t)rnd();
        }
        put(rr, n, roff, stride);
        memset(args.p, 0xcd, args.size);
        uint32_t quads = rnd_below(2) ? QUADS : 1 + rnd_below(50);
        vk_mdi_cmd a = {records.b, roff, VK_NULL_HANDLE, 0, n, stride, 0, (uint8_t)has_multi};
        VkCommandBuffer cb = begin(); VkDescriptorSet ds = VK_NULL_HANDLE;
        gpu_writes(cb);
        VkDeviceSize aoff = storage_align() * (1 + rnd_below(4));
        vk_qx_job j = convert(cb, &a, aoff, quads, &ds);
        CHECK(!j.why, "case %d: plan refused: %s", k, vk_qx_why(j.why));
        CHECK(finish_cb(cb), "case %d: submission failed", k);
        if (ds) vkFreeDescriptorSets(dev, dpool, 1, &ds);
        for (uint32_t d = 0; d < n && !j.why; d++) {
            uint32_t want[5], got[5]; vk_qx_ref(rr[d], quads, want);
            memcpy(got, (uint8_t *)args.p + aoff + 20 * (VkDeviceSize)d, 20);
            CHECK(!memcmp(got, want, 20), "case %d record %u {%u,%u,%u,%u} quads %u: kernel {%u,%u,%u,%u,%u}, expected {%u,%u,%u,%u,%u}", k, d, rr[d][0], rr[d][1], rr[d][2], rr[d][3], quads,
                  got[0], got[1], got[2], got[3], got[4], want[0], want[1], want[2], want[3], want[4]);
        }
        uint32_t past; memcpy(&past, (uint8_t *)args.p + aoff + 20 * (VkDeviceSize)n, 4);
        CHECK(past == 0xcdcdcdcdu, "case %d: the kernel wrote past its %u records", k, n);
        cases++;
    }
    CHECK(!g_vk_errors, "%u validation errors", g_vk_errors); g_vk_errors = 0;
    printf("  %u conversions on lavapipe\n", cases);
    item_end("T13.4", "the embedded kernel on lavapipe: every argument word against vk_qx_ref (unaligned records, strides 16..64, 1..300 records, cut counts)");
}
/* the scene: one pass into the cleared target; gpu: the records and the count written on the GPU, the conversion, the
   expanded draw through quad_indices' split (pv: Mario Kart World's last-vertex form, drawn with the last vertex
   provoking); else the CPU's triangle list (vids), every vertex of a quad carrying the value of the corner that must
   provoke: corner 0 (SW5 draws with the first vertex: vk_provoking_last() is Mario Kart World's), corner 3 with pv */
static int scene(int gpu, int pv, const vk_mdi_cmd *a, uint32_t quads, const uint32_t (*rec)[4], uint32_t ndraw, uint32_t *ref_calls) {
    VkCommandBuffer cb = begin(); if (!cb) return 0;
    VkDescriptorSet ds = VK_NULL_HANDLE; vk_qx_job j; memset(&j, 0, sizeof j);
    if (gpu) {
        gpu_writes(cb);
        j = convert(cb, a, storage_align() * 2, quads, &ds);
        if (j.why) { CHECK(0, "plan refused: %s", vk_qx_why(j.why)); vkEndCommandBuffer(cb); vkFreeCommandBuffers(dev, cpool, 1, &cb); return 0; }
    }
    VkImageMemoryBarrier2 ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .image = img,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d1 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib};
    vkCmdPipelineBarrier2(cb, &d1);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {W, H}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gpipe[pv][gpu ? 0 : 1]);
    if (gpu) {
        vkCmdBindIndexBuffer(cb, qib[pv].b, 0, VK_INDEX_TYPE_UINT32);
        (void)vk_mdi_emit(cb, &j.draw);   /* the replay's call */
    } else {   /* the reference: every quad of every record as six explicit vertices, a plain draw per record */
        uint32_t *v = vids.p; VkDeviceSize at = 0; *ref_calls = 0;
        const uint32_t pc = pv ? 3 : 0;
        for (uint32_t d = 0; d < ndraw; d++) {
            uint32_t q = rec[d][0] / 4; if (q > quads) q = quads;
            if (!q || !rec[d][1]) continue;
            if ((at + (VkDeviceSize)q * 6) * 16 > vids.size) { CHECK(0, "reference too big"); break; }
            for (uint32_t k = 0; k < q; k++) for (int c = 0; c < 6; c++) {
                uint32_t *e = v + 4 * (at + 6 * k + (uint32_t)c);
                e[0] = rec[d][2]; e[1] = 4 * k + (uint32_t[]){0, 1, 2, 0, 2, 3}[c]; e[2] = 4 * k + pc; e[3] = 0;
            }
            VkDeviceSize vo = at * 16; vkCmdBindVertexBuffers(cb, 0, 1, &vids.b, &vo);
            vkCmdDraw(cb, q * 6, rec[d][1], 0, rec[d][3]); (*ref_calls)++;
            at += (VkDeviceSize)q * 6;
        }
    }
    vkCmdEndRendering(cb);
    VkImageMemoryBarrier2 ob = ib; ob.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT; ob.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    ob.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; ob.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    ob.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ob.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkDependencyInfo d2 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ob};
    vkCmdPipelineBarrier2(cb, &d2);
    VkBufferImageCopy cp = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {W, H, 1}};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.b, 1, &cp);
    VkMemoryBarrier2 hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo d3 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &hb};
    vkCmdPipelineBarrier2(cb, &d3);
    int ok = finish_cb(cb);
    if (ds) vkFreeDescriptorSets(dev, dpool, 1, &ds);
    return ok;
}
static uint32_t g_ref[W * H];
/* mode 0 one record, 1 GPU count, 2 CPU count (multiDrawIndirect as the device has it), 3 CPU count without it */
static void pixels(const char *what, int pv, const uint32_t (*rec)[4], uint32_t n, VkDeviceSize roff, uint32_t stride, int mode, uint32_t count, uint32_t quads, int must_draw) {
    put(rec, n, roff, stride);
    memset(g_cnt_host, 0, sizeof g_cnt_host); g_cnt_host[2] = count;   /* the count at offset 8 */
    uint32_t ndraw = mode == 0 ? 1 : count < n ? count : n, calls = 0;
    CHECK(scene(0, pv, NULL, quads, rec, ndraw, &calls), "%s: reference submission failed", what);
    memcpy(g_ref, readback.p, sizeof g_ref);
    unsigned lit = 0; for (int i = 0; i < W * H; i++) lit += g_ref[i] != 0;
    if (must_draw) CHECK(lit > 0, "%s: the reference draws nothing (a test that cannot fail)", what);
    vk_mdi_cmd a = {records.b, roff, VK_NULL_HANDLE, 0, mode == 0 ? 1 : mode == 1 ? n : ndraw, stride, 0, (uint8_t)(mode == 3 ? 0 : has_multi)};
    if (mode == 1) { a.count = counts.b; a.count_offset = 8; }
    memset(args.p, 0, args.size);   /* arguments nothing converted: no draw (a reverse control fails fast, never hangs) */
    if (!a.draws) { CHECK(!g_vk_errors, "%s: %u validation errors", what, g_vk_errors); g_vk_errors = 0; return; }   /* a CPU count of 0: nothing recorded (mdi_buffers returns 0) */
    CHECK(scene(1, pv, &a, quads, rec, ndraw, &calls), "%s: expanded submission failed", what);
    const uint32_t *got = readback.p; int bad = 0;
    for (int i = 0; i < W * H; i++) if (got[i] != g_ref[i]) { if (bad++ < 4) CHECK(0, "%s: pixel (%d, %d) %#x, the CPU's expansion %#x", what, i % W, i / W, got[i], g_ref[i]); }
    CHECK(!g_vk_errors, "%s: %u validation errors", what, g_vk_errors); g_vk_errors = 0;
}
static const uint32_t g_one[][4] = {{4, 1, 0, 0}, {5, 2, 8, 1}, {7, 3, 100, 2}, {13, 1, 37, 0}, {64, 2, 4, 3}, {3, 1, 0, 0}, {0, 2, 0, 0}, {22, 0, 0, 0}, {1001, 1, 0, 9}};
static void t_pixels(void) {
    item_begin();
    char what[96];
    uint32_t n = sizeof g_one / sizeof g_one[0];
    for (uint32_t i = 0; i < n; i++) {
        snprintf(what, sizeof what, "one record {%u,%u,%u,%u}", g_one[i][0], g_one[i][1], g_one[i][2], g_one[i][3]);
        pixels(what, 0, &g_one[i], 1, 4 + 16 * (VkDeviceSize)i, 16, 0, 0, QUADS, g_one[i][0] >= 4 && g_one[i][1]);
    }
    item_end("T13.5a", "one DrawArraysIndirect record against the CPU's expansion, pixel for pixel, corner 0 provoking (counts 0, 3, 5, 7, 13, 22, 1001; instances 0..3; base instances)");
    item_begin();
    for (int mode = 1; mode <= 3; mode++) for (uint32_t count = 0; count <= n + 1; count += count < 3 ? 1 : 4) {
        snprintf(what, sizeof what, "%u records, %s %u", n, mode == 1 ? "GPU count" : mode == 2 ? "CPU count" : "CPU count, one call a record", count);
        pixels(what, 0, g_one, n, 36, 28, mode, count, QUADS, count > 0);
    }
    snprintf(what, sizeof what, "cut at 20 quads");
    pixels(what, 0, g_one, n, 12, 16, 1, n, 20, 1);
    item_end("T13.5b", "MultiDrawArraysIndirectCount against the CPU's expansion: GPU counts 0..n+1, CPU counts with and without multiDrawIndirect, a cut index buffer");
    if (!has_last) { item_skip("T13.5c", "the last-vertex convention", "no VK_EXT_provoking_vertex provokingVertexLast"); return; }
    item_begin();
    for (uint32_t i = 0; i < n; i++) {
        snprintf(what, sizeof what, "last vertex, one record {%u,%u,%u,%u}", g_one[i][0], g_one[i][1], g_one[i][2], g_one[i][3]);
        pixels(what, 1, &g_one[i], 1, 4 + 16 * (VkDeviceSize)i, 16, 0, 0, QUADS, g_one[i][0] >= 4 && g_one[i][1]);
    }
    snprintf(what, sizeof what, "last vertex, %u records, GPU count %u", n, n);
    pixels(what, 1, g_one, n, 36, 28, 1, n, QUADS, 1);
    item_end("T13.5c", "the same expansion over Mario Kart World's last-vertex split, drawn with the last vertex provoking: corner 3 (what SW5 gets if P3 opens that gate)");
}
#endif

int main(int argc, char **argv) {
    t_ref();
    t_plan();
#ifdef QX_FAKE
    (void)argc; (void)argv;
    t_fake();
#else
    if (argc < 4) { item_skip("T13.4", "lavapipe", "argv: gpu vertex.spv, reference vertex.spv, fragment.spv"); return finish(); }
    const char *why = vk_setup(argv[1], argv[2], argv[3]);
    if (why) { item_skip("T13.4", "lavapipe", why); item_skip("T13.5", "lavapipe", why); return finish(); }
    if (!vk_qx_pipe_make(dev, &g_pipe)) { item_begin(); CHECK(0, "vk_qx_pipe_make failed on lavapipe"); item_end("T13.4", "the embedded kernel's pipeline"); return finish(); }
    t_kernel();
    t_pixels();
#endif
    return finish();
}
