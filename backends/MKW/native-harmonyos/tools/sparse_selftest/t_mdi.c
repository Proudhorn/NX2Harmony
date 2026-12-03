/* T9 (mkw-race3-pd: the race's near view was fog): NVN's counted multi-draws and DrawArraysIndirect, Mario Kart World.
   hle_nvn.c dropped nvnCommandBufferMultiDrawElementsIndirectCount (and MultiDrawArraysIndirectCount, DrawArraysIndirect);
   they are now recorded as OP_DRAW_IDX (nvn_obj.h nvn_mdi_rec) and replayed with vk_mdi.h (vk_draw.c mdi_buffers,
   vk_record.c). This runs the real nvn_mdi_rec, vk_mdi_plan_make and vk_mdi_emit:
     T9.1  nvn_mdi_rec: NVN's arguments -> the record (fields, the old record layout kept in front, refused calls);
     T9.2  vk_mdi_plan_make: strides (0 = back to back, shorter than a record, not a multiple of 4), offsets, maxDrawCount
           clamped to the records' buffer and the device's limit, a random sweep against Vulkan's rules;
     T9.3+ on lavapipe, synthetic shaders (argv: the vertex and fragment SPIR-V): vk_mdi_emit's vkCmdDrawIndexedIndirectCount
           and vkCmdDrawIndirectCount against a model of the records: count below / at / above maxDrawCount, count 0, a
           stride that is not the record size (junk between records), offsets, records with no instances, every sub-draw's
           BaseInstance and InstanceIndex - BaseInstance (the translator's InstanceID), a count the GPU writes after the
           CPU recorded the draw (vkCmdFillBuffer), and the CPU-count fallbacks (one multi-draw call, one call a record).
   The vertex shader puts sub-draw r's instance i, vertex v at pixel (VertexIndex, i) of a 64x4 R32_UINT target and writes
   BaseInstance + 1 there; 0 is "not drawn". */
#include <vulkan/vulkan.h>
#include "vk_mdi.h"
#include "nvn_obj.h"
#include "selftest.h"
#include <stddef.h>

/* ---------- T9.1 ---------- */
static void t_rec(void) {
    item_begin();
    /* the record's first 40 bytes are the old p_draw_idx (DrawElements*, DrawElementsIndirect and the mesh draws fill
       them positionally); the counted multi-draw's fields follow */
    CHECK(offsetof(p_draw_idx, prim) == 0 && offsetof(p_draw_idx, itype) == 4 && offsetof(p_draw_idx, count) == 8 && offsetof(p_draw_idx, base_vertex) == 12 &&
          offsetof(p_draw_idx, base_instance) == 16 && offsetof(p_draw_idx, instances) == 20 && offsetof(p_draw_idx, ibuf) == 24 && offsetof(p_draw_idx, ind) == 32,
          "p_draw_idx's old fields moved");
    CHECK(offsetof(p_draw_idx, cnt) == 40 && sizeof(p_draw_idx) == 56, "cnt at %zu, size %zu", offsetof(p_draw_idx, cnt), sizeof(p_draw_idx));
    p_draw_idx r; memset(&r, 0xa5, sizeof r);
    /* MultiDrawElementsIndirectCount(TRIANGLES, UNSIGNED_SHORT, ib, records, count, 384, 20): the mkw-race3-pd culling output */
    int ok = nvn_mdi_rec(&r, 4, 1, 0x4a6736000ull, 0x4a7e38040ull, 1, 0x4a7e3be40ull, 384, 20);
    CHECK(ok == 1 && r.prim == 4 && r.itype == 1 && r.count == 1 && r.instances == 1 && r.base_vertex == 0 && r.base_instance == 0 && r.ibuf == 0x4a6736000ull &&
          r.ind == 0x4a7e38040ull && r.cnt == 0x4a7e3be40ull && r.mdi_max == 384 && r.mdi_stride == 20, "elements: ok %d prim %d itype %d count %d inst %d max %d stride %d", ok, r.prim, r.itype, r.count, r.instances, r.mdi_max, r.mdi_stride);
    ok = nvn_mdi_rec(&r, 5, 2, 0x1000, 0x2000, 1, 0x3000, 7, 0);   /* stride 0: back to back, resolved by the plan */
    CHECK(ok == 1 && r.mdi_stride == 0 && r.mdi_max == 7 && r.itype == 2, "stride 0 kept: ok %d stride %d", ok, r.mdi_stride);
    ok = nvn_mdi_rec(&r, 4, NVN_MDI_ARRAYS, 0xdead000, 0x2000, 1, 0x3000, 3, 32);   /* MultiDrawArraysIndirectCount: no index buffer */
    CHECK(ok == 1 && r.itype == NVN_MDI_ARRAYS && r.ibuf == 0 && r.cnt == 0x3000 && r.mdi_max == 3 && r.mdi_stride == 32, "arrays: ok %d ibuf %#llx", ok, (unsigned long long)r.ibuf);
    ok = nvn_mdi_rec(&r, 4, NVN_MDI_ARRAYS, 0, 0x2000, 0, 0, 1, 0);   /* DrawArraysIndirect: one record */
    CHECK(ok == 1 && r.cnt == 0 && r.mdi_max == 1 && r.mdi_stride == 0 && r.ind == 0x2000, "DrawArraysIndirect: ok %d", ok);
    ok = nvn_mdi_rec(&r, 4, NVN_MDI_ARRAYS, 0, 0x2000, 0, 0, 77, -5);   /* one record: max and stride are not NVN's arguments there */
    CHECK(ok == 1 && r.mdi_max == 1 && r.mdi_stride == 0, "DrawArraysIndirect ignores max / stride: ok %d max %d", ok, r.mdi_max);
    CHECK(nvn_mdi_rec(&r, 4, 1, 0x1000, 0x2000, 1, 0x3000, 0, 20) == 0, "maxDrawCount 0: nothing to draw");
    CHECK(nvn_mdi_rec(&r, 4, 1, 0x1000, 0x2000, 1, 0x3000, -3, 20) == 0, "negative maxDrawCount: nothing to draw");
    CHECK(nvn_mdi_rec(&r, 4, 1, 0x1000, 0, 1, 0x3000, 4, 20) == -1, "no record address");
    CHECK(nvn_mdi_rec(&r, 4, 1, 0x1000, 0x2000, 1, 0, 4, 20) == -1, "no count address");
    CHECK(nvn_mdi_rec(&r, 4, 1, 0, 0x2000, 1, 0x3000, 4, 20) == -1, "no index buffer");
    CHECK(nvn_mdi_rec(&r, 4, 3, 0x1000, 0x2000, 1, 0x3000, 4, 20) == -1, "index type 3");
    CHECK(nvn_mdi_rec(&r, 4, -2, 0x1000, 0x2000, 1, 0x3000, 4, 20) == -1, "index type -2");
    CHECK(nvn_mdi_rec(&r, 4, 1, 0x1000, 0x2000, 1, 0x3000, 4, -20) == -1, "negative stride");
    CHECK(nvn_mdi_rec(&r, 4, 1, 0x1000, 0x2000, 1, 0x3000, 4, (int64_t)1 << 40) == -1, "stride past 32 bits");
    item_end("T9.1", "nvn_mdi_rec: NVN's MultiDraw*IndirectCount / DrawArraysIndirect arguments -> OP_DRAW_IDX (old fields in place, refused calls)");
}

/* ---------- T9.2 ---------- */
static void t_plan(void) {
    item_begin();
    vk_mdi_plan p = vk_mdi_plan_make(1, 20, 384, 0x40, 7680, 1, 0x4, 0);
    CHECK(!p.why && p.record == 20 && p.stride == 20 && p.max == 384 && !p.cut && p.bytes == 7680, "384 back to back: why %d max %u bytes %llu", p.why, p.max, (unsigned long long)p.bytes);
    p = vk_mdi_plan_make(1, 20, 384, 0x40, 7679, 1, 0x4, 0);
    CHECK(!p.why && p.max == 383 && p.cut == 1 && p.bytes == 7660, "one byte short: max %u cut %llu", p.max, (unsigned long long)p.cut);
    p = vk_mdi_plan_make(1, 0, 10, 0, 1000, 1, 0, 0);
    CHECK(!p.why && p.stride == 20 && p.max == 10, "stride 0 is the record: stride %u", p.stride);
    p = vk_mdi_plan_make(0, 0, 10, 0, 1000, 1, 0, 0);
    CHECK(!p.why && p.stride == 16 && p.record == 16 && p.bytes == 160, "arrays: record %u stride %u", p.record, p.stride);
    p = vk_mdi_plan_make(1, 32, 100, 0, 1000, 1, 0, 0);
    CHECK(!p.why && p.max == 31 && p.cut == 69 && p.bytes == 32 * 30 + 20, "stride 32 in 1000 bytes: max %u", p.max);
    p = vk_mdi_plan_make(1, 16, 4, 0, 1000, 1, 0, 0);   CHECK(p.why == VK_MDI_STRIDE_SHORT, "indexed stride 16: why %d", p.why);
    p = vk_mdi_plan_make(0, 12, 4, 0, 1000, 1, 0, 0);   CHECK(p.why == VK_MDI_STRIDE_SHORT, "arrays stride 12: why %d", p.why);
    p = vk_mdi_plan_make(1, 22, 4, 0, 1000, 1, 0, 0);   CHECK(p.why == VK_MDI_STRIDE_ALIGN, "stride 22: why %d", p.why);
    p = vk_mdi_plan_make(1, 20, 4, 2, 1000, 1, 0, 0);   CHECK(p.why == VK_MDI_RECORD_ALIGN, "records at 2: why %d", p.why);
    p = vk_mdi_plan_make(1, 20, 4, 4, 1000, 1, 6, 0);   CHECK(p.why == VK_MDI_COUNT_ALIGN, "count at 6: why %d", p.why);
    p = vk_mdi_plan_make(1, 20, 4, 4, 1000, 0, 6, 0);   CHECK(!p.why, "no GPU count: its offset is not used: why %d", p.why);
    p = vk_mdi_plan_make(1, 20, 4, 4, 19, 1, 0, 0);     CHECK(p.why == VK_MDI_NO_ROOM, "19 bytes: why %d", p.why);
    p = vk_mdi_plan_make(1, 20, 0, 4, 1000, 1, 0, 0);   CHECK(p.why == VK_MDI_EMPTY, "max 0: why %d", p.why);
    p = vk_mdi_plan_make(1, 20, 100, 0, 100000, 1, 0, 8); CHECK(!p.why && p.max == 8 && p.cut == 92, "device limit 8: max %u cut %llu", p.max, (unsigned long long)p.cut);
    p = vk_mdi_plan_make(1, 3, 1, 0, 20, 1, 0, 0);      CHECK(!p.why && p.max == 1 && p.stride == 20 && p.bytes == 20, "one record: no stride read: why %d", p.why);
    p = vk_mdi_plan_make(1, (int64_t)1 << 33, 4, 0, 1000, 1, 0, 0); CHECK(p.why == VK_MDI_STRIDE_ALIGN, "stride 2^33: why %d", p.why);
    p = vk_mdi_plan_make(1, 0x7ffffffc, 0x7fffffff, 0, UINT64_MAX, 1, 0, 0);
    CHECK(!p.why && p.max == 0x7fffffffu && p.bytes == (uint64_t)0x7ffffffc * 0x7ffffffe + 20, "no overflow at the extremes: bytes %llu", (unsigned long long)p.bytes);
    item_end("T9.2a", "vk_mdi_plan_make: strides, offsets, maxDrawCount clamped to the records' buffer and the device's limit");
    item_begin();
    for (int k = 0; k < 200000; k++) {   /* Vulkan's rules for vkCmdDraw[Indexed]IndirectCount, against random arguments */
        int indexed = (int)(rnd() & 1), has_count = (int)(rnd() & 1);
        int64_t stride = rnd_below(5) ? (int64_t)rnd_below(80) : (int64_t)(rnd() >> 30) - ((int64_t)1 << 33);
        int64_t max = (int64_t)rnd_below(600) - 20; uint64_t off = rnd_below(64), room = rnd_below(5000), coff = rnd_below(64); uint32_t limit = rnd_below(3) ? 0 : rnd_below(300);
        vk_mdi_plan q = vk_mdi_plan_make(indexed, stride, max, off, room, has_count, coff, limit);
        uint32_t rec = indexed ? 20 : 16;
        if (max <= 0) { CHECK(q.why == VK_MDI_EMPTY, "max %lld: why %d", (long long)max, q.why); continue; }
        if (q.why) {
            int64_t s = (stride == 0 || max == 1) ? rec : stride;
            int expect = s < rec ? VK_MDI_STRIDE_SHORT : (s % 4 || s > UINT32_MAX) ? VK_MDI_STRIDE_ALIGN : off % 4 ? VK_MDI_RECORD_ALIGN :
                         (has_count && coff % 4) ? VK_MDI_COUNT_ALIGN : room < rec ? VK_MDI_NO_ROOM : -1;
            CHECK(q.why == expect, "refused for %d, expected %d (stride %lld max %lld off %llu room %llu)", q.why, expect, (long long)stride, (long long)max, (unsigned long long)off, (unsigned long long)room);
            continue;
        }
        CHECK(q.stride % 4 == 0 && q.stride >= rec && off % 4 == 0 && (!has_count || coff % 4 == 0), "Vulkan's alignments: stride %u", q.stride);
        CHECK(q.max >= 1 && q.max <= (uint64_t)max && (!limit || q.max <= limit) && q.max + q.cut == (uint64_t)max, "max %u cut %llu of %lld", q.max, (unsigned long long)q.cut, (long long)max);
        CHECK(q.bytes == (uint64_t)q.stride * (q.max - 1) + rec && q.bytes <= room, "bytes %llu room %llu", (unsigned long long)q.bytes, (unsigned long long)room);
        CHECK(q.max == (uint64_t)max || (q.bytes + q.stride > room) || (limit && q.max == limit), "clamped only where it must: max %u of %lld", q.max, (long long)max);
    }
    item_end("T9.2b", "vk_mdi_plan_make: 200000 random calls keep Vulkan's rules (alignments, stride, records inside the buffer, limit)");
}

/* ---------- T9.3+: lavapipe ---------- */
enum { W = 64, H = 4, NIDX = 64 };
static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam;
static VkPhysicalDeviceMemoryProperties memp;
static VkCommandPool cpool; static VkPipeline pipe; static VkPipelineLayout layout;
static VkImage img; static VkImageView view; static VkDeviceMemory img_mem;
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; VkDeviceSize size; } buf_t;
static buf_t records, counts, indices, readback;
static int has_multi;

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
/* Khronos validation, where the container has it: every error it reports fails the item (Vulkan's rules for the calls) */
static unsigned g_vk_errors; static int g_validation;
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { g_vk_errors++; if (g_vk_errors <= 8) fprintf(stderr, "    validation: %s\n", d->pMessage); }
    return VK_FALSE;
}
static const char *vk_setup(const char *vs_path, const char *fs_path) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    uint32_t nl = 0; vkEnumerateInstanceLayerProperties(&nl, NULL);
    VkLayerProperties *lp = calloc(nl ? nl : 1, sizeof *lp); vkEnumerateInstanceLayerProperties(&nl, lp);
    for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) g_validation = 1;
    free(lp);
    static const char *layer = "VK_LAYER_KHRONOS_validation", *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, .pfnUserCallback = on_message};
    if (g_validation) { ici.pNext = &mci; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer; ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = &ext; }
    if (vkCreateInstance(&ici, NULL, &inst)) return "no Vulkan instance";
    if (g_validation) {   /* the create info above covers vkCreateInstance only: a messenger for the rest */
        PFN_vkCreateDebugUtilsMessengerEXT make = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
        static VkDebugUtilsMessengerEXT messenger;
        if (!make || make(inst, &mci, NULL, &messenger)) g_validation = 0;
    }
    printf("  Khronos validation: %s\n", g_validation ? "on (an error fails the item)" : "not in this container");
    uint32_t n = 8; VkPhysicalDevice pds[8]; if (vkEnumeratePhysicalDevices(inst, &n, pds) || !n) return "no Vulkan device";
    pd = pds[0];
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    if (props.apiVersion < VK_API_VERSION_1_3) return "the device is not Vulkan 1.3";
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    if (!f12.drawIndirectCount || !f11.shaderDrawParameters || !f13.dynamicRendering) return "no drawIndirectCount / shaderDrawParameters / dynamicRendering";
    has_multi = f2.features.multiDrawIndirect;
    printf("  device %s, drawIndirectCount %d, multiDrawIndirect %d, maxDrawIndirectCount %u\n", props.deviceName, f12.drawIndirectCount, has_multi, props.limits.maxDrawIndirectCount);
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = 1, .synchronization2 = 1};
    VkPhysicalDeviceVulkan12Features e12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &e13, .drawIndirectCount = 1};
    VkPhysicalDeviceVulkan11Features e11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &e12, .shaderDrawParameters = 1};
    VkPhysicalDeviceFeatures2 e2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &e11};
    e2.features.multiDrawIndirect = (VkBool32)has_multi;
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no graphics queue";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    if (vkCreateCommandPool(dev, &cpi, NULL, &cpool)) return "no command pool";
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
    if (!mkbuf(&records, 4096, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        !mkbuf(&counts, 256, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        !mkbuf(&indices, NIDX * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) ||
        !mkbuf(&readback, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return "no buffers";
    uint16_t *ix = indices.p; for (int i = 0; i < NIDX; i++) ix[i] = (uint16_t)((i * 7) % 32);   /* not the identity: first index matters */
    VkShaderModule vs = load_spv(vs_path), fs = load_spv(fs_path);
    if (!vs || !fs) return "shader modules (argv: vertex.spv fragment.spv)";
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if (vkCreatePipelineLayout(dev, &li, NULL, &layout)) return "no pipeline layout";
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
    VkViewport vp = {0, 0, W, H, 0, 1}; VkRect2D sc = {{0, 0}, {W, H}};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
    VkFormat fmt = VK_FORMAT_R32_UINT;
    VkPipelineRenderingCreateInfo pr = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr, .stageCount = 2, .pStages = st, .pVertexInputState = &vin,
                                       .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
                                       .pColorBlendState = &cb, .layout = layout};
    if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &pipe)) return "no pipeline";
    return NULL;
}

/* the records of a case: what vk_mdi_emit must draw, modelled on the CPU */
typedef struct { uint32_t count, instances, first, base_instance; int32_t base_vertex; } rec_t;
static void model(uint32_t *img_out, const rec_t *r, uint32_t n, int indexed) {
    const uint16_t *ix = indices.p;
    for (uint32_t d = 0; d < n; d++) for (uint32_t i = 0; i < r[d].instances; i++) for (uint32_t v = 0; v < r[d].count; v++) {
        int64_t x = indexed ? (int64_t)ix[r[d].first + v] + r[d].base_vertex : (int64_t)r[d].first + v;
        if (x >= 0 && x < W && i < H) img_out[i * W + x] = r[d].base_instance + 1;
    }
}
static void put_records(const rec_t *r, uint32_t n, int indexed, VkDeviceSize offset, uint32_t stride) {
    /* zeros between and around the records: a record read there draws nothing, so a misread shows as missing points
       (other bytes made records of billions of points and instances: a hung test, not a failed one) */
    uint8_t *b = records.p; memset(b, 0, records.size);
    for (uint32_t d = 0; d < n; d++) {
        uint8_t *at = b + offset + (VkDeviceSize)d * stride;
        if (indexed) { VkDrawIndexedIndirectCommand c = {r[d].count, r[d].instances, r[d].first, r[d].base_vertex, r[d].base_instance}; memcpy(at, &c, sizeof c); }
        else { VkDrawIndirectCommand c = {r[d].count, r[d].instances, r[d].first, r[d].base_instance}; memcpy(at, &c, sizeof c); }
    }
}
/* one submission: optionally a GPU write of the count (vkCmdFillBuffer, after the CPU's value), then the pass with vk_mdi_emit */
static int run_case(const vk_mdi_cmd *mc, int indexed, int gpu_count_write, uint32_t gpu_count, uint32_t *calls) {
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb; if (vkAllocateCommandBuffers(dev, &ai, &cb)) return 0;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &bi);
    if (gpu_count_write) {
        vkCmdFillBuffer(cb, mc->count, mc->count_offset, 4, gpu_count);
        VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, .dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT};
        VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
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
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    if (indexed) vkCmdBindIndexBuffer(cb, indices.b, 0, VK_INDEX_TYPE_UINT16);
    *calls = vk_mdi_emit(cb, mc);   /* the code the replay runs */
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
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    int ok = !vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE) && !vkQueueWaitIdle(queue);
    vkFreeCommandBuffers(dev, cpool, 1, &cb);
    return ok;
}
static int compare_quiet(const uint32_t *want) {
    const uint32_t *got = readback.p; for (int i = 0; i < W * H; i++) if (got[i] != want[i]) return 0;
    return 1;
}
static int compare(const uint32_t *want, const char *what) {
    const uint32_t *got = readback.p; int bad = 0;
    for (int i = 0; i < W * H; i++) if (got[i] != want[i]) {
        if (bad++ < 4) CHECK(0, "%s: pixel (%d, %d) %u, expected %u", what, i % W, i / W, got[i], want[i]);
    }
    return !bad;
}
/* A case through the plan and vk_mdi_emit, the way mdi_buffers does: max records, cpu: the count read on the CPU (multi:
   multiDrawIndirect, else one call a record), else the GPU's count (gpu_write: written by the GPU after recording). */
static void one(const char *what, const rec_t *r, uint32_t nrec, int indexed, uint32_t stride_nvn, uint32_t max, uint32_t count, VkDeviceSize roff, VkDeviceSize coff,
                int cpu, int multi, int gpu_write) {
    uint32_t record = indexed ? 20 : 16, stride = stride_nvn ? stride_nvn : record;
    put_records(r, nrec, indexed, roff, stride);
    memset(counts.p, 0, counts.size);
    uint32_t cpu_seen = gpu_write ? 5 : count;   /* gpu_write: memory holds 5 when the draw is recorded, the GPU writes count */
    memcpy((uint8_t *)counts.p + coff, &cpu_seen, 4);
    vk_mdi_plan p = vk_mdi_plan_make(indexed, stride_nvn, max, roff, records.size - roff, !cpu, coff, 0);
    CHECK(!p.why, "%s: plan refused: %s", what, vk_mdi_why(p.why));
    vk_mdi_cmd c = {records.b, roff, VK_NULL_HANDLE, 0, 0, p.stride, (uint8_t)indexed, (uint8_t)(multi && has_multi)};
    if (cpu) c.draws = cpu_seen < p.max ? cpu_seen : p.max;
    else { c.count = counts.b; c.count_offset = coff; c.draws = p.max; }
    uint32_t want[W * H] = {0}, drawn = count < p.max ? count : p.max, calls = 0;
    model(want, r, drawn < nrec ? drawn : nrec, indexed);
    CHECK(run_case(&c, indexed, gpu_write, count, &calls), "%s: submission failed", what);
    compare(want, what);
    uint32_t expect_calls = !cpu ? 1 : !c.draws ? 0 : (c.draws == 1 || c.multi) ? 1 : c.draws;
    CHECK(calls == expect_calls, "%s: %u Vulkan draw calls, expected %u", what, calls, expect_calls);
    CHECK(!g_vk_errors, "%s: %u validation errors", what, g_vk_errors); g_vk_errors = 0;
}
/* Negative controls: the comparison must see a wrong replay. mutant 1: every planned record drawn, the count ignored
   (what a plain vkCmdDrawIndexedIndirect of maxDrawCount would do); 2: the records read at the record size, not their stride;
   3: the BaseInstance of every record taken as the first's (what a CPU-written c0 + 0x644 would give). */
static int mutant_seen(int mutant) {
    static const rec_t six[6] = {{3, 1, 0, 10, 0}, {2, 2, 5, 11, 32}, {4, 1, 9, 12, 1}, {1, 0, 20, 13, 40}, {2, 3, 30, 14, 2}, {3, 1, 40, 15, 33}};
    uint32_t stride = mutant == 2 ? 32 : 20, count = 3, calls;
    put_records(six, 6, 1, 0, stride);
    memcpy(counts.p, &count, 4);
    vk_mdi_cmd c = {records.b, 0, counts.b, 0, 6, mutant == 2 ? 20 : stride, 1, (uint8_t)has_multi};
    if (mutant == 1) { c.count = VK_NULL_HANDLE; c.multi = 1; }   /* six records drawn whatever the count says */
    if (!run_case(&c, 1, 0, 0, &calls)) return 0;
    uint32_t right[W * H] = {0}; model(right, six, count, 1);   /* what a right replay draws */
    if (mutant != 3) return !compare_quiet(right);
    rec_t one_base[6]; memcpy(one_base, six, sizeof one_base);
    for (int i = 0; i < 6; i++) one_base[i].base_instance = six[0].base_instance;
    uint32_t wrong[W * H] = {0}; model(wrong, one_base, count, 1);
    return compare_quiet(right) && !compare_quiet(wrong);   /* the replay is right, and the wrong model would have been seen */
}
static void t_vk(const char *vs, const char *fs) {
    const char *why = vk_setup(vs, fs);
    if (why) { item_skip("T9.3", "lavapipe: vk_mdi_emit", why); return; }
    /* six sub-draws: various counts, first indices, base vertices, instances (0: drawn nowhere), base instances */
    static const rec_t six[6] = {{3, 1, 0, 10, 0}, {2, 2, 5, 11, 32}, {4, 1, 9, 12, 1}, {1, 0, 20, 13, 40}, {2, 3, 30, 14, 2}, {3, 1, 40, 15, 33}};
    static const rec_t sixa[6] = {{3, 1, 0, 20, 0}, {2, 2, 10, 21, 0}, {4, 1, 20, 22, 0}, {1, 0, 30, 23, 0}, {2, 3, 40, 24, 0}, {3, 1, 50, 25, 0}};
    item_begin();
    one("count 4 of 6", six, 6, 1, 20, 6, 4, 0, 0, 0, 0, 0);
    one("count 6 of 6", six, 6, 1, 20, 6, 6, 0, 0, 0, 0, 0);
    one("count 1", six, 6, 1, 20, 6, 1, 0, 0, 0, 0, 0);
    item_end("T9.3", "lavapipe: vkCmdDrawIndexedIndirectCount (vk_mdi_emit): each record's count, first index, base vertex, instances, BaseInstance");
    item_begin();
    one("count 0", six, 6, 1, 20, 6, 0, 0, 0, 0, 0, 0);
    item_end("T9.4", "lavapipe: a count of 0 draws nothing");
    item_begin();
    one("count 9 above max 6", six, 6, 1, 20, 6, 9, 0, 0, 0, 0, 0);
    one("count 2^32-1 above max 4", six, 6, 1, 20, 4, UINT32_MAX, 0, 0, 0, 0, 0);
    item_end("T9.5", "lavapipe: a count above maxDrawCount draws maxDrawCount records");
    item_begin();
    one("stride 32 (junk between records)", six, 6, 1, 32, 6, 5, 0, 0, 0, 0, 0);
    one("stride 0 (back to back)", six, 6, 1, 0, 6, 5, 0, 0, 0, 0, 0);
    one("stride 44, records at 68, count at 12", six, 6, 1, 44, 6, 6, 68, 12, 0, 0, 0);
    item_end("T9.6", "lavapipe: strides other than the record (20), records and count at offsets");
    item_begin();
    one("arrays count 5 of 6", sixa, 6, 0, 16, 6, 5, 0, 0, 0, 0, 0);
    one("arrays stride 24 count 6", sixa, 6, 0, 24, 6, 6, 8, 4, 0, 0, 0);
    one("arrays count 0", sixa, 6, 0, 16, 6, 0, 0, 0, 0, 0, 0);
    item_end("T9.7", "lavapipe: vkCmdDrawIndirectCount (MultiDrawArraysIndirectCount), BaseInstance per record");
    item_begin();
    one("GPU writes count 3 after recording (memory said 5)", six, 6, 1, 20, 6, 3, 0, 0, 0, 0, 1);
    one("GPU writes count 0 after recording", six, 6, 1, 20, 6, 0, 0, 16, 0, 0, 1);
    item_end("T9.8", "lavapipe: the count the GPU writes after the draw was recorded is the one drawn (why the count is read on the GPU)");
    item_begin();
    one("CPU count 4, multiDrawIndirect", six, 6, 1, 20, 6, 4, 0, 0, 1, 1, 0);
    one("CPU count 4, a call a record", six, 6, 1, 32, 6, 4, 0, 0, 1, 0, 0);
    one("CPU count 9 above max 6, a call a record", six, 6, 1, 20, 6, 9, 0, 0, 1, 0, 0);
    one("CPU count 0", six, 6, 1, 20, 6, 0, 0, 0, 1, 1, 0);
    one("arrays CPU count 3, a call a record", sixa, 6, 0, 24, 6, 3, 0, 0, 1, 0, 0);
    one("DrawArraysIndirect: one record", sixa + 1, 1, 0, 0, 1, 1, 0, 0, 1, 0, 0);
    item_end("T9.9", "lavapipe: the CPU-count fallbacks (no drawIndirectCount) draw the same as the GPU's count");
    item_begin();
    {   /* maxDrawCount past the records' buffer: the plan clamps it, the GPU never reads past the buffer */
        rec_t many[4096 / 20]; uint32_t n = 4096 / 20;
        for (uint32_t i = 0; i < n; i++) many[i] = (rec_t){1, 1, i % NIDX, 100 + i, 0};
        put_records(many, n, 1, 16, 20);
        vk_mdi_plan p = vk_mdi_plan_make(1, 20, 100000, 16, records.size - 16, 1, 0, 0);
        CHECK(!p.why && p.max == (4096 - 16 - 20) / 20 + 1 && p.cut == 100000 - p.max, "clamped plan: max %u", p.max);
        uint32_t big = 1000000; memcpy(counts.p, &big, 4);
        vk_mdi_cmd c = {records.b, 16, counts.b, 0, p.max, p.stride, 1, (uint8_t)has_multi};
        uint32_t want[W * H] = {0}, calls; model(want, many, p.max, 1);
        CHECK(run_case(&c, 1, 0, 0, &calls), "clamped: submission failed");
        compare(want, "maxDrawCount 100000 in a 4 KiB buffer");
    }
    CHECK(!g_vk_errors, "clamped: %u validation errors", g_vk_errors); g_vk_errors = 0;
    item_end("T9.10", "lavapipe: maxDrawCount past the records' buffer is clamped to the records in it");
    item_begin();
    CHECK(mutant_seen(1), "drawing maxDrawCount records (count ignored) was not told apart");
    CHECK(mutant_seen(2), "records read at the record size instead of their stride was not told apart");
    CHECK(mutant_seen(3), "one BaseInstance for every record was not told apart");
    g_vk_errors = 0;
    if (g_validation) {   /* the validation layer is listening: a stride of 8 breaks Vulkan's rule (count 0: the GPU draws nothing) */
        uint32_t zero = 0, calls; memcpy(counts.p, &zero, 4);
        vk_mdi_cmd bad = {records.b, 0, counts.b, 0, 4, 8, 1, (uint8_t)has_multi};
        run_case(&bad, 1, 0, 0, &calls);
        CHECK(g_vk_errors > 0, "a stride of 8 raised no validation error");
        g_vk_errors = 0;
    }
    item_end("T9.11", "lavapipe: negative controls: the count ignored, the stride ignored, one BaseInstance for all are each seen as wrong");
}

/* review of the MDI replay: TOTK_OHOS_MDI's modes (3: the count ignored; 2 is not a fallback for GPU-written counts) and
   the table of storage a skipped dispatch would have written (mdi_buffers skips a draw whose records / count are in it) */
static void t_mode_ws(void) {
    item_begin();
    CHECK(vk_mdi_mode_pick(1, 1) == VK_MDI_GPU && vk_mdi_mode_pick(1, 0) == VK_MDI_CPU, "default: the GPU's count, the CPU's without drawIndirectCount");
    CHECK(vk_mdi_mode_pick(2, 1) == VK_MDI_CPU && vk_mdi_mode_pick(3, 1) == VK_MDI_NOCOUNT && vk_mdi_mode_pick(3, 0) == VK_MDI_NOCOUNT, "2: the CPU's; 3: the count ignored, with or without drawIndirectCount");
    CHECK(vk_mdi_mode_pick(0, 1) == VK_MDI_DROP && vk_mdi_mode_pick(7, 1) == VK_MDI_GPU, "0: dropped; an unknown value: the default");
    CHECK(strcmp(vk_mdi_mode_name(VK_MDI_NOCOUNT), vk_mdi_mode_name(VK_MDI_CPU)) && strcmp(vk_mdi_mode_name(VK_MDI_GPU), vk_mdi_mode_name(VK_MDI_CPU)), "mode names differ (pass dump)");
    item_end("T9.12", "TOTK_OHOS_MDI: modes 0 / 1 / 2 / 3 and the fallback without drawIndirectCount (vk_mdi_mode_pick)");
    item_begin();
    static vk_mdi_ws t; memset(&t, 0, sizeof t);
    vk_mdi_ws_begin(&t, 7);
    CHECK(!vk_mdi_ws_hit(&t, 0x1000, 0x100), "an empty table hits nothing");
    vk_mdi_ws_note(&t, 0x4a7e38040, 0x1e00, "its pipeline is not built");   /* mkw-race3-pd: 86f2531f's records */
    vk_mdi_ws_note(&t, 0x4a7e38040 + 0x100, 0x10, "inside");   /* held already */
    CHECK(t.n == 1, "a range inside a held one is not added (%u)", t.n);
    CHECK(vk_mdi_ws_hit(&t, 0x4a7e38040, 20) && vk_mdi_ws_hit(&t, 0x4a7e38040 + 0x1e00 - 4, 4) && vk_mdi_ws_hit(&t, 0x4a7e38000, 0x48),
          "records at the start, the last word, a range running into it");
    CHECK(!vk_mdi_ws_hit(&t, 0x4a7e38040 + 0x1e00, 4) && !vk_mdi_ws_hit(&t, 0x4a7e38000, 0x40), "just past the end, just before the start");
    CHECK(!strcmp(vk_mdi_ws_hit(&t, 0x4a7e38040, 4), "its pipeline is not built"), "the reason comes back");
    vk_mdi_ws_note(&t, 0, 16, "no address"); vk_mdi_ws_note(&t, 0x10, 0, "no size");
    CHECK(t.n == 1, "no address or no size: nothing noted");
    vk_mdi_ws_note(&t, UINT64_MAX - 8, 64, "wraps");
    CHECK(vk_mdi_ws_hit(&t, UINT64_MAX - 4, 4), "a range at the top of the address space does not wrap");
    vk_mdi_ws_begin(&t, 7);
    CHECK(t.n == 2, "the same submission keeps the table");
    vk_mdi_ws_begin(&t, 8);
    CHECK(t.n == 0 && !vk_mdi_ws_hit(&t, 0x4a7e38040, 20), "a new submission starts empty");
    for (uint64_t i = 0; i < VK_MDI_WS_N + 10; i++) vk_mdi_ws_note(&t, 0x100000 * (i + 1), 0x100, "many");
    CHECK(t.n == VK_MDI_WS_N && t.lost == 10, "full: further ranges counted as lost (%u, %llu)", t.n, (unsigned long long)t.lost);
    CHECK(vk_mdi_ws_hit(&t, 0x100000, 4) && !vk_mdi_ws_hit(&t, 0x100000 * (VK_MDI_WS_N + 5), 4), "a lost range is never a hit (no false skip)");
    item_end("T9.13", "writers skipped in a submission (vk_mdi_ws): overlap, held ranges, reset per submission, a full table");
}

int main(int argc, char **argv) {
    t_rec();
    t_plan();
    t_mode_ws();
    if (argc >= 3) t_vk(argv[1], argv[2]);
    else item_skip("T9.3", "lavapipe: vk_mdi_emit", "no shaders given (argv: vertex.spv fragment.spv)");
    return finish();
}
