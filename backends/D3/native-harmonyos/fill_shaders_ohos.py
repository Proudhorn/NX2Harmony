"""Fill shader variants the device met but the seed lacks: the HarmonyOS counterpart of the reference's
android/fill_shaders.py. A variant the seed lacks skips its draws and leaves its request in files/android/shader-requests/
(android/gfx/vk_shader.c). This pulls the requests with hdc, translates them in the python:3.14 container with the
HarmonyOS translator (artifacts/xlate-ohos/totk_xlate, the seed's storage-buffer alignment from its sb-align.txt) and the
reference's reflection (tools/fill_xlate_in_container.py), adds them to the local seed folder, and sends the new files
into the device's shaders/<version>, where the next start draws with them. The app's sandbox does not let hdc move the
requests to done/, so the ones filled are remembered in <seed>/filled-requests.txt and skipped next time.
usage: python fill_shaders_ohos.py [--version za202|v143|oot131072|mkw917504|ksa327680|sw5196608] [--requests DIR]
oot131072 (Ocarina of Time): the Switch 2 translator (artifacts/xlate-ohos-ns2), and the new modules get the seed's
SSA pass (tools/spirv_opt_seed.sh) and spirv-val (tools/spirv_val_seed.sh) before the seed is packed and sent; both run
as LF copies, and when either fails (its exit code, or spirv-val's count) nothing is packed or sent and these requests are
not recorded as filled, so the next run fills them again.
mkw917504 (Mario Kart World; docs/design/P2-spill.md 5.3.5 E3): the seed is on mkw_seed.py's Docker volume (--volume,
MKW_SEED_VOLUME, default the volume <MKW_SEED_BUILD>/seed-report.json names; mkw_seed.py refuses a volume, translator or
plan other than that seed's), not on the PC, so mkw/mkw_seed.py --fill does the work in containers there: the
translator with the shared memory spill (MKW_XLATE) in the seed's environment (XLATE_ENV: the plan, the 32 KB fallback)
with TOTK_SMEM_MODE=fill, spirv-val and SSA on the new modules, the gate on them (a module over 32 KB of Workgroup
storage is set aside: not packed, not sent, listed), their rows into mkw/mkw917504-variants.tsv (--fill-variants), the
volume packed again into <MKW_SEED_BUILD>/shaders/mkw917504/seed.vkpack. Then the app is stopped and seed.vkpack sent.
The bundle defaults to nx2h.u000000.mkw (TOTK_OHOS_BUNDLE); the requests filled are kept in <build>/filled-requests.txt.
--requests DIR (offline): the requests from a folder on the PC instead of the phone, and nothing is sent (no hdc at all).
ksa327680 (Kirby Star Allies 4.0.0, Switch 1 NVN1): as mkw917504, the seed is on ksa/ksa_seed.py's Docker volume (--volume,
KSA_SEED_VOLUME, default the volume <KSA_SEED_BUILD>/seed-report.json names), so ksa/ksa_seed.py --fill DIR does the work
there (refused unless volume, translator and XLATE_ENV are the seed's): Z-A's NVN1 translator and reflection
(tools/fill_xlate_nvn1_in_container.py, the seed build's), spirv-val and SSA on the new modules, their rows checked and
added to ksa/ksa327680-variants.tsv (--fill-variants), the volume packed again into
<KSA_SEED_BUILD>/shaders/ksa327680/seed.vkpack (the file ksa/push_ksa.ps1 -Seed sends) with the loose tar exported again;
a failure rolls the volume back. When that volume is gone, --restore puts the exported loose seed
(<KSA_SEED_BUILD>/loose-ksa327680.tar) back on it first. Then the app is stopped and seed.vkpack sent. The bundle defaults
to nx2h.u000000.ksa (TOTK_OHOS_BUNDLE); the requests filled are kept in <build>/filled-requests.txt; --requests as above.
sw5196608 (Samurai Warriors 5 1.03, Switch 1 NVN1; docs/DESIGN-SW5.md 6 step 16): every round forks the current seed first
(sw5/sw5_seed.py --fork, MKW's rule: the base build, its volume and its pack stay as they were) into a new build
<prep>/seed-build-fill<time> on a new volume sw5-seed-fill<time> (--volume), then sw5_seed.py --fill DIR there (refused
unless translator, XLATE_ENV and fill script are the base seed's, and for a request whose depth_minus_w is not the seed's),
the new rows added to sw5/sw5196608-variants.tsv (--fill-variants). The base is --base, else the build
<prep>/seed-current.txt names (each round writes its new build there), else SW5_SEED_BUILD, else <prep>/seed-build; a base
whose volume is gone is restored from its loose tar first. Then the app is stopped and the new seed.vkpack sent. The bundle
defaults to nx2h.u000000.sw5 (TOTK_OHOS_BUNDLE); --requests as above (offline: nothing sent). The requests --fill would
refuse are taken out before the fork and listed in <prep>/refused-requests.txt (later rounds skip them; --retry-refused);
a round with none left forks nothing. Each round leaves a build (~12 GB with the loose tar) and a volume (~21 GB):
--prune N keeps the N newest rounds besides the current and its base and removes the others (--prune-dry-run lists them);
<prep>/seed-build and sw5-seed-work are never removed.
"""
import argparse, json, os, re, shlex, shutil, subprocess, sys, tempfile
from pathlib import Path

PORT = Path(__file__).resolve().parents[1]
from ohos_env import HDC, DEV, UPSTREAM, REPO, docker_path   # machine values: environment or native-harmonyos/local.ohos.env
import upstream; upstream.require()
BUNDLE = os.environ.get("TOTK_OHOS_BUNDLE") or "nx2h.u000000.oot"
FILES = "/data/storage/el2/base/haps/entry/files/android"
# the share of the new modules spirv-val may set aside, as NX2Harmony's seed step allows; more (or every one) points at the
# tools, e.g. no spirv-val in the image, rather than at a few bad translations
INVALID_MAX = 0.05


def hdc(*args):
    r = subprocess.run([HDC, *DEV, *args], capture_output=True, text=True, errors="replace")
    return (r.stdout + r.stderr).strip()


def lf_script(name, args):
    """`sh -c` running an LF copy of tools/<name> in the container: a CRLF checkout of the scripts (core.autocrlf) stops
    dash at its first line (set -eu\\r: Illegal option). The scripts call themselves again through $0, so the copy."""
    src = f"/repo/native-harmonyos/tools/{name}"
    return ["sh", "-c", f"set -e; mkdir -p /tmp/lf; tr -d '\\r' < {src} > /tmp/lf/{name}; "
            + " ".join(["sh", f"/tmp/lf/{name}"] + [shlex.quote(str(x)) for x in args])]


def fill_mkw(a):
    """mkw917504: mkw/mkw_seed.py --fill on the volume's seed; the phone only for the requests and the pack"""
    sys.path.insert(0, str(Path(__file__).resolve().parent / "mkw"))
    import mkw_seed   # MKW_SEED_BUILD, MKW_XLATE, MKW_SPIRV_CROSS, MKW_SPLIT, MKW_SMEM_PLAN as mkw_seed.py reads them
    bundle = os.environ.get("TOTK_OHOS_BUNDLE") or "nx2h.u000000.mkw"
    build = mkw_seed.BUILD
    build.mkdir(parents=True, exist_ok=True)
    done_list = build / "filled-requests.txt"
    done = set(done_list.read_text().split()) if done_list.is_file() else set()
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        tmp = Path(tmp)
        if a.requests:
            req = Path(a.requests)
        else:
            print(hdc("file", "recv", "-b", bundle, f"{FILES}/shader-requests", str(tmp)).splitlines()[-1])
            req = tmp / "shader-requests"
        if not req.is_dir():
            print("no shader requests" + (f" in {req}" if a.requests else " on the device")); return 0
        new = tmp / "new"; new.mkdir()
        for p in req.glob("*.json"):
            if p.name not in done:
                shutil.copy2(p, new / p.name)
        n = len(list(new.glob("*.json")))
        print(f"{n} new requests ({len(done)} filled before)")
        if not n:
            return 0
        # the volume: --volume, MKW_SEED_VOLUME, else the one the build's seed-report.json names (mkw_seed.py checks it is
        # that seed's, with its translator and plan, before it adds anything)
        argv = ["--fill", str(new), *(["--volume", a.volume] if a.volume else []), "--fill-variants", a.fill_variants]
        if mkw_seed.main(argv):
            return 1
        res = json.loads((build / "fill-last.json").read_text())
    # filled: in the seed now, or covered by a row it had; not: failed, invalid, over 32 KB (a later translator may do better)
    done.update(f"{v}.json" for v in res["in_seed"] + res["shadowed"])
    done_list.write_text("".join(f"{x}\n" for x in sorted(done)))
    for v in res["gated"]:
        print(f"not sent (over 32 KB of Workgroup storage): {v}")
    if not res["seed_sha256"]:
        print("the seed did not change; nothing to send"); return 0
    pack = build / "shaders" / mkw_seed.VERSION / "seed.vkpack"
    if a.requests:
        print(f"offline (--requests): {pack} (sha256 {res['seed_sha256']}) packed, not sent"); return 0
    hdc("shell", f"aa force-stop {bundle}")
    print(hdc("file", "send", "-b", bundle, str(pack), f"{FILES}/shaders/{mkw_seed.VERSION}/seed.vkpack").splitlines()[-1])
    return 0


def fill_ksa(a):
    """ksa327680: ksa/ksa_seed.py --fill on the volume's seed (--restore first when the volume is gone); the phone only for
    the requests and the pack"""
    sys.path.insert(0, str(Path(__file__).resolve().parent / "ksa"))
    import ksa_seed   # KSA_SEED_BUILD, KSA_SEED_VOLUME, KSA_XLATE, KSA_SPIRV_CROSS as ksa_seed.py reads them
    bundle = os.environ.get("TOTK_OHOS_BUNDLE") or "nx2h.u000000.ksa"
    build = ksa_seed.BUILD
    build.mkdir(parents=True, exist_ok=True)
    done_list = build / "filled-requests.txt"
    done = set(done_list.read_text().split()) if done_list.is_file() else set()
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        tmp = Path(tmp)
        if a.requests:
            req = Path(a.requests)
        else:
            print(hdc("file", "recv", "-b", bundle, f"{FILES}/shader-requests", str(tmp)).splitlines()[-1])
            req = tmp / "shader-requests"
        if not req.is_dir():
            print("no shader requests" + (f" in {req}" if a.requests else " on the device")); return 0
        new = tmp / "new"; new.mkdir()
        for p in req.glob("*.json"):
            if p.name not in done:
                shutil.copy2(p, new / p.name)
        n = len(list(new.glob("*.json")))
        print(f"{n} new requests ({len(done)} filled before)")
        if not n:
            return 0
        # the volume as ksa_seed.py picks it for --fill: --volume, KSA_SEED_VOLUME, else the one the build's seed-report.json
        # names (ksa_seed.py checks it is that seed's, with its translator and XLATE_ENV, before it adds anything). Gone (a
        # --clean run, docker volume rm): --restore puts the exported loose seed back on it first.
        volume = a.volume or os.environ.get("KSA_SEED_VOLUME") or ksa_seed.report_volume() or "ksa-seed-work"
        restore = not ksa_seed.volume_exists(volume)
        if restore:
            print(f"the seed's volume {volume} is gone: ksa_seed.py --restore puts {build / f'loose-{ksa_seed.VERSION}.tar'} back first")
        argv = [*(["--restore"] if restore else []), "--fill", str(new), "--volume", volume,
                *(["--fill-variants", a.fill_variants] if a.fill_variants else [])]
        if ksa_seed.main(argv):
            return 1
        res = json.loads((build / "fill-last.json").read_text())
    # filled: in the seed now, or covered by a row it had; not: failed, invalid, refused (a later translator may do better)
    done.update(f"{v}.json" for v in res["in_seed"] + res["shadowed"])
    done_list.write_text("".join(f"{x}\n" for x in sorted(done)))
    for v in res["invalid"]:
        print(f"not in the seed (invalid after spirv-val / SSA): {v}")
    if not res["seed_sha256"]:
        print("the seed did not change; nothing to send"); return 0
    pack = build / "shaders" / ksa_seed.VERSION / "seed.vkpack"   # what ksa/push_ksa.ps1 -Seed sends
    if a.requests:
        print(f"offline (--requests): {pack} (sha256 {res['seed_sha256']}) packed, not sent"); return 0
    hdc("shell", f"aa force-stop {bundle}")
    print(hdc("file", "send", "-b", bundle, str(pack), f"{FILES}/shaders/{ksa_seed.VERSION}/seed.vkpack").splitlines()[-1])
    return 0


def fill_sw5(a):
    """sw5196608: sw5/sw5_seed.py --fork (the current build into a new one, on a new volume) and --fill there; sw5_seed.py runs
    as a child with SW5_SEED_BUILD set per step (its build is read at import). The phone only for the requests and the pack.
    The requests sw5_seed.py would refuse (fill_requests: not a request, depth_minus_w not the seed's ...) are taken out
    before the fork and kept in <prep>/refused-requests.txt (skipped in later rounds unless --retry-refused); with none
    left there is no fork. --prune N afterwards keeps the N newest fill rounds (builds and volumes) besides the current
    and the base"""
    import time
    seed_py = Path(__file__).resolve().parent / "sw5" / "sw5_seed.py"
    prep = Path(os.environ.get("SW5_PREP") or PORT / "prepared" / "sw5")
    os.environ["SW5_PREP"] = str(prep)
    sys.path.insert(0, str(seed_py.parent))
    import sw5_seed   # fill_requests: the same refusals --fill makes (SW5_DEPTH_MINUS_W as the child reads it)
    current = prep / "seed-current.txt"
    base = Path(a.base or (current.read_text().strip() if current.is_file() else "") or os.environ.get("SW5_SEED_BUILD")
                or prep / "seed-build").resolve()
    rep_path = base / "seed-report.json"
    if not rep_path.is_file():
        print(f"{rep_path} is missing: build the seed first (sw5_seed.py --all)"); return 1
    rep = json.loads(rep_path.read_text())
    bundle = os.environ.get("TOTK_OHOS_BUNDLE") or "nx2h.u000000.sw5"
    done_list = base / "filled-requests.txt"
    done = set(done_list.read_text().split()) if done_list.is_file() else set()
    refused_list = prep / "refused-requests.txt"   # name <TAB> why, across rounds
    refused_before = {l.split("\t", 1)[0]: l for l in refused_list.read_text(encoding="utf-8").splitlines() if l} if refused_list.is_file() else {}

    def run(build, *args):
        env = dict(os.environ, SW5_SEED_BUILD=str(build), SW5_PREP=str(prep))
        return subprocess.run([sys.executable, "-B", str(seed_py), *args], env=env).returncode

    def remember_refused(items):
        if not items:
            return
        for name, why in items:
            refused_before[name] = f"{name}\t{why}"
        refused_list.write_text("".join(f"{l}\n" for _, l in sorted(refused_before.items())), encoding="utf-8")

    stamp = time.strftime("%Y%m%d-%H%M%S")
    new_build = prep / f"seed-build-fill{stamp}"
    volume = a.volume or f"sw5-seed-fill{stamp}"
    with tempfile.TemporaryDirectory(dir=prep) as tmp:
        tmp = Path(tmp)
        if a.requests:
            req = Path(a.requests)
        else:
            print(hdc("file", "recv", "-b", bundle, f"{FILES}/shader-requests", str(tmp)).splitlines()[-1])
            req = tmp / "shader-requests"
        if not req.is_dir():
            print("no shader requests" + (f" in {req}" if a.requests else " on the device")); return 0
        new = tmp / "new"; new.mkdir()
        skipped = 0
        for p in req.glob("*.json"):
            if p.name in done:
                continue
            if p.name in refused_before and not a.retry_refused:
                skipped += 1; continue
            shutil.copy2(p, new / p.name)
        # the refusals before the fork: a round of only refused requests forks nothing (the fork copies the whole volume)
        accepted, refused = sw5_seed.fill_requests(new)
        why = [(r.split(": ", 1)[0], r.split(": ", 1)[1] if ": " in r else r) for r in refused]
        for name, _ in why:
            (new / name).unlink(missing_ok=True)
        remember_refused(why)
        for name, w in why[:20]:
            print(f"refused: {name}: {w}")
        n = len(accepted)
        print(f"{n} new requests ({len(done)} filled before, {len(why)} refused now, {skipped} refused in an earlier round"
              f"{'' if not skipped else ': --retry-refused to look at them again'})")
        if not n:
            return 0
        if subprocess.run(["docker", "volume", "inspect", rep["volume"]], capture_output=True).returncode:
            print(f"the base seed's volume {rep['volume']} is gone: sw5_seed.py --restore puts {base / 'loose-sw5196608.tar'} back first")
            if run(base, "--restore", "--volume", rep["volume"]):
                return 1
        if run(new_build, "--fork", str(base), "--volume", volume, "--fill", str(new),
               *(["--fill-variants", a.fill_variants] if a.fill_variants else [])):
            return 1
        res = json.loads((new_build / "fill-last.json").read_text())
    remember_refused([(r.split(": ", 1)[0], r.split(": ", 1)[1] if ": " in r else r) for r in res.get("refused") or []])
    done.update(f"{v}.json" for v in res["in_seed"] + res["shadowed"])
    (new_build / "filled-requests.txt").write_text("".join(f"{x}\n" for x in sorted(done)))
    current.write_text(f"{new_build}\n")
    print(f"the current seed is now {new_build} (volume {volume}); {base} stays as it was")
    for v in res["invalid"]:
        print(f"not in the seed (invalid after spirv-val / SSA): {v}")
    if not res["seed_sha256"]:
        print("the seed did not change; nothing to send"); return 0
    pack = new_build / "shaders" / "sw5196608" / "seed.vkpack"
    if a.requests:
        print(f"offline (--requests): {pack} (sha256 {res['seed_sha256']}) packed, not sent"); return 0
    hdc("shell", f"aa force-stop {bundle}")
    print(hdc("file", "send", "-b", bundle, str(pack), f"{FILES}/shaders/sw5196608/seed.vkpack").splitlines()[-1])
    return 0


FILL_BUILD = re.compile(r"seed-build-fill\d{8}-\d{6}")


def prune_sw5(keep, dry_run=False):
    """--prune N (sw5196608): every fill round leaves a build <prep>/seed-build-fill<time> (pack ~6 GB, loose tar ~6.4 GB)
    and a volume sw5-seed-fill<time> (~21 GB). Keep the N newest rounds, the current one (seed-current.txt) and its fork
    base (forked_from); remove the other fill builds and their volumes. The first seed (<prep>/seed-build, sw5-seed-work)
    is never touched"""
    prep = Path(os.environ.get("SW5_PREP") or PORT / "prepared" / "sw5")
    current = prep / "seed-current.txt"
    cur = Path(current.read_text().strip()).resolve() if current.is_file() and current.read_text().strip() else None
    rounds = sorted((p for p in prep.iterdir() if p.is_dir() and FILL_BUILD.fullmatch(p.name)), key=lambda p: p.name)
    protect = set(p.resolve() for p in rounds[-keep:]) if keep > 0 else set()
    if cur:
        protect.add(cur)
        r = cur / "seed-report.json"
        fb = (json.loads(r.read_text()).get("forked_from") or {}).get("build") if r.is_file() else None
        if fb:
            protect.add(Path(fb).resolve())
    removed = []
    for p in rounds:
        if p.resolve() in protect:
            continue
        r = p / "seed-report.json"
        vol = json.loads(r.read_text()).get("volume") if r.is_file() else None
        if vol and vol.startswith("sw5-seed-fill"):
            if not dry_run and subprocess.run(["docker", "volume", "rm", "-f", vol], capture_output=True).returncode:
                print(f"prune: docker volume rm {vol} failed; {p} kept"); continue
        if not dry_run:
            shutil.rmtree(p)
        removed.append((p.name, vol))
        print(f"prune: {'would remove' if dry_run else 'removed'} {p}" + (f" and the volume {vol}" if vol else ""))
    print(f"prune: {len(rounds)} fill rounds, kept {len(rounds) - len(removed)} (the {keep} newest, the current and its base)")
    return removed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", default="za202", choices=("za202", "v143", "oot131072", "mkw917504", "ksa327680", "sw5196608"))
    ap.add_argument("--requests", help="mkw917504, ksa327680, sw5196608: the requests from this folder, not the phone (and nothing sent)")
    ap.add_argument("--base", help="sw5196608: the build to fork (default <prep>/seed-current.txt, else SW5_SEED_BUILD, else <prep>/seed-build)")
    ap.add_argument("--retry-refused", action="store_true", help="sw5196608: look again at the requests <prep>/refused-requests.txt lists")
    ap.add_argument("--prune", type=int, metavar="N", help="sw5196608: after the round, keep only the N newest fill rounds (builds and "
                                                          "volumes) besides the current one and its base")
    ap.add_argument("--prune-dry-run", action="store_true", help="sw5196608: --prune only lists what it would remove")
    ap.add_argument("--volume", help="mkw917504: the seed's Docker volume (default MKW_SEED_VOLUME, else the one "
                                     "<MKW_SEED_BUILD>/seed-report.json names); ksa327680: the same with KSA_SEED_VOLUME and "
                                     "<KSA_SEED_BUILD>/seed-report.json")
    ap.add_argument("--fill-variants", help="mkw917504, ksa327680: the variants list the new variants are added to (default "
                                            "mkw/mkw917504-variants.tsv, ksa/ksa327680-variants.tsv)")
    a = ap.parse_args()
    if a.version == "mkw917504":
        a.volume = a.volume or os.environ.get("MKW_SEED_VOLUME")
        a.fill_variants = a.fill_variants or str(Path(__file__).resolve().parent / "mkw" / "mkw917504-variants.tsv")
        return fill_mkw(a)
    if a.version == "ksa327680":   # the defaults are ksa_seed.py's own
        return fill_ksa(a)
    if a.version == "sw5196608":   # --volume: the fork's new volume (default sw5-seed-fill<time>)
        code = fill_sw5(a)
        if code == 0 and a.prune is not None:
            prune_sw5(a.prune, a.prune_dry_run)
        return code
    if a.requests:
        sys.exit("--requests is for --version mkw917504, ksa327680 or sw5196608")
    build = (PORT / "prepared" / "za" / "seed-build" if a.version == "za202" else PORT / "prepared" / "oot" / "seed-build" if a.version == "oot131072"
             else PORT / "prepared" / f"harmonyos-{a.version}" / "seed-build-sb256")
    translator = "/repo/artifacts/xlate-ohos-ns2/totk_xlate" if a.version == "oot131072" else "/repo/artifacts/xlate-ohos/totk_xlate"
    if a.version == "oot131072" and os.environ.get("OOT_SEED_BUILD"):   # a translator trial beside the seed in use (oot_seed.py)
        build = Path(os.environ["OOT_SEED_BUILD"])
    if a.version == "oot131072" and os.environ.get("OOT_XLATE"):
        translator = "/repo/" + Path(os.environ["OOT_XLATE"]).resolve().relative_to(REPO).as_posix()
    seed = build / "shaders" / a.version
    align = (seed / "sb-align.txt").read_text().strip()
    done_list = seed / "filled-requests.txt"
    done = set(done_list.read_text().split()) if done_list.is_file() else set()
    with tempfile.TemporaryDirectory(dir=PORT / "prepared") as tmp:
        tmp = Path(tmp)
        print(hdc("file", "recv", "-b", BUNDLE, f"{FILES}/shader-requests", str(tmp)).splitlines()[-1])
        req = tmp / "shader-requests"
        if not req.is_dir():
            print("no shader requests on the device"); return 0
        new = tmp / "new"; new.mkdir()
        for p in req.glob("*.json"):
            if p.name not in done:
                shutil.copy2(p, new / p.name)
        n = len(list(new.glob("*.json")))
        print(f"{n} new requests ({len(done)} filled before)")
        if not n:
            return 0
        rel = lambda p: "/repo/" + p.resolve().relative_to(REPO).as_posix()
        out = tmp / "out"
        cmd = ["docker", "run", "--rm", "-v", docker_path(UPSTREAM) + ":/android:ro", "-v", docker_path(REPO) + ":/repo",
               "-e", f"TOTK_XLATE_SB_ALIGN={align}", *(["-e", "TOTK_VK_DEPS=queried", "-e", "TOTK_XLATE_DRAW_PARAMS=1"] if a.version == "za202" else
                                                    ["-e", "TOTK_VK_DEPS=queried", "-e", "TOTK_XLATE_DRAW_PARAMS=1", "-e", "TOTK_XLATE_POOL_SET=2", "-e", "TOTK_XLATE_POOL_TEX=33068", "-e", "TOTK_XLATE_POOL_SAMP=4096"]
                                                    if a.version == "oot131072" else []), "python:3.14", "python3",
               "/repo/native-harmonyos/tools/fill_xlate_in_container.py", rel(new), rel(seed), rel(out),
               translator, rel(PORT / "prepared" / "oot" / "seed-build" / "spirv-cross" / "spirv-cross" if a.version == "oot131072" else build / "spirv-cross" / "spirv-cross")]
        r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", env={**__import__("os").environ, "MSYS_NO_PATHCONV": "1"})
        print(r.stdout.strip()[-2000:], r.stderr.strip()[-2000:])
        if r.returncode:
            return 1
        filled = json.loads((out / "filled.json").read_text())
        for f in (filled["files"] if a.version != "oot131072" else []):   # oot131072: only the packed seed goes over (its modules get the SSA pass)
            res = hdc("file", "send", "-b", BUNDLE, str(out / f), f"{FILES}/shaders/{a.version}/{f}")
            if "finish" not in res:
                print("send failed:", f, res[-200:])
        done.update(filled["done"])
        if a.version != "oot131072":   # oot131072: once the new modules passed the SSA pass and spirv-val, below
            done_list.write_text("\n".join(sorted(done)) + "\n")
        print(f"sent {len(filled['files'])} files for {len(filled['done'])} variants; {len(filled['failed'])} failed")
        if filled["files"] and a.version == "oot131072":   # the seed's SSA pass and validation for the new modules
            lst = build / "new-modules.txt"
            names = [f for f in filled["files"] if f.endswith(".spv")]
            lst.write_bytes(("\n".join(names) + "\n").encode())
            for script in ("spirv_opt_seed.sh", "spirv_val_seed.sh"):
                args = [rel(seed), "4", rel(lst)] if script == "spirv_opt_seed.sh" else [rel(seed), rel(lst)]
                r = subprocess.run(["docker", "run", "--rm", "-v", docker_path(REPO) + ":/repo", "nativegames-tools:1", *lf_script(script, args)],
                                   capture_output=True, text=True, errors="replace", env={**os.environ, "MSYS_NO_PATHCONV": "1"})
                print(script, (r.stdout + r.stderr).strip()[-300:])
                why = f"exit code {r.returncode}" if r.returncode else ""
                if not why and script == "spirv_val_seed.sh":   # it exits 0 whatever it sets aside: its count decides
                    m = re.search(r"(\d+) modules, (\d+) invalid", r.stdout)
                    n, bad = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
                    why = ("no 'N modules, F invalid' line" if not m else f"{n} of {len(names)} new modules checked" if n != len(names)
                           else f"{bad} of {n} new modules invalid" if bad and (bad == n or bad > max(1, n * INVALID_MAX)) else "")
                if why:
                    print(f"{script} 没通过（{why}）：种子没有打包、没有发送。修好后再运行一次，这批请求会重新填。\n"
                          f"{script} failed ({why}): nothing packed or sent; run this again once fixed, these requests are filled again")
                    return 1
        if a.version == "oot131072":
            done_list.write_text("\n".join(sorted(done)) + "\n")
        if filled["files"] and a.version in ("za202", "oot131072"):
            # The device indexes seed.vkpack and the loose files present when the game starts; a loose file sent while the
            # app had the old pack open was missed once. So the whole seed is packed again (the reference's
            # pack_shader_seed.py, in the container: it opens directories with O_DIRECTORY, which Windows Python lacks)
            # and sent as seed.vkpack, with the app stopped (it maps the pack it opened).
            pack = build / "seed.vkpack"
            cmd = ["docker", "run", "--rm", "-v", docker_path(UPSTREAM) + ":/android:ro", "-v", docker_path(REPO) + ":/repo", "python:3.14",
                   "python3", "/android/games/totk/scripts/pack_shader_seed.py", rel(seed), "--output", rel(pack)]
            r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", env={**__import__("os").environ, "MSYS_NO_PATHCONV": "1"})
            print((r.stdout + r.stderr).strip()[-300:])
            if r.returncode:
                return 1
            hdc("shell", f"aa force-stop {BUNDLE}")
            print(hdc("file", "send", "-b", BUNDLE, str(pack), f"{FILES}/shaders/{a.version}/seed.vkpack").splitlines()[-1])
    return 0


if __name__ == "__main__":
    sys.exit(main())
