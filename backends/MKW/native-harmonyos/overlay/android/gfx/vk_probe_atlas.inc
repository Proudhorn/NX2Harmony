/* TOTK_OHOS_MKW_PROBE_ATLAS=1 (Mario Kart World only, default off): the environment-probe filter levels of a frame in one
   render pass (vk_probe_atlas.h; the plan's C3). Included by vk_draw.c (walker thread, recording lock), after pass_end_barrier;
   vk_shader.c sets vk_shader.pa_full (vk_pa_spirv_full, spirv_fragcoord_xy) for the two chain shaders while it is on.

   Why: in the lag-1 race the filter chain is 18 one-draw passes (3 chains x 6 levels, 32x32 .. 1x1, six B10G11R11
   targets at mip >= 1), about 0.16 ms each at 832 MHz whatever their size (profiled ~3.4 ms a frame): one warp's latency
   of a ~11.4k-instruction shader, paid in series. Drawn as cells of one pass, the levels run side by side.

   How (each step where the existing code does it for an ordinary pass):
   - pa_draw (draw_inner, before begin_rendering): a draw of the chain whose state passes pa_qualify either opens the atlas
     (g_pa.opening: begin_rendering_inner attaches the scratch layers through pa_attach, loadOp DONT_CARE, storeOp STORE,
     recorded inline: R.secondary 0, so the whole pass is in one command buffer) or, with the atlas open, gets its cell
     (an exact repeat of a level drawn earlier in it reuses that cell). Any other draw, or one pa_qualify refuses, ends the
     atlas first and goes on as today. R.w / R.h are the level's size, as an ordinary pass of that level has them (the
     scissor clamp, the support buffer); the render area is the scratch image's.
   - pa_offset (dynamic_state): the viewport and the scissor moved to the cell.
   - pa_exec (vk_draw_exec, every op while the atlas is open): OP_SET_RT to another set of six chain targets keeps the atlas
     (the next draw must qualify or it ends); the game's barriers between the levels are taken here (no draw of the atlas
     reads what another wrote: pa_qualify checks every sampled texture against every cell's targets); state ops and
     timestamp reports pass; any other op ends the atlas before it runs.
   - pa_finish (end_rendering_inner, after vkCmdEndRendering and a full barrier, g_pass_force_full): for the cells whose draw
     was recorded, vk_tex_claim of each target (outside the pass, in this command buffer; a no-op for the plain images
   pa_qualify lets in), vkCmdCopyImage of each cell into
     its level and layers (one call per image), vk_barrier_all, then the books an ordinary pass keeps for its targets:
     vk_tex_note_pass_write, vk_tex_mark_gpu_written (and vk_tex_native_written with native UI). A cell whose draw was not
     recorded (pipeline compiling, ...) is not copied: its level keeps what it had, as with LOAD / STORE today.
   Refused (counted by reason, the draw then runs as today): a pass dump, the pass probe, framegen extraction, the GPU
   profiler (TOTK_OHOS_GPU_PROF), the PSO lifetime log, the flash dump, TOTK_VK_SERIAL; a target that is not a plain resident
   B10G11R11 image (sparse, placeholder, an alias family's, native, block or mip-dropped, MSAA, layered, another view format;
   counted apart: sparse, aliased, image), a level over
   32x32, pending clears, blending / logic op / alpha test / alpha to coverage / a colour mask without r, g or b, a
   viewport or scissor that is not the whole level, a draw other than one triangle the vertex shader puts over the whole
   viewport unculled (vk_pa_covers on the vertex bytes the draw reads), an instanced or indirect draw, a sampled texture
   over any target of the atlas, storage writes, bindless pools. The pass profiler (TOTK_VK_PASS_PROFILE) stays on: the
   atlas is one pass there (192x96, 6 colour), its copies inside its scope.
   Logs: one line when the variable is set; every 300 presents [probe-atlas]: atlas passes, levels (drawn, copied), copy calls
   and regions, render-target changes kept, barriers taken, what ended the atlases (pass-end kinds) and the refused draws by
   reason, per frame. Tests: tools/sparse_selftest T22 (t_probe_atlas.c; t_probe_atlas_gpu.c on lavapipe). */
#include "vk_probe_atlas.h"
static unsigned view_level(const view_t *v, int has);
int vk_tex_atlas_refusal(vk_tex *x);   /* vk_res.c: 0 a plain resident image a copy can write; 1 sparse / placeholder, 2 aliased, 3 other */
enum { PA_R_DIAG, PA_R_SHADER, PA_R_TARGET, PA_R_SPARSE, PA_R_ALIASED, PA_R_IMAGE, PA_R_SIZE, PA_R_CLEAR, PA_R_STATE, PA_R_VIEWPORT,
       PA_R_COVER, PA_R_DEPEND, PA_R_FULL, PA_R_SCRATCH, PA_R_STALE, PA_R_N };
static const char *const pa_refusal_name[PA_R_N] = {"diagnostic", "shader", "targets", "sparse", "aliased", "image", "size", "clear",
    "state", "viewport", "coverage", "sampled-target", "full", "scratch", "stale-image"};
typedef struct { vk_tex *x; vk_pa_sub sub; uint64_t lo, hi; } pa_att;   /* lo / hi: the texture's guest bytes */
typedef struct { pa_att a[VK_PA_LAYERS]; uint32_t w, h; int32_t cx, cy; int drawn; } pa_cell;
static struct {
    int on;                          /* -1: not read yet */
    int opening, open, cur, ncell;   /* begin_rendering_inner attaches the scratch layers; the open pass is the atlas; the cell drawn into */
    pa_cell cell[VK_PA_CELLS], next; /* next: the cell pa_qualify made for the draw being set up */
    VkImage img; vk_alloc mem; VkImageView view[VK_PA_LAYERS]; int ready, broken;
    uint64_t passes, cells, draws, copied, regions, calls, barriers, stamps, kept_rt, refused[PA_R_N], closed[16];
} g_pa = {.on = -1, .cur = -1};
/* The switch, read once (vk_shader.c asks from any thread, the walker caches it in g_pa.on). */
static int pa_switch(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v >= 0) return v;
    const char *e = getenv("TOTK_OHOS_MKW_PROBE_ATLAS");
    int want = e && !strcmp(e, "1"), expect = -1;
    if (atomic_compare_exchange_strong(&on, &expect, want) && e && *e)
        LOGV("[probe-atlas] TOTK_OHOS_MKW_PROBE_ATLAS=%s: %s", e, want ?
             "the environment-probe filter levels (fs 4744589b / 765844f5, six B10G11R11 targets at mip >= 1, up to 32x32) are drawn as 32x32 cells of one 192x96x6 scratch pass and copied to their levels; off during pass dumps" :
             "off (only 1 turns it on)");
    return atomic_load_explicit(&on, memory_order_relaxed);
}
int vk_probe_atlas_wants(const char *key) { return vk_pa_fs_key(key) && pa_switch() > 0; }
/* The scratch image and its six layer views, made once (an error: refused for good, logged once). */
static int pa_scratch(void) {
    if (g_pa.ready) return 1;
    if (g_pa.broken) return 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B10G11R11_UFLOAT_PACK32,
        .extent = {VK_PA_W, VK_PA_H, 1}, .mipLevels = 1, .arrayLayers = VK_PA_LAYERS, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkMemoryRequirements req;
    if (vkCreateImage(V.dev, &ci, NULL, &g_pa.img)) { g_pa.img = VK_NULL_HANDLE; goto fail; }
    vkGetImageMemoryRequirements(V.dev, g_pa.img, &req);
    if (!vk_mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &g_pa.mem) || vkBindImageMemory(V.dev, g_pa.img, g_pa.mem.mem, g_pa.mem.off)) goto fail;
    for (unsigned i = 0; i < VK_PA_LAYERS; i++) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_pa.img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_B10G11R11_UFLOAT_PACK32, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, i, 1}};
        if (vkCreateImageView(V.dev, &vi, NULL, &g_pa.view[i])) goto fail;
    }
    g_pa.ready = 1;
    return 1;
fail:
    g_pa.broken = 1;
    RED(2, "[probe-atlas] the %ux%ux%u scratch image could not be made: the switch does nothing", VK_PA_W, VK_PA_H, VK_PA_LAYERS);
    return 0;
}
/* The six targets of S.rt as a cell (no position yet): 0, or the refusal. */
static int pa_targets(pa_cell *c) {
    if (R.clear_d || R.clear_s) return PA_R_CLEAR;
    for (int i = 0; i < 8; i++) if (R.clear_c[i]) return PA_R_CLEAR;
    if (!S.has_rt || S.rt.n != VK_PA_LAYERS || S.rt.depth) return PA_R_TARGET;
    memset(c, 0, sizeof *c);
    for (int i = 0; i < VK_PA_LAYERS; i++) {
        const tex_t *t = S.rt.color[i]; const view_t *v = S.rt.has_cview[i] ? &S.rt.cview[i] : NULL;
        if (!t || !v || !v->set_levels || !v->base_level || t->d.samples > 1 || !t->L.size) return PA_R_TARGET;
        int f = v->set_format ? v->format : t->d.format; VkFormat vf = VK_FORMAT_UNDEFINED; int bw = 0, bh = 0;
        if (f != t->d.format || !vk_fmt(f, &vf, NULL) || vf != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || nvn_fmt_bpb(f, &bw, &bh) != 4 || bw != 1 || bh != 1) return PA_R_TARGET;
        vk_tex *x = vk_tex_get(t); int plain = x ? vk_tex_atlas_refusal(x) : 3;
        if (plain) return plain == 1 ? PA_R_SPARSE : plain == 2 ? PA_R_ALIASED : PA_R_IMAGE;
        { extern uint32_t vk_tex_attach_layers(vk_tex *x, const tex_t *t, const view_t *v); if (vk_tex_attach_layers(x, t, v) != 1) return PA_R_TARGET; }
        VkImageView view = vk_tex_view(x, t, v, 1);   /* the view begin_rendering would attach: its real image, level and layer */
        vk_canvas_image ci; VkImageSubresourceRange rr;
        if (!view || !vk_tex_view_identity(x, view, &ci, &rr) || rr.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || rr.levelCount != 1 || rr.layerCount != 1 ||
            (VkFormat)ci.format != VK_FORMAT_B10G11R11_UFLOAT_PACK32) return PA_R_IMAGE;
        unsigned l = view_level(v, 1);
        uint32_t w = MAXV(ci.width >> rr.baseMipLevel, 1u), h = MAXV(ci.height >> rr.baseMipLevel, 1u);
        if (w != vk_tex_width(x, l) || h != vk_tex_height(x, l)) return PA_R_IMAGE;   /* the extent begin_rendering would give the pass */
        if (!i) { c->w = w; c->h = h; } else if (w != c->w || h != c->h) return PA_R_SIZE;
        if (w > VK_PA_CELL || h > VK_PA_CELL) return PA_R_SIZE;
        c->a[i].x = x; c->a[i].sub = (vk_pa_sub){ci.image, rr.baseMipLevel, rr.baseArrayLayer};
        c->a[i].lo = (uint64_t)(uintptr_t)t->mem; c->a[i].hi = c->a[i].lo + t->L.size;
        for (int j = 0; j < i; j++) if (!memcmp(&c->a[j].sub, &c->a[i].sub, sizeof c->a[i].sub)) return PA_R_TARGET;
    }
    return 0;
}
/* The draw's three clip positions from the bytes it reads (load_coverage_mask's reads: replay-readable or refused). */
static int pa_vertices(const p_draw *dw, const p_draw_idx *di, float xy[3][2]) {
    if (S.nattr < 1 || !S.attr[0].fmt) return 0;
    VkFormat af = vk_vertex_fmt((int)S.attr[0].fmt);
    unsigned bytes = af == VK_FORMAT_R32G32_SFLOAT || af == VK_FORMAT_R32G32B32_SFLOAT || af == VK_FORMAT_R32G32B32A32_SFLOAT ? 8 :
                     af == VK_FORMAT_R16G16_SFLOAT || af == VK_FORMAT_R16G16B16A16_SFLOAT ? 4 : 0;
    unsigned st = S.attr[0].stream;
    if (!bytes || st >= 16 || S.stream[st].divisor) return 0;
    const NVNbufferRange *b = &S.vbuf[st]; uint64_t stride = S.stream[st].stride; VkDescriptorBufferInfo frozen;
    for (unsigned k = 0; k < 3; k++) {
        int64_t vertex = dw ? (int64_t)dw->first + k : 0;
        if (di) {
            unsigned ib = 1u << di->itype; uint32_t index = 0; uint64_t at = di->ibuf + (uint64_t)k * ib;
            if (!di->ibuf || at < di->ibuf || !vk_ub_replay_read(at, ib, 16, &frozen)) return 0;
            vk_ub_read(at, &index, ib); vertex = (int64_t)index + di->base_vertex;
        }
        if (vertex < 0 || (stride && (uint64_t)vertex > UINT64_MAX / stride)) return 0;
        uint64_t off = (uint64_t)vertex * stride + S.attr[0].offset;
        if (!b->address || off > b->size || b->size - off < bytes || b->address + off < b->address || !vk_ub_replay_read(b->address + off, bytes, 16, &frozen)) return 0;
        uint8_t raw[8]; float a[2];
        vk_ub_read(b->address + off, raw, bytes);
        if (bytes == 8) memcpy(a, raw, 8);
        else for (int c = 0; c < 2; c++) { uint16_t h; memcpy(&h, raw + 2 * c, 2); a[c] = vk_pa_half(h); }
        vk_pa_clip(a, xy[k]);
    }
    return 1;
}
/* 0 when the draw being set up can be a cell (c: its targets and size), else the refusal. */
static int pa_qualify(vk_shader *const sh[6], const p_draw *dw, const p_draw_idx *di, pa_cell *c) {
    if (PD.active || pd_active() || probe_on() || serial_draws() || vk_fg_extract_active || vk_gpuprof_on || pso_life_active() || g_fd_cur) return PA_R_DIAG;
    vk_shader *vs = sh[0], *fs = sh[1];   /* a mesh draw's or a capture's vertex shader is another one (vk_tf.inc: vs->tf) */
    if (!vs || !fs || vs->tf || vs->gs || S.fs_unbound || fs->alpha_func ||
        strncmp(vs->key, VK_PA_VS, sizeof VK_PA_VS - 1) || vs->vin_mask != 1u || (fs->pa_full & 0x3f) != 0x3f) return PA_R_SHADER;
    int why = pa_targets(c); if (why) return why;
    if ((S.color.blend_en & 0x3f) || (S.color.logic_op && S.color.logic_op != NVN_LOGIC_OP_COPY) ||
        (S.color.alpha_func && S.color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) || (S.ms.a2c & 1) || S.poly.mode != NVN_POLYGON_MODE_FILL || S.raster_discard) return PA_R_STATE;
    for (int i = 0; i < VK_PA_LAYERS; i++) if ((S.chmask.mask >> (4 * i) & 7) != 7) return PA_R_STATE;
    if (!S.has_vp || S.vp[0][0] != 0 || S.vp[0][1] != 0 || S.vp[0][2] != (float)c->w || S.vp[0][3] != (float)c->h) return PA_R_VIEWPORT;
    if (S.has_sc && (S.sc.x > 0 || S.sc.y > 0 || (int64_t)S.sc.x + S.sc.w < (int64_t)c->w || (int64_t)S.sc.y + S.sc.h < (int64_t)c->h)) return PA_R_VIEWPORT;
    int prim = dw ? dw->prim : di->prim, count = dw ? dw->count : di->count, inst = dw ? dw->instances : di->instances;
    if (prim != 4 || count != 3 || inst > 1 || (di && (di->ind || di->cnt || di->itype < 0 || di->itype > 2))) return PA_R_COVER;
    {   /* dynamic_state's culling and winding */
        static int flip = -1, cull_off = -1;
        if (flip < 0) { const char *e = getenv("TOTK_VK_WINDING_FLIP"); flip = e && atoi(e); }
        if (cull_off < 0) { const char *e = getenv("ZA_CULL_OFF"); cull_off = e && atoi(e) != 0; }
        float xy[3][2];
        if (!pa_vertices(dw, di, xy) ||
            !vk_pa_covers(xy, cull_off ? 0 : (int)S.poly.cull, (S.poly.front == NVN_FRONT_FACE_CCW) != (flip != 0))) return PA_R_COVER;
    }
    /* no draw of the atlas samples a target of the atlas (this one's included): the copies come after all its draws */
    if (vs->bindless || fs->bindless || vs->has_storage_writes || fs->has_storage_writes) return PA_R_DEPEND;
    for (int st = 0; st < 2; st++) for (int i = 0; i < sh[st]->nb; i++) {
        const vk_bind *b = &sh[st]->b[i];
        if (b->dtype == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || b->dtype == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || b->kind == RB_IMG) return PA_R_DEPEND;
        if (b->dtype != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && b->dtype != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER &&
            b->dtype != VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) continue;
        if (b->reg < 0 || b->reg >= 128) return PA_R_DEPEND;
        uint64_t handle = S.tex[st][b->reg]; if (!handle) continue;
        vk_treg t; if (!vk_treg_get((int)(handle & 0xfffff), &t)) return PA_R_DEPEND;
        uint64_t lo = (uint64_t)(uintptr_t)t.t.mem, hi = lo + MAXV(t.t.L.size, (uint64_t)1);
        for (int k = g_pa.open ? 0 : g_pa.ncell; k <= g_pa.ncell; k++) {   /* the open atlas's cells, and this draw's */
            const pa_cell *o = k < g_pa.ncell ? &g_pa.cell[k] : c;
            for (int j = 0; j < VK_PA_LAYERS; j++) if (lo < o->a[j].hi && o->a[j].lo < hi) return PA_R_DEPEND;
        }
    }
    return 0;
}
/* The open atlas's cell with exactly c's targets (-1: none; -2: one sharing a target with c otherwise). */
static int pa_find(const pa_cell *c) {
    for (int k = 0; k < g_pa.ncell; k++) {
        const pa_cell *o = &g_pa.cell[k]; int same = 0;
        for (int i = 0; i < VK_PA_LAYERS; i++) for (int j = 0; j < VK_PA_LAYERS; j++)
            if (!memcmp(&o->a[i].sub, &c->a[j].sub, sizeof c->a[j].sub)) same += i == j ? 1 : 100;
        if (same == VK_PA_LAYERS) return k;
        if (same) return -2;
    }
    return -1;
}
static void pa_select(int k) { g_pa.cur = k; R.w = g_pa.cell[k].w; R.h = g_pa.cell[k].h; }
static int pa_add(const pa_cell *c) {
    int k = g_pa.ncell++;
    g_pa.cell[k] = *c; g_pa.cell[k].drawn = 0; vk_pa_cell_origin((unsigned)k, &g_pa.cell[k].cx, &g_pa.cell[k].cy);
    g_pa.cells++;
    return k;
}
/* draw_inner, before begin_rendering: what this draw does with the atlas. */
static void pa_draw(vk_shader *const sh[6], const p_draw *dw, const p_draw_idx *di) {
    if (g_pa.on < 0) g_pa.on = pa_switch();
    if (g_pa.open && !R.open) { g_pa.open = 0; g_pa.ncell = 0; g_pa.cur = -1; }   /* never: only end_rendering_inner ends a pass */
    if (!g_pa.on || (R.open && !g_pa.open)) return;   /* off, or an ordinary pass is open: as today */
    if (!vk_pa_fs_key(sh[1] ? sh[1]->key : NULL)) { if (g_pa.open) vk_end_rendering_at(VK_PASS_END_ATTACHMENTS, 0); return; }
    int why = pa_qualify(sh, dw, di, &g_pa.next);
    if (!why && !pa_scratch()) why = PA_R_SCRATCH;
    if (why) { g_pa.refused[why]++; if (g_pa.open) vk_end_rendering_at(VK_PASS_END_ATTACHMENTS, 0); return; }
    if (g_pa.open) {
        int k = pa_find(&g_pa.next);
        if (k >= 0) { pa_select(k); return; }
        if (k == -1 && g_pa.ncell < VK_PA_CELLS) { pa_select(pa_add(&g_pa.next)); return; }
        g_pa.refused[PA_R_FULL]++;   /* full, or a level partly drawn already: this atlas ends, the draw opens the next */
        vk_end_rendering_at(VK_PASS_END_ATTACHMENTS, 0);
        if (R.open) return;
    }
    g_pa.opening = 1;
}
/* begin_rendering_inner, in place of the attachments of S.rt: 1 when the atlas opens with the draw's cell. */
static int pa_attach(VkRenderingAttachmentInfo *ca, uint32_t *nc, uint32_t *w, uint32_t *h) {
    g_pa.opening = 0;
    if (!g_pa.ready || PD.active || pd_active() || probe_on() || vk_fg_extract_active || vk_gpuprof_on || pso_life_active() || g_fd_cur) return 0;
    g_pa.ncell = 0; g_pa.cur = -1;
    pa_select(pa_add(&g_pa.next));
    for (unsigned i = 0; i < VK_PA_LAYERS; i++) {
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_pa.view[i], .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        R.cfmt[i] = VK_FORMAT_B10G11R11_UFLOAT_PACK32; R.dclass[i] = vk_fmt_class(0x3F); R.c_nvnfmt[i] = 0x3F;
        R.c_serial[i] = S.rt.color[i] ? S.rt.color[i]->serial : 0;   /* R.ctex stays NULL: the targets are pa_finish's */
    }
    /* what it held is not needed (DONT_CARE), and the previous atlas's copies read it before (ALL_COMMANDS) */
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = g_pa.img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_PA_LAYERS}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(vk_cb(), &di);
    *nc = VK_PA_LAYERS; *w = g_pa.cell[0].w; *h = g_pa.cell[0].h;
    g_pa.open = 1; g_pa.passes++;
    return 1;
}
/* dynamic_state: the draw's viewport and scissor in its cell. */
static void pa_offset(VkViewport *vp, VkRect2D *sc) {
    if (g_pa.cur < 0) return;
    const pa_cell *c = &g_pa.cell[g_pa.cur];
    vp->x += (float)c->cx; vp->y += (float)c->cy; sc->offset.x += c->cx; sc->offset.y += c->cy;
}
/* draw_inner: the draw was recorded into its cell. */
static void pa_drawn(void) { if (g_pa.cur >= 0) { g_pa.cell[g_pa.cur].drawn = 1; g_pa.draws++; } }
/* The six chain targets again (OP_SET_RT while the atlas is open): the shape pa_targets wants, nothing resolved yet. */
static int pa_rt_shape(const p_set_rt *r) {
    if (r->n != VK_PA_LAYERS || r->depth || R.clear_d || R.clear_s) return 0;
    for (int i = 0; i < 8; i++) if (R.clear_c[i]) return 0;
    for (int i = 0; i < VK_PA_LAYERS; i++) {
        const tex_t *t = r->color[i]; const view_t *v = r->has_cview[i] ? &r->cview[i] : NULL; VkFormat vf = VK_FORMAT_UNDEFINED;
        if (!t || !v || !v->set_levels || !v->base_level || (v->set_format && v->format != t->d.format) || !vk_fmt(t->d.format, &vf, NULL) ||
            vf != VK_FORMAT_B10G11R11_UFLOAT_PACK32) return 0;
    }
    return 1;
}
/* vk_draw_exec, the atlas open: 1 when the op was done here. */
static int pa_exec(uint32_t op, const void *a) {
    switch (op) {
    case OP_SET_RT: {
        const p_set_rt *r = a;
        if (!pa_rt_shape(r)) return 0;   /* the handler ends the pass, and with it the atlas */
        g_pops.setrt++; vk_stage_sig_invalidate(1u << 1);
        S.rt = *r; S.has_rt = 1; g_pa.cur = -1; g_pa.kept_rt++;
        return 1;
    }
    case OP_BARRIER: g_pa.barriers++; return 1;
    case OP_REPORT_COUNTER: {   /* a timestamp is timing only: reported inside the pass, as in an ordinary one; other counters end it */
        uint64_t type; memcpy(&type, a, 8);
        if (type == NVN_COUNTER_TYPE_TIMESTAMP || type == NVN_COUNTER_TYPE_TIMESTAMP_TOP) { g_pa.stamps++; return 0; }
        vk_end_rendering_at(VK_PASS_END_QUERY, op);
        return 0;
    }
    case OP_DRAW: case OP_DRAW_IDX:   /* pa_draw */
    case OP_SCISSOR: case OP_VIEWPORTS: case OP_DEPTH_RANGE: case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR: case OP_BIND_VSTREAM:
    case OP_BIND_VBUF: case OP_BIND_UBO: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_SAMP: case OP_BIND_IMG: case OP_ALPHA_REF:
    case OP_BLEND_COLOR: case OP_DEPTH_CLAMP: case OP_POLY_OFFSET: case OP_STENCIL: case OP_COPY_STRIDE: case OP_SET_SAMP_POOL:
    case OP_SET_TEX_POOL: case OP_PUSH_CONST: case OP_RENDER_ENABLE: case OP_RASTER_DISCARD:
        return 0;
    default:
        vk_end_rendering_at(VK_PASS_END_OTHER, op);
        return 0;
    }
}
/* end_rendering_inner, after vkCmdEndRendering and the full barrier (g_pass_force_full): the copies and the books. */
static void pa_finish(VkCommandBuffer cb, vk_pass_end_kind reason) {
    g_pa.open = 0; g_pa.closed[(unsigned)reason < 16 ? (unsigned)reason : 15]++;
    R.open = 0;   /* the pass has ended: vk_tex_claim records into this command buffer, as before an ordinary pass */
    static uint64_t img[VK_PA_CELLS * VK_PA_LAYERS]; static VkImageCopy reg[VK_PA_CELLS * VK_PA_LAYERS], run[VK_PA_CELLS * VK_PA_LAYERS];
    static unsigned ord[VK_PA_CELLS * VK_PA_LAYERS], first[VK_PA_CELLS * VK_PA_LAYERS], count[VK_PA_CELLS * VK_PA_LAYERS];
    unsigned n = 0;
    for (int k = 0; k < g_pa.ncell; k++) {
        pa_cell *c = &g_pa.cell[k]; vk_pa_sub sub[VK_PA_LAYERS];
        if (!c->drawn) continue;
        for (int i = 0; i < VK_PA_LAYERS && c->drawn; i++) if ((uint64_t)(uintptr_t)vk_tex_image(c->a[i].x) != c->a[i].sub.img) c->drawn = 0;
        if (!c->drawn) {   /* its image was made again since the draw (an upgrade or eviction): that level keeps what it had */
            g_pa.refused[PA_R_STALE]++; RED(4, "[probe-atlas] a target's image changed while its level was in the atlas: that level not copied");
            continue;
        }
        for (int i = 0; i < VK_PA_LAYERS; i++) sub[i] = c->a[i].sub;
        n += vk_pa_cell_regions(sub, VK_PA_LAYERS, c->cx, c->cy, c->w, c->h, img + n, reg + n);
        for (int i = 0; i < VK_PA_LAYERS; i++) vk_tex_claim(c->a[i].x);
        g_pa.copied++;
    }
    if (n) {
        unsigned ng = vk_pa_group(img, n, ord, first, count);
        for (unsigned g = 0; g < ng; g++) {
            for (unsigned j = 0; j < count[g]; j++) run[j] = reg[ord[first[g] + j]];
            vkCmdCopyImage(cb, g_pa.img, VK_IMAGE_LAYOUT_GENERAL, (VkImage)(uintptr_t)img[ord[first[g]]], VK_IMAGE_LAYOUT_GENERAL, count[g], run);
        }
        vk_barrier_all(cb); g_full_epoch = g_pass_epoch;
        g_pa.regions += n; g_pa.calls += ng;
        for (int k = 0; k < g_pa.ncell; k++) if (g_pa.cell[k].drawn) for (int i = 0; i < VK_PA_LAYERS; i++) {
            vk_tex *x = g_pa.cell[k].a[i].x;
            vk_tex_note_pass_write(x, g_pass_epoch); vk_tex_mark_gpu_written(x);
            if (vk_native_ui_enabled()) vk_tex_native_written(x, 0);
        }
    }
    g_pa.ncell = 0; g_pa.cur = -1;
}
/* The 300-present line while the switch is on (mtl_present, recording lock held). */
static void pa_report(uint64_t frame) {
    if (g_pa.on <= 0) return;
    char closed[256] = "", refused[320] = ""; size_t o = 0, p = 0;
    static const char *const kind[16] = {"other", "nvn-barrier", "texture-barrier", "attachments", "clear", "copy", "query", "compute",
        "cpu-wait", "submission", "uniform", "present", "diagnostic", "merge-hazard", "split", "?"};
    for (int i = 0; i < 16; i++) if (g_pa.closed[i] && o + 40 < sizeof closed) o += (size_t)snprintf(closed + o, sizeof closed - o, " %s %.2f", kind[i], g_pa.closed[i] / 300.0);
    for (int i = 0; i < PA_R_N; i++) if (g_pa.refused[i] && p + 40 < sizeof refused) p += (size_t)snprintf(refused + p, sizeof refused - p, " %s %.2f", pa_refusal_name[i], g_pa.refused[i] / 300.0);
    LOGV("[probe-atlas] frame %llu, per frame: atlas passes %.2f, levels %.2f (drawn %.2f, copied %.2f) in %.2f copy calls of %.2f regions, render-target changes kept %.2f, barriers taken %.2f, timestamps inside %.2f; ended by:%s; refused draws:%s",
         (unsigned long long)frame, g_pa.passes / 300.0, g_pa.cells / 300.0, g_pa.draws / 300.0, g_pa.copied / 300.0, g_pa.calls / 300.0, g_pa.regions / 300.0,
         g_pa.kept_rt / 300.0, g_pa.barriers / 300.0, g_pa.stamps / 300.0, o ? closed : " -", p ? refused : " none");
    g_pa.passes = g_pa.cells = g_pa.draws = g_pa.copied = g_pa.regions = g_pa.calls = g_pa.barriers = g_pa.stamps = g_pa.kept_rt = 0;
    memset(g_pa.refused, 0, sizeof g_pa.refused); memset(g_pa.closed, 0, sizeof g_pa.closed);
}
