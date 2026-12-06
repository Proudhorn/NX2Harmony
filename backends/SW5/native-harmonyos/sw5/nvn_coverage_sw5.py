#!/usr/bin/env python3
"""The offline NVN name-table gate for Samurai Warriors 5 1.03 (docs/DESIGN-SW5.md 10 P1 item 10, 5.15 item 8): every
nvn* name SW5's modules hold, classified against what the SW5 build answers when the game resolves it; 0 names may die.

Kirby's gate (ksa/nvn_coverage.py, imported, not changed) does the work: the build's gfx/nvn sources preprocessed with
the build's own command lines (build_ohos.py --version <v> --only third_party/d2r_gfx/gfx/nvn/, each compile turned into
`clang -E -P`), the answers (the swnvn and totknvnx entries, g_nops, the HLE_FORCE names, NVN_LOOKUP_N and the table
order of nvn_thunks.S against names.txt), the modules' NUL-terminated nvn[A-Z]... strings, and the classes implemented /
nop / hle / import / die / null, with the startup checks of nvn_init_slots and nvn_nops_register. This gate adds the
version (SW5's GAME_SDK_OLD build answers a name as a Switch 1 game: one of the first NVN_LOOKUP_N names, 523), SW5's
modules (main and the movie library subsdk1; subsdk0, libglslc, holds no nvn name and is listed for the record) and a
stricter verdict: exit status 1 on any die name, on a null name not in KNOWN, or on a startup check (Kirby's gate exits
1 on those only with --gate). --version ksa327680 with --exefs <Kirby's ExeFS> --modules main,subsdk0 reproduces
ksa/nvn_coverage.py's table line for line (--selftest K1). Only names, counts and classes are written (no code bytes).

usage: python sw5/nvn_coverage_sw5.py [--version sw5196608|ksa327680] [--exefs DIR] [--modules LIST] [--out DIR]
                                      [--gpu vk|null] [--tsv FILE] [--known FILE]
       python sw5/nvn_coverage_sw5.py --selftest [--ksa-exefs DIR]
  --modules   default main,subsdk0,subsdk1 (Kirby: main,subsdk0)
  --known     more names expected to stay null (one a line, '#' comments) besides KNOWN below; a die name is never excused
  --selftest  K1 Kirby: this gate's table = ksa/nvn_coverage.py's, byte for byte; K2 Kirby: an NVN() entry turned into a
              plain function in the staged hle_nvn.c -> that name dies; S0 SW5: 0 die, 0 unlisted null, exit 0; S1 SW5:
              the same for nvnDeviceGetInteger (the SW5 branch answers 0x30 = 16 there, DESIGN 4.4) -> it dies; S3 SW5:
              SetStencilCullCriteria taken out of hle_nvn.c's SW5 hint block -> it dies (the block is what answers the five
              hints for SW5); S2 SW5: a misspelled g_nops name -> the startup check fails.
  --mutate-json FILE  test only: as import_coverage_sw5.py's (a list of {"file", "old", "new"} applied once to the staged copy)
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent          # native-harmonyos/sw5
NH = HERE.parent
PORT = NH.parent
sys.path.insert(0, str(NH / "ksa"))
sys.path.insert(0, str(HERE))
import nvn_coverage as base                      # noqa: E402  Kirby's NVN gate
import import_coverage_sw5 as icov               # noqa: E402  the preprocessing with a version and staged-copy mutations

PROFILES = {
    "sw5196608": dict(title="Samurai Warriors 5 1.03", exefs=PORT / "prepared" / "sw5" / "update" / "exefs",
                      modules="main,subsdk0,subsdk1"),
    "ksa327680": dict(title="Kirby Star Allies 4.0.0", exefs=PORT / "prepared" / "ksa" / "update" / "exefs", modules="main,subsdk0"),
}
# Names expected to stay null, with the reason: Kirby's (its movie library, subsdk0 there), and SW5's two more of its movie
# library (subsdk1): NvRm interop of the library's own NVN output. seedds/nxnative answers NULL for all three as well (none
# is in its dm/gfx/nvn/names.txt), and a name answered NULL stops nothing by itself: only a call through the NULL would
# (the game would stop at address 0: P5's crash log). Who in subsdk1 looks them up was not read (review 2026-12-04, G4):
# the names come through the NVN lookup (nvnDeviceGetProcAddress / nvnBootstrapLoader), not through imports, so
# neither this gate nor the static reach of subsdk1's init_array and of main's movie::Extractor
# (docs/review/scripts/p1_coverage_static.py reach: direct calls) sees the callers. That only the library's decoder
# uses them, behind main's movie::Decoder takeover (ksa_movie.c), is the likely reading, not a checked one.
KNOWN = dict(base.KNOWN)
KNOWN_SW5 = {
    "nvnSyncGetNvRmSyncNVX": "subsdk1's NvRm interop; NULL in nxnative too; callers not read (likely the decoder behind main's Decoder takeover)",
    "nvnSyncInitializeFromNvRmSyncNVX": "subsdk1's NvRm interop; NULL in nxnative too; callers not read (likely the decoder behind main's Decoder takeover)",
}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--version", default="sw5196608", choices=tuple(PROFILES))
    ap.add_argument("--exefs", type=Path)
    ap.add_argument("--modules")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--gpu", default="vk", choices=("vk", "null"))
    ap.add_argument("--tsv", type=Path)
    ap.add_argument("--known", type=Path)
    ap.add_argument("--mutate-json", type=Path)
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--ksa-exefs", type=Path, default=icov.KSA_EXEFS)
    a = ap.parse_args(argv)
    if a.selftest:
        return selftest(a)
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")   # the sources' red lines are partly Chinese
    prof = PROFILES[a.version]
    exefs = a.exefs or prof["exefs"]
    modules = [m for m in (a.modules or prof["modules"]).split(",") if m]
    out = (a.out or PORT / "artifacts" / f"check-nvn-coverage-{a.version}").resolve()
    problems = []

    # 1-2. the build's answers (as Kirby's gate: hle_nvn.c and totk_nvn_ext.c preprocessed with the build's flags)
    mutations = json.loads(a.mutate_json.read_text(encoding="utf-8")) if a.mutate_json else []
    try:
        done = icov.preprocess(out, a.gpu, a.version, mutations, only=os.path.join(*base.NVN_SRC, ""),
                               name_of=lambda src, obj: Path(src).name + ".i")
    except RuntimeError as e:
        print(f"[nvn-coverage] PROBLEM {e}")
        return 1
    for mu in mutations:
        print(f"[nvn-coverage] MUTATED (staged copy only): {mu['file']}: {mu.get('what', '')}")
    for d in done:
        d["pp"] = Path(d["pp"])
        if d["rc"]:
            problems.append(f"preprocess failed: {d['source']}: {'; '.join(d['errors'])}")
    pp = [d["pp"] for d in done if not d["rc"] and d["pp"].name in ("hle_nvn.c.i", "totk_nvn_ext.c.i")]
    if len(pp) != 2:
        problems.append(f"expected hle_nvn.c and totk_nvn_ext.c among the preprocessed sources, got {[d['pp'].name for d in done]}")
    staged = out / "src" / "games" / "totk" / Path(*base.NVN_SRC)
    impl, extra, force, nops, lookup_n, table, listed, red = base.answers(pp, staged)
    if table != listed:
        problems.append("nvn_thunks.S's name strings differ from names.txt")
    if lookup_n is None:
        problems.append("NVN_LOOKUP_N not found (hle_nvn.c _Static_assert(NVN_LOOKUP_N <= NVN_NFUNC, \"names.txt\"))")
        lookup_n = len(table)
    in_table, reach = set(table), set(table[:lookup_n])
    for n, k in sorted(impl.items()):   # nvn_init_slots / nvn_nops_register: what dies at start
        if n not in in_table:
            problems.append(f"startup die: NVN() entry {n} is not in the name table (nvn_init_slots)")
        if k > 1:
            problems.append(f"{n} has {k} NVN() entries (the slot takes one)")
    slot_impl = set(impl) | (extra & in_table)
    for n in nops:
        if n not in in_table:
            problems.append(f"startup die: g_nops name {n} is not in the name table")
        elif n in slot_impl:
            problems.append(f"startup die: {n} is implemented and in g_nops")

    # 3. the modules' names
    names, per_module = {}, {}
    for mod in modules:
        if not (exefs / mod).exists():
            raise SystemExit(f"{exefs / mod}: missing (--exefs; {prof['title']}'s ExeFS)")
        mn = base.module_names(exefs / mod)
        per_module[mod] = len(mn)
        for n, kind in mn.items():
            e = names.setdefault(n, {"modules": [], "import": False})
            e["modules"].append(mod)
            e["import"] |= kind == "import"

    # 4. classify (Kirby's rule)
    def classify(n, imported):
        if n in force:
            return "hle"
        if n in reach:
            if n in slot_impl:
                return "implemented"
            return "nop" if n in nops else "die"
        if n in extra:
            return "implemented"
        if imported:
            return "import"
        return "null"

    known = set(KNOWN) | (set(KNOWN_SW5) if a.version == "sw5196608" else set())
    if a.known:
        known |= {l.split("#")[0].strip() for l in a.known.read_text(encoding="utf-8").splitlines()} - {""}
    rows = sorted((n, ",".join(e["modules"]), classify(n, e["import"])) for n, e in names.items())
    tsv = a.tsv or out / f"nvn-coverage-{a.gpu}.tsv"
    tsv.parent.mkdir(parents=True, exist_ok=True)
    tsv.write_text("name\tmodules\tclass\tred line\n" + "".join(
        f"{n}\t{m}\t{c}\t{red.get(n, '') if c == 'implemented' else ''}\n" for n, m, c in rows), encoding="utf-8")

    count = Counter(c for _, _, c in rows)
    print(f"[nvn-coverage] {a.version} --gpu {a.gpu}: {len(rows)} nvn names in {','.join(modules)} "
          f"({', '.join(f'{m} {k}' for m, k in per_module.items())}); table {len(table)} names, lookup reaches {lookup_n}; "
          f"build answers {len(impl)} NVN() entries, {len(extra)} NVN_EXTRA, {len(nops)} g_nops")
    print("[nvn-coverage] " + ", ".join(f"{c} {count[c]}" for c in ("implemented", "nop", "hle", "import", "die", "null") if count[c]))
    for c in ("nop", "die", "null", "import"):
        for n, m, cc in rows:
            if cc == c:
                print(f"  {c:5} {n} ({m}){'  [known]' if n in known else ''}")
    reds = [(n, m) for n, m, c in rows if c == "implemented" and n in red]
    print(f"[nvn-coverage] {len(reds)} of the implemented names log a red line in some or all cases (a drop or an approximation):")
    for n, m in reds:
        print(f"  red   {n} ({m}): {red[n][:110]}")
    dies = [n for n, _, c in rows if c == "die"]
    nulls = [n for n, _, c in rows if c == "null" and n not in known]
    for p in problems:
        print("[nvn-coverage] PROBLEM", p)
    print(f"[nvn-coverage] table written to {tsv}; {len(dies)} die, {len(nulls)} null not in KNOWN, {len(problems)} problems")
    (out / f"nvn-coverage-{a.gpu}.json").write_text(json.dumps(dict(
        version=a.version, modules=modules, per_module=per_module, counts=dict(count), die=dies, null_unknown=nulls,
        problems=problems, lookup_n=lookup_n, table=len(table)), indent=1), encoding="utf-8")
    return 1 if problems or dies or nulls else 0


def selftest(a):
    work = Path(tempfile.mkdtemp(prefix="sw5_nvncov_"))
    results = []
    me = Path(__file__).resolve()

    def say(ok, text):
        results.append(ok)
        print(("PASS " if ok else "FAIL ") + text, flush=True)

    def gate(tag, *args, mutate=None):
        out = work / tag
        cmd = [sys.executable, "-B", str(me), "--out", str(out), *args]
        if mutate:
            out.mkdir(parents=True, exist_ok=True)
            (out / "m.json").write_text(json.dumps(mutate), encoding="utf-8")
            cmd += ["--mutate-json", str(out / "m.json")]
        r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
        js = out / "nvn-coverage-vk.json"
        return r.returncode, r.stdout + r.stderr, (json.loads(js.read_text(encoding="utf-8")) if js.exists() else None), out

    def drop_entry(name, sig):   # NVN(name, ...) -> a plain function of the same body: the slot keeps nothing behind it
        return dict(file="third_party/d2r_gfx/gfx/nvn/hle_nvn.c", old=f"NVN({name}, {sig}",
                    new=f"static void selftest_unused_{name}({sig.split(', ', 1)[1]}",
                    what=f"the NVN() entry of {name} turned into a plain function")

    ksa = ["--version", "ksa327680", "--exefs", str(a.ksa_exefs), "--modules", "main,subsdk0"]
    if not (a.ksa_exefs / "main").exists():
        say(False, f"Kirby's ExeFS not found at {a.ksa_exefs} (--ksa-exefs)")
    else:
        ref = work / "ksa-ref"
        r = subprocess.run([sys.executable, "-B", str(NH / "ksa" / "nvn_coverage.py"), "--out", str(ref), "--exefs", str(a.ksa_exefs)],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        rc, log, rep, out = gate("ksa", *ksa)
        t_ref, t_me = ref / "nvn-coverage-vk.tsv", out / "nvn-coverage-vk.tsv"
        same = t_ref.exists() and t_me.exists() and t_ref.read_bytes() == t_me.read_bytes()
        lines = len(t_ref.read_text(encoding="utf-8").splitlines()) - 1 if t_ref.exists() else -1
        say(same and r.returncode == 0 and rep is not None and not rep["problems"],
            f"K1 Kirby: this gate's table = ksa/nvn_coverage.py's ({lines} names, {'identical' if same else 'DIFFERENT'}); "
            f"ksa exit {r.returncode}, this gate exit {rc}, counts {rep['counts'] if rep else '-'}" + ("" if same else f"\n{r.stdout[-2000:]}{log[-2000:]}"))
        rc2, log2, rep2, _ = gate("ksa-k2", *ksa, mutate=[drop_entry("nvnQueueFinish", "void, NVNqueue *q) {")])
        say(rc2 == 1 and rep2 is not None and "nvnQueueFinish" in rep2["die"] and len(rep2["die"]) == len((rep or {}).get("die", [])) + 1,
            f"K2 Kirby, nvnQueueFinish's NVN() entry taken out: exit {rc2}, die {rep2['die'] if rep2 else '-'}" + ("" if rep2 else f"\n{log2[-3000:]}"))
    rc, log, rep, _ = gate("sw5")
    say(rc == 0 and rep is not None and not rep["die"] and not rep["null_unknown"] and not rep["problems"],
        f"S0 SW5: exit {rc}, counts {rep['counts'] if rep else '-'}, per module {rep['per_module'] if rep else '-'}"
        + ("" if rc == 0 else f"\n{log[-4000:]}"))
    rc, log, rep1, _ = gate("sw5-s1", mutate=[drop_entry("nvnDeviceGetInteger", "void, const NVNdevice *d, NVNdeviceInfo what, int *out) {")])
    say(rc == 1 and rep1 is not None and rep1["die"] == ["nvnDeviceGetInteger"],
        f"S1 SW5, nvnDeviceGetInteger's NVN() entry taken out: exit {rc}, die {rep1['die'] if rep1 else '-'}" + ("" if rep1 else f"\n{log[-3000:]}"))
    rc, log, rep3, _ = gate("sw5-s3", mutate=[dict(
        file="third_party/d2r_gfx/gfx/nvn/hle_nvn.c",
        old="NVN_NOPROTO(nvnCommandBufferSetStencilCullCriteria, void, NVNcommandBuffer *c, int func, int ref) { (void)c; (void)func; (void)ref; }\n"
            "NVN_NOPROTO(nvnQueueBuilderSetQueuePriority, void, NVNqueueBuilder *b, int priority) { (void)b; (void)priority; }\n"
            "NVN_NOPROTO(nvnCommandBufferSetColorReductionEnable",
        new="NVN_NOPROTO(nvnQueueBuilderSetQueuePriority, void, NVNqueueBuilder *b, int priority) { (void)b; (void)priority; }\n"
            "NVN_NOPROTO(nvnCommandBufferSetColorReductionEnable",
        what="SW5's SetStencilCullCriteria hint taken out of its block (the GAME_NS2 one stays)")])
    say(rc == 1 and rep3 is not None and rep3["die"] == ["nvnCommandBufferSetStencilCullCriteria"],
        f"S3 SW5, the SW5 block's SetStencilCullCriteria taken out: exit {rc}, die {rep3['die'] if rep3 else '-'}" + ("" if rep3 else f"\n{log[-3000:]}"))
    rc, log, rep2, _ = gate("sw5-s2", mutate=[dict(file="third_party/d2r_gfx/gfx/nvn/hle_nvn.c", old='    "nvnWindowFinalize",\n',
                                                   new='    "nvnWindowFinalize",\n    "nvnSelftestMisspelled",\n', what="a g_nops name not in the table")])
    say(rc == 1 and rep2 is not None and any("g_nops name nvnSelftestMisspelled" in p for p in rep2["problems"]),
        f"S2 SW5, a misspelled g_nops name: exit {rc}, problems {rep2['problems'] if rep2 else '-'}" + ("" if rep2 else f"\n{log[-3000:]}"))
    print(f"\n{'PASS' if all(results) else 'FAIL'}: {sum(results)} of {len(results)} passed")
    shutil.rmtree(work, ignore_errors=True)
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
