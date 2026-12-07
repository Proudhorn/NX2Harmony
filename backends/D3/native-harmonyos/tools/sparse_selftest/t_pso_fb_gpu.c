/* T20.g: TOTK_OHOS_PSO_STATS's feedback chain on lavapipe (Samurai Warriors 5's copy of Mario Kart World's
   TOTK_OHOS_MKW_PSO_STATS test, adfb0b0, built with SW5's game flags by run.py T20) (overlay android/gfx/vk_pso_stats.h pso_feedback_chain, as
   vk_draw.c pipe_create_kind uses it; the 2026-12-01 analysis, visual track B2: "a create with and without the feedback
   struct gives identical pipelines, and validation reports 0 errors"). The create info mirrors pipe_create_kind's: dynamic
   rendering (VkPipelineRenderingCreateInfo as the chain's first member), no vertex attributes, its 19 dynamic states, one
   colour attachment; the draw binds a vertex buffer with vkCmdBindVertexBuffers2 as the dynamic stride requires. Run with the Khronos validation layer when the image has it (errors are counted per item).
   Items:
   T20.g1 the same create with and without the struct (pso_feedback_chain in front of the rendering info): both made, the
          same picture byte for byte (a triangle over a cleared 64x64 RGBA8 target), 0 validation errors. Negative
          control: a pipeline whose write mask leaves out A gives another picture (the comparison sees a difference).
   T20.g2 what the driver wrote: the pipeline's feedback VALID (lavapipe implements the extension), its duration, the
          stage feedbacks; pso_outcome's verdict for the build.
   T20.g3 the cache probe pipe_get makes (FAIL_ON_PIPELINE_COMPILE_REQUIRED, pipelineCreationCacheControl), with the
          struct: on the cache the pipeline went into, and on an empty cache. Each answer is SUCCESS with a pipeline that
          draws the same picture, or COMPILE_REQUIRED with no pipeline; pso_outcome files it as a probe hit or a probe
          miss; 0 validation errors. What lavapipe answers and the hit bit are printed.
   T20.g4 negative control for the validation layer: a struct with 3 stage feedbacks for a 2-stage pipeline is reported
          (the layer does check the struct, so g1's 0 errors mean something).
   T20.g5 with VK_KHR_pipeline_executable_properties: the executables of the pipelines made with and without the struct
          have the same names and statistics (skipped where the driver does not offer it).
   Build: gcc t_pso_fb_gpu.c -lvulkan (run.py T20); shaders t_pso_fb.vert / t_pso_fb.frag with glslangValidator. */
#include <vulkan/vulkan.h>
#include <time.h>
#include "selftest.h"
#include "vk_pso_stats.h"

static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam;
static VkPhysicalDeviceMemoryProperties memp; static VkCommandPool cpool;
static unsigned g_err; static int g_val, g_has_fb, g_has_exec, g_cache_control;
static VKAPI_ATTR VkBool32 VKAPI_CALL on_msg(VkDebugUtilsMessageSeverityFlagBitsEXT s, VkDebugUtilsMessageTypeFlagsEXT t,
                                             const VkDebugUtilsMessengerCallbackDataEXT *d, void *u) {
    (void)t; (void)u;
    if (s & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { g_err++; if (g_err <= 8) fprintf(stderr, "    validation: %.400s\n", d->pMessage); }
    return VK_FALSE;
}
static uint32_t mtype(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memp.memoryTypeCount; i++) if ((bits >> i & 1) && (memp.memoryTypes[i].propertyFlags & want) == want) return i;
    return 0;
}
static int has_dev_ext(const char *name) {
    uint32_t n = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
    VkExtensionProperties *e = calloc(n + 1, sizeof *e); vkEnumerateDeviceExtensionProperties(pd, NULL, &n, e);
    int found = 0; for (uint32_t i = 0; i < n; i++) found |= !strcmp(e[i].extensionName, name);
    free(e); return found;
}
static PFN_vkGetPipelineExecutablePropertiesKHR get_exec; static PFN_vkGetPipelineExecutableStatisticsKHR get_stats;
static const char *setup(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    uint32_t nl = 0; vkEnumerateInstanceLayerProperties(&nl, NULL);
    VkLayerProperties *lp = calloc(nl + 1, sizeof *lp); vkEnumerateInstanceLayerProperties(&nl, lp);
    for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) g_val = 1;
    free(lp);
    static const char *layer = "VK_LAYER_KHRONOS_validation", *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, .pfnUserCallback = on_msg};
    if (g_val) { ici.pNext = &mci; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer; ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = &ext; }
    if (vkCreateInstance(&ici, NULL, &inst)) return "no instance";
    if (g_val) {
        PFN_vkCreateDebugUtilsMessengerEXT mk = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
        static VkDebugUtilsMessengerEXT m; if (!mk || mk(inst, &mci, NULL, &m)) g_val = 0;
    }
    printf("  Khronos validation: %s\n", g_val ? "on (errors counted per item)" : "not available");
    uint32_t n = 4; VkPhysicalDevice pds[4]; if (vkEnumeratePhysicalDevices(inst, &n, pds) || !n) return "no device"; pd = pds[0];
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR fexec = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    VkPhysicalDeviceVulkan13Features q13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &fexec};
    VkPhysicalDeviceFeatures2 q2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &q13};
    vkGetPhysicalDeviceFeatures2(pd, &q2);
    g_has_fb = has_dev_ext(VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME);
    g_has_exec = has_dev_ext(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) && fexec.pipelineExecutableInfo;
    g_cache_control = q13.pipelineCreationCacheControl;
    printf("  device %s, API %u.%u; VK_EXT_pipeline_creation_feedback %d, pipelineCreationCacheControl %d, executable properties %d\n",
           props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion), g_has_fb, g_cache_control, g_has_exec);
    if (!q13.dynamicRendering) return "no dynamicRendering";
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR f_exec = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR,
        .pipelineExecutableInfo = (VkBool32)g_has_exec};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, g_has_exec ? &f_exec : NULL,
        .synchronization2 = 1, .dynamicRendering = 1, .pipelineCreationCacheControl = (VkBool32)g_cache_control};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no graphics queue";
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    const char *dext[2]; uint32_t ne = 0;   /* what nvn_vk.c adds under TOTK_OHOS_PSO_STATS=1 */
    if (g_has_fb) dext[ne++] = VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME;
    if (g_has_exec) dext[ne++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = ne, .ppEnabledExtensionNames = dext};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue); vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    if (g_has_exec) {
        get_exec = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutablePropertiesKHR");
        get_stats = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR");
        if (!get_exec || !get_stats) g_has_exec = 0;
    }
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    return vkCreateCommandPool(dev, &cpi, NULL, &cpool) ? "no command pool" : NULL;
}
static VkShaderModule load_spv(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "no %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *code = malloc((size_t)n); if (fread(code, 1, (size_t)n, f) != (size_t)n) exit(2); fclose(f);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n, .pCode = code};
    VkShaderModule m = VK_NULL_HANDLE; vkCreateShaderModule(dev, &mi, NULL, &m); free(code); return m;
}

enum { W = 64, H = 64 };
static VkShaderModule g_vs, g_fs; static VkPipelineLayout g_layout;
static const VkFormat CFMT = VK_FORMAT_R8G8B8A8_UNORM;
/* vk_draw.c pipe_create_kind's dynamic states, in its order */
static const VkDynamicState DYN[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
    VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE, VK_DYNAMIC_STATE_LINE_WIDTH};

typedef struct {
    int feedback;                 /* chain the struct with pso_feedback_chain */
    uint32_t stage_count_override;   /* T20.g4: a wrong pipelineStageCreationFeedbackCount (0: pso_feedback_chain's) */
    VkColorComponentFlags mask;
    VkPipelineCreateFlags flags;
    VkPipelineCache cache;
} mk_args;
typedef struct { VkResult r; VkPipeline p; VkPipelineCreationFeedback pipe, stages[3]; uint64_t ns; } mk_out;
static mk_out mk_pipe(const mk_args *a) {
    mk_out o; memset(&o, 0, sizeof o);
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_vs, .pName = "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = g_fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = a->mask};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = sizeof DYN / sizeof *DYN, .pDynamicStates = DYN};
    VkPipelineRenderingCreateInfo pr = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &CFMT};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr, .flags = a->flags, .stageCount = 2, .pStages = st,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms,
        .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = g_layout};
    VkPipelineCreationFeedbackCreateInfo fb;
    if (a->feedback) {
        pso_feedback_chain(&ci, &fb, &o.pipe, o.stages);
        CHECK(ci.pNext == &fb && fb.pNext == &pr && fb.pipelineStageCreationFeedbackCount == 2 && fb.pPipelineStageCreationFeedbacks == o.stages,
              "pso_feedback_chain: the struct first, the rendering info after it, one feedback per stage");
        if (a->stage_count_override) fb.pipelineStageCreationFeedbackCount = a->stage_count_override;
    }
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    o.r = vkCreateGraphicsPipelines(dev, a->cache, 1, &ci, NULL, &o.p);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    o.ns = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
    if (o.r) o.p = VK_NULL_HANDLE;   /* VK_PIPELINE_COMPILE_REQUIRED: the handle must be VK_NULL_HANDLE anyway (checked by the caller first) */
    return o;
}

typedef struct { VkImage i; VkDeviceMemory m; VkImageView v; VkBuffer b; VkDeviceMemory bm; uint8_t *p; VkBuffer vb; VkDeviceMemory vbm; } target_t;
static target_t g_t;
static void target_init(void) {
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = CFMT, .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    vkCreateImage(dev, &ii, NULL, &g_t.i);
    VkMemoryRequirements q; vkGetImageMemoryRequirements(dev, g_t.i, &q);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = q.size, .memoryTypeIndex = mtype(q.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    vkAllocateMemory(dev, &ai, NULL, &g_t.m); vkBindImageMemory(dev, g_t.i, g_t.m, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_t.i, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = CFMT,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCreateImageView(dev, &vi, NULL, &g_t.v);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = W * H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    vkCreateBuffer(dev, &bi, NULL, &g_t.b); vkGetBufferMemoryRequirements(dev, g_t.b, &q);
    VkMemoryAllocateInfo bai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = q.size,
        .memoryTypeIndex = mtype(q.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    vkAllocateMemory(dev, &bai, NULL, &g_t.bm); vkBindBufferMemory(dev, g_t.b, g_t.bm, 0); vkMapMemory(dev, g_t.bm, 0, W * H * 4, 0, (void **)&g_t.p);
    VkBufferCreateInfo vbi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 256, .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};   /* never read: no attributes */
    vkCreateBuffer(dev, &vbi, NULL, &g_t.vb); vkGetBufferMemoryRequirements(dev, g_t.vb, &q);
    VkMemoryAllocateInfo vai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = q.size, .memoryTypeIndex = mtype(q.memoryTypeBits, 0)};
    vkAllocateMemory(dev, &vai, NULL, &g_t.vbm); vkBindBufferMemory(dev, g_t.vb, g_t.vbm, 0);
}
static void target_free(void) {
    vkDestroyBuffer(dev, g_t.vb, NULL); vkFreeMemory(dev, g_t.vbm, NULL);
    vkUnmapMemory(dev, g_t.bm); vkDestroyBuffer(dev, g_t.b, NULL); vkFreeMemory(dev, g_t.bm, NULL);
    vkDestroyImageView(dev, g_t.v, NULL); vkDestroyImage(dev, g_t.i, NULL); vkFreeMemory(dev, g_t.m, NULL);
}
static void layout_barrier(VkCommandBuffer c, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = ss, .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da,
        .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = g_t.i,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(c, &di);
}
/* one draw with pipeline p into the cleared target; the picture into out (W*H*4 bytes) */
static void draw(VkPipeline p, uint8_t *out) {
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer c; vkAllocateCommandBuffers(dev, &ca, &c);
    VkCommandBufferBeginInfo bb = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(c, &bb);
    layout_barrier(c, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                   VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_t.v, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = {.color = {.float32 = {0.1f, 0.2f, 0.3f, 0.4f}}}};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {W, H}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &att};
    vkCmdBeginRendering(c, &ri);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    VkViewport v = {0, 0, W, H, 0, 1}; VkRect2D sc = {{0, 0}, {W, H}};
    vkCmdSetViewport(c, 0, 1, &v); vkCmdSetScissor(c, 0, 1, &sc);
    vkCmdSetDepthBias(c, 0, 0, 0); float bc[4] = {0, 0, 0, 0}; vkCmdSetBlendConstants(c, bc);
    vkCmdSetStencilCompareMask(c, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff); vkCmdSetStencilWriteMask(c, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff);
    vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    vkCmdSetCullMode(c, VK_CULL_MODE_NONE); vkCmdSetFrontFace(c, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    vkCmdSetPrimitiveTopology(c, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    vkCmdSetDepthTestEnable(c, VK_FALSE); vkCmdSetDepthWriteEnable(c, VK_FALSE); vkCmdSetDepthCompareOp(c, VK_COMPARE_OP_ALWAYS);
    vkCmdSetStencilTestEnable(c, VK_FALSE);
    vkCmdSetStencilOp(c, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
    vkCmdSetDepthBiasEnable(c, VK_FALSE); vkCmdSetPrimitiveRestartEnable(c, VK_FALSE); vkCmdSetLineWidth(c, 1);
    VkDeviceSize vo = 0, stride = 16; vkCmdBindVertexBuffers2(c, 0, 1, &g_t.vb, &vo, NULL, &stride);   /* VERTEX_INPUT_BINDING_STRIDE is dynamic */
    vkCmdDraw(c, 3, 1, 0, 0);
    vkCmdEndRendering(c);
    layout_barrier(c, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                   VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferImageCopy r = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
    vkCmdCopyImageToBuffer(c, g_t.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_t.b, 1, &r);
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(c, &di);
    vkEndCommandBuffer(c);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence f; vkCreateFence(dev, &fi, NULL, &f);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    vkQueueSubmit(queue, 1, &si, f); vkWaitForFences(dev, 1, &f, VK_TRUE, UINT64_MAX);
    vkDestroyFence(dev, f, NULL); vkFreeCommandBuffers(dev, cpool, 1, &c);
    memcpy(out, g_t.p, W * H * 4);
}
static size_t differ(const uint8_t *a, const uint8_t *b) { size_t n = 0; for (size_t i = 0; i < W * H * 4; i++) n += a[i] != b[i]; return n; }
static VkPipelineCache new_cache(void) {
    VkPipelineCacheCreateInfo pci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache c = VK_NULL_HANDLE; vkCreatePipelineCache(dev, &pci, NULL, &c); return c;
}
static const VkColorComponentFlags RGBA = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

static uint8_t pic_a[W * H * 4], pic_b[W * H * 4], pic_n[W * H * 4], pic_p[W * H * 4];
static mk_out g_with;   /* T20.g1's pipeline made with the struct, for T20.g2 */

static void g1(void) {
    item_begin(); unsigned e0 = g_err;
    VkPipelineCache cache = new_cache();
    mk_args a = {.feedback = 0, .mask = RGBA, .cache = cache}, b = {.feedback = 1, .mask = RGBA, .cache = cache}, neg = {.feedback = 1, .mask = RGBA & ~VK_COLOR_COMPONENT_A_BIT, .cache = cache};
    mk_out pa = mk_pipe(&a), pb = mk_pipe(&b), pn = mk_pipe(&neg);
    CHECK(pa.r == VK_SUCCESS && pa.p, "without the struct: %d", pa.r);
    CHECK(pb.r == VK_SUCCESS && pb.p, "with the struct: %d", pb.r);
    CHECK(pn.r == VK_SUCCESS && pn.p, "negative control pipeline: %d", pn.r);
    if (pa.p && pb.p && pn.p) {
        draw(pa.p, pic_a); draw(pb.p, pic_b); draw(pn.p, pic_n);
        size_t d = differ(pic_a, pic_b), dn = differ(pic_a, pic_n);
        size_t drawn = 0; for (size_t i = 0; i < W * H; i++) drawn += pic_a[4 * i + 3] == 191;   /* alpha 0.75 */
        printf("  T20.g1 with vs without the struct: %zu bytes differ; %zu of %u pixels drawn; negative control (write mask without A): %zu bytes differ\n",
               d, drawn, W * H, dn);
        CHECK(d == 0, "the struct changed the picture: %zu bytes", d);
        CHECK(drawn > 200 && drawn < W * H, "the triangle covers part of the target (%zu pixels)", drawn);
        CHECK(dn == drawn, "negative control: the alpha of every drawn pixel differs (%zu bytes, %zu pixels)", dn, drawn);
    }
    unsigned errs = g_err - e0;
    CHECK(errs == 0, "validation errors: %u", errs);
    g_with = pb; pb.p = VK_NULL_HANDLE;   /* kept for T20.g2 / g5 */
    if (pa.p) vkDestroyPipeline(dev, pa.p, NULL);
    if (pn.p) vkDestroyPipeline(dev, pn.p, NULL);
    vkDestroyPipelineCache(dev, cache, NULL);
    printf("  T20.g1 validation errors %u%s\n", errs, g_val ? "" : " (no validation layer)");
    item_end("T20.g1", "the same create with and without VkPipelineCreationFeedbackCreateInfo: the same picture, 0 validation errors; a write-mask change is seen");
}

static void g2(void) {
    item_begin();
    const mk_out *o = &g_with;
    printf("  T20.g2 pipeline feedback flags %#x duration %.3f ms (host %.3f ms); stages %#x / %#x\n", o->pipe.flags, o->pipe.duration / 1e6, o->ns / 1e6,
           o->stages[0].flags, o->stages[1].flags);
    CHECK(o->pipe.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT, "the pipeline's feedback is VALID (flags %#x)", o->pipe.flags);
    int out = pso_outcome(0, o->r == VK_SUCCESS, o->r == VK_PIPELINE_COMPILE_REQUIRED, 1, o->pipe.flags);
    CHECK(out == PSO_D_BUILD_HIT || out == PSO_D_BUILD_NONHIT, "a build with valid feedback is filed as hit / valid non-hit (%d)", out);
    printf("  T20.g2 filed as %s\n", out == PSO_D_BUILD_HIT ? "build hit" : out == PSO_D_BUILD_NONHIT ? "build valid non-hit" : "other");
    CHECK(!(o->pipe.flags & ~(VkPipelineCreationFeedbackFlags)7), "only the defined bits");
    item_end("T20.g2", "what lavapipe writes: the pipeline's feedback is VALID and pso_outcome files the build");
}

static void g3(void) {
    if (!g_cache_control) { item_skip("T20.g3", "the cache probe with the struct", "no pipelineCreationCacheControl"); return; }
    item_begin(); unsigned e0 = g_err;
    VkPipelineCache warm = new_cache(), cold = new_cache();
    mk_args build = {.feedback = 1, .mask = RGBA, .cache = warm};
    mk_out made = mk_pipe(&build);
    CHECK(made.r == VK_SUCCESS, "the build into the cache: %d", made.r);
    const char *name[2] = {"the cache it went into", "an empty cache"};
    for (int k = 0; k < 2; k++) {
        mk_args probe = {.feedback = 1, .mask = RGBA, .cache = k ? cold : warm, .flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT};
        mk_out o = mk_pipe(&probe);
        int out = pso_outcome(1, o.r == VK_SUCCESS, o.r == VK_PIPELINE_COMPILE_REQUIRED, 1, o.pipe.flags);
        printf("  T20.g3 probe on %s: %s, feedback flags %#x, filed as %s, %.3f ms\n", name[k],
               o.r == VK_SUCCESS ? "answered" : o.r == VK_PIPELINE_COMPILE_REQUIRED ? "VK_PIPELINE_COMPILE_REQUIRED" : "error", o.pipe.flags,
               out == PSO_D_PROBE_HIT ? "probe hit" : out == PSO_D_PROBE_MISS ? "probe miss" : "failed", o.ns / 1e6);
        CHECK(o.r == VK_SUCCESS || o.r == VK_PIPELINE_COMPILE_REQUIRED, "probe on %s: result %d", name[k], o.r);
        CHECK(o.r == VK_SUCCESS ? out == PSO_D_PROBE_HIT && o.p : out == PSO_D_PROBE_MISS && !o.p, "probe on %s: outcome and handle", name[k]);
        if (o.p) {
            draw(o.p, pic_p);
            CHECK(differ(pic_a, pic_p) == 0, "the answered probe's pipeline draws the same picture");
            vkDestroyPipeline(dev, o.p, NULL);
        }
    }
    if (made.p) vkDestroyPipeline(dev, made.p, NULL);
    vkDestroyPipelineCache(dev, warm, NULL); vkDestroyPipelineCache(dev, cold, NULL);
    unsigned errs = g_err - e0;
    CHECK(errs == 0, "validation errors: %u", errs);
    item_end("T20.g3", "pipe_get's cache probe with the struct: SUCCESS with a pipeline or COMPILE_REQUIRED without, filed by pso_outcome; 0 validation errors");
}

static void g4(void) {
    if (!g_val) { item_skip("T20.g4", "negative control for the validation layer", "no validation layer"); return; }
    item_begin(); unsigned e0 = g_err;
    mk_args bad = {.feedback = 1, .stage_count_override = 3, .mask = RGBA};
    mk_out o = mk_pipe(&bad);
    unsigned errs = g_err - e0;
    printf("  T20.g4 3 stage feedbacks for 2 stages: %u validation error(s), result %d\n", errs, o.r);
    CHECK(errs >= 1, "the layer did not report a wrong stage feedback count");
    if (o.p) vkDestroyPipeline(dev, o.p, NULL);
    item_end("T20.g4", "negative control: the validation layer reports a struct with the wrong stage feedback count");
}

static void g5(void) {
    if (!g_has_exec) { item_skip("T20.g5", "executables with and without the struct", "no VK_KHR_pipeline_executable_properties"); return; }
    item_begin(); unsigned e0 = g_err;
    VkPipelineCache cache = VK_NULL_HANDLE;
    mk_args a = {.feedback = 0, .mask = RGBA, .cache = cache, .flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR};
    mk_args b = a; b.feedback = 1;
    mk_out pa = mk_pipe(&a), pb = mk_pipe(&b);
    CHECK(pa.r == VK_SUCCESS && pb.r == VK_SUCCESS, "both made: %d %d", pa.r, pb.r);
    if (pa.p && pb.p) {
        VkPipelineInfoKHR ia = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = pa.p}, ib = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = pb.p};
        uint32_t na = 0, nb = 0; get_exec(dev, &ia, &na, NULL); get_exec(dev, &ib, &nb, NULL);
        CHECK(na == nb && na > 0, "executables: %u and %u", na, nb);
        VkPipelineExecutablePropertiesKHR ea[8], eb[8];
        for (uint32_t i = 0; i < 8; i++) { ea[i] = (VkPipelineExecutablePropertiesKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR}; eb[i] = ea[i]; }
        if (na > 8) na = 8;
        if (nb > 8) nb = 8;
        get_exec(dev, &ia, &na, ea); get_exec(dev, &ib, &nb, eb);
        unsigned stats = 0, same = 0;
        for (uint32_t x = 0; x < na && x < nb; x++) {
            CHECK(!strcmp(ea[x].name, eb[x].name) && ea[x].stages == eb[x].stages, "executable %u: %s / %s", x, ea[x].name, eb[x].name);
            VkPipelineExecutableInfoKHR xa = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = pa.p, .executableIndex = x}, xb = xa; xb.pipeline = pb.p;
            uint32_t sa = 0, sb = 0; get_stats(dev, &xa, &sa, NULL); get_stats(dev, &xb, &sb, NULL);
            CHECK(sa == sb, "executable %u: %u and %u statistics", x, sa, sb);
            VkPipelineExecutableStatisticKHR va[32], vb[32];
            for (uint32_t i = 0; i < 32; i++) { va[i] = (VkPipelineExecutableStatisticKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR}; vb[i] = va[i]; }
            if (sa > 32) sa = 32;
            if (sb > 32) sb = 32;
            get_stats(dev, &xa, &sa, va); get_stats(dev, &xb, &sb, vb);
            for (uint32_t i = 0; i < sa && i < sb; i++) {
                stats++;
                int eq = !strcmp(va[i].name, vb[i].name) && va[i].format == vb[i].format && !memcmp(&va[i].value, &vb[i].value, sizeof va[i].value);
                same += eq;
                CHECK(eq, "executable %u statistic %s differs", x, va[i].name);
            }
        }
        printf("  T20.g5 %u executable(s), %u statistics compared, %u the same\n", na, stats, same);
    }
    if (pa.p) vkDestroyPipeline(dev, pa.p, NULL);
    if (pb.p) vkDestroyPipeline(dev, pb.p, NULL);
    CHECK(g_err == e0, "validation errors: %u", g_err - e0);
    item_end("T20.g5", "the executables made with and without the struct: the same names and statistics");
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: t_pso_fb_gpu <t_pso_fb.vert.spv> <t_pso_fb.frag.spv>\n"); return 2; }
    const char *why = setup();
    if (why) { item_skip("T20.g", "the feedback chain on lavapipe", why); return 0; }
    if (!g_has_fb) { item_skip("T20.g", "the feedback chain on lavapipe", "the device has no VK_EXT_pipeline_creation_feedback"); return 0; }
    g_vs = load_spv(argv[1]); g_fs = load_spv(argv[2]);
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    vkCreatePipelineLayout(dev, &lci, NULL, &g_layout);
    target_init();
    g1(); g2(); g3(); g4(); g5();
    if (g_with.p) vkDestroyPipeline(dev, g_with.p, NULL);
    target_free();
    vkDestroyPipelineLayout(dev, g_layout, NULL); vkDestroyShaderModule(dev, g_vs, NULL); vkDestroyShaderModule(dev, g_fs, NULL);
    vkDestroyCommandPool(dev, cpool, NULL); vkDestroyDevice(dev, NULL);
    return finish();
}
