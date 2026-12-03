/* T13.g: P10 2.4 TOTK_OHOS_PRESENT=direct on lavapipe (the GPU track's prototype G4, t_gpu2.c, made a suite test). It
   records, with the Vulkan calls vk_draw.c's present_window and vk_post.c make, today's present-copy and the direct copy
   of overlay android/gfx/vk_present_direct.h, and compares the presenter buffers byte for byte.
     SGSR1's output: a slot image made as post_image_make makes the POST_SGSR one with the switch on (RGBA8 UNORM, or SRGB
       with MUTABLE_FORMAT and a UNORM/SRGB list; SAMPLED | TRANSFER_SRC | COLOR_ATTACHMENT | TRANSFER_DST), drawn through
       its UNORM view with dynamic rendering (a hash of position and frame, t_present_direct.frag), then GENERAL as
       post_draw_pipeline leaves it.
     Today (switch off): the window image (pres_image's g_pimg) cleared black when there are borders, a 1:1 LINEAR blit
       into the fitted rectangle, the overlay panel copied in at the window's top-right corner (vk_overlay_record's
       barriers, vk_overlay_configure's placement for TOTK_OVERLAY=full), the whole window copied into the buffer.
     Direct: the buffer filled 0xFF000000 when vk_present_direct_need_fill says so (key per buffer), the panel copied into
       the SGSR1 image (the picture's corner), the image copied with vk_present_direct_copy's region.
   19 frames over 3 presenter buffers and 5 geometries (the race's 2848x1320 with 2347x1320 at 250,0; 2400x1080 at 240,0;
   2000x1320 with 2000x1125 at 0,97; 1280x720 without borders; 1601x901 with 1599x899 at 1,1), the overlay on and off,
   a copy-path frame, a generated frame (another picture through today's path), a new buffer (garbage contents).
   Items:
     T13.g1 UNORM, T13.g2 SRGB: every direct frame equals today's path with the panel drawn in the picture, byte for byte;
            with the overlay off it equals today's path exactly; no validation error (when the layer is there).
     T13.g3 negative controls (both formats), each must differ at least once: N1 no key (borders filled at a buffer's first
            direct frame only), N2 a copy-path frame keeps the key (its window-corner panel stays in the border), N3 a
            generated frame keeps it. Also printed: how many bytes the panel's move changes against today in the race.
     T13.g4 the panel copied into an SGSR1 image made without TRANSFER_DST (vk_post.c's usage before this change) is a
            validation error: why post_image_make adds it with the switch on. SKIP without the validation layer.
   Usage: t_present_direct_gpu <t_present_direct.vert.spv> <t_present_direct.frag.spv> */
#include <vulkan/vulkan.h>
#include "vk_present_direct.h"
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
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .synchronization2 = 1, .dynamicRendering = 1};
    VkPhysicalDeviceFeatures2 e2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &e13};
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no graphics queue";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue); vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    if (vkCreateCommandPool(dev, &cpi, NULL, &cpool)) return "no command pool";
    return NULL;
}

typedef struct { VkImage i; VkDeviceMemory m; VkImageView raw; uint32_t w, h; VkFormat f; } img;
static void free_img(img *im) {
    if (im->raw) vkDestroyImageView(dev, im->raw, NULL);
    if (im->i) vkDestroyImage(dev, im->i, NULL);
    if (im->m) vkFreeMemory(dev, im->m, NULL);
    memset(im, 0, sizeof *im);
}
static int bind_image(img *im) {
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, im->i, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, 0)};
    return !vkAllocateMemory(dev, &ai, NULL, &im->m) && !vkBindImageMemory(dev, im->i, im->m, 0);
}
/* vk_post.c post_image_make for the POST_SGSR stage (lookup 0); dst: TOTK_OHOS_PRESENT=direct's TRANSFER_DST */
static int mk_post_image(img *im, VkFormat f, uint32_t w, uint32_t h, int dst) {
    memset(im, 0, sizeof *im);
    VkFormat raw = f == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : f, formats[2] = {raw, f};
    VkImageFormatListCreateInfo list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = 2, .pViewFormats = formats};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, raw != f ? &list : NULL, .flags = raw != f ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
        .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (dst ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0)};
    if (vkCreateImage(dev, &ci, NULL, &im->i) || !bind_image(im)) return 0;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->i, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = raw,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(dev, &vi, NULL, &im->raw)) return 0;
    im->w = w; im->h = h; im->f = f;
    return 1;
}
/* vk_draw.c pres_image: the window-sized image (TRANSFER_SRC | TRANSFER_DST), GENERAL from its first use */
static int mk_win_image(img *im, VkFormat f, uint32_t w, uint32_t h) {
    memset(im, 0, sizeof *im);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    if (vkCreateImage(dev, &ci, NULL, &im->i) || !bind_image(im)) return 0;
    im->w = w; im->h = h; im->f = f;
    return 1;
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
static void free_buf(hbuf *h) {
    if (h->m) { vkUnmapMemory(dev, h->m); vkFreeMemory(dev, h->m, NULL); }
    if (h->b) vkDestroyBuffer(dev, h->b, NULL);
    memset(h, 0, sizeof *h);
}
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
static void transition(VkCommandBuffer c, VkImage image, VkImageLayout old, VkImageLayout next, VkPipelineStageFlags2 src, VkAccessFlags2 sa,
                       VkPipelineStageFlags2 dst, VkAccessFlags2 da) {   /* vk_post.c post_transition */
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = src, .srcAccessMask = sa, .dstStageMask = dst, .dstAccessMask = da,
        .oldLayout = old, .newLayout = next, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b}; vkCmdPipelineBarrier2(c, &d);
}

static VkPipelineLayout layout; static VkPipeline pipe;
static int mk_pipeline(const char *vs_path, const char *fs_path) {
    VkShaderModule mod[2]; const char *path[2] = {vs_path, fs_path};
    for (int k = 0; k < 2; k++) {
        FILE *f = fopen(path[k], "rb"); if (!f) return 0;
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        uint32_t *code = malloc((size_t)n); size_t got = fread(code, 1, (size_t)n, f); fclose(f);
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n, .pCode = code};
        VkResult r = got == (size_t)n ? vkCreateShaderModule(dev, &mi, NULL, &mod[k]) : VK_ERROR_UNKNOWN; free(code);
        if (r) return 0;
    }
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(dev, &pli, NULL, &layout)) return 0;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = mod[0], .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = mod[1], .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState att = {.colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;   /* the raw view vk_post.c renders through, for UNORM and SRGB images alike */
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
        .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cbs,
        .pDynamicState = &dy, .layout = layout};
    VkResult r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &pipe);
    vkDestroyShaderModule(dev, mod[0], NULL); vkDestroyShaderModule(dev, mod[1], NULL);
    return !r;
}
/* SGSR1's pass as post_draw_pipeline records it: UNDEFINED -> attachment, one full-screen draw (DONT_CARE load), -> GENERAL */
static void draw_sgsr(VkCommandBuffer c, const img *im, uint32_t seed) {
    transition(c, im->i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
               VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = im->raw, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                   .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {im->w, im->h}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
    vkCmdBeginRendering(c, &ri);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdPushConstants(c, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &seed);
    VkViewport v = {0, 0, (float)im->w, (float)im->h, 0, 1}; VkRect2D sc = {{0, 0}, {im->w, im->h}};
    vkCmdSetViewport(c, 0, 1, &v); vkCmdSetScissor(c, 0, 1, &sc); vkCmdDraw(c, 3, 1, 0, 0); vkCmdEndRendering(c);
    transition(c, im->i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
}
/* vk_overlay_configure's rectangle for TOTK_OVERLAY=full without frame generation (32 columns of 6, 3 rows of 11 and the
   12-row graph, padding 2: 196 x 49 units), TOTK_OVERLAY_POS=tr, in a w x h target */
typedef struct { uint32_t x, y, w, h; } rect;
static rect panel_rect(uint32_t w, uint32_t h) {
    const uint32_t W = 32 * 6 + 2 * 2, H = 2 + 3 * 11 + 12 + 2;
    uint32_t s = (uint32_t)(((uint64_t)h * 3 + 550) / 1100);
    s = s < 1 ? 1 : s > 6 ? 6 : s;
    while (s > 1 && ((uint64_t)W * s > w || (uint64_t)H * s > h)) s--;
    uint32_t rw = W * s < w ? W * s : w, rh = H * s < h ? H * s : h;
    uint32_t mx = 2 * s < (w - rw) / 2 ? 2 * s : (w - rw) / 2, my = 2 * s < (h - rh) / 2 ? 2 * s : (h - rh) / 2;
    return (rect){w - rw - mx, my, rw, rh};
}
/* vk_overlay_record's copy: GENERAL -> TRANSFER_DST, the opaque panel from its staging buffer, -> GENERAL */
static void overlay_record(VkCommandBuffer c, VkImage image, uint32_t w, uint32_t h, const hbuf *panel) {
    rect r = panel_rect(w, h);
    transition(c, image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy bc = {.bufferRowLength = r.w, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageOffset = {(int32_t)r.x, (int32_t)r.y, 0},
                            .imageExtent = {r.w, r.h, 1}};
    vkCmdCopyBufferToImage(c, panel->b, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bc);
    transition(c, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}

typedef struct { uint32_t ow, oh; int32_t dx, dy; uint32_t dw, dh; } geom;
/* Today's present-copy (vk_draw.c present_window, switch off): clear when there are borders, blit 1:1, the panel at the
   window corner when overlay, the whole window into the buffer */
static void copy_path(VkCommandBuffer c, const img *post, const img *win, VkBuffer out, const geom *g, int overlay, const hbuf *panel) {
    barrier_all(c);
    if (vk_present_direct_border(g->dw, g->dh, g->ow, g->oh)) {
        VkClearColorValue black = {{0, 0, 0, 1}}; VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(c, win->i, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &rr); barrier_all(c);
    }
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)g->dw, (int32_t)g->dh, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{g->dx, g->dy, 0}, {g->dx + (int32_t)g->dw, g->dy + (int32_t)g->dh, 1}}};
    vkCmdBlitImage(c, post->i, VK_IMAGE_LAYOUT_GENERAL, win->i, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
    barrier_all(c);
    if (overlay) overlay_record(c, win->i, g->ow, g->oh, panel);
    VkBufferImageCopy r = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {g->ow, g->oh, 1}};
    vkCmdCopyImageToBuffer(c, win->i, VK_IMAGE_LAYOUT_GENERAL, out, 1, &r);
    barrier_all(c);
}
/* The direct copy (switch on), the panel already in the picture. n1: the negative control without a key (filled only
   at the buffer's first direct frame). Returns 1 when it filled. */
static int direct_path(VkCommandBuffer c, const img *post, const hbuf *out, vk_present_direct_key *key, int *used, const geom *g, int n1) {
    barrier_all(c);
    vk_present_direct_key now = vk_present_direct_key_make(g->ow, g->oh, g->dx, g->dy, g->dw, g->dh, (uint64_t)(uintptr_t)out->b);
    int fill = n1 ? !*used : vk_present_direct_need_fill(key, &now);
    if (fill) { vkCmdFillBuffer(c, out->b, 0, (VkDeviceSize)g->ow * g->oh * 4, 0xFF000000u); barrier_all(c); }
    *key = now; *used = 1;
    vk_present_direct_region rg = vk_present_direct_copy(g->dx, g->dy, g->dw, g->dh, g->ow, g->oh);
    CHECK(vk_present_direct_end(&rg) <= out->n, "region past the buffer");
    VkBufferImageCopy r = {.bufferOffset = rg.offset, .bufferRowLength = rg.row_length, .bufferImageHeight = rg.image_height,
                           .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {rg.w, rg.h, 1}};
    vkCmdCopyImageToBuffer(c, post->i, VK_IMAGE_LAYOUT_GENERAL, out->b, 1, &r);
    barrier_all(c);
    return fill;
}
static size_t diff(const uint8_t *a, const uint8_t *b, size_t n) { size_t d = 0; for (size_t i = 0; i < n; i++) d += a[i] != b[i]; return d; }

enum { NB = 3 };                     /* presenter buffers */
enum { MB, MN1, MN2, MN3, NM };      /* the direct path and its three negative controls */
static const geom GEO[] = {
    {2848, 1320, 250, 0, 2347, 1320},   /* the race (mkw-la-k2a: TOTK_APP_WIDTH=2848, SGSR1 into the 16:9 fit) */
    {2400, 1080, 240, 0, 1920, 1080},
    {2000, 1320, 0, 97, 2000, 1125},
    {1280, 720, 0, 0, 1280, 720},       /* no border */
    {1601, 901, 1, 1, 1599, 899},       /* odd offsets: rows start 4 B into the window row */
};
typedef struct { int g; char kind; int overlay; int realloc; } frame;   /* kind: 'D' direct, 'C' copy path, 'G' generated */
static const frame FR[] = {
    {0, 'D', 1, 0}, {0, 'D', 1, 0}, {0, 'D', 1, 0}, {0, 'D', 1, 0},   /* frame 3: buffer 0 again, same geometry: no fill */
    {0, 'C', 1, 0},                                                   /* buffer 1 through the copy path: panel in its right border */
    {0, 'D', 1, 0}, {0, 'D', 0, 0},                                   /* frame 6: overlay off, must equal today's exactly */
    {0, 'D', 1, 0},                                                   /* buffer 1 direct again: must fill (N2 differs) */
    {1, 'D', 1, 0}, {1, 'D', 1, 0}, {1, 'D', 1, 0},                   /* a geometry change in every buffer (N1 differs) */
    {1, 'G', 1, 0},                                                   /* frame 11: a generated frame in buffer 2 */
    {1, 'D', 1, 0}, {2, 'D', 1, 0},
    {1, 'D', 1, 0},                                                   /* frame 14: buffer 2 direct again: must fill (N3 differs) */
    {3, 'D', 1, 0},                                                   /* no border: no fill */
    {2, 'D', 1, 1},                                                   /* frame 16: buffer 1 made anew (pres_alloc), same geometry as its last */
    {4, 'D', 1, 0},                                                   /* odd offsets */
    {0, 'D', 1, 0},                                                   /* frame 18: back to the race after no border: fill */
};
enum { NF = sizeof FR / sizeof *FR };

static void run_format(VkFormat f, const char *id, unsigned neg[3], size_t *moved) {
    item_begin();
    unsigned e0 = g_vk_errors;
    const VkDeviceSize cap = (VkDeviceSize)2848 * 1320 * 4;
    hbuf bufs[NM][NB], ref, today, panel;
    vk_present_direct_key key[NM][NB]; int used[NM][NB];
    for (int m = 0; m < NM; m++) for (int s = 0; s < NB; s++) {
        if (!mk_buf(&bufs[m][s], cap, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) { CHECK(0, "buffer"); return; }
        memset(bufs[m][s].p, 0x5c, cap);   /* the buffer before its first frame: garbage */
        vk_present_direct_key_clear(&key[m][s]); used[m][s] = 0;
    }
    if (!mk_buf(&ref, cap, VK_BUFFER_USAGE_TRANSFER_DST_BIT) || !mk_buf(&today, cap, VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        !mk_buf(&panel, (VkDeviceSize)196 * 6 * 49 * 6 * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) { CHECK(0, "buffers"); return; }
    img win = {0};
    unsigned direct = 0, fills = 0, exact_off = 0;
    for (int fr = 0; fr < NF; fr++) {
        const geom *g = &GEO[FR[fr].g]; int s = fr % NB, ov = FR[fr].overlay;
        size_t n = (size_t)g->ow * g->oh * 4;
        if (FR[fr].realloc) for (int m = 0; m < NM; m++) {   /* pres_alloc: a new buffer, garbage contents, its key cleared */
            free_buf(&bufs[m][s]);
            if (!mk_buf(&bufs[m][s], cap, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) { CHECK(0, "buffer"); return; }
            memset(bufs[m][s].p, 0x5c, cap); vk_present_direct_key_clear(&key[m][s]);
        }
        for (size_t k = 0; k < panel.n; k++) panel.p[k] = (uint8_t)(rnd() >> 56);   /* this frame's panel (opaque in the module: any bytes) */
        if (!win.i || win.w != g->ow || win.h != g->oh) {   /* pres_image remakes the window image for a new size */
            free_img(&win);
            if (!mk_win_image(&win, f, g->ow, g->oh)) { CHECK(0, "window image"); return; }
            VkCommandBuffer c = cb_begin();
            transition(c, win.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                       VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
            cb_run(c);
        }
        img post, plain;
        if (!mk_post_image(&post, f, g->dw, g->dh, 1) || !mk_post_image(&plain, f, g->dw, g->dh, 1)) { CHECK(0, "post images"); return; }
        VkCommandBuffer c = cb_begin();
        draw_sgsr(c, &post, 1000u + (unsigned)fr); draw_sgsr(c, &plain, 1000u + (unsigned)fr);
        if (FR[fr].kind != 'D') {
            /* copy path or generated frame: today's commands into every model's buffer; B clears its key, N2 keeps it on a
               copy-path frame, N3 on a generated one; N1 has no key */
            for (int m = 0; m < NM; m++) {
                copy_path(c, &plain, &win, bufs[m][s].b, g, ov, &panel);
                int keep = (m == MN2 && FR[fr].kind == 'C') || (m == MN3 && FR[fr].kind == 'G');
                if (!keep) vk_present_direct_key_clear(&key[m][s]);
            }
            cb_run(c); free_img(&post); free_img(&plain);
            printf("  %s frame %2d buffer %d %ux%u fit %d,%d %ux%u: %s frame through today's path\n", id, fr, s, g->ow, g->oh, g->dx, g->dy, g->dw, g->dh,
                   FR[fr].kind == 'C' ? "copy-path" : "generated");
            continue;
        }
        if (ov) overlay_record(c, post.i, g->dw, g->dh, &panel);   /* the direct path's panel: into the SGSR1 image */
        copy_path(c, &post, &win, ref.b, g, 0, &panel);           /* reference: today's path, the panel in the picture */
        copy_path(c, &plain, &win, today.b, g, ov, &panel);       /* today's path as it is (panel at the window corner) */
        int filled = 0;
        for (int m = 0; m < NM; m++) {
            int fl = direct_path(c, &post, &bufs[m][s], &key[m][s], &used[m][s], g, m == MN1);
            if (m == MB) filled = fl;
        }
        cb_run(c); free_img(&post); free_img(&plain);
        direct++; fills += filled;
        size_t d = diff(bufs[0][s].p, ref.p, n), dt = diff(today.p, ref.p, n), dn[3];
        for (int k = 0; k < 3; k++) { dn[k] = diff(bufs[k + 1][s].p, ref.p, n); neg[k] += dn[k] != 0; }
        CHECK(!d, "%s frame %d: the direct copy differs from today's path with the panel in the picture in %zu bytes", id, fr, d);
        if (!ov) { CHECK(!dt, "%s frame %d (overlay off): today's path and the reference differ in %zu bytes", id, fr, dt); exact_off += !dt; }
        if (fr == 0) *moved = dt;
        printf("  %s frame %2d buffer %d %ux%u fit %d,%d %ux%u overlay %d: %s; direct vs reference %zu bytes differ; N1 %zu, N2 %zu, N3 %zu; vs today's panel placement %zu\n",
               id, fr, s, g->ow, g->oh, g->dx, g->dy, g->dw, g->dh, ov, filled ? "filled" : "no fill", d, dn[0], dn[1], dn[2], dt);
    }
    CHECK(exact_off == 1, "the overlay-off frame was not checked");
    CHECK(fills == 12 && direct == 17, "%u fills in %u direct frames (expected 12 in 17: first use, after the copy-path and generated frames, "
          "geometry changes, the new buffer; none for a repeat or without borders)", fills, direct);
    if (g_validation) CHECK(g_vk_errors == e0, "%u validation errors", g_vk_errors - e0);
    free_img(&win);
    for (int m = 0; m < NM; m++) for (int s = 0; s < NB; s++) free_buf(&bufs[m][s]);
    free_buf(&ref); free_buf(&today); free_buf(&panel);
    char what[300];
    snprintf(what, sizeof what, "%s: %u direct frames over 5 geometries and 3 buffers (%u fills, a copy-path, a generated frame, a new buffer) equal today's path with the "
             "panel in the picture; overlay off equal to today's exactly; validation errors %u", f == VK_FORMAT_R8G8B8A8_SRGB ? "SRGB" : "UNORM",
             direct, fills, g_validation ? g_vk_errors - e0 : 0);
    item_end(id, what);
}

int main(int argc, char **argv) {
    const char *why = argc < 3 ? "usage: t_present_direct_gpu <vert.spv> <frag.spv>" : setup();
    if (why) { item_skip("T13.g", "TOTK_OHOS_PRESENT=direct on lavapipe", why); return 0; }
    if (!mk_pipeline(argv[1], argv[2])) { item_begin(); CHECK(0, "pipeline from %s, %s", argv[1], argv[2]); item_end("T13.g", "pipeline"); return finish(); }
    unsigned neg[2][3] = {{0}}; size_t moved[2] = {0};
    run_format(VK_FORMAT_R8G8B8A8_UNORM, "T13.g1", neg[0], &moved[0]);
    run_format(VK_FORMAT_R8G8B8A8_SRGB, "T13.g2", neg[1], &moved[1]);
    item_begin();
    for (int k = 0; k < 2; k++) {
        CHECK(neg[k][0], "%s: N1 (no key) never differed", k ? "SRGB" : "UNORM");
        CHECK(neg[k][1], "%s: N2 (a copy-path frame keeps the key) never differed", k ? "SRGB" : "UNORM");
        CHECK(neg[k][2], "%s: N3 (a generated frame keeps the key) never differed", k ? "SRGB" : "UNORM");
    }
    char what[300];
    snprintf(what, sizeof what, "negative controls differ in UNORM %u/%u/%u, SRGB %u/%u/%u frames (N1 no key / N2 copy path keeps key / N3 generated keeps key); "
             "the panel's move changes %zu bytes against today's placement in the race", neg[0][0], neg[0][1], neg[0][2], neg[1][0], neg[1][1], neg[1][2], moved[0]);
    item_end("T13.g3", what);
    /* T13.g4: the panel into an SGSR1 image without TRANSFER_DST (recorded, never submitted) */
    snprintf(what, sizeof what, "the panel into an SGSR1 image without TRANSFER_DST");
    if (!g_validation) item_skip("T13.g4", "the panel into an SGSR1 image without TRANSFER_DST is invalid", "no validation layer");
    else {
        item_begin();
        img old; hbuf panel;
        if (!mk_post_image(&old, VK_FORMAT_R8G8B8A8_UNORM, 2347, 1320, 0) || !mk_buf(&panel, (VkDeviceSize)196 * 6 * 49 * 6 * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) CHECK(0, "image");
        else {
            unsigned e0 = g_vk_errors;
            fprintf(stderr, "    (T13.g4 expects validation errors below: the negative control)\n");
            VkCommandBuffer c = cb_begin();
            draw_sgsr(c, &old, 1);
            overlay_record(c, old.i, 2347, 1320, &panel);
            vkEndCommandBuffer(c); vkFreeCommandBuffers(dev, cpool, 1, &c);
            CHECK(g_vk_errors > e0, "no validation error for a copy into an image without TRANSFER_DST");
            snprintf(what, sizeof what, "the panel copied into an SGSR1 image without TRANSFER_DST: %u validation errors (expected: post_image_make adds it with the switch on)", g_vk_errors - e0);
            g_vk_errors = e0;
            free_img(&old); free_buf(&panel);
        }
        item_end("T13.g4", what);
    }
    return finish();
}
