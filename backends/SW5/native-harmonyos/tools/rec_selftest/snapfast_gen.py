"""P8 R6 host test of nvn_vk.c's side (docs/design/p8-third/R6.md 5.2): lifts, as they are, nvn_vk.c's pool and span index
(pool_ent .. span_changed, span_rebuild, span_best, resolve_span, the per-thread span copy, resolve_local) with R6's memo
(sf_in_pool), the capture (rng_sort, collect_ubos, R6's merge sf_merge / sf_capture_merge, ucap_build), the snapshot table,
the uniform-update log's overlap query (ub_overlaps), M1's snapshot counts and R6's parallel copies (sf_copy, sf_check_copy)
with snapshot_ubos_inner, around t_snapfast_pre.h (stubs: guest memory, a heap arena, lazy pools, GPU writes, a side-work
runner with real threads) and t_snapfast_main.inc (random worlds and captures, old path against new). It also checks that
the merge loop of ucap_build and sf_merge are the same text (SF_RESOLVE read as vk_resolve), and that the old copy loop's
lines are in sf_copy, sf_overlaid and sf_check_copy (text assertions: a change to one must change the other). With
--head <HEAD's nvn_vk.c> <HEAD's vk_record.c> (the final review: R6 off against HEAD's code) it also checks that
ucap_build, snapshot_ubos_inner and record_worker are HEAD's, line for line, once R6's own lines are taken out (each a
one-line MKW block naming P8 R6, and R6's condition on R1's pre-reset line): with TOTK_VK_SNAP_FAST=0 every one of those
lines is a test that fails or a call that returns at once (R6.md 3.6), so what runs is HEAD's code.

    python snapfast_gen.py <staged android/gfx> <staged third_party/d2r_gfx/gfx/nvn> <out .c> [--head <nvn_vk.c> <vk_record.c>]
"""
import re
import sys
from pathlib import Path

gfx, nvn, out = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
head = sys.argv[sys.argv.index("--head") + 1:sys.argv.index("--head") + 3] if "--head" in sys.argv else None
VK = (gfx / "nvn_vk.c").read_text(encoding="utf-8")
RH = (gfx / "vk_record.h").read_text(encoding="utf-8").replace("\r\n", "\n")
OBJ = (nvn / "nvn_obj.h").read_text(encoding="utf-8").replace("\r\n", "\n")


def between(text, start, end):
    assert text.count(start) == 1, start[:80]
    i = text.index(start)
    j = text.index(end, i + len(start))
    return text[i:j]


def function(text, head):
    assert text.count(head) == 1, head
    i = text.index(head)
    j = text.index("\n}\n", i)
    return text[i:j + 3]


def line(text, head):
    hits = [l for l in text.splitlines() if l.startswith(head)]
    assert len(hits) == 1, head
    return hits[0] + "\n"


def ucap_from(text):
    """where the ucap_t typedef starts (as c9nv_gen.py): its own line, or the #if that opens the block of its variants"""
    head = "typedef struct { uint64_t done; int n; uint64_t *lo, *hi; size_t *off; uint8_t *bytes;"
    heads, at = [], text.find(head)
    while at >= 0: heads.append(at); at = text.find(head, at + 1)
    assert 1 <= len(heads) <= 2, f"ucap_t typedefs: {len(heads)}"
    k = text.rfind("\n#if", 0, heads[0])
    if k >= 0 and "\n#endif" not in text[k + 1:heads[0]]:
        return k + 1
    return heads[0]


# ---- text assertions ----
ucap = function(VK, "static ucap_t *ucap_build(const uint64_t *h, int n, int copy_bytes) {")
old_merge = between(ucap, "        for (int i = 0; i < nr; i++) {\n            VkBuffer b; uint64_t o;", "#if defined(TOTK_GAME_MKW)\n        M1_SNAP_LAP(M1S_MERGE);")
merge = function(VK, "static int sf_merge(rng_t *r, int nr, int memo, uint64_t q[3]) {")
new_merge = between(merge, "        for (int i = 0; i < nr; i++) {", "    return k;")
assert new_merge.replace("SF_RESOLVE", "vk_resolve") == old_merge, "sf_merge's loop is no longer ucap_build's (SF_RESOLVE read as vk_resolve)"
assert "        if (g_sf_mode & SF_MEMO) k = sf_capture_merge(r, nr); else" in ucap, "ucap_build no longer hands the merge to sf_capture_merge"
inner = function(VK, "static void snapshot_ubos_inner(const uint64_t *h, int n, void *capv) {   /* the start of a replay */")
old_copy = between(inner, "    for (int i = 0; i < cap->n; i++) {\n#if defined(TOTK_GAME_MKW)\n        if (a1_hold && a1_drop[i]) continue;", "    g_stat_snap_ranges += (uint64_t)g_nsnap;")
copy = function(VK, "static int sf_copy(ucap_t *cap, int a1_hold, const uint8_t *a1_drop, VkDeviceSize align, uint64_t m1t, uint64_t *m1hash) {")
check = function(VK, "static void sf_check_copy(const ucap_t *cap, int a1_hold, const uint8_t *a1_drop, int first) {")
overlaid = function(VK, "static void sf_overlaid(void *arg) {   /* the walker, after the parts are published: the copies with overlays (the old loop's lines) */")
stripped = lambda text: {l.strip() for l in text.splitlines()}
for need in ("        if (a1_hold && a1_drop[i]) continue;   /* P6 A1 */",
             "        uint64_t lo = cap->lo[i], hi = cap->hi[i], sz = hi - lo, shift = lo % align;",
             "        VkBuffer b; VkDeviceSize o; uint8_t *p = arena_alloc(snap_arena(), (size_t)(sz + shift), align, &b, &o);",
             "        if (vk_lag_capture_on()) lag_snapshot_allocation(VK_LAG_UNIFORM, sz + shift);",
             "        else ft_snapshot_allocation(sz + shift);",
             "        p += shift; o += shift;   /* the copy keeps the guest address's offset within the alignment: aligned bindings stay aligned */",
             "            if (cap->bytes) g_rec.snapshot_staged += sz; else g_rec.snapshot_direct += sz;",
             "        g_snap[g_nsnap++] = (snap_t){lo, hi, b, o, p, 0, 0};",
             "        g_stat_snap_bytes += sz;",
             "            g_rec.snap_bytes[0] += sz; g_rec.snap_bytes[1] += m1_snap_repeat(lo, hi, hash, &same); g_rec.snap_bytes[2] += same * 8;"):
    assert need in old_copy, "snapshot_ubos_inner's copy loop changed: " + need.strip()[:90]
    assert need in copy, "sf_copy no longer has the old copy loop's line: " + need.strip()[:90]
for need in ("            const ub_ent *e = &g_ub[idx[k]];", "            if (e->fence && e->fence <= cap->done) continue;",
             "            uint64_t a = e->lo > lo ? e->lo : lo, z = e->hi < hi ? e->hi : hi;"):
    assert need in old_copy and need in check and need.strip() in stripped(overlaid), "the overlay lines differ between the old loop, sf_overlaid and sf_check_copy: " + need.strip()
assert "            memcpy(p + (a - lo), e->data + (a - e->lo), (size_t)(z - a));" in old_copy
assert "memcpy(p + (a - lo), e->data + (a - e->lo), (size_t)(z - a));" in stripped(overlaid)
assert "            memcpy(ref + (a - lo), e->data + (a - e->lo), (size_t)(z - a));" in check
assert "        memcpy(p, cap->bytes ? cap->bytes + cap->off[i] : (const void *)(uintptr_t)lo, (size_t)sz);" in old_copy and \
    "memcpy(p, cap->bytes ? cap->bytes + cap->off[i] : (const void *)(uintptr_t)lo, (size_t)sz);" in stripped(overlaid), "the base copy differs between the old loop and sf_overlaid"
assert "    if (!g_sf_mode || !sf_copy(cap, a1_hold, a1_drop, align, m1t, &m1hash))   /* P8 R6 bit 2: the copies shared with idle recording workers */\n#endif\n    for (int i = 0; i < cap->n; i++) {" in inner, \
    "snapshot_ubos_inner no longer hands its copies to sf_copy right before its loop"
assert "vk_record_side_run_with(sf_part, &g_sfj, (unsigned)np, g_sfj.nover ? sf_overlaid : NULL, cap);" in copy, "sf_copy no longer leaves the copies with overlays to its own share"
if head:   # R6 off = HEAD: the three functions with R6's lines taken out
    HN = Path(head[0]).read_text(encoding="utf-8"); HR = Path(head[1]).read_text(encoding="utf-8")
    RC = (gfx / "vk_record.c").read_text(encoding="utf-8")
    assert "sf_copy" not in HN and "p8_side_help" not in HR, "--head: these sources have R6 in them"
    r6 = re.compile(r"^#if(?:def TOTK_GAME_MKW| defined\(TOTK_GAME_MKW\))\n[^\n]*P8 R6[^\n]*\n#endif\n", re.M)
    r1 = (" && !p8_side_wanted(worker)) {   /* P8 R1: about to park: reset the contexts of retired slots first (R6: not with side work waiting) */",
          ") {   /* P8 R1: about to park: reset the contexts of retired slots first */")
    for src_ws, src_head, name in ((VK, HN, "static ucap_t *ucap_build(const uint64_t *h, int n, int copy_bytes) {"),
                                   (VK, HN, "static void snapshot_ubos_inner(const uint64_t *h, int n, void *capv) {   /* the start of a replay */"),
                                   (RC, HR, "static void *record_worker(void *arg) {")):
        ws, hd = function(src_ws, name), function(src_head, name)
        left = r6.sub("", ws).replace(*r1)
        assert ws.count("P8 R6") > 0 and left == hd, "R6 off is no longer HEAD's code in " + name.split("(")[0] + \
            (": " + next((f"line {k}: {a!r} / HEAD {b!r}" for k, (a, b) in enumerate(zip(left.splitlines(), hd.splitlines())) if a != b), "lengths differ"))
    print("R6 off = HEAD: ucap_build, snapshot_ubos_inner and record_worker are HEAD's once R6's own lines are out")

# ---- nvn_obj.h: the command records collect_ubos reads ----
obj = line(OBJ, "typedef struct { uint32_t op, size; } op_hdr;") + between(OBJ, "enum {\n    OP_END, OP_JUMP,", "// 载荷") + \
      line(OBJ, "typedef struct { int32_t stage, index; uint64_t addr, size; } p_bind_buf;")
side_enum = between(RH, "enum { VK_SIDE_FORKS,", "void vk_record_side_stats(uint64_t out[VK_SIDE_N]);")

parts = [
    ("pools, aliases, the span index", between(VK, "enum { K_OWN = 1, K_VIEW, K_VIRT, K_CPU, K_LAZY };", "static _Atomic uint64_t g_owner_gen = 1;")),
    ("span_changed", line(VK, "static void span_changed(void) {")),
    ("P8 R6 switches and counters (sf_init)", between(VK, "#if defined(TOTK_GAME_MKW)\n/* ---------- P8 R6 (docs/design/p8-third/R6.md), off by default", "static void vk_init_once(void) {")),
    ("M1 snapshot state", "#if defined(TOTK_GAME_MKW)\n" + between(VK, "enum { M1S_SCAN, M1S_SORT,", "#endif\nstatic struct { int open; uint64_t draws, ns; } g_rec_pass;") + "#endif\n"),
    ("span_cmp, span_seg_cmp, span_further", line(VK, "static int span_cmp(const void *x, const void *y)") + line(VK, "static int span_seg_cmp(const void *x, const void *y)") +
     line(VK, "static int span_further(int a, int b)")),
    ("span_rebuild, span_hint_matches, span_best", between(VK, "static void span_rebuild(void) {   /* caller holds g_pool_mu */", "static int span_linear(void)")),
    ("resolve_span", between(VK, "/* Which buffer holds [addr, addr + len), and how many bytes from addr it holds (*avail): caller holds g_pool_mu. */",
                             "static int resolve(uint64_t addr")),
    ("the per-thread span copy, lookup_count", between(VK, "enum { SPAN_HINTS = 64 };", "void vk_lookup_stats(uint64_t frame) {")),
    ("resolve_local, P8 R6 sf_in_pool", between(VK, "static int resolve_local(uint64_t addr, uint64_t len, VkBuffer *buf, uint64_t *off, uint64_t *avail, int kind) {",
                                                 "/* Recorder snapshots never refresh from live globals on a worker.")),
    ("ub_ent and the log", line(VK, "typedef struct { uint64_t lo, hi, seq, fence; int flushed; uint8_t *data; } ub_ent;") +
     line(VK, "static ub_ent *g_ub; static uint64_t *g_ub_maxhi;") + line(VK, "static uint64_t g_ub_maxlen, g_ub_pruned_at;")),
    ("ub_overlaps", function(VK, "static int ub_overlaps(uint64_t lo, uint64_t hi, int only_unflushed, int *idx, int cap) {")),
    ("lag_hash", function(VK, "static unsigned lag_hash(uint64_t address, uint64_t size, uint64_t align) {")),
    ("ub_address", line(VK, "static uint64_t ub_address(uint64_t addr, uint64_t size) {")),
    ("ucap_t, snap_t, the snapshot table", VK[ucap_from(VK):VK.index("static void snap_reset(void)", ucap_from(VK))]),
]
parts2 = [
    ("rng_t, rng_sort", between(VK, "typedef struct { uint64_t lo, hi; } rng_t;", "#ifdef TOTK_VK_TESTS\n/* rng_sort against qsort")),
    ("collect_ubos", between(VK, "#if defined(TOTK_GAME_MKW)\nstatic _Thread_local uint32_t t_collect_draws;", "#ifdef TOTK_VK_TESTS\nstatic int lag_test_collect_bench(void) {")),
    ("P8 R6 merge (sf_mismatch, sf_merge, sf_capture_merge), ucap_build, ucap_free",
     between(VK, "#if defined(TOTK_GAME_MKW)\n/* P8 R6 (TOTK_VK_SNAP_FAST_CHECK): a mismatch found by a check", "void *mtl_sub_capture_ubos(")),
    ("g_a1_snap_hold", line(VK, "static int g_a1_snap_hold;")),
]
parts3 = [
    ("M1 snapshot counts, P8 R6 sf_copy / sf_check_copy / sf_report, snapshot_ubos_inner",
     between(VK, "#if defined(TOTK_GAME_MKW)\n/* P8 M1 (3.3 item 3, TOTK_VK_REC_PROFILE): snapshot bytes this frame", "void mtl_sub_snapshot_ubos_cap(")),
]
mid = """/* ---- t_snapfast: what nvn_vk.c has between the snapshot table and the capture ---- */
static uint64_t g_prune_floor, g_snap_resets;
static void snap_reset(void) { g_nsnap = 0; g_snap_resets++; }
static int snap_on(void) { return 1; }
static uint64_t g_stat_snap_bytes, g_stat_snap_ranges;
"""
main = (out.parent / "t_snapfast_main.inc").read_text(encoding="utf-8")
body = lambda ps: "".join(f"/* ---- nvn_vk.c: {name} ---- */\n{text}\n" for name, text in ps)
src = f"""/* generated by snapfast_gen.py from {gfx} -- do not edit */
#include "t_snapfast_pre.h"
/* ---- nvn_obj.h: command records ---- */
{obj}
/* ---- vk_record.h: the side-work counters ---- */
{side_enum}
#include "t_snapfast_side.h"
{body(parts)}{mid}{body(parts2)}{body(parts3)}
{main}
"""
out.write_text(src, encoding="utf-8", newline="\n")
print("wrote", out, len(src), "bytes")
