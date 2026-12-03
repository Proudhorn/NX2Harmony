/* csrun2: csrun.c (a Vulkan compute runner for lavapipe, mng-vk-host:lavapipe) for the shared memory spill checks of
   docs/design/P2-spill.md 5.3.9 (spill_diff.py): the spill buffer bound as the runtime binds it and the dispatch split
   with the runtime's own functions (overlay/android/gfx/vk_spill.h: vk_spill_slices, vk_spill_run_direct), indirect
   dispatches, vkCmdDispatchBase, bufferDeviceAddress.
     csrun2 <module.spv> [options] <spec> ...
   options:
     -g X Y Z            the grid (default 1 1 1)
     -spill B SLICE K    a spill buffer at binding B: K slices of SLICE bytes as vk_spill.inc binds them, [0, K' x SLICE)
                         with K' = vk_spill_slices(K, SLICE, maxStorageBufferRange); written to spill_<B>.bin
     -fill BYTE          the spill buffer's bytes before the dispatch (default 0xcd)
     -mode whole|direct|indirect
                         whole: one vkCmdDispatch of the grid (the reference); direct (default with -spill): the runtime's
                         split into vkCmdDispatchBase commands over K' slices, a full barrier between two; indirect:
                         vkCmdDispatchIndirect with the grid in a buffer, then the runtime's 12-byte feedback copy, checked
     -chunkmax N         TOTK_OHOS_SPILL_CHUNK_MAX (default 256): over it the direct dispatch runs whole
     -nobase             a NEGATIVE control of the split: every command a vkCmdDispatch of its count, its base dropped
   spec (set 0):
     <b>:u:<bytes>[:<file>]        uniform buffer
     <b>:s:<bytes>[:<file>]        storage buffer, written to out_<b>.bin
     <b>:t:<2d|3d|2da|2das|2daf>[:WxHxL[:file]]
                                   combined image sampler 16 x 16 (x 16 deep, or 4 layers), RGBA8 of pseudo-random bytes
                                   (seed = the binding); 2das: D16 array with a comparing sampler; 2daf: RGBA32F array of
                                   pseudo-random floats in [-1, 1) (matrices), nearest. WxHxL: the size (L: the depth of a 3d
                                   image, the layers of an array); file: the texels, tightly packed, layer after layer
                                   (spill_e2e.py: 3 x 4 matrices of a skeleton)
     <b>:i:<2d|3d>:<w>x<h>x<d>     storage image RGBA32F, cleared to zero, written to out_<b>.bin
     a:<bytes>:<ubo b>:<offset>[:<file>]   a buffer reached by its device address (bufferDeviceAddress), the address
                                   written as 64 bits at <offset> of uniform buffer <ubo b>; written to bda_<n>.bin
   A buffer starts as its file's bytes, else 0xcd bytes. Prints the commands recorded. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "../../overlay/android/gfx/vk_spill.h"

#define CHECK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "%s: %d\n", #x, (int)r_); exit(1); } } while (0)
enum { MAXB = 48, MAXA = 8, SPILL_FB_BYTES = 64 * 16 };   /* 64 of vk_spill.inc's 16-byte feedback records (its ring has SPILL_FB_RING) */
typedef struct {
    uint32_t binding; char kind; char sub[8]; VkDeviceSize size; const char *in; uint32_t w, h, d, layers;
    VkBuffer buf; VkDeviceMemory mem; void *map; VkImage img; VkImageView view; VkSampler samp; VkFormat fmt; VkImageAspectFlags aspect;
} bind_t;
typedef struct { VkDeviceSize size; uint32_t ubo; uint32_t off; const char *in; VkBuffer buf; VkDeviceMemory mem; void *map; } bda_t;
static VkDevice dev; static VkPhysicalDeviceMemoryProperties mp;

static void *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    void *p = malloc(*n ? *n : 1); if (fread(p, 1, *n, f) != *n) { perror(path); exit(1); } fclose(f); return p;
}
static void make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, int bda, VkBuffer *buf, VkDeviceMemory *mem, void **map) {
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage | (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0)};
    CHECK(vkCreateBuffer(dev, &bci, NULL, buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, *buf, &mr);
    uint32_t t = 0; const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (t < mp.memoryTypeCount && !((mr.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & want) == want)) t++;
    VkMemoryAllocateFlagsInfo fi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, bda ? &fi : NULL, .allocationSize = mr.size, .memoryTypeIndex = t};
    CHECK(vkAllocateMemory(dev, &mai, NULL, mem)); CHECK(vkBindBufferMemory(dev, *buf, *mem, 0));
    CHECK(vkMapMemory(dev, *mem, 0, VK_WHOLE_SIZE, 0, map));
}
static void make_image(bind_t *b, VkImageUsageFlags usage) {
    int three = !strcmp(b->sub, "3d");
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = three ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = b->fmt,
        .extent = {b->w, b->h, three ? b->d : 1}, .mipLevels = 1, .arrayLayers = b->layers, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateImage(dev, &ici, NULL, &b->img));
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, b->img, &mr);
    uint32_t t = 0; while (t < mp.memoryTypeCount && !(mr.memoryTypeBits >> t & 1)) t++;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    CHECK(vkAllocateMemory(dev, &mai, NULL, &b->mem)); CHECK(vkBindImageMemory(dev, b->img, b->mem, 0));
    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = b->img, .format = b->fmt,
        .viewType = three ? VK_IMAGE_VIEW_TYPE_3D : (b->layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D),
        .subresourceRange = {b->aspect, 0, 1, 0, b->layers}};
    CHECK(vkCreateImageView(dev, &vci, NULL, &b->view));
}
static void transition(VkCommandBuffer cb, bind_t *b, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier im = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = b->img,
        .subresourceRange = {b->aspect, 0, 1, 0, b->layers}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &im);
}
static void barrier_all(VkCommandBuffer cb) {   /* nvn_vk.c vk_barrier_all */
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
/* vk_spill.inc spill_cmd / spill_cmd_barrier, on this command buffer */
static uint64_t n_cmds, n_base; static int no_base;
static void run_cmd(void *ctx, const uint32_t base[3], const uint32_t count[3]) {
    VkCommandBuffer cb = ctx; n_cmds++;
    if (no_base || (!base[0] && !base[1] && !base[2])) vkCmdDispatch(cb, count[0], count[1], count[2]);
    else { vkCmdDispatchBase(cb, base[0], base[1], base[2], count[0], count[1], count[2]); n_base++; }
}
static void run_barrier(void *ctx) { barrier_all((VkCommandBuffer)ctx); }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: csrun2 <module.spv> [-g X Y Z] [-spill B SLICE K] [-fill BYTE] [-mode whole|direct|indirect] [-chunkmax N] <spec> ...\n"); return 2; }
    uint32_t g[3] = {1, 1, 1}, spill_b = 0, slice = 0, ncap = 0, fill = 0xcd; uint64_t chunk_max = VK_SPILL_CHUNK_MAX_DEFAULT;
    int spill = 0; const char *mode = NULL;
    static bind_t b[MAXB]; int nb = 0; static bda_t a[MAXA]; int na = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-g") && i + 3 < argc) { for (int k = 0; k < 3; k++) g[k] = (uint32_t)strtoul(argv[++i], NULL, 0); continue; }
        if (!strcmp(argv[i], "-spill") && i + 3 < argc) { spill = 1; spill_b = (uint32_t)atoi(argv[++i]); slice = (uint32_t)strtoul(argv[++i], NULL, 0); ncap = (uint32_t)strtoul(argv[++i], NULL, 0); continue; }
        if (!strcmp(argv[i], "-fill") && i + 1 < argc) { fill = (uint32_t)strtoul(argv[++i], NULL, 0) & 0xff; continue; }
        if (!strcmp(argv[i], "-mode") && i + 1 < argc) { mode = argv[++i]; continue; }
        if (!strcmp(argv[i], "-chunkmax") && i + 1 < argc) { chunk_max = strtoull(argv[++i], NULL, 0); continue; }
        if (!strcmp(argv[i], "-nobase")) { no_base = 1; continue; }
        if (!strncmp(argv[i], "a:", 2) && na < MAXA) {
            char *s = strdup(argv[i] + 2), *t = strtok(s, ":");
            a[na].size = strtoull(t ? t : "0", NULL, 0); t = strtok(NULL, ":"); a[na].ubo = (uint32_t)atoi(t ? t : "0");
            t = strtok(NULL, ":"); a[na].off = (uint32_t)strtoul(t ? t : "0", NULL, 0); a[na].in = strtok(NULL, ":"); na++;
            continue;
        }
        if (nb == MAXB) { fprintf(stderr, "too many bindings\n"); return 2; }
        char *s = strdup(argv[i]), *t = strtok(s, ":"); b[nb].binding = (uint32_t)atoi(t);
        t = strtok(NULL, ":"); b[nb].kind = t ? *t : 0;
        t = strtok(NULL, ":");
        if (b[nb].kind == 'u' || b[nb].kind == 's') { b[nb].size = (VkDeviceSize)strtoull(t ? t : "0", NULL, 0); b[nb].in = strtok(NULL, ":"); }
        else if (b[nb].kind == 't' || b[nb].kind == 'i') {
            snprintf(b[nb].sub, sizeof b[nb].sub, "%s", t ? t : "2d");
            b[nb].w = b[nb].h = 16; b[nb].d = 1; b[nb].layers = 1; b[nb].fmt = VK_FORMAT_R8G8B8A8_UNORM; b[nb].aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            if (!strcmp(b[nb].sub, "3d")) b[nb].d = 16;
            if (!strncmp(b[nb].sub, "2da", 3)) b[nb].layers = 4;
            if (!strcmp(b[nb].sub, "2das")) { b[nb].fmt = VK_FORMAT_D16_UNORM; b[nb].aspect = VK_IMAGE_ASPECT_DEPTH_BIT; }
            if (!strcmp(b[nb].sub, "2daf")) b[nb].fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
            if (b[nb].kind == 'i') {
                t = strtok(NULL, ":"); b[nb].fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
                if (!t || sscanf(t, "%ux%ux%u", &b[nb].w, &b[nb].h, &b[nb].d) != 3) { fprintf(stderr, "bad image spec %s\n", argv[i]); return 2; }
            } else if ((t = strtok(NULL, ":"))) {   /* a texture's size, then its texels */
                uint32_t w, h, l;
                if (sscanf(t, "%ux%ux%u", &w, &h, &l) != 3 || !w || !h || !l) { fprintf(stderr, "bad texture size %s\n", argv[i]); return 2; }
                b[nb].w = w; b[nb].h = h;
                if (!strcmp(b[nb].sub, "3d")) b[nb].d = l; else if (!strncmp(b[nb].sub, "2da", 3)) b[nb].layers = l;
                b[nb].in = strtok(NULL, ":");
            }
        } else { fprintf(stderr, "bad spec %s\n", argv[i]); return 2; }
        nb++;
    }
    if (!mode) mode = spill ? "direct" : "whole";
    int indirect = !strcmp(mode, "indirect"), direct = !strcmp(mode, "direct");
    if (!indirect && !direct && strcmp(mode, "whole")) { fprintf(stderr, "bad mode %s\n", mode); return 2; }

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst; CHECK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t npd = 8; VkPhysicalDevice pds[8]; vkEnumeratePhysicalDevices(inst, &npd, pds);
    if (!npd) { fprintf(stderr, "no Vulkan device\n"); return 1; }
    VkPhysicalDevice pd = pds[0];
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    /* every feature the device has (1.0-1.3): bufferDeviceAddress, vulkanMemoryModel, 8/16-bit storage, ... */
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    uint32_t q = 0; while (q < nq && !(qf[q].queueFlags & VK_QUEUE_COMPUTE_BIT)) q++;
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = q, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue queue; vkGetDeviceQueue(dev, q, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = q};
    VkCommandPool cp; CHECK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2};
    VkCommandBuffer cbs[2]; CHECK(vkAllocateCommandBuffers(dev, &cbai, cbs));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cbs[0], &bi));

    /* the spill buffer: vk_spill.inc's binding of a kernel */
    uint32_t K = 0; VkDeviceSize spill_range = 0; VkBuffer spill_buf = VK_NULL_HANDLE; VkDeviceMemory spill_mem; void *spill_map = NULL;
    if (spill) {
        if (!slice || slice % 4) { fprintf(stderr, "bad slice %u\n", slice); return 2; }
        K = vk_spill_slices(ncap, slice, props.limits.maxStorageBufferRange);
        spill_range = (VkDeviceSize)K * slice;
        make_buffer(spill_range, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &spill_buf, &spill_mem, &spill_map);
        memset(spill_map, (int)fill, (size_t)spill_range);
    }
    VkDescriptorSetLayoutBinding lb[MAXB + 1]; uint32_t count[4] = {0};
    static const VkDescriptorType dt[4] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    for (int i = 0; i < nb; i++) {
        int k = b[i].kind == 'u' ? 0 : b[i].kind == 's' ? 1 : b[i].kind == 't' ? 2 : 3;
        if (k < 2) {
            make_buffer(b[i].size, k ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 0, &b[i].buf, &b[i].mem, &b[i].map);
            memset(b[i].map, 0xcd, (size_t)b[i].size);
            if (b[i].in) { size_t n; void *d = read_file(b[i].in, &n); memcpy(b[i].map, d, n < b[i].size ? n : (size_t)b[i].size); free(d); }
        } else if (k == 2) {
            make_image(&b[i], VK_IMAGE_USAGE_SAMPLED_BIT);
            uint32_t bpp = b[i].fmt == VK_FORMAT_D16_UNORM ? 2 : b[i].fmt == VK_FORMAT_R32G32B32A32_SFLOAT ? 16 : 4;
            VkDeviceSize n = (VkDeviceSize)b[i].w * b[i].h * b[i].d * b[i].layers * bpp;
            VkBuffer sb; VkDeviceMemory sm; void *map; make_buffer(n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0, &sb, &sm, &map);
            uint32_t x = b[i].binding * 2654435761u + 12345u;
            if (b[i].in) {
                size_t got; void *d = read_file(b[i].in, &got);
                if (got != (size_t)n) { fprintf(stderr, "%s: %zu bytes, the texture takes %llu\n", b[i].in, got, (unsigned long long)n); return 2; }
                memcpy(map, d, got); free(d);
            } else if (bpp == 16) for (VkDeviceSize j = 0; j < n / 4; j++) { x = x * 1664525u + 1013904223u; ((float *)map)[j] = (float)(int32_t)(x >> 8) / (float)(1 << 23) * 0.5f; }
            else for (VkDeviceSize j = 0; j < n; j++) { x = x * 1664525u + 1013904223u; ((unsigned char *)map)[j] = (unsigned char)(x >> 24); }
            transition(cbs[0], &b[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy r = {.imageSubresource = {b[i].aspect, 0, 0, b[i].layers}, .imageExtent = {b[i].w, b[i].h, b[i].d}};
            vkCmdCopyBufferToImage(cbs[0], sb, b[i].img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
            transition(cbs[0], &b[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            int shadow = b[i].fmt == VK_FORMAT_D16_UNORM, nearest = bpp == 16;
            VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR,
                .minFilter = nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                .compareEnable = shadow, .compareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
            CHECK(vkCreateSampler(dev, &sci, NULL, &b[i].samp));
        } else {
            make_image(&b[i], VK_IMAGE_USAGE_STORAGE_BIT);
            transition(cbs[0], &b[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            VkClearColorValue zero = {{0, 0, 0, 0}}; VkImageSubresourceRange all = {b[i].aspect, 0, 1, 0, 1};
            vkCmdClearColorImage(cbs[0], b[i].img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
            b[i].size = (VkDeviceSize)b[i].w * b[i].h * b[i].d * 16;
            make_buffer(b[i].size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, &b[i].buf, &b[i].mem, &b[i].map);
        }
        lb[i] = (VkDescriptorSetLayoutBinding){b[i].binding, dt[k], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
        count[k]++;
    }
    int nl = nb;
    if (spill) { lb[nl++] = (VkDescriptorSetLayoutBinding){spill_b, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; count[1]++; }
    for (int i = 0; i < na; i++) {   /* device-address buffers, their addresses into a uniform buffer */
        make_buffer(a[i].size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1, &a[i].buf, &a[i].mem, &a[i].map);
        memset(a[i].map, 0xcd, (size_t)a[i].size);
        if (a[i].in) { size_t n; void *d = read_file(a[i].in, &n); memcpy(a[i].map, d, n < a[i].size ? n : (size_t)a[i].size); free(d); }
        VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = a[i].buf};
        VkDeviceAddress addr = vkGetBufferDeviceAddress(dev, &ai);
        int u = 0; while (u < nb && !(b[u].kind == 'u' && b[u].binding == a[i].ubo)) u++;
        if (u == nb || a[i].off + 8 > b[u].size) { fprintf(stderr, "a:%u: no uniform buffer %u to hold the address\n", i, a[i].ubo); return 2; }
        memcpy((char *)b[u].map + a[i].off, &addr, 8);
    }
    /* the indirect record and the runtime's feedback buffer (vk_spill.inc spill_feedback) */
    VkBuffer ind_buf = VK_NULL_HANDLE, fb_buf = VK_NULL_HANDLE; VkDeviceMemory ind_mem, fb_mem; void *ind_map = NULL, *fb_map = NULL;
    if (indirect) {
        make_buffer(64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0, &ind_buf, &ind_mem, &ind_map);
        memset(ind_map, 0, 64); memcpy((char *)ind_map + 16, g, 12);   /* at offset 16, as a record inside a pool */
        make_buffer(SPILL_FB_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, &fb_buf, &fb_mem, &fb_map);
        memset(fb_map, 0, SPILL_FB_BYTES);
    }
    CHECK(vkEndCommandBuffer(cbs[0]));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cbs[0]};
    CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE)); CHECK(vkQueueWaitIdle(queue));
    VkDescriptorSetLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = (uint32_t)nl, .pBindings = lb};
    VkDescriptorSetLayout dsl; CHECK(vkCreateDescriptorSetLayout(dev, &lci, NULL, &dsl));
    VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl};
    VkPipelineLayout layout; CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));
    size_t n; uint32_t *code = read_file(argv[1], &n);
    VkShaderModuleCreateInfo smci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = code};
    VkShaderModule mod; CHECK(vkCreateShaderModule(dev, &smci, NULL, &mod));
    VkComputePipelineCreateInfo cpci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .flags = spill ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0,   /* vk_compute.c build */
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}, .layout = layout};
    VkPipeline pipe; VkResult pr = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe);
    if (pr) { fprintf(stderr, "vkCreateComputePipelines: %d (maxComputeSharedMemorySize %u)\n", (int)pr, props.limits.maxComputeSharedMemorySize); return 3; }
    VkDescriptorPoolSize ps[4]; uint32_t nps = 0;
    for (int k = 0; k < 4; k++) if (count[k]) ps[nps++] = (VkDescriptorPoolSize){dt[k], count[k]};
    VkDescriptorPoolCreateInfo dpci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = nps, .pPoolSizes = ps};
    VkDescriptorPool pool; CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &pool));
    VkDescriptorSetAllocateInfo dsai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &dsl};
    VkDescriptorSet set; CHECK(vkAllocateDescriptorSets(dev, &dsai, &set));
    for (int i = 0; i < nb; i++) {
        VkDescriptorBufferInfo dbi = {b[i].buf, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo dii = {b[i].samp, b[i].view, b[i].kind == 't' ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = b[i].binding, .descriptorCount = 1,
            .descriptorType = lb[i].descriptorType, .pBufferInfo = &dbi, .pImageInfo = &dii};
        vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    if (spill) {   /* vk_spill.inc spill_desc: offset 0, K x slice */
        VkDescriptorBufferInfo dbi = {spill_buf, 0, spill_range};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = spill_b, .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi};
        vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    CHECK(vkBeginCommandBuffer(cbs[1], &bi));
    vkCmdBindPipeline(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    barrier_all(cbs[1]);
    uint64_t planned = 1;
    if (indirect) {
        vkCmdDispatchIndirect(cbs[1], ind_buf, 16); n_cmds = 1;
        VkBufferCopy r = {16, 5 * 16, 12};   /* vk_spill.inc spill_feedback: the counts into one 16-byte record of the ring (record 5 here) */
        vkCmdCopyBuffer(cbs[1], ind_buf, fb_buf, 1, &r);
    } else if (direct) {
        static const vk_spill_ops ops = {run_cmd, run_barrier};
        planned = vk_spill_commands(g[0], g[1], g[2], K ? K : 1);
        if (!vk_spill_run_direct(g, K ? K : 1, chunk_max, &ops, cbs[1])) { vkCmdDispatch(cbs[1], g[0], g[1], g[2]); n_cmds = 1; planned = 0; }
    } else { vkCmdDispatch(cbs[1], g[0], g[1], g[2]); n_cmds = 1; }
    barrier_all(cbs[1]);
    for (int i = 0; i < nb; i++) if (b[i].kind == 'i') {
        VkBufferImageCopy r = {.imageSubresource = {b[i].aspect, 0, 0, 1}, .imageExtent = {b[i].w, b[i].h, !strcmp(b[i].sub, "3d") ? b[i].d : 1}};
        vkCmdCopyImageToBuffer(cbs[1], b[i].img, VK_IMAGE_LAYOUT_GENERAL, b[i].buf, 1, &r);
    }
    CHECK(vkEndCommandBuffer(cbs[1]));
    si.pCommandBuffers = &cbs[1];
    CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE)); CHECK(vkQueueWaitIdle(queue));
    for (int i = 0; i < nb; i++) if (b[i].kind == 's' || b[i].kind == 'i') {
        char name[64]; snprintf(name, sizeof name, "out_%u.bin", b[i].binding);
        FILE *f = fopen(name, "wb"); fwrite(b[i].map, 1, (size_t)b[i].size, f); fclose(f);
    }
    for (int i = 0; i < na; i++) { char name[64]; snprintf(name, sizeof name, "bda_%d.bin", i); FILE *f = fopen(name, "wb"); fwrite(a[i].map, 1, (size_t)a[i].size, f); fclose(f); }
    if (spill) { char name[64]; snprintf(name, sizeof name, "spill_%u.bin", spill_b); FILE *f = fopen(name, "wb"); fwrite(spill_map, 1, (size_t)spill_range, f); fclose(f); }
    int bad = 0;
    if (indirect) {
        const uint32_t *w = (const uint32_t *)((char *)fb_map + 5 * 16);
        bad = w[0] != g[0] || w[1] != g[1] || w[2] != g[2];
        printf("feedback: %u x %u x %u (%s)\n", w[0], w[1], w[2], bad ? "WRONG" : "the record");
    }
    printf("ran %s on %s (maxComputeSharedMemorySize %u): %u x %u x %u groups, mode %s, K %u, %llu commands (%llu with a base; split %llu)\n", argv[1], props.deviceName,
           props.limits.maxComputeSharedMemorySize, g[0], g[1], g[2], mode, K, (unsigned long long)n_cmds, (unsigned long long)n_base, (unsigned long long)planned);
    return bad;
}
