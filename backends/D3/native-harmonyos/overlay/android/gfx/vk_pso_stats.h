/* Samurai Warriors 5: TOTK_OHOS_PSO_STATS=1 (nvn_vk.c reads it once at device creation; default 0; log-only), pipeline
   creation diagnostics: Mario Kart World's adfb0b0 (its vk_pso_stats.h, TOTK_OHOS_MKW_PSO_STATS there), moved here for
   SW5 only (docs/DESIGN-SW5.md S2, 4.6: every use in vk_draw.c, nvn_vk.c, vk_shader.c and vk_int.h is inside
   #ifdef TOTK_GAME_SW5; this file holds no game gate and is included only there). What it is for on SW5: the pipeline
   cache's hits at a new launch (probe Q1, 8.4 item 1), the first battle's recompiles (8.3, 11 #9) and P6's record. SW5's
   variant names are 77 characters (<key>-<12 hex>, sw5/sw5196608-variants.tsv; the texbuf and attrint variants too), so
   the record's two name forms cover them; mesh-vs and snorm-twin are Mario Kart World's paths and stay 0 here, dc-twin
   only with the timing-only TOTK_OHOS_DC_* experiment (vk_shader.c). The rest is Mario Kart World's text as it was:
   Mario Kart World: TOTK_OHOS_MKW_PSO_STATS=1, pipeline creation diagnostics. The 2026-12-01 offline analysis (visual track, proposal B2, and its review) found that
   every launch makes about 1300 graphics pipelines again, 270-370 of them in two bursts at the race start (frames of
   331-2091 ms, 405-807 draws skipped as "pipeline compiling"), although the Vulkan pipeline cache file loads with
   "context matched" every run and barely grows (2402 -> 2512 KiB). Two things are inferred there, not measured:
   - whether the driver's cache is actually hit (B2). Measured here two ways. VK_EXT_pipeline_creation_feedback's
     VALID and APPLICATION_PIPELINE_CACHE_HIT bits are counted separately (review of B2, fix 1: the hit bit is optional,
     so "valid but never a hit" is inconclusive, not "misses"). And the probe: with pipelineCreationCacheControl (the
     Maleoon 935 has it: mkw-ui-fix3 race.log:1426 "pipelines the driver has to compile: on worker threads") vk_draw.c
     pipe_get first asks the cache alone (FAIL_ON_PIPELINE_COMPILE_REQUIRED) for every new key, so a probe that returns
     a pipeline is a cache hit by definition and one that returns COMPILE_REQUIRED a miss; the build that follows a
     probe miss is a miss too (unless the same pipeline was made meanwhile). The probes' answers are the ground truth,
     the hit bit on answered probes says whether the driver reports hits at all. Creation times are kept per outcome as
     distributions (review of B2, fix 2), and the cache's vkGetPipelineCacheData size with each report after creates.
   - how much of a launch's new pipelines a key list could prewarm (B1; its review, fix 1: "measure coverage first").
     The upstream key record (vk_pso_keys.h, vk_pso_runtime.inc pso_encode, vk_shader.c vk_shader_seed) holds two
     variant names of 64 or 77 characters and a stage word of early tests (bit 0) and alpha function (bits 1-3) only.
     Each new key a draw asks for is put in one class: the first that applies of
       mesh-vs     its vertex shader is a mesh kernel's pass-through "<key>-meshvs" (71 characters: no record holds it);
       tf          a transform feedback capture variant (vk_tf.inc; the record would bring back the plain shader);
       snorm-twin  the fragment shader writes 8-bit SNORM bytes (vk_shader_snorm_out: word bits 16-23);
       dc-twin     a draw-cost twin (vk_shader_dc, TOTK_OHOS_DC_*: bits 5-6);
       early-flip  the early-tests twin (vk_shader_depth_tests: bit 4);
       stencil     a variant reading stencil views as UINT (vk_shader.c, the stencil mask is not recorded);
       pruned-vs   a vertex shader without the stores its fragment shader does not load (vk_shader_prune);
       other       anything else the record cannot hold (a name not of 64 / 77 hex characters, unknown word bits, a
                   vertex shader with a word);
       plain       encodable: a key list could build this very pipeline at the next launch.
   vk_draw.c counts per class the new keys, the time the walker spent on them at the draw ("pipelines made at the
   draw" of the long-frame line: probes, synchronous builds and joins) and the draws they skipped while compiling (graphics
   pipelines only: a mesh kernel's compute pipeline still compiling is in the 300-frame line's "pipeline compiling", not
   here).
   One "[pso-stats]" line per 300 frames (vk_draw.c mtl_present). The pure parts are here, for
   tools/sparse_selftest/t_pso_stats.c on the host; the Vulkan part (the chain) below needs vulkan.h first and is run
   on lavapipe by t_pso_fb_gpu.c. */
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { PSO_CLASS_MESH_VS, PSO_CLASS_TF, PSO_CLASS_SNORM, PSO_CLASS_DC, PSO_CLASS_EARLY_FLIP, PSO_CLASS_STENCIL,
       PSO_CLASS_PRUNED, PSO_CLASS_OTHER, PSO_CLASS_PLAIN, PSO_CLASSES };
static inline const char *pso_class_name(int c) {
    switch (c) {
    case PSO_CLASS_MESH_VS: return "mesh-vs";   case PSO_CLASS_TF: return "tf";
    case PSO_CLASS_SNORM: return "snorm-twin";  case PSO_CLASS_DC: return "dc-twin";
    case PSO_CLASS_EARLY_FLIP: return "early-flip"; case PSO_CLASS_STENCIL: return "stencil";
    case PSO_CLASS_PRUNED: return "pruned-vs";  case PSO_CLASS_OTHER: return "other";
    case PSO_CLASS_PLAIN: return "plain";
    }
    return "?";
}

/* What the classes are decided from: a pipeline key's two shaders (vk_int.h vk_shader). */
typedef struct {
    const char *vs_key, *fs_key;     /* variant names (vk_shader.key, NUL within 80 bytes); fs_key NULL: no fragment shader */
    uint32_t vs_word, fs_word;       /* the word shader_load_k loaded them with (vk_shader.load_word): early tests bit 0,
                                        alpha function 1-3, early-tests twin 4, draw-cost twin 5-6, snorm8 outputs 16-23 */
    uint64_t vs_stencil, fs_stencil; /* vk_shader.stencil_mask: bindings read as stencil views */
    int vs_tf, vs_pruned;            /* vk_shader.tf, vk_shader.vary_pruned */
} pso_class_in;

/* vk_pso_keys.h pso_name: 64 hex digits, or 64 + '-' + 12 (the binding-signature suffix); empty only where optional */
static inline int pso_class_name_ok(const char *p, int optional) {
    size_t n = p ? strnlen(p, 80) : 0;
    if (!n) return optional;
    if (n != 64 && n != 77) return 0;
    for (size_t i = 0; i < n; i++)
        if (i == 64 ? p[i] != '-' : !((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f'))) return 0;
    return 1;
}
static inline int pso_class_of(const pso_class_in *in) {
    size_t n = in->vs_key ? strnlen(in->vs_key, 80) : 0;
    if (n >= 7 && !memcmp(in->vs_key + n - 7, "-meshvs", 7)) return PSO_CLASS_MESH_VS;
    if (in->vs_tf) return PSO_CLASS_TF;
    if (in->fs_word >> 16 & 0xff) return PSO_CLASS_SNORM;
    if (in->fs_word >> 5 & 3) return PSO_CLASS_DC;
    if (in->fs_word >> 4 & 1) return PSO_CLASS_EARLY_FLIP;
    if (in->vs_stencil || in->fs_stencil) return PSO_CLASS_STENCIL;
    if (in->vs_pruned) return PSO_CLASS_PRUNED;
    /* vk_shader_seed: the fragment word at most 15, the vertex word 0 */
    if (in->vs_word || in->fs_word > 15 || !pso_class_name_ok(in->vs_key, 0) || !pso_class_name_ok(in->fs_key, 1))
        return PSO_CLASS_OTHER;
    return PSO_CLASS_PLAIN;
}

/* Creation times: buckets <1, 1-2, 2-4, 4-8, 8-16, 16-32, >=32 ms (host wall time around vkCreateGraphicsPipelines). */
enum { PSO_TIME_BUCKETS = 7 };
static inline unsigned pso_time_bucket(uint64_t ns) {
    unsigned b = 0;
    for (uint64_t edge = 1000000; b < PSO_TIME_BUCKETS - 1 && ns >= edge; edge <<= 1) b++;
    return b;
}

/* The outcome of one vkCreateGraphicsPipelines of pipe_create_kind (a whole pipeline, not a library part). */
enum { PSO_D_PROBE_HIT,     /* a cache-only probe that returned a pipeline: a cache hit by definition */
       PSO_D_PROBE_MISS,    /* a cache-only probe that returned VK_PIPELINE_COMPILE_REQUIRED */
       PSO_D_BUILD_HIT,     /* a build whose feedback is VALID with APPLICATION_PIPELINE_CACHE_HIT */
       PSO_D_BUILD_NONHIT,  /* a build whose feedback is VALID without it (inconclusive alone: the bit is optional) */
       PSO_D_BUILD_NOFB,    /* a build without valid feedback (no extension, or the driver gave none) */
       PSO_D_FAILED,        /* any other error */
       PSO_DISTS };
#define PSO_FB_VALID 0x1u   /* VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT (checked against vulkan.h below) */
#define PSO_FB_HIT   0x2u   /* VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT */
static inline int pso_outcome(int probe, int ok, int compile_required, int chained, uint32_t flags) {
    if (!ok) return probe && compile_required ? PSO_D_PROBE_MISS : PSO_D_FAILED;
    if (probe) return PSO_D_PROBE_HIT;
    if (!chained || !(flags & PSO_FB_VALID)) return PSO_D_BUILD_NOFB;
    return flags & PSO_FB_HIT ? PSO_D_BUILD_HIT : PSO_D_BUILD_NONHIT;
}

typedef struct { uint64_t n, ns, max_ns, driver_ns, bucket[PSO_TIME_BUCKETS]; } pso_time_dist;
static inline void pso_dist_add(pso_time_dist *d, uint64_t ns, uint64_t driver_ns) {
    d->n++; d->ns += ns; d->driver_ns += driver_ns; if (ns > d->max_ns) d->max_ns = ns; d->bucket[pso_time_bucket(ns)]++;
}

/* One report: a window of frames, and the totals since the launch. */
typedef struct {
    uint64_t frame, frames;
    int feedback;                       /* the feedback struct is chained (switch on and the extension enabled) */
    pso_time_dist d[PSO_DISTS];         /* this window's creates by outcome */
    uint64_t probe_valid, probe_hit_bit;   /* this window's answered probes with valid feedback / with the hit bit */
    uint64_t keys[PSO_CLASSES], key_ns[PSO_CLASSES], skips[PSO_CLASSES];   /* new keys at the draw by class */
    /* since the launch */
    uint64_t t_probe_hit, t_probe_miss, t_probe_valid, t_probe_hit_bit, t_builds, t_build_valid, t_build_hit, t_keys, t_plain;
    int64_t cache_bytes;                /* vkGetPipelineCacheData size, -1: no cache or the query failed */
    uint64_t cache_frame;               /* the frame of that query */
    double cache_query_ms;              /* its time, when it was made for this report; < 0: not made */
} pso_stats_window;

/* What the hit bit can be trusted for, from the totals. */
static inline const char *pso_stats_verdict(const pso_stats_window *w) {
    if (!w->feedback) return "no feedback struct (VK_EXT_pipeline_creation_feedback not offered): probe answers only";
    if (!w->t_probe_valid && !w->t_build_valid)
        return w->t_probe_hit + w->t_probe_miss + w->t_builds ? "feedback never valid: probe answers only" : "no creates yet";
    if (w->t_probe_valid && !w->t_probe_hit_bit && w->t_build_hit)
        return "probes answered from the cache carry no hit bit, builds do: the driver reports hits on builds only";
    if (w->t_probe_valid && !w->t_probe_hit_bit)
        return "probes answered from the cache carry no hit bit: the driver does not report hits, count the probe answers";
    if (!w->t_probe_hit_bit && !w->t_build_hit) return "no hit bit seen yet: inconclusive (the bit is optional)";
    return "the driver reports cache hits";
}

/* pst_, not pso_: vk_pso_keys.h, which vk_draw.c includes as well, has a pso_put of its own */
static inline __attribute__((format(printf, 4, 5))) size_t pst_put(char *b, size_t size, size_t o, const char *fmt, ...) {
    if (o >= size) return o;
    va_list a; va_start(a, fmt); int n = vsnprintf(b + o, size - o, fmt, a); va_end(a);
    return n < 0 ? o : o + (size_t)n;
}
static inline size_t pst_put_dist(char *b, size_t size, size_t o, const char *name, const pso_time_dist *d) {
    o = pst_put(b, size, o, "%s %llu", name, (unsigned long long)d->n);
    if (!d->n) return o;
    o = pst_put(b, size, o, " [");
    for (unsigned i = 0; i < PSO_TIME_BUCKETS; i++) o = pst_put(b, size, o, "%s%llu", i ? "/" : "", (unsigned long long)d->bucket[i]);
    return pst_put(b, size, o, "] sum %.1f max %.1f driver %.1f", d->ns / 1e6, d->max_ns / 1e6, d->driver_ns / 1e6);
}
/* The "[pso-stats]" line into b (always NUL-terminated); returns its length (>= size: cut). */
static inline size_t pso_stats_format(char *b, size_t size, const pso_stats_window *w) {
    if (!size) return 0;
    b[0] = 0;
    const pso_time_dist *d = w->d;
    size_t o = pst_put(b, size, 0, "[pso-stats] frame %llu, last %llu frames: probes answered by the cache %llu (feedback valid %llu, hit bit %llu), "
                       "compile required %llu; builds %llu (feedback %s: valid %llu, hit bit %llu), failed %llu; create ms "
                       "[<1/1-2/2-4/4-8/8-16/16-32/>=32]: ",
                       (unsigned long long)w->frame, (unsigned long long)w->frames, (unsigned long long)d[PSO_D_PROBE_HIT].n,
                       (unsigned long long)w->probe_valid, (unsigned long long)w->probe_hit_bit, (unsigned long long)d[PSO_D_PROBE_MISS].n,
                       (unsigned long long)(d[PSO_D_BUILD_HIT].n + d[PSO_D_BUILD_NONHIT].n + d[PSO_D_BUILD_NOFB].n), w->feedback ? "on" : "off",
                       (unsigned long long)(d[PSO_D_BUILD_HIT].n + d[PSO_D_BUILD_NONHIT].n), (unsigned long long)d[PSO_D_BUILD_HIT].n,
                       (unsigned long long)d[PSO_D_FAILED].n);
    static const char *const names[PSO_DISTS] = {"probe hit", "probe miss", "build hit", "build valid non-hit", "build no feedback", "failed"};
    for (int i = 0; i < PSO_DISTS; i++) { if (i) o = pst_put(b, size, o, ", "); o = pst_put_dist(b, size, o, names[i], &d[i]); }
    o = pst_put(b, size, o, "; new keys at the draw by class (keys/ms at the draw/skipped draws):");
    for (int c = 0; c < PSO_CLASSES; c++)
        o = pst_put(b, size, o, "%s %s %llu/%.1f/%llu", c ? "," : "", pso_class_name(c), (unsigned long long)w->keys[c], w->key_ns[c] / 1e6,
                    (unsigned long long)w->skips[c]);
    o = pst_put(b, size, o, "; since launch: probes %llu hit %llu miss (hit bit %llu of %llu valid), builds %llu (valid %llu, hit bit %llu), "
                "new keys %llu (plain %llu, %.0f%%); ",
                (unsigned long long)w->t_probe_hit, (unsigned long long)w->t_probe_miss, (unsigned long long)w->t_probe_hit_bit,
                (unsigned long long)w->t_probe_valid, (unsigned long long)w->t_builds, (unsigned long long)w->t_build_valid,
                (unsigned long long)w->t_build_hit, (unsigned long long)w->t_keys, (unsigned long long)w->t_plain,
                w->t_keys ? 100.0 * (double)w->t_plain / (double)w->t_keys : 0.0);
    if (w->cache_bytes < 0) o = pst_put(b, size, o, "pipeline cache data: none (no cache, or the size query failed)");
    else {
        o = pst_put(b, size, o, "pipeline cache data %lld KiB at frame %llu", (long long)(w->cache_bytes >> 10), (unsigned long long)w->cache_frame);
        if (w->cache_query_ms >= 0) o = pst_put(b, size, o, " (query %.2f ms)", w->cache_query_ms);
    }
    o = pst_put(b, size, o, "; %s", pso_stats_verdict(w));
    if (o >= size) b[size - 1] = 0;
    return o;
}

#ifdef VK_VERSION_1_3
_Static_assert(PSO_FB_VALID == VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT, "feedback valid bit");
_Static_assert(PSO_FB_HIT == VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT, "feedback cache hit bit");
/* Chains VkPipelineCreationFeedbackCreateInfo in front of ci's chain: one feedback for the pipeline and one per stage
   (stages has room for ci->stageCount; a count equal to stageCount is valid before and after Vulkan 1.3's relaxation).
   The create info is otherwise unchanged, so the pipeline is the same one (t_pso_fb_gpu.c checks that on lavapipe). */
static inline void pso_feedback_chain(VkGraphicsPipelineCreateInfo *ci, VkPipelineCreationFeedbackCreateInfo *fb,
                                      VkPipelineCreationFeedback *pipe, VkPipelineCreationFeedback *stages) {
    memset(pipe, 0, sizeof *pipe);
    if (ci->stageCount) memset(stages, 0, ci->stageCount * sizeof *stages);
    *fb = (VkPipelineCreationFeedbackCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, ci->pNext, pipe,
                                                 ci->stageCount, ci->stageCount ? stages : NULL};
    ci->pNext = fb;
}
#endif
