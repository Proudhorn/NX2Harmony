"""P6 Q1 host tests (docs/design/P6-perf-plan.md 9.1.5, 10.2 line Q1): the recorder's diagnostic switches
TOTK_VK_REC_PUSH_LOCK / SERIAL / VERIFY (bits 1, 2) / VERIFY_DIE in the overlay's vk_record.c, under three recording
workers, random chunk sizes and random worker delays, plus fault injection that VERIFY has to catch. t_vkrecord_q1.c
says what one run checks (a fake Vulkan and a "GPU" that executes every slot and compares every draw with the walk).

    docker run --rm --security-opt seccomp=unconfined -v <this project>:/repo:ro -v <totk-android>:/up:ro \\
        mng-vk-host:lavapipe python3 /repo/native-harmonyos/tools/rec_selftest/run.py

Sources are staged as build_ohos.py stages them (the overlay's file where there is one, the Android port's otherwise)
into a temporary folder; vk_record.c and t_vkrecord_q1.c are built with -DTOTK_GAME_MKW -DGAME_NS2 -DTOTK_VK_TESTS three
times: gcc -O2, gcc with AddressSanitizer + UBSan, gcc with ThreadSanitizer (run under setarch -R, which is why the
command above has seccomp=unconfined; without it the TSan items are skipped). The matrix: a single-thread reference
(one worker idle, every chunk recorded inline by the walker), then three-worker and other configurations whose GPU must
find nothing wrong and whose per-slot traces must equal the reference's; VERIFY_DIE runs must not abort and their
[rec-verify] line must show draws checked and no mismatch; PUSH_LOCK must leave no two pushes overlapping, SERIAL no two
secondaries recorded at once; each injected fault must abort a VERIFY_DIE run with its diagnostic, and the same cache
fault without VERIFY must reach the GPU. PASS / FAIL / SKIP lines, the summary last; exit status 0 only when nothing failed.
P6 C9 (docs/design/P6-C9-bind-worker.md 6.1): t_c9_units.c (the pure headers: snapshot index lookup, clean map with its
long ranges, walker decision table, the worker's uniform rule against a walker model; plain and ASan+UBSan); t_c9nv
(c9nv_gen.py: nvn_vk.c's own uniform log, snapshots and rename code lifted as they are, with the real vk_c9_nv.inc: the
clean map never calls an overlapping range clean, and the worker's rule equals the walker's own path wherever the walker
defers; plain, ASan+UBSan, TSan, and a negative control that must find differences); and the C9 world of t_vkrecord_q1.c
(Q1_C9=1): its reference binds every uniform and sampler on the walk (TOTK_VK_REC_BIND_WORKER off), every
TOTK_VK_REC_BIND_WORKER=1 run must trace the same, with VERIFY=19 + VERIFY_DIE show no [rec-verify] / [rec-c9-verify]
mismatch and raw values actually checked; each C9 fault (c9snap, c9reuse, c9samp, c9clean, c9frozen) must abort naming its
check, and an illegal sampler re-registration while slots are in flight must be reported (epoch-moved, oracle sampler).
P8 (docs/design/P8-recording-cost.md 4.2, the cases named "P8"): TOTK_VK_REC_PRERESET (R1: 1, 2, the limited 5; with the
descriptor stock at its ceiling and the push lock, with SERIAL), TOTK_VK_REC_TAIL_DRAWS / TAIL_FROM (R2, every chunk begun
checked against the rule and its boundaries; a value below 16 raised; Q1_PARK: submissions stopped at a wait and walked on
in the next slot, as hle_nvn.c's logical queues), Q1_PROFILE=1 (the TOTK_VK_REC_PROFILE paths: M1), a pre-reset of a slot
still in flight that the GPU must see, and one let past the lease check that the retirement check must stop.
P8 R7 (docs/design/p8-third/R7.md 6): t_r7_units.c (vk_r7_rules.h: classes, C9 bits, the copy; a negative control that must
fail); t_r7_walk (r7_gen.py: vk_draw.c's record_stage_impl, freeze memo, vk_draw_c9.inc and R7 code lifted as they are, over a
random walk: TOTK_VK_REC_FREEZE_DELTA=1 / 2 / AUDIT / VERIFY bit 16 hand the recorder the same bytes as 0, with copies or
comparisons actually made; races apart from mismatches; the faults r7ident, r7uniform, r7chunk must be seen); and the R7
world of t_vkrecord_q1.c (the cases named "P8 R7": vk_record_committed's contract under three workers, ranges that must be
refused, a stale recorder, a wrong copy and copies without their C9 bits that the GPU must see); with TOTK_VK_REC_FREEZE_DELTA
unset or 0, t_r7_walk built from HEAD's vk_draw.c and vk_draw_c9.inc gives the same summary (descriptors and freeze memo).
P8 R3 (docs/design/p8-third/R3.md 6.1): t_texmemo (texmemo_gen.py: vk_res.c's stamps, registry, ID cache, memo and R3 lifted as
they are, over a model of texture objects, images, sparse pools and the game's events): TOTK_VK_TEX_MEMO_R3 unset or 0 traces
the same answers and memo counts as HEAD's vk_res.c; =1, 2, 3, 5 (sets 1024 and 256) answer the model's truth, do every
per-submission and late-route duty the memo did, keep each key once per set, and =3 misses less than 0; =7 with TEXGEN_CHECK
runs its oracle with nothing found; GPUW=1 and TOTK_VK_OFF=texgen refuse bit 1 (the same trace as =2); objects freed at once
(ASan) are never read before their stamps; game threads registering and releasing (TSan, HEAD's vk_res.c too) give the truth
before or after; the faults r3gen, r3image (an upgrade, an eviction), r3settled, r3dup, r3order, r3noview, r3pool, r3tex,
r3persub are each seen where the design says; [tex-m1] only with TOTK_VK_TEX_MEMO_M1=1.
P8 R6 (docs/design/p8-third/R6.md 5): the cases named "P8 R6" (t_vkrecord_q1.c Q1_SIDE=1: vk_record.c's side work at every game
submission's start with the recorder's every other switch: each part run exactly once and before the walker returns, forks
refused while chunks are queued or taken and under SERIAL, workers asleep past their fork harmless, workers asleep for a late
publication woken; the faults sidewait, sideclaim, sidesplit caught, sidebusy's forks overlapping chunks harmless) and
t_snapfast (snapfast_gen.py: nvn_vk.c's span index, capture, R6 memo and parallel copies
with snapshot_ubos_inner lifted as they are: the old merge, the memo and its reference agree, also while the pools change;
the old copies and the parallel ones give the same snapshot table, arena bytes and M1 counts; CHECK=1 / 3 find nothing;
game threads, a pool changer and the walker under TSan; the faults memogen, memoend, overlay, droppart seen, CHECK=2 aborts;
the text assertions and their negative control; with TOTK_VK_SNAP_FAST=0, ucap_build, snapshot_ubos_inner and record_worker
are HEAD's once R6's own lines are out).
P8 R11a (docs/design/p8-third/R11.md 13.4): t_r11_units.c (vk_r11.h's gate over every input against R11.md 5.3, each refused game
submission end counted once; a negative control without the A1 rule must fail) and the cases named "P8 R11a" (t_vkrecord_q1.c
Q1_DRAINED=1: nvn_vk.c's TOTK_VK_REC_JOIN=drained, the walker joining by vk_record_drained after each handoff: nothing queued
or taken and the slot's chunks all published at its return, the walker on before its slot is queued, slots queued in seal
order, the GPU finding nothing and the trace the reference's; with C9, R1, R2, the profile paths, R6's side work (no fork
refused as busy after a drain) and walks stopped at a wait; negative controls: a drained slot reused before it is queued
reaches the GPU, and its assembly read right after the drain, as m1_join would (D18), is a race TSan reports).
Options: --up DIR (games/totk of the Android port), --keep, --quick (no TSan build), --only NAME (substring)."""
import argparse, os, re, shutil, subprocess, sys, tempfile, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
MN = HERE.parents[1]
OVERLAY = MN / "overlay"

ap = argparse.ArgumentParser()
ap.add_argument("--up", default=os.environ.get("Q1_UP", "/up/games/totk"))
ap.add_argument("--keep", action="store_true")
ap.add_argument("--quick", action="store_true")
ap.add_argument("--only", default="")
a = ap.parse_args()
UP = Path(a.up)
if not (UP / "android" / "gfx" / "vk_record.c").exists():
    sys.exit(f"the Android port's games/totk not found at {UP} (--up)")

work = Path(tempfile.mkdtemp(prefix="rec_selftest_"))
S = work / "src"
for rel in ("android", "runtime", "third_party"):
    shutil.copytree(UP / rel, S / rel, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.o", "*.a"))
    if (OVERLAY / rel).exists(): shutil.copytree(OVERLAY / rel, S / rel, dirs_exist_ok=True)
FLAGS = ["-std=gnu11", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare", "-Wno-missing-field-initializers",
         "-Wno-format", "-Wno-misleading-indentation", "-Wno-unused-function", "-D_GNU_SOURCE", "-pthread", "-DGPU_VK", "-DTOTK_VK_TESTS",
         "-DTOTK_GAME_MKW=1", "-DGAME_NS2=1", "-I" + str(S / "android/gfx"), "-I" + str(S / "runtime"),
         "-I" + str(S / "third_party/d2r_gfx/gfx/nvn"), "-I" + str(S / "third_party/d2r_gfx/gfx/nvn/include"),
         "-I" + str(S / "android/compat/include"), "-include", str(S / "android/compat/include/darwin_compat.h"),
         "-I" + str(S / "third_party/d2r_gfx/host")]
SOURCES = [S / "android/gfx/vk_record.c", HERE / "t_vkrecord_q1.c"]
VARIANTS = {"plain": ("gcc", ["-O2"]), "san": ("gcc", ["-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]),
            "tsan": ("gcc", ["-O1", "-fsanitize=thread", "-fno-omit-frame-pointer"])}
failed = 0


def report(ok, name, text):
    global failed
    print(f"{'PASS' if ok else 'FAIL'} {name}: {text}", flush=True)
    if not ok: failed += 1


def build(variant, sources=SOURCES, name="t_vkrecord_q1", more=()):
    cc, extra = VARIANTS[variant]
    exe = work / f"{name}-{variant}"
    r = subprocess.run([cc, *FLAGS, *extra, *more, *map(str, sources), "-o", str(exe), "-ldl", "-lm"], capture_output=True, text=True)
    warnings = [l for l in r.stderr.splitlines() if "warning:" in l]
    for l in warnings[:20]: print("  [warning]", l)
    if r.returncode:
        print(r.stderr[-6000:]); return None
    return exe


TSAN_OK = None


def tsan_runner():
    """setarch -R (address randomisation off) when the container allows it: TSan on newer kernels needs it."""
    global TSAN_OK
    if TSAN_OK is None:
        TSAN_OK = subprocess.run(["setarch", os.uname().machine, "-R", "true"], capture_output=True).returncode == 0
    return ["setarch", os.uname().machine, "-R"] if TSAN_OK else None


SEED = "0x51a7c0de"
FRAMES = "310"   # one [rec-verify] / [rec-q1] line, at frame 300
REF = dict(TOTK_VK_REC_THREADS="1", TOTK_VK_REC_INLINE_DRAWS="512", TOTK_VK_REC_CHUNK_DRAWS="128", TOTK_VK_REC_LEAD_DRAWS="32")
W3 = dict(TOTK_VK_REC_THREADS="3", TOTK_VK_REC_INLINE_DRAWS="0")
VERIFY = dict(TOTK_VK_REC_VERIFY="3", TOTK_VK_REC_VERIFY_DIE="1")
STRESS = dict(Q1_ASYNC="1", Q1_JITTER="1", Q1_DELAY="200", TOTK_VK_REC_TEST_CHUNK_SEED="0x9e37")
CLEAN = ("TOTK_VK_REC_", "TOTK_VK_OFF", "TOTK_VK_DESC_STOCK", "Q1_", "TOTK_VK_OCCLUSION", "TOTK_VK_PASS")


def run(exe, env_add, trace, variant, timeout=900):
    env = {k: v for k, v in os.environ.items() if not k.startswith(CLEAN)}
    env.update(Q1_SEED=SEED, Q1_FRAMES=FRAMES, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
               UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1", TSAN_OPTIONS="halt_on_error=0:report_signal_unsafe=0")
    env.update(env_add)
    cmd = [str(exe), str(trace)]
    if variant == "tsan":
        pre = tsan_runner()
        if pre is None: return None
        cmd = pre + cmd
    t0 = time.time()
    try:
        r = subprocess.run(cmd, env=env, capture_output=True, text=True, errors="replace", timeout=timeout)
    except subprocess.TimeoutExpired:
        return dict(rc="timeout", out="", err="", secs=time.time() - t0, env="")
    return dict(rc=r.returncode, out=r.stdout, err=r.stderr, secs=time.time() - t0, env=" ".join(f"{k}={v}" for k, v in env_add.items()))


VLINE = re.compile(r"\[rec-verify\] frame (\d+): draws (\d+) sets (\d+); set mismatch (\d+) \(storage (\d+), uniform-zero (\d+), push (\d+), "
                   r"other (\d+)\), vertex (\d+), index (\d+), template-sig (\d+) \(sets of unregistered templates (\d+)\), cache-stale (\d+), "
                   r"push-skip-stale (\d+), packet after-dispatch (\d+) / during-record (\d+) / written after dispatch (\d+), generation (\d+); .*?"
                   r"re-checked sets written (\d+), cache hits (\d+), pushed (\d+), pushes left out \(same packet descriptors\) (\d+) / "
                   r"\(equal to the last push\) (\d+)")
SUMMARY = re.compile(r"q1-run: .*draws (\d+) .*oracle failures (\d+); pushes (\d+), overlapping (\d+); secondaries recorded at once: max (\d+)")
C9VLINE = re.compile(r"\[rec-c9-verify\] frame (\d+): raw sets (\d+), uniforms (\d+) \(snapshot (\d+), pool (\d+), zero (\d+)\), samplers (\d+); "
                     r"mismatch: fresh uniform (\d+), fresh sampler (\d+), reuse-stale (\d+); oracle uniform (\d+), sampler (\d+); moved-after-record (\d+)")
C9WLINE = re.compile(r"\[rec-c9\] frame \d+, per frame: worker uniform: snapshot ([\d.]+), pool ([\d.]+), pool-snapshot ([\d.]+), "
                     r"zero ([\d.]+); sampler: resolved ([\d.]+), dummy ([\d.]+), epoch-moved ([\d.]+); raw reuse ([\d.]+)/([\d.]+)")
C9RUN = re.compile(r"q1-c9: kinds (\d+), deferred uniforms (\d+) samplers (\d+), walker-resolved uniforms (\d+), snapshot generations (\d+), "
                   r"legal re-registrations (\d+), illegal (\d+), churn registrations (\d+)")


def c9_counts(err):
    m = C9VLINE.findall(err)
    if not m: return None
    keys = "frame sets uniforms snapshot pool zero samplers fresh_u fresh_s reuse_stale oracle_u oracle_s moved".split()
    return dict(zip(keys, map(int, m[0])))


def verify_counts(err):
    m = VLINE.findall(err)
    if not m: return None
    v = list(map(int, m[0]))
    keys = ("frame draws sets set storage uniform_zero push other vertex index template unregistered cache_stale push_stale "
            "packet_after packet_during written_after generation p_written p_cache p_pushed p_same p_equal").split()
    return dict(zip(keys, v))


def tail(res, n=12):
    lines = (res["err"] + res["out"]).splitlines()
    return "\n".join("    | " + l for l in lines[-n:])


def clean_run(name, res, ref_trace, trace, want_verify=False, check=None):
    if res is None: print(f"SKIP {name}: TSan needs setarch -R (run the container with --security-opt seccomp=unconfined)"); return
    s = SUMMARY.search(res["out"])
    tsan = res["err"].count("WARNING: ThreadSanitizer")
    problems = []
    if res["rc"] != 0: problems.append(f"exit {res['rc']}")
    if not s: problems.append("no q1-run line")
    elif int(s.group(2)): problems.append(f"{s.group(2)} oracle failures")
    if tsan: problems.append(f"{tsan} ThreadSanitizer reports")
    if "runtime error:" in res["err"] or "AddressSanitizer" in res["err"]: problems.append("sanitizer report")
    if ref_trace and trace.exists() and ref_trace.read_bytes() != trace.read_bytes(): problems.append("trace differs from the single-thread reference")
    text = s.group(0)[8:] if s else ""
    if want_verify:
        v = verify_counts(res["err"])
        if not v: problems.append("no [rec-verify] line")
        else:
            bad = {k: x for k, x in v.items() if k not in ("frame", "draws", "sets") and not k.startswith("p_") and x}
            if bad: problems.append(f"verify counts {bad}")
            if not v["draws"] or not v["sets"]: problems.append("verify checked nothing")
            if sum(v[k] for k in v if k.startswith("p_")) != v["sets"]: problems.append("re-checked sets by path do not add up")
            text += (f"; [rec-verify] frame {v['frame']}: {v['draws']} draws, {v['sets']} sets re-checked (written {v['p_written']}, "
                     f"cache hits {v['p_cache']}, pushed {v['p_pushed']}, push left out {v['p_same']} + {v['p_equal']}), every mismatch count 0")
    if check: problems += check(res, s)
    p8 = P8LINE.search(res["out"]) if name.startswith("P8") else None   # P8 cases: their counts too
    if p8: text += "; " + p8.group(0)[7:]
    r7 = R7LINE.search(res["out"]) if name.startswith("P8 R7") else None   # P8 R7: the walk's delta-freeze counts
    if r7: text += "; " + r7.group(0)[7:]
    r6 = SIDELINE.search(res["out"]) if name.startswith("P8 R6") else None   # P8 R6: the side work's counts
    if r6: text += "; " + r6.group(0)[8:]
    dr = DRLINE.search(res["out"]) if name.startswith("P8 R11a") else None   # P8 R11a: the drained joins' counts
    if dr: text += "; " + dr.group(0)[3:]
    report(not problems, name, (text + f" ({res['secs']:.1f} s)") if not problems else "; ".join(problems) + "\n" + tail(res))


def fault_run(name, res, expect):
    if res is None: print(f"SKIP {name}"); return
    import signal
    aborted = res["rc"] == -signal.SIGABRT or res["rc"] == 134
    hit = [l for l in res["err"].splitlines() if "[rec-verify]" in l]
    ok = aborted and any(expect in l for l in hit) and "TOTK_VK_REC_VERIFY_DIE=1 stops" in res["err"]
    first = next((l for l in hit if expect in l), hit[0] if hit else "")
    report(ok, name, f"aborted at the first mismatch: {first.strip()[:400]}" if ok else f"exit {res['rc']}, expected an abort naming '{expect}'\n" + tail(res, 20))


def concurrent(res, s):
    p = [f"only {s.group(5)} secondary recorded at once: no concurrency exercised"] if s and int(s.group(5)) < 2 else []
    v = verify_counts(res["err"])
    if v and not ("TOTK_VK_OFF=ds" in res.get("env", "")) and not (v["p_cache"] and v["p_same"] and v["p_equal"]):
        p.append("the cache-hit and both push-left-out paths were not all exercised")
    return p


cases = []   # (name, variants, env, kind, extra)
cases.append(("reference 1 worker, every chunk inline", ("plain", "san"), REF, "ref", None))
cases.append(("3 workers, no diagnostics (async assembly, jitter, worker delays, random chunks)", ("plain", "tsan"), {**W3, **STRESS}, "clean", concurrent))
cases.append(("3 workers + VERIFY=3 + VERIFY_DIE (async assembly, jitter, worker delays, random chunks)", ("plain", "san", "tsan"),
              {**W3, **VERIFY, **STRESS}, "verify", concurrent))
cases.append(("3 workers + VERIFY=3 + VERIFY_DIE, chunks of 7 (lead 3), inline below 5, polling wakes", ("plain",),
              {**W3, **VERIFY, "TOTK_VK_REC_CHUNK_DRAWS": "7", "TOTK_VK_REC_LEAD_DRAWS": "3", "TOTK_VK_REC_INLINE_DRAWS": "5",
               "TOTK_VK_REC_WAKE_BATCH": "200", "Q1_JITTER": "1"}, "verify", concurrent))
cases.append(("2 workers + VERIFY=3 + VERIFY_DIE, TOTK_VK_OFF=ds (no caches or push skips), descriptor stock", ("plain",),
              {**VERIFY, "TOTK_VK_REC_THREADS": "2", "TOTK_VK_REC_INLINE_DRAWS": "0", "TOTK_VK_OFF": "ds", "TOTK_VK_DESC_STOCK": "1", **STRESS},
              "verify", concurrent))


def c9_checks(kinds=3, verify=True):
    """the C9 run deferred what its kinds allow, the workers resolved it, and (VERIFY=19) nothing differed"""
    def check(res, s):
        p = []
        r = C9RUN.search(res["out"])
        if not r: return ["no q1-c9 line"]
        k, du, ds = int(r.group(1)), int(r.group(2)), int(r.group(3))
        if (kinds & 1) and not du: p.append("no uniform left raw")
        if (kinds & 2) and not ds: p.append("no sampler id left raw")
        if not (kinds & 1) and du: p.append(f"{du} uniforms left raw with kind 1 off")
        if not (kinds & 2) and ds: p.append(f"{ds} sampler ids left raw with kind 2 off")
        if kinds & 3:
            w = C9WLINE.search(res["err"])
            if not w: p.append("no [rec-c9] worker line")
            else:
                v = list(map(float, w.groups()))
                if (kinds & 1) and not (v[0] and v[1]): p.append(f"worker uniform paths not all taken (snapshot/pool {v[0]}/{v[1]})")
                if v[3]: p.append(f"worker uniform zero {v[3]}: a deferred uniform the frozen spans did not resolve")
                if (kinds & 2) and not (v[4] and v[5]): p.append("worker sampler paths not all taken")
                if (kinds & 4) and not v[7] and "TOTK_VK_OFF=ds" not in res.get("env", ""): p.append("raw reuse never hit")
        if verify and (kinds & 3):
            c = c9_counts(res["err"])
            if not c: p.append("no [rec-c9-verify] line")
            else:
                bad = {x: c[x] for x in ("fresh_u", "fresh_s", "reuse_stale", "oracle_u", "oracle_s", "moved") if c[x]}
                if bad: p.append(f"[rec-c9-verify] {bad}")
                if (kinds & 3) and not c["sets"]: p.append("no raw set re-checked")
        if s and int(s.group(5)) < 2 and "TOTK_VK_REC_THREADS" in res.get("env", "") and "THREADS=3" in res.get("env", ""):
            p.append("no concurrency exercised")
        return p
    return check


def illegal(name, res):
    c = c9_counts(res["err"]) if res else None
    w = C9WLINE.search(res["err"]) if res else None
    r = C9RUN.search(res["out"]) if res else None
    ok = c is not None and w is not None and r is not None and int(r.group(7)) > 0 and c["oracle_s"] > 0 and float(w.group(7)) > 0
    report(ok, name, f"{r.group(7)} sampler ids re-registered in flight: [rec-c9-verify] oracle sampler {c['oracle_s']}, moved-after-record {c['moved']}; "
           f"[rec-c9] epoch-moved {w.group(7)}/frame; the run went on (C9 latched off)" if ok else
           f"exit {res['rc'] if res else '-'}, counts {c}, worker line {w.group(0) if w else None}\n" + (tail(res, 20) if res else ""))


def no_overlap(res, s):
    p = []
    if s and int(s.group(3)) == 0: p.append("no pushes")
    if s and int(s.group(4)) != 0: p.append(f"{s.group(4)} pushes overlapped under the lock")
    if "[rec-q1]" not in res["err"] or "push lock on" not in res["err"]: p.append("no [rec-q1] push lock line")
    return p


def one_at_a_time(res, s):
    p = []
    if s and int(s.group(5)) != 1: p.append(f"{s.group(5)} secondaries recorded at once under SERIAL")
    if "serial recording on" not in res["err"]: p.append("no [rec-q1] serial line")
    return p


cases.append(("3 workers + PUSH_LOCK=1 + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"), {**W3, **VERIFY, **STRESS, "TOTK_VK_REC_PUSH_LOCK": "1"},
              "verify", no_overlap))
cases.append(("3 workers + SERIAL=1 + VERIFY=3 + VERIFY_DIE (inline chunks too)", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, "TOTK_VK_REC_INLINE_DRAWS": "16", "TOTK_VK_REC_SERIAL": "1"}, "verify", one_at_a_time))
cases.append(("fault: a cache hit returns another set (VERIFY=1, VERIFY_DIE)", ("plain", "san"),
              {**W3, **STRESS, "TOTK_VK_REC_VERIFY": "1", "TOTK_VK_REC_VERIFY_DIE": "1", "TOTK_VK_REC_TEST_INJECT": "cache:5"}, "fault", "cache-stale"))
cases.append(("fault: a worker resolves a buffer 256 bytes off (VERIFY=1, VERIFY_DIE)", ("plain",),
              {**W3, **STRESS, "TOTK_VK_REC_VERIFY": "1", "TOTK_VK_REC_VERIFY_DIE": "1", "TOTK_VK_REC_TEST_INJECT": "resolve:40"}, "fault", "set mismatch"))
cases.append(("fault: a packet changes after dispatch (VERIFY=2, VERIFY_DIE)", ("plain",),
              {**W3, **STRESS, "TOTK_VK_REC_VERIFY": "2", "TOTK_VK_REC_VERIFY_DIE": "1", "TOTK_VK_REC_TEST_INJECT": "packet:7"}, "fault",
              "packet after-dispatch"))


def reaches_gpu(name, res):
    s = SUMMARY.search(res["out"]) if res else None
    ok = res is not None and res["rc"] == 1 and s and int(s.group(2)) > 0 and "ORACLE: draw" in res["err"]
    first = next((l for l in res["err"].splitlines() if l.startswith("ORACLE: draw")), "") if res else ""
    report(bool(ok), name, f"the GPU sees it ({s.group(2)} oracle failures): {first[:300]}" if ok else
           f"exit {res['rc'] if res else '-'}; the injected fault never reached the GPU\n" + (tail(res) if res else ""))


def counted(name, res):
    v = verify_counts(res["err"]) if res else None
    ok = v is not None and v["set"] >= 1 and res["rc"] == 1
    report(ok, name, f"[rec-verify] frame {v['frame']}: set mismatch {v['set']} (storage {v['storage']}, uniform-zero {v['uniform_zero']}, "
           f"other {v['other']}) of {v['sets']} sets; the run went on and the GPU saw the same fault" if ok else
           f"exit {res['rc'] if res else '-'}, counts {v}\n" + (tail(res, 20) if res else ""))


cases.append(("the same cache fault without VERIFY reaches the GPU", ("plain",), {**W3, **STRESS, "TOTK_VK_REC_TEST_INJECT": "cache:5"}, "gpu", None))
cases.append(("the resolve fault with VERIFY=3 and no VERIFY_DIE is counted", ("plain",),
              {**W3, **STRESS, "TOTK_VK_REC_VERIFY": "3", "TOTK_VK_REC_TEST_INJECT": "resolve:40"}, "count", None))

# P8 (docs/design/P8-recording-cost.md 4.2): R1 TOTK_VK_REC_PRERESET (a worker about to park resets its contexts of retired
# slots; the set cache cleared by a stamp), R2 TOTK_VK_REC_TAIL_DRAWS (a game submission's last stretch in small chunks; here
# every slot is one game submission, t_vkrecord_q1.c checks every chunk the recorder begins against the rule), M1's
# TOTK_VK_REC_PROFILE paths (Q1_PROFILE=1). Every run must trace as the reference and pass VERIFY; the pre-reset must have
# raced the slot's next generation for real (jobs that found their context pre-reset), and a pre-reset of a slot still in
# flight must reach the GPU (the negative control: the oracle sees sets used after their pool was reset).
P8LINE = re.compile(r"q1-p8: pre-resets (\d+), jobs on a pre-reset context (\d+), context resets in a job (\d+); tail chunks (\d+) of (\d+) chunks "
                    r"begun \(recorder (\d+)\), largest tail chunk (\d+), rule violations (\d+), draws-left mismatches (\d+), boundary left=T-1 (\d+) "
                    r"left=T (\d+) \(T (\d+), tail (\d+)\); submissions counted (\d+); profile: assembly ns (\d+), queued at the join (\d+) chunks (\d+) draws; "
                    r"refused (\d+), parks skipped in a last stretch (\d+), submissions ended at 0 (\d+), with draws left (\d+), walks stopped (\d+) "
                    r"\(test (\d+)\), taken at the join (\d+), tail at the join (\d+)")
M1WLINE = re.compile(r"\[rec-m1\] frame \d+, recording workers ms/frame .*?; timed draws ([\d.]+)/frame")
P8RLINE = re.compile(r"\[rec-p8\] frame \d+, per frame: pre-resets ([\d.]+) contexts .*?jobs that found their context pre-reset ([\d.]+), .*?tail chunks ([\d.]+)")


def p8_check(preset=0, tail=0, edges=False, profile=False, parks=False, threshold=None, refused=False):
    def check(res, s):
        m = P8LINE.search(res["out"])
        if not m: return ["no q1-p8 line"]
        (pre, prepared, job_resets, applied, begun, rec_tail, largest, bad, left_bad, e0, e1, T, t, subs, asm, qc, qd,
         refused_n, skipped, ended0, ended_left, stopped, stopped_test, taken, tail_join) = map(int, m.groups())
        p = []
        counting = tail or preset & 4
        if bad or left_bad: p.append(f"tail rule violations {bad}, draws-left mismatches {left_bad}")
        if not begun or (counting and not subs): p.append("no submission counted or no chunk checked")
        if not counting and subs: p.append(f"{subs} submissions counted with the count off")
        if counting and (ended_left or not ended0): p.append(f"submissions ended at 0 {ended0}, with draws left {ended_left} (the count must meet the walk)")
        if refused_n and not refused: p.append(f"{refused_n} pre-resets refused by the retirement check")
        if refused and not refused_n: p.append("the injected context was never refused")
        if tail and t != tail: p.append(f"tail {t}, expected {tail}")
        if threshold is not None and T != threshold: p.append(f"threshold {T}, expected {threshold}")
        if parks and (not stopped or stopped != stopped_test): p.append(f"walks stopped {stopped}, the test stopped {stopped_test}")
        if preset & 1:
            if not pre or not prepared: p.append(f"pre-resets {pre}, jobs on a pre-reset context {prepared}: the pre-reset never met the next generation")
            if preset & 4 and not skipped: p.append("the limited pre-reset never sat out a last stretch")
        elif pre or prepared: p.append(f"pre-resets {pre} / {prepared} with TOTK_VK_REC_PRERESET={preset}")
        if not job_resets and not (preset & 1): p.append("no context reset at all")
        if tail:
            if not applied: p.append("no tail chunk")
            if applied != rec_tail: p.append(f"tail chunks seen {applied}, the recorder counted {rec_tail}")
            if largest > tail: p.append(f"a tail chunk of {largest} draws (TAIL_DRAWS={tail})")
        elif applied or rec_tail: p.append(f"{applied} tail chunks with TAIL_DRAWS off")
        if edges and not (e0 and e1): p.append(f"boundary chunks left=T-1 {e0}, left=T {e1}: not both exercised")
        if (preset or tail) and not P8RLINE.search(res["err"]): p.append("no [rec-p8] line")
        if profile:
            w = M1WLINE.search(res["err"])
            if not w or float(w.group(1)) <= 0: p.append("no [rec-m1] worker line with timed draws")
            if not asm: p.append("no slot assembly read")
        return p
    return check


def both(*checks):
    return lambda res, s: [x for c in checks for x in c(res, s)]


PRE = dict(TOTK_VK_REC_PRERESET="1")
cases.append(("P8 R1: 3 workers + PRERESET=1 + VERIFY=3 + VERIFY_DIE (async, jitter, worker delays, random chunks)", ("plain", "san", "tsan"),
              {**W3, **VERIFY, **STRESS, **PRE}, "verify", both(concurrent, p8_check(preset=1))))
cases.append(("P8 R1: PRERESET=2 (stamp-cleared set cache only), 3 workers + VERIFY=3 + VERIFY_DIE", ("plain",),
              {**W3, **VERIFY, **STRESS, "TOTK_VK_REC_PRERESET": "2"}, "verify", both(concurrent, p8_check(preset=2))))
cases.append(("P8 R1: PRERESET=1 + descriptor stock, 2 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**VERIFY, **STRESS, **PRE, "TOTK_VK_REC_THREADS": "2", "TOTK_VK_REC_INLINE_DRAWS": "0", "TOTK_VK_DESC_STOCK": "1"}, "verify",
              both(concurrent, p8_check(preset=1))))
cases.append(("P8 R2 + M1: 3 workers + TAIL_DRAWS=32 + VERIFY=3 + VERIFY_DIE, profile paths (async, jitter, worker delays, random chunks)",
              ("plain", "san", "tsan"), {**W3, **VERIFY, **STRESS, "TOTK_VK_REC_TAIL_DRAWS": "32", "Q1_PROFILE": "1"}, "verify",
              both(concurrent, p8_check(tail=32, profile=True))))
cases.append(("P8 R2 boundaries: chunks of 32 (lead 3), TAIL_DRAWS=16, TAIL_FROM=21, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain",),
              {**W3, **VERIFY, "Q1_ASYNC": "1", "Q1_JITTER": "1", "TOTK_VK_REC_CHUNK_DRAWS": "32", "TOTK_VK_REC_LEAD_DRAWS": "3",
               "TOTK_VK_REC_TAIL_DRAWS": "16", "TOTK_VK_REC_TAIL_FROM": "21"}, "verify", both(concurrent, p8_check(tail=16, edges=True, threshold=21))))
cases.append(("P8 R2: TAIL_DRAWS=4 raised to 16, TAIL_FROM=512, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain",),
              {**W3, **VERIFY, **STRESS, "TOTK_VK_REC_TAIL_DRAWS": "4", "TOTK_VK_REC_TAIL_FROM": "512"}, "verify",
              both(concurrent, p8_check(tail=16, threshold=512))))
cases.append(("P8 R2: walks stopped at a wait and walked on (Q1_PARK=3), TAIL_DRAWS=32, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, "TOTK_VK_REC_TAIL_DRAWS": "32", "Q1_PARK": "3"}, "verify_own", both(concurrent, p8_check(tail=32, parks=True))))
cases.append(("P8 R1 limited: PRERESET=5 + TAIL_DRAWS=32, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, "TOTK_VK_REC_PRERESET": "5", "TOTK_VK_REC_TAIL_DRAWS": "32"}, "verify",
              both(concurrent, p8_check(preset=7, tail=32))))
cases.append(("P8 R1: PRERESET=1 + descriptor stock at a 1024-set ceiling + PUSH_LOCK=1, 2 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**VERIFY, **STRESS, **PRE, "TOTK_VK_REC_THREADS": "2", "TOTK_VK_REC_INLINE_DRAWS": "0", "TOTK_VK_DESC_STOCK": "1",
               "TOTK_VK_DESC_STOCK_MAX_SETS": "1024", "TOTK_VK_REC_PUSH_LOCK": "1"}, "verify", both(concurrent, p8_check(preset=1))))
cases.append(("P8 R1: PRERESET=1 + descriptor stock at a 64-set ceiling (pool resets inside the pre-reset), 2 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**VERIFY, **STRESS, **PRE, "TOTK_VK_REC_THREADS": "2", "TOTK_VK_REC_INLINE_DRAWS": "0", "TOTK_VK_DESC_STOCK": "1",
               "TOTK_VK_DESC_STOCK_MAX_SETS": "64"}, "verify", both(concurrent, p8_check(preset=1))))
cases.append(("P8 R1: PRERESET=1 + SERIAL=1 (the pre-reset under the serial lock too), 3 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, **PRE, "TOTK_VK_REC_SERIAL": "1"}, "verify", both(one_at_a_time, p8_check(preset=1))))
cases.append(("P8 R1 + R2 together: 3 workers + PRERESET=1 + TAIL_DRAWS=16 + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, **PRE, "TOTK_VK_REC_TAIL_DRAWS": "16"}, "verify", both(concurrent, p8_check(preset=1, tail=16))))
cases.append(("P8 fault: a park pre-resets a context whose slot is still in flight (no VERIFY): the GPU sees it", ("plain",),
              {**W3, **STRESS, **PRE, "TOTK_VK_REC_TEST_INJECT": "prereset"}, "gpu", None))
cases.append(("P8 fault: a context in flight let past the lease check (VERIFY_DIE): the retirement check stops it", ("plain",),
              {**W3, **STRESS, **PRE, "TOTK_VK_REC_VERIFY": "3", "TOTK_VK_REC_VERIFY_DIE": "1", "TOTK_VK_REC_TEST_INJECT": "preguard"}, "fault", "pre-reset refused"))
cases.append(("P8 fault: the same without VERIFY: refused and counted, the context left alone (the GPU sees nothing)", ("plain",),
              {**W3, **STRESS, **PRE, "TOTK_VK_REC_TEST_INJECT": "preguard"}, "clean", p8_check(preset=1, refused=True)))

C9 = dict(Q1_C9="1")
C9W = dict(TOTK_VK_REC_BIND_WORKER="1")
V19 = dict(TOTK_VK_REC_VERIFY="19", TOTK_VK_REC_VERIFY_DIE="1")
C9STRESS = {**W3, **C9, **C9W, **STRESS, "Q1_C9_CHURN": "1"}
cases.append(("C9 reference: 1 worker, every chunk inline, the walk binds uniforms and samplers itself", ("plain", "san"), {**REF, **C9}, "ref_c9", None))
cases.append(("C9 1 worker, every chunk inline, BIND_WORKER=1", ("plain",), {**REF, **C9, **C9W}, "c9", c9_checks(7, False)))
cases.append(("C9 3 workers + VERIFY=19 + VERIFY_DIE (async, jitter, worker delays, random chunks, registry churn)", ("plain", "san", "tsan"),
              {**C9STRESS, **V19}, "c9verify", c9_checks(7)))
for kinds in ("1", "2", "4"):
    cases.append((f"C9 BIND_KINDS={kinds}, 3 workers + VERIFY=19 + VERIFY_DIE", ("plain",), {**C9STRESS, **V19, "TOTK_VK_REC_BIND_KINDS": kinds},
                  "c9verify", c9_checks(int(kinds) if kinds != "4" else 0)))
cases.append(("C9 TOTK_VK_OFF=ds (no caches, no raw reuse), 2 workers + VERIFY=19 + VERIFY_DIE", ("plain",),
              {**C9STRESS, **V19, "TOTK_VK_REC_THREADS": "2", "TOTK_VK_OFF": "ds"}, "c9verify", c9_checks(3)))
for inject, verify, expect in (("c9snap", "1", "c9 uniform, fresh"), ("c9reuse", "1", "c9 reuse-stale"), ("c9samp", "17", "c9 oracle sampler"),
                               ("c9clean", "17", "c9 oracle uniform"), ("c9frozen", "17", "c9 oracle uniform")):
    cases.append((f"C9 fault {inject} (VERIFY={verify}, VERIFY_DIE)", ("plain", "san") if inject == "c9snap" else ("plain",),
                  {**C9STRESS, "TOTK_VK_REC_VERIFY": verify, "TOTK_VK_REC_VERIFY_DIE": "1", "TOTK_VK_REC_TEST_INJECT": inject,
                   **({"TOTK_VK_OFF": "ds"} if inject == "c9samp" else {})}, "fault", expect))   # c9samp: no push skip (its own check would see it first)
cases.append(("C9 fault c9snap without VERIFY reaches the GPU", ("plain",), {**C9STRESS, "TOTK_VK_REC_TEST_INJECT": "c9snap"}, "gpu", None))
cases.append(("C9 illegal: sampler ids re-registered while their slots are in flight (VERIFY=17, no DIE)", ("plain",),
              {**C9STRESS, "TOTK_VK_REC_VERIFY": "17", "Q1_C9_ILLEGAL": "1"}, "illegal", None))
cases.append(("P8 with C9: 3 workers + BIND_WORKER=1 + PRERESET=1 + TAIL_DRAWS=32 + VERIFY=19 + VERIFY_DIE, profile paths (registry churn)",
              ("plain", "tsan"), {**C9STRESS, **V19, **PRE, "TOTK_VK_REC_TAIL_DRAWS": "32", "Q1_PROFILE": "1"}, "c9verify",
              both(c9_checks(7), p8_check(preset=1, tail=32, profile=True))))

# P8 R7 (docs/design/p8-third/R7.md 6.1 item 2): the recorder's side of the delta freeze. Q1_R7_WALK=1 walks partial changes
# (its own references); Q1_R7=1 copies the unchanged texture / sampler elements from the committed range of the same pipeline's
# last fill in this chunk (vk_record_committed), =2 compares them; every run must trace as its reference and pass VERIFY,
# every probe for a range that must be refused (another chunk's, beyond the draw's mark, an aborted draw's) must be refused.
# Negative controls: the recorder handing out stale ranges (r7stale) while the walk skips its own chunk check, and the walk
# copying a changed element, must both reach the GPU.
R7LINE = re.compile(r"q1-r7: mode (\d+), partial changes (\d+); tries (\d+), taken (\d+), elements copied (\d+) \(with raw sampler ids (\d+)\), "
                    r"compared (\d+), mismatched (\d+); stale sources refused (\d+), live ranges refused (\d+); probes (\d+), refused (\d+); bug copies (\d+)")


def r7_check(mode=1, raw=False, nochunk=False):
    def check(res, s):
        m = R7LINE.search(res["out"])
        if not m: return ["no q1-r7 line"]
        _, partial, tries, taken, copied, rawn, compared, mism, refused, live, probes, prefused, bugs = map(int, m.groups())
        p = []
        if not partial or not tries or not taken: p.append(f"partial changes {partial}, tries {tries}, taken {taken}: R7 never exercised")
        if mode == 1 and not copied: p.append("nothing copied")
        if mode == 2 and not compared: p.append("nothing compared")
        if mism or live: p.append(f"mismatched {mism}, live ranges refused {live}")
        if not probes or probes != prefused: p.append(f"probes {probes}, refused {prefused}: a range that must be refused was handed out")
        if raw and not rawn: p.append("no raw sampler id copied")
        if nochunk and not refused: p.append("no stale source refused")
        if not nochunk and refused: p.append(f"{refused} sources refused with the walk's own chunk check on")
        return p
    return check


R7W = dict(Q1_R7_WALK="1")
cases.append(("P8 R7 reference: 1 worker, every chunk inline, Q1_R7_WALK=1", ("plain", "san"), {**REF, **R7W}, "ref_r7", None))
cases.append(("P8 R7: 3 workers + Q1_R7=1 + VERIFY=3 + VERIFY_DIE (async, jitter, worker delays, random chunks)", ("plain", "san", "tsan"),
              {**W3, **VERIFY, **STRESS, **R7W, "Q1_R7": "1"}, "r7verify", both(concurrent, r7_check())))
cases.append(("P8 R7 compare: Q1_R7=2, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain",), {**W3, **VERIFY, **STRESS, **R7W, "Q1_R7": "2"}, "r7verify",
              both(concurrent, r7_check(mode=2))))
cases.append(("P8 R7 + R1 + R2: PRERESET=1 + TAIL_DRAWS=16 + Q1_R7=1, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, **R7W, **PRE, "TOTK_VK_REC_TAIL_DRAWS": "16", "Q1_R7": "1"}, "r7verify",
              both(concurrent, r7_check(), p8_check(preset=1, tail=16))))
cases.append(("P8 R7: the walk skips its own chunk check (Q1_R7_NOCHUNK=1): the recorder refuses every stale source", ("plain",),
              {**W3, **VERIFY, **STRESS, **R7W, "Q1_R7": "1", "Q1_R7_NOCHUNK": "1"}, "r7verify", both(concurrent, r7_check(nochunk=True))))
cases.append(("P8 R7 fault r7stale + Q1_R7_NOCHUNK=1 (no VERIFY): the recorder hands out stale ranges, the GPU sees the copies", ("plain",),
              {**W3, **STRESS, **R7W, "Q1_R7": "1", "Q1_R7_NOCHUNK": "1", "TOTK_VK_REC_TEST_INJECT": "r7stale"}, "gpu", None))
cases.append(("P8 R7 fault Q1_R7_BUG=1 (the walk copies a changed element too, no VERIFY): the GPU sees it", ("plain",),
              {**W3, **STRESS, **R7W, "Q1_R7": "1", "Q1_R7_BUG": "1"}, "gpu", None))
cases.append(("P8 R7 C9 reference: 1 worker, every chunk inline, Q1_R7_WALK=1, the walk binds uniforms and samplers itself", ("plain", "san"),
              {**REF, **C9, **R7W}, "ref_r7c9", None))
cases.append(("P8 R7 with C9: BIND_WORKER=1 + Q1_R7=1, 3 workers + VERIFY=3 + VERIFY_DIE (registry churn)", ("plain", "tsan"),
              {**C9STRESS, **VERIFY, **R7W, "Q1_R7": "1"}, "r7c9verify", both(c9_checks(7, False), r7_check(raw=True))))
cases.append(("P8 R7 with C9: VERIFY=19 + VERIFY_DIE + Q1_R7=1 (an oracle: the walk compares, as vk_draw.c)", ("plain",),
              {**C9STRESS, **V19, **R7W, "Q1_R7": "1"}, "r7c9verify", both(c9_checks(7), r7_check(mode=2))))
cases.append(("P8 R7 fault Q1_R7_BITS0=1 in the C9 world (copied samplers without their C9 bit: raw ids taken as resolved, no VERIFY): the GPU sees it",
              ("plain",), {**C9STRESS, **R7W, "Q1_R7": "1", "Q1_R7_BITS0": "1"}, "gpu", None))

# P8 R6 (docs/design/p8-third/R6.md 5.1): the recorder's side work (vk_record_side_begin / vk_record_side_run) for nvn_vk.c's
# parallel snapshot copies. Q1_SIDE=1: a fork at every game submission's start (0-200 parts of 1-20 us, 1 in 20 forks none);
# every part must run exactly once before the walker returns, none after its fork is closed, and the recording must trace as
# the reference and pass VERIFY. Synchronous assembly leaves the workers idle at each fork (forks, parts run by workers);
# asynchronous assembly (the walker goes on while the last slot records, as TOTK_VK_REC_JOIN=handoff) must be refused while
# chunks are queued or taken. sidestall: workers asleep past their fork with its claim word, the walker paused between the
# next fork's values and its claim word: still nothing run twice. Negative controls: the walker not waiting (sidewait), a
# claim by read and write (sideclaim, also a TSan report), the reviewed split claim (sidesplit) must each be caught.
SIDELINE = re.compile(r"q1-side: forks (\d+) \(parts (\d+), without parts (\d+)\), refused (\d+) \(serial (\d+), open (\d+), workers recording (\d+)\); "
                      r"parts run by workers (\d+) \(recorder: walker (\d+), workers (\d+), workers that took a part (\d+)\); errors: not run (\d+), "
                      r"run twice (\d+), wrong cells (\d+), late (\d+); recorder: finished outside the fork (\d+), publication waits asleep (\d+), "
                      r"stalls that met the next fork (\d+), walker wait max ([\d.]+) us; forks opened while chunks were queued or taken (\d+), "
                      r"the walker's own shares (\d+)")


def side_counts(out):
    m = SIDELINE.search(out or "")
    if not m: return None
    g = m.groups()
    keys = ("forks parts zero refused serial open busy by_workers rec_walker rec_workers helpers missing twice cells late stale "
            "slept stalls").split()
    c = dict(zip(keys, map(int, g[:18]))); c["wait_max"] = float(g[18]); c["busy_open"] = int(g[19]); c["owns"] = int(g[20])
    return c


def side_check(serial=False, busy=False, stalls=False, workers=True, slept=False, busy_fault=False):
    def check(res, s):
        c = side_counts(res["out"])
        if not c: return ["no q1-side line"]
        p = []
        errors = {k: c[k] for k in ("missing", "twice", "cells", "late", "stale") if c[k]}
        if errors: p.append(f"side work errors {errors}")
        if serial:
            if c["forks"] or not c["serial"]: p.append(f"forks {c['forks']}, refused as serial {c['serial']}: SERIAL must refuse every fork")
            return p
        if not c["forks"] or not c["zero"]: p.append(f"forks {c['forks']}, without parts {c['zero']}: not exercised")
        if c["serial"] or c["open"]: p.append(f"refused as serial {c['serial']} / open {c['open']}")
        if c["rec_walker"] + c["rec_workers"] != c["parts"] or c["rec_workers"] != c["by_workers"]:
            p.append(f"parts {c['parts']}: the recorder counts walker {c['rec_walker']} + workers {c['rec_workers']}, the parts saw {c['by_workers']} by workers")
        if workers and not (c["by_workers"] and c["helpers"]): p.append("no part run by a worker: the parallel path never ran")
        if not c["owns"]: p.append("the walker's own share never ran (vk_record_side_run_with)")
        if busy and not c["busy"]: p.append("never refused with the workers recording")
        if busy_fault and (c["busy"] or not c["busy_open"]): p.append(f"refused as busy {c['busy']}, forks opened over chunks {c['busy_open']}: sidebusy not in effect")
        if not busy_fault and c["busy_open"]: p.append(f"{c['busy_open']} forks opened while chunks were queued or taken")
        if not busy and c["forks"] < 100: p.append(f"only {c['forks']} forks")
        if stalls and not c["stalls"]: p.append("no stalled worker met the next fork")
        if slept and not c["slept"]: p.append("no worker slept for a late publication (the 250-500 us forks)")
        return p
    return check


def side_fault(name, res, what):
    if res is None: print(f"SKIP {name}"); return
    c = side_counts(res["out"]); tsan = res["err"].count("WARNING: ThreadSanitizer")
    errors = c and c["missing"] + c["twice"] + c["cells"] + c["late"]
    ok = tsan > 0 if what == "tsan" else (res["rc"] == 1 and bool(errors) and "ORACLE: side work" in res["err"])
    first = next((l for l in res["err"].splitlines() if l.startswith("ORACLE: side work")), "")
    report(bool(ok), name, (f"{tsan} ThreadSanitizer reports" if what == "tsan" else
                            f"caught: not run {c['missing']}, run twice {c['twice']}, wrong cells {c['cells']}, late {c['late']}; {first[8:200]}")
           if ok else f"exit {res['rc']}, counts {c}, TSan {tsan}: the fault was not caught\n" + tail(res, 16))


SIDE = dict(Q1_SIDE="1")
SYNC = dict(Q1_JITTER="1", Q1_DELAY="200", TOTK_VK_REC_TEST_CHUNK_SEED="0x9e37")   # STRESS without the asynchronous assembly
cases.append(("P8 R6: Q1_SIDE=1, 3 workers + VERIFY=3 + VERIFY_DIE, synchronous assembly (idle workers at every fork, some asleep for a late publication; jitter, worker delays, random chunks)",
              ("plain", "san", "tsan"), {**W3, **VERIFY, **SYNC, **SIDE}, "verify", both(concurrent, side_check(slept=True))))
cases.append(("P8 R6: Q1_SIDE=1, asynchronous assembly (the last slot still recording at a fork, as TOTK_VK_REC_JOIN=handoff), 3 workers + VERIFY=3 + VERIFY_DIE",
              ("plain", "tsan"), {**W3, **VERIFY, **STRESS, **SIDE}, "verify", both(concurrent, side_check(busy=True))))
cases.append(("P8 R6 fault sidebusy (the busy refusal off: forks over queued and taken chunks), asynchronous assembly, 3 workers + VERIFY=3 + VERIFY_DIE: "
              "none refused as busy, forks opened over chunks, the recording still the reference's", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, **SIDE, "TOTK_VK_REC_TEST_INJECT": "sidebusy"}, "verify", both(concurrent, side_check(busy_fault=True))))
cases.append(("P8 R6: Q1_SIDE=1 + PRERESET=1 (pre-resets cut short by side work), 3 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **SYNC, **SIDE, **PRE}, "verify", both(concurrent, side_check(), p8_check(preset=1))))
for wb in ("1", "200"):
    cases.append((f"P8 R6: Q1_SIDE=1 + WAKE_BATCH={wb} ({'chained wakes' if wb == '1' else 'polling workers'}), 3 workers + VERIFY=3 + VERIFY_DIE", ("plain",),
                  {**W3, **VERIFY, **SYNC, **SIDE, "TOTK_VK_REC_WAKE_BATCH": wb}, "verify", both(concurrent, side_check())))
cases.append(("P8 R6: Q1_SIDE=1, THREADS=1 (one worker, no inline chunks) + VERIFY=3 + VERIFY_DIE", ("plain",),
              {**VERIFY, **SYNC, **SIDE, "TOTK_VK_REC_THREADS": "1", "TOTK_VK_REC_INLINE_DRAWS": "0"}, "verify", side_check()))
cases.append(("P8 R6: Q1_SIDE=1 + SERIAL=1: every fork refused", ("plain",), {**W3, **VERIFY, **SYNC, **SIDE, "TOTK_VK_REC_SERIAL": "1"}, "verify",
              both(one_at_a_time, side_check(serial=True))))
cases.append(("P8 R6: Q1_SIDE=1 + Q1_PARK=3 + TAIL_DRAWS=32 (walks stopped at a wait), 3 workers + VERIFY=3 + VERIFY_DIE", ("plain",),
              {**W3, **VERIFY, **SYNC, **SIDE, "TOTK_VK_REC_TAIL_DRAWS": "32", "Q1_PARK": "3"}, "verify_own", both(side_check(), p8_check(tail=32, parks=True))))
cases.append(("P8 R6: Q1_SIDE=1 + Q1_PROFILE=1 + TAIL_DRAWS=32 (M1's worker segments and join census beside side work), 3 workers + VERIFY=3 + VERIFY_DIE",
              ("plain", "tsan"), {**W3, **VERIFY, **SYNC, **SIDE, "TOTK_VK_REC_TAIL_DRAWS": "32", "Q1_PROFILE": "1"}, "verify",
              both(side_check(), p8_check(tail=32, profile=True))))
cases.append(("P8 R6 with C9: Q1_SIDE=1, BIND_WORKER=1 + VERIFY=19 + VERIFY_DIE (registry churn), synchronous assembly", ("plain", "tsan"),
              {**W3, **C9, **C9W, **SYNC, "Q1_C9_CHURN": "1", **V19, **SIDE}, "c9verify", both(c9_checks(7), side_check())))
cases.append(("P8 R6: sidestall (workers asleep past their fork, the next fork's claim word held back 100 us), 3 workers + VERIFY=3 + VERIFY_DIE",
              ("plain", "tsan"), {**W3, **VERIFY, **SYNC, **SIDE, "TOTK_VK_REC_TEST_INJECT": "sidestall"}, "verify", side_check(stalls=True)))
cases.append(("P8 R6 fault sidewait (the walker returns with parts still running, Q1_DELAY): caught", ("plain",),
              {**W3, **SYNC, **SIDE, "TOTK_VK_REC_TEST_INJECT": "sidewait"}, "side_fault", "errors"))
cases.append(("P8 R6 fault sideclaim (a part claimed by a read and a write): parts run twice", ("plain",),
              {**W3, **SYNC, **SIDE, "TOTK_VK_REC_TEST_INJECT": "sideclaim"}, "side_fault", "errors"))
cases.append(("P8 R6 fault sideclaim under TSan: the double run is a data race", ("tsan",),
              {**W3, **SYNC, **SIDE, "TOTK_VK_REC_TEST_INJECT": "sideclaim"}, "side_fault", "tsan"))
cases.append(("P8 R6 fault sidesplit (the reviewed claim: the count of parts apart from the word, done without its epoch) + the stall: caught",
              ("plain",), {**W3, **SYNC, **SIDE, "TOTK_VK_REC_TEST_INJECT": "sidesplit"}, "side_fault", "errors"))

# P8 R11a (docs/design/p8-third/R11.md 13.4): TOTK_VK_REC_JOIN=drained's walker side. Q1_DRAINED=1: after each handoff the
# walker joins by vk_record_drained; then nothing may be queued or taken and none of the slot's chunks unpublished, the walker
# must have gone on before its slot was queued (the submit thread paused 0-300 us after each take, Q1_SUBMIT_DELAY), the slots
# queued in seal order (every asynchronous run checks it), the GPU find nothing and the trace be the reference's. With R6's
# side work the workers are idle at every fork (none refused as busy, unlike the asynchronous assembly without the drain).
# Negative controls: the walker reusing a drained slot that is not queued yet (the GPU sees it), and reading a drained slot's
# assembly as m1_join would after a full join (R11.md D18: TSan reports the race with the submit thread's assembly).
DRLINE = re.compile(r"q1-drained: joins (\d+), waited (\d+), went on before the slot was queued (\d+); census not empty (\d+), chunks not recorded (\d+); "
                    r"queued out of seal order (\d+); walks into a slot not queued yet (\d+)")


def drained_check(side=False):
    def check(res, s):
        m = DRLINE.search(res["out"])
        if not m: return ["no q1-drained line"]
        joins, waited, early, census, undone, order, reused = map(int, m.groups())
        p = []
        if not joins: p.append("no drained join")
        if census or undone: p.append(f"after a drain: census not empty {census}, chunks not recorded {undone}")
        if order: p.append(f"{order} slots queued out of seal order")
        if reused: p.append(f"{reused} walks into a slot not queued yet")
        if not early: p.append("the walker never went on before its slot was queued: the drained path not exercised")
        if not waited: p.append("no drain ever waited for a worker")
        if side:
            c = side_counts(res["out"])
            if not c: p.append("no q1-side line")
            elif c["busy"]: p.append(f"{c['busy']} forks refused as busy right after a drain (the workers must be idle)")
        return p
    return check


def drained_fault(name, res, what):
    if res is None: print(f"SKIP {name}"); return
    m = DRLINE.search(res["out"]); s = SUMMARY.search(res["out"])
    tsan = res["err"].count("WARNING: ThreadSanitizer")
    first = next((l for l in res["err"].splitlines() if l.startswith("ORACLE:")), "")
    if what == "tsan":
        hit = next((l for l in res["err"].splitlines() if "vk_record_slot_assembly" in l), "")
        ok = tsan > 0 and bool(hit)
        text = f"{tsan} ThreadSanitizer reports, one in {hit.strip()[:160]}" if ok else f"exit {res['rc']}, {tsan} ThreadSanitizer reports, none in vk_record_slot_assembly"
    else:   # the reuse happened, and either vk_record.c's lease guard stops it or the GPU model sees it
        import signal
        reused = "its walk drained and not queued" in res["err"]
        guard = res["rc"] in (-signal.SIGABRT, 134) and "recorder slot reused before its secondary leases retired" in res["err"]
        gpu = (res["rc"] == 1 and s is not None and int(s.group(2)) > 0 and m is not None and int(m.group(7)) == 1 and bool(first)) or \
              (what == "lost" and "ORACLE: primary 0 of the slot was never ended" in res["err"])   # (its leases then stop a later walk)
        if what == "lost": guard = False
        ok = reused and (guard or gpu)
        text = ("caught by vk_record.c's lease guard (abort: recorder slot reused before its secondary leases retired)" if ok and guard else
                f"the GPU sees it ({s.group(2) + ' oracle failures' if s else 'then a later walk stopped by the lease guard'}): {first[8:220]}" if ok else
                f"exit {res['rc']}, reuse {'made' if reused else 'never made'}, summary {s.group(0) if s else None}, drained {m.group(0) if m else None}: not caught")
    report(ok, name, text if ok else text + "\n" + tail(res, 16))


DR = dict(Q1_DRAINED="1", Q1_SUBMIT_DELAY="300")
cases.append(("P8 R11a: drained joins (Q1_DRAINED=1, the submit thread paused 0-300 us after each take), 3 workers + VERIFY=3 + VERIFY_DIE "
              "(async, jitter, worker delays, random chunks)", ("plain", "san", "tsan"), {**W3, **VERIFY, **STRESS, **DR}, "verify",
              both(concurrent, drained_check())))
cases.append(("P8 R11a with C9, R1, R2 and the profile paths: drained, BIND_WORKER=1 + PRERESET=1 + TAIL_DRAWS=32 + VERIFY=19 + VERIFY_DIE "
              "(registry churn)", ("plain", "tsan"), {**C9STRESS, **V19, **PRE, **DR, "TOTK_VK_REC_TAIL_DRAWS": "32", "Q1_PROFILE": "1"}, "c9verify",
              both(c9_checks(7), p8_check(preset=1, tail=32, profile=True), drained_check())))
cases.append(("P8 R11a with R6: Q1_SIDE=1, drained joins leave the workers idle at every fork, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, **SIDE, **DR}, "verify", both(concurrent, side_check(), drained_check(side=True))))
cases.append(("P8 R11a: walks stopped at a wait (Q1_PARK=3) + TAIL_DRAWS=32, drained, 3 workers + VERIFY=3 + VERIFY_DIE", ("plain", "tsan"),
              {**W3, **VERIFY, **STRESS, **DR, "TOTK_VK_REC_TAIL_DRAWS": "32", "Q1_PARK": "3"}, "verify_own",
              both(concurrent, p8_check(tail=32, parks=True), drained_check())))
cases.append(("P8 R11a fault: the walker reuses a drained slot that is not queued yet (Q1_DRAINED_REUSE=40, no VERIFY): caught",
              ("plain", "san"), {**W3, **STRESS, **DR, "Q1_DRAINED_REUSE": "40"}, "drained_fault", "gpu"))
cases.append(("P8 R11a fault: the reuse walks nothing (Q1_DRAINED_REUSE_EMPTY=1: no context, no lease guard): the GPU sees the drained slot's lost work",
              ("plain",), {**W3, **STRESS, **DR, "Q1_DRAINED_REUSE": "40", "Q1_DRAINED_REUSE_EMPTY": "1"}, "drained_fault", "lost"))
cases.append(("P8 R11a fault: a drained slot's assembly read right after the drain, as m1_join would (R11.md D18): TSan reports the race",
              ("tsan",), {**W3, **STRESS, **DR, "Q1_DRAINED_M1READ": "1"}, "drained_fault", "tsan"))

t_all = time.time()
exes = {}
for variant in ("plain", "san"):   # P6 C9 unit tests: the pure headers
    if a.only and a.only not in "t_c9_units": break
    unit = build(variant, [HERE / "t_c9_units.c"], "t_c9_units")
    if not unit: report(False, f"t_c9_units build {variant}", "compile or link failed"); continue
    r = subprocess.run([str(unit)], capture_output=True, text=True, errors="replace", timeout=600,
                       env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1", "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"})
    for line in r.stdout.splitlines():
        if line.startswith(("PASS ", "FAIL ")): report(line.startswith("PASS "), f"{line[5:].split(':')[0]} [{variant}]", line.split(":", 1)[1].strip() if ":" in line else "")
    if r.returncode and "FAIL " not in r.stdout: report(False, f"t_c9_units [{variant}]", f"exit {r.returncode}\n" + r.stderr[-2000:])


def c9nv():
    """review of C9 item 1: nvn_vk.c's side (vk_c9_nv.inc) run against nvn_vk.c's own uniform log / snapshot / rename code"""
    gen = work / "t_c9nv.c"
    for f in ("t_c9nv_pre.h", "t_c9nv_main.inc"): shutil.copyfile(HERE / f, work / f)
    g = subprocess.run([sys.executable, "-B", str(HERE / "c9nv_gen.py"), str(S / "android/gfx"), str(gen)], capture_output=True, text=True)
    if g.returncode: report(False, "t_c9nv generation (c9nv_gen.py)", (g.stdout + g.stderr)[-2000:]); return
    base = ["gcc", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare", "-Wno-unused-function", "-Wno-unused-variable",
            "-Wno-missing-field-initializers", "-Wno-misleading-indentation", "-D_GNU_SOURCE", "-pthread", "-DTOTK_GAME_MKW=1", "-DGAME_NS2=1", "-DGPU_VK",
            "-I" + str(work), "-I" + str(S / "android/gfx")]
    env = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1", "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
           "TSAN_OPTIONS": "halt_on_error=1"}
    plain = None
    for variant, seeds, steps in (("plain", ("1", "2", "3"), "200000"), ("san", ("4",), "200000"), ("tsan", ("5",), "60000")):
        if a.quick and variant == "tsan": continue
        exe = work / f"t_c9nv-{variant}"
        b = subprocess.run(base + VARIANTS[variant][1] + [str(gen), "-o", str(exe)], capture_output=True, text=True)
        for l in [l for l in b.stderr.splitlines() if "warning:" in l][:10]: print("  [warning]", l)
        if b.returncode: report(False, f"t_c9nv build {variant}", b.stderr[-3000:]); continue
        if variant == "plain": plain = exe
        pre = tsan_runner() if variant == "tsan" else []
        if pre is None: print(f"SKIP t_c9nv [{variant}]: TSan needs setarch -R"); continue
        for seed in seeds:
            r = subprocess.run(pre + [str(exe), seed, steps], capture_output=True, text=True, errors="replace", timeout=900, env=env)
            for line in r.stdout.splitlines():
                if line.startswith(("PASS ", "FAIL ")): report(line.startswith("PASS "), f"t_c9nv {line[5:].split(':')[0]} [{variant}, seed {seed}]", line.split(":", 1)[1].strip()[:600] if ":" in line else "")
            if r.returncode and "FAIL " not in r.stdout: report(False, f"t_c9nv [{variant}, seed {seed}]", f"exit {r.returncode}\n" + (r.stdout + r.stderr)[-2500:])
            if "WARNING: ThreadSanitizer" in r.stderr: report(False, f"t_c9nv [{variant}, seed {seed}]", "ThreadSanitizer report\n" + r.stderr[-2500:])
    if plain:   # the negative control: comparing ranges the clean map calls dirty must find differences (the comparison can fail)
        r = subprocess.run([str(plain), "7", "100000"], capture_output=True, text=True, errors="replace", timeout=900, env={**env, "T_C9NV_IGNORE_CLEAN": "1"})
        m = re.search(r"FAIL worker rule = walker's own path .*?: (\d+) deferrable bindings, (\d+) differ", r.stdout)
        report(bool(m) and int(m.group(2)) > 0 and r.returncode == 1, "t_c9nv negative control (dirty ranges deferred too must differ)",
               f"{m.group(2)} of {m.group(1)} differ, as they must" if m else "no difference found\n" + r.stdout[-1500:])


if not a.only or a.only in "t_c9nv": c9nv()


def unit_lines(r, variant, prefix=""):
    for line in r.stdout.splitlines():
        if line.startswith(("PASS ", "FAIL ")): report(line.startswith("PASS "), f"{prefix}{line[5:].split(':')[0]} [{variant}]", line.split(":", 1)[1].strip() if ":" in line else "")


SANENV = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1", "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"}


def r7_units():
    """P8 R7 (R7.md 6.1 item 1): vk_r7_rules.h; the negative control's classification and copy must both fail"""
    for variant in ("plain", "san"):
        unit = build(variant, [HERE / "t_r7_units.c"], "t_r7_units")
        if not unit: report(False, f"t_r7_units build {variant}", "compile or link failed"); continue
        r = subprocess.run([str(unit)], capture_output=True, text=True, errors="replace", timeout=600, env=SANENV)
        unit_lines(r, variant)
        if r.returncode and "FAIL " not in r.stdout: report(False, f"t_r7_units [{variant}]", f"exit {r.returncode}\n" + r.stderr[-2000:])
    bad = build("plain", [HERE / "t_r7_units.c"], "t_r7_units_bad", ["-DR7_UNITS_BAD"])
    if not bad: report(False, "t_r7_units negative control build", "compile or link failed"); return
    r = subprocess.run([str(bad)], capture_output=True, text=True, errors="replace", timeout=600)
    fails = [l[5:].split(":")[0] for l in r.stdout.splitlines() if l.startswith("FAIL ")]
    report(r.returncode == 1 and "r7 classes" in fails and "r7 apply" in fails, "t_r7_units negative control (uniforms copyable, one element too many)",
           f"failed as it must: {', '.join(fails)}" if r.returncode == 1 and "r7 classes" in fails and "r7 apply" in fails else "did not fail\n" + r.stdout[-1500:])


R7WALK = re.compile(r"r7-walk: mode (\d+) .*?taken (\d+); copied (\d+) .*?compared (\d+) \(texture (\d+), combined (\d+), sampler (\d+); memo hit (\d+) miss (\d+) "
                    r"none (\d+)\); .*?compared stages (\d+), audited (\d+), mismatched (\d+), raced (\d+), moved (\d+); verify fails (\d+), stale asks (\d+)")
R7WALK_GONE = re.compile(r"r7-walk: .*?gone (\d+)\)")


def r7_walk():
    """P8 R7 (R7.md 6.2, the review: lifted, not all of vk_draw.c): the real record_stage_impl over a random walk, its summaries in
    every mode against mode 0's, the counts, and the faults the comparisons and summaries must see"""
    gen = work / "t_r7_walk.c"
    for f in ("t_r7_walk_pre.h", "t_r7_walk_main.inc"): shutil.copyfile(HERE / f, work / f)
    g = subprocess.run([sys.executable, "-B", str(HERE / "r7_gen.py"), str(S / "android/gfx"), str(gen)], capture_output=True, text=True)
    if g.returncode: report(False, "t_r7_walk generation (r7_gen.py)", (g.stdout + g.stderr)[-2000:]); return
    # the final review: R7 off against HEAD's own vk_draw.c and vk_draw_c9.inc (r7_gen.py --head)
    head_exe, hsrc = None, {}
    for f in ("vk_draw.c", "vk_draw_c9.inc"):
        h = subprocess.run(["git", "-c", "safe.directory=*", "-C", str(MN.parent), "show", f"HEAD:native-harmonyos/overlay/android/gfx/{f}"], capture_output=True)
        if h.returncode == 0 and h.stdout: hsrc[f] = work / f"r7head-{f}"; hsrc[f].write_bytes(h.stdout)
    if len(hsrc) == 2:
        gh = subprocess.run([sys.executable, "-B", str(HERE / "r7_gen.py"), str(S / "android/gfx"), str(work / "t_r7_walk_head.c"), "--head",
                             str(hsrc["vk_draw.c"]), str(hsrc["vk_draw_c9.inc"])], capture_output=True, text=True)
        if gh.returncode == 0: head_exe = build("plain", [work / "t_r7_walk_head.c"], "t_r7_walk_head")
        if not head_exe: report(False, "t_r7_walk HEAD's vk_draw.c (git show HEAD, r7_gen.py --head)", (gh.stdout + gh.stderr)[-2000:])
    else: report(False, "t_r7_walk HEAD's vk_draw.c (git show HEAD)", "git show failed")
    for variant in ("plain", "san"):
        exe = build(variant, [gen], "t_r7_walk")
        if not exe: report(False, f"t_r7_walk build {variant}", "compile or link failed"); continue
        seeds = ("0x51a7c0de", "0x2545f491") if variant == "plain" else ("0x9e3779b9",)
        for seed in seeds:
            def go(tag, exe_=None, **env):
                out = work / f"r7walk-{variant}-{seed}-{tag}.txt"
                e = {k: v for k, v in SANENV.items() if not k.startswith(("TOTK_VK_REC_", "T_R7_", "TOTK_VK_OFF"))}
                e.update(T_R7_SEED=seed, T_R7_DRAWS="40000" if variant == "plain" else "20000", **env)
                r = subprocess.run([str(exe_ or exe), str(out)], capture_output=True, text=True, errors="replace", timeout=900, env=e)
                m = R7WALK.search(r.stdout); gone = R7WALK_GONE.search(r.stdout)
                c = dict(zip("mode taken copied compared ctex ccomb csamp hit miss none stages audited mismatched raced moved fails stale".split(),
                             map(int, m.groups()))) if m else None
                if c: c["gone"] = int(gone.group(1)) if gone else -1
                return dict(rc=r.returncode, c=c, sum=out.read_bytes() if out.exists() else b"", err=r.stderr, out=r.stdout)

            def same(x, y): return x["sum"] == y["sum"] and len(x["sum"]) > 0
            label = f"[{variant}, seed {seed}]"
            base = {k: go(f"base{k}", T_R7_KINDS=k) for k in ("3", "1", "2")}
            if any(b["rc"] or not b["c"] for b in base.values()):
                report(False, f"t_r7_walk mode 0 {label}", "\n".join(b["err"][-800:] + b["out"][-400:] for b in base.values())); continue
            def ok_run(name, r, ref, want, text=""):
                c = r["c"]; probs = []
                if r["rc"]: probs.append(f"exit {r['rc']}")
                if not c: probs.append("no r7-walk line")
                elif ref is not None and not same(r, ref): probs.append("summary differs from mode 0")
                if c: probs += [w for w in want(c) if w]
                if "runtime error:" in r["err"] or "AddressSanitizer" in r["err"]: probs.append("sanitizer report")
                report(not probs, f"t_r7_walk {name} {label}", (text.format(**c) if c and not probs else "; ".join(probs) + "\n" + r["err"][-1200:] + r["out"][-600:]))
            b3 = base["3"]
            if head_exe and variant == "plain":   # R7 off (unset, 0, an ignored value) = HEAD's code: every stage's descriptors and freeze memo
                for k in ("3", "1", "2"):
                    hd = go(f"head{k}", exe_=head_exe, T_R7_KINDS=k)
                    offs = {"unset": base[k], "0": go(f"zero{k}", TOTK_VK_REC_FREEZE_DELTA="0", T_R7_KINDS=k),
                            "5": go(f"five{k}", TOTK_VK_REC_FREEZE_DELTA="5", T_R7_KINDS=k)}
                    hm = re.search(r"r7-walk-head: .*?stages (\d+) \(freeze hits (\d+) misses (\d+)\)", hd["out"])
                    ok = hd["rc"] == 0 and hm and all(same(o, hd) and o["c"] and o["c"]["mode"] == 0 for o in offs.values())
                    report(bool(ok), f"t_r7_walk R7 off (unset / 0 / 5) = HEAD's vk_draw.c, BIND_KINDS={k} {label}",
                           f"summaries equal ({len(hd['sum'])} bytes: every frozen stage's descriptor bytes, C9 bits and freeze-memo slot); "
                           f"{hm.group(1)} stages, freeze hits {hm.group(2)}, misses {hm.group(3)}" if ok else
                           f"differ or failed: HEAD rc {hd['rc']}, " + ", ".join(f"{n}: same {same(o, hd)}" for n, o in offs.items()) + "\n" + hd["err"][-800:] + hd["out"][-400:])
            r = go("m1", TOTK_VK_REC_FREEZE_DELTA="1", T_R7_DIE="1")
            ok_run("FREEZE_DELTA=1 = mode 0", r, b3, lambda c: [not c["taken"] and "nothing taken", not c["copied"] and "nothing copied",
                   (c["mismatched"] or c["fails"] or c["gone"]) and f"mismatched {c['mismatched']}, verify fails {c['fails']}, gone {c['gone']}"],
                   "summaries equal; {taken} stages took R7, {copied} elements copied, source gone {gone}")
            r = go("m2", TOTK_VK_REC_FREEZE_DELTA="2", T_R7_DIE="1")
            ok_run("FREEZE_DELTA=2 (audit) = mode 0", r, b3, lambda c: [not c["compared"] and "nothing compared", c["copied"] and "copied in audit mode",
                   (c["mismatched"] or c["raced"] or c["moved"]) and f"mismatched {c['mismatched']}, raced {c['raced']}, moved {c['moved']}",
                   c["hit"] + c["miss"] + c["none"] != c["ctex"] + c["ccomb"] and "memo notes do not add up"],
                   "summaries equal; {compared} elements compared in {stages} stages, 0 mismatched; their full lookups: memo hit {hit}, miss {miss}")
            r = go("audit", TOTK_VK_REC_FREEZE_DELTA="1", TOTK_VK_REC_FREEZE_DELTA_AUDIT="3", T_R7_DIE="1")
            ok_run("FREEZE_DELTA=1 + AUDIT=3 = mode 0", r, b3, lambda c: [not (c["audited"] and c["copied"] and c["compared"]) and "audit not exercised",
                   c["mismatched"] and "mismatches"], "summaries equal; {copied} copied, {audited} stages audited ({compared} elements), 0 mismatched")
            r = go("oracle", TOTK_VK_REC_FREEZE_DELTA="1", T_R7_ORACLE="1", T_R7_DIE="1")
            ok_run("FREEZE_DELTA=1 + VERIFY bit 16 (oracle): compared, not copied", r, b3, lambda c: [c["copied"] and "copied with an oracle",
                   not c["stages"] and "nothing compared", c["mismatched"] and "mismatches"], "summaries equal; {stages} stages compared, none copied")
            r = go("prof", TOTK_VK_REC_FREEZE_DELTA="1", TOTK_VK_REC_BIND_PROFILE="1", TOTK_VK_REC_PROFILE_RATE="4")
            ok_run("FREEZE_DELTA=1 + BIND_PROFILE=1 (C9-0 timing)", r, b3, lambda c: [("r7-copy" not in r["err"] or "r7-full" not in r["err"]) and "no r7 categories in [rec-bind]"],
                   "summaries equal; [rec-bind] lists r7-plan / r7-copy / r7-full")
            for k in ("1", "2"):
                r = go(f"k{k}", TOTK_VK_REC_FREEZE_DELTA="1", T_R7_KINDS=k)
                ok_run(f"FREEZE_DELTA=1, BIND_KINDS={k}", r, base[k], lambda c: [not c["copied"] and "nothing copied"], "summaries equal; {copied} copied")
            race0 = go("race0", T_R7_RACE="1")
            r = go("race2", TOTK_VK_REC_FREEZE_DELTA="2", T_R7_RACE="1", T_R7_DIE="1")
            ok_run("races (another thread moves identities mid-walk): FREEZE_DELTA=2 = mode 0, raced apart", r, race0,
                   lambda c: [not c["raced"] and "no race classified", c["mismatched"] and "a race counted as a mismatch"],
                   "summaries equal; {raced} stages raced, 0 mismatched")
            # negative controls: each fault must change the summary in mode 1 and be found by mode 2's comparison
            for inject, what in (("r7ident", "identity revision not checked"), ("r7uniform", "uniforms copied too"),
                                 ("r7key", "the rest of the key not compared: registry, samplers, spans... as if unchanged")):
                r1 = go(f"{inject}1", TOTK_VK_REC_FREEZE_DELTA="1", TOTK_VK_REC_TEST_INJECT=inject)
                r2 = go(f"{inject}2", TOTK_VK_REC_FREEZE_DELTA="2", TOTK_VK_REC_TEST_INJECT=inject)
                d = go(f"{inject}d", TOTK_VK_REC_FREEZE_DELTA="2", TOTK_VK_REC_TEST_INJECT=inject, T_R7_DIE="1")
                ok = r1["c"] and not same(r1, b3) and r2["c"] and same(r2, b3) and r2["c"]["mismatched"] > 0 and d["rc"] != 0 and "T_R7_DIE stops" in d["err"]
                report(bool(ok), f"t_r7_walk fault {inject} ({what}) {label}",
                       f"mode 1 summary differs, mode 2 finds {r2['c']['mismatched']} mismatches (summary equal), with T_R7_DIE the first one stops the run"
                       if ok else f"not seen: mode 1 same {same(r1, b3)}, mode 2 {r2['c']}, die rc {d['rc']}\n" + r1["err"][-600:])
            r1 = go("chunk1", TOTK_VK_REC_FREEZE_DELTA="1", TOTK_VK_REC_TEST_INJECT="r7chunk")
            rh = go("chunkh", TOTK_VK_REC_FREEZE_DELTA="1", TOTK_VK_REC_TEST_INJECT="r7chunk", T_R7_HONEST="1")
            ok = r1["c"] and not same(r1, b3) and rh["c"] and same(rh, b3) and rh["c"]["gone"] > 0 and rh["c"]["fails"] == rh["c"]["gone"]
            report(bool(ok), f"t_r7_walk fault r7chunk (no chunk check in r7_plan) {label}",
                   f"with the recorder's check off too the summary differs; with it on, {rh['c']['gone']} stale sources refused (source gone, each a verify failure), summary equal"
                   if ok else f"not as expected: stale {r1['c']}, honest {rh['c']}\n" + rh["err"][-600:])


if not a.only or a.only in "t_r7_units": r7_units()


def r11_units():
    """P8 R11a (R11.md 13.4): vk_r11.h; the negative control without the A1 rule must fail both checks"""
    for variant in ("plain", "san"):
        unit = build(variant, [HERE / "t_r11_units.c"], "t_r11_units")
        if not unit: report(False, f"t_r11_units build {variant}", "compile or link failed"); continue
        r = subprocess.run([str(unit)], capture_output=True, text=True, errors="replace", timeout=600, env=SANENV)
        unit_lines(r, variant)
        if r.returncode and "FAIL " not in r.stdout: report(False, f"t_r11_units [{variant}]", f"exit {r.returncode}\n" + r.stderr[-2000:])
    bad = build("plain", [HERE / "t_r11_units.c"], "t_r11_units_bad", ["-DR11_UNITS_BAD"])
    if not bad: report(False, "t_r11_units negative control build", "compile or link failed"); return
    r = subprocess.run([str(bad)], capture_output=True, text=True, errors="replace", timeout=600)
    fails = [l[5:].split(":")[0] for l in r.stdout.splitlines() if l.startswith("FAIL ")]
    ok = r.returncode == 1 and "r11a gate" in fails and "r11a refused" in fails
    report(ok, "t_r11_units negative control (the gate without its A1 rule)", f"failed as it must: {', '.join(fails)}" if ok else "did not fail\n" + r.stdout[-1500:])


if not a.only or a.only in "t_r11_units": r11_units()
if not a.only or a.only in "t_r7_walk": r7_walk()
TM_FIELDS = {"r3": r"t_texmemo: R3 (\d+)", "lookups": r"lookups (\d+)", "hits": r"memo hits (\d+)", "misses": r"misses (\d+), uncached",
             "retire": r"retirements (\d+)", "mism": r"truth mismatches (\d+)", "checked": r"\(checked (\d+)", "skipped": r"concurrent skipped (\d+)",
             "persub": r"per-submission misses (\d+)", "unrouted": r"unrouted kept (\d+)", "dups": r"duplicate keys (\d+)", "counterr": r"count errors (\d+)",
             "passed": r"r3 passed (\d+)", "refused": r"refused (\d+) \(generation", "inelig": r"not eligible (\d+)", "lowered": r"lowered (\d+)",
             "cls": r"oracle class (\d+)", "clsskip": r"oracle class \d+ \(skipped (\d+)\)", "old": r" old (\d+) \(skipped", "oldskip": r" old \d+ \(skipped (\d+)\)",
             "late_whole": r"late whole (\d+)", "late_rebuilt": r"late rebuilt (\d+)", "released": r"released (\d+)", "reused": r"reused (\d+)",
             "skipself": r"of them for the lookup's own change (\d+)",
             "evicted": r"evicted (\d+), rebuilt", "upgraded": r"upgraded (\d+)", "game": r"game events (\d+)"}
TM_BAD = ("mism", "persub", "unrouted", "dups", "counterr")


def texmemo():
    """P8 R3 (R3.md 6.1, the review's points): the texture lookup chain lifted from vk_res.c (and HEAD's for the equivalence)"""
    for f in ("t_texmemo_pre.h", "t_texmemo_world.h", "t_texmemo_main.inc"): shutil.copyfile(HERE / f, work / f)
    gen, genh, headc = work / "t_texmemo.c", work / "t_texmemo_head.c", work / "vk_res.head.c"
    g = subprocess.run([sys.executable, "-B", str(HERE / "texmemo_gen.py"), str(S / "android/gfx/vk_res.c"), str(S / "android/gfx/vk_int.h"), str(gen)], capture_output=True, text=True)
    if g.returncode: report(False, "t_texmemo generation (texmemo_gen.py)", (g.stdout + g.stderr)[-2000:]); return
    h = subprocess.run(["git", "-c", "safe.directory=*", "-C", str(MN.parent), "show", "HEAD:native-harmonyos/overlay/android/gfx/vk_res.c"], capture_output=True)
    headok = h.returncode == 0 and h.stdout
    if headok:
        headc.write_bytes(h.stdout)
        g = subprocess.run([sys.executable, "-B", str(HERE / "texmemo_gen.py"), str(headc), str(S / "android/gfx/vk_int.h"), str(genh), "--head"], capture_output=True, text=True)
        headok = g.returncode == 0
    if not headok: report(False, "t_texmemo HEAD's vk_res.c (git show HEAD, texmemo_gen.py --head)", (h.stderr.decode(errors="replace") + g.stdout + g.stderr)[-2000:])
    more = ["-I" + str(work), "-Wno-unused-variable"]
    exe = {v: build(v, [gen], "t_texmemo", more) for v in ("plain", "san", "tsan") if not (a.quick and v == "tsan")}
    for v, e in exe.items():
        if not e: report(False, f"t_texmemo build {v}", "compile or link failed")
    head = build("plain", [genh], "t_texmemo_head", more) if headok else None
    head_tsan = build("tsan", [genh], "t_texmemo_head", more) if headok and not a.quick else None   # the final review: HEAD's under game threads too

    def go(variant, tag, trace=False, timeout=900, exe_=None, **env):
        x = exe_ or exe.get(variant)
        if not x: return None
        e = {k: v for k, v in os.environ.items() if not k.startswith(("TOTK_", "T_TM_"))}
        e.update(TOTK_VK_TEX_MEMO="1", ASAN_OPTIONS="detect_leaks=0:abort_on_error=1", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1",
                 TSAN_OPTIONS="halt_on_error=0:report_signal_unsafe=0")
        e.update({k: str(v) for k, v in env.items()})
        tr = work / f"tm-{tag}-{variant}.bin"
        if trace: e["T_TM_TRACE"] = str(tr)
        cmd = [str(x)]
        if variant == "tsan":
            pre = tsan_runner()
            if pre is None: return None
            cmd = pre + cmd
        try: r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout, env=e)
        except subprocess.TimeoutExpired: return dict(rc="timeout", out="", err="", c=None, trace=b"")
        line = [l for l in r.stdout.splitlines() if l.startswith("t_texmemo: R3")]
        c = {k: int(re.search(p, line[-1]).group(1)) for k, p in TM_FIELDS.items()} if line else None
        return dict(rc=r.returncode, out=r.stdout, err=r.stderr, c=c, trace=tr.read_bytes() if trace and tr.exists() else b"")

    def sanitized(r): return any(s in r["err"] for s in ("runtime error:", "AddressSanitizer", "WARNING: ThreadSanitizer"))

    def clean(name, r, want=lambda c: [], text="{lookups} lookups: memo hits {hits}, misses {misses}, retirements {retire}; re-checks passed {passed}, "
                                                 "refused {refused}, not eligible {inelig}, lowered {lowered}; oracle class {cls} (skipped {clsskip}), old {old} "
                                                 "(skipped {oldskip}); truth checked {checked}, 0 wrong; per-submission, late-route, set and count checks 0"):
        if r is None: print(f"SKIP {name}: not run (no TSan here)", flush=True); return None
        c, probs = r["c"], []
        if r["rc"] != 0: probs.append(f"exit {r['rc']}")
        if not c: probs.append("no t_texmemo line")
        else: probs += [f"{k} {c[k]}" for k in TM_BAD if c[k]] + [w for w in want(c) if w]
        if sanitized(r): probs.append("sanitizer report")
        report(not probs, name, text.format(**c) if not probs else "; ".join(probs) + "\n" + r["err"][-1500:] + r["out"][-500:])
        return c

    def died(r, msg):   # aborted with msg, and the harness saw nothing wrong before the abort (the oracle caught the first one)
        return r is not None and r["rc"] not in (0, 1) and msg in r["err"] and "truth mismatch" not in r["err"][:r["err"].index(msg)]

    # 1. TOTK_VK_TEX_MEMO_R3 unset / 0 / ignored bits: the same answers and memo counts as HEAD's vk_res.c (R3.md 3)
    if head:
        for seed, env in (("1", {}), ("2", dict(T_TM_PROFILE="1")), ("3", dict(TOTK_VK_TEXGEN_CHECK="1")), ("4", dict(T_TM_REUSE="1")),
                          ("5", dict(TOTK_VK_TEX_MEMO_R3="0")), ("6", dict(TOTK_VK_TEX_MEMO_R3="8")), ("7", dict(TOTK_VK_TEX_MEMO="0"))):
            rh = go("plain", f"h{seed}", True, exe_=head, T_TM_SEED=seed, **env); rn = go("plain", f"n{seed}", True, T_TM_SEED=seed, **env)
            key = ("lookups", "hits", "misses", "retire", "mism", "persub", "unrouted", "counterr", "released", "late_whole", "late_rebuilt")
            ok = rh and rn and rh["rc"] == 0 and rn["rc"] == 0 and rh["c"] and rn["c"] and rh["trace"] == rn["trace"] and len(rn["trace"]) > 0 and \
                all(rh["c"][k] == rn["c"][k] for k in key) and rn["c"]["r3"] == 0
            label = " ".join(f"{k}={v}" for k, v in env.items()) or "unset"
            report(bool(ok), f"t_texmemo R3 off ({label}) = HEAD's vk_res.c [plain, seed {seed}]",
                   f"traces equal ({len(rn['trace'])} bytes: every answer and each frame's memo counts and causes); {rn['c']['lookups']} lookups, hits {rn['c']['hits']}, "
                   f"misses {rn['c']['misses']}, 0 wrong" if ok else f"differ or failed: rc {rh and rh['rc']} / {rn and rn['rc']}, traces equal "
                   f"{bool(rh and rn and rh['trace'] == rn['trace'])}\n" + (rn["err"][-800:] if rn else "") + (rh["err"][-400:] if rh else ""))
    # HEAD's vk_res.c and R3 off under two game threads (TSan): the truth before or after, the lookup's own changes counted (the final review)
    thr = dict(T_TM_THREADS="2", T_TM_FRAMES="40", T_TM_LOOKUPS="300")
    for seed in ("18", "19"):
        for tag, x, env in (("HEAD's vk_res.c", head_tsan, {}), ("R3 off", None, dict(TOTK_VK_TEX_MEMO_R3="0"))):
            if x is None and tag.startswith("HEAD"): continue
            clean(f"t_texmemo {tag}, 2 game threads [tsan, seed {seed}]", go("tsan", f"thr-h{seed}{bool(x)}", exe_=x, T_TM_SEED=seed, **thr, **env),
                  lambda c: [not c["game"] and "no game events", c["checked"] < c["lookups"] // 2 and f"only {c['checked']} checked"],
                  "{lookups} lookups with {game} game events: {checked} checked (truth before or after), {skipped} skipped (of them {skipself} for the "
                  "lookup's own change), 0 wrong")
    # 2. the matrix: R3 1 / 2 / 3 / 5 x sets 1024 / 256 x three seeds, against R3=0 on the same seed
    lowered = {}
    for seed in ("11", "12", "13"):
        base = clean(f"t_texmemo R3=0 [plain, seed {seed}]", go("plain", f"m0-{seed}", T_TM_SEED=seed))
        for r3, sets in (("1", None), ("2", "1024"), ("2", "256"), ("3", "1024"), ("3", "256"), ("5", None)):
            env = dict(T_TM_SEED=seed, TOTK_VK_TEX_MEMO_R3=r3, **({"TOTK_VK_TEX_MEMO_R3_SETS": sets} if sets else {}))
            # (sets 256 hold 1024 ways for the walk's ~1500 hot keys: it thrashes there on purpose, so only the default size is held to fewer misses)
            want = lambda c, r3=r3, sets=sets, base=base: [int(r3) & 1 and not c["passed"] and "no re-check passed",
                                                           r3 == "3" and sets == "1024" and base and c["misses"] >= 0.8 * base["misses"] and f"misses {c['misses']} not below 0.8 x R3=0's {base['misses']}"]
            c = clean(f"t_texmemo R3={r3}{' sets ' + sets if sets else ''} [plain, seed {seed}]", go("plain", f"m{r3}-{sets}-{seed}", **env), want)
            if c: lowered[(r3, sets)] = lowered.get((r3, sets), 0) + c["lowered"]
    report(all(v > 0 for k, v in lowered.items() if int(k[0]) & 1), "t_texmemo per-submission entries lowered after a GPU publication (bit 1, three seeds)",
           ", ".join(f"R3={k[0]}{' sets ' + k[1] if k[1] else ''}: {v}" for k, v in lowered.items() if int(k[0]) & 1))
    r = go("plain", "prof", T_TM_SEED="14", TOTK_VK_TEX_MEMO_R3="3", T_TM_PROFILE="1", TOTK_VK_TEX_MEMO_M1="1")
    clean("t_texmemo R3=3 + profile + TOTK_VK_TEX_MEMO_M1=1: [tex-m1], [tex-r3], R3's refusals = the memo's cause 2 [plain, seed 14]", r,
          lambda c: [("[tex-m1]" not in r["err"] or "[tex-r3]" not in r["err"] or "refused and the look-up gave the same answer" not in r["err"]) and "a line missing"])
    r = go("plain", "prof0", T_TM_SEED="14", T_TM_PROFILE="1", TOTK_VK_TEX_MEMO_M1="1")
    clean("t_texmemo R3 off + profile + TOTK_VK_TEX_MEMO_M1=1: [tex-m1] (the measurement the review asked for) [plain, seed 14]", r,
          lambda c: [("[tex-m1]" not in r["err"] or "[tex-r3]" in r["err"]) and "[tex-m1] missing or [tex-r3] printed"])
    r = go("plain", "prof00", T_TM_SEED="14", T_TM_PROFILE="1")
    clean("t_texmemo R3 off + profile without TOTK_VK_TEX_MEMO_M1: no [tex-m1] (profile runs measure as e4a5ea7's: the final review) [plain, seed 14]", r,
          lambda c: [("[tex-m1]" in r["err"] or "[tex-r3]" in r["err"]) and "[tex-m1] or [tex-r3] printed"])
    # 3. the oracles together
    for variant in ("plain", "san"):
        clean(f"t_texmemo R3=7 + TEXGEN_CHECK=1 [{variant}, seed 15]", go(variant, "chk", T_TM_SEED="15", TOTK_VK_TEX_MEMO_R3="7", TOTK_VK_TEXGEN_CHECK="1",
              **({"T_TM_FRAMES": "50"} if variant == "san" else {})), lambda c: [(not c["cls"] or not c["old"]) and "the R3 oracle did not run"])
    # 4. refusals: GPUW=1, TOTK_VK_OFF=texgen leave bit 2 alone (the same trace as =2 under the same switches)
    for name, env in (("TOTK_OHOS_TEX_GPUW=1", dict(TOTK_OHOS_TEX_GPUW="1")), ("TOTK_VK_OFF=texgen", dict(TOTK_VK_OFF="texgen"))):
        r = go("plain", "refuse", True, T_TM_SEED="16", TOTK_VK_TEX_MEMO_R3="3", **env); r2 = go("plain", "refuse2", True, T_TM_SEED="16", TOTK_VK_TEX_MEMO_R3="2", **env)
        ok = r and r2 and r["rc"] == 0 and "bit 1 (the lazy re-check) refused" in r["err"] and r["c"] and r["c"]["r3"] == 2 and r["trace"] == r2["trace"] and r["trace"]
        report(bool(ok), f"t_texmemo R3=3 under {name}: bit 1 refused, the same as R3=2 [plain, seed 16]",
               f"red line, R3 {r['c']['r3']}, trace equal to R3=2's ({len(r['trace'])} bytes)" if ok else (r["err"][-800:] if r else "not run"))
    # 5. objects freed at once (ASan): nothing reads one before its stamps (no late route: that path reads its own object after the drop)
    for r3 in ("0", "1", "3"):
        clean(f"t_texmemo R3={r3}, objects freed at once [san, seed 17]", go("san", f"free{r3}", T_TM_SEED="17", TOTK_VK_TEX_MEMO_R3=r3, T_TM_FREE_NOW="1",
              T_TM_EVENTS=str(0xfff & ~1024), T_TM_FRAMES="60"), lambda c: [not c["released"] and "nothing released"])
    # 6. game threads registering and releasing while the walker looks up (TSan; ASan once)
    for variant, r3 in (("tsan", "0"), ("tsan", "3"), ("tsan", "7"), ("san", "3")):
        # floors (the final review): most lookups judged; with the oracle, its class checks and at least a tenth as many old-path comparisons
        clean(f"t_texmemo R3={r3}, 2 game threads [{variant}, seed 18]", go(variant, f"thr{r3}", T_TM_SEED="18", TOTK_VK_TEX_MEMO_R3=r3, T_TM_THREADS="2",
              T_TM_FRAMES="40", T_TM_LOOKUPS="300"), lambda c, r3=r3: [not c["game"] and "no game events", c["checked"] < c["lookups"] // 2 and f"only {c['checked']} checked",
              r3 == "7" and (c["cls"] < c["passed"] // 4 or c["old"] < c["cls"] // 10) and f"oracle class {c['cls']}, old {c['old']}: below the floors",
              int(r3) & 1 and not c["passed"] and "no re-check passed"],
              "{lookups} lookups with {game} game events: {checked} checked (truth before or after), {skipped} skipped (two changes overlapped, of them "
              "{skipself} with the lookup's own change), 0 wrong; re-checks passed {passed}, refused {refused}; oracle class {cls} old {old}")
    # 7. faults (R3.md 6.1, the review's items 5-6): where each must be seen, and by which check
    F = dict(T_TM_SEED="19", T_TM_FRAMES="60")
    def fault(name, ok, r, what):
        report(bool(ok), f"t_texmemo fault {name}", what if ok else "not seen as it must be: rc " + str(r and r["rc"]) + (" " + str(r["c"]) if r and r["c"] else "") + "\n" + (r["err"][-1200:] if r else ""))
    r = go("plain", "gen3", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEX_TEST_INJECT="r3gen", T_TM_EVENTS="4", **F)
    fault("r3gen (re-check skips the ID's generation; registrations of other objects only), R3=3", r and r["rc"] == 1 and r["c"] and r["c"]["mism"] > 0, r,
          f"{r['c']['mism'] if r and r['c'] else 0} answers of the old object found by the truth check")
    r = go("plain", "gen7", TOTK_VK_TEX_MEMO_R3="7", TOTK_VK_TEX_TEST_INJECT="r3gen", T_TM_EVENTS="4", **F)
    fault("r3gen, R3=7: the R3 oracle's old-path comparison", died(r, "texture memo R3 mismatch"), r, "aborted at the first one: texture memo R3 mismatch")
    r = go("plain", "gentg", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEXGEN_CHECK="1", TOTK_VK_TEX_TEST_INJECT="r3gen", T_TM_EVENTS="4", **F)
    fault("r3gen, R3=3 + TEXGEN_CHECK=1: the memo's oracle", died(r, "texture memo mismatch"), r, "aborted at the first one: texture memo mismatch")
    for ev, evname in (("32", "upgrades"), ("64", "evictions")):
        r = go("plain", f"img3{ev}", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEX_TEST_INJECT="r3image", T_TM_EVENTS=ev, T_TM_RARE="4", **F)
        fault(f"r3image (re-check skips the image stamp; image {evname} only), R3=3", r and r["rc"] == 1 and r["c"] and r["c"]["mism"] > 0, r,
              f"{r['c']['mism'] if r and r['c'] else 0} stale views found by the truth check")
        r = go("plain", f"img7{ev}", TOTK_VK_TEX_MEMO_R3="7", TOTK_VK_TEX_TEST_INJECT="r3image", T_TM_EVENTS=ev, T_TM_RARE="4", **F)
        fault(f"r3image, image {evname}, R3=7: the R3 oracle's class check", died(r, "texture memo R3 class violation") and "image stamp is stale" in r["err"], r,
              "aborted at the first one: class violation (its image stamp is stale)")
        r = go("plain", f"imgtg{ev}", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEXGEN_CHECK="1", TOTK_VK_TEX_TEST_INJECT="r3image", T_TM_EVENTS=ev, T_TM_RARE="4", **F)
        if ev == "32":
            fault("r3image, upgrades, R3=3 + TEXGEN_CHECK=1: the memo's oracle catches it", died(r, "texture memo mismatch"), r, "aborted at the first one: texture memo mismatch")
        else:   # the oracle's own look-up makes the released image again (identity moved): that comparison is skipped as unstable (R3.md 4.6, review item 6)
            ok = r and "truth mismatch" in r["err"] and ("texture memo mismatch" not in r["err"] or r["err"].index("truth mismatch") < r["err"].index("texture memo mismatch"))
            fault("r3image, evictions, R3=3 + TEXGEN_CHECK=1: the memo's oracle lets the first stale view through", ok, r,
                  "a stale view reached the walk before the memo's oracle said anything (" + ("it aborted later, at another key of the image" if r and "texture memo mismatch" in r["err"] else "it never aborted") + ")")
    r = go("plain", "set3", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEX_TEST_INJECT="r3settled", **F)
    fault("r3settled (every object counts as settled), R3=3", r and r["rc"] == 1 and r["c"] and r["c"]["unrouted"] + r["c"]["persub"] > 0, r,
          f"{r['c']['unrouted'] if r and r['c'] else 0} hits on a SPARSE pool's unrouted texture kept past a generation, {r['c']['persub'] if r and r['c'] else 0} per-submission misses")
    r = go("plain", "set7", TOTK_VK_TEX_MEMO_R3="7", TOTK_VK_TEX_TEST_INJECT="r3settled", **F)
    fault("r3settled, R3=7: the R3 oracle's class check", died(r, "texture memo R3 class violation"), r, "aborted at the first one: class violation")
    r = go("plain", "settg", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEXGEN_CHECK="1", TOTK_VK_TEX_TEST_INJECT="r3settled", **F)
    fault("r3settled, R3=3 + TEXGEN_CHECK=1: the memo's oracle does not abort (R3.md 4.6: its own look-up does the late route)",
          r and r["rc"] in (0, 1) and "texture memo mismatch" not in r["err"], r, f"not aborted (exit {r and r['rc']})")
    # the final review: the re-check's pool bound and texture stamp, the per-submission rule after a re-check
    r = go("plain", "pool3", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEX_TEST_INJECT="r3pool", T_TM_EVENTS="512", T_TM_POOLN_EVERY="2", **F)
    fault("r3pool (re-check skips the pool bound; pool-bound changes only), R3=3", r and r["rc"] == 1 and r["c"] and r["c"]["mism"] > 0, r,
          f"{r['c']['mism'] if r and r['c'] else 0} answers for IDs outside the pool found by the truth check")
    r = go("plain", "pool7", TOTK_VK_TEX_MEMO_R3="7", TOTK_VK_TEX_TEST_INJECT="r3pool", T_TM_EVENTS="512", T_TM_POOLN_EVERY="2", **F)
    fault("r3pool, R3=7: the R3 oracle's old-path comparison", died(r, "texture memo R3 mismatch"), r, "aborted at the first one: texture memo R3 mismatch")
    r = go("plain", "tex3", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEX_TEST_INJECT="r3tex", T_TM_EVENTS="16", T_TM_REUSE="1", **F)
    fault("r3tex (re-check skips the texture stamp; releases only, addresses reused), R3=3", r and r["rc"] == 1 and r["c"] and r["c"]["mism"] > 0, r,
          f"{r['c']['mism'] if r and r['c'] else 0} released objects answered, found by the truth check")
    r = go("plain", "tex7", TOTK_VK_TEX_MEMO_R3="7", TOTK_VK_TEX_TEST_INJECT="r3tex", T_TM_EVENTS="16", T_TM_REUSE="1", **F)
    fault("r3tex, R3=7: the R3 oracle's class check", died(r, "texture memo R3 class violation") and "texture stamp is stale" in r["err"], r,
          "aborted at the first one: class violation (its texture stamp is stale)")
    r = go("plain", "persub3", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEX_TEST_INJECT="r3persub", **F)
    fault("r3persub (a way a re-check kept skips memo_sub), R3=3", r and r["rc"] == 1 and r["c"] and r["c"]["persub"] > 0, r,
          f"{r['c']['persub'] if r and r['c'] else 0} hits whose per-submission work was not done, found by the per-submission check")
    r = go("plain", "dup3", TOTK_VK_TEX_MEMO_R3="3", TOTK_VK_TEX_TEST_INJECT="r3dup", **F)
    fault("r3dup (a refill does not take the way that holds the key), R3=3", r and r["rc"] == 1 and r["c"] and r["c"]["dups"] > 0, r,
          f"{r['c']['dups'] if r and r['c'] else 0} keys held twice in a set (frame-end scans)")
    for r3 in ("1", "3"):
        r = go("san", f"ord{r3}", TOTK_VK_TEX_MEMO_R3=r3, TOTK_VK_TEX_TEST_INJECT="r3order", T_TM_FREE_NOW="1", T_TM_EVENTS=str(0xfff & ~1024), T_TM_SEED="17", T_TM_FRAMES="60")
        fault(f"r3order (the re-check reads the object first), R3={r3}, objects freed at once [san]", r and "heap-use-after-free" in r["err"] and "texmemo3_recheck" in r["err"], r,
              "AddressSanitizer: heap-use-after-free in texmemo3_recheck")
    for r3, inj, want in (("0", "", 0), ("3", "", 0), ("3", "r3noview", 1)):
        r = go("plain", f"nv{r3}{inj}", TOTK_VK_TEX_MEMO_R3=r3, T_TM_SCENARIO="1", **({"TOTK_VK_TEX_TEST_INJECT": inj} if inj else {}))
        line = next((l for l in (r["out"] if r else "").splitlines() if l.startswith("t_texmemo scenario noview")), "")
        ok = r and r["rc"] == want and line
        name = f"t_texmemo an empty view (vkCreateImageView failed) after a retirement, R3={r3}" + (f" + {inj} (must keep it)" if inj else " (looked up again)")
        report(bool(ok), name, line[len("t_texmemo scenario noview: "):] if ok else f"rc {r and r['rc']}: {line}\n" + (r["err"][-600:] if r else ""))


if not a.only or a.only in "t_texmemo": texmemo()


def snapfast():
    """P8 R6 (R6.md 5.2): nvn_vk.c's merge memo and parallel snapshot copies, lifted as they are, against the old paths;
    the faults each check must see; the text assertions of snapfast_gen.py and their negative control"""
    gen = work / "t_snapfast.c"
    for f in ("t_snapfast_pre.h", "t_snapfast_side.h", "t_snapfast_main.inc"): shutil.copyfile(HERE / f, work / f)
    nvn = S / "third_party/d2r_gfx/gfx/nvn"
    hsrc = []   # the final review: R6 off against HEAD's nvn_vk.c and vk_record.c (text, snapfast_gen.py --head)
    for f in ("nvn_vk.c", "vk_record.c"):
        h = subprocess.run(["git", "-c", "safe.directory=*", "-C", str(MN.parent), "show", f"HEAD:native-harmonyos/overlay/android/gfx/{f}"], capture_output=True)
        if h.returncode == 0 and h.stdout: hsrc.append(work / f"r6head-{f}"); hsrc[-1].write_bytes(h.stdout)
    g = subprocess.run([sys.executable, "-B", str(HERE / "snapfast_gen.py"), str(S / "android/gfx"), str(nvn), str(gen)] + (["--head", *map(str, hsrc)] if len(hsrc) == 2 else []),
                       capture_output=True, text=True)
    if g.returncode: report(False, "t_snapfast generation (snapfast_gen.py)", (g.stdout + g.stderr)[-2000:]); return
    eq = next((l for l in g.stdout.splitlines() if l.startswith("R6 off = HEAD")), "")
    report(bool(eq), "t_snapfast R6 off = HEAD's code (text: ucap_build, snapshot_ubos_inner, record_worker)", eq or "HEAD's sources not found (git show HEAD)")
    # negative control of the text assertions: a merge loop of sf_merge that is no longer ucap_build's must stop the generation
    neg = work / "snapfast_neg"; neg.mkdir(exist_ok=True)
    src = (S / "android/gfx/nvn_vk.c").read_text(encoding="utf-8")
    loop = "            if (k >= 0 && r[i].lo < r[k].hi) r[i].lo = r[k].hi;   /* keep the copies disjoint */\n            r[++k] = r[i];\n        }\n    return k;"
    (neg / "nvn_vk.c").write_text(src.replace(loop, loop.replace("r[i].lo < r[k].hi", "r[i].lo <= r[k].hi")), encoding="utf-8", newline="\n")
    shutil.copyfile(S / "android/gfx/vk_record.h", neg / "vk_record.h")
    gn = subprocess.run([sys.executable, "-B", str(HERE / "snapfast_gen.py"), str(neg), str(nvn), str(work / "t_snapfast_neg.c")], capture_output=True, text=True)
    report(src.count(loop) == 1 and gn.returncode != 0 and "sf_merge's loop is no longer ucap_build's" in gn.stderr,
           "t_snapfast text assertions: negative control (sf_merge's loop changed by one character)",
           "the generation stops: sf_merge's loop is no longer ucap_build's" if gn.returncode else "the generation went through\n" + gn.stdout[-500:])
    base = ["gcc", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare", "-Wno-unused-function", "-Wno-unused-variable",
            "-Wno-missing-field-initializers", "-Wno-misleading-indentation", "-D_GNU_SOURCE", "-pthread", "-DTOTK_GAME_MKW=1", "-DGAME_NS2=1", "-DGPU_VK",
            "-DTOTK_VK_TESTS", "-I" + str(work), "-I" + str(S / "android/gfx")]
    env = {**SANENV, "TSAN_OPTIONS": "halt_on_error=0:report_signal_unsafe=0"}
    exes = {}
    for variant in ("plain", "san", "tsan"):
        if a.quick and variant == "tsan": continue
        exe = work / f"t_snapfast-{variant}"
        b = subprocess.run(base + VARIANTS[variant][1] + [str(gen), "-o", str(exe)], capture_output=True, text=True)
        for l in [l for l in b.stderr.splitlines() if "warning:" in l][:10]: print("  [warning]", l)
        if b.returncode: report(False, f"t_snapfast build {variant}", b.stderr[-3000:]); continue
        exes[variant] = exe

    def go(variant, seed, scale, **more):
        pre = tsan_runner() if variant == "tsan" else []
        if pre is None: return None
        e = {k: v for k, v in env.items() if not k.startswith(("TOTK_VK_", "T_SF_"))}; e.update(more)
        try: r = subprocess.run(pre + [str(exes[variant]), seed, scale], capture_output=True, text=True, errors="replace", timeout=1200, env=e)
        except subprocess.TimeoutExpired: return dict(rc="timeout", out="", err="")
        return dict(rc=r.returncode, out=r.stdout, err=r.stderr)

    for variant, seed, scale, cases in (("plain", "1", "40000", "abc"), ("plain", "2", "40000", "abc"), ("san", "3", "6000", "abc"), ("tsan", "4", "2000", "cd")):
        if variant not in exes: continue
        r = go(variant, seed, scale, T_SF_CASES=cases)
        if r is None: print(f"SKIP t_snapfast [{variant}]: TSan needs setarch -R"); continue
        label = f"[{variant}, seed {seed}]"
        for line in r["out"].splitlines():
            if line.startswith(("PASS ", "FAIL ")): report(line.startswith("PASS "), f"t_snapfast {line[5:].split(':')[0]} {label}", line.split(":", 1)[1].strip()[:700])
        tsan = r["err"].count("WARNING: ThreadSanitizer")
        if r["rc"] or tsan or "runtime error:" in r["err"] or "AddressSanitizer" in r["err"]:
            report(False, f"t_snapfast {label}", f"exit {r['rc']}, {tsan} ThreadSanitizer reports\n" + (r["out"][-800:] + r["err"][-2500:]))
    if "plain" not in exes: return
    for fault in ("memogen", "memoend", "overlay", "droppart"):   # each fault must be seen
        r = go("plain", "7", "4000" if fault.startswith("memo") else "1500", T_SF_FAULT=fault)
        lines = [l for l in r["out"].splitlines() if l.startswith(("PASS ", "FAIL "))]
        ok = bool(lines) and all(l.startswith("PASS ") for l in lines)
        report(ok, f"t_snapfast fault {fault}", "; ".join(l[5:] for l in lines)[:600] if ok else f"exit {r['rc']}\n" + "\n".join(lines) + r["err"][-1200:])
    import signal
    for fault in ("overlay", "droppart"):   # TOTK_VK_SNAP_FAST_CHECK=2 stops at the first mismatch, with its detail
        r = go("plain", "8", "1500", T_SF_ABORT=fault)
        hit = next((l for l in r["err"].splitlines() if "[snap-fast] mismatch, copy" in l), "")
        ok = r["rc"] in (-signal.SIGABRT, 134) and hit and "TOTK_VK_SNAP_FAST_CHECK=2 stops at the first one" in r["err"]
        report(bool(ok), f"t_snapfast fault {fault} with CHECK=2: aborts", hit.strip()[:400] if ok else f"exit {r['rc']}\n" + r["err"][-1500:] + r["out"][-500:])


if not a.only or a.only in "t_snapfast": snapfast()
for variant in VARIANTS:
    if a.quick and variant == "tsan": continue
    exe = build(variant)
    if not exe: report(False, f"build {variant}", "compile or link failed"); continue
    exes[variant] = exe
    print(f"built {variant}: {VARIANTS[variant][0]} {' '.join(VARIANTS[variant][1])}", flush=True)
ref_trace = {}
ref_c9 = {}
ref_r7, ref_r7c9 = {}, {}   # P8 R7: the Q1_R7_WALK=1 walks' own references
for name, variants, env, kind, extra in cases:
    if a.only and a.only not in name: continue
    for variant in variants:
        if variant not in exes: continue
        label = f"{name} [{variant}]"
        trace = work / f"trace-{len(ref_trace)}-{variant}-{abs(hash(name)) % 100000}.bin"
        res = run(exes[variant], env, trace, variant)
        if kind == "ref":
            clean_run(label, res, None, trace)
            if res and res["rc"] == 0: ref_trace[variant] = trace
        elif kind == "ref_c9":
            clean_run(label, res, None, trace)
            if res and res["rc"] == 0: ref_c9[variant] = trace
        elif kind in ("ref_r7", "ref_r7c9"):
            clean_run(label, res, None, trace)
            if res and res["rc"] == 0: (ref_r7 if kind == "ref_r7" else ref_r7c9)[variant] = trace
        elif kind in ("r7verify", "r7c9verify"):
            refs = ref_r7 if kind == "r7verify" else ref_r7c9
            clean_run(label, res, refs.get(variant if variant in refs else "plain"), trace, want_verify=True, check=extra)
        elif kind in ("c9", "c9verify"):
            clean_run(label, res, ref_c9.get(variant if variant in ref_c9 else "plain"), trace, want_verify=kind == "c9verify",
                      check=lambda res, s, x=extra: x(res, s) + (concurrent(res, s) if kind == "c9verify" and "THREADS" in res.get("env", "") else []))
        elif kind == "illegal": illegal(label, res)
        elif kind in ("clean", "verify"):
            reference = ref_trace.get(variant if variant in ref_trace else "plain")
            clean_run(label, res, reference, trace, want_verify=kind == "verify", check=extra)
        elif kind == "verify_own":   # a walk of its own (Q1_PARK moves passes between slots): the GPU model and VERIFY, no reference trace
            clean_run(label, res, None, trace, want_verify=True, check=extra)
        elif kind == "fault": fault_run(label, res, extra)
        elif kind == "gpu": reaches_gpu(label, res)
        elif kind == "count": counted(label, res)
        elif kind == "side_fault": side_fault(label, res, extra)
        elif kind == "drained_fault": drained_fault(label, res, extra)
print(f"rec_selftest: {failed} failed, {time.time() - t_all:.0f} s" + ("" if failed else ", all passed"))
if a.keep or failed: print("work folder:", work)
else: shutil.rmtree(work, ignore_errors=True)
sys.exit(1 if failed else 0)
