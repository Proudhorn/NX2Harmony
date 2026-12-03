"""T5 of the P3 phase 1 host tests (docs/design/P3-phase1-plan.md 9): vk_sparse.c on lavapipe with the real nvn_sparse.c,
nvn_tex.c and nvn_deswizzle.c (t_vk_sparse.c). run.py calls it with its staged tree (--stage, --work); on its own it stages
the same way (the overlay's file where there is one, the Android port's otherwise):

    docker run --rm -v <this project>:/repo -v <totk-android>:/up:ro mng-vk-host:lavapipe \\
        python3 /repo/native-harmonyos/tools/sparse_selftest/run_t5.py

Options: --full (FULL=1: the 16-byte stand-in array with the terrain's 68 layers), --keep. The output is t_vk_sparse's
PASS / FAIL / SKIP lines; exit status 0 only when nothing failed. Built twice: once plain, once with AddressSanitizer and
UndefinedBehaviorSanitizer (lavapipe is not instrumented; leaks are not checked)."""
import argparse, os, shutil, subprocess, sys, tempfile, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
MN = HERE.parents[1]
OVERLAY = MN / "overlay"

ap = argparse.ArgumentParser()
ap.add_argument("--stage"); ap.add_argument("--work")
ap.add_argument("--up", default=os.environ.get("SPARSE_UP", "/up/games/totk"))
ap.add_argument("--full", action="store_true"); ap.add_argument("--keep", action="store_true")
ap.add_argument("--no-san", action="store_true")
a = ap.parse_args()
UP = Path(a.up)
own = not a.work
work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="sparse_t5_"))
STAGE = Path(a.stage) if a.stage else work / "src"
if not a.stage:
    for rel in ("third_party/d2r_gfx/gfx/nvn", "third_party/d2r_gfx/gfx/tex"):
        shutil.copytree(UP / rel, STAGE / rel, dirs_exist_ok=True)
        if (OVERLAY / rel).exists(): shutil.copytree(OVERLAY / rel, STAGE / rel, dirs_exist_ok=True)
GFX = STAGE / "android/gfx"
GFX.mkdir(parents=True, exist_ok=True)
for name in ("vk_sparse.c", "vk_sparse.h"):
    shutil.copy2(OVERLAY / "android/gfx" / name, GFX / name)
NVN = STAGE / "third_party/d2r_gfx/gfx/nvn"
TEX = STAGE / "third_party/d2r_gfx/gfx/tex"
CC = os.environ.get("CC", "gcc")
CFLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
          "-Wno-missing-field-initializers", "-D_GNU_SOURCE", "-pthread", "-DTOTK_GAME_MKW=1", "-DGAME_NS2=1", "-DNVN_SPARSE_TESTS",
          "-DVK_SPARSE_TESTS", "-I" + str(HERE), "-I" + str(GFX), "-I" + str(NVN), "-I" + str(NVN / "include"), "-I" + str(TEX)]
SOURCES = [GFX / "vk_sparse.c", NVN / "nvn_sparse.c", NVN / "nvn_tex.c", TEX / "nvn_deswizzle.c", HERE / "t_vk_sparse.c"]


def sh(cmd, env=None, timeout=3000):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env, timeout=timeout)
    return r.returncode, r.stdout, r.stderr


def build(name, extra):
    objs = []
    for s in SOURCES:
        o = work / f"{name}_{s.stem}.o"
        rc, so, se = sh([CC, *CFLAGS, *extra, "-c", s, "-o", o])
        warn = [l for l in se.splitlines() if "warning:" in l]
        for l in warn[:30]: print("  [warning]", l)
        if rc:
            print(se[-6000:]); return None
        objs.append(o)
    exe = work / name
    rc, so, se = sh([CC, *CFLAGS, *extra, *objs, "-o", exe, "-lvulkan", "-lm"])
    if rc:
        print(se[-4000:]); return None
    return exe


failed = 0
env = dict(os.environ, FULL="1" if a.full else "0", ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1",
           VK_LOADER_DEBUG="")
variants = [("t_vk_sparse", [])] + ([] if a.no_san else [("t_vk_sparse_san", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])])
for name, extra in variants:
    exe = build(name, extra)
    if not exe:
        print(f"FAIL T5.build {name}: compile or link failed"); failed += 1; continue
    t0 = time.time()
    rc, so, se = sh([exe], env=env)
    tag = "" if name == "t_vk_sparse" else "-san"
    for l in so.splitlines():
        p = l.split(" ", 2)
        print(f"{p[0]} {p[1]}{tag} {p[2]}" if p[0] in ("PASS", "FAIL", "SKIP") and len(p) > 2 else l)
    if se.strip(): sys.stdout.write("".join("  | " + l + "\n" for l in se.splitlines()[-80:]))
    print(f"  ({name}: {time.time() - t0:.1f} s, exit {rc})", flush=True)
    if rc: failed += 1
if own and not a.keep: shutil.rmtree(work, ignore_errors=True)
elif a.keep: print("build folder:", work)
sys.exit(1 if failed else 0)
