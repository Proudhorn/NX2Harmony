/* Mario Kart World, TOTK_OHOS_FLASH_DUMP (vk_flash_dump.inc): the GPU side of a pass copy. A colour target (one level and
   layer, a rectangle) is shrunk by vkCmdBlitImage into a row of one of three atlases, then copied into a host-visible
   buffer:
     VK_FDG_UNORM  RGBA8 UNORM: UNORM / SNORM targets (their bytes as the image's format reads them)
     VK_FDG_SRGB   RGBA8 sRGB: sRGB targets (encoded again by the blit: what was stored)
     VK_FDG_F16    RGBA16F: float targets (B10G11R11, R16F.., R32F..): a blit between float formats keeps NaN and
                   infinity (review of the flash dump, item 10: through a UNORM atlas a NaN became 0, a black block that
                   looked normal), the writer shows them (vk_flash_detect.h vk_fd_f16_rgba8)
   Barriers (vk_fdg_record): before, the target's colour output and earlier transfers (all commands for a presented picture,
   which compute or copies may have written last) -> transfer; between, the blits -> the copies; after, the copies ->
   everything and the host (later writes of the targets and atlases wait for the blits; the host reads after the fence).
   The atlases stay in GENERAL, as every image of the backend. Self-contained for the host tests (t_flash_gpu.c, lavapipe). */
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>

enum { VK_FDG_UNORM, VK_FDG_SRGB, VK_FDG_F16, VK_FDG_ATLASES, VK_FDG_W = 640 };
static const VkFormat vk_fdg_format[VK_FDG_ATLASES] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R16G16B16A16_SFLOAT};
static const uint32_t vk_fdg_height[VK_FDG_ATLASES] = {1024, 1024, 640};
static const char *const vk_fdg_name[VK_FDG_ATLASES] = {"RGBA8", "RGBA8 sRGB", "RGBA16F"};
static uint32_t vk_fdg_bpp(int atlas) { return atlas == VK_FDG_F16 ? 8 : 4; }

/* the atlas a colour target of format f is shrunk into */
static int vk_fdg_atlas_of(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: case VK_FORMAT_R8_SRGB: case VK_FORMAT_R8G8_SRGB:
            return VK_FDG_SRGB;
        case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32G32_SFLOAT:
        case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
            return VK_FDG_F16;
        default: return VK_FDG_UNORM;
    }
}
static int vk_fdg_is_int(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT:
        case VK_FORMAT_B8G8R8A8_UINT: case VK_FORMAT_B8G8R8A8_SINT: case VK_FORMAT_A8B8G8R8_UINT_PACK32: case VK_FORMAT_A8B8G8R8_SINT_PACK32:
        case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_A2R10G10B10_UINT_PACK32: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
        case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT:
            return 1;
        default: return 0;
    }
}
static int vk_fdg_channels(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_SRGB: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R32_SFLOAT:
            return 1;
        case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_SRGB: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R32G32_SFLOAT:
            return 2;
        default: return 4;
    }
}
/* a side shrunk by `scale` (4 or 8), at most VK_FDG_W (and the atlas's height) */
static void vk_fdg_thumb(uint32_t w, uint32_t h, uint32_t scale, int atlas, uint32_t *tw, uint32_t *th) {
    uint32_t f = scale ? scale : 4, cap = vk_fdg_height[atlas] < VK_FDG_W ? vk_fdg_height[atlas] : VK_FDG_W;
    if ((w + f - 1) / f > cap) f = (w + cap - 1) / cap;
    if ((h + f - 1) / f > cap) { uint32_t g = (h + cap - 1) / cap; if (g > f) f = g; }
    *tw = w / f ? w / f : 1; *th = h / f ? h / f : 1;
}

typedef struct { VkImage src; uint32_t level, layer; int32_t sx, sy; uint32_t sw, sh, tw, th, ay; int atlas; VkFilter filter; VkBuffer dst; VkDeviceSize off; } vk_fdg_copy;

static void vk_fdg_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = ss, .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}
/* the atlases from UNDEFINED to GENERAL (once, after they are made) */
static void vk_fdg_atlas_init(VkCommandBuffer cb, const VkImage atlas[VK_FDG_ATLASES]) {
    VkImageMemoryBarrier2 ib[VK_FDG_ATLASES]; uint32_t n = 0;
    for (int i = 0; i < VK_FDG_ATLASES; i++) if (atlas[i]) ib[n++] = (VkImageMemoryBarrier2){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = atlas[i], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!n) return;
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = n, .pImageMemoryBarriers = ib};
    vkCmdPipelineBarrier2(cb, &di);
}
/* the blits into the atlases and the copies out of them; full: wait for every earlier write (a presented picture) */
static void vk_fdg_record(VkCommandBuffer cb, const VkImage atlas[VK_FDG_ATLASES], const vk_fdg_copy *j, int n, int full) {
    if (n <= 0) return;
    if (full) vk_fdg_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    else vk_fdg_barrier(cb, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    for (int i = 0; i < n; i++) {
        VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, j[i].level, j[i].layer, 1}, .srcOffsets = {{j[i].sx, j[i].sy, 0}, {j[i].sx + (int32_t)j[i].sw, j[i].sy + (int32_t)j[i].sh, 1}},
                         .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, (int32_t)j[i].ay, 0}, {(int32_t)j[i].tw, (int32_t)(j[i].ay + j[i].th), 1}}};
        vkCmdBlitImage(cb, j[i].src, VK_IMAGE_LAYOUT_GENERAL, atlas[j[i].atlas], VK_IMAGE_LAYOUT_GENERAL, 1, &b, j[i].filter);
    }
    vk_fdg_barrier(cb, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    for (int i = 0; i < n; i++) {
        VkBufferImageCopy r = {.bufferOffset = j[i].off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageOffset = {0, (int32_t)j[i].ay, 0}, .imageExtent = {j[i].tw, j[i].th, 1}};
        vkCmdCopyImageToBuffer(cb, atlas[j[i].atlas], VK_IMAGE_LAYOUT_GENERAL, j[i].dst, 1, &r);
    }
    vk_fdg_barrier(cb, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                   VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT);
}
