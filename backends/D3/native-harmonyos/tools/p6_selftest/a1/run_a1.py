"""P6 A1 host self-test launcher (docs/design/P6-A1-async-lq.md 14.1), run in Docker (mng-vk-host:lavapipe) from the Windows host:

    python native-harmonyos/tools/p6_selftest/a1/run_a1.py [--src <staged games/totk>] [--seeds 200] [--tsan-seeds 60]

gen.py lifts hle_nvn.c's logical queues, the A1 section and submit_exec into t_a1.c; run.sh builds it under ASan+UBSan and
TSan and compares every scenario's A1 runs (TOTK_OHOS_MKW_ASYNC=1 lag 0 / lag 1, =2 lockstep) with the synchronous replay
with logical queues. --src: a staged games/totk for the NVN headers (build_ohos.py --out <dir> stages it under <dir>/src).
The work folder and log go to --work (default artifacts/p6_selftest). Exit status 0 when everything passed.
(tools/p6_selftest/run.py, shared with line 4, gets an "a1" entry calling run(): see the A1 hand-over.)
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]   # native-harmonyos/tools/p6_selftest/a1 -> the MKW repo


def run(src, work, image="mng-vk-host:lavapipe", seeds=200, tsan_seeds=60):
    d = work / "a1"
    if d.exists():
        shutil.rmtree(d)
    d.mkdir(parents=True)
    for f in ("t_a1_pre.h", "t_a1_main.inc", "run.sh"):
        shutil.copyfile(HERE / f, d / f)
    subprocess.run([sys.executable, "-B", str(HERE / "gen.py"), str(REPO), str(d / "t_a1.c")], check=True)
    cmd = ["docker", "run", "--rm", "--security-opt", "seccomp=unconfined", "-e", f"A1_SEEDS={seeds}", "-e", f"A1_TSAN_SEEDS={tsan_seeds}",
           "-v", f"{src}:/src:ro", "-v", f"{d}:/t:ro", image, "sh", "/t/run.sh"]
    print("$", " ".join(cmd), flush=True)
    log = work / "a1.log"
    with open(log, "w", encoding="utf-8", newline="\n") as f:
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
        for line in p.stdout:
            sys.stdout.write(line); f.write(line)
        rc = p.wait()
    print(f"{'PASS' if rc == 0 else 'FAIL'} a1 (exit {rc}; log {log})")
    return rc


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", default=str(REPO / "artifacts" / "harmonyos-native" / "src" / "games" / "totk"))
    ap.add_argument("--work", default=str(REPO / "artifacts" / "p6_selftest"))
    ap.add_argument("--image", default="mng-vk-host:lavapipe")
    ap.add_argument("--seeds", type=int, default=200)
    ap.add_argument("--tsan-seeds", type=int, default=60)
    a = ap.parse_args()
    work = Path(a.work); work.mkdir(parents=True, exist_ok=True)
    return run(a.src, work, a.image, a.seeds, a.tsan_seeds)


if __name__ == "__main__":
    sys.exit(main())
