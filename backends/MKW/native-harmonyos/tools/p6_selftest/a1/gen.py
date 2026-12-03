"""P6 A1 host self-test generator (docs/design/P6-A1-async-lq.md 14.1): lifts hle_nvn.c's logical queues and the A1 section
(from "#define LQ_MAXQ 16" to nvnCommandBufferWaitEvent: lq_*, ev_*, nvn_event_wait_ready, nvn_event_encoded, the D2 / D3
diagnostics, a1_*), the A1 forward declarations at the top of the file, the command copies (index, flatten_recording,
copy_touch, release_copies, copy_drop, copy_free, retired_sweep: the S3 boot crash), resolve_deferred and submit_exec out
of the overlay as they are, and puts them into t_a1.c between t_a1_pre.h (stubs) and t_a1_main.inc (the fake backend,
the scenarios, the comparison). Also writes t_a1_neg.c next to it: the negative control (the release and the deferred
binds as before the S3 fix), which run.sh wants T22 / T23 to fail with.

    python gen.py <MKW repo> <out .c>
"""
import sys
from pathlib import Path

repo, out = Path(sys.argv[1]), Path(sys.argv[2])
HN = (repo / "native-harmonyos" / "overlay" / "third_party" / "d2r_gfx" / "gfx" / "nvn" / "hle_nvn.c").read_text(encoding="utf-8")


def between(text, start, end):
    assert text.count(start) == 1, start[:70]
    i = text.index(start)
    j = text.index(end, i + len(start))
    return text[i:j]


def function(text, head):
    assert text.count(head) == 1, head
    i = text.index(head)
    j = text.index("\n}\n", i)
    return text[i:j + 3]


decls = between(HN, "/* P6 A1 (TOTK_OHOS_MKW_ASYNC, docs/design/P6-A1-async-lq.md): the section follows", "#endif\nNVN(nvnDeviceBuilderSetDefaults")
# The command copies (S3 boot crash, 2026-11-21): the index, flatten_recording, copy_touch, the release (copy_drop,
# copy_free, retired_sweep, release_copies) as they are, so the scenarios' handles are real copies and the game's reuse
# of control memory runs the real path (T16, T22); and the two lines that give the A1 / old translation thread watermarks.
copies = between(HN, "typedef struct { uintptr_t ctl_lo, ctl_hi; uint8_t *copy; uint64_t stale_at; uint32_t token; } cmd_copy;",
                 "/* TOTK (2026-10-17): a recording copy also goes when the game reuses its control memory for something else.")
xsub = "".join(line + "\n" for line in HN.splitlines() if line.startswith("static uint64_t xsub_pushed(void) { if (a1_on())") or line.startswith("static uint64_t xsub_replayed(void) { if (a1_on())"))
assert xsub.count("\n") == 2, "the A1 lines of xsub_pushed / xsub_replayed"
deferred = between(HN, "static _Atomic int g_def_on = -1;", "// 图像（可写贴图）")   # resolve_deferred (T23)
lq = between(HN, "#define LQ_MAXQ 16", "NVN(nvnCommandBufferWaitEvent")
sub = function(HN, "static void submit_exec(int n, const uint64_t *h, void *ucap, uint64_t guest_ns, uint64_t origin_ticks, uint64_t owner_frame, void *pcap) {")
for need in ("static void a1_apply(a1_op *op)", "int nvn_a1_post_land(", "static int a1_sync_wait(", "mtl_sub_snapshot_ubos_hold((const uint64_t *)h + start",
             "void nvn_a1_told_guard(int kind) {", "int nvn_a1_lag_configured(void) {"):
    assert need in lq + sub, need
# The NVN entries' A1 branches are not lifted (they need the whole of hle_nvn.c): what the scenarios' G_* calls stand for
# must still be there, as written (review of A1: the entry glue had no regression guard). text: [(needle, count)]
EXT = (repo / "native-harmonyos" / "overlay" / "third_party" / "d2r_gfx" / "gfx" / "nvn" / "totk_nvn_ext.c").read_text(encoding="utf-8")
glue = [
    ("if (o->fenced & 8) {   /* P6 A1: a log token", 1),                                     # nvnSyncWait: tokens go to a1_sync_wait
    ("int ok = a1_sync_wait(s, timeout, &a1_want, &a1_imm);", 1),
    ("return !ok ? NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED : a1_imm ? NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED : NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED;", 1),
    ("if (a1_on()) { if (!o->fenced) a1_unfenced(); } else", 1),                            # not fenced: a command-buffer fence may still come
    ("uint64_t v = a1_fence(q, s);", 1),                                                      # nvnQueueFenceSync
    ("a1_event_signal(((const ev_t *)e)->val, m, v);", 1),                                    # nvnEventSignal
    ("if (a1_on()) a1_event_read(((const ev_t *)e)->val);", 1),                               # nvnEventGetValue
    ("NVN_BLOCKING(); (void)q; totk_tl(TL_FINISH_IN, 0, 0); a1_finish(); mtl_finish();", 1),  # nvnQueueFinish
    ("if (a1_on()) { a1_quiesce(); return; }", 1),                                            # x_drain
    ("a1_submit(q, n, (const uint64_t *)h, guest_ns, origin_ticks, owner_frame);", 1),        # nvnQueueSubmitCommands
    ("if (a1_on()) a1_present(o, idx, j.period, j.crop, j.frame);", 1),                       # nvnQueuePresentTexture
    ("    if (!a1_on())   /* P6 A1: forced by the translation thread when it applies the present */\n#endif\n    lq_force(\"present\");", 1),
    ("if (a1_on()) a1_acquire_wait(o, *idx); else", 1),                                       # nvnWindowAcquireTexture
    ("void x_texrel(const tex_t *o) { if (a1_on()) { a1_texrel(o); return; }", 1),            # texture release
    ("static uint64_t xsub_pushed(void) { if (a1_on()) return a1_copy_after();", 1),          # command copies (copy_free)
    ("static uint64_t xsub_replayed(void) { if (a1_on()) return a1_copy_done();", 1),
    # the S3 boot crash: what the scenarios' T_index / T_add_control stand for, and the release going through copy_free
    ("b->v[b->n++] = (cmd_copy){lo, hi, copy, 0, (uint32_t)token}; g_ncopies++; }", 1),     # nvnCommandBufferEndRecording
    ("    release_copies((uintptr_t)m, (uintptr_t)m + n);\n#endif\n    CB(c)->ctl = m;", 1),  # nvnCommandBufferAddControlMemory
    ("    pf->magic = 0; copy_free(pf); b->v[i] = b->v[--b->n]; g_ncopies--;", 1),            # copy_drop (MKW): not copy_unref at once
    ("        if (!a1_on())   /* P6 A1: a1_submit reads them", 1),                               # nvnQueueSubmitCommands: deferred binds in a1_submit
    ("pin_mark_ops((const uint8_t *)(g_retired[g_retired_lo + i].pf + 1));", 1),             # pin_decide: retired copies keep their textures
    ("    lq_hold_pub();   /* every change of what is held ends in a pump", 1),
    ("if (lwm != lwm0 && atomic_load_explicit(&g_nretired_pub, memory_order_relaxed) && atomic_load_explicit(&g_retired_head, memory_order_acquire) < lwm) {", 1),  # a1_after sweeps
    # review of the S3 fix: the copy marks on with A1 (released through copy_drop -> copy_free, T22tok), and the objects the
    # log names by pointer that the game re-sets in place (drained first; not lifted: they need the whole of hle_nvn.c)
    ("v = !(e && !strcmp(e, \"0\")) && !(async_replay() && !a1_on());", 1),                  # copy_token_on (MKW)
    ("    if (o->serial) a1_obj_reset(A1R_PROG_SET);", 1),                                    # nvnProgramSetShaders (Ext goes through it)
    ("((prog_t *)p)->serial) a1_obj_reset(A1R_PROG_INIT);", 1),                               # nvnProgramInitialize
    ("    a1_obj_reset(A1R_WIN_INIT);", 1),                                                   # nvnWindowInitialize
    ("if (async_replay()) { void x_texrel(const tex_t *o); x_texrel(o); } else mtl_tex_release(o);", 1),  # nvnTextureInitialize without Finalize
    ("return h_nvnProgramSetShaders(p, n, plain);", 1),                                       # nvnProgramSetShadersExt
    ("return h_nvnProgramInitialize(p, o->dev) && (!o->n || h_nvnProgramSetShaders(p, o->n, o->sd));", 1),   # nvnProgramInitializeFromBuilder
    ("if (a1_on()) { a1_reg_tex(id, (const tex_t *)t, (const view_t *)v); return; }", 2),     # RegisterTexture / RegisterImage
    ("if (a1_on()) a1_reg_samp(id, &((const samp_t *)s)->p);", 1),                            # RegisterSampler
    ("if (a1_on()) a1_reg_samp(id, &((const samp_builder_t *)b)->p);", 1),                    # RegisterSamplerBuilder
    ("if (a1_on()) { a1_suspend(on); return; }", 1),                                          # dm_gfx_suspend
    ("nvn_a1_told_guard(A1G_MAPV);", 1), ("nvn_a1_told_guard(A1G_TEXINIT);", 1), ("nvn_a1_told_guard(A1G_TEXFIN);", 1),
    ("nvn_a1_told_guard(A1G_PROG);", 2), ("nvn_a1_told_guard(A1G_POOLFIN);", 1),
    # 20.9: the counter reports the told guard classes ranges by (T26), the buffer entry's range, [a1-hold]'s lock sites
    ("    a1_note_counter((uint32_t)t, (uint64_t)a);   /* P6 A1 lag", 1),                         # nvnCommandBufferReportCounter
    ("    nvn_a1_told_guard_range(A1G_INVAL, a, a ? n : 0);", 1),                                 # nvn_a1_told_guard_buffer
    ("    a1_lock_at(&g_copy_mu, AH_COPY_END);", 1),                                               # nvnCommandBufferEndRecording
    # reviews of 20.9: other GPU writes veto INVAL=ts (T26 calls a1_note_gpu_write as these do); the buffer guard reads b only when on
    ("    a1_note_gpu_write((uint64_t)dst, nn);   /* P6 A1 lag", 1),                               # nvnCommandBufferCopyBufferToBuffer
    ("        a1_note_gpu_write((uint64_t)dst, nb ? nb : 65536); }", 1),                           # nvnCommandBufferCopyTextureToBuffer
    ("    a1_note_gpu_write((uint64_t)a, 4);   /* P6 A1 lag", 1),                                  # nvnCommandBufferReportValue
    ("    if (!a1_live()) return;   /* off: one atomic load, b not read", 1),                      # nvn_a1_told_guard_buffer
]
for needle, count in glue:
    assert HN.count(needle) == count, f"hle_nvn.c's A1 entry glue changed: {count} x {needle[:100]!r}, found {HN.count(needle)}"
# totk_nvn_ext.c: the two InvalidateMappedRange entries go through the told guard with their range (20.9: InvalidateMappedRange
# of a pool reaches its address, of a buffer the buffer's), and the backend's part is timed for [a1-hold]
ext_glue = [("    nvn_a1_told_guard_range(1, off >= 0 && ((const pool_t *)p)->mem ? ((const pool_t *)p)->mem + off : NULL, off >= 0 ? n : 0);", 1),
            ("{ nvn_a1_told_guard_buffer(b, off, n); mkw_buf_inval(b, off, n); }   /* P6 A1 lag: as the pool's */", 1),   # (57bd551: the BUFLOG hook after it)
            ("    nvn_a1_hold_pool(ah0);", 1)]
for needle, count in ext_glue:
    assert EXT.count(needle) == count, f"totk_nvn_ext.c's told guard glue changed: {count} x {needle[:100]!r}, found {EXT.count(needle)}"
# threads.c (MKW): what the model in t_a1_pre.h stands for (NVN_BLOCKING gives the core up; [a1-hold] asks whether it is held)
TH = (repo / "native-harmonyos" / "overlay" / "runtime" / "threads.c").read_text(encoding="utf-8")
for needle in ("int runtime_core_held(void) { thr_t *t = me_or_null(); return t && __atomic_load_n(&t->cur_core, __ATOMIC_RELAXED) >= 0; }",
               "    t->profile_core_other = 2; core_take(t); t->profile_core_other = 0;"):
    assert TH.count(needle) == 1, f"threads.c changed: {needle[:100]!r}"
print("entry glue:", len(glue) + len(ext_glue) + 2, "text checks passed")


# P8 R6 (docs/design/p8-third/R6.md 5.3): in submit_exec the replay's snapshot (mtl_sub_snapshot_ubos_*) comes before the
# walk reads or replaces R2's draw count (mtl_sub_draws_left) and before the walk (mtl_sub_index). R2's count chain relies
# on the snapshot having handed the count over, and R6's parallel copies make the snapshot wait for the workers first.
def snapshot_first(text):
    s, d, x = text.find("mtl_sub_snapshot_ubos_"), text.find("mtl_sub_draws_left("), text.find("mtl_sub_index(")
    return 0 <= s < d and s < x


assert snapshot_first(sub), "submit_exec: the snapshot no longer comes before mtl_sub_draws_left and mtl_sub_index"
# its negative control: the same submit_exec with the snapshot lines moved after the walk's first mtl_sub_index must fail it
lines = sub.split("\n")
snap_at = [i for i, l in enumerate(lines) if "mtl_sub_snapshot_ubos_" in l]
walk_at = next(i for i, l in enumerate(lines) if "mtl_sub_index(" in l)
swapped = "\n".join([l for i, l in enumerate(lines[:walk_at + 1]) if i not in snap_at] + [lines[i] for i in snap_at] + lines[walk_at + 1:])
assert snap_at and not snapshot_first(swapped), "the snapshot order check does not catch a snapshot moved after the walk"
print("P8 R6: submit_exec snapshots before the draw count and the walk (its negative control, the snapshot moved after the walk, fails)")
main = (out.parent / "t_a1_main.inc").read_text(encoding="utf-8")
src = f"""/* generated by gen.py from {repo} -- do not edit */
#include "t_a1_pre.h"
/* ---- hle_nvn.c: the A1 forward declarations ---- */
{decls}
/* ---- hle_nvn.c: the command copies ---- */
{copies}
{xsub}
/* ---- hle_nvn.c: deferred binds ---- */
{deferred}
/* ---- hle_nvn.c: the logical queues and the A1 section ---- */
{lq}
/* ---- hle_nvn.c: submit_exec ---- */
{sub}
{main}
"""
out.write_text(src, encoding="utf-8", newline="\n")
print("wrote", out, len(src), "bytes")
# The negative control (run.sh: T16 / T22 / T22tok / T23 / T24 must fail with it): the code before the S3 fix where it
# matters for A1. A released copy is let go at once with the translation thread (as copy_drop's copy_unref did: the
# synchronous replay keeps its watermark, so the reference stays valid), deferred binds are written into a copy still to
# be replayed, and the poll gate ignores what other threads logged.
NEG = [("    uint64_t after = copy_retire_after();\n", "    uint64_t after = async_replay() ? 0 : copy_retire_after();   /* NEGATIVE CONTROL */\n"),
       ("            int busy = atomic_load_explicit(&copy_of((NVNcommandHandle)(uintptr_t)p)->a1_last, memory_order_acquire) > done;\n",
        "            int busy = 0; (void)done;   /* NEGATIVE CONTROL */\n"),
       # the poll gate before the review: the reader's own submits only (T24's reader never submitted: no gate at all)
       ("    uint64_t want = atomic_load_explicit(&g_a1_seq_pub, memory_order_acquire);\n", "    uint64_t want = 0;   /* NEGATIVE CONTROL */\n")]
neg = src
for old, new in NEG:
    assert neg.count(old) == 1, f"negative control: {old.strip()!r} not found once"
    neg = neg.replace(old, new)
(out.parent / "t_a1_neg.c").write_text(neg, encoding="utf-8", newline="\n")
print("wrote", out.parent / "t_a1_neg.c", "(negative control)")
