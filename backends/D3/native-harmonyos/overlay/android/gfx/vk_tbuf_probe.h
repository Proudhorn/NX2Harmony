/* Samurai Warriors 5 (P1b review of vk_res.c tbuf_as; docs/review/track-p1b.md): does a float declaration read 32-bit
   integer words bit for bit on this device? tbuf_as gives a shader that declares a float samplerBuffer over R32UI words
   (KTGL's light and decal lists: small indices, ~0 end markers) the R32_SFLOAT view Vulkan's rule asks for. The words
   then come out of OpImageFetch as floats, and Vulkan lets an implementation flush denormals there (every integer below
   0x00800000 is one) and does not promise NaN payloads (~0 is a NaN): only a few instructions (OpLoad, OpStore,
   OpBitcast, ...) must keep them. lavapipe keeps every bit; the Maleoon is not known. vk_res.c vk_tbuf_probe_init runs
   this once after the device is made, through the float views and through the NVN format's integer views: the kernel
   (ohos/shaders/sw5_tbuf_probe.comp, embedded as sw5_tbuf_probe_spv.h) reads VK_TBUF_PROBE_N words (vk_tbuf_fmt.h
   vk_tbuf_probe_word) through a one-channel view of format r1 and a four-channel view of format r4 and writes their bits
   back; the caller judges (vk_tbuf_probe_judge) and picks (vk_tbuf_fview_pick). It measures the plain read only (the
   fetched value straight to floatBitsToUint); a game shader that moves the value through float arithmetic first is not
   covered by any view.
   No runtime state: the host tests (tools/sparse_selftest/t_tbuf_fmt.c, T14.6) run it on lavapipe. The includer brings
   <vulkan/vulkan.h> and vk_tbuf_fmt.h. */
#pragma once
#include <stdint.h>
#include <string.h>
#include "sw5_tbuf_probe_spv.h"

typedef struct {   /* what vk_tbuf_probe_run makes; destroyed in reverse by vk_tbuf_probe_free */
    VkBuffer src, dst; VkDeviceMemory src_mem, dst_mem; VkBufferView v1, v4;
    VkShaderModule sm; VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; VkDescriptorPool dp;
    VkCommandPool cp; VkFence fence;
} vk_tbuf_probe_objs;
static inline void vk_tbuf_probe_free(VkDevice dev, vk_tbuf_probe_objs *o) {
    if (o->fence) vkDestroyFence(dev, o->fence, NULL);
    if (o->cp) vkDestroyCommandPool(dev, o->cp, NULL);
    if (o->dp) vkDestroyDescriptorPool(dev, o->dp, NULL);
    if (o->pipe) vkDestroyPipeline(dev, o->pipe, NULL);
    if (o->pl) vkDestroyPipelineLayout(dev, o->pl, NULL);
    if (o->dsl) vkDestroyDescriptorSetLayout(dev, o->dsl, NULL);
    if (o->sm) vkDestroyShaderModule(dev, o->sm, NULL);
    if (o->v4) vkDestroyBufferView(dev, o->v4, NULL);
    if (o->v1) vkDestroyBufferView(dev, o->v1, NULL);
    if (o->dst) vkDestroyBuffer(dev, o->dst, NULL);
    if (o->src) vkDestroyBuffer(dev, o->src, NULL);
    if (o->dst_mem) vkFreeMemory(dev, o->dst_mem, NULL);
    if (o->src_mem) vkFreeMemory(dev, o->src_mem, NULL);
    memset(o, 0, sizeof *o);
}
/* a host-visible, coherent buffer of size bytes, mapped at *map */
static inline int vk_tbuf_probe_buf(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, VkDeviceSize size, VkBufferUsageFlags use,
                                    VkBuffer *b, VkDeviceMemory *m, void **map) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    if (vkCreateBuffer(dev, &bi, NULL, b)) { *b = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, *b, &r);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t t = UINT32_MAX;
    for (uint32_t i = 0; i < mp->memoryTypeCount && t == UINT32_MAX; i++) if ((r.memoryTypeBits >> i & 1) && (mp->memoryTypes[i].propertyFlags & want) == want) t = i;
    if (t == UINT32_MAX) return 0;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = t};
    if (vkAllocateMemory(dev, &ai, NULL, m)) { *m = VK_NULL_HANDLE; return 0; }
    return !vkBindBufferMemory(dev, *b, *m, 0) && !vkMapMemory(dev, *m, 0, size, 0, map);
}
/* Reads the words through views of formats r1 (one channel) and r4 (four channels) of the same buffer and writes what came
   back into out (2 * VK_TBUF_PROBE_N words: the one-channel view's, then the four-channel view's). Returns NULL when it
   ran, else what failed (everything made is destroyed; after a timeout it is left alive, the GPU may still use it). */
static inline const char *vk_tbuf_probe_run(VkDevice dev, VkQueue queue, uint32_t qfam, const VkPhysicalDeviceMemoryProperties *mp,
                                            VkFormat r1, VkFormat r4, uint32_t out[2 * VK_TBUF_PROBE_N]) {
    enum { N = VK_TBUF_PROBE_N };
    vk_tbuf_probe_objs o; memset(&o, 0, sizeof o);
    const char *why = NULL; void *sp = NULL, *dp = NULL;
#define TP_FAIL(w) do { why = (w); goto done; } while (0)
    if (!vk_tbuf_probe_buf(dev, mp, N * 4, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT, &o.src, &o.src_mem, &sp)) TP_FAIL("the words' buffer");
    if (!vk_tbuf_probe_buf(dev, mp, 2 * N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &o.dst, &o.dst_mem, &dp)) TP_FAIL("the result buffer");
    for (uint32_t i = 0; i < N; i++) ((uint32_t *)sp)[i] = vk_tbuf_probe_word(i);
    memset(dp, 0xcd, 2 * N * 4);
    VkBufferViewCreateInfo vi = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = o.src, .format = r1, .range = N * 4};
    if (vkCreateBufferView(dev, &vi, NULL, &o.v1)) { o.v1 = VK_NULL_HANDLE; TP_FAIL("the one-channel view"); }
    vi.format = r4;
    if (vkCreateBufferView(dev, &vi, NULL, &o.v4)) { o.v4 = VK_NULL_HANDLE; TP_FAIL("the four-channel view"); }
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof sw5_tbuf_probe_spv, .pCode = sw5_tbuf_probe_spv};
    if (vkCreateShaderModule(dev, &si, NULL, &o.sm)) { o.sm = VK_NULL_HANDLE; TP_FAIL("the kernel's module"); }
    VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {1, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb};
    if (vkCreateDescriptorSetLayout(dev, &li, NULL, &o.dsl)) { o.dsl = VK_NULL_HANDLE; TP_FAIL("the set layout"); }
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &o.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr};
    if (vkCreatePipelineLayout(dev, &pli, NULL, &o.pl)) { o.pl = VK_NULL_HANDLE; TP_FAIL("the pipeline layout"); }
    VkComputePipelineCreateInfo pci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = o.sm, .pName = "main"}, .layout = o.pl};
    if (vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pci, NULL, &o.pipe)) { o.pipe = VK_NULL_HANDLE; TP_FAIL("the pipeline"); }
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = ps};
    if (vkCreateDescriptorPool(dev, &dpi, NULL, &o.dp)) { o.dp = VK_NULL_HANDLE; TP_FAIL("the descriptor pool"); }
    VkDescriptorSet ds;
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = o.dp, .descriptorSetCount = 1, .pSetLayouts = &o.dsl};
    if (vkAllocateDescriptorSets(dev, &dai, &ds)) TP_FAIL("the descriptor set");
    VkDescriptorBufferInfo ob = {o.dst, 0, 2 * N * 4};
    VkWriteDescriptorSet wr[3] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, .pTexelBufferView = &o.v1},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, .pTexelBufferView = &o.v4},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &ob}};
    vkUpdateDescriptorSets(dev, 3, wr, 0, NULL);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = qfam};
    if (vkCreateCommandPool(dev, &cpi, NULL, &o.cp)) { o.cp = VK_NULL_HANDLE; TP_FAIL("the command pool"); }
    VkCommandBuffer cb;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = o.cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (vkAllocateCommandBuffers(dev, &cai, &cb)) TP_FAIL("the command buffer");
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateFence(dev, &fci, NULL, &o.fence)) { o.fence = VK_NULL_HANDLE; TP_FAIL("the fence"); }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkBeginCommandBuffer(cb, &bi)) TP_FAIL("vkBeginCommandBuffer");
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, o.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, o.pl, 0, 1, &ds, 0, NULL);
    uint32_t n = N; vkCmdPushConstants(cb, o.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &n);
    vkCmdDispatch(cb, (N + 63) / 64, 1, 1);
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &dep);
    if (vkEndCommandBuffer(cb)) TP_FAIL("vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cb};
    VkSubmitInfo2 sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &cbi};
    if (vkQueueSubmit2(queue, 1, &sub, o.fence)) TP_FAIL("vkQueueSubmit2");
    VkResult w = vkWaitForFences(dev, 1, &o.fence, VK_TRUE, 5000000000ull);
    if (w == VK_TIMEOUT) return "the GPU did not finish within 5 s (its objects are left alive)";
    if (w) TP_FAIL("vkWaitForFences");
    memcpy(out, dp, 2 * N * 4);
done:
#undef TP_FAIL
    vk_tbuf_probe_free(dev, &o);
    return why;
}
