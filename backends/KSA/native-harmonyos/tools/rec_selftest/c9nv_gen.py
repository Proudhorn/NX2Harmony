"""P6 C9 host test of nvn_vk.c's side of the bind-worker split (review of C9, item 1): lifts, as they are, nvn_vk.c's uniform
update log (ub_changed and its journal, ub_log, ub_overlaps, ub_forget, ub_publish, ub_flush_inner, ub_prune_inner, ub_seal),
its submission snapshots (snap_reset, snap_first, snap_find, snap_note_update, snap_range_updated, snap_drop), the walker's
uniform resolution (vk_ub_snapshot_descriptor, vk_ub_rename, ub_rename_slow) and vk_record.h's vk_record_c9_nv type, then
includes the real vk_c9_nv.inc, around t_c9nv_pre.h (stubs) and t_c9nv_main.inc (the random driver and the comparison).
It also checks that vk_draw.c's walker still binds a uniform the way t_c9nv_main.inc's model of record_stage_impl + ubo_desc
says (text assertions: a change there must change the model too).

    python c9nv_gen.py <staged android/gfx> <out .c>
"""
import sys
from pathlib import Path

gfx, out = Path(sys.argv[1]), Path(sys.argv[2])
VK = (gfx / "nvn_vk.c").read_text(encoding="utf-8")
DR = (gfx / "vk_draw.c").read_text(encoding="utf-8")
RH = (gfx / "vk_record.h").read_text(encoding="utf-8")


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


def ucap_from(text):
    """where the ucap_t typedef starts: its own line, or the #if that opens the block holding its variants (the typedef
    must then appear in the #if branch and its #else branch, and the block must close before the next declaration)"""
    head = "typedef struct { uint64_t done; int n; uint64_t *lo, *hi; size_t *off; uint8_t *bytes;"
    heads, at = [], text.find(head)
    while at >= 0: heads.append(at); at = text.find(head, at + 1)
    assert 1 <= len(heads) <= 2, f"ucap_t typedefs: {len(heads)}"
    first = heads[0]
    k = text.rfind("\n#if", 0, first)
    if k >= 0 and "\n#endif" not in text[k + 1:first]:   # inside an open #if
        end = text.index("\n#endif", first)
        assert all(k < h < end for h in heads) and "\n#else" in text[first:end], "the ucap_t block"
        return k + 1
    assert len(heads) == 1, "two ucap_t typedefs outside one #if block"
    return first


def line(text, head):
    hits = [l for l in text.splitlines() if l.startswith(head)]
    assert len(hits) == 1, head
    return hits[0] + "\n"


parts = [
    ("ub_ent and the log's globals", between(VK, "typedef struct { uint64_t lo, hi, seq, fence; int flushed; uint8_t *data; } ub_ent;", "uint64_t vk_record_uniform_revision(void)")),
    ("ub_changed and its journal", between(VK, "enum { REC_UNIFORM_CHANGES = 256 };", "static int ub_range_unchanged(")),
    ("vk_off", function(VK, "int vk_off(const char *name) {")),
    ("ub_rename_on", line(VK, "static int ub_rename_on(void) {")),
    ("ub_private_on", line(VK, "static int ub_private_on(void) {")),
    ("ub_address", line(VK, "static uint64_t ub_address(uint64_t addr, uint64_t size) {")),
    ("ub_maxhi_from .. ub_prune", between(VK, "static void ub_maxhi_from(int i)", "static void ub_log(uint64_t lo, const uint8_t *data, uint64_t n, int flushed) {")),
    ("ub_log .. ub_flush", between(VK, "static void ub_log(uint64_t lo, const uint8_t *data, uint64_t n, int flushed) {", "static int ub_pending_physical(uint64_t addr, uint64_t n);")),
    # (from the ucap_t typedef, or from the preprocessor block it sits in: P8 R2 gave Mario Kart World's its draw count under
    # an #if with the original as its #else. ucap_from finds either, so a later change to that block keeps the cut whole.)
    ("the snapshot table, snap_reset, snap_on", VK[ucap_from(VK):VK.index("/* GPU writes (writable storage bindings", ucap_from(VK))]),
    ("snap_first .. snap_drop", between(VK, "static int snap_first(uint64_t a)", "/* The copies are bound for the whole game submission")),
    ("vk_ub_rename, ub_rename_slow, vk_ub_snapshot_descriptor", between(VK, "static int ub_rename_slow(uint64_t addr, uint64_t size, const snap_t *sn, VkDescriptorBufferInfo *out);\nint vk_ub_rename(", "/* The bytes a uniform binding at this point")),
    ("ub_seal", line(VK, "static void ub_seal(uint64_t fence) {")),
]
nv_type = between(RH, "typedef struct vk_record_c9_nv {", "extern const vk_record_c9_nv *vk_record_c9_nv_ops;")
assert VK.rstrip().endswith('#ifdef TOTK_GAME_MKW\n#include "vk_c9_nv.inc"   /* P6 C9: the snapshot index, the clean map and the spans\' alignment for the recorder\'s bind worker */\n#endif'), \
    "nvn_vk.c no longer includes vk_c9_nv.inc at its end"
# vk_draw.c: what t_c9nv_main.inc's walker model follows (record_stage_impl's uniform line, ubo_desc's uniform branch and its pool binding)
for need in ("if (address && !vk_lag_uniform_read(address, range, V.props.limits.minUniformBufferOffsetAlignment, &d->b) &&\n"
             "                    !vk_ub_snapshot_descriptor(address, range, &d->b)) ubo_desc(address, size, &d->b, 0, 0, b->extent, d);",
             "if (!addr || !vk_resolve_for(addr, 1, &b, &off, &avail, VK_LOOKUP_UBO)) return 0;",
             "uint64_t n = MINV(size ? size : 0x10000, MINV(avail, V.props.limits.maxUniformBufferRange));",
             "if (vk_ub_rename(addr, n, out) || (record ?",
             "if (!size || size > lim) size = lim;",
             "*out = (VkDescriptorBufferInfo){b, off, MINV(size, avail)};   /* clamped to the pool's buffer */"):
    assert need in DR, "vk_draw.c changed where t_c9nv_main.inc models it: " + need[:90]
main = (out.parent / "t_c9nv_main.inc").read_text(encoding="utf-8")
body = "".join(f"/* ---- nvn_vk.c: {name} ---- */\n{text}\n" for name, text in parts)
src = f"""/* generated by c9nv_gen.py from {gfx} -- do not edit */
#include "t_c9nv_pre.h"
/* ---- vk_record.h ---- */
{nv_type}const vk_record_c9_nv *vk_record_c9_nv_ops;
{body}
/* ---- nvn_vk.c's last lines ---- */
#include "vk_c9_nv.inc"
{main}
"""
out.write_text(src, encoding="utf-8", newline="\n")
print("wrote", out, len(src), "bytes")
