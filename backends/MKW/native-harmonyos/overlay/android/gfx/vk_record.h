/* Immutable recorder inputs: position-dependent versions stay on the walk; workers resolve frozen spans and build sets. */
#pragma once
#include "vk_int.h"
#include "nvn_dirty.h"

typedef struct vk_record_spans vk_record_spans;
const vk_record_spans *vk_record_spans_capture(unsigned slot);
uint64_t vk_record_spans_generation(const vk_record_spans *spans); /* mapping identity only; 0 for NULL, never byte authority */
void vk_record_spans_reset(unsigned slot);
int vk_record_resolve(const vk_record_spans *spans, uint64_t address, uint64_t size, VkBuffer *buffer, uint64_t *offset, uint64_t *available, int hints[64]);
int vk_record_storage_aligned(const vk_record_spans *spans, uint64_t address);
int vk_ub_snapshot_descriptor(uint64_t address, uint64_t size, VkDescriptorBufferInfo *out);
uint64_t vk_record_lag_ticket(void);
int vk_record_lag_enabled(void);
int vk_record_lag_native(void); /* includes the isolated native-guard test override */
void vk_record_lag_fail(uint64_t ticket); /* atomic fallback, consumed only after registration joins */
typedef struct { uint64_t lo, hi, max_range; uint32_t reason; } vk_record_lag_intent;
int vk_record_lag_project(const vk_record_spans *spans, VkBuffer buffer, uint64_t offset, uint64_t size,
                          uint64_t ticket, uint32_t reason, vk_record_lag_intent **out, uint32_t *count, uint32_t *capacity);
int vk_record_lag_collect(const vk_record_spans *spans, VkBuffer buffer, uint64_t offset, uint64_t size,
                          uint64_t ticket, uint32_t reason, nvn_dirty_lag_batch *batch,
                          vk_record_lag_intent **out, uint32_t *count, uint32_t *capacity, uint64_t *projected);
void vk_record_lag_register(const vk_record_lag_intent *intents, uint32_t count, uint64_t ticket); /* defer software VAs only */
void vk_record_lag_batch_register(const nvn_dirty_lag_batch *batch, uint64_t ticket, unsigned shard, unsigned nshards);
int vk_lag_read_record(uint64_t address, uint64_t size, VkDeviceSize align, VkDescriptorBufferInfo *out, uint32_t *reason, vk_lag_kind kind);
void vk_gpu_write_record(uint64_t address, uint64_t size);
VkBufferView vk_tbuf_by_id_record(int tid, int writable, VkDescriptorBufferInfo *live, uint32_t *reason);
void vk_record_lag_guard(VkBuffer buffer, uint64_t offset, uint64_t size, uint32_t reason);
void vk_record_memory(uint64_t counts[4]); /* mapped draw/info slab bytes, secondary buffers, worker descriptor pools */

typedef struct {
    VkViewport vp; VkRect2D sc; uint32_t bias_en; float bias[3], blend[4];
    uint32_t cmask[2], wmask[2], ref[2], cull, front, topo, dt, dw, dc, st, sop[2][4], restart;
} vk_record_dynamic;
typedef struct {
    union {
        VkDescriptorBufferInfo b;
        struct { VkBuffer unresolved; uint64_t address, size; } raw; /* null buffer: worker resolves this range */
    };
    VkDescriptorImageInfo i; VkBufferView t;
    VkDescriptorBufferInfo lag_range; uint32_t lag_reason;
    uint32_t binding, element; VkDescriptorType type;
} vk_record_descriptor;
#ifdef TOTK_VK_TESTS
typedef struct { uint64_t address; VkBuffer buffer; uint64_t offset; } vk_record_test_vertex;
typedef struct { uint64_t draws, passes, index_skips, widened, freeze_hits, program_hits; } vk_record_test_counts;
#endif
typedef struct {
    VkPipeline pipeline; VkPipelineLayout layout;
    vk_record_dynamic dynamic;
    struct { VkDescriptorSetLayout layout; VkDescriptorUpdateTemplate update; uint32_t first, count; } sets[2];
    /* Non-null buffer is the walk-selected live range or immutable override; null leaves raw lookup to the worker. */
    struct { uint64_t address, size; VkDeviceSize stride; VkBuffer buffer; VkDeviceSize offset; uint32_t lag_reason; } vertex[17];
    const vk_record_spans *spans;
    uint32_t vertex_mask;
    VkBuffer index; VkDeviceSize index_offset; VkIndexType index_type;
    uint64_t index_address; /* optional unresolved index range; walk-selected handles need no worker lookup */
    uint64_t lag_ticket, index_bytes; uint32_t index_lag_reason;
    uint32_t count, instances, first, base_instance; int32_t vertex_offset;
    VkBuffer indirect; VkDeviceSize indirect_offset;   /* Z-A DrawElementsIndirect: the GPU-read argument record (vk_draw.c record_buffers) */
#ifdef TOTK_GAME_MKW
    vk_mdi_cmd mdi;   /* records != VK_NULL_HANDLE: a counted multi-draw or DrawArraysIndirect, recorded by vk_mdi_emit (vk_draw.c record_buffers) */
    /* P6 C9 (TOTK_VK_REC_BIND_WORKER, docs/design/P6-C9-bind-worker.md 4.2): set by vk_record_draw_begin, c9 by the walker */
    const struct vk_record_snaps *snaps;   /* the snapshot index of this draw's freeze ("snapshot token"); NULL: no uniform deferred */
    uint32_t samp_epoch;                   /* vk_record_sampler_revision() at the freeze (sampler-epoch-moved, information only) */
    uint8_t c9;                            /* VK_C9_UBO / VK_C9_SAMP: kinds of raw values the walker left in this draw's sets */
#endif
    VkDescriptorSet bindless;   /* the slot's bindless pool set (vk_res.c), bound at VK_BINDLESS_SET when a stage indexes the pools */
#ifdef TOTK_VK_TESTS
    vk_record_test_vertex test_vertex;
#endif
} vk_record_draw;

int vk_prog_resolve_record(const prog_t *program, vk_shader *out[6]);
void vk_prog_record_cache_take(uint64_t *hits, uint64_t *misses);
uint64_t vk_record_uniform_revision(void);
int vk_record_uniform_unchanged(uint64_t revision, uint64_t address, uint64_t size);
int vk_record_updates_pending(void);
void vk_record_touch_buffer(uint64_t address, uint64_t size);

/* Translation diagnostics: walking/recording-lock owner only, including the cached exact-"1" env initialization.
   Off mode allocates nothing. The immutable flag can be checked once per draw after vk_xlate_stats_on(). */
extern int vk_xlate_stats_enabled;
int vk_xlate_stats_on(void);
void vk_xlate_recording_stats_frame(uint64_t frame); /* EVERY present, lock held: rotate even empty frames */
int vk_xlate_deferred_slot(unsigned stage, unsigned kind, unsigned slot); /* last bind: kind 0 texture, 1 image, 2 sampler */
enum {
    XLATE_UNIFORM_UNKNOWN = 1u << 0, /* no complete immutable/log byte authority; never count as unchanged content */
    XLATE_UNIFORM_OWNED = 1u << 1,   /* [3],[1] is a comparable authority/version pair for this exact address/extent */
    XLATE_UNIFORM_SNAPSHOT = 1u << 2,
    XLATE_UNIFORM_LOGGED = 1u << 3,
    XLATE_UNIFORM_DIRTY = 1u << 4,   /* [2] valid observation, NOT a per-range content version */
    XLATE_UNIFORM_CAPTURE = 1u << 5  /* existing lag memo retains a reusable selected descriptor */
};
/* Diagnostic-only metadata observer; caller already chose the descriptor. No byte reads, resolution, protection,
   pruning or allocation. Words: [0] flags above; [1] newest overlapping retained inline-update sequence (0 none);
   [2] existing lag memo's dirty observation (global read/write-watch token, not a digest; unrelated writes can change
   it); [3] owned submission-snapshot incarnation (0 for complete log-only authority). UINT64_MAX marks unknown
   words. Only compare [3],[1] as a content-version pair when OWNED; this proves selected authority, not byte equality.
   Descriptor buffer/offset identity is deliberately left to the caller; equal native observations do not prove bytes.
   Missing/evicted canonical-mapping metadata is unknown rather than triggering a new live lookup. */
void vk_xlate_uniform_key(uint64_t address, uint64_t size, uint64_t out[4]);
enum {
    VK_REC_M_UNIFORM, VK_REC_M_BINDING, VK_REC_M_SPAN, VK_REC_M_PROGRAM, VK_REC_M_SIGNATURE,
    VK_REC_M_REGISTRY, VK_REC_M_SAMPLER, VK_REC_M_CHUNK, VK_REC_M_SUBMISSION, VK_REC_M_SHADER,
    VK_REC_M_DIMENSIONS, VK_REC_M_COLD, VK_REC_M_DISABLED, VK_REC_M_N
};
void vk_record_memo_miss(unsigned program, unsigned causes);
void vk_record_memo_saved(unsigned cause);
uint64_t vk_record_sampler_revision(void);
uint64_t vk_record_chunk_id(void);
int vk_record_enabled(void);  /* initialized on walking thread, immutable after first slot */
void vk_record_slot_reset(unsigned slot);  /* slot fence complete and all CPU jobs consumed */
void vk_record_slot_retire(unsigned slot); /* actual GPU/post completion AND submit-owner retirement; publishes returns only */
void vk_record_pass_begin(uint32_t ncolor, const VkFormat *color, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples);
vk_record_draw *vk_record_draw_begin(VkPipeline pipeline, VkPipelineLayout layout);
/* The construction pointer is borrowed until commit/abort; the next begin may grow an unpublished job's array. */
vk_record_descriptor *vk_record_descriptors(vk_record_draw *draw, unsigned set, VkDescriptorSetLayout layout, uint32_t count);
VkDescriptorUpdateTemplate vk_record_template(VkDescriptorSetLayout layout, const vk_record_descriptor *input, uint32_t count); /* walking owner */
void vk_record_draw_commit(void);
void vk_record_draw_abort(void);
void vk_record_pass_flush(void); /* walking owner: dispatch final chunk before closing profiler CPU bookkeeping */
/* Caller selects the entry with cached vk_gpuprof_on; both return 1: parked, 0: empty pass ended.
   Distinct entries leave the disabled core free of token/switch lifetimes across chunk dispatch. */
int vk_record_pass_end(VkCommandBuffer primary);
/* Enabled profiler only: captures the optional end token and emits it after EndRendering on this exact primary,
   now or at assembly. Use this entry even for a NULL token when profiling is enabled. */
int vk_record_pass_end_profiled(VkCommandBuffer primary, const vk_gpuprof_end_token *profile_end);
void vk_record_slot_seal(unsigned slot); /* walking owner detaches immutable pending primaries and flushes queued chunks */
void vk_record_assemble(unsigned slot, int background); /* sole slot-pool owner, before QueueSubmit */
void vk_record_walk_wait(uint64_t ns); /* walking-only join of actual queue publication */
void vk_record_lag_submit(unsigned slot, uint64_t ticket, const nvn_dirty_lag_batch *walking, int background); /* sealed slot only; join arm shards before QueueSubmit */
VkCommandBuffer vk_record_next_primary(void); /* park current rendering primary; begin the next ordered section */
void vk_record_clear(const VkClearAttachment *attachment, const VkClearRect *rect);
void vk_record_timestamp(VkQueryPool pool, uint32_t query, VkPipelineStageFlags2 stage);
void vk_record_dynamic_emit(VkCommandBuffer cb, const vk_record_dynamic *state, vk_record_dynamic *last, int all);
void vk_record_walk_time(uint64_t ns);  /* submission elapsed, excluding GPU waits */
void vk_record_stats(uint64_t frame);
void vk_record_descriptor_walk(uint64_t ns); /* walking owner: complete bind/selection time, not just driver calls */
void vk_record_descriptor_primary(uint64_t sets, uint64_t calls, uint64_t resets); /* serialized primary owner */
void vk_record_primary_pools(int64_t delta); /* primary slots' retained descriptor pools, for the descriptors line */
/* The one descriptor-pool shape of every recorder context and primary slot (vk_record.c). It declares every type a
   backend layout uses: the reflected shader types (vk_reflect.py) and those of the post / presentation / frame-generation
   layouts. A type a pool does not declare has zero capacity, so a layout using it would fail in a fresh pool (DIE);
   vk_desc_layout_fits refuses such a layout where it is created instead, naming the type. */
enum { VK_DESC_POOL_TYPES = 8 };
extern const VkDescriptorPoolSize vk_desc_pool_sizes[VK_DESC_POOL_TYPES];
int vk_desc_layout_fits(const VkDescriptorSetLayoutBinding *bindings, uint32_t count, char *why, size_t size);
/* Descriptor-set stock (TOTK_VK_DESC_STOCK=1, read once with the recorder controls). One stock per owner that
   used to reset its pools each slot generation: take only checks out sets not yet issued this generation (the
   caller rewrites every one), retire rewinds them at that same retirement point and returns a reason when the owner
   must reset the pools it used since the last rebuild (the stock is already invalidated).
   TOTK_VK_DESC_STOCK_MAX_SETS (vk_desc_stock_ceiling, live at the same handoff) is a hard per-owner ceiling: the stock
   never holds more sets; a checkout past it is allocated outside the stock, and the handoff then resets the owner
   (set limit). An owner also keeps at most vk_desc_stock_pool_limit pools: one with more resets and destroys the rest
   (pool limit). Reasons are counted on the descriptors line. */
enum { VK_DESC_STOCK_BATCH = 32, VK_DESC_PRIMARY_POOL_SETS = 4096 /* a primary slot's pool (nvn_vk.c) */ };
enum { VK_DESC_STOCK_OFF, VK_DESC_STOCK_PRESSURE, VK_DESC_STOCK_SET_LIMIT, VK_DESC_STOCK_POOL_LIMIT, VK_DESC_STOCK_REASONS };
typedef struct vk_desc_stock vk_desc_stock;
typedef uint32_t (*vk_desc_stock_alloc)(void *owner, VkDescriptorSetLayout layout, uint32_t count, VkDescriptorSet *out); /* 1..count */
int vk_desc_stock_enabled(void);   /* the launch value */
int vk_desc_stock_want(void);      /* the live value an owner takes at its generation handoff (runtime/live_ctl.h) */
uint32_t vk_desc_stock_ceiling(void);   /* live sets per owner, 0: no ceiling */
uint32_t vk_desc_stock_pool_limit(uint32_t ceiling, uint32_t pool_sets);   /* pools an owner keeps; UINT32_MAX without a ceiling */
VkDescriptorSet vk_desc_stock_take(vk_desc_stock **stock, VkDescriptorSetLayout layout, vk_desc_stock_alloc alloc, void *owner);
int vk_desc_stock_retire(vk_desc_stock *stock, uint32_t ceiling, uint32_t pools, uint32_t pool_sets); /* 0: keep */
void vk_desc_stock_free(vk_desc_stock **stock);   /* the owner switched the stock off: its bookkeeping, not its pools */
void vk_record_descriptor_stock_event(unsigned reason, uint64_t pools_destroyed); /* serialized primary owner */
int vk_record_counter_timestamp(VkQueryPool pool, uint32_t query, VkPipelineStageFlags2 stage);
#ifdef TOTK_GAME_MKW
/* P6 Q1 recorder diagnostics (docs/design/P6-perf-plan.md 9.1.5, 10.2 line Q1; vk_record.c), all off by default and read
   once with the recorder controls: TOTK_VK_REC_PUSH_LOCK=1 (one lock around the recorder's push), TOTK_VK_REC_SERIAL=1
   (one lock around record_job), TOTK_VK_REC_VERIFY=<bits> (1 resolution re-check at assembly, 2 packet immutability),
   TOTK_VK_REC_VERIFY_DIE=1 (the first mismatch aborts). The three entries below are for the stage-2 hooks elsewhere. */
/* Walking owner: what a push template (vk_draw.c push_template) was made of, so the re-check can tell a draw whose
   descriptors that template would write wrong (template-sig). vk_record_template registers its own. No-op unless bit 1. */
void vk_record_verify_template_entries(VkDescriptorUpdateTemplate update, const VkDescriptorUpdateTemplateEntry *entries, uint32_t count);
/* Logs the verify counts of the last 8 frames (vk_draw.c blob_drop / blob_check at a white frame). No-op unless verifying. */
void vk_record_verify_dump(const char *why);
/* A push through TOTK_VK_REC_PUSH_LOCK's lock (for vk_draw.c's own push into the primary, should S1 need it there too). */
void vk_record_cmd_push(VkCommandBuffer cb, VkDescriptorUpdateTemplate update, VkPipelineLayout layout, uint32_t set, const void *data);
/* ---------- P6 C9: binding resolution on the recording workers (docs/design/P6-C9-bind-worker.md) ----------
   TOTK_VK_REC_BIND_WORKER=1 (default off) with recorder threads: the walker freezes raw uniform ranges and sampler ids
   (vk_c9_rules.h) and the workers resolve them; TOTK_VK_REC_BIND_KINDS=<bits> (1 uniform, 2 sampler, 4 worker raw reuse;
   default 7); TOTK_VK_REC_VERIFY bit 16: the walker also resolves every deferred binding the old way, compared at
   assembly (a mismatch latches C9 off for the session); TOTK_VK_REC_BIND_PROFILE=1: per-kind walker timing (C9-0).
   Samplers stay on the walker while P6 A1 tells the game a frame is done before it is (TOTK_OHOS_MKW_ASYNC_LAG=1,
   hle_nvn.c nvn_a1_lag_configured): the game may then re-register a sampler id before a worker resolved it (3.5). */
typedef struct vk_record_snaps vk_record_snaps;
/* nvn_vk.c's side (4.5 items 1-4), registered at load by vk_c9_nv.inc (included at the end of nvn_vk.c); NULL: no uniform
   deferral. Workers call none of these: they resolve from the draw's frozen spans and snapshot index only. */
typedef struct vk_record_c9_nv {
    uint64_t (*snaps_generation)(void);                  /* walker: g_snap_generation */
    vk_record_snaps *(*snaps_build)(void);               /* walker: a malloc'ed copy of the live snapshot table; NULL: out of memory */
    int (*ub_clean)(uint64_t address, uint64_t size);    /* walker: vk_ub_clean.h's map; 1: no rename or dead snapshot can apply */
    int (*spans_aligned)(const vk_record_spans *spans, uint64_t align);   /* every frozen span keeps `align` */
    int (*rename_on)(void);                              /* TOTK_VK_UB_RENAME on: vk_c9_rules.h's pool-snapshot rule holds (else no uniform deferred) */
    void (*counts)(uint64_t out[6]);                     /* walker: clean-map rebuilds, wide, marks, long ranges kept, dead snapshots now, their KiB */
} vk_record_c9_nv;
extern const vk_record_c9_nv *vk_record_c9_nv_ops;
VkSampler vk_samp_peek(int sid, int fresh);   /* vk_res.c: vk_samp_by_id for any thread (per-thread cache; fresh: none) */
unsigned vk_record_bind_kinds(void);          /* the launch kinds; 0 when C9 is off (read with the recorder controls) */
int vk_record_bind_latched(void);             /* a VERIFY bit-16 mismatch switched C9 off */
void vk_record_bind_latch(const char *why);
void vk_record_c9_dummies(VkSampler sampler); /* walker, before the first deferred sampler: what sid 0 / unregistered binds */
/* VERIFY bit 16: the oracle entries of `set` of the draw being built (same indices as its descriptors); NULL: not verifying */
vk_record_descriptor *vk_record_oracle(vk_record_draw *draw, unsigned set);
void vk_draw_c9_report(uint64_t frame);       /* vk_draw.c: the walker's [rec-c9] / [rec-bind] lines, every 300 frames */
/* ---------- P8 (docs/design/P8-recording-cost.md 3.3, 3.4, 4.2), all off by default ----------
   R2 TOTK_VK_REC_TAIL_DRAWS=<n>: nvn_vk.c counts a game submission's draws with its uniform scan (collect_ubos) and hands
   the count over at the start of the replay; vk_draw.c draw() counts each walked draw down; while fewer than the tail
   threshold (TOTK_VK_REC_TAIL_FROM, else threads x TOTK_VK_REC_CHUNK_DRAWS) are left, a new chunk takes at most n draws
   (vk_record.c job_begin). The count is kept only while TAIL_DRAWS or the limited pre-reset (TOTK_VK_REC_PRERESET bit 4)
   is on. */
extern uint32_t vk_record_sub_left;                 /* walker: draws of this game submission not walked yet (0 when unknown) */
void vk_record_submission_draws(uint32_t draws);    /* walker: the game submission's draw count, before its first draw */
int64_t vk_record_submission_left(int64_t left);    /* walker: -1 asks, >= 0 replaces a known count, -2 the walk stops at a wait; -1: unknown */
void vk_record_submission_end(int commit);          /* walker: no count (each game submission begins with it, 0, and ends with it, 1) */
/* M1 (3.3 item 4, TOTK_VK_REC_PROFILE or TOTK_VK_REC_M1_JOIN): the walker's view of a join */
void vk_record_join_census(unsigned slot, uint64_t out[8]);   /* queued chunks / draws: this slot, other slots; taken, not published; tail ones */
void vk_record_slot_assembly(unsigned slot, uint64_t out[2]); /* the slot's last assembly: worker wait / execute + end ns (read after its join) */
/* R11a TOTK_VK_REC_JOIN=drained (docs/design/p8-third/R11.md 13; nvn_vk.c, vk_r11.h): the walker's join at a game submission's
   end, after the slot's seal and handoff: returns once no chunk is queued or in a worker's hands, i.e. every chunk dispatched
   up to the seal is recorded (1: it waited). It never waits for the submit thread's assembly or QueueSubmit. */
int vk_record_drained(void);
/* R7 TOTK_VK_REC_FREEZE_DELTA (docs/design/p8-third/R7.md): vk_draw.c's walker copies a frozen stage's unchanged texture and
   sampler elements from the same shader's last freeze in the same chunk */
int vk_record_freeze_delta(uint32_t *audit_every);   /* 0 off, 1 copy, 2 audit (read once with the recorder controls); *audit_every: TOTK_VK_REC_FREEZE_DELTA_AUDIT */
const vk_record_descriptor *vk_record_committed(uint64_t chunk, uint32_t first, uint32_t count);   /* an earlier draw's range of the building chunk, or NULL */
void vk_record_verify_fail(const char *what);        /* a mismatch found by the walker: stops under TOTK_VK_REC_VERIFY_DIE=1 */
/* R6 TOTK_VK_SNAP_FAST bit 2 (docs/design/p8-third/R6.md 3.3): side work of the walker for idle recording workers (nvn_vk.c
   sf_copy: a capture's plain snapshot copies). begin wakes the parked workers and returns their number, or 0 (no workers,
   TOTK_VK_REC_SERIAL=1, a fork open, chunks queued or taken by a worker: then nothing is open). After a begin that did not
   return 0 the walker must call run exactly once (0 parts too): it publishes the parts, takes parts itself, returns once
   every part has run, and closes the fork. fn(arg, part, who): who 0 the walker, 1.. a worker; parts above 65535 the
   walker runs alone. run_with: the same, and own(own_arg) runs on the walker right after the parts are published, before
   it takes any (its share no worker may do: nvn_vk.c's copies with overlays); run is run_with without one. */
unsigned vk_record_side_begin(void);
void vk_record_side_run(void (*fn)(void *arg, unsigned part, unsigned who), void *arg, unsigned parts);
void vk_record_side_run_with(void (*fn)(void *arg, unsigned part, unsigned who), void *arg, unsigned parts, void (*own)(void *own_arg), void *own_arg);
enum { VK_SIDE_FORKS, VK_SIDE_PARTS_WALKER, VK_SIDE_PARTS_WORKERS, VK_SIDE_HELPERS /* a worker that ran a part of a fork */,
       VK_SIDE_WAIT_NS /* the walker's, for the last parts */, VK_SIDE_WAIT_MAX_NS, VK_SIDE_WORK_NS /* the workers', from waking for it */,
       VK_SIDE_NO_SERIAL, VK_SIDE_NO_OPEN, VK_SIDE_NO_BUSY, VK_SIDE_PUB_SLEPT /* a worker spun 200 us and slept until the parts or the close */,
       VK_SIDE_STALE /* a part finished outside its fork: must be 0 */, VK_SIDE_SOLO, VK_SIDE_STALLS /* tests: sidestall */,
       VK_SIDE_BUSY_OPEN /* a fork opened while chunks were queued or taken: 0 but under the test fault sidebusy */, VK_SIDE_N };
void vk_record_side_stats(uint64_t out[VK_SIDE_N]);  /* since the last call */
#endif
#if defined(TOTK_GAME_MKW) && defined(TOTK_VK_TESTS)
/* P8 host tests (tools/rec_selftest): the building chunk's limit before and after R2 {base limit, limit, draws left at its
   begin, tail applied, job serial (job_begin only)}; the R1 / R2 counters {pre-resets, jobs on a pre-reset context, resets in
   a job, tail chunks, submissions counted, largest tail chunk, refused by the retirement check, parks skipped in a last
   stretch, submissions ended at 0, ended with draws left, walks stopped at a wait}; the controls as read {tail draws,
   threshold, pre-reset bits} */
void vk_record_test_tail(uint64_t out[5]);
void vk_record_test_p8(uint64_t out[11]);
void vk_record_test_p8_config(uint32_t out[3]);
unsigned vk_record_test_undone(unsigned slot);   /* R11a: the slot's dispatched chunks of its generation not published yet (walker) */
#endif
#ifdef TOTK_VK_TESTS
void vk_record_test_descriptor_retained(uint64_t out[4]); /* recorder pools, primary pools, stock sets, bytes per pool */
void vk_record_test_descriptors(uint64_t out[8]); /* sets, allocate calls, resets, walk ns, list ns/count, template ns/count */
void vk_record_test_wakes(uint64_t out[4]); /* TOTK_VK_REC_WAKE_BATCH: walker signals, worker-chained signals, polled hits, parks */
int vk_record_test_descriptor_stock(void); /* isolated real-driver checkout/recycle/batch/pressure fixture */
int vk_record_test_descriptor_ceiling(void); /* the stock ceiling on one recorder context, set live at its handoffs */
void vk_test_descriptor_pools_check(unsigned slot); /* nvn_vk.c: slot's pools may be reset/destroyed now (counted) */
void vk_test_descriptor_pools_stats(uint64_t *checks, uint64_t *violations);
void vk_record_test_stock_events(uint64_t out[VK_DESC_STOCK_REASONS + 1]); /* published resets per reason, pools destroyed */
void vk_record_test_storage(uint64_t values[4]); /* retention budget, reclaimed slots/bytes/secondary CBs */
void vk_record_test_primary_memory(uint64_t values[2]); /* retained primary CBs, reclaimed primary CBs */
void vk_record_test_leases(uint64_t values[4]); /* published active leases, summed worker peak, returned leases, cold resets */
typedef struct {
    uint64_t lease_ns[2], return_ns[2], reset_ns[2], return_batches[2]; /* walking / summed workers */
    uint64_t publish_ns, publications, slab_trim_ns, referenced_bytes;
    uint64_t arena_ns[2], arena_compacts[2]; /* slot / snapshot, walking only */
} vk_record_test_costs;
void vk_record_test_costs_get(vk_record_test_costs *out);
void vk_record_test_arena_costs(vk_record_test_costs *out);
void vk_record_test_counts_get(vk_record_test_counts *out);
uint64_t vk_prog_record_test_hits(void);
void vk_record_test_submit_status(uint64_t *reserved, uint64_t *queued);
void vk_record_test_hold_submit(uint64_t ticket); /* isolated test: retain owner pin after queue publication; 0 releases */
uint64_t vk_record_test_submit_held(void);
void vk_record_test_timing(uint64_t *busy, uint64_t *background_wait);
uint64_t vk_record_test_walk_wait(void);
void vk_record_test_assemble(void);
int vk_record_test_async_submit(void);
int vk_record_test_take_failure(uint64_t ticket);
void vk_record_test_alias(void *address, uint64_t source, uint64_t size);
void vk_record_test_pause_draws(uint32_t minimum);
void vk_record_test_delay(uint32_t maximum_us); /* deterministic varied worker timing; zero disables */
uint64_t vk_record_test_pointer_hits(void);
void vk_record_test_pause(void);
int vk_record_test_wait_paused(void);
void vk_record_test_release(void);
void vk_record_test_flush_jobs(void);
void vk_record_test_native_guards(int enabled); /* isolated read-only input fixture only; never GPU-written host VAs */
void vk_record_test_expect_vertex(uint64_t address, VkBuffer buffer, uint64_t offset);
void vk_record_test_results(uint64_t *checks, uint64_t *failures, uint64_t *resets);
uint64_t vk_record_test_lag_fallbacks(void);
uint64_t vk_record_test_wait_value(void);
/* Fixture-owned atomics remain live through finalizer join; no callback runs in teardown. */
void vk_pool_test_wait_ticket(_Atomic uint64_t *ticket);
void vk_pool_test_pause_after_wait(_Atomic int *waited, _Atomic int *retry);
void vk_pool_test_stats(uint64_t out[4]);
typedef struct { uint64_t lo, hi; VkBuffer buffer; uint64_t offset; } vk_record_test_span;
vk_record_spans *vk_record_test_spans_create(const vk_record_test_span *spans, uint32_t count, int linear);
void vk_record_test_spans_destroy(vk_record_spans *spans);
int vk_record_test_project(const vk_record_spans *spans, VkBuffer buffer, uint64_t offset, uint64_t size,
                            uint32_t reason, int reference, vk_record_lag_intent **out, uint32_t *count, uint32_t *capacity);
#endif
