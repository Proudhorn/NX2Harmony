/* Samurai Warriors 5 (docs/DESIGN-SW5.md 5.14, P1b): NVN's DrawArraysIndirect / MultiDrawArraysIndirectCount of QUADS,
   expanded on the GPU before their draw. KTGL draws its GPU-driven effects that way: compute kernels write the records
   {count, instances, first, base instance} earlier in the frame (Hyrule Warriors: Age of Calamity, the same engine:
   nxnative docs/reference/rendering.md "Indirect draws and dispatches read by the GPU", AOC README.md:52), so the CPU
   cannot expand them when the draw is recorded, and Vulkan has no quad primitive. A compute pass converts each record
   into a VkDrawIndexedIndirectCommand {min(count / 4, quads) * 6, instances, 0, first, base instance} that indexes the
   shared quad index buffer (vk_draw.c quad_indices, the direct quad draw's) with the first vertex as the vertex offset,
   and the draw becomes vkCmdDrawIndexedIndirect[Count] of those (vk_mdi.h vk_mdi_emit; nxnative's ixc_run / ixc_arrays
   do the same for Metal). The kernel: native-harmonyos/ohos/shaders/sw5_quad_xp.comp, embedded as sw5_quad_xp_spv.h
   (shaders/spv_header.py).

   No runtime state here, as vk_mdi.h: vk_draw.c quad_xp_draw resolves the records (mdi_buffers: the records' buffer,
   stride, how many, the count), takes the arguments' room from the submission's transient arena and a descriptor set
   from the submission's pools, ends the pass (a dispatch cannot run inside one) and records with these functions; the
   host tests (tools/sparse_selftest/t_quad_xp.c) run vk_qx_plan / vk_qx_record against a fake Vulkan and on lavapipe.
   The includer brings <vulkan/vulkan.h> and vk_mdi.h (the backend through vk_int.h). */
#pragma once
#include <stdint.h>
#include <string.h>
#include "sw5_quad_xp_spv.h"

enum { VK_QX_LOCAL = 64,            /* the kernel's local_size_x */
       VK_QX_ARGS = 20,             /* bytes of one VkDrawIndexedIndirectCommand */
       VK_QX_RECORD = 16 };         /* bytes of one NVN DrawArraysIndirect record (VkDrawIndirectCommand) */
typedef struct { uint32_t n, stride_w, src_w, quads; } vk_qx_push;   /* the kernel's push constants (sw5_quad_xp.comp P) */
/* The CPU's expansion of one record (the reference the tests hold the kernel to; the kernel's words): quads is what the
   shared quad index buffer holds. */
static inline void vk_qx_ref(const uint32_t rec[4], uint32_t quads, uint32_t out[5]) {
    uint32_t q = rec[0] / 4u; if (q > quads) q = quads;
    out[0] = q * 6u; out[1] = rec[1]; out[2] = 0; out[3] = rec[2]; out[4] = rec[3];
}
/* why a conversion is not made (vk_qx_job.why) */
enum { VK_QX_OK, VK_QX_EMPTY, VK_QX_STRIDE, VK_QX_ALIGN, VK_QX_RANGE, VK_QX_WHY_N };
static inline const char *vk_qx_why(int why) {
    switch (why) {
        case VK_QX_OK: return "ok";
        case VK_QX_EMPTY: return "no record to convert";
        case VK_QX_STRIDE: return "records not 4-byte strided or shorter than a record";
        case VK_QX_ALIGN: return "records or arguments not 4-byte aligned, or arguments off the storage alignment";
        case VK_QX_RANGE: return "records reach past maxStorageBufferRange";
        default: return "?";
    }
}
/* One conversion: the descriptors of the kernel's two buffers, its push constants and groups, and the draw it makes. */
typedef struct {
    VkDescriptorBufferInfo src, dst;   /* binding 0: the records (from an offset aligned for storage); binding 1: the arguments */
    vk_qx_push push;
    uint32_t groups;                   /* workgroups of VK_QX_LOCAL invocations */
    vk_mdi_cmd draw;                   /* the indexed draw of the arguments (vk_mdi_emit, with the quad index buffer bound) */
    int why;                           /* VK_QX_OK, or why nothing is converted */
} vk_qx_job;
/* a: the arrays draw as vk_draw.c mdi_buffers planned it (records, records_offset, stride, draws: the records that may be
   drawn; count: the GPU's count, or none). args / args_offset: n * VK_QX_ARGS bytes for the arguments, the offset a
   multiple of storage_align (the caller allocates it so). quads: what the shared quad index buffer holds. storage_align:
   minStorageBufferOffsetAlignment; max_range: maxStorageBufferRange. The draw keeps a's count, its record count and the
   device's multiDrawIndirect; its records are the arguments, VK_QX_ARGS apart. */
static inline vk_qx_job vk_qx_plan(const vk_mdi_cmd *a, VkBuffer args, VkDeviceSize args_offset, uint32_t quads,
                                   VkDeviceSize storage_align, uint64_t max_range) {
    vk_qx_job j; memset(&j, 0, sizeof j);
    if (!a->records || !a->draws) { j.why = VK_QX_EMPTY; return j; }
    uint32_t n = a->draws, stride = a->draws > 1 ? a->stride : VK_QX_RECORD;
    if (stride < VK_QX_RECORD || stride % 4) { j.why = VK_QX_STRIDE; return j; }
    if (!storage_align) storage_align = 1;
    if (a->records_offset % 4 || args_offset % storage_align || args_offset % 4) { j.why = VK_QX_ALIGN; return j; }
    VkDeviceSize base = a->records_offset / storage_align * storage_align, lead = a->records_offset - base;
    uint64_t bytes = (uint64_t)stride * (n - 1) + VK_QX_RECORD, range = lead + bytes;
    if (range > max_range || (uint64_t)n * VK_QX_ARGS > max_range || (lead + (uint64_t)stride * (n - 1)) / 4 + 4 > UINT32_MAX) { j.why = VK_QX_RANGE; return j; }
    j.src = (VkDescriptorBufferInfo){a->records, base, range};
    j.dst = (VkDescriptorBufferInfo){args, args_offset, (VkDeviceSize)n * VK_QX_ARGS};
    j.push = (vk_qx_push){n, stride / 4, (uint32_t)(lead / 4), quads};
    j.groups = (n + VK_QX_LOCAL - 1) / VK_QX_LOCAL;
    j.draw = *a;
    j.draw.records = args; j.draw.records_offset = args_offset; j.draw.stride = VK_QX_ARGS; j.draw.indexed = 1;
    return j;
}
/* The kernel's pipeline: two storage buffers in set 0, 16 bytes of push constants. Returns 0 on any failure (nothing
   left created). */
typedef struct { VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkPipeline pipe; } vk_qx_pipe;
static inline int vk_qx_pipe_make(VkDevice dev, vk_qx_pipe *p) {
    memset(p, 0, sizeof *p);
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof sw5_quad_xp_spv, .pCode = sw5_quad_xp_spv};
    VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &si, NULL, &sm)) return 0;
    VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = lb};
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(vk_qx_push)};
    int ok = !vkCreateDescriptorSetLayout(dev, &li, NULL, &p->dsl);
    if (ok) {
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &p->dsl,
                                          .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr};
        ok = !vkCreatePipelineLayout(dev, &pli, NULL, &p->layout);
    }
    if (ok) {
        VkComputePipelineCreateInfo pci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"},
            .layout = p->layout};
        ok = !vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pci, NULL, &p->pipe);
    }
    vkDestroyShaderModule(dev, sm, NULL);
    if (!ok) {
        if (p->layout) vkDestroyPipelineLayout(dev, p->layout, NULL);
        if (p->dsl) vkDestroyDescriptorSetLayout(dev, p->dsl, NULL);
        memset(p, 0, sizeof *p);
    }
    return ok;
}
/* Records one conversion into cb: the set's two buffers, the pipeline, the push constants and the dispatch. Barriers are
   the caller's (before: the records' writers; after: the arguments are read as indirect commands). ds: a set of p->dsl
   that no pending command buffer uses. Binds a compute pipeline and set 0 of the compute bind point. */
static inline void vk_qx_record(VkCommandBuffer cb, VkDevice dev, const vk_qx_pipe *p, VkDescriptorSet ds, const vk_qx_job *j) {
    if (j->why || !j->push.n) return;
    VkWriteDescriptorSet wr[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &j->src},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &j->dst}};
    vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &ds, 0, NULL);
    vkCmdPushConstants(cb, p->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof j->push, &j->push);
    vkCmdDispatch(cb, j->groups, 1, 1);
}
