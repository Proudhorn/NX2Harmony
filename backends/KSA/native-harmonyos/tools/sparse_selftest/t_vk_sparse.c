/* T5 (P3-phase1-plan.md 9; P3 6.11 items 6 and 9): vk_sparse.c on lavapipe with the real nvn_sparse.c, nvn_tex.c and
   nvn_deswizzle.c: native sparse images made from NVN sparse textures, binds of mapped / unmapped / scattered tiles, uploads
   (CPU tiles deswizzled into Vulkan blocks), tails, one page bound at several places of two images, hash reuse, the order of
   bind batches, the virtual budget, the device page pool (counts, cap, blocks) and RT-F1 clears. Every comparison is byte
   for byte against what the CPU expects; the Khronos validation layer is on and any error it reports fails the run.

   Built by run_t5.py (in the mng-vk-host:lavapipe container) with -DTOTK_GAME_MKW -DGAME_NS2 -DNVN_SPARSE_TESTS
   -DVK_SPARSE_TESTS. Environment: FULL=1 makes the 16-byte stand-in array 68 layers (the ASTC terrain's), else 4.

   Shapes (lavapipe has no ASTC: P3 plan 9 T5 step 1 stand-in):
     A  RGBA32UI 1024^2 x L x 11 levels: NVN tiles 64x64 blocks of 16 bytes, Vulkan blocks 64x64, tail from level 5:
        byte for byte the layout of the 8192^2 ASTC 8x8 terrain arrays' first 11 levels (layer 0x1560000)
     B  RGBA8 SNORM 2048^2 x 2 x 4 levels (the 6144^2 render target scaled: every level whole 128^2 tiles, no tail),
        RT-F1: stored RGBA8 UNORM with {UNORM, SNORM}
     C  RGBA8 SNORM 1024^2 x 2 x 1 level (the 3072^2 one scaled), sharing device pages with B
     D  R8 2048^2 x 1 x 4 levels (the 16384^2 R8 target scaled: 256^2 tiles, no tail) */
#include "vk_sparse.h"
#include "../tex/nvn_deswizzle.h"
#include "selftest.h"
#include <math.h>
#include <stdarg.h>
#include <vulkan/vulkan.h>
#include <sys/mman.h>

#define POOL_MAGIC MAGIC('P', 'O', 'O', 'L')
#define KB 1024ull
#define MB (1024ull * KB)
#define TILE 65536u
#define F_PHYS NVN_MEMORY_POOL_FLAGS_PHYSICAL
#define F_VIRT NVN_MEMORY_POOL_FLAGS_VIRTUAL
#define F_NOCPU NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS
#define F_CACHED NVN_MEMORY_POOL_FLAGS_CPU_CACHED

/* ---------- Vulkan device with validation ---------- */
static VkInstance g_inst; static VkPhysicalDevice g_pd; static VkDevice g_dev; static VkQueue g_q; static uint32_t g_qf;
static VkPhysicalDeviceMemoryProperties g_mp;
static int g_vk_errors, g_vk_warnings;
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { if (g_vk_errors++ < 20) fprintf(stderr, "    VALIDATION ERROR: %s\n", d->pMessage); }
    else if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) { if (g_vk_warnings++ < 10) fprintf(stderr, "    validation warning: %s\n", d->pMessage); }
    return VK_FALSE;
}
static int mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_mp.memoryTypeCount; i++) if ((bits >> i & 1) && (g_mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}
static int vk_open(char *why, size_t n) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "t_vk_sparse", .apiVersion = VK_API_VERSION_1_3};
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"}, *iext[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkDebugUtilsMessengerCreateInfoEXT dm = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = on_message};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, &dm, .pApplicationInfo = &app, .enabledLayerCount = 1, .ppEnabledLayerNames = layers,
                                .enabledExtensionCount = 1, .ppEnabledExtensionNames = iext};
    if (vkCreateInstance(&ici, NULL, &g_inst)) { snprintf(why, n, "no instance with VK_LAYER_KHRONOS_validation"); return 0; }
    PFN_vkCreateDebugUtilsMessengerEXT cdm = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_inst, "vkCreateDebugUtilsMessengerEXT");
    VkDebugUtilsMessengerEXT msg; if (cdm) cdm(g_inst, &dm, NULL, &msg);
    uint32_t np = 1; if (vkEnumeratePhysicalDevices(g_inst, &np, &g_pd) < 0 || !np) { snprintf(why, n, "no physical device"); return 0; }
    vkGetPhysicalDeviceMemoryProperties(g_pd, &g_mp);
    VkPhysicalDeviceFeatures f; vkGetPhysicalDeviceFeatures(g_pd, &f);
    if (!f.sparseBinding || !f.sparseResidencyImage2D || !f.sparseResidencyAliased) {
        snprintf(why, n, "lavapipe lacks sparseBinding %d / sparseResidencyImage2D %d / sparseResidencyAliased %d", f.sparseBinding, f.sparseResidencyImage2D, f.sparseResidencyAliased);
        return 0;
    }
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(g_pd, &nq, qf);
    g_qf = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) if ((qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_SPARSE_BINDING_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_SPARSE_BINDING_BIT)) { g_qf = i; break; }
    if (g_qf == UINT32_MAX) { snprintf(why, n, "no graphics queue family with sparse binding"); return 0; }
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .synchronization2 = VK_TRUE};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13, .timelineSemaphore = VK_TRUE};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    f2.features.sparseBinding = VK_TRUE; f2.features.sparseResidencyImage2D = VK_TRUE; f2.features.sparseResidencyAliased = VK_TRUE;
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_qf, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    if (vkCreateDevice(g_pd, &dci, NULL, &g_dev)) { snprintf(why, n, "vkCreateDevice with sparse features failed"); return 0; }
    vkGetDeviceQueue(g_dev, g_qf, 0, &g_q);
    return 1;
}

/* ---------- the "backend": one submission slot, run synchronously ---------- */
static VkCommandPool g_pool; static VkCommandBuffer g_pre, g_main; static int g_pre_open; static VkFence g_fence;
static VkBuffer g_stage; static VkDeviceMemory g_stage_mem; static uint8_t *g_stage_ptr; static VkDeviceSize g_stage_used, g_stage_size = 256 * MB;
static VkBuffer g_rb; static VkDeviceMemory g_rb_mem; static uint8_t *g_rb_ptr; static VkDeviceSize g_rb_size = 64 * MB;
static uint64_t g_value_next = 1, g_value_done;
static vk_sp_test_batch g_last_batch; static int g_last_had_batch;
static VkResult env_alloc(const VkMemoryAllocateInfo *info, VkDeviceMemory *mem) { return vkAllocateMemory(g_dev, info, NULL, mem); }
static void env_release(VkDeviceMemory mem) { vkFreeMemory(g_dev, mem, NULL); }
static void *env_stage(size_t size, size_t align, VkBuffer *buf, VkDeviceSize *off) {
    VkDeviceSize at = (g_stage_used + align - 1) / align * align;
    if (at + size > g_stage_size) { fprintf(stderr, "staging exhausted\n"); abort(); }
    g_stage_used = at + size; *buf = g_stage; *off = at; return g_stage_ptr + at;
}
static VkCommandBuffer env_pre_cb(void) {
    if (!g_pre_open) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(g_pre, &bi); g_pre_open = 1; }
    return g_pre;
}
static uint64_t env_recording(void) { return g_value_next; }
static int env_completed(uint64_t serial) { return serial <= g_value_done; }
/* the GL monitor's reading (KiB: GL, Graph, GpuTotalUsed, MemTotal) and all Vulkan memory, as T5.10 sets them; no reading
   until it does (as before the phone's monitor thread first ran) */
static uint64_t g_gl[4]; static int g_gl_have; static uint64_t g_vk_total;
static int env_gpu_memory(uint64_t kib[4]) { if (!g_gl_have) return 0; memcpy(kib, g_gl, sizeof g_gl); return 1; }
static void env_memory(uint64_t *images, uint64_t *total) { *images = 0; *total = g_vk_total; }
static int g_quiet;
static char g_last_red[4096];   /* T5.11 / T5.12: the last red line */
static void env_log(int red, const char *fmt, ...) {
    va_list ap;
    if (red) { va_start(ap, fmt); vsnprintf(g_last_red, sizeof g_last_red, fmt, ap); va_end(ap); }
    if (g_quiet && !red) return;
    va_start(ap, fmt); fprintf(stderr, "  [nvn-vk] %s", red ? "RED " : ""); vfprintf(stderr, fmt, ap); fputc('\n', stderr); va_end(ap);
}
static void buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf, VkDeviceMemory *mem, uint8_t **ptr) {
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(g_dev, &bci, NULL, buf)) abort();
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(g_dev, *buf, &r);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size,
        .memoryTypeIndex = (uint32_t)mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    if (vkAllocateMemory(g_dev, &mai, NULL, mem) || vkBindBufferMemory(g_dev, *buf, *mem, 0) || vkMapMemory(g_dev, *mem, 0, VK_WHOLE_SIZE, 0, (void **)ptr)) abort();
}
static void main_begin(void) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(g_main, &bi); }
static void slot_init(void) {
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_qf};
    vkCreateCommandPool(g_dev, &pci, NULL, &g_pool);
    VkCommandBuffer cbs[2]; VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2};
    vkAllocateCommandBuffers(g_dev, &ai, cbs); g_pre = cbs[0]; g_main = cbs[1];
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; vkCreateFence(g_dev, &fi, NULL, &g_fence);
    buffer_make(g_stage_size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &g_stage, &g_stage_mem, &g_stage_ptr);
    buffer_make(g_rb_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &g_rb, &g_rb_mem, &g_rb_ptr);
    main_begin();
}
static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}
/* nvn_vk.c slot_submit_inner + slot_queue in one: seal, end, queue the batch, submit pre + main with its semaphores, wait */
static void submit(void) {
    vk_sp_batch *b = vk_sparse_seal(g_main);
    g_last_had_batch = b != NULL; vk_sparse_test_batch(b, &g_last_batch);
    barrier(g_main);
    vkEndCommandBuffer(g_main);
    if (g_pre_open) { barrier(g_pre); vkEndCommandBuffer(g_pre); }
    VkSemaphoreSubmitInfo w[1], s[1]; uint32_t nw = 0, ns = 0;
    VkResult r = vk_sparse_queue(b, g_value_next, w, &nw, s, &ns);
    CHECK(r == VK_SUCCESS, "vk_sparse_queue: %d", r);
    VkCommandBufferSubmitInfo cbi[2] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = g_pre}, {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = g_main}};
    VkSubmitInfo2 si = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = nw, .pWaitSemaphoreInfos = w, .commandBufferInfoCount = g_pre_open ? 2 : 1,
                        .pCommandBufferInfos = g_pre_open ? cbi : cbi + 1, .signalSemaphoreInfoCount = ns, .pSignalSemaphoreInfos = s};
    r = vkQueueSubmit2(g_q, 1, &si, g_fence);
    CHECK(r == VK_SUCCESS, "vkQueueSubmit2: %d", r);
    r = vkWaitForFences(g_dev, 1, &g_fence, VK_TRUE, 30ull * 1000000000ull);
    CHECK(r == VK_SUCCESS, "slot %llu did not complete: %d", (unsigned long long)g_value_next, r);
    vkResetFences(g_dev, 1, &g_fence);
    g_value_done = g_value_next++;
    g_pre_open = 0; g_stage_used = 0;
    vkResetCommandBuffer(g_pre, 0); vkResetCommandBuffer(g_main, 0);
    vk_sparse_collect();
    main_begin();
}
/* a texel rectangle of one subresource into tight rows (texel bytes tb) */
static void readback(VkImage img, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t tb, uint8_t *out) {
    barrier(g_main);
    VkBufferImageCopy r = {.bufferOffset = 0, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1}, .imageOffset = {(int32_t)x, (int32_t)y, 0}, .imageExtent = {w, h, 1}};
    vkCmdCopyImageToBuffer(g_main, img, VK_IMAGE_LAYOUT_GENERAL, g_rb, 1, &r);
    submit();
    memcpy(out, g_rb_ptr, (size_t)w * h * tb);
}

/* ---------- NVN pools with a CPU model of the mappings ---------- */
static pool_t *mk_phys(uint32_t flags, uint64_t size, int fill) {
    pool_t *p = calloc(1, sizeof *p);
    p->magic = POOL_MAGIC; p->flags = flags | F_PHYS; p->size = size;
    p->mem = aligned_alloc(TILE, size);
    if (fill) fill_rnd(p->mem, size); else memset(p->mem, 0, size);
    nvn_sparse_phys_add(p);
    return p;
}
static pool_t *mk_virt(uint32_t flags, uint64_t size) {
    pool_t *p = calloc(1, sizeof *p);
    p->magic = POOL_MAGIC; p->flags = flags | F_VIRT; p->size = size;
    p->mem = (uint8_t *)(uintptr_t)0x7100000000ull;   /* never touched: SPARSE mode reads through the page table */
    nvn_sparse_vpool_add(p);
    return p;
}
typedef struct { const pool_t *p; uint64_t ppage; } mpage;
static mpage *g_model; static uint64_t g_model_pages;   /* virtual pool V: what each 4 KiB page maps */
static int vmap(pool_t *v, const pool_t *phys, uint64_t poff, uint64_t voff, uint64_t size) {
    totk_mapping_request r; memset(&r, 0, sizeof r);
    r.physical_pool = (const NVNmemoryPool *)(const void *)phys; r.physical_offset = (int64_t)poff; r.virtual_offset = (int64_t)voff; r.size = size;
    nvn_sparse_decide(v, 1, &r);
    if (!nvn_sparse_check(v, 1, &r) || !nvn_sparse_map(v, 1, &r)) return 0;
    for (uint64_t i = 0; i < size / 4096; i++) g_model[voff / 4096 + i] = (mpage){phys, phys ? poff / 4096 + i : 0};
    return 1;
}
/* the 64 KiB the tile at voff maps, as the CPU sees it (unmapped and CPU_NO_ACCESS pages: 0) */
static void model_tile(uint64_t voff, uint8_t *out) {
    for (uint32_t k = 0; k < 16; k++) {
        mpage m = g_model[voff / 4096 + k];
        if (m.p && !(m.p->flags & F_NOCPU) && m.p->sp_phys) memcpy(out + k * 4096, m.p->mem + m.ppage * 4096, 4096);
        else memset(out + k * 4096, 0, 4096);
    }
}
static tex_t mk_tex(pool_t *v, uint64_t off, int fmt, uint32_t w, uint32_t h, uint32_t layers, uint32_t levels, uint64_t serial) {
    tex_t t; memset(&t, 0, sizeof t);
    t.d.target = layers > 1 ? 4 : 1; t.d.format = fmt; t.d.flags = 0x20; t.d.width = w; t.d.height = h; t.d.depth = layers > 1 ? layers : 1; t.d.levels = (int)levels;
    nvn_tex_layout(&t.d, &t.L);
    t.pool = v; t.off = (int64_t)off; t.mem = v->mem + off; t.serial = serial;
    return t;
}
typedef struct { tex_t t; vk_sp_plan p; vk_sp_img *s; VkImage img; } timg;
static int mk_img(timg *o, pool_t *v, uint64_t off, int fmt, VkFormat vf, uint32_t w, uint32_t h, uint32_t layers, uint32_t levels, uint64_t serial) {
    memset(o, 0, sizeof *o);
    o->t = mk_tex(v, off, fmt, w, h, layers, levels, serial);
    vk_sp_route r = vk_sparse_plan(&o->t, vf, 0, &o->p);
    if (r != VK_SP_ROUTE_RT && r != VK_SP_ROUTE_TEX) { fprintf(stderr, "    plan of ser %llu: route %d (%s)\n", (unsigned long long)serial, r, o->p.why); return 0; }
    o->s = vk_sparse_img_create(&o->t, &o->p, &o->img);
    return o->s != NULL;
}
static void sync(timg *o) { vk_sparse_img_sync(o->s, &o->t); }

/* compare one tiled place of an image with the CPU's deswizzle of what the place maps */
static int check_place(const timg *o, uint32_t layer, uint32_t level, uint32_t tx, uint32_t ty, const char *what) {
    const nvn_sp_geom *g = &o->p.geom;
    static uint8_t tile[TILE], exp[TILE], got[TILE];
    model_tile((uint64_t)o->t.off + nvn_sparse_tile_offset(g, layer, level, tx, ty), tile);
    size_t pitch = (size_t)(g->tw / g->bw) * g->bpb; uint32_t wb = 0, rows = 0;
    if (nvn_sparse_deswizzle_tile(g, level, tx, ty, tile, exp, pitch, &wb, &rows)) { CHECK(0, "%s: deswizzle", what); return 0; }
    uint32_t tb = g->bpb, w = wb / tb, h = rows;
    readback(o->img, level, layer, tx * g->tw, ty * g->th, w, h, tb, got);
    for (uint32_t y = 0; y < h; y++)
        if (memcmp(got + (size_t)y * w * tb, exp + (size_t)y * pitch, (size_t)w * tb)) { CHECK(0, "%s: layer %u level %u tile %u,%u row %u differs", what, layer, level, tx, ty, y); return 0; }
    return 1;
}
static int all_zero(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) if (p[i]) return 0; return 1; }

int main(void) {
    char why[256] = "";
    int full = getenv("FULL") && atoi(getenv("FULL"));
    setenv("TOTK_OHOS_SPARSE_MEM_S", "0", 1);
    item_begin();
    if (!vk_open(why, sizeof why)) { item_skip("T5.0", "capabilities", why); for (int i = 1; i <= 8; i++) { char id[16]; snprintf(id, sizeof id, "T5.%d", i); item_skip(id, "native sparse", "see T5.0"); } return 0; }
    slot_init();
    vk_sparse_env env = {.instance = g_inst, .physical = g_pd, .device = g_dev, .queue = g_q, .queue_family = g_qf,
        .get_instance_proc = vkGetInstanceProcAddr, .get_device_proc = vkGetDeviceProcAddr, .alloc = env_alloc, .release = env_release,
        .stage = env_stage, .pre_cb = env_pre_cb, .recording = env_recording, .completed = env_completed, .log = env_log,
        .memory = env_memory, .gpu_memory = env_gpu_memory};
    int on = vk_sparse_init(&env);
    uint64_t tex_reserve0 = vk_sparse_test_tex_reserve_get();   /* the default, for T5.0 */
    /* T5.1-T5.8 were written for the RT-first budget: no TEX reserve there (FULL=1's 68-layer stand-in array A is an RT of
       1,455 MiB); T5.10 checks the reserve */
    vk_sparse_test_tex_reserve(0);
    const vk_sparse_caps *caps = vk_sparse_caps_get();
    printf("  caps: on %d binding %d residency2D %d aliased %d standard2D %d aligned mip %d strict %d address space %llu MiB\n", caps->on, caps->binding,
           caps->residency2d, caps->aliased, caps->standard2d, caps->aligned_mip, caps->nonresident_strict, (unsigned long long)(caps->address_space >> 20));
    CHECK(on, "vk_sparse_init: native sparse off");
    {   uint64_t sh = 0, rw = 0, pc = 0; vk_sparse_test_limits(&sh, &rw, &pc);   /* the defaults (review of the boot8 fix) */
        CHECK(sh == 1963 * MB && pc == 1280 * MB && rw == sh - pc && rw >= 2 * 0x15540000ull, "defaults: share %llu, RT allowance %llu, pool cap %llu MiB (want 1963, 683, 1280)",
              (unsigned long long)(sh >> 20), (unsigned long long)(rw >> 20), (unsigned long long)(pc >> 20));
        /* the TEX reserve holds the four ASTC arrays at their Vulkan size (probe sparse_req.csv: 1,525,809,152 bytes each) */
        CHECK(tex_reserve0 == 5824 * MB && tex_reserve0 >= 4 * 1525809152ull, "TEX reserve %llu MiB, want 5824 (4 x 1,455.1 MiB)", (unsigned long long)(tex_reserve0 >> 20)); }
    item_end("T5.0", "capabilities: sparse binding, 2D residency, aliasing, standard blocks, timelines; defaults: share 1963 = pool cap 1280 + RT allowance 683 (a pair of 341 MiB targets), TEX reserve 5824 (four ASTC arrays at their Vulkan size)");
    if (!on) return finish();

    /* ---------------- T5.1 routes ---------------- */
    item_begin();
    uint32_t AL = full ? 68 : 4;
    pool_t *V = mk_virt(F_NOCPU | 0x20 | 0x80, 4096 * MB);   /* 0x2a1 as the game's virtual pools (NO_ACCESS, GPU_CACHED, COMPRESSIBLE) */
    g_model_pages = V->size / 4096; g_model = calloc(g_model_pages, sizeof *g_model);
    uint64_t offA = 0, offB, offC, offD;
    tex_t tA = mk_tex(V, offA, 0x2F, 1024, 1024, AL, 11, 1);
    offB = (offA + tA.L.size + TILE - 1) & ~(uint64_t)(TILE - 1);
    tex_t tB = mk_tex(V, offB, 0x26, 2048, 2048, 2, 4, 2);
    offC = offB + tB.L.size;
    tex_t tC = mk_tex(V, offC, 0x26, 1024, 1024, 2, 1, 3);
    offD = offC + tC.L.size;
    tex_t tD = mk_tex(V, offD, 0x01, 2048, 2048, 1, 4, 4);
    CHECK(tA.L.layer_size == 0x1560000, "A layer %#llx, want 0x1560000 (the ASTC terrain's)", (unsigned long long)tA.L.layer_size);
    pool_t *P1 = mk_phys(F_CACHED, tA.L.size + 4 * MB, 1);   /* readable, random bytes */
    { totk_mapping_request r0; memset(&r0, 0, sizeof r0); r0.physical_pool = (const NVNmemoryPool *)(const void *)P1; r0.virtual_offset = 0; r0.size = TILE;
      CHECK(nvn_sparse_decide(V, 1, &r0) == NVN_SP_MODE_SPARSE, "the virtual pool did not become SPARSE"); }
    timg A, B, C, D;
    CHECK(mk_img(&A, V, offA, 0x2F, VK_FORMAT_R32G32B32A32_UINT, 1024, 1024, AL, 11, 1), "A not native");
    CHECK(A.p.geom.tiled == 5 && A.p.block.width == 64 && A.p.block.height == 64, "A: tiled %u block %ux%u", A.p.geom.tiled, A.p.block.width, A.p.block.height);
    CHECK(mk_img(&B, V, offB, 0x26, VK_FORMAT_R8G8B8A8_SNORM, 2048, 2048, 2, 4, 2), "B not native");
    CHECK(B.p.format == VK_FORMAT_R8G8B8A8_UNORM && B.p.nviews == 3 && B.p.views[0] == VK_FORMAT_R8G8B8A8_UNORM && B.p.views[1] == VK_FORMAT_R8G8B8A8_SNORM &&
          B.p.views[2] == VK_FORMAT_R8G8B8A8_SRGB, "B: RT-F1 storage %d views %u", B.p.format, B.p.nviews);
    if (B.s) {   /* what it was made with: the whole class's list (the review: the first texture object's format chose it) */
        const vk_sp_plan *mp = vk_sparse_img_plan(B.s);
        CHECK(mp->nviews == 3 || (mp->nviews == 2 && mp->views[1] == VK_FORMAT_R8G8B8A8_SNORM), "B made with %u view formats", mp->nviews);
        printf("  B made with %u view formats, usage %#x (plan %#x)\n", mp->nviews, mp->usage, B.p.usage);
        vk_sp_plan u; tex_t tu = mk_tex(V, offB, 0x25, 2048, 2048, 2, 4, 20);   /* an RGBA8 UNORM texture object of B's storage */
        CHECK(vk_sparse_plan(&tu, VK_FORMAT_R8G8B8A8_UNORM, 0, &u) == VK_SP_ROUTE_RT && u.format == VK_FORMAT_R8G8B8A8_UNORM && u.nviews == 3 && u.fcls == B.p.fcls,
              "an UNORM object of the same storage: storage %d views %u class %u/%u", u.format, u.nviews, u.fcls, B.p.fcls);
    }
    CHECK(B.p.route == VK_SP_ROUTE_RT && (B.p.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), "B: route %d usage %#x", B.p.route, B.p.usage);
    CHECK(mk_img(&C, V, offC, 0x26, VK_FORMAT_R8G8B8A8_SNORM, 1024, 1024, 2, 1, 3), "C not native");
    CHECK(mk_img(&D, V, offD, 0x01, VK_FORMAT_R8_UNORM, 2048, 2048, 1, 4, 4), "D not native");
    CHECK(D.p.block.width == 256 && D.p.geom.tiled == 4, "D: block %u tiled %u", D.p.block.width, D.p.geom.tiled);
    {   /* routes that are not native on lavapipe or not native at all */
        vk_sp_plan p; tex_t t = mk_tex(V, 0, 0x8E, 8192, 8192, 68, 12, 90);   /* the ASTC 8x8 terrain array (no ASTC here) */
        vk_sp_route r = vk_sparse_plan(&t, VK_FORMAT_ASTC_8x8_SRGB_BLOCK, 0, &p);
        CHECK(r == VK_SP_ROUTE_PLACEHOLDER, "ASTC 8192^2 x 68 without ASTC sparse: route %d (%s)", r, p.why);
        t = mk_tex(V, 0, 0x50, 8192, 8192, 68, 12, 91);   /* BC6H array */
        r = vk_sparse_plan(&t, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 0, &p);
        CHECK(r == VK_SP_ROUTE_PLACEHOLDER && strstr(p.why, "BC6H"), "BC6H array: route %d (%s)", r, p.why);
        t = mk_tex(V, 0, 0x50, 8192, 8192, 1, 14, 92);   /* single-layer BC6H: whole */
        r = vk_sparse_plan(&t, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE, "BC6H 2D: route %d", r);
        t = mk_tex(V, 0, 0x25, 256, 256, 1, 1, 93); t.d.flags = 0;   /* not sparse */
        r = vk_sparse_plan(&t, VK_FORMAT_R8G8B8A8_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE, "non-sparse texture: route %d", r);
        uint32_t w, h, lv, la; t = mk_tex(V, 0, 0x50, 8192, 8192, 68, 12, 94); vk_sparse_placeholder_shape(&t, &w, &h, &lv, &la);
        CHECK(w == 32 && h == 32 && lv == 6 && la == 68, "placeholder %ux%u %u levels %u layers", w, h, lv, la);
    }
    sync(&A); sync(&B); sync(&C); sync(&D);
    submit();
    CHECK(g_last_had_batch && g_last_batch.inits == 4 && g_last_batch.waits_prev == 0, "first batch: %d inits %u waits %d", g_last_had_batch, g_last_batch.inits, g_last_batch.waits_prev);
    CHECK(g_last_batch.binds == A.p.geom.per_layer * AL + B.p.geom.per_layer * 2 + C.p.geom.per_layer * 2 + D.p.geom.per_layer, "first batch: %u zero binds", g_last_batch.binds);
    CHECK(g_last_batch.tails >= 1, "A's tail binds: %u", g_last_batch.tails);
    item_end("T5.1", "routes, plans, images made (RT-F1 storage), first batch: inits + zero binds + tails, no wait");
    if (!A.s || !B.s || !C.s || !D.s) { for (int i = 2; i <= 9; i++) { char id[16]; snprintf(id, sizeof id, "T5.%d", i); item_skip(id, "native sparse", "an image of T5.1 was not made"); } return finish(); }

    /* ---------------- T5.2 map -> bind -> upload -> readback ---------------- */
    item_begin();
    const nvn_sp_geom *gA = &A.p.geom;
    uint64_t LS = gA->L.layer_size;
    /* layer 0: NVN storage of a linear pattern per level (nvn_swizzle with the sparse layout) placed in P1, mapped 1:1 */
    uint8_t *lin[11] = {0}; size_t lpitch[11];
    {
        uint8_t *layer = calloc(1, LS);
        for (uint32_t l = 0; l < 11; l++) {
            uint32_t w = 1024 >> l ? 1024 >> l : 1; lpitch[l] = (size_t)w * 16;
            lin[l] = malloc(lpitch[l] * w); fill_rnd(lin[l], lpitch[l] * w);
            CHECK(!nvn_swizzle(&tA.d, l, 0, lin[l], lpitch[l], layer), "nvn_swizzle level %u", l);
        }
        memcpy(P1->mem, layer, LS); free(layer);
    }
    CHECK(vmap(V, P1, 0, offA, LS), "map layer 0");
    /* layer 1: whole tiles from P1 at a 4 KiB shift (other keys), tile 0 of level 0 SCATTER (pages of P1 and P2), tile 1 PARTIAL */
    pool_t *P2 = mk_phys(F_CACHED, 8 * MB, 1);
    CHECK(vmap(V, P1, LS + 4096, offA + LS, 16 * TILE), "map layer 1 shifted");
    CHECK(vmap(V, P2, 0, offA + LS, 8 * 4096), "map layer 1 tile 0 pages 0-7 from P2");
    CHECK(vmap(V, NULL, 0, offA + LS + TILE + 8 * 4096, 8 * 4096), "unmap layer 1 tile 1 pages 8-15");
    /* layer 2: its tail only; layer 3: nothing */
    CHECK(vmap(V, P2, 2 * MB, offA + 2 * LS + gA->tail_off, gA->tail_bytes), "map layer 2 tail");
    sync(&A); submit();
    CHECK(g_last_batch.waits_prev == 0, "new binds only: waits %d", g_last_batch.waits_prev);
    {   vk_sp_stats st; vk_sparse_stats(&st); printf("  after mapping: uploads %llu tails %llu pages %llu (shared %llu private %llu) blocks %llu\n",
            (unsigned long long)st.uploads, (unsigned long long)st.tail_uploads, (unsigned long long)st.pages_used, (unsigned long long)st.pages_shared,
            (unsigned long long)st.pages_private, (unsigned long long)st.blocks); }
    /* layer 0: every tiled level and every tail level equals the linear pattern */
    for (uint32_t l = 0; l < 11; l++) {
        uint32_t w = 1024 >> l ? 1024 >> l : 1;
        uint8_t *got = malloc((size_t)w * w * 16);
        readback(A.img, l, 0, 0, 0, w, w, 16, got);
        CHECK(!memcmp(got, lin[l], (size_t)w * w * 16), "layer 0 level %u (%s) differs from the linear pattern", l, l < gA->tiled ? "tiled" : "tail");
        free(got);
    }
    /* layer 1: shifted WHOLE tiles, the SCATTER tile, the PARTIAL tile; layer 3 reads 0; layer 2's tail */
    for (uint32_t k = 2; k < 16; k++) check_place(&A, 1, 0, k % 16, k / 16, "layer 1 shifted whole tile");
    check_place(&A, 1, 0, 0, 0, "layer 1 scatter tile");
    check_place(&A, 1, 0, 1, 0, "layer 1 partial tile");
    {   static uint8_t got[64 * 64 * 16];
        readback(A.img, 0, 3, 128, 192, 64, 64, 16, got); CHECK(all_zero(got, sizeof got), "layer 3 (unmapped) does not read 0");
        readback(A.img, 0, 1, 512, 512, 64, 64, 16, got); CHECK(all_zero(got, sizeof got), "layer 1 unmapped tile does not read 0");
        /* layer 2 tail: the tail's bytes as NVN lays them out (P2 at 2 MiB), deswizzled level by level */
        uint8_t *tb = malloc(gA->tail_bytes); memcpy(tb, P2->mem + 2 * MB, gA->tail_bytes);
        for (uint32_t l = gA->tiled; l < 11; l++) {
            uint32_t w = 1024 >> l ? 1024 >> l : 1; uint8_t *exp = malloc((size_t)w * w * 16), *g2 = malloc((size_t)w * w * 16);
            CHECK(!nvn_sparse_deswizzle_tail(gA, l, tb, exp, (size_t)w * 16), "deswizzle tail %u", l);
            readback(A.img, l, 2, 0, 0, w, w, 16, g2);
            CHECK(!memcmp(exp, g2, (size_t)w * w * 16), "layer 2 tail level %u differs", l);
            readback(A.img, l, 3, 0, 0, w, w, 16, g2);
            CHECK(all_zero(g2, (size_t)w * w * 16), "layer 3 tail level %u does not read 0", l);
            free(exp); free(g2);
        }
        free(tb);
    }
    item_end("T5.2", "mapped tiles (whole, 4 KiB-shifted, scatter, partial), tails and unmapped places read back byte for byte");

    /* ---------------- T5.3 one page at several places of two images ---------------- */
    item_begin();
    pool_t *P3 = mk_phys(F_NOCPU, 4 * MB, 0);   /* CPU_NO_ACCESS: never read by the backend */
    const nvn_sp_geom *gB = &B.p.geom, *gC = &C.p.geom;
    uint64_t pb0 = (uint64_t)B.t.off + nvn_sparse_tile_offset(gB, 0, 0, 1, 1), pb1 = (uint64_t)B.t.off + nvn_sparse_tile_offset(gB, 1, 1, 2, 2);
    uint64_t pc1 = (uint64_t)C.t.off + nvn_sparse_tile_offset(gC, 1, 0, 3, 4);
    CHECK(vmap(V, P3, 3 * TILE, pb0, TILE) && vmap(V, P3, 3 * TILE, pb1, TILE) && vmap(V, P3, 3 * TILE, pc1, TILE), "map one page at three places");
    sync(&B); sync(&C); submit();
    uint32_t pB0 = vk_sparse_test_place(B.s, 0, 0, 1, 1), pB1 = vk_sparse_test_place(B.s, 1, 1, 2, 2), pC1 = vk_sparse_test_place(C.s, 1, 0, 3, 4);
    CHECK(pB0 && pB0 != VK_SP_TEST_ZERO && pB0 == pB1 && pB0 == pC1, "places: %#x %#x %#x", pB0, pB1, pC1);
    vk_sp_test_page tp; CHECK(vk_sparse_test_page(pB0, &tp) && tp.refs == 3 && !tp.priv && tp.key == NVN_SP_KEY(P3->sp_phys, 3 * TILE / 4096), "page refs %u key %#llx", tp.refs, (unsigned long long)tp.key);
    {   /* GPU write through B layer 0 (a copy, as an NVN copy into the render target), read through B layer 1 level 1 and C */
        static uint8_t pat[128 * 128 * 4], got[128 * 128 * 4];
        fill_rnd(pat, sizeof pat);
        VkBuffer sb; VkDeviceSize so; uint8_t *p = env_stage(sizeof pat, 16, &sb, &so); memcpy(p, pat, sizeof pat);
        barrier(g_main);
        CHECK(!vk_sparse_img_covers_zero(B.s, 0, 1, 0, (VkOffset2D){128, 128}, (VkExtent2D){128, 128}), "a mapped place reported as zero");
        VkBufferImageCopy r = {.bufferOffset = so, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageOffset = {128, 128, 0}, .imageExtent = {128, 128, 1}};
        vkCmdCopyBufferToImage(g_main, sb, B.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        vk_sparse_img_written(B.s);
        submit();
        CHECK(vk_sparse_test_page(pB0, &tp) && tp.drawn, "page not drawn after the write");
        readback(B.img, 1, 1, 256, 256, 128, 128, 4, got); CHECK(!memcmp(got, pat, sizeof got), "B layer 1 level 1 does not see the write");
        readback(C.img, 0, 1, 384, 512, 128, 128, 4, got); CHECK(!memcmp(got, pat, sizeof got), "C layer 1 does not see the write");
        /* unmap B layer 0's place: the page stays (two places), C still reads it */
        CHECK(vmap(V, NULL, 0, pb0, TILE), "unmap");
        sync(&B); submit();
        CHECK(g_last_batch.waits_prev == 1 && g_last_batch.unbinds == 1, "an unbind batch: waits %d unbinds %u", g_last_batch.waits_prev, g_last_batch.unbinds);
        CHECK(vk_sparse_test_place(B.s, 0, 0, 1, 1) == VK_SP_TEST_ZERO, "unmapped place not on the zero page");
        CHECK(vk_sparse_test_page(pB0, &tp) && tp.refs == 2, "refs after unmap %u", tp.refs);
        readback(C.img, 0, 1, 384, 512, 128, 128, 4, got); CHECK(!memcmp(got, pat, sizeof got), "C lost the content after B's unmap");
        /* every place unmapped: a drawn page stays cached for its physical pool; then the pool goes and the page with it */
        CHECK(vmap(V, NULL, 0, pb1, TILE) && vmap(V, NULL, 0, pc1, TILE), "unmap the rest");
        sync(&B); sync(&C); submit();
        vk_sp_stats st; vk_sparse_stats(&st);
        CHECK(vk_sparse_test_page(pB0, &tp) && tp.refs == 0 && tp.drawn && st.pages_cached >= 1, "drawn page not cached (refs %u cached %llu)", tp.refs, (unsigned long long)st.pages_cached);
        uint64_t used0 = st.pages_used;
        nvn_sparse_phys_del(P3);
        submit(); submit();
        vk_sparse_stats(&st);
        CHECK(st.pages_used == used0 - 1 && !vk_sparse_test_page(pB0, &tp), "page not freed after its physical pool went (%llu -> %llu)", (unsigned long long)used0, (unsigned long long)st.pages_used);
    }
    item_end("T5.3", "one page bound at three places of two images: a GPU write through one is read through the others; refs, drawn, cache, pool gone");

    /* ---------------- T5.4 hash reuse ---------------- */
    item_begin();
    {
        const nvn_sp_geom *gD = &D.p.geom;
        uint64_t q = 6 * MB;   /* a 64 KiB page of P1 past A's layer copies */
        uint64_t vx = (uint64_t)D.t.off + nvn_sparse_tile_offset(gD, 0, 0, 0, 0), vy = (uint64_t)D.t.off + nvn_sparse_tile_offset(gD, 0, 0, 5, 3);
        uint64_t vz = (uint64_t)D.t.off + nvn_sparse_tile_offset(gD, 0, 1, 2, 1);
        vk_sp_stats s0, s1, s2, s3; vk_sparse_stats(&s0);
        CHECK(vmap(V, P1, q, vx, TILE), "map X"); sync(&D); submit(); vk_sparse_stats(&s1);
        CHECK(s1.uploads == s0.uploads + 1, "X: uploads %llu -> %llu", (unsigned long long)s0.uploads, (unsigned long long)s1.uploads);
        CHECK(vmap(V, P1, q, vy, TILE), "map Y"); sync(&D); submit(); vk_sparse_stats(&s2);
        CHECK(s2.uploads == s1.uploads && s2.hash_reuses == s1.hash_reuses + 1, "Y: uploads %llu -> %llu, reuses %llu -> %llu", (unsigned long long)s1.uploads,
              (unsigned long long)s2.uploads, (unsigned long long)s1.hash_reuses, (unsigned long long)s2.hash_reuses);
        fill_rnd(P1->mem + q, TILE);   /* the CPU rewrites the page */
        CHECK(vmap(V, P1, q, vz, TILE), "map Z"); sync(&D); submit(); vk_sparse_stats(&s3);
        CHECK(s3.uploads == s2.uploads + 1, "Z: uploads %llu -> %llu", (unsigned long long)s2.uploads, (unsigned long long)s3.uploads);
        check_place(&D, 0, 0, 0, 0, "X after the rewrite"); check_place(&D, 0, 0, 5, 3, "Y after the rewrite"); check_place(&D, 0, 1, 2, 1, "Z");
        CHECK(vk_sparse_test_place(D.s, 0, 0, 0, 0) == vk_sparse_test_place(D.s, 0, 1, 2, 1), "X and Z on different pages");
    }
    item_end("T5.4", "hash reuse: a second place of an unchanged page uploads nothing; a rewritten page uploads once and all places read it");

    /* ---------------- T5.5 batch order ---------------- */
    item_begin();
    {
        const nvn_sp_geom *gD = &D.p.geom;
        uint64_t v1 = (uint64_t)D.t.off + nvn_sparse_tile_offset(gD, 0, 0, 7, 7);
        CHECK(vmap(V, P1, 7 * MB, v1, TILE), "map"); sync(&D); submit();
        CHECK(g_last_batch.binds == 1 && g_last_batch.rebinds == 0 && g_last_batch.unbinds == 0 && !g_last_batch.waits_prev, "new bind: %u/%u/%u waits %d",
              g_last_batch.binds, g_last_batch.rebinds, g_last_batch.unbinds, g_last_batch.waits_prev);
        CHECK(vmap(V, P1, 7 * MB + TILE, v1, TILE), "remap"); sync(&D); submit();
        CHECK(g_last_batch.rebinds == 1 && g_last_batch.waits_prev, "rebind: %u waits %d", g_last_batch.rebinds, g_last_batch.waits_prev);
        check_place(&D, 0, 0, 7, 7, "after a rebind");
        CHECK(vmap(V, NULL, 0, v1, TILE), "unmap"); sync(&D); submit();
        CHECK(g_last_batch.unbinds == 1 && g_last_batch.waits_prev, "unbind: %u waits %d", g_last_batch.unbinds, g_last_batch.waits_prev);
        sync(&D); submit();
        CHECK(!g_last_had_batch, "a sync with no change made a batch");
    }
    item_end("T5.5", "batches: new binds do not wait, rebinds and unbinds wait for the previous slot; no change, no batch");

    /* ---------------- T5.6 virtual budget ---------------- */
    item_begin();
    {
        vk_sp_stats st; vk_sparse_stats(&st);
        vk_sparse_test_budget(st.va_bytes + 8 * MB, 0);
        timg E2; int made = mk_img(&E2, V, offD + tD.L.size + TILE, 0x26, VK_FORMAT_R8G8B8A8_SNORM, 2048, 2048, 2, 4, 5);
        CHECK(!made, "an image over the budget was made");
        CHECK(vk_sparse_img_failure() == VK_SP_FAIL_BUDGET, "the failure is not the budget's: %d", vk_sparse_img_failure());
        CHECK(vk_sparse_budget_short(&E2.p) == E2.p.va_bytes - 8 * MB, "short by %llu, want %llu", (unsigned long long)vk_sparse_budget_short(&E2.p), (unsigned long long)(E2.p.va_bytes - 8 * MB));
        CHECK(vk_sparse_fallback(&E2.p) == VK_SP_ROUTE_WHOLE || E2.p.va_bytes >= 64 * MB, "fallback");
        vk_sparse_test_budget(st.va_bytes + 64 * MB, st.va_bytes + 64 * MB);   /* the whole remainder is RT reserve: an RT image still fits */
        made = mk_img(&E2, V, offD + tD.L.size + TILE, 0x26, VK_FORMAT_R8G8B8A8_SNORM, 1024, 1024, 1, 1, 6);
        CHECK(made && vk_sparse_img_failure() == VK_SP_FAIL_NONE, "an RT image inside its reserve was refused");
        uint64_t ep0 = vk_sparse_budget_epoch();
        if (made) {
            /* retired: its budget is held (pending) until the GPU is past it, then given back and the epoch moves (vk_res's
               placeholders over the budget try their native route again then) */
            uint64_t va = vk_sparse_img_va(E2.s);
            vk_sp_plan big = E2.p; big.va_bytes = 64 * MB;   /* exactly the budget left before E2 */
            vk_sparse_img_retire(E2.s);
            CHECK(vk_sparse_budget_short(&big) == va && vk_sparse_budget_epoch() == ep0, "a retired image's budget given back before its submission was done (short %llu, va %llu)",
                  (unsigned long long)vk_sparse_budget_short(&big), (unsigned long long)va);
            submit(); vkDestroyImage(g_dev, E2.img, NULL); submit();
            CHECK(vk_sparse_budget_epoch() > ep0 && !vk_sparse_budget_short(&big), "budget not given back after the retire (epoch %llu -> %llu)", (unsigned long long)ep0, (unsigned long long)vk_sparse_budget_epoch());
        }
        vk_sparse_test_budget(7168 * MB, 1152 * MB);
    }
    item_end("T5.6", "virtual budget: an image over it is refused as a budget failure (short by the right bytes), an RT image fits its reserve; a retired image's budget comes back (epoch) once collected");

    /* ---------------- T5.7 device page pool ---------------- */
    item_begin();
    {
        vk_sp_stats s0, s1, s2; vk_sparse_stats(&s0);
        /* layer 3 level 0 of A from P1 at an 8 KiB shift (256 new keys), its tile (4,4) from layer 0's own memory */
        uint64_t t44 = nvn_sparse_tile_offset(gA, 0, 0, 4, 4);
        CHECK(vmap(V, P1, 8192, offA + 3 * LS, 256 * TILE) && vmap(V, P1, t44, offA + 3 * LS + t44, TILE), "map layer 3");
        sync(&A); submit(); vk_sparse_stats(&s1);
        CHECK(s1.pages_used == s0.pages_used + 255, "pages %llu -> %llu, want +255", (unsigned long long)s0.pages_used, (unsigned long long)s1.pages_used);
        CHECK(vk_sparse_test_place(A.s, 3, 0, 4, 4) == vk_sparse_test_place(A.s, 0, 0, 4, 4), "same memory at two layers: not one page");
        check_place(&A, 3, 0, 4, 4, "layer 3 tile on layer 0's memory"); check_place(&A, 3, 0, 9, 2, "layer 3 shifted tile");
        CHECK(vmap(V, NULL, 0, offA + 3 * LS, 256 * TILE), "unmap layer 3");
        sync(&A); submit(); submit(); vk_sparse_stats(&s2);
        CHECK(s2.pages_used == s0.pages_used, "pages after unmap %llu, before %llu", (unsigned long long)s2.pages_used, (unsigned long long)s0.pages_used);
        printf("  pool: %llu blocks, %llu pages used, %llu shared %llu private, places shared %llu private %llu zero %llu\n", (unsigned long long)s2.blocks,
               (unsigned long long)s2.pages_used, (unsigned long long)s2.pages_shared, (unsigned long long)s2.pages_private, (unsigned long long)s2.places_shared,
               (unsigned long long)s2.places_private, (unsigned long long)s2.places_zero);
        /* the cap: no new block past it; pages are refused and their places read the zero page. New keys: P1 at a 12 KiB shift
           into the tiled levels of layers 2 and 3 (layer 2's tail stays) */
        vk_sparse_test_pool_cap(s2.blocks * 64 * MB);
        uint64_t free_now = s2.blocks * 1024 - s2.pages_used, want = free_now + 10, room = 2ull * gA->per_layer;
        if (want <= room) {
            uint64_t n2 = want < gA->per_layer ? want : gA->per_layer, n3 = want - n2;
            CHECK(vmap(V, P1, 12288, offA + 2 * LS, n2 * TILE), "map layer 2 past the cap");
            if (n3) CHECK(vmap(V, P1, 12288 + n2 * TILE, offA + 3 * LS, n3 * TILE), "map layer 3 past the cap");
            sync(&A); submit(); vk_sparse_stats(&s1);
            CHECK(s1.blocks == s2.blocks && s1.pages_refused >= s2.pages_refused + 10, "cap: blocks %llu -> %llu refused %llu -> %llu", (unsigned long long)s2.blocks,
                  (unsigned long long)s1.blocks, (unsigned long long)s2.pages_refused, (unsigned long long)s1.pages_refused);
            if (n3 >= 1 && n3 <= 256)   /* the last place mapped is among the refused ones */
                CHECK(vk_sparse_test_place(A.s, 3, 0, (uint32_t)(n3 - 1) % 16, (uint32_t)(n3 - 1) / 16) == VK_SP_TEST_ZERO, "a refused place is not on the zero page");
            CHECK(vmap(V, NULL, 0, offA + 2 * LS, n2 * TILE), "unmap layer 2");
            if (n3) CHECK(vmap(V, NULL, 0, offA + 3 * LS, n3 * TILE), "unmap layer 3");
            sync(&A); submit(); submit();
        } else printf("  cap check not reachable: %llu free pages in %llu blocks, %llu places to map\n", (unsigned long long)free_now, (unsigned long long)s2.blocks, (unsigned long long)room);
        vk_sparse_test_pool_cap(2048 * MB);
    }
    item_end("T5.7", "device page pool: one page for one memory at two layers, pages go back after unmap, the cap refuses pages instead of growing");

    /* ---------------- T5.8 RT-F1 clears ---------------- */
    item_begin();
    {
        static const float in[5] = {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f};
        static const uint8_t want[5] = {0x81, 0xC0, 0x00, 0x40, 0x7F};
        for (int i = 0; i < 5; i++) {
            float c[4] = {in[i], in[i], in[i], in[i]}; VkClearColorValue u; vk_sparse_snorm_clear(c, &u);
            CHECK((uint8_t)lrintf(u.float32[0] * 255.0f) == want[i], "snorm %.2f -> unorm byte %u, want %#x", in[i], (unsigned)lrintf(u.float32[0] * 255.0f), want[i]);
        }
        /* clear a mapped place of B through its UNORM storage with the converted colour, read the bytes as SNORM */
        pool_t *P4 = mk_phys(F_NOCPU, 1 * MB, 0);
        uint64_t vb = (uint64_t)B.t.off + nvn_sparse_tile_offset(gB, 0, 0, 3, 3);
        CHECK(vmap(V, P4, 0, vb, TILE), "map"); sync(&B); submit();
        float c[4] = {-1.0f, -0.5f, 0.5f, 1.0f}; VkClearColorValue u; vk_sparse_snorm_clear(c, &u);
        VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier(g_main); vkCmdClearColorImage(g_main, B.img, VK_IMAGE_LAYOUT_GENERAL, &u, 1, &rr); vk_sparse_img_written(B.s);
        submit();
        static uint8_t got[128 * 128 * 4];
        readback(B.img, 0, 0, 384, 384, 128, 128, 4, got);
        int ok = 1; for (size_t i = 0; i < sizeof got && ok; i += 4) ok = got[i] == 0x81 && got[i + 1] == 0xC0 && got[i + 2] == 0x40 && got[i + 3] == 0x7F;
        CHECK(ok, "cleared texel %02x %02x %02x %02x, want 81 c0 40 7f", got[0], got[1], got[2], got[3]);
        /* the clear also wrote the zero page through B's unmapped places: covers_zero schedules the re-clear, seal does it */
        vk_sp_stats s0, s1; vk_sparse_stats(&s0);
        CHECK(vk_sparse_img_covers_zero(B.s, 0, 1, 0, (VkOffset2D){0, 0}, (VkExtent2D){2048, 2048}), "a full-level write did not report zero places");
        submit(); vk_sparse_stats(&s1);
        CHECK(s1.zero_clears > s0.zero_clears, "zero page not cleared again");
        readback(B.img, 0, 1, 0, 0, 128, 128, 4, got); CHECK(all_zero(got, sizeof got), "zero page not zero after the re-clear");
        /* review of the Vulkan side: the RGBA8 class shares one UNORM storage, so an sRGB clear through the image converts too */
        {   VkClearColorValue o; const float s[4] = {0.0f, 0.5f, 1.0f, 0.5f}, n[4] = {-1.0f, 0.0f, 0.5f, 1.0f}, uu[4] = {0.25f, 0.5f, 0.75f, 1.0f};
            CHECK(vk_sparse_rgba8_clear(VK_FORMAT_R8G8B8A8_SRGB, s, &o) && lrintf(o.float32[0] * 255) == 0 && lrintf(o.float32[1] * 255) == 188 &&
                  lrintf(o.float32[2] * 255) == 255 && lrintf(o.float32[3] * 255) == 128, "sRGB clear bytes %ld %ld %ld %ld, want 0 188 255 128",
                  lrintf(o.float32[0] * 255), lrintf(o.float32[1] * 255), lrintf(o.float32[2] * 255), lrintf(o.float32[3] * 255));
            CHECK(vk_sparse_rgba8_clear(VK_FORMAT_R8G8B8A8_SNORM, n, &o) && lrintf(o.float32[0] * 255) == 0x81 && lrintf(o.float32[2] * 255) == 0x40, "SNORM clear through rgba8_clear");
            CHECK(!vk_sparse_rgba8_clear(VK_FORMAT_R8G8B8A8_UNORM, uu, &o) && o.float32[0] == 0.25f && o.float32[3] == 1.0f, "UNORM clear converted"); }
        /* ASTC clears: the LDR void-extent block of the colour (the zero page's header, UNORM16 channels; sRGB: the byte twice) */
        {   uint8_t b[16]; const float cu[4] = {1.0f, 0.0f, 0.5f, 1.0f}, cs[4] = {0.5f, 0.5f, 0.5f, 0.5f};
            static const uint8_t hdr[8] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
            static const uint8_t wu[8] = {0xFF, 0xFF, 0x00, 0x00, 0x00, 0x80, 0xFF, 0xFF};
            vk_sparse_astc_clear_block(VK_FORMAT_ASTC_8x8_UNORM_BLOCK, cu, b);
            CHECK(!memcmp(b, hdr, 8) && !memcmp(b + 8, wu, 8), "ASTC UNORM clear block %02x%02x.. colour %02x%02x %02x%02x %02x%02x %02x%02x", b[0], b[1], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
            vk_sparse_astc_clear_block(VK_FORMAT_ASTC_8x8_SRGB_BLOCK, cs, b);
            CHECK(b[8] == 188 && b[9] == 188 && b[14] == 128 && b[15] == 128, "ASTC sRGB clear block colour %u/%u alpha %u/%u, want 188 and 128 twice", b[8], b[9], b[14], b[15]);
            const float z[4] = {0, 0, 0, 0}; uint8_t zf[16]; vk_sparse_astc_clear_block(VK_FORMAT_ASTC_8x8_UNORM_BLOCK, z, b); vk_sparse_zero_fill(VK_FORMAT_ASTC_8x8_UNORM_BLOCK, zf, 16);
            CHECK(!memcmp(b, zf, 16), "the colour 0 clear block is not the zero page's block");
            /* the zero pages of a partly mapped ASTC tile get void-extent blocks, the others keep their bytes */
            static uint8_t t[65536]; uint8_t zp[16] = {0}; zp[3] = zp[15] = 1; memset(t, 0, sizeof t); t[5 * 4096] = 0x77;
            vk_sparse_test_zero_pages(VK_FORMAT_ASTC_8x8_SRGB_BLOCK, t, zp, 16);
            CHECK(!memcmp(t + 3 * 4096, zf, 16) && !memcmp(t + 3 * 4096 + 4080, zf, 16) && !memcmp(t + 15 * 4096 + 2048, zf, 16) && t[5 * 4096] == 0x77 && !t[0],
                  "ASTC zero pages of a tile");
            vk_sparse_test_zero_pages(VK_FORMAT_R8G8B8A8_UNORM, t, zp, 16); CHECK(t[5 * 4096] == 0x77, "an RGBA8 tile changed"); }
    }
    item_end("T5.8", "RT-F1: SNORM clears through UNORM storage byte-exact; sRGB and SNORM clear values for the shared UNORM storage; ASTC void-extent clear blocks and zero pages of partly mapped tiles; zero pages cleared again after an RT write reached them");

    /* ---------------- T5.10 review of the boot7 fix ---------------- */
    item_begin();
    {
        pool_t *V2 = mk_virt(F_NOCPU | 0x20 | 0x80, 4096 * MB);   /* a pool of its own: finalizing it gives its whole-RT share back */
        vk_sparse_test_share(1ull << 40);   /* the allowance alone here; its share with the device page pool is T5.12 */
        vk_sp_plan p; vk_sp_route r;
        /* depth: the D16 shadow arrays (boot7 :934, :938) stay whole, as before P3 */
        tex_t td = mk_tex(V2, 0, 0x32, 512, 512, 101, 4, 300);
        r = vk_sparse_plan(&td, VK_FORMAT_D16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE && strstr(p.why, "depth"), "D16 512^2 x 101: route %d (%s)", r, p.why);
        td = mk_tex(V2, 0, 0x32, 256, 256, 401, 3, 301);
        r = vk_sparse_plan(&td, VK_FORMAT_D16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE, "D16 256^2 x 401: route %d (%s)", r, p.why);
        /* RG16 8192^2 x 5 levels (341 MiB), no sparse residency (boot7 :2604): whole within TOTK_OHOS_SPARSE_RT_WHOLE_MB */
        vk_sparse_test_deny_format(VK_FORMAT_R16G16_UNORM);
        vk_sparse_test_rt_whole(1600 * MB);
        tex_t rg[6]; uint64_t off = 0;
        for (int i = 0; i < 6; i++) { rg[i] = mk_tex(V2, off, 0x12, 8192, 8192, 1, 5, 310 + (uint64_t)i); off += (rg[i].L.size + TILE - 1) & ~(uint64_t)(TILE - 1); }
        CHECK(rg[0].L.size >= 300 * MB, "RG16 8192^2: %llu MiB", (unsigned long long)(rg[0].L.size >> 20));
        for (int i = 0; i < 4; i++) {
            r = vk_sparse_plan(&rg[i], VK_FORMAT_R16G16_UNORM, 0, &p);
            CHECK(r == VK_SP_ROUTE_WHOLE && p.want == VK_SP_ROUTE_RT && strstr(p.why, "sparse residency"), "RG16 #%d: route %d want %d (%s)", i, r, p.want, p.why);
        }
        tex_t again = rg[0]; again.serial = 399;   /* another texture object of the first storage: counted once */
        r = vk_sparse_plan(&again, VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE, "a second object of a storage made whole: route %d", r);
        r = vk_sparse_plan(&rg[4], VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_PLACEHOLDER, "the fifth RG16 (past 1,600 MiB): route %d", r);
        CHECK(vk_sparse_fallback_take(&rg[4], &p) == VK_SP_ROUTE_PLACEHOLDER, "fallback_take past the allowance");
        mtl_sparse_vpool_gone(V2);   /* its storages' share comes back */
        r = vk_sparse_plan(&rg[4], VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE, "after the pool was finalized: route %d", r);
        /* the GL check: GL + 341 MiB over 75 % of the kill line (32 % of MemTotal 12 GiB: 3,932 MiB, 75 % 2,949 MiB) */
        g_gl[3] = 12ull << 20; g_gl[0] = 2700ull << 10; g_gl_have = 1;
        r = vk_sparse_plan(&rg[5], VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_PLACEHOLDER, "GL near the line: route %d", r);
        g_gl[0] = 1000ull << 10;
        r = vk_sparse_plan(&rg[5], VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE, "GL with room: route %d", r);
        g_gl_have = 0;
        mtl_sparse_vpool_gone(V2);
        /* a texture route (ASTC) never takes the allowance */
        { vk_sp_plan q = p; q.want = VK_SP_ROUTE_TEX; q.va_bytes = 1454 * MB; CHECK(vk_sparse_fallback_take(&rg[5], &q) == VK_SP_ROUTE_PLACEHOLDER, "a TEX plan made whole"); }
        vk_sparse_test_deny_format(0);

        /* the TEX reserve: an RT image may not use it, a TEX image may (and not the RT reserve) */
        submit(); submit();
        vk_sp_stats st; vk_sparse_stats(&st);
        uint64_t rt = st.va_rt_bytes, tex = st.va_bytes - st.va_rt_bytes;
        vk_sp_plan q; memset(&q, 0, sizeof q); q.route = VK_SP_ROUTE_RT;
        vk_sparse_test_budget(rt + tex + 1024 * MB, 0); vk_sparse_test_tex_reserve(0);
        q.va_bytes = 2048 * MB; uint64_t pend = vk_sparse_budget_short(&q) - 1024 * MB;   /* what retired images still hold */
        vk_sparse_test_budget(rt + tex + pend + 1024 * MB, 0);
        q.va_bytes = 512 * MB; CHECK(vk_sparse_budget_short(&q) == 0, "RT 512 MiB without a TEX reserve: short %llu", (unsigned long long)vk_sparse_budget_short(&q));
        vk_sparse_test_tex_reserve(tex + 768 * MB);
        CHECK(vk_sparse_budget_short(&q) == 256 * MB, "RT 512 MiB with the TEX reserve: short %llu MiB, want 256", (unsigned long long)(vk_sparse_budget_short(&q) >> 20));
        q.route = VK_SP_ROUTE_TEX; q.va_bytes = 1024 * MB;
        CHECK(vk_sparse_budget_short(&q) == 0, "TEX 1,024 MiB inside the budget: short %llu", (unsigned long long)vk_sparse_budget_short(&q));
        vk_sparse_test_budget(rt + tex + pend + 1024 * MB, rt + 512 * MB);
        CHECK(vk_sparse_budget_short(&q) == 512 * MB, "TEX 1,024 MiB with an RT reserve of 512 MiB more: short %llu MiB, want 512", (unsigned long long)(vk_sparse_budget_short(&q) >> 20));
        vk_sparse_test_budget(7168 * MB, 1152 * MB); vk_sparse_test_tex_reserve(0);

        /* the zero-page guard */
        uint64_t gl = 2048ull << 10; g_vk_total = 500 * MB; g_gl[3] = 12ull << 20; g_gl_have = 1;
        vk_sparse_test_zero_all(1);
        g_gl[0] = gl; vk_sparse_test_zero_guard(20000, gl, g_vk_total, 3000000000ull);
        g_gl[0] = gl + (1200ull << 10); g_vk_total += 64 * MB;   /* GL +1,200 MiB, Vulkan memory +64: per place */
        CHECK(vk_sparse_test_zero_guard_check() == 0, "per-place accounting (GL +1,200 MiB for 20,000 places) left ZERO=all");
        vk_sparse_test_zero_all(1);
        g_gl[0] = gl; vk_sparse_test_zero_guard(20000, gl, g_vk_total, 7000000000ull);
        g_gl[0] = gl + (300ull << 10); g_vk_total += 300 * MB;   /* GL grows with the Vulkan memory only: once */
        CHECK(vk_sparse_test_zero_guard_check() == 1, "counted once, yet switched to unmap");
        g_gl[0] = gl + (3000ull << 10);
        CHECK(vk_sparse_test_zero_guard_check() == 1, "the guard decided again after its answer");
        vk_sparse_test_zero_all(1);
        g_gl[0] = gl; vk_sparse_test_zero_guard(2000, gl, g_vk_total, 20000000000ull);   /* 2,000 places: no answer either way yet */
        g_gl[0] = gl + (100ull << 10);
        CHECK(vk_sparse_test_zero_guard_check() == 1, "100 MiB over 2,000 places switched to unmap");
        g_gl[0] = gl + (400ull << 10);
        CHECK(vk_sparse_test_zero_guard_check() == 0, "400 MiB of GL past the Vulkan memory left ZERO=all");
        vk_sparse_test_zero_all(1); g_gl_have = 0;
        vk_sparse_test_zero_guard(20000, 0, 0, 0);
        CHECK(vk_sparse_test_zero_guard_check() == 1, "no GL reading: the guard must stay off");
    }
    item_end("T5.10", "review of the boot7 fix: depth stays whole; an RT without sparse residency is whole within TOTK_OHOS_SPARSE_RT_WHOLE_MB (once per storage, back at the pool's finalize, not past 75% of the kill line), a TEX never; the TEX reserve; the zero-page guard");

    /* ---------------- T5.11 the Maleoon's sparse answer (mkw-boot8: no native image at all) ---------------- */
    item_begin();
    {
        /* The probe's sparse_fmt.csv: every entry the phone gave named no aspect (aspectMask 0), block shape and flags filled
           in. The shapes of boot8's refusals, scaled: RGBA8 SNORM 6144^2 x 2 (:2636), R8 16384^2 (:3048), RG16 8192^2 (:3040),
           R16 8192^2 (:5099), and the 16-byte stand-in of the ASTC arrays (:2697; lavapipe has no ASTC). */
        pool_t *V3 = mk_virt(F_NOCPU | 0x20 | 0x80, 4096 * MB);
        static const struct { int fmt; VkFormat vf; uint32_t w, h, layers, levels, tw, th; } shp[] = {
            {0x26, VK_FORMAT_R8G8B8A8_SNORM, 2048, 2048, 2, 4, 128, 128}, {0x01, VK_FORMAT_R8_UNORM, 2048, 2048, 1, 4, 256, 256},
            {0x12, VK_FORMAT_R16G16_UNORM, 1024, 1024, 1, 4, 128, 128}, {0x06, VK_FORMAT_R16_UNORM, 1024, 1024, 1, 4, 256, 128},
            {0x2F, VK_FORMAT_R32G32B32A32_UINT, 1024, 1024, 2, 11, 64, 64}};
        enum { NS = sizeof shp / sizeof *shp };
        tex_t ts[NS]; uint64_t off = 0;
        for (int i = 0; i < NS; i++) {
            ts[i] = mk_tex(V3, off, shp[i].fmt, shp[i].w, shp[i].h, shp[i].layers, shp[i].levels, 500 + (uint64_t)i);
            off += (ts[i].L.size + TILE - 1) & ~(uint64_t)(TILE - 1);
        }
        static const struct { int q; const char *what; } qs[] = {{0, "lavapipe's answer"}, {1, "entries without an aspect"},
                                                                 {1 | 4, "entries without an aspect, 1.0 calls"}, {4, "1.0 calls"}};
        for (int k = 0; k < 4; k++) {
            vk_sparse_test_quirk(qs[k].q);
            for (int i = 0; i < NS; i++) {
                vk_sp_plan p; vk_sp_route r = vk_sparse_plan(&ts[i], shp[i].vf, 0, &p);
                CHECK(r == VK_SP_ROUTE_RT && p.block.width == shp[i].tw && p.block.height == shp[i].th, "%s: fmt %#x route %d block %ux%u (%s)", qs[k].what,
                      shp[i].fmt, r, p.block.width, p.block.height, p.why);
                CHECK(r != VK_SP_ROUTE_RT || (p.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), "%s: fmt %#x usage %#x without colour attachment", qs[k].what, shp[i].fmt, p.usage);
            }
        }
        /* boot8 again: the rule before the fix refuses exactly as the phone did */
        vk_sparse_test_quirk(1 | 8);
        for (int i = 0; i < NS; i++) {
            vk_sp_plan p; vk_sp_route r = vk_sparse_plan(&ts[i], shp[i].vf, 0, &p);
            CHECK(r != VK_SP_ROUTE_RT && strstr(p.why, "no sparse residency"), "the old rule: fmt %#x route %d (%s), want boot8's refusal", shp[i].fmt, r, p.why);
            CHECK(p.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, "a refused plan's usage %#x is not the planned one", p.usage);
        }
        CHECK(strstr(g_last_red, "The device per try") && strstr(g_last_red, "[aspect 0 block"), "the refusal line does not give the device's answer: %s", g_last_red);
        /* the images: made with the image's requirements naming no aspect either, block = NVN tile */
        vk_sparse_test_quirk(1 | 2);
        for (int i = 0; i < NS; i++) {
            timg o; memset(&o, 0, sizeof o); o.t = ts[i];
            vk_sp_route r = vk_sparse_plan(&o.t, shp[i].vf, 0, &o.p);
            if (r != VK_SP_ROUTE_RT) { CHECK(0, "fmt %#x not planned native: %s", shp[i].fmt, o.p.why); continue; }
            o.s = vk_sparse_img_create(&o.t, &o.p, &o.img);
            CHECK(o.s && vk_sparse_img_plan(o.s)->block.width == shp[i].tw, "fmt %#x: image not made (failure %d)", shp[i].fmt, vk_sparse_img_failure());
            if (o.s) { sync(&o); submit(); vk_sparse_img_retire(o.s); submit(); vkDestroyImage(g_dev, o.img, NULL); submit(); }
        }
        /* a format the device refuses: every try made (storage dropped, then no MUTABLE), all in the red line, the plan as planned */
        vk_sparse_test_quirk(1); vk_sparse_test_deny_format(VK_FORMAT_R16G16_UNORM); g_last_red[0] = 0;
        {   vk_sp_plan p; vk_sparse_plan(&ts[2], VK_FORMAT_R16G16_UNORM, 0, &p);
            int tries = 0; for (const char *c = g_last_red; (c = strstr(c, "usage 0x")); c++) tries++;
            CHECK(strstr(p.why, "no sparse residency") && tries >= 2 && (p.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT), "refused RG16: %d tries in the line, flags %#x (%s)",
                  tries, p.flags, p.why); }
        vk_sparse_test_deny_format(0); vk_sparse_test_quirk(0);
        mtl_sparse_vpool_gone(V3); submit(); submit();
    }
    item_end("T5.11", "mkw-boot8: sparse format entries without an aspect (the Maleoon's) are the colour entry: RGBA8 SNORM / R8 / RG16 / R16 / 16-byte targets native through both query versions, images made when their requirements name no aspect either; the old rule refuses them as the phone did; a refusal logs every try");

    /* ---------------- T5.12 the share of device pages and whole render targets ---------------- */
    item_begin();
    {
        pool_t *V4 = mk_virt(F_NOCPU | 0x20 | 0x80, 4096 * MB);
        uint64_t pool0 = 0, rtw0 = 0; vk_sparse_test_share_used(&pool0, &rtw0);
        CHECK(rtw0 == 0, "whole render targets still held: %llu MiB", (unsigned long long)(rtw0 >> 20));
        vk_sparse_test_deny_format(VK_FORMAT_R16G16_UNORM); vk_sparse_test_rt_whole(1600 * MB);
        tex_t rg = mk_tex(V4, 0, 0x12, 8192, 8192, 1, 5, 600);   /* 341 MiB */
        vk_sp_plan p; vk_sp_route r;
        vk_sparse_test_share(pool0 + 128 * MB);
        r = vk_sparse_plan(&rg, VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_PLACEHOLDER && strstr(g_last_red, "SHARE"), "an RG16 over the share with the pool: route %d (%s)", r, g_last_red);
        vk_sparse_test_share(pool0 + 400 * MB);
        r = vk_sparse_plan(&rg, VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_WHOLE, "an RG16 inside the share: route %d", r);
        uint64_t pool1 = 0, rtw1 = 0; vk_sparse_test_share_used(&pool1, &rtw1);
        CHECK(rtw1 == rg.L.size && pool1 == pool0, "share after the RG16: pool %llu rtw %llu MiB", (unsigned long long)(pool1 >> 20), (unsigned long long)(rtw1 >> 20));
        /* the pool may not grow into what the whole render target holds: no new 64 MiB block (page_alloc then refuses the page
           and the place reads the zero page, as at the pool cap: T5.7) */
        char why[160] = "";
        vk_sparse_test_share(pool1 + rtw1 + 32 * MB);   /* less than a block left */
        CHECK(!vk_sparse_test_block_try(why, sizeof why) && strstr(why, "SHARE"), "a block over the share: made, or refused for %s", why);
        vk_sparse_test_share(pool1 + rtw1 + 64 * MB);   /* exactly a block left */
        CHECK(vk_sparse_test_block_try(why, sizeof why), "a block inside the share refused: %s", why);
        vk_sparse_test_share(pool1 + 32 * MB);          /* without the RT a block would fit no more either */
        CHECK(!vk_sparse_test_block_try(why, sizeof why), "a block over the share made");
        /* the render target's pool goes: its share comes back */
        vk_sparse_test_share(pool1 + rtw1);
        CHECK(!vk_sparse_test_block_try(why, sizeof why), "a block made while the RT held the share");
        mtl_sparse_vpool_gone(V4);
        uint64_t pool2 = 0, rtw2 = 0; vk_sparse_test_share_used(&pool2, &rtw2);
        CHECK(rtw2 == 0, "the whole RT's share was not given back: %llu MiB", (unsigned long long)(rtw2 >> 20));
        CHECK(vk_sparse_test_block_try(why, sizeof why), "after the RT's pool went, a block is still refused: %s", why);
        /* and the RT allowance is still the cap of its own */
        vk_sparse_test_share(1ull << 40); vk_sparse_test_rt_whole(300 * MB);
        tex_t rg2 = mk_tex(V4, 0, 0x12, 8192, 8192, 1, 5, 601);
        r = vk_sparse_plan(&rg2, VK_FORMAT_R16G16_UNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_PLACEHOLDER && strstr(g_last_red, "RT_WHOLE_MB"), "an RG16 over the RT allowance: route %d (%s)", r, g_last_red);
        mtl_sparse_vpool_gone(V4); vk_sparse_test_rt_whole(1600 * MB);
        vk_sparse_test_deny_format(0); vk_sparse_test_share(1600 * MB);
    }
    item_end("T5.12", "mkw-boot8 budget: whole render targets and the device page pool share TOTK_OHOS_SPARSE_SHARE_MB: an RT is not made whole over a pool that holds the share, the pool gets no block that would take what whole RTs hold, the share comes back when the RT's pool goes; the allowance still caps alone");

    /* ---------------- T5.13 whole images in the memory line ---------------- */
    item_begin();
    {
        static int k1, k2, k3, k4;
        vk_sparse_whole_note(&k1, 31520, 6144, 6144, 2, 0x26, 382 * MB, 1, 1);
        vk_sparse_whole_note(&k2, 34149, 8192, 8192, 1, 0x12, 341 * MB, 1, 1);
        vk_sparse_whole_note(&k3, 31405, 512, 512, 101, 0x32, 69 * MB, 1, 1);
        vk_sparse_whole_note(&k4, 777, 256, 256, 1, 0x25, 1 * MB, 0, 1);
        vk_sparse_whole_note(&k4, 777, 256, 256, 1, 0x25, 1 * MB, 0, 1);   /* noted twice: counted once */
        uint64_t b = 0, rb = 0; uint32_t n = 0; char text[600];
        vk_sparse_test_whole(&b, &rb, &n, text, sizeof text);
        CHECK(n == 4 && b == 793 * MB && rb == 792 * MB, "whole: %u images %llu MiB (RT %llu)", n, (unsigned long long)(b >> 20), (unsigned long long)(rb >> 20));
        const char *a1 = strstr(text, "ser 31520"), *a2 = strstr(text, "ser 34149"), *a3 = strstr(text, "ser 31405");
        CHECK(a1 && a2 && a3 && a1 < a2 && a2 < a3 && !strstr(text, "ser 777") && strstr(text, "share"), "text: %s", text);
        printf("  %s\n", text);
        /* review of the boot8 fix: an image on shared family memory is shown apart, not added; a re-note (img_upgrade) updates */
        static int k5;
        vk_sparse_whole_note(&k5, 888, 3072, 3072, 2, 0x26, 95 * MB, 1 | 2, 1);
        vk_sparse_test_whole(&b, &rb, &n, text, sizeof text);
        CHECK(n == 5 && b == 793 * MB && rb == 792 * MB && strstr(text, "1 more on shared family memory, 95 MiB") && !strstr(text, "ser 888"),
              "a family image: %u images %llu MiB (RT %llu): %s", n, (unsigned long long)(b >> 20), (unsigned long long)(rb >> 20), text);
        vk_sparse_whole_note(&k5, 888, 3072, 3072, 2, 0x26, 96 * MB, 1, 1);   /* made again with memory of its own */
        vk_sparse_whole_note(&k4, 777, 256, 256, 1, 0x25, 2 * MB, 0, 1);      /* made again larger */
        vk_sparse_test_whole(&b, &rb, &n, text, sizeof text);
        CHECK(n == 5 && b == (793 + 96 + 1) * MB && rb == (792 + 96) * MB && strstr(text, "0 more on shared family memory, 0 MiB"),
              "after the re-notes: %u images %llu MiB (RT %llu): %s", n, (unsigned long long)(b >> 20), (unsigned long long)(rb >> 20), text);
        vk_sparse_whole_note(&k5, 0, 0, 0, 0, 0, 0, 0, 0);
        vk_sparse_whole_note(&k2, 0, 0, 0, 0, 0, 0, 0, 0);
        vk_sparse_whole_note(&k1, 0, 0, 0, 0, 0, 0, 0, 0); vk_sparse_whole_note(&k3, 0, 0, 0, 0, 0, 0, 0, 0); vk_sparse_whole_note(&k4, 0, 0, 0, 0, 0, 0, 0, 0);
        vk_sparse_test_whole(&b, &rb, &n, NULL, 0);
        CHECK(n == 0 && b == 0 && rb == 0, "after the retires: %u images %llu bytes", n, (unsigned long long)b);
    }
    item_end("T5.13", "mkw-boot8 review: whole images noted once, retired, totalled (render targets apart) with the three largest and the share's parts for the memory line and the 300-frame report; one on shared family memory shown apart, a re-note updates the size");

    /* ---------------- T5.14 bind infos and a failed vkQueueBindSparse (review of the boot8 fix) ---------------- */
    item_begin();
    {
        /* RGBA8 SNORM 1024^2 x 2 (128 places), every place mapped onto random bytes, binds in bind infos of 7 */
        uint64_t off = 3072 * MB;
        pool_t *P5 = mk_phys(F_CACHED, 16 * MB, 1);
        timg E5;
        CHECK(mk_img(&E5, V, off, 0x26, VK_FORMAT_R8G8B8A8_SNORM, 1024, 1024, 2, 1, 700), "E5 not native");
        if (E5.s) {
            const nvn_sp_geom *g = &E5.p.geom;
            CHECK(vmap(V, P5, 0, off, E5.t.L.size), "map E5");
            vk_sp_stats a; vk_sparse_stats(&a);
            vk_sparse_test_bind_chunk(7, 0);
            sync(&E5); submit();
            vk_sp_stats b; vk_sparse_stats(&b);
            uint32_t binds = (uint32_t)(b.binds - a.binds);
            CHECK(binds >= g->per_layer * 2 && b.bind_infos - a.bind_infos >= (binds + 6) / 7, "%u binds in %llu bind infos (chunk 7)", binds, (unsigned long long)(b.bind_infos - a.bind_infos));
            check_place(&E5, 0, 0, 0, 0, "E5 after chunked binds"); check_place(&E5, 1, 0, 7, 7, "E5 layer 1 after chunked binds");
            /* the next vkQueueBindSparse fails (out of memory, nothing done): tried again after vkQueueWaitIdle in bind infos of 64 */
            CHECK(vmap(V, P5, 8 * MB, off, E5.t.L.size), "remap E5");
            vk_sparse_test_bind_chunk(7, 1);
            sync(&E5); submit();
            vk_sp_stats c; vk_sparse_stats(&c);
            CHECK(c.bind_retries == b.bind_retries + 1, "bind retries %llu -> %llu", (unsigned long long)b.bind_retries, (unsigned long long)c.bind_retries);
            check_place(&E5, 0, 0, 3, 5, "E5 after a failed and retried bind"); check_place(&E5, 1, 0, 7, 0, "E5 layer 1 after the retry");
            printf("  %u binds in %llu bind infos of 7; a failed call tried again: %llu retries\n", binds, (unsigned long long)(b.bind_infos - a.bind_infos),
                   (unsigned long long)(c.bind_retries - b.bind_retries));
            vk_sparse_test_bind_chunk(1024, 0);
            vk_sparse_img_retire(E5.s); submit(); vkDestroyImage(g_dev, E5.img, NULL); submit();
            CHECK(vmap(V, NULL, 0, off, E5.t.L.size), "unmap E5");
        }
    }
    item_end("T5.14", "review of the boot8 fix: a batch cut into bind infos of TOTK_OHOS_SPARSE_BIND_CHUNK chained on the bind timeline binds every place; a vkQueueBindSparse that fails out of memory is tried again (queue idle, bind infos of 64) and the places read back right");

    /* ---------------- T5.15 untouched physical memory is not read (review of the boot8 fix) ---------------- */
    item_begin();
    {
        /* a CPU-visible physical pool of shared anonymous memory (the guest's kind): run 0 written, runs 1-3 never touched */
        uint64_t off = 3200 * MB;
        pool_t *P6 = calloc(1, sizeof *P6);
        P6->magic = POOL_MAGIC; P6->flags = F_CACHED | F_PHYS; P6->size = 4 * MB;
        P6->mem = mmap(NULL, P6->size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        CHECK(P6->mem != MAP_FAILED, "shared anonymous pool");
        fill_rnd(P6->mem, TILE);
        nvn_sparse_phys_add(P6);
        timg H;
        CHECK(mk_img(&H, V, off, 0x01, VK_FORMAT_R8_UNORM, 1024, 1024, 1, 1, 710), "H not native");   /* R8: 256^2 tiles, 4 x 4 places */
        if (H.s) {
            const nvn_sp_geom *g = &H.p.geom;
            uint64_t t0 = nvn_sparse_tile_offset(g, 0, 0, 0, 0), t1 = nvn_sparse_tile_offset(g, 0, 0, 1, 0), t2 = nvn_sparse_tile_offset(g, 0, 0, 2, 0);
            CHECK(vmap(V, P6, 0, off + t0, TILE) && vmap(V, P6, TILE, off + t1, TILE) && vmap(V, P6, 2 * TILE, off + t2, TILE), "map H");
            vk_sp_stats a; vk_sparse_stats(&a);
            sync(&H); submit();
            vk_sp_stats b; vk_sparse_stats(&b);
            unsigned char v[16]; int res1 = 0, res2 = 0;
            mincore(P6->mem + TILE, TILE, v); for (int i = 0; i < 16; i++) res1 += v[i] & 1;
            mincore(P6->mem + 2 * TILE, TILE, v); for (int i = 0; i < 16; i++) res2 += v[i] & 1;
            CHECK(b.hole_skips - a.hole_skips == 2 && !res1 && !res2, "untouched runs: %llu skipped, %d + %d pages made resident", (unsigned long long)(b.hole_skips - a.hole_skips), res1, res2);
            check_place(&H, 0, 0, 0, 0, "H written run"); check_place(&H, 0, 0, 1, 0, "H untouched run (zeros)"); check_place(&H, 0, 0, 2, 0, "H untouched run 2 (zeros)");
            /* the CPU writes run 1, the game maps it again: read now (hashed as zeros, resident now) */
            fill_rnd(P6->mem + TILE, TILE);
            CHECK(vmap(V, P6, TILE, off + t1, TILE), "remap H tile 1");
            sync(&H); submit();
            check_place(&H, 0, 0, 1, 0, "H run 1 after the CPU wrote it");
            /* the switch off: an untouched run is read (and so allocated), as before */
            vk_sparse_test_hole_skip(0);
            uint64_t t3 = nvn_sparse_tile_offset(g, 0, 0, 3, 0);
            CHECK(vmap(V, P6, 3 * TILE, off + t3, TILE), "map H tile 3");
            sync(&H); submit();
            int res3 = 0; mincore(P6->mem + 3 * TILE, TILE, v); for (int i = 0; i < 16; i++) res3 += v[i] & 1;
            CHECK(res3 == 16, "TOTK_OHOS_SPARSE_HOLE_SKIP=0: the untouched run was not read (%d pages resident)", res3);
            check_place(&H, 0, 0, 3, 0, "H run 3 read");
            printf("  untouched runs: %llu uploaded from the zero page with %d pages made resident; read with the switch off: %d of 16 resident\n",
                   (unsigned long long)(b.hole_skips - a.hole_skips), res1 + res2, res3);
            vk_sparse_test_hole_skip(1);
            vk_sparse_img_retire(H.s); submit(); vkDestroyImage(g_dev, H.img, NULL); submit();
            CHECK(vmap(V, NULL, 0, off, H.t.L.size), "unmap H");
        }
    }
    item_end("T5.15", "review of the boot8 fix: fresh shared pages of untouched guest memory (mincore) are uploaded from the zero page without reading (nothing allocated) and read back as zeros; a later CPU write is uploaded; TOTK_OHOS_SPARSE_HOLE_SKIP=0 reads them as before");

    /* ---------------- T5.16 vkCreateImage's tries (review of the boot8 fix) ---------------- */
    item_begin();
    {
        uint64_t off = 3300 * MB;
        tex_t tr = mk_tex(V, off, 0x26, 1024, 1024, 2, 1, 720);
        vk_sp_plan p; vk_sp_route r = vk_sparse_plan(&tr, VK_FORMAT_R8G8B8A8_SNORM, 0, &p);
        CHECK(r == VK_SP_ROUTE_RT && p.nviews >= 2 && (p.usage & VK_IMAGE_USAGE_STORAGE_BIT), "RGBA8 SNORM RT plan: route %d views %u usage %#x", r, p.nviews, p.usage);
        static const struct { int bits; uint32_t nviews; int mutable_, ok, fail; const char *what; } cs[] = {
            {1, 0, 1, 1, 0, "lists refused: no list, MUTABLE kept (an RT)"},
            {1 | 2, 0, 0, 1, 0, "lists and MUTABLE refused: neither"},
            {4, 0, 0, 0, VK_SP_FAIL_BUDGET, "out of memory: no narrower try, a budget failure (tried again later)"}};
        for (int i = 0; i < 3; i++) {
            vk_sparse_test_create_refuse(cs[i].bits);
            VkImage img = VK_NULL_HANDLE; vk_sp_img *sp = vk_sparse_img_create(&tr, &p, &img);
            vk_sparse_test_create_refuse(0);
            if (!cs[i].ok) { CHECK(!sp && vk_sparse_img_failure() == cs[i].fail, "%s: made %d, failure %d", cs[i].what, sp != NULL, vk_sparse_img_failure()); continue; }
            const vk_sp_plan *m = sp ? vk_sparse_img_plan(sp) : NULL;
            CHECK(m && m->nviews == cs[i].nviews && !!(m->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == cs[i].mutable_ && (m->usage & VK_IMAGE_USAGE_STORAGE_BIT),
                  "%s: made %d, views %u flags %#x usage %#x", cs[i].what, sp != NULL, m ? m->nviews : 0, m ? m->flags : 0, m ? m->usage : 0);
            if (sp) { submit(); vk_sparse_img_retire(sp); submit(); vkDestroyImage(g_dev, img, NULL); submit(); }
        }
    }
    item_end("T5.16", "review of the boot8 fix: vkCreateImage goes down the device query's tries (no list, then no MUTABLE, then without storage) keeping storage longest; out of memory is a budget failure, tried again later");

    /* ---------------- validation ---------------- */
    item_begin();
    vk_sparse_report(1);
    vkDeviceWaitIdle(g_dev);
    CHECK(g_vk_errors == 0, "%d validation errors", g_vk_errors);
    item_end("T5.9", "Khronos validation layer: zero errors");
    for (uint32_t l = 0; l < 11; l++) free(lin[l]);
    printf("  validation: %d errors, %d warnings\n", g_vk_errors, g_vk_warnings);
    return finish();
}
