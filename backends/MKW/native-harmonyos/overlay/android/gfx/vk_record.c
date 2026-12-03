/* Graphics secondary recording. Queue ownership is transferred under rec_mu; no worker reads guest state. */
#include "vk_record.h"
#include "nvn_dirty.h"
#include "nvn_hmap.h"
#include "../../runtime/frame_timeline.h"
#include "game_ns2_epd.h"   /* GAME_NS2_EPD: Ocarina of Time and Mario Kart World (docs/review/p1-oot-conditionals.md) */
#ifdef TOTK_GAME_MKW
#include "vk_record_snaps.h"   /* P6 C9: the snapshot index a draw's deferred uniforms resolve against */
#include "vk_c9_rules.h"       /* P6 C9: the walker / worker rules of the bind-worker split */
#endif
#include <errno.h>
#include <sys/mman.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define REC_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(REC_ASAN)
#include <sanitizer/asan_interface.h>
#define STORAGE_POISON(p, n) __asan_poison_memory_region((p), (n))
#define STORAGE_UNPOISON(p, n) __asan_unpoison_memory_region((p), (n))
#else
#define STORAGE_POISON(p, n) ((void)0)
#define STORAGE_UNPOISON(p, n) ((void)0)
#endif
#ifdef TOTK_VK_TESTS
#include <time.h>
#endif

enum { REC_WORKERS = 4, REC_RING = 32 /* nvn_vk.c RING_MAX: the ring index is used here unchecked (8 until oot-a102; cells past the ring's length stay unused) */, REC_DS_CACHE = 2048, REC_POOL_SETS = 1024, REC_GUARD_CACHE = 128 };
enum { REC_STORAGE_CLASSES = 24, REC_STORAGE_MIN = 256, REC_STORAGE_SLAB = 1 << 20 };
typedef struct rec_storage_block {
    struct rec_storage_block *next; struct rec_storage_slab *slab; size_t bytes;
    _Alignas(16) unsigned char data[];
} rec_storage_block;
typedef struct rec_storage_slab {
    struct rec_storage_slab *next; size_t bytes, used, live;
    _Alignas(16) unsigned char data[];
} rec_storage_slab;
typedef struct {
    rec_storage_slab *slabs; rec_storage_block *free[REC_STORAGE_CLASSES]; uint64_t bytes;
} rec_storage;
typedef struct {
    const vk_record_spans *spans; VkBuffer buffer; uint64_t offset, size; uint32_t reason;
} rec_guard;
typedef struct {
    uint32_t before;
    enum { REC_CLEAR, REC_TIMESTAMP } kind;
    union {
        struct { VkClearAttachment attachment; VkClearRect rect; } clear;
        struct { VkQueryPool pool; uint32_t query; VkPipelineStageFlags2 stage; } timestamp;
    };
} rec_event;
typedef struct rec_job {
    struct rec_job *all_next, *pass_next, *queue_next, *batch_next;
    vk_record_draw *draw; vk_record_descriptor *info;
    uint32_t count, limit, capdraw, ninfo, capinfo, info_mark, slot, ncolor;
    VkFormat color[8], depth, stencil; VkSampleCountFlagBits samples;
    VkCommandBuffer cb; atomic_int done; int parallel;
    rec_event *event; uint32_t nevent, capevent;
    uint64_t generation, reset_time, id, ready_ns;
    uint8_t small_draw_uses, small_info_uses; /* consecutive oversized packet uses, capped at32 */
    uint64_t frame; /* immutable originating walk, also used after worker queueing */
    rec_guard *guards; uint32_t nguards, capguards, *guard_cache; uint64_t guard_ticket; int registering;
    vk_record_lag_intent *projected; uint32_t nprojected, capprojected;
    nvn_dirty_lag_batch units; const nvn_dirty_lag_batch *registration;
    uint32_t shard, nshards; uint64_t projected_ranges, prep_ns;
#ifdef TOTK_GAME_MKW
    /* P6 Q1 TOTK_VK_REC_VERIFY (rec_verify below): what the recording thread bound per draw, its resolved descriptors
       per draw-set, the packet digest taken at dispatch, and the mismatches the recording thread saw itself */
    struct rv_draw *rv; struct rv_ent *rvinfo; uint32_t caprv, caprvinfo, nrvinfo, rv_worker;
    uint64_t rv_packet; uint32_t rv_local[24]; int dispatched, rv_valid;
    vk_record_descriptor *c9o; uint32_t capc9o;   /* P6 C9 VERIFY bit 16: the walker's own resolution of each deferred descriptor, j->info's indices */
    uint32_t p8_base, p8_left; int p8_tail;       /* P8 R2 (walker): the limit before the tail rule, draws left at job_begin, the rule applied */
#ifdef TOTK_VK_TESTS
    uint64_t p8_serial;                           /* P8 host test: job_begin's count */
#endif
#endif
} rec_job;
typedef struct rec_pass {
    struct rec_pass *all_next, *next; rec_job *jobs; VkCommandBuffer primary;
    uint32_t draws;
} rec_pass;
/* The launch-time profiler switch is immutable before any job/pass allocation.
   Only enabled runs allocate these tails; disabled objects retain the original
   sizes/member offsets, including the inline registrar array and slot stride. */
typedef struct {
    rec_job job;
    VkQueryPool pool; uint32_t query; /* this secondary's own immutable stats query */
} rec_profile_job;
typedef struct {
    rec_pass pass;
    vk_gpuprof_end_token end; /* assembler never reads the walking profiler */
} rec_profile_pass;
#ifdef TOTK_GAME_MKW
/* P6 C9 worker counts, per recording context, published once per job (record_job): the uniform paths (C9_U_*), then */
enum { C9C_SAMPLERS = C9_U_N, C9C_SAMP_DUMMY, C9C_SAMP_MOVED, C9C_REUSE_HIT, C9C_REUSE_TRY, C9C_N };
/* P6 C9-4 raw reuse: the raw descriptors a set index was last resolved from and what they resolved to */
typedef struct {
    vk_record_descriptor *raw, *res; uint32_t cap, count, epoch; int valid;
    VkDescriptorSetLayout layout; VkDescriptorUpdateTemplate update; const vk_record_spans *spans; const vk_record_snaps *snaps;
} rec_c9_reuse;
#endif
typedef struct rec_context {
    uint32_t lease_head, lease_tail, ncb;
    struct rec_context *retired_next; int retired; /* rec_mu: return-list publication */
    VkDescriptorPool *dp; uint32_t ndp, capdp, curdp, sets;
    uint64_t descriptor_sets, descriptor_calls, descriptor_resets;
    uint64_t stock_events[VK_DESC_STOCK_REASONS + 1];   /* per reason, then pools destroyed; published with the counts */
    vk_desc_stock *stock; /* TOTK_VK_DESC_STOCK=1 only */
    int stock_on;         /* this owner's stock policy, switched only at its generation handoff (descriptors_recycle) */
    struct {
#ifdef TOTK_GAME_MKW
        uint64_t hash[2]; VkDescriptorSetLayout layout; uint32_t count;
        uint32_t stamp;       /* P8 R1: the entry is live while it equals the context's cache_stamp (in count's padding: 64 bytes) */
        VkDescriptorSet set;
#else
        uint64_t hash[2]; VkDescriptorSetLayout layout; uint32_t count; VkDescriptorSet set;
#endif
        uint64_t guard_ticket; const vk_record_spans *guard_spans;
#ifdef TOTK_GAME_MKW
        uint64_t rv_digest;   /* P6 Q1 verify: what the set holds (written only under TOTK_VK_REC_VERIFY bit 1) */
#endif
    } cache[REC_DS_CACHE];
    uint64_t generation;
    VkDescriptorBufferInfo zero;
    vk_record_descriptor *info; uint32_t capinfo;
    const vk_record_spans *spans; int hints[64];
    vk_record_descriptor *pushed[2]; uint32_t cappushed[2];   /* oot-a121 TOTK_OHOS_PUSHDESC: what push_set last pushed at set 0 / 1, resolved */
    uint64_t a121_n[4];   /* oot-a121: sets pushed, pushes left out, sets written, sets reused (published with the descriptor counts) */
#ifdef TOTK_GAME_MKW
    struct rv_draw *rv_cur; uint32_t rv_i, rv_s;   /* P6 Q1 verify: the draw / set record_job is binding (NULL: not verifying) */
    const vk_record_draw *c9_draw;                 /* P6 C9: the draw record_job is binding (its raw values' frozen inputs) */
    uint64_t c9n[C9C_N]; rec_c9_reuse c9r[2];      /* P6 C9: counts (published by record_job), raw reuse per set index */
    /* P8 R1 (TOTK_VK_REC_PRERESET): the descriptor-set cache's live stamp (bit 2: a reset bumps it instead of a memset);
       prepared: reset at a park after its slot retired, nothing recorded since (record_job's generation handoff skips it);
       retired_gen: the generation vk_record_slot_retire last published this context's leases for (rec_mu), which the
       pre-reset checks besides ncb == 0 (its slot's generation retired: no GPU or submit-thread use is left) */
    uint32_t cache_stamp; int prepared; uint64_t retired_gen;
    /* P8 M1 (3.3 item 5, TOTK_VK_REC_PROFILE): this worker's per-draw segments, 1 draw in 8 timed (x8), published per job */
    uint64_t m1w[9], m1w_seq, m1w_timed; int m1w_on;
#endif
} rec_context;
static rec_context *contexts[REC_WORKERS + 1][REC_RING]; /* context zero belongs to the walking thread */
typedef struct {
    VkCommandBuffer cb; uint32_t next; uint64_t last_use; int dirty;
} rec_command;
typedef struct {
    VkCommandPool pool; rec_command *command;
    uint32_t capacity, ready, vacant, live, in_use, peak, recent_peak;
    uint64_t next_maintenance, returns, cold_resets, batches, lease_ns, return_ns, reset_ns;
    rec_context *retired_head, *retired_tail; /* rec_mu; all remaining fields recording-owner-only */
    pthread_t owner; int owner_set;
} rec_commands;
static rec_commands command_owner[REC_WORKERS + 1];
static _Atomic int command_returns[REC_WORKERS + 1];
static _Atomic uint64_t command_epoch, return_publications, return_publish_ns;
static struct {
    _Atomic uint64_t in_use, peak, returns, cold_resets, batches, lease_ns, return_ns, reset_ns;
} command_stats[REC_WORKERS + 1];
static struct {
    rec_job *jobs, *cursor; rec_pass *passes, *pass_cursor, *pending; uint64_t generation, sealed_generation, sealed_ticket, frame;
    nvn_dirty_lag_batch units; rec_job registrars[REC_WORKERS];
    rec_storage draw_storage, info_storage;
    unsigned prune_uses;
#ifdef TOTK_GAME_MKW
    uint64_t m1_wait, m1_exec;   /* P8 M1: this slot's last assembly (worker wait, execute + end ns), its assembler's */
#endif
} slots[REC_RING];
static pthread_mutex_t rec_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rec_work = PTHREAD_COND_INITIALIZER, rec_done = PTHREAD_COND_INITIALIZER;
/* Sleepers on rec_work / rec_done, counted under rec_mu: signal only when someone actually waits. Bionic's
   pthread_cond_signal/broadcast make a futex syscall even with no waiter, and the walker paid that kernel wake path
   in dispatch_building for every batch (~2 % of its time on the Thor). Waiters re-check their condition under
   rec_mu before sleeping, so a skipped signal can never be a lost wakeup. */
static unsigned rec_work_waiters, rec_done_waiters;
/* TOTK_VK_REC_WAKE_BATCH (default 0 = off: every enqueue with a parked worker signals one). n >= 1: the walker signals
   only when no worker is already on its way to the queue (a signalled worker not yet running, or one polling it), and
   a worker that takes a batch and leaves more queued wakes the next parked worker itself, so a burst of chunks costs
   the walker one futex wake. n >= 2 also lets a worker that found the queue empty poll it for up to n µs before it
   parks, so a chunk published meanwhile needs no wake at all. Live (runtime/live_ctl.h): read at each enqueue and each
   time a worker finds the queue empty. All under rec_mu: rec_wake_pending counts signals whose worker has not yet
   taken rec_mu again (each wake, spurious or not, takes one off, so it never overstates the workers on their way:
   a signal under rec_mu with a parked, unsignalled waiter always wakes one), rec_spinning the polling workers. A
   queued batch therefore always has a worker that will look at the queue before it parks. */
static unsigned rec_wake_pending, rec_spinning;
static _Atomic uint32_t rec_queue_seq;   /* enqueues so far: what polling workers watch (written under rec_mu) */
static uint64_t rec_wakes_walker, rec_wakes_chain, rec_spin_hits, rec_parks;   /* per-300 report, under rec_mu */
static int rec_wake_launch;
static totk_live_cache rec_wake_live;
static int rec_wake_batch(void) { return totk_live_cached(&rec_wake_live, "TOTK_VK_REC_WAKE_BATCH", rec_wake_launch); }
static rec_job *queue_head, *queue_tail, *pass_head, *pass_tail, *building;
static rec_pass *pending_head, *pending_tail;
static rec_job *small_head, *small_tail; static uint32_t small_jobs, small_draws;
static rec_job *guard_building;
static uint32_t current_slot, chunk_draws = 128, lead_draws = 32, inline_draws, pass_draws;
static int threads = -1, ds_off, dyn_off, vma_names, descriptor_stock;
static uint32_t descriptor_stock_max;   /* TOTK_VK_DESC_STOCK_MAX_SETS launch value, 0: no ceiling */
static struct {
    uint32_t ncolor; VkFormat color[8], depth, stencil; VkSampleCountFlagBits samples;
} pass;
static uint64_t busy_ns[REC_WORKERS], chunks_parallel, chunks_inline, passes_parallel, passes_inline;
static uint64_t next_chunk_id;
static uint64_t wait_ns, walk_ns, walk_wait_mark, inline_ns, execute_ns, reset_ns, worker_reset_ns, job_ns;
static uint64_t ready_delay_ns, service_ns, max_ready_delay_ns, max_service_ns, jobs_serviced;
static uint64_t join_jobs, join_draws, join_reset_ns, max_join_draws;
static uint64_t join_passes, join_pass_draws, max_join_pass_draws;
static uint64_t background_wait_ns, background_slots;
static uint64_t guard_jobs, guard_intents, guard_units, guard_prep_ns, guard_merge_ns, guard_service_ns, guard_wait_ns, guard_critical_ns;
static int pass_parallel;
#ifdef TOTK_GAME_MKW
/* ---------- P8 (docs/design/P8-recording-cost.md 3.4, 4.2), off by default, read once with the recorder controls ----------
   TOTK_VK_REC_PRERESET=<bits> (R1). 1: a worker about to park first takes back the secondary leases of slots that retired
   (commands_recycle) and resets each of its contexts whose leases all came back (descriptor pools or stock, the set cache,
   the frozen-input memos): such a context recorded nothing since its slot retired, so no GPU work uses its sets any more
   (vk_record_slot_reset's own precondition), and the first job of the slot's next generation skips record_job's reset.
   A context still holding leases (its slot in flight) is never touched; the walker resetting the slot meanwhile touches no
   context (contexts[worker][*] are the worker's own). Besides ncb == 0 the context's last retired generation must be its
   generation (retired_gen, published with its leases by vk_record_slot_retire): a context failing that is left alone and
   counted ("refused" in [rec-p8]; a red [rec-verify] line, and TOTK_VK_REC_VERIFY_DIE=1 stops). The contexts go in ring
   order from the slot after the walker's current one (the next the walker reuses), the walker's own context 0 never.
   2: the set cache clears by bumping a stamp, not by a 2048-entry memset. 1 implies 2 (the doc's TOTK_VK_REC_PRERESET=1).
   4: limited (implies 1): at most one context per park, and none while the walker is in a game submission's last
   stretch (fewer than the tail threshold of its draws left), where a worker parks between tail chunks often and a reset
   (~80 us, ~145 us with a pool reset) would hold the next chunk back. TOTK_VK_REC_SERIAL=1 serializes the pre-reset with
   record_job (its pool and command-buffer calls are recording too).
   TOTK_VK_REC_TAIL_DRAWS=<n> (R2, 0 off, else 16-512: below 16 a tail chunk would join the small-chunk batches, up to 4
   chunks or 32 draws to one worker, and the cut would be lost): a chunk begun while fewer than the tail threshold of the
   game submission's draws are left to walk takes at most n draws (vk_record_sub_left; nvn_vk.c / vk_draw.c), so the
   workers share the submission's last stretch instead of one of them recording a long last chunk the walker then waits
   for at the join. TOTK_VK_REC_TAIL_FROM=<draws> (1-8192): the threshold; unset or 0: threads x TOTK_VK_REC_CHUNK_DRAWS
   (2 x 128 = 256 by default; with 2 workers the last full chunk is still recording at the join below about 4 chunks,
   docs/design/P8-recording-cost.md, the second batch's review). The walker's count of a game submission exists only while
   TAIL_DRAWS or the limited pre-reset is on (vk_record_submission_draws is a no-op otherwise).
   TOTK_VK_REC_FREEZE_DELTA=<0|1|2> (R7, docs/design/p8-third/R7.md; any other value: 0 and a red line): read here, used by
   vk_draw.c's walker (vk_record_freeze_delta, cached by vk_draw_c9.inc c9_draw_init). 1: a freeze-memo miss of the same
   shader in the same chunk copies the unchanged texture and sampler elements from that shader's last freeze
   (vk_record_committed hands out the range, checked against the building chunk's id and this draw's info mark); 2: audit,
   no change of behaviour: every stage resolved as before, the elements R7 would copy counted and compared byte for byte.
   TOTK_VK_REC_FREEZE_DELTA_AUDIT=<n> (1-65536, 0 off): with 1, every n-th stage that would copy is resolved as before
   and compared instead. */
enum { P8_PRERESET = 1, P8_STAMP = 2, P8_LIMITED = 4 };
static int p8_preset;              /* P8_PRERESET | P8_STAMP | P8_LIMITED */
static int p8_freeze_delta; static uint32_t p8_freeze_audit;   /* R7: TOTK_VK_REC_FREEZE_DELTA, TOTK_VK_REC_FREEZE_DELTA_AUDIT */
static uint32_t p8_tail_draws, p8_tail_from;   /* 0: off; 0: threads x chunk_draws */
static int p8_count_on;            /* the walker keeps a game submission's draws-left count (TAIL_DRAWS or P8_LIMITED) */
uint32_t vk_record_sub_left;       /* walker */
static int p8_sub_known;           /* walker: vk_record_sub_left is this submission's count */
static uint64_t p8_tail_chunks, p8_tail_max, p8_subs_counted;   /* walker */
static uint64_t p8_end_exact, p8_end_left, p8_end_left_draws, p8_parked;   /* walker: submissions ended with the count 0 / not 0 (draws), walks parked */
static _Atomic uint64_t p8_prereset_ctx, p8_prereset_ns, p8_prepared_jobs, p8_job_resets, p8_refused, p8_skipped_tail;
static _Atomic int p8_walker_tail;     /* walker -> workers (P8_LIMITED): the walker is in a game submission's last stretch */
static rec_job *p8_taken[REC_WORKERS + 1];   /* rec_mu, M1: each worker's batch from its take to its publication */
static _Atomic unsigned p8_next_slot;  /* walker -> workers: the slot after the walker's current one (the pre-reset's first) */
/* P8 R6 (docs/design/p8-third/R6.md 3.3; vk_record_side_begin / vk_record_side_run below record_worker's helpers): one fork of
   the walker's side work at a time. The open fork's parts are claimed by compare-and-swap of one word holding its epoch,
   its number of parts and the next part, so a worker that read an older fork's word can never take a part of a newer one
   (its swap fails: the epoch or the count differs), and a part is counted done only in its own fork's epoch. */
typedef void (*p8_side_fn)(void *arg, unsigned part, unsigned who);
static struct {
    uint32_t epoch, served[REC_WORKERS + 1]; int open, walker_waiting;   /* rec_mu (epoch: written by the walker only) */
    _Atomic uint64_t claim;      /* epoch << 32 | parts << 16 | next part (release by the walker's publication) */
    _Atomic uint64_t finished;   /* epoch << 32 | parts done */
    _Atomic(p8_side_fn) fn; _Atomic(void *) arg;
    _Atomic uint32_t closed;     /* the last epoch closed (release) */
    _Atomic int open_now;        /* open, for p8_prereset (relaxed) */
    _Atomic int pub_waiters;     /* workers asleep on p8_side_pub (changed under rec_mu; seq_cst against the claim word) */
    _Atomic uint64_t n[VK_SIDE_N];
#ifdef TOTK_VK_TESTS
    _Atomic uint32_t published, split_parts;   /* TOTK_VK_REC_TEST_INJECT=sidestall / sidesplit */
#endif
} p8s;
static pthread_cond_t p8_side_done = PTHREAD_COND_INITIALIZER;   /* rec_mu: the walker waits for a fork's last parts */
static pthread_cond_t p8_side_pub = PTHREAD_COND_INITIALIZER;    /* rec_mu: a worker that spun 200 us waits for the parts (or the close) */
static uint32_t p8_threshold(void) { return p8_tail_from ? p8_tail_from : (uint32_t)threads * chunk_draws; }
static void p8_init(void) {
    const char *e = getenv("TOTK_VK_REC_PRERESET"); int bits = e && *e ? atoi(e) & 7 : 0;
    if (bits & P8_LIMITED) bits |= P8_PRERESET;
    if (bits & P8_PRERESET) bits |= P8_STAMP;
    p8_preset = bits;
    e = getenv("TOTK_VK_REC_TAIL_DRAWS");
    if (e && *e) {
        long n = atol(e); p8_tail_draws = n <= 0 ? 0 : n < 16 ? 16 : n > 512 ? 512 : (uint32_t)n;
        if (n > 0 && n < 16) LOGV("recorder P8: TOTK_VK_REC_TAIL_DRAWS=%ld raised to 16 (a smaller tail chunk goes into the small-chunk batches)", n);
    }
    e = getenv("TOTK_VK_REC_TAIL_FROM"); if (e && *e) { long n = atol(e); p8_tail_from = n < 0 ? 0 : n > 8192 ? 8192 : (uint32_t)n; }
    p8_count_on = p8_tail_draws || (p8_preset & P8_LIMITED);
    if (p8_preset || p8_tail_draws)
        LOGV("recorder P8: TOTK_VK_REC_PRERESET=%d (%s), TOTK_VK_REC_TAIL_DRAWS=%u (%s), tail threshold %u draws (TOTK_VK_REC_TAIL_FROM=%u%s)", p8_preset,
             p8_preset & P8_LIMITED ? "limited: one retired slot's context per park, none in a submission's last stretch; set cache cleared by stamp" :
             p8_preset & P8_PRERESET ? "workers reset retired slots' contexts before parking; set cache cleared by stamp" :
             p8_preset & P8_STAMP ? "set cache cleared by stamp; contexts reset in the job as before" : "off",
             p8_tail_draws, p8_tail_draws ? "chunks shrink while fewer than the threshold of the submission's draws are left" : "off",
             p8_threshold(), p8_tail_from, p8_tail_from ? "" : ": threads x chunk draws");
    if (p8_tail_draws && inline_draws > p8_tail_draws)
        LOGV("【红】recorder P8: TOTK_VK_REC_INLINE_DRAWS=%u > TOTK_VK_REC_TAIL_DRAWS=%u: every tail chunk is recorded inline on the walker", inline_draws, p8_tail_draws);
    e = getenv("TOTK_VK_REC_FREEZE_DELTA");   /* R7 */
    if (e && *e) {
        char *end; long n = strtol(e, &end, 10);
        p8_freeze_delta = !*end && (n == 1 || n == 2) ? (int)n : 0;
        if (!p8_freeze_delta && (*end || n != 0)) LOGV("【红】recorder P8 R7: TOTK_VK_REC_FREEZE_DELTA=%s is not 0, 1 or 2: off", e);
    }
    e = getenv("TOTK_VK_REC_FREEZE_DELTA_AUDIT"); if (e && *e) { long n = atol(e); p8_freeze_audit = n <= 0 ? 0 : n > 65536 ? 65536 : (uint32_t)n; }
    if (p8_freeze_delta)
        LOGV("recorder P8 R7: TOTK_VK_REC_FREEZE_DELTA=%d (%s), TOTK_VK_REC_FREEZE_DELTA_AUDIT=%u%s", p8_freeze_delta,
             p8_freeze_delta == 1 ? "a freeze-memo miss of the same shader in the same chunk copies its unchanged texture and sampler elements" :
             "audit: every stage resolved as before, the elements a delta freeze would copy counted and compared",
             p8_freeze_audit, p8_freeze_delta == 1 && p8_freeze_audit ? " (that many copying stages: one resolved and compared instead)" : "");
}
int vk_record_freeze_delta(uint32_t *audit_every) { if (audit_every) *audit_every = p8_freeze_audit; return p8_freeze_delta; }
void vk_record_submission_draws(uint32_t draws) {
    if (!p8_count_on) return;
    vk_record_sub_left = draws; p8_sub_known = 1; p8_subs_counted++;
}
/* P8 R2: a walk of a logical-queue item that stopped at a wait, or goes on where an earlier walk stopped (hle_nvn.c
   submit_exec): left >= 0 replaces a known count (the item's draws less those its earlier walks walked), -1 asks, -2 says
   the walk stops here before the item's end (the count is dropped: the end of this walk is no tail). Returns the count
   (-1: not known). */
int64_t vk_record_submission_left(int64_t left) {
    if (!p8_sub_known) return -1;
    if (left == -2) { p8_parked++; vk_record_sub_left = 0; p8_sub_known = 0; atomic_store_explicit(&p8_walker_tail, 0, memory_order_relaxed); return -1; }
    if (left >= 0) vk_record_sub_left = left > UINT32_MAX ? UINT32_MAX : (uint32_t)left;
    return vk_record_sub_left;
}
void vk_record_submission_end(int commit) {
    if (commit && p8_sub_known) {   /* the count against the walk: 0 when every counted draw was walked */
        if (vk_record_sub_left) { p8_end_left++; p8_end_left_draws += vk_record_sub_left; } else p8_end_exact++;
    }
    vk_record_sub_left = 0; p8_sub_known = 0;
    if (p8_preset & P8_LIMITED) atomic_store_explicit(&p8_walker_tail, 0, memory_order_relaxed);
}
#ifdef TOTK_VK_TESTS
static uint64_t p8_test_job_serial;
#endif
/* P8 M1 (3.3 item 5, TOTK_VK_REC_PROFILE): a worker's time per draw by segment, 1 draw in 8 timed (weight 8), the job's
   begin and end each time (weight 1); per context, published at the end of each job, reported by vk_record_stats.
   M1W_PUSHLOCK (TOTK_VK_REC_PUSH_LOCK=1): the wait for the push lock, inside push. */
enum { M1W_BEGIN, M1W_PIPE, M1W_SETS, M1W_PUSH, M1W_C9, M1W_VERTEX, M1W_DRAW, M1W_END, M1W_PUSHLOCK, M1W_N };
static _Atomic uint64_t m1w_totals[M1W_N], m1w_draws;
static inline uint64_t m1_lap(rec_context *c, unsigned k, uint64_t t0, unsigned weight) {
    uint64_t now = host_now_ns(); c->m1w[k] += (now - t0) * weight; return now;
}
#endif
/* Requested retained capacity, not RSS/driver bytes. Rare growth updates only; reports never inspect live jobs. */
static _Atomic uint64_t memory_draws, memory_info, memory_cbs, memory_dpools;
/* Retained descriptor pools of the primary slots (nvn_vk.c) beside memory_dpools (recorder contexts), and the sets held
   in every owner's TOTK_VK_DESC_STOCK stock: the descriptors line reports both arms' retained descriptor memory. */
static _Atomic uint64_t memory_primary_dpools, stock_sets_retained;
void vk_record_primary_pools(int64_t delta) {
    atomic_fetch_add_explicit(&memory_primary_dpools, (uint64_t)delta, memory_order_relaxed);
}
static uint64_t storage_limit = UINT64_C(64) << 20;
static _Atomic uint64_t storage_reclaims, storage_reclaimed, cb_reclaimed;
static uint64_t storage_trim_ns, storage_referenced;
/* Descriptor accounting is cumulative; publish owner-local driver counts once per job, not per set. */
static struct { _Atomic uint64_t sets, calls, resets, stock[VK_DESC_STOCK_REASONS + 1]; } descriptor_stats[REC_WORKERS + 1];
/* Elapsed timers run only with TOTK_VK_REC_PROFILE=1 or frame tracing (vk_rec_timing_on); the counts are always on. */
static uint64_t descriptor_walk_ns, descriptor_list_ns, descriptor_lists, descriptor_template_ns, descriptor_templates;
static uint64_t descriptor_primary[3]; /* serialized primary/walking owner, also presentation/compute */
void vk_record_descriptor_primary(uint64_t sets, uint64_t calls, uint64_t resets) {
    descriptor_primary[0] += sets; descriptor_primary[1] += calls; descriptor_primary[2] += resets;
}
static uint64_t descriptor_primary_stock[VK_DESC_STOCK_REASONS + 1]; /* the same owner's stock resets, pools destroyed */
void vk_record_descriptor_stock_event(unsigned reason, uint64_t pools_destroyed) {
    descriptor_primary_stock[reason]++; descriptor_primary_stock[VK_DESC_STOCK_REASONS] += pools_destroyed;
}
static void stock_totals(uint64_t out[VK_DESC_STOCK_REASONS + 1]) {
    for (unsigned k = 0; k <= VK_DESC_STOCK_REASONS; k++) {
        out[k] = descriptor_primary_stock[k];
        for (unsigned w = 0; w <= REC_WORKERS; w++) out[k] += atomic_load_explicit(&descriptor_stats[w].stock[k], memory_order_relaxed);
    }
}
void vk_record_descriptor_walk(uint64_t ns) { descriptor_walk_ns += ns; }
static void descriptor_totals(uint64_t out[8]) {
    memcpy(out, descriptor_primary, sizeof descriptor_primary);
    for (unsigned w = 0; w <= REC_WORKERS; w++) {
        out[0] += atomic_load_explicit(&descriptor_stats[w].sets, memory_order_relaxed);
        out[1] += atomic_load_explicit(&descriptor_stats[w].calls, memory_order_relaxed);
        out[2] += atomic_load_explicit(&descriptor_stats[w].resets, memory_order_relaxed);
    }
    out[3] = descriptor_walk_ns; out[4] = descriptor_list_ns; out[5] = descriptor_lists;
    out[6] = descriptor_template_ns; out[7] = descriptor_templates;
}
#ifdef TOTK_VK_TESTS
void vk_record_test_descriptors(uint64_t out[8]) { descriptor_totals(out); }
void vk_record_test_wakes(uint64_t out[4]) {   /* cumulative: walker signals, worker-chained signals, polled hits, parks */
    pthread_mutex_lock(&rec_mu);
    out[0] = rec_wakes_walker; out[1] = rec_wakes_chain; out[2] = rec_spin_hits; out[3] = rec_parks;
    pthread_mutex_unlock(&rec_mu);
}
#endif
static void commands_publish(unsigned worker) {
    rec_commands *s = &command_owner[worker];
    atomic_store_explicit(&command_stats[worker].in_use, s->in_use, memory_order_relaxed);
    atomic_store_explicit(&command_stats[worker].peak, s->peak, memory_order_relaxed);
    atomic_store_explicit(&command_stats[worker].returns, s->returns, memory_order_relaxed);
    atomic_store_explicit(&command_stats[worker].cold_resets, s->cold_resets, memory_order_relaxed);
    atomic_store_explicit(&command_stats[worker].batches, s->batches, memory_order_relaxed);
    atomic_store_explicit(&command_stats[worker].lease_ns, s->lease_ns, memory_order_relaxed);
    atomic_store_explicit(&command_stats[worker].return_ns, s->return_ns, memory_order_relaxed);
    atomic_store_explicit(&command_stats[worker].reset_ns, s->reset_ns, memory_order_relaxed);
}
static void commands_costs(uint64_t lease[2], uint64_t returned[2], uint64_t reset[2], uint64_t batches[2]) {
    for (unsigned worker = 0; worker <= REC_WORKERS; worker++) {
        unsigned side = worker != 0;
        lease[side] += atomic_load_explicit(&command_stats[worker].lease_ns, memory_order_relaxed);
        returned[side] += atomic_load_explicit(&command_stats[worker].return_ns, memory_order_relaxed);
        reset[side] += atomic_load_explicit(&command_stats[worker].reset_ns, memory_order_relaxed);
        batches[side] += atomic_load_explicit(&command_stats[worker].batches, memory_order_relaxed);
    }
}
static void commands_check_owner(unsigned worker) {
    rec_commands *s = &command_owner[worker];
    if (!worker) return; /* walking ownership is serialized by the recording lock, not a fixed OS thread */
    if (!s->owner_set) { s->owner = pthread_self(); s->owner_set = 1; }
    else if (!pthread_equal(s->owner, pthread_self())) DIE("recorder command pool used outside its recording owner");
}
static void commands_maintain(unsigned worker, uint64_t epoch) {
    rec_commands *s = &command_owner[worker];
    if (epoch < s->next_maintenance) return;
    s->next_maintenance = epoch + 256;
#if defined(TOTK_OHOS) && defined(GAME_NS2_EPD)
    /* Ocarina of Time on HarmonyOS: a small warm floor and a short idle time. A secondary command buffer keeps the GPU
       memory of the biggest thing ever recorded into it; 320 - 424 of them stayed warm from the loading screens (floor
       512, 4096 idle epochs) while a frame of the world uses a few (small passes are recorded inline,
       TOTK_VK_REC_INLINE_DRAWS): part of the 0.8 GB of driver memory the recorder cost on a phone that kills the game for
       memory (oot-a86 / a87). Twice the recent peak is always kept. Mario Kart World the same (GAME_NS2_EPD): its memory
       budget is tighter still (docs/DESIGN-MKW.md 6.1 item 6). */
    uint32_t keep = 32; const uint64_t idle_epochs = 256;
#else
    uint32_t keep = 512; const uint64_t idle_epochs = 4096;
#endif
    while (keep < (uint64_t)s->recent_peak * 2 && keep <= UINT32_MAX / 2) keep *= 2;
    s->recent_peak = s->in_use;
    if (s->live <= keep) return; /* never scan/reset the ordinary warm working set */
    uint64_t start = host_now_ns();
    int reclaim = s->live >= (uint64_t)keep * 2;
    VkCommandBuffer freed[64]; uint32_t nfree = 0, total = 0, excess = s->live - keep;
    for (uint32_t *link = &s->ready; *link && excess; ) {
        uint32_t id = *link; rec_command *n = &s->command[id - 1];
        if (epoch - n->last_use < idle_epochs) { link = &n->next; continue; }
        excess--;
        if (reclaim) {
            *link = n->next; freed[nfree++] = n->cb;
            n->cb = VK_NULL_HANDLE; n->dirty = 0; n->next = s->vacant; s->vacant = id;
            s->live--; total++;
            if (nfree == 64) { vkFreeCommandBuffers(V.dev, s->pool, nfree, freed); nfree = 0; }
        } else {
            if (n->dirty) {
                VKCHECK(vkResetCommandBuffer(n->cb, 0)); n->dirty = 0; s->cold_resets++;
            }
            link = &n->next;
        }
    }
    if (nfree) vkFreeCommandBuffers(V.dev, s->pool, nfree, freed);
    if (total) {
        vkTrimCommandPool(V.dev, s->pool, 0);
        atomic_fetch_sub(&memory_cbs, total); atomic_fetch_add(&cb_reclaimed, total);
    }
    s->reset_ns += host_now_ns() - start;
}
/* Only the recording owner mutates its pool/free lists. Retirement publishes
   one stable lease chain per owner/slot; draining is O(slots), not O(handles). */
static uint64_t commands_recycle(unsigned worker) {
    if (!atomic_load_explicit(&command_returns[worker], memory_order_acquire)) return 0;
    uint64_t start = host_now_ns(); commands_check_owner(worker);
    rec_commands *s = &command_owner[worker];
    pthread_mutex_lock(&rec_mu);
    for (rec_context *c = s->retired_head; c; ) {
        rec_context *next = c->retired_next;
        s->command[c->lease_tail - 1].next = s->ready; s->ready = c->lease_head;
        s->in_use -= c->ncb; s->returns += c->ncb; s->batches++;
        c->lease_head = c->lease_tail = c->ncb = 0; c->retired_next = NULL; c->retired = 0;
        c = next;
    }
    s->retired_head = s->retired_tail = NULL;
    atomic_store_explicit(&command_returns[worker], 0, memory_order_release);
    pthread_mutex_unlock(&rec_mu);
    s->return_ns += host_now_ns() - start;
    commands_maintain(worker, atomic_load_explicit(&command_epoch, memory_order_relaxed));
    commands_publish(worker);
    return host_now_ns() - start;
}
static VkCommandBuffer commands_acquire(unsigned worker, rec_context *c) {
    rec_commands *s = &command_owner[worker]; commands_check_owner(worker);
    if (!s->ready) (void)commands_recycle(worker);
    uint64_t start = host_now_ns();
    if (!s->pool) {
        VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qfam};
        VKCHECK(vkCreateCommandPool(V.dev, &pi, NULL, &s->pool));
    }
    if (!s->ready) {
        if (!s->vacant) {
            uint32_t old = s->capacity, capacity = old ? old * 2 : 8;
            if (capacity < old) DIE("recorder command lease index overflow");
            s->command = VK_REALLOC(s->command, (size_t)capacity * sizeof *s->command);
            memset(s->command + old, 0, (size_t)(capacity - old) * sizeof *s->command);
            for (uint32_t i = old; i < capacity; i++) { s->command[i].next = s->vacant; s->vacant = i + 1; }
            s->capacity = capacity;
        }
        uint32_t ids[8], count = 0; VkCommandBuffer cb[8];
        while (count < 8 && s->vacant) {
            ids[count++] = s->vacant; s->vacant = s->command[s->vacant - 1].next;
        }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = s->pool, .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = count};
        VKCHECK(vkAllocateCommandBuffers(V.dev, &ai, cb));
        for (uint32_t i = 0; i < count; i++) {
            rec_command *n = &s->command[ids[i] - 1];
            n->cb = cb[i]; n->next = s->ready; s->ready = ids[i];
        }
        s->live += count; atomic_fetch_add(&memory_cbs, count);
    }
    uint32_t id = s->ready; rec_command *n = &s->command[id - 1]; s->ready = n->next; n->dirty = 1;
    n->last_use = atomic_load_explicit(&command_epoch, memory_order_relaxed); n->next = 0;
    if (c->lease_tail) s->command[c->lease_tail - 1].next = id; else c->lease_head = id;
    c->lease_tail = id; c->ncb++;
    s->in_use++; if (s->in_use > s->peak) s->peak = s->in_use;
    if (s->in_use > s->recent_peak) s->recent_peak = s->in_use;
    s->lease_ns += host_now_ns() - start;
    return n->cb;
}
/* Called under the backend slot mutex by whichever actual retirement pin
   clears last. No pool operation occurs here, even for an idle worker. */
void vk_record_slot_retire(unsigned slot) {
    if (threads <= 0) return;
    uint64_t start = host_now_ns();
    pthread_mutex_lock(&rec_mu);
    atomic_fetch_add_explicit(&command_epoch, 1, memory_order_relaxed);
    int published = 0;
    for (int worker = 0; worker <= threads; worker++) {
        rec_context *c = contexts[worker][slot];
        if (!c || c->retired || c->generation != slots[slot].generation || !c->ncb) continue;
        rec_commands *s = &command_owner[worker]; c->retired = 1; c->retired_next = NULL;
#ifdef TOTK_GAME_MKW
        c->retired_gen = c->generation;   /* P8 R1: what p8_prereset checks besides ncb (the owner reads it after commands_recycle) */
#endif
        if (s->retired_tail) s->retired_tail->retired_next = c; else s->retired_head = c;
        s->retired_tail = c; atomic_store_explicit(&command_returns[worker], 1, memory_order_release);
        published = 1;
    }
    pthread_mutex_unlock(&rec_mu);
    if (published) {
        atomic_fetch_add_explicit(&return_publications, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&return_publish_ns, host_now_ns() - start, memory_order_relaxed);
    }
}
/* The walk owns these size-class lists. A worker only reads blocks of a dispatched job; growth/free
   concerns the unpublished building job, and pruning requires the retired slot handoff. */
static unsigned storage_class(size_t bytes) {
    size_t capacity = REC_STORAGE_MIN; unsigned index = 0;
    while (capacity < bytes && index + 1 < REC_STORAGE_CLASSES) { capacity *= 2; index++; }
    if (capacity < bytes) DIE("recorder storage request too large: %zu bytes", bytes);
    return index;
}
static void *storage_get(rec_storage *storage, size_t bytes, int info, const char *function, const char *name) {
#ifdef TOTK_VK_TESTS
    if (vk_test_heap_failure(name)) DIE("host allocation failed in %s: %s, requested %zu bytes (recorder slab)", function, name, bytes);
#else
    (void)function; (void)name;
#endif
    if (bytes > SIZE_MAX - sizeof(rec_storage_block)) DIE("recorder storage size overflow: %zu bytes", bytes);
    unsigned index = storage_class(bytes + sizeof(rec_storage_block));
    size_t capacity = (size_t)REC_STORAGE_MIN << index;
    rec_storage_block *block = storage->free[index];
    if (block) storage->free[index] = block->next;
    else {
        rec_storage_slab *slab = storage->slabs;
        while (slab && (slab->bytes > REC_STORAGE_SLAB || capacity > slab->bytes - slab->used)) slab = slab->next;
        if (!slab) {
            size_t need = sizeof *slab + capacity;
            size_t mapped = (need + REC_STORAGE_SLAB - 1) & ~(size_t)(REC_STORAGE_SLAB - 1);
#ifdef TOTK_VK_TESTS
            if (vk_test_heap_failure("recorder-slab")) { errno = ENOMEM; slab = MAP_FAILED; }
            else
#endif
            slab = mmap(NULL, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (slab == MAP_FAILED) DIE("recorder %s slab mmap failed: %zu bytes: %s", info ? "descriptor" : "draw", mapped, strerror(errno));
            slab->next = storage->slabs; slab->bytes = mapped; slab->used = sizeof *slab; slab->live = 0; storage->slabs = slab;
            STORAGE_POISON(slab->data, mapped - sizeof *slab);
            storage->bytes += mapped;
            atomic_fetch_add_explicit(info ? &memory_info : &memory_draws, mapped, memory_order_relaxed);
#if defined(__linux__) && defined(PR_SET_VMA) && defined(PR_SET_VMA_ANON_NAME)
            /* Naming takes mmap_lock for write. Keep it out of ordinary slab growth on the walker. */
            if (vma_names) (void)prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, slab, mapped, info ? "totk-rec-info" : "totk-rec-draw");
#endif
        }
        block = (rec_storage_block *)((unsigned char *)slab + slab->used); slab->used += capacity;
        STORAGE_UNPOISON(block, sizeof *block);
        block->bytes = capacity; block->slab = slab;
    }
    block->slab->live += capacity; storage_referenced += capacity;
    STORAGE_UNPOISON(block + 1, info ? capacity - sizeof *block : bytes);
    return block + 1;
}
static void storage_put(rec_storage *storage, void *address) {
    if (!address) return;
    rec_storage_block *block = (rec_storage_block *)address - 1;
    unsigned index = storage_class(block->bytes);
    block->slab->live -= block->bytes; storage_referenced -= block->bytes;
    STORAGE_POISON(address, block->bytes - sizeof *block);
    block->next = storage->free[index]; storage->free[index] = block;
}
static uint32_t storage_capacity(const void *address, size_t element) {
    const rec_storage_block *block = (const rec_storage_block *)address - 1;
    size_t count = (block->bytes - sizeof *block) / element;
    if (count > UINT32_MAX) DIE("recorder storage capacity overflow");
    return (uint32_t)count;
}
/* Preserve current-scene arrays even when their working set exceeds the idle retention
   allowance. Unlink all free blocks from an empty slab before releasing its mapping. */
static uint64_t storage_trim(rec_storage *storage, int info) {
    int empty = 0;
    for (rec_storage_slab *s = storage->slabs; s; s = s->next) empty |= !s->live;
    if (!empty) return 0;
    for (unsigned i = 0; i < REC_STORAGE_CLASSES; i++) {
        for (rec_storage_block **link = &storage->free[i]; *link; ) {
            rec_storage_block *b = *link;
            if (!b->slab->live) *link = b->next; else link = &b->next;
        }
    }
    uint64_t bytes = 0;
    for (rec_storage_slab **link = &storage->slabs; *link; ) {
        rec_storage_slab *s = *link;
        if (s->live) { link = &s->next; continue; }
        *link = s->next; size_t size = s->bytes; bytes += size;
        STORAGE_UNPOISON(s, size);
        if (munmap(s, size)) DIE("recorder slab munmap failed: %s", strerror(errno));
    }
    storage->bytes -= bytes;
    atomic_fetch_sub_explicit(info ? &memory_info : &memory_draws, bytes, memory_order_relaxed);
    atomic_fetch_add_explicit(&storage_reclaimed, bytes, memory_order_relaxed);
    return bytes;
}
void vk_record_memory(uint64_t bytes[4]) {
    bytes[0] = atomic_load_explicit(&memory_draws, memory_order_relaxed);
    bytes[1] = atomic_load_explicit(&memory_info, memory_order_relaxed);
    bytes[2] = atomic_load_explicit(&memory_cbs, memory_order_relaxed);
    bytes[3] = atomic_load_explicit(&memory_dpools, memory_order_relaxed);
}
#ifdef TOTK_VK_TESTS
void vk_record_test_storage(uint64_t values[4]) {
    values[0] = storage_limit; values[1] = atomic_load(&storage_reclaims);
    values[2] = atomic_load(&storage_reclaimed); values[3] = atomic_load(&cb_reclaimed);
}
void vk_record_test_leases(uint64_t values[4]) {
    memset(values, 0, 4 * sizeof *values);
    for (int worker = 0; worker <= REC_WORKERS; worker++) {
        values[0] += atomic_load(&command_stats[worker].in_use);
        values[1] += atomic_load(&command_stats[worker].peak);
        values[2] += atomic_load(&command_stats[worker].returns);
        values[3] += atomic_load(&command_stats[worker].cold_resets);
    }
}
void vk_record_test_costs_get(vk_record_test_costs *out) {
    memset(out, 0, sizeof *out);
    commands_costs(out->lease_ns, out->return_ns, out->reset_ns, out->return_batches);
    out->publish_ns = atomic_load_explicit(&return_publish_ns, memory_order_relaxed);
    out->publications = atomic_load_explicit(&return_publications, memory_order_relaxed);
    out->slab_trim_ns = storage_trim_ns; out->referenced_bytes = storage_referenced;
    vk_record_test_arena_costs(out);
}
#endif
static uint64_t memo_miss[2][VK_REC_M_N];
static uint64_t memo_saved[VK_REC_M_N];
void vk_record_memo_saved(unsigned cause) { memo_saved[cause]++; }
void vk_record_memo_miss(unsigned program, unsigned causes) {
    while (causes) { unsigned bit = (unsigned)__builtin_ctz(causes); memo_miss[program != 0][bit]++; causes &= causes - 1; }
}
static void memo_miss_log(unsigned program) {
    static const char *names[] = {"uniform", "binding", "span", "program", "signature", "registry", "sampler",
        "chunk", "submission", "shader", "dimensions", "cold", "disabled/writable"};
    unsigned top[3] = {VK_REC_M_N, VK_REC_M_N, VK_REC_M_N};
    for (unsigned i = 0; i < VK_REC_M_N; i++) for (unsigned k = 0; k < 3; k++)
        if (top[k] == VK_REC_M_N || memo_miss[program][i] > memo_miss[program][top[k]]) {
            for (unsigned n = 2; n > k; n--) top[n] = top[n - 1]; top[k] = i; break;
        }
    LOGV("recorder %s miss causes/frame (overlap): %s %.1f, %s %.1f, %s %.1f; uniform %.1f binding %.1f span %.1f program %.1f",
        program ? "program" : "freeze", names[top[0]], memo_miss[program][top[0]] / 300.0,
        names[top[1]], memo_miss[program][top[1]] / 300.0, names[top[2]], memo_miss[program][top[2]] / 300.0,
        memo_miss[program][VK_REC_M_UNIFORM] / 300.0, memo_miss[program][VK_REC_M_BINDING] / 300.0,
        memo_miss[program][VK_REC_M_SPAN] / 300.0, memo_miss[program][VK_REC_M_PROGRAM] / 300.0);
    memset(memo_miss[program], 0, sizeof memo_miss[program]);
}
#ifdef TOTK_VK_TESTS
static pthread_mutex_t test_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t test_cv = PTHREAD_COND_INITIALIZER;
static int test_paused, test_waiting;
static uint32_t test_min_draws;
static _Atomic uint32_t test_delay_us;
void vk_record_test_delay(uint32_t maximum_us) { atomic_store(&test_delay_us, maximum_us); }
static vk_record_test_vertex test_vertex;
static _Atomic uint64_t test_checks, test_failures, test_resets;
void vk_record_test_pause_draws(uint32_t minimum) {
    pthread_mutex_lock(&test_mu); test_paused = vk_record_enabled(); test_waiting = 0; test_min_draws = minimum;
    atomic_store(&test_checks, 0); atomic_store(&test_failures, 0); atomic_store(&test_resets, 0);
    pthread_mutex_unlock(&test_mu);
}
void vk_record_test_pause(void) { vk_record_test_pause_draws(0); }
static void test_worker_gate(rec_job *batch) {
    pthread_mutex_lock(&test_mu); int matches = !test_min_draws;
    for (rec_job *j = batch; !matches && j; j = j->batch_next) matches = j->count >= test_min_draws;
    if (test_paused && matches) {
        test_waiting++; pthread_cond_broadcast(&test_cv);
        while (test_paused) pthread_cond_wait(&test_cv, &test_mu);
        test_waiting--;
    }
    pthread_mutex_unlock(&test_mu);
    uint32_t maximum = atomic_load(&test_delay_us);
    if (maximum) {
        uint64_t random = batch->id * UINT64_C(0x9e3779b97f4a7c15) ^ batch->guard_ticket;
        random ^= random >> 30; random *= UINT64_C(0xbf58476d1ce4e5b9);
        uint32_t us = (uint32_t)(random % maximum);
        struct timespec delay = {.tv_sec = us / 1000000, .tv_nsec = (long)(us % 1000000) * 1000};
        nanosleep(&delay, NULL);
    }
}
int vk_record_test_wait_paused(void) {
    if (!vk_record_enabled()) return 1;
    struct timespec until; clock_gettime(CLOCK_REALTIME, &until); until.tv_sec += 5;
    pthread_mutex_lock(&test_mu);
    while (!test_waiting) if (pthread_cond_timedwait(&test_cv, &test_mu, &until)) break;
    int waiting = test_waiting; pthread_mutex_unlock(&test_mu); return waiting != 0;
}
void vk_record_test_release(void) {
    pthread_mutex_lock(&test_mu); test_paused = 0; pthread_cond_broadcast(&test_cv); pthread_mutex_unlock(&test_mu);
}
void vk_record_test_expect_vertex(uint64_t address, VkBuffer buffer, uint64_t offset) { test_vertex = (vk_record_test_vertex){address, buffer, offset}; }
void vk_record_test_results(uint64_t *checks, uint64_t *failures, uint64_t *resets) {
    *checks = atomic_load(&test_checks); *failures = atomic_load(&test_failures); *resets = atomic_load(&test_resets);
}
#endif

/* SAMPLER matches SAMPLED_IMAGE (one separate sampler per sampled image): at 4096 it was one per set in a primary
   slot's 4096-set pool, so any layout with two sampler bindings filled that pool at half its sets. No layout uses
   INPUT_ATTACHMENT (rendering is dynamic, without subpasses) or the *_DYNAMIC types (offsets are resolved into each
   descriptor): they are not declared, since every declared descriptor is driver memory reserved in every pool. */
const VkDescriptorPoolSize vk_desc_pool_sizes[VK_DESC_POOL_TYPES] = {
    {VK_DESCRIPTOR_TYPE_SAMPLER, 8192}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768},
    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2048},
    {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 2048}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1024},
    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32768}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8192}};
int vk_desc_layout_fits(const VkDescriptorSetLayoutBinding *bindings, uint32_t count, char *why, size_t size) {
    uint64_t need[VK_DESC_POOL_TYPES] = {0};
    for (uint32_t i = 0; i < count; i++) {
        unsigned t = 0;
        while (t < VK_DESC_POOL_TYPES && vk_desc_pool_sizes[t].type != bindings[i].descriptorType) t++;
        if (t == VK_DESC_POOL_TYPES) {
            snprintf(why, size, "binding %u has descriptor type %d, which no descriptor pool declares",
                bindings[i].binding, (int)bindings[i].descriptorType);
            return 0;
        }
        need[t] += bindings[i].descriptorCount;
        if (need[t] > vk_desc_pool_sizes[t].descriptorCount) {
            snprintf(why, size, "%llu descriptors of type %d exceed a pool's %u",
                (unsigned long long)need[t], (int)bindings[i].descriptorType, vk_desc_pool_sizes[t].descriptorCount);
            return 0;
        }
    }
    return 1;
}
/* Approximate driver memory of one pool, for the descriptors line: every declared descriptor at 64 bytes, a combined
   image sampler at 128 and a sampler at 16 (Adreno descriptor sizes; a driver that reserves a pool's descriptors at
   creation keeps them while the pool exists, used or reset). ~7.4 MiB. */
static uint64_t desc_pool_bytes(void) {
    uint64_t bytes = 0;
    for (unsigned t = 0; t < VK_DESC_POOL_TYPES; t++)
        bytes += (uint64_t)vk_desc_pool_sizes[t].descriptorCount *
            (vk_desc_pool_sizes[t].type == VK_DESCRIPTOR_TYPE_SAMPLER ? 16 :
             vk_desc_pool_sizes[t].type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? 128 : 64);
    return bytes;
}
#ifdef TOTK_VK_TESTS
void vk_record_test_descriptor_retained(uint64_t out[4]) {
    out[0] = atomic_load(&memory_dpools); out[1] = atomic_load(&memory_primary_dpools);
    out[2] = atomic_load(&stock_sets_retained); out[3] = desc_pool_bytes();
}
void vk_record_test_stock_events(uint64_t out[VK_DESC_STOCK_REASONS + 1]) { stock_totals(out); }
#endif
/* Allocates count (1..VK_DESC_STOCK_BATCH) sets, fewer near the end of a pool; never fewer than one. */
static uint32_t alloc_sets(void *owner, VkDescriptorSetLayout layout, uint32_t count, VkDescriptorSet *out) {
    rec_context *c = owner;
    VkDescriptorSetLayout layouts[VK_DESC_STOCK_BATCH];
    for (uint32_t i = 0; i < count; i++) layouts[i] = layout;
    int fresh = 0;
    for (;;) {
        if (c->curdp < c->ndp && c->sets < REC_POOL_SETS) {
            if (count > REC_POOL_SETS - c->sets) count = REC_POOL_SETS - c->sets;
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = c->dp[c->curdp], .descriptorSetCount = count, .pSetLayouts = layouts};
            c->descriptor_calls++;
            VkResult r = vkAllocateDescriptorSets(V.dev, &ai, out);
            if (!r) { c->sets += count; c->descriptor_sets += count; return count; }
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) DIE("recorder descriptor allocation: %d", r);
            /* Large layouts may fit fewer than a whole batch, even in a fresh pool: never reject one that fits alone. */
            if (count > 1) { count /= 2; continue; }
        }
        if (c->curdp + 1 < c->ndp) { c->curdp++; c->sets = 0; continue; }
        if (fresh) DIE("recorder descriptor set exceeds a fresh pool");
        VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = REC_POOL_SETS,
            .poolSizeCount = VK_DESC_POOL_TYPES, .pPoolSizes = vk_desc_pool_sizes};
        if (c->ndp == c->capdp) { c->capdp = c->capdp ? c->capdp * 2 : 4; c->dp = VK_REALLOC(c->dp, c->capdp * sizeof *c->dp); }
        VKCHECK(vkCreateDescriptorPool(V.dev, &pi, NULL, &c->dp[c->ndp++]));
        atomic_fetch_add_explicit(&memory_dpools, 1, memory_order_relaxed);
        c->curdp = c->ndp - 1; c->sets = 0; fresh = 1;
    }
}
/* Descriptor-set stock (TOTK_VK_DESC_STOCK=1): per owner, per exact immutable layout. Shared by recorder contexts
   and the primary slots in nvn_vk.c; each owner rewinds its stock only where it used to reset its pools. */
typedef struct desc_layout_stock {
    struct desc_layout_stock *next;
    VkDescriptorSet *set; uint32_t count, used, capacity;
} desc_layout_stock;
struct vk_desc_stock {
    nvn_hmap layouts; desc_layout_stock *list;
    uint64_t sets, used; uint32_t pressure;
    uint32_t max, over;   /* this generation's ceiling (0: none); checkouts past it, allocated outside the stock */
};
int vk_desc_stock_enabled(void) { (void)vk_record_enabled(); return descriptor_stock; }
/* Live (runtime/live_ctl.h): every owner reads this at its slot generation handoff, where its pools used to be reset,
   and switches there (vk_desc_stock_want). Turned off, the owner frees its stock and destroys its pools, so the
   retained sets and their pool memory go back to the driver; the off policy then grows pools again as needed. */
static totk_live_cache stock_live;
static _Atomic int stock_reported = -1;
int vk_desc_stock_want(void) {
    int on = totk_live_cached(&stock_live, "TOTK_VK_DESC_STOCK", vk_desc_stock_enabled()) != 0;
    if (atomic_load_explicit(&stock_reported, memory_order_relaxed) != on &&
        atomic_exchange_explicit(&stock_reported, on, memory_order_relaxed) != on && totk_live_generation())
        LOGV("descriptor stock: %s (live; each recorder context and primary slot switches at its next slot generation%s)",
             on ? "on" : "off", on ? "" : " and returns its sets and pools");
    return on;
}
/* TOTK_VK_DESC_STOCK_MAX_SETS, live like the stock itself: every owner takes it at its generation handoff. */
static totk_live_cache ceiling_live;
static _Atomic int64_t ceiling_reported = -1;
uint32_t vk_desc_stock_ceiling(void) {
    (void)vk_record_enabled();
    int v = totk_live_cached(&ceiling_live, "TOTK_VK_DESC_STOCK_MAX_SETS", (int)descriptor_stock_max);
    uint32_t max = v > 0 ? (uint32_t)v : 0;
    if (atomic_load_explicit(&ceiling_reported, memory_order_relaxed) != max &&
        atomic_exchange_explicit(&ceiling_reported, max, memory_order_relaxed) != max && totk_live_generation())
        LOGV("descriptor stock ceiling: %u sets per owner (live; 0 = none; each owner takes it at its next slot generation)", max);
    return max;
}
/* Enough pools for the ceiling's sets, plus one for batches cut at a pool's end and layouts that fill a pool by a
   descriptor type before its sets. */
uint32_t vk_desc_stock_pool_limit(uint32_t ceiling, uint32_t pool_sets) {
    return ceiling ? (ceiling + pool_sets - 1) / pool_sets + 1 : UINT32_MAX;
}
void vk_desc_stock_free(vk_desc_stock **stock) {
    vk_desc_stock *st = *stock; if (!st) return;
    atomic_fetch_sub_explicit(&stock_sets_retained, st->sets, memory_order_relaxed);
    while (st->list) { desc_layout_stock *s = st->list; st->list = s->next; free(s->set); free(s); }
    free(st->layouts.keys); free(st->layouts.vals); free(st); *stock = NULL;
}
/* MIT mechanism reference: Nycolazs/LASRecomp-Android-Plus @cca791a,
   runtime/nvn/vulkan/record.c:308-436. Recycle storage, NOT descriptor contents: every checkout is rewritten.
   Each context belongs to one recording owner and one submission slot; generation changes follow that slot's
   own GPU/post/submit retirement, not a global completed-ticket estimate. */
VkDescriptorSet vk_desc_stock_take(vk_desc_stock **stock, VkDescriptorSetLayout layout, vk_desc_stock_alloc alloc, void *owner) {
    vk_desc_stock *st = *stock;
    if (!st) { st = *stock = VK_CALLOC(1, sizeof *st); st->layouts.klen = sizeof layout; st->max = vk_desc_stock_ceiling(); }
    desc_layout_stock *s = nvn_hm_get(&st->layouts, &layout);
    if (!s) { s = VK_CALLOC(1, sizeof *s); s->next = st->list; st->list = s; nvn_hm_put(&st->layouts, &layout, s); }
    if (s->used == s->count) {
        uint32_t batch = s->count ? (s->count < VK_DESC_STOCK_BATCH ? s->count : VK_DESC_STOCK_BATCH) : 1; /* 1,1,2,4,...32 */
        if (st->max && st->sets + batch > st->max) {
            if (st->sets >= st->max) {   /* full: this set lives only until the handoff, which resets the owner */
                VkDescriptorSet set; (void)alloc(owner, layout, 1, &set);
                st->over++; return set;
            }
            batch = (uint32_t)(st->max - st->sets);
        }
        if (s->count > UINT32_MAX - batch) DIE("descriptor stock overflow");
        uint32_t needed = s->count + batch;
        if (needed > s->capacity) {
            uint32_t capacity = s->capacity ? (s->capacity <= UINT32_MAX / 2 ? s->capacity * 2 : UINT32_MAX) : 64;
            s->capacity = capacity > needed ? capacity : needed;
            s->set = VK_REALLOC(s->set, (size_t)s->capacity * sizeof *s->set);
        }
        uint32_t n = alloc(owner, layout, batch, s->set + s->count);
        s->count += n; st->sets += n; atomic_fetch_add_explicit(&stock_sets_retained, n, memory_order_relaxed);
    }
    st->used++;
    return s->set[s->used++];
}
int vk_desc_stock_retire(vk_desc_stock *st, uint32_t ceiling, uint32_t pools, uint32_t pool_sets) {
    if (!st) return 0;
    /* Layout churn must not retain every historical peak forever. Rebuild only after 32 consecutive retired
       generations using less than a quarter of the stock (minimum retained budget 1024 sets). */
    uint64_t keep = st->used * 4;
    if (keep < 1024) keep = 1024;
    int reason = 0;
    if (st->sets > keep) { if (++st->pressure == 32) reason = VK_DESC_STOCK_PRESSURE; }
    else st->pressure = 0;
    /* The ceiling (the one just taken, so a lower value applies at once): a generation that needed more sets, a stock
       above it, or more pools than it allows resets the owner instead of growing. */
    if (ceiling && pools > vk_desc_stock_pool_limit(ceiling, pool_sets)) reason = VK_DESC_STOCK_POOL_LIMIT;
    if (ceiling && (st->over || st->sets > ceiling)) reason = VK_DESC_STOCK_SET_LIMIT;
    for (desc_layout_stock *s = st->list; s; s = s->next) { s->used = 0; if (reason) s->count = 0; }
    st->used = 0; st->over = 0; st->max = ceiling;
    if (reason) { atomic_fetch_sub_explicit(&stock_sets_retained, st->sets, memory_order_relaxed); st->sets = st->pressure = 0; }
    return reason;
}
static VkDescriptorSet alloc_set(rec_context *c, VkDescriptorSetLayout layout) {
    if (c->stock_on) return vk_desc_stock_take(&c->stock, layout, alloc_sets, c);
    VkDescriptorSet set; (void)alloc_sets(c, layout, 1, &set); return set;
}
/* Pools past keep are empty (reset, or never used since the last rebuild): destroyed, their driver memory goes back. */
static void descriptors_trim(rec_context *c, uint32_t keep) {
    if (keep >= c->ndp) return;
    for (uint32_t i = keep; i < c->ndp; i++) vkDestroyDescriptorPool(V.dev, c->dp[i], NULL);
    atomic_fetch_sub_explicit(&memory_dpools, c->ndp - keep, memory_order_relaxed);
    c->stock_events[VK_DESC_STOCK_REASONS] += c->ndp - keep; c->ndp = keep;
}
static void descriptors_recycle(rec_context *c) {
    int want = vk_desc_stock_want();
    if (c->stock_on && !want) {   /* switched off live: give the stock's sets and pools back */
        vk_desc_stock_free(&c->stock);
        descriptors_trim(c, 0); c->stock_events[VK_DESC_STOCK_OFF]++;
        c->curdp = c->sets = 0; c->stock_on = 0;
        return;
    }
    uint32_t ceiling = want ? vk_desc_stock_ceiling() : 0, keep = c->ndp;
    if (c->stock_on) {
        int reason = vk_desc_stock_retire(c->stock, ceiling, c->ndp, REC_POOL_SETS);
        if (!reason) return;
        c->stock_events[reason]++;
        if (reason != VK_DESC_STOCK_PRESSURE) keep = vk_desc_stock_pool_limit(ceiling, REC_POOL_SETS);
    } else if (want && c->ndp > vk_desc_stock_pool_limit(ceiling, REC_POOL_SETS)) {   /* switched on live over the limit */
        keep = vk_desc_stock_pool_limit(ceiling, REC_POOL_SETS); c->stock_events[VK_DESC_STOCK_POOL_LIMIT]++;
    }
    /* A stock rebuild resets only pools allocated since the previous one; the default keeps the old policy. */
    uint32_t dirty = c->stock_on ? (c->ndp ? c->curdp + 1 : 0) : c->ndp;
    if (dirty > keep) dirty = keep;
    for (uint32_t i = 0; i < dirty; i++) { VKCHECK(vkResetDescriptorPool(V.dev, c->dp[i], 0)); c->descriptor_resets++; }
    descriptors_trim(c, keep);
    c->curdp = c->sets = 0;
    c->stock_on = want;   /* switched on live: the stock starts empty on reset pools */
}
#ifdef TOTK_VK_TESTS
int vk_record_test_descriptor_stock(void) {
    (void)vk_record_enabled();
    rec_context *c = VK_CALLOC(1, sizeof *c); c->stock_on = vk_desc_stock_want();
    VkDescriptorSetLayout layout[2]; VkDescriptorSet first[2][100]; int ok = 1;
    int unlimited = descriptor_stock && !vk_desc_stock_ceiling();   /* the exact counts below; a ceiling has its own fixture */
    for (unsigned l = 0; l < 2; l++) {
        VkDescriptorSetLayoutBinding binding = {.binding = 0, .descriptorCount = 1,
            .descriptorType = l ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        VkDescriptorSetLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 1, .pBindings = &binding};
        VKCHECK(vkCreateDescriptorSetLayout(V.dev, &ci, NULL, &layout[l]));
    }
    /* No GPU uses these sets: each explicit recycle models one completed owning-slot generation.
       Actual fence/worker/writable behaviour is checked by the ordinary cross-mode draw/lag fixtures. */
    for (unsigned epoch = 0; epoch < 10; epoch++) {
        VkDescriptorSet current[2][100];
        for (unsigned l = 0; l < 2; l++) for (unsigned i = 0; i < 100; i++) {
            VkDescriptorSet set = current[l][i] = alloc_set(c, layout[l]);
            for (unsigned k = 0; k < i; k++) ok &= current[l][k] != set;
            if (l) for (unsigned k = 0; k < 100; k++) ok &= current[0][k] != set;
            if (!epoch) first[l][i] = set;
            else if (unlimited) ok &= first[l][i] == set;
        }
        descriptors_recycle(c);
    }
    if (unlimited) ok &= c->descriptor_sets == 256 && c->descriptor_calls == 18 && !c->descriptor_resets;
    else if (!descriptor_stock) ok &= c->descriptor_sets == 2000 && c->descriptor_calls == 2000 && c->descriptor_resets == 10;
    printf("descriptor-stock stock=%d ten-generations: sets=%llu calls=%llu resets=%llu pools=%u\n", descriptor_stock,
        (unsigned long long)c->descriptor_sets, (unsigned long long)c->descriptor_calls,
        (unsigned long long)c->descriptor_resets, c->ndp);
    if (unlimited) {
        for (unsigned i = 0; i < 1400; i++) (void)alloc_set(c, layout[0]);
        descriptors_recycle(c); uint64_t resets = c->descriptor_resets;
        for (unsigned epoch = 0; epoch < 31; epoch++) {
            (void)alloc_set(c, layout[1]); descriptors_recycle(c);
            ok &= c->descriptor_resets == resets;
        }
        (void)alloc_set(c, layout[1]); descriptors_recycle(c);
        ok &= c->descriptor_resets > resets && !c->stock->sets;
        uint64_t previous = c->descriptor_sets;
        (void)alloc_set(c, layout[0]); ok &= c->descriptor_sets == previous + 1;
        printf("descriptor-stock pressure: resets=%llu; rebuild invalidates every old stock before checkout\n",
            (unsigned long long)(c->descriptor_resets - resets));
    }
    for (uint32_t i = 0; i < c->ndp; i++) vkDestroyDescriptorPool(V.dev, c->dp[i], NULL);
    atomic_fetch_sub_explicit(&memory_dpools, c->ndp, memory_order_relaxed);
    vk_desc_stock_free(&c->stock);
    free(c->dp); free(c);
    for (unsigned l = 0; l < 2; l++) vkDestroyDescriptorSetLayout(V.dev, layout[l], NULL);
    return ok;
}
static void test_live(const char *lines) {   /* stage and apply like totk.ctl at a presented frame */
    totk_live_lines l = {{0}}; totk_live_feed(&l, lines, strlen(lines)); totk_live_frame(0);
}
/* TOTK_VK_DESC_STOCK_MAX_SETS on one recorder context, set live at its handoffs (no GPU uses these sets: each
   recycle models one completed owning-slot generation, as above). */
int vk_record_test_descriptor_ceiling(void) {
    (void)vk_record_enabled();
    test_live("set TOTK_VK_DESC_STOCK=1\nset TOTK_VK_DESC_STOCK_MAX_SETS=64\n");
    rec_context *c = VK_CALLOC(1, sizeof *c); c->stock_on = vk_desc_stock_want();
    VkDescriptorSetLayoutBinding binding = {.binding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
    VkDescriptorSetLayout layout; VKCHECK(vkCreateDescriptorSetLayout(V.dev, &ci, NULL, &layout));
    int ok = c->stock_on && vk_desc_stock_ceiling() == 64;
    /* A generation of 100 checkouts: the stock stops at 64, the rest are distinct sets outside it. */
    VkDescriptorSet seen[100];
    for (unsigned i = 0; i < 100; i++) {
        seen[i] = alloc_set(c, layout);
        for (unsigned k = 0; k < i; k++) ok &= seen[k] != seen[i];
    }
    ok &= c->stock->sets == 64 && c->stock->over == 36;
    descriptors_recycle(c);
    ok &= c->stock_events[VK_DESC_STOCK_SET_LIMIT] == 1 && !c->stock->sets && c->ndp <= vk_desc_stock_pool_limit(64, REC_POOL_SETS);
    /* Under the ceiling the stock is reused: 40 checkouts grow it in batches to 64 (the last one cut at the ceiling),
       and a second generation of 40 allocates nothing. */
    for (unsigned i = 0; i < 40; i++) (void)alloc_set(c, layout);
    descriptors_recycle(c); uint64_t allocated = c->descriptor_sets;
    for (unsigned i = 0; i < 40; i++) (void)alloc_set(c, layout);
    descriptors_recycle(c);
    ok &= c->descriptor_sets == allocated && c->stock->sets == 64 && c->stock_events[VK_DESC_STOCK_SET_LIMIT] == 1;
    /* Lowered live below the stock: the next handoff resets at once. */
    test_live("set TOTK_VK_DESC_STOCK_MAX_SETS=16\n");
    descriptors_recycle(c);
    ok &= c->stock_events[VK_DESC_STOCK_SET_LIMIT] == 2 && !c->stock->sets;
    /* One set: 3,000 checkouts need three 1,024-set pools; the handoff keeps two and destroys the third. */
    test_live("set TOTK_VK_DESC_STOCK_MAX_SETS=1\n");
    descriptors_recycle(c);
    for (unsigned i = 0; i < 3000; i++) (void)alloc_set(c, layout);
    uint32_t peak = c->ndp; uint64_t destroyed = c->stock_events[VK_DESC_STOCK_REASONS];
    descriptors_recycle(c);
    ok &= peak == 3 && c->ndp == vk_desc_stock_pool_limit(1, REC_POOL_SETS) && c->ndp == 2 &&
        c->stock_events[VK_DESC_STOCK_REASONS] == destroyed + 1;
    /* Switched off live: stock and every pool go. */
    test_live("set TOTK_VK_DESC_STOCK=0\n");
    descriptors_recycle(c);
    ok &= !c->stock && !c->ndp && !c->stock_on && c->stock_events[VK_DESC_STOCK_OFF] == 1;
    printf("descriptor-stock ceiling: set-limit resets %llu, pool-limit resets %llu, off %llu, pools destroyed %llu, peak pools %u\n",
        (unsigned long long)c->stock_events[VK_DESC_STOCK_SET_LIMIT], (unsigned long long)c->stock_events[VK_DESC_STOCK_POOL_LIMIT],
        (unsigned long long)c->stock_events[VK_DESC_STOCK_OFF], (unsigned long long)c->stock_events[VK_DESC_STOCK_REASONS], peak);
    test_live("unset TOTK_VK_DESC_STOCK\nunset TOTK_VK_DESC_STOCK_MAX_SETS\n");
    free(c->dp); free(c);
    vkDestroyDescriptorSetLayout(V.dev, layout, NULL);
    return ok;
}
#endif
#ifdef TOTK_GAME_MKW
/* ---------- P6 Q1 recorder diagnostics (docs/design/P6-perf-plan.md 9.1.4-9.1.6, 10.2 line Q1) ----------
   Read once in vk_record_enabled() before the workers start, all off by default, none on its list that turns the
   recorder's threads off.
   TOTK_VK_REC_PUSH_LOCK=1: one global lock around push_set's vkCmdPushDescriptorSetWithTemplateKHR, the only push into a
     recorder secondary (candidate 1: a driver that shares state through a push template recorded on several threads).
   TOTK_VK_REC_SERIAL=1: one global lock around record_job's body, worker chunks and the walker's inline chunks alike, so
     no two secondaries are ever recorded at once (candidate 2).
   TOTK_VK_REC_VERIFY=<bits>:
     1 every recorded draw is resolved again at assembly (record_assemble_inner, after the worker joined and before
       vkCmdExecuteCommands; the totk-submit thread under asynchronous submission) by descriptor_set's rule from the same
       frozen spans and packet, with no hints, caches or memos, and compared with what the recording thread bound or
       pushed: a digest per set (only what is written: binding, element, type and buffer / offset / range, view /
       sampler / layout or buffer view; a recorder zero buffer counts as "zero"), per draw's vertex bindings and index
       binding; template-sig: the draw's descriptors against what the set's update template was made of (vk_record_template
       registers its own; push templates once vk_draw.c calls vk_record_verify_template_entries, stage 2). The
       recording thread itself counts cache-stale (a cache hit whose set holds other than this draw resolves to) and
       push-skip-stale (a push left out by the same-descriptors memo while the last push differs).
     2 the packet (draws, descriptors, events) is digested at dispatch, again before the recording thread reads it and
       again at assembly (after-dispatch / during-record), and the four packet writers count a write into a dispatched
       job; the job's generation is checked against the sealed one.
     4 (dead handles) and 8 (live uniforms) need hooks in vk_res.c / nvn_vk.c / vk_draw.c (stage 2): ignored here.
   TOTK_VK_REC_VERIFY_DIE=1: the first mismatch aborts (host tests: tools/rec_selftest).
   Lines: "[rec-verify]" every 300 frames and the first 32 mismatches in red; "[rec-q1]" how often the two locks were
   taken and waited for. Verification costs recording time and changes timing: never in a group that measures fps. */
enum { RV_RESOLVE = 1, RV_PACKET = 2, RV_ORACLE = 16 /* P6 C9: the walker's own resolution of every deferred binding */ };
enum { RVP_NONE, RVP_WRITE, RVP_CACHE, RVP_PUSH, RVP_PUSH_SAME, RVP_PUSH_EQUAL };
enum { RVC_DRAWS, RVC_SETS, RVC_STORAGE, RVC_UNIFORM_ZERO, RVC_PUSH, RVC_OTHER, RVC_VERTEX, RVC_INDEX, RVC_TEMPLATE,
       RVC_TEMPLATE_UNKNOWN, RVC_CACHE_STALE, RVC_PUSH_STALE, RVC_PACKET_AFTER, RVC_PACKET_DURING, RVC_WRITE_AFTER,
       RVC_GENERATION, RVC_PATH /* + RVP_*: the re-checked sets by how the recording thread bound them */, RVC_N = RVC_PATH + RVP_PUSH_EQUAL + 1 };
_Static_assert(RVC_N <= 24, "rec_job.rv_local holds every verify counter");
static const char *const rv_path_name[] = {"not recorded", "written", "cache hit", "pushed", "push left out (same packet descriptors)",
    "push left out (equal to the last push)"};
typedef struct rv_ent { uint64_t v[3]; uint32_t binding, element, type; } rv_ent;   /* one resolved descriptor, canonical */
typedef struct rv_draw { uint64_t set[2], vertex, index; uint32_t at[2]; uint8_t path[2], reuse[2] /* P6 C9-4: raw reuse */; } rv_draw;
static int rv_push_lock, rv_serial, rv_verify, rv_die;
static pthread_mutex_t rv_push_mu = PTHREAD_MUTEX_INITIALIZER, rv_serial_mu = PTHREAD_MUTEX_INITIALIZER, rv_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t rv_push_n, rv_push_waits, rv_serial_n, rv_serial_waits, rv_serial_wait_ns;
static _Atomic uint64_t rv_count[RVC_N], rv_frame;
static _Atomic unsigned rv_details;
/* P6 C9 re-check counts ([rec-c9-verify]): sets with raw values, their fresh resolutions, the mismatches by class */
enum { C9V_SETS, C9V_U_SNAPSHOT, C9V_U_POOL, C9V_U_ZERO, C9V_SAMPLERS, C9V_FRESH_U, C9V_FRESH_S, C9V_REUSE_STALE,
       C9V_ORACLE_U, C9V_ORACLE_S, C9V_MOVED, C9V_N };
static _Atomic uint64_t c9v_count[C9V_N];
static struct { uint64_t frame, c[RVC_N], c9[C9V_N]; } rv_ring[8];   /* rv_mu: the last 8 frames' counts (vk_record_verify_dump) */
#define RVH(x) ((uint64_t)(uintptr_t)(x))
#define RV_ZERO UINT64_C(0x7a65726f7a65726f)
#define RV_DETAIL(...) do { if (atomic_fetch_add_explicit(&rv_details, 1, memory_order_relaxed) < 32) LOGV("【红】[rec-verify] " __VA_ARGS__); } while (0)
static void rv_fail(const char *what) {
    if (rv_die) DIE("[rec-verify] %s: TOTK_VK_REC_VERIFY_DIE=1 stops at the first mismatch", what);
}
void vk_record_verify_fail(const char *what) { rv_fail(what); }   /* P8 R7: vk_draw.c's own checks (the caller logs the detail) */
#ifdef TOTK_VK_TESTS
/* Host fault injection (tools/rec_selftest): TOTK_VK_REC_TEST_INJECT=cache|resolve|packet[:K] corrupts the K-th chance
   once: a descriptor-set cache hit returns another cached set of the same layout; a resolved buffer descriptor is 256
   bytes off (consistently, so only the re-check sees it); a dispatched packet's blend constant changes.
   TOTK_VK_REC_TEST_CHUNK_SEED=<n>: every job takes a pseudo-random draw limit in 1..TOTK_VK_REC_CHUNK_DRAWS. */
enum { RVI_NONE, RVI_CACHE, RVI_RESOLVE, RVI_PACKET, RVI_C9SNAP, RVI_C9REUSE, RVI_PRERESET, RVI_PREGUARD, RVI_R7STALE };   /* prereset, preguard: P8 R1 (p8_prereset); r7stale: P8 R7 (vk_record_committed) */
enum { RVI_SIDEWAIT = RVI_R7STALE + 1, RVI_SIDECLAIM, RVI_SIDESTALL, RVI_SIDESPLIT, RVI_SIDEBUSY };   /* P8 R6 (vk_record_side_run, p8_side_claim, p8_side_busy) */
static int rv_inject; static uint32_t rv_inject_at = 1; static uint64_t rv_chunk_seed;
static _Atomic uint32_t rv_inject_seen;
static int rv_inject_now(void) { return atomic_fetch_add_explicit(&rv_inject_seen, 1, memory_order_relaxed) + 1 == rv_inject_at; }
#endif
static void rv_init(void) {
    const char *e;
    e = getenv("TOTK_VK_REC_PUSH_LOCK"); rv_push_lock = e && atoi(e) != 0;
    e = getenv("TOTK_VK_REC_SERIAL"); rv_serial = e && atoi(e) != 0;
    e = getenv("TOTK_VK_REC_VERIFY"); int bits = e && *e ? (int)strtol(e, NULL, 0) : 0;
    rv_verify = bits & (RV_RESOLVE | RV_PACKET | RV_ORACLE);
    if (rv_verify & RV_ORACLE) rv_verify |= RV_RESOLVE;   /* P6 C9: the oracle is compared with what bit 1's bookkeeping noted */
    e = getenv("TOTK_VK_REC_VERIFY_DIE"); rv_die = rv_verify && e && atoi(e) != 0;
#ifdef TOTK_VK_TESTS
    e = getenv("TOTK_VK_REC_TEST_INJECT");
    if (e && *e) {
        rv_inject = !strncmp(e, "cache", 5) ? RVI_CACHE : !strncmp(e, "resolve", 7) ? RVI_RESOLVE : !strncmp(e, "packet", 6) ? RVI_PACKET :
            /* P6 C9: a snapshot lookup returns the neighbouring copy; raw reuse ignores a changed snapshot index (c9samp,
               c9clean and c9frozen are the host test's own: its sampler registry and its walker) */
            !strncmp(e, "c9snap", 6) ? RVI_C9SNAP : !strncmp(e, "c9reuse", 7) ? RVI_C9REUSE :
            /* P8 R1: parks reset contexts whose slot is still in flight, from the K-th such context on (the GPU must see the sets
               they lost); preguard: the K-th such context passes the lease check (as if its leases had come back) and must be
               stopped by the retirement check */
            !strncmp(e, "prereset", 8) ? RVI_PRERESET : !strncmp(e, "preguard", 8) ? RVI_PREGUARD :
            /* P8 R7: vk_record_committed checks neither the chunk's id nor the draw's info mark (any range inside the
               chunk's descriptors is handed out) */
            !strncmp(e, "r7stale", 7) ? RVI_R7STALE : RVI_NONE;
        /* P8 R6: sidewait, the walker returns once nothing is left to claim (parts still running); sideclaim, a part is
           claimed by a read and a write, not a swap (parts run twice); sidestall, a worker that read a fork's claim word
           sleeps until the walker publishes the next fork (which pauses 100 us between its values and its claim word), then
           goes on with the old word; sidesplit, the same stall under the reviewed design (the count of parts read apart from
           the word, done counted without its epoch, the walker waiting for >= parts): parts of the next fork must run twice;
           sidebusy, vk_record_side_begin does not refuse while chunks are queued or taken (the negative control of that check) */
        if (!rv_inject) rv_inject = !strcmp(e, "sidewait") ? RVI_SIDEWAIT : !strcmp(e, "sideclaim") ? RVI_SIDECLAIM :
                                    !strcmp(e, "sidestall") ? RVI_SIDESTALL : !strcmp(e, "sidesplit") ? RVI_SIDESPLIT :
                                    !strcmp(e, "sidebusy") ? RVI_SIDEBUSY : RVI_NONE;
        const char *k = strchr(e, ':'); if (k && atoi(k + 1) > 0) rv_inject_at = (uint32_t)atoi(k + 1);
    }
    e = getenv("TOTK_VK_REC_TEST_CHUNK_SEED"); if (e && *e) rv_chunk_seed = strtoull(e, NULL, 0);
#endif
    if (rv_push_lock || rv_serial || bits)
        LOGV("recorder diagnostics (P6 Q1): push lock %s, serial recording %s, verify 0x%x (1 re-check at assembly, 2 packet immutability, 16 C9 walker oracle%s)%s",
             rv_push_lock ? "on" : "off", rv_serial ? "on" : "off", rv_verify,
             bits & ~(RV_RESOLVE | RV_PACKET | RV_ORACLE) ? "; 4 dead handles and 8 live uniforms need stage-2 hooks: ignored" : "",
             rv_die ? ", the first mismatch aborts" : "");
}
/* ---------- P6 C9: binding resolution on the recording workers (docs/design/P6-C9-bind-worker.md) ----------
   The walker (vk_draw.c vk_draw_c9.inc) leaves raw values for clean, aligned uniforms its frozen spans resolve and for
   sampler ids (vk_c9_rules.h); rec_resolve below turns them into the descriptors the walker would have bound at the freeze,
   from the draw's frozen inputs only: its snapshot index (d->snaps, built and released here on the walker), its frozen spans
   and the sampler registry through vk_samp_peek. No live lookup and no pool lock on a worker (review of C9). Read once with
   the recorder controls (c9_init); nvn_vk.c's side registers at load (vk_c9_nv.inc), without it no uniform is deferred. */
static unsigned c9_kinds;            /* launch value: VK_C9_* (0: off) */
static _Atomic int c9_latched;       /* a C9 mismatch at assembly: the walker stops deferring (vk_record_bind_latch) */
static VkSampler c9_dummy;           /* what sid 0 or an unregistered sid binds: vk_dummy_sampler(), from the walker */
const vk_record_c9_nv *vk_record_c9_nv_ops;
static _Atomic uint64_t c9_totals[C9C_N], c9_totals_inline[C9C_N];   /* inline: resolved on the walker's own context (inline chunks) */
int nvn_a1_lag_configured(void) __attribute__((weak));   /* hle_nvn.c, P6 A1: the game is told a frame is done before it is */
static uint64_t c9_snap_builds, c9_snap_entries, c9_snap_ns, c9_snap_fail;   /* walker */
static vk_record_snaps *c9_snaps_cur;          /* walker: the current snapshot generation's index (one reference) */
static uint64_t c9_snaps_failed = UINT64_MAX;  /* the generation whose copy could not be made: no uniform deferred in it */
static struct { vk_record_snaps **held; uint32_t n, cap; } c9_slot_snaps[REC_RING];   /* walker: the indexes a slot's draws use */
unsigned vk_record_bind_kinds(void) { (void)vk_record_enabled(); return c9_kinds; }
int vk_record_bind_latched(void) { return atomic_load_explicit(&c9_latched, memory_order_relaxed); }
void vk_record_bind_latch(const char *why) {
    if (!atomic_exchange(&c9_latched, 1))
        LOGV("【红】[rec-c9] binding resolution goes back to the walker for the rest of the session (TOTK_VK_REC_BIND_WORKER latched off): %s", why);
}
void vk_record_c9_dummies(VkSampler sampler) { c9_dummy = sampler; }
static void c9_init(void) {
    const char *e = getenv("TOTK_VK_REC_BIND_WORKER"); int on = e && atoi(e) != 0;
    e = getenv("TOTK_VK_REC_BIND_KINDS"); unsigned kinds = e && *e ? (unsigned)strtoul(e, NULL, 0) & VK_C9_KINDS : VK_C9_KINDS;
    if (!on) return;
    const vk_record_c9_nv *nv = vk_record_c9_nv_ops; const char *uniform = "on", *sampler = "on";
    if ((kinds & VK_C9_UBO) && !(nv && nv->snaps_generation && nv->snaps_build && nv->ub_clean && nv->spans_aligned && nv->rename_on)) {
        kinds &= ~VK_C9_UBO; uniform = "off (nvn_vk.c does not include vk_c9_nv.inc: no snapshot index or clean map)";
    } else if ((kinds & VK_C9_UBO) && !nv->rename_on()) {   /* review of C9: the worker's pool-snapshot rule is vk_ub_rename's, which is off */
        kinds &= ~VK_C9_UBO; uniform = "off (uniform renaming is off: TOTK_VK_UB_RENAME=0 or TOTK_VK_OFF=rename/all; the worker's rule assumes it)";
    } else if (!(kinds & VK_C9_UBO)) uniform = "off (TOTK_VK_REC_BIND_KINDS)";
    if (!(kinds & VK_C9_SAMP)) sampler = "off (TOTK_VK_REC_BIND_KINDS)";
    else if (nvn_a1_lag_configured && nvn_a1_lag_configured()) {   /* the game may re-register an id before a worker resolved it (3.5) */
        kinds &= ~VK_C9_SAMP; sampler = "off (P6 A1 with TOTK_OHOS_MKW_ASYNC_LAG=1: the game is told a frame is done before its samplers were resolved)";
    }
    if (ds_off) kinds &= ~VK_C9_REUSE;
    if (!(kinds & (VK_C9_UBO | VK_C9_SAMP))) kinds = 0;
    c9_kinds = kinds;
    LOGV("recorder bind worker (P6 C9, TOTK_VK_REC_BIND_WORKER=1, TOTK_VK_REC_BIND_KINDS=%s): uniforms %s, samplers %s, worker raw reuse %s; textures stay on the walker",
         e && *e ? e : "7", uniform, sampler, kinds & VK_C9_REUSE ? "on" : "off");
}
/* Walker: the snapshot index of this draw's freeze (4.2), one copy per snapshot generation, held by every slot whose draws use
   it until vk_record_slot_reset (after the slot's jobs were joined, assembled and re-checked). */
static const vk_record_snaps *c9_snaps_capture(unsigned slot) {
    const vk_record_c9_nv *nv = vk_record_c9_nv_ops;
    uint64_t generation = nv->snaps_generation();
    if (!c9_snaps_cur || c9_snaps_cur->generation != generation) {
        if (c9_snaps_cur && !--c9_snaps_cur->refs) free(c9_snaps_cur);
        c9_snaps_cur = NULL;
        if (generation == c9_snaps_failed) return NULL;
        uint64_t t0 = host_now_ns();
        vk_record_snaps *s = nv->snaps_build();
        if (!s) {
            c9_snaps_failed = generation; c9_snap_fail++;
            LOGV("【红】[rec-c9] no snapshot index for snapshot generation %llu (out of memory): its uniforms stay on the walker", (unsigned long long)generation);
            return NULL;
        }
        s->generation = generation; s->refs = 1; c9_snaps_cur = s;
        c9_snap_builds++; c9_snap_entries += s->n; c9_snap_ns += host_now_ns() - t0;
    }
    __typeof__(c9_slot_snaps[0]) *h = &c9_slot_snaps[slot];
    if (!h->n || h->held[h->n - 1] != c9_snaps_cur) {
        if (h->n == h->cap) { h->cap = h->cap ? h->cap * 2 : 4; h->held = VK_REALLOC(h->held, (size_t)h->cap * sizeof *h->held); }
        h->held[h->n++] = c9_snaps_cur; c9_snaps_cur->refs++;
    }
    return c9_snaps_cur;
}
static void c9_snaps_reset(unsigned slot) {
    __typeof__(c9_slot_snaps[0]) *h = &c9_slot_snaps[slot];
    for (uint32_t i = 0; i < h->n; i++) if (!--h->held[i]->refs) free(h->held[i]);
    h->n = 0;
}
/* One resolution rule for descriptor_set, push_set and the re-check (C9-1: it was three copies). how: RR_INJECT host fault
   injection on this path; RR_FRESH the re-check: no injection, no cache, the sampler registry itself. c: the recording
   context (its zero buffer), NULL at assembly (zero given). C9 off: what the three copies did. */
enum { RR_INJECT = 1, RR_FRESH = 2 };
static VkDescriptorBufferInfo zero_buffer(rec_context *c);
typedef struct { const vk_record_spans *spans; int *hints; } rr_spans;
static int rr_frozen(void *ctx, uint64_t a, VkBuffer *b, uint64_t *o, uint64_t *available) {
    const rr_spans *x = ctx; return vk_record_resolve(x->spans, a, 1, b, o, available, x->hints);
}
#ifdef TOTK_VK_TESTS
static int rv_inject_now(void);
static int rr_find_inject(const vk_record_snaps *s, uint64_t a, uint64_t n, VkDescriptorBufferInfo *out) {   /* c9snap */
    VkDescriptorBufferInfo next;
    if (vk_record_snaps_find_adjacent(s, a, n, &next) && rv_inject_now()) { *out = next; return 1; }
    return vk_record_snaps_find(s, a, n, out);
}
#endif
static void c9_uniform(rec_context *c, const vk_record_draw *d, const vk_record_spans *spans, int *hints, vk_record_descriptor *x,
                       VkDescriptorBufferInfo zero, unsigned how, uint64_t *counts) {
    rr_spans ctx = {spans, hints}; VkDescriptorBufferInfo out;
    vk_c9_snaps_find find = vk_record_snaps_find;
#ifdef TOTK_VK_TESTS
    if (!(how & RR_FRESH) && rv_inject == RVI_C9SNAP) find = rr_find_inject;
#endif
    unsigned path = vk_c9_uniform_resolve(d->snaps, x->raw.address, x->raw.size, V.props.limits.maxUniformBufferRange, find, rr_frozen, &ctx, &out);
    x->b = path == C9_U_ZERO ? (c ? zero_buffer(c) : zero) : out;
    if (counts) counts[path]++;
}
static void c9_sampler(const vk_record_draw *d, vk_record_descriptor *x, unsigned how, uint64_t *counts) {
    int sid = vk_c9_sampler_sid(x->raw.address);
    VkSampler s = sid > 0 ? vk_samp_peek(sid, (how & RR_FRESH) != 0) : VK_NULL_HANDLE;   /* vk_draw.c: sid ? vk_samp_by_id(sid) : NULL */
    if (counts) {
        counts[C9C_SAMPLERS]++; if (!s) counts[C9C_SAMP_DUMMY]++;
        if (d->samp_epoch != (uint32_t)vk_record_sampler_revision()) counts[C9C_SAMP_MOVED]++;   /* information (3.5) */
    }
    x->i.sampler = s ? s : c9_dummy;
    memset(&x->b, 0, sizeof x->b);   /* the resolved descriptor is byte for byte the walker's (b unused, 0): the set cache and the push compare see equal sets (review of C9) */
}
static void rec_resolve(rec_context *c, const vk_record_draw *d, const vk_record_spans *spans, int *hints, vk_record_descriptor *info,
                        uint32_t count, VkDescriptorBufferInfo zero, unsigned how, uint64_t *counts) {
    unsigned c9 = d ? d->c9 : 0;
    for (uint32_t i = 0; i < count; i++) {
        vk_record_descriptor *x = &info[i];
        if (x->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || x->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            if (!x->b.buffer) {
                VkBuffer buffer; uint64_t offset, available;
                if ((c9 & VK_C9_UBO) && x->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && x->raw.address) c9_uniform(c, d, spans, hints, x, zero, how, counts);
                else if (x->raw.address && vk_record_resolve(spans, x->raw.address, 1, &buffer, &offset, &available, hints)) {
                    uint64_t limit = x->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? V.props.limits.maxStorageBufferRange : V.props.limits.maxUniformBufferRange;
                    uint64_t range = !x->raw.size || x->raw.size > limit ? limit : x->raw.size;
                    x->b = (VkDescriptorBufferInfo){buffer, offset, range < available ? range : available};
#ifdef TOTK_VK_TESTS
                    if ((how & RR_INJECT) && rv_inject == RVI_RESOLVE && rv_inject_now()) x->b.offset += 256;   /* host fault injection */
#endif
                } else x->b = c ? zero_buffer(c) : zero;
            }
        } else {
            if ((c9 & VK_C9_SAMP) && (x->type == VK_DESCRIPTOR_TYPE_SAMPLER || x->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) &&
                vk_c9_is_sampler_raw(x->raw.address)) c9_sampler(d, x, how, counts);
            if (x->i.imageView) x->i.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
    }
}
/* 1: a raw uniform, 2: a raw sampler of the draw (its input descriptor), 0: resolved by the walker */
static unsigned c9_raw_kind(const vk_record_draw *d, const vk_record_descriptor *x) {
    if ((d->c9 & VK_C9_UBO) && x->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && !x->b.buffer && x->raw.address) return 1;
    if ((d->c9 & VK_C9_SAMP) && (x->type == VK_DESCRIPTOR_TYPE_SAMPLER || x->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) &&
        vk_c9_is_sampler_raw(x->raw.address)) return 2;
    return 0;
}
static void rv_serial_enter(void) {
    if (!rv_serial) return;
    if (pthread_mutex_trylock(&rv_serial_mu)) {
        uint64_t t0 = host_now_ns(); pthread_mutex_lock(&rv_serial_mu);
        atomic_fetch_add_explicit(&rv_serial_waits, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&rv_serial_wait_ns, host_now_ns() - t0, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(&rv_serial_n, 1, memory_order_relaxed);
}
static void rv_serial_leave(void) { if (rv_serial) pthread_mutex_unlock(&rv_serial_mu); }
static void rv_push_enter(void) {
    if (pthread_mutex_trylock(&rv_push_mu)) {
        pthread_mutex_lock(&rv_push_mu); atomic_fetch_add_explicit(&rv_push_waits, 1, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(&rv_push_n, 1, memory_order_relaxed);
}
void vk_record_cmd_push(VkCommandBuffer cb, VkDescriptorUpdateTemplate update, VkPipelineLayout layout, uint32_t set, const void *data) {
    if (rv_push_lock) rv_push_enter();
    vk_cmd_push_template(cb, update, layout, set, data);
    if (rv_push_lock) pthread_mutex_unlock(&rv_push_mu);
}
static inline uint64_t rv_mix(uint64_t h, uint64_t v) {
    h ^= v + UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
    h *= UINT64_C(0xff51afd7ed558ccd); return h ^ (h >> 32);
}
static uint64_t rv_bytes(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, b + i, 8); h = (h ^ w) * UINT64_C(0x9e3779b97f4a7c15); h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ b[i]) * UINT64_C(0x100000001b3);
    return h;
}
/* What a descriptor writes, by type (a union's other bytes and the lag fields are not written); zero: this recording
   context's zero buffer, or VK_NULL_HANDLE (a range resolved nowhere in the re-check). */
static rv_ent rv_entry_of(const vk_record_descriptor *d, VkBuffer zero) {
    rv_ent e; memset(&e, 0, sizeof e);
    e.binding = d->binding; e.element = d->element; e.type = (uint32_t)d->type;
    switch (d->type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        e.v[0] = !d->b.buffer || d->b.buffer == zero ? RV_ZERO : RVH(d->b.buffer); e.v[1] = d->b.offset; e.v[2] = d->b.range; break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: e.v[0] = RVH(d->t); break;
    case VK_DESCRIPTOR_TYPE_SAMPLER: e.v[1] = RVH(d->i.sampler); break;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        e.v[0] = RVH(d->i.imageView); e.v[2] = (uint64_t)d->i.imageLayout; break;
    default: e.v[0] = RVH(d->i.imageView); e.v[1] = RVH(d->i.sampler); e.v[2] = (uint64_t)d->i.imageLayout; break;
    }
    return e;
}
static int rv_ent_equal(const rv_ent *a, const rv_ent *b) {
    return a->v[0] == b->v[0] && a->v[1] == b->v[1] && a->v[2] == b->v[2] && a->binding == b->binding &&
        a->element == b->element && a->type == b->type;
}
static uint64_t rv_ent_mix(uint64_t h, const rv_ent *e) {
    return rv_mix(rv_mix(rv_mix(h, (uint64_t)e->binding << 32 | e->element), e->type), rv_mix(rv_mix(e->v[0], e->v[1]), e->v[2]));
}
/* A set's digest: layout (VK_NULL_HANDLE for a pushed set), update template and what each descriptor writes. */
static uint64_t rv_set_digest(VkDescriptorSetLayout layout, VkDescriptorUpdateTemplate update, const vk_record_descriptor *info,
                              uint32_t count, VkBuffer zero) {
    uint64_t h = rv_mix(rv_mix(rv_mix(UINT64_C(0x5e7d16e5), RVH(layout)), RVH(update)), count);
    for (uint32_t k = 0; k < count; k++) { rv_ent e = rv_entry_of(&info[k], zero); h = rv_ent_mix(h, &e); }
    return h;
}
static uint64_t rv_vertex_digest(uint32_t mask, const VkBuffer *buffer, const VkDeviceSize *offset, const VkDeviceSize *size,
                                 const VkDeviceSize *stride, VkBuffer zero) {
    uint64_t h = rv_mix(UINT64_C(0x7e47e8), mask);
    for (uint32_t v = 0; v < 17; v++) if (mask >> v & 1)
        h = rv_mix(rv_mix(rv_mix(h, v), !buffer[v] || buffer[v] == zero ? RV_ZERO : RVH(buffer[v])),
                   rv_mix(rv_mix(offset[v], size[v]), stride[v]));
    return h;
}
static uint64_t rv_index_digest(VkBuffer buffer, uint64_t offset, VkIndexType type) {
    return rv_mix(rv_mix(rv_mix(UINT64_C(0x1de8), RVH(buffer)), offset), (uint64_t)type);
}
static uint64_t rv_packet_digest(const rec_job *j) {
    uint64_t h = rv_mix(rv_mix(rv_mix(UINT64_C(0xa5a5), j->count), j->ninfo), j->nevent);
    if (j->count) h = rv_bytes(h, j->draw, (size_t)j->count * sizeof *j->draw);
    if (j->ninfo) h = rv_bytes(h, j->info, (size_t)j->ninfo * sizeof *j->info);
    if (j->nevent) h = rv_bytes(h, j->event, (size_t)j->nevent * sizeof *j->event);
    return h;
}
/* descriptor_set's (and push_set's) rule with no hints, caches or memos; zero: what a range resolved nowhere gets. */
static void rv_resolve(const vk_record_draw *d, const vk_record_spans *spans, const vk_record_descriptor *input, uint32_t count,
                       vk_record_descriptor *out, VkDescriptorBufferInfo zero, uint64_t *c9_counts) {
    memcpy(out, input, count * sizeof *out);
    rec_resolve(NULL, d, spans, NULL, out, count, zero, RR_FRESH, c9_counts);   /* P6 C9-1: the recording threads' own rule */
}
/* Template signatures: the entries vk_record_template makes of a draw's descriptors (its merge rule), digested. */
static uint64_t rv_template_entry_mix(uint64_t h, const VkDescriptorUpdateTemplateEntry *e) {
    return rv_mix(rv_mix(rv_mix(h, (uint64_t)e->dstBinding << 32 | e->dstArrayElement), (uint64_t)e->descriptorCount << 32 | (uint32_t)e->descriptorType),
                  rv_mix(e->offset, e->stride));
}
static uint64_t rv_entries_sig(const VkDescriptorUpdateTemplateEntry *entries, uint32_t n) {
    uint64_t h = UINT64_C(0x7e3b1a7e5);
    for (uint32_t i = 0; i < n; i++) h = rv_template_entry_mix(h, &entries[i]);
    return rv_mix(h, n);
}
static uint64_t rv_input_sig(const vk_record_descriptor *input, uint32_t count) {
    uint64_t h = UINT64_C(0x7e3b1a7e5); uint32_t n = 0; VkDescriptorUpdateTemplateEntry cur; memset(&cur, 0, sizeof cur);
    for (uint32_t i = 0; i < count; i++) {
        const vk_record_descriptor *d = &input[i];
        if (n && cur.dstBinding == d->binding && cur.descriptorType == d->type && cur.dstArrayElement + cur.descriptorCount == d->element) { cur.descriptorCount++; continue; }
        if (n) h = rv_template_entry_mix(h, &cur);
        size_t offset = d->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || d->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ?
            offsetof(vk_record_descriptor, b) : d->type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || d->type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER ?
            offsetof(vk_record_descriptor, t) : offsetof(vk_record_descriptor, i);
        cur = (VkDescriptorUpdateTemplateEntry){.dstBinding = d->binding, .dstArrayElement = d->element,
            .descriptorCount = 1, .descriptorType = d->type, .offset = i * sizeof *input + offset, .stride = sizeof *input};
        n++;
    }
    if (n) h = rv_template_entry_mix(h, &cur);
    return rv_mix(h, n);
}
enum { RV_TEMPLATES = 4096 };
static struct { VkDescriptorUpdateTemplate update; uint64_t sig; } rv_templates[RV_TEMPLATES];   /* rv_mu */
static unsigned rv_template_slot(VkDescriptorUpdateTemplate update) { return (unsigned)(rv_mix(0, RVH(update)) % RV_TEMPLATES); }
static void rv_template_put(VkDescriptorUpdateTemplate update, uint64_t sig) {
    pthread_mutex_lock(&rv_mu);
    unsigned h = rv_template_slot(update);
    for (unsigned k = 0; k < RV_TEMPLATES; k++, h = (h + 1) % RV_TEMPLATES)
        if (!rv_templates[h].update || rv_templates[h].update == update) { rv_templates[h].update = update; rv_templates[h].sig = sig; break; }
    pthread_mutex_unlock(&rv_mu);
}
static int rv_template_get(VkDescriptorUpdateTemplate update, uint64_t *sig) {
    int found = 0;
    pthread_mutex_lock(&rv_mu);
    unsigned h = rv_template_slot(update);
    for (unsigned k = 0; k < RV_TEMPLATES && rv_templates[h].update; k++, h = (h + 1) % RV_TEMPLATES)
        if (rv_templates[h].update == update) { *sig = rv_templates[h].sig; found = 1; break; }
    pthread_mutex_unlock(&rv_mu);
    return found;
}
void vk_record_verify_template_entries(VkDescriptorUpdateTemplate update, const VkDescriptorUpdateTemplateEntry *entries, uint32_t count) {
    (void)vk_record_enabled();
    if ((rv_verify & RV_RESOLVE) && update) rv_template_put(update, rv_entries_sig(entries, count));
}
static uint64_t rv_total(const uint64_t *c) {   /* the mismatches among the counts */
    return c[RVC_STORAGE] + c[RVC_UNIFORM_ZERO] + c[RVC_PUSH] + c[RVC_OTHER] + c[RVC_VERTEX] + c[RVC_INDEX] + c[RVC_TEMPLATE] +
        c[RVC_CACHE_STALE] + c[RVC_PUSH_STALE] + c[RVC_PACKET_AFTER] + c[RVC_PACKET_DURING] + c[RVC_WRITE_AFTER] + c[RVC_GENERATION];
}
static void rv_add(const uint64_t *c, const uint64_t *c9) {
    for (unsigned k = 0; k < RVC_N; k++) if (c[k]) atomic_fetch_add_explicit(&rv_count[k], c[k], memory_order_relaxed);
    for (unsigned k = 0; k < C9V_N; k++) if (c9[k]) atomic_fetch_add_explicit(&c9v_count[k], c9[k], memory_order_relaxed);
    uint64_t frame = atomic_load_explicit(&rv_frame, memory_order_relaxed);
    pthread_mutex_lock(&rv_mu);
    if (rv_ring[frame % 8].frame != frame) { memset(&rv_ring[frame % 8], 0, sizeof rv_ring[0]); rv_ring[frame % 8].frame = frame; }
    for (unsigned k = 0; k < RVC_N; k++) rv_ring[frame % 8].c[k] += c[k];
    for (unsigned k = 0; k < C9V_N; k++) rv_ring[frame % 8].c9[k] += c9[k];
    pthread_mutex_unlock(&rv_mu);
}
void vk_record_verify_dump(const char *why) {
    if (!rv_verify) return;
    pthread_mutex_lock(&rv_mu);
    for (unsigned k = 1; k <= 8; k++) {
        const uint64_t *c = rv_ring[(atomic_load_explicit(&rv_frame, memory_order_relaxed) + k) % 8].c;
        uint64_t frame = rv_ring[(atomic_load_explicit(&rv_frame, memory_order_relaxed) + k) % 8].frame;
        if (!c[RVC_DRAWS] && !rv_total(c)) continue;
        LOGV("[rec-verify] %s: frame %llu: draws %llu, mismatches %llu (sets %llu, vertex %llu, index %llu, template-sig %llu, cache-stale %llu, push-skip-stale %llu, packet %llu/%llu/%llu, generation %llu)",
             why, (unsigned long long)frame, (unsigned long long)c[RVC_DRAWS], (unsigned long long)rv_total(c),
             (unsigned long long)(c[RVC_STORAGE] + c[RVC_UNIFORM_ZERO] + c[RVC_PUSH] + c[RVC_OTHER]), (unsigned long long)c[RVC_VERTEX],
             (unsigned long long)c[RVC_INDEX], (unsigned long long)c[RVC_TEMPLATE], (unsigned long long)c[RVC_CACHE_STALE],
             (unsigned long long)c[RVC_PUSH_STALE], (unsigned long long)c[RVC_PACKET_AFTER], (unsigned long long)c[RVC_PACKET_DURING],
             (unsigned long long)c[RVC_WRITE_AFTER], (unsigned long long)c[RVC_GENERATION]);
        const uint64_t *c9 = rv_ring[(atomic_load_explicit(&rv_frame, memory_order_relaxed) + k) % 8].c9;
        if (c9[C9V_SETS] || c9[C9V_MOVED])   /* P6 C9 */
            LOGV("[rec-c9-verify] %s: frame %llu: raw sets %llu; mismatch fresh uniform %llu sampler %llu reuse-stale %llu, oracle uniform %llu sampler %llu; moved-after-record %llu",
                 why, (unsigned long long)frame, (unsigned long long)c9[C9V_SETS], (unsigned long long)c9[C9V_FRESH_U],
                 (unsigned long long)c9[C9V_FRESH_S], (unsigned long long)c9[C9V_REUSE_STALE], (unsigned long long)c9[C9V_ORACLE_U],
                 (unsigned long long)c9[C9V_ORACLE_S], (unsigned long long)c9[C9V_MOVED]);
    }
    pthread_mutex_unlock(&rv_mu);
}
/* The four packet writers write only the job being built; one that is already dispatched is a bug (bit 2). */
static void rv_check_building(const rec_job *j, const char *function) {
    if (!j->dispatched) return;
    atomic_fetch_add_explicit(&rv_count[RVC_WRITE_AFTER], 1, memory_order_relaxed);
    RV_DETAIL("frame %llu slot %u job %llu: %s writes a packet already dispatched", (unsigned long long)atomic_load(&rv_frame),
              j->slot, (unsigned long long)j->id, function);
    rv_fail("packet written after dispatch");
}
static void rv_describe(char *out, size_t size, const rv_ent *e) {   /* buffer offset range, view sampler layout, or buffer view */
    if (e->v[0] == RV_ZERO) snprintf(out, size, "binding %u[%u] type %u: zero buffer %llu %llu", e->binding, e->element, e->type,
                                      (unsigned long long)e->v[1], (unsigned long long)e->v[2]);
    else snprintf(out, size, "binding %u[%u] type %u: %llx %llx %llx", e->binding, e->element, e->type,
                  (unsigned long long)e->v[0], (unsigned long long)e->v[1], (unsigned long long)e->v[2]);
}
/* Recording side, record_job: the packet check and the per-draw bookkeeping (NULL: not re-checking this job). */
static rv_draw *rv_begin(rec_context *c, rec_job *j, unsigned worker) {
    c->rv_cur = NULL; j->rv_valid = 0;
    if (!rv_verify) return NULL;
    j->rv_worker = worker;
    if (rv_verify & RV_PACKET) {
#ifdef TOTK_VK_TESTS
        if (rv_inject == RVI_PACKET && j->count && rv_inject_now()) j->draw[0].dynamic.blend[0] += 0.5f;
#endif
        uint64_t now = rv_packet_digest(j);
        if (now != j->rv_packet) {
            j->rv_local[RVC_PACKET_AFTER]++;
            RV_DETAIL("frame %llu slot %u gen %llu job %llu worker %u: packet after-dispatch: %u draws %u descriptors %u events, digest %016llx at dispatch, %016llx before recording",
                      (unsigned long long)atomic_load(&rv_frame), j->slot, (unsigned long long)j->generation, (unsigned long long)j->id,
                      worker, j->count, j->ninfo, j->nevent, (unsigned long long)j->rv_packet, (unsigned long long)now);
            rv_fail("packet after-dispatch");
        }
    }
    if (!(rv_verify & RV_RESOLVE) || !j->count) return NULL;
    if (j->count > j->caprv) { j->caprv = j->count; j->rv = VK_REALLOC(j->rv, (size_t)j->caprv * sizeof *j->rv); }
    uint64_t entries = 0;
    for (uint32_t i = 0; i < j->count; i++) entries += (uint64_t)j->draw[i].sets[0].count + j->draw[i].sets[1].count;
    if (entries > UINT32_MAX) DIE("recorder verify: %llu descriptors in one job", (unsigned long long)entries);
    if (entries > j->caprvinfo) { j->caprvinfo = (uint32_t)entries; j->rvinfo = VK_REALLOC(j->rvinfo, (size_t)entries * sizeof *j->rvinfo); }
    j->nrvinfo = 0; j->rv_valid = 1;
    return j->rv;
}
static void rv_note(rec_context *c, rec_job *j, const vk_record_descriptor *resolved, uint32_t count, uint64_t bound, unsigned path) {
    rv_draw *r = c->rv_cur; unsigned s = c->rv_s;
    if (j->nrvinfo + (uint64_t)count > j->caprvinfo) DIE("recorder verify bookkeeping overflow");
    r->set[s] = bound; r->path[s] = (uint8_t)path; r->at[s] = j->nrvinfo;
    for (uint32_t k = 0; k < count; k++) j->rvinfo[j->nrvinfo++] = rv_entry_of(&resolved[k], c->zero.buffer);
}
static void rv_stale(rec_context *c, rec_job *j, unsigned counter, unsigned path, uint64_t now, uint64_t bound) {
    const vk_record_draw *d = &j->draw[c->rv_i];
    j->rv_local[counter]++;
    RV_DETAIL("frame %llu slot %u gen %llu job %llu worker %u draw %u pipeline %llx layout %llx set %u: %s: %s, bound %016llx, this draw resolves to %016llx",
              (unsigned long long)atomic_load(&rv_frame), j->slot, (unsigned long long)j->generation, (unsigned long long)j->id,
              j->rv_worker, c->rv_i, (unsigned long long)RVH(d->pipeline), (unsigned long long)RVH(d->layout), c->rv_s,
              counter == RVC_CACHE_STALE ? "cache-stale" : "push-skip-stale", rv_path_name[path],
              (unsigned long long)bound, (unsigned long long)now);
    rv_fail(counter == RVC_CACHE_STALE ? "cache-stale" : "push-skip-stale");
}
/* push_set's left-out push of the very same packet descriptors: resolve them again and compare with the last push. */
static void rv_push_same(rec_context *c, rec_job *j, uint32_t s, const vk_record_descriptor *input, uint32_t count, VkDescriptorUpdateTemplate update) {
    if (count > c->capinfo) { c->capinfo = count + 16; c->info = VK_REALLOC(c->info, c->capinfo * sizeof *c->info); }
    rv_resolve(c->c9_draw, c->spans, input, count, c->info, (VkDescriptorBufferInfo){c->zero.buffer, 0, 256}, NULL);
    uint64_t now = rv_set_digest(VK_NULL_HANDLE, update, c->info, count, c->zero.buffer);
    uint64_t pushed = rv_set_digest(VK_NULL_HANDLE, update, c->pushed[s], count, c->zero.buffer);
    if (now != pushed) rv_stale(c, j, RVC_PUSH_STALE, RVP_PUSH_SAME, now, pushed);
    rv_note(c, j, c->info, count, pushed, RVP_PUSH_SAME);
}
#ifdef TOTK_VK_TESTS
static unsigned rv_inject_cache(rec_context *c, unsigned at, VkDescriptorSetLayout layout, uint32_t count) {
    for (unsigned k = 0; k < REC_DS_CACHE; k++) {
        if (k == at || !c->cache[k].set || c->cache[k].stamp != c->cache_stamp || c->cache[k].set == c->cache[at].set || c->cache[k].layout != layout || c->cache[k].count != count) continue;
        if (c->cache[k].hash[0] == c->cache[at].hash[0] && c->cache[k].hash[1] == c->cache[at].hash[1]) continue;
        return rv_inject_now() ? k : at;
    }
    return at;
}
#endif
/* Assembly side: every job of a pass after its worker joined, before vkCmdExecuteCommands. */
typedef struct { uint64_t c[RVC_N], c9[C9V_N]; vk_record_descriptor *scratch; uint32_t cap; } rv_acc;
static void rv_mismatch(unsigned slot, const rec_job *j, uint32_t i, const char *what, const char *detail) {
    const vk_record_draw *d = &j->draw[i];
    RV_DETAIL("frame %llu slot %u gen %llu job %llu worker %u draw %u/%u pipeline %llx layout %llx spans %llu: %s: %s; viewport %.0f,%.0f %.0fx%.0f scissor %d,%d %ux%u",
              (unsigned long long)atomic_load(&rv_frame), slot, (unsigned long long)j->generation, (unsigned long long)j->id, j->rv_worker,
              i, j->count, (unsigned long long)RVH(d->pipeline), (unsigned long long)RVH(d->layout),
              (unsigned long long)vk_record_spans_generation(d->spans), what, detail,
              d->dynamic.vp.x, d->dynamic.vp.y, d->dynamic.vp.width, d->dynamic.vp.height,
              d->dynamic.sc.offset.x, d->dynamic.sc.offset.y, d->dynamic.sc.extent.width, d->dynamic.sc.extent.height);
    rv_fail(what);
}
/* P6 C9 at assembly: count a set's raw values by their fresh resolution, and (bit 16) compare each with what the walker's own
   path gave at the freeze (j->c9o), against what the recording thread noted it bound (j->rvinfo). The walker leaves an
   unresolvable uniform all zeros, which a worker binds as its zero buffer: both count as the zero buffer. */
static void c9_check_set(unsigned slot, const rec_job *j, uint32_t i, unsigned s, const vk_record_descriptor *input, uint32_t n,
                         const uint64_t *fresh, rv_acc *a) {
    const vk_record_draw *d = &j->draw[i]; const rv_draw *r = &j->rv[i];
    uint32_t raws = 0; for (uint32_t k = 0; k < n; k++) raws += c9_raw_kind(d, &input[k]) != 0;
    if (!raws) return;
    a->c9[C9V_SETS]++;
    a->c9[C9V_U_SNAPSHOT] += fresh[C9_U_SNAPSHOT] + fresh[C9_U_POOL_SNAPSHOT]; a->c9[C9V_U_POOL] += fresh[C9_U_POOL];
    a->c9[C9V_U_ZERO] += fresh[C9_U_ZERO];
    a->c9[C9V_SAMPLERS] += fresh[C9C_SAMPLERS];
    if (!(rv_verify & RV_ORACLE) || !j->c9o || r->path[s] == RVP_NONE) return;
    const vk_record_descriptor *oracle = j->c9o + d->sets[s].first; const rv_ent *w = j->rvinfo + r->at[s];
    for (uint32_t k = 0; k < n; k++) {
        unsigned kind = c9_raw_kind(d, &input[k]); if (!kind) continue;
        vk_record_descriptor o = oracle[k]; int same; char want[160], have[160], text[512];
        if (kind == 1) {
            if (!o.b.buffer) o.b = (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, 256};
            o.type = input[k].type; o.binding = input[k].binding; o.element = input[k].element;
            rv_ent eo = rv_entry_of(&o, VK_NULL_HANDLE); same = eo.v[0] == w[k].v[0] && eo.v[1] == w[k].v[1] && eo.v[2] == w[k].v[2];
            rv_describe(want, sizeof want, &eo);
            snprintf(text, sizeof text, "set %u binding %u[%u]: raw uniform %#llx size %llu, snapshot index %llu (%u copies), spans %llu: walker %s, worker",
                     s, input[k].binding, input[k].element, (unsigned long long)input[k].raw.address, (unsigned long long)input[k].raw.size,
                     d->snaps ? (unsigned long long)d->snaps->generation : 0ull, d->snaps ? d->snaps->n : 0u,
                     (unsigned long long)vk_record_spans_generation(d->spans), want);
        } else {
            same = RVH(o.i.sampler) == w[k].v[1];
            snprintf(text, sizeof text, "set %u binding %u[%u]: sampler id %d (registry %u at the freeze, %u now): walker %llx, worker",
                     s, input[k].binding, input[k].element, vk_c9_sampler_sid(input[k].raw.address), d->samp_epoch,
                     (uint32_t)vk_record_sampler_revision(), (unsigned long long)RVH(o.i.sampler));
        }
        if (same) continue;
        unsigned cls = r->reuse[s] ? C9V_REUSE_STALE : kind == 1 ? C9V_ORACLE_U : C9V_ORACLE_S; a->c9[cls]++;
        rv_describe(have, sizeof have, &w[k]);
        size_t used = strlen(text); snprintf(text + used, sizeof text - used, " %s (%s)", have, rv_path_name[r->path[s]]);
        rv_mismatch(slot, j, i, cls == C9V_REUSE_STALE ? "c9 reuse-stale" : kind == 1 ? "c9 oracle uniform" : "c9 oracle sampler", text);
        vk_record_bind_latch("a worker bound another descriptor than the walker's own resolution ([rec-verify] bit 16)");
        break;   /* one report per set */
    }
}
static void rv_check_draw(unsigned slot, const rec_job *j, uint32_t i, rv_acc *a) {
    const vk_record_draw *d = &j->draw[i]; const rv_draw *r = &j->rv[i]; char text[512];
    a->c[RVC_DRAWS]++;
    for (unsigned s = 0; s < 2; s++) if (d->sets[s].count) {
        uint32_t n = d->sets[s].count; const vk_record_descriptor *input = j->info + d->sets[s].first;
        a->c[RVC_SETS]++; a->c[RVC_PATH + (r->path[s] <= RVP_PUSH_EQUAL ? r->path[s] : RVP_NONE)]++;
        if (n > a->cap) { a->cap = n + 16; a->scratch = VK_REALLOC(a->scratch, a->cap * sizeof *a->scratch); }
        uint64_t fresh[C9C_N]; memset(fresh, 0, sizeof fresh);
        rv_resolve(d, d->spans, input, n, a->scratch, (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, 256}, fresh);
        if (d->c9) c9_check_set(slot, j, i, s, input, n, fresh, a);   /* P6 C9: counts, and the walker's own resolution (bit 16) */
        uint64_t sig;
        if (!rv_template_get(d->sets[s].update, &sig)) a->c[RVC_TEMPLATE_UNKNOWN]++;
        else if (sig != rv_input_sig(input, n)) {
            a->c[RVC_TEMPLATE]++;
            snprintf(text, sizeof text, "set %u (%u descriptors, update %llx): its template was made of other bindings/types", s, n,
                     (unsigned long long)RVH(d->sets[s].update));
            rv_mismatch(slot, j, i, "template-sig", text);
        }
        uint64_t want = rv_set_digest(d->sets[s].layout, d->sets[s].update, a->scratch, n, VK_NULL_HANDLE);
        if (r->set[s] == want) continue;
        const rv_ent *w = j->rvinfo + r->at[s]; uint32_t bad = n, moved = 0; rv_ent e; memset(&e, 0, sizeof e);
        /* P6 C9: a raw value the fresh resolution turns into something else. A sampler whose registry moved since the recording
           is counted apart (moved-after-record, 5.3: the game re-registered it before this slot completed) and skipped alone;
           the set's other descriptors are still compared (review of C9: one moved sampler used to hide the whole set). */
        int epoch_moved = d->c9 && d->samp_epoch != (uint32_t)vk_record_sampler_revision();
        if (r->path[s] != RVP_NONE)
            for (uint32_t k = 0; k < n; k++) {
                e = rv_entry_of(&a->scratch[k], VK_NULL_HANDLE);
                if (rv_ent_equal(&e, &w[k])) continue;
                if (epoch_moved && c9_raw_kind(d, &input[k]) == 2) {
                    moved++; a->c9[C9V_MOVED]++;
                    RV_DETAIL("frame %llu slot %u job %llu draw %u set %u binding %u[%u]: sampler id %d resolves to another sampler than at the recording; the sampler registry moved since (moved-after-record, not counted as a mismatch)",
                              (unsigned long long)atomic_load(&rv_frame), slot, (unsigned long long)j->id, i, s, input[k].binding, input[k].element,
                              vk_c9_sampler_sid(input[k].raw.address));
                    continue;
                }
                bad = k; break;
            }
        if (bad == n && moved) continue;   /* every difference was a moved sampler */
        if (bad < n) e = rv_entry_of(&a->scratch[bad], VK_NULL_HANDLE);
        unsigned c9k = bad < n ? c9_raw_kind(d, &input[bad]) : 0, c9v = 0;
        if (c9k) { c9v = r->reuse[s] ? C9V_REUSE_STALE : c9k == 1 ? C9V_FRESH_U : C9V_FRESH_S; a->c9[c9v]++; }
        unsigned kind = !d->sets[s].layout ? RVC_PUSH : bad == n ? RVC_OTHER :
            a->scratch[bad].type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? RVC_STORAGE :
            a->scratch[bad].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && (e.v[0] == RV_ZERO || w[bad].v[0] == RV_ZERO) ? RVC_UNIFORM_ZERO : RVC_OTHER;
        a->c[kind]++;
        char worker[160] = "", recheck[160] = "";
        if (bad < n) { rv_describe(worker, sizeof worker, &w[bad]); rv_describe(recheck, sizeof recheck, &e); }
        snprintf(text, sizeof text, "set %u (%s, %u descriptors): bound %016llx, re-check %016llx%s%s%s%s", s, rv_path_name[r->path[s]], n,
                 (unsigned long long)r->set[s], (unsigned long long)want, bad < n ? "; worker " : "; every descriptor resolves the same, the bound set holds other",
                 worker, bad < n ? ", re-check " : "", recheck);
        rv_mismatch(slot, j, i, c9v == C9V_REUSE_STALE ? "set mismatch (c9 reuse-stale)" : c9v == C9V_FRESH_U ? "set mismatch (c9 uniform, fresh)" :
                    c9v == C9V_FRESH_S ? "set mismatch (c9 sampler, fresh)" :
                    kind == RVC_PUSH ? "set mismatch (push)" : kind == RVC_STORAGE ? "set mismatch (storage)" :
                    kind == RVC_UNIFORM_ZERO ? "set mismatch (uniform-zero)" : "set mismatch (other)", text);
        if (c9v) vk_record_bind_latch("a raw value a worker resolved re-resolves differently at assembly ([rec-verify] bit 1)");
    }
    VkBuffer vb[17]; VkDeviceSize vo[17], vs[17], vt[17];
    for (uint32_t v = 0; v < 17; v++) if (d->vertex_mask >> v & 1) {
        uint64_t available;
        vb[v] = d->vertex[v].buffer; vo[v] = d->vertex[v].offset; vs[v] = d->vertex[v].size; vt[v] = d->vertex[v].stride;
        if (vb[v]) continue;
        if (!d->vertex[v].address || !vk_record_resolve(d->spans, d->vertex[v].address, 1, &vb[v], &vo[v], &available, NULL)) {
            vb[v] = VK_NULL_HANDLE; vo[v] = 0; vs[v] = 64;
        } else if (vs[v] > available) vs[v] = available;
    }
    uint64_t want = rv_vertex_digest(d->vertex_mask, vb, vo, vs, vt, VK_NULL_HANDLE);
    if (want != r->vertex) {
        a->c[RVC_VERTEX]++;
        snprintf(text, sizeof text, "mask %x: bound %016llx, re-check %016llx", d->vertex_mask, (unsigned long long)r->vertex, (unsigned long long)want);
        rv_mismatch(slot, j, i, "vertex", text);
    }
    want = 0;
    if (!(d->mdi.records && !d->index && !d->index_address) && (d->index || d->index_address)) {
        VkBuffer buffer = d->index; uint64_t offset = d->index_offset;
        uint32_t stride = d->index_type == VK_INDEX_TYPE_UINT8_EXT ? 1 : d->index_type == VK_INDEX_TYPE_UINT16 ? 2 : 4;
        if (d->index_address && !vk_record_resolve(d->spans, d->index_address, (uint64_t)d->count * stride, &buffer, &offset, NULL, NULL)) buffer = VK_NULL_HANDLE;
        want = rv_index_digest(buffer, offset, d->index_type);
    }
    if (want != r->index) {
        a->c[RVC_INDEX]++;
        snprintf(text, sizeof text, "index type %d: bound %016llx, re-check %016llx", (int)d->index_type, (unsigned long long)r->index, (unsigned long long)want);
        rv_mismatch(slot, j, i, "index", text);
    }
}
static void rv_check_pass(unsigned slot, const rec_pass *p, rv_acc *a) {
    for (rec_job *j = p->jobs; j; j = j->pass_next) {
        if (!(j->count || j->nevent)) continue;
        for (unsigned k = 0; k < RVC_N; k++) a->c[k] += j->rv_local[k];
        if (j->generation != slots[slot].sealed_generation) {
            a->c[RVC_GENERATION]++;
            RV_DETAIL("frame %llu slot %u job %llu: generation %llu, the slot sealed %llu", (unsigned long long)atomic_load(&rv_frame), slot,
                      (unsigned long long)j->id, (unsigned long long)j->generation, (unsigned long long)slots[slot].sealed_generation);
            rv_fail("generation");
        }
        if ((rv_verify & RV_PACKET) && !j->rv_local[RVC_PACKET_AFTER]) {
            uint64_t now = rv_packet_digest(j);
            if (now != j->rv_packet) {
                a->c[RVC_PACKET_DURING]++;
                RV_DETAIL("frame %llu slot %u gen %llu job %llu worker %u: packet during-record: %u draws %u descriptors %u events, digest %016llx at dispatch, %016llx at assembly",
                          (unsigned long long)atomic_load(&rv_frame), slot, (unsigned long long)j->generation, (unsigned long long)j->id,
                          j->rv_worker, j->count, j->ninfo, j->nevent, (unsigned long long)j->rv_packet, (unsigned long long)now);
                rv_fail("packet during-record");
            }
        }
        if ((rv_verify & RV_RESOLVE) && j->rv_valid) for (uint32_t i = 0; i < j->count; i++) rv_check_draw(slot, j, i, a);
    }
}
static void rv_log(uint64_t frame) {
    if (rv_push_lock || rv_serial) {
        uint64_t pushes = atomic_exchange(&rv_push_n, 0), push_waits = atomic_exchange(&rv_push_waits, 0);
        uint64_t jobs = atomic_exchange(&rv_serial_n, 0), waits = atomic_exchange(&rv_serial_waits, 0), ns = atomic_exchange(&rv_serial_wait_ns, 0);
        LOGV("[rec-q1] frame %llu, per frame: push lock %s pushes %.1f waited %.2f; serial recording %s jobs %.1f waited %.2f for %.3f ms",
             (unsigned long long)frame, rv_push_lock ? "on" : "off", pushes / 300.0, push_waits / 300.0,
             rv_serial ? "on" : "off", jobs / 300.0, waits / 300.0, ns / 3e8);
    }
    if (!rv_verify) return;
    uint64_t c[RVC_N];
    for (unsigned k = 0; k < RVC_N; k++) c[k] = atomic_exchange(&rv_count[k], 0);
    LOGV("[rec-verify] frame %llu: draws %llu sets %llu; set mismatch %llu (storage %llu, uniform-zero %llu, push %llu, other %llu), vertex %llu, index %llu, "
         "template-sig %llu (sets of unregistered templates %llu), cache-stale %llu, push-skip-stale %llu, packet after-dispatch %llu / during-record %llu / "
         "written after dispatch %llu, generation %llu; dead -, live-uniform - (bits 4, 8: stage 2); re-checked sets written %llu, cache hits %llu, "
         "pushed %llu, pushes left out (same packet descriptors) %llu / (equal to the last push) %llu",
         (unsigned long long)frame, (unsigned long long)c[RVC_DRAWS], (unsigned long long)c[RVC_SETS],
         (unsigned long long)(c[RVC_STORAGE] + c[RVC_UNIFORM_ZERO] + c[RVC_PUSH] + c[RVC_OTHER]), (unsigned long long)c[RVC_STORAGE],
         (unsigned long long)c[RVC_UNIFORM_ZERO], (unsigned long long)c[RVC_PUSH], (unsigned long long)c[RVC_OTHER],
         (unsigned long long)c[RVC_VERTEX], (unsigned long long)c[RVC_INDEX], (unsigned long long)c[RVC_TEMPLATE],
         (unsigned long long)c[RVC_TEMPLATE_UNKNOWN], (unsigned long long)c[RVC_CACHE_STALE], (unsigned long long)c[RVC_PUSH_STALE],
         (unsigned long long)c[RVC_PACKET_AFTER], (unsigned long long)c[RVC_PACKET_DURING], (unsigned long long)c[RVC_WRITE_AFTER],
         (unsigned long long)c[RVC_GENERATION], (unsigned long long)c[RVC_PATH + RVP_WRITE], (unsigned long long)c[RVC_PATH + RVP_CACHE],
         (unsigned long long)c[RVC_PATH + RVP_PUSH], (unsigned long long)c[RVC_PATH + RVP_PUSH_SAME], (unsigned long long)c[RVC_PATH + RVP_PUSH_EQUAL]);
    if (c[RVC_PATH + RVP_NONE]) LOGV("【红】[rec-verify] %llu re-checked sets the recording thread never noted (a verify bookkeeping bug)",
                                     (unsigned long long)c[RVC_PATH + RVP_NONE]);
    if (!c9_kinds) return;
    uint64_t v[C9V_N];
    for (unsigned k = 0; k < C9V_N; k++) v[k] = atomic_exchange(&c9v_count[k], 0);
    LOGV("[rec-c9-verify] frame %llu: raw sets %llu, uniforms %llu (snapshot %llu, pool %llu, zero %llu), samplers %llu; "
         "mismatch: fresh uniform %llu, fresh sampler %llu, reuse-stale %llu; oracle uniform %llu, sampler %llu; moved-after-record %llu",
         (unsigned long long)frame, (unsigned long long)v[C9V_SETS],
         (unsigned long long)(v[C9V_U_SNAPSHOT] + v[C9V_U_POOL] + v[C9V_U_ZERO]), (unsigned long long)v[C9V_U_SNAPSHOT],
         (unsigned long long)v[C9V_U_POOL], (unsigned long long)v[C9V_U_ZERO], (unsigned long long)v[C9V_SAMPLERS],
         (unsigned long long)v[C9V_FRESH_U], (unsigned long long)v[C9V_FRESH_S], (unsigned long long)v[C9V_REUSE_STALE],
         (unsigned long long)v[C9V_ORACLE_U], (unsigned long long)v[C9V_ORACLE_S], (unsigned long long)v[C9V_MOVED]);
}
#endif
static VkDescriptorBufferInfo zero_buffer(rec_context *c) {
    if (!c->zero.buffer) {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 65536,
            .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
        VKCHECK(vkCreateBuffer(V.dev, &bi, NULL, &c->zero.buffer));
        VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, c->zero.buffer, &req);
        int type = vk_pick_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (type < 0) DIE("recorder zero buffer has no coherent host memory");
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = (uint32_t)type};
        VkDeviceMemory memory; VKCHECK(vk_memory_allocate(&ai, &memory, VK_MEMORY_ZERO));
        VKCHECK(vkBindBufferMemory(V.dev, c->zero.buffer, memory, 0));
        void *bytes; VKCHECK(vkMapMemory(V.dev, memory, 0, 65536, 0, &bytes)); memset(bytes, 0, 65536); vkUnmapMemory(V.dev, memory);
        c->zero.range = 256;
    }
    return c->zero;
}
/* Only retain resolved intervals during recording. Even a guard-only primary operation can be followed by
   a walking CPU write to the same dirty unit; no future ticket may be armed until the slot is ready to queue. */
static void collect_guard(rec_job *j, const vk_record_spans *spans, VkBuffer buffer,
                          uint64_t offset, uint64_t size, uint64_t ticket, uint32_t reason) {
    if (!ticket || !reason || !size) return;
    if (ticket != j->guard_ticket) { vk_record_lag_fail(ticket); return; }
    if (!j->guard_cache) {
        j->guard_cache = calloc(REC_GUARD_CACHE, sizeof *j->guard_cache);
        if (!j->guard_cache) { vk_record_lag_fail(ticket); return; }
    }
    unsigned h = (unsigned)(((uintptr_t)spans >> 4) ^ ((uintptr_t)buffer >> 4) ^
                            offset ^ (offset >> 32) ^ size ^ (size >> 32)) % REC_GUARD_CACHE;
    uint32_t at = j->guard_cache[h];
    if (at) {
        rec_guard *g = &j->guards[at - 1];
        if (g->spans == spans && g->buffer == buffer && g->offset == offset && g->size == size) {
            g->reason |= reason; return;
        }
    }
    if (j->nguards == j->capguards) {
        size_t cap = j->capguards ? (size_t)j->capguards * 2 : 32;
        rec_guard *p = cap <= UINT32_MAX && cap <= SIZE_MAX / sizeof *p ?
            realloc(j->guards, cap * sizeof *p) : NULL;
        if (!p) { vk_record_lag_fail(ticket); return; }
        j->guards = p; j->capguards = (uint32_t)cap;
    }
    j->guards[j->nguards++] = (rec_guard){spans, buffer, offset, size, reason};
    j->guard_cache[h] = j->nguards;
}
static void project_guards(rec_job *j) {
    if (!j->nguards) return;
    uint64_t start = host_now_ns();
    int native = vk_record_lag_native();
    for (uint32_t i = 0; i < j->nguards; i++) {
        const rec_guard *g = &j->guards[i];
        vk_record_lag_collect(g->spans, g->buffer, g->offset, g->size, j->guard_ticket, g->reason,
                              native ? &j->units : NULL, &j->projected, &j->nprojected, &j->capprojected,
                              &j->projected_ranges);
    }
    j->prep_ns += host_now_ns() - start;
    j->nguards = 0;
    memset(j->guard_cache, 0, REC_GUARD_CACHE * sizeof *j->guard_cache);
}
/* Shader layouts have immutable binding order and process lifetime. Only the walking owner touches this map. */
VkDescriptorUpdateTemplate vk_record_template(VkDescriptorSetLayout layout, const vk_record_descriptor *input, uint32_t count) {
    uint64_t start = __builtin_expect(vk_rec_timing_on, 0) ? host_now_ns() : 0; descriptor_templates++;
    static nvn_hmap templates = {.klen = sizeof layout};
    VkDescriptorUpdateTemplate *found = nvn_hm_get(&templates, &layout);
    if (found) { if (start) descriptor_template_ns += host_now_ns() - start; return *found; }
    static VkDescriptorUpdateTemplateEntry *entries; static uint32_t capacity;
    if (count > capacity) { capacity = count + 16; entries = VK_REALLOC(entries, capacity * sizeof *entries); }
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        const vk_record_descriptor *d = &input[i];
        if (n && entries[n - 1].dstBinding == d->binding && entries[n - 1].descriptorType == d->type &&
            entries[n - 1].dstArrayElement + entries[n - 1].descriptorCount == d->element) { entries[n - 1].descriptorCount++; continue; }
        size_t offset = d->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || d->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ?
            offsetof(vk_record_descriptor, b) : d->type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || d->type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER ?
            offsetof(vk_record_descriptor, t) : offsetof(vk_record_descriptor, i);
        entries[n++] = (VkDescriptorUpdateTemplateEntry){.dstBinding = d->binding, .dstArrayElement = d->element,
            .descriptorCount = 1, .descriptorType = d->type, .offset = i * sizeof *input + offset, .stride = sizeof *input};
    }
    VkDescriptorUpdateTemplateCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,
        .descriptorUpdateEntryCount = n, .pDescriptorUpdateEntries = entries,
        .templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET, .descriptorSetLayout = layout};
    found = VK_MALLOC(sizeof *found); VKCHECK(vkCreateDescriptorUpdateTemplate(V.dev, &ci, NULL, found));
#ifdef TOTK_GAME_MKW
    if (rv_verify & RV_RESOLVE) rv_template_put(*found, rv_entries_sig(entries, n));   /* P6 Q1 verify: template-sig */
#endif
    nvn_hm_put(&templates, &layout, found);
    if (start) descriptor_template_ns += host_now_ns() - start;
    return *found;
}
#ifdef TOTK_GAME_MKW
/* P6 C9-4 (4.4): a set whose raw input equals, byte for byte, the last one this context resolved at this set index, under the
   same layout, template, frozen spans, snapshot index and sampler registry, resolves to the same descriptors. */
static int c9_reuse_get(rec_context *c, unsigned s, const vk_record_draw *d, VkDescriptorSetLayout layout, VkDescriptorUpdateTemplate update,
                        const vk_record_descriptor *input, uint32_t count, vk_record_descriptor *info) {
    rec_c9_reuse *r = &c->c9r[s & 1]; c->c9n[C9C_REUSE_TRY]++;
    int snaps = r->snaps == d->snaps;
#ifdef TOTK_VK_TESTS
    if (rv_inject == RVI_C9REUSE && !snaps) snaps = 1;   /* host fault injection: every reuse ignores a changed snapshot index */
#endif
    if (!r->valid || r->count != count || r->layout != layout || r->update != update || r->spans != d->spans || !snaps ||
        r->epoch != d->samp_epoch || memcmp(r->raw, input, count * sizeof *input)) return 0;
    memcpy(info, r->res, count * sizeof *info); c->c9n[C9C_REUSE_HIT]++;
    return 1;
}
static void c9_reuse_put(rec_context *c, unsigned s, const vk_record_draw *d, VkDescriptorSetLayout layout, VkDescriptorUpdateTemplate update,
                         const vk_record_descriptor *input, const vk_record_descriptor *info, uint32_t count) {
    rec_c9_reuse *r = &c->c9r[s & 1];
    if (count > r->cap) { r->cap = count + 16; r->raw = VK_REALLOC(r->raw, r->cap * sizeof *r->raw); r->res = VK_REALLOC(r->res, r->cap * sizeof *r->res); }
    memcpy(r->raw, input, count * sizeof *input); memcpy(r->res, info, count * sizeof *info);
    r->count = count; r->layout = layout; r->update = update; r->spans = d->spans; r->snaps = d->snaps; r->epoch = d->samp_epoch; r->valid = 1;
}
/* descriptor_set's and push_set's resolution of the set at c->rv_s of the draw record_job binds (c->c9_draw) */
static void c9_resolve_set(rec_context *c, vk_record_descriptor *info, const vk_record_descriptor *input, uint32_t count,
                           VkDescriptorSetLayout layout, VkDescriptorUpdateTemplate update, unsigned how) {
    const vk_record_draw *d = c->c9_draw;
    int reuse = d && d->c9 && (c9_kinds & VK_C9_REUSE);
    if (reuse && c9_reuse_get(c, c->rv_s, d, layout, update, input, count, info)) { if (c->rv_cur) c->rv_cur->reuse[c->rv_s & 1] = 1; return; }
    uint64_t m1 = c->m1w_on && d && d->c9 ? host_now_ns() : 0;   /* P8 M1: a timed draw's C9 resolution (inside sets / push) */
    rec_resolve(c, d, c->spans, c->hints, info, count, (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, 256}, how, c->c9n);
    if (m1) (void)m1_lap(c, M1W_C9, m1, 8);
    if (reuse) c9_reuse_put(c, c->rv_s, d, layout, update, input, info, count);
}
#endif
static VkDescriptorSet descriptor_set(rec_context *c, rec_job *j, VkDescriptorSetLayout layout, VkDescriptorUpdateTemplate update, const vk_record_descriptor *input, uint32_t count, uint64_t ticket) {
    if (count > c->capinfo) { c->capinfo = count + 16; c->info = VK_REALLOC(c->info, c->capinfo * sizeof *c->info); }
    vk_record_descriptor *info = c->info; memcpy(info, input, count * sizeof *info);
#ifdef TOTK_GAME_MKW
    c9_resolve_set(c, info, input, count, layout, update, RR_INJECT);   /* P6 C9-1: rec_resolve, the one rule */
#else
    for (uint32_t i = 0; i < count; i++) {
        vk_record_descriptor *d = &info[i];
        if (d->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || d->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            if (!d->b.buffer) {
                VkBuffer buffer; uint64_t offset, available;
                if (d->raw.address && vk_record_resolve(c->spans, d->raw.address, 1, &buffer, &offset, &available, c->hints)) {
                    uint64_t limit = d->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? V.props.limits.maxStorageBufferRange : V.props.limits.maxUniformBufferRange;
                    uint64_t range = !d->raw.size || d->raw.size > limit ? limit : d->raw.size;
                    d->b = (VkDescriptorBufferInfo){buffer, offset, range < available ? range : available};
#if defined(TOTK_GAME_MKW) && defined(TOTK_VK_TESTS)
                    if (rv_inject == RVI_RESOLVE && rv_inject_now()) d->b.offset += 256;   /* host fault injection */
#endif
                } else d->b = zero_buffer(c);
            }
        } else if (d->i.imageView) d->i.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
#endif
#ifdef TOTK_GAME_MKW
    uint64_t rv_now = c->rv_cur ? rv_set_digest(layout, update, info, count, c->zero.buffer) : 0;   /* P6 Q1 verify */
#endif
    uint64_t h[2] = {0xcbf29ce484222325ull, 0x6a09e667f3bcc909ull};
    const uint8_t *bytes = (const uint8_t *)info; size_t n = count * sizeof *info, i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t word; memcpy(&word, bytes + i, 8);
        h[0] = (h[0] ^ word) * 0x9e3779b97f4a7c15ull; h[0] ^= h[0] >> 32;
        h[1] = (h[1] + word) * 0xc2b2ae3d27d4eb4full; h[1] = h[1] << 31 | h[1] >> 33;
    }
    for (; i < n; i++) {
        h[0] = (h[0] ^ bytes[i]) * 0x100000001b3ull;
        h[1] = (h[1] + bytes[i]) * 0xc2b2ae3d27d4eb4full; h[1] = h[1] << 31 | h[1] >> 33;
    }
    /* Four-way payload buckets retain guard collection identity per actual ticket and frozen span version. */
    unsigned at = (unsigned)(h[0] % (REC_DS_CACHE / 4)) * 4, replace = at;
    int cached = 0;
#ifdef TOTK_GAME_MKW
    for (unsigned k = at; k < at + 4; k++) {   /* P8 R1: an entry of an older stamp is empty (the reset bumped the stamp) */
        int live = c->cache[k].set && c->cache[k].stamp == c->cache_stamp;
        if (!ds_off && live && c->cache[k].hash[0] == h[0] && c->cache[k].hash[1] == h[1] &&
            c->cache[k].layout == layout && c->cache[k].count == count) { at = k; cached = 1; break; }
        if (!live) replace = k;
    }
    if (!cached) {
        if (c->cache[replace].set && c->cache[replace].stamp == c->cache_stamp) replace += (unsigned)(h[1] & 3);
        at = replace;
    }
#else
    for (unsigned k = at; k < at + 4; k++) {
        if (!ds_off && c->cache[k].set && c->cache[k].hash[0] == h[0] && c->cache[k].hash[1] == h[1] &&
            c->cache[k].layout == layout && c->cache[k].count == count) { at = k; cached = 1; break; }
        if (!c->cache[k].set) replace = k;
    }
    if (!cached) {
        if (c->cache[replace].set) replace += (unsigned)(h[1] & 3);
        at = replace;
    }
#endif
    if (ticket && (!cached || c->cache[at].guard_ticket != ticket || c->cache[at].guard_spans != c->spans)) {
        for (uint32_t k = 0; k < count; k++) if (info[k].lag_reason && info[k].lag_range.buffer)
            collect_guard(j, c->spans, info[k].lag_range.buffer, info[k].lag_range.offset,
                          info[k].lag_range.range, ticket, info[k].lag_reason);
    }
    if (cached) {
#ifdef TOTK_GAME_MKW
#ifdef TOTK_VK_TESTS
        if (rv_inject == RVI_CACHE) at = rv_inject_cache(c, at, layout, count);   /* host fault injection */
#endif
        if (c->rv_cur) {   /* P6 Q1 verify: the set holds what this draw resolves to */
            if (c->cache[at].rv_digest != rv_now) rv_stale(c, j, RVC_CACHE_STALE, RVP_CACHE, rv_now, c->cache[at].rv_digest);
            rv_note(c, j, info, count, c->cache[at].rv_digest, RVP_CACHE);
        }
#endif
        c->cache[at].guard_ticket = ticket; c->cache[at].guard_spans = c->spans; c->a121_n[3]++;
        return c->cache[at].set;
    }
    VkDescriptorSet set = alloc_set(c, layout);
    vkUpdateDescriptorSetWithTemplate(V.dev, set, update, info); c->a121_n[2]++;
    c->cache[at].hash[0] = h[0]; c->cache[at].hash[1] = h[1]; c->cache[at].layout = layout;
    c->cache[at].count = count; c->cache[at].set = set;
    c->cache[at].guard_ticket = ticket; c->cache[at].guard_spans = c->spans;
#ifdef TOTK_GAME_MKW
    c->cache[at].rv_digest = rv_now; c->cache[at].stamp = c->cache_stamp;
    if (c->rv_cur) rv_note(c, j, info, count, rv_now, RVP_WRITE);
#endif
    return set;
}
void vk_record_dynamic_emit(VkCommandBuffer cb, const vk_record_dynamic *state, vk_record_dynamic *previous, int all) {
#define D (*state)
#define CH(f) (all || memcmp(&D.f, &previous->f, sizeof D.f))
    if (CH(vp)) vkCmdSetViewport(cb, 0, 1, &D.vp);
    if (CH(sc)) vkCmdSetScissor(cb, 0, 1, &D.sc);
    if (all) vkCmdSetLineWidth(cb, 1.0f);
    if (CH(bias_en)) vkCmdSetDepthBiasEnable(cb, D.bias_en);
    if (CH(bias)) vkCmdSetDepthBias(cb, D.bias[0], D.bias[1], D.bias[2]);
    if (CH(blend)) vkCmdSetBlendConstants(cb, D.blend);
    if (CH(cmask)) { vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_BIT, D.cmask[0]); vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_BACK_BIT, D.cmask[1]); }
    if (CH(wmask)) { vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_BIT, D.wmask[0]); vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_BACK_BIT, D.wmask[1]); }
    if (CH(ref)) { vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_BIT, D.ref[0]); vkCmdSetStencilReference(cb, VK_STENCIL_FACE_BACK_BIT, D.ref[1]); }
    if (CH(cull)) vkCmdSetCullMode(cb, D.cull);
    if (CH(front)) vkCmdSetFrontFace(cb, (VkFrontFace)D.front);
    if (CH(topo)) vkCmdSetPrimitiveTopology(cb, (VkPrimitiveTopology)D.topo);
    if (CH(dt)) vkCmdSetDepthTestEnable(cb, D.dt);
    if (CH(dw)) vkCmdSetDepthWriteEnable(cb, D.dw);
    if (CH(dc)) vkCmdSetDepthCompareOp(cb, (VkCompareOp)D.dc);
    if (CH(st)) vkCmdSetStencilTestEnable(cb, D.st);
    if (CH(sop)) {
        vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_BIT, D.sop[0][0], D.sop[0][1], D.sop[0][2], D.sop[0][3]);
        vkCmdSetStencilOp(cb, VK_STENCIL_FACE_BACK_BIT, D.sop[1][0], D.sop[1][1], D.sop[1][2], D.sop[1][3]);
    }
    if (CH(restart)) vkCmdSetPrimitiveRestartEnable(cb, D.restart);
#undef CH
    *previous = D;
}
#undef D
/* oot-a121 TOTK_OHOS_PUSHDESC (vk_int.h): a stage set the walker marked for pushing (vk_draw.c record_stage_impl: set
   layout VK_NULL_HANDLE, update a push template of the draw's pipeline layout and set). Its descriptors are resolved as
   descriptor_set resolves a set's and pushed into this secondary; no set is allocated, written or bound. A draw whose
   resolved descriptors equal what was pushed last at this index under the same layout in this command buffer pushes
   nothing (the memo is cleared where record_job forgets its bound sets). Lag guards as descriptor_set collects them. */
#ifdef TOTK_GAME_MKW
typedef struct { const vk_record_descriptor *input; VkDescriptorUpdateTemplate update; const vk_record_spans *spans; uint64_t ticket; uint32_t count, valid;
                 const vk_record_snaps *snaps; /* P6 C9: the raw values' snapshot index */ } rec_push_memo;
#else
typedef struct { const vk_record_descriptor *input; VkDescriptorUpdateTemplate update; const vk_record_spans *spans; uint64_t ticket; uint32_t count, valid; } rec_push_memo;
#endif
static _Atomic uint64_t a121_totals[4];
void vk_record_push_counts(uint64_t out[4]) {
    for (unsigned k = 0; k < 4; k++) out[k] = atomic_load_explicit(&a121_totals[k], memory_order_relaxed);
}
static void push_guards(rec_context *c, rec_job *j, const vk_record_descriptor *info, uint32_t count, uint64_t ticket) {
    for (uint32_t k = 0; k < count; k++) if (info[k].lag_reason && info[k].lag_range.buffer)
        collect_guard(j, c->spans, info[k].lag_range.buffer, info[k].lag_range.offset, info[k].lag_range.range, ticket, info[k].lag_reason);
}
static void push_set(rec_context *c, rec_job *j, const vk_record_draw *d, uint32_t s, rec_push_memo *m) {
    const vk_record_descriptor *input = j->info + d->sets[s].first; uint32_t count = d->sets[s].count;
    VkDescriptorUpdateTemplate update = d->sets[s].update; uint64_t ticket = d->lag_ticket;
#ifdef TOTK_GAME_MKW
    int same = !ds_off && m->valid && m->update == update && m->count == count && m->spans == c->spans && m->snaps == d->snaps;
#else
    int same = !ds_off && m->valid && m->update == update && m->count == count && m->spans == c->spans;
#endif
    if (same && m->input == input) {   /* the walker's freeze memo handed over the very same descriptors */
#ifdef TOTK_GAME_MKW
        if (c->rv_cur) rv_push_same(c, j, s, input, count, update);   /* P6 Q1 verify: push-skip-stale */
#endif
        if (ticket && ticket != m->ticket) { push_guards(c, j, c->pushed[s], count, ticket); m->ticket = ticket; }
        c->a121_n[1]++; return;
    }
    if (count > c->capinfo) { c->capinfo = count + 16; c->info = VK_REALLOC(c->info, c->capinfo * sizeof *c->info); }
    if (count > c->cappushed[s]) { c->cappushed[s] = count + 16; c->pushed[s] = VK_REALLOC(c->pushed[s], c->cappushed[s] * sizeof *c->pushed[s]); }
    vk_record_descriptor *info = c->info; memcpy(info, input, count * sizeof *info);
#ifdef TOTK_GAME_MKW
    c9_resolve_set(c, info, input, count, VK_NULL_HANDLE, update, 0);   /* as descriptor_set (P6 C9-1) */
#else
    for (uint32_t i = 0; i < count; i++) {   /* as descriptor_set */
        vk_record_descriptor *x = &info[i];
        if (x->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || x->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            if (!x->b.buffer) {
                VkBuffer buffer; uint64_t offset, available;
                if (x->raw.address && vk_record_resolve(c->spans, x->raw.address, 1, &buffer, &offset, &available, c->hints)) {
                    uint64_t limit = x->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? V.props.limits.maxStorageBufferRange : V.props.limits.maxUniformBufferRange;
                    uint64_t range = !x->raw.size || x->raw.size > limit ? limit : x->raw.size;
                    x->b = (VkDescriptorBufferInfo){buffer, offset, range < available ? range : available};
                } else x->b = zero_buffer(c);
            }
        } else if (x->i.imageView) x->i.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
#endif
    if (same && !memcmp(info, c->pushed[s], count * sizeof *info)) {
#ifdef TOTK_GAME_MKW
        if (c->rv_cur) rv_note(c, j, info, count, rv_set_digest(VK_NULL_HANDLE, update, c->pushed[s], count, c->zero.buffer), RVP_PUSH_EQUAL);
#endif
        if (ticket && ticket != m->ticket) { push_guards(c, j, info, count, ticket); m->ticket = ticket; }
        m->input = input; c->a121_n[1]++; return;
    }
#ifdef TOTK_GAME_MKW
    if (rv_push_lock) {   /* P6 Q1 TOTK_VK_REC_PUSH_LOCK */
        uint64_t m1 = c->m1w_on ? host_now_ns() : 0;   /* P8 M1: a timed draw's wait for the lock (inside push) */
        rv_push_enter();
        if (m1) (void)m1_lap(c, M1W_PUSHLOCK, m1, 8);
    }
#endif
    vk_cmd_push_template(j->cb, update, d->layout, s, info);
#ifdef TOTK_GAME_MKW
    if (rv_push_lock) pthread_mutex_unlock(&rv_push_mu);
    if (c->rv_cur) rv_note(c, j, info, count, rv_set_digest(VK_NULL_HANDLE, update, info, count, c->zero.buffer), RVP_PUSH);
#endif
    memcpy(c->pushed[s], info, count * sizeof *info);
    *m = (rec_push_memo){input, update, c->spans, ticket, count, 1};
#ifdef TOTK_GAME_MKW
    m->snaps = d->snaps;
#endif
    if (ticket) push_guards(c, j, info, count, ticket);
    c->a121_n[0]++;
}
#ifdef TOTK_GAME_MKW
/* P8 R1: a context's generation reset, record_job's handoff and the pre-reset at a park alike. The caller knows the slot
   retired: every secondary lease of the context came back (c->ncb 0 after commands_recycle), as vk_record_slot_reset's
   handoff guarantees for record_job and p8_prereset checks for itself. */
static void p8_context_reset(rec_context *c, unsigned worker, unsigned slot) {
    (void)commands_recycle(worker);
    if (c->ncb) DIE("recorder slot reused before its secondary leases retired");
#ifdef TOTK_VK_TESTS
    vk_test_descriptor_pools_check(slot);
#endif
    descriptors_recycle(c);
    if (p8_preset & P8_STAMP) {   /* every entry of an older stamp is dead (descriptor_set); a wrapped stamp clears for real */
        if (!++c->cache_stamp) memset(c->cache, 0, sizeof c->cache);
    } else memset(c->cache, 0, sizeof c->cache);
    c->spans = NULL;
    c->c9r[0].valid = c->c9r[1].valid = 0;   /* P6 C9-4: the raw values' spans and snapshot indexes went with the slot */
#ifdef TOTK_VK_TESTS
    atomic_fetch_add(&test_resets, 1);
#else
    (void)slot;
#endif
}
/* P8 R1 (TOTK_VK_REC_PRERESET bit 1): a worker about to park resets each of its contexts whose slot retired, in ring order
   from the slot the walker reuses next. Stops as soon as the walker queues more work (rec_queue_seq), so a park never holds
   a chunk back for long; limited (bit 4): one context at most, none while the walker is in a submission's last stretch. */
static void p8_prereset(unsigned worker) {
    if ((p8_preset & P8_LIMITED) && atomic_load_explicit(&p8_walker_tail, memory_order_relaxed)) {
        atomic_fetch_add_explicit(&p8_skipped_tail, 1, memory_order_relaxed); return;
    }
    uint32_t seq = atomic_load_explicit(&rec_queue_seq, memory_order_relaxed);
    rv_serial_enter();   /* P6 Q1 TOTK_VK_REC_SERIAL: the pool and command-buffer calls below are recording too */
    (void)commands_recycle(worker);   /* the leases of every slot that retired since come back: those contexts show ncb 0 */
    unsigned first = atomic_load_explicit(&p8_next_slot, memory_order_relaxed);
    for (unsigned k = 0; k < REC_RING; k++) {
        unsigned slot = (first + k) % REC_RING;
        rec_context *c = contexts[worker][slot];
        if (!c || c->prepared) continue;
        int in_flight = c->ncb != 0;   /* its slot is in flight (or not yet retired): its sets may still be read */
#ifdef TOTK_VK_TESTS
        if (in_flight && rv_inject == RVI_PRERESET && atomic_fetch_add_explicit(&rv_inject_seen, 1, memory_order_relaxed) + 1 >= rv_inject_at) {
            /* host fault injection: from the K-th such context on, reset it all the same (the GPU must see sets reset under it) */
            descriptors_recycle(c); c->cache_stamp++; memset(c->cache, 0, sizeof c->cache);
        }
        if (in_flight && rv_inject == RVI_PREGUARD && atomic_fetch_add_explicit(&rv_inject_seen, 1, memory_order_relaxed) + 1 >= rv_inject_at)
            in_flight = 0;   /* as if its leases had come back */
#endif
        if (in_flight) continue;
        if (c->retired_gen != c->generation) {   /* leases back, yet its generation never retired: leave it (the second check) */
            atomic_fetch_add_explicit(&p8_refused, 1, memory_order_relaxed);
            RV_DETAIL("pre-reset refused: worker %u slot %u, the context's generation %llu, its last retired %llu, %u leases out", worker, slot,
                      (unsigned long long)c->generation, (unsigned long long)c->retired_gen, c->ncb);
            rv_fail("pre-reset retirement check");
            continue;
        }
        uint64_t t0 = host_now_ns();
        p8_context_reset(c, worker, slot);
        c->prepared = 1;
        atomic_fetch_add_explicit(&p8_prereset_ctx, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&p8_prereset_ns, host_now_ns() - t0, memory_order_relaxed);
        if ((p8_preset & P8_LIMITED) || atomic_load_explicit(&rec_queue_seq, memory_order_relaxed) != seq) break;   /* work arrived: take it first */
        if (atomic_load_explicit(&p8s.open_now, memory_order_relaxed)) break;   /* P8 R6: side work (opened before this pre-reset read seq too) */
    }
    rv_serial_leave();
}
#endif
static void record_job(rec_job *j, unsigned worker) {
    if (j->registering) {
        j->reset_time = 0;
        vk_record_lag_batch_register(j->registration, j->guard_ticket, j->shard, j->nshards);
        return;
    }
#ifdef TOTK_GAME_MKW
    rv_serial_enter();   /* P6 Q1 TOTK_VK_REC_SERIAL: worker and walker-inline chunks alike */
#endif
    rec_context *c = contexts[worker][j->slot];
    if (!c) { c = VK_CALLOC(1, sizeof *c); c->stock_on = vk_desc_stock_want(); contexts[worker][j->slot] = c; }
    j->reset_time = 0;
#ifdef TOTK_GAME_MKW
    if (c->generation != j->generation) {   /* the slot's new generation: its context is reset, at a park already (P8 R1) or here */
        uint64_t t0 = host_now_ns();
        if (c->prepared) {
            (void)commands_recycle(worker);
            if (c->ncb) DIE("recorder slot reused before its secondary leases retired");
            atomic_fetch_add_explicit(&p8_prepared_jobs, 1, memory_order_relaxed);
        } else {
            p8_context_reset(c, worker, j->slot);
            atomic_fetch_add_explicit(&p8_job_resets, 1, memory_order_relaxed);
        }
        c->generation = j->generation;
        j->reset_time = host_now_ns() - t0;
    }
    c->prepared = 0;
    uint64_t m1t = __builtin_expect(vk_rec_profile_on, 0) && worker ? host_now_ns() : 0;   /* P8 M1: the workers' segments */
#else
    if (c->generation != j->generation) {
        uint64_t t0 = host_now_ns();
        (void)commands_recycle(worker);
        if (c->ncb) DIE("recorder slot reused before its secondary leases retired");
#ifdef TOTK_VK_TESTS
        vk_test_descriptor_pools_check(j->slot);
#endif
        descriptors_recycle(c);
        memset(c->cache, 0, sizeof c->cache); c->generation = j->generation; c->spans = NULL;
        #ifdef TOTK_VK_TESTS
        atomic_fetch_add(&test_resets, 1);
        #endif
        j->reset_time = host_now_ns() - t0;
    }
#endif
    j->cb = commands_acquire(worker, c);
    VkCommandBufferInheritanceRenderingInfo ri = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
        .colorAttachmentCount = j->ncolor, .pColorAttachmentFormats = j->color, .depthAttachmentFormat = j->depth,
        .stencilAttachmentFormat = j->stencil, .rasterizationSamples = j->samples};
    VkCommandBufferInheritanceInfo ii = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &ri};
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT, .pInheritanceInfo = &ii};
    VKCHECK(vkBeginCommandBuffer(j->cb, &bi));
    if (__builtin_expect(vk_gpuprof_on, 0)) {
        const rec_profile_job *profile = (const rec_profile_job *)j;
        if (profile->pool) vkCmdBeginQuery(j->cb, profile->pool, profile->query, 0);
    }
#ifdef TOTK_GAME_MKW
    if (m1t) m1t = m1_lap(c, M1W_BEGIN, m1t, 1);   /* P8 M1: lease, vkBeginCommandBuffer (the reset is reset_time's) */
#endif
    VkPipeline pipeline = VK_NULL_HANDLE; vk_record_dynamic dynamic = {0};
    VkPipelineLayout bound_layout = VK_NULL_HANDLE; VkDescriptorSet bound_set[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE}, bound_bindless = VK_NULL_HANDLE;
    rec_push_memo push_memo[2]; memset(push_memo, 0, sizeof push_memo);   /* oot-a121 TOTK_OHOS_PUSHDESC */
    VkBuffer vertices[17], index_buffer = VK_NULL_HANDLE;
    VkDeviceSize offsets[17], sizes[17], strides[17], index_offset = 0;
    uint64_t addresses[17], raw_sizes[17]; const vk_record_spans *vertex_spans[17];
    uint32_t vertex_valid = 0, raw_valid = 0; VkIndexType index_type = VK_INDEX_TYPE_UINT32;
    uint32_t event = 0; uint64_t draws = 0;
#ifdef TOTK_GAME_MKW
    rv_draw *rv_all = rv_begin(c, j, worker);   /* P6 Q1 TOTK_VK_REC_VERIFY: NULL unless re-checking */
#endif
    for (uint32_t i = 0; i <= j->count; i++) {
        while (event < j->nevent && j->event[event].before == i) {
            const rec_event *e = &j->event[event++];
            if (e->kind == REC_CLEAR) vkCmdClearAttachments(j->cb, 1, &e->clear.attachment, 1, &e->clear.rect);
            else vkCmdWriteTimestamp2(j->cb, e->timestamp.stage, e->timestamp.pool, e->timestamp.query);
        }
        if (i == j->count) break;
        const vk_record_draw *d = &j->draw[i];
#ifdef TOTK_GAME_MKW
        if (__builtin_expect(rv_all != NULL, 0)) { c->rv_cur = &rv_all[i]; c->rv_i = i; memset(c->rv_cur, 0, sizeof *c->rv_cur); }
        c->c9_draw = d;   /* P6 C9: rec_resolve's frozen inputs */
        uint64_t m1d = 0;   /* P8 M1: this draw is timed (1 in 8) */
        c->m1w_on = m1t && !(c->m1w_seq++ & 7);
        if (c->m1w_on) m1d = host_now_ns();
#endif
        if (c->spans != d->spans) { c->spans = d->spans; memset(c->hints, 0, sizeof c->hints); }
        if (bound_layout != d->layout) { bound_layout = d->layout; bound_set[0] = bound_set[1] = bound_bindless = VK_NULL_HANDLE; memset(push_memo, 0, sizeof push_memo); }
        if (pipeline != d->pipeline) { vkCmdBindPipeline(j->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d->pipeline); pipeline = d->pipeline; }
        vk_record_dynamic_emit(j->cb, &d->dynamic, &dynamic, i == 0 || dyn_off);
#ifdef TOTK_GAME_MKW
        if (m1d) m1d = m1_lap(c, M1W_PIPE, m1d, 8);
#endif
        /* Chunk-local binding memos are valid only while the exact pipeline layout stays unchanged. */
        for (uint32_t s = 0; s < 2; s++) if (d->sets[s].count) {
#ifdef TOTK_GAME_MKW
            c->rv_s = s;
            if (!d->sets[s].layout) { push_set(c, j, d, s, &push_memo[s]); if (m1d) m1d = m1_lap(c, M1W_PUSH, m1d, 8); continue; }   /* oot-a121 TOTK_OHOS_PUSHDESC */
#else
            if (!d->sets[s].layout) { push_set(c, j, d, s, &push_memo[s]); continue; }   /* oot-a121 TOTK_OHOS_PUSHDESC */
#endif
            VkDescriptorSet set = descriptor_set(c, j, d->sets[s].layout, d->sets[s].update, j->info + d->sets[s].first, d->sets[s].count, d->lag_ticket);
            if (ds_off || bound_set[s] != set) {
                vkCmdBindDescriptorSets(j->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, s, 1, &set, 0, NULL); bound_set[s] = set;
            }
#ifdef TOTK_GAME_MKW
            if (m1d) m1d = m1_lap(c, M1W_SETS, m1d, 8);
#endif
        }
        if (d->bindless && (ds_off || bound_bindless != d->bindless)) {
            vkCmdBindDescriptorSets(j->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, VK_BINDLESS_SET, 1, &d->bindless, 0, NULL); bound_bindless = d->bindless;
        }
        uint32_t changed = 0;
        for (uint32_t v = 0; v < 17; v++) if (d->vertex_mask >> v & 1) {
            uint32_t bit = 1u << v; VkBuffer buffer = d->vertex[v].buffer;
            uint64_t offset = d->vertex[v].offset, available; VkDeviceSize size = d->vertex[v].size;
            if (buffer) raw_valid &= ~bit; /* selected handles, especially private overrides, are not cached raw resolutions */
            else if ((raw_valid & bit) && addresses[v] == d->vertex[v].address &&
                     raw_sizes[v] == d->vertex[v].size && vertex_spans[v] == d->spans) {
                buffer = vertices[v]; offset = offsets[v]; size = sizes[v];
            } else {
                if (!d->vertex[v].address || !vk_record_resolve(d->spans, d->vertex[v].address, 1, &buffer, &offset, &available, c->hints)) {
                    VkDescriptorBufferInfo zero = zero_buffer(c); buffer = zero.buffer; offset = zero.offset; size = 64;
                } else if (size > available) size = available;
                addresses[v] = d->vertex[v].address; raw_sizes[v] = d->vertex[v].size; vertex_spans[v] = d->spans;
                raw_valid |= bit;
            }
            if (d->lag_ticket && d->vertex[v].lag_reason)
                collect_guard(j, d->spans, buffer, offset, size, d->lag_ticket, d->vertex[v].lag_reason);
#ifdef TOTK_VK_TESTS
            if (d->test_vertex.address && d->vertex[v].address == d->test_vertex.address) {
                atomic_fetch_add(&test_checks, 1);
                if (buffer != d->test_vertex.buffer || offset != d->test_vertex.offset) atomic_fetch_add(&test_failures, 1);
            }
#endif
            if (!(vertex_valid & bit) || vertices[v] != buffer || offsets[v] != offset || sizes[v] != size || strides[v] != d->vertex[v].stride) changed |= bit;
            vertex_valid |= bit; vertices[v] = buffer; offsets[v] = offset; sizes[v] = size; strides[v] = d->vertex[v].stride;
        }
        while (changed) {
            uint32_t first = (uint32_t)__builtin_ctz(changed), end = first + 1;
            while (end < 17 && (changed >> end & 1)) end++;
            vkCmdBindVertexBuffers2(j->cb, first, end - first, vertices + first, offsets + first, sizes + first, strides + first);
            changed &= ~(((1u << (end - first)) - 1) << first);
        }
#ifdef TOTK_GAME_MKW
        if (c->rv_cur) c->rv_cur->vertex = rv_vertex_digest(d->vertex_mask, vertices, offsets, sizes, strides, c->zero.buffer);
        if (m1d) m1d = m1_lap(c, M1W_VERTEX, m1d, 8);
#endif
#ifdef TOTK_GAME_MKW
        if (d->mdi.records && !d->index && !d->index_address) {   /* DrawArraysIndirect / MultiDrawArraysIndirectCount (vk_mdi.h) */
            vk_mdi_emit(j->cb, &d->mdi); draws++;
            if (m1d) { (void)m1_lap(c, M1W_DRAW, m1d, 8); c->m1w_timed++; }   /* P8 M1: its draw call too */
            continue;
        }
#endif
        if (d->index || d->index_address) {
            VkBuffer buffer = d->index; uint64_t offset = d->index_offset;
            if (d->index_address) {
                uint32_t stride = d->index_type == VK_INDEX_TYPE_UINT8_EXT ? 1 : d->index_type == VK_INDEX_TYPE_UINT16 ? 2 : 4;
                if (!vk_record_resolve(d->spans, d->index_address, (uint64_t)d->count * stride, &buffer, &offset, NULL, c->hints)) DIE("validated recorder index range disappeared from immutable spans");
            }
#ifdef TOTK_GAME_MKW
            if (c->rv_cur) c->rv_cur->index = rv_index_digest(buffer, offset, d->index_type);
#endif
            if (d->lag_ticket && d->index_lag_reason)
                collect_guard(j, d->spans, buffer, offset, d->index_bytes, d->lag_ticket, d->index_lag_reason);
            if (index_buffer != buffer || index_offset != offset || index_type != d->index_type) {
                vkCmdBindIndexBuffer(j->cb, buffer, offset, d->index_type); index_buffer = buffer; index_offset = offset; index_type = d->index_type;
            }
#ifdef TOTK_GAME_MKW
            if (d->mdi.records) vk_mdi_emit(j->cb, &d->mdi);   /* a counted multi-draw (vk_mdi.h) */
            else
#endif
            if (d->indirect) vkCmdDrawIndexedIndirect(j->cb, d->indirect, d->indirect_offset, 1, 20);
            else vkCmdDrawIndexed(j->cb, d->count, d->instances, d->first, d->vertex_offset, d->base_instance);
            draws++;
        } else if (d->count) { vkCmdDraw(j->cb, d->count, d->instances, d->first, d->base_instance); draws++; }
#ifdef TOTK_GAME_MKW
        if (m1d) { (void)m1_lap(c, M1W_DRAW, m1d, 8); c->m1w_timed++; }   /* index binding and the draw call */
#endif
    }
#ifdef TOTK_GAME_MKW
    if (m1t) m1t = host_now_ns();   /* P8 M1: the job's end (vkEndCommandBuffer, guards, publication) */
#endif
    if (__builtin_expect(vk_gpuprof_on, 0)) {
        const rec_profile_job *profile = (const rec_profile_job *)j;
        if (profile->pool) vkCmdEndQuery(j->cb, profile->pool, profile->query);
    }
    VKCHECK(vkEndCommandBuffer(j->cb));
    project_guards(j);   /* freeze every owner/view/alias VA while this recording job still owns its inputs */
    /* Publish once per completed chunk, never a ring lock for each draw or descriptor update. */
    uint64_t desc_creates = c->descriptor_sets; /* this job's driver allocations: published and cleared below */
    if (j->frame) {
        if (j->frame == totk_ft_work_frame()) {
            totk_ft_count(FT_COUNT_DRAWS, draws);
            totk_ft_count(FT_COUNT_DESC_CREATES, desc_creates);
        } else {
            if (draws) totk_ft_count_frame(j->frame, FT_COUNT_DRAWS, draws);
            if (desc_creates) totk_ft_count_frame(j->frame, FT_COUNT_DESC_CREATES, desc_creates);
        }
    }
    if (!worker) commands_publish(0);
    atomic_fetch_add_explicit(&descriptor_stats[worker].sets, c->descriptor_sets, memory_order_relaxed);
    atomic_fetch_add_explicit(&descriptor_stats[worker].calls, c->descriptor_calls, memory_order_relaxed);
    atomic_fetch_add_explicit(&descriptor_stats[worker].resets, c->descriptor_resets, memory_order_relaxed);
    c->descriptor_sets = c->descriptor_calls = c->descriptor_resets = 0;
    for (unsigned k = 0; k < 4; k++) if (c->a121_n[k]) {   /* oot-a121 TOTK_OHOS_PUSHDESC counts */
        atomic_fetch_add_explicit(&a121_totals[k], c->a121_n[k], memory_order_relaxed); c->a121_n[k] = 0;
    }
    for (unsigned k = 0; k <= VK_DESC_STOCK_REASONS; k++) if (c->stock_events[k]) {
        atomic_fetch_add_explicit(&descriptor_stats[worker].stock[k], c->stock_events[k], memory_order_relaxed);
        c->stock_events[k] = 0;
    }
#ifdef TOTK_GAME_MKW
    for (unsigned k = 0; k < C9C_N; k++) if (c->c9n[k]) {   /* P6 C9 counts (worker 0: an inline chunk, on the walker itself) */
        atomic_fetch_add_explicit(&c9_totals[k], c->c9n[k], memory_order_relaxed);
        if (!worker) atomic_fetch_add_explicit(&c9_totals_inline[k], c->c9n[k], memory_order_relaxed);
        c->c9n[k] = 0;
    }
    (void)rv_all; c->rv_cur = NULL; c->c9_draw = NULL;
    if (m1t) {   /* P8 M1 */
        (void)m1_lap(c, M1W_END, m1t, 1);
        for (unsigned k = 0; k < M1W_N; k++) if (c->m1w[k]) { atomic_fetch_add_explicit(&m1w_totals[k], c->m1w[k], memory_order_relaxed); c->m1w[k] = 0; }
        if (c->m1w_timed) { atomic_fetch_add_explicit(&m1w_draws, c->m1w_timed, memory_order_relaxed); c->m1w_timed = 0; }
    }
    c->m1w_on = 0;
    rv_serial_leave();
#endif
}
static inline void rec_relax(void) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}
/* TOTK_VK_REC_WAKE_BATCH >= 2: an idle worker watches the queue for up to `us` µs before it parks (rec_mu held on entry
   and on return; released while polling). The walker sees it in rec_spinning and does not signal. */
static void rec_poll_queue(unsigned us) {
    uint32_t seen = atomic_load_explicit(&rec_queue_seq, memory_order_relaxed);
    rec_spinning++;
    pthread_mutex_unlock(&rec_mu);
    uint64_t until = host_now_ns() + (uint64_t)us * 1000;
    int published = 0;
    for (;;) {
        for (int i = 0; i < 32 && !published; i++) {
            rec_relax(); published = atomic_load_explicit(&rec_queue_seq, memory_order_relaxed) != seen;
        }
        if (published || host_now_ns() >= until) break;
    }
    pthread_mutex_lock(&rec_mu);
    rec_spinning--;
    if (published && queue_head) rec_spin_hits++;
}
#ifdef TOTK_GAME_MKW
/* ---------- P8 R6 (docs/design/p8-third/R6.md 3.3): the walker's side work for idle workers ----------
   vk_record_side_begin (walker, rec_mu): refused with TOTK_VK_REC_SERIAL=1, a fork open, or chunks queued or taken by a
   worker (the workers are not idle: with TOTK_VK_REC_JOIN=handoff the last submission may still be recording); otherwise a
   new epoch opens, rec_queue_seq moves (a polling worker and a pre-reset stop) and every parked worker is woken.
   vk_record_side_run (walker): stores fn and arg, the epoch's finished count, then the claim word (seq_cst: a release, and
   ordered before its read of pub_waiters); wakes the workers asleep on p8_side_pub; runs its own work (run_with's own,
   nvn_vk.c: the copies with overlays) while the workers take parts, then takes parts itself; waits (50 us spinning, then on
   p8_side_done) until the finished word is the epoch's with every part; closes (and wakes any worker still asleep).
   A worker (record_worker's loop top, chunks first): once per epoch it spins up to 200 us for the epoch's claim word
   (acquire: fn and arg are the epoch's), then sleeps on p8_side_pub until the word is the epoch's or the epoch closed (the
   final review: it no longer gives up while the walker is still allocating); it claims parts while the word is the
   epoch's, and the one finishing the last part wakes a waiting walker under rec_mu. Correctness never depends on a worker
   coming: the walker alone runs any part. No chunk can be queued while a fork is open (only the walker queues them, and it
   is inside the fork), so a sleeping worker keeps no chunk waiting. */
static int p8_side_busy(void) {   /* rec_mu held */
    if (queue_head) return 1;
    for (int w = 1; w <= REC_WORKERS; w++) if (p8_taken[w]) return 1;
    return 0;
}
static int p8_side_wanted(unsigned worker) { return p8s.open && p8s.served[worker] != p8s.epoch; }   /* rec_mu held */
unsigned vk_record_side_begin(void) {
    if (threads <= 0) return 0;
    pthread_mutex_lock(&rec_mu);
    int busy = p8_side_busy(), refuse_busy = busy;
#ifdef TOTK_VK_TESTS
    if (rv_inject == RVI_SIDEBUSY) refuse_busy = 0;   /* the fault: a fork while the workers record */
#endif
    int why = rv_serial ? VK_SIDE_NO_SERIAL : p8s.open ? VK_SIDE_NO_OPEN : refuse_busy ? VK_SIDE_NO_BUSY : -1;
    if (why < 0) {
        if (busy) atomic_fetch_add_explicit(&p8s.n[VK_SIDE_BUSY_OPEN], 1, memory_order_relaxed);
        p8s.epoch++; p8s.open = 1; atomic_store_explicit(&p8s.open_now, 1, memory_order_relaxed);
        atomic_store_explicit(&rec_queue_seq, atomic_load_explicit(&rec_queue_seq, memory_order_relaxed) + 1, memory_order_relaxed);
        if (rec_work_waiters) { rec_wake_pending = rec_work_waiters; pthread_cond_broadcast(&rec_work); }   /* each takes one off as it wakes */
    }
    pthread_mutex_unlock(&rec_mu);
    if (why >= 0) { atomic_fetch_add_explicit(&p8s.n[why], 1, memory_order_relaxed); return 0; }
    return (unsigned)threads;
}
static void p8_side_notify(void) {   /* the last part's finisher, a worker: the walker may be waiting */
    pthread_mutex_lock(&rec_mu);
    if (p8s.walker_waiting) pthread_cond_broadcast(&p8_side_done);
    pthread_mutex_unlock(&rec_mu);
}
static void p8_side_finish(uint32_t e, unsigned parts, unsigned who) {
#ifdef TOTK_VK_TESTS
    if (rv_inject == RVI_SIDESPLIT) {   /* the reviewed design: a count without its epoch, the walker waits for >= parts */
        uint64_t f = atomic_fetch_add_explicit(&p8s.finished, 1, memory_order_acq_rel) + 1;
        if (who && (uint32_t)f >= parts) p8_side_notify();
        return;
    }
#endif
    uint64_t f = atomic_load_explicit(&p8s.finished, memory_order_relaxed);
    do {
        if ((uint32_t)(f >> 32) != e) {   /* cannot happen: a part is claimed only inside its epoch, which stays open until it is done */
            atomic_fetch_add_explicit(&p8s.n[VK_SIDE_STALE], 1, memory_order_relaxed);
            RV_DETAIL("side work: a part of epoch %u finished in epoch %u", e, (uint32_t)(f >> 32));
            rv_fail("side work finished outside its fork");
            return;
        }
    } while (!atomic_compare_exchange_weak_explicit(&p8s.finished, &f, f + 1, memory_order_acq_rel, memory_order_relaxed));
    if (who && (uint32_t)(f + 1) == parts) p8_side_notify();
}
#ifdef TOTK_VK_TESTS
static void p8_side_stall(uint32_t e) {   /* TOTK_VK_REC_TEST_INJECT=sidestall: asleep until the walker publishes a later fork (20 ms at most) */
    uint64_t t0 = host_now_ns();
    while (atomic_load_explicit(&p8s.published, memory_order_acquire) == e && host_now_ns() - t0 < 20000000) sched_yield();
    if (atomic_load_explicit(&p8s.published, memory_order_acquire) != e) atomic_fetch_add_explicit(&p8s.n[VK_SIDE_STALLS], 1, memory_order_relaxed);
}
#endif
/* Claims and runs parts of epoch e from the claim word c (as last read) while it is e's; the number run. */
static unsigned p8_side_claim(uint32_t e, unsigned who, uint64_t c) {
    unsigned done = 0;
#ifdef TOTK_VK_TESTS
    int stall = who && (rv_inject == RVI_SIDESTALL || rv_inject == RVI_SIDESPLIT) && !(atomic_fetch_add_explicit(&rv_inject_seen, 1, memory_order_relaxed) & 3);
#endif
    for (;;) {
#ifdef TOTK_VK_TESTS
        if (stall) {   /* asleep past the epoch with the word it read; the reviewed design read its count and the word only after */
            stall = 0; p8_side_stall(e);
            if (rv_inject == RVI_SIDESPLIT) c = atomic_load_explicit(&p8s.claim, memory_order_acquire);
        }
#endif
        if ((uint32_t)(c >> 32) != e) break;
        unsigned parts = (unsigned)(c >> 16) & 0xffff, next = (unsigned)c & 0xffff;
#ifdef TOTK_VK_TESTS
        if (rv_inject == RVI_SIDESPLIT) parts = atomic_load_explicit(&p8s.split_parts, memory_order_relaxed);
#endif
        if (next >= parts) break;
        p8_side_fn fn = atomic_load_explicit(&p8s.fn, memory_order_relaxed);
        void *arg = atomic_load_explicit(&p8s.arg, memory_order_relaxed);   /* e's when the swap below succeeds: e stays open until this part is done */
#ifdef TOTK_VK_TESTS
        if (rv_inject == RVI_SIDECLAIM) atomic_store_explicit(&p8s.claim, c + 1, memory_order_release); else   /* the fault: read, then write */
#endif
        if (!atomic_compare_exchange_weak_explicit(&p8s.claim, &c, c + 1, memory_order_acq_rel, memory_order_acquire)) continue;
        fn(arg, next, who);
        p8_side_finish(e, parts, who);
        done++;
        c = atomic_load_explicit(&p8s.claim, memory_order_acquire);
    }
    return done;
}
static void p8_side_wake_pub(int closing) {   /* the walker, after its claim word (rec_mu held when closing) */
    if (!atomic_load_explicit(&p8s.pub_waiters, memory_order_seq_cst)) return;
    if (!closing) pthread_mutex_lock(&rec_mu);
    pthread_cond_broadcast(&p8_side_pub);
    if (!closing) pthread_mutex_unlock(&rec_mu);
}
void vk_record_side_run(p8_side_fn fn, void *arg, unsigned parts) { vk_record_side_run_with(fn, arg, parts, NULL, NULL); }
void vk_record_side_run_with(p8_side_fn fn, void *arg, unsigned parts, void (*own)(void *own_arg), void *own_arg) {
    uint32_t e = p8s.epoch;   /* the walker's own vk_record_side_begin wrote it */
    if (parts > 0xffff || !parts) {   /* more than the claim word holds: the walker alone; or nothing to share */
        if (own) own(own_arg);
        for (unsigned i = 0; i < parts; i++) fn(arg, i, 0);
        if (parts) {
            atomic_fetch_add_explicit(&p8s.n[VK_SIDE_SOLO], 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&p8s.n[VK_SIDE_PARTS_WALKER], parts, memory_order_relaxed);
        }
    } else {
        int split = 0;
        atomic_store_explicit(&p8s.fn, fn, memory_order_relaxed); atomic_store_explicit(&p8s.arg, arg, memory_order_relaxed);
        atomic_store_explicit(&p8s.finished, (uint64_t)e << 32, memory_order_relaxed);
#ifdef TOTK_VK_TESTS
        split = rv_inject == RVI_SIDESPLIT;
        if (split) atomic_store_explicit(&p8s.split_parts, parts, memory_order_relaxed);
        if (split || rv_inject == RVI_SIDESTALL) {   /* a stalled worker wakes here, between the fork's values and its claim word */
            atomic_store_explicit(&p8s.published, e, memory_order_release);
            struct timespec d = {0, 100000}; nanosleep(&d, NULL);   /* below the workers' 200 us wait for the parts */
        }
#endif
        atomic_store_explicit(&p8s.claim, (uint64_t)e << 32 | (uint64_t)(split ? 0 : parts) << 16, memory_order_seq_cst);
        p8_side_wake_pub(0);
        if (own) own(own_arg);   /* the walker's own share (nvn_vk.c: the copies with overlays) while the workers take parts */
        unsigned mine = p8_side_claim(e, 0, atomic_load_explicit(&p8s.claim, memory_order_acquire));
        uint64_t t0 = host_now_ns(), f;
        /* every part done: the epoch's count at parts (above it only if a part ran twice, which the claim word rules out:
           counted, and the walker does not wait for ever on it) */
#define P8_SIDE_DONE() (f = atomic_load_explicit(&p8s.finished, memory_order_acquire), (split || (uint32_t)(f >> 32) == e) && (uint32_t)f >= parts)
        int skip = 0;
#ifdef TOTK_VK_TESTS
        skip = rv_inject == RVI_SIDEWAIT;   /* the fault: the walker returns once nothing is left to claim */
#endif
        if (!skip) {
            for (unsigned spin = 0; !P8_SIDE_DONE(); spin++) {
#ifdef TOTK_VK_TESTS
                if (rv_inject == RVI_SIDECLAIM) {   /* the fault: no sleep, a late worker's write may put an older fork's word back */
                    uint64_t c = atomic_load_explicit(&p8s.claim, memory_order_acquire);
                    if ((uint32_t)(c >> 32) != e) {   /* nobody can claim this fork's parts any more: caught, not a hang */
                        atomic_fetch_add_explicit(&p8s.n[VK_SIDE_STALE], 1, memory_order_relaxed);
                        RV_DETAIL("side work: epoch %u's claim word overwritten with epoch %u's", e, (uint32_t)(c >> 32));
                        rv_fail("side work: the claim word lost");
                        break;
                    }
                    rec_relax(); continue;
                }
#endif
                if (!(spin & 31) && host_now_ns() - t0 > 50000) {
                    pthread_mutex_lock(&rec_mu);
                    p8s.walker_waiting = 1;
                    while (!P8_SIDE_DONE()) pthread_cond_wait(&p8_side_done, &rec_mu);
                    p8s.walker_waiting = 0;
                    pthread_mutex_unlock(&rec_mu);
                    break;
                }
                rec_relax();
            }
        }
#undef P8_SIDE_DONE
        if (!skip && !split && (uint32_t)f > parts) {
            atomic_fetch_add_explicit(&p8s.n[VK_SIDE_STALE], 1, memory_order_relaxed);
            RV_DETAIL("side work: epoch %u finished %u of %u parts", e, (uint32_t)f, parts);
            rv_fail("side work ran a part twice");
        }
        uint64_t w = host_now_ns() - t0;
        atomic_fetch_add_explicit(&p8s.n[VK_SIDE_WAIT_NS], w, memory_order_relaxed);
        if (w > atomic_load_explicit(&p8s.n[VK_SIDE_WAIT_MAX_NS], memory_order_relaxed)) atomic_store_explicit(&p8s.n[VK_SIDE_WAIT_MAX_NS], w, memory_order_relaxed);
        atomic_fetch_add_explicit(&p8s.n[VK_SIDE_PARTS_WALKER], mine, memory_order_relaxed);
        atomic_fetch_add_explicit(&p8s.n[VK_SIDE_PARTS_WORKERS], parts - mine, memory_order_relaxed);
        atomic_fetch_add_explicit(&p8s.n[VK_SIDE_FORKS], 1, memory_order_relaxed);
    }
    pthread_mutex_lock(&rec_mu);
    p8s.open = 0; atomic_store_explicit(&p8s.open_now, 0, memory_order_relaxed);
    atomic_store_explicit(&p8s.closed, e, memory_order_release);
    p8_side_wake_pub(1);   /* a worker asleep for parts of a fork without any (0 parts, or the walker's alone) */
    pthread_mutex_unlock(&rec_mu);
}
/* record_worker's loop top, rec_mu held (held again on return): 1 when it took its turn at the open fork (chunks first) */
static int p8_side_help(unsigned worker) {
    if (!p8s.open || p8s.served[worker] == p8s.epoch || queue_head) return 0;
    uint32_t e = p8s.epoch; p8s.served[worker] = e;
    pthread_mutex_unlock(&rec_mu);
    uint64_t t0 = host_now_ns(); unsigned done = 0;
    for (unsigned spin = 0;; spin++) {   /* the walker allocates every copy before it publishes the parts */
        uint64_t c = atomic_load_explicit(&p8s.claim, memory_order_acquire);
        if ((uint32_t)(c >> 32) == e) { done = p8_side_claim(e, worker, c); break; }
        if ((int32_t)(atomic_load_explicit(&p8s.closed, memory_order_acquire) - e) >= 0) break;   /* closed without parts for it */
        if (!(spin & 63) && host_now_ns() - t0 > 200000) {   /* the walker still allocating: asleep until its claim word or its close */
            atomic_fetch_add_explicit(&p8s.n[VK_SIDE_PUB_SLEPT], 1, memory_order_relaxed);
            pthread_mutex_lock(&rec_mu);
            atomic_fetch_add_explicit(&p8s.pub_waiters, 1, memory_order_seq_cst);
            while ((uint32_t)(atomic_load_explicit(&p8s.claim, memory_order_seq_cst) >> 32) != e &&
                   (int32_t)(atomic_load_explicit(&p8s.closed, memory_order_acquire) - e) < 0)
                pthread_cond_wait(&p8_side_pub, &rec_mu);
            atomic_fetch_sub_explicit(&p8s.pub_waiters, 1, memory_order_relaxed);
            pthread_mutex_unlock(&rec_mu);
            continue;   /* the word is e's now, or e closed: the next round claims or leaves */
        }
        rec_relax();
    }
    atomic_fetch_add_explicit(&p8s.n[VK_SIDE_WORK_NS], host_now_ns() - t0, memory_order_relaxed);
    if (done) atomic_fetch_add_explicit(&p8s.n[VK_SIDE_HELPERS], 1, memory_order_relaxed);
    pthread_mutex_lock(&rec_mu);
    return 1;
}
void vk_record_side_stats(uint64_t out[VK_SIDE_N]) {
    for (int i = 0; i < VK_SIDE_N; i++) out[i] = atomic_exchange_explicit(&p8s.n[i], 0, memory_order_relaxed);
}
#endif
static void *record_worker(void *arg) {
    unsigned worker = (unsigned)(uintptr_t)arg;
    char name[16]; snprintf(name, sizeof name, "totk-recw%u", worker - 1);
    totk_thread_start(name, "TOTK_AFFINITY_RECW");
    nvn_dirty_lag_thread_role("recorder");
    for (;;) {
        pthread_mutex_lock(&rec_mu);
#ifdef TOTK_GAME_MKW
        if (p8_side_help(worker)) { pthread_mutex_unlock(&rec_mu); continue; }   /* P8 R6: the walker's side work (queued chunks first) */
#endif
        int wake_batch = queue_head ? 0 : rec_wake_batch();
        if (wake_batch >= 2) rec_poll_queue((unsigned)wake_batch);
#ifdef TOTK_GAME_MKW
        if (!queue_head && (p8_preset & P8_PRERESET) && !p8_side_wanted(worker)) {   /* P8 R1: about to park: reset the contexts of retired slots first (R6: not with side work waiting) */
            pthread_mutex_unlock(&rec_mu);
            p8_prereset(worker);
            pthread_mutex_lock(&rec_mu);
        }
#endif
        while (!queue_head) {
#ifdef TOTK_GAME_MKW
            if (p8_side_wanted(worker)) break;   /* P8 R6: side work, taken at the loop top */
#endif
            rec_work_waiters++; rec_parks++;
            pthread_cond_wait(&rec_work, &rec_mu);
            rec_work_waiters--; if (rec_wake_pending) rec_wake_pending--;
        }
#ifdef TOTK_GAME_MKW
        if (!queue_head) { pthread_mutex_unlock(&rec_mu); continue; }   /* P8 R6: up for side work, no chunk */
#endif
        rec_job *batch = queue_head;
        if (batch) { queue_head = batch->queue_next; if (!queue_head) queue_tail = NULL; }
#ifdef TOTK_GAME_MKW
        p8_taken[worker] = batch;   /* P8 M1: taken, not done yet (vk_record_join_census) */
#endif
        /* More work left behind and a parked worker nobody has signalled: wake it from here, not from the walker. */
        if (queue_head && rec_work_waiters > rec_wake_pending && !rec_spinning && rec_wake_batch()) {
            rec_wake_pending++; rec_wakes_chain++; pthread_cond_signal(&rec_work);
        }
        pthread_mutex_unlock(&rec_mu);
        totk_live_slack_tick();   /* a live TOTK_TIMER_SLACK_NS: this thread applies it itself */
        uint64_t recycled = commands_recycle(worker);
#ifdef TOTK_VK_TESTS
        test_worker_gate(batch);
#endif
        uint64_t t0 = host_now_ns(), resets = recycled, ready = 0, service = 0, max_ready = 0, max_service = 0, jobs = 0;
        uint64_t registered_jobs = 0, registered_ns = 0;
        for (rec_job *j = batch; j; j = j->batch_next) {
            nvn_dirty_lag_thread_role(j->registering ? "registrar" : "recorder");
            uint64_t start = host_now_ns(), delay = start - j->ready_ns;
            record_job(j, worker); uint64_t elapsed = host_now_ns() - start;
            if (j->registering) { registered_jobs++; registered_ns += elapsed; }
            else {
                ready += delay; service += elapsed; resets += j->reset_time; jobs++;
                if (delay > max_ready) max_ready = delay; if (elapsed > max_service) max_service = elapsed;
            }
        }
        uint64_t ns = host_now_ns() - t0 + recycled;
        pthread_mutex_lock(&rec_mu);
        busy_ns[worker - 1] += ns; worker_reset_ns += resets;
        ready_delay_ns += ready; service_ns += service; jobs_serviced += jobs;
        guard_jobs += registered_jobs; guard_service_ns += registered_ns;
        if (max_ready > max_ready_delay_ns) max_ready_delay_ns = max_ready;
        if (max_service > max_service_ns) max_service_ns = max_service;
        commands_publish(worker);
#ifdef TOTK_GAME_MKW
        p8_taken[worker] = NULL;   /* P8 M1: before the jobs' publication (a census never reads a published job) */
#endif
        for (rec_job *j = batch; j; ) {
            /* Publication permits fence-fast slot reuse: do not read this job again after its release store. */
            rec_job *next = j->batch_next;
            atomic_store_explicit(&j->done, 1, memory_order_release); j = next;
        }
        if (rec_done_waiters) pthread_cond_broadcast(&rec_done);
        pthread_mutex_unlock(&rec_mu);
    }
    return NULL;
}
int vk_record_enabled(void) {
    if (threads >= 0) return threads != 0;
#if defined(__ANDROID__) || (defined(TOTK_VK_TESTS) && defined(TOTK_TEST_ANDROID_FRAME_POLICY))
    const int default_threads = 2;
#else
    const int default_threads = 0;
#endif
    const char *e = getenv("TOTK_VK_DESC_STOCK"); descriptor_stock = e && atoi(e) != 0;
    LOGV("descriptor stock: %s (TOTK_VK_DESC_STOCK=1 keeps per-layout sets per recorder/primary slot; 0/unset resets every pool per slot generation)",
        descriptor_stock ? "on" : "off");
    e = getenv("TOTK_VK_DESC_STOCK_MAX_SETS");
    if (e && *e) { long n = atol(e); descriptor_stock_max = n < 0 ? 0 : n > 1048576 ? 1048576 : (uint32_t)n; }
    if (descriptor_stock_max)
        LOGV("descriptor stock ceiling: %u sets per owner (TOTK_VK_DESC_STOCK_MAX_SETS; with the stock on, an owner past it resets its pools and keeps at most %u recorder / %u primary pools)",
            descriptor_stock_max, vk_desc_stock_pool_limit(descriptor_stock_max, REC_POOL_SETS),
            vk_desc_stock_pool_limit(descriptor_stock_max, VK_DESC_PRIMARY_POOL_SETS));
    else LOGV("descriptor stock ceiling: none (TOTK_VK_DESC_STOCK_MAX_SETS unset or 0)");
    e = getenv("TOTK_VK_REC_THREADS"); threads = e ? atoi(e) : default_threads;
    if (threads < 0) threads = 0; if (threads > REC_WORKERS) threads = REC_WORKERS;
    const char *diagnostics[] = {"TOTK_VK_OCCLUSION", "TOTK_VK_PASS_DUMP", "TOTK_VK_PASS_PROFILE", "TOTK_VK_PASSPROBE", "TOTK_VK_PASS_MERGE"};
    for (size_t i = 0; threads && i < sizeof diagnostics / sizeof *diagnostics; i++) {
        e = getenv(diagnostics[i]); if (e && *e && strcmp(e, "0")) { LOGV("recorder: threads disabled by %s", diagnostics[i]); threads = 0; }
    }
#ifdef TOTK_GAME_MKW
    if (!threads) {
        e = getenv("TOTK_VK_REC_BIND_WORKER");
        if (e && atoi(e)) LOGV("recorder bind worker (P6 C9): TOTK_VK_REC_BIND_WORKER=1 has no effect: the recorder's threads are off (TOTK_VK_REC_THREADS=0 or a PASS_* diagnostic)");
        return 0;
    }
#else
    if (!threads) return 0;
#endif
    e = getenv("TOTK_VK_REC_WAKE_BATCH");
    if (e && *e) { long n = atol(e); rec_wake_launch = n < 0 ? 0 : n > 2000 ? 2000 : (int)n; }
    LOGV("TOTK_VK_REC_WAKE_BATCH=%d: %s", rec_wake_launch, !rec_wake_launch ? "every queued chunk batch wakes a parked recorder worker (default)" :
         rec_wake_launch == 1 ? "one walker wake per burst; a worker leaving work queued wakes the next" :
         "one walker wake per burst; idle workers poll the queue for that many µs before parking");
    e = getenv("TOTK_VK_REC_VMA_NAMES"); vma_names = e && atoi(e) != 0; /* opt-in memory-map diagnostics only */
    e = getenv("TOTK_VK_REC_CHUNK_DRAWS"); if (e && *e) { long n = atol(e); chunk_draws = n < 1 ? 1 : n > 512 ? 512 : (uint32_t)n; }
    e = getenv("TOTK_VK_REC_LEAD_DRAWS"); if (e && *e) { long n = atol(e); lead_draws = n < 0 ? 0 : n > chunk_draws ? chunk_draws : (uint32_t)n; }
    if (lead_draws > chunk_draws) lead_draws = chunk_draws;
    e = getenv("TOTK_VK_REC_INLINE_DRAWS"); if (e && *e) { long n = atol(e); inline_draws = n < 0 ? 0 : n > 512 ? 512 : (uint32_t)n; }
    e = getenv("TOTK_VK_REC_MEMORY_MB");
    if (e && *e) { long n = atol(e); storage_limit = (uint64_t)(n < 16 ? 16 : n > 512 ? 512 : n) << 20; }
    ds_off = vk_off("ds"); dyn_off = vk_off("dyn");
#ifdef TOTK_GAME_MKW
    rv_init();   /* P6 Q1 TOTK_VK_REC_PUSH_LOCK / SERIAL / VERIFY / VERIFY_DIE, before any worker exists */
    c9_init();   /* P6 C9 TOTK_VK_REC_BIND_WORKER / BIND_KINDS, likewise */
    p8_init();   /* P8 TOTK_VK_REC_PRERESET / TAIL_DRAWS, likewise */
#endif
    int requested = threads;
    for (int i = 0; i < requested; i++) {
        pthread_t t; if (pthread_create(&t, NULL, record_worker, (void *)(uintptr_t)(i + 1))) { threads = i; break; } pthread_detach(t);
    }
    LOGV("recorder: %d workers, %u draws/chunk, first chunks %u draws, chunks below %u inline (TOTK_VK_REC_THREADS/REC_CHUNK_DRAWS/REC_LEAD_DRAWS/REC_INLINE_DRAWS)",
        threads, chunk_draws, lead_draws, inline_draws);
    LOGV("recorder storage: %llu MiB global retained packet/descriptor slab budget; cross-slot secondary leases, owner-only maintenance after4096 idle slot epochs, warm floor512/worker; active slots may exceed retention",
        (unsigned long long)(storage_limit >> 20));
    return threads != 0;
}
void vk_record_slot_reset(unsigned slot) {
    if (!vk_record_enabled()) return;
    uint64_t t0 = host_now_ns();
    /* busy/submit_busy retirement joins all jobs, submitted GPU reads and CPU posts before this handoff.
       The walker touches no worker's context here, and no worker records for this slot until the new generation is
       dispatched below. (Mario Kart World, P8 R1 TOTK_VK_REC_PRERESET: a worker about to park may meanwhile reset its own
       context of this slot, once that context's leases came back and its generation retired; never one in use.) */
    uint64_t retained = atomic_load(&memory_draws) + atomic_load(&memory_info);
    if (retained > storage_limit && ++slots[slot].prune_uses == 8) {
        slots[slot].prune_uses = 0;
        uint64_t trim_start = host_now_ns();
        for (rec_job *j = slots[slot].jobs; j; j = j->all_next) {
            int idle = slots[slot].generation - j->generation >= 32;
            if (j->draw && (idle || j->small_draw_uses == 32)) {
                storage_put(&slots[slot].draw_storage, j->draw); j->draw = NULL; j->capdraw = j->small_draw_uses = 0;
            }
            if (j->info && (idle || j->small_info_uses == 32)) {
                storage_put(&slots[slot].info_storage, j->info); j->info = NULL; j->capinfo = j->ninfo = j->small_info_uses = 0;
            }
        }
        uint64_t freed = storage_trim(&slots[slot].draw_storage, 0) + storage_trim(&slots[slot].info_storage, 1);
        if (freed) atomic_fetch_add_explicit(&storage_reclaims, 1, memory_order_relaxed);
        storage_trim_ns += host_now_ns() - trim_start;
    }
    (void)commands_recycle(0); /* only the walking recording owner can touch its pool */
    current_slot = slot; slots[slot].cursor = slots[slot].jobs; slots[slot].generation++;
#ifdef TOTK_GAME_MKW
    atomic_store_explicit(&p8_next_slot, slot + 1, memory_order_relaxed);   /* P8 R1: the pre-reset's first slot (a hint) */
#endif
    slots[slot].pass_cursor = slots[slot].passes;
    vk_record_spans_reset(slot);
#ifdef TOTK_GAME_MKW
    if (c9_kinds & VK_C9_UBO) c9_snaps_reset(slot);   /* P6 C9: after the slot's assembly and re-check, like its spans */
#endif
    reset_ns += host_now_ns() - t0;
}
void vk_record_pass_begin(uint32_t ncolor, const VkFormat *color, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples) {
    pass.ncolor = ncolor; memcpy(pass.color, color, sizeof pass.color); pass.depth = depth; pass.stencil = stencil; pass.samples = samples;
    pass_head = pass_tail = building = NULL; pass_parallel = 0; pass_draws = 0;
}
static rec_job *job_allocate(void) {
    rec_job *j = slots[current_slot].cursor;
    if (j) slots[current_slot].cursor = j->all_next;
    else {
        j = VK_CALLOC(1, vk_gpuprof_on ? sizeof(rec_profile_job) : sizeof *j);
        j->all_next = slots[current_slot].jobs; slots[current_slot].jobs = j;
    }
    j->generation = slots[current_slot].generation; j->slot = current_slot;
    j->frame = totk_ft_work_frame();
    j->done = j->parallel = j->count = 0; j->pass_next = j->queue_next = j->batch_next = NULL;
    j->nguards = j->nprojected = 0; j->projected_ranges = j->prep_ns = 0;
    j->guard_ticket = vk_record_lag_ticket(); j->registering = 0;
#ifdef TOTK_GAME_MKW
    j->dispatched = j->rv_valid = 0; j->rv_packet = 0; memset(j->rv_local, 0, sizeof j->rv_local);   /* P6 Q1 verify */
#endif
    if (j->guard_ticket) nvn_dirty_lag_batch_reset(&j->units);
    if (j->guard_cache) memset(j->guard_cache, 0, REC_GUARD_CACHE * sizeof *j->guard_cache);
    return j;
}
static rec_job *job_begin(void) {
    uint64_t t0 = host_now_ns();
    rec_job *j = job_allocate();
    j->slot = current_slot; j->ncolor = pass.ncolor; memcpy(j->color, pass.color, sizeof j->color);
    j->depth = pass.depth; j->stencil = pass.stencil; j->samples = pass.samples;
    j->id = ++next_chunk_id;
    j->limit = lead_draws && pass_draws < lead_draws * (uint32_t)threads ? lead_draws : chunk_draws;
#if defined(TOTK_GAME_MKW) && defined(TOTK_VK_TESTS)
    if (rv_chunk_seed) j->limit = 1 + (uint32_t)(rv_mix(rv_chunk_seed, j->id) % chunk_draws);   /* host tests: random chunk sizes */
#endif
#ifdef TOTK_GAME_MKW
    /* P8 R2 (TOTK_VK_REC_TAIL_DRAWS): fewer than the tail threshold (TOTK_VK_REC_TAIL_FROM, else threads x chunk draws) of
       this game submission's draws left to walk: its last stretch is cut finer, so the workers share it and the chunk the
       walker's join waits for is short. Sizes only, never contents. The limited pre-reset sits the stretch out. */
    j->p8_base = j->limit; j->p8_left = vk_record_sub_left;
    if (p8_count_on) {
        int stretch = p8_sub_known && vk_record_sub_left < p8_threshold();
        j->p8_tail = p8_tail_draws && stretch && j->limit > p8_tail_draws;
        if (j->p8_tail) { j->limit = p8_tail_draws; p8_tail_chunks++; }
        if ((p8_preset & P8_LIMITED) && atomic_load_explicit(&p8_walker_tail, memory_order_relaxed) != stretch)
            atomic_store_explicit(&p8_walker_tail, stretch, memory_order_relaxed);   /* the limited pre-reset waits it out */
    } else j->p8_tail = 0;
#ifdef TOTK_VK_TESTS
    j->p8_serial = ++p8_test_job_serial;
#endif
#endif
    j->count = j->ninfo = j->nevent = 0; j->done = j->parallel = 0; j->pass_next = j->queue_next = NULL;
    j->generation = slots[current_slot].generation;
    if (pass_tail) pass_tail->pass_next = j; else pass_head = j; pass_tail = building = j;
    job_ns += host_now_ns() - t0;
    return j;
}
vk_record_draw *vk_record_draw_begin(VkPipeline pipeline, VkPipelineLayout layout) {
    if (!building) job_begin();
#ifdef TOTK_GAME_MKW
    if (rv_verify & RV_PACKET) rv_check_building(building, __func__);
#endif
    if (building->count == building->capdraw) {
        uint32_t capacity = building->capdraw ? building->capdraw * 2 : 4;
        if (capacity > building->limit) capacity = building->limit;
        size_t bytes = (size_t)capacity * sizeof *building->draw;
        rec_storage *storage = &slots[current_slot].draw_storage;
        vk_record_draw *draw = storage_get(storage, bytes, 0, __func__, "calloc");
        if (building->count) memcpy(draw, building->draw, (size_t)building->count * sizeof *draw);
        memset(draw + building->count, 0, (capacity - building->count) * sizeof *draw);
        storage_put(storage, building->draw); building->draw = draw; building->capdraw = capacity;
    }
    vk_record_draw *d = &building->draw[building->count];
    d->pipeline = pipeline; d->layout = layout; memset(d->sets, 0, sizeof d->sets);
    d->vertex_mask = 0; d->index = VK_NULL_HANDLE; d->index_address = d->index_offset = 0;
    d->index_type = VK_INDEX_TYPE_UINT32; d->first = 0; d->vertex_offset = 0;
    d->index_lag_reason = 0; d->index_bytes = 0; d->indirect = VK_NULL_HANDLE; d->indirect_offset = 0; d->bindless = VK_NULL_HANDLE;
#ifdef TOTK_GAME_MKW
    memset(&d->mdi, 0, sizeof d->mdi);   /* packets survive slot reuse */
    d->c9 = 0; d->snaps = NULL; d->samp_epoch = 0;   /* P6 C9: the walker sets c9 for each kind it leaves raw */
    if (c9_kinds && !atomic_load_explicit(&c9_latched, memory_order_relaxed)) {
        d->samp_epoch = (uint32_t)vk_record_sampler_revision();
        if (c9_kinds & VK_C9_UBO) d->snaps = c9_snaps_capture(current_slot);
    }
#endif
    d->lag_ticket = vk_record_lag_enabled() ? vk_record_lag_ticket() : 0;
    /* Dynamic state and used raw bindings are overwritten by the walk; do not clear their entire packet twice. */
    d->spans = vk_record_spans_capture(current_slot);
#ifdef TOTK_VK_TESTS
    d->test_vertex = test_vertex;
#endif
    building->info_mark = building->ninfo;
    return d;
}
uint64_t vk_record_chunk_id(void) { return building ? building->id : 0; }
#ifdef TOTK_GAME_MKW
vk_record_descriptor *vk_record_oracle(vk_record_draw *draw, unsigned set) {
    return (rv_verify & RV_ORACLE) && building && building->c9o ? building->c9o + draw->sets[set & 1].first : NULL;
}
/* P8 R7 (TOTK_VK_REC_FREEZE_DELTA): the descriptors [first, first + count) an earlier draw of the chunk being built froze,
   when `chunk` is still its id and the range ends at or before this draw's own (info_mark, set by vk_record_draw_begin).
   Such a range is intact: a chunk only appends descriptors, a move to larger storage copies all of them (vk_record_descriptors),
   and a dispatch or an aborted draw gives the next draws another id (dispatch_building, vk_record_draw_abort). The pointer is
   borrowed until the next vk_record_descriptors. NULL otherwise. Walker only. */
const vk_record_descriptor *vk_record_committed(uint64_t chunk, uint32_t first, uint32_t count) {
    rec_job *j = building;
#ifdef TOTK_VK_TESTS
    if (rv_inject == RVI_R7STALE) return j && j->info && count <= j->ninfo && first <= j->ninfo - count ? j->info + first : NULL;   /* no id, no mark */
#endif
    if (!j || !j->info || j->id != chunk || count > j->info_mark || first > j->info_mark - count) return NULL;
    return j->info + first;
}
#endif
vk_record_descriptor *vk_record_descriptors(vk_record_draw *draw, unsigned set, VkDescriptorSetLayout layout, uint32_t count) {
    uint64_t start = __builtin_expect(vk_rec_timing_on, 0) ? host_now_ns() : 0; descriptor_lists++;
    rec_job *j = building; uint32_t first = j->ninfo;
#ifdef TOTK_GAME_MKW
    if (rv_verify & RV_PACKET) rv_check_building(j, __func__);
#endif
    if (count > UINT32_MAX - first) DIE("recorder descriptor count overflow");
    j->ninfo += count;
    if (j->ninfo > j->capinfo) {
        rec_storage *storage = &slots[current_slot].info_storage;
        vk_record_descriptor *info = storage_get(storage, (size_t)j->ninfo * sizeof *info, 1, __func__, "j->info");
        if (first) memcpy(info, j->info, (size_t)first * sizeof *info);
        storage_put(storage, j->info); j->info = info;
        j->capinfo = storage_capacity(info, sizeof *info);
    }
    draw->sets[set].layout = layout; draw->sets[set].first = first; draw->sets[set].count = count;
    memset(j->info + first, 0, count * sizeof *j->info);
#ifdef TOTK_GAME_MKW
    if (rv_verify & RV_ORACLE) {   /* P6 C9 VERIFY bit 16: the walker's own resolution, j->info's indices */
        if (j->ninfo > j->capc9o) { j->capc9o = j->ninfo + 64; j->c9o = VK_REALLOC(j->c9o, (size_t)j->capc9o * sizeof *j->c9o); }
        memset(j->c9o + first, 0, count * sizeof *j->c9o);
    }
#endif
    if (start) descriptor_list_ns += host_now_ns() - start;
    return j->info + first;
}
static void enqueue_batch(rec_job *first) {
    first->queue_next = NULL;
    int batched = rec_wake_batch() != 0;
    pthread_mutex_lock(&rec_mu);
    if (queue_tail) queue_tail->queue_next = first; else queue_head = first;
    queue_tail = first;
    atomic_store_explicit(&rec_queue_seq, atomic_load_explicit(&rec_queue_seq, memory_order_relaxed) + 1, memory_order_relaxed);
    /* Batched: a signalled or polling worker takes this batch, and wakes the next parked worker if more are queued. */
    if (rec_work_waiters && (!batched || (!rec_wake_pending && !rec_spinning))) {
        if (rec_wake_pending < rec_work_waiters) rec_wake_pending++;
        rec_wakes_walker++; pthread_cond_signal(&rec_work);
    }
    pthread_mutex_unlock(&rec_mu);
}
static void flush_small(void) {
    if (!small_head) return;
    enqueue_batch(small_head); small_head = small_tail = NULL; small_jobs = small_draws = 0;
}
#ifdef TOTK_VK_TESTS
void vk_record_test_flush_jobs(void) { flush_small(); }
#endif
void vk_record_lag_guard(VkBuffer buffer, uint64_t offset, uint64_t size, uint32_t reason) {
    if (!vk_record_enabled() || !vk_record_lag_enabled() || !size) return;
    (void)vk_cb();   /* initialize the actual submission slot before taking its frozen inventory */
    if (!guard_building) {
        guard_building = job_allocate();
    }
    rec_job *j = guard_building;
    collect_guard(j, vk_record_spans_capture(current_slot), buffer, offset, size, j->guard_ticket, reason);
    if (j->nguards == 32) project_guards(j); /* one reusable primary batch, never an early registrar */
}
static void dispatch_building(void) {
    rec_job *j = building; if (!j) return; building = NULL;
#ifdef TOTK_GAME_MKW
    j->dispatched = 1;   /* P6 Q1 verify: the packet writers never touch this job again */
#endif
    if (j->capdraw > (uint64_t)j->count * 4) { if (j->small_draw_uses < 32) j->small_draw_uses++; }
    else j->small_draw_uses = 0;
    if (j->capinfo > (uint64_t)j->ninfo * 4) { if (j->small_info_uses < 32) j->small_info_uses++; }
    else j->small_info_uses = 0;
    uint32_t operations = j->count + j->nevent;
    if (!operations) { j->done = 1; return; }
#ifdef TOTK_GAME_MKW
    if (rv_verify & RV_PACKET) j->rv_packet = rv_packet_digest(j);   /* P6 Q1 verify: compared before recording and at assembly */
    if (j->p8_tail && j->count > p8_tail_max) p8_tail_max = j->count;   /* P8 R2 */
#endif
    if (__builtin_expect(vk_gpuprof_on, 0)) {
        rec_profile_job *profile = (rec_profile_job *)j;
        profile->pool = VK_NULL_HANDLE;
        (void)vk_gpuprof_chunk_query(&profile->pool, &profile->query);
    }
    if (inline_draws && operations < inline_draws) { uint64_t t0 = host_now_ns(); record_job(j, 0); inline_ns += host_now_ns() - t0; reset_ns += j->reset_time; j->done = 1; chunks_inline++; return; }
    j->parallel = pass_parallel = 1; j->batch_next = NULL; chunks_parallel++;
    j->ready_ns = host_now_ns();
    if (operations < 16) {
        if (small_tail) small_tail->batch_next = j; else small_head = j;
        small_tail = j; small_jobs++; small_draws += operations;
        if (small_jobs == 4 || small_draws >= 32) flush_small();
    } else { flush_small(); enqueue_batch(j); }
}
void vk_record_pass_flush(void) { dispatch_building(); }
void vk_record_draw_commit(void) { pass_draws++; if (++building->count == building->limit) dispatch_building(); }
#ifdef TOTK_GAME_MKW
void vk_record_draw_abort(void) {
    if ((rv_verify & RV_PACKET) && building) rv_check_building(building, __func__);   /* P6 Q1 verify */
    if (building) { building->ninfo = building->info_mark; building->id = ++next_chunk_id; }
}
#else
void vk_record_draw_abort(void) { if (building) { building->ninfo = building->info_mark; building->id = ++next_chunk_id; } }
#endif
static rec_event *event_begin(void) {
    rec_job *j = building ? building : job_begin();
#ifdef TOTK_GAME_MKW
    if (rv_verify & RV_PACKET) rv_check_building(j, __func__);
#endif
    if (j->nevent == j->capevent) { j->capevent = j->capevent ? j->capevent * 2 : 4; j->event = VK_REALLOC(j->event, j->capevent * sizeof *j->event); }
    rec_event *e = &j->event[j->nevent++]; e->before = j->count; return e;
}
void vk_record_clear(const VkClearAttachment *attachment, const VkClearRect *rect) {
    rec_event *e = event_begin(); e->kind = REC_CLEAR; e->clear.attachment = *attachment; e->clear.rect = *rect;
}
void vk_record_timestamp(VkQueryPool pool, uint32_t query, VkPipelineStageFlags2 stage) {
    rec_event *e = event_begin(); e->kind = REC_TIMESTAMP; e->timestamp.pool = pool; e->timestamp.query = query; e->timestamp.stage = stage;
}
/* Constant specialization keeps token lifetimes, copy temporaries and variable
   allocation sizes out of the disabled entry point, not just their stores. */
static inline __attribute__((always_inline)) int record_pass_end_impl(VkCommandBuffer primary,
        const vk_gpuprof_end_token *profile_end, int profiling) {
    dispatch_building();
    if (!pass_head) {
        vkCmdEndRendering(primary);
        if (profiling && profile_end) vk_gpuprof_end_emit(primary, profile_end);
        passes_inline++; return 0;
    }
    rec_pass *p = slots[current_slot].pass_cursor;
    if (p) slots[current_slot].pass_cursor = p->all_next;
    else {
        p = VK_CALLOC(1, profiling ? sizeof(rec_profile_pass) : sizeof *p);
        p->all_next = slots[current_slot].passes; slots[current_slot].passes = p;
    }
    p->primary = primary; p->jobs = pass_head; p->next = NULL; p->draws = pass_draws;
    if (profiling) {
        rec_profile_pass *profile = (rec_profile_pass *)p;
        profile->end = profile_end ? *profile_end : (vk_gpuprof_end_token){0};
    }
    if (pending_tail) pending_tail->next = p; else pending_head = p; pending_tail = p;
    if (pass_parallel) passes_parallel++; else passes_inline++;
    pass_head = pass_tail = building = NULL;
    return 1;
}
/* The draw-side cached branch chooses distinct entries so the disabled core
   carries neither a token argument nor a switch value across dispatch. */
int vk_record_pass_end(VkCommandBuffer primary) {
    return record_pass_end_impl(primary, NULL, 0);
}
int vk_record_pass_end_profiled(VkCommandBuffer primary, const vk_gpuprof_end_token *profile_end) {
    return record_pass_end_impl(primary, profile_end, 1);
}
void vk_record_slot_seal(unsigned slot) {
    flush_small();
    if (guard_building) { project_guards(guard_building); guard_building->done = 1; guard_building = NULL; }
    slots[slot].sealed_generation = slots[slot].generation; slots[slot].sealed_ticket = vk_record_lag_ticket();
    slots[slot].frame = totk_ft_work_frame();
    slots[slot].pending = pending_head; pending_head = pending_tail = NULL;
}
static void record_assemble_inner(unsigned slot, int background) {
    if (!slots[slot].pending && !background) return;
    uint64_t waited = 0, execute = 0, jobs = 0, draws = 0, resets = 0, largest_job = 0;
    uint64_t passes = 0, pass_draws = 0, largest_pass = 0;
#ifdef TOTK_GAME_MKW
    rv_acc rv_a; memset(&rv_a, 0, sizeof rv_a);   /* P6 Q1 verify */
#endif
    for (rec_pass *p = slots[slot].pending; p; p = p->next) {
        int waited_pass = 0;
        for (rec_job *j = p->jobs; j; j = j->pass_next) if (!atomic_load_explicit(&j->done, memory_order_acquire)) {
            if (!waited_pass) {
                waited_pass = 1; passes++; pass_draws += p->draws;
                if (p->draws > largest_pass) largest_pass = p->draws;
            }
            jobs++; draws += j->count;
            if (j->count > largest_job) largest_job = j->count;
            uint64_t t0 = host_now_ns();
            VK_REC_DO(VK_REC_O_WORKER_WAIT,
                pthread_mutex_lock(&rec_mu);
                while (!atomic_load_explicit(&j->done, memory_order_acquire)) { rec_done_waiters++; pthread_cond_wait(&rec_done, &rec_mu); rec_done_waiters--; }
                pthread_mutex_unlock(&rec_mu));
            waited += host_now_ns() - t0;
            resets += j->reset_time; /* waited-job reset total, not additive wait duration */
        }
#ifdef TOTK_GAME_MKW
        if (__builtin_expect(rv_verify, 0)) rv_check_pass(slot, p, &rv_a);   /* every job joined, nothing executed yet */
#endif
        VkCommandBuffer commands[64]; uint32_t count = 0; uint64_t t0 = host_now_ns();
        VK_REC_DO(VK_REC_O_EXECUTE,
            for (rec_job *j = p->jobs; j; j = j->pass_next) if (j->count || j->nevent) {
                commands[count++] = j->cb;
                if (count == 64) { vkCmdExecuteCommands(p->primary, count, commands); count = 0; }
            }
            if (count) vkCmdExecuteCommands(p->primary, count, commands);
            vkCmdEndRendering(p->primary);
            if (__builtin_expect(vk_gpuprof_on, 0)) vk_gpuprof_end_emit(p->primary, &((const rec_profile_pass *)p)->end);
            VKCHECK(vkEndCommandBuffer(p->primary)));
        execute += host_now_ns() - t0;
    }
    slots[slot].pending = NULL;
#ifdef TOTK_GAME_MKW
    if (__builtin_expect(rv_verify, 0)) { rv_add(rv_a.c, rv_a.c9); free(rv_a.scratch); }
    slots[slot].m1_wait = waited; slots[slot].m1_exec = execute;   /* P8 M1: read by the walker after this slot's join */
#endif
    pthread_mutex_lock(&rec_mu);
    if (background) { background_wait_ns += waited; background_slots++; }
    else wait_ns += waited;
    execute_ns += execute; join_jobs += jobs; join_draws += draws; join_reset_ns += resets;
    join_passes += passes; join_pass_draws += pass_draws;
    if (largest_job > max_join_draws) max_join_draws = largest_job;
    if (largest_pass > max_join_pass_draws) max_join_pass_draws = largest_pass;
    pthread_mutex_unlock(&rec_mu);
}
void vk_record_assemble(unsigned slot, int background) { VK_REC_DO(VK_REC_O_ASSEMBLE, record_assemble_inner(slot, background)); }
void vk_record_walk_wait(uint64_t ns) { wait_ns += ns; }
#ifdef TOTK_GAME_MKW
/* P8 M1 (3.3 item 4): the slot's last assembly, written by its assembler before the slot's queue publication (the walker
   reads it after joining that publication) */
void vk_record_slot_assembly(unsigned slot, uint64_t out[2]) { out[0] = slots[slot].m1_wait; out[1] = slots[slot].m1_exec; }
/* what the recorder still has to do when the walker starts to join a slot: chunks (and their draws) in the queue that no
   worker has taken, of this slot [0, 1] and of other slots [2, 3] (sealed earlier without a join: the submit thread
   assembles them first, FIFO); taken by a worker and not published yet, any slot [4, 5]; of all those the tail chunks
   (P8 R2) [6, 7]. Registrations do not count. */
void vk_record_join_census(unsigned slot, uint64_t out[8]) {
    memset(out, 0, 8 * sizeof *out);
    if (threads <= 0) return;
    pthread_mutex_lock(&rec_mu);
    for (rec_job *b = queue_head; b; b = b->queue_next) for (rec_job *j = b; j; j = j->batch_next) if (!j->registering) {
        unsigned k = j->slot == slot ? 0 : 2; out[k]++; out[k + 1] += j->count;
        if (j->p8_tail) { out[6]++; out[7] += j->count; }
    }
    for (int w = 1; w <= threads; w++) for (rec_job *j = p8_taken[w]; j; j = j->batch_next) if (!j->registering) {
        out[4]++; out[5] += j->count;
        if (j->p8_tail) { out[6]++; out[7] += j->count; }
    }
    pthread_mutex_unlock(&rec_mu);
}
/* P8 R11a (docs/design/p8-third/R11.md 13, nvn_vk.c TOTK_VK_REC_JOIN=drained): the walker's join at a game submission's end,
   right after vk_record_slot_seal (which flushed the small-chunk batch) and the slot's handoff to the submit thread. It waits
   on rec_done until no chunk is queued and none is in a worker's hands: a worker clears p8_taken in the same rec_mu section
   that publishes its batch's jobs done and wakes rec_done's waiters, so nothing is between the two states. The walker is the
   only producer of chunks (dispatch_building / flush_small) and dispatches none between the seal and this call, so an idle
   recorder here means every chunk dispatched up to the seal is recorded: R11.md 1.3's "jobs recorded", the one guarantee of
   the full join R11a keeps (what the workers read, D1 D10 D12, is done with before the game or A1's log goes on). The slot's
   assembly (vkCmdExecuteCommands + End) and vkQueueSubmit2 stay with the submit thread, in FIFO order; nothing here reads
   what that thread writes for the slot (m1_wait / m1_exec, R11.md D18). A registration a lag-guarded submit thread queues is
   waited for too (the gate never drains with lag captures on). Returns 1 when it had to wait. */
int vk_record_drained(void) {
    if (threads <= 0) return 0;
    int waited = 0;
    pthread_mutex_lock(&rec_mu);
    while (p8_side_busy()) { waited = 1; rec_done_waiters++; pthread_cond_wait(&rec_done, &rec_mu); rec_done_waiters--; }
    pthread_mutex_unlock(&rec_mu);
    return waited;
}
#ifdef TOTK_VK_TESTS
/* R11a host tests (tools/rec_selftest t_vkrecord_q1.c Q1_DRAINED): the slot's chunks of its current generation dispatched and
   not published done yet. Walker only: the slot's job list and generation are the walker's; done is read atomically. */
unsigned vk_record_test_undone(unsigned slot) {
    unsigned n = 0;
    for (rec_job *j = slots[slot].jobs; j; j = j->all_next)
        if (j->generation == slots[slot].generation && j->dispatched && !atomic_load_explicit(&j->done, memory_order_acquire)) n++;
    return n;
}
void vk_record_test_tail(uint64_t out[5]) {
    const rec_job *j = building;
    if (!j) { memset(out, 0, 5 * sizeof *out); return; }
    out[0] = j->p8_base; out[1] = j->limit; out[2] = j->p8_left; out[3] = (uint64_t)j->p8_tail; out[4] = j->p8_serial;
}
void vk_record_test_p8(uint64_t out[11]) {
    out[0] = atomic_load(&p8_prereset_ctx); out[1] = atomic_load(&p8_prepared_jobs); out[2] = atomic_load(&p8_job_resets);
    out[3] = p8_tail_chunks; out[4] = p8_subs_counted; out[5] = p8_tail_max;
    out[6] = atomic_load(&p8_refused); out[7] = atomic_load(&p8_skipped_tail); out[8] = p8_end_exact; out[9] = p8_end_left;
    out[10] = p8_parked;
}
void vk_record_test_p8_config(uint32_t out[3]) { out[0] = p8_tail_draws; out[1] = p8_threshold(); out[2] = (uint32_t)p8_preset; }
#endif
#endif
#ifdef TOTK_VK_TESTS
void vk_record_test_assemble(void) { vk_record_slot_seal(current_slot); vk_record_assemble(current_slot, 0); }
uint64_t vk_record_test_walk_wait(void) { return wait_ns; }
void vk_record_test_timing(uint64_t *busy, uint64_t *background_wait) {
    pthread_mutex_lock(&rec_mu); *busy = 0;
    for (unsigned i = 0; i < REC_WORKERS; i++) *busy += busy_ns[i];
    *background_wait = background_wait_ns; pthread_mutex_unlock(&rec_mu);
}
#endif
/* This slot's source CPU work and command recording ended. Merge its immutable identities once and join
   its disjoint arm shards before THIS ticket queues; later slots may still be walking/recording. */
void vk_record_lag_submit(unsigned slot, uint64_t ticket, const nvn_dirty_lag_batch *walking, int background) {
    if (!vk_record_enabled() || !vk_record_lag_enabled()) return;
    if (nvn_dirty_lag_vma_pressure()) { vk_record_lag_fail(ticket); return; }
    uint64_t critical = host_now_ns(), prep = 0, projected = 0, waited = 0;
    uint64_t generation = slots[slot].sealed_generation;
    if (ticket != slots[slot].sealed_ticket || generation != slots[slot].generation) { vk_record_lag_fail(ticket); return; }
    int native = walking != NULL; /* the sealed caller, not mutable walking policy, selects the representation */
    nvn_dirty_lag_batch *units = &slots[slot].units;
    uint64_t merge_start = host_now_ns();
    if (native) {
        nvn_dirty_lag_batch_reset(units);
        if (walking && !nvn_dirty_lag_batch_merge(units, walking)) vk_record_lag_fail(ticket);
    }
    for (rec_job *j = slots[slot].jobs; j; j = j->all_next) {
        if (j->generation != generation) continue;
        prep += j->prep_ns; projected += j->projected_ranges;
        if (j->guard_ticket != ticket) { vk_record_lag_fail(ticket); continue; }
        if (native) {
            if (!nvn_dirty_lag_batch_merge(units, &j->units)) vk_record_lag_fail(ticket);
        } else if (j->nprojected) vk_record_lag_register(j->projected, j->nprojected, ticket);
    }
    if (native && !nvn_dirty_lag_batch_seal(units)) vk_record_lag_fail(ticket);
    uint64_t merge_time = host_now_ns() - merge_start;
    size_t count = native ? nvn_dirty_lag_batch_count(units) : 0;
    /* Failed collection/merge latches fallback even with zero entries; valid empty batches need no workers. */
    unsigned nshards = count < (size_t)threads ? (unsigned)count : (unsigned)threads;
    for (unsigned i = 0; i < nshards; i++) {
        rec_job *j = &slots[slot].registrars[i];
        j->registering = 1; j->registration = units; j->guard_ticket = ticket;
        j->shard = i; j->nshards = nshards; j->batch_next = NULL; j->ready_ns = host_now_ns();
        atomic_store_explicit(&j->done, 0, memory_order_relaxed); enqueue_batch(j);
    }
    for (unsigned i = 0; i < nshards; i++) {
        rec_job *j = &slots[slot].registrars[i];
        if (atomic_load_explicit(&j->done, memory_order_acquire)) continue;
        uint64_t t0 = host_now_ns();
        VK_REC_DO(VK_REC_O_WORKER_WAIT,
            pthread_mutex_lock(&rec_mu);
            while (!atomic_load_explicit(&j->done, memory_order_acquire)) { rec_done_waiters++; pthread_cond_wait(&rec_done, &rec_mu); rec_done_waiters--; }
            pthread_mutex_unlock(&rec_mu));
        waited += host_now_ns() - t0;
    }
    /* GUARD_REGS counts submitted registration units, after global deduplication and actual shard execution.
       It does not count projected ranges or imply that a unit was newly armed rather than already guarded. */
    if (native && count && slots[slot].frame) {
        if (slots[slot].frame == totk_ft_work_frame()) totk_ft_count(FT_COUNT_GUARD_REGS, count);
        else totk_ft_count_frame(slots[slot].frame, FT_COUNT_GUARD_REGS, count);
    }
    pthread_mutex_lock(&rec_mu);
    if (!background) wait_ns += waited;
    guard_wait_ns += waited; guard_prep_ns += prep; guard_intents += projected; guard_merge_ns += merge_time; guard_units += count;
    guard_critical_ns += host_now_ns() - critical;
    pthread_mutex_unlock(&rec_mu);
}
void vk_record_walk_time(uint64_t ns) {
    if (threads <= 0) return;
    uint64_t waited = wait_ns - walk_wait_mark; walk_wait_mark = wait_ns;
    walk_ns += ns > waited ? ns - waited : 0;
}
#ifdef TOTK_GAME_MKW
static void c9_log(uint64_t frame) {
    if (!c9_kinds) return;
    uint64_t n[C9C_N], il[C9C_N];
    for (unsigned k = 0; k < C9C_N; k++) { n[k] = atomic_exchange_explicit(&c9_totals[k], 0, memory_order_relaxed); il[k] = atomic_exchange_explicit(&c9_totals_inline[k], 0, memory_order_relaxed); }
    uint64_t map[6] = {0}; if (vk_record_c9_nv_ops && vk_record_c9_nv_ops->counts) vk_record_c9_nv_ops->counts(map);
    static uint64_t last_map[6];
    uint64_t ui = il[C9_U_SNAPSHOT] + il[C9_U_POOL] + il[C9_U_POOL_SNAPSHOT] + il[C9_U_ZERO];
    LOGV("[rec-c9] frame %llu, per frame: worker uniform: snapshot %.1f, pool %.1f, pool-snapshot %.1f, zero %.1f; "
         "sampler: resolved %.1f, dummy %.1f, epoch-moved %.1f; raw reuse %.1f/%.1f; resolved in inline chunks (on the walker): uniform %.1f, sampler %.1f; "
         "snapshot index: versions %.2f, entries avg %.0f, build %.3f ms, failed %llu; "
         "clean map: rebuilds %.2f, wide %llu, long ranges %llu, marks %.1f, dead snapshots now %llu (%llu KiB); latched %d",
         (unsigned long long)frame, n[C9_U_SNAPSHOT] / 300.0, n[C9_U_POOL] / 300.0, n[C9_U_POOL_SNAPSHOT] / 300.0,
         n[C9_U_ZERO] / 300.0, n[C9C_SAMPLERS] / 300.0, n[C9C_SAMP_DUMMY] / 300.0, n[C9C_SAMP_MOVED] / 300.0,
         n[C9C_REUSE_HIT] / 300.0, n[C9C_REUSE_TRY] / 300.0, ui / 300.0, il[C9C_SAMPLERS] / 300.0,
         c9_snap_builds / 300.0, c9_snap_builds ? (double)c9_snap_entries / c9_snap_builds : 0.0,
         c9_snap_ns / 3e8, (unsigned long long)c9_snap_fail, (map[0] - last_map[0]) / 300.0, (unsigned long long)map[1], (unsigned long long)map[3],
         (map[2] - last_map[2]) / 300.0, (unsigned long long)map[4], (unsigned long long)map[5], atomic_load_explicit(&c9_latched, memory_order_relaxed));
    if (n[C9_U_ZERO]) LOGV("【红】[rec-c9] %llu deferred uniforms the frozen spans did not resolve: bound the zero buffer (the walker checks the frozen spans before deferring; a bug)",
                           (unsigned long long)n[C9_U_ZERO]);
    memcpy(last_map, map, sizeof map);
    c9_snap_builds = c9_snap_entries = c9_snap_ns = 0;
}
#endif
void vk_record_stats(uint64_t frame) {
    vk_slot_stats(frame);
#ifdef TOTK_GAME_MKW
    atomic_store_explicit(&rv_frame, frame, memory_order_relaxed);   /* P6 Q1 verify: the frame its counts go to */
#endif
    if (!(frame % 300)) {
        static uint64_t previous[8], stock_previous[VK_DESC_STOCK_REASONS + 1];
        uint64_t now[8], stock_now[VK_DESC_STOCK_REASONS + 1];
        descriptor_totals(now); stock_totals(stock_now);
        uint64_t recorder_pools = atomic_load_explicit(&memory_dpools, memory_order_relaxed);
        uint64_t primary_pools = atomic_load_explicit(&memory_primary_dpools, memory_order_relaxed);
        LOGV("descriptors frame %llu, per-frame: sets %.2f allocate-calls %.2f pool-resets %.2f walker-ns %.0f list-ns %.0f lists %.2f template-ns %.0f templates %.2f; "
             "retained: pools %llu (recorder %llu, primary %llu) ~%.1f MiB, stock sets %llu (ceiling %u/owner); "
             "stock resets off/pressure/set-limit/pool-limit %.2f/%.2f/%.2f/%.2f pools-destroyed %.2f",
            (unsigned long long)frame, (now[0] - previous[0]) / 300.0, (now[1] - previous[1]) / 300.0,
            (now[2] - previous[2]) / 300.0, (now[3] - previous[3]) / 300.0, (now[4] - previous[4]) / 300.0,
            (now[5] - previous[5]) / 300.0, (now[6] - previous[6]) / 300.0, (now[7] - previous[7]) / 300.0,
            (unsigned long long)(recorder_pools + primary_pools), (unsigned long long)recorder_pools,
            (unsigned long long)primary_pools, (recorder_pools + primary_pools) * desc_pool_bytes() / 1048576.0,
            (unsigned long long)atomic_load_explicit(&stock_sets_retained, memory_order_relaxed), vk_desc_stock_ceiling(),
            (stock_now[VK_DESC_STOCK_OFF] - stock_previous[VK_DESC_STOCK_OFF]) / 300.0,
            (stock_now[VK_DESC_STOCK_PRESSURE] - stock_previous[VK_DESC_STOCK_PRESSURE]) / 300.0,
            (stock_now[VK_DESC_STOCK_SET_LIMIT] - stock_previous[VK_DESC_STOCK_SET_LIMIT]) / 300.0,
            (stock_now[VK_DESC_STOCK_POOL_LIMIT] - stock_previous[VK_DESC_STOCK_POOL_LIMIT]) / 300.0,
            (stock_now[VK_DESC_STOCK_REASONS] - stock_previous[VK_DESC_STOCK_REASONS]) / 300.0);
        memcpy(stock_previous, stock_now, sizeof stock_previous);
        memcpy(previous, now, sizeof previous);
    }
    if (threads <= 0 || frame % 300) return;
    pthread_mutex_lock(&rec_mu);
    LOGV("recorder frame %llu, ms/frame: walking %.3f workers %.3f %.3f %.3f %.3f wait %.3f; chunks parallel/inline %.2f/%.2f passes parallel/inline %.2f/%.2f",
        (unsigned long long)frame, walk_ns / 3e8, busy_ns[0] / 3e8, busy_ns[1] / 3e8, busy_ns[2] / 3e8, busy_ns[3] / 3e8,
        wait_ns / 3e8, chunks_parallel / 300.0, chunks_inline / 300.0, passes_parallel / 300.0, passes_inline / 300.0);
    LOGV("recorder overhead ms/frame: inline %.3f execute %.3f reset walking/worker %.3f/%.3f job setup %.3f (wait above; reset overlaps inline/worker busy)", inline_ns / 3e8, execute_ns / 3e8, reset_ns / 3e8, worker_reset_ns / 3e8, job_ns / 3e8);
    uint64_t retained = atomic_load(&memory_draws) + atomic_load(&memory_info);
    LOGV("recorder storage: %.1f/%llu MiB packet/descriptor slabs (active over-budget=%d, referenced block capacity %.1f MiB), retired-slot reclaims %llu/%.1f MiB, secondary CBs reclaimed %llu",
        retained / 1048576.0, (unsigned long long)(storage_limit >> 20), retained > storage_limit, storage_referenced / 1048576.0,
        (unsigned long long)atomic_load(&storage_reclaims), atomic_load(&storage_reclaimed) / 1048576.0,
        (unsigned long long)atomic_load(&cb_reclaimed));
    uint64_t active = 0, peak = 0, returned = 0, cold = 0;
    for (int worker = 0; worker <= threads; worker++) {
        active += atomic_load(&command_stats[worker].in_use); peak += atomic_load(&command_stats[worker].peak);
        returned += atomic_load(&command_stats[worker].returns); cold += atomic_load(&command_stats[worker].cold_resets);
    }
    LOGV("recorder secondary leases: retained %llu, active %llu, summed worker peak %llu, returned %llu, cold resets %llu; pools are recording-owner-only across slots",
        (unsigned long long)atomic_load(&memory_cbs), (unsigned long long)active, (unsigned long long)peak,
        (unsigned long long)returned, (unsigned long long)cold);
    static uint64_t previous_lease[2], previous_return[2], previous_reset[2], previous_batches[2];
    static uint64_t previous_publish, previous_publications, previous_trim;
    uint64_t lease[2] = {0}, recycle[2] = {0}, reset[2] = {0}, batches[2] = {0};
    commands_costs(lease, recycle, reset, batches);
    uint64_t publish = atomic_load_explicit(&return_publish_ns, memory_order_relaxed);
    uint64_t publications = atomic_load_explicit(&return_publications, memory_order_relaxed);
    LOGV("recorder lease overhead ns/frame walking/workers: acquire %.0f/%.0f return %.0f/%.0f cold maintenance %.0f/%.0f; background publication %.0f; slot publications/owner batches %.2f/%.2f; walking slab prune %.0f",
        (lease[0] - previous_lease[0]) / 300.0, (lease[1] - previous_lease[1]) / 300.0,
        (recycle[0] - previous_return[0]) / 300.0, (recycle[1] - previous_return[1]) / 300.0,
        (reset[0] - previous_reset[0]) / 300.0, (reset[1] - previous_reset[1]) / 300.0,
        (publish - previous_publish) / 300.0, (publications - previous_publications) / 300.0,
        (batches[0] + batches[1] - previous_batches[0] - previous_batches[1]) / 300.0,
        (storage_trim_ns - previous_trim) / 300.0);
    memcpy(previous_lease, lease, sizeof lease); memcpy(previous_return, recycle, sizeof recycle);
    memcpy(previous_reset, reset, sizeof reset); memcpy(previous_batches, batches, sizeof batches);
    previous_publish = publish; previous_publications = publications; previous_trim = storage_trim_ns;
    LOGV("recorder background assembly/frame: slots %.2f worker join %.3f ms (not walking wait)", background_slots / 300.0, background_wait_ns / 3e8);
    LOGV("recorder scheduling/frame: jobs %.1f ready-delay/service %.3f/%.3f ms (max %.3f/%.3f); waited jobs/draws %.1f/%.1f max chunk %llu waited-job resets %.3f ms",
        jobs_serviced / 300.0, ready_delay_ns / 3e8, service_ns / 3e8, max_ready_delay_ns / 1e6, max_service_ns / 1e6,
        join_jobs / 300.0, join_draws / 300.0, (unsigned long long)max_join_draws, join_reset_ns / 3e8);
    LOGV("recorder waited passes/frame %.2f, contained draws avg/max %.1f/%llu (not remaining draw instructions)",
        join_passes / 300.0, join_passes ? (double)join_pass_draws / join_passes : 0, (unsigned long long)max_join_pass_draws);
    LOGV("recorder submit guards/frame: shards %.1f projected VA ranges %.1f unique units %.1f; prep/merge/service/join/critical %.3f/%.3f/%.3f/%.3f/%.3f ms (prep overlaps recording; service is summed worker time)",
        guard_jobs / 300.0, guard_intents / 300.0, guard_units / 300.0, guard_prep_ns / 3e8,
        guard_merge_ns / 3e8, guard_service_ns / 3e8, guard_wait_ns / 3e8, guard_critical_ns / 3e8);
    { static uint64_t previous[4]; uint64_t now[4] = {rec_wakes_walker, rec_wakes_chain, rec_spin_hits, rec_parks};
      LOGV("recorder wakes/frame: walker %.2f worker-chained %.2f, polled hits %.2f, parks %.2f (TOTK_VK_REC_WAKE_BATCH=%d)",
          (now[0] - previous[0]) / 300.0, (now[1] - previous[1]) / 300.0, (now[2] - previous[2]) / 300.0,
          (now[3] - previous[3]) / 300.0, rec_wake_batch());
      memcpy(previous, now, sizeof now); }
    memset(busy_ns, 0, sizeof busy_ns); worker_reset_ns = 0;
    ready_delay_ns = service_ns = max_ready_delay_ns = max_service_ns = jobs_serviced = 0;
    guard_jobs = guard_intents = guard_units = guard_prep_ns = guard_merge_ns = guard_service_ns = guard_wait_ns = guard_critical_ns = 0;
    background_wait_ns = background_slots = execute_ns = 0;
    join_jobs = join_draws = join_reset_ns = max_join_draws = 0;
    join_passes = join_pass_draws = max_join_pass_draws = 0;
    pthread_mutex_unlock(&rec_mu);
#ifdef TOTK_GAME_MKW
    uint64_t p8_parallel = chunks_parallel;   /* P8 R2: this window's parallel chunks, for [rec-p8] below */
#endif
    walk_ns = wait_ns = walk_wait_mark = chunks_parallel = chunks_inline = passes_parallel = passes_inline = 0;
    inline_ns = reset_ns = job_ns = 0;
#ifdef TOTK_GAME_MKW
    rv_log(frame);   /* P6 Q1: [rec-q1], [rec-verify]; P6 C9: [rec-c9-verify] */
    c9_log(frame);   /* P6 C9: [rec-c9] (the worker side) */
    vk_draw_c9_report(frame);   /* P6 C9: [rec-c9] walker, [rec-bind] (vk_draw.c) */
    if (p8_preset || p8_tail_draws) {   /* P8 R1 / R2 */
        static uint64_t previous[12];
        uint64_t now[12] = {atomic_load(&p8_prereset_ctx), atomic_load(&p8_prereset_ns), atomic_load(&p8_prepared_jobs),
                            atomic_load(&p8_job_resets), p8_tail_chunks, p8_subs_counted, atomic_load(&p8_refused),
                            atomic_load(&p8_skipped_tail), p8_end_exact, p8_end_left, p8_end_left_draws, p8_parked};
        uint64_t d[13]; for (int i = 0; i < 12; i++) d[i] = now[i] - previous[i];
        d[12] = p8_parallel;
        LOGV("[rec-p8] frame %llu, per frame: pre-resets %.2f contexts (%.3f ms on the workers), jobs that found their context pre-reset %.2f, "
             "context resets inside a job %.2f, refused by the retirement check %.2f (must be 0), parks without a pre-reset in a last stretch %.2f; "
             "tail chunks %.2f of %.2f parallel chunks (largest tail chunk so far %llu draws); game submissions with a draw count %.2f: "
             "ended at 0 %.2f, ended with draws left %.2f (%.1f draws each), walks that stopped at a wait %.2f "
             "(TOTK_VK_REC_PRERESET=%d TOTK_VK_REC_TAIL_DRAWS=%u, threshold %u)", (unsigned long long)frame,
             d[0] / 300.0, d[1] / 3e8, d[2] / 300.0, d[3] / 300.0, d[6] / 300.0, d[7] / 300.0,
             d[4] / 300.0, d[12] / 300.0, (unsigned long long)p8_tail_max, d[5] / 300.0, d[8] / 300.0, d[9] / 300.0,
             d[9] ? (double)d[10] / d[9] : 0.0, d[11] / 300.0, p8_preset, p8_tail_draws, p8_threshold());
        memcpy(previous, now, sizeof previous);
    }
    if (vk_rec_profile_on) {   /* P8 M1 (3.3 item 5) */
        uint64_t w[M1W_N], timed = atomic_exchange(&m1w_draws, 0);
        for (unsigned k = 0; k < M1W_N; k++) w[k] = atomic_exchange(&m1w_totals[k], 0);
        LOGV("[rec-m1] frame %llu, recording workers ms/frame (summed; 1 draw in 8 timed, x8): begin %.3f, pipeline+dynamic %.3f, sets %.3f, "
             "push %.3f (of it the push lock wait %.3f; C9 resolution inside sets/push %.3f), vertex %.3f, index+draw %.3f, end %.3f; timed draws %.1f/frame",
             (unsigned long long)frame, w[M1W_BEGIN] / 3e8, w[M1W_PIPE] / 3e8, w[M1W_SETS] / 3e8, w[M1W_PUSH] / 3e8, w[M1W_PUSHLOCK] / 3e8,
             w[M1W_C9] / 3e8, w[M1W_VERTEX] / 3e8, w[M1W_DRAW] / 3e8, w[M1W_END] / 3e8, timed / 300.0);
    }
#endif
    memo_miss_log(0); memo_miss_log(1);
    LOGV("recorder memo recovered/frame: unrelated uniform %.1f unused binding %.1f unchanged program signature %.1f",
        memo_saved[VK_REC_M_UNIFORM] / 300.0, memo_saved[VK_REC_M_BINDING] / 300.0, memo_saved[VK_REC_M_SIGNATURE] / 300.0);
    memset(memo_saved, 0, sizeof memo_saved);
}
#ifdef TOTK_GAME_MKW
/* TOTK_OHOS_FLASH_DUMP (vk_draw.c vk_flash_dump.inc): the chunks of draws handed to the recorder threads and the ones the
   walker recorded inline (dispatch_building), since the last 300-frame report (which sets both to 0). Walker only. */
void vk_record_chunk_counts(uint64_t out[2]) { out[0] = chunks_parallel; out[1] = chunks_inline; }
#endif
