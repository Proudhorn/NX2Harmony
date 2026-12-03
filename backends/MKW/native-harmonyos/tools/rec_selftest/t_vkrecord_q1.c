/* P6 Q1 host test (docs/design/P6-perf-plan.md 9.1.5, 10.2 line Q1): the overlay's own vk_record.c, built for Mario Kart
   World with TOTK_VK_TESTS, driven the way vk_draw.c drives it, over a fake Vulkan that keeps every command buffer,
   descriptor set and push as data, and a "GPU" that executes each sealed slot and checks every draw's effective state
   (pipeline, every dynamic state, the descriptors each used set holds or was pushed with, bindless set, vertex and index
   bindings, draw parameters; draws and events once each and in stream order; no set used after its pool was reset; no
   secondary re-recorded before it ran) against what the walk asked for, resolved independently here.

   Why not the upstream test_vkrecord.c / test_vkrecord_spans.c: they run vkdrawtest, i.e. the whole backend on lavapipe,
   and the overlay's nvn_vk.c / vk_res.c do not build for Linux (OHOS native buffers at nvn_vk.c:1506-1536, the ETC2
   encoder at vk_res.c:1127, ...). This file links vk_record.c alone; everything else it calls is a stub below.

   One process is one run (its configuration from the environment, as the recorder reads it once):
       t_vkrecord_q1 <trace-out>
   TOTK_VK_REC_* as on the device, plus Q1_FRAMES (default 310: one [rec-verify] line at frame 300), Q1_SEED (the walk),
   Q1_ASYNC=1 (assembly, execution and retirement on a submit thread: the walker records the next slot meanwhile),
   Q1_JITTER=1 (random yields and sleeps in the fake command recording), Q1_DELAY=<us> (vk_record_test_delay: a random
   delay before each worker batch). It prints one "q1-run:" line and exits 0 when the GPU found nothing wrong. The trace is
   one digest per slot of every executed draw's effective state: equal traces across configurations, equal recording.
   run.py builds it (plain, ASan+UBSan, TSan) and runs the matrix.

   P6 C9 (docs/design/P6-C9-bind-worker.md 6.1), Q1_C9=1: the C9 world. Uniform bindings and sampler ids are walked as
   intents and resolved by a model of vk_draw.c's walker at the freeze ("truth"): a game submission's snapshot copies
   (a new generation every 1-4 slots, some dead when copied, some dying later), an inline-update log (ranges a binding
   overlapping gets a private copy), pools backed lazily (only the live lookup finds them until a span change adds them),
   unaligned addresses (copied), and a sampler registry (re-registered legally at quiet points; with Q1_C9_ILLEGAL=1 also
   while slots are in flight, which the C9 checks must report). With TOTK_VK_REC_BIND_WORKER=1 the walk leaves raw values
   where vk_draw_c9.inc would (clean, aligned uniforms the draw's frozen spans resolve; sampler ids) and the workers resolve
   them through vk_record.c's rec_resolve against the snapshot index vk_record.c copies through the fake nvn_vk.c side below
   and the frozen spans (no live lookup on a worker); without it the walk binds the truth itself. Either way the GPU must
   see the truth: traces of both equal. VERIFY bit 16: the walk writes the truth of every raw value into the oracle.
   Q1_C9_CHURN=1: a thread keeps re-registering sampler ids the walk never uses (the registry epoch moves under the
   workers). Faults (TOTK_VK_REC_TEST_INJECT): c9samp (a cached sampler hit ignores the epoch, in vk_samp_peek below),
   c9clean[:K] (the walk's clean test misses a logged update once), c9frozen[:K] (the walk defers a uniform of a lazily
   backed pool the frozen spans do not hold yet, once); c9snap and c9reuse are vk_record.c's own.

   P8 R7 (docs/design/p8-third/R7.md 6.1 item 2): Q1_R7_WALK=1 adds partial changes to the walk (a stage keeps its last
   values but for 1-2 elements). Q1_R7=1: a stage that is not handed over whole takes the elements of its unchanged texture /
   sampler bindings from the same pipeline's last fill of this chunk, through vk_record_committed (vk_r7_rules.h
   vk_r7_apply; C9 bits as the walk would set them), the others as before; =2 (and =1 while VERIFY bit 16 has an oracle):
   fills everything and compares those elements with the committed range instead. Every 37th try also asks for ranges that
   must be refused (the previous chunk's, the stage's own beyond the draw's mark, an aborted draw's). Q1_R7_NOCHUNK=1: the
   walk skips its own chunk check (the recorder's must refuse the stale sources); Q1_R7_BUG=1: the walk copies one changed
   element too (the GPU must see it); Q1_R7_BITS0=1: a copy carries no C9 bits (vk_r7_bits as if it gave 0: the workers
   take a raw sampler id for a resolved one, the GPU must see it); TOTK_VK_REC_TEST_INJECT=r7stale is vk_record.c's own (no
   id or mark checked).

   P8 R11a (docs/design/p8-third/R11.md 13.4), Q1_DRAINED=1 with Q1_ASYNC=1: nvn_vk.c's TOTK_VK_REC_JOIN=drained. After each
   slot's handoff the walker joins by vk_record_drained (drained_join below): then no chunk may be queued or taken and none
   of the slot's chunks unpublished, while the slot itself may not be queued yet (counted: the path R11a opens). The submit
   thread checks at its "QueueSubmit" that slots come in seal order (every run). Q1_SUBMIT_DELAY=<us>: a random pause of the
   submit thread after it takes a slot (the phone's slow QueueSubmit and wake-up). Negative controls: Q1_DRAINED_REUSE=<k>
   (the walker reuses the k-th slot's recorder slot while that slot is drained and not queued: vk_record.c's lease guard or
   the GPU must see it; with Q1_DRAINED_REUSE_EMPTY=1 the second walk records nothing, so no context and no lease guard is
   touched and the GPU sees the first walk's lost work) and
   Q1_DRAINED_M1READ=1 (the slot's assembly read right after its drain, R11.md D18: a race TSan must report). */
#include "vk_record.h"
#include "vk_record_snaps.h"
#include "vk_c9_rules.h"
#include "vk_r7_rules.h"
#include <sched.h>
#include <time.h>
#include <unistd.h>

/* ---------- utilities ---------- */
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
uint64_t host_now_ns(void) { return now_ns(); }
static uint64_t g_rng = 0x9e3779b97f4a7c15ull;   /* the walk only: the same draws for a seed, whatever the threads do */
static uint64_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return g_rng; }
static uint32_t rn(uint32_t n) { return (uint32_t)(rnd() % n); }
static int g_jitter;
static __thread uint64_t t_rng;
static void shake(void) {
    if (!g_jitter) return;
    if (!t_rng) t_rng = (uint64_t)(uintptr_t)&t_rng * 0x9e3779b97f4a7c15ull | 1;
    t_rng ^= t_rng << 13; t_rng ^= t_rng >> 7; t_rng ^= t_rng << 17;
    if (!(t_rng & 63)) sched_yield();
    if ((t_rng & 4095) == 1) { struct timespec d = {0, 50000}; nanosleep(&d, NULL); }
}
static uint64_t mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); h *= 0xff51afd7ed558ccdull; return h ^ (h >> 32); }
static _Atomic uint64_t g_fail;
#define FAIL(...) do { if (atomic_fetch_add(&g_fail, 1) < 25) { fprintf(stderr, "ORACLE: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* ---------- fake Vulkan objects ---------- */
#define ZERO_ID 0x5a45524full   /* any zero buffer a recorder context made */
struct VkDevice_T { int unused; };
struct VkBuffer_T { uint32_t id; int zero; };
struct VkDeviceMemory_T { void *bytes; };
struct VkCommandPool_T { int unused; };
typedef struct { uint32_t binding, element, type; uint64_t v[3]; } fent;   /* one descriptor as the GPU sees it */
struct VkDescriptorSet_T { struct VkDescriptorPool_T *pool; uint64_t gen; uint32_t id; fent *ent; uint32_t nent, cap; };
struct VkDescriptorPool_T { uint32_t max, used, nobj, capobj; struct VkDescriptorSet_T **obj; };
struct VkDescriptorUpdateTemplate_T { VkDescriptorUpdateTemplateEntry *e; uint32_t n; int push; };
static _Atomic uint32_t g_ids = 1000;
static uint64_t cbuf(VkBuffer b) { return !b ? 0 : b->zero ? ZERO_ID : b->id; }
static fent canon(uint32_t binding, uint32_t element, VkDescriptorType type, const void *src) {
    fent e = {binding, element, (uint32_t)type, {0, 0, 0}};
    switch (type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
        const VkDescriptorBufferInfo *b = src; e.v[0] = cbuf(b->buffer); e.v[1] = b->offset; e.v[2] = b->range; break; }
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {
        const VkBufferView *t = src; e.v[0] = (uint64_t)(uintptr_t)*t; break; }
    case VK_DESCRIPTOR_TYPE_SAMPLER: { const VkDescriptorImageInfo *i = src; e.v[1] = (uint64_t)(uintptr_t)i->sampler; break; }
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: {
        const VkDescriptorImageInfo *i = src; e.v[0] = (uint64_t)(uintptr_t)i->imageView; e.v[2] = i->imageLayout; break; }
    default: { const VkDescriptorImageInfo *i = src;
        e.v[0] = (uint64_t)(uintptr_t)i->imageView; e.v[1] = (uint64_t)(uintptr_t)i->sampler; e.v[2] = i->imageLayout; break; }
    }
    return e;
}
static void fent_sort(fent *e, uint32_t n) {
    for (uint32_t i = 1; i < n; i++) for (uint32_t k = i; k && (e[k - 1].binding > e[k].binding ||
         (e[k - 1].binding == e[k].binding && e[k - 1].element > e[k].element)); k--) { fent t = e[k]; e[k] = e[k - 1]; e[k - 1] = t; }
}
static int fent_same(const fent *a, uint32_t na, const fent *b, uint32_t nb) {
    if (na != nb || na > 64) return 0;
    fent x[64], y[64]; memcpy(x, a, na * sizeof *x); memcpy(y, b, nb * sizeof *y); fent_sort(x, na); fent_sort(y, nb);
    for (uint32_t i = 0; i < na; i++)
        if (x[i].binding != y[i].binding || x[i].element != y[i].element || x[i].type != y[i].type ||
            x[i].v[0] != y[i].v[0] || x[i].v[1] != y[i].v[1] || x[i].v[2] != y[i].v[2]) return 0;
    return 1;
}
static uint64_t fent_digest(uint64_t h, const fent *a, uint32_t n) {
    fent x[64]; if (n > 64) n = 64; memcpy(x, a, n * sizeof *x); fent_sort(x, n);
    for (uint32_t i = 0; i < n; i++) h = mix(mix(mix(mix(h, (uint64_t)x[i].binding << 32 | x[i].element), x[i].type), mix(x[i].v[0], x[i].v[1])), x[i].v[2]);
    return h;
}
static void set_put(struct VkDescriptorSet_T *s, fent e) {
    for (uint32_t i = 0; i < s->nent; i++) if (s->ent[i].binding == e.binding && s->ent[i].element == e.element) { s->ent[i] = e; return; }
    if (s->nent == s->cap) { s->cap = s->cap ? s->cap * 2 : 8; s->ent = realloc(s->ent, s->cap * sizeof *s->ent); }
    s->ent[s->nent++] = e;
}
static uint32_t decode(const struct VkDescriptorUpdateTemplate_T *t, const void *data, fent *out, uint32_t cap) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < t->n; i++) for (uint32_t k = 0; k < t->e[i].descriptorCount && n < cap; k++)
        out[n++] = canon(t->e[i].dstBinding, t->e[i].dstArrayElement + k, t->e[i].descriptorType,
                         (const uint8_t *)data + t->e[i].offset + k * t->e[i].stride);
    return n;
}

/* ---------- fake command buffers ---------- */
enum { C_PIPE = 1, C_SETS, C_PUSH, C_DYN, C_LINE, C_VB, C_IB, C_DRAW, C_DRAW_IDX, C_DRAW_IDX_IND, C_DRAW_IND, C_CLEAR, C_TS,
       C_EXEC, C_BEGIN_RENDERING, C_END_RENDERING, C_QUERY };
enum { D_VP, D_SC, D_BIAS_EN, D_BIAS, D_BLEND, D_CMASK_F, D_CMASK_B, D_WMASK_F, D_WMASK_B, D_REF_F, D_REF_B, D_CULL, D_FRONT,
       D_TOPO, D_DT, D_DW, D_DC, D_ST, D_SOP_F, D_SOP_B, D_RESTART, D_N };
typedef struct { uint64_t b, o, s, st; } vbe;
typedef struct cmd {
    uint8_t op;
    union {
        VkPipeline pipe;
        struct { VkPipelineLayout layout; uint32_t first, count; struct VkDescriptorSet_T *set[4]; uint64_t gen[4]; } sets;
        struct { VkPipelineLayout layout; uint32_t set, n; fent *ent; } push;
        struct { uint8_t bit; union { VkViewport vp; VkRect2D sc; float f[4]; uint32_t u[4]; } v; } dyn;
        struct { uint32_t first, count; vbe *v; } vb;
        struct { uint64_t b, o; uint32_t t; } ib;
        struct { uint32_t a, b, c, e; int32_t d; } draw;
        struct { uint64_t b, o; uint32_t n, stride; } ind;
        uint32_t serial;
        struct { uint32_t n; struct VkCommandBuffer_T **cb; uint64_t *serial; } exec;
        struct { uint32_t ncolor; VkFormat color[8], depth, stencil; } rendering;
    };
} cmd;
enum { CB_INITIAL, CB_RECORDING, CB_EXECUTABLE };
struct VkCommandBuffer_T {
    uint32_t magic; int level, state; uint64_t serial;
    cmd *c; size_t n, cap;
    uint32_t ncolor; VkFormat color[8], depth, stencil;   /* a secondary's inherited rendering formats */
};
#define CB_MAGIC 0xcb0cb0u
static _Atomic int g_recording, g_recording_max;
static _Atomic uint64_t g_pushes, g_push_overlaps; static _Atomic int g_push_now;
static void cmds_clear(VkCommandBuffer cb) {
    for (size_t i = 0; i < cb->n; i++) {
        cmd *c = &cb->c[i];
        if (c->op == C_PUSH) free(c->push.ent);
        else if (c->op == C_VB) free(c->vb.v);
        else if (c->op == C_EXEC) { free(c->exec.cb); free(c->exec.serial); }
    }
    cb->n = 0;
}
static cmd *put(VkCommandBuffer cb, uint8_t op) {
    if (!cb || cb->magic != CB_MAGIC) { FAIL("command into a freed or bogus command buffer"); abort(); }
    if (cb->state != CB_RECORDING) FAIL("command %u into a command buffer that is not recording", op);
    if (cb->n == cb->cap) { cb->cap = cb->cap ? cb->cap * 2 : 64; cb->c = realloc(cb->c, cb->cap * sizeof *cb->c); }
    cmd *c = &cb->c[cb->n++]; memset(c, 0, sizeof *c); c->op = op;
    shake();
    return c;
}
static VkResult f_AllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out) {
    for (uint32_t i = 0; i < ai->commandBufferCount; i++) {
        out[i] = calloc(1, sizeof *out[i]); out[i]->magic = CB_MAGIC; out[i]->level = ai->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    }
    return VK_SUCCESS;
}
static void f_FreeCommandBuffers(VkDevice d, VkCommandPool p, uint32_t n, const VkCommandBuffer *cb) {
    for (uint32_t i = 0; i < n; i++) if (cb[i]) { cmds_clear(cb[i]); free(cb[i]->c); cb[i]->magic = 0; free(cb[i]); }
}
static VkResult f_BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    if (cb->state == CB_RECORDING) FAIL("vkBeginCommandBuffer on a recording command buffer");
    cmds_clear(cb); cb->serial++; cb->state = CB_RECORDING;
    if (cb->level) {
        int now = atomic_fetch_add(&g_recording, 1) + 1, max = atomic_load(&g_recording_max);
        while (now > max && !atomic_compare_exchange_weak(&g_recording_max, &max, now)) {}
        const VkCommandBufferInheritanceRenderingInfo *ri = bi->pInheritanceInfo ? bi->pInheritanceInfo->pNext : NULL;
        if (!ri || !(bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT)) FAIL("secondary begun without render-pass continuation");
        else {
            cb->ncolor = ri->colorAttachmentCount; memset(cb->color, 0, sizeof cb->color);
            if (ri->colorAttachmentCount <= 8) memcpy(cb->color, ri->pColorAttachmentFormats, ri->colorAttachmentCount * sizeof *cb->color);
            cb->depth = ri->depthAttachmentFormat; cb->stencil = ri->stencilAttachmentFormat;
        }
    }
    shake();
    return VK_SUCCESS;
}
static VkResult f_EndCommandBuffer(VkCommandBuffer cb) {
    if (cb->state != CB_RECORDING) FAIL("vkEndCommandBuffer on a command buffer that is not recording");
    cb->state = CB_EXECUTABLE;
    if (cb->level) atomic_fetch_sub(&g_recording, 1);
    return VK_SUCCESS;
}
static VkResult f_ResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags f) { cmds_clear(cb); cb->state = CB_INITIAL; return VK_SUCCESS; }
static VkResult f_CreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkCommandPool *out) {
    *out = calloc(1, sizeof **out); return VK_SUCCESS;
}
static void f_TrimCommandPool(VkDevice d, VkCommandPool p, VkCommandPoolTrimFlags f) {}
static VkResult f_CreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *out) {
    *out = calloc(1, sizeof **out); (*out)->max = ci->maxSets; return VK_SUCCESS;
}
static void f_DestroyDescriptorPool(VkDevice d, VkDescriptorPool p, const VkAllocationCallbacks *a) {
    if (!p) return;
    for (uint32_t i = 0; i < p->nobj; i++) { free(p->obj[i]->ent); free(p->obj[i]); }
    free(p->obj); free(p);
}
static VkResult f_ResetDescriptorPool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) {
    for (uint32_t i = 0; i < p->nobj; i++) { p->obj[i]->gen++; p->obj[i]->nent = 0; }   /* the same objects come back: a stale bind shows */
    p->used = 0; return VK_SUCCESS;
}
static VkResult f_AllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {
    VkDescriptorPool p = ai->descriptorPool;
    if (p->used + ai->descriptorSetCount > p->max) return VK_ERROR_OUT_OF_POOL_MEMORY;
    for (uint32_t i = 0; i < ai->descriptorSetCount; i++) {
        struct VkDescriptorSet_T *s;
        if (p->used < p->nobj) s = p->obj[p->used];
        else {
            if (p->nobj == p->capobj) { p->capobj = p->capobj ? p->capobj * 2 : 64; p->obj = realloc(p->obj, p->capobj * sizeof *p->obj); }
            s = p->obj[p->nobj++] = calloc(1, sizeof *s); s->pool = p;
        }
        p->used++; s->nent = 0; s->gen++; out[i] = s;
    }
    return VK_SUCCESS;
}
static VkResult f_CreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *out) {
    *out = (VkDescriptorSetLayout)calloc(1, 16); return VK_SUCCESS;
}
static void f_DestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) { free((void *)l); }
static VkResult f_CreateDescriptorUpdateTemplate(VkDevice d, const VkDescriptorUpdateTemplateCreateInfo *ci, const VkAllocationCallbacks *a,
                                                 VkDescriptorUpdateTemplate *out) {
    struct VkDescriptorUpdateTemplate_T *t = calloc(1, sizeof *t);
    t->n = ci->descriptorUpdateEntryCount; t->e = malloc(t->n * sizeof *t->e); memcpy(t->e, ci->pDescriptorUpdateEntries, t->n * sizeof *t->e);
    t->push = ci->templateType == VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR;
    *out = t; return VK_SUCCESS;
}
static void f_UpdateDescriptorSetWithTemplate(VkDevice d, VkDescriptorSet s, VkDescriptorUpdateTemplate t, const void *data) {
    if (t->push) FAIL("a push template writes a set");
    fent e[64]; uint32_t n = decode(t, data, e, 64);
    for (uint32_t i = 0; i < n; i++) set_put(s, e[i]);
    shake();
}
static void f_CmdPushTemplate(VkCommandBuffer cb, VkDescriptorUpdateTemplate t, VkPipelineLayout layout, uint32_t set, const void *data) {
    atomic_fetch_add(&g_pushes, 1);
    if (atomic_fetch_add(&g_push_now, 1)) atomic_fetch_add(&g_push_overlaps, 1);   /* another thread is inside a push */
    if (!t->push) FAIL("a set template pushed");
    cmd *c = put(cb, C_PUSH);
    c->push.layout = layout; c->push.set = set; c->push.ent = malloc(64 * sizeof *c->push.ent);
    c->push.n = decode(t, data, c->push.ent, 64);
    for (volatile int spin = 0; spin < 200; spin++) {}   /* widen the window the lock has to close */
    atomic_fetch_sub(&g_push_now, 1);
}
PFN_vkCmdPushDescriptorSetWithTemplateKHR vk_cmd_push_template = f_CmdPushTemplate;
static VkResult f_CreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *out) {
    *out = calloc(1, sizeof **out); (*out)->id = atomic_fetch_add(&g_ids, 1); (*out)->zero = 1;   /* only zero_buffer makes buffers */
    return VK_SUCCESS;
}
static void f_GetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { r->size = 65536; r->alignment = 256; r->memoryTypeBits = 1; }
static VkResult f_BindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { return VK_SUCCESS; }
VkResult vk_memory_allocate(const VkMemoryAllocateInfo *info, VkDeviceMemory *memory, vk_memory_purpose purpose) {
    *memory = calloc(1, sizeof **memory); (*memory)->bytes = calloc(1, info->allocationSize); return VK_SUCCESS;
}
static VkResult f_MapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize s, VkMemoryMapFlags f, void **pp) { *pp = (uint8_t *)m->bytes + o; return VK_SUCCESS; }
static void f_UnmapMemory(VkDevice d, VkDeviceMemory m) {}
int vk_pick_type(uint32_t bits, VkMemoryPropertyFlags want) { return 0; }
static void f_CmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) { put(cb, C_PIPE)->pipe = p; }
static void f_CmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t first, uint32_t count,
                                    const VkDescriptorSet *sets, uint32_t ndyn, const uint32_t *dyn) {
    cmd *c = put(cb, C_SETS); c->sets.layout = layout; c->sets.first = first; c->sets.count = count;
    if (first + count > 4 || ndyn) FAIL("descriptor bind outside sets 0-3 or with dynamic offsets");
    for (uint32_t i = 0; i < count && i < 4; i++) { c->sets.set[i] = sets[i]; c->sets.gen[i] = sets[i] ? sets[i]->gen : 0; }
}
#define DYN(name, which, ...) static void name { cmd *c = put(cb, C_DYN); c->dyn.bit = (which); __VA_ARGS__; }
DYN(f_CmdSetViewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport *v), D_VP, c->dyn.v.vp = v[0]; if (first || n != 1) FAIL("viewport %u+%u", first, n))
DYN(f_CmdSetScissor(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *r), D_SC, c->dyn.v.sc = r[0]; if (first || n != 1) FAIL("scissor %u+%u", first, n))
DYN(f_CmdSetDepthBiasEnable(VkCommandBuffer cb, VkBool32 e), D_BIAS_EN, c->dyn.v.u[0] = e)
DYN(f_CmdSetDepthBias(VkCommandBuffer cb, float a, float b, float s), D_BIAS, c->dyn.v.f[0] = a; c->dyn.v.f[1] = b; c->dyn.v.f[2] = s)
DYN(f_CmdSetBlendConstants(VkCommandBuffer cb, const float b[4]), D_BLEND, memcpy(c->dyn.v.f, b, 16))
DYN(f_CmdSetCullMode(VkCommandBuffer cb, VkCullModeFlags m), D_CULL, c->dyn.v.u[0] = m)
DYN(f_CmdSetFrontFace(VkCommandBuffer cb, VkFrontFace f), D_FRONT, c->dyn.v.u[0] = f)
DYN(f_CmdSetPrimitiveTopology(VkCommandBuffer cb, VkPrimitiveTopology t), D_TOPO, c->dyn.v.u[0] = t)
DYN(f_CmdSetDepthTestEnable(VkCommandBuffer cb, VkBool32 e), D_DT, c->dyn.v.u[0] = e)
DYN(f_CmdSetDepthWriteEnable(VkCommandBuffer cb, VkBool32 e), D_DW, c->dyn.v.u[0] = e)
DYN(f_CmdSetDepthCompareOp(VkCommandBuffer cb, VkCompareOp o), D_DC, c->dyn.v.u[0] = o)
DYN(f_CmdSetStencilTestEnable(VkCommandBuffer cb, VkBool32 e), D_ST, c->dyn.v.u[0] = e)
DYN(f_CmdSetPrimitiveRestartEnable(VkCommandBuffer cb, VkBool32 e), D_RESTART, c->dyn.v.u[0] = e)
#undef DYN
static void face(VkCommandBuffer cb, VkStencilFaceFlags f, int front, int back, const uint32_t *v, int n) {
    for (int k = 0; k < 2; k++) if (f & (k ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT)) {
        cmd *c = put(cb, C_DYN); c->dyn.bit = (uint8_t)(k ? back : front); memcpy(c->dyn.v.u, v, (size_t)n * 4);
    }
}
static void f_CmdSetStencilCompareMask(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t m) { face(cb, f, D_CMASK_F, D_CMASK_B, &m, 1); }
static void f_CmdSetStencilWriteMask(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t m) { face(cb, f, D_WMASK_F, D_WMASK_B, &m, 1); }
static void f_CmdSetStencilReference(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t r) { face(cb, f, D_REF_F, D_REF_B, &r, 1); }
static void f_CmdSetStencilOp(VkCommandBuffer cb, VkStencilFaceFlags f, VkStencilOp fail, VkStencilOp pass, VkStencilOp depth, VkCompareOp cmp) {
    uint32_t v[4] = {fail, pass, depth, cmp}; face(cb, f, D_SOP_F, D_SOP_B, v, 4);
}
static void f_CmdSetLineWidth(VkCommandBuffer cb, float w) { put(cb, C_LINE); }
static void f_CmdBindVertexBuffers2(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o,
                                    const VkDeviceSize *s, const VkDeviceSize *st) {
    cmd *c = put(cb, C_VB); c->vb.first = first; c->vb.count = n; c->vb.v = malloc(n * sizeof *c->vb.v);
    for (uint32_t i = 0; i < n; i++) c->vb.v[i] = (vbe){cbuf(b[i]), o[i], s ? s[i] : ~0ull, st ? st[i] : ~0ull};
}
static void f_CmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkIndexType t) { cmd *c = put(cb, C_IB); c->ib.b = cbuf(b); c->ib.o = o; c->ib.t = t; }
static void f_CmdDraw(VkCommandBuffer cb, uint32_t v, uint32_t i, uint32_t fv, uint32_t fi) {
    cmd *c = put(cb, C_DRAW); c->draw.a = v; c->draw.b = i; c->draw.c = fv; c->draw.e = fi;
}
static void f_CmdDrawIndexed(VkCommandBuffer cb, uint32_t n, uint32_t i, uint32_t fi, int32_t vo, uint32_t finst) {
    cmd *c = put(cb, C_DRAW_IDX); c->draw.a = n; c->draw.b = i; c->draw.c = fi; c->draw.d = vo; c->draw.e = finst;
}
static void f_CmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) {
    cmd *c = put(cb, C_DRAW_IDX_IND); c->ind.b = cbuf(b); c->ind.o = o; c->ind.n = n; c->ind.stride = s;
}
static void f_CmdDrawIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) {
    cmd *c = put(cb, C_DRAW_IND); c->ind.b = cbuf(b); c->ind.o = o; c->ind.n = n; c->ind.stride = s;
}
static void f_CmdDrawIndexedIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf_, VkDeviceSize co, uint32_t m, uint32_t s) {
    FAIL("no counted multi-draw in this walk");
}
static void f_CmdDrawIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf_, VkDeviceSize co, uint32_t m, uint32_t s) {
    FAIL("no counted multi-draw in this walk");
}
static void f_CmdClearAttachments(VkCommandBuffer cb, uint32_t n, const VkClearAttachment *a, uint32_t nr, const VkClearRect *r) {
    put(cb, C_CLEAR)->serial = a[0].clearValue.color.uint32[0];
}
static void f_CmdWriteTimestamp2(VkCommandBuffer cb, VkPipelineStageFlags2 s, VkQueryPool p, uint32_t q) { put(cb, C_TS)->serial = q; }
static void f_CmdBeginQuery(VkCommandBuffer cb, VkQueryPool p, uint32_t q, VkQueryControlFlags f) { put(cb, C_QUERY); }
static void f_CmdEndQuery(VkCommandBuffer cb, VkQueryPool p, uint32_t q) { put(cb, C_QUERY); }
static void f_CmdEndRendering(VkCommandBuffer cb) { put(cb, C_END_RENDERING); }
static void f_CmdExecuteCommands(VkCommandBuffer cb, uint32_t n, const VkCommandBuffer *s) {
    cmd *c = put(cb, C_EXEC); c->exec.n = n; c->exec.cb = malloc(n * sizeof *c->exec.cb); c->exec.serial = malloc(n * sizeof *c->exec.serial);
    for (uint32_t i = 0; i < n; i++) {
        c->exec.cb[i] = s[i]; c->exec.serial[i] = s[i]->serial;
        if (s[i]->state != CB_EXECUTABLE || !s[i]->level) FAIL("vkCmdExecuteCommands of a secondary that is not executable");
    }
}
#define F2(name, f) PFN_##name name = f;
F2(vkAllocateCommandBuffers, f_AllocateCommandBuffers) F2(vkFreeCommandBuffers, f_FreeCommandBuffers)
F2(vkBeginCommandBuffer, f_BeginCommandBuffer) F2(vkEndCommandBuffer, f_EndCommandBuffer) F2(vkResetCommandBuffer, f_ResetCommandBuffer)
F2(vkCreateCommandPool, f_CreateCommandPool) F2(vkTrimCommandPool, f_TrimCommandPool)
F2(vkCreateDescriptorPool, f_CreateDescriptorPool) F2(vkDestroyDescriptorPool, f_DestroyDescriptorPool)
F2(vkResetDescriptorPool, f_ResetDescriptorPool) F2(vkAllocateDescriptorSets, f_AllocateDescriptorSets)
F2(vkCreateDescriptorSetLayout, f_CreateDescriptorSetLayout) F2(vkDestroyDescriptorSetLayout, f_DestroyDescriptorSetLayout)
F2(vkCreateDescriptorUpdateTemplate, f_CreateDescriptorUpdateTemplate) F2(vkUpdateDescriptorSetWithTemplate, f_UpdateDescriptorSetWithTemplate)
F2(vkCreateBuffer, f_CreateBuffer) F2(vkGetBufferMemoryRequirements, f_GetBufferMemoryRequirements) F2(vkBindBufferMemory, f_BindBufferMemory)
F2(vkMapMemory, f_MapMemory) F2(vkUnmapMemory, f_UnmapMemory)
F2(vkCmdBindPipeline, f_CmdBindPipeline) F2(vkCmdBindDescriptorSets, f_CmdBindDescriptorSets)
F2(vkCmdSetViewport, f_CmdSetViewport) F2(vkCmdSetScissor, f_CmdSetScissor) F2(vkCmdSetDepthBiasEnable, f_CmdSetDepthBiasEnable)
F2(vkCmdSetDepthBias, f_CmdSetDepthBias) F2(vkCmdSetBlendConstants, f_CmdSetBlendConstants) F2(vkCmdSetCullMode, f_CmdSetCullMode)
F2(vkCmdSetFrontFace, f_CmdSetFrontFace) F2(vkCmdSetPrimitiveTopology, f_CmdSetPrimitiveTopology)
F2(vkCmdSetDepthTestEnable, f_CmdSetDepthTestEnable) F2(vkCmdSetDepthWriteEnable, f_CmdSetDepthWriteEnable)
F2(vkCmdSetDepthCompareOp, f_CmdSetDepthCompareOp) F2(vkCmdSetStencilTestEnable, f_CmdSetStencilTestEnable)
F2(vkCmdSetPrimitiveRestartEnable, f_CmdSetPrimitiveRestartEnable) F2(vkCmdSetStencilCompareMask, f_CmdSetStencilCompareMask)
F2(vkCmdSetStencilWriteMask, f_CmdSetStencilWriteMask) F2(vkCmdSetStencilReference, f_CmdSetStencilReference)
F2(vkCmdSetStencilOp, f_CmdSetStencilOp) F2(vkCmdSetLineWidth, f_CmdSetLineWidth)
F2(vkCmdBindVertexBuffers2, f_CmdBindVertexBuffers2) F2(vkCmdBindIndexBuffer, f_CmdBindIndexBuffer)
F2(vkCmdDraw, f_CmdDraw) F2(vkCmdDrawIndexed, f_CmdDrawIndexed) F2(vkCmdDrawIndexedIndirect, f_CmdDrawIndexedIndirect)
F2(vkCmdDrawIndirect, f_CmdDrawIndirect) F2(vkCmdDrawIndexedIndirectCount, f_CmdDrawIndexedIndirectCount)
F2(vkCmdDrawIndirectCount, f_CmdDrawIndirectCount) F2(vkCmdClearAttachments, f_CmdClearAttachments)
F2(vkCmdWriteTimestamp2, f_CmdWriteTimestamp2) F2(vkCmdBeginQuery, f_CmdBeginQuery) F2(vkCmdEndQuery, f_CmdEndQuery)
F2(vkCmdEndRendering, f_CmdEndRendering) F2(vkCmdExecuteCommands, f_CmdExecuteCommands)
#undef F2

/* ---------- the rest of the backend vk_record.c calls ---------- */
vk_dev V;
int vk_rec_timing_on, vk_rec_profile_on, vk_gpuprof_on;
int vk_rec_profile_push(int category) { return 0; }
void vk_rec_profile_pop(int previous) {}
int vk_gpuprof_chunk_query(VkQueryPool *pool, uint32_t *query) { return 0; }
void vk_gpuprof_end_emit(VkCommandBuffer cb, const vk_gpuprof_end_token *token) {}
VkCommandBuffer vk_cb(void) { FAIL("vk_cb: no lag guards in this walk"); return NULL; }
int vk_off(const char *name) {
    const char *e = getenv("TOTK_VK_OFF"); size_t n = strlen(name);
    for (const char *p = e; p && *p; ) {
        const char *end = strchr(p, ','); size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == n && !strncmp(p, name, n)) return 1;
        p = end ? end + 1 : NULL;
    }
    return 0;
}
void vk_slot_stats(uint64_t frame) {}
int vk_test_heap_failure(const char *name) { return 0; }
void vk_test_descriptor_pools_check(unsigned slot) {}
void vk_record_test_arena_costs(vk_record_test_costs *out) {}
uint64_t vk_record_lag_ticket(void) { return 0; }
int vk_record_lag_enabled(void) { return 0; }
int vk_record_lag_native(void) { return 0; }
void vk_record_lag_fail(uint64_t ticket) {}
void vk_record_lag_register(const vk_record_lag_intent *intents, uint32_t count, uint64_t ticket) {}
int vk_record_lag_collect(const vk_record_spans *spans, VkBuffer buffer, uint64_t offset, uint64_t size, uint64_t ticket, uint32_t reason,
                          nvn_dirty_lag_batch *batch, vk_record_lag_intent **out, uint32_t *count, uint32_t *capacity, uint64_t *projected) { return 0; }
void vk_record_lag_batch_register(const nvn_dirty_lag_batch *batch, uint64_t ticket, unsigned shard, unsigned nshards) {}
void nvn_dirty_lag_thread_role(const char *role) {}
int nvn_dirty_lag_vma_pressure(void) { return 0; }
int nvn_dirty_lag_batch_merge(nvn_dirty_lag_batch *dst, const nvn_dirty_lag_batch *src) { return 1; }
int nvn_dirty_lag_batch_seal(nvn_dirty_lag_batch *batch) { return 1; }
void nvn_dirty_lag_batch_reset(nvn_dirty_lag_batch *batch) {}
size_t nvn_dirty_lag_batch_count(const nvn_dirty_lag_batch *batch) { return 0; }
/* P6 C9: the sampler registry vk_res.c keeps (mtl_reg_samp / vk_samp_by_id), as the walk and the workers see it */
enum { SAMP_IDS = 1024, SAMP_REG = 300 /* 1..299 registered; 300..319 used but never registered; 512.. churn only */ };
#define DUMMY_SAMPLER ((VkSampler)(uintptr_t)0x4d4d00)
static pthread_mutex_t g_samp_mu = PTHREAD_MUTEX_INITIALIZER;
static VkSampler g_samp[SAMP_IDS]; static uint32_t g_samp_serial; static _Atomic uint32_t g_samp_epoch = 1;
static int g_inject_c9samp, g_inject_c9clean, g_inject_c9frozen; static uint32_t g_inject_c9clean_at = 1, g_c9clean_seen, g_inject_c9frozen_at = 1, g_c9frozen_seen;
uint64_t vk_record_sampler_revision(void) { return atomic_load(&g_samp_epoch); }
static void samp_register(int sid) {
    pthread_mutex_lock(&g_samp_mu);
    g_samp[sid] = (VkSampler)(uintptr_t)(0x500000 + 16 * (uint64_t)++g_samp_serial); atomic_fetch_add(&g_samp_epoch, 1);
    pthread_mutex_unlock(&g_samp_mu);
}
static VkSampler samp_truth(int sid) {   /* vk_draw.c: sid ? vk_samp_by_id(sid) : NULL, else the dummy */
    VkSampler s = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_samp_mu); if (sid > 0 && sid < SAMP_IDS) s = g_samp[sid]; pthread_mutex_unlock(&g_samp_mu);
    return s ? s : DUMMY_SAMPLER;
}
VkSampler vk_samp_peek(int sid, int fresh) {   /* vk_res.c's rule: a per-thread cache keyed by id and epoch, else the registry */
    static __thread struct { int sid; uint32_t ep; VkSampler s; } t[256];
    if (sid <= 0) return VK_NULL_HANDLE;
    uint32_t ep = atomic_load(&g_samp_epoch); unsigned h = (unsigned)sid & 255;
    if (!fresh && t[h].sid == sid && (t[h].ep == ep || g_inject_c9samp)) return t[h].s;   /* c9samp: a hit ignores the epoch */
    pthread_mutex_lock(&g_samp_mu); VkSampler s = sid < SAMP_IDS ? g_samp[sid] : VK_NULL_HANDLE; pthread_mutex_unlock(&g_samp_mu);
    if (s && !fresh) { t[h].sid = sid; t[h].ep = ep; t[h].s = s; }
    shake();
    return s;
}
void vk_draw_c9_report(uint64_t frame) {}

/* Frozen spans as nvn_vk.c keeps them: per ring cell a chain of immutable versions, a new one when the pool table changed,
   older ones freed at the cell's next reset. Lookups use the caller's hints like span_best does. */
typedef struct { uint64_t lo, hi; VkBuffer buf; uint64_t off; } span_pool;
struct vk_record_spans { struct vk_record_spans *next; uint64_t generation; int n; span_pool p[]; };
static span_pool g_pools[16]; static int g_npools; static uint64_t g_span_gen = 1;
static struct vk_record_spans *g_spans[32];
const vk_record_spans *vk_record_spans_capture(unsigned slot) {
    struct vk_record_spans *s = g_spans[slot];
    if (s && s->generation == g_span_gen) return s;
    s = calloc(1, sizeof *s + (size_t)g_npools * sizeof(span_pool)); s->generation = g_span_gen; s->n = g_npools;
    memcpy(s->p, g_pools, (size_t)g_npools * sizeof(span_pool));
    s->next = g_spans[slot]; g_spans[slot] = s; return s;
}
void vk_record_spans_reset(unsigned slot) {
    struct vk_record_spans *keep = g_spans[slot]; if (!keep) return;
    for (struct vk_record_spans *s = keep->next, *next; s; s = next) { next = s->next; free(s); }
    keep->next = NULL;
}
uint64_t vk_record_spans_generation(const vk_record_spans *s) { return s ? s->generation : 0; }
int vk_record_resolve(const vk_record_spans *s, uint64_t a, uint64_t n, VkBuffer *b, uint64_t *o, uint64_t *available, int hints[64]) {
    if (a + n < a) return 0;
    unsigned h = (unsigned)((a >> 12) ^ (a >> 24)) & 63u; int k = -1;
    if (hints && hints[h] > 0 && hints[h] <= s->n && s->p[hints[h] - 1].lo <= a && s->p[hints[h] - 1].hi >= a + n) k = hints[h] - 1;
    for (int i = 0; k < 0 && i < s->n; i++) if (s->p[i].lo <= a && s->p[i].hi >= a + n) k = i;
    if (k < 0) return 0;
    if (hints) hints[h] = k + 1;
    *b = s->p[k].buf; *o = s->p[k].off + a - s->p[k].lo; if (available) *available = s->p[k].hi - a;
    return 1;
}
static int h_resolve(const vk_record_spans *s, uint64_t a, uint64_t n, uint64_t *id, uint64_t *o, uint64_t *available) {   /* the oracle's own */
    for (int i = 0; i < s->n; i++) if (s->p[i].lo <= a && s->p[i].hi >= a + n && a + n >= a) {
        *id = cbuf(s->p[i].buf); *o = s->p[i].off + a - s->p[i].lo; if (available) *available = s->p[i].hi - a; return 1;
    }
    return 0;
}

/* ---------- the walk ---------- */
enum { K_DRAW, K_INDEXED, K_INDIRECT, K_CLEAR, K_TS };
typedef struct {
    uint8_t kind, used, push[2];
    VkPipeline pipe; VkPipelineLayout layout; vk_record_dynamic dyn;
    fent *want[2]; uint32_t nwant[2];
    struct VkDescriptorSet_T *bindless;
    uint32_t vmask; vbe vb[17];
    uint64_t ib_b, ib_o; uint32_t ib_t; uint64_t ind_b, ind_o;
    uint32_t count, inst, first, base_inst; int32_t voff;
} op_e;
typedef struct {
    uint64_t base; op_e *ops; uint32_t nops, capops;
    VkCommandBuffer *prim; uint32_t nprim, capprim;
    int busy;
    uint64_t seal; int queued;   /* P8 R11a (q_mu): the handoff's order; the submit thread's "QueueSubmit" of this walk done */
} slot_h;
enum { RING = 3 };
static slot_h g_slot[RING + 1];   /* [RING]: Q1_DRAINED_REUSE's walk into a recorder slot whose walk is not queued yet */
static uint64_t g_serial = 1;
typedef struct { uint32_t binding, count; VkDescriptorType type; } bdef;
typedef struct { uint32_t nb[2], total[2]; bdef b[2][6]; int push1, bindless; } ldef;
static ldef L[8];
static VkDescriptorUpdateTemplate g_push_t[8];
static VkBuffer g_walker_buf[4], g_index_buf, g_indirect_buf;
static struct VkDescriptorSet_T g_bindless;
#define LAYOUT(pl) ((VkPipelineLayout)(uintptr_t)(0x10000 + (pl) * 16))
#define DSL(pl, s) ((VkDescriptorSetLayout)(uintptr_t)(0x20000 + (pl) * 32 + (s) * 16))
static void layout_add(ldef *l, unsigned s, uint32_t binding, uint32_t count, VkDescriptorType type) {
    l->b[s][l->nb[s]++] = (bdef){binding, count, type}; l->total[s] += count;
}
static void layouts_init(void) {
    for (unsigned pl = 0; pl < 8; pl++) {
        ldef *l = &L[pl];
        if (pl != 7) {
            layout_add(l, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER); layout_add(l, 0, 1, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            layout_add(l, 0, 2, pl % 3 ? 1 : 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            if (pl & 1) layout_add(l, 0, 3, 1, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
        }
        layout_add(l, 1, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER); layout_add(l, 1, 1, 1 + pl % 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        layout_add(l, 1, 2, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE); layout_add(l, 1, 3, 1, VK_DESCRIPTOR_TYPE_SAMPLER);
        if (pl % 4 == 1) layout_add(l, 1, 4, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        if (pl == 5) layout_add(l, 1, 5, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        l->push1 = pl < 4; l->bindless = pl % 3 == 2;
        if (l->push1) {   /* as vk_draw.c push_template makes them: one entry per binding */
            VkDescriptorUpdateTemplateEntry e[6];
            for (uint32_t i = 0, k = 0; i < l->nb[1]; k += l->b[1][i].count, i++) {
                VkDescriptorType t = l->b[1][i].type;
                size_t off = t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? offsetof(vk_record_descriptor, b) :
                    t == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER ? offsetof(vk_record_descriptor, t) :
                    offsetof(vk_record_descriptor, i);
                e[i] = (VkDescriptorUpdateTemplateEntry){.dstBinding = l->b[1][i].binding, .descriptorCount = l->b[1][i].count, .descriptorType = t,
                    .offset = (size_t)k * sizeof(vk_record_descriptor) + off, .stride = sizeof(vk_record_descriptor)};
            }
            VkDescriptorUpdateTemplateCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,
                .descriptorUpdateEntryCount = l->nb[1], .pDescriptorUpdateEntries = e,
                .templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR, .pipelineLayout = LAYOUT(pl), .set = 1};
            vkCreateDescriptorUpdateTemplate(V.dev, &ci, NULL, &g_push_t[pl]);
            vk_record_verify_template_entries(g_push_t[pl], e, l->nb[1]);   /* the stage-2 hook of vk_draw.c push_template */
        }
    }
}
static VkBuffer buffer_new(void) {   /* the walk's own buffers: ids in walk order (recorder zero buffers count from g_ids) */
    static uint32_t ids = 100; VkBuffer b = calloc(1, sizeof *b); b->id = ids++; return b;
}
static void pools_init(void) {
    for (int k = 0; k < 6; k++) g_pools[g_npools++] = (span_pool){0x10000000ull + (uint64_t)k * 0x1000000, 0x10000000ull + (uint64_t)k * 0x1000000 + 0x100000,
                                                              buffer_new(), (uint64_t)k * 4096};
}
static int g_lazy_added;
static int g_c9;                   /* Q1_C9=1 */
static span_pool g_live[9];        /* C9 world: every pool the live lookup finds, lazily backed ones included */
static void span_change(void) {   /* a lazily backed pool appears, or only a new frozen version */
    if (g_lazy_added < 3 && rn(2)) {
        int k = 6 + g_lazy_added++;
        g_pools[g_npools++] = g_c9 ? g_live[k] : (span_pool){0x10000000ull + (uint64_t)k * 0x1000000, 0x10000000ull + (uint64_t)k * 0x1000000 + 0x100000, buffer_new(), 0};
    }
    g_span_gen++;
}
/* ---------- P6 C9: the walker's world (Q1_C9=1) ---------- */
typedef struct { uint64_t lo, hi; VkBuffer buf; uint64_t off; int dead; } hsnap;   /* nvn_vk.c snap_t */
static hsnap g_hs[192]; static int g_nhs; static uint64_t g_hs_gen = 1;
typedef struct { uint64_t lo, hi; } hrange;
static hrange g_dirty[256]; static int g_ndirty;   /* the inline-update log's live entries */
static uint64_t g_c9_version = 1;                  /* any change of the world: the walk's freeze memo is void */
static VkBuffer g_snapbuf[4], g_copybuf;
static unsigned g_c9_kinds;
static uint64_t g_c9_deferred[2], g_c9_kept, g_c9_illegal, g_c9_regs;
typedef struct { uint64_t a, s; int sid; uint8_t kind; } c9_intent;   /* kind 1: uniform (a, s), 2: sampler id */
static int live_find(uint64_t a, VkBuffer *b, uint64_t *o, uint64_t *avail) {
    for (int i = 0; i < 9; i++) if (g_live[i].lo <= a && a < g_live[i].hi) { *b = g_live[i].buf; *o = g_live[i].off + a - g_live[i].lo; *avail = g_live[i].hi - a; return 1; }
    return 0;
}
static int hs_first(uint64_t a) { int lo = 0, hi = g_nhs; while (lo < hi) { int m = (lo + hi) >> 1; if (g_hs[m].hi <= a) lo = m + 1; else hi = m; } return lo; }
static const hsnap *hs_find(uint64_t a, uint64_t n) {   /* nvn_vk.c snap_find over the whole table, dead copies included */
    int i = hs_first(a);
    return i < g_nhs && !g_hs[i].dead && g_hs[i].lo <= a && a + n <= g_hs[i].hi ? &g_hs[i] : NULL;
}
static int dirty_overlap(uint64_t a, uint64_t n) { for (int i = 0; i < g_ndirty; i++) if (a < g_dirty[i].hi && g_dirty[i].lo < a + n) return 1; return 0; }
static int dead_overlap(uint64_t a, uint64_t n) { for (int i = 0; i < g_nhs; i++) if (g_hs[i].dead && a < g_hs[i].hi && g_hs[i].lo < a + n) return 1; return 0; }
/* What vk_draw.c's walker binds for a uniform at this point of the stream (0: all zeros, the zero buffer). */
static int truth_uniform(uint64_t a, uint64_t s, VkDescriptorBufferInfo *out) {
    if (!a) return 0;
    uint64_t range = vk_c9_uniform_range(s, 65536);
    if (a % 256 || dirty_overlap(a, range)) {   /* a rename, or an unaligned copy: the walker's private bytes */
        *out = (VkDescriptorBufferInfo){g_copybuf, (mix(mix(a, s), g_c9_version) % 4096) * 256, range}; return 1;
    }
    const hsnap *e = hs_find(a, range);   /* vk_ub_snapshot_descriptor */
    if (e) { *out = (VkDescriptorBufferInfo){e->buf, e->off + a - e->lo, range}; return 1; }
    VkBuffer b; uint64_t o, avail;
    if (!live_find(a, &b, &o, &avail)) return 0;   /* ubo_desc: vk_resolve_for (live, lazy pools backed) */
    uint64_t n = range < avail ? range : avail;
    if (n < range && (e = hs_find(a, n))) { *out = (VkDescriptorBufferInfo){e->buf, e->off + a - e->lo, n}; return 1; }   /* vk_ub_rename's snapshot */
    uint64_t sz = !s || s > 65536 ? 65536 : s;
    *out = (VkDescriptorBufferInfo){b, o, sz < avail ? sz : avail}; return 1;
}
static int clean_uniform(uint64_t a, uint64_t s, const vk_record_spans *sp) {   /* what vk_draw_c9.inc may defer (the clean map, exact here) */
    uint64_t range = vk_c9_uniform_range(s, 65536);
    if (!a || a % 256 || dead_overlap(a, range)) return 0;
    VkBuffer b; uint64_t o, avail;
    int frozen = sp && vk_record_resolve(sp, a, 1, &b, &o, &avail, NULL), dirty = dirty_overlap(a, range);
    if (!frozen) {   /* the frozen spans do not hold it: the walker keeps it (review of C9) */
        VkBuffer lb; uint64_t lo, lav;   /* c9frozen: deferred anyway, once, where the truth is a lazily backed pool's bytes */
        return !dirty && g_inject_c9frozen && sp && !hs_find(a, range) && live_find(a, &lb, &lo, &lav) && ++g_c9frozen_seen == g_inject_c9frozen_at;
    }
    if (dirty) return g_inject_c9clean && ++g_c9clean_seen == g_inject_c9clean_at;   /* c9clean: the map missed a logged update once */
    return 1;
}
static void c9_generation(void);
static void c9_world_init(void) {
    for (int k = 0; k < 9; k++) g_live[k] = (span_pool){0x10000000ull + (uint64_t)k * 0x1000000, 0x10000000ull + (uint64_t)k * 0x1000000 + 0x100000,
                                                        k < 6 ? g_pools[k].buf : buffer_new(), k < 6 ? g_pools[k].off : 0};
    for (int k = 0; k < 4; k++) g_snapbuf[k] = buffer_new();
    g_copybuf = buffer_new();
    for (int sid = 1; sid < SAMP_REG; sid++) samp_register(sid);
    c9_generation();
}
static void c9_generation(void) {   /* snap_reset + snapshot_ubos_inner: a new game submission's copies */
    hsnap c[192]; int n = 0, want = 40 + (int)rn(100);
    for (int k = 0; k < want; k++) {
        const span_pool *p = &g_live[rn(9)];
        uint64_t lo = p->lo + ((uint64_t)rn(0xf0000) & ~15ull), hi = lo + 256 + (uint64_t)rn(64) * 64;
        c[n++] = (hsnap){lo, hi < p->hi ? hi : p->hi, g_snapbuf[rn(4)], (uint64_t)rn(4096) * 4096 + (lo & 255), !rn(12)};
    }
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && c[j - 1].lo > c[j].lo; j--) { hsnap t = c[j]; c[j] = c[j - 1]; c[j - 1] = t; }
    g_nhs = 0;
    for (int i = 0; i < n; i++) if (!g_nhs || c[i].lo >= g_hs[g_nhs - 1].hi) g_hs[g_nhs++] = c[i];   /* merged per pool: disjoint */
    int keep = 0; for (int i = 0; i < g_ndirty; i++) if (rn(2)) g_dirty[keep++] = g_dirty[i];   /* pruned: the GPU finished those */
    g_ndirty = keep; g_hs_gen++; g_c9_version++;
}
static void c9_event(void) {   /* inside a slot: an inline update logged, or a snapshot copy dropped (a GPU write) */
    if (rn(10) < 6 || !g_nhs) {
        const hsnap *e = g_nhs ? &g_hs[rn(g_nhs)] : NULL;
        uint64_t lo = e && rn(3) ? e->lo + ((uint64_t)rn(64) & ~15ull) : g_live[rn(9)].lo + ((uint64_t)rn(0xf0000) & ~15ull);
        if (g_ndirty == 256) { memmove(g_dirty, g_dirty + 1, 255 * sizeof *g_dirty); g_ndirty--; }
        g_dirty[g_ndirty++] = (hrange){lo, lo + 16 + (uint64_t)rn(16) * 16};
    } else g_hs[rn(g_nhs)].dead = 1;
    g_c9_version++;
}
/* nvn_vk.c's side of the split (vk_c9_nv.inc), over this world */
static uint64_t fake_snaps_generation(void) { return g_hs_gen; }
static vk_record_snaps *fake_snaps_build(void) {
    uint32_t n = 0; for (int i = 0; i < g_nhs; i++) n += !g_hs[i].dead;
    vk_record_snaps *s = vk_record_snaps_alloc(n); uint32_t k = 0;
    for (int i = 0; i < g_nhs; i++) if (!g_hs[i].dead) s->e[k++] = (vk_record_snaps_ent){g_hs[i].lo, g_hs[i].hi, g_hs[i].buf, g_hs[i].off};
    return s;
}
static int fake_ub_clean(uint64_t a, uint64_t n) { return !dirty_overlap(a, n) && !dead_overlap(a, n); }
static int fake_spans_aligned(const vk_record_spans *s, uint64_t align) { return 1; }
static int fake_rename_on(void) { return 1; }
static void fake_counts(uint64_t out[6]) { memset(out, 0, 6 * sizeof *out); }
static const vk_record_c9_nv g_fake_nv = {fake_snaps_generation, fake_snaps_build, fake_ub_clean, fake_spans_aligned, fake_rename_on, fake_counts};
static c9_intent c9_pick(VkDescriptorType type) {
    c9_intent it = {0, 0, 0, 0};
    if (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
        it.kind = 1; uint32_t r = rn(100);
        if (r < 55 && g_nhs) { const hsnap *e = &g_hs[rn(g_nhs)]; uint64_t base = (e->lo + 255) & ~255ull; it.a = base + (uint64_t)rn(4) * 256; }
        else if (r < 85) { const span_pool *p = &g_live[rn(9)]; it.a = p->lo + ((uint64_t)rn(0xf0000) & ~255ull); }
        else if (r < 90) it.a = g_live[rn(9)].lo + 16 + ((uint64_t)rn(0xf0000) & ~255ull);   /* unaligned */
        else if (r < 95) it.a = 0;
        else it.a = 0x70000000ull + ((uint64_t)rn(0x100000) & ~255ull);   /* nowhere */
        it.s = rn(5) ? 16 * (1 + (uint64_t)rn(64)) : 0;
    } else if (type == VK_DESCRIPTOR_TYPE_SAMPLER || type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
        it.kind = 2; uint32_t r = rn(10);
        it.sid = r < 8 ? 1 + (int)rn(SAMP_REG - 1) : r < 9 ? 0 : SAMP_REG + (int)rn(20);
    }
    return it;
}
static uint64_t pick_address(void) {
    uint32_t r = rn(100);
    if (r < 80) return 0x10000000ull + (uint64_t)rn(6) * 0x1000000 + ((uint64_t)rn(0x80000) & ~15ull);
    if (r < 90) return 0x10000000ull + (uint64_t)(6 + rn(3)) * 0x1000000 + ((uint64_t)rn(0x80000) & ~15ull);   /* lazy: zero until backed */
    if (r < 95) return 0;
    return 0x70000000ull + ((uint64_t)rn(0x100000) & ~15ull);   /* nowhere */
}
static void values_new(unsigned pl, unsigned s, vk_record_descriptor *in, c9_intent *ints) {
    const ldef *l = &L[pl]; uint32_t k = 0;
    for (uint32_t b = 0; b < l->nb[s]; b++) for (uint32_t e = 0; e < l->b[s][b].count; e++, k++) {
        vk_record_descriptor *d = &in[k]; memset(d, 0, sizeof *d);
        d->binding = l->b[s][b].binding; d->element = e; d->type = l->b[s][b].type;
        if (g_c9) {   /* uniforms and sampler ids are intents: realized at each freeze (c9_realize) */
            ints[k] = c9_pick(d->type);
            if (d->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || d->type == VK_DESCRIPTOR_TYPE_SAMPLER) continue;
            if (d->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) { d->i.imageView = (VkImageView)(uintptr_t)(0x100000 + rn(64) * 16); continue; }
        }
        switch (d->type) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
            if (rn(4) == 0) d->b = (VkDescriptorBufferInfo){g_walker_buf[rn(4)], (uint64_t)rn(64) * 256, 256 + (uint64_t)rn(16) * 256};
            else { d->raw.address = pick_address(); d->raw.size = rn(4) ? 64 + (uint64_t)rn(1024) * 64 : 0; }
            break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
            d->t = (VkBufferView)(uintptr_t)(0x300000 + rn(32) * 16); break;
        case VK_DESCRIPTOR_TYPE_SAMPLER: d->i.sampler = (VkSampler)(uintptr_t)(0x200000 + rn(16) * 16); break;
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: d->i.sampler = (VkSampler)(uintptr_t)(0x200000 + rn(16) * 16); /* fall through */
        default: d->i.imageView = (VkImageView)(uintptr_t)(0x100000 + rn(64) * 16); break;
        }
    }
}
static fent *want_of(const vk_record_descriptor *in, uint32_t n, const vk_record_spans *sp) {
    fent *w = malloc(n * sizeof *w);
    for (uint32_t k = 0; k < n; k++) {
        const vk_record_descriptor *d = &in[k]; fent f = {d->binding, d->element, (uint32_t)d->type, {0, 0, 0}};
        switch (d->type) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
            uint64_t id, off, avail;
            if (d->b.buffer) { f.v[0] = cbuf(d->b.buffer); f.v[1] = d->b.offset; f.v[2] = d->b.range; }
            else if (d->raw.address && h_resolve(sp, d->raw.address, 1, &id, &off, &avail)) {
                uint64_t limit = d->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? V.props.limits.maxStorageBufferRange : V.props.limits.maxUniformBufferRange;
                uint64_t range = !d->raw.size || d->raw.size > limit ? limit : d->raw.size;
                f.v[0] = id; f.v[1] = off; f.v[2] = range < avail ? range : avail;
            } else { f.v[0] = ZERO_ID; f.v[1] = 0; f.v[2] = 256; }
            break; }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: f.v[0] = (uint64_t)(uintptr_t)d->t; break;
        case VK_DESCRIPTOR_TYPE_SAMPLER: f.v[1] = (uint64_t)(uintptr_t)d->i.sampler; break;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
            f.v[0] = (uint64_t)(uintptr_t)d->i.imageView; f.v[2] = d->i.imageView ? VK_IMAGE_LAYOUT_GENERAL : d->i.imageLayout; break;
        default:
            f.v[0] = (uint64_t)(uintptr_t)d->i.imageView; f.v[1] = (uint64_t)(uintptr_t)d->i.sampler;
            f.v[2] = d->i.imageView ? VK_IMAGE_LAYOUT_GENERAL : d->i.imageLayout; break;
        }
        w[k] = f;
    }
    return w;
}
/* The walk's freeze of one intent (vk_draw.c record_stage_impl + vk_draw_c9.inc): raw values where the gate and the clean
   test allow, else the truth; the oracle (VERIFY bit 16) gets the truth of every raw value. */
static void c9_realize(const c9_intent *it, vk_record_descriptor *d, unsigned gate, unsigned *bits, vk_record_descriptor *oracle, const vk_record_spans *sp) {
    if (it->kind == 1) {
        VkDescriptorBufferInfo t = {0}; int have = truth_uniform(it->a, it->s, &t);
        if ((gate & VK_C9_UBO) && clean_uniform(it->a, it->s, sp)) {
            d->raw.unresolved = VK_NULL_HANDLE; d->raw.address = it->a; d->raw.size = it->s; *bits |= VK_C9_UBO; g_c9_deferred[0]++;
            if (oracle && have) oracle->b = t;
        } else { if (have) d->b = t; if (it->a) g_c9_kept++; }
    } else if (it->kind == 2) {
        VkSampler t = samp_truth(it->sid);
        if (gate & VK_C9_SAMP) { d->raw.address = vk_c9_sampler_raw(it->sid); d->i.sampler = VK_NULL_HANDLE; *bits |= VK_C9_SAMP; g_c9_deferred[1]++; if (oracle) oracle->i.sampler = t; }
        else d->i.sampler = t;
    }
}
/* the truth as want_of sees it: the descriptors the walk would bind itself */
static fent *want_of_c9(const vk_record_descriptor *in, const c9_intent *ints, uint32_t n, const vk_record_spans *sp) {
    vk_record_descriptor t[16]; memcpy(t, in, n * sizeof *t);
    for (uint32_t k = 0; k < n; k++) {
        if (ints[k].kind == 1) { memset(&t[k].b, 0, sizeof t[k].b); truth_uniform(ints[k].a, ints[k].s, &t[k].b); }
        else if (ints[k].kind == 2) t[k].i.sampler = samp_truth(ints[k].sid);
    }
    return want_of(t, n, sp);
}
static vk_record_dynamic g_dyn;
static void dyn_next(vk_record_dynamic *d) {
    if (!rn(5)) g_dyn.vp = (VkViewport){(float)rn(64), (float)rn(64), (float)(64 + rn(1200)), (float)(64 + rn(700)), 0, 1};
    if (!rn(4)) g_dyn.sc = (VkRect2D){{(int32_t)rn(64), (int32_t)rn(64)}, {1 + rn(1280), 1 + rn(720)}};
    if (!rn(10)) g_dyn.bias_en = rn(2);
    if (!rn(10)) { g_dyn.bias[0] = (float)rn(8); g_dyn.bias[1] = (float)rn(3); g_dyn.bias[2] = (float)rn(5) / 4; }
    if (!rn(8)) for (int k = 0; k < 4; k++) g_dyn.blend[k] = (float)rn(256) / 255;
    if (!rn(12)) { g_dyn.cmask[0] = rn(256); g_dyn.cmask[1] = rn(256); }
    if (!rn(12)) { g_dyn.wmask[0] = rn(256); g_dyn.wmask[1] = rn(256); }
    if (!rn(12)) { g_dyn.ref[0] = rn(256); g_dyn.ref[1] = rn(256); }
    if (!rn(6)) g_dyn.cull = rn(4);
    if (!rn(10)) g_dyn.front = rn(2);
    if (!rn(10)) g_dyn.topo = rn(6);
    if (!rn(8)) g_dyn.dt = rn(2);
    if (!rn(8)) g_dyn.dw = rn(2);
    if (!rn(8)) g_dyn.dc = rn(8);
    if (!rn(10)) g_dyn.st = rn(2);
    if (!rn(15)) for (int f = 0; f < 2; f++) for (int k = 0; k < 4; k++) g_dyn.sop[f][k] = rn(8);
    if (!rn(20)) g_dyn.restart = rn(2);
    *d = g_dyn;
}
static op_e *op_new(slot_h *h, uint8_t kind) {
    if (h->nops == h->capops) { h->capops = h->capops ? h->capops * 2 : 1024; h->ops = realloc(h->ops, h->capops * sizeof *h->ops); }
    op_e *e = &h->ops[h->nops++]; memset(e, 0, sizeof *e); e->kind = kind; g_serial++; return e;
}
/* the walker's freeze memo: the same descriptors of the same chunk are handed over by index, not copied again */
static struct { int valid, pl; uint64_t chunk; uint32_t first, count; VkDescriptorSetLayout layout; VkDescriptorUpdateTemplate update;
                unsigned c9bits; uint64_t c9_version; } g_memo[2];
static vk_record_descriptor g_last_in[8][2][16]; static int g_last_ok[8][2];
static c9_intent g_last_int[8][2][16];
static struct { uint32_t mask; vk_record_draw v; } g_last_vertex;
static uint64_t g_draws, g_events, g_aborts, g_passes;
/* P8 R2 (TOTK_VK_REC_TAIL_DRAWS): every slot is one game submission here. Its draw count goes to the recorder before its
   first draw (nvn_vk.c snapshot_ubos_inner) and each walked draw counts it down (vk_draw.c draw()); g_sub_left is the walk's
   own count. Every chunk the recorder begins is checked against the rule, with what it saw: the draws left at its begin
   must be the walk's, and the tail limit must apply exactly when fewer than threads x chunk draws are left (and the limit
   it would take is larger). Boundary cases (left = threads x chunk - 1 and = threads x chunk) are counted. */
static uint32_t g_sub_left, g_tail, g_tail_threshold, g_preset;
static int g_count_on;   /* the recorder keeps the count (TAIL_DRAWS or the limited pre-reset, PRERESET bit 4); else it sees 0 */
static uint64_t g_tail_last_serial, g_tail_jobs, g_tail_applied, g_tail_bad, g_tail_left_bad, g_tail_edge[2];
/* Q1_PARK=<n> (P8 R2, hle_nvn.c submit_exec): 1 in n submissions with 2+ passes stops at a wait after one of its passes and
   goes on in the next slot, as a logical-queue item: the first walk hands over the whole count and drops it when it stops
   (vk_record_submission_left -2), the next walk's snapshot over-counts (it counts the stopped handle from its start) and the
   item's count less what the stopped walk walked replaces it. */
static uint32_t g_park_every, g_carry_n, g_carry[4], g_carry_total, g_carry_walked;
static uint64_t g_parks;
/* P8 R7 (the file's head): the walk's delta freeze. g_r7src: each set's last fill (not invalidated by aborts or dispatches:
   the chunk check, the walk's and the recorder's, must keep a stale one out) */
static int g_r7_walk, g_r7, g_r7_nochunk, g_r7_bug, g_r7_stale, g_r7_bits0;
static struct { int valid, pl; uint64_t chunk; uint32_t first, count; unsigned gate; uint64_t c9_version;
                vk_record_descriptor vals[16]; c9_intent ints[16]; } g_r7src[2];
static struct { int valid; uint64_t chunk; uint32_t first, count; } g_r7_old[2];   /* an aborted draw's or the previous chunk's range */
static uint64_t g_r7_tries, g_r7_taken, g_r7_copied, g_r7_raw, g_r7_compared, g_r7_mismatch, g_r7_refused, g_r7_live_refused,
                g_r7_probes, g_r7_probe_refused, g_r7_bugs, g_r7_partial;
static int r7_copyable_type(VkDescriptorType t) {   /* the walk's bindings have no kinds: every sampled texture and sampler is one */
    return t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_SAMPLER;
}
static void r7_probe(uint64_t chunk, uint32_t first, uint32_t count, const char *what) {   /* a range the recorder must refuse */
    if (!count) return;
    g_r7_probes++;
    if (!vk_record_committed(chunk, first, count)) { g_r7_probe_refused++; return; }
    if (!g_r7_stale) FAIL("r7: vk_record_committed handed out %s (chunk %llu, [%u, +%u))", what, (unsigned long long)chunk, first, count);
}
static void tail_check(const char *where) {
    uint64_t t[5]; vk_record_test_tail(t);   /* base limit, limit, left at begin, applied, job serial */
    if (!t[4] || t[4] == g_tail_last_serial) return;
    g_tail_last_serial = t[4]; g_tail_jobs++;
    if (t[2] != (g_count_on ? g_sub_left : 0)) { g_tail_left_bad++; FAIL("tail: a chunk begun at a %s saw %llu draws left, the walk has %u", where, (unsigned long long)t[2], g_sub_left); }
    int want = g_tail && t[2] < g_tail_threshold && t[0] > g_tail;
    if ((int)t[3] != want || t[1] != (want ? g_tail : t[0])) {
        g_tail_bad++;
        FAIL("tail: chunk at a %s with %llu draws left (threshold %u): limit %llu of %llu, applied %llu, expected %d", where,
             (unsigned long long)t[2], g_tail_threshold, (unsigned long long)t[1], (unsigned long long)t[0], (unsigned long long)t[3], want);
    }
    g_tail_applied += t[3];
    if (g_tail_threshold && t[2] + 1 == g_tail_threshold) g_tail_edge[0]++;
    if (g_tail_threshold && t[2] == g_tail_threshold) g_tail_edge[1]++;
}
static void walk_draw(slot_h *h) {
    static unsigned pl;
    if (rn(10) < 3) pl = rn(8);
    const ldef *l = &L[pl];
    if (vk_record_sub_left) vk_record_sub_left--;   /* as vk_draw.c draw() */
    if (g_sub_left) g_sub_left--;
    vk_record_draw *d = vk_record_draw_begin((VkPipeline)(uintptr_t)(0x40000 + pl * 64 + rn(2) * 16), LAYOUT(pl));
    tail_check("draw");
    uint64_t chunk = vk_record_chunk_id();
    dyn_next(&d->dynamic);
    vk_record_descriptor values[2][16]; c9_intent ints[2][16];
    unsigned gate = 0;   /* P6 C9: what this freeze may leave raw (vk_c9_rules.h vk_c9_gate) */
    if (g_c9 && !vk_record_bind_latched()) { gate = g_c9_kinds & (VK_C9_UBO | VK_C9_SAMP); if (!d->snaps) gate &= ~VK_C9_UBO; }
    for (unsigned s = 0; s < 2; s++) if (l->total[s]) {
        int same = g_last_ok[pl][s] && rn(10) < 6;
        if (same) { memcpy(values[s], g_last_in[pl][s], l->total[s] * sizeof **values); memcpy(ints[s], g_last_int[pl][s], l->total[s] * sizeof **ints); }
        else if (g_r7_walk && g_last_ok[pl][s] && rn(2)) {   /* P8 R7: the last values but for 1-2 elements */
            memcpy(values[s], g_last_in[pl][s], l->total[s] * sizeof **values); memcpy(ints[s], g_last_int[pl][s], l->total[s] * sizeof **ints);
            vk_record_descriptor fresh[16]; c9_intent fresh_int[16]; values_new(pl, s, fresh, fresh_int);
            for (uint32_t m = 0, nm = 1 + rn(2); m < nm; m++) { uint32_t k = rn(l->total[s]); values[s][k] = fresh[k]; ints[s][k] = fresh_int[k]; }
            memcpy(g_last_in[pl][s], values[s], l->total[s] * sizeof **values); memcpy(g_last_int[pl][s], ints[s], l->total[s] * sizeof **ints);
            g_r7_partial++;
        }
        else { values_new(pl, s, values[s], ints[s]); memcpy(g_last_in[pl][s], values[s], l->total[s] * sizeof **values);
               memcpy(g_last_int[pl][s], ints[s], l->total[s] * sizeof **ints); g_last_ok[pl][s] = 1; }
        int push = s == 1 && l->push1, coin = (int)rn(2);   /* drawn whatever the chunking: the same walk in every configuration */
        if (same && g_memo[s].valid && g_memo[s].pl == (int)pl && g_memo[s].chunk == chunk && coin && (!g_c9 || g_memo[s].c9_version == g_c9_version)) {
            d->sets[s].layout = g_memo[s].layout; d->sets[s].update = g_memo[s].update; d->sets[s].first = g_memo[s].first; d->sets[s].count = g_memo[s].count;
            d->c9 |= (uint8_t)g_memo[s].c9bits;
            continue;
        }
        /* P8 R7: the bindings whose elements equal the same pipeline's last fill of this chunk (no random numbers drawn here) */
        uint64_t keep[4] = {0, 0, 0, 0}; int r7_any = 0; uint32_t counts[6], dtypes[6];
        for (uint32_t b = 0; b < l->nb[s]; b++) { counts[b] = l->b[s][b].count; dtypes[b] = (uint32_t)l->b[s][b].type; }
        if (g_r7 && g_r7src[s].valid && g_r7src[s].pl == (int)pl && (g_r7src[s].chunk == chunk || g_r7_nochunk) && g_r7src[s].gate == gate &&
            g_r7src[s].count == l->total[s] && (!g_c9 || g_r7src[s].c9_version == g_c9_version)) {
            g_r7_tries++; int bugged = 0;
            for (uint32_t b = 0, k = 0; b < l->nb[s]; k += l->b[s][b].count, b++) {
                if (!r7_copyable_type(l->b[s][b].type)) continue;
                int eq = !memcmp(&values[s][k], &g_r7src[s].vals[k], l->b[s][b].count * sizeof **values) &&
                         (!g_c9 || !memcmp(&ints[s][k], &g_r7src[s].ints[k], l->b[s][b].count * sizeof **ints));
                if (eq) { vk_r7_keep(keep, b); r7_any = 1; }
                else if (g_r7_bug && !bugged) { vk_r7_keep(keep, b); r7_any = 1; bugged = 1; g_r7_bugs++; }   /* the fault: a changed one too */
            }
        }
        vk_record_descriptor *in = vk_record_descriptors(d, s, push ? VK_NULL_HANDLE : DSL(pl, s), l->total[s]);
        vk_record_descriptor *oracle = g_c9 ? vk_record_oracle(d, s) : NULL;
        const vk_record_descriptor *r7src = NULL; int r7cmp = g_r7 == 2 || oracle;   /* VERIFY bit 16: compare, as vk_draw.c */
        if (r7_any) {   /* after vk_record_descriptors: it may have moved the chunk's descriptors */
            r7src = vk_record_committed(g_r7src[s].chunk, g_r7src[s].first, l->total[s]);
            if (r7src && r7src < in + l->total[s] && in < r7src + l->total[s]) { r7src = NULL; g_r7_refused++; }   /* r7stale only: its own new range */
            else if (!r7src) {
                if (g_r7src[s].chunk == chunk) { g_r7_live_refused++; FAIL("r7: vk_record_committed refused the live range [%u, +%u) of chunk %llu", g_r7src[s].first, l->total[s], (unsigned long long)chunk); }
                else g_r7_refused++;   /* Q1_R7_NOCHUNK: a stale source, refused by the recorder */
            } else g_r7_taken++;
            if (!(g_r7_tries % 37)) {   /* ranges that must be refused */
                if (g_r7_old[s].valid) r7_probe(g_r7_old[s].chunk, g_r7_old[s].first, g_r7_old[s].count, "an aborted draw's or the previous chunk's range");
                r7_probe(chunk, d->sets[s].first, l->total[s], "this stage's own range (beyond the draw's mark)");
            }
        }
        memcpy(in, values[s], l->total[s] * sizeof *in);
        unsigned bits = 0;
        if (g_c9) {
            for (uint32_t b = 0, k = 0; b < l->nb[s]; b++) for (uint32_t e = 0; e < l->b[s][b].count; e++, k++) {
                if (r7src && !r7cmp && vk_r7_kept(keep, b)) continue;   /* copied below */
                c9_realize(&ints[s][k], &in[k], gate, &bits, oracle ? &oracle[k] : NULL, d->spans);
            }
        }
        if (r7src && !r7cmp) {
            uint64_t before = g_r7_copied;
            unsigned rb = vk_r7_apply(in, r7src, sizeof *in, counts, dtypes, l->nb[s], keep, gate, &g_r7_copied);
            if (rb) g_r7_raw += g_r7_copied - before;
            if (!g_r7_bits0) bits |= rb;   /* Q1_R7_BITS0: the fault, the copies' C9 bits left out */
        } else if (r7src) {
            for (uint32_t b = 0, k = 0; b < l->nb[s]; k += l->b[s][b].count, b++) if (vk_r7_kept(keep, b))
                for (uint32_t e = 0; e < l->b[s][b].count; e++) {
                    g_r7_compared++;
                    if (memcmp(&in[k + e], &r7src[k + e], sizeof *in)) { g_r7_mismatch++; FAIL("r7: binding %u element %u differs from the committed range", b, e); }
                }
        }
        if (g_c9) d->c9 |= (uint8_t)bits;
        d->sets[s].update = push ? g_push_t[pl] : vk_record_template(DSL(pl, s), in, l->total[s]);
        g_memo[s].valid = 1; g_memo[s].pl = (int)pl; g_memo[s].chunk = chunk; g_memo[s].first = d->sets[s].first;
        g_memo[s].count = d->sets[s].count; g_memo[s].layout = d->sets[s].layout; g_memo[s].update = d->sets[s].update;
        g_memo[s].c9bits = bits; g_memo[s].c9_version = g_c9_version;
        if (g_r7) {
            if (g_r7src[s].valid && g_r7src[s].chunk != chunk) g_r7_old[s] = (__typeof__(g_r7_old[s])){1, g_r7src[s].chunk, g_r7src[s].first, g_r7src[s].count};
            g_r7src[s].valid = 1; g_r7src[s].pl = (int)pl; g_r7src[s].chunk = chunk; g_r7src[s].first = d->sets[s].first; g_r7src[s].count = l->total[s];
            g_r7src[s].gate = gate; g_r7src[s].c9_version = g_c9_version;
            memcpy(g_r7src[s].vals, values[s], l->total[s] * sizeof **values); memcpy(g_r7src[s].ints, ints[s], l->total[s] * sizeof **ints);
        }
    }
    if (l->bindless) d->bindless = &g_bindless;
    if (g_last_vertex.mask && rn(10) < 6) {   /* the same raw vertex ranges: the worker's resolution memo */
        d->vertex_mask = g_last_vertex.mask; memcpy(d->vertex, g_last_vertex.v.vertex, sizeof d->vertex);
    } else {
        d->vertex_mask = 1u | (rn(3) ? 0 : 2u) | (rn(8) ? 0 : 1u << 16);
        for (uint32_t v = 0; v < 17; v++) if (d->vertex_mask >> v & 1) {
            memset(&d->vertex[v], 0, sizeof d->vertex[v]);
            d->vertex[v].stride = 16 * (1 + rn(4));
            if (rn(10) < 3) { d->vertex[v].buffer = g_walker_buf[rn(4)]; d->vertex[v].offset = (uint64_t)rn(64) * 256; d->vertex[v].size = 4096 + (uint64_t)rn(4) * 1024; d->vertex[v].address = 0x1234; }
            else { d->vertex[v].address = pick_address(); d->vertex[v].size = 1024 + (uint64_t)rn(16) * 256; }
        }
        g_last_vertex.mask = d->vertex_mask; memcpy(g_last_vertex.v.vertex, d->vertex, sizeof d->vertex);
    }
    uint32_t kind = rn(10);
    d->count = 3 + rn(300); d->instances = 1 + rn(2); d->first = rn(16); d->vertex_offset = (int32_t)rn(8); d->base_instance = (uint32_t)g_serial;
    if (kind < 5) {
        d->index_type = rn(2) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        if (rn(2)) { d->index = g_index_buf; d->index_offset = (uint64_t)rn(64) * 4; }
        else d->index_address = 0x10000000ull + (uint64_t)rn(6) * 0x1000000 + ((uint64_t)rn(0x40000) & ~3ull);   /* always resolves: a backed pool */
        if (kind == 0) { d->indirect = g_indirect_buf; d->indirect_offset = g_serial * 32; if (!d->index) { d->index = g_index_buf; d->index_address = 0; } }
    }
    if (!rn(60)) { vk_record_draw_abort(); g_memo[0].valid = g_memo[1].valid = 0; g_aborts++; return; }
    op_e *e = op_new(h, kind == 0 ? K_INDIRECT : kind < 5 ? K_INDEXED : K_DRAW);
    e->pipe = d->pipeline; e->layout = d->layout; e->dyn = d->dynamic;
    for (unsigned s = 0; s < 2; s++) if (d->sets[s].count) {
        e->used |= (uint8_t)(1u << s); e->push[s] = !d->sets[s].layout;
        e->want[s] = g_c9 ? want_of_c9(values[s], ints[s], d->sets[s].count, d->spans) : want_of(values[s], d->sets[s].count, d->spans);
        e->nwant[s] = d->sets[s].count;
    }
    e->bindless = d->bindless;
    e->vmask = d->vertex_mask;
    for (uint32_t v = 0; v < 17; v++) if (d->vertex_mask >> v & 1) {
        uint64_t id, off, avail;
        if (d->vertex[v].buffer) e->vb[v] = (vbe){cbuf(d->vertex[v].buffer), d->vertex[v].offset, d->vertex[v].size, d->vertex[v].stride};
        else if (d->vertex[v].address && h_resolve(d->spans, d->vertex[v].address, 1, &id, &off, &avail))
            e->vb[v] = (vbe){id, off, d->vertex[v].size < avail ? d->vertex[v].size : avail, d->vertex[v].stride};
        else e->vb[v] = (vbe){ZERO_ID, 0, 64, d->vertex[v].stride};
    }
    if (d->index || d->index_address) {
        e->ib_t = d->index_type;
        if (d->index_address) {
            uint64_t id, off;
            if (!h_resolve(d->spans, d->index_address, (uint64_t)d->count * (d->index_type == VK_INDEX_TYPE_UINT16 ? 2 : 4), &id, &off, NULL)) FAIL("walk: index range resolves nowhere");
            e->ib_b = id; e->ib_o = off;
        } else { e->ib_b = cbuf(d->index); e->ib_o = d->index_offset; }
        if (d->indirect) { e->ind_b = cbuf(d->indirect); e->ind_o = d->indirect_offset; }
    }
    e->count = d->count; e->inst = d->instances; e->first = d->first; e->base_inst = d->base_instance; e->voff = d->vertex_offset;
    static int illegal_on = -1; if (illegal_on < 0) { const char *x = getenv("Q1_C9_ILLEGAL"); illegal_on = x && atoi(x); }
    int illegal = g_c9 && illegal_on && g_c9_illegal < 24 && (d->c9 & VK_C9_SAMP) && g_serial > 20000;
    int sid = 0;
    if (illegal) for (unsigned s = 0; s < 2 && !sid; s++) if (e->used >> s & 1) for (uint32_t k = 0; k < l->total[s]; k++) if (ints[s][k].kind == 2 && ints[s][k].sid > 0 && ints[s][k].sid < SAMP_REG) { sid = ints[s][k].sid; break; }
    vk_record_draw_commit(); g_draws++;
    if (sid) { samp_register(sid); g_c9_illegal++; g_c9_version++; g_memo[0].valid = g_memo[1].valid = 0; }   /* Q1_C9_ILLEGAL: re-registered while this draw is in flight */
}
static void walk_event(slot_h *h) {
    if (rn(2)) {
        op_new(h, K_CLEAR);
        VkClearAttachment a = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {{{0}}}}; a.clearValue.color.uint32[0] = (uint32_t)(g_serial - 1);
        VkClearRect r = {{{0, 0}, {16, 16}}, 0, 1};
        vk_record_clear(&a, &r);
    } else { op_new(h, K_TS); vk_record_timestamp((VkQueryPool)(uintptr_t)0x900000, (uint32_t)(g_serial - 1), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT); }
    tail_check("clear or timestamp");   /* an event may begin a chunk too */
    g_events++;
}
static VkCommandBuffer primary_new(slot_h *h, uint32_t ncolor, const VkFormat *color, VkFormat depth) {
    VkCommandBuffer p = calloc(1, sizeof *p); p->magic = CB_MAGIC; p->state = CB_RECORDING;
    cmd *c = put(p, C_BEGIN_RENDERING); c->rendering.ncolor = ncolor; memcpy(c->rendering.color, color, sizeof c->rendering.color);
    c->rendering.depth = depth; c->rendering.stencil = depth == VK_FORMAT_D24_UNORM_S8_UINT ? depth : VK_FORMAT_UNDEFINED;
    if (h->nprim == h->capprim) { h->capprim = h->capprim ? h->capprim * 2 : 8; h->prim = realloc(h->prim, h->capprim * sizeof *h->prim); }
    h->prim[h->nprim++] = p;
    return p;
}
/* ---------- P8 R6 (docs/design/p8-third/R6.md 5.1), Q1_SIDE=1: the walker's side work at each game submission's start ----------
   As nvn_vk.c sf_copy after the snapshot arena: vk_record_side_begin, a random "allocation" (0-80 us; 1 in 10 forks
   250-500 us, past the workers' 200 us spin: they sleep until the parts or the close), vk_record_side_run_with with 0-200
   parts (1 in 20 forks none) and the walker's own share (0-30 us, before it takes parts), each part busy 1-20 us, then
   counting itself and writing its cell. Afterwards
   every part must have run exactly once with this fork's cell; a part that starts or ends after the walker closed its
   fork is late. Its own random numbers: the walk (and so the trace) stays the reference's. */
enum { SIDE_MAX = 200 };
static int g_side;
static uint64_t g_side_rng = 0x2545f4914f6cdd1dull;
static uint64_t side_rnd(void) { g_side_rng ^= g_side_rng << 13; g_side_rng ^= g_side_rng >> 7; g_side_rng ^= g_side_rng << 17; return g_side_rng; }
static struct { uint32_t epoch, parts; uint32_t spin_ns[SIDE_MAX], cell[SIDE_MAX]; _Atomic uint32_t ran[SIDE_MAX], who[SIDE_MAX]; } g_sj;
static _Atomic uint32_t g_side_closed;   /* the last fork the walker checked and closed */
static _Atomic uint64_t g_side_late;
static uint32_t g_side_epoch;
static uint64_t g_side_forks, g_side_refused, g_side_parts, g_side_zero, g_side_by_workers, g_side_missing, g_side_twice, g_side_cells, g_side_owns;
static void side_spin(uint64_t ns) { uint64_t t = now_ns(); while (now_ns() - t < ns) {} }
static void side_own(void *arg) { side_spin((uint64_t)(uintptr_t)arg); g_side_owns++; }   /* the walker's own share (nvn_vk.c: the copies with overlays) */
static void side_part(void *arg, unsigned part, unsigned who) {
    __typeof__(g_sj) *j = arg; uint32_t e = j->epoch;
    if (atomic_load(&g_side_closed) == e) atomic_fetch_add(&g_side_late, 1);
    atomic_fetch_add(&j->ran[part], 1);
    side_spin(j->spin_ns[part]);
    j->cell[part] = e << 8 ^ part;   /* plain: a part run twice at once is a data race TSan reports */
    atomic_store(&j->who[part], who);
    if (atomic_load(&g_side_closed) == e) atomic_fetch_add(&g_side_late, 1);
}
static void side_fork(void) {
    if (!vk_record_side_begin()) { g_side_refused++; return; }
    uint32_t e = ++g_side_epoch, parts = side_rnd() % 20 ? (uint32_t)(side_rnd() % (SIDE_MAX + 1)) : 0;
    side_spin(side_rnd() % 10 ? side_rnd() % 80000 : 250000 + side_rnd() % 250000);   /* the walker's allocations: the woken workers wait for the parts meanwhile */
    g_sj.epoch = e; g_sj.parts = parts;
    for (uint32_t p = 0; p < parts; p++) { atomic_store(&g_sj.ran[p], 0); atomic_store(&g_sj.who[p], 0); g_sj.cell[p] = 0; g_sj.spin_ns[p] = 1000 + (uint32_t)(side_rnd() % 19000); }
    uint64_t own = side_rnd() % 30000;
    vk_record_side_run_with(side_part, &g_sj, parts, own % 3 ? side_own : NULL, (void *)(uintptr_t)own);
    uint64_t missing = 0, twice = 0, cells = 0;
    for (uint32_t p = 0; p < parts; p++) {
        uint32_t r = atomic_load(&g_sj.ran[p]);
        if (!r) missing++; else if (r > 1) twice++;
        if (r && g_sj.cell[p] != (e << 8 ^ p)) cells++;
        if (atomic_load(&g_sj.who[p])) g_side_by_workers++;
    }
    if (missing + twice + cells) FAIL("side work: fork %u of %u parts: %llu not run when the walker returned, %llu run twice, %llu wrong cells",
                                      e, parts, (unsigned long long)missing, (unsigned long long)twice, (unsigned long long)cells);
    g_side_missing += missing; g_side_twice += twice; g_side_cells += cells;
    atomic_store(&g_side_closed, e);
    g_side_forks++; g_side_parts += parts; g_side_zero += !parts;
}
static void walk_slot(slot_h *h, unsigned slot) {
    h->base = g_serial; h->nops = 0; h->nprim = 0;
    vk_record_slot_reset(slot);
    if (g_side) side_fork();   /* P8 R6: where nvn_vk.c's snapshot is (after the slot's begin, before the walk) */
    if (!rn(4)) span_change();
    if (g_c9 && !rn(2)) c9_generation();
    /* the slot's passes and their draw counts first: the submission's draw count (P8 R2) before its first draw */
    uint32_t passes = 1 + rn(4), pass_draws[4], total = 0, stop = 0;
    int64_t handed = -1;
    if (g_carry_n) {   /* Q1_PARK: the rest of a submission that stopped at a wait */
        passes = g_carry_n; memcpy(pass_draws, g_carry, sizeof pass_draws); g_carry_n = 0;
        for (uint32_t pass = 0; pass < passes; pass++) total += pass_draws[pass];
        vk_record_submission_draws(total + 1 + rn(50));   /* the snapshot of the walk that goes on counts too much */
        handed = vk_record_submission_left(g_carry_total > g_carry_walked ? g_carry_total - g_carry_walked : 0);
        if (handed != (g_count_on ? (int64_t)total : -1)) FAIL("park: the walk that goes on got %lld draws left, %u expected", (long long)handed, total);
    } else {
        for (uint32_t pass = 0; pass < passes; pass++) {
            uint32_t r = rn(10); pass_draws[pass] = r == 0 ? 0 : r < 7 ? 1 + rn(60) : r < 9 ? 100 + rn(300) : 600 + rn(800);
            total += pass_draws[pass];
        }
        vk_record_submission_draws(total);
        if (g_park_every && passes > 1 && !rn(g_park_every)) { stop = 1 + rn(passes - 1); g_carry_total = total; }   /* stops after pass stop - 1 */
    }
    g_sub_left = total;
    for (uint32_t pass = 0; pass < passes; pass++) {
        if (stop && pass == stop) {   /* Q1_PARK: the walk stops at a wait here */
            int64_t left = vk_record_submission_left(-1);
            if (left != (g_count_on ? (int64_t)g_sub_left : -1)) FAIL("park: %lld draws left at the wait, the walk has %u", (long long)left, g_sub_left);
            g_carry_walked = g_carry_total - g_sub_left;
            (void)vk_record_submission_left(-2);
            g_carry_n = passes - stop; memcpy(g_carry, pass_draws + stop, g_carry_n * sizeof *g_carry); g_parks++;
            if (vk_record_sub_left || vk_record_submission_left(-1) != -1) FAIL("park: the count survived the stop");
            g_sub_left = 0;
            break;
        }
        static const VkFormat colors[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R16G16B16A16_SFLOAT};
        VkFormat color[8] = {0}; uint32_t ncolor = 1 + rn(2);
        for (uint32_t k = 0; k < ncolor; k++) color[k] = colors[rn(3)];
        VkFormat depth = rn(3) ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_UNDEFINED;
        VkCommandBuffer primary = primary_new(h, ncolor, color, depth);
        vk_record_pass_begin(ncolor, color, depth, depth == VK_FORMAT_D24_UNORM_S8_UINT ? depth : VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT);
        uint32_t draws = pass_draws[pass];
        if (!draws && rn(2)) walk_event(h);
        for (uint32_t i = 0; i < draws; i++) {
            if (!rn(25)) walk_event(h);
            if (!rn(800)) span_change();
            if (g_c9 && !rn(200)) { c9_event(); g_memo[0].valid = g_memo[1].valid = 0; }
            if (g_c9 && !rn(500)) { c9_generation(); g_memo[0].valid = g_memo[1].valid = 0; }   /* the next game submission's replay in this ring slot */
            walk_draw(h);
        }
        if (draws && !rn(8)) walk_event(h);   /* an event after the last draw */
        if (!vk_record_pass_end(primary)) vkEndCommandBuffer(primary);   /* the recorder ended rendering: nothing parked */
        g_passes++;
    }
    if (g_sub_left || vk_record_sub_left) FAIL("tail: %u / %u draws of the submission left after its last pass", g_sub_left, vk_record_sub_left);
    vk_record_slot_seal(slot);
    vk_record_submission_end(1);   /* nvn_vk.c mtl_sub_commit: after the submission's slot_submit */
}

/* ---------- the GPU: execute a sealed, assembled slot ---------- */
typedef struct {
    VkPipeline pipe; vk_record_dynamic dyn; uint32_t have;
    struct { int kind; VkPipelineLayout layout; struct VkDescriptorSet_T *set; uint64_t gen; const fent *ent; uint32_t n; } set[4];
    struct { int valid; vbe v; } vb[17];
    struct { int valid; uint64_t b, o; uint32_t t; } ib;
} xstate;
typedef struct { const slot_h *h; uint64_t next, digest, draws; uint32_t ncolor; VkFormat color[8], depth, stencil; } xctx;
static int dyn_same(const vk_record_dynamic *a, const vk_record_dynamic *b) {
#define S(f) !memcmp(&a->f, &b->f, sizeof a->f)
    return S(vp) && S(sc) && S(bias_en) && S(bias) && S(blend) && S(cmask) && S(wmask) && S(ref) && S(cull) && S(front) && S(topo) &&
        S(dt) && S(dw) && S(dc) && S(st) && S(sop) && S(restart);
#undef S
}
static void dyn_apply(xstate *x, const cmd *c) {
    vk_record_dynamic *d = &x->dyn; const __typeof__(c->dyn.v) *v = &c->dyn.v;
    switch (c->dyn.bit) {
    case D_VP: d->vp = v->vp; break; case D_SC: d->sc = v->sc; break; case D_BIAS_EN: d->bias_en = v->u[0]; break;
    case D_BIAS: memcpy(d->bias, v->f, sizeof d->bias); break; case D_BLEND: memcpy(d->blend, v->f, sizeof d->blend); break;
    case D_CMASK_F: d->cmask[0] = v->u[0]; break; case D_CMASK_B: d->cmask[1] = v->u[0]; break;
    case D_WMASK_F: d->wmask[0] = v->u[0]; break; case D_WMASK_B: d->wmask[1] = v->u[0]; break;
    case D_REF_F: d->ref[0] = v->u[0]; break; case D_REF_B: d->ref[1] = v->u[0]; break;
    case D_CULL: d->cull = v->u[0]; break; case D_FRONT: d->front = v->u[0]; break; case D_TOPO: d->topo = v->u[0]; break;
    case D_DT: d->dt = v->u[0]; break; case D_DW: d->dw = v->u[0]; break; case D_DC: d->dc = v->u[0]; break; case D_ST: d->st = v->u[0]; break;
    case D_SOP_F: memcpy(d->sop[0], v->u, 16); break; case D_SOP_B: memcpy(d->sop[1], v->u, 16); break;
    case D_RESTART: d->restart = v->u[0]; break;
    }
    x->have |= 1u << c->dyn.bit;
}
static const op_e *x_op(xctx *x, uint64_t serial, const char *what) {
    if (serial != x->next) { FAIL("%s %llu out of order: expected op %llu", what, (unsigned long long)serial, (unsigned long long)x->next); }
    if (serial < x->h->base || serial >= x->h->base + x->h->nops) { FAIL("%s %llu not of this slot", what, (unsigned long long)serial); return NULL; }
    x->next = serial + 1;
    return &x->h->ops[serial - x->h->base];
}
static void x_draw(xctx *x, xstate *s, const cmd *c) {
    uint64_t serial = c->op == C_DRAW_IDX_IND ? c->ind.o / 32 : c->draw.e;
    const op_e *e = x_op(x, serial, "draw"); if (!e) return;
    int kind = c->op == C_DRAW ? K_DRAW : c->op == C_DRAW_IDX ? K_INDEXED : c->op == C_DRAW_IDX_IND ? K_INDIRECT : -1;
#define BAD(...) do { FAIL("draw %llu: " __VA_ARGS__); } while (0)
    unsigned long long sn = (unsigned long long)serial;
    if (e->kind != kind) BAD("kind %d, walked %d", sn, kind, e->kind);
    if (s->pipe != e->pipe) BAD("pipeline %p, walked %p", sn, (void *)s->pipe, (void *)e->pipe);
    if (s->have != (1u << D_N) - 1) BAD("dynamic state not all set in this secondary (%x)", sn, s->have);
    else if (!dyn_same(&s->dyn, &e->dyn)) BAD("dynamic state differs", sn);
    uint64_t h = mix(mix(x->digest, serial), (uint64_t)(uintptr_t)s->pipe);
    h = mix(h, (uint64_t)s->dyn.vp.width * 7 + (uint64_t)s->dyn.sc.extent.width + s->dyn.topo + s->dyn.cull * 131 + (uint64_t)(s->dyn.blend[0] * 255));
    for (unsigned k = 0; k < 2; k++) if (e->used >> k & 1) {
        const fent *have = NULL; uint32_t n = 0;
        if (e->push[k]) {
            if (s->set[k].kind != 2) BAD("set %u: not pushed", sn, k);
            else { have = s->set[k].ent; n = s->set[k].n; if (s->set[k].layout != e->layout) BAD("set %u pushed under another layout", sn, k); }
        } else {
            if (s->set[k].kind != 1) BAD("set %u: not bound", sn, k);
            else if (s->set[k].set->gen != s->set[k].gen) BAD("set %u: used after its pool was reset", sn, k);
            else { have = s->set[k].set->ent; n = s->set[k].set->nent; if (s->set[k].layout != e->layout) BAD("set %u bound under another layout", sn, k); }
        }
        if (have && !fent_same(have, n, e->want[k], e->nwant[k])) {
            BAD("set %u (%s): %u descriptors differ from the walk's %u", sn, k, e->push[k] ? "pushed" : "bound", n, e->nwant[k]);
            for (uint32_t i = 0; i < n && i < e->nwant[k]; i++)
                if (atomic_load(&g_fail) < 25) fprintf(stderr, "    [%u] have b%u[%u] t%u %llx %llx %llx  walk b%u[%u] t%u %llx %llx %llx\n", i,
                    have[i].binding, have[i].element, have[i].type, (unsigned long long)have[i].v[0], (unsigned long long)have[i].v[1], (unsigned long long)have[i].v[2],
                    e->want[k][i].binding, e->want[k][i].element, e->want[k][i].type, (unsigned long long)e->want[k][i].v[0],
                    (unsigned long long)e->want[k][i].v[1], (unsigned long long)e->want[k][i].v[2]);
        }
        if (have) h = fent_digest(h, have, n);
    }
    if (e->bindless && (s->set[VK_BINDLESS_SET].kind != 1 || s->set[VK_BINDLESS_SET].set != e->bindless)) BAD("bindless set not bound", sn);
    for (uint32_t v = 0; v < 17; v++) if (e->vmask >> v & 1) {
        if (!s->vb[v].valid) BAD("vertex binding %u not bound", sn, v);
        else if (memcmp(&s->vb[v].v, &e->vb[v], sizeof e->vb[v])) BAD("vertex binding %u: %llx+%llu size %llu stride %llu, walked %llx+%llu size %llu stride %llu", sn, v,
            (unsigned long long)s->vb[v].v.b, (unsigned long long)s->vb[v].v.o, (unsigned long long)s->vb[v].v.s, (unsigned long long)s->vb[v].v.st,
            (unsigned long long)e->vb[v].b, (unsigned long long)e->vb[v].o, (unsigned long long)e->vb[v].s, (unsigned long long)e->vb[v].st);
        h = mix(mix(mix(h, s->vb[v].v.b), s->vb[v].v.o), mix(s->vb[v].v.s, s->vb[v].v.st));
    }
    if (kind == K_INDEXED || kind == K_INDIRECT) {
        if (!s->ib.valid || s->ib.b != e->ib_b || s->ib.o != e->ib_o || s->ib.t != e->ib_t) BAD("index binding differs", sn);
        h = mix(mix(mix(h, s->ib.b), s->ib.o), s->ib.t);
    }
    if (kind == K_INDIRECT) { if (c->ind.b != e->ind_b || c->ind.o != e->ind_o || c->ind.n != 1) BAD("indirect record differs", sn); }
    else if (kind == K_INDEXED) {
        if (c->draw.a != e->count || c->draw.b != e->inst || c->draw.c != e->first || c->draw.d != e->voff) BAD("indexed draw parameters differ", sn);
    } else if (c->draw.a != e->count || c->draw.b != e->inst || c->draw.c != e->first) BAD("draw parameters differ", sn);
#undef BAD
    x->digest = h; x->draws++;
}
static void x_secondary(xctx *x, VkCommandBuffer cb) {
    xstate s; memset(&s, 0, sizeof s);   /* a secondary inherits no state */
    if (cb->ncolor != x->ncolor || memcmp(cb->color, x->color, sizeof cb->color) || cb->depth != x->depth || cb->stencil != x->stencil)
        FAIL("a secondary inherits other attachment formats than its pass");
    for (size_t i = 0; i < cb->n; i++) {
        const cmd *c = &cb->c[i];
        switch (c->op) {
        case C_PIPE: s.pipe = c->pipe; break;
        case C_SETS: for (uint32_t k = 0; k < c->sets.count; k++) {
            unsigned at = c->sets.first + k; if (at >= 4) break;
            s.set[at].kind = 1; s.set[at].layout = c->sets.layout; s.set[at].set = c->sets.set[k]; s.set[at].gen = c->sets.gen[k];
        } break;
        case C_PUSH: if (c->push.set < 4) { s.set[c->push.set].kind = 2; s.set[c->push.set].layout = c->push.layout; s.set[c->push.set].ent = c->push.ent; s.set[c->push.set].n = c->push.n; } break;
        case C_DYN: dyn_apply(&s, c); break;
        case C_VB: for (uint32_t k = 0; k < c->vb.count; k++) if (c->vb.first + k < 17) { s.vb[c->vb.first + k].valid = 1; s.vb[c->vb.first + k].v = c->vb.v[k]; } break;
        case C_IB: s.ib.valid = 1; s.ib.b = c->ib.b; s.ib.o = c->ib.o; s.ib.t = c->ib.t; break;
        case C_DRAW: case C_DRAW_IDX: case C_DRAW_IDX_IND: x_draw(x, &s, c); break;
        case C_DRAW_IND: FAIL("a non-indexed indirect draw in this walk"); break;
        case C_CLEAR: { const op_e *e = x_op(x, c->serial, "clear"); if (e && e->kind != K_CLEAR) FAIL("op %u: a clear, walked %d", c->serial, e->kind); x->digest = mix(x->digest, c->serial); break; }
        case C_TS: { const op_e *e = x_op(x, c->serial, "timestamp"); if (e && e->kind != K_TS) FAIL("op %u: a timestamp, walked %d", c->serial, e->kind); x->digest = mix(x->digest, ~(uint64_t)c->serial); break; }
        case C_LINE: case C_QUERY: break;
        default: FAIL("command %u inside a secondary", c->op);
        }
    }
}
static uint64_t execute_slot(const slot_h *h) {
    xctx x; memset(&x, 0, sizeof x); x.h = h; x.next = h->base; x.digest = mix(0x51075107, h->nops);
    for (uint32_t p = 0; p < h->nprim; p++) {
        VkCommandBuffer cb = h->prim[p]; int rendering = 0;
        if (cb->state != CB_EXECUTABLE) FAIL("primary %u of the slot was never ended", p);
        for (size_t i = 0; i < cb->n; i++) {
            const cmd *c = &cb->c[i];
            switch (c->op) {
            case C_BEGIN_RENDERING: rendering = 1; x.ncolor = c->rendering.ncolor; memcpy(x.color, c->rendering.color, sizeof x.color);
                x.depth = c->rendering.depth; x.stencil = c->rendering.stencil; break;
            case C_END_RENDERING: if (!rendering) FAIL("vkCmdEndRendering outside rendering"); rendering = 0; break;
            case C_EXEC:
                if (!rendering) FAIL("secondaries executed outside rendering");
                for (uint32_t k = 0; k < c->exec.n; k++) {
                    VkCommandBuffer sec = c->exec.cb[k];
                    if (sec->magic != CB_MAGIC) { FAIL("a freed secondary executed"); continue; }
                    if (sec->state != CB_EXECUTABLE || sec->serial != c->exec.serial[k]) { FAIL("a secondary was re-recorded or reset before it ran"); continue; }
                    x_secondary(&x, sec);
                }
                break;
            default: FAIL("command %u in a primary", c->op);
            }
        }
        if (rendering) FAIL("primary %u ends while rendering", p);
    }
    if (x.next != h->base + h->nops) FAIL("slot executed %llu of its %u ops", (unsigned long long)(x.next - h->base), h->nops);
    return mix(x.digest, x.draws);
}
static void slot_free(slot_h *h) {
    for (uint32_t i = 0; i < h->nops; i++) { free(h->ops[i].want[0]); free(h->ops[i].want[1]); }
    for (uint32_t p = 0; p < h->nprim; p++) { cmds_clear(h->prim[p]); free(h->prim[p]->c); h->prim[p]->magic = 0; free(h->prim[p]); }
    h->nops = h->nprim = 0;
}

/* ---------- slots: synchronous, or a submit thread as under TOTK_VK_REC_ASYNC_SUBMIT ---------- */
static pthread_mutex_t q_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t q_cv = PTHREAD_COND_INITIALIZER;
static int q_ring[64], q_head, q_tail, q_stop;
static uint64_t *g_trace; static size_t g_ntrace, g_captrace;
/* P8 R11a: the seal order the submit thread must keep (q_mu); Q1_SUBMIT_DELAY; q_hold keeps the submit thread off the queue
   (Q1_DRAINED_REUSE). A queue entry is the walk's record (g_slot index) << 8 | the recorder's slot. */
static uint64_t g_seals, g_queued_seal, g_out_of_order; static int q_hold; static uint32_t g_submit_delay_us;
static void complete(unsigned hi, unsigned slot, int background) {
    slot_h *h = &g_slot[hi];
    vk_record_assemble(slot, background);
    pthread_mutex_lock(&q_mu);   /* nvn_vk.c slot_queue: QueueSubmit in seal order, one FIFO owner */
    if (h->seal != g_queued_seal + 1) {
        g_out_of_order++; FAIL("slot %u queued out of seal order: seal %llu after %llu", slot, (unsigned long long)h->seal, (unsigned long long)g_queued_seal);
    }
    g_queued_seal = h->seal; h->queued = 1;
    pthread_mutex_unlock(&q_mu);
    uint64_t d = execute_slot(h);
    vk_record_slot_retire(slot);
    pthread_mutex_lock(&q_mu);
    if (g_ntrace == g_captrace) { g_captrace = g_captrace ? g_captrace * 2 : 1024; g_trace = realloc(g_trace, g_captrace * sizeof *g_trace); }
    g_trace[g_ntrace++] = d;
    slot_free(h); h->busy = 0; pthread_cond_broadcast(&q_cv);
    pthread_mutex_unlock(&q_mu);
}
static void *submit_thread(void *arg) {
    uint64_t r = 0x6a09e667f3bcc909ull;   /* Q1_SUBMIT_DELAY's own numbers: the walk stays the reference's */
    for (;;) {
        pthread_mutex_lock(&q_mu);
        while ((q_head == q_tail || q_hold) && !q_stop) pthread_cond_wait(&q_cv, &q_mu);
        if (q_head == q_tail) { pthread_mutex_unlock(&q_mu); return NULL; }
        unsigned e = (unsigned)q_ring[q_head++ % 64];
        pthread_mutex_unlock(&q_mu);
        if (g_submit_delay_us) {   /* after the take, before the assembly: the drained walker goes on meanwhile */
            r ^= r << 13; r ^= r >> 7; r ^= r << 17;
            struct timespec d = {0, (long)(r % (g_submit_delay_us + 1)) * 1000}; nanosleep(&d, NULL);
        }
        complete(e >> 8, e & 255, 1);
    }
}

static uint64_t g_m1_assembly, g_m1_census[4];   /* P8 M1 (Q1_PROFILE): what the walker reads at its joins (queued chunks, draws; taken; tail) */
/* P8 R11a (R11.md 13.4), Q1_DRAINED=1: the walker's join after each handoff is nvn_vk.c r11a_join's vk_record_drained (it never
   waited for the slot here otherwise: only for a busy slot before reusing it, nvn_vk.c's busy / submit_busy rule, R11.md D5).
   After it: the join census must show nothing queued or taken and the slot no unpublished chunk (every chunk dispatched up
   to the seal recorded); whether the slot is queued yet is counted (went on before: the path R11a opens). */
static int g_drained, g_drained_m1read, g_reuse_empty; static uint32_t g_reuse_at;
static uint64_t g_dr_joins, g_dr_waited, g_dr_early, g_dr_census_bad, g_dr_undone_bad, g_dr_reused;
static void drained_join(unsigned hi, unsigned slot) {
    g_dr_joins++; g_dr_waited += (uint64_t)vk_record_drained();
    uint64_t c[8]; vk_record_join_census(slot, c);
    if (c[0] || c[2] || c[4]) {
        g_dr_census_bad++;
        FAIL("drained: after vk_record_drained %llu chunks of slot %u and %llu of other slots still queued, %llu taken by a worker",
             (unsigned long long)c[0], slot, (unsigned long long)c[2], (unsigned long long)c[4]);
    }
    unsigned u = vk_record_test_undone(slot);
    if (u) { g_dr_undone_bad++; FAIL("drained: %u chunks of slot %u not recorded after vk_record_drained", u, slot); }
    pthread_mutex_lock(&q_mu); g_dr_early += (uint64_t)!g_slot[hi].queued; pthread_mutex_unlock(&q_mu);
    if (g_drained_m1read) { uint64_t as[2]; vk_record_slot_assembly(slot, as); g_m1_assembly += as[0] + as[1]; }   /* the D18 negative control */
}
static _Atomic int g_churn_stop; static _Atomic uint64_t g_churns;
static void *churn_thread(void *arg) {   /* Q1_C9_CHURN: registrations the walk never reads, the epoch moves */
    for (uint64_t i = 0; !atomic_load(&g_churn_stop); i++) {
        pthread_mutex_lock(&g_samp_mu);   /* handles of their own: the walk's ids keep theirs whatever the timing */
        g_samp[512 + i % 512] = (VkSampler)(uintptr_t)(0x9000000 + 16 * i); atomic_fetch_add(&g_samp_epoch, 1);
        pthread_mutex_unlock(&g_samp_mu);
        atomic_fetch_add(&g_churns, 1);
        struct timespec d = {0, 20000}; nanosleep(&d, NULL);
    }
    return NULL;
}
int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s <trace-out> (configuration from the environment)\n", argv[0]); return 2; }
    const char *e;
    uint32_t frames = (e = getenv("Q1_FRAMES")) ? (uint32_t)atoi(e) : 310;
    if ((e = getenv("Q1_SEED"))) g_rng = strtoull(e, NULL, 0) | 1;
    int async = (e = getenv("Q1_ASYNC")) && atoi(e);
    g_jitter = (e = getenv("Q1_JITTER")) && atoi(e);
    V.dev = calloc(1, sizeof *V.dev);
    V.props.limits.maxUniformBufferRange = 65536; V.props.limits.maxStorageBufferRange = 1u << 27;
    V.props.limits.minStorageBufferOffsetAlignment = 64; V.props.limits.minUniformBufferOffsetAlignment = 256;
    g_c9 = (e = getenv("Q1_C9")) && atoi(e);
    if (g_c9) {
        vk_record_c9_nv_ops = &g_fake_nv;   /* vk_c9_nv.inc's registration */
        if ((e = getenv("TOTK_VK_REC_TEST_INJECT"))) {
            g_inject_c9samp = !strncmp(e, "c9samp", 6);
            if (!strncmp(e, "c9clean", 7)) { g_inject_c9clean = 1; const char *k = strchr(e, ':'); if (k && atoi(k + 1) > 0) g_inject_c9clean_at = (uint32_t)atoi(k + 1); }
            if (!strncmp(e, "c9frozen", 8)) { g_inject_c9frozen = 1; const char *k = strchr(e, ':'); if (k && atoi(k + 1) > 0) g_inject_c9frozen_at = (uint32_t)atoi(k + 1); }
        }
    }
    /* P8: Q1_PROFILE=1 runs the TOTK_VK_REC_PROFILE paths of vk_record.c (M1 worker segments, before any worker exists);
       the R2 rule's inputs as vk_record.c reads them */
    if ((e = getenv("Q1_PROFILE")) && atoi(e)) vk_rec_profile_on = vk_rec_timing_on = 1;
    {   const char *t = getenv("TOTK_VK_REC_TAIL_DRAWS"), *c = getenv("TOTK_VK_REC_CHUNK_DRAWS"), *w = getenv("TOTK_VK_REC_THREADS"),
                   *f = getenv("TOTK_VK_REC_TAIL_FROM"), *pr = getenv("TOTK_VK_REC_PRERESET");
        long tail = t && *t ? atol(t) : 0, chunk = c && *c ? atol(c) : 128, workers = w ? atol(w) : 0, from = f && *f ? atol(f) : 0;
        tail = tail <= 0 ? 0 : tail < 16 ? 16 : tail > 512 ? 512 : tail;   /* the recorder raises 1-15 to 16 */
        chunk = chunk < 1 ? 1 : chunk > 512 ? 512 : chunk; workers = workers < 0 ? 0 : workers > 4 ? 4 : workers;
        from = from < 0 ? 0 : from > 8192 ? 8192 : from;
        g_preset = pr && *pr ? (uint32_t)atoi(pr) & 7 : 0; if (g_preset & 4) g_preset |= 1; if (g_preset & 1) g_preset |= 2;
        g_tail = (uint32_t)tail; g_tail_threshold = from ? (uint32_t)from : (uint32_t)(workers * chunk); g_count_on = tail || (g_preset & 4);
        if ((e = getenv("Q1_PARK"))) g_park_every = (uint32_t)atoi(e); }
    if (!vk_record_enabled()) { fprintf(stderr, "the recorder is off (TOTK_VK_REC_THREADS)\n"); return 2; }
    {   uint32_t cfg[3]; vk_record_test_p8_config(cfg);   /* P8: the controls as the recorder read them, against the test's reading */
        if (cfg[0] != g_tail || cfg[1] != g_tail_threshold || cfg[2] != g_preset)
            FAIL("p8 controls: the recorder reads tail %u threshold %u pre-reset %u, the test %u / %u / %u", cfg[0], cfg[1], cfg[2], g_tail, g_tail_threshold, g_preset); }
    if ((e = getenv("Q1_DELAY"))) vk_record_test_delay((uint32_t)atoi(e));
    g_r7_walk = (e = getenv("Q1_R7_WALK")) && atoi(e); g_r7 = (e = getenv("Q1_R7")) ? atoi(e) & 3 : 0;   /* P8 R7 */
    g_r7_nochunk = (e = getenv("Q1_R7_NOCHUNK")) && atoi(e); g_r7_bug = (e = getenv("Q1_R7_BUG")) && atoi(e);
    g_r7_bits0 = (e = getenv("Q1_R7_BITS0")) && atoi(e);
    g_r7_stale = (e = getenv("TOTK_VK_REC_TEST_INJECT")) && !strncmp(e, "r7stale", 7);
    g_side = (e = getenv("Q1_SIDE")) && atoi(e);   /* P8 R6 */
    g_drained = (e = getenv("Q1_DRAINED")) && atoi(e);   /* P8 R11a */
    if (g_drained && !async) { fprintf(stderr, "Q1_DRAINED=1 needs Q1_ASYNC=1 (the drained join exists only with asynchronous assembly)\n"); return 2; }
    g_drained_m1read = g_drained && (e = getenv("Q1_DRAINED_M1READ")) && atoi(e);
    if (g_drained && (e = getenv("Q1_DRAINED_REUSE"))) g_reuse_at = (uint32_t)atoi(e);
    g_reuse_empty = g_reuse_at && (e = getenv("Q1_DRAINED_REUSE_EMPTY")) && atoi(e);
    if ((e = getenv("Q1_SUBMIT_DELAY"))) g_submit_delay_us = (uint32_t)atoi(e);
    if (g_c9) { g_c9_kinds = vk_record_bind_kinds(); vk_record_c9_dummies(DUMMY_SAMPLER); }
    layouts_init(); pools_init();
    if (g_c9) c9_world_init();
    for (int k = 0; k < 4; k++) g_walker_buf[k] = buffer_new();
    g_index_buf = buffer_new(); g_indirect_buf = buffer_new(); g_bindless.id = 77; g_bindless.gen = 1;
    memset(&g_dyn, 0, sizeof g_dyn); g_dyn.vp = (VkViewport){0, 0, 1248, 700, 0, 1}; g_dyn.sc = (VkRect2D){{0, 0}, {1248, 700}};
    pthread_t submit, churn;
    if (async && pthread_create(&submit, NULL, submit_thread, NULL)) return 2;
    int churning = g_c9 && (e = getenv("Q1_C9_CHURN")) && atoi(e);
    if (churning && pthread_create(&churn, NULL, churn_thread, NULL)) return 2;
    uint64_t t0 = now_ns(), slots = 0;
    for (uint32_t frame = 1; frame <= frames; frame++) {
        if (g_c9 && frame % 25 == 0) {   /* legal re-registrations: no slot in flight uses the ids any more */
            pthread_mutex_lock(&q_mu);
            for (;;) { int busy = 0; for (int s = 0; s < RING; s++) busy |= g_slot[s].busy; if (!busy) break; pthread_cond_wait(&q_cv, &q_mu); }
            pthread_mutex_unlock(&q_mu);
            for (int k = 0; k < 8; k++) samp_register(1 + (int)rn(SAMP_REG - 1));
            g_c9_regs += 8; g_c9_version++; g_memo[0].valid = g_memo[1].valid = 0;
        }
        for (uint32_t k = 0, n = 1 + rn(3); k < n; k++, slots++) {
            unsigned slot = (unsigned)(slots % RING);
            pthread_mutex_lock(&q_mu);
            while (g_slot[slot].busy) pthread_cond_wait(&q_cv, &q_mu);
            g_slot[slot].busy = 1;
            pthread_mutex_unlock(&q_mu);
            if (vk_rec_profile_on) { uint64_t as[2]; vk_record_slot_assembly(slot, as); g_m1_assembly += as[0] + as[1]; }   /* P8 M1: after its completion */
            int reuse = g_reuse_at && slots == g_reuse_at;   /* P8 R11a negative control: the submit thread held off this slot */
            if (reuse) { pthread_mutex_lock(&q_mu); q_hold = 1; pthread_mutex_unlock(&q_mu); }
            walk_slot(&g_slot[slot], slot);
            pthread_mutex_lock(&q_mu); g_slot[slot].seal = ++g_seals; g_slot[slot].queued = 0;
            if (async) { q_ring[q_tail++ % 64] = (int)(slot << 8 | slot); pthread_cond_broadcast(&q_cv); }
            pthread_mutex_unlock(&q_mu);
            if (async) {
                if (g_drained) drained_join(slot, slot);   /* P8 R11a */
                if (reuse) {   /* the same recorder slot again while its walk is drained and not queued (nvn_vk.c: submit_busy forbids it) */
                    pthread_mutex_lock(&q_mu); g_slot[RING].busy = 1; int queued = g_slot[slot].queued; pthread_mutex_unlock(&q_mu);
                    fprintf(stderr, "q1-drained: reusing recorder slot %u (slot %u of the run), its walk drained and %s\n", slot, (unsigned)slots, queued ? "queued" : "not queued");
                    if (g_reuse_empty) {   /* a walk of nothing: no recorder context is touched (no lease guard), the slot's walk is replaced */
                        g_slot[RING].base = g_serial; g_slot[RING].nops = g_slot[RING].nprim = 0;
                        vk_record_slot_reset(slot); vk_record_slot_seal(slot); vk_record_submission_end(1);
                    } else walk_slot(&g_slot[RING], slot);
                    pthread_mutex_lock(&q_mu); g_slot[RING].seal = ++g_seals; g_slot[RING].queued = 0;
                    q_ring[q_tail++ % 64] = (int)((unsigned)RING << 8 | slot); g_dr_reused++; q_hold = 0; pthread_cond_broadcast(&q_cv);
                    pthread_mutex_unlock(&q_mu);
                    drained_join(RING, slot);
                    pthread_mutex_lock(&q_mu); while (g_slot[RING].busy) pthread_cond_wait(&q_cv, &q_mu); pthread_mutex_unlock(&q_mu);   /* one reuse, nothing else overlapping it */
                }
                if (vk_rec_profile_on) {   /* P8 M1, as nvn_vk.c m1_join */
                    uint64_t c[8]; vk_record_join_census(slot, c);
                    g_m1_census[0] += c[0] + c[2]; g_m1_census[1] += c[1] + c[3]; g_m1_census[2] += c[4]; g_m1_census[3] += c[6];
                }
            } else complete(slot, slot, 0);
        }
        vk_record_stats(frame);
    }
    if (async) {
        pthread_mutex_lock(&q_mu); q_stop = 1; pthread_cond_broadcast(&q_cv); pthread_mutex_unlock(&q_mu);
        pthread_join(submit, NULL);
    }
    if (churning) { atomic_store(&g_churn_stop, 1); pthread_join(churn, NULL); }
    vk_record_verify_dump("end of run");
    FILE *f = fopen(argv[1], "wb");
    if (!f || fwrite(g_trace, sizeof *g_trace, g_ntrace, f) != g_ntrace || fclose(f)) { perror(argv[1]); return 2; }
    printf("q1-run: frames %u slots %llu passes %llu draws %llu events %llu aborted %llu; oracle failures %llu; pushes %llu, overlapping %llu; "
           "secondaries recorded at once: max %d; %.2f s\n", frames, (unsigned long long)slots, (unsigned long long)g_passes,
           (unsigned long long)g_draws, (unsigned long long)g_events, (unsigned long long)g_aborts, (unsigned long long)atomic_load(&g_fail),
           (unsigned long long)atomic_load(&g_pushes), (unsigned long long)atomic_load(&g_push_overlaps), atomic_load(&g_recording_max),
           (now_ns() - t0) / 1e9);
    {   uint64_t p[11]; vk_record_test_p8(p);   /* P8 R1 / R2 / M1 */
        printf("q1-p8: pre-resets %llu, jobs on a pre-reset context %llu, context resets in a job %llu; tail chunks %llu of %llu chunks begun "
               "(recorder %llu), largest tail chunk %llu, rule violations %llu, draws-left mismatches %llu, boundary left=T-1 %llu left=T %llu "
               "(T %u, tail %u); submissions counted %llu; profile: assembly ns %llu, queued at the join %llu chunks %llu draws; "
               "refused %llu, parks skipped in a last stretch %llu, submissions ended at 0 %llu, with draws left %llu, walks stopped %llu (test %llu), "
               "taken at the join %llu, tail at the join %llu\n",
               (unsigned long long)p[0], (unsigned long long)p[1], (unsigned long long)p[2], (unsigned long long)g_tail_applied,
               (unsigned long long)g_tail_jobs, (unsigned long long)p[3], (unsigned long long)p[5], (unsigned long long)g_tail_bad,
               (unsigned long long)g_tail_left_bad, (unsigned long long)g_tail_edge[0], (unsigned long long)g_tail_edge[1],
               g_tail_threshold, g_tail, (unsigned long long)p[4], (unsigned long long)g_m1_assembly,
               (unsigned long long)g_m1_census[0], (unsigned long long)g_m1_census[1], (unsigned long long)p[6], (unsigned long long)p[7],
               (unsigned long long)p[8], (unsigned long long)p[9], (unsigned long long)p[10], (unsigned long long)g_parks,
               (unsigned long long)g_m1_census[2], (unsigned long long)g_m1_census[3]); }
    if (g_drained) printf("q1-drained: joins %llu, waited %llu, went on before the slot was queued %llu; census not empty %llu, chunks not recorded %llu; "
                          "queued out of seal order %llu; walks into a slot not queued yet %llu\n", (unsigned long long)g_dr_joins,
                          (unsigned long long)g_dr_waited, (unsigned long long)g_dr_early, (unsigned long long)g_dr_census_bad,
                          (unsigned long long)g_dr_undone_bad, (unsigned long long)g_out_of_order, (unsigned long long)g_dr_reused);
    if (g_c9) printf("q1-c9: kinds %u, deferred uniforms %llu samplers %llu, walker-resolved uniforms %llu, snapshot generations %llu, "
                     "legal re-registrations %llu, illegal %llu, churn registrations %llu\n", g_c9_kinds,
                     (unsigned long long)g_c9_deferred[0], (unsigned long long)g_c9_deferred[1], (unsigned long long)g_c9_kept,
                     (unsigned long long)g_hs_gen - 1, (unsigned long long)g_c9_regs, (unsigned long long)g_c9_illegal,
                     (unsigned long long)atomic_load(&g_churns));
    if (g_r7 || g_r7_walk) printf("q1-r7: mode %d, partial changes %llu; tries %llu, taken %llu, elements copied %llu (with raw sampler ids %llu), compared %llu, "
                                  "mismatched %llu; stale sources refused %llu, live ranges refused %llu; probes %llu, refused %llu; bug copies %llu\n",
                                  g_r7, (unsigned long long)g_r7_partial, (unsigned long long)g_r7_tries, (unsigned long long)g_r7_taken,
                                  (unsigned long long)g_r7_copied, (unsigned long long)g_r7_raw, (unsigned long long)g_r7_compared,
                                  (unsigned long long)g_r7_mismatch, (unsigned long long)g_r7_refused, (unsigned long long)g_r7_live_refused,
                                  (unsigned long long)g_r7_probes, (unsigned long long)g_r7_probe_refused, (unsigned long long)g_r7_bugs);
    if (g_side) {   /* P8 R6 */
        uint64_t v[VK_SIDE_N]; vk_record_side_stats(v);
        uint64_t late = atomic_load(&g_side_late);
        if (late) FAIL("side work: %llu part starts or ends after their fork was closed", (unsigned long long)late);
        printf("q1-side: forks %llu (parts %llu, without parts %llu), refused %llu (serial %llu, open %llu, workers recording %llu); parts run by workers "
               "%llu (recorder: walker %llu, workers %llu, workers that took a part %llu); errors: not run %llu, run twice %llu, wrong cells %llu, late %llu; "
               "recorder: finished outside the fork %llu, publication waits asleep %llu, stalls that met the next fork %llu, walker wait max %.0f us; "
               "forks opened while chunks were queued or taken %llu, the walker's own shares %llu\n",
               (unsigned long long)g_side_forks, (unsigned long long)g_side_parts, (unsigned long long)g_side_zero, (unsigned long long)g_side_refused,
               (unsigned long long)v[VK_SIDE_NO_SERIAL], (unsigned long long)v[VK_SIDE_NO_OPEN], (unsigned long long)v[VK_SIDE_NO_BUSY],
               (unsigned long long)g_side_by_workers, (unsigned long long)v[VK_SIDE_PARTS_WALKER], (unsigned long long)v[VK_SIDE_PARTS_WORKERS],
               (unsigned long long)v[VK_SIDE_HELPERS], (unsigned long long)g_side_missing, (unsigned long long)g_side_twice,
               (unsigned long long)g_side_cells, (unsigned long long)late, (unsigned long long)v[VK_SIDE_STALE], (unsigned long long)v[VK_SIDE_PUB_SLEPT],
               (unsigned long long)v[VK_SIDE_STALLS], v[VK_SIDE_WAIT_MAX_NS] / 1e3, (unsigned long long)v[VK_SIDE_BUSY_OPEN], (unsigned long long)g_side_owns);
    }
    fflush(stdout);
    return atomic_load(&g_fail) ? 1 : 0;
}
