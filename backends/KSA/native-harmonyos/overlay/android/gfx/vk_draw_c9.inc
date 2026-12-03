/* ---------- P6 C9: binding resolution on the recording workers, walker side (docs/design/P6-C9-bind-worker.md 4.3) ----------
   Included by vk_draw.c in the recorder's freeze (record_stage_impl), Mario Kart World only. record_stage_impl takes the
   C9 specialization as bit 1 of its constant stats argument (c9spec): 0 is today's walk, code for code (bind_stage_body
   picks it while TOTK_VK_REC_BIND_WORKER and TOTK_VK_REC_BIND_PROFILE are both off); 1 adds what is below, decided per
   stage at run time.

   Deferring (TOTK_VK_REC_BIND_WORKER=1, vk_record.c c9_init; kinds TOTK_VK_REC_BIND_KINDS):
     uniform  a CBUF / UBO_PTR binding whose address keeps the device's uniform alignment, whose stage's frozen spans keep it
              too, whose range the walker's clean map (nvn_vk.c vk_c9_nv.inc, vk_ub_clean.h) proves free of inline
              updates and dead snapshots, and whose address the draw's frozen spans resolve (an address only the live lookup
              finds, a lazily backed unit, stays here: the worker never looks anything up live): raw address and size
              (vk_c9_rules.h vk_c9_uniform_defer);
     sampler  a sampler id (SAMPLER, and the sampler half of COMBINED_IMAGE_SAMPLER): VK_REC_RAW_SAMPLER | sid.
   Everything else, textures and image views included (3.3), is resolved here as before. The gate (vk_c9_rules.h vk_c9_gate)
   keeps every binding of a stage on the walker while frame lag captures, protection, frame-generation extraction, a sampled
   in-flight frame, translation statistics or a latched mismatch are on. The freeze memo's key carries the gate, the draw's
   snapshot index and the push constants' revision (4.9). VERIFY bit 16 (vk_record_oracle): every deferred binding is also
   resolved the old way into the job's oracle array.

   C9-0 (TOTK_VK_REC_BIND_PROFILE=1, no behaviour change; 7.1): every TOTK_VK_REC_PROFILE_RATE-th frozen stage (default 64) is
   timed per binding kind, outside every 64th frame; each lap's own cost (measured at start) is taken off. Every 64th frame is
   a counting frame instead, untimed: every uniform binding of every frozen stage is classified (deferrable by the C9 rule or
   why not) and its repeats counted (address, size, uniform revision). Review of C9: the classification asks the clean map,
   whose sync could rebuild inside a timed binding, and the repeats were only seen in the 1-in-64 timed stages.
   "[rec-bind]" every 300 frames. */
#include "vk_c9_rules.h"
static uint64_t g_present_n;   /* the presents (defined further down) */
/* P8 R7 (TOTK_VK_REC_FREEZE_DELTA, vk_draw.c r7_plan): r7-plan the try (and the comparison), r7-copy a copied element,
   r7-full a compared element's own resolution (what a copy saves: r7-full minus r7-copy, R7.md 8 c'); listed only with R7 on */
enum { C9P_TEXTURE, C9P_STORAGE_IMAGE, C9P_SAMPLER, C9P_UBO_SNAPSHOT, C9P_UBO_POOL, C9P_UBO_ZERO, C9P_UBO_DEFERRED, C9P_STORAGE, C9P_TEXEL,
       C9P_GENERATED, C9P_KEY, C9P_DESCRIPTORS, C9P_TEMPLATE, C9P_SAVE, C9P_R7_PLAN, C9P_R7_COPY, C9P_R7_FULL, C9P_N };
static const char *const c9p_name[C9P_N] = {"texture", "storage-image", "sampler", "uniform-snapshot", "uniform-pool", "uniform-zero",
    "uniform-deferred", "storage", "texel", "generated", "memo-key", "descriptors", "template", "memo-save", "r7-plan", "r7-copy", "r7-full"};
static struct {
    int spec;                 /* -1 until c9_init: 0 the plain walk, 1 the C9 / C9-0 specialization */
    unsigned kinds;           /* vk_record_bind_kinds() (0: nothing deferred) */
    int prof; uint32_t prof_rate, prof_tick; uint64_t lap_ns;   /* lap_ns: one lap's own cost, taken off each */
    uint64_t ubo_align, max_range;
    const vk_record_spans *hint_spans; int hints[64];   /* the frozen-span check's segment hints (vk_record_resolve), per spans version */
    /* walker counts since the last report */
    uint64_t stages, gated, deferred[2] /* uniform, sampler */, kept[C9_KEEP_N], draws;
    /* C9-0 */
    uint64_t prof_ns[C9P_N], prof_n[C9P_N], prof_stages, prof_hits, count_frames;
    uint64_t u_total, u_deferrable, u_unaligned, u_bias, u_dirty, u_frozen, u_unknown;
    uint64_t rep_total, rep_new, rep_frame; uint32_t rep_used;
    struct { uint64_t a, s, g; } rep[4096];
} C9 = {.spec = -1};
static void c9_draw_init(void) {
    C9.kinds = vk_record_bind_kinds();
    const char *e = getenv("TOTK_VK_REC_BIND_PROFILE"); C9.prof = e && atoi(e) != 0;
    e = getenv("TOTK_VK_REC_PROFILE_RATE"); long rate = e && *e ? atol(e) : 64; C9.prof_rate = rate < 1 ? 1 : rate > 1 << 20 ? 1 << 20 : (uint32_t)rate;
    C9.ubo_align = V.props.limits.minUniformBufferOffsetAlignment ? V.props.limits.minUniformBufferOffsetAlignment : 256;
    C9.max_range = V.props.limits.maxUniformBufferRange;
    if (C9.kinds & VK_C9_SAMP) vk_record_c9_dummies(vk_dummy_sampler());   /* before the first deferred sampler is dispatched */
    e = getenv("TOTK_VK_REC_BIND_WORKER");
    if (e && atoi(e) && !C9.kinds)
        LOGV("recorder bind worker (P6 C9): TOTK_VK_REC_BIND_WORKER=1 has no effect: %s", vk_record_enabled() ? "no kind left (TOTK_VK_REC_BIND_KINDS)" :
             "the recorder's threads are off");
    if (C9.prof) {   /* the cost of one lap (a clock read and its bookkeeping), the least of 8 runs of 256 */
        uint64_t best = UINT64_MAX;
        for (int r = 0; r < 8; r++) {
            uint64_t t0 = host_now_ns(), t = t0;
            for (int i = 0; i < 256; i++) t = host_now_ns();
            uint64_t per = (t - t0) / 256; if (per < best) best = per;
        }
        C9.lap_ns = best;
        LOGV("recorder bind profile (P6 C9-0, TOTK_VK_REC_BIND_PROFILE=1): every %u-th frozen stage timed per binding kind (%llu ns a lap taken off each), "
             "every 64th frame untimed: every uniform binding classified and its repeats counted; [rec-bind] every 300 frames",
             C9.prof_rate, (unsigned long long)C9.lap_ns);
    }
    r7_draw_init(C9.kinds);   /* P8 R7 (vk_draw.c): TOTK_VK_REC_FREEZE_DELTA, behind this gate */
    C9.spec = C9.kinds || C9.prof;
}
/* 1: the draw's frozen spans resolve a (the walker's own check before deferring a uniform: review of C9) */
static int c9_frozen(uint64_t a) {
    const vk_record_spans *sp = g_record_draw->spans;
    if (!sp) return 0;
    if (C9.hint_spans != sp) { C9.hint_spans = sp; memset(C9.hints, 0, sizeof C9.hints); }
    VkBuffer b; uint64_t o, avail;
    return vk_record_resolve(sp, a, 1, &b, &o, &avail, C9.hints);
}
static inline int c9_count_frame(void) { return C9.prof && !(g_present_n % 64); }
static inline int c9_spec(void) {
    if (__builtin_expect(C9.spec < 0, 0)) c9_draw_init();
    return C9.spec;
}
static inline unsigned c9_gate(int stats) {
    return vk_c9_gate(C9.kinds, vk_record_bind_latched(), R.open, stats, vk_lag_capture_on(), g_pt_on, vk_fg_extract_active,
                      vk_inflight_on, g_record_draw->snaps != NULL);
}
static inline uint64_t c9_prof_lap(unsigned category, uint64_t since) {
    uint64_t now = host_now_ns();
    if (category < C9P_N) { uint64_t d = now - since; C9.prof_ns[category] += d > C9.lap_ns ? d - C9.lap_ns : 0; C9.prof_n[category]++; }
    return now;
}
static inline unsigned c9_prof_category(const vk_bind *b) {
    switch (b->dtype) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        if (b->kind == RB_CBUF || b->kind == RB_UBO_PTR) return b->dtype == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? C9P_UBO_SNAPSHOT : C9P_STORAGE;
        if (b->kind == RB_SBUF || b->kind == RB_SBUF_UBO) return C9P_STORAGE;
        return C9P_GENERATED;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: return C9P_TEXEL;
    case VK_DESCRIPTOR_TYPE_SAMPLER: return C9P_SAMPLER;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: return C9P_STORAGE_IMAGE;
    default: return C9P_TEXTURE;
    }
}
/* C9-0: the stage is timed (one in prof_rate, never in a counting frame); 0: not. */
static inline uint64_t c9_prof_begin(void) {
    if (!C9.prof || c9_count_frame() || ++C9.prof_tick < C9.prof_rate) return 0;
    C9.prof_tick = 0; C9.prof_stages++;
    return host_now_ns();
}
/* C9-0, counting frames only (untimed): one uniform binding, classified (deferrable by the C9 rule or why not), and its repeats. */
static void c9_prof_uniform(uint64_t address, uint64_t size, uint64_t range, int bias_ok) {
    C9.u_total++;
    const vk_record_c9_nv *nv = vk_record_c9_nv_ops;
    if (address % C9.ubo_align) C9.u_unaligned++;
    else if (!nv || !nv->ub_clean) C9.u_unknown++;   /* nvn_vk.c without vk_c9_nv.inc: neither the spans' bias nor the clean map */
    else if (!bias_ok) C9.u_bias++;
    else if (!nv->ub_clean(address, range)) C9.u_dirty++;
    else if (!c9_frozen(address)) C9.u_frozen++;
    else C9.u_deferrable++;
    if (C9.rep_frame != g_present_n) { memset(C9.rep, 0, sizeof C9.rep); C9.rep_frame = g_present_n; C9.rep_used = 0; C9.count_frames++; }
    uint64_t g = vk_record_uniform_revision(); C9.rep_total++;
    unsigned h = (unsigned)(((address >> 4) ^ (size * 0x9e3779b1u) ^ (g * 0x85ebca6bu)) & 4095);
    for (unsigned probe = 0; probe < 4096; probe++, h = (h + 1) & 4095) {
        if (C9.rep[h].a == address && C9.rep[h].s == size && C9.rep[h].g == g) return;
        if (!C9.rep[h].a) {
            if (C9.rep_used >= 3072) { C9.rep_new++; return; }   /* full: counted as new */
            C9.rep[h].a = address; C9.rep[h].s = size; C9.rep[h].g = g; C9.rep_used++; C9.rep_new++; return;
        }
    }
}
/* The walker's own resolution of a uniform (record_stage_impl's original lines); returns the C9-0 category. */
static unsigned c9_uniform_walker(const vk_bind *b, uint64_t address, uint64_t size, uint64_t range, vk_record_descriptor *d) {
    if (!address) return C9P_UBO_ZERO;
    if (vk_lag_uniform_read(address, range, V.props.limits.minUniformBufferOffsetAlignment, &d->b) ||
        vk_ub_snapshot_descriptor(address, range, &d->b)) return C9P_UBO_SNAPSHOT;
    return ubo_desc(address, size, &d->b, 0, 0, b->extent, d) ? C9P_UBO_POOL : C9P_UBO_ZERO;
}
/* A uniform binding under c9spec: deferred (raw values; with VERIFY bit 16 also the old path into its oracle entry), or the
   old path. Returns the C9-0 category; *bits gets VK_C9_UBO when deferred. */
static unsigned c9_uniform_binding(const vk_bind *b, uint64_t address, uint64_t size, uint64_t range, vk_record_descriptor *d,
                                   unsigned gate, int bias_ok, int count, vk_record_descriptor *oracle, unsigned *bits) {
    if (count && address) c9_prof_uniform(address, size, range, bias_ok);   /* a counting frame: never inside a timed stage */
    unsigned keep;
    if ((gate & VK_C9_UBO) && address && (b->kind == RB_CBUF || b->kind == RB_UBO_PTR)) {
        if (vk_c9_uniform_defer(address, size, C9.ubo_align, C9.max_range, bias_ok, vk_record_c9_nv_ops->ub_clean, c9_frozen, &keep)) {
            d->raw.unresolved = VK_NULL_HANDLE; d->raw.address = address; d->raw.size = size;
            *bits |= VK_C9_UBO; C9.deferred[0]++;
            if (oracle) { vk_record_descriptor o; memset(&o, 0, sizeof o); (void)c9_uniform_walker(b, address, size, range, &o); oracle->b = o.b; }
            return C9P_UBO_DEFERRED;
        }
        C9.kept[keep]++;
    }
    return c9_uniform_walker(b, address, size, range, d);
}
/* A sampler id under c9spec with samplers deferred (record_stage_impl's SAMPLER / COMBINED_IMAGE_SAMPLER halves). */
static void c9_sampler_binding(vk_record_descriptor *d, int sid, vk_record_descriptor *oracle) {
    d->raw.address = vk_c9_sampler_raw(sid); d->i.sampler = VK_NULL_HANDLE; C9.deferred[1]++;
    if (oracle) { oracle->i.sampler = sid ? vk_samp_by_id(sid) : VK_NULL_HANDLE; if (!oracle->i.sampler) oracle->i.sampler = vk_dummy_sampler(); }
}
void vk_draw_c9_report(uint64_t frame) {
    if (C9.spec <= 0) return;
    if (C9.kinds)
        LOGV("[rec-c9] frame %llu walker, per frame: frozen stages %.1f (gate off %.1f), deferred uniform %.1f sampler %.1f (stages with any %.1f); "
             "walker kept uniform: unaligned %.1f, bias %.1f, dirty %.1f, not in the frozen spans %.1f%s",
             (unsigned long long)frame, C9.stages / 300.0, C9.gated / 300.0, C9.deferred[0] / 300.0, C9.deferred[1] / 300.0, C9.draws / 300.0,
             C9.kept[C9_KEEP_UNALIGNED] / 300.0, C9.kept[C9_KEEP_BIAS] / 300.0, C9.kept[C9_KEEP_DIRTY] / 300.0, C9.kept[C9_KEEP_FROZEN] / 300.0,
             vk_record_bind_latched() ? "; LATCHED: nothing deferred" : "");
    if (C9.prof && (C9.prof_stages || C9.count_frames)) {
        char line[1024]; size_t o = 0;
        unsigned shown = R7.mode ? C9P_N : C9P_R7_PLAN;   /* the R7 categories only with R7 on: the line as before otherwise */
        for (unsigned k = 0; k < shown && o < sizeof line; k++)
            o += (size_t)snprintf(line + o, sizeof line - o, " %s %.0f/%.2f", c9p_name[k], C9.prof_n[k] ? (double)C9.prof_ns[k] / C9.prof_n[k] : 0.0,
                                  C9.prof_stages ? (double)C9.prof_n[k] / C9.prof_stages : 0.0);
        LOGV("[rec-bind] frame %llu (%llu sampled stages, %llu freeze hits; %llu ns a lap taken off): ns per binding / bindings per stage:%s", (unsigned long long)frame,
             (unsigned long long)C9.prof_stages, (unsigned long long)C9.prof_hits, (unsigned long long)C9.lap_ns, line);
        double stage_ns = 0; for (unsigned k = 0; k < C9P_N; k++) stage_ns += (double)C9.prof_ns[k];
        double ps = C9.prof_stages ? (double)C9.prof_stages : 1.0;
        LOGV("[rec-bind] frame %llu: %.0f ns per sampled stage (uniform %.0f, sampler %.0f, texture %.0f); uniform bindings in %llu counting frames: deferrable %llu of %llu "
             "(unaligned %llu, bias %llu, dirty %llu, not in the frozen spans %llu, clean test unavailable %llu); repeats %.1f%% (%llu of %llu)",
             (unsigned long long)frame, stage_ns / ps,
             (double)(C9.prof_ns[C9P_UBO_SNAPSHOT] + C9.prof_ns[C9P_UBO_POOL] + C9.prof_ns[C9P_UBO_ZERO] + C9.prof_ns[C9P_UBO_DEFERRED]) / ps,
             (double)C9.prof_ns[C9P_SAMPLER] / ps, (double)(C9.prof_ns[C9P_TEXTURE] + C9.prof_ns[C9P_STORAGE_IMAGE]) / ps,
             (unsigned long long)C9.count_frames, (unsigned long long)C9.u_deferrable, (unsigned long long)C9.u_total, (unsigned long long)C9.u_unaligned,
             (unsigned long long)C9.u_bias, (unsigned long long)C9.u_dirty, (unsigned long long)C9.u_frozen, (unsigned long long)C9.u_unknown,
             C9.rep_total ? 100.0 * (double)(C9.rep_total - C9.rep_new) / C9.rep_total : 0.0,
             (unsigned long long)(C9.rep_total - C9.rep_new), (unsigned long long)C9.rep_total);
    }
    memset(C9.prof_ns, 0, sizeof C9.prof_ns); memset(C9.prof_n, 0, sizeof C9.prof_n); memset(C9.kept, 0, sizeof C9.kept);
    C9.prof_stages = C9.prof_hits = C9.u_total = C9.u_deferrable = C9.u_unaligned = C9.u_bias = C9.u_dirty = C9.u_frozen = C9.u_unknown = 0;
    C9.rep_total = C9.rep_new = C9.count_frames = 0; C9.stages = C9.gated = C9.deferred[0] = C9.deferred[1] = C9.draws = 0;
}
