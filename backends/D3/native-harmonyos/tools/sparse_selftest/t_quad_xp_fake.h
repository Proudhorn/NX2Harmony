/* T13 (SW5 P1b): a fake Vulkan for the host tests of vk_quad_xp.h and vk_draw.c's quad_xp_draw (t_quad_xp.c built with
   -DQX_FAKE, t_quad_xp_walk.c). The entry points the code under test calls are defined here, against <vulkan/vulkan.h>'s
   prototypes, and run at once on host memory:
     - buffers are host arrays (fake_buf); a descriptor write, a dispatch's reads and writes and an indirect draw's reads
       are checked against Vulkan's rules (storage offsets aligned to fake_storage_align, inside the buffer and the bound
       range; indirect offsets and strides multiples of 4, records inside the buffer): a breach is a CHECK failure;
     - vkCmdDispatch runs sw5_quad_xp.comp's arithmetic per invocation on what the set binds, with the pushed constants (the
       arithmetic is the kernel's, word for word; lavapipe holds the real kernel to vk_qx_ref, t_quad_xp.c T13.4);
     - the indexed indirect draws expand their records through the bound index buffer into the list of (instance, vertex)
       the GPU would draw, in its order (draws, then instances, then indices); the non-indexed ones are counted as wrong
       for a quad draw;
     - fake_pass_open (the walker test's render pass) must be 0 at a dispatch (Vulkan: no dispatch inside a pass).
   No libvulkan: the build defines every entry point used. */
#pragma once
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct VkBuffer_T { uint8_t *p; VkDeviceSize size; };
struct VkDescriptorSet_T { VkDescriptorBufferInfo b[2]; int written[2]; };
struct VkPipeline_T { int kernel; };
struct VkPipelineLayout_T { uint32_t push; };
struct VkDescriptorSetLayout_T { uint32_t bindings; };
struct VkShaderModule_T { uint32_t magic; size_t bytes; };
struct VkCommandBuffer_T { int dummy; };

typedef struct { uint32_t instance, vertex; } fake_vtx;
static struct {
    VkDeviceSize storage_align;             /* minStorageBufferOffsetAlignment of the fake device */
    int pass_open;                          /* the walker test's render pass (a dispatch inside one fails) */
    VkPipeline cpipe; VkDescriptorSet cset; uint32_t pc[4]; int pc_set;
    VkBuffer ib; VkDeviceSize ib_off; VkIndexType ib_type;
    fake_vtx *drawn; size_t ndrawn, capdrawn; int too_many;
    unsigned dispatches, invocations, draws_indexed, draws_arrays, rule_breaks, modules, pipes;
    char last_rule[160];
} FK = {.storage_align = 16};
static void fake_rule(const char *what) {
    FK.rule_breaks++;
    if (FK.rule_breaks <= 6) fprintf(stderr, "    fake Vulkan: %s\n", what);
    snprintf(FK.last_rule, sizeof FK.last_rule, "%s", what);
}
static VkBuffer fake_buf(VkDeviceSize size) {
    VkBuffer b = calloc(1, sizeof *b); b->p = calloc(1, size ? size : 1); b->size = size; return b;
}
static void fake_buf_free(VkBuffer b) { if (b) { free(b->p); free(b); } }
static void fake_reset_draws(void) { FK.ndrawn = 0; FK.too_many = 0; FK.draws_indexed = FK.draws_arrays = 0; }
static void fake_emit(uint32_t instance, uint32_t vertex) {
    if (FK.ndrawn >= 4000000) { FK.too_many = 1; return; }
    if (FK.ndrawn == FK.capdrawn) { FK.capdrawn = FK.capdrawn ? 2 * FK.capdrawn : 4096; FK.drawn = realloc(FK.drawn, FK.capdrawn * sizeof *FK.drawn); }
    FK.drawn[FK.ndrawn++] = (fake_vtx){instance, vertex};
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    (void)d; (void)a;
    if (!ci->codeSize || ci->codeSize % 4 || ci->pCode[0] != 0x07230203u) { fake_rule("shader module: not SPIR-V"); return VK_ERROR_INVALID_SHADER_NV; }
    *m = calloc(1, sizeof **m); (*m)->magic = ci->pCode[0]; (*m)->bytes = ci->codeSize; FK.modules++;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { (void)d; (void)a; free(m); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *l) {
    (void)d; (void)a;
    if (ci->bindingCount != 2) fake_rule("set layout: not two bindings");
    for (uint32_t i = 0; i < ci->bindingCount; i++)
        if (ci->pBindings[i].descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || ci->pBindings[i].binding != i || !(ci->pBindings[i].stageFlags & VK_SHADER_STAGE_COMPUTE_BIT))
            fake_rule("set layout: binding not a compute storage buffer");
    *l = calloc(1, sizeof **l); (*l)->bindings = ci->bindingCount;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) { (void)d; (void)a; free(l); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *l) {
    (void)d; (void)a;
    *l = calloc(1, sizeof **l); (*l)->push = ci->pushConstantRangeCount ? ci->pPushConstantRanges[0].size : 0;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) { (void)d; (void)a; free(l); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    (void)d; (void)c; (void)a;
    for (uint32_t i = 0; i < n; i++) {
        if (!ci[i].stage.module || ci[i].stage.module->magic != 0x07230203u || strcmp(ci[i].stage.pName, "main")) fake_rule("compute pipeline: no module / entry point");
        p[i] = calloc(1, sizeof *p[i]); p[i]->kernel = 1; FK.pipes++;
    }
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) {
    (void)d; (void)c;
    if (nc) fake_rule("descriptor copies");
    for (uint32_t i = 0; i < nw; i++) {
        const VkDescriptorBufferInfo *bi = w[i].pBufferInfo;
        if (w[i].descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || w[i].dstBinding > 1 || w[i].descriptorCount != 1 || !bi) { fake_rule("descriptor write: not one storage buffer at binding 0 / 1"); continue; }
        if (bi->offset % FK.storage_align) fake_rule("descriptor write: offset not a multiple of minStorageBufferOffsetAlignment");
        if (!bi->range || bi->offset + bi->range > bi->buffer->size) fake_rule("descriptor write: range outside the buffer");
        w[i].dstSet->b[w[i].dstBinding] = *bi; w[i].dstSet->written[w[i].dstBinding] = 1;
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) { (void)cb; if (bp == VK_PIPELINE_BIND_POINT_COMPUTE) FK.cpipe = p; }
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *s,
                                                    uint32_t nd, const uint32_t *dyn) {
    (void)cb; (void)l; (void)dyn;
    if (bp == VK_PIPELINE_BIND_POINT_COMPUTE) { if (first != 0 || n != 1 || nd) fake_rule("compute sets: not set 0 alone"); FK.cset = s[0]; }
}
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, uint32_t off, uint32_t size, const void *v) {
    (void)cb;
    if (st != VK_SHADER_STAGE_COMPUTE_BIT || off || size != 16 || size > l->push) { fake_rule("push constants: not 16 bytes for the compute stage"); return; }
    memcpy(FK.pc, v, 16); FK.pc_set = 1;
}
static int fake_word(VkBuffer b, VkDeviceSize at, uint32_t *w) {
    if (at % 4 || at + 4 > b->size) return 0;
    memcpy(w, b->p + at, 4); return 1;
}
/* sw5_quad_xp.comp, invocation by invocation: n, stride_w, src_w, quads = pc[0..3] */
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    (void)cb; FK.dispatches++;
    if (FK.pass_open) fake_rule("dispatch inside a render pass");
    if (!FK.cpipe || !FK.cpipe->kernel || !FK.cset || !FK.cset->written[0] || !FK.cset->written[1] || !FK.pc_set) { fake_rule("dispatch without pipeline, set or push constants"); return; }
    if (y != 1 || z != 1) fake_rule("dispatch: y or z not 1");
    const VkDescriptorBufferInfo *s = &FK.cset->b[0], *d = &FK.cset->b[1];
    for (uint64_t i = 0; i < (uint64_t)x * 64; i++) {
        FK.invocations++;
        if (i >= FK.pc[0]) continue;
        uint64_t sw = FK.pc[2] + i * FK.pc[1], dw = 5 * i;
        if ((sw + 4) * 4 > s->range) { fake_rule("kernel reads past its records' range"); return; }
        if ((dw + 5) * 4 > d->range) { fake_rule("kernel writes past its arguments' range"); return; }
        uint32_t r[4]; for (int k = 0; k < 4; k++) (void)fake_word(s->buffer, s->offset + (sw + k) * 4, &r[k]);
        uint32_t q = r[0] / 4u; if (q > FK.pc[3]) q = FK.pc[3];
        uint32_t o[5] = {q * 6u, r[1], 0u, r[2], r[3]};
        memcpy(d->buffer->p + d->offset + dw * 4, o, 20);
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkIndexType t) { (void)cb; FK.ib = b; FK.ib_off = off; FK.ib_type = t; }
static void fake_draw_indexed(VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride) {
    if (off % 4 || (n > 1 && (stride % 4 || stride < 20))) { fake_rule("indexed indirect draw: offset or stride against Vulkan's rules"); return; }
    if (!FK.ib || FK.ib_type != VK_INDEX_TYPE_UINT32) { fake_rule("indexed indirect draw: no 32-bit index buffer bound"); return; }
    for (uint32_t k = 0; k < n; k++) {
        uint32_t c[5]; VkDeviceSize at = off + (VkDeviceSize)k * stride;
        if (at + 20 > b->size) { fake_rule("indexed indirect draw: record outside the buffer"); return; }
        memcpy(c, b->p + at, 20);
        FK.draws_indexed++;
        for (uint32_t inst = 0; inst < c[1]; inst++) for (uint32_t i = 0; i < c[0]; i++) {
            uint32_t ix;
            if (!fake_word(FK.ib, FK.ib_off + ((VkDeviceSize)c[2] + i) * 4, &ix)) { fake_rule("indexed indirect draw: index past the index buffer"); return; }
            fake_emit(c[4] + inst, ix + c[3]);
            if (FK.too_many) return;
        }
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride) { (void)cb; fake_draw_indexed(b, off, n, stride); }
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkBuffer cbuf, VkDeviceSize coff, uint32_t max, uint32_t stride) {
    (void)cb; uint32_t n;
    if (stride % 4 || stride < 20) { fake_rule("indexed indirect count draw: stride"); return; }
    if (!fake_word(cbuf, coff, &n)) { fake_rule("indexed indirect count draw: count outside its buffer"); return; }
    fake_draw_indexed(b, off, n < max ? n : max, stride);
}
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride) { (void)cb; (void)b; (void)off; (void)n; (void)stride; FK.draws_arrays++; }
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkBuffer c, VkDeviceSize co, uint32_t m, uint32_t s) {
    (void)cb; (void)b; (void)off; (void)c; (void)co; (void)m; (void)s; FK.draws_arrays++;
}

/* The quads NVN draws for records {count, instances, first, base instance}: the expected (instance, vertex) list, quads
   past `quads` cut (the shared quad index buffer's size; vk_qx_ref). */
static const uint32_t FAKE_QUAD[6] = {0, 1, 2, 0, 2, 3};
static size_t fake_expect(fake_vtx *out, size_t cap, const uint32_t (*rec)[4], uint32_t n, uint32_t quads) {
    size_t k = 0;
    for (uint32_t d = 0; d < n; d++) {
        uint32_t q = rec[d][0] / 4; if (q > quads) q = quads;
        for (uint32_t inst = 0; inst < rec[d][1]; inst++) for (uint32_t j = 0; j < q; j++) for (int c = 0; c < 6; c++) {
            if (k == cap) return (size_t)-1;
            out[k++] = (fake_vtx){rec[d][3] + inst, rec[d][2] + 4 * j + FAKE_QUAD[c]};
        }
    }
    return k;
}
/* the shared quad index buffer, as vk_draw.c quad_indices builds it (first-vertex split) */
static VkBuffer fake_quad_ib(uint32_t quads) {
    VkBuffer b = fake_buf((VkDeviceSize)quads * 24);
    uint32_t *ix = (uint32_t *)b->p;
    for (uint32_t q = 0; q < quads; q++) for (int c = 0; c < 6; c++) ix[q * 6 + c] = 4 * q + FAKE_QUAD[c];
    return b;
}
