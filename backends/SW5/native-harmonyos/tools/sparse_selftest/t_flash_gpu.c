/* T11.g: TOTK_OHOS_FLASH_DUMP's GPU side on lavapipe (overlay android/gfx/vk_flash_gpu.h, the code vk_flash_dump.inc
   records after each pass and at each present; review of the flash dump, items 10 and 20). Colour targets are written
   (cleared / copied in), then shrunk into the three atlases and copied into a host buffer by vk_fdg_record, with the
   pass-end and presented-picture barriers; the host reads after the fence and shows them as the writer does
   (vk_flash_detect.h).
     T11.g1  RGBA8 UNORM 256x144, the left half pink-white, the right half a gradient: 1/4 a side, the left half one colour
             (the pink), the right half not; an R8 target grey; an sRGB target's bytes come back as stored.
     T11.g2  RGBA16F 256x144 with a NaN quarter and an infinity block, 0.5 elsewhere, shrunk with the linear filter into
             the RGBA16F atlas: NaN and infinity survive the blit (magenta / cyan, counted), 0.5 shows as sRGB 188; the
             same through a UNORM atlas (what the first version did) loses them.
     T11.g3  two passes into one atlas row range, the second after the first's copy (the atlas reused): both copies right;
             the presented picture's full barrier. Khronos validation (when the container has it): no error. */
#include <vulkan/vulkan.h>
#include "vk_flash_gpu.h"
#include "vk_flash_detect.h"
#include "selftest.h"

static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam;
static VkPhysicalDeviceMemoryProperties memp; static VkCommandPool cpool; static unsigned g_vk_errors; static int g_validation;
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
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .synchronization2 = 1};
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
static VkImage mk_image(VkFormat f, uint32_t w, uint32_t h) {
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkImage img; if (vkCreateImage(dev, &ii, NULL, &img)) return VK_NULL_HANDLE;
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, img, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, 0)};
    VkDeviceMemory m; if (vkAllocateMemory(dev, &ai, NULL, &m) || vkBindImageMemory(dev, img, m, 0)) return VK_NULL_HANDLE;
    return img;
}
typedef struct { VkBuffer b; VkDeviceMemory m; uint8_t *p; } hbuf;
static int mk_buf(hbuf *h, VkDeviceSize n, VkBufferUsageFlags use) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = use};
    if (vkCreateBuffer(dev, &bi, NULL, &h->b)) return 0;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, h->b, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    return !vkAllocateMemory(dev, &ai, NULL, &h->m) && !vkBindBufferMemory(dev, h->b, h->m, 0) && !vkMapMemory(dev, h->m, 0, n, 0, (void **)&h->p);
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
static void to_general(VkCommandBuffer c, VkImage img) {
    VkImageMemoryBarrier2 ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib}; vkCmdPipelineBarrier2(c, &di);
}
/* the image's texels from host bytes (a staging buffer), then "the pass wrote it": colour output -> as the pass end */
static void upload(VkCommandBuffer c, VkImage img, const hbuf *stage, VkDeviceSize off, uint32_t w, uint32_t h) {
    to_general(c, img);
    VkBufferImageCopy r = {.bufferOffset = off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(c, stage->b, img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
}
static VkFilter filter_of(VkFormat f) { VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(pd, f, &fp); return fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; }
static uint16_t f2h(float f) {
    uint32_t u; memcpy(&u, &f, 4);
    uint32_t s = u >> 16 & 0x8000, e = u >> 23 & 255, m = u & 0x7fffff;
    if (e == 255) return (uint16_t)(s | 0x7c00 | (m ? 0x200 : 0));
    int ee = (int)e - 127 + 15; if (ee >= 31) return (uint16_t)(s | 0x7c00); if (ee <= 0) return (uint16_t)s;
    return (uint16_t)(s | (uint32_t)ee << 10 | m >> 13);
}
static void opaque(const uint8_t *src, uint32_t w, uint32_t h, int nch, uint8_t *dst) {   /* as vk_flash_dump.inc fd_opaque */
    for (size_t i = 0; i < (size_t)w * h; i++) { uint8_t r = src[i * 4], g = src[i * 4 + 1], b = src[i * 4 + 2]; if (nch == 1) g = b = r; else if (nch == 2) b = 0; dst[i * 4] = r; dst[i * 4 + 1] = g; dst[i * 4 + 2] = b; dst[i * 4 + 3] = 255; }
}

int main(void) {
    const char *why = setup();
    if (why) { item_skip("T11.g", "the GPU side on lavapipe", why); return 0; }
    VkImage atlas[VK_FDG_ATLASES];
    for (int i = 0; i < VK_FDG_ATLASES; i++) atlas[i] = mk_image(vk_fdg_format[i], VK_FDG_W, vk_fdg_height[i]);
    enum { W = 256, H = 144 };
    VkImage pink = mk_image(VK_FORMAT_R8G8B8A8_UNORM, W, H), grey = mk_image(VK_FORMAT_R8_UNORM, 64, 64), srgb = mk_image(VK_FORMAT_R8G8B8A8_SRGB, W, H),
            fl = mk_image(VK_FORMAT_R16G16B16A16_SFLOAT, W, H);
    hbuf stage, out; VkDeviceSize s_pink = 0, s_grey = (VkDeviceSize)W * H * 4, s_srgb = s_grey + 64 * 64, s_fl = s_srgb + (VkDeviceSize)W * H * 4, s_end = s_fl + (VkDeviceSize)W * H * 8;
    if (!pink || !grey || !srgb || !fl || !atlas[0] || !atlas[1] || !atlas[2] || !mk_buf(&stage, s_end, VK_BUFFER_USAGE_TRANSFER_SRC_BIT) || !mk_buf(&out, 4u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        item_skip("T11.g", "the GPU side on lavapipe", "images or buffers not made"); return 0;
    }
    for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
        uint8_t *p = stage.p + s_pink + ((size_t)y * W + x) * 4;
        if (x < W / 2) { p[0] = 236; p[1] = 214; p[2] = 226; } else { p[0] = (uint8_t)(x * 2); p[1] = (uint8_t)(y + 40); p[2] = (uint8_t)((x ^ y) * 3); }
        p[3] = 255;
        uint8_t *q = stage.p + s_srgb + ((size_t)y * W + x) * 4; q[0] = 100; q[1] = 150; q[2] = 200; q[3] = 255;
        uint16_t *h = (uint16_t *)(stage.p + s_fl) + ((size_t)y * W + x) * 4;
        int nanq = x < W / 2 && y < H / 2, infb = x >= 200 && x < 216 && y >= 100 && y < 116;
        for (int k = 0; k < 3; k++) h[k] = nanq ? 0x7e00 : infb ? 0x7c00 : f2h(0.5f);
        h[3] = f2h(1);
    }
    memset(stage.p + s_grey, 200, 64 * 64);
    /* T11.g1 + g2: one primary as fd_pass_end records: the targets written, then the copies (pass-end barrier) */
    VkCommandBuffer c = cb_begin();
    vk_fdg_atlas_init(c, atlas);
    upload(c, pink, &stage, s_pink, W, H); upload(c, grey, &stage, s_grey, 64, 64); upload(c, srgb, &stage, s_srgb, W, H); upload(c, fl, &stage, s_fl, W, H);
    /* the uploads stand for the pass's colour output: make them visible as the pass end barrier would (transfer write is in fd's first barrier) */
    struct { VkImage img; VkFormat f; uint32_t w, h; } src[5] = {{pink, VK_FORMAT_R8G8B8A8_UNORM, W, H}, {grey, VK_FORMAT_R8_UNORM, 64, 64}, {srgb, VK_FORMAT_R8G8B8A8_SRGB, W, H},
                                                                 {fl, VK_FORMAT_R16G16B16A16_SFLOAT, W, H}, {fl, VK_FORMAT_R16G16B16A16_SFLOAT, W, H}};
    vk_fdg_copy job[5]; uint32_t y[VK_FDG_ATLASES] = {0, 0, 0}; VkDeviceSize off = 0;
    for (int i = 0; i < 5; i++) {
        int a = vk_fdg_atlas_of(src[i].f); if (i == 4) a = VK_FDG_UNORM;   /* the first version's way: a float target through a UNORM atlas */
        uint32_t tw, th; vk_fdg_thumb(src[i].w, src[i].h, 4, a, &tw, &th);
        job[i] = (vk_fdg_copy){src[i].img, 0, 0, 0, 0, src[i].w, src[i].h, tw, th, y[a], a, filter_of(src[i].f), out.b, off};
        y[a] += th; off += ((VkDeviceSize)tw * th * vk_fdg_bpp(a) + 15) & ~(VkDeviceSize)15;
    }
    vk_fdg_record(c, atlas, job, 5, 0);
    cb_run(c);
    uint8_t *show = malloc(640 * 640 * 4);
    vk_fd_params p = VK_FD_PARAMS_DEFAULT;
    item_begin();
    {
        CHECK(job[0].tw == 64 && job[0].th == 36, "1/4 of 256x144: %ux%u", job[0].tw, job[0].th);
        opaque(out.p + job[0].off, job[0].tw, job[0].th, 4, show);
        vk_fd_grid g; vk_fd_grid_rgba8(show, job[0].tw, job[0].th, (size_t)job[0].tw * 4, &g);
        float rgb[3];
        CHECK(vk_fd_solid(&g, 1, &p, rgb) && fabsf(rgb[0] - 236) < 3 && fabsf(rgb[1] - 214) < 3 && fabsf(rgb[2] - 226) < 3, "the left half of the copy: one colour %.0f %.0f %.0f (236 214 226)", rgb[0], rgb[1], rgb[2]);
        CHECK(!vk_fd_solid(&g, 2, &p, NULL), "the right half (a gradient) is one colour");
        opaque(out.p + job[1].off, job[1].tw, job[1].th, vk_fdg_channels(VK_FORMAT_R8_UNORM), show);
        CHECK(show[0] == 200 && show[1] == 200 && show[2] == 200, "R8 shown grey: %u %u %u", show[0], show[1], show[2]);
        const uint8_t *s = out.p + job[2].off;
        CHECK(abs(s[0] - 100) <= 1 && abs(s[1] - 150) <= 1 && abs(s[2] - 200) <= 1, "sRGB bytes back %u %u %u (100 150 200)", s[0], s[1], s[2]);
    }
    item_end("T11.g1", "RGBA8: 1/4 a side, the pink-white left half one colour, the gradient half not; R8 grey; sRGB bytes as stored");
    item_begin();
    {
        uint64_t nan = 0, inf = 0;
        vk_fd_f16_rgba8((const uint16_t *)(out.p + job[3].off), job[3].tw, job[3].th, 4, show, &nan, &inf);
        uint32_t tw = job[3].tw, th = job[3].th;
        CHECK(nan >= (uint64_t)(tw / 2 - 1) * (th / 2 - 1) && nan <= (uint64_t)(tw / 2 + 1) * (th / 2 + 1), "NaN texels %llu, wanted ~%u (the quarter)", (unsigned long long)nan, tw / 2 * (th / 2));
        {   /* the infinity block (source 200-215 x 100-115): shown non-finite, cyan or magenta (lavapipe's linear filter makes
               inf - inf = NaN of it; a GPU that filters inf to inf shows cyan) */
            int odd = 0;
            for (uint32_t yy = 26; yy < 28; yy++) for (uint32_t xx = 51; xx < 53; xx++) { const uint8_t *s = show + ((size_t)yy * tw + xx) * 4; odd += !(s[1] == 0 && s[0] == 255) && !(s[0] == 0 && s[1] == 255); }
            CHECK(!odd, "the infinity block: %d of its inner thumbnail texels shown finite (NaN %llu, infinity %llu)", odd, (unsigned long long)nan, (unsigned long long)inf);
        }
        CHECK(show[0] == 255 && show[1] == 0 && show[2] == 255, "NaN quarter shown %u %u %u (magenta)", show[0], show[1], show[2]);
        const uint8_t *q = show + ((size_t)(th - 2) * tw + 2) * 4;
        CHECK(q[0] == 188 && q[1] == 188 && q[2] == 188, "0.5 shown %u %u %u (sRGB 188)", q[0], q[1], q[2]);
        vk_fd_grid g; vk_fd_grid_rgba8(show, tw, th, (size_t)tw * 4, &g); float rgb[3]; int r = -1;
        for (int k = 0; k < VK_FD_REGIONS; k++) if (vk_fd_solid(&g, k, &p, rgb) && rgb[1] < 10 && rgb[0] > 240) r = k;
        CHECK(r < 0, "the NaN quarter is not half the picture (region %d)", r);
        /* the first version's UNORM atlas: no NaN left to see */
        opaque(out.p + job[4].off, job[4].tw, job[4].th, 4, show);
        int magenta = 0; for (size_t i = 0; i < (size_t)job[4].tw * job[4].th; i++) magenta += show[i * 4] == 255 && show[i * 4 + 1] == 0 && show[i * 4 + 2] == 255;
        CHECK(!magenta, "a UNORM atlas showed NaN");
        if (getenv("T11_VERBOSE")) fprintf(stderr, "    UNORM atlas: the NaN quarter reads %u %u %u\n", show[0], show[1], show[2]);
    }
    item_end("T11.g2", "RGBA16F through the RGBA16F atlas (linear filter): NaN and infinity survive the blit (magenta / cyan, counted), 0.5 shows sRGB 188; through a UNORM atlas they are gone");
    item_begin();
    {   /* the atlas reused: the pink target, then the sRGB one over the same rows, each copied before the next blit; then a presented picture (full barrier) */
        c = cb_begin();
        vk_fdg_copy a1 = {pink, 0, 0, 0, 0, W, H, 64, 36, 0, VK_FDG_UNORM, VK_FILTER_LINEAR, out.b, 0};
        vk_fdg_copy a2 = {grey, 0, 0, 0, 0, 64, 64, 64, 36, 0, VK_FDG_UNORM, VK_FILTER_LINEAR, out.b, 64 * 36 * 4};
        vk_fdg_copy a3 = {pink, 0, 0, W / 2, 0, W / 2, H, 32, 36, 0, VK_FDG_UNORM, VK_FILTER_LINEAR, out.b, 2 * 64 * 36 * 4};   /* a crop: the right half */
        vk_fdg_record(c, atlas, &a1, 1, 0); vk_fdg_record(c, atlas, &a2, 1, 0); vk_fdg_record(c, atlas, &a3, 1, 1);
        cb_run(c);
        const uint8_t *s1 = out.p, *s2 = out.p + 64 * 36 * 4, *s3 = out.p + 2 * 64 * 36 * 4;
        CHECK(s1[0] == 236 && s1[1] == 214 && s1[2] == 226, "first copy %u %u %u (pink)", s1[0], s1[1], s1[2]);
        CHECK(s2[0] == 200 && s2[1] == 0 && s2[2] == 0, "second copy over the same rows %u %u %u (the R8 target: 200 0 0)", s2[0], s2[1], s2[2]);
        int pinkish = 0; for (int i = 0; i < 32 * 36; i++) pinkish += s3[i * 4] == 236 && s3[i * 4 + 1] == 214;
        CHECK(pinkish < 32, "the cropped right half shows the pink (%d texels)", pinkish);
        if (g_validation) CHECK(!g_vk_errors, "%u validation errors", g_vk_errors);
    }
    item_end("T11.g3", "the atlas reused between copies of one primary (each copy right), a crop with the presented picture's full barrier; no validation error when the layer is there");
    free(show);
    return finish();
}
