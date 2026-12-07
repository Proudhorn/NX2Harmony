"""SW5 P1b host tests (docs/DESIGN-SW5.md section 10 P1b, 5.14): T13 the GPU expansion of indirect quads (vk_quad_xp.h,
ohos/shaders/sw5_quad_xp.comp, vk_draw.c quad_xp_draw), T14 the buffer textures' view format by the class the shader
declares (vk_tbuf_fmt.h, vk_res.c tbuf_as, vk_shader.c tbuf_classes), each with its reverse controls (a check that cannot
fail proves nothing: OPT-PLAYBOOK 14 step 3).

    docker run --rm -v <SW5 worktree>:/repo:ro -v <totk-android>:/up:ro mng-vk-host:lavapipe \\
        python3 /repo/native-harmonyos/tools/sparse_selftest/run_p1b.py [t13] [t14] [reverse] [--jobs N]

Sources are staged as build_ohos.py stages them (the Android port's games/totk third_party/d2r_gfx/gfx/{nvn,tex}, then the
overlay over them; the overlay's android/gfx and the tree's ohos/shaders) into a temporary folder; gcc builds:
  T13  t_quad_xp.c with -DQX_FAKE against t_quad_xp_fake.h (T13.1-T13.3), plain and with AddressSanitizer + UBSan;
       t_quad_xp.c on lavapipe (T13.4 the embedded kernel word for word, T13.5 pixel for pixel against the CPU's expansion,
       each corner of a quad with its own flat value; Khronos validation with synchronization validation; t_quad_xp.vert /
       .frag through glslangValidator; nvn_vk.c's vk_barrier_all and vk_draw.c quad_indices' split lifted as they are into
       qx_gpu_lifted.inc), plain and with UBSan; shaders/spv_header.py --check (the embedded SPIR-V is what
       sw5_quad_xp.comp and sw5_tbuf_probe.comp compile to now: T13.0); t_quad_xp_walk.c (T13.6: vk_draw.c's SW5 quad
       block, quad_xp_draw and draw()'s SW5 hook lifted as they are, the call sites in record_buffers and draw_buffers
       checked on the text), plain and ASan + UBSan, and once more with TOTK_OHOS_QUAD_XP=0 (T13.6off); t_mdi.c, Mario
       Kart World's T9, built with SW5's macros (T13.7: the record layout and the MDI replay SW5 now shares), plain and
       ASan + UBSan;
  T14  t_tbuf_fmt.c (T14.1 the SPIR-V scan on t_tbuf_scan.comp, T14.2 the format table, T14.2b the binding class, the
       probe's words, judge and pick; T14.3 on lavapipe: float, uint and sint declarations, t_tbuf_read.comp, over R32 /
       RGBA32 buffer textures of each class, bit for bit; T14.6 on lavapipe: vk_tbuf_probe.h's probe and vk_res.c's
       vk_tbuf_probe_init lifted as it is), plain and UBSan with lavapipe, ASan + UBSan without (-DTBUF_NO_GPU);
       t_tbuf_walk.c (T14.4 vk_res.c's tbuf_as, T14.5 vk_shader.c's tbuf_classes and T14.7 vk_draw.c's three texel buffer
       sites lifted as they are), plain and ASan + UBSan.
reverse: each mutation of T13_MUT / T14_MUT is applied to a copy of the staged file (vk_quad_xp.h, sw5_quad_xp.comp,
vk_draw.c, nvn_vk.c, vk_tbuf_fmt.h, vk_res.c, vk_shader.c), of a test file (t_quad_xp.c) or is a build flag, the named
programs rebuilt from it in every configuration they have, and must FAIL (exit status not 0 with a FAIL line of one of
their items: a build that breaks does not count). A mutation that only makes a lift's text check refuse the file is
counted apart ("refused by a text check only": it proves the text, not the behaviour) and listed in the summary; the
unmutated programs must have passed first. In the controls the lavapipe items run a smaller sweep (QX_QUICK=1). Controls
run --jobs at a time (default: half the CPUs Docker gives, at most 8).
The last line is the summary; exit status 0 only when every build, run and control passed. --keep keeps the build
folder; --up DIR the Android port's games/totk (default /up/games/totk)."""
import argparse, os, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
NH = HERE.parents[1]                       # native-harmonyos
OVERLAY = NH / "overlay"
SHADERS = NH / "ohos" / "shaders"
SW5 = ["-DTOTK_GAME_SW5=1", "-DGAME_SDK_OLD=1", "-DGAME_MOVIE_HOST=1"]   # build_ohos.py GAMES["sw5196608"] vdef
ap = argparse.ArgumentParser()
ap.add_argument("tests", nargs="*", default=["all"])
ap.add_argument("--up", default=os.environ.get("P1B_UP", "/up/games/totk"))
ap.add_argument("--keep", action="store_true")
ap.add_argument("--jobs", type=int, default=max(1, min(8, (os.cpu_count() or 2) // 2)))
a = ap.parse_args()
want = {t.lower() for t in a.tests}
if "all" in want: want = {"t13", "t14", "reverse"}
if "reverse" in want: want |= {"t13", "t14"}
UP = Path(a.up)
if not (UP / "third_party" / "d2r_gfx" / "gfx" / "nvn" / "nvn_obj.h").exists():
    sys.exit(f"the Android port's games/totk not found at {UP} (--up)")
work = Path(tempfile.mkdtemp(prefix="p1b_"))
STAGE = work / "src"
for rel in ("third_party/d2r_gfx/gfx/nvn", "third_party/d2r_gfx/gfx/tex"):
    shutil.copytree(UP / rel, STAGE / rel, dirs_exist_ok=True)
    if (OVERLAY / rel).exists(): shutil.copytree(OVERLAY / rel, STAGE / rel, dirs_exist_ok=True)
shutil.copytree(OVERLAY / "android" / "gfx", STAGE / "android" / "gfx", dirs_exist_ok=True)
shutil.copytree(SHADERS, STAGE / "shaders", dirs_exist_ok=True)
NVN, TEX, GFX, SH = STAGE / "third_party/d2r_gfx/gfx/nvn", STAGE / "third_party/d2r_gfx/gfx/tex", STAGE / "android" / "gfx", STAGE / "shaders"
CC = os.environ.get("CC", "gcc")
CFLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
          "-Wno-missing-field-initializers", "-D_GNU_SOURCE", "-pthread"]
SAN = {"plain": [], "asan": ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"],
       "ubsan": ["-fsanitize=undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]}
results = []   # (ok, text)


def say(ok, text):
    results.append((ok, text))
    print(("PASS " if ok else "FAIL ") + text, flush=True)


def sh(cmd, env=None, timeout=3600, cwd=None):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env, timeout=timeout, cwd=cwd)
    return r.returncode, r.stdout, r.stderr


def incs(first=()):
    return [f"-I{p}" for p in (*first, HERE, GFX, NVN, NVN / "include", TEX, SH)]


def build(out, src, flags, first=(), link=(), quiet=False):
    exe = work / out
    rc, so, se = sh([CC, *CFLAGS, *flags, *incs(first), src, "-o", exe, *link])
    if rc:
        if not quiet: print(se[-3000:], file=sys.stderr)
        return None
    return exe


def run(exe, args=(), env_add=None, quiet=False):
    env = dict(os.environ); env.update(env_add or {})
    rc, so, se = sh([exe, *args], env=env)
    if not quiet:
        sys.stdout.write("".join("  " + l + "\n" for l in so.splitlines()))
        if se.strip(): sys.stdout.write("".join("    " + l + "\n" for l in se.splitlines()[-30:]))
    return rc, so, se


def items_failed(out):
    return sorted({m.group(1) for m in re.finditer(r"^FAIL (\S+)", out, re.M)})


def glsl(src, out, defs=(), env="vulkan1.3"):
    rc, so, se = sh(["glslangValidator", "-V", "--target-env", env, *defs, src, "-o", out])
    if rc: print(so + se, file=sys.stderr)
    return out if not rc else None


def section(t, start, end_marker, what):
    """the text from `start` (once) to the first `end_marker` after it (excluded)"""
    if t.count(start) != 1: return None, f"{what}: {t.count(start)} starts"
    i = t.index(start); j = t.find(end_marker, i + len(start))
    if j < 0: return None, f"{what}: no end"
    return t[i:j], ""


def mutate(text, old, new, what):
    t = text.replace("\r\n", "\n")
    if t.count(old) != 1: raise SystemExit(f"mutation {what}: {t.count(old)} matches")
    return t.replace(old, new)


# ---------- T13 ----------
def lift_walk(draw_c, inc_out):
    """vk_draw.c's SW5 quad code as it is: the block before record_buffers, quad_xp_draw and draw()'s SW5 hook (as
    draw_sw5: the hook, then draw_body for the rest of draw()); the call sites in record_buffers / draw_buffers checked
    on the text. Returns '' or what is wrong with the text."""
    t = draw_c.replace("\r\n", "\n")
    blockA, why = section(t, "#ifdef TOTK_GAME_SW5\n/* ---------- SW5: DrawArraysIndirect / MultiDrawArraysIndirectCount of quads", "\n#endif\n", "the SW5 quad block")
    if why: return why
    a1 = t.index(blockA) + len(blockA)
    if "static int record_buffers(" not in t[a1:a1 + 300]: return "the SW5 quad block does not end right before record_buffers"
    blockB, why = section(t, "#ifdef TOTK_GAME_SW5\n/* SW5 (see \"SW5: DrawArraysIndirect", "\n#endif\n", "quad_xp_draw's block")
    if why: return why
    if "static void quad_xp_draw(const p_draw_idx *di) {" not in blockB: return "quad_xp_draw is not in its block"
    d0 = t.find("static void draw(const p_draw *dw, const p_draw_idx *di) {"); d1 = t.find("\n}\n", d0)
    hook = "#ifdef TOTK_GAME_SW5\n    if (di && di->prim == 7 && di->itype == NVN_MDI_ARRAYS && !g_qx.on) {"
    body = t[d0:d1]
    if d0 < 0 or body.count(hook) != 1: return "draw() has no SW5 quad hook"
    h0 = body.index(hook); h1 = body.find("\n    }\n#endif\n", h0)
    if h1 < 0: return "draw()'s SW5 quad hook has no end"
    if not (h1 < body.find("draw_body(dw, di);")): return "draw()'s quad hook is not before draw_body"
    hook_text = body[h0 + len("#ifdef TOTK_GAME_SW5\n"):h1 + len("\n    }\n")]   # what it does is proved by the cases (draw_sw5)
    r0 = t.find("static int record_buffers("); r1 = t.find("\n}\n", r0); rb = t[r0:r1]
    fill = "#ifdef TOTK_GAME_SW5\n    if (g_qx.on) return quad_xp_fill(d);"
    if fill not in rb or not (rb.find("if (g_mesh.on) {") < rb.find(fill) < rb.find("if (dw && prim == 7) {")):
        return "record_buffers does not hand g_qx.on draws to quad_xp_fill before the quad / MDI branches"
    w0 = t.find("static inline __attribute__((always_inline)) int draw_buffers("); w1 = t.find("\n}\n", w0); wb = t[w0:w1]
    emit = "        return quad_xp_emit(cb);\n"
    if "#ifdef TOTK_GAME_SW5\n    if (g_qx.on) {" not in wb or emit not in wb or not (wb.find("if (g_mesh.on) {") < wb.find(emit) < wb.find("if (dw && prim == 7) {")):
        return "draw_buffers does not hand g_qx.on draws to quad_xp_emit before the quad / MDI branches"
    inc_out.write_text("/* lifted from vk_draw.c by run_p1b.py */\n" + blockA[len("#ifdef TOTK_GAME_SW5\n"):] + "\n" + blockB[len("#ifdef TOTK_GAME_SW5\n"):] + "\n"
                       + "static void draw_sw5(const p_draw *dw, const p_draw_idx *di) {   /* draw()'s SW5 hook, then the rest of draw() */\n"
                       + hook_text + "    draw_body(dw, di);\n}\n", encoding="utf-8")
    return ""


def lift_gpu(nvn_c, draw_c, inc_out):
    """nvn_vk.c's vk_barrier_all and vk_draw.c quad_indices' split of quad q (and Mario Kart World's last-vertex form) as
    they are, for t_quad_xp.c's lavapipe build."""
    n = nvn_c.replace("\r\n", "\n"); d = draw_c.replace("\r\n", "\n")
    ba, why = section(n, "void vk_barrier_all(VkCommandBuffer cb) {\n", "\n}\n", "nvn_vk.c vk_barrier_all")
    if why: return why
    q0 = d.find("static void quad_indices(uint32_t quads) {"); q1 = d.find("\n}\n", q0)
    if q0 < 0 or q1 < 0: return "vk_draw.c: no quad_indices"
    body = d[q0:q1]
    m = re.findall(r"uint32_t v = q \* 4, t\[6\] = (\{[^}]*\});", body)
    m2 = re.findall(r"if \(pv_last\) \{ ([^}]*) \}", body)
    if len(m) != 1 or len(m2) != 1: return f"quad_indices: {len(m)} splits, {len(m2)} last-vertex forms"
    inc_out.write_text("/* lifted from nvn_vk.c and vk_draw.c by run_p1b.py */\n" + ba + "\n}\n"
                       + "static void qx_split(uint32_t v, int pv_last, uint32_t t[6]) {   /* quad_indices: quad q's six indices, v = 4q */\n"
                       + "    uint32_t s_[6] = " + m[0] + "; memcpy(t, s_, sizeof s_);\n    if (pv_last) { " + m2[0] + " }\n}\n", encoding="utf-8")
    return ""


def t13_build(prog, cfg, tag, first=(), texts=None, src=None, quiet=False):
    tx = texts or {}
    if prog == "fake": return build(f"t13_fake_{tag}_{cfg}", src or HERE / "t_quad_xp.c", ["-DQX_FAKE", *SAN[cfg]], first, quiet=quiet)
    if prog == "gpu":
        gdir = work / f"gpu_{tag}_{cfg}"; gdir.mkdir(exist_ok=True)
        why = lift_gpu(tx.get("nvn_vk.c") or (GFX / "nvn_vk.c").read_text(encoding="utf-8"), tx.get("vk_draw.c") or (GFX / "vk_draw.c").read_text(encoding="utf-8"), gdir / "qx_gpu_lifted.inc")
        if why: print(f"  lift ({tag}): {why}"); return "lift: " + why
        return build(f"t13_gpu_{tag}_{cfg}", src or HERE / "t_quad_xp.c", SAN[cfg], (gdir, *first), link=["-lvulkan"], quiet=quiet)
    wdir = work / f"walk_{tag}_{cfg}"; wdir.mkdir(exist_ok=True)
    why = lift_walk(tx.get("vk_draw.c") or (GFX / "vk_draw.c").read_text(encoding="utf-8"), wdir / "qx_walk_lifted.inc")
    if why: print(f"  lift ({tag}): {why}"); return "lift: " + why
    return build(f"t13_walk_{tag}_{cfg}", src or HERE / "t_quad_xp_walk.c", [*SW5, *SAN[cfg]], (wdir, *first), quiet=quiet)


T13_CONFIGS = {"fake": ("plain", "asan"), "walk": ("plain", "asan"), "gpu": ("plain", "ubsan")}


def t13_run(prog, exe, spv, quick=False, quiet=False):
    if exe is None or isinstance(exe, str): return False, [exe or "build"]
    env = {"QX_QUICK": "1"} if quick else None
    if prog == "gpu":
        rc, so, se = run(exe, [spv["gpu"], spv["ref"], spv["frag"]], env, quiet=quiet)
    else:
        rc, so, se = run(exe, env_add=env, quiet=quiet)
        if prog == "walk" and not rc:
            rc2, so2, se2 = run(exe, ["off"], {"TOTK_OHOS_QUAD_XP": "0"}, quiet=quiet); rc |= rc2; so += so2
    return rc == 0 and "FAIL" not in so and "SKIP" not in so, items_failed(so)


T13_MUT = [   # (name, file, old, new, the programs that must fail)
    ("M1 no dispatch (the expansion taken out)", "vk_quad_xp.h", "    vkCmdDispatch(cb, j->groups, 1, 1);\n", "", ("fake", "gpu", "walk")),
    ("M2 no lead (records read from the aligned offset)", "vk_quad_xp.h", "j.push = (vk_qx_push){n, stride / 4, (uint32_t)(lead / 4), quads};", "j.push = (vk_qx_push){n, stride / 4, 0, quads};", ("fake", "gpu")),
    ("M3 groups rounded down", "vk_quad_xp.h", "j.groups = (n + VK_QX_LOCAL - 1) / VK_QX_LOCAL;", "j.groups = n / VK_QX_LOCAL;", ("fake", "gpu")),
    ("M4 the arguments' stride not 20", "vk_quad_xp.h", "j.draw.stride = VK_QX_ARGS; ", "", ("fake", "gpu")),
    ("M5 the kernel without / 4 * 6", "sw5_quad_xp.comp", "dst.w[d] = min(src.w[s] / 4u, p.quads) * 6u;", "dst.w[d] = min(src.w[s], p.quads);", ("gpu",)),
    ("W1 quad_xp_draw without the conversion", "vk_draw.c", "    vk_qx_record(cb, V.dev, &g_qx_pipe, ds, &j);\n", "", ("walk",)),
    ("W2 quad_xp_draw without ending the pass", "vk_draw.c", "    if (R.open) g_qx_stat.splits++;\n    vk_end_rendering_at(VK_PASS_END_COMPUTE, 0);\n", "    if (R.open) g_qx_stat.splits++;\n", ("walk",)),
    ("W3 quad_xp_draw without g_qx.on", "vk_draw.c", "    g_qx.on = 1; g_qx.cmd = j.draw;", "    g_qx.cmd = j.draw;", ("walk",)),
    ("W4 no chunk boundary before the conversion", "vk_draw.c", "        if (lim > 0 && (g_split_submit || g_chunk_draws >= (uint64_t)lim) && !mesh_run_pending()) {", "        if (0) {", ("walk",)),
    ("W5 the compute set cache kept", "vk_draw.c", "    memset(g_bound_set[1], 0, sizeof g_bound_set[1]);", "", ("walk",)),
    ("W6 a draw in another submission not refused", "vk_draw.c", "    if (g_qx.sub == vk_submit_serial()) return 1;", "    return 1;", ("walk",)),
    ("W7 draw() without the quad hook", "vk_draw.c", "        quad_xp_draw(di); return;\n", "", ("walk",)),
    ("W8 quad_xp_draw without the barrier before the conversion", "vk_draw.c", "    vk_barrier_all(cb);   /* the records' writers (the game's kernels, copies) before the conversion reads them */\n", "", ("walk",)),
    ("W9 quad_xp_draw without the barrier after the conversion", "vk_draw.c", "    vk_barrier_all(cb);   /* the converted records before the draw reads them as indirect commands */\n", "", ("walk",)),
    ("W10 the pass dump without the records and the count", "vk_draw.c", "        pd_sb_add(di->ind, bytes); if (di->cnt) pd_sb_add(di->cnt, 4);\n    }\n    if (R.open) g_qx_stat.splits++;",
     "    }\n    if (R.open) g_qx_stat.splits++;", ("walk",)),
    ("W11 the transient taken before the plan's check", "vk_draw.c", "    if (!j.why) {   /* the room: the arguments, a transient of this submission */", "    {   /* the room: the arguments, a transient of this submission */", ("walk",)),
    ("S1 T13's conversion without the barrier before it (synchronization validation)", "t_quad_xp.c", "    vk_barrier_all(cb);   /* the records' writers before the conversion reads them */\n", "", ("gpu",)),
    ("S2 T13's conversion without the barrier after it (synchronization validation)", "t_quad_xp.c", "    vk_barrier_all(cb);   /* the converted records before the draw reads them as indirect commands */\n", "", ("gpu",)),
    ("S3 vk_barrier_all without the indirect command stage", "nvn_vk.c",
     "void vk_barrier_all(VkCommandBuffer cb) {\n    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,\n                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,",
     "void vk_barrier_all(VkCommandBuffer cb) {\n    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,\n                           .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,",
     ("gpu",)),
    ("P1 quad_indices' split rotated (corner 1 provokes)", "vk_draw.c", "uint32_t v = q * 4, t[6] = {v, v + 1, v + 2, v, v + 2, v + 3};", "uint32_t v = q * 4, t[6] = {v + 1, v + 2, v, v + 2, v + 3, v};", ("gpu",)),
]


def t13():
    spv = {k: glsl(HERE / src, work / f"t13_{k}.spv", defs) for k, src, defs in (("gpu", "t_quad_xp.vert", []), ("ref", "t_quad_xp.vert", ["-DREF"]), ("frag", "t_quad_xp.frag", []))}
    if not all(spv.values()): say(False, "T13: the test shaders do not compile"); return False, None
    ok = True
    for comp in ("sw5_quad_xp.comp", "sw5_tbuf_probe.comp"):
        rc, so, se = sh(["python3", SHADERS / "spv_header.py", SHADERS / comp, "--check"])
        say(rc == 0, "T13.0 " + (so.strip() or se.strip()))
        ok &= rc == 0
    for prog, cfgs in T13_CONFIGS.items():
        for cfg in cfgs:
            good, failed = t13_run(prog, t13_build(prog, cfg, "base"), spv)
            say(good, f"T13 {prog} [{cfg}]" + (f": failed {failed}" if failed else ""))
            ok &= good
    # T13.7: Mario Kart World's T9 (t_mdi.c: nvn_mdi_rec, vk_mdi.h's plan and vk_mdi_emit on lavapipe) built with SW5's
    # macros, the record layout SW5 now has (nvn_obj.h's MKW-or-SW5 p_draw_idx)
    mdi = [glsl(HERE / f"t_mdi.{st}", work / f"t_mdi.{st}.spv") for st in ("vert", "frag")]
    for cfg in ("plain", "asan"):
        exe = build(f"t13_mdi_{cfg}", HERE / "t_mdi.c", [*SW5, *SAN[cfg]], link=["-lvulkan"]) if all(mdi) else None
        good, failed = (False, ["build"]) if not exe else (lambda r: (r[0] == 0 and "FAIL" not in r[1] and "SKIP" not in r[1], items_failed(r[1])))(run(exe, mdi, {"ASAN_OPTIONS": "detect_leaks=0"}))
        say(good, f"T13.7 t_mdi.c (MKW's T9) with SW5's macros [{cfg}]" + (f": failed {failed}" if failed else ""))
        ok &= good
    return ok, spv


# ---------- T14 ----------
def lift_tbuf(res_c, shader_c, draw_c, inc_out):
    """vk_res.c's tbuf_as block, vk_shader.c's tbuf_classes and vk_draw.c's three texel buffer sites (site_record,
    site_fill, site_walk) as they are; where shader_load_k runs tbuf_classes checked on the text."""
    r = res_c.replace("\r\n", "\n"); s = shader_c.replace("\r\n", "\n"); d = draw_c.replace("\r\n", "\n")
    blockA, why = section(r, "#ifdef TOTK_GAME_SW5\n/* ---------- SW5: a buffer texture's view in the class the shader declares", "VkBufferView vk_tbuf_by_id_as(", "vk_res.c's tbuf_as block")
    if why: return why
    blockB, why = section(s, "#ifdef TOTK_GAME_SW5\n/* SW5 (docs/DESIGN-SW5.md 5.14, P1b; vk_tbuf_fmt.h): the scalar class", "\n#endif\n", "vk_shader.c's tbuf_classes")
    if why: return why
    call = "#ifdef TOTK_GAME_SW5\n    { static uint64_t nt; int m = tbuf_classes(sh, (const uint32_t *)spv, spv_len / 4);"
    m = re.search(r"^static vk_shader \*shader_load_k\([^;{]*\) \{$", s, re.M)   # the definition, not the declaration
    k0 = m.start() if m else -1; k1 = s.find("\n}\n", k0); body = s[k0:k1] if m else ""
    if call not in body or body.find(call) < body.find("spirv_mark_stores(sh,") or body.find(call) < body.find("sh->b[sh->nb++] = (vk_bind){"):
        return "shader_load_k does not run tbuf_classes on the module after its binding lines"
    tb = "if (b->dtype == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || b->dtype == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {"
    rec, why = section(d, "\n        " + tb + "\n#ifdef TOTK_GAME_SW5\n", "#endif\n        }\n", "vk_draw.c: the recorder's texel buffer binding")
    if why: return why
    fill, why = section(d, "                case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:\n#ifdef TOTK_GAME_SW5\n", "                    break;\n", "vk_draw.c: the empty texel buffer slot")
    if why: return why
    walk, why = section(d, "            /* texel buffers */\n            " + tb + "\n", "                continue;\n            }\n", "vk_draw.c: the walker's texel buffer binding")
    if why: return why
    for what, s in (("recorder", rec), ("empty slot", fill), ("walker", walk)):
        if s.count("#ifdef TOTK_GAME_SW5\n") != 1 or s.count("#else\n") != 1: return f"vk_draw.c: the {what}'s texel buffer site is not one SW5 / other games pair"
    inc_out.write_text("/* lifted from vk_res.c, vk_shader.c and vk_draw.c by run_p1b.py */\n" + blockA[len("#ifdef TOTK_GAME_SW5\n"):] + "\n" + blockB[len("#ifdef TOTK_GAME_SW5\n"):] + "\n"
                       + "static void site_record(const vk_bind *b, uint64_t texture, rec_desc *d) { for (int once_ = 1; once_; once_ = 0) {\n" + rec[1:] + "#endif\n        }\n} }\n"
                       + "static void site_fill(const vk_bind *b, fill_desc *in) { switch (b->dtype) {\n" + fill + "                    break;\n    default: break; } }\n"
                       + "static void site_walk(const vk_bind *b, int stage, walk_desc *d) { for (int once_ = 1; once_; once_ = 0) {\n" + walk + "                continue;\n            }\n} }\n",
                       encoding="utf-8")
    return ""


def lift_probe(res_c, inc_out):
    """vk_res.c's vk_tbuf_probe_init as it is (t_tbuf_fmt.c T14.6)."""
    r = res_c.replace("\r\n", "\n")
    s, why = section(r, "void vk_tbuf_probe_init(void) {\n", "\n}\n", "vk_res.c vk_tbuf_probe_init")
    if why: return why
    inc_out.write_text("/* lifted from vk_res.c by run_p1b.py */\n" + s + "\n}\n", encoding="utf-8")
    return ""


def t14_build(prog, cfg, tag, first=(), texts=None, flags=(), quiet=False):
    tx = texts or {}
    if prog == "fmt":
        gpu = cfg != "asan"
        fdir = work / f"tbf_{tag}_{cfg}"; fdir.mkdir(exist_ok=True)
        if gpu:
            why = lift_probe(tx.get("vk_res.c") or (GFX / "vk_res.c").read_text(encoding="utf-8"), fdir / "tbuf_probe_lifted.inc")
            if why: print(f"  lift ({tag}): {why}"); return "lift: " + why
        return build(f"t14_fmt_{tag}_{cfg}", HERE / "t_tbuf_fmt.c", [*SAN[cfg], *flags, *([] if gpu else ["-DTBUF_NO_GPU"])], (fdir, *first), link=["-lvulkan"] if gpu else [], quiet=quiet)
    wdir = work / f"tbw_{tag}_{cfg}"; wdir.mkdir(exist_ok=True)
    why = lift_tbuf(tx.get("vk_res.c") or (GFX / "vk_res.c").read_text(encoding="utf-8"), tx.get("vk_shader.c") or (GFX / "vk_shader.c").read_text(encoding="utf-8"),
                    tx.get("vk_draw.c") or (GFX / "vk_draw.c").read_text(encoding="utf-8"), wdir / "tbuf_walk_lifted.inc")
    if why: print(f"  lift ({tag}): {why}"); return "lift: " + why
    return build(f"t14_walk_{tag}_{cfg}", HERE / "t_tbuf_walk.c", [*SW5, *SAN[cfg], *flags], (wdir, *first), quiet=quiet)


T14_CONFIGS = {"fmt": ("plain", "ubsan", "asan"), "walk": ("plain", "asan")}


def t14_run(prog, exe, spv, quiet=False):
    if exe is None or isinstance(exe, str): return False, [exe or "build"]
    args = [spv["scan"]] + ([spv[k] for k in ("f", "u", "i", "f4", "u4", "i4")] if prog == "fmt" else [])
    rc, so, se = run(exe, args, quiet=quiet)
    return rc == 0 and "FAIL" not in so and "SKIP" not in so, items_failed(so)


T14_MUT = [   # (name, file or "-D", old, new, the programs that must fail)
    ("R1 no class view (the NVN format always)", "vk_tbuf_fmt.h", "if (rows[r][c] == f) { if (exact) *exact = 1; return rows[r][cls]; }", "if (rows[r][c] == f) { if (exact) *exact = 1; return f; }", ("fmt", "walk")),
    ("R2 the scan without signedness", "vk_tbuf_fmt.h", "ref[s] ? VK_TBUF_SINT : VK_TBUF_UINT", "VK_TBUF_UINT", ("fmt", "walk")),
    ("R3 the scan without the set", "vk_tbuf_fmt.h", "(set[v] != -1 && set[v] != 0)", "0", ("fmt", "walk")),
    ("R4 the GPU read through the NVN format's view", "-D", "-DTBUF_NVN_VIEW", "", ("fmt",), ("plain", "ubsan")),   # (the ASan build has no GPU item)
    ("R5 tbuf_as keeps a class view over a moved range", "vk_res.c", "if (*a && (x->tba_buffer[cls] != x->tb_buffer ||", "if (0 && (x->tba_buffer[cls] != x->tb_buffer ||", ("walk",)),
    ("R6 tbuf_as hands back the NVN view", "vk_res.c", "        if (*a) out = *a;\n", "", ("walk",)),
    ("R7 tbuf_classes without the module's class", "vk_shader.c", "b->is_int = (uint8_t)(cls[b->binding] - 1); n++;", "n++;", ("walk",)),
    ("R8 the walker's binding through the NVN view", "vk_draw.c", "d->t = h ? vk_tbuf_by_id_as((int)(h & 0xfffff), b->rw, tcls) : VK_NULL_HANDLE;", "d->t = h ? vk_tbuf_by_id((int)(h & 0xfffff), b->rw) : VK_NULL_HANDLE;", ("walk",)),
    ("R9 tbuf_as gives a written binding a class view", "vk_res.c", "int storage = writable || (cls >= 0 && (cls & VK_TBUF_STORAGE));", "int storage = (cls >= 0 && (cls & VK_TBUF_STORAGE));", ("walk",)),
    ("R10 tbuf_as without the probe's verdict", "vk_res.c", "if (vf != nf && cls == VK_TBUF_FLOAT && !g_tbuf_fview) {", "if (0) {", ("walk",)),
    ("R11 tbuf_as switches storage texel buffers", "vk_res.c", "    if (storage) {   /* the NVN view; another class reported */", "    if (0) {", ("walk",)),
    ("R12 the probe's judge sees no change", "vk_tbuf_fmt.h", "if (got[i] != vk_tbuf_probe_word(i)) {", "if (0 && got[i] != vk_tbuf_probe_word(i)) {", ("fmt",)),
    ("R13 the probe's words without denormals", "vk_tbuf_fmt.h", "return w[(i < 32 ? i : i * 7u) % 32u];", "return w[(i < 32 ? i : i * 7u) % 32u] | 0x00800000u;", ("fmt",)),
    ("R14 the pick keeps the float view whatever the probe says", "vk_tbuf_fmt.h", "return nvn_bad == 0 ? 0 : 1;", "return 1;", ("fmt",)),
    ("R15 vk_tbuf_bind_class without the storage descriptor", "vk_tbuf_fmt.h", "return (storage_descriptor || rw ? VK_TBUF_STORAGE : 0) | (is_int & 3);", "return (rw ? VK_TBUF_STORAGE : 0) | (is_int & 3);", ("fmt", "walk")),
    ("R16 vk_tbuf_probe_init without the pick", "vk_res.c", "g_tbuf_fview = vk_tbuf_fview_pick(bad[0], bad[1], env);", "g_tbuf_fview = 1;", ("fmt",), ("plain", "ubsan")),
    ("R17 the recorder's binding through the NVN view", "vk_draw.c", "vk_tbuf_by_id_record_as((int)(texture & 0xfffff), b->rw, &d->lag_range, &d->lag_reason, tcls)", "vk_tbuf_by_id_record((int)(texture & 0xfffff), b->rw, &d->lag_range, &d->lag_reason)", ("walk",)),
    ("R18 the empty slot not of the declared class", "vk_draw.c", "if (!in->t) in->t = vk_dummy_tbuf_as(vk_tbuf_bind_class(b->dtype == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, b->rw, b->is_int));", "if (!in->t) in->t = vk_dummy_tbuf();", ("walk",)),
]


def t14():
    spv = {"scan": glsl(HERE / "t_tbuf_scan.comp", work / "t14_scan.spv", (), "vulkan1.1")}
    for k, defs in (("f", ["-DCLS_F"]), ("u", ["-DCLS_U"]), ("i", ["-DCLS_I"]), ("f4", ["-DCLS_F", "-DVEC4"]), ("u4", ["-DCLS_U", "-DVEC4"]), ("i4", ["-DCLS_I", "-DVEC4"])):
        spv[k] = glsl(HERE / "t_tbuf_read.comp", work / f"t14_read_{k}.spv", defs, "vulkan1.1")
    if not all(spv.values()): say(False, "T14: the test shaders do not compile"); return False, None
    ok = True
    for prog, cfgs in T14_CONFIGS.items():
        for cfg in cfgs:
            good, failed = t14_run(prog, t14_build(prog, cfg, "base"), spv)
            say(good, f"T14 {prog} [{cfg}]" + (f": failed {failed}" if failed else ""))
            ok &= good
    return ok, spv


# ---------- reverse controls ----------
def control(kind, idx, mut, spv):
    name, fname, old, new, progs = mut[:5]
    tag = f"{kind}{idx}"
    mdir = work / f"mut_{tag}"; mdir.mkdir(exist_ok=True)
    first, texts, flags, src = (), {}, (), None
    if fname == "-D": flags = (old,)
    elif fname.startswith("t_"):   # a test file of this folder
        src = mdir / fname
        src.write_text(mutate((HERE / fname).read_text(encoding="utf-8"), old, new, name), encoding="utf-8")
    elif fname in ("vk_quad_xp.h", "vk_tbuf_fmt.h"):
        (mdir / fname).write_text(mutate((GFX / fname).read_text(encoding="utf-8"), old, new, name), encoding="utf-8"); first = (mdir,)
    elif fname == "sw5_quad_xp.comp":
        comp = mdir / fname
        comp.write_text(mutate((SH / fname).read_text(encoding="utf-8"), old, new, name), encoding="utf-8")
        rc, so, se = sh(["python3", SHADERS / "spv_header.py", comp])
        if rc: return [(False, f"reverse {name}: the mutated kernel does not compile: {se.strip()}")]
        first = (mdir,)
    else:
        texts[fname] = mutate((GFX / fname).read_text(encoding="utf-8"), old, new, name)
    out = []
    configs = T13_CONFIGS if kind == "t13" else T14_CONFIGS
    for prog in progs:
        for cfg in (mut[5] if len(mut) > 5 else configs[prog]):
            if kind == "t13":
                exe = t13_build(prog, cfg, tag, first, texts, src, quiet=True); good, failed = t13_run(prog, exe, spv, quick=True, quiet=True)
            else:
                exe = t14_build(prog, cfg, tag, first, texts, flags, quiet=True); good, failed = t14_run(prog, exe, spv, quiet=True)
            caught = not good and failed and not any(f == "build" or f.startswith("lift") for f in failed)
            lifted = isinstance(exe, str)   # a lift's text check refused the mutated file: the text is proved, not the behaviour
            text_only = lifted and fname in ("vk_draw.c", "vk_res.c", "vk_shader.c", "nvn_vk.c")
            out.append((bool(caught) or text_only,
                        f"reverse {name}: {prog} [{cfg}] " + (f"fails as it must ({', '.join(failed)})" if caught else
                                                              f"refused by a text check only ({exe[6:]})" if text_only else
                                                              "does NOT fail" if good else f"did not build ({failed})")))
    return out


def main():
    bad = []
    try:
        ok13 = ok14 = False; spv13 = spv14 = None
        if "t13" in want: ok13, spv13 = t13()
        if "t14" in want: ok14, spv14 = t14()
        if "reverse" in want:
            jobs = []
            if ok13: jobs += [("t13", i, m, spv13) for i, m in enumerate(T13_MUT)]
            else: say(False, "T13 reverse controls not run: the unmutated programs did not pass")
            if ok14: jobs += [("t14", i, m, spv14) for i, m in enumerate(T14_MUT)]
            else: say(False, "T14 reverse controls not run: the unmutated programs did not pass")
            with ThreadPoolExecutor(max_workers=a.jobs) as ex:
                for res in ex.map(lambda j: control(*j), jobs):
                    for good, text in res: say(good, text)
    finally:
        bad = [t for ok, t in results if not ok]
        ctl = [t for ok, t in results if t.startswith("reverse ")]
        by_behaviour = [t for t in ctl if "fails as it must" in t]
        text_only = [t for t in ctl if "refused by a text check only" in t]
        if ctl: print(f"p1b reverse controls: {len(ctl)} runs, {len(by_behaviour)} failed by behaviour, {len(text_only)} refused by a text check only"
                      + "".join("\n  text only: " + t for t in text_only))
        print(f"p1b: {len(results) - len(bad)} passed, {len(bad)} failed" + (f" ({work} kept)" if a.keep or bad else ""))
        if not (a.keep or bad): shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
