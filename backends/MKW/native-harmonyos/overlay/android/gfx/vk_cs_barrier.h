/* Mario Kart World, P10 2.1 and 2.5 (docs/design/P10-gpu-cost-2026-12-01.md 1.6, 2.1, 2.5, 6.3): TOTK_OHOS_CS_BARRIER,
   the full barriers around compute dispatches (vk_barrier_all: ALL_COMMANDS -> ALL_COMMANDS, MEMORY_WRITE ->
   MEMORY_READ | MEMORY_WRITE). Read once at device creation (nvn_vk.c vk_cs_barrier_install). Unset, empty or anything
   else: off, nothing below runs and every vk_barrier_all records its barrier (today's behaviour).

   Today vk_draw.c dispatch_bound records vk_barrier_all before binding a game dispatch and again after it, so two
   dispatches in a row have two identical full barriers between them with nothing in between: a race frame has about 270
   dispatches (233 shorter than 0.05 ms) and 290 gaps that hold only barriers (2026-12-02 pass profile, lag 1).

   dedupe  A full barrier is not recorded when the last command that matters in the same command buffer is the same full
           barrier recorded here (last below). Two such barriers with no command between them are one barrier, so nothing
           changes but the second barrier's own cost.
   nvn     dedupe, and the full barrier after a game dispatch is owed instead of recorded (pending below). Whatever is
           recorded next into that command buffer records it first, as before, with three exceptions that leave it owed:
           the next game dispatch's own barrier before its binding (merged: one barrier stands for both), the commands
           below that do not take part in synchronization, and the pass profiler's timestamps. When the next game
           dispatch is reached with the barrier still owed (vk_csb_gate, just before vkCmdDispatch), the barrier is
           dropped unless one of the backend's reasons holds, and the two dispatches may overlap: NVN orders dispatches
           only where the game says so (nvnCommandBufferBarrier, kept: the walker records the owed barrier as soon as it
           meets the game's OP_BARRIER, vk_csb_op). Mesh and task kernels, copies, passes, spill dispatches: unchanged.

   nvn and the hazards of our own translation, which the game cannot know about:
     - spill slices (vk_spill.inc: one buffer for every spill kernel), frame generation's extraction, the GPU profiler's
       scopes, a pass dump frame: such a dispatch keeps both barriers (vk_draw.c csb_dispatch_needs);
     - an indirect dispatch's argument copy (into its own driver block), uniform updates made on the GPU (nvn_vk.c
       update_ub, ub_flush), lag captures, sparse zero pages, the mesh path's control blocks, kernels and feedback copies,
       uploads, readbacks, presents: commands recorded into the command buffer, so the owed barrier is recorded before
       them (vk_csb_touch) and their own barriers stay;
     - not hazards: uniform snapshots, the generated driver blocks and the memory pool table (host writes into the
       submission's transient memory before it is submitted; an indirect dispatch's block is its own: vk_draw.c
       generated_desc), descriptor writes (host, before the submission), the global-memory write log (written, never
       read: nvn_vk.c GMEM_LOG_BYTES), the bindless usage bitmap (AtomicOr in the translator, read on the CPU after the
       fence);
     - the game's ops that order work without an NVN barrier: events and counters (another logical queue may wait for
       them, hle_nvn.c), copies, fills, clears, draws, conditional rendering, transform feedback: the walker records the
       owed barrier before them (vk_csb_op, vk_csb_op_kind); a game submission ends with vkEndCommandBuffer
       (mtl_sub_commit's slot_submit), and the gate also keeps it when the game submission changed.

   What "the last command that matters" means. Every command-recording entry point of the backend's device table
   (vk_int.h VK_DEVICE_FUNCS) and of the sparse backend's own table (vk_sparse.c K, through nvn_vk.c's
   sparse_backend_init) is wrapped while the switch is set (nvn_vk.c), except the state commands that are no part of
   any synchronization scope: binding pipelines, descriptor sets (also pushed ones), vertex and index buffers, push
   constants and dynamic state (the Vulkan spec's synchronization scopes hold action, transfer and synchronization
   commands; state is captured when it is recorded). The wrapper runs vk_csb_touch before the real call, on any thread:
       - the command buffer owes a barrier (nvn): it is recorded first, kept for a backend reason (commands);
       - it is the command buffer of last: last is cleared.
   vkBeginCommandBuffer and vkResetCommandBuffer forget both for that command buffer (vk_csb_reset: a new recording;
   handles are reused after vkFreeCommandBuffers and pool resets, and recording always begins with vkBeginCommandBuffer);
   vkEndCommandBuffer records an owed barrier first (vk_csb_end: a barrier at the end of a command buffer still orders
   the next ones in submission order).
   vkCmdWriteTimestamp2 is wrapped like any command (the game's counters, GPU time, the profiler of vk_gpuprof.c) except
   the pass profile's own timestamps (vk_draw.c pp_ts, TOTK_VK_PASS_PROFILE), which call the real entry point: a
   timestamp's first scope is every earlier command by itself and its second scope only its own query write, so a
   barrier after it adds nothing a later command can observe; the profile's "barriers only" gaps then show the saving.

   Threads. last and pending are one command buffer each, atomics read on every wrapped call. A command buffer is
   recorded by one thread at a time and handed between threads with synchronization (Vulkan's external
   synchronization), so a thread recording into cb sees last == cb or a newer value (coherence), and only a thread
   that holds cb clears last == cb or takes pending == cb (vk_csb_take, a compare-and-swap). A barrier recorded into
   another command buffer meanwhile moves last away: that only loses a dedupe. Only the walking thread makes a barrier
   owed (vk_csb_post); a second caller finds the slot taken and records at once. pending_sub is read only by the owner
   of the slot, before it gives the slot up (acq_rel on the slot orders it against the next owner's write).

   Counters (vk_csb_report_line, nvn_vk.c's [cs-barrier] line every 300 presents): requests are every vk_barrier_all and
   the dispatch path's two barriers; recorded + duplicates + dropped + discarded = requests. An owed barrier ends as dropped
   (no game barrier), kept for a game barrier, or kept for a backend reason (by why); "discarded": its command buffer
   was begun again or reset without vkEndCommandBuffer (0 expected).

   No Vulkan and no runtime state here: nvn_vk.c owns the one vk_csb and the record callback (vk_barrier_all's barrier);
   tools/sparse_selftest/t_cs_barrier.c (T21) runs this file against a model of command streams. */
#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { VK_CSB_OFF = 0, VK_CSB_DEDUPE = 1, VK_CSB_NVN = 2 };
/* TOTK_OHOS_CS_BARRIER: "dedupe" or "nvn" exactly; unset, empty or anything else off. */
static inline int vk_csb_switch(const char *e) {
    if (!e) return VK_CSB_OFF;
    if (!strcmp(e, "dedupe")) return VK_CSB_DEDUPE;
    if (!strcmp(e, "nvn")) return VK_CSB_NVN;
    return VK_CSB_OFF;
}
static inline const char *vk_csb_mode_name(int mode) { return mode == VK_CSB_NVN ? "nvn" : mode == VK_CSB_DEDUPE ? "dedupe" : "off"; }

/* Why an owed barrier was recorded (kept for a backend reason). */
enum {
    VK_CSB_WHY_CMD,        /* a command was recorded into its command buffer (a copy, an update, a pass, a mesh kernel, an indirect dispatch's argument copy, a query, another barrier ...) */
    VK_CSB_WHY_CALL,       /* vk_barrier_all from another path (a pass begins or ends, a uniform update, a mesh run, the movie / NDSR blits ...) */
    VK_CSB_WHY_OP,         /* the walker met a game op that is not pure state (events, counters, copies, draws ...: vk_csb_op_kind) */
    VK_CSB_WHY_SUBMIT,     /* the next dispatch is in a later game submission */
    VK_CSB_WHY_DISPATCH,   /* the next dispatch needs it: spill slices, frame generation's extraction, the GPU profiler's scopes */
    VK_CSB_WHY_END,        /* its command buffer ended (vkEndCommandBuffer) */
    VK_CSB_WHY_N
};
enum {
    VK_CSB_N_RECORDED, VK_CSB_N_DUP, VK_CSB_N_NOGAME, VK_CSB_N_GAME, VK_CSB_N_BACKEND, VK_CSB_N_DISCARDED,
    VK_CSB_N_WHY,                              /* + why: the backend keeps by reason */
    VK_CSB_N_ = VK_CSB_N_WHY + VK_CSB_WHY_N
};

typedef struct vk_csb {
    int mode;                                  /* VK_CSB_*: set once before anything is recorded */
    void (*record)(void *ctx, uintptr_t cb);   /* records one full barrier into cb (through the wrapped entry point) */
    void *ctx;
    _Atomic uintptr_t last;      /* a command buffer whose last command that matters is a full barrier recorded here; 0 none */
    _Atomic uintptr_t pending;   /* nvn: the command buffer that owes the full barrier after a game dispatch; 0 none */
    _Atomic uint64_t pending_sub;   /* the game submission of that dispatch (written by whoever made it owed, after that) */
    _Atomic uint64_t n[VK_CSB_N_];
} vk_csb;

static inline void vk_csb_add(vk_csb *s, int k) { atomic_fetch_add_explicit(&s->n[k], 1, memory_order_relaxed); }
static inline uintptr_t vk_csb_load(_Atomic uintptr_t *p) { return atomic_load_explicit(p, memory_order_relaxed); }
/* 1: cb owed the barrier and this caller took it over (it records it or drops it). */
static inline int vk_csb_take(vk_csb *s, uintptr_t cb) {
    uintptr_t want = cb;   /* acq_rel: what the owner did before (pending_sub) is before what the next owner does after */
    return cb && atomic_compare_exchange_strong_explicit(&s->pending, &want, 0, memory_order_acq_rel, memory_order_relaxed);
}
/* Records one full barrier into cb; it is then the last command of cb that matters. */
static inline void vk_csb_record(vk_csb *s, uintptr_t cb) {
    s->record(s->ctx, cb);   /* the wrapped vkCmdPipelineBarrier2: its vk_csb_touch clears last (pending is not cb any more) */
    atomic_store_explicit(&s->last, cb, memory_order_relaxed);
    vk_csb_add(s, VK_CSB_N_RECORDED);
}
/* The barrier cb owes is recorded now: game 1 for the game's barrier, else a backend reason why. 1: it was owed. */
static inline int vk_csb_keep(vk_csb *s, uintptr_t cb, int game, int why) {
    if (!vk_csb_take(s, cb)) return 0;
    vk_csb_record(s, cb);
    if (game) vk_csb_add(s, VK_CSB_N_GAME);
    else { vk_csb_add(s, VK_CSB_N_BACKEND); vk_csb_add(s, VK_CSB_N_WHY + (why >= 0 && why < VK_CSB_WHY_N ? why : VK_CSB_WHY_CMD)); }
    return 1;
}

/* The wrappers of the commands that matter: before the real call, on the thread that records into cb. */
static inline void vk_csb_touch(vk_csb *s, uintptr_t cb) {
    if (vk_csb_load(&s->pending) == cb) vk_csb_keep(s, cb, 0, VK_CSB_WHY_CMD);
    if (vk_csb_load(&s->last) == cb) atomic_store_explicit(&s->last, 0, memory_order_relaxed);
}
/* vkBeginCommandBuffer, vkResetCommandBuffer: a new recording of cb. */
static inline void vk_csb_reset(vk_csb *s, uintptr_t cb) {
    if (vk_csb_take(s, cb)) vk_csb_add(s, VK_CSB_N_DISCARDED);
    if (vk_csb_load(&s->last) == cb) atomic_store_explicit(&s->last, 0, memory_order_relaxed);
}
/* vkEndCommandBuffer: an owed barrier is recorded before the end. */
static inline void vk_csb_end(vk_csb *s, uintptr_t cb) {
    vk_csb_keep(s, cb, 0, VK_CSB_WHY_END);
    if (vk_csb_load(&s->last) == cb) atomic_store_explicit(&s->last, 0, memory_order_relaxed);
}

/* vk_barrier_all(cb), any caller. Afterwards the last command of cb that matters is a full barrier, in every mode. */
static inline void vk_csb_full(vk_csb *s, uintptr_t cb) {
    if (s->mode == VK_CSB_NVN && vk_csb_load(&s->pending) == cb && vk_csb_keep(s, cb, 0, VK_CSB_WHY_CALL)) { vk_csb_add(s, VK_CSB_N_DUP); return; }
    if (vk_csb_load(&s->last) == cb) { vk_csb_add(s, VK_CSB_N_DUP); return; }
    vk_csb_record(s, cb);
}
/* dispatch_bound's barrier before binding a game dispatch. nvn: when cb still owes the previous dispatch's barrier, that
   one stands for this one too and stays owed (only binds follow until vk_csb_gate, or whatever records it first). */
static inline void vk_csb_pre(vk_csb *s, uintptr_t cb) {
    if (s->mode == VK_CSB_NVN && vk_csb_load(&s->pending) == cb) { vk_csb_add(s, VK_CSB_N_DUP); return; }
    vk_csb_full(s, cb);
}
/* nvn, just before a game dispatch's vkCmdDispatch[Indirect] (after its binds, its argument copy, its uniform flushes):
   why >= 0 is a reason of this dispatch to keep an owed barrier (VK_CSB_WHY_DISPATCH); sub is its game submission. An
   owed barrier still there is recorded for that reason or a change of game submission, else dropped. */
static inline void vk_csb_gate(vk_csb *s, uintptr_t cb, int why, uint64_t sub) {
    if (s->mode != VK_CSB_NVN || vk_csb_load(&s->pending) != cb) return;
    if (why < 0 && sub != atomic_load_explicit(&s->pending_sub, memory_order_relaxed)) why = VK_CSB_WHY_SUBMIT;
    if (why >= 0) { vk_csb_keep(s, cb, 0, why); return; }
    if (vk_csb_take(s, cb)) vk_csb_add(s, VK_CSB_N_NOGAME);
}
/* dispatch_bound's barrier after a game dispatch. nvn and deferrable: owed (one owed barrier at a time). */
static inline void vk_csb_post(vk_csb *s, uintptr_t cb, int deferrable, uint64_t sub) {
    if (s->mode == VK_CSB_NVN && deferrable && cb) {
        uintptr_t none = 0;
        if (atomic_compare_exchange_strong_explicit(&s->pending, &none, cb, memory_order_acq_rel, memory_order_relaxed)) {
            atomic_store_explicit(&s->pending_sub, sub, memory_order_relaxed);   /* only this owner reads it, before it gives the slot up */
            return;
        }
    }
    vk_csb_full(s, cb);
}

/* The walker's ops (nvn_vk.c mtl_exec_impl, before each op while a barrier is owed). STATE: binds and other state the
   backend keeps on the CPU until a draw or dispatch reads it, control flow, the game's inline uniform updates (their
   GPU side, when they have one, is recorded: vkCmdUpdateBuffer between full barriers, nvn_vk.c update_ub / ub_flush;
   otherwise they are host copies each binding reads its own of), and the next dispatch itself (vk_csb_gate decides).
   BARRIER: the game's nvnCommandBufferBarrier. OTHER, the default for anything new: events, counters, copies, fills,
   clears, draws, conditional rendering, transform feedback: the owed barrier is recorded before it. Needs nvn_obj.h. */
enum { VK_CSB_OP_STATE, VK_CSB_OP_BARRIER, VK_CSB_OP_OTHER };
#ifdef VK_CSB_OPS
static inline int vk_csb_op_kind(uint32_t op) {
    switch (op) {
        case OP_BEGIN: case OP_JUMP: case OP_CALL: case OP_END:
        case OP_UPDATE_UB:
        case OP_SET_RT: case OP_VIEWPORTS: case OP_SCISSOR: case OP_DEPTH_RANGE:
        case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR: case OP_BIND_VSTREAM: case OP_BIND_VBUF:
        case OP_BIND_UBO: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_SAMP: case OP_BIND_IMG:
        case OP_STENCIL: case OP_POLY_OFFSET: case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: case OP_COPY_STRIDE: case OP_BLEND_COLOR:
        case OP_DEPTH_CLAMP: case OP_RENDER_ENABLE: case OP_RASTER_DISCARD: case OP_ALPHA_REF: case OP_PUSH_CONST:
        case OP_DISPATCH:
            return VK_CSB_OP_STATE;
        case OP_BARRIER:
            return VK_CSB_OP_BARRIER;
        default:
            return VK_CSB_OP_OTHER;
    }
}
#endif
/* The walker, before an op of kind kind, cb its command buffer: a barrier cb owes is recorded before anything else. */
static inline void vk_csb_op(vk_csb *s, uintptr_t cb, int kind) {
    if (kind == VK_CSB_OP_STATE || vk_csb_load(&s->pending) != cb) return;
    vk_csb_keep(s, cb, kind == VK_CSB_OP_BARRIER, VK_CSB_WHY_OP);
}

/* The [cs-barrier] line over the counts since the last one (they are reset), frames presents to frame. */
static inline int vk_csb_report_line(vk_csb *s, char *out, size_t cap, unsigned long long frame, unsigned frames) {
    uint64_t c[VK_CSB_N_];
    for (int i = 0; i < VK_CSB_N_; i++) c[i] = atomic_exchange_explicit(&s->n[i], 0, memory_order_relaxed);
    double f = frames ? (double)frames : 1.0;
    return snprintf(out, cap, "[cs-barrier] mode %s: full barriers recorded %llu, dropped as duplicates %llu, dropped (no game barrier) %llu, "
                    "kept for game barriers %llu, kept for backend reasons %llu (last %u presents to frame %llu; a frame: recorded %.1f, dropped %.1f; "
                    "backend: commands %llu, barrier calls %llu, game ops %llu, submissions %llu, dispatch needs %llu, ends %llu; discarded %llu)",
                    vk_csb_mode_name(s->mode), (unsigned long long)c[VK_CSB_N_RECORDED], (unsigned long long)c[VK_CSB_N_DUP],
                    (unsigned long long)c[VK_CSB_N_NOGAME], (unsigned long long)c[VK_CSB_N_GAME], (unsigned long long)c[VK_CSB_N_BACKEND],
                    frames, frame, c[VK_CSB_N_RECORDED] / f, (c[VK_CSB_N_DUP] + c[VK_CSB_N_NOGAME]) / f,
                    (unsigned long long)c[VK_CSB_N_WHY + VK_CSB_WHY_CMD], (unsigned long long)c[VK_CSB_N_WHY + VK_CSB_WHY_CALL],
                    (unsigned long long)c[VK_CSB_N_WHY + VK_CSB_WHY_OP], (unsigned long long)c[VK_CSB_N_WHY + VK_CSB_WHY_SUBMIT],
                    (unsigned long long)c[VK_CSB_N_WHY + VK_CSB_WHY_DISPATCH], (unsigned long long)c[VK_CSB_N_WHY + VK_CSB_WHY_END],
                    (unsigned long long)c[VK_CSB_N_DISCARDED]);
}
