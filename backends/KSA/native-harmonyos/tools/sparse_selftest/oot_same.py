"""T6 (docs/design/P3-phase1-plan.md 9, 10 item 2): Ocarina of Time's compile units are the same, token for token, before
and after the P3 phase 1 changes. Runs on the Windows host with the OHOS SDK's clang (ohos_env.py: TOTK_OHOS_SDK,
TOTK_UPSTREAM; Python 3.12 from PATH).

    python native-harmonyos/tools/sparse_selftest/oot_same.py [--rev HEAD] [--version oot131072] [--keep]

Stages the sources twice as build_ohos.py does (the Android port's games/totk at the pin, the overlay on top): once with
the overlay of git revision --rev (git archive, read only), once with the working tree's. Every C file build_ohos.py
compiles (runtime/, every .c of gfx/nvn and gfx/tex, the backend's android/gfx files) is preprocessed (clang -E -P)
with build_ohos.py's flags for that kind of file, for the vk and the null backend, in both stages, and the outputs are
compared byte for byte; paths are mapped to fixed names (-ffile-prefix-map / -fmacro-prefix-map) so only the text
counts. A file new in the working tree that is compiled for the game must preprocess to exactly what an empty file
gives (the forced includes): nvn_sparse.c adds nothing outside Mario Kart World. The HarmonyOS frontend's own files
(native-harmonyos/ohos/*.c, not in the overlay) are compared too: --rev's against the working tree's.
Exit status 0: no difference. Differences are written to <work>/diff/ (kept with --keep or on failure).
The flags are copied from build_ohos.py (COMMON, WARN, COMPAT, BACKEND_DEF): keep them in step with it."""
import argparse, concurrent.futures as cf, difflib, io, os, re, shutil, subprocess, sys, tarfile, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MN = HERE.parents[1]
PORT = MN.parent
sys.path.insert(0, str(MN))
from ohos_env import UPSTREAM, SDK   # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--rev", default="HEAD")
ap.add_argument("--version", default="oot131072", choices=("oot131072", "mkw917504"))
ap.add_argument("--keep", action="store_true")
a = ap.parse_args()
VDEF = {"oot131072": ["-DTOTK_GAME_OOT=1", "-DGAME_NS2=1"], "mkw917504": ["-DTOTK_GAME_MKW=1", "-DGAME_NS2=1"]}[a.version]
REF = UPSTREAM / "games" / "totk"
CC = SDK / "llvm" / "bin" / "clang.exe"
SYSROOT = SDK / "sysroot"
STAGE_DIRS = ("runtime", "third_party/d2r_gfx", "android/gfx", "android/compat", "android/libtotk.map")
work = Path(tempfile.mkdtemp(prefix="oot_same_"))


def stage(overlay: Path, dst: Path):
    overlaid = {p.relative_to(overlay).as_posix() for p in overlay.rglob("*") if p.is_file()}
    for rel in STAGE_DIRS:
        base = REF / rel
        for p in ([base] if base.is_file() else [p for p in base.rglob("*") if p.is_file()]):
            r = p.relative_to(REF).as_posix()
            (dst / r).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(overlay / r if r in overlaid else p, dst / r)
    for r in overlaid:
        if not (REF / r).exists():
            (dst / r).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(overlay / r, dst / r)


# the overlay of --rev, read from git without touching the working tree
old_ov = work / "old"
tar = subprocess.run(["git", "-C", str(PORT), "archive", a.rev, "native-harmonyos/overlay"], capture_output=True, check=True).stdout
with tarfile.open(fileobj=io.BytesIO(tar)) as t: t.extractall(old_ov, filter="data")
A, B = work / "a" / "src", work / "b" / "src"
stage(old_ov / "native-harmonyos" / "overlay", A)
stage(MN / "overlay", B)


def flags(src_root: Path, kind: str, gpu: str):
    out = src_root.parent
    common = ["--target=aarch64-linux-ohos", "--sysroot=" + str(SYSROOT), "-O2", "-fPIC", "-fno-emulated-tls", "-Dmain=totk_host_main",
              "-fno-omit-frame-pointer", "-D_GNU_SOURCE", "-DTOTK_DEV_BUILD=1", "-DTOTK_OHOS=1", *VDEF,
              "-I" + str(out), "-I" + str(src_root / "runtime"), "-I" + str(src_root / "third_party/d2r_gfx/gfx/nvn"),
              "-I" + str(src_root / "third_party/d2r_gfx/gfx/nvn/include"), "-DTOTK_PSO_COLLECT_DEFAULT=0", "-I" + str(MN / "compat"),
              "-I" + str(PORT / "artifacts/native-opus/source/opus-1.6.1/include"), "-I" + str(PORT / "artifacts/native-vpx/ohos/include"),
              "-I" + str(PORT / "artifacts/native-dav1d/ohos/include"), "-I" + str(MN / "ohos" / "shaders"), *(["-DTOTK_ANDROID_APP"] if gpu == "vk" else [])]
    warn = ["-include", str(MN / "compat" / "ohos_compat.h"), "-std=gnu11"]
    compat = ["-I" + str(src_root / "android/compat/include"), "-include", str(src_root / "android/compat/include/darwin_compat.h"),
              "-I" + str(src_root / "third_party/d2r_gfx/host")]
    backend = ['-DGPU_LOG_PREFIX="[nvn-vk] "', "-DGPU_VK"] if gpu == "vk" else []
    maps = []
    for p, name in ((src_root, "SRC"), (out, "OUT"), (MN, "MN")):
        for v in {str(p), p.as_posix()}: maps += ["-ffile-prefix-map=%s=%s" % (v, name), "-fmacro-prefix-map=%s=%s" % (v, name)]
    return (warn + common if kind == "runtime" else warn + common + compat + backend) + maps


def units(root: Path):
    """(file, kind, backends) of what build_ohos.py compiles: runtime/ (all of it here: the extra files compare the same),
    every .c of gfx/nvn and gfx/tex but fps_overlay.c and totk_sysload.c, and of android/gfx the Makefile's vk list for
    vk, nvn_null.c for null, nvn_stubs.c for both. (A backend file of Mario Kart World only, such as vk_sparse.c, is not
    in the Makefile's list: build_ohos.py adds it for mkw917504.)"""
    mk = (REF / "android" / "Makefile").read_text(encoding="utf-8").replace("\\\n", " ")
    block = re.search(r"ifeq \(\$\(GPU\),vk\)(.*?)else ifeq", mk, re.S).group(1)
    vk = {t.replace("$(TOTK)/", "") for t in block.split() if t.endswith(".c")}
    out = [(p.relative_to(root).as_posix(), "runtime", ("vk", "null")) for p in sorted((root / "runtime").glob("*.c"))]
    for d in ("third_party/d2r_gfx/gfx/nvn", "third_party/d2r_gfx/gfx/tex"):
        out += [(p.relative_to(root).as_posix(), "gfx", ("vk", "null")) for p in sorted((root / d).glob("*.c"))
                if p.name not in ("fps_overlay.c", "totk_sysload.c")]
    for p in sorted((root / "android/gfx").glob("*.c")):
        r = p.relative_to(root).as_posix()
        g = tuple(x for x, on in (("vk", r in vk or p.name == "nvn_stubs.c"), ("null", p.name in ("nvn_null.c", "nvn_stubs.c"))) if on)
        if g: out.append((r, "gfx", g))
    return out


def pre(root: Path, rel: str, kind: str, gpu: str):
    """clang -E -P; line endings made LF (clang on Windows writes those of the main file, CRLF when it has none)"""
    r = subprocess.run([str(CC), *flags(root, kind, gpu), "-E", "-P", str(root / rel)], capture_output=True)
    return r.returncode, r.stdout.replace(b"\r\n", b"\n"), r.stderr


ua = {r: (k, g) for r, k, g in units(A)}
ub = {r: (k, g) for r, k, g in units(B)}
jobs = [(rel, kind, gpu) for rel, (kind, gs) in sorted(ub.items()) for gpu in gs]
diffs, same, errs, new_ok = [], 0, 0, []
(work / "diff").mkdir()
empty = {}   # what an empty file of the same folder gives (the forced includes): a new file may add nothing to it
for rel, kind, gpu in jobs:
    if rel not in ua:
        e = B / Path(rel).parent / "__empty__.c"
        e.write_bytes(b"\n")
        empty[(rel, gpu)] = pre(B, e.relative_to(B).as_posix(), kind, gpu)[1]


def job(j):
    return pre(B, *j), (pre(A, *j) if j[0] in ua else None)


with cf.ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) - 2)) as ex:
    fut = {ex.submit(job, j): j for j in jobs}
    for f in cf.as_completed(fut):
        rel, kind, gpu = fut[f]
        (rb, ob, eb), old = f.result()
        if old is None:   # new in the working tree
            if rb or ob != empty[(rel, gpu)]: diffs.append(f"{rel} [{gpu}]: new file adds {len(ob) - len(empty[(rel, gpu)])} bytes for {a.version} (exit {rb})")
            else: new_ok.append(f"{rel} [{gpu}]")
            continue
        ra, oa, ea = old
        if (ra != 0) != (rb != 0) or oa != ob:
            name = rel.replace("/", "_") + f".{gpu}.diff"
            text = "".join(difflib.unified_diff(oa.decode(errors="replace").splitlines(True), ob.decode(errors="replace").splitlines(True), "rev", "worktree", n=2))
            if ra: text += "\n--- rev stderr\n" + ea.decode(errors="replace")
            if rb: text += "\n--- worktree stderr\n" + eb.decode(errors="replace")
            (work / "diff" / name).write_text(text, encoding="utf-8")
            diffs.append(f"{rel} [{gpu}]: differs (exit {ra} / {rb}; {work / 'diff' / name})")
        else:
            same += 1; errs += ra != 0
# The HarmonyOS frontend (native-harmonyos/ohos/*.c) is not in the overlay; the review of P3 phase 1 changed one of its
# files (ohos_fault.c, Mario Kart World only): each is preprocessed as build_ohos.py compiles it (WARN + COMMON + the
# sysroot's include folder; frontend_* for vk only) from --rev's tree and from the working tree, and compared the same way.
old_ohos = work / "old_ohos"
tar = subprocess.run(["git", "-C", str(PORT), "archive", a.rev, "native-harmonyos/ohos"], capture_output=True, check=True).stdout
with tarfile.open(fileobj=io.BytesIO(tar)) as t: t.extractall(old_ohos, filter="data")
old_dir = old_ohos / "native-harmonyos" / "ohos"


def pre_ohos(src_root: Path, path: Path, gpu: str, home: Path):
    maps = []
    for v in {str(home), home.as_posix()}: maps += ["-ffile-prefix-map=%s=%s" % (v, "OHOS"), "-fmacro-prefix-map=%s=%s" % (v, "OHOS")]
    fl = flags(src_root, "runtime", gpu) + ["-I" + str(SDK / "sysroot" / "usr" / "include")]
    r = subprocess.run([str(CC), *maps, *fl, "-E", "-P", str(path)], capture_output=True)
    return r.returncode, r.stdout.replace(b"\r\n", b"\n"), r.stderr


ohos_same = 0
for p in sorted((MN / "ohos").glob("*.c")):
    for gpu in (("vk",) if p.name.startswith("frontend_") else ("vk", "null")):
        rb, ob, eb = pre_ohos(B, p, gpu, MN / "ohos")
        old = old_dir / p.name
        if not old.exists():
            if rb or ob.strip(): diffs.append(f"ohos/{p.name} [{gpu}]: new file, not in {a.rev}"); continue
        ra, oa, ea = pre_ohos(A, old, gpu, old_dir)
        if (ra != 0) != (rb != 0) or oa != ob:
            name = "ohos_" + p.name + f".{gpu}.diff"
            text = "".join(difflib.unified_diff(oa.decode(errors="replace").splitlines(True), ob.decode(errors="replace").splitlines(True), "rev", "worktree", n=2))
            (work / "diff" / name).write_text(text, encoding="utf-8")
            diffs.append(f"ohos/{p.name} [{gpu}]: differs (exit {ra} / {rb}; {work / 'diff' / name})")
        else:
            ohos_same += 1; errs += ra != 0
for d in sorted(diffs): print("DIFF", d)
for n in sorted(new_ok): print(f"NEW (adds nothing for {a.version})", n)
print(f"{a.version}: native-harmonyos/ohos: {ohos_same} files x backends identical after preprocessing")
print(f"{a.version}: {same} compile units x backends identical after preprocessing ({errs} of them fail to preprocess in both trees), "
      f"{len(new_ok)} new ones adding nothing, {len(diffs)} different; overlay of {a.rev} vs the working tree")
if diffs or a.keep: print("work folder:", work)
else: shutil.rmtree(work, ignore_errors=True)
sys.exit(1 if diffs else 0)
