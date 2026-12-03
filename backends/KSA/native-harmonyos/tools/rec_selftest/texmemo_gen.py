"""P8 R3 host test of the texture ID lookup chain (docs/design/p8-third/R3.md 6.1): lifts, as they are, vk_res.c's texture and
image stamps, vk_tex_get (with R3's early block before it: r3_meta, tex_r3_settled, the measurement's tex_get_m1), the texture
registry (mtl_reg_tex, vk_treg_get, tex_epoch_bump, mtl_set_tex_pool_n), the ID cache (tidc, tex_by_id_slow, tex_by_id_cached),
the memo and R3 (from the memo's comment to the end of vk_tex_by_id), and vk_int.h's vk_treg, around t_texmemo_pre.h (stubs),
t_texmemo_world.h (the texture objects and images the lifted code reads) and t_texmemo_main.inc (a fake tex_get_inner and
view_get, the game's events, the walk and its checks). With --head the source is HEAD's vk_res.c (no R3 in it): the same walk
must give the same trace (R3.md 3, the equivalence of TOTK_VK_TEX_MEMO_R3=0).

    python texmemo_gen.py <vk_res.c> <vk_int.h> <out .c> [--head]
"""
import sys
from pathlib import Path

res_path, int_path, out = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
head = "--head" in sys.argv[4:]
RES = res_path.read_text(encoding="utf-8")
INT = int_path.read_text(encoding="utf-8")


def between(text, start, end, inclusive_end=False):
    assert text.count(start) == 1, "anchor not found once: " + start[:90]
    i = text.index(start)
    j = text.index(end, i + len(start))
    return text[i:j + (len(end) if inclusive_end else 0)]


R3_EARLY = "#ifdef TOTK_GAME_MKW\n/* P8 R3 (docs/design/p8-third/R3.md): TOTK_VK_TEX_MEMO_R3, read once by vk_tex_memo_init"
GET_DEF = "vk_tex *vk_tex_get(const tex_t *t) {\n"
GET_END = "    return VK_REC_VALUE(VK_REC_S_RESOURCE, tex_get_inner(t)); }\n"
TIDC = "typedef struct {\n    int tid, want, in_pool; uint32_t gen; uint64_t sub, epoch;"
if head:
    assert R3_EARLY not in RES, "--head: this vk_res.c has R3 in it"
    early = between(RES, GET_DEF, GET_END, True)
else:
    assert RES.count(R3_EARLY) == 1, "R3's early block not found (vk_res.c before vk_tex_get)"
    early = between(RES, R3_EARLY, GET_END, True)
    assert GET_DEF in early, "R3's early block is no longer right before vk_tex_get"
parts = [
    ("texture and image stamps", between(RES, "typedef struct tex_generation { _Atomic uint64_t value; struct tex_generation *next; } tex_generation;",
                                         "typedef struct { uint64_t mem, size; uint32_t w, h, d, levels, target, samples, bpb, depth, fcls; } stor_key;")),
    ("world", '#include "t_texmemo_world.h"\n'),
    ("vk_int.h: vk_treg", between(INT, "typedef struct { tex_t t; int ok; view_t v; int has_v; } vk_treg;", "\n", True)),
    ("vk_tex_get" if head else "R3's early block and vk_tex_get", early),
    ("the texture registry", between(RES, "/* ---------- texture / sampler pools: id -> registered object ---------- */", TIDC)),
    ("the ID cache, the memo" + ("" if head else " and R3") + ", vk_tex_by_id",
     between(RES, TIDC, "static VkBufferView tbuf_by_id(int tid, int writable, VkDescriptorBufferInfo *live, uint32_t *reason) {")),
]
# what t_texmemo_main.inc's fake tex_get_inner / view_get stand in for, by the lines of vk_res.c they follow (a change there must
# change the fake too): the memo's per-submission mark, the late sparse routes, the shared-storage switch, the rebuild of a
# released image, the release, the slow path's calls
for need in ("    if (x && vk_tex_memo_on() && atomic_load_explicit(&x->memo_sub, memory_order_relaxed) != sub)\n"
             "        atomic_store_explicit(&x->memo_sub, sub, memory_order_release);",
             "    if (x && x->sp_sub != sub && sparse_lookup_locked(x, t, sub)) x = NULL;",
             "        __atomic_store_n(&x->mirrored, 0, __ATOMIC_RELAXED); x->cpu_pool = 0; x->sp_whole = 1;",
             "    nvn_hm_del(&g_by_serial, &t->serial);\n    tex_drop_locked(x);\n    tex_epoch_bump();\n    return 1;\n}",
             "            retire_img(x->im); x->im = g; g->refs++; __atomic_store_n(&x->mirrored, 0, __ATOMIC_RELAXED); g_stat_switched++;   /* the GPU renders this storage now */\n"
             "            tex_stamp_bump(&x->identity);",
             "        x->im->shared = 1; x->im->k = k; x->im->refs = 1; nvn_hm_put(&g_by_storage, &k, x->im); __atomic_store_n(&x->mirrored, 0, __ATOMIC_RELAXED); g_stat_published++;",
             "        if (x->im->evicted) alias_rebuild_locked(x);\n        x->im->use_sub = vk_submit_serial();",
             "    tex_stamp_bump(&im->identity); tex_stamp_drop(nu->identity);\n    free(nu);\n    tex_epoch_bump();",
             "        tex_stamp_bump(&im->identity);   /* cached views and descriptors of it are stale */",
             "    tex_stamp_bump(&old->identity);\n    tex_stamp_drop(nu->identity);\n    tex_epoch_bump();",
             "    vk_tex *x = nvn_hm_del(&g_by_serial, &t->serial);\n    nvn_hm_del(&g_window_serials, &t->serial);\n    tex_drop_locked(x);\n    tex_epoch_bump();",
             "    tex_stamp_drop(x->identity);",
             "    VkImageView v = view_get(x, r->has_v ? &r->v : NULL, want == -2 ? 2 : 0, want == -2 ? -1 : want);"):
    assert need in RES, "vk_res.c changed where t_texmemo_main.inc stands in for it: " + need[:100]
body = "".join(f"/* ---- vk_res.c: {name} ---- */\n{text}\n" if name != "world" else text for name, text in parts)
src = f"""/* generated by texmemo_gen.py from {res_path}{' (HEAD)' if head else ''} -- do not edit */
{'#define T_TEXMEMO_HEAD 1' if head else ''}
#include "t_texmemo_pre.h"
{body}
#include "t_texmemo_main.inc"
"""
out.write_text(src, encoding="utf-8", newline="\n")
print("wrote", out, len(src), "bytes")
