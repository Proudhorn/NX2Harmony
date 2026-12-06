#!/usr/bin/env python3
"""The offline NVN name-table gate for Kirby Star Allies (docs/review/critic.md finding 11): every nvn* name Kirby's main
and subsdk0 hold, classified against what the KSA build answers when the game resolves it.

How the game gets NVN: main imports nvnBootstrapLoader (taken over, hle_nvn.c HLE_FORCE) and resolves each entry by name
through it and nvnDeviceGetProcAddress (the C proc loader, its name strings in the module's read-only data). The KSA build
answers a name as hle_nvn.c nvn_lookup does for a Switch 1 game: one of the first NVN_LOOKUP_N (523) names of the table
(nvn_thunks.S, built from names.txt) gives that entry's counting thunk, which runs its implementation (an NVN() /
NVN_NOPROTO() entry in section swnvn, or an NVN_EXTRA() entry in totknvnx of the same name), the empty implementation
(g_nops), or nvn_unimpl_c, which dies for a non-NS2 game. Any other name gives an NVN_EXTRA() entry of that name or
NULL (a red line at the lookup; a call would jump to address 0).

  1. The build's own sources and flags: build_ohos.py --version ksa327680 runs in this process with --only on the gfx/nvn
     sources and each compile turned into `clang -E -P` (the same command line and staged tree under <out>/src), so the
     gate reads hle_nvn.c and totk_nvn_ext.c with the KSA defines (TOTK_OHOS, TOTK_GAME_KSA, GPU_VK, GAME_NVN_EXT,
     GAME_SDK_OLD ...). Nothing is compiled or linked.
  2. The answers: the swnvn and totknvnx entries ({"name", fn}), g_nops, the HLE_FORCE names, NVN_LOOKUP_N (hle_nvn.c's
     _Static_assert) and the table order (nvn_thunks.S, checked against names.txt).
  3. The names: NUL-terminated nvn[A-Z]... strings in the modules' segments (NSO, LZ4 where flagged), the ones in the
     dynamic string table (MOD0 -> dynamic -> DT_STRTAB / DT_STRSZ) marked as imports.
  4. Each name: implemented (an entry behind its slot, or an NVN_EXTRA entry the lookup returns), nop (g_nops), hle (an
     import taken over), die (a table slot with nothing behind it: nvn_unimpl_c kills the process when it is called), or
     null (the lookup answers NULL). The startup checks of nvn_init_slots / nvn_nops_register are repeated (an NVN()
     name missing from the table, a g_nops name that is implemented too or not in the table: both die at start).
     Implemented entries whose body logs a red line (【红】 / [RED]) are listed with that line: a command dropped or
     approximated in some or all cases (Z-A's ZA_RED_ONCE drops: indirect draws, downsamples, DrawTexture ...).
Only names, counts and classes are written (no code bytes).

usage: python ksa/nvn_coverage.py [--out <dir>] [--gpu vk|null] [--exefs <dir>] [--modules main,subsdk0] [--tsv <file>]
                                  [--known <file>] [--gate]
  --out     the build tree this gate stages into (default artifacts/check-nvn-coverage); objects are never written there
  --exefs   the ExeFS with the modules (default prepared/ksa/update/exefs)
  --tsv     where to write name / modules / class (default <out>/nvn-coverage-<gpu>.tsv)
  --known   more names expected to stay die / null (one a line, '#' comments) besides KNOWN below: marked [known]
  --gate    exit 1 also when a die / null name is neither in KNOWN nor in --known
Exit status 1 when a startup check fails, a source could not be preprocessed, or (with --gate) an unlisted name dies.
"""
import argparse
import os
import re
import runpy
import struct
import subprocess
import sys
from collections import Counter
from pathlib import Path

import lz4.block

HERE = Path(__file__).resolve().parent          # native-harmonyos/ksa
NH = HERE.parent                                 # native-harmonyos
PORT = NH.parent                                 # the KSA project root
VERSION = "ksa327680"
NVN_SRC = ("third_party", "d2r_gfx", "gfx", "nvn")
DT_NULL, DT_STRTAB, DT_STRSZ = 0, 5, 10
# Names expected to stay die / null, with the reason (--known adds more)
KNOWN = {
    # subsdk0 (the movie library) resolves it; nxnative's lookup answers NULL for it as well (dm/gfx/nvn/hle_nvn.c:110-116,
    # the name is not in its table) and Kirby plays both movies there; a non-NULL answer could switch the library's path
    "nvnTextureGetNvRmSurfaceNVX": "NULL in nxnative too",
}


# ---------- the modules' NVN names ----------
def load_image(path):
    """The NSO's memory image and its dynamic string table range."""
    b = path.read_bytes()
    if b[:4] != b"NSO0":
        raise SystemExit(f"{path}: not an NSO")
    flags = struct.unpack_from("<I", b, 0xC)[0]
    segs = []
    for i in range(3):
        foff, moff, size = struct.unpack_from("<III", b, 0x10 + 0x10 * i)
        fsize = struct.unpack_from("<I", b, 0x60 + 4 * i)[0]
        raw = b[foff:foff + (fsize if flags >> i & 1 else size)]
        data = lz4.block.decompress(raw, uncompressed_size=size) if flags >> i & 1 else raw
        if len(data) != size:
            raise SystemExit(f"{path}: segment {i} is {len(data)} bytes, the header says {size}")
        segs.append((moff, data))
    img = bytearray(max(m + len(d) for m, d in segs))
    for m, d in segs:
        img[m:m + len(d)] = d
    mod0 = struct.unpack_from("<I", img, 4)[0]
    if img[mod0:mod0 + 4] != b"MOD0":
        raise SystemExit(f"{path}: no MOD0 at {mod0:#x}")
    p, tags = mod0 + struct.unpack_from("<i", img, mod0 + 4)[0], {}
    while True:
        tag, val = struct.unpack_from("<qQ", img, p)
        p += 16
        if tag == DT_NULL:
            break
        tags.setdefault(tag, val)
    return bytes(img), (tags[DT_STRTAB], tags[DT_STRTAB] + tags[DT_STRSZ])


NAME = re.compile(rb"nvn[A-Z][A-Za-z0-9_]*(?=\x00)")


def module_names(path):
    """{name: 'import' | 'string'}: the nvn* strings of a module, those in its dynamic string table as imports."""
    img, (s0, s1) = load_image(path)
    out = {}
    for m in NAME.finditer(img):
        if m.start() and (chr(img[m.start() - 1]).isalnum() or img[m.start() - 1] == 0x5F):
            continue   # the tail of a longer identifier
        kind = "import" if s0 <= m.start() < s1 else "string"
        name = m.group().decode()
        if out.get(name) != "string":
            out[name] = kind
    return out


# ---------- the build's NVN sources, preprocessed ----------
def preprocess_nvn(out, gpu):
    pp_dir = out / f"pp-{gpu}"
    pp_dir.mkdir(parents=True, exist_ok=True)
    for old in pp_dir.glob("*.i"):
        old.unlink()
    done, real_run = [], subprocess.run

    def run(cmd, *a, **k):
        if not (isinstance(cmd, list) and cmd and Path(str(cmd[0])).name.lower().startswith("clang") and "-c" in cmd):
            return real_run(cmd, *a, **k)
        src = cmd[cmd.index("-c") + 1]
        if not src.endswith(".c"):   # nvn_thunks.S / nvn_entry.S: the table itself is read from the staged nvn_thunks.S
            return subprocess.CompletedProcess(cmd, 0, "", "")
        ipath = pp_dir / (Path(src).name + ".i")
        c, skip = [], 0
        for x in cmd:
            if skip:
                skip -= 1
                continue
            if x in ("-o", "-MF"):
                skip = 1
                continue
            if x in ("-c", "-MD"):
                continue
            c.append(x)
        r = real_run(c + ["-E", "-P", "-o", str(ipath)], capture_output=True, text=True, errors="replace")
        done.append(dict(source=src, pp=ipath, rc=r.returncode, errors=[l for l in r.stderr.splitlines() if "error" in l][:4]))
        return subprocess.CompletedProcess(cmd, r.returncode, "", r.stderr)

    argv, path0 = sys.argv, list(sys.path)
    subprocess.run = run
    sys.argv = [str(NH / "build_ohos.py"), "--gpu", gpu, "--version", VERSION, "--out", str(out), "--no-link",
                "--only", os.path.join(*NVN_SRC, "")]
    try:
        runpy.run_path(str(NH / "build_ohos.py"), run_name="__main__")
    except SystemExit:
        pass
    finally:
        subprocess.run, sys.argv, sys.path[:] = real_run, argv, path0
    return done


SWNVN = re.compile(r'section\("swnvn"\)\)\)\s*static\s+const\s+nvn_impl\s+e_\w+\s*=\s*\{\s*"(\w+)"')
EXTRA = re.compile(r'section\("totknvnx"\)\)\)\s*static\s+const\s+nvn_impl\s+ex_\w+\s*=\s*\{\s*"(\w+)"')
FORCE = re.compile(r'hle_force_ent\s+ent_\w+\s*=\s*\{\s*"(\w+)"')
NOPS = re.compile(r"g_nops\[\]\s*=\s*\{(.*?)\};", re.S)
LOOKUP = re.compile(r'_Static_assert\(\s*(\d+)\s*<=\s*(\d+)\s*,\s*"names\.txt"\s*\)')


def skip_to_close(t, i):
    """t[i] is ( or {: the index just past its partner, string and character literals skipped."""
    pair = {"(": ")", "{": "}"}[t[i]]
    opener, depth, n = t[i], 0, len(t)
    while i < n:
        ch = t[i]
        if ch in "\"'":
            i += 1
            while i < n and t[i] != ch:
                i += 2 if t[i] == "\\" else 1
        elif ch == opener:
            depth += 1
        elif ch == pair:
            depth -= 1
            if not depth:
                return i + 1
        i += 1
    return n


LIT = re.compile(r'\s*"((?:[^"\\]|\\.)*)"')


def red_lines(t, prefix, names):
    """{name: first red message}: entries whose body logs a red line (【红】 / [RED]), with that line's text: an answer
    that drops the command or approximates it in some or all cases (Z-A's ZA_RED_ONCE drops among them)."""
    out = {}
    for n in names:
        for m in re.finditer(r"\b%s%s\s*\(" % (prefix, n), t):
            k = skip_to_close(t, m.end() - 1)
            while k < len(t) and t[k].isspace():
                k += 1
            if k >= len(t) or t[k] != "{":
                continue   # the prototype
            body = t[k:skip_to_close(t, k)]
            r = re.search(r"【红】|\[RED\]", body)
            if r:
                tail, msg = body[r.end():], ""
                first = re.match(r'((?:[^"\\]|\\.)*)"', tail)
                if first:
                    msg, p = first.group(1), first.end()
                    while True:
                        lit = LIT.match(tail, p)
                        if not lit:
                            break
                        msg, p = msg + lit.group(1), lit.end()
                out[n] = msg.strip()
            break
    return out


def answers(pp_files, staged_nvn):
    impl, extra, force, nops, lookup_n, red = Counter(), set(), set(), [], None, {}
    for p in pp_files:
        t = p.read_text(encoding="utf-8", errors="replace")
        red.update(red_lines(t, "h_", SWNVN.findall(t)))
        red.update(red_lines(t, "x_", EXTRA.findall(t)))
        impl.update(SWNVN.findall(t))
        extra.update(EXTRA.findall(t))
        force.update(n for n in FORCE.findall(t) if n.startswith("nvn"))
        m = NOPS.search(t)
        if m:
            nops += re.findall(r'"(\w+)"', m.group(1))
        m = LOOKUP.search(t)
        if m:
            lookup_n = int(m.group(1))
    thunks = (staged_nvn / "nvn_thunks.S").read_text(encoding="utf-8")
    table = re.findall(r'^Ln\d+:\s*\.asciz\s+"(\w+)"', thunks, re.M)
    listed = [l.strip() for l in (staged_nvn / "names.txt").read_text(encoding="utf-8").splitlines() if l.strip()]
    return impl, extra, force, nops, lookup_n, table, listed, red


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", type=Path, default=PORT / "artifacts" / "check-nvn-coverage")
    ap.add_argument("--gpu", default="vk", choices=("vk", "null"))
    ap.add_argument("--exefs", type=Path, default=PORT / "prepared" / "ksa" / "update" / "exefs")
    ap.add_argument("--modules", default="main,subsdk0")
    ap.add_argument("--tsv", type=Path)
    ap.add_argument("--known", type=Path)
    ap.add_argument("--gate", action="store_true")
    a = ap.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")   # the sources' red lines are partly Chinese
    out = a.out.resolve()
    problems = []

    # 1-2. the build's answers
    done = preprocess_nvn(out, a.gpu)
    for d in done:
        if d["rc"]:
            problems.append(f"preprocess failed: {d['source']}: {'; '.join(d['errors'])}")
    pp = [d["pp"] for d in done if not d["rc"] and d["pp"].name in ("hle_nvn.c.i", "totk_nvn_ext.c.i")]
    if len(pp) != 2:
        problems.append(f"expected hle_nvn.c and totk_nvn_ext.c among the preprocessed sources, got {[d['pp'].name for d in done]}")
    staged = out / "src" / "games" / "totk" / Path(*NVN_SRC)
    impl, extra, force, nops, lookup_n, table, listed, red = answers(pp, staged)
    if table != listed:
        problems.append("nvn_thunks.S's name strings differ from names.txt")
    if lookup_n is None:
        problems.append("NVN_LOOKUP_N not found (hle_nvn.c _Static_assert(NVN_LOOKUP_N <= NVN_NFUNC, \"names.txt\"))")
        lookup_n = len(table)
    in_table, reach = set(table), set(table[:lookup_n])
    # nvn_init_slots / nvn_nops_register: what dies at start
    for n, k in sorted(impl.items()):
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
    names = {}
    for mod in [m for m in a.modules.split(",") if m]:
        for n, kind in module_names(a.exefs / mod).items():
            e = names.setdefault(n, {"modules": [], "import": False})
            e["modules"].append(mod)
            e["import"] |= kind == "import"

    # 4. classify
    def classify(n, imported):
        if n in force:
            return "hle"
        if n in reach:
            if n in slot_impl:
                return "implemented"
            return "nop" if n in nops else "die"
        if n in extra:
            return "implemented"   # NVN_EXTRA, returned by the lookup itself
        if imported:
            return "import"        # bound by the dynamic loader, not resolved through NVN
        return "null"

    known = set(KNOWN)
    if a.known:
        known |= {l.split("#")[0].strip() for l in a.known.read_text(encoding="utf-8").splitlines()} - {""}
    rows = sorted((n, ",".join(e["modules"]), classify(n, e["import"])) for n, e in names.items())
    tsv = a.tsv or out / f"nvn-coverage-{a.gpu}.tsv"
    tsv.parent.mkdir(parents=True, exist_ok=True)
    tsv.write_text("name\tmodules\tclass\tred line\n" + "".join(
        f"{n}\t{m}\t{c}\t{red.get(n, '') if c == 'implemented' else ''}\n" for n, m, c in rows), encoding="utf-8")

    count = Counter(c for _, _, c in rows)
    print(f"[nvn-coverage] {VERSION} --gpu {a.gpu}: {len(rows)} nvn names in {a.modules}; table {len(table)} names, "
          f"lookup reaches {lookup_n}; build answers {len(impl)} NVN() entries, {len(extra)} NVN_EXTRA, {len(nops)} g_nops")
    print("[nvn-coverage] " + ", ".join(f"{c} {count[c]}" for c in ("implemented", "nop", "hle", "import", "die", "null") if count[c]))
    for c in ("nop", "die", "null", "import"):
        for n, m, cc in rows:
            if cc == c:
                print(f"  {c:5} {n} ({m}){'  [known]' if n in known else ''}")
    reds = [(n, m) for n, m, c in rows if c == "implemented" and n in red]
    print(f"[nvn-coverage] {len(reds)} of the implemented names log a red line in some or all cases (a drop or an approximation):")
    for n, m in reds:
        print(f"  red   {n} ({m}): {red[n][:110]}")
    new_missing = [n for n, _, c in rows if c in ("die", "null") and n not in known]
    for p in problems:
        print("[nvn-coverage] PROBLEM", p)
    print(f"[nvn-coverage] table written to {tsv}")
    if problems or (a.gate and new_missing):
        sys.exit(1)


if __name__ == "__main__":
    main()
