/* Shared memory spill, abi 1 (docs/design/P2-spill.md 5.3.8, docs/design/P2-spill-impl.md 4.5): the pure parts the
   runtime (vk_spill.inc, vk_shader.c) and the offline checks (tools/mesh_selftest/spill_chunk_test.c, csrun2.c) share.
   No Vulkan, no allocation, no globals.

   abi 1, the translator's half (Swap2-Native's SharedSpillInfo, ported by prepare_xlate_ns2.py): a compute kernel whose
   shared memory is over the request's smem_max keeps its main shared array in a storage buffer instead (binding kind
   VK_SPILL_KIND, .vk line "spill <slice> <left> <abi>"). With W = slice / 4 words a workgroup:
     S    = max(1, ArrayLength(buffer) / W)                        the slices the bound range holds
     lin  = (wg.z * N.y + wg.y) * N.x + wg.x   (32-bit, wrapping) wg: WorkgroupId (with vkCmdDispatchBase's base),
                                                                    N: NumWorkgroups (the counts of this dispatch command)
     base = (lin % S) * W                                           the workgroup's slice
   The runtime's half: bind [0, K * slice) at offset 0, so S = K for every kernel; split a direct dispatch so that in each
   command the workgroups' lin are one run of consecutive numbers no longer than K (distinct modulo K: no two workgroups
   of one command share a slice); a full barrier between the commands (the next one reuses the slices) and around the
   dispatch (vk_draw.c dispatch_bound). An indirect dispatch is one command: the slices are shared modulo K by groups K
   apart, which is exact only while no two of them run at once (nxnative's assumption).
   lin is computed with the command's own N, not the grid's, so it can be larger than the grid's workgroup count: up to
   about (Y + Z) * K + X in a command of rule 3 below, (Z + Y) * K in rule 2, Z * K in rule 1. With every count at most
   65,535 (Maleoon's maxComputeWorkGroupCount, Vulkan's minimum) and K <= VK_SPILL_SLICES_MAX that stays under 2^32, so
   the 32-bit lin never wraps inside a split command (spill_chunk_test.c checks the largest ones). Only a dispatch run
   whole (an indirect one, or one over the command limit) can wrap, past 2^32 workgroups, where the modulo is already
   nxnative's approximation. */
#ifndef VK_SPILL_H
#define VK_SPILL_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_SPILL_KIND 25            /* vk_int.h RB_SPILL (static-asserted there); ns2_request.py, drv_reads_mkw.py */
#define VK_SPILL_ABI 1
#define VK_SPILL_SLICES_DEFAULT 512 /* Ncap: TOTK_OHOS_SPILL_SLICES (nxnative DMSH_TG_GROUPS) */
#define VK_SPILL_SLICES_MAX 32768   /* K's ceiling: a split command's 32-bit lin never wraps (above) */
#define VK_SPILL_CHUNK_MAX_DEFAULT 256   /* TOTK_OHOS_SPILL_CHUNK_MAX: more commands than this and the dispatch runs whole, modulo K */

/* The slices one kernel is bound with: Ncap, fewer when Ncap slices pass max_range (the device's maxStorageBufferRange,
   or the slice buffer's size: vk_spill.inc), never more than VK_SPILL_SLICES_MAX; never 0. */
static inline uint32_t vk_spill_slices(uint32_t ncap, uint32_t slice, uint64_t max_range) {
    uint64_t k = ncap ? ncap : 1;
    if (k > VK_SPILL_SLICES_MAX) k = VK_SPILL_SLICES_MAX;
    if (slice && max_range / slice < k) k = max_range / slice;
    return k ? (uint32_t)k : 1u;
}

/* The workgroup's linear number as the translated kernel computes it (32-bit arithmetic, as SPIR-V's OpIMul / OpIAdd). */
static inline uint32_t vk_spill_lin(const uint32_t wg[3], const uint32_t n[3]) {
    return (wg[2] * n[1] + wg[1]) * n[0] + wg[0];
}

/* The commands of a direct dispatch of grid X x Y x Z with K slices (P2-spill.md 5.3.8):
     X*Y*Z <= K   one command, the whole grid
     1. X*Y <= K  along z: cz = K / (X*Y) layers a command           ceil(Z / cz) commands
     2. X <= K    each layer z along y: cy = K / X rows a command    Z * ceil(Y / cy)
     3. else      each row (y, z) along x: K workgroups a command    Y * Z * ceil(X / K)
   In a command, N is its own counts, so lin covers [z0*X*Y, (z0+cz)*X*Y), [(z*cy+y0)*X, (z*cy+y0+cy)*X) or
   [(z+y)*cx+x0, (z+y)*cx+x0+cx): one run no longer than K. A grid with a zero count is one command (it runs nothing). */
typedef struct { uint32_t base[3], count[3]; } vk_spill_cmd;

static inline uint64_t vk_spill_ceil(uint64_t a, uint64_t b) { return (a + b - 1) / b; }

static inline uint64_t vk_spill_commands(uint32_t X, uint32_t Y, uint32_t Z, uint32_t K) {
    if (!K) K = 1;
    uint64_t xy = (uint64_t)X * Y;
    if (!X || !Y || !Z || (xy <= K && Z <= K / xy)) return 1;
    if (xy <= K) return vk_spill_ceil(Z, K / xy);
    if (X <= K) return (uint64_t)Z * vk_spill_ceil(Y, K / X);
    return (uint64_t)Y * Z * vk_spill_ceil(X, K);
}

/* The i-th command (0 <= i < vk_spill_commands) of the same split. */
static inline void vk_spill_command(uint32_t X, uint32_t Y, uint32_t Z, uint32_t K, uint64_t i, vk_spill_cmd *c) {
    if (!K) K = 1;
    uint64_t xy = (uint64_t)X * Y;
    memset(c, 0, sizeof *c);
    if (!X || !Y || !Z || (xy <= K && Z <= K / xy)) { c->count[0] = X; c->count[1] = Y; c->count[2] = Z; return; }
    if (xy <= K) {
        uint32_t cz = (uint32_t)(K / xy), z0 = (uint32_t)(i * cz);
        c->base[2] = z0; c->count[0] = X; c->count[1] = Y; c->count[2] = Z - z0 < cz ? Z - z0 : cz;
    } else if (X <= K) {
        uint32_t cy = K / X; uint64_t per = vk_spill_ceil(Y, cy);
        uint32_t z = (uint32_t)(i / per), y0 = (uint32_t)(i % per * cy);
        c->base[1] = y0; c->base[2] = z; c->count[0] = X; c->count[1] = Y - y0 < cy ? Y - y0 : cy; c->count[2] = 1;
    } else {
        uint64_t per = vk_spill_ceil(X, K), row = i / per;
        uint32_t x0 = (uint32_t)(i % per * K);
        c->base[0] = x0; c->base[1] = (uint32_t)(row % Y); c->base[2] = (uint32_t)(row / Y);
        c->count[0] = X - x0 < K ? X - x0 : K; c->count[1] = 1; c->count[2] = 1;
    }
}

/* What a direct dispatch records: dispatch(base, count) for each command and barrier() between two of them. Returns the
   commands recorded; 0 when there would be more than chunk_max (nothing recorded: the caller dispatches the grid whole,
   modulo K, as an indirect dispatch is). */
typedef struct {
    void (*dispatch)(void *ctx, const uint32_t base[3], const uint32_t count[3]);
    void (*barrier)(void *ctx);
} vk_spill_ops;

static inline uint64_t vk_spill_run_direct(const uint32_t grid[3], uint32_t K, uint64_t chunk_max, const vk_spill_ops *ops, void *ctx) {
    uint64_t n = vk_spill_commands(grid[0], grid[1], grid[2], K);
    if (n > chunk_max && n > 1) return 0;
    for (uint64_t i = 0; i < n; i++) {
        vk_spill_cmd c; vk_spill_command(grid[0], grid[1], grid[2], K, i, &c);
        if (i) ops->barrier(ctx);
        ops->dispatch(ctx, c.base, c.count);
    }
    return n;
}

/* ---------- the reflection's side (.vk lines; vk_shader.c shader_load_k feeds every line) ---------- */
typedef struct {
    int stage;              /* "stage" line, -1 before one */
    int mesh;               /* a "mesh" line: a wrapped task / mesh kernel */
    int spill_lines;        /* "spill" lines */
    uint32_t slice, left, abi;   /* the spill line's numbers */
    int spill_bad;          /* a spill line that is not three unsigned numbers */
    int nkind;              /* "b" lines of kind VK_SPILL_KIND */
    int kind_bad;           /* one of them is not a single writable storage buffer */
    int max_kind;           /* the largest kind of any "b" line */
} vk_spill_refl;

static inline void vk_spill_refl_init(vk_spill_refl *r) { memset(r, 0, sizeof *r); r->stage = -1; }

static inline int vk_spill_u32(const char **p, uint32_t *out) {   /* one unsigned decimal number and the spaces after it */
    const char *s = *p; while (*s == ' ') s++;
    if (*s < '0' || *s > '9') return 0;
    char *end; unsigned long long v = strtoull(s, &end, 10);
    if (v > 0xffffffffull) return 0;
    *out = (uint32_t)v; while (*end == ' ' || *end == '\r') end++; *p = end; return 1;
}

static inline void vk_spill_line(const char *line, vk_spill_refl *r) {
    if (!strncmp(line, "stage ", 6)) r->stage = atoi(line + 6);
    else if (!strncmp(line, "mesh ", 5)) r->mesh = 1;
    else if (!strncmp(line, "spill ", 6)) {
        const char *p = line + 6; uint32_t v[3];
        r->spill_lines++;
        if (vk_spill_u32(&p, &v[0]) && vk_spill_u32(&p, &v[1]) && vk_spill_u32(&p, &v[2]) && !*p) { r->slice = v[0]; r->left = v[1]; r->abi = v[2]; }
        else r->spill_bad = 1;
    } else if (line[0] == 'b' && line[1] == ' ') {   /* b binding count dtype kind reg sreg off rw target int [extent] (vk_shader.c) */
        int bnd, cnt, dt, kind, reg, sreg, off, rw, tgt, isint;
        if (sscanf(line + 2, "%d %d %d %d %d %d %d %d %d %d", &bnd, &cnt, &dt, &kind, &reg, &sreg, &off, &rw, &tgt, &isint) < 10) return;
        if (kind > r->max_kind) r->max_kind = kind;
        if (kind == VK_SPILL_KIND) { r->nkind++; if (dt != 7 /* VK_DESCRIPTOR_TYPE_STORAGE_BUFFER */ || cnt != 1 || rw != 1) r->kind_bad = 1; }
    }
}

/* ---------- T4: a spilled kernel's workgroup barriers (P2-spill-impl.md 9; tools/barrier_exit.py) ----------
   Maleoon waits at a workgroup barrier for invocations that have returned (device lost). A spilled kernel with an
   OpControlBarrier runs only when the seed step checked it and said so with OpModuleProcessed "barrier_exit 1 rewritten"
   (an early return ahead of a nested barrier made a live flag: every invocation reaches the barrier equally often) or
   "barrier_exit 1 uniform" (every barrier reached by the whole workgroup as it is). vk_spill_bexit_take reads the marker
   and takes it out of the module (the driver never sees it; nothing else changes), and says whether the module has a
   barrier; vk_spill_barrier_state combines it with vk_shader.c's own analysis (spirv_barrier_safe_returns). */
enum { VK_SPILL_BEXIT_NONE, VK_SPILL_BEXIT_REWRITTEN, VK_SPILL_BEXIT_UNIFORM, VK_SPILL_BEXIT_OTHER };
#define VK_SPILL_BEXIT_MARK "barrier_exit "   /* + "1 rewritten" | "1 uniform" (barrier_exit.py MARK) */

static inline int vk_spill_bexit_take(uint32_t *w, size_t *pnw, int *barriers) {
    size_t nw = *pnw, at = 0, len = 0; int mark = VK_SPILL_BEXIT_NONE, marks = 0, head = 1;
    *barriers = 0;
    if (nw < 5 || w[0] != 0x07230203u) { *barriers = 1; return VK_SPILL_BEXIT_NONE; }
    for (size_t i = 5; i < nw; ) {
        uint32_t op = w[i] & 0xffffu, n = w[i] >> 16;
        if (!n || n > nw - i) { *barriers = 1; return VK_SPILL_BEXIT_NONE; }   /* malformed: as unchecked */
        if (op == 54) head = 0;                                                  /* OpFunction: past the debug section */
        if (op == 224) *barriers = 1;                                            /* OpControlBarrier */
        if (head && op == 330 && n >= 2) {                                       /* OpModuleProcessed "..." */
            const char *s = (const char *)(w + i + 1); size_t max = (size_t)(n - 1) * 4, sl = 0;
            while (sl < max && s[sl]) sl++;
            const size_t ml = sizeof VK_SPILL_BEXIT_MARK - 1;
            if (sl < max && sl >= ml && !memcmp(s, VK_SPILL_BEXIT_MARK, ml)) {
                marks++; at = i; len = n;
                mark = !strcmp(s + ml, "1 rewritten") ? VK_SPILL_BEXIT_REWRITTEN : !strcmp(s + ml, "1 uniform") ? VK_SPILL_BEXIT_UNIFORM : VK_SPILL_BEXIT_OTHER;
            }
        }
        i += n;
    }
    if (marks > 1) return VK_SPILL_BEXIT_OTHER;   /* left as they are: not a marker this runtime trusts */
    if (marks) { memmove(w + at, w + at + len, (nw - at - len) * 4); *pnw = nw - len; }
    return mark;
}

/* sh->spill_barrier of a spilled kernel with a barrier; fixed: spirv_barrier_safe_returns (-1 an early return ahead of
   a nested barrier, 1 / 2 the runtime rewrote a top-level one, 0 nothing to do) */
enum { VK_SPILL_BARRIER_NONE, VK_SPILL_BARRIER_REWRITTEN, VK_SPILL_BARRIER_UNIFORM, VK_SPILL_BARRIER_NESTED, VK_SPILL_BARRIER_UNVERIFIED };
static inline int vk_spill_barrier_state(int mark, int fixed) {
    if (fixed < 0) return VK_SPILL_BARRIER_NESTED;          /* whatever a marker says */
    if (fixed > 0) return VK_SPILL_BARRIER_UNVERIFIED;      /* the runtime's own rewrite: never checked offline */
    return mark == VK_SPILL_BEXIT_REWRITTEN ? VK_SPILL_BARRIER_REWRITTEN : mark == VK_SPILL_BEXIT_UNIFORM ? VK_SPILL_BARRIER_UNIFORM
         : VK_SPILL_BARRIER_UNVERIFIED;
}
/* 1: dispatch it. bexit_run: TOTK_OHOS_SPILL_BEXIT is not "skip" (the kill switch of the rewritten kernels); nested_run:
   TOTK_OHOS_SPILL_NESTED_BARRIER=run (the unchecked ones, which may hang Maleoon) */
static inline int vk_spill_barrier_runs(int state, int bexit_run, int nested_run) {
    if (state == VK_SPILL_BARRIER_NONE || state == VK_SPILL_BARRIER_UNIFORM) return 1;
    if (state == VK_SPILL_BARRIER_REWRITTEN) return bexit_run;
    return nested_run;
}
static inline const char *vk_spill_barrier_name(int state) {
    static const char *const n[] = {"no barrier", "rewritten offline (barrier_exit)", "uniform as it is (checked offline)",
                                    "a barrier nested after an early return", "a barrier not checked offline (no barrier_exit marker)"};
    return state >= 0 && state <= VK_SPILL_BARRIER_UNVERIFIED ? n[state] : "?";
}

/* 1: the shader may be loaded (with or without a spill); 0: refused, why says so (P2-spill.md 5.3.8 "failure policy"). */
static inline int vk_spill_check(const vk_spill_refl *r, char *why, size_t n) {
    if (r->max_kind > VK_SPILL_KIND) { snprintf(why, n, "binding kind %d is newer than this runtime (the last it knows is %d)", r->max_kind, VK_SPILL_KIND); return 0; }
    if (!r->spill_lines && !r->nkind) return 1;
    if (r->spill_lines != 1 || r->nkind != 1) { snprintf(why, n, "%d spill line(s) and %d spill binding(s): they come in one pair", r->spill_lines, r->nkind); return 0; }
    if (r->spill_bad) { snprintf(why, n, "spill line is not \"spill <slice> <left> <abi>\""); return 0; }
    if (r->abi != VK_SPILL_ABI) { snprintf(why, n, "spill abi %u (this runtime knows %d)", r->abi, VK_SPILL_ABI); return 0; }
    if (r->stage != 5) { snprintf(why, n, "spill line in a stage %d shader (compute only)", r->stage); return 0; }
    if (r->mesh) { snprintf(why, n, "spill line in a wrapped task / mesh kernel"); return 0; }
    if (!r->slice || r->slice % 4) { snprintf(why, n, "spill slice of %u bytes", r->slice); return 0; }
    if (r->kind_bad) { snprintf(why, n, "spill binding is not one writable storage buffer"); return 0; }
    return 1;
}
#endif
