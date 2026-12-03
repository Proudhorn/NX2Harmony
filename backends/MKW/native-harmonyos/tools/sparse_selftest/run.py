"""P3 phase 1 host tests (docs/design/P3-phase1-plan.md 9): T1 layout, T2 nvn_sparse page tables, T3 deswizzle, T4 geometry,
T5 the Vulkan side (t_vk_sparse.c / run_t5.py, written by the Vulkan side; skipped while absent), T7 what the host touches
of a texture's storage (t_extent.c: the mkw-boot7-p3 crash, nvn_tex_content_size / nvn_tex_host_size, the reservation
modes of totk_vpool.c, vk_extent.h's landing ends / texel spans / copy back, nvn_tex_sparse_block), T8 second mappings of
guest ranges that are not one mapping (t_guest_map.c: the mkw-boot8 SIGBUS, vk_guest_map.h, totk_vpool.c's views), T9 NVN's
counted multi-draws (t_mdi.c: the mkw-race3-pd fog; nvn_obj.h nvn_mdi_rec, vk_mdi.h's plan and its vkCmdDraw[Indexed]IndirectCount
on lavapipe with t_mdi.vert / t_mdi.frag, glslangValidator; TOTK_OHOS_MDI's modes and the skipped-writer table), T10 P3 phase
2's snorm8 output (t_snorm.c: vk_snorm_out.h, the 6144x6144x2 SNORM target of mkw-race3-pd p0007-p0010 and the R8 / RG8 ones
through float / vec2 / vec3 outputs; the game's module from prepared/mkw/seed-build/loose-mkw917504.tar when it is under /repo;
T10.6 / T10.7 the visual track's A2, the blend in that epilogue: vk_spirv_snorm_blend's tile image variant on the host and its
sampled variant on lavapipe against a CPU reference of Vulkan's SNORM8 blend, the game's stamp shader 4298d2fa from the same
archive, t_snorm_stamp.frag standing in for it otherwise), T11
TOTK_OHOS_FLASH_DUMP's verdicts and ring schedule (t_flash.c: vk_flash_detect.h on synthetic pictures of mkw-play-rec3's
one-frame flashes: the whole picture red, a pink-white left block, blue, black with a strip, the user video's geometry;
normal play, fades and cuts not; t_flash_ring.c: vk_flash_ring.h's slots and holds with walker and writer threads, also
under ThreadSanitizer; t_flash_gpu.c: vk_flash_gpu.h's atlases, blits and copies on lavapipe, NaN kept), T12 TOTK_OHOS_TEX_VOL_DECAY (t_tex_vol.c: vk_tex_vol.h, P6 C2: which checks of an untracked CPU-pool texture hash it,
decay 0 the rule before it, every change seen), T13 P10 2.4 TOTK_OHOS_PRESENT=direct (t_present_direct.c: vk_present_direct.h's
region, border key and reasons, a CPU model of the presenter buffers with negative controls; t_present_direct_gpu.c: today's
present-copy against the direct copy on lavapipe, UNORM and SRGB, with t_present_direct.vert / .frag), T14 TOTK_OHOS_MESH_FB_BATCH (P10 2.6: t_mesh_fb.c: vk_mesh_fb.h's plan of a
mesh run's batched feedback copies against today's per-draw copies; t_mesh_fb_gpu.c, G6: the copies on lavapipe with
synchronization validation, the negative controls without the dedupe and without the narrow barrier), T20 TOTK_OHOS_MKW_PSO_STATS (t_pso_stats.c: vk_pso_stats.h's classes of
new pipeline keys against a reference, creation-time buckets, outcomes, the hit-bit verdict, the [pso-stats] line;
t_pso_fb_gpu.c on lavapipe with t_pso_fb.vert / t_pso_fb.frag: a create with and without VkPipelineCreationFeedbackCreateInfo
gives the same pipeline and 0 validation errors, the cache probe with it, a negative control for the validation layer),
T21 TOTK_OHOS_CS_BARRIER=dedupe|nvn (P10 2.1 / 2.5: t_cs_barrier.c: vk_cs_barrier.h against a model of what today's code
and the switch record per command buffer, driven by the same events: every ordering of commands, dispatches, events and
command buffer ends kept, except game dispatches in a row the game left unordered (nvn); the counters; threads, also under
ThreadSanitizer; negative controls),
T22 TOTK_OHOS_MKW_PROBE_ATLAS (the probe filter levels of a frame in one pass: t_probe_atlas.c, vk_probe_atlas.h's cells,
coverage and facing against a brute-force model, halves, copy regions and grouping, vk_pa_spirv_full with vk_shader.c's
spirv_fragcoord_xy lifted, on t_probe_atlas.frag's variants and the game's two chain modules from prepared/mkw's seed pack;
t_probe_atlas_gpu.c on lavapipe with t_probe_atlas.vert / .frag: three chains of six levels through the atlas against today's
passes byte for byte, negative controls, the facing through the y-flipped viewport).
T6 (OoT unchanged) is oot_same.py, on the Windows host with the OHOS SDK.

    docker run --rm --security-opt seccomp=unconfined -v <this project>:/repo -v <totk-android>:/up:ro \\
        -v <MacNativeGames>\\games\\mkw\\third_party\\d2r_gfx:/mm:ro -v <nxnative>\\dm:/nx:ro mng-vk-host:lavapipe \\
        python3 /repo/native-harmonyos/tools/sparse_selftest/run.py all

Sources are staged as build_ohos.py stages them (the overlay's file where there is one, the Android port's otherwise) into
a temporary folder and built with gcc: -DTOTK_GAME_MKW -DGAME_NS2 for the Mario Kart World build, without them for the
comparison builds. The /mm mount (MacNativeGames' kartnative-derived nvn_tex.c) is optional: T1.7 is skipped without it;
so is /nx (nxnative's nvn_tex.c, the sparse 3D rule): T1.8 is skipped without it. T1.9 is t_layout run again with
TOTK_OHOS_SPARSE_LAYOUT=0.
seccomp=unconfined only lets T2's ThreadSanitizer build turn address randomisation off (setarch -R); without it that one
item is skipped. T2 itself runs under AddressSanitizer + UBSan.
Each test prints PASS / FAIL / SKIP lines; the last line here is the summary; exit status 0 only when nothing failed.
Options: --up DIR (games/totk of the Android port), --mm DIR, --keep (keep the build folder), --quick (smaller sweeps)."""
import argparse, os, shutil, subprocess, sys, tempfile, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
MN = HERE.parents[1]                       # native-harmonyos
OVERLAY = MN / "overlay"
LAYOUT_REF = MN / "mkw" / "design-scripts" / "r3" / "layout_ref.py"

ap = argparse.ArgumentParser()
ap.add_argument("tests", nargs="*", default=["all"])
ap.add_argument("--up", default=os.environ.get("SPARSE_UP", "/up/games/totk"))
ap.add_argument("--mm", default=os.environ.get("SPARSE_MM", "/mm"))
ap.add_argument("--nx", default=os.environ.get("SPARSE_NX", "/nx"))
ap.add_argument("--keep", action="store_true")
ap.add_argument("--quick", action="store_true")
a = ap.parse_args()
want = {t.lower() for t in a.tests}
if "all" in want: want = {"t1", "t2", "t3", "t4", "t5", "t7", "t8", "t9", "t10", "t11", "t12", "t13", "t14", "t20", "t21", "t22"}
UP = Path(a.up)
MM = Path(a.mm)
NXN = Path(a.nx)
if not (UP / "third_party" / "d2r_gfx" / "gfx" / "nvn" / "nvn_tex.c").exists():
    sys.exit(f"the Android port's games/totk not found at {UP} (--up)")

work = Path(tempfile.mkdtemp(prefix="sparse_selftest_"))
STAGE = work / "src"
for rel in ("third_party/d2r_gfx/gfx/nvn", "third_party/d2r_gfx/gfx/tex"):   # the reference files, then the overlay on top
    shutil.copytree(UP / rel, STAGE / rel, dirs_exist_ok=True)
    if (OVERLAY / rel).exists(): shutil.copytree(OVERLAY / rel, STAGE / rel, dirs_exist_ok=True)
NVN = STAGE / "third_party/d2r_gfx/gfx/nvn"
TEX = STAGE / "third_party/d2r_gfx/gfx/tex"
CC = os.environ.get("CC", "gcc")
CFLAGS = ["-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
          "-Wno-missing-field-initializers", "-D_GNU_SOURCE", "-pthread", "-I" + str(HERE), "-I" + str(NVN), "-I" + str(NVN / "include"), "-I" + str(TEX)]
MKW = ["-DTOTK_GAME_MKW=1", "-DGAME_NS2=1"]
RENAME = ["nvn_tex_layout", "nvn_tex_level_offset", "nvn_fmt_bpb", "nvn_tex_level_tiles", "nvn_tex_level_gobs", "nvn_tex_sparse_tiles", "nvn_fmt_is_bc",
          "nvn_tbuf_rows", "nvn_tex_content_size", "nvn_tex_host_size", "nvn_tex_sparse_block"]
results = []   # (status, id, text)


def sh(cmd, env=None, timeout=1800):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env, timeout=timeout)
    return r.returncode, r.stdout, r.stderr


def build(out, sources, flags, extra_link=()):
    objs = []
    for s in sources:
        src, fl = (s if isinstance(s, tuple) else (s, []))
        o = work / (out + "_" + Path(src).stem + "_" + str(len(objs)) + ".o")
        rc, so, se = sh([CC, *CFLAGS, *flags, *fl, "-c", src, "-o", o])
        if rc:
            print(se[-4000:]); return None
        warn = [l for l in se.splitlines() if "warning:" in l]
        for l in warn[:20]: print("  [warning]", l)
        objs.append(o)
    exe = work / out
    rc, so, se = sh([CC, *CFLAGS, *flags, *objs, "-o", exe, *extra_link])
    if rc:
        print(se[-4000:]); return None
    return exe


def run(exe, args=(), env=None, tag="", parse=True):
    t0 = time.time()
    rc, so, se = sh([exe, *args], env=env)
    sys.stdout.write(so if parse else "".join(l + "\n" for l in so.splitlines() if not l.startswith(("PASS", "FAIL", "SKIP"))))
    if se.strip(): sys.stdout.write("".join("  | " + l + "\n" for l in se.splitlines()[-60:]))
    for l in (so.splitlines() if parse else ()):
        p = l.split(" ", 2)
        if p[0] in ("PASS", "FAIL", "SKIP"): results.append((p[0], p[1], p[2] if len(p) > 2 else ""))
    if rc and parse and not any(s == "FAIL" for s, *_ in results):
        results.append(("FAIL", tag or exe.name, f"exit status {rc}"))
    print(f"  ({exe.name} {' '.join(map(str, args))}: {time.time() - t0:.1f} s, exit {rc})", flush=True)
    return rc


def renamed(prefix):
    return ["-D%s=%s_%s" % (n, prefix, n) for n in RENAME]


cases = work / "cases.txt"
if want & {"t1", "t4"}:
    rc, so, se = sh([sys.executable, LAYOUT_REF, "cases"])
    if rc: sys.exit("layout_ref.py failed:\n" + se)
    cases.write_text(so)
    print(f"layout_ref.py: {so.count(chr(10))} cases", flush=True)

core = [NVN / "nvn_sparse.c", NVN / "nvn_tex.c", TEX / "nvn_deswizzle.c"]   # the Mario Kart World build of the NVN side

if "t1" in want:
    print("== T1 layout", flush=True)
    srcs = [(UP / "third_party/d2r_gfx/gfx/nvn/nvn_tex.c", renamed("up")),
            (NVN / "nvn_tex.c", renamed("oot")),
            (NVN / "nvn_tex.c", renamed("mkw") + MKW)]
    if (MM / "gfx/nvn/nvn_tex.c").exists(): srcs.append((MM / "gfx/nvn/nvn_tex.c", renamed("mm") + ["-I" + str(MM / "gfx/nvn")]))
    if (NXN / "gfx/nvn/nvn_tex.c").exists(): srcs.append((NXN / "gfx/nvn/nvn_tex.c", renamed("nx") + ["-I" + str(NXN / "gfx/nvn")]))
    # each copy must see its own nvn_tex.h first: UP's, MM's and nxnative's next to their source, the overlay's in NVN
    exe = build("t_layout", srcs + [HERE / "t_layout.c"], [])
    if exe:
        run(exe, [cases, "60000" if a.quick else "300000"], tag="T1")
        run(exe, [cases, "60000" if a.quick else "300000"], env=dict(os.environ, TOTK_OHOS_SPARSE_LAYOUT="0"), tag="T1.9")
    else: results.append(("FAIL", "T1", "build"))

if "t2" in want:
    print("== T2 nvn_sparse page tables", flush=True)
    san = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    exe = build("t_nvn_sparse", core + [HERE / "t_nvn_sparse.c"], MKW + ["-DNVN_SPARSE_TESTS"] + san)
    if exe:
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        run(exe, ["150" if a.quick else "400"], env=env, tag="T2")
        run(exe, ["off"], env=dict(env, TOTK_OHOS_SPARSE="0"), tag="T2.0")
    else: results.append(("FAIL", "T2", "build"))
    exe = build("t_nvn_sparse_tsan", core + [HERE / "t_nvn_sparse.c"], MKW + ["-DNVN_SPARSE_TESTS", "-fsanitize=thread", "-O1"])
    if exe:
        # ThreadSanitizer refuses the address-space randomisation of recent kernels ("unexpected memory mapping"): run
        # the program with randomisation off (setarch -R)
        setarch = shutil.which("setarch")
        if not setarch or sh([setarch, os.uname().machine, "-R", "true"])[0]:
            results.append(("SKIP", "T2.tsan", "setarch -R not permitted: run the container with --security-opt seccomp=unconfined"))
        else:
            wrap = work / "t_nvn_sparse_tsan.sh"
            wrap.write_text(f"#!/bin/sh\nexec {setarch} {os.uname().machine} -R {exe} \"$@\"\n")
            wrap.chmod(0o755)
            rc = run(wrap, ["40"], env=dict(os.environ, TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1"), tag="T2-tsan", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T2.tsan", "T2 under ThreadSanitizer (40 random rounds): every item passed, no data race reported" if rc == 0 else f"ThreadSanitizer: exit {rc}"))
    else: results.append(("FAIL", "T2.tsan", "build"))

if "t3" in want:
    print("== T3 deswizzle", flush=True)
    for name, fl in (("t_deswizzle_ns2", MKW), ("t_deswizzle_x1", ["-DTOTK_GAME_MKW=1"])):
        exe = build(name, core + [HERE / "t_deswizzle.c"], fl + ["-DNVN_SPARSE_TESTS"])
        if exe: run(exe, tag=name)
        else: results.append(("FAIL", name, "build"))
    # integration: the Vulkan side's parallel upload deswizzle (overlay android/gfx/vk_upload_pool.c) on sparse layouts
    GFX = STAGE / "android/gfx"
    GFX.mkdir(parents=True, exist_ok=True)
    for f in ("vk_upload_pool.c", "vk_upload_pool.h"):
        shutil.copy2((OVERLAY / "android/gfx" / f) if (OVERLAY / "android/gfx" / f).exists() else UP / "android/gfx" / f, GFX / f)
    exe = build("t_upload_pool", [NVN / "nvn_tex.c", TEX / "nvn_deswizzle.c", GFX / "vk_upload_pool.c", HERE / "t_upload_pool.c"], MKW + ["-I" + str(GFX)])
    if exe: run(exe, tag="T3.pool")
    else: results.append(("FAIL", "T3.pool", "build"))

if "t4" in want:
    print("== T4 geometry", flush=True)
    exe = build("t_geom", core + [HERE / "t_geom.c"], MKW + ["-DNVN_SPARSE_TESTS"])
    if exe: run(exe, [cases], tag="T4")
    else: results.append(("FAIL", "T4", "build"))

if "t5" in want:
    print("== T5 Vulkan side", flush=True)
    t5 = HERE / "run_t5.py"
    if t5.exists():
        rc, so, se = sh([sys.executable, t5, "--stage", STAGE, "--work", work, "--up", UP], timeout=3600)
        sys.stdout.write(so + se)
        for l in so.splitlines():
            p = l.split(" ", 2)
            if p[0] in ("PASS", "FAIL", "SKIP"): results.append((p[0], p[1], p[2] if len(p) > 2 else ""))
        if rc and not any(s == "FAIL" and i.startswith("T5") for s, i, _ in results): results.append(("FAIL", "T5", f"run_t5.py exit {rc}"))
    else:
        results.append(("SKIP", "T5", "Vulkan side: run_t5.py / t_vk_sparse.c not written yet"))

if want & {"t7", "t8"}:
    # totk_vpool.c includes the runtime's ../../host/hle.h: a stand-in with stderr logging (as nvn_sparse.c's NVN_SPARSE_TESTS);
    # a function without a format attribute, as the runtime's LOG has none (its %llx of int64_t is fine on LP64)
    hle = STAGE / "third_party/d2r_gfx/host/hle.h"
    hle.parent.mkdir(parents=True, exist_ok=True)
    hle.write_text("#pragma once\n#include <stdarg.h>\n#include <stdio.h>\n#include <stdlib.h>\n"
                   "static inline void t7_log(const char *f, ...) { va_list a; va_start(a, f); fputs(\"[totk-gfx] \", stderr); vfprintf(stderr, f, a); va_end(a); fputc('\\n', stderr); }\n"
                   "#define LOG(...) t7_log(__VA_ARGS__)\n"
                   "#define die(...) do { LOG(__VA_ARGS__); abort(); } while (0)\n")

if "t7" in want:
    print("== T7 what the host touches of a texture's storage (mkw-boot7-p3)", flush=True)
    # vk_extent.h: the helpers vk_res.c runs for write-back landings and CPU texel copies (T7.6)
    GFX7 = STAGE / "android/gfx"
    GFX7.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_extent.h", GFX7 / "vk_extent.h")
    exe = build("t_extent", core + [NVN / "totk_vpool.c", HERE / "t_extent.c"], MKW + ["-DNVN_SPARSE_TESTS", "-I" + str(GFX7)])
    if exe:
        run(exe, ["10000" if a.quick else "40000"], tag="T7")
        for mode in ("none", "zero", "shared"):
            env = dict(os.environ)
            if mode == "none": env.pop("TOTK_OHOS_SPARSE_RESERVE", None)
            else: env["TOTK_OHOS_SPARSE_RESERVE"] = mode
            run(exe, ["reserve", mode], env=env, tag="T7.5." + mode)
    else: results.append(("FAIL", "T7", "build"))

if "t8" in want:
    print("== T8 second mappings of guest ranges that are not one mapping (mkw-boot8 SIGBUS)", flush=True)
    # vk_guest_map.h: the code nvn_vk.c's lazy pool backing and mtl_guest_alias run; totk_vpool.c with the test's mtl_guest_alias
    GFX8 = STAGE / "android/gfx"
    GFX8.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_guest_map.h", GFX8 / "vk_guest_map.h")
    exe = build("t_guest_map", core + [NVN / "totk_vpool.c", HERE / "t_guest_map.c"], MKW + ["-DNVN_SPARSE_TESTS", "-I" + str(GFX8)])
    if exe: run(exe, ["600" if a.quick else "3000"], tag="T8")
    else: results.append(("FAIL", "T8", "build"))
    # the same under AddressSanitizer + UBSan; the children's faults are the test's own (its handler, not ASan's)
    exe = build("t_guest_map_san", core + [NVN / "totk_vpool.c", HERE / "t_guest_map.c"],
                MKW + ["-DNVN_SPARSE_TESTS", "-I" + str(GFX8), "-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
    if exe:
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:handle_segv=0:handle_sigbus=0:allow_user_segv_handler=1",
                   UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        rc = run(exe, ["300" if a.quick else "1000"], env=env, tag="T8-san", parse=False)
        results.append(("PASS" if rc == 0 else "FAIL", "T8.san", "T8 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
    else: results.append(("FAIL", "T8.san", "build"))

if "t9" in want:
    print("== T9 NVN's counted multi-draws (mkw-race3-pd: MultiDrawElementsIndirectCount was dropped)", flush=True)
    GFX9 = STAGE / "android/gfx"
    GFX9.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_mdi.h", GFX9 / "vk_mdi.h")
    spv = []
    for stage in ("vert", "frag"):
        out = work / f"t_mdi.{stage}.spv"
        rc, so, se = sh(["glslangValidator", "-V", "--target-env", "vulkan1.3", HERE / f"t_mdi.{stage}", "-o", out])
        if rc: print(so + se); spv = None; break
        spv.append(out)
    if spv is None: results.append(("FAIL", "T9", "glslangValidator"))
    for name, extra in (("t_mdi", []), ("t_mdi_san", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])):
        exe = build(name, [HERE / "t_mdi.c"], MKW + ["-I" + str(GFX9)] + extra, extra_link=["-lvulkan"])
        if not exe: results.append(("FAIL", "T9" if not extra else "T9.san", "build")); continue
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        if not extra: run(exe, [str(x) for x in (spv or [])], env=env, tag="T9")
        else:
            rc = run(exe, [str(x) for x in (spv or [])], env=env, tag="T9-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T9.san", "T9 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))

if "t10" in want:
    print("== T10 snorm8 output (mkw-race3-pd: texture ser 31520 cannot be a render target through view VkFormat 38)", flush=True)
    GFX10 = STAGE / "android/gfx"
    GFX10.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_snorm_out.h", GFX10 / "vk_snorm_out.h")
    spv = []
    # t_snorm_blend.vert / .frag, t_snorm_stamp.frag: T10.6 / T10.7 (the stamp stand-in as SPIR-V 1.3, as the game's modules)
    for src, env in (("t_snorm.vert", "vulkan1.3"), ("t_snorm.frag", "vulkan1.3"), ("t_snorm_int.frag", "vulkan1.3"), ("t_snorm_small.frag", "vulkan1.3"),
                     ("t_snorm_blend.vert", "vulkan1.3"), ("t_snorm_blend.frag", "vulkan1.3"), ("t_snorm_stamp.frag", "vulkan1.1")):
        out = work / (src + ".spv")
        rc, so, se = sh(["glslangValidator", "-V", "--target-env", env, HERE / src, "-o", out])
        if rc: print(so + se); spv = None; break
        spv.append(out)
    mkw = ["-", "-"]
    tar = MN.parent / "prepared/mkw/seed-build/loose-mkw917504.tar"   # the game's modules (the SNORM passes; the stamp), when the seed is at hand
    if tar.exists():
        import tarfile
        for i, (name, keep) in enumerate((("./mkw917504/4adf5ad6ba86751598e1dec7300e50dcf320f2ff9fc576777213d4c83c2112dd-b7530f698e76.spv", "mkw_4adf5ad6.spv"),
                                          ("./mkw917504/4298d2fa7103afcc77cd752ce28495f16e6be332c4595f8f1dcb8f38999ab479-b7530f698e76.spv", "mkw_4298d2fa.spv"))):
            try:
                with tarfile.open(tar) as t:
                    data = t.extractfile(t.getmember(name)).read()
                (work / keep).write_bytes(data); mkw[i] = work / keep
            except (KeyError, OSError) as e: print("  (an MKW module is not in the seed archive:", e, ")")
    else: results.append(("SKIP", "T10.mkw", "no prepared/mkw seed archive: the game's modules (4adf5ad6, 4298d2fa) are not checked"))
    if spv is None: results.append(("FAIL", "T10", "glslangValidator"))
    else:
        outdir = work / "t10"; outdir.mkdir(exist_ok=True)
        for name, extra in (("t_snorm", []), ("t_snorm_san", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])):
            # -ffp-contract=off: T10.7's CPU reference of the blend is plain float arithmetic, as the epilogue's NoContraction
            exe = build(name, [HERE / "t_snorm.c"], MKW + ["-I" + str(GFX10), "-ffp-contract=off"] + extra, extra_link=["-lvulkan", "-lm"])
            if not exe: results.append(("FAIL", "T10" if not extra else "T10.san", "build")); continue
            env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
            args = [str(x) for x in spv + mkw] + [str(outdir)]
            if not extra: run(exe, args, env=env, tag="T10")
            else:
                rc = run(exe, args, env=env, tag="T10-san", parse=False)
                results.append(("PASS" if rc == 0 else "FAIL", "T10.san", "T10 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
        mods = sorted(outdir.glob("*.spv"))
        bad = []
        for m in mods:
            rc, so, se = sh(["spirv-val", "--target-env", "vulkan1.3", m])
            if rc: bad.append(m.name); print(so + se)
            if m.read_bytes()[4:8] == bytes((0, 3, 1, 0)):   # SPIR-V 1.3, as the game's modules: under Vulkan 1.1 too
                rc, so, se = sh(["spirv-val", "--target-env", "vulkan1.1", m])
                if rc: bad.append(m.name + " (vulkan1.1)"); print(so + se)
        results.append(("FAIL" if bad or not mods else "PASS", "T10.3", f"spirv-val of the patched modules ({', '.join(m.name for m in mods)})" + (f": {bad} invalid" if bad else "")))

if "t11" in want:
    print("== T11 flash dump verdicts (mkw-play-rec3: one-frame red / pink-white / blue / black blocks at the race start)", flush=True)
    GFX11 = STAGE / "android/gfx"
    GFX11.mkdir(parents=True, exist_ok=True)
    for f in ("vk_flash_detect.h", "vk_flash_ring.h", "vk_flash_gpu.h"):
        shutil.copy2(OVERLAY / "android/gfx" / f, GFX11 / f)
    san11 = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    env11 = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
    for name, extra in (("t_flash", []), ("t_flash_san", san11)):
        exe = build(name, [HERE / "t_flash.c"], MKW + ["-I" + str(GFX11)] + extra, extra_link=["-lm"])
        if not exe: results.append(("FAIL", "T11" if not extra else "T11.san", "build")); continue
        if not extra: run(exe, env=env11, tag="T11")
        else:
            rc = run(exe, env=env11, tag="T11-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T11.san", "T11 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
    # T11.r: the ring of frame slots and the writer's holds (vk_flash_ring.h; review of the flash dump, item 1), threads
    frames11 = "4000" if a.quick else "20000"
    for name, extra in (("t_flash_ring", []), ("t_flash_ring_san", san11)):
        exe = build(name, [HERE / "t_flash_ring.c"], MKW + ["-I" + str(GFX11)] + extra)
        if not exe: results.append(("FAIL", "T11.r" if not extra else "T11.r.san", "build")); continue
        if not extra: run(exe, [frames11], env=env11, tag="T11.r")
        else:
            rc = run(exe, [frames11], env=env11, tag="T11.r-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T11.r.san", "T11.r under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
    exe = build("t_flash_ring_tsan", [HERE / "t_flash_ring.c"], MKW + ["-I" + str(GFX11), "-fsanitize=thread", "-O1"])
    if exe:
        setarch = shutil.which("setarch")
        if not setarch or sh([setarch, os.uname().machine, "-R", "true"])[0]:
            results.append(("SKIP", "T11.r.tsan", "setarch -R not permitted: run the container with --security-opt seccomp=unconfined"))
        else:
            wrap = work / "t_flash_ring_tsan.sh"
            wrap.write_text(f"#!/bin/sh\nexec {setarch} {os.uname().machine} -R {exe} \"$@\"\n")
            wrap.chmod(0o755)
            rc = run(wrap, ["3000" if a.quick else "10000"], env=dict(os.environ, TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1"), tag="T11.r-tsan", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T11.r.tsan", "T11.r under ThreadSanitizer: every item passed, no data race reported" if rc == 0 else f"ThreadSanitizer: exit {rc}"))
    else: results.append(("FAIL", "T11.r.tsan", "build"))
    # T11.g: the GPU side on lavapipe (vk_flash_gpu.h: atlases, blits, copies, barriers; NaN through the RGBA16F atlas)
    for name, extra in (("t_flash_gpu", []), ("t_flash_gpu_san", san11)):
        exe = build(name, [HERE / "t_flash_gpu.c"], MKW + ["-I" + str(GFX11)] + extra, extra_link=["-lvulkan", "-lm"])
        if not exe: results.append(("FAIL", "T11.g" if not extra else "T11.g.san", "build")); continue
        if not extra: run(exe, env=env11, tag="T11.g")
        else:
            rc = run(exe, env=env11, tag="T11.g-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T11.g.san", "T11.g under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))

if "t12" in want:
    print("== T12 TOTK_OHOS_TEX_VOL_DECAY (P6 C2: untracked CPU-pool textures that changed once hashed every frame for good)", flush=True)
    GFX12 = STAGE / "android/gfx"
    GFX12.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_tex_vol.h", GFX12 / "vk_tex_vol.h")
    for name, extra in (("t_tex_vol", []), ("t_tex_vol_san", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])):
        exe = build(name, [HERE / "t_tex_vol.c"], MKW + ["-I" + str(GFX12)] + extra)
        if not exe: results.append(("FAIL", "T12" if not extra else "T12.san", "build")); continue
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        if not extra: run(exe, ["600" if a.quick else "3000"], env=env, tag="T12")
        else:
            rc = run(exe, ["300"], env=env, tag="T12-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T12.san", "T12 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))

if "t13" in want:
    print("== T13 TOTK_OHOS_PRESENT=direct (P10 2.4: SGSR1's picture straight into the presenter buffer's fitted rectangle)", flush=True)
    GFX13 = STAGE / "android/gfx"
    GFX13.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_present_direct.h", GFX13 / "vk_present_direct.h")
    san13 = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    env13 = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
    for name, extra in (("t_present_direct", []), ("t_present_direct_san", san13)):
        exe = build(name, [HERE / "t_present_direct.c"], MKW + ["-I" + str(GFX13)] + extra)
        if not exe: results.append(("FAIL", "T13" if not extra else "T13.san", "build")); continue
        if not extra: run(exe, env=env13, tag="T13")
        else:
            rc = run(exe, env=env13, tag="T13-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T13.san", "T13 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
    # T13.g: today's present-copy and the direct copy on lavapipe (the GPU track's G4 prototype)
    spv13 = []
    for stage in ("vert", "frag"):
        out = work / f"t_present_direct.{stage}.spv"
        rc, so, se = sh(["glslangValidator", "-V", "--target-env", "vulkan1.3", HERE / f"t_present_direct.{stage}", "-o", out])
        if rc: print(so + se); spv13 = None; break
        spv13.append(out)
    if spv13 is None: results.append(("FAIL", "T13.g", "glslangValidator"))
    else:
        for name, extra in (("t_present_direct_gpu", []), ("t_present_direct_gpu_san", san13)):
            exe = build(name, [HERE / "t_present_direct_gpu.c"], MKW + ["-I" + str(GFX13)] + extra, extra_link=["-lvulkan"])
            if not exe: results.append(("FAIL", "T13.g" if not extra else "T13.g.san", "build")); continue
            if not extra: run(exe, [str(x) for x in spv13], env=env13, tag="T13.g")
            else:
                rc = run(exe, [str(x) for x in spv13], env=env13, tag="T13.g-san", parse=False)
                results.append(("PASS" if rc == 0 else "FAIL", "T13.g.san", "T13.g under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))

if "t14" in want:
    print("== T14 TOTK_OHOS_MESH_FB_BATCH (P10 2.6: a mesh run's feedback copies in one vkCmdCopyBuffer, the last draw of each site)", flush=True)
    GFX14 = STAGE / "android/gfx"
    GFX14.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_mesh_fb.h", GFX14 / "vk_mesh_fb.h")
    san14 = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    env14 = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
    for name, extra in (("t_mesh_fb", []), ("t_mesh_fb_san", san14)):
        exe = build(name, [HERE / "t_mesh_fb.c"], MKW + ["-I" + str(GFX14)] + extra)
        if not exe: results.append(("FAIL", "T14" if not extra else "T14.san", "build")); continue
        if not extra: run(exe, ["600" if a.quick else "3000"], env=env14, tag="T14")
        else:
            rc = run(exe, ["600"], env=env14, tag="T14-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T14.san", "T14 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
    # G6: the copies on lavapipe (t_mesh_fb.comp stands in for the kernels)
    spv14 = work / "t_mesh_fb.comp.spv"
    rc, so, se = sh(["glslangValidator", "-V", "--target-env", "vulkan1.3", HERE / "t_mesh_fb.comp", "-o", spv14])
    if rc: print(so + se); results.append(("FAIL", "G6", "glslangValidator"))
    else:
        for name, extra in (("t_mesh_fb_gpu", []), ("t_mesh_fb_gpu_san", san14)):
            exe = build(name, [HERE / "t_mesh_fb_gpu.c"], MKW + ["-I" + str(GFX14)] + extra, extra_link=["-lvulkan"])
            if not exe: results.append(("FAIL", "G6" if not extra else "G6.san", "build")); continue
            if not extra: run(exe, [spv14], env=env14, tag="G6")
            else:
                rc = run(exe, [spv14], env=env14, tag="G6-san", parse=False)
                results.append(("PASS" if rc == 0 else "FAIL", "G6.san", "G6 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))

if "t20" in want:
    print("== T20 TOTK_OHOS_MKW_PSO_STATS (2026-12-01 analysis, visual track B2 / review of B1: pipeline cache hits, classes of new keys)", flush=True)
    GFX20 = STAGE / "android/gfx"
    GFX20.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_pso_stats.h", GFX20 / "vk_pso_stats.h")
    san20 = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    env20 = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
    for name, extra in (("t_pso_stats", []), ("t_pso_stats_san", san20)):
        exe = build(name, [HERE / "t_pso_stats.c"], MKW + ["-I" + str(GFX20)] + extra)
        if not exe: results.append(("FAIL", "T20" if not extra else "T20.san", "build")); continue
        if not extra: run(exe, env=env20, tag="T20")
        else:
            rc = run(exe, env=env20, tag="T20-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T20.san", "T20 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
    # T20.g: the feedback chain on lavapipe (vk_pso_stats.h pso_feedback_chain as vk_draw.c pipe_create_kind uses it)
    spv20 = []
    for src in ("t_pso_fb.vert", "t_pso_fb.frag"):
        out = work / (src + ".spv")
        rc, so, se = sh(["glslangValidator", "-V", "--target-env", "vulkan1.3", HERE / src, "-o", out])
        if rc: print(so + se); spv20 = None; break
        spv20.append(out)
    if spv20 is None: results.append(("FAIL", "T20.g", "glslangValidator"))
    else:
        for name, extra in (("t_pso_fb_gpu", []), ("t_pso_fb_gpu_san", san20)):
            exe = build(name, [HERE / "t_pso_fb_gpu.c"], MKW + ["-I" + str(GFX20)] + extra, extra_link=["-lvulkan"])
            if not exe: results.append(("FAIL", "T20.g" if not extra else "T20.g.san", "build")); continue
            if not extra: run(exe, [str(x) for x in spv20], env=env20, tag="T20.g")
            else:
                rc = run(exe, [str(x) for x in spv20], env=env20, tag="T20.g-san", parse=False)
                results.append(("PASS" if rc == 0 else "FAIL", "T20.g.san", "T20.g under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))

if "t21" in want:
    print("== T21 TOTK_OHOS_CS_BARRIER (P10 2.1 / 2.5: full barriers around compute dispatches deduplicated, or kept only where the game or the backend needs them)", flush=True)
    GFX21 = STAGE / "android/gfx"
    GFX21.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_cs_barrier.h", GFX21 / "vk_cs_barrier.h")
    san21 = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    env21 = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1", TSAN_OPTIONS="halt_on_error=1")
    for name, extra in (("t_cs_barrier", []), ("t_cs_barrier_san", san21)):
        exe = build(name, [HERE / "t_cs_barrier.c"], MKW + ["-I" + str(GFX21)] + extra)
        if not exe: results.append(("FAIL", "T21" if not extra else "T21.san", "build")); continue
        if not extra: run(exe, ["150" if a.quick else "600"], env=env21, tag="T21")
        else:
            rc = run(exe, ["150"], env=env21, tag="T21-san", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T21.san", "T21 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
    # T21.tsan: the threads (T21.6) under ThreadSanitizer, address randomisation off as T2.tsan
    exe = build("t_cs_barrier_tsan", [HERE / "t_cs_barrier.c"], MKW + ["-I" + str(GFX21), "-fsanitize=thread", "-O1"])
    if not exe: results.append(("FAIL", "T21.tsan", "build"))
    else:
        setarch = shutil.which("setarch")
        if not setarch or sh([setarch, os.uname().machine, "-R", "true"])[0]:
            results.append(("SKIP", "T21.tsan", "setarch -R not permitted: run the container with --security-opt seccomp=unconfined"))
        else:
            wrap = work / "t_cs_barrier_tsan.sh"
            wrap.write_text(f"#!/bin/sh\nexec {setarch} {os.uname().machine} -R {exe} \"$@\"\n")
            wrap.chmod(0o755)
            rc = run(wrap, ["60"], env=dict(env21, TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1"), tag="T21-tsan", parse=False)
            results.append(("PASS" if rc == 0 else "FAIL", "T21.tsan", "T21 under ThreadSanitizer: every item passed, no data race reported" if rc == 0 else f"ThreadSanitizer: exit {rc}"))

if "t22" in want:
    print("== T22 TOTK_OHOS_MKW_PROBE_ATLAS (the probe filter chain's 18 one-draw passes as cells of one pass, then copies)", flush=True)
    import re, struct
    GFX22 = STAGE / "android/gfx"
    GFX22.mkdir(parents=True, exist_ok=True)
    shutil.copy2(OVERLAY / "android/gfx/vk_probe_atlas.h", GFX22 / "vk_probe_atlas.h")
    san22 = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    env22 = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
    # vk_shader.c's spirv_fragcoord_xy as it is there (its out-of-memory DIE made abort)
    src = (OVERLAY / "android/gfx/vk_shader.c").read_text(encoding="utf-8")
    m = re.search(r"static int spirv_fragcoord_xy\(const uint32_t \*w, size_t nw\) \{.*?\n\}\r?\n", src, re.S)
    fc = work / "pa_fragcoord.h"
    fc.write_text(m.group(0).replace("\r\n", "\n").replace('DIE("native UI: out of memory classifying FragCoord")', "abort()") if m else "", encoding="utf-8")
    spv22 = {}
    for key, src_name, defs in (("vert", "t_probe_atlas.vert", []), ("frag", "t_probe_atlas.frag", []), ("xy", "t_probe_atlas.frag", ["-DXY"]),
                                ("kill", "t_probe_atlas.frag", ["-DNEG_KILL"]), ("branch", "t_probe_atlas.frag", ["-DNEG_BRANCH"]),
                                ("missing", "t_probe_atlas.frag", ["-DNEG_MISSING"]), ("call", "t_probe_atlas.frag", ["-DNEG_CALL"])):
        out = work / f"t_probe_atlas_{key}.spv"
        rc, so, se = sh(["glslangValidator", "-V", "--target-env", "vulkan1.3", *defs, HERE / src_name, "-o", out])
        if rc: print(so + se); spv22 = None; break
        spv22[key] = out
    # the game's two chain modules from the seed pack (TOTKVKP1: 32-byte header, 104-byte entries: name[84], flags, offset, length)
    games = []   # prepared/ is not in git: a worktree finds it in the repository MKW_REPO names (default /repo)
    packs = [r / "prepared/mkw" / k / "shaders/mkw917504/seed.vkpack" for r in (MN.parent, Path(os.environ.get("MKW_REPO", "/repo")))
             for k in ("seed-fill4", "seed-fill3", "seed-build")]
    for f in packs:
        if not f.exists(): continue
        try:
            with open(f, "rb") as fh:
                magic, version, size, count, total = struct.unpack("<8sIIQQ", fh.read(32))
                index = fh.read(104 * count)
                for i in range(count):
                    name, flags, off, length = struct.unpack_from("<84sIQQ", index, 104 * i)
                    name = name.rstrip(b"\0").decode("ascii", "replace")
                    if name.endswith(".spv") and (name.startswith("4744589bb8f9f7dd") or name.startswith("765844f5609bb11b")):
                        fh.seek(off); out = work / name; out.write_bytes(fh.read(length)); games.append(out)
        except (OSError, struct.error) as e:
            print("  (the seed pack", f, "could not be read:", e, ")"); games = []; continue
        break
    if spv22 is None: results.append(("FAIL", "T22", "glslangValidator"))
    else:
        args22 = [f"plain={spv22['frag']}", f"xy={spv22['xy']}"] + [f"neg={spv22[k]}" for k in ("kill", "branch", "missing", "call")] + [f"game={g}" for g in games]
        for name, extra in (("t_probe_atlas", []), ("t_probe_atlas_san", san22)):
            exe = build(name, [HERE / "t_probe_atlas.c"], MKW + ["-I" + str(GFX22), f'-DPA_FRAGCOORD="{fc}"'] + extra, extra_link=["-lm"])
            if not exe: results.append(("FAIL", "T22" if not extra else "T22.san", "build")); continue
            if not extra: run(exe, args22, env=env22, tag="T22")
            else:
                rc = run(exe, args22, env=env22, tag="T22-san", parse=False)
                results.append(("PASS" if rc == 0 else "FAIL", "T22.san", "T22 under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))
        argsg = [str(spv22["vert"]), str(spv22["frag"]), str(spv22["xy"])]
        for name, extra in (("t_probe_atlas_gpu", []), ("t_probe_atlas_gpu_san", san22)):
            exe = build(name, [HERE / "t_probe_atlas_gpu.c"], MKW + ["-I" + str(GFX22)] + extra, extra_link=["-lvulkan", "-lm"])
            if not exe: results.append(("FAIL", "T22.g" if not extra else "T22.g.san", "build")); continue
            if not extra: run(exe, argsg, env=env22, tag="T22.g")
            else:
                rc = run(exe, argsg, env=env22, tag="T22.g-san", parse=False)
                results.append(("PASS" if rc == 0 else "FAIL", "T22.g.san", "T22.g under AddressSanitizer + UBSan: every item passed" if rc == 0 else f"exit {rc}"))

if a.keep: print("build folder:", work)
else: shutil.rmtree(work, ignore_errors=True)
n = {s: sum(1 for x in results if x[0] == s) for s in ("PASS", "FAIL", "SKIP")}
print("\n".join(f"{s} {i} {t}" for s, i, t in results if s != "PASS"))
print(f"summary: {n['PASS']} passed, {n['FAIL']} failed, {n['SKIP']} skipped")
sys.exit(1 if n["FAIL"] else 0)
