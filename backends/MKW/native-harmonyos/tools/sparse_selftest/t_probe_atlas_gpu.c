/* T22.g: TOTK_OHOS_MKW_PROBE_ATLAS on lavapipe: the probe filter chain drawn as today (one pass per level into its mip) and
   as the atlas draws it (one pass of 32x32 cells in a 192x96x6 scratch image, then vkCmdCopyImage into the mips with
   vk_probe_atlas.h's regions and grouping), compared byte for byte.
     The chain (artifacts/runs/mkw-race3-pd/passdump/index.txt:202-237): three chains of six levels, 32x32 .. 1x1, each a
     full-screen triangle (indexed, the attribute RGBA16F at stride 16) into six B10G11R11 attachments = six layers of mip
     L >= 1: chain 0 into a 64x64x6 image (4744589b's cube), chains 1 and 2 into layers 0-5 and 6-11 of a 64x64x12 image
     (765844f5's array), each level sampling a 64x64x6 B10G11R11 cube with mips (random finite texels) at explicit LODs.
     Shaders: t_probe_atlas.vert (b98b7158's position and face directions), t_probe_atlas.frag (straight-line, six whole
     outputs, gl_FragCoord.w read, x / y not). The targets start as a clear colour; every pass as vk_draw.c records it:
     GENERAL layout, the y-flipped viewport (x, y + h, w, -h), the scissor of the level, full barriers between passes; today's
     passes LOAD / STORE, the atlas DONT_CARE / STORE after an UNDEFINED -> GENERAL barrier.
   Items:
     T22.g1 every level of both images (and level 0, untouched) equals today's, byte for byte; no validation error (when the
            layer is there).
     T22.g2 negative controls, each must differ: N1 the copies taken one texel to the right of the cells; N2 the XY variant
            (gl_FragCoord.xy read: what vk_shader.c refuses); N3 a triangle over half the level (what vk_pa_covers refuses:
            today's leaves the clear colour there, the atlas its scratch); N4 the full-screen triangle culled (back faces
            culled, the front face clockwise: today's draws nothing, the atlas copies its scratch). vk_pa_covers refuses N3's
            and N4's triangles.
     T22.g3 vk_pa_covers's facing against this Vulkan: the full-screen triangle in both windings, cull none / front / back /
            both, front face counter-clockwise / clockwise, through the y-flipped viewport: drawn exactly when it says so.
   Usage: t_probe_atlas_gpu <t_probe_atlas.vert.spv> <t_probe_atlas.frag.spv> <t_probe_atlas_XY.frag.spv> */
#include <vulkan/vulkan.h>
#include "vk_probe_atlas.h"
#include "selftest.h"

static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam;
static VkPhysicalDeviceMemoryProperties memp; static VkCommandPool cpool; static unsigned g_vk_errors; static int g_validation;
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { g_vk_errors++; if (g_vk_errors <= 8) fprintf(stderr, "    validation: %.400s\n", d->pMessage); }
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
    for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) g_validation = 1;
    free(lp);
    static const char *layer = "VK_LAYER_KHRONOS_validation", *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
        .pfnUserCallback = on_message};
    if (g_validation) { ici.pNext = &mci; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer; ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = &ext; }
    if (vkCreateInstance(&ici, NULL, &inst)) return "no Vulkan instance";
    if (g_validation) {
        PFN_vkCreateDebugUtilsMessengerEXT make = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
        static VkDebugUtilsMessengerEXT m; if (!make || make(inst, &mci, NULL, &m)) g_validation = 0;
    }
    printf("  Khronos validation: %s\n", g_validation ? "on (an error fails the item)" : "not in this container");
    uint32_t n = 8; VkPhysicalDevice pds[8]; if (vkEnumeratePhysicalDevices(inst, &n, pds) || !n) return "no Vulkan device";
    pd = pds[0];
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp); printf("  device: %s\n", pp.deviceName);
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .synchronization2 = 1, .dynamicRendering = 1};
    VkPhysicalDeviceFeatures2 e2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &e13};
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no graphics queue";
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(pd, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        return "B10G11R11 is not a filterable colour attachment here";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue); vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    if (vkCreateCommandPool(dev, &cpi, NULL, &cpool)) return "no command pool";
    return NULL;
}

typedef struct { VkImage i; VkDeviceMemory m; uint32_t w, h, levels, layers; } img;
static int mk_image(img *im, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkImageUsageFlags use, int cube) {
    memset(im, 0, sizeof *im);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_B10G11R11_UFLOAT_PACK32, .extent = {w, h, 1}, .mipLevels = levels, .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = use};
    if (vkCreateImage(dev, &ci, NULL, &im->i)) return 0;
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, im->i, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, 0)};
    if (vkAllocateMemory(dev, &ai, NULL, &im->m) || vkBindImageMemory(dev, im->i, im->m, 0)) return 0;
    im->w = w; im->h = h; im->levels = levels; im->layers = layers;
    return 1;
}
static void free_image(img *im) { if (im->i) vkDestroyImage(dev, im->i, NULL); if (im->m) vkFreeMemory(dev, im->m, NULL); memset(im, 0, sizeof *im); }
static VkImageView view_of(VkImage i, VkImageViewType t, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers) {
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = i, .viewType = t, .format = VK_FORMAT_B10G11R11_UFLOAT_PACK32,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, nlevels, layer, nlayers}};
    VkImageView v = VK_NULL_HANDLE; vkCreateImageView(dev, &vi, NULL, &v); return v;
}
typedef struct { VkBuffer b; VkDeviceMemory m; uint8_t *p; VkDeviceSize n; } hbuf;
static int mk_buf(hbuf *h, VkDeviceSize n, VkBufferUsageFlags use) {
    memset(h, 0, sizeof *h); h->n = n;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = use};
    if (vkCreateBuffer(dev, &bi, NULL, &h->b)) return 0;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, h->b, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    return !vkAllocateMemory(dev, &ai, NULL, &h->m) && !vkBindBufferMemory(dev, h->b, h->m, 0) && !vkMapMemory(dev, h->m, 0, n, 0, (void **)&h->p);
}
static void free_buf(hbuf *h) { if (h->m) { vkUnmapMemory(dev, h->m); vkFreeMemory(dev, h->m, NULL); } if (h->b) vkDestroyBuffer(dev, h->b, NULL); memset(h, 0, sizeof *h); }
static VkCommandBuffer cb_begin(void) {
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer c; vkAllocateCommandBuffers(dev, &cai, &c);
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(c, &cbi);
    return c;
}
static void cb_run(VkCommandBuffer c) {
    vkEndCommandBuffer(c);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence fence; vkCreateFence(dev, &fi, NULL, &fence);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    vkQueueSubmit(queue, 1, &si, fence); vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX);
    vkDestroyFence(dev, fence, NULL); vkFreeCommandBuffers(dev, cpool, 1, &c);
}
static void barrier_all(VkCommandBuffer c) {   /* nvn_vk.c vk_barrier_all */
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb}; vkCmdPipelineBarrier2(c, &di);
}
static void to_general(VkCommandBuffer c, VkImage i, int undefined) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = undefined ? 0 : VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = i,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b}; vkCmdPipelineBarrier2(c, &d);
}

/* ---------- the pipeline (vk_draw.c's: dynamic viewport, scissor, cull mode, front face; six B10G11R11 attachments) ---------- */
static VkDescriptorSetLayout dsl; static VkPipelineLayout playout; static VkDescriptorPool dpool; static VkDescriptorSet dset; static VkSampler samp;
static VkShaderModule module_of(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return VK_NULL_HANDLE;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *code = malloc((size_t)n); size_t got = fread(code, 1, (size_t)n, f); fclose(f);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n, .pCode = code};
    VkShaderModule m = VK_NULL_HANDLE; if (got == (size_t)n) vkCreateShaderModule(dev, &mi, NULL, &m);
    free(code); return m;
}
static VkPipeline mk_pipeline(VkShaderModule vs, VkShaderModule fs) {
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkVertexInputBindingDescription bd = {0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription ad = {0, 0, VK_FORMAT_R16G16B16A16_SFLOAT, 0};   /* NVN 0x29 at stride 16, as the dump's a0 */
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &bd,
        .vertexAttributeDescriptionCount = 1, .pVertexAttributeDescriptions = &ad};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState att[6]; for (int i = 0; i < 6; i++) att[i] = (VkPipelineColorBlendAttachmentState){.colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 6, .pAttachments = att};
    VkDynamicState dyn[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 4, .pDynamicStates = dyn};
    VkFormat cf[6]; for (int i = 0; i < 6; i++) cf[i] = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 6, .pColorAttachmentFormats = cf};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
        .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cbs,
        .pDynamicState = &dy, .layout = playout};
    VkPipeline p = VK_NULL_HANDLE; vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &p); return p;
}

static uint16_t half_of(float f) {   /* exact for the few values used here */
    if (f == 0) return 0;
    uint16_t s = f < 0 ? 0x8000 : 0; f = fabsf(f); int e; float m = frexpf(f, &e);   /* f = m 2^e, m in [0.5, 1) */
    return (uint16_t)(s | (uint16_t)((e + 14) << 10) | (uint16_t)((m * 2 - 1) * 1024));
}
/* the vertex buffer: triangles of attribute xy (z = 0, w = 1 halves), at stride 16; indices 0 1 2 / 3 4 5 / ... */
enum { TRI_FULL, TRI_FULL_CW, TRI_HALF, TRIS };
static const float tri_attr[TRIS][3][2] = {
    {{-0.5f, -0.5f}, {1.5f, -0.5f}, {-0.5f, 1.5f}},   /* the full-screen triangle (clip (-1,-1), (3,-1), (-1,3)) */
    {{-0.5f, -0.5f}, {-0.5f, 1.5f}, {1.5f, -0.5f}},   /* the same, other winding */
    {{-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}}};  /* half of the viewport */
static hbuf vbuf, ibuf;
static int mk_geometry(void) {
    if (!mk_buf(&vbuf, TRIS * 3 * 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) || !mk_buf(&ibuf, TRIS * 3 * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) return 0;
    for (int t = 0; t < TRIS; t++) for (int k = 0; k < 3; k++) {
        uint16_t h[8] = {half_of(tri_attr[t][k][0]), half_of(tri_attr[t][k][1]), 0, half_of(1.0f)};
        memcpy(vbuf.p + (t * 3 + k) * 16, h, 16);
        uint16_t ix = (uint16_t)(t * 3 + k); memcpy(ibuf.p + (t * 3 + k) * 2, &ix, 2);
    }
    for (int t = 0; t < TRIS; t++) for (int k = 0; k < 3; k++) {   /* the halves decode back (vk_pa_half) to the attribute */
        uint16_t h[2]; memcpy(h, vbuf.p + (t * 3 + k) * 16, 4);
        if (vk_pa_half(h[0]) != tri_attr[t][k][0] || vk_pa_half(h[1]) != tri_attr[t][k][1]) return 0;
    }
    return 1;
}
typedef struct { float lod, rough; } push;
static void draw_one(VkCommandBuffer c, VkPipeline p, int tri, push pc, int32_t x, int32_t y, uint32_t w, uint32_t h, VkCullModeFlags cull, VkFrontFace front) {
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, playout, 0, 1, &dset, 0, NULL);
    vkCmdPushConstants(c, playout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    VkDeviceSize zero = 0; vkCmdBindVertexBuffers(c, 0, 1, &vbuf.b, &zero); vkCmdBindIndexBuffer(c, ibuf.b, 0, VK_INDEX_TYPE_UINT16);
    VkViewport v = {(float)x, (float)y + (float)h, (float)w, -(float)h, 0, 1};   /* vk_draw.c dynamic_state: D.vp = {vx, vy + vh, vw, -vh}, moved by pa_offset */
    VkRect2D sc = {{x, y}, {w, h}};
    vkCmdSetViewport(c, 0, 1, &v); vkCmdSetScissor(c, 0, 1, &sc); vkCmdSetCullMode(c, cull); vkCmdSetFrontFace(c, front);
    vkCmdDrawIndexed(c, 3, 1, (uint32_t)tri * 3, 0, 0);
}
static void begin_pass(VkCommandBuffer c, const VkImageView v[6], VkAttachmentLoadOp load, uint32_t w, uint32_t h) {
    VkRenderingAttachmentInfo a[6];
    for (int i = 0; i < 6; i++) a[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v[i], .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = load, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = 6, .pColorAttachments = a};
    vkCmdBeginRendering(c, &ri);
}

/* ---------- the chain: three chains of levels 1..6, as today and as the atlas ---------- */
typedef struct { img *dst; uint32_t base; } chain;
static img g_src, g_a[2], g_b[2], g_scratch;   /* [0] today's, [1] the atlas's */
static const VkClearColorValue g_clear = {.float32 = {0.25f, 0.5f, 0.75f, 1.0f}};
static void reset_targets(VkCommandBuffer c) {
    img *t[4] = {&g_a[0], &g_a[1], &g_b[0], &g_b[1]};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    for (int k = 0; k < 4; k++) vkCmdClearColorImage(c, t[k]->i, VK_IMAGE_LAYOUT_GENERAL, &g_clear, 1, &all);
    barrier_all(c);
}
static push level_push(int ch, uint32_t L) { return (push){(float)(L - 1) + 0.5f * (float)ch, 0.15f * (float)L}; }
static VkImageView g_views[64]; static int g_nviews;
static VkImageView keep(VkImageView v) { if (g_nviews < 64) g_views[g_nviews++] = v; return v; }
static void today(VkCommandBuffer c, VkPipeline p, const chain *ch, int tri, VkCullModeFlags cull, VkFrontFace front) {
    for (int k = 0; k < 3; k++) for (uint32_t L = 1; L <= 6; L++) {
        uint32_t w = 64u >> L; VkImageView v[6];
        for (int i = 0; i < 6; i++) v[i] = keep(view_of(ch[k].dst->i, VK_IMAGE_VIEW_TYPE_2D, L, 1, ch[k].base + (uint32_t)i, 1));
        begin_pass(c, v, VK_ATTACHMENT_LOAD_OP_LOAD, w, w);
        draw_one(c, p, tri, level_push(k, L), 0, 0, w, w, cull, front);
        vkCmdEndRendering(c);
        barrier_all(c);   /* each pass's end barrier (full here) */
    }
}
/* shift: N1 (the copies one texel off the cells) */
static void atlas(VkCommandBuffer c, VkPipeline p, const chain *ch, int tri, VkCullModeFlags cull, VkFrontFace front, int shift) {
    VkImageView v[6]; for (int i = 0; i < 6; i++) v[i] = keep(view_of(g_scratch.i, VK_IMAGE_VIEW_TYPE_2D, 0, 1, (uint32_t)i, 1));
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,   /* pa_attach's */
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = g_scratch.i, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_PA_LAYERS}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(c, &di);
    begin_pass(c, v, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_PA_W, VK_PA_H);
    static uint64_t rimg[VK_PA_CELLS * 6]; static VkImageCopy reg[VK_PA_CELLS * 6], run[VK_PA_CELLS * 6]; unsigned n = 0, cell = 0;
    for (int k = 0; k < 3; k++) for (uint32_t L = 1; L <= 6; L++, cell++) {
        uint32_t w = 64u >> L; int32_t cx, cy; vk_pa_cell_origin(cell, &cx, &cy);
        draw_one(c, p, tri, level_push(k, L), cx, cy, w, w, cull, front);
        vk_pa_sub sub[6]; for (int i = 0; i < 6; i++) sub[i] = (vk_pa_sub){(uint64_t)(uintptr_t)ch[k].dst->i, L, ch[k].base + (uint32_t)i};
        n += vk_pa_cell_regions(sub, 6, cx + (shift && w > 1 ? 1 : 0), cy, w, w, rimg + n, reg + n);
    }
    vkCmdEndRendering(c);
    barrier_all(c);   /* g_pass_force_full's end barrier */
    unsigned ord[VK_PA_CELLS * 6], first[VK_PA_CELLS * 6], count[VK_PA_CELLS * 6], ng = vk_pa_group(rimg, n, ord, first, count);
    for (unsigned g = 0; g < ng; g++) {
        for (unsigned j = 0; j < count[g]; j++) run[j] = reg[ord[first[g] + j]];
        vkCmdCopyImage(c, g_scratch.i, VK_IMAGE_LAYOUT_GENERAL, (VkImage)(uintptr_t)rimg[ord[first[g]]], VK_IMAGE_LAYOUT_GENERAL, count[g], run);
    }
    barrier_all(c);   /* pa_finish's transfer -> all */
}
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
static size_t level_bytes(const img *t, uint32_t L) { uint32_t w = MAX(t->w >> L, 1u), h = MAX(t->h >> L, 1u); return (size_t)w * h * 4 * t->layers; }
static void read_back(const img *t, hbuf *out) {
    VkCommandBuffer c = cb_begin(); VkDeviceSize off = 0;
    for (uint32_t L = 0; L < t->levels; L++) {
        uint32_t w = MAX(t->w >> L, 1u), h = MAX(t->h >> L, 1u);
        VkBufferImageCopy r = {off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, L, 0, t->layers}, {0, 0, 0}, {w, h, 1}};
        vkCmdCopyImageToBuffer(c, t->i, VK_IMAGE_LAYOUT_GENERAL, out->b, 1, &r); off += level_bytes(t, L);
    }
    cb_run(c);
}
/* bytes that differ between today's and the atlas's images of one kind, all levels and layers; per level in diff[] */
static size_t compare(const img *x, const img *y, hbuf *bx, hbuf *by, size_t diff[7]) {
    read_back(x, bx); read_back(y, by); size_t off = 0, total = 0;
    for (uint32_t L = 0; L < x->levels; L++) {
        size_t n = level_bytes(x, L), d = 0;
        for (size_t i = 0; i < n; i++) d += bx->p[off + i] != by->p[off + i];
        if (diff) diff[L] = d;
        total += d; off += n;
    }
    return total;
}
/* one run: today's into [0], the atlas into [1]; the differing bytes (both images) */
static size_t run_both(VkPipeline p, int tri, VkCullModeFlags cull, VkFrontFace front, int shift, size_t diffa[7], size_t diffb[7], hbuf *bx, hbuf *by) {
    chain c0[3] = {{&g_a[0], 0}, {&g_b[0], 0}, {&g_b[0], 6}}, c1[3] = {{&g_a[1], 0}, {&g_b[1], 0}, {&g_b[1], 6}};
    VkCommandBuffer c = cb_begin();
    reset_targets(c);
    today(c, p, c0, tri, cull, front);
    atlas(c, p, c1, tri, cull, front, shift);
    cb_run(c);
    for (int i = 0; i < g_nviews; i++) vkDestroyImageView(dev, g_views[i], NULL);
    g_nviews = 0;
    return compare(&g_a[0], &g_a[1], bx, by, diffa) + compare(&g_b[0], &g_b[1], bx, by, diffb);
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: t_probe_atlas_gpu <vert.spv> <frag.spv> <XY frag.spv>\n"); return 2; }
    const char *why = setup();
    if (why) { item_skip("T22.g", "the atlas on lavapipe", why); return 0; }
    VkShaderModule vs = module_of(argv[1]), fs = module_of(argv[2]), fxy = module_of(argv[3]);
    VkDescriptorSetLayoutBinding lb = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &lb};
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push)};
    int ok = vs && fs && fxy && !vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl);
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    ok = ok && !vkCreatePipelineLayout(dev, &pli, NULL, &playout);
    VkPipeline pipe = ok ? mk_pipeline(vs, fs) : VK_NULL_HANDLE, pipe_xy = ok ? mk_pipeline(vs, fxy) : VK_NULL_HANDLE;
    const VkImageUsageFlags tuse = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ok = ok && pipe && pipe_xy && mk_geometry() &&
         mk_image(&g_src, 64, 64, 7, 6, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1) &&
         mk_image(&g_a[0], 64, 64, 7, 6, tuse, 1) && mk_image(&g_a[1], 64, 64, 7, 6, tuse, 1) &&
         mk_image(&g_b[0], 64, 64, 7, 12, tuse, 1) && mk_image(&g_b[1], 64, 64, 7, 12, tuse, 1) &&
         mk_image(&g_scratch, VK_PA_W, VK_PA_H, 1, VK_PA_LAYERS, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0);   /* pa_scratch's */
    if (!ok) { item_begin(); CHECK(0, "setup of the shaders, pipelines, geometry or images failed"); item_end("T22.g1", "setup"); return finish(); }
    /* the source cube: random finite B10G11R11 texels (exponents 10..17 of 31: about 0.03 .. 4) */
    hbuf up; size_t src_bytes = 0; for (uint32_t L = 0; L < 7; L++) src_bytes += level_bytes(&g_src, L);
    mk_buf(&up, src_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    for (size_t i = 0; i < src_bytes / 4; i++) {
        uint32_t r = (uint32_t)rnd(), er = 10 + rnd_below(8), eg = 10 + rnd_below(8), eb = 10 + rnd_below(8);
        uint32_t t = (r & 0x3f) | er << 6 | ((r >> 6) & 0x3f) << 11 | eg << 17 | ((r >> 12) & 0x1f) << 22 | eb << 27;
        memcpy(up.p + i * 4, &t, 4);
    }
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 16};
    vkCreateSampler(dev, &si, NULL, &samp);
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    vkCreateDescriptorPool(dev, &dpi, NULL, &dpool);
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &dsl};
    vkAllocateDescriptorSets(dev, &dai, &dset);
    VkImageView cube = view_of(g_src.i, VK_IMAGE_VIEW_TYPE_CUBE, 0, 7, 0, 6);
    VkDescriptorImageInfo dii = {samp, cube, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wds = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dset, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dii};
    vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);
    {
        VkCommandBuffer c = cb_begin();
        img *all[6] = {&g_src, &g_a[0], &g_a[1], &g_b[0], &g_b[1], &g_scratch};
        for (int k = 0; k < 6; k++) to_general(c, all[k]->i, 1);
        VkDeviceSize off = 0;
        for (uint32_t L = 0; L < 7; L++) {
            uint32_t w = 64u >> L;
            VkBufferImageCopy r = {off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, L, 0, 6}, {0, 0, 0}, {w, w, 1}};
            vkCmdCopyBufferToImage(c, up.b, g_src.i, VK_IMAGE_LAYOUT_GENERAL, 1, &r); off += level_bytes(&g_src, L);
        }
        barrier_all(c);
        cb_run(c);
    }
    hbuf bx, by; mk_buf(&bx, level_bytes(&g_b[0], 0) * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT); mk_buf(&by, bx.n, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    /* T22.g1 */
    item_begin();
    unsigned errors0 = g_vk_errors; size_t da[7], db[7];
    size_t d = run_both(pipe, TRI_FULL, VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, da, db, &bx, &by);
    CHECK(d == 0, "%zu bytes differ (cube image by level: %zu %zu %zu %zu %zu %zu %zu; array image: %zu %zu %zu %zu %zu %zu %zu)", d,
          da[0], da[1], da[2], da[3], da[4], da[5], da[6], db[0], db[1], db[2], db[3], db[4], db[5], db[6]);
    {   /* and the levels were drawn at all: not the clear colour any more (the clear colour's word at a level's first texel) */
        read_back(&g_a[1], &bx); uint32_t first; memcpy(&first, bx.p + level_bytes(&g_a[1], 0), 4);
        hbuf cc; mk_buf(&cc, 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VkCommandBuffer c = cb_begin(); VkBufferImageCopy r = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {1, 1, 1}};
        vkCmdCopyImageToBuffer(c, g_a[1].i, VK_IMAGE_LAYOUT_GENERAL, cc.b, 1, &r); cb_run(c);
        uint32_t clear; memcpy(&clear, cc.p, 4); free_buf(&cc);
        CHECK(first != clear, "level 1 still holds the clear colour %#x: nothing was drawn", clear);
    }
    CHECK(g_vk_errors == errors0, "%u validation errors", g_vk_errors - errors0);
    item_end("T22.g1", "three chains x six levels (32x32 .. 1x1) through the atlas equal today's passes byte for byte (cube 64x64x6, array 64x64x12 at layer bases 0 and 6), level 0 untouched");

    /* T22.g2 negative controls */
    item_begin();
    size_t n1 = run_both(pipe, TRI_FULL, VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE, 1, NULL, NULL, &bx, &by);
    size_t n2 = run_both(pipe_xy, TRI_FULL, VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, NULL, NULL, &bx, &by);
    /* N3 / N4: the scratch holds the last atlas's levels, never the clear colour, where today's keeps it */
    size_t n3 = run_both(pipe, TRI_HALF, VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, NULL, NULL, &bx, &by);
    size_t n4 = run_both(pipe, TRI_FULL, VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_CLOCKWISE, 0, NULL, NULL, &bx, &by);
    float half[3][2], full_[3][2];
    for (int k = 0; k < 3; k++) { vk_pa_clip(tri_attr[TRI_HALF][k], half[k]); vk_pa_clip(tri_attr[TRI_FULL][k], full_[k]); }
    printf("  negative controls, bytes differing: N1 copies one texel off %zu, N2 FragCoord.xy read %zu, N3 half triangle %zu, N4 culled %zu\n", n1, n2, n3, n4);
    CHECK(n1 && n2 && n3 && n4, "a negative control did not differ");
    CHECK(!vk_pa_covers(half, 2, 1) && !vk_pa_covers(full_, 2, 0) && vk_pa_covers(full_, 2, 1), "vk_pa_covers on N3 / N4 / the real one");
    item_end("T22.g2", "negative controls differ: copies off the cells, FragCoord.xy read, half coverage, culled (vk_pa_covers refuses the last two)");

    /* T22.g3: the facing through the y-flipped viewport */
    item_begin();
    {
        VkImageView v[6]; for (int i = 0; i < 6; i++) v[i] = view_of(g_scratch.i, VK_IMAGE_VIEW_TYPE_2D, 0, 1, (uint32_t)i, 1);
        static const VkCullModeFlags culls[4] = {VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_FRONT_AND_BACK};
        hbuf px; mk_buf(&px, 4 * 4 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        for (int tri = TRI_FULL; tri <= TRI_FULL_CW; tri++) for (int cu = 0; cu < 4; cu++) for (int ccw = 0; ccw < 2; ccw++) {
            VkCommandBuffer c = cb_begin();
            VkImageSubresourceRange r0 = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(c, g_scratch.i, VK_IMAGE_LAYOUT_GENERAL, &g_clear, 1, &r0); barrier_all(c);
            begin_pass(c, v, VK_ATTACHMENT_LOAD_OP_LOAD, 4, 4);
            draw_one(c, pipe, tri, (push){0, 0}, 0, 0, 4, 4, culls[cu], ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
            vkCmdEndRendering(c); barrier_all(c);
            VkBufferImageCopy r = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {4, 4, 1}};
            vkCmdCopyImageToBuffer(c, g_scratch.i, VK_IMAGE_LAYOUT_GENERAL, px.b, 1, &r);
            vkCmdClearColorImage(c, g_scratch.i, VK_IMAGE_LAYOUT_GENERAL, &g_clear, 1, &r0); barrier_all(c);
            hbuf cc; mk_buf(&cc, 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            VkBufferImageCopy r1 = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {1, 1, 1}};
            vkCmdCopyImageToBuffer(c, g_scratch.i, VK_IMAGE_LAYOUT_GENERAL, cc.b, 1, &r1);
            cb_run(c);
            uint32_t clear; memcpy(&clear, cc.p, 4); free_buf(&cc);
            unsigned drawn = 0; for (int i = 0; i < 16; i++) { uint32_t t; memcpy(&t, px.p + i * 4, 4); drawn += t != clear; }
            float xy[3][2]; for (int k = 0; k < 3; k++) vk_pa_clip(tri_attr[tri][k], xy[k]);
            int says = vk_pa_covers(xy, cu, ccw);
            CHECK(says ? drawn == 16 : drawn == 0, "winding %d cull %d front %s: vk_pa_covers %d, %u of 16 pixels drawn", tri, cu, ccw ? "ccw" : "cw", says, drawn);
        }
        free_buf(&px);
        for (int i = 0; i < 6; i++) vkDestroyImageView(dev, v[i], NULL);
    }
    item_end("T22.g3", "vk_pa_covers's facing: drawn exactly when it says so (two windings x four cull modes x two front faces, y-flipped viewport)");

    free_buf(&bx); free_buf(&by); free_buf(&up); free_buf(&vbuf); free_buf(&ibuf);
    vkDestroyImageView(dev, cube, NULL);
    img *all[6] = {&g_src, &g_a[0], &g_a[1], &g_b[0], &g_b[1], &g_scratch};
    for (int k = 0; k < 6; k++) free_image(all[k]);
    vkDestroyPipeline(dev, pipe, NULL); vkDestroyPipeline(dev, pipe_xy, NULL);
    vkDestroyShaderModule(dev, vs, NULL); vkDestroyShaderModule(dev, fs, NULL); vkDestroyShaderModule(dev, fxy, NULL);
    vkDestroySampler(dev, samp, NULL); vkDestroyDescriptorPool(dev, dpool, NULL); vkDestroyPipelineLayout(dev, playout, NULL); vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    vkDestroyCommandPool(dev, cpool, NULL); vkDestroyDevice(dev, NULL);
    return finish();
}
