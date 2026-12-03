/* T10: P3 phase 2's snorm8 output (vk_snorm_out.h), the "texture ser 31520 cannot be a render target through view VkFormat 38"
   passes of mkw-race3-pd (p0007-p0010: a 6144x6144x2 RGBA8 SNORM native sparse target, stored as UNORM). A fragment shader
   patched by vk_spirv_snorm_out writes, into an R8G8B8A8_UNORM attachment, the bytes the unpatched shader writes into an
   R8G8B8A8_SNORM one.
     T10.1  the patch: which locations it encodes, what it leaves alone, what it refuses; the modules are written for
            spirv-val (run.py), the Mario Kart World module of those passes too when the seed is at hand (argv[5]);
     T10.2  lavapipe: t_snorm.frag (clamped values, exact SNORM steps, halfway values) rendered unpatched into SNORM and
            patched into UNORM: every byte the same, the untouched location 1 the same; against vk_sparse.c's CPU encoding
            (vk_sparse_snorm_clear's formula) within one step where the GPU's float math may round a halfway value apart.
     T10.4  outputs of one, two and three components (review of the MDI replay: ser 34186, a 512x512 R8 SNORM target):
            t_snorm_small.frag's float / vec2 / vec3 encoded, the module for spirv-val;
     T10.5  lavapipe: those outputs rendered unpatched into R8 / RG8 / RGBA8 SNORM and patched into R8 / RG8 / RGBA8 UNORM
            (alpha not written): every component the same (or the CPU's encoding where SNORM is not renderable).
   The visual track's A2 (docs/design/HANDOFF-MKW-2026-12-01.md 5, the SNORM skip: blended draws of the stamp shader
   4298d2fa into 512x512 R8 SNORM targets were skipped; TOTK_OHOS_MKW_SNORM_BLEND blends them in the epilogue):
     T10.6  vk_spirv_snorm_blend on the host: the tile image variables and reads it adds at the blended locations (listed
            in OpEntryPoint from SPIR-V 1.4 on, not before), the capability and extension once, the sampled test variant
            (set, binding, FragCoord added or reused); what it refuses (a source alpha the shader does not store, as
            4298d2fa's vec4 of which .x alone is stored; constant, dual-source and saturate factors; unknown equations; a
            location not encoded or without an output); vk_snorm_blend_reads_src_alpha; the tuple registry (canonical
            form, 127 entries, threads). The TILE variants of t_snorm_small, of the stand-in t_snorm_stamp.frag (SPIR-V 1.3)
            and of the game's 4298d2fa (when the seed is at hand) are written for spirv-val (run.py T10.3).
     T10.7  lavapipe (no tile image there: the SAMPLED variant, the target copied into a sampled image before each draw):
            for every supported tuple of factors and equations (rgb and alpha, R8 / RG8 / RGBA8 targets) a 256 x 256 grid
            of every destination byte against source values past -1 / 1, on SNORM steps and halfway, byte for byte equal
            to a CPU reference of Vulkan's SNORM8 blend written from the specification; negative controls: the encoding
            without the blend, a reference that reads an R8 target's alpha through the view, one that does not clamp the
            factors, all differ. T10.7s: 17 overlapping ADD ONE / ONE stamps of the stand-in and of the game's 4298d2fa
            (when at hand, its unused interlock capability taken out for lavapipe) against the CPU blend of the stamps'
            own values (the unpatched module rendered into R32F). T10.7l (review of A2, fix 6): the LOCAL_READ variant, the
            attachment read in its own pass (VK_KHR_dynamic_rendering_local_read, rasterization order attachment access),
            as the tile image reads do: two overlapping triangles in one draw, and the 17 stamps in one pass without
            copies, byte for byte the same references.
   argv: vert.spv frag.spv int-frag.spv small-frag.spv blend-vert.spv blend-frag.spv stamp-frag.spv mkw-4adf5ad6.spv|-
         mkw-4298d2fa.spv|- out-dir */
#include <vulkan/vulkan.h>
#include "vk_snorm_out.h"
#include "selftest.h"
#include <math.h>
#include <pthread.h>

static uint32_t *load(const char *path, size_t *nw) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc((size_t)n + 4); size_t got = fread(w, 1, (size_t)n, f); fclose(f);
    *nw = got / 4; return w;
}
static void save(const char *dir, const char *name, const uint32_t *w, size_t nw) {
    char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "wb"); if (f) { fwrite(w, 4, nw, f); fclose(f); }
}

static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam;
static VkPhysicalDeviceMemoryProperties memp; static VkCommandPool cpool;
static int g_game_features;   /* T10.7s: what the game's module declares is enabled */
static int g_local_read;      /* T10.7l: dynamicRenderingLocalRead and rasterizationOrderColorAttachmentAccess enabled */
static unsigned g_vk_errors;
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { g_vk_errors++; if (g_vk_errors <= 8) fprintf(stderr, "    validation: %s\n", d->pMessage); }
    return VK_FALSE;
}
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memp.memoryTypeCount; i++) if ((bits >> i & 1) && (memp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static const char *setup(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    uint32_t nl = 0; vkEnumerateInstanceLayerProperties(&nl, NULL);
    VkLayerProperties *lp = calloc(nl ? nl : 1, sizeof *lp); vkEnumerateInstanceLayerProperties(&nl, lp);
    int validation = 0; for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) validation = 1;
    free(lp);
    static const char *layer = "VK_LAYER_KHRONOS_validation", *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
        .pfnUserCallback = on_message};
    if (validation) { ici.pNext = &mci; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer; ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = &ext; }
    if (vkCreateInstance(&ici, NULL, &inst)) return "no Vulkan instance";
    if (validation) {
        PFN_vkCreateDebugUtilsMessengerEXT make = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
        static VkDebugUtilsMessengerEXT m; if (!make || make(inst, &mci, NULL, &m)) validation = 0;
    }
    printf("  Khronos validation: %s\n", validation ? "on (an error fails the item)" : "not in this container");
    uint32_t n = 8; VkPhysicalDevice pds[8]; if (vkEnumeratePhysicalDevices(inst, &n, pds) || !n) return "no Vulkan device";
    pd = pds[0];
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = 1, .synchronization2 = 1};
    VkPhysicalDeviceFeatures2 e2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &e13, .features = {.independentBlend = VK_TRUE}};   /* T10.5: a write mask per target */
    VkPhysicalDeviceFeatures have; vkGetPhysicalDeviceFeatures(pd, &have);   /* T10.7s: the game's 4298d2fa declares Float64 and ImageGatherExtended */
    e2.features.shaderFloat64 = have.shaderFloat64; e2.features.shaderImageGatherExtended = have.shaderImageGatherExtended;
    g_game_features = have.shaderFloat64 && have.shaderImageGatherExtended;
    /* T10.7l: an attachment read in its own pass (VK_KHR_dynamic_rendering_local_read) in rasterization order
       (VK_EXT_rasterization_order_attachment_access), when the device has both */
    uint32_t nde = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, NULL);
    VkExtensionProperties *de = calloc(nde ? nde : 1, sizeof *de); vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, de);
    int has_lr = 0, has_ro = 0;
    for (uint32_t i = 0; i < nde; i++) {
        if (!strcmp(de[i].extensionName, VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME)) has_lr = 1;
        if (!strcmp(de[i].extensionName, VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME)) has_ro = 1;
    }
    free(de);
    static VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR flr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR};
    static VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT fro = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT};
    static const char *dexts[2]; uint32_t ndx = 0;
    if (has_lr && has_ro) {
        flr.pNext = &fro; VkPhysicalDeviceFeatures2 q2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &flr}; vkGetPhysicalDeviceFeatures2(pd, &q2);
        if (flr.dynamicRenderingLocalRead && fro.rasterizationOrderColorAttachmentAccess) {
            fro.rasterizationOrderDepthAttachmentAccess = VK_FALSE; fro.rasterizationOrderStencilAttachmentAccess = VK_FALSE; fro.pNext = NULL;
            e13.pNext = &flr; dexts[ndx++] = VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME; dexts[ndx++] = VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME;
            g_local_read = 1;
        }
    }
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no graphics queue";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci, .enabledExtensionCount = ndx, .ppEnabledExtensionNames = dexts};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue); vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qfam};
    if (vkCreateCommandPool(dev, &cpi, NULL, &cpool)) return "no command pool";
    return NULL;
}
enum { W = 256 };
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; } target_t;
static int mk_target(target_t *t, VkFormat f) {
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {W, 1, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    if (vkCreateImage(dev, &ii, NULL, &t->img)) return 0;
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, t->img, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, 0)};
    if (vkAllocateMemory(dev, &ai, NULL, &t->mem) || vkBindImageMemory(dev, t->img, t->mem, 0)) return 0;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = t->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    return !vkCreateImageView(dev, &vi, NULL, &t->view);
}
static VkShaderModule module(const uint32_t *w, size_t nw) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = w};
    VkShaderModule m = VK_NULL_HANDLE; if (vkCreateShaderModule(dev, &ci, NULL, &m)) m = VK_NULL_HANDLE; return m;
}
/* renders the fragment module into two RGBA8 targets of formats f0, f1; the bytes come back in out0 / out1 */
static int render(VkShaderModule vs, VkShaderModule fs, VkFormat f0, VkFormat f1, uint8_t *out0, uint8_t *out1) {
    target_t t[2]; VkFormat fm[2] = {f0, f1};
    if (!mk_target(&t[0], f0) || !mk_target(&t[1], f1)) return 0;
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; VkPipelineLayout layout;
    if (vkCreatePipelineLayout(dev, &li, NULL, &layout)) return 0;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, W, 1, 0, 1}; VkRect2D sc = {{0, 0}, {W, 1}};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba[2] = {{.colorWriteMask = 0xf}, {.colorWriteMask = 0xf}};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 2, .pAttachments = cba};
    VkPipelineRenderingCreateInfo pr = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 2, .pColorAttachmentFormats = fm};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr, .stageCount = 2, .pStages = st, .pVertexInputState = &vin, .pInputAssemblyState = &ia,
                                       .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .layout = layout};
    VkPipeline pipe; if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &pipe)) return 0;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 2 * W * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT}; VkBuffer rb;
    if (vkCreateBuffer(dev, &bi, NULL, &rb)) return 0;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, rb, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory rm; void *p; if (vkAllocateMemory(dev, &ai, NULL, &rm) || vkBindBufferMemory(dev, rb, rm, 0) || vkMapMemory(dev, rm, 0, 2 * W * 4, 0, &p)) return 0;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer c; if (vkAllocateCommandBuffers(dev, &cai, &c)) return 0;
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(c, &cbi);
    VkImageMemoryBarrier2 ib[2];
    for (int i = 0; i < 2; i++) ib[i] = (VkImageMemoryBarrier2){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .image = t[i].img,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d1 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 2, .pImageMemoryBarriers = ib}; vkCmdPipelineBarrier2(c, &d1);
    VkRenderingAttachmentInfo ca[2];
    for (int i = 0; i < 2; i++) ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t[i].view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {W, 1}}, .layerCount = 1, .colorAttachmentCount = 2, .pColorAttachments = ca};
    vkCmdBeginRendering(c, &ri); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); vkCmdDraw(c, 3, 1, 0, 0); vkCmdEndRendering(c);
    for (int i = 0; i < 2; i++) { ib[i].srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT; ib[i].srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        ib[i].dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; ib[i].dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        ib[i].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ib[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; }
    vkCmdPipelineBarrier2(c, &d1);
    for (int i = 0; i < 2; i++) { VkBufferImageCopy cp = {(VkDeviceSize)i * W * 4, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {W, 1, 1}};
        vkCmdCopyImageToBuffer(c, t[i].img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &cp); }
    VkMemoryBarrier2 hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo d3 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &hb}; vkCmdPipelineBarrier2(c, &d3);
    vkEndCommandBuffer(c);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    int ok = !vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE) && !vkQueueWaitIdle(queue);
    memcpy(out0, p, W * 4); memcpy(out1, (uint8_t *)p + W * 4, W * 4);
    return ok;
}
/* n targets of formats f[i] (bpp[i] bytes a pixel, colour write mask wm[i]), cleared to 0, one triangle; the bytes back in out[i] */
static int render_n(VkShaderModule vs, VkShaderModule fs, int n, const VkFormat *f, const uint32_t *bpp, const uint32_t *wm, uint8_t **out) {
    target_t t[4]; VkPipelineColorBlendAttachmentState cba[4]; VkRenderingAttachmentInfo ca[4]; VkImageMemoryBarrier2 ib[4];
    VkDeviceSize at[4], total = 0;
    for (int i = 0; i < n; i++) { if (!mk_target(&t[i], f[i])) return 0; cba[i] = (VkPipelineColorBlendAttachmentState){.colorWriteMask = wm[i]}; at[i] = total; total += (VkDeviceSize)W * bpp[i]; }
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; VkPipelineLayout layout;
    if (vkCreatePipelineLayout(dev, &li, NULL, &layout)) return 0;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, W, 1, 0, 1}; VkRect2D sc = {{0, 0}, {W, 1}};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = (uint32_t)n, .pAttachments = cba};
    VkPipelineRenderingCreateInfo pr = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = (uint32_t)n, .pColorAttachmentFormats = f};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr, .stageCount = 2, .pStages = st, .pVertexInputState = &vin, .pInputAssemblyState = &ia,
                                       .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .layout = layout};
    VkPipeline pipe; if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &pipe)) return 0;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = total, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT}; VkBuffer rb;
    if (vkCreateBuffer(dev, &bi, NULL, &rb)) return 0;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, rb, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory rm; void *p; if (vkAllocateMemory(dev, &ai, NULL, &rm) || vkBindBufferMemory(dev, rb, rm, 0) || vkMapMemory(dev, rm, 0, total, 0, &p)) return 0;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer c; if (vkAllocateCommandBuffers(dev, &cai, &c)) return 0;
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(c, &cbi);
    for (int i = 0; i < n; i++) ib[i] = (VkImageMemoryBarrier2){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .image = t[i].img,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d1 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = (uint32_t)n, .pImageMemoryBarriers = ib}; vkCmdPipelineBarrier2(c, &d1);
    for (int i = 0; i < n; i++) ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t[i].view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {W, 1}}, .layerCount = 1, .colorAttachmentCount = (uint32_t)n, .pColorAttachments = ca};
    vkCmdBeginRendering(c, &ri); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); vkCmdDraw(c, 3, 1, 0, 0); vkCmdEndRendering(c);
    for (int i = 0; i < n; i++) { ib[i].srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT; ib[i].srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        ib[i].dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; ib[i].dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        ib[i].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ib[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; }
    vkCmdPipelineBarrier2(c, &d1);
    for (int i = 0; i < n; i++) { VkBufferImageCopy cp = {at[i], 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {W, 1, 1}};
        vkCmdCopyImageToBuffer(c, t[i].img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &cp); }
    VkMemoryBarrier2 hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo d3 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &hb}; vkCmdPipelineBarrier2(c, &d3);
    vkEndCommandBuffer(c);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    int ok = !vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE) && !vkQueueWaitIdle(queue);
    for (int i = 0; i < n; i++) memcpy(out[i], (uint8_t *)p + at[i], (size_t)W * bpp[i]);
    return ok;
}
/* vk_sparse.c vk_sparse_snorm_clear's encoding of one component */
static uint8_t snorm_byte(float v) { if (!(v >= -1.0f)) v = -1.0f; if (v > 1.0f) v = 1.0f; return (uint8_t)(int8_t)lrintf(v * 127.0f); }

/* ---------- T10.6 / T10.7: the blend in the epilogue (visual track A2) ---------- */
static int spv_ops(const uint32_t *w, size_t nw, uint32_t op, int with, uint32_t a1) {   /* instructions op (with: first operand a1) */
    int n = 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t c = w[i] >> 16; if (!c || i + c > nw) return -1;
        if ((w[i] & 65535) == op && (!with || (c >= 2 && w[i + 1] == a1))) n++;
    }
    return n;
}
static int spv_ext(const uint32_t *w, size_t nw, const char *name) {   /* OpExtension name */
    int n = 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t c = w[i] >> 16; if (!c || i + c > nw) return -1;
        if ((w[i] & 65535) == 10 && c >= 2 && !strncmp((const char *)&w[i + 1], name, (size_t)(c - 1) * 4)) n++;
    }
    return n;
}
static int spv_vars(const uint32_t *w, size_t nw, uint32_t storage, uint32_t *ids, int max) {   /* OpVariables of a storage class */
    int n = 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t c = w[i] >> 16; if (!c || i + c > nw) break;
        if ((w[i] & 65535) == 59 && c >= 4 && w[i + 3] == storage) { if (n < max) ids[n] = w[i + 2]; n++; }
    }
    return n;
}
static uint32_t spv_deco(const uint32_t *w, size_t nw, uint32_t id, uint32_t deco) {   /* a decoration's value, ~0u: none */
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t c = w[i] >> 16; if (!c || i + c > nw) break;
        if ((w[i] & 65535) == 71 && c >= 3 && w[i + 1] == id && w[i + 2] == deco) return c >= 4 ? w[i + 3] : 0;
    }
    return ~0u;
}
static int spv_listed(const uint32_t *w, size_t nw, uint32_t id) {   /* in the entry point's interface */
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t c = w[i] >> 16; if (!c || i + c > nw) break;
        if ((w[i] & 65535) == 15 && c >= 4) {
            size_t len = strnlen((const char *)&w[i + 3], (size_t)(c - 3) * 4);
            for (size_t q = 3 + len / 4 + 1; q < c; q++) if (w[i + q] == id) return 1;
        }
    }
    return 0;
}
static int spv_fragcoord_vars(const uint32_t *w, size_t nw, uint32_t *id) {   /* Input variables decorated BuiltIn FragCoord */
    uint32_t v[16]; int n = spv_vars(w, nw, 1, v, 16), k = 0;
    for (int i = 0; i < n && i < 16; i++) if (spv_deco(w, nw, v[i], 11) == 15) { *id = v[i]; k++; }
    return k;
}
static vk_snorm_blend_loc bl_loc(uint8_t comps, uint8_t sr, uint8_t dr, uint8_t er, uint8_t sa, uint8_t da, uint8_t ea) {
    vk_snorm_blend_loc l = {comps, sr, dr, er, sa, da, ea, 0}; return l;
}
static vk_snorm_blend bl_one(uint32_t loc, vk_snorm_blend_loc l) { vk_snorm_blend b; memset(&b, 0, sizeof b); b.mask = 1u << loc; b.loc[loc] = l; return b; }
/* test only: the game's 4298d2fa declares FragmentShaderPixelInterlockEXT (and its extension) but uses no interlock
   (no pixel, sample or shading-rate interlock execution mode, no Begin / EndInvocationInterlockEXT); lavapipe
   has no VK_EXT_fragment_shader_interlock. A copy without the two; NULL when the module uses interlock. */
static uint32_t *strip_interlock(const uint32_t *w, size_t nw, size_t *on) {
    uint32_t *o = malloc(nw * 4); size_t k = 5;
    if (!o) return NULL;
    memcpy(o, w, 20);
    for (size_t i = 5; i < nw;) {
        uint32_t c = w[i] >> 16, op = w[i] & 65535;
        if (!c || i + c > nw) { free(o); return NULL; }
        if (op == 5364 || op == 5365 || ((op == 16 || op == 331) && c >= 3 && w[i + 2] >= 5366 && w[i + 2] <= 5371)) { free(o); return NULL; }
        int drop = (op == 17 && c == 2 && w[i + 1] == 5378) || (op == 10 && !strncmp((const char *)&w[i + 1], "SPV_EXT_fragment_shader_interlock", (size_t)(c - 1) * 4));
        if (!drop) { memcpy(o + k, w + i, c * 4); k += c; }
        i += c;
    }
    *on = k; return o;
}
/* T10.6: the registry from threads */
typedef struct { vk_snorm_blend_reg *r; const vk_snorm_blend *t; int n, start; uint32_t got[128]; } reg_job;
static void *reg_thread(void *p) {
    reg_job *j = p;
    for (int k = 0; k < j->n; k++) { int i = (j->start + k * 7) % j->n; j->got[i] = vk_snorm_blend_index(j->r, &j->t[i]); }
    return NULL;
}
/* T10.7: Vulkan's blend into an 8-bit SNORM attachment of l->comps components, from the specification ("Blend Operations":
   for a signed normalized attachment the source, destination and both factors are clamped to [-1, 1]; "Blend Factors";
   "Fixed-Point Data Conversions": SNORM8 -> float max(c / 127, -1), float -> SNORM8 round(clamp(f) * 127)), not from the
   epilogue. A destination without alpha reads alpha 1. flags: the negative controls' wrong references. */
enum { REF_DST_ALPHA_FROM_VIEW = 1, REF_NO_FACTOR_CLAMP = 2 };
static float ref_dec(uint8_t b) { float f = (float)(int8_t)b / 127.0f; return f < -1.0f ? -1.0f : f; }
static float ref_clamp(float x) { return x < -1.0f ? -1.0f : x > 1.0f ? 1.0f : x; }
static float ref_factor(uint32_t f, int ch, const float *S, const float *D) {
    switch (f) {
    case VK_SNB_F_ZERO: return 0.0f;
    case VK_SNB_F_ONE: return 1.0f;
    case VK_SNB_F_SRC_COLOR: return S[ch];
    case VK_SNB_F_OM_SRC_COLOR: return 1.0f - S[ch];
    case VK_SNB_F_DST_COLOR: return D[ch];
    case VK_SNB_F_OM_DST_COLOR: return 1.0f - D[ch];
    case VK_SNB_F_SRC_ALPHA: return S[3];
    case VK_SNB_F_OM_SRC_ALPHA: return 1.0f - S[3];
    case VK_SNB_F_DST_ALPHA: return D[3];
    case VK_SNB_F_OM_DST_ALPHA: return 1.0f - D[3];
    }
    return NAN;
}
static void ref_blend(const vk_snorm_blend_loc *l, const float *src, uint8_t *px, int flags) {
    float S[4], D[4];
    for (int c = 0; c < 4; c++) { S[c] = ref_clamp(src[c]); D[c] = c < l->comps ? ref_dec(px[c]) : 0.0f; }
    if (l->comps < 4) D[3] = flags & REF_DST_ALPHA_FROM_VIEW ? ref_dec(255) : 1.0f;   /* the view reads alpha 1.0, byte 255 */
    for (int c = 0; c < l->comps; c++) {
        uint32_t fs = c < 3 ? l->src_rgb : l->src_a, fd = c < 3 ? l->dst_rgb : l->dst_a, eq = c < 3 ? l->eq_rgb : l->eq_a;
        float a = ref_factor(fs, c, S, D), b = ref_factor(fd, c, S, D), r;
        if (!(flags & REF_NO_FACTOR_CLAMP)) { a = ref_clamp(a); b = ref_clamp(b); }
        float t1 = S[c] * a, t2 = D[c] * b;
        switch (eq) {
        case VK_SNB_EQ_ADD: r = t1 + t2; break;
        case VK_SNB_EQ_SUB: r = t1 - t2; break;
        case VK_SNB_EQ_REV_SUB: r = t2 - t1; break;
        case VK_SNB_EQ_MIN: r = fminf(S[c], D[c]); break;
        default: r = fmaxf(S[c], D[c]); break;
        }
        px[c] = (uint8_t)(int8_t)lrintf(ref_clamp(r) * 127.0f);
    }
}
enum { BW = 256, UBO_STRIDE = 65536 };   /* the blend targets: 256 x 256; a draw's uniform buffer (4298d2fa's is 4096 vec4) */
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; } img_t;
static int mk_img(img_t *t, VkFormat f, VkImageUsageFlags usage) {
    memset(t, 0, sizeof *t);
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {BW, BW, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
    if (vkCreateImage(dev, &ii, NULL, &t->img)) return 0;
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, t->img, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, 0)};
    if (vkAllocateMemory(dev, &ai, NULL, &t->mem) || vkBindImageMemory(dev, t->img, t->mem, 0)) return 0;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = t->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    return !vkCreateImageView(dev, &vi, NULL, &t->view);
}
static void rm_img(img_t *t) {
    if (t->view) vkDestroyImageView(dev, t->view, NULL);
    if (t->img) vkDestroyImage(dev, t->img, NULL);
    if (t->mem) vkFreeMemory(dev, t->mem, NULL);
}
static int mk_buf(VkBuffer *b, VkDeviceMemory *m, void **p, VkDeviceSize size, VkBufferUsageFlags usage) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    if (vkCreateBuffer(dev, &bi, NULL, b)) return 0;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, *b, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    return !vkAllocateMemory(dev, &ai, NULL, m) && !vkBindBufferMemory(dev, *b, *m, 0) && !vkMapMemory(dev, *m, 0, size, 0, p);
}
static void img_barrier(VkCommandBuffer c, VkImage img, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da,
                        VkImageLayout ol, VkImageLayout nl) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = ss, .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da,
        .oldLayout = ol, .newLayout = nl, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(c, &d);
}
/* T10.7: ndraw draws (inst instances each) of the fragment module fs over a BW x BW target of format f (bpp bytes a pixel)
   that starts as init (NULL: zero), in GENERAL layout as the port's attachments, blending off. With ubo_stride, draw d reads
   ubo + d * ubo_stride at (0, ubo_binding) (a dynamic uniform buffer). mode DG_SAMPLED: the sampled image at (0, 8) is a copy
   of the target made before each draw, each draw its own pass (vk_snorm_out.h VK_SNB_FETCH_SAMPLED); DG_LOCAL: the target
   itself is the input attachment at (0, 8), every draw in one pass, the pipeline in rasterization order attachment access
   (VK_SNB_FETCH_LOCAL_READ). The bytes after the last draw in out. */
enum { DG_PLAIN, DG_SAMPLED, DG_LOCAL };
static int draw_grid(VkShaderModule vs, VkShaderModule fs, VkFormat f, uint32_t bpp, const uint8_t *init, int ndraw, int mode, uint32_t inst,
                     uint32_t ubo_binding, const void *ubo, size_t ubo_stride, uint8_t *out) {
    int sampled = mode == DG_SAMPLED, local = mode == DG_LOCAL;
    int ok = 0;
    img_t t = {0}, s = {0};
    VkBuffer ub = VK_NULL_HANDLE, rb = VK_NULL_HANDLE; VkDeviceMemory um = VK_NULL_HANDLE, rm = VK_NULL_HANDLE; void *up = NULL, *rp = NULL;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE; VkPipelineLayout layout = VK_NULL_HANDLE; VkPipeline pipe = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE; VkDescriptorSet set = VK_NULL_HANDLE; VkCommandBuffer c = VK_NULL_HANDLE;
    VkDeviceSize bytes = (VkDeviceSize)BW * BW * bpp;
    if (!mk_img(&t, f, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (local ? VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT : 0))) goto done;
    if (sampled && !mk_img(&s, f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) goto done;
    if (!mk_buf(&rb, &rm, &rp, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) goto done;
    if (ubo_stride) { if (!mk_buf(&ub, &um, &up, (VkDeviceSize)ubo_stride * ndraw, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) goto done; memcpy(up, ubo, ubo_stride * (size_t)ndraw); }
    VkDescriptorSetLayoutBinding lb[2]; uint32_t nb = 0;
    if (ubo_stride) lb[nb++] = (VkDescriptorSetLayoutBinding){ubo_binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    if (sampled) lb[nb++] = (VkDescriptorSetLayoutBinding){8, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    if (local) lb[nb++] = (VkDescriptorSetLayoutBinding){8, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nb, .pBindings = lb};
    if (vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl)) goto done;
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl};
    if (vkCreatePipelineLayout(dev, &li, NULL, &layout)) goto done;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, BW, BW, 0, 1}; VkRect2D sc = {{0, 0}, {BW, BW}};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};   /* blending off: the epilogue blends */
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba,
        .flags = local ? VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT : 0};   /* reads see earlier fragments' writes */
    VkPipelineRenderingCreateInfo pr = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &f};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr, .stageCount = 2, .pStages = st, .pVertexInputState = &vin, .pInputAssemblyState = &ia,
                                       .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .layout = layout};
    if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &pipe)) goto done;
    VkDescriptorPoolSize psz[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1}};
    VkDescriptorPoolCreateInfo pci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 3, .pPoolSizes = psz};
    if (vkCreateDescriptorPool(dev, &pci, NULL, &pool)) goto done;
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &dsl};
    if (vkAllocateDescriptorSets(dev, &dai, &set)) goto done;
    VkDescriptorBufferInfo dbi = {ub, 0, ubo_stride}; VkDescriptorImageInfo dii = {VK_NULL_HANDLE, s.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo dia = {VK_NULL_HANDLE, t.view, VK_IMAGE_LAYOUT_GENERAL};   /* the attachment itself, in its pass's layout */
    VkWriteDescriptorSet wr[2]; uint32_t nwr = 0;
    if (ubo_stride) wr[nwr++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = ubo_binding, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &dbi};
    if (sampled) wr[nwr++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 8, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &dii};
    if (local) wr[nwr++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 8, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, .pImageInfo = &dia};
    if (nwr) vkUpdateDescriptorSets(dev, nwr, wr, 0, NULL);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (vkAllocateCommandBuffers(dev, &cai, &c)) goto done;
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(c, &cbi);
    const VkPipelineStageFlags2 CAO = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, CPY = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, FSH = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    const VkAccessFlags2 CAW = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, CARW = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    img_barrier(c, t.img, VK_PIPELINE_STAGE_2_NONE, 0, CPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy whole = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {BW, BW, 1}};
    if (init) { memcpy(rp, init, bytes); vkCmdCopyBufferToImage(c, rb, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole); }
    else { VkClearColorValue z = {{0}}; VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; vkCmdClearColorImage(c, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &rr); }
    img_barrier(c, t.img, CPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, CAO | CPY, CARW | VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    if (sampled) img_barrier(c, s.img, VK_PIPELINE_STAGE_2_NONE, 0, CPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {BW, BW}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    if (local) {   /* one pass, no copies, no barriers: the reads are in rasterization order (as the tile image reads) */
        vkCmdBeginRendering(c, &ri); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        for (int d = 0; d < ndraw; d++) {
            uint32_t off = (uint32_t)(d * ubo_stride);
            vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, ubo_stride ? 1 : 0, ubo_stride ? &off : NULL);
            vkCmdDraw(c, 3, inst, 0, 0);
        }
        vkCmdEndRendering(c);
    }
    for (int d = 0; d < ndraw && !local; d++) {
        if (sampled) {   /* the target as the draw finds it, in the sampled image */
            if (d) img_barrier(c, s.img, FSH, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, CPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            img_barrier(c, t.img, CAO, CAW, CPY, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            VkImageCopy ic = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {BW, BW, 1}};
            vkCmdCopyImage(c, t.img, VK_IMAGE_LAYOUT_GENERAL, s.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
            img_barrier(c, s.img, CPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, FSH, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            img_barrier(c, t.img, CPY, VK_ACCESS_2_TRANSFER_READ_BIT, CAO, CARW, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        } else if (d) img_barrier(c, t.img, CAO, CAW, CAO, CARW, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdBeginRendering(c, &ri); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        uint32_t off = (uint32_t)(d * ubo_stride);
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, ubo_stride ? 1 : 0, ubo_stride ? &off : NULL);
        vkCmdDraw(c, 3, inst, 0, 0); vkCmdEndRendering(c);
    }
    img_barrier(c, t.img, CAO, CAW, CPY, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(c, t.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &whole);
    VkMemoryBarrier2 hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = CPY, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo d3 = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &hb}; vkCmdPipelineBarrier2(c, &d3);
    vkEndCommandBuffer(c);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    ok = !vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE) && !vkQueueWaitIdle(queue);
    if (ok) memcpy(out, rp, bytes);
done:
    if (c) vkFreeCommandBuffers(dev, cpool, 1, &c);
    if (pool) vkDestroyDescriptorPool(dev, pool, NULL);
    if (pipe) vkDestroyPipeline(dev, pipe, NULL);
    if (layout) vkDestroyPipelineLayout(dev, layout, NULL);
    if (dsl) vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    if (ub) vkDestroyBuffer(dev, ub, NULL);
    if (um) vkFreeMemory(dev, um, NULL);
    if (rb) vkDestroyBuffer(dev, rb, NULL);
    if (rm) vkFreeMemory(dev, rm, NULL);
    rm_img(&t); rm_img(&s);
    return ok;
}
/* T10.7: one tuple over the grid. The module m (a SAMPLED blend twin, or the encoding alone for a negative control) into a
   target of comps components that starts as init; got: the bytes after; the differences from the reference (flags) and
   the largest in *worst */
static VkFormat unorm_of(uint32_t comps) { return comps == 1 ? VK_FORMAT_R8_UNORM : comps == 2 ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8G8B8A8_UNORM; }
static long grid_diff(const vk_snorm_blend_loc *l, const float *srcs, const uint8_t *init, const uint8_t *got, int flags, int *worst) {
    long n = 0; *worst = 0;
    for (int y = 0; y < BW; y++) for (int x = 0; x < BW; x++) {
        size_t p = ((size_t)y * BW + x) * l->comps; uint8_t px[4] = {0, 0, 0, 0};
        memcpy(px, init + p, l->comps); ref_blend(l, &srcs[4 * x], px, flags);
        for (int c = 0; c < l->comps; c++) if (px[c] != got[p + c]) {
            n++; int dd = abs((int)(int8_t)px[c] - (int)(int8_t)got[p + c]); if (dd > *worst) *worst = dd;
        }
    }
    return n;
}

int main(int argc, char **argv) {
    if (argc != 11) { fprintf(stderr, "usage: t_snorm vert.spv frag.spv int-frag.spv small-frag.spv blend-vert.spv blend-frag.spv stamp-frag.spv mkw-4adf5ad6.spv|- mkw-4298d2fa.spv|- out-dir\n"); return 2; }
    const char *outdir = argv[10], *mkw4adf = strcmp(argv[8], "-") ? argv[8] : NULL, *mkw4298 = strcmp(argv[9], "-") ? argv[9] : NULL;
    size_t nv, nf, ni; uint32_t *vsw = load(argv[1], &nv), *fsw = load(argv[2], &nf), *iw = load(argv[3], &ni);
    if (!vsw || !fsw || !iw) { fprintf(stderr, "shaders missing\n"); return 2; }
    item_begin();
    size_t n1 = 0, n3 = 0, nx = 0; uint32_t done1, done3, done4, donei, done0;
    uint32_t *p1 = vk_spirv_snorm_out(fsw, nf, 1, &n1, &done1);
    CHECK(p1 && done1 == 1 && n1 > nf && p1[3] > fsw[3], "location 0: module %p done %#x", (void *)p1, done1);
    uint32_t *p3 = vk_spirv_snorm_out(fsw, nf, 3, &n3, &done3);
    CHECK(p3 && done3 == 3, "locations 0 and 1: done %#x", done3);
    uint32_t *p4 = vk_spirv_snorm_out(fsw, nf, 4, &nx, &done4);
    CHECK(!p4 && done4 == 0, "location 2 has no output: nothing to do (done %#x)", done4);
    uint32_t *pi = vk_spirv_snorm_out(iw, ni, 1, &nx, &donei);
    CHECK(!pi && donei == ~0u, "an integer output is refused (done %#x)", donei);
    uint32_t *p0 = vk_spirv_snorm_out(fsw, nf, 0, &nx, &done0);
    CHECK(!p0 && done0 == 0, "an empty mask: nothing to do");
    uint32_t junk[8] = {0x07230203, 0x10000, 0, 100, 0, 0xffff0011, 0, 0}, dj;
    CHECK(!vk_spirv_snorm_out(junk, 8, 1, &nx, &dj), "a malformed module is not patched");
    if (p1) save(outdir, "t_snorm_loc0.spv", p1, n1);
    if (p3) save(outdir, "t_snorm_loc01.spv", p3, n3);
    size_t np1 = 0; uint32_t dd, *pp = p1 ? vk_spirv_snorm_out(p1, n1, 1, &np1, &dd) : NULL;   /* a second epilogue over the first */
    CHECK(pp && dd == 1, "the patched module can be patched again (done %#x)", dd);
    if (pp) save(outdir, "t_snorm_twice.spv", pp, np1);
    if (mkw4adf) {   /* the Mario Kart World module of the SNORM passes (p0007-p0010), from the seed */
        size_t nm; uint32_t *mw = load(mkw4adf, &nm), dm; size_t npm = 0;
        uint32_t *pm = mw ? vk_spirv_snorm_out(mw, nm, 1, &npm, &dm) : NULL;
        CHECK(pm && dm == 1, "the MKW module 4adf5ad6: done %#x", dm);
        if (pm) save(outdir, "t_snorm_mkw.spv", pm, npm);
        free(mw); free(pm);
    }
    item_end("T10.1", "vk_spirv_snorm_out: locations encoded, left alone (none there, empty mask), refused (integer output, malformed); modules for spirv-val");
    size_t nsm = 0, nps = 0, nps1 = 0; uint32_t *smw = load(argv[4], &nsm), dsm = 0, dsm1 = 0, *ps = NULL, *ps1 = NULL;
    item_begin();
    CHECK(smw != NULL, "t_snorm_small.frag.spv");
    if (smw) {
        ps = vk_spirv_snorm_out(smw, nsm, 7, &nps, &dsm);
        CHECK(ps && dsm == 7, "a float, a vec2 and a vec3: done %#x", dsm);
        ps1 = vk_spirv_snorm_out(smw, nsm, 2, &nps1, &dsm1);
        CHECK(ps1 && dsm1 == 2, "the vec2 alone: done %#x", dsm1);
        if (ps) save(outdir, "t_snorm_small.spv", ps, nps);
        if (ps1) save(outdir, "t_snorm_small_loc1.spv", ps1, nps1);
    }
    item_end("T10.4", "vk_spirv_snorm_out: outputs of one, two and three components (R8 / RG8 SNORM targets); modules for spirv-val");
    /* T10.6: the blend in the epilogue (visual track A2) on the host */
    size_t nbv = 0, nbf = 0, nst = 0, nm4 = 0;
    uint32_t *bvw = load(argv[5], &nbv), *bfw = load(argv[6], &nbf), *stw = load(argv[7], &nst), *m4w = mkw4298 ? load(mkw4298, &nm4) : NULL;
    const vk_snorm_blend_loc ONE1 = bl_loc(1, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD);   /* the expected tuple, R8 */
    item_begin();
    CHECK(bvw && bfw && stw && smw, "the blend modules (t_snorm_blend.vert / .frag, t_snorm_stamp.frag, t_snorm_small.frag)");
    if (mkw4298) CHECK(m4w, "the game's 4298d2fa module");
    if (bvw && bfw && stw && smw) {
        size_t n = 0; uint32_t d = 0, v[8], u = 0; uint32_t *p;
        /* locations: t_snorm_small (SPIR-V 1.6) blends its float at 0 (R8) and its vec3 at 2 (RGBA8), encodes 0..2 */
        vk_snorm_blend b2; memset(&b2, 0, sizeof b2); b2.mask = 5; b2.loc[0] = ONE1;
        b2.loc[2] = bl_loc(4, VK_SNB_F_DST_COLOR, VK_SNB_F_OM_DST_COLOR, VK_SNB_EQ_SUB, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_ADD);
        p = vk_spirv_snorm_blend(smw, nsm, 7, &b2, VK_SNB_FETCH_TILE, 0, 0, &n, &d);
        CHECK(p && d == 7, "small, blend 0 and 2 (tile): module %p done %#x", (void *)p, d);
        if (p) {
            int nv = spv_vars(p, n, 4172, v, 8);
            CHECK(nv == 2, "%d TileImageEXT variables, not 2", nv);
            uint32_t locs = 0; for (int i = 0; i < nv && i < 8; i++) { uint32_t L = spv_deco(p, n, v[i], 30); locs |= L < 8 ? 1u << L : 0x100; CHECK(spv_listed(p, n, v[i]), "SPIR-V 1.6: tile variable %u not in OpEntryPoint", v[i]); }
            CHECK(locs == 5, "tile variables at locations %#x, not 0 and 2", locs);
            CHECK(spv_ops(p, n, 4160, 0, 0) == 2, "%d OpColorAttachmentReadEXT, not 2", spv_ops(p, n, 4160, 0, 0));
            CHECK(spv_ops(p, n, 17, 1, 4166) == 1 && spv_ext(p, n, "SPV_EXT_shader_tile_image") == 1, "TileImageColorReadAccessEXT / SPV_EXT_shader_tile_image once");
            save(outdir, "t_snorm_small_tile.spv", p, n);
            size_t n2 = 0; uint32_t d2 = 0; vk_snorm_blend b0 = bl_one(0, ONE1);   /* over a module that has them already */
            uint32_t *p2 = vk_spirv_snorm_blend(p, n, 1, &b0, VK_SNB_FETCH_TILE, 0, 0, &n2, &d2);
            CHECK(p2 && spv_ops(p2, n2, 17, 1, 4166) == 1 && spv_ext(p2, n2, "SPV_EXT_shader_tile_image") == 1, "a second blend repeats the capability or extension");
            free(p2); free(p);
        }
        vk_snorm_blend b1 = bl_one(1, bl_loc(2, VK_SNB_F_OM_SRC_COLOR, VK_SNB_F_DST_ALPHA, VK_SNB_EQ_REV_SUB, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD));
        p = vk_spirv_snorm_blend(smw, nsm, 2, &b1, VK_SNB_FETCH_TILE, 0, 0, &n, &d);
        CHECK(p && d == 2 && spv_vars(p, n, 4172, v, 8) == 1 && spv_deco(p, n, v[0], 30) == 1, "small, the vec2 at 1 (RG8) alone: done %#x", d);
        if (p) save(outdir, "t_snorm_small_loc1_tile.spv", p, n);
        free(p);
        /* SPIR-V 1.3 (the stand-in of 4298d2fa, the game's module): the tile variable is not in OpEntryPoint */
        const uint32_t *m13[2] = {stw, m4w}; size_t n13[2] = {nst, nm4}; const char *s13[2] = {"t_snorm_stamp_tile.spv", "t_snorm_mkw4298_tile.spv"};
        for (int k = 0; k < 2; k++) if (m13[k]) {
            vk_snorm_blend b0 = bl_one(0, ONE1);
            p = vk_spirv_snorm_blend(m13[k], n13[k], 1, &b0, VK_SNB_FETCH_TILE, 0, 0, &n, &d);
            CHECK(p && d == 1, "%s: done %#x", s13[k], d);
            if (!p) continue;
            CHECK(p[1] == 0x00010300 && spv_vars(p, n, 4172, v, 8) == 1 && spv_deco(p, n, v[0], 30) == 0 && !spv_listed(p, n, v[0]) && spv_ops(p, n, 4160, 0, 0) == 1,
                  "%s: version %#x, one tile variable at location 0 left out of OpEntryPoint, one read", s13[k], p[1]);
            save(outdir, s13[k], p, n); free(p);
            p = vk_spirv_snorm_blend(m13[k], n13[k], 1, &b0, VK_SNB_FETCH_SAMPLED, 0, 8, &n, &d);   /* the test variant */
            CHECK(p && d == 1, "%s sampled: done %#x", s13[k], d);
            if (!p) continue;
            int nfc = spv_fragcoord_vars(p, n, &u), ns = spv_vars(p, n, 0, v, 8), si = -1;
            for (int i = 0; i < ns && i < 8; i++) if (spv_deco(p, n, v[i], 33) == 8) si = i;
            CHECK(nfc == 1 && spv_listed(p, n, u), "%s sampled: %d FragCoord variables (one, listed)", s13[k], nfc);
            CHECK(si >= 0 && spv_deco(p, n, v[si], 34) == 0 && spv_ops(p, n, 4160, 0, 0) == 0 && spv_ops(p, n, 17, 1, 4166) == 0, "%s sampled: the image at set 0 binding 8, no tile image", s13[k]);
            save(outdir, k ? "t_snorm_mkw4298_sampled.spv" : "t_snorm_stamp_sampled.spv", p, n); free(p);
        }
        for (int k = 0; k < 2; k++) {   /* the local read test variant: an input attachment at the location, InputAttachment */
            const uint32_t *mw = k ? smw : stw; size_t mn = k ? nsm : nst; vk_snorm_blend bb = k ? b2 : bl_one(0, ONE1);
            p = vk_spirv_snorm_blend(mw, mn, k ? 7 : 1, &bb, VK_SNB_FETCH_LOCAL_READ, 0, 8, &n, &d);
            CHECK(p && d == (k ? 7u : 1u), "%s local read: done %#x", k ? "small" : "stand-in", d);
            if (!p) continue;
            int ns = spv_vars(p, n, 0, v, 8); uint32_t got_idx = 0;
            for (int i = 0; i < ns && i < 8; i++) {
                uint32_t ia = spv_deco(p, n, v[i], 43), bd = spv_deco(p, n, v[i], 33);
                if (ia < 8 && bd == 8 + ia) got_idx |= 1u << ia;
                CHECK(spv_listed(p, n, v[i]) == (p[1] >= 0x00010400), "local read: interface by version");
            }
            CHECK(got_idx == (k ? 5u : 1u) && spv_ops(p, n, 17, 1, 40) == 1 && spv_ops(p, n, 98, 0, 0) == (k ? 2 : 1) && spv_ops(p, n, 4160, 0, 0) == 0,
                  "%s local read: input attachments at %#x (binding 8 + index), InputAttachment once, one OpImageRead each", k ? "small" : "stand-in", got_idx);
            save(outdir, k ? "t_snorm_small_local.spv" : "t_snorm_stamp_local.spv", p, n); free(p);
        }
        { uint32_t fc0 = 0; int before = spv_fragcoord_vars(bfw, nbf, &fc0);   /* the grid shader has FragCoord: reused, not a second */
          vk_snorm_blend b4 = bl_one(0, bl_loc(4, VK_SNB_F_SRC_ALPHA, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_ADD));
          p = vk_spirv_snorm_blend(bfw, nbf, 1, &b4, VK_SNB_FETCH_SAMPLED, 0, 8, &n, &d);
          CHECK(p && d == 1, "grid, SRC_ALPHA of a vec4 stored whole: done %#x", d);
          if (p) { CHECK(before == 1 && spv_fragcoord_vars(p, n, &u) == 1 && u == fc0, "grid sampled: FragCoord reused");
                   int ns = spv_vars(p, n, 0, v, 8); CHECK(ns >= 1 && spv_listed(p, n, v[ns - 1]), "SPIR-V 1.6: the sampled image in OpEntryPoint");
                   save(outdir, "t_snorm_blend_sampled.spv", p, n); }
          free(p); }
        /* refusals */
        struct { const uint32_t *w; size_t n; uint32_t mask; vk_snorm_blend b; int fetch; const char *what; } bad[] = {
            {stw, nst, 1, bl_one(0, bl_loc(1, VK_SNB_F_SRC_ALPHA, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "SRC_ALPHA of a vec4 whose .x alone is stored (4298d2fa)"},
            {stw, nst, 1, bl_one(0, bl_loc(1, VK_SNB_F_ONE, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "ONE_MINUS_SRC_ALPHA likewise"},
            {stw, nst, 1, bl_one(0, bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MAX)), VK_SNB_FETCH_TILE, "an RGBA8 alpha lane MAX of that undefined alpha"},
            {smw, nsm, 4, bl_one(2, bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_SRC_COLOR, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "the source alpha of a vec3"},
            {bfw, nbf, 1, bl_one(0, bl_loc(4, 0x61, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "CONSTANT_COLOR"},
            {bfw, nbf, 1, bl_one(0, bl_loc(4, VK_SNB_F_ONE, 0x0b, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "SRC_ALPHA_SATURATE"},
            {bfw, nbf, 1, bl_one(0, bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, 0x10, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "SRC1_COLOR"},
            {bfw, nbf, 1, bl_one(0, bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, 0, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "equation 0"},
            {bfw, nbf, 1, bl_one(0, bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, 6)), VK_SNB_FETCH_TILE, "equation 6"},
            {bfw, nbf, 1, bl_one(0, bl_loc(3, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), VK_SNB_FETCH_TILE, "a target of 3 components"},
            {smw, nsm, 1, bl_one(1, ONE1), VK_SNB_FETCH_TILE, "a blended location not encoded"},
            {smw, nsm, 9, bl_one(3, ONE1), VK_SNB_FETCH_TILE, "a blended location without an output"},
            {iw, ni, 1, bl_one(0, ONE1), VK_SNB_FETCH_TILE, "an integer output"},
            {bfw, nbf, 1, bl_one(0, ONE1), 7, "an unknown fetch"},
        };
        for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
            d = 0; p = vk_spirv_snorm_blend(bad[i].w, bad[i].n, bad[i].mask, &bad[i].b, bad[i].fetch, 0, 8, &n, &d);
            CHECK(!p && d == ~0u, "refused: %s (module %p, done %#x)", bad[i].what, (void *)p, d);
            free(p);
        }
        d = 0; p = vk_spirv_snorm_blend(bfw, nbf, 1, NULL, VK_SNB_FETCH_TILE, 0, 0, &n, &d);
        CHECK(!p && d == ~0u, "refused: no blend");
        vk_snorm_blend ok4 = bl_one(0, bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_ADD));
        p = vk_spirv_snorm_blend(stw, nst, 1, &ok4, VK_SNB_FETCH_TILE, 0, 0, &n, &d);
        CHECK(p && d == 1, "accepted: RGBA8 whose alpha lane keeps the destination (no source alpha read) of 4298d2fa's shape");
        free(p);
        /* which tuples read the source alpha */
        struct { vk_snorm_blend_loc l; int reads; } ra[] = {
            {ONE1, 0}, {bl_loc(1, VK_SNB_F_SRC_ALPHA, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD), 1},
            {bl_loc(1, VK_SNB_F_ONE, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_SUB, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD), 1},
            {bl_loc(1, VK_SNB_F_SRC_ALPHA, VK_SNB_F_ONE, VK_SNB_EQ_MIN, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD), 0},
            {bl_loc(2, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_SRC_ALPHA, VK_SNB_F_ONE, VK_SNB_EQ_MAX), 0},
            {bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_ADD), 0},
            {bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD), 1},
            {bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_MIN), 1},
            {bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_OM_SRC_COLOR, VK_SNB_EQ_ADD), 1},
            {bl_loc(4, VK_SNB_F_DST_ALPHA, VK_SNB_F_DST_COLOR, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_DST_ALPHA, VK_SNB_EQ_REV_SUB), 0},
        };
        for (size_t i = 0; i < sizeof ra / sizeof *ra; i++)
            CHECK(vk_snorm_blend_reads_src_alpha(&ra[i].l) == ra[i].reads, "reads the source alpha, tuple %zu: %d", i, vk_snorm_blend_reads_src_alpha(&ra[i].l));
        /* the registry */
        static vk_snorm_blend_reg r1 = {PTHREAD_MUTEX_INITIALIZER}, r2 = {PTHREAD_MUTEX_INITIALIZER};
        vk_snorm_blend t1 = bl_one(0, ONE1), t1b = t1, t2 = bl_one(0, bl_loc(2, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD));
        t1b.loc[0].pad = 9; t1b.loc[5] = ONE1;   /* outside the mask and padding: the same tuple */
        uint32_t i1 = vk_snorm_blend_index(&r1, &t1), i1b = vk_snorm_blend_index(&r1, &t1b), i2 = vk_snorm_blend_index(&r1, &t2);
        CHECK(i1 == 1 && i1b == 1 && i2 == 2 && vk_snorm_blend_index(&r1, &t1) == 1, "registry numbers %u %u %u", i1, i1b, i2);
        const vk_snorm_blend *g1 = vk_snorm_blend_at(&r1, 1);
        CHECK(g1 && g1->mask == 1 && !memcmp(&g1->loc[0], &ONE1, sizeof ONE1) && !g1->loc[5].comps, "registry entry 1 in its canonical form");
        CHECK(!vk_snorm_blend_at(&r1, 0) && !vk_snorm_blend_at(&r1, 3), "registry: no entry 0 or 3");
        vk_snorm_blend tb = bl_one(0, bl_loc(1, 0x61, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD)), t0 = t1, tw = t1;
        t0.mask = 0; tw.mask = 0x100;
        CHECK(!vk_snorm_blend_index(&r1, &tb) && !vk_snorm_blend_index(&r1, &t0) && !vk_snorm_blend_index(&r1, &tw), "registry: refused tuples get no number");
        uint32_t filled = 2, lastn = 0;
        for (int i = 0; filled < VK_SNB_TUPLES + 5; i++) {   /* to the end, distinct tuples */
            vk_snorm_blend t = bl_one((uint32_t)(i % 8), bl_loc(4, (uint8_t)(1 + i % 10), (uint8_t)(1 + i / 10 % 10), (uint8_t)(1 + i / 100 % 5), VK_SNB_F_ONE, VK_SNB_F_ZERO, VK_SNB_EQ_ADD));
            uint32_t k = vk_snorm_blend_index(&r1, &t); filled++;
            if (filled <= VK_SNB_TUPLES) CHECK(k == filled, "registry: tuple %u got number %u", filled, k);
            else CHECK(k == 0, "registry full: tuple %u got number %u", filled, k);
            lastn = k ? k : lastn;
        }
        CHECK(lastn == VK_SNB_TUPLES && vk_snorm_blend_index(&r1, &t2) == 2, "registry full: the existing tuples are still found");
        static vk_snorm_blend many[100]; reg_job jobs[4]; pthread_t th[4];
        for (int i = 0; i < 100; i++) many[i] = bl_one((uint32_t)(i % 3), bl_loc(i % 2 ? 4 : 1, (uint8_t)(1 + i % 10), (uint8_t)(1 + i / 10), VK_SNB_EQ_SUB, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD));
        for (int k = 0; k < 4; k++) { jobs[k] = (reg_job){&r2, many, 100, 25 * k, {0}}; pthread_create(&th[k], NULL, reg_thread, &jobs[k]); }
        for (int k = 0; k < 4; k++) pthread_join(th[k], NULL);
        uint32_t seen[VK_SNB_TUPLES + 1] = {0}; int bad_t = 0;
        for (int i = 0; i < 100; i++) {
            uint32_t k = jobs[0].got[i];
            for (int q = 1; q < 4; q++) if (jobs[q].got[i] != k) bad_t++;
            if (k >= 1 && k <= 100) seen[k]++; else bad_t++;
        }
        for (int k = 1; k <= 100; k++) if (seen[k] != 1) bad_t++;
        CHECK(!bad_t && atomic_load(&r2.n) == 100, "registry from 4 threads: %d inconsistencies, %u entries", bad_t, atomic_load(&r2.n));
    }
    item_end("T10.6", "vk_spirv_snorm_blend: tile image variables and reads at the blended locations (OpEntryPoint from SPIR-V 1.4), the sampled test variant; refusals (undefined source alpha, constant / dual-source / saturate factors, unknown equations); the tuple registry; modules for spirv-val");
    const char *why = setup();
    if (why) { item_skip("T10.2", "lavapipe: snorm8 epilogue", why); item_skip("T10.5", "lavapipe: snorm8 epilogue, R8 / RG8", why);
               item_skip("T10.7", "lavapipe: the blend in the epilogue", why); item_skip("T10.7s", "lavapipe: overlapping stamps", why); return finish(); }
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(pd, VK_FORMAT_R8G8B8A8_SNORM, &fp);
    int snorm_rt = !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    item_begin();
    VkShaderModule vs = module(vsw, nv), fs = module(fsw, nf), fs1 = p1 ? module(p1, n1) : VK_NULL_HANDLE, fs2 = pp ? module(pp, np1) : VK_NULL_HANDLE;
    CHECK(vs && fs && fs1 && fs2, "shader modules");
    uint8_t ref0[W * 4], ref1[W * 4], got0[W * 4], got1[W * 4];
    if (vs && fs1) {
        CHECK(render(vs, fs1, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, got0, got1), "patched: submission");
        if (snorm_rt) {
            CHECK(render(vs, fs, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_UNORM, ref0, ref1), "reference: submission");
            /* the same value when sampled through SNORM: -128 and -127 both read -1 (lavapipe writes -1.0 as -128, Vulkan's
               conversion and the epilogue give -127) */
            int bad = 0, minus = 0;
            for (int i = 0; i < W * 4; i++) {
                int a = (int8_t)ref0[i], b = (int8_t)got0[i];
                if (a == b) continue;
                if ((a == -128 && b == -127) || (a == -127 && b == -128)) { minus++; continue; }
                if (bad++ < 4) CHECK(0, "pixel %d component %d: SNORM target %d, patched into UNORM %d", i / 4, i % 4, a, b);
            }
            printf("  against the SNORM target: %d components differ only as -128 / -127 (both read -1.0)\n", minus);
            CHECK(!memcmp(ref1, got1, sizeof ref1), "location 1 (not in the mask) changed");
        } else printf("  this device cannot render SNORM: the CPU encoding is the reference\n");
        int bad = 0, off = 0;
        for (int x = 0; x < W; x++) {
            float k = (float)x, t = k / 255.0f, v[4] = {t * 2.6f - 1.3f, (k - 128.0f) / 127.0f, (k - 128.0f + 0.5f) / 127.0f, -t};
            for (int c = 0; c < 4; c++) {
                int d = (int)(int8_t)got0[x * 4 + c] - (int)(int8_t)snorm_byte(v[c]);
                if (d) off++;
                if ((d > 1 || d < -1 || (c == 1 && d)) && bad++ < 4) CHECK(0, "pixel %d component %d: %d, the CPU encodes %d", x, c, (int8_t)got0[x * 4 + c], (int8_t)snorm_byte(v[c]));
            }
        }
        printf("  %d of %d components one step from the CPU's encoding (halfway values; the SNORM steps exact)\n", off, W * 4);
        CHECK((int8_t)got0[0] == -127 && (int8_t)got0[255 * 4] == 127, "clamped ends: %d %d", (int8_t)got0[0], (int8_t)got0[255 * 4]);
    }
    if (vs && fs2) {   /* twice: the second epilogue re-encodes bytes it reads as floats: not the same, and not what anyone wants */
        uint8_t twice0[W * 4], twice1[W * 4];
        CHECK(render(vs, fs2, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, twice0, twice1), "twice: submission");
        CHECK(memcmp(twice0, got0, sizeof got0), "a second epilogue gave the same bytes (the comparison would not see a double encoding)");
    }
    CHECK(!g_vk_errors, "%u validation errors", g_vk_errors);
    item_end("T10.2", "lavapipe: the patched shader writes into RGBA8 UNORM the bytes the original writes into RGBA8 SNORM (location 1 untouched)");
    item_begin();
    {
        static const VkFormat sn[3] = {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8A8_SNORM}, un[3] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
        static const uint32_t bpp[3] = {1, 2, 4}, wm[3] = {0x1, 0x3, 0x7}, comps[3] = {1, 2, 3};
        static uint8_t ref[3][W * 4], got[3][W * 4]; uint8_t *rp[3] = {ref[0], ref[1], ref[2]}, *gp[3] = {got[0], got[1], got[2]};
        int rt[3];
        for (int i = 0; i < 3; i++) { VkFormatProperties q; vkGetPhysicalDeviceFormatProperties(pd, sn[i], &q); rt[i] = !!(q.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT); }
        VkShaderModule fsm = smw ? module(smw, nsm) : VK_NULL_HANDLE, fsp = ps ? module(ps, nps) : VK_NULL_HANDLE;
        CHECK(vs && fsm && fsp, "shader modules");
        if (vs && fsm && fsp) {
            CHECK(render_n(vs, fsp, 3, un, bpp, wm, gp), "patched: submission");
            int all_rt = rt[0] && rt[1] && rt[2];
            if (all_rt) CHECK(render_n(vs, fsm, 3, sn, bpp, wm, rp), "reference: submission");
            printf("  SNORM renderable here: R8 %d, RG8 %d, RGBA8 %d%s\n", rt[0], rt[1], rt[2], all_rt ? "" : " (the CPU encoding is the reference)");
            int bad = 0, minus = 0, off = 0;
            for (int i = 0; i < 3; i++)
                for (int x = 0; x < W; x++) {
                    float k = (float)x, tt = k / 255.0f;
                    float v[3][3] = {{tt * 2.6f - 1.3f}, {(k - 128.0f) / 127.0f, -tt}, {(k - 128.0f + 0.5f) / 127.0f, tt - 0.5f, 1.0f - 2.0f * tt}};
                    for (uint32_t c = 0; c < comps[i]; c++) {
                        int b = (int8_t)got[i][x * bpp[i] + c];
                        int d = b - (int8_t)snorm_byte(v[i][c]);
                        if (d) off++;
                        if ((d > 1 || d < -1) && bad++ < 4) CHECK(0, "target %d pixel %d component %u: %d, the CPU encodes %d", i, x, c, b, (int8_t)snorm_byte(v[i][c]));
                        if (all_rt) {
                            int a = (int8_t)ref[i][x * bpp[i] + c];
                            if (a == b) continue;
                            if ((a == -128 && b == -127) || (a == -127 && b == -128)) { minus++; continue; }
                            if (bad++ < 4) CHECK(0, "target %d pixel %d component %u: SNORM target %d, patched into UNORM %d", i, x, c, a, b);
                        }
                    }
                    if (i == 2 && got[2][x * 4 + 3] && bad++ < 4) CHECK(0, "pixel %d: alpha written (%u) through mask 0x7", x, got[2][x * 4 + 3]);
                }
            printf("  R8 / RG8 / RGBA8 (vec3): %d components differ from the SNORM targets only as -128 / -127, %d one step from the CPU's encoding\n", minus, off);
            CHECK((int8_t)got[0][0] == -127 && (int8_t)got[0][W - 1] == 127, "R8 clamped ends: %d %d", (int8_t)got[0][0], (int8_t)got[0][W - 1]);
            CHECK((int8_t)got[1][2 * 128] == 0 && (int8_t)got[1][2 * 255] == 127 && (int8_t)got[1][2 * 255 + 1] == -127, "RG8 steps: %d %d %d",
                  (int8_t)got[1][2 * 128], (int8_t)got[1][2 * 255], (int8_t)got[1][2 * 255 + 1]);
        }
    }
    CHECK(!g_vk_errors, "%u validation errors", g_vk_errors);
    item_end("T10.5", "lavapipe: float / vec2 / vec3 outputs patched into R8 / RG8 / RGBA8 UNORM write the bytes of R8 / RG8 / RGBA8 SNORM");
    /* T10.7: the blend's arithmetic on lavapipe (the SAMPLED variant), every supported tuple over a grid */
    item_begin();
    VkShaderModule bvs = bvw ? module(bvw, nbv) : VK_NULL_HANDLE;
    static float srcs[BW * 4]; static uint8_t init[4][BW * BW * 4], got[BW * BW * 4];   /* the grid (T10.7l too) */
    CHECK(bvs && bfw, "the grid's modules");
    if (bvs && bfw) {
        for (int x = 0; x < BW; x++) {   /* column x: SNORM steps (x = 0 past -1), halfway values, past both ends, descending */
            float k = (float)x;
            srcs[4 * x + 0] = (k - 128.0f) / 127.0f; srcs[4 * x + 1] = (k - 128.0f + 0.5f) / 127.0f;
            srcs[4 * x + 2] = k / 255.0f * 2.6f - 1.3f; srcs[4 * x + 3] = (127.0f - k) / 127.0f;
        }
        for (int comps = 1; comps <= 4; comps *= 2)   /* row y: every destination byte, each component its own */
            for (int y = 0; y < BW; y++) for (int x = 0; x < BW; x++) for (int c = 0; c < comps; c++) init[comps - 1][((size_t)y * BW + x) * comps + c] = (uint8_t)(y + 64 * c);
        vk_snorm_blend_loc tl[512]; int nt = 0;
        static const uint8_t eqs3[3] = {VK_SNB_EQ_ADD, VK_SNB_EQ_SUB, VK_SNB_EQ_REV_SUB};
        for (int e = 0; e < 3; e++) for (int fs = VK_SNB_F_ZERO; fs <= VK_SNB_F_OM_DST_COLOR; fs++) for (int fd = VK_SNB_F_ZERO; fd <= VK_SNB_F_OM_DST_COLOR; fd++)
            tl[nt++] = bl_loc(4, (uint8_t)fs, (uint8_t)fd, eqs3[e], (uint8_t)fs, (uint8_t)fd, eqs3[e]);   /* RGBA8: every factor pair of ADD / SUB / REV_SUB */
        tl[nt++] = bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MIN, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MIN);
        tl[nt++] = bl_loc(4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MAX, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MAX);
        static const vk_snorm_blend_loc mixed[] = {   /* RGBA8, rgb and alpha their own */
            {4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_ADD, 0},
            {4, VK_SNB_F_SRC_ALPHA, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_ADD, 0},
            {4, VK_SNB_F_DST_COLOR, VK_SNB_F_ZERO, VK_SNB_EQ_ADD, VK_SNB_F_DST_ALPHA, VK_SNB_F_ZERO, VK_SNB_EQ_ADD, 0},
            {4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_REV_SUB, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MAX, 0},
            {4, VK_SNB_F_OM_DST_COLOR, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_SUB, 0},
            {4, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MIN, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, 0},
            {4, VK_SNB_F_SRC_COLOR, VK_SNB_F_DST_COLOR, VK_SNB_EQ_SUB, VK_SNB_F_OM_DST_ALPHA, VK_SNB_F_DST_ALPHA, VK_SNB_EQ_REV_SUB, 0},
            {4, VK_SNB_F_ZERO, VK_SNB_F_OM_SRC_COLOR, VK_SNB_EQ_ADD, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_ADD, 0},
        };
        for (size_t i = 0; i < sizeof mixed / sizeof *mixed; i++) tl[nt++] = mixed[i];
        for (int fs = VK_SNB_F_ZERO; fs <= VK_SNB_F_OM_DST_COLOR; fs++) for (int fd = VK_SNB_F_ZERO; fd <= VK_SNB_F_OM_DST_COLOR; fd++)
            tl[nt++] = bl_loc(1, (uint8_t)fs, (uint8_t)fd, VK_SNB_EQ_ADD, (uint8_t)fs, (uint8_t)fd, VK_SNB_EQ_ADD);   /* R8: every factor pair of ADD (alpha 1) */
        for (int e = VK_SNB_EQ_SUB; e <= VK_SNB_EQ_MAX; e++) {
            tl[nt++] = bl_loc(1, VK_SNB_F_ONE, VK_SNB_F_ONE, (uint8_t)e, VK_SNB_F_ONE, VK_SNB_F_ONE, (uint8_t)e);
            tl[nt++] = bl_loc(1, VK_SNB_F_SRC_COLOR, VK_SNB_F_OM_DST_ALPHA, (uint8_t)e, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_ADD);
            tl[nt++] = bl_loc(2, VK_SNB_F_ONE, VK_SNB_F_ONE, (uint8_t)e, VK_SNB_F_ONE, VK_SNB_F_ONE, (uint8_t)e);   /* RG8 */
            tl[nt++] = bl_loc(2, VK_SNB_F_DST_ALPHA, VK_SNB_F_OM_SRC_COLOR, (uint8_t)e, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MAX);
        }
        tl[nt++] = bl_loc(2, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD);
        int ran = 0, bad_t = 0; long pixels = 0;
        for (int i = 0; i < nt; i++) {
            vk_snorm_blend b = bl_one(0, tl[i]); size_t n = 0; uint32_t d = 0;
            uint32_t *p = vk_spirv_snorm_blend(bfw, nbf, 1, &b, VK_SNB_FETCH_SAMPLED, 0, 8, &n, &d);
            VkShaderModule m = p ? module(p, n) : VK_NULL_HANDLE; free(p);
            int ok = m && draw_grid(bvs, m, unorm_of(tl[i].comps), tl[i].comps, init[tl[i].comps - 1], 1, DG_SAMPLED, 1, 0, srcs, sizeof srcs, got);
            if (m) vkDestroyShaderModule(dev, m, NULL);
            if (!ok) { if (bad_t++ < 6) CHECK(0, "tuple %d (%u: rgb %u %u eq %u, alpha %u %u eq %u): no module or submission", i, tl[i].comps, tl[i].src_rgb, tl[i].dst_rgb, tl[i].eq_rgb, tl[i].src_a, tl[i].dst_a, tl[i].eq_a); continue; }
            int worst; long nd = grid_diff(&tl[i], srcs, init[tl[i].comps - 1], got, 0, &worst);
            ran++; pixels += (long)BW * BW * tl[i].comps;
            if (nd && bad_t++ < 6) CHECK(0, "tuple %d (%u: rgb %u %u eq %u, alpha %u %u eq %u): %ld components differ from the reference, by up to %d", i, tl[i].comps,
                                         tl[i].src_rgb, tl[i].dst_rgb, tl[i].eq_rgb, tl[i].src_a, tl[i].dst_a, tl[i].eq_a, nd, worst);
        }
        printf("  %d tuples (R8 / RG8 / RGBA8), %ld components: %d tuples not byte for byte the reference\n", ran, pixels, bad_t);
        CHECK(ran == nt, "%d of %d tuples ran", ran, nt);
        /* negative controls */
        {   /* 1. the encoding alone (the draw neither skipped nor blended) is not the blend: the comparison sees that */
            size_t n = 0; uint32_t d = 0; uint32_t *p = vk_spirv_snorm_out(bfw, nbf, 1, &n, &d);
            VkShaderModule m = p ? module(p, n) : VK_NULL_HANDLE; free(p); int worst;
            int ok = m && draw_grid(bvs, m, VK_FORMAT_R8_UNORM, 1, init[0], 1, DG_PLAIN, 1, 0, srcs, sizeof srcs, got);
            if (m) vkDestroyShaderModule(dev, m, NULL);
            long nd = ok ? grid_diff(&ONE1, srcs, init[0], got, 0, &worst) : 0;
            CHECK(ok && nd > BW * BW / 2, "control 1: the encoding without the blend differs from the ADD ONE / ONE reference in only %ld of %d", nd, BW * BW);
            printf("  control 1: the encoding without the blend differs from ADD ONE / ONE in %ld of %d components\n", nd, BW * BW);
        }
        struct { vk_snorm_blend_loc l; int flags; const char *what; } ctl[] = {
            {bl_loc(1, VK_SNB_F_ONE, VK_SNB_F_DST_ALPHA, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_ADD), REF_DST_ALPHA_FROM_VIEW, "2: an R8 target's alpha read through the view, not 1"},
            {bl_loc(4, VK_SNB_F_OM_SRC_COLOR, VK_SNB_F_ONE, VK_SNB_EQ_ADD, VK_SNB_F_OM_SRC_COLOR, VK_SNB_F_ONE, VK_SNB_EQ_ADD), REF_NO_FACTOR_CLAMP, "3: factors not clamped to [-1, 1]"},
        };
        for (size_t i = 0; i < sizeof ctl / sizeof *ctl; i++) {
            vk_snorm_blend b = bl_one(0, ctl[i].l); size_t n = 0; uint32_t d = 0; int w1, w2;
            uint32_t *p = vk_spirv_snorm_blend(bfw, nbf, 1, &b, VK_SNB_FETCH_SAMPLED, 0, 8, &n, &d);
            VkShaderModule m = p ? module(p, n) : VK_NULL_HANDLE; free(p);
            int ok = m && draw_grid(bvs, m, unorm_of(ctl[i].l.comps), ctl[i].l.comps, init[ctl[i].l.comps - 1], 1, DG_SAMPLED, 1, 0, srcs, sizeof srcs, got);
            if (m) vkDestroyShaderModule(dev, m, NULL);
            long right = ok ? grid_diff(&ctl[i].l, srcs, init[ctl[i].l.comps - 1], got, 0, &w1) : -1, wrong = ok ? grid_diff(&ctl[i].l, srcs, init[ctl[i].l.comps - 1], got, ctl[i].flags, &w2) : -1;
            CHECK(ok && !right && wrong > 0, "control %s: %ld differences from the reference, %ld from the wrong one", ctl[i].what, right, wrong);
            printf("  control %s: the shader matches the reference, differs from the wrong one in %ld components\n", ctl[i].what, wrong);
        }
    }
    CHECK(!g_vk_errors, "%u validation errors", g_vk_errors);
    item_end("T10.7", "lavapipe: the blend in the epilogue (SAMPLED variant) byte for byte Vulkan's SNORM8 blend over every destination byte, every supported tuple (R8 / RG8 / RGBA8); negative controls differ");
    /* T10.7s: overlapping stamps of 4298d2fa's shape (the stand-in, and the game's module when at hand) */
    item_begin();
    size_t ns4 = 0; uint32_t *s4 = m4w && g_game_features ? strip_interlock(m4w, nm4, &ns4) : NULL;
    const uint32_t *sm[2] = {stw, s4}; size_t sn[2] = {nst, ns4}; const char *sname[2] = {"stand-in", "game's 4298d2fa"};
    enum { NSTAMP = 17 };
    static uint8_t ubo[NSTAMP * UBO_STRIDE], sinit[BW * BW], sgot[BW * BW], sref[2][BW * BW]; static float fl[BW * BW];
    int sref_ok[2] = {0, 0};   /* T10.7l reuses the references */
    {
        if (m4w && !g_game_features) printf("  the game's 4298d2fa: this device lacks shaderFloat64 / shaderImageGatherExtended, not run\n");
        if (m4w && g_game_features) CHECK(s4, "the game's 4298d2fa uses fragment shader interlock");
        for (int k = 0; k < NSTAMP; k++) {   /* centres over the middle, radii 0.12-0.32, strengths of both signs past 1, steepness, offsets */
            float *c = (float *)(ubo + (size_t)k * UBO_STRIDE), cx = 0.25f + 0.5f * (float)((k * 37) % 17) / 16.0f, cy = 0.25f + 0.5f * (float)((k * 53) % 17) / 16.0f;
            float r = 0.12f + 0.2f * (float)((k * 29) % 17) / 16.0f, s = (k & 1 ? -1.0f : 1.0f) * (0.25f + 0.08f * (float)k);
            c[0] = 2.0f * cx - 1.0f; c[1] = 0.0f; c[2] = 1.0f - 2.0f * cy; c[3] = 2.0f * r;
            c[4] = s > 0 ? s : 0.0f; c[5] = s < 0 ? -s : 0.0f; c[6] = 6.0f + 2.0f * (float)(k % 5); c[7] = 0.1f * (float)(k % 4);
        }
        for (int y = 0; y < BW; y++) for (int x = 0; x < BW; x++) sinit[y * BW + x] = (uint8_t)(int8_t)lrintf(40.0f * sinf((float)x * 0.05f) * cosf((float)y * 0.07f));
        for (int q = 0; q < 2; q++) if (sm[q] && bvs) {
            VkShaderModule m0 = module(sm[q], sn[q]);
            vk_snorm_blend b = bl_one(0, ONE1); size_t n = 0; uint32_t d = 0;
            uint32_t *p = vk_spirv_snorm_blend(sm[q], sn[q], 1, &b, VK_SNB_FETCH_SAMPLED, 0, 8, &n, &d);
            VkShaderModule m1 = p ? module(p, n) : VK_NULL_HANDLE; free(p);
            CHECK(m0 && m1, "%s: modules", sname[q]);
            if (!m0 || !m1) continue;
            uint8_t *ref = sref[q];
            memcpy(ref, sinit, BW * BW);
            int ok = 1;
            for (int k = 0; k < NSTAMP && ok; k++) {   /* the stamp's own values (the unpatched module into R32F), blended on the CPU */
                ok = draw_grid(bvs, m0, VK_FORMAT_R32_SFLOAT, 4, NULL, 1, DG_PLAIN, 1, 1, ubo + (size_t)k * UBO_STRIDE, UBO_STRIDE, (uint8_t *)fl);
                for (int i = 0; i < BW * BW; i++) { float src[4] = {fl[i], 0, 0, 0}; ref_blend(&ONE1, src, &ref[i], 0); }
            }
            sref_ok[q] = ok;
            ok = ok && draw_grid(bvs, m1, VK_FORMAT_R8_UNORM, 1, sinit, NSTAMP, DG_SAMPLED, 1, 1, ubo, UBO_STRIDE, sgot);
            CHECK(ok, "%s: submissions", sname[q]);
            long nd = 0, moved = 0; int worst = 0;
            for (int i = 0; i < BW * BW && ok; i++) {
                if (sgot[i] != sinit[i]) moved++;
                if (sgot[i] != ref[i]) { nd++; int dd = abs((int)(int8_t)sgot[i] - (int)(int8_t)ref[i]); if (dd > worst) worst = dd; }
            }
            printf("  %s: %d overlapping ADD ONE / ONE stamps, %ld of %d pixels changed; %ld differ from the CPU blend of the stamps' values (by up to %d)\n",
                   sname[q], NSTAMP, moved, BW * BW, nd, worst);
            CHECK(!nd, "%s: %ld pixels differ from the reference, by up to %d", sname[q], nd, worst);
            CHECK(moved > BW * BW / 4, "%s: the stamps changed only %ld pixels", sname[q], moved);
            vkDestroyShaderModule(dev, m0, NULL); vkDestroyShaderModule(dev, m1, NULL);
        }
        if (!m4w) printf("  the game's 4298d2fa: no seed archive here, the stand-in only\n");
    }
    CHECK(!g_vk_errors, "%u validation errors", g_vk_errors);
    item_end("T10.7s", "lavapipe: 17 overlapping ADD ONE / ONE stamps of 4298d2fa's shape (stand-in; the game's module when at hand) equal the CPU blend of their own values");
    /* T10.7l (review of A2, fix 6): the attachment read in its own pass, in rasterization order, as the tile image reads */
    if (!g_local_read) item_skip("T10.7l", "lavapipe: the blend reading its attachment in the pass", "no dynamicRenderingLocalRead / rasterizationOrderColorAttachmentAccess here");
    else {
        item_begin();
        if (bvs && bfw) {   /* two overlapping triangles in one draw (two instances): every pixel blended twice, in order */
            const vk_snorm_blend_loc lt[] = {
                ONE1,
                bl_loc(1, VK_SNB_F_SRC_COLOR, VK_SNB_F_OM_DST_ALPHA, VK_SNB_EQ_REV_SUB, VK_SNB_F_ZERO, VK_SNB_F_ONE, VK_SNB_EQ_ADD),
                bl_loc(2, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MAX, VK_SNB_F_ONE, VK_SNB_F_ONE, VK_SNB_EQ_MAX),
                bl_loc(4, VK_SNB_F_SRC_ALPHA, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_ADD, VK_SNB_F_ONE, VK_SNB_F_OM_SRC_ALPHA, VK_SNB_EQ_ADD),
                bl_loc(4, VK_SNB_F_DST_COLOR, VK_SNB_F_ONE, VK_SNB_EQ_SUB, VK_SNB_F_OM_DST_ALPHA, VK_SNB_F_DST_ALPHA, VK_SNB_EQ_REV_SUB),
            };
            for (size_t i = 0; i < sizeof lt / sizeof *lt; i++) {
                vk_snorm_blend b = bl_one(0, lt[i]); size_t n = 0; uint32_t d = 0;
                uint32_t *p = vk_spirv_snorm_blend(bfw, nbf, 1, &b, VK_SNB_FETCH_LOCAL_READ, 0, 8, &n, &d);
                VkShaderModule m = p ? module(p, n) : VK_NULL_HANDLE; free(p);
                int ok = m && draw_grid(bvs, m, unorm_of(lt[i].comps), lt[i].comps, init[lt[i].comps - 1], 1, DG_LOCAL, 2, 0, srcs, sizeof srcs, got);
                if (m) vkDestroyShaderModule(dev, m, NULL);
                long nd = 0; int worst = 0;
                for (int y = 0; y < BW && ok; y++) for (int x = 0; x < BW; x++) {
                    size_t q = ((size_t)y * BW + x) * lt[i].comps; uint8_t px[4] = {0, 0, 0, 0};
                    memcpy(px, init[lt[i].comps - 1] + q, lt[i].comps); ref_blend(&lt[i], &srcs[4 * x], px, 0); ref_blend(&lt[i], &srcs[4 * x], px, 0);
                    for (int c = 0; c < lt[i].comps; c++) if (px[c] != got[q + c]) { nd++; int dd = abs((int)(int8_t)px[c] - (int)(int8_t)got[q + c]); if (dd > worst) worst = dd; }
                }
                CHECK(ok && !nd, "in-pass tuple %zu (%u: rgb %u %u eq %u, alpha %u %u eq %u), blended twice in one draw: %s%ld components differ, by up to %d", i, lt[i].comps,
                      lt[i].src_rgb, lt[i].dst_rgb, lt[i].eq_rgb, lt[i].src_a, lt[i].dst_a, lt[i].eq_a, ok ? "" : "no module or submission; ", nd, worst);
            }
            printf("  %zu tuples blended twice by two overlapping triangles of one draw, in the pass\n", sizeof lt / sizeof *lt);
        }
        for (int q = 0; q < 2; q++) if (sm[q] && bvs && sref_ok[q]) {   /* the 17 stamps in one pass, no copies */
            vk_snorm_blend b = bl_one(0, ONE1); size_t n = 0; uint32_t d = 0;
            uint32_t *p = vk_spirv_snorm_blend(sm[q], sn[q], 1, &b, VK_SNB_FETCH_LOCAL_READ, 0, 8, &n, &d);
            VkShaderModule m1 = p ? module(p, n) : VK_NULL_HANDLE; free(p);
            int ok = m1 && draw_grid(bvs, m1, VK_FORMAT_R8_UNORM, 1, sinit, NSTAMP, DG_LOCAL, 1, 1, ubo, UBO_STRIDE, sgot);
            if (m1) vkDestroyShaderModule(dev, m1, NULL);
            long nd = 0; int worst = 0;
            for (int i = 0; i < BW * BW && ok; i++) if (sgot[i] != sref[q][i]) { nd++; int dd = abs((int)(int8_t)sgot[i] - (int)(int8_t)sref[q][i]); if (dd > worst) worst = dd; }
            printf("  %s: %d overlapping ADD ONE / ONE stamps in one pass, %ld pixels differ from the CPU blend (by up to %d)\n", sname[q], NSTAMP, nd, worst);
            CHECK(ok && !nd, "%s in one pass: %s%ld pixels differ, by up to %d", sname[q], ok ? "" : "no module or submission; ", nd, worst);
        }
        CHECK(!g_vk_errors, "%u validation errors", g_vk_errors);
        item_end("T10.7l", "lavapipe: the blend reading its attachment in the pass in rasterization order (LOCAL_READ variant, no copies): overlapping triangles of one draw and 17 stamps in one pass equal the references");
    }
    free(s4);
    free(bvw); free(bfw); free(stw); free(m4w);
    free(smw); free(ps); free(ps1);
    return finish();
}
