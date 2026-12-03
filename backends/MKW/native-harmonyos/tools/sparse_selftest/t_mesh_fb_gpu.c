/* G6: TOTK_OHOS_MESH_FB_BATCH's copies on lavapipe (docs/design/P10-gpu-cost-2026-12-01.md 2.6; overlay
   android/gfx/vk_mesh_fb.h, the plan vk_draw.c's mesh_feedback_batch records). The command sequence of vk_draw.c's mesh
   runs is recorded with the same Vulkan calls, only the kernels are stand-ins (t_mesh_fb.comp): a run starts with
   vk_barrier_all (mesh_draw); each draw copies its indirect record's count into its control block's MESH_C_TDISP word,
   then, behind a barrier, its kernel reads it and writes MESH_C_DISP; with full barriers vk_barrier_all follows the
   kernel. Today (A) a 2-region copy into the draw's feedback site follows that; batched (B) one vkCmdCopyBuffer per
   control-block buffer at the run's end, from vk_mesh_fb_plan, with no barrier before it in full mode (review of 2.6)
   and mesh_feedback_flush's compute -> transfer barrier in narrow mode. The feedback buffer (all 512 sites) is compared
   with what the CPU expects: each site's last draw in command order. Khronos validation with synchronization
   validation (when the container has them): any error fails the item, except in the negative controls.
     G6.1 the race run, 68 draws on 12 sites in one buffer, full barriers: A and B right, B one copy of 24 regions.
     G6.2 negative control: the 136 regions without the dedupe (each draw planned alone, newest first) in one copy: some
          sites keep an older draw's words (the dedupe is required; the order of one copy's regions is not defined).
     G6.3 control blocks in two and three buffers (a new arena chunk mid-run): one copy per buffer, right.
     G6.4 narrow barriers (TOTK_OHOS_MESH_BARRIER=narrow): no barrier after the kernels, the one compute -> transfer
          barrier before the batched copy: right, no hazard. Negative control: without that barrier synchronization
          validation reports a hazard (what full mode's vk_barrier_all after the last kernel provides).
     G6.5 the queue limit: 130 draws in runs of 97 (head + MESH_Q, stop = OP_COUNT_) and 33, shared sites: right; 97
          unique sites: one copy of 194 regions (the 2 * (MESH_Q + 1) array), right.
     G6.6 TOTK_OHOS_MESH_AHEAD=0: 68 runs of one draw on 12 sites: right, no hazard (each run's start barrier orders the
          last run's copy into the same site).
     G6.7 failed draws (kernels missing or building: no commands, no copy) among the race run's: right. */
#include <vulkan/vulkan.h>
#include "vk_mesh_fb.h"
#include "selftest.h"

enum { MESH_C_TDISP = 4, MESH_C_DISP = 8, MESH_C_WORDS = 20, MESH_SITES = 512, MESH_Q = 96, RUN_MAX = MESH_Q + 1 };
enum { NBUF = 3, CTRL_BLOCKS = 512, MAXD = 256 };

static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam;
static VkPhysicalDeviceMemoryProperties memp; static VkCommandPool cpool; static unsigned g_vk_errors, g_vk_hazards;
static int g_validation, g_sync_validation, g_quiet;   /* g_quiet: a negative control's expected errors are counted, not printed */
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        g_vk_errors++;
        if (d->pMessageIdName && strstr(d->pMessageIdName, "SYNC-HAZARD")) g_vk_hazards++;
        if (!g_quiet && g_vk_errors <= 6) fprintf(stderr, "    validation: %.400s\n", d->pMessage);
    }
    return VK_FALSE;
}
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memp.memoryTypeCount; i++) if ((bits >> i & 1) && (memp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static int layer_has_ext(const char *layer, const char *name) {
    uint32_t n = 0; if (vkEnumerateInstanceExtensionProperties(layer, &n, NULL) || !n) return 0;
    VkExtensionProperties *p = calloc(n, sizeof *p); int found = 0;
    if (!vkEnumerateInstanceExtensionProperties(layer, &n, p)) for (uint32_t i = 0; i < n; i++) found |= !strcmp(p[i].extensionName, name);
    free(p); return found;
}
static const char *setup(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    uint32_t nl = 0; vkEnumerateInstanceLayerProperties(&nl, NULL);
    VkLayerProperties *lp = calloc(nl ? nl : 1, sizeof *lp); vkEnumerateInstanceLayerProperties(&nl, lp);
    for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) g_validation = 1;
    free(lp);
    static const char *layer = "VK_LAYER_KHRONOS_validation";
    const char *exts[2] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME, NULL}; uint32_t nexts = 1;
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
        .pfnUserCallback = on_message};
    static const VkValidationFeatureEnableEXT sync_on = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT vf = {VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT, .enabledValidationFeatureCount = 1, .pEnabledValidationFeatures = &sync_on};
    if (g_validation) {
        ici.pNext = &mci; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer;
        if (layer_has_ext(layer, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME)) { exts[nexts++] = VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME; mci.pNext = &vf; g_sync_validation = 1; }
        ici.enabledExtensionCount = nexts; ici.ppEnabledExtensionNames = exts;
    }
    if (vkCreateInstance(&ici, NULL, &inst)) return "no Vulkan instance";
    if (g_validation) {
        PFN_vkCreateDebugUtilsMessengerEXT make = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
        static VkDebugUtilsMessengerEXT m; mci.pNext = NULL; if (!make || make(inst, &mci, NULL, &m)) g_validation = g_sync_validation = 0;
    }
    printf("  Khronos validation: %s\n", !g_validation ? "not in this container" : g_sync_validation ? "on, with synchronization validation (an error fails the item)" : "on, without synchronization validation");
    uint32_t n = 4; VkPhysicalDevice pds[4]; if (vkEnumeratePhysicalDevices(inst, &n, pds) || !n) return "no Vulkan device"; pd = pds[0];
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .synchronization2 = 1};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no compute queue";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue); vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    return vkCreateCommandPool(dev, &cpi, NULL, &cpool) ? "no command pool" : NULL;
}
typedef struct { VkBuffer b; VkDeviceMemory m; uint8_t *p; VkDeviceSize n; } buf_t;
static buf_t mk_buf(VkDeviceSize n, VkBufferUsageFlags use) {
    buf_t h = {.n = n};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = use | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vkCreateBuffer(dev, &bi, NULL, &h.b)) { fprintf(stderr, "vkCreateBuffer\n"); exit(2); }
    VkMemoryRequirements q; vkGetBufferMemoryRequirements(dev, h.b, &q);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = q.size, .memoryTypeIndex = mem_type(q.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &ai, NULL, &h.m) || vkBindBufferMemory(dev, h.b, h.m, 0) || vkMapMemory(dev, h.m, 0, n, 0, (void **)&h.p)) { fprintf(stderr, "buffer memory\n"); exit(2); }
    return h;
}
static void free_buf(buf_t *h) { vkUnmapMemory(dev, h->m); vkDestroyBuffer(dev, h->b, NULL); vkFreeMemory(dev, h->m, NULL); memset(h, 0, sizeof *h); }
static void barrier(VkCommandBuffer c, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = ss, .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb}; vkCmdPipelineBarrier2(c, &di);
}
static void barrier_all(VkCommandBuffer c) {   /* nvn_vk.c vk_barrier_all */
    barrier(c, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}
/* vk_draw.c mesh_barrier (narrow): from 0 a transfer's write, 1 a kernel's; to bit 0 a kernel and its indirect record, bit 1 a transfer */
static void mesh_barrier_narrow(VkCommandBuffer c, int from, int to) {
    VkPipelineStageFlags2 ds = 0; VkAccessFlags2 da = 0;
    if (to & 1) { ds |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT; da |= VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT; }
    if (to & 2) { ds |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; da |= VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT; }
    barrier(c, from ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, from ? VK_ACCESS_2_SHADER_WRITE_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT, ds, da);
}

static VkPipeline g_pipe; static VkPipelineLayout g_layout; static VkDescriptorSetLayout g_dsl; static VkDescriptorPool g_dpool;
static buf_t g_ctrl[NBUF], g_rec, g_fb; static VkDescriptorSet g_set[NBUF];

typedef struct { uint32_t site; int ok, buf; uint32_t tdisp, disp; } draw_t;
enum { M_TODAY, M_BATCH, M_NODEDUPE, M_NARROW, M_NARROW_NOBARRIER };
typedef struct { int copies, regions, refused; } rec_stats;

/* Records a frame of n draws cut into runs of run_max, in mode m, submits it and waits. */
static void frame(const draw_t *d, int n, int run_max, int m, rec_stats *st) {
    int narrow = m == M_NARROW || m == M_NARROW_NOBARRIER;
    uint32_t used[NBUF] = {0};
    for (int i = 0; i < n; i++) ((uint32_t *)g_rec.p)[i] = d[i].tdisp;   /* the indirect records (host writes before the submission) */
    memset(g_fb.p, 0xEE, MESH_SITES * 8);
    for (int k = 0; k < NBUF; k++) memset(g_ctrl[k].p, 0, g_ctrl[k].n);
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer c; vkAllocateCommandBuffers(dev, &ai, &c);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(c, &bi);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe);
    static vk_mesh_fb_in in[RUN_MAX]; static VkBuffer src[RUN_MAX];
    static vk_mesh_fb_region reg[2 * RUN_MAX]; static vk_mesh_fb_group grp[RUN_MAX]; static VkBufferCopy r[2 * RUN_MAX];
    for (int at = 0; at < n; ) {
        int len = n - at < run_max ? n - at : run_max;
        barrier_all(c);   /* mesh_draw: a run starts with vk_barrier_all */
        for (int i = at; i < at + len; i++) {
            const draw_t *e = &d[i]; int j = i - at;
            uint32_t coff = used[e->buf]; used[e->buf] += MESH_C_WORDS * 4;
            src[j] = g_ctrl[e->buf].b;
            in[j] = (vk_mesh_fb_in){(uint64_t)g_ctrl[e->buf].b, coff + 4u * MESH_C_DISP, coff + 4u * MESH_C_TDISP, e->site, e->ok, e->ok};
            if (!e->ok) continue;   /* mesh_dispatch failed before recording anything */
            VkBufferCopy rc = {4ull * i, coff + 4u * MESH_C_TDISP, 4};   /* the indirect record's count into the control block */
            vkCmdCopyBuffer(c, g_rec.b, g_ctrl[e->buf].b, 1, &rc);
            if (narrow) mesh_barrier_narrow(c, 0, 1); else barrier_all(c);
            vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, g_layout, 0, 1, &g_set[e->buf], 0, NULL);
            uint32_t pc[4] = {coff / 4, e->disp, 0, 0};
            vkCmdPushConstants(c, g_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pc);
            vkCmdDispatch(c, 1, 1, 1);
            if (narrow) continue;   /* narrow: nothing after a kernel that writes no game storage */
            barrier_all(c);
            if (m == M_TODAY) {
                VkBufferCopy fr[2] = {{coff + 4u * MESH_C_DISP, 8ull * e->site, 4}, {coff + 4u * MESH_C_TDISP, 8ull * e->site + 4, 4}};
                vkCmdCopyBuffer(c, g_ctrl[e->buf].b, g_fb.b, 2, fr);
                st->copies++; st->regions += 2;
            }
        }
        if (m == M_NODEDUPE) {   /* each draw planned alone, newest first, all in one copy (one buffer) */
            int nr = 0;
            for (int j = len - 1; j >= 0; j--) {
                vk_mesh_fb_sum s; vk_mesh_fb_group g1;
                if (vk_mesh_fb_plan(&in[j], 1, MESH_SITES, reg + nr, 2, &g1, 1, &s) == 1) nr += s.regions;
            }
            for (int k = 0; k < nr; k++) r[k] = (VkBufferCopy){reg[k].src_off, reg[k].dst_off, reg[k].size};
            if (nr) { vkCmdCopyBuffer(c, src[0], g_fb.b, (uint32_t)nr, r); st->copies++; st->regions += nr; }
        } else if (m != M_TODAY) {   /* vk_draw.c mesh_feedback_batch */
            vk_mesh_fb_sum s;
            int ng = vk_mesh_fb_plan(in, len, MESH_SITES, reg, 2 * RUN_MAX, grp, RUN_MAX, &s);
            if (ng < 0) st->refused++;
            else if (ng) {
                for (int k = 0; k < s.regions; k++) r[k] = (VkBufferCopy){reg[k].src_off, reg[k].dst_off, reg[k].size};
                if (m == M_NARROW) mesh_barrier_narrow(c, 1, 2);   /* the kernels' control blocks -> the copies */
                for (int k = 0; k < ng; k++) vkCmdCopyBuffer(c, src[grp[k].entry], g_fb.b, (uint32_t)grp[k].count, r + grp[k].first);
                st->copies += ng; st->regions += s.regions;
            }
        }
        at += len;
    }
    barrier(c, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    vkEndCommandBuffer(c);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence f; vkCreateFence(dev, &fi, NULL, &f);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    if (vkQueueSubmit(queue, 1, &si, f) || vkWaitForFences(dev, 1, &f, VK_TRUE, UINT64_MAX)) { fprintf(stderr, "submit\n"); exit(2); }
    vkDestroyFence(dev, f, NULL); vkFreeCommandBuffers(dev, cpool, 1, &c);
}
/* what each site must hold: its last draw in command order (the kernel's DISP is disp ^ (tdisp << 16)) */
static void expected(const draw_t *d, int n, uint32_t *fb) {
    memset(fb, 0xEE, MESH_SITES * 8);
    for (int i = 0; i < n; i++) if (d[i].ok) { fb[2 * d[i].site] = d[i].disp ^ (d[i].tdisp << 16); fb[2 * d[i].site + 1] = d[i].tdisp; }
}
static size_t diff_bytes(const uint32_t *want) {
    size_t k = 0; const uint8_t *a = g_fb.p, *b = (const uint8_t *)want;
    for (size_t i = 0; i < MESH_SITES * 8; i++) k += a[i] != b[i];
    return k;
}
/* Runs the frame in mode m: bytes that differ from the expected feedback, validation errors and hazards. */
typedef struct { size_t diff; unsigned errors, hazards; rec_stats st; } result;
static result run(const draw_t *d, int n, int run_max, int m) {
    result res = {0}; uint32_t want[MESH_SITES * 2];
    unsigned e0 = g_vk_errors, h0 = g_vk_hazards;
    frame(d, n, run_max, m, &res.st);
    expected(d, n, want); res.diff = diff_bytes(want);
    res.errors = g_vk_errors - e0; res.hazards = g_vk_hazards - h0;
    return res;
}
static uint32_t race_site(int i) { return (uint32_t)(i % 12) * 37 % MESH_SITES + 3; }
static void race_draws(draw_t *d, int n, int unique) {
    for (int i = 0; i < n; i++) d[i] = (draw_t){unique ? (uint32_t)(i * 5 + 1) % MESH_SITES : race_site(i), 1, 0, (uint32_t)(i * 5 + 1), (uint32_t)(i * 7 + 3)};
}
static void say(const char *what, result x) {
    printf("    %-44s %zu bytes differ, %d copies of %d regions, %d refused, validation errors %u (hazards %u)\n", what, x.diff, x.st.copies, x.st.regions, x.st.refused, x.errors, x.hazards);
}

static VkShaderModule load_spv(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "no %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *code = malloc((size_t)n); if (fread(code, 1, (size_t)n, f) != (size_t)n) exit(2); fclose(f);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n, .pCode = code};
    VkShaderModule m; if (vkCreateShaderModule(dev, &mi, NULL, &m)) exit(2); free(code); return m;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: t_mesh_fb_gpu t_mesh_fb.comp.spv\n"); return 2; }
    const char *why = setup();
    if (why) { item_skip("G6", "mesh feedback copies on lavapipe", why); return 0; }
    VkShaderModule mod = load_spv(argv[1]);
    VkDescriptorSetLayoutBinding bb = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &bb};
    vkCreateDescriptorSetLayout(dev, &li, NULL, &g_dsl);
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    vkCreatePipelineLayout(dev, &pli, NULL, &g_layout);
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}, .layout = g_layout};
    if (vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_pipe)) { fprintf(stderr, "pipeline\n"); return 2; }
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NBUF};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = NBUF, .poolSizeCount = 1, .pPoolSizes = &ps};
    vkCreateDescriptorPool(dev, &dpi, NULL, &g_dpool);
    for (int k = 0; k < NBUF; k++) {
        g_ctrl[k] = mk_buf(CTRL_BLOCKS * MESH_C_WORDS * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        VkDescriptorSetAllocateInfo sai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dpool, .descriptorSetCount = 1, .pSetLayouts = &g_dsl};
        vkAllocateDescriptorSets(dev, &sai, &g_set[k]);
        VkDescriptorBufferInfo dbi = {g_ctrl[k].b, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set[k], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi};
        vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    g_rec = mk_buf(MAXD * 4, 0); g_fb = mk_buf(MESH_SITES * 8, 0);
    static draw_t d[MAXD];
    int strict = g_validation;   /* an error fails an item only where the layer runs */

    item_begin(); {   /* G6.1 */
        race_draws(d, 68, 0);
        result a = run(d, 68, RUN_MAX, M_TODAY), b = run(d, 68, RUN_MAX, M_BATCH);
        say("G6.1 today (a copy after each kernel):", a); say("G6.1 batched (full barriers, none added):", b);
        CHECK(!a.diff && !b.diff, "today %zu, batched %zu bytes differ from the expected feedback", a.diff, b.diff);
        CHECK(a.st.copies == 68 && b.st.copies == 1 && b.st.regions == 24, "copies: today %d, batched %d of %d regions", a.st.copies, b.st.copies, b.st.regions);
        if (strict) CHECK(!a.errors && !b.errors, "validation errors: today %u, batched %u", a.errors, b.errors);
    } item_end("G6.1", "the race run, 68 draws on 12 sites, full barriers: today's 68 copies and one batched copy of 24 regions (no barrier added) give the expected feedback, no validation error");

    item_begin(); {   /* G6.2 */
        race_draws(d, 68, 0);
        g_quiet = 1; result x = run(d, 68, RUN_MAX, M_NODEDUPE); g_quiet = 0;
        say("G6.2 negative control, no dedupe:", x);
        CHECK(x.st.regions == 136 && x.diff > 0, "without the dedupe: %d regions, %zu bytes differ (expected > 0)", x.st.regions, x.diff);
    } item_end("G6.2", "negative control: the 136 regions without the dedupe in one copy leave older draws' words (the dedupe is required)");

    item_begin(); {   /* G6.3 */
        static const int want_copies[3] = {2, 3, 2};
        for (int v = 0; v < 3; v++) {
            race_draws(d, 68, 0);
            for (int i = 0; i < 68; i++) d[i].buf = v == 0 ? i >= 60 : v == 1 ? (i < 20 ? 0 : i < 60 ? 1 : i < 64 ? 2 : 0) : (i / 5) % 2;
            result x = run(d, 68, RUN_MAX, M_BATCH);
            char what[64]; snprintf(what, sizeof what, "G6.3 variant %d (%d buffers hold last draws):", v, want_copies[v]); say(what, x);
            CHECK(!x.diff && x.st.copies == want_copies[v] && x.st.regions == 24, "variant %d: %zu bytes differ, %d copies", v, x.diff, x.st.copies);
            if (strict) CHECK(!x.errors, "variant %d: %u validation errors", v, x.errors);
        }
    } item_end("G6.3", "control blocks in two and three buffers (a new arena chunk mid-run): one copy per buffer, the expected feedback, no validation error");

    item_begin(); {   /* G6.4 */
        race_draws(d, 68, 0);
        result x = run(d, 68, RUN_MAX, M_NARROW);
        say("G6.4 narrow, compute -> transfer barrier:", x);
        CHECK(!x.diff && x.st.copies == 1 && x.st.regions == 24, "narrow: %zu bytes differ, %d copies", x.diff, x.st.copies);
        if (strict) CHECK(!x.errors, "narrow: %u validation errors", x.errors);
    } item_end("G6.4", "narrow barriers: no barrier after the kernels, one compute -> transfer barrier before the batched copy: the expected feedback, no validation error");
    if (g_sync_validation) {
        item_begin();
        g_quiet = 1; result x = run(d, 68, RUN_MAX, M_NARROW_NOBARRIER); g_quiet = 0;
        say("G6.4n negative control, no barrier:", x);
        CHECK(x.hazards > 0, "synchronization validation reported no hazard for the copy without its barrier");
        item_end("G6.4n", "negative control: the narrow batched copy without its compute -> transfer barrier is a hazard (synchronization validation)");
    } else item_skip("G6.4n", "negative control: the narrow batched copy without its barrier", "no synchronization validation in this container");

    item_begin(); {   /* G6.5 */
        race_draws(d, 130, 0);
        result x = run(d, 130, RUN_MAX, M_BATCH), a = run(d, 130, RUN_MAX, M_TODAY);
        say("G6.5 130 draws, runs of 97 + 33:", x);
        CHECK(!x.diff && !a.diff && x.st.copies == 2 && x.st.regions == 48, "130 draws: %zu / %zu bytes differ, %d copies of %d regions", x.diff, a.diff, x.st.copies, x.st.regions);
        race_draws(d, RUN_MAX, 1);
        result u = run(d, RUN_MAX, RUN_MAX, M_BATCH);
        say("G6.5 97 unique sites:", u);
        CHECK(!u.diff && u.st.copies == 1 && u.st.regions == 2 * RUN_MAX, "97 unique sites: %zu bytes differ, %d regions", u.diff, u.st.regions);
        if (strict) CHECK(!x.errors && !u.errors && !a.errors, "validation errors %u / %u / %u", x.errors, u.errors, a.errors);
    } item_end("G6.5", "the queue limit: 130 draws in runs of 97 and 33, and one copy of 194 regions for 97 unique sites: the expected feedback, no validation error");

    item_begin(); {   /* G6.6 */
        race_draws(d, 68, 0);
        result x = run(d, 68, 1, M_BATCH);
        say("G6.6 TOTK_OHOS_MESH_AHEAD=0:", x);
        CHECK(!x.diff && x.st.copies == 68 && x.st.regions == 136, "%zu bytes differ, %d copies", x.diff, x.st.copies);
        if (strict) CHECK(!x.errors, "%u validation errors", x.errors);
    } item_end("G6.6", "TOTK_OHOS_MESH_AHEAD=0: 68 runs of one draw on 12 sites, one 2-region copy each: the expected feedback, no validation error");

    item_begin(); {   /* G6.7 */
        race_draws(d, 68, 0);
        for (int i = 0; i < 68; i++) d[i].ok = i % 9 != 4 && i != 67;   /* draw 67 (a site's last) failed: draw 55 is that site's last */
        result x = run(d, 68, RUN_MAX, M_BATCH);
        say("G6.7 failed draws among them:", x);
        CHECK(!x.diff && x.st.regions == 24, "%zu bytes differ, %d regions", x.diff, x.st.regions);
        if (strict) CHECK(!x.errors, "%u validation errors", x.errors);
    } item_end("G6.7", "draws whose kernels are missing or building (no commands, no copy): a site's earlier draw is copied, the expected feedback");

    for (int k = 0; k < NBUF; k++) free_buf(&g_ctrl[k]);
    free_buf(&g_rec); free_buf(&g_fb);
    vkDestroyPipeline(dev, g_pipe, NULL); vkDestroyPipelineLayout(dev, g_layout, NULL); vkDestroyDescriptorPool(dev, g_dpool, NULL);
    vkDestroyDescriptorSetLayout(dev, g_dsl, NULL); vkDestroyShaderModule(dev, mod, NULL); vkDestroyCommandPool(dev, cpool, NULL);
    vkDestroyDevice(dev, NULL);
    return finish();
}
