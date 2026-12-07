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
   argv: vert.spv frag.spv int-frag.spv small-frag.spv [mkw-frag.spv] out-dir */
#include <vulkan/vulkan.h>
#include "vk_snorm_out.h"
#include "selftest.h"
#include <math.h>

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
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no graphics queue";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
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

int main(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "usage: t_snorm vert.spv frag.spv int-frag.spv small-frag.spv [mkw-frag.spv] out-dir\n"); return 2; }
    const char *outdir = argv[argc - 1];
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
    if (argc >= 7) {   /* the Mario Kart World module of the SNORM passes (p0007-p0010), from the seed */
        size_t nm; uint32_t *mw = load(argv[5], &nm), dm; size_t npm = 0;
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
    const char *why = setup();
    if (why) { item_skip("T10.2", "lavapipe: snorm8 epilogue", why); item_skip("T10.5", "lavapipe: snorm8 epilogue, R8 / RG8", why); return finish(); }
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
    free(smw); free(ps); free(ps1);
    return finish();
}
