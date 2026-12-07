#!/usr/bin/env python3
"""After rewrite_ohos.py: export main's patched text (tools/export_text.c, game patches at build), the runtime tables
(scripts/prepare_runtime.py), the guest library sources (gen_embed_ohos.py) and the game data folder
(game_data_ohos.py), all under prepared/harmonyos-v143 (game material, never published). One docker run
(nativegames-tools:1) and two Python steps on the host: no Git Bash or sh on the host. prepare_guest.sh does the same
from a shell and stays: tools/sparse_selftest/oot_same.py reads the export flags (DEFS, PATCHES) from it, so the two
must say the same for every version (NX2Harmony's tests/test_sw5_backend.py compares them).

    python -I native-harmonyos/prepare_guest.py v143 [--dry-run]   (--dry-run: print the commands only)
    python -I native-harmonyos/prepare_guest.py oot131072   Ocarina of Time (Switch 2): as za202 (prepared/oot/x0,
                                prepared/oot/embed; game_patches_oot.c)
    python -I native-harmonyos/prepare_guest.py mkw917504   Mario Kart World 1.8.0: as oot131072 (prepared/mkw/x0,
                                prepared/mkw/embed with four modules; game_patches_mkw.c); its tables are
                                mkw/prepare_runtime_mkw.py's (mkw/README.md)
    python -I native-harmonyos/prepare_guest.py za202   Pokemon Legends: Z-A 2.0.2: only main's exported text
                                (overlay/runtime/game_patches_za.c: the wide-screen camera stubs) and the guest library
                                sources prepared/za/embed; its runtime tables and game data are
                                za/prepare_runtime_za.py's and za/pack_romfs_za.py's
    python -I native-harmonyos/prepare_guest.py ksa327680   Kirby Star Allies 4.0.0 (Switch 1, v327680): as v143 with
                                Z-A's game layer: main's exported text (game_patches_ksa.c), the runtime tables
                                (ksa/prepare_runtime_ksa.py, in the same container), prepared/ksa/embed (three modules)
                                and the game data folder from prepared/ksa/romfs and prepared/ksa/shared-fonts, all under
                                prepared/ksa
    python -I native-harmonyos/prepare_guest.py sw5196608   Samurai Warriors 5 1.03 (Switch 1, v196608; docs/DESIGN-SW5.md
                                6 step 7): as ksa327680 with four modules: main's exported text (game_patches_sw5.c), the
                                runtime tables (sw5/prepare_runtime_sw5.py, in the same container), prepared/sw5/embed
                                and the game data folder from prepared/sw5/romfs and prepared/sw5/shared-fonts

v143: runtime/game_patches_v143.c, exported as the upstream's iOS export does it on the Mac (TOTK_EXPORT_IOS=1: the
core patches and their veneers go into the text, the phone only checks them; overlay/runtime/game_patches_v143.c takes
those iOS branches on HarmonyOS) plus the ultrawide stubs (runtime/aspect_patch.h; the ratio stays on the data page).
TOTK_RENDER_RES at the export puts the render-size patch in, so the device can pick any size at start (it writes the
size to the data page). The v143 export also writes the switchable renderer veneers (overlay game_patches_v143.c
patch_ohos_render_switches, TOTK_OHOS_EXPORT).

The export's own exit status decides (its output goes to a log in the container, the last lines shown): a pipe into
tail hid a failed export.

Machine values (ohos_env.py: the environment, then native-harmonyos/local.ohos.ps1 and local.ohos.env): TOTK_UPSTREAM
the totk-android checkout; TOTK_D2R_IMAGE another tools image; TOTK_SHARED_FONTS the console's shared fonts (default:
the version's own, prepared/totk-v143/shared-fonts for v143, prepare_v143.py step fonts; prepared/ksa/shared-fonts for
ksa327680, prepared/sw5/shared-fonts for sw5196608); TOTK_UPSTREAM_UNPINNED=1 goes on at another commit.

The Switch 1 games' umbrella macros come from the command line, as build_ohos.py GAMES[...].vdef passes them
(overlay/runtime/game_version.h stops a build that lacks one): Kirby GAME_SDK_OLD, GAME_INIT_START4 and GAME_MOVIE_HOST,
Samurai Warriors 5 GAME_SDK_OLD and GAME_MOVIE_HOST (its sdk exports only the 5-argument nn::init::Start)."""
import argparse, os, shlex, subprocess, sys, time
if hasattr(sys.stdout, "reconfigure"):   # Chinese messages on a PC whose code page has no Chinese: '?', not a traceback
    sys.stdout.reconfigure(errors="replace")
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ohos_env import PORT, UPSTREAM, docker_path   # noqa: E402
import upstream   # noqa: E402

# per version, as prepare_guest.sh had them: the output folder, the rewritten modules (on the host, and as the export
# reads them in the container), the game patches and their defines, the export's environment, the runtime tables (the
# reference's prepare_runtime.py, the game's own script in the same container, or another script's: None), the ExeFS for
# the runtime tables, the RomFS and shared fonts for the game data (None: another script's), gen_embed_ohos.py's module
# table (None: its default, oot131072's three)
VERSIONS = {
    "v143": dict(out="prepared/harmonyos-v143", rewritten="prepared/harmonyos-v143/rewritten",
                 x_in="$P/prepared/harmonyos-v143/rewritten",
                 patches="$P/native-harmonyos/overlay/runtime/game_patches_v143.c",
                 defs="-DTOTK_GAME_V143=1 -DTOTK_OHOS_EXPORT=1 -I$P/native-harmonyos/overlay/runtime",
                 xenv="TOTK_EXPORT_IOS=1 TOTK_RENDER_RES=1280x720", tables="reference",
                 exefs="prepared/totk-v143/extracted/v143/exefs", romfs="prepared/totk-v143/extracted/v143/romfs",
                 fonts="prepared/totk-v143/shared-fonts", embed=None),
    "za202": dict(out="prepared/za", rewritten="prepared/za/rewrite/rewritten", x_in="$P/prepared/za/rewrite/rewritten",
                  patches="$P/native-harmonyos/overlay/runtime/game_patches_za.c",
                  defs="-DTOTK_GAME_ZA=1 -DTOTK_OHOS_EXPORT=1 -I$P/native-harmonyos/overlay/runtime",
                  xenv="TOTK_EXPORT_ZA=1", tables=None, romfs=None, embed=None),
    "oot131072": dict(out="prepared/oot", rewritten="prepared/oot/rewrite/rewritten",
                      x_in="$P/prepared/oot/rewrite/rewritten", patches="/tmp/rt/game_patches_oot.c",
                      defs="-DTOTK_GAME_OOT=1 -DGAME_NS2=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt", xenv="TOTK_EXPORT_OOT=1",
                      tables=None, romfs=None, embed=None),
    "mkw917504": dict(out="prepared/mkw", rewritten="prepared/mkw/rewrite/rewritten",
                      x_in="$P/prepared/mkw/rewrite/rewritten", patches="/tmp/rt/game_patches_mkw.c",
                      defs="-DTOTK_GAME_MKW=1 -DGAME_NS2=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt", xenv="TOTK_EXPORT_MKW=1",
                      tables=None, romfs=None, embed="mkw917504"),
    "ksa327680": dict(out="prepared/ksa", rewritten="prepared/ksa/rewrite/rewritten",
                      x_in="$P/prepared/ksa/rewrite/rewritten", patches="/tmp/rt/game_patches_ksa.c",
                      defs="-DTOTK_GAME_KSA=1 -DGAME_SDK_OLD=1 -DGAME_INIT_START4=1 -DGAME_MOVIE_HOST=1 -DTOTK_OHOS_EXPORT=1"
                           " -I/tmp/rt", xenv="TOTK_EXPORT_KSA=1",
                      tables="ksa", exefs="prepared/ksa/update/exefs", romfs="prepared/ksa/romfs",
                      fonts="prepared/ksa/shared-fonts", embed="ksa327680"),
    # TOTK_EXPORT_SW5=1: the export writes the "force N=2" veneers; the switch itself stays off at run time (SW5_FORCE_N2)
    "sw5196608": dict(out="prepared/sw5", rewritten="prepared/sw5/rewrite/rewritten",
                      x_in="$P/prepared/sw5/rewrite/rewritten", patches="/tmp/rt/game_patches_sw5.c",
                      defs="-DTOTK_GAME_SW5=1 -DGAME_SDK_OLD=1 -DGAME_MOVIE_HOST=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt",
                      xenv="TOTK_EXPORT_SW5=1", tables="sw5", exefs="prepared/sw5/update/exefs", romfs="prepared/sw5/romfs",
                      fonts="prepared/sw5/shared-fonts", embed="sw5196608"),
}
STAGE_RUNTIME = True    # the game patches compiled from the runtime as build_ohos.py stages it in /tmp/rt


def say(*a): print(time.strftime("[%H:%M:%S]"), *a, flush=True)


def container_script(ver):
    """The `sh -c` script of the one docker run, what prepare_guest.sh passed for this version (container paths only: $P
    the project, $T the reference's games/totk, $V the output folder)."""
    v = VERSIONS[ver]
    lines = [f"  set -e; T=/android/games/totk; P=/repo; V=$P/{v['out']}; mkdir -p $V/x0 $V/game-data /tmp/b"]
    if STAGE_RUNTIME:
        lines.append("  cp -r $T/runtime /tmp/rt && cp $P/native-harmonyos/overlay/runtime/* /tmp/rt/"
                     "   # the runtime as build_ohos.py stages it (overlay files win)")
    lines.append(f"  gcc -std=gnu11 -O1 -Wall -D_GNU_SOURCE {v['defs']} -I$T/runtime {v['patches']} "
                 "$P/native-harmonyos/tools/export_text.c -o /tmp/b/export_text -lm")
    lines.append(f"  cd /tmp && if ! env {v['xenv']} /tmp/b/export_text {v['x_in']} $V/x0 > /tmp/b/export.log 2>&1; then "
                 "tail -40 /tmp/b/export.log; echo 'export_text failed'; exit 1; fi; tail -12 /tmp/b/export.log"
                 "   # its own status: a pipe into tail hid a failed export")
    if v["tables"] in ("ksa", "sw5"):   # the MKW table writer's KSA copy (three modules) and its SW5 copy (four): the
        # symbol visibility, the equiv report
        lines.append(f"  python3 -B $P/native-harmonyos/{v['tables']}/prepare_runtime_{v['tables']}.py --rewritten {v['x_in']} "
                     f"--report {v['x_in']}/phase12-validation.json --out $V/game-data --exefs $P/{v['exefs']}")
    elif v["tables"] == "reference":
        lines.append(f"  python3 $T/scripts/prepare_runtime.py --version {ver} --rewritten $V/rewritten --report "
                     f"$V/rewritten/phase12-validation.json --out $V/game-data --exefs $P/{v['exefs']}")
    return "\n" + "\n".join(lines)


def commands(ver):
    """[the docker run, then the host steps], each run from the project root."""
    v = VERSIONS[ver]
    image = os.environ.get("TOTK_D2R_IMAGE") or "nativegames-tools:1"
    out = [["docker", "run", "--rm", "-v", f"{docker_path(PORT)}:/repo", "-v", f"{docker_path(UPSTREAM)}:/android:ro",
            image, "sh", "-c", container_script(ver)]]
    py = [sys.executable, "-I"]
    out.append(py + ["native-harmonyos/gen_embed_ohos.py", v["rewritten"], f"{v['out']}/x0", f"{v['out']}/embed"]
               + ([v["embed"]] if v["embed"] else []))
    if v["romfs"]:
        fonts = os.environ.get("TOTK_SHARED_FONTS") or v["fonts"]
        out.append(py + ["native-harmonyos/game_data_ohos.py", v["romfs"], fonts, f"{v['out']}/game-data"])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("version", nargs="?", default="v143", choices=sorted(VERSIONS))
    ap.add_argument("--dry-run", action="store_true", help="print the commands only")
    a = ap.parse_args()
    s = upstream.status()   # 0 at the pin, 1 missing, 2 another commit or an incomplete copy
    if s and os.environ.get("TOTK_UPSTREAM_UNPINNED") != "1":
        msg = (("参考仓库 totk-android 不存在：先运行 python native-harmonyos/upstream.py（软件包里应自带，缺了请重新下载）。\n"
                "the totk-android checkout is missing (native-harmonyos/upstream.py fetches it)") if s == 1 else
               ("参考仓库 totk-android 不在固定提交：先运行 python native-harmonyos/upstream.py。\n"
                "the totk-android checkout is not at the pinned commit (native-harmonyos/UPSTREAM_PIN)"))
        if not a.dry_run:
            print(msg, flush=True)
            sys.exit(2)
        say("(dry run) " + msg.splitlines()[-1])
    env = dict(os.environ, MSYS_NO_PATHCONV="1")
    for cmd in commands(a.version):
        say("$", " ".join(shlex.quote(str(c)) for c in cmd))
        if a.dry_run:
            continue
        try:
            r = subprocess.run(cmd, cwd=str(PORT), env=env)
        except OSError as e:
            sys.exit(f"启动不了 {cmd[0]}：{'先安装并启动 Docker Desktop' if cmd[0] == 'docker' else e}。\n"
                     f"{cmd[0]} could not be started ({e})")
        if r.returncode:
            sys.exit(r.returncode)


if __name__ == "__main__":
    main()
