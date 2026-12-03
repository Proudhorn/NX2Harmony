"""P6 stage 1 host checks that had no home in tools/ (docs/design/P6-perf-plan.md 10.2, 10.5), run in Docker
(mng-vk-host:lavapipe) from the Windows host:

    python native-harmonyos/tools/p6_selftest/run.py [sched] [dtmemo] [line4] [a1]     (none named: all four)

  sched   C4, ohos/ohos_sched.c: its mkw set against the file before C4 (--sched-base, default 122d1aa~1: C4 went in with
          the stage 1 commit 122d1aa, so against HEAD the expected SPIN_CPU difference was gone), its ng set
          (TOTK_OHOS_SCHED=ng) against Tears of the Kingdom's (--ng), by every affinity request on a fake 14-CPU phone; the
          start-up warnings.
  dtmemo  C3, vk_shader.c's depth-test variant memo against TOTK_VK_OFF=dtmemo (staged sources: --src).
  line4   L0 / L1 / TOTK_OHOS_MKW_FE / D1-D3 of loader.c, nvn_vk.c, hle_nvn.c, lifted from the overlay by line4/gen.py, under
          ASan+UBSan and TSan, against prepared/mkw/rewrite/rewritten/main.patched.bin (NVN headers: --src).
  a1      P6 A1 (TOTK_OHOS_MKW_ASYNC), a1/run_a1.py: hle_nvn.c's logical queues, the A1 section and submit_exec lifted by
          a1/gen.py (which also checks the NVN entries' A1 branches by text), every scenario's A1 runs (lag 0 / 1,
          lockstep) against the synchronous replay with logical queues, ASan+UBSan and TSan (NVN headers: --src).

--src is a staged games/totk (python native-harmonyos/build_ohos.py --gpu vk --version mkw917504 ... stages it under
artifacts/harmonyos-native/src); dtmemo and line4 compile against it, so build first. Work folders and logs go to
--work (default artifacts/p6_selftest, outside git). Exit status 0 when every check passed.
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]   # native-harmonyos/tools/p6_selftest -> the MKW repo
NH = REPO / "native-harmonyos"


def docker(args, log):
    cmd = ["docker", "run", "--rm"] + args
    print("$", " ".join(cmd), flush=True)
    with open(log, "w", encoding="utf-8", newline="\n") as f:
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
        for line in p.stdout:
            sys.stdout.write(line); f.write(line)
        return p.wait()


def fresh(work, name, files):
    d = work / name
    if d.exists():
        shutil.rmtree(d)
    d.mkdir(parents=True)
    for src, dst in files:
        (d / dst).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, d / dst)
    return d


def run_sched(a, work):
    d = fresh(work, "sched", [(HERE / "sched" / f, f) for f in ("sched_harness.c", "run.sh")] +
              [(HERE / "sched" / "stub" / "qos" / "qos.h", "stub/qos/qos.h"), (NH / "ohos" / "ohos_sched.c", "ohos_sched_new.c"), (Path(a.ng), "ohos_sched_ng.c")])
    old = subprocess.run(["git", "-C", str(REPO), "show", f"{a.sched_base}:native-harmonyos/ohos/ohos_sched.c"], capture_output=True, check=True).stdout
    (d / "ohos_sched_old.c").write_bytes(old)
    return docker(["-v", f"{d}:/w", a.image, "sh", "/w/run.sh"], work / "sched.log")


def run_dtmemo(a, work):
    d = fresh(work, "dtmemo", [(HERE / "dtmemo" / f, f) for f in ("dt_harness.c", "run.sh")] + [(HERE / "dtmemo" / "stub" / "qos" / "qos.h", "stub/qos/qos.h")])
    return docker(["-v", f"{d}:/w", "-v", f"{a.src}:/src:ro", "-v", f"{NH}:/mn:ro", a.image, "sh", "/w/run.sh"], work / "dtmemo.log")


def run_line4(a, work):
    d = fresh(work, "line4", [(HERE / "line4" / f, f) for f in ("t_line4_pre.h", "t_line4_main.inc", "run.sh")])
    subprocess.run([sys.executable, "-B", str(HERE / "line4" / "gen.py"), str(REPO), str(a.src), str(d / "t_line4.c")], check=True)
    return docker(["--security-opt", "seccomp=unconfined", "-v", f"{REPO}:/repo:ro", "-v", f"{a.src}:/src:ro", "-v", f"{d}:/t:ro",
                   a.image, "sh", "/t/run.sh"], work / "line4.log")


def run_a1(a, work):
    sys.path.insert(0, str(HERE / "a1"))
    import run_a1 as a1mod   # a1/run_a1.py: run(src, work, image) writes work/a1.log itself
    return a1mod.run(Path(a.src), work, a.image)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("tests", nargs="*", help="sched, dtmemo, line4, a1 (default: all)")
    ap.add_argument("--src", default=str(REPO / "artifacts" / "harmonyos-native" / "src" / "games" / "totk"))
    ap.add_argument("--ng", default=str(REPO.parent / "NativeGames-harmonyos" / "native-harmonyos" / "ohos" / "ohos_sched.c"),
                    help="Tears of the Kingdom's ohos_sched.c (default: the NativeGames-harmonyos checkout beside this one)")
    ap.add_argument("--sched-base", default="122d1aa~1", help="the revision whose ohos_sched.c the mkw set is compared with (before C4)")
    ap.add_argument("--work", default=str(REPO / "artifacts" / "p6_selftest"))
    ap.add_argument("--image", default="mng-vk-host:lavapipe")
    a = ap.parse_args()
    work = Path(a.work).resolve(); work.mkdir(parents=True, exist_ok=True)   # docker -v needs an absolute host path
    names = a.tests or ["sched", "dtmemo", "line4", "a1"]
    bad = [n for n in names if n not in ("sched", "dtmemo", "line4", "a1")]
    if bad:
        ap.error(f"unknown test {bad[0]!r}: sched, dtmemo, line4 or a1")
    res ={n: {"sched": run_sched, "dtmemo": run_dtmemo, "line4": run_line4, "a1": run_a1}[n](a, work) for n in names}
    for n, rc in res.items():
        print(f"{'PASS' if rc == 0 else 'FAIL'} {n} (exit {rc}; log {work / (n + '.log')})")
    return 0 if all(rc == 0 for rc in res.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
