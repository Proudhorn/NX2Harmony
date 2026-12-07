/* Host test of overlay/android/gfx/vk_spill.h (docs/design/P2-spill-impl.md 5.3 C3, C6): the split of a direct dispatch
   over K slices and the load-time check of a .vk's spill line, with the functions the runtime itself uses.
     gcc -O2 -Wall -Wextra -Werror -o spill_chunk_test spill_chunk_test.c && ./spill_chunk_test
   (in mng-vk-host:lavapipe: docker run --rm -v <port>:/repo -w /repo/native-harmonyos/tools/mesh_selftest mng-vk-host:lavapipe sh -c '...')
   Split: X, Y, Z every value 1..40 and the grids 65535x1x1, 300x300x1, 70x70x70, 1x1x65535, 1x700x3, with K in
   {1, 2, 3, 7, 16, 64, 512}. For each: the commands cover the grid exactly once; in every command the workgroups'
   linear numbers as the kernel computes them (abi 1: WorkgroupId with the base, NumWorkgroups = the command's counts) are
   one run of consecutive numbers no longer than K, so distinct modulo K; the command count is P2-spill.md 5.3.8's
   formula; vk_spill_run_direct records exactly those commands with a barrier between two, and nothing (0) over its
   limit; K never past VK_SPILL_SLICES_MAX, a smaller kernel's range inside the buffer of the largest, and no 32-bit wrap of
   lin in the commands with the largest numbers (every count 65,535). Check: the stand-in .vk texts of 5.3.8's failure
   policy are refused, the good ones loaded. Barriers (T4, P2-spill-impl.md 9): vk_spill_bexit_take on stand-in modules
   finds "barrier_exit 1 rewritten" / "1 uniform" in an OpModuleProcessed only, takes exactly it out (the rest word for
   word), finds the barrier, and trusts no other version, word, tool's string or a second marker; vk_spill_barrier_state /
   _runs give every marker and analysis the dispatch decision of P2-spill-impl.md 4.7 under both switches. */
#include "../../overlay/android/gfx/vk_spill.h"
#include <assert.h>
#include <inttypes.h>

static int fails;
#define EXPECT(c, ...) do { if (!(c)) { fails++; if (fails < 20) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static uint64_t formula(uint64_t X, uint64_t Y, uint64_t Z, uint64_t K) {   /* P2-spill.md 5.3.8, written out again */
    if (X * Y * Z <= K) return 1;
    if (X * Y <= K) { uint64_t cz = K / (X * Y); return (Z + cz - 1) / cz; }
    if (X <= K) { uint64_t cy = K / X; return Z * ((Y + cy - 1) / cy); }
    return Y * Z * ((X + K - 1) / K);
}

typedef struct { uint64_t n, barriers, bad; uint32_t X, Y, Z, K; } rec_t;
static void rec_dispatch(void *ctx, const uint32_t base[3], const uint32_t count[3]) {
    rec_t *r = ctx; vk_spill_cmd c;
    vk_spill_command(r->X, r->Y, r->Z, r->K, r->n, &c);
    if (memcmp(c.base, base, 12) || memcmp(c.count, count, 12)) r->bad++;
    if (r->barriers != r->n) r->bad++;   /* one barrier before every command but the first */
    r->n++;
}
static void rec_barrier(void *ctx) { ((rec_t *)ctx)->barriers++; }

static uint8_t *cover; static size_t cover_cap;
static uint8_t seen[65536];

static void check_grid(uint32_t X, uint32_t Y, uint32_t Z, uint32_t K, uint64_t *groups) {
    uint64_t total = (uint64_t)X * Y * Z, n = vk_spill_commands(X, Y, Z, K);
    EXPECT(n == formula(X, Y, Z, K), "%ux%ux%u K=%u: %" PRIu64 " commands, formula %" PRIu64, X, Y, Z, K, n, formula(X, Y, Z, K));
    if (total > cover_cap) { cover_cap = total; cover = realloc(cover, cover_cap); assert(cover); }
    memset(cover, 0, total);
    for (uint64_t i = 0; i < n; i++) {
        vk_spill_cmd c; vk_spill_command(X, Y, Z, K, i, &c);
        uint64_t cnt = (uint64_t)c.count[0] * c.count[1] * c.count[2];
        EXPECT(cnt >= 1 && cnt <= (total <= K ? total : K), "%ux%ux%u K=%u command %" PRIu64 ": %" PRIu64 " workgroups", X, Y, Z, K, i, cnt);
        EXPECT(c.base[0] + c.count[0] <= X && c.base[1] + c.count[1] <= Y && c.base[2] + c.count[2] <= Z, "%ux%ux%u K=%u command %" PRIu64 " outside the grid", X, Y, Z, K, i);
        uint32_t lo = UINT32_MAX, hi = 0;
        for (uint32_t z = 0; z < c.count[2]; z++) for (uint32_t y = 0; y < c.count[1]; y++) for (uint32_t x = 0; x < c.count[0]; x++) {
            uint32_t wg[3] = {c.base[0] + x, c.base[1] + y, c.base[2] + z};
            uint64_t g = ((uint64_t)wg[2] * Y + wg[1]) * X + wg[0];
            if (g < total) { EXPECT(!cover[g], "%ux%ux%u K=%u: workgroup %" PRIu64 " twice", X, Y, Z, K, g); cover[g] = 1; }
            uint32_t lin = vk_spill_lin(wg, c.count);
            if (lin < lo) lo = lin;
            if (lin > hi) hi = lin;
        }
        /* one run: hi - lo + 1 == cnt and the numbers distinct (checked below), cnt <= K */
        EXPECT((uint64_t)hi - lo + 1 == cnt, "%ux%ux%u K=%u command %" PRIu64 ": linear numbers %u..%u for %" PRIu64 " workgroups", X, Y, Z, K, i, lo, hi, cnt);
        if ((uint64_t)hi - lo + 1 == cnt && cnt <= sizeof seen) {
            memset(seen, 0, (size_t)cnt);
            for (uint32_t z = 0; z < c.count[2]; z++) for (uint32_t y = 0; y < c.count[1]; y++) for (uint32_t x = 0; x < c.count[0]; x++) {
                uint32_t wg[3] = {c.base[0] + x, c.base[1] + y, c.base[2] + z};
                uint32_t s = vk_spill_lin(wg, c.count) % K, d = vk_spill_lin(wg, c.count) - lo;
                EXPECT(!seen[d], "%ux%ux%u K=%u command %" PRIu64 ": slice %u twice", X, Y, Z, K, i, s);
                seen[d] = 1;
            }
        }
        *groups += cnt;
    }
    for (uint64_t g = 0; g < total; g++) if (!cover[g]) { EXPECT(0, "%ux%ux%u K=%u: workgroup %" PRIu64 " not dispatched", X, Y, Z, K, g); break; }
    /* the recorded sequence, and the limit */
    rec_t r = {0, 0, 0, X, Y, Z, K};
    static const vk_spill_ops ops = {rec_dispatch, rec_barrier};
    uint32_t grid[3] = {X, Y, Z};
    uint64_t got = vk_spill_run_direct(grid, K, n, &ops, &r);
    EXPECT(got == n && r.n == n && r.barriers == n - 1 && !r.bad, "%ux%ux%u K=%u: run_direct recorded %" PRIu64 " / %" PRIu64 " commands, %" PRIu64 " barriers, %" PRIu64 " wrong", X, Y, Z, K, got, r.n, r.barriers, r.bad);
    if (n > 1) {
        rec_t q = {0, 0, 0, X, Y, Z, K};
        EXPECT(vk_spill_run_direct(grid, K, n - 1, &ops, &q) == 0 && q.n == 0 && q.barriers == 0, "%ux%ux%u K=%u: over the limit, something was recorded", X, Y, Z, K);
    }
}

static int load(const char *what, const char *vk, uint32_t *slice) {
    vk_spill_refl r; vk_spill_refl_init(&r);
    char *t = strdup(vk), *save = NULL;
    for (char *l = strtok_r(t, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) vk_spill_line(l, &r);
    free(t);
    char why[160] = "";
    int ok = vk_spill_check(&r, why, sizeof why);
    *slice = ok && r.spill_lines ? r.slice : 0;
    printf("  %-48s %s%s\n", what, ok ? "loaded" : "refused: ", ok ? "" : why);
    return ok;
}

int main(void) {
    static const uint32_t ks[] = {1, 2, 3, 7, 16, 64, 512};
    uint64_t grids = 0, groups = 0;
    for (size_t k = 0; k < sizeof ks / sizeof *ks; k++) {
        for (uint32_t z = 1; z <= 40; z++) for (uint32_t y = 1; y <= 40; y++) for (uint32_t x = 1; x <= 40; x++) { check_grid(x, y, z, ks[k], &groups); grids++; }
        static const uint32_t big[][3] = {{65535, 1, 1}, {300, 300, 1}, {70, 70, 70}, {1, 1, 65535}, {1, 700, 3}, {513, 2, 2}};
        for (size_t i = 0; i < sizeof big / sizeof *big; i++) { check_grid(big[i][0], big[i][1], big[i][2], ks[k], &groups); grids++; }
    }
    printf("split: %" PRIu64 " grids, %" PRIu64 " workgroups checked\n", grids, groups);
    /* the three rules by example (P2-spill.md 5.3.8) */
    vk_spill_cmd c;
    vk_spill_command(4, 4, 10, 64, 1, &c);    EXPECT(vk_spill_commands(4, 4, 10, 64) == 3 && c.base[2] == 4 && c.count[2] == 4, "rule 1");
    vk_spill_command(10, 20, 3, 64, 4, &c);   EXPECT(vk_spill_commands(10, 20, 3, 64) == 12 && c.base[1] == 0 && c.base[2] == 1 && c.count[1] == 6 && c.count[2] == 1, "rule 2");
    vk_spill_command(1000, 2, 1, 512, 3, &c); EXPECT(vk_spill_commands(1000, 2, 1, 512) == 4 && c.base[0] == 512 && c.base[1] == 1 && c.count[0] == 488, "rule 3");
    EXPECT(vk_spill_commands(0, 5, 5, 1) == 1 && vk_spill_commands(5, 0, 5, 1) == 1, "a zero count is one command");
    /* the slices a kernel is bound with */
    EXPECT(vk_spill_slices(512, 49152, 1u << 30) == 512, "Ncap 512");
    EXPECT(vk_spill_slices(512, 49152, 4u << 20) == 85, "range-limited");
    EXPECT(vk_spill_slices(0, 49152, 1u << 30) == 1 && vk_spill_slices(512, 49152, 1000) == 1, "never 0");
    EXPECT(vk_spill_slices(512, 4096, 1u << 30) * 4096ull <= 512ull * 49152, "a smaller kernel's range fits in the buffer of the larger");
    EXPECT(vk_spill_slices(100000, 4, 1ull << 40) == VK_SPILL_SLICES_MAX && vk_spill_slices(65536, 49152, 1u << 30) == 21845, "K's ceiling");
    {   /* vk_spill.inc: the buffer is K x the largest slice, a smaller kernel takes K' from the buffer's size: it fits */
        static const uint32_t nc[] = {1, 7, 512, 32768}, sl[] = {4, 4096, 32768, 49152};
        for (size_t i = 0; i < 4; i++) for (size_t a = 0; a < 4; a++) for (size_t b = 0; b <= a; b++) {
            uint64_t size = (uint64_t)vk_spill_slices(nc[i], sl[a], 1u << 30) * sl[a];
            EXPECT((uint64_t)vk_spill_slices(nc[i], sl[b], size) * sl[b] <= size, "Ncap %u: slice %u's range in the buffer of slice %u", nc[i], sl[b], sl[a]);
        }
    }
    {   /* no wrap: a split command's 32-bit lin is its 64-bit value (P2-spill.md 5.3.8: lin uses the command's own counts and
           can pass the grid's workgroups), checked over the commands with the largest numbers, at the largest K and every
           count at Maleoon's 65,535; K = 2 x the ceiling (not allowed) shows the bound is needed */
        static const uint32_t g[][3] = {{65535, 65535, 65535}, {32768, 65535, 65535}, {3, 65535, 65535}, {1, 1, 65535}, {65535, 1, 65535}, {181, 181, 65535}};
        static const uint32_t kk[] = {VK_SPILL_SLICES_MAX, 21845, 512, 2 * VK_SPILL_SLICES_MAX};
        uint64_t checked = 0, wrapped_over = 0;
        for (size_t i = 0; i < sizeof g / sizeof *g; i++) for (size_t k = 0; k < sizeof kk / sizeof *kk; k++) {
            uint64_t n = vk_spill_commands(g[i][0], g[i][1], g[i][2], kk[k]);
            for (uint64_t c0 = n > 2 ? n - 2 : 0; c0 < n; c0++) {   /* the last two commands: the largest bases */
                vk_spill_cmd c; vk_spill_command(g[i][0], g[i][1], g[i][2], kk[k], c0, &c);
                int wraps = 0;
                for (uint32_t z = 0; z < c.count[2]; z++) for (uint32_t y = 0; y < c.count[1]; y++) for (uint32_t x = 0; x < c.count[0]; x++) {
                    uint32_t wg[3] = {c.base[0] + x, c.base[1] + y, c.base[2] + z};
                    uint64_t l64 = ((uint64_t)wg[2] * c.count[1] + wg[1]) * c.count[0] + wg[0];
                    wraps |= l64 != vk_spill_lin(wg, c.count);
                    checked++;
                }
                if (kk[k] <= VK_SPILL_SLICES_MAX) EXPECT(!wraps, "%ux%ux%u K=%u command %" PRIu64 ": lin wraps", g[i][0], g[i][1], g[i][2], kk[k], c0);
                else wrapped_over += wraps;
            }
        }
        EXPECT(wrapped_over > 0, "K past the ceiling: no command wrapped, the test shows nothing");
        printf("no wrap: %" PRIu64 " workgroups of the largest commands checked; K = %d wraps in %" PRIu64 " of them\n", checked, 2 * VK_SPILL_SLICES_MAX, wrapped_over);
    }
    /* C6: the failure policy on stand-in .vk texts */
    printf("load check:\n");
    uint32_t s = 0;
    const char *head = "vk 1\nstage 5\nlocal 64 1 1\nc1 \nvin \nfout \ndepth 0\nb 0 1 6 4 -1 -1 0 0 0 0 2560\n";
    char t[1024];
#define VK(...) (snprintf(t, sizeof t, __VA_ARGS__), t)
    EXPECT(load("a spill kernel loads", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\n", head), &s) && s == 49152, "a spill kernel loads");
    EXPECT(load("the spill line first, an old ten-field b line", VK("%sspill 49152 0 1\nb 3 1 7 25 -1 -1 0 1 0 0\n", head), &s) && s == 49152, "the spill line first, an old ten-field b line");
    EXPECT(load("no spill", VK("%s", head), &s) && s == 0, "no spill");
    EXPECT(load("kind 0 stays as it was", VK("%sb 3 1 7 0 -1 -1 0 1 0 0 0\n", head), &s) && s == 0, "kind 0 stays as it was");
    EXPECT(!load("kind 25 without a spill line", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\n", head), &s), "kind 25 without a spill line");
    EXPECT(!load("a spill line without kind 25", VK("%sspill 49152 0 1\n", head), &s), "a spill line without kind 25");
    EXPECT(!load("abi 2", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 2\n", head), &s), "abi 2");
    EXPECT(!load("a vertex shader", VK("vk 1\nstage 0\nb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\n"), &s), "a vertex shader");
    EXPECT(!load("a mesh kernel", VK("%smesh 7 0 64 126 8 0 1\nb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\n", head), &s), "a mesh kernel");
    EXPECT(!load("kind 26", VK("%sb 3 1 7 26 -1 -1 0 1 0 0 0\n", head), &s), "kind 26");
    EXPECT(!load("kind 26 beside a spill", VK("%sb 3 1 7 26 -1 -1 0 1 0 0 0\nb 4 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\n", head), &s), "kind 26 beside a spill");
    EXPECT(!load("two numbers", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0\n", head), &s), "two numbers");
    EXPECT(!load("four numbers", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1 7\n", head), &s), "four numbers");
    EXPECT(!load("a negative slice", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill -4 0 1\n", head), &s), "a negative slice");
    EXPECT(!load("a slice not in words", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49150 0 1\n", head), &s), "a slice not in words");
    EXPECT(!load("slice 0", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 0 0 1\n", head), &s), "slice 0");
    EXPECT(!load("two spill lines", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\nspill 49152 0 1\n", head), &s), "two spill lines");
    EXPECT(!load("two spill bindings", VK("%sb 3 1 7 25 -1 -1 0 1 0 0 0\nb 4 1 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\n", head), &s), "two spill bindings");
    EXPECT(!load("a uniform buffer", VK("%sb 3 1 6 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\n", head), &s), "a uniform buffer");
    EXPECT(!load("read-only", VK("%sb 3 1 7 25 -1 -1 0 0 0 0 0\nspill 49152 0 1\n", head), &s), "read-only");
    EXPECT(!load("an array", VK("%sb 3 2 7 25 -1 -1 0 1 0 0 0\nspill 49152 0 1\n", head), &s), "an array");
    /* T4 (P2-spill-impl.md 9): the barrier_exit marker on stand-in modules, and what the runtime makes of it */
    printf("barrier marker:\n");
    {
        static const struct { const char *what, *mark; int op, copies, barrier, want; } mc[] = {
            {"rewritten", "barrier_exit 1 rewritten", 330, 1, 1, VK_SPILL_BEXIT_REWRITTEN},
            {"uniform", "barrier_exit 1 uniform", 330, 1, 1, VK_SPILL_BEXIT_UNIFORM},
            {"no marker", NULL, 330, 1, 1, VK_SPILL_BEXIT_NONE},
            {"no barrier", "barrier_exit 1 rewritten", 330, 1, 0, VK_SPILL_BEXIT_REWRITTEN},
            {"a newer version", "barrier_exit 2 rewritten", 330, 1, 1, VK_SPILL_BEXIT_OTHER},
            {"another word", "barrier_exit 1 rewritten twice", 330, 1, 1, VK_SPILL_BEXIT_OTHER},
            {"another tool's", "client vulkan100", 330, 1, 1, VK_SPILL_BEXIT_NONE},
            {"in an OpName", "barrier_exit 1 rewritten", 5, 1, 1, VK_SPILL_BEXIT_NONE},
            {"two markers", "barrier_exit 1 rewritten", 330, 2, 1, VK_SPILL_BEXIT_OTHER},
        };
        for (size_t c = 0; c < sizeof mc / sizeof mc[0]; c++) {
            uint32_t w[64], plain[64]; size_t n = 0, np = 0, mlen = 0;
#define PUT(...) do { const uint32_t ins_[] = {__VA_ARGS__}; for (size_t q = 0; q < sizeof ins_ / 4; q++) { w[n++] = ins_[q]; plain[np++] = ins_[q]; } } while (0)
            PUT(0x07230203u, 0x00010300u, 0, 16, 0);
            PUT(2u << 16 | 17, 1);                                      /* OpCapability Shader */
            PUT(3u << 16 | 14, 0, 1);                                   /* OpMemoryModel Logical GLSL450 */
            PUT(5u << 16 | 15, 5, 4, 0x6e69616du, 0);                   /* OpEntryPoint GLCompute %4 "main" */
            for (int rep = 0; rep < mc[c].copies && mc[c].mark; rep++) {
                size_t sl = strlen(mc[c].mark), words = sl / 4 + 1; uint32_t sw[16] = {0};
                memcpy(sw, mc[c].mark, sl);
                w[n++] = (uint32_t)(words + 1) << 16 | (uint32_t)mc[c].op;
                for (size_t q = 0; q < words; q++) w[n++] = sw[q];
                mlen += words + 1;
                if (mc[c].op != 330) { memcpy(plain + np, w + n - words - 1, (words + 1) * 4); np += words + 1; }   /* an OpName stays */
            }
            PUT(5u << 16 | 54, 2, 4, 0, 3);                              /* OpFunction */
            PUT(2u << 16 | 248, 5);                                     /* OpLabel */
            if (mc[c].barrier) PUT(4u << 16 | 224, 6, 6, 7);            /* OpControlBarrier */
            PUT(1u << 16 | 253, 1u << 16 | 56);                        /* OpReturn OpFunctionEnd */
#undef PUT
            size_t nw = n; int bars = -1;
            int got = vk_spill_bexit_take(w, &nw, &bars);
            EXPECT(got == mc[c].want, "%s: marker %d, want %d", mc[c].what, got, mc[c].want);
            EXPECT(bars == mc[c].barrier, "%s: barriers %d", mc[c].what, bars);
            int stripped = mc[c].op == 330 && mc[c].mark && mc[c].copies == 1 && strncmp(mc[c].mark, "client", 6);
            if (stripped || !mc[c].mark || mc[c].op != 330) {
                size_t want_n = stripped ? n - mlen : n;
                EXPECT(nw == want_n && (!stripped || (nw == np && !memcmp(w, plain, np * 4))), "%s: %zu words left (want %zu), the rest as it was", mc[c].what, nw, want_n);
            } else EXPECT(nw == n, "%s: %zu words left, nothing taken (%zu)", mc[c].what, nw, n);
        }
        static const struct { int mark, fixed, state, runs[4]; } st[] = {   /* runs: (bexit_run, nested_run) = 00 01 10 11 */
            {VK_SPILL_BEXIT_REWRITTEN, 0, VK_SPILL_BARRIER_REWRITTEN, {0, 0, 1, 1}},
            {VK_SPILL_BEXIT_UNIFORM, 0, VK_SPILL_BARRIER_UNIFORM, {1, 1, 1, 1}},
            {VK_SPILL_BEXIT_NONE, 0, VK_SPILL_BARRIER_UNVERIFIED, {0, 1, 0, 1}},
            {VK_SPILL_BEXIT_OTHER, 0, VK_SPILL_BARRIER_UNVERIFIED, {0, 1, 0, 1}},
            {VK_SPILL_BEXIT_NONE, -1, VK_SPILL_BARRIER_NESTED, {0, 1, 0, 1}},
            {VK_SPILL_BEXIT_REWRITTEN, -1, VK_SPILL_BARRIER_NESTED, {0, 1, 0, 1}},
            {VK_SPILL_BEXIT_UNIFORM, 1, VK_SPILL_BARRIER_UNVERIFIED, {0, 1, 0, 1}},
            {VK_SPILL_BEXIT_NONE, 2, VK_SPILL_BARRIER_UNVERIFIED, {0, 1, 0, 1}},
        };
        for (size_t c = 0; c < sizeof st / sizeof st[0]; c++) {
            int s2 = vk_spill_barrier_state(st[c].mark, st[c].fixed);
            EXPECT(s2 == st[c].state, "marker %d, analysis %d: state %d, want %d", st[c].mark, st[c].fixed, s2, st[c].state);
            for (int e = 0; e < 4; e++)
                EXPECT(vk_spill_barrier_runs(s2, e >> 1, e & 1) == st[c].runs[e], "state %d (%s), bexit_run %d nested_run %d: runs %d",
                       s2, vk_spill_barrier_name(s2), e >> 1, e & 1, vk_spill_barrier_runs(s2, e >> 1, e & 1));
        }
        EXPECT(vk_spill_barrier_runs(VK_SPILL_BARRIER_NONE, 0, 0), "a kernel without a barrier always runs");
        printf("  %zu stand-in modules, %zu marker / analysis pairs\n", sizeof mc / sizeof mc[0], sizeof st / sizeof st[0]);
    }
    printf("spill_chunk_test: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
