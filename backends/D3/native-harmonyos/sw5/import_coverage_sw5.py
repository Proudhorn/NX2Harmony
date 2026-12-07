#!/usr/bin/env python3
"""The offline import coverage gate for Samurai Warriors 5 1.03 (docs/DESIGN-SW5.md 10 P1 item 9, 5.3, 5.9, 5.15 item 8):
which SDK functions main and subsdk1 import does the runtime of the SW5 build take over, and which would run the SDK's own
client code into something this runtime does not serve: a service through sm, the hid shared memory, an SDK object the
host never built.

The machinery is Kirby's gate (ksa/import_coverage.py, imported, not changed): the build's own sources preprocessed with
its own command lines (build_ohos.py --version <v> in this process, every compile turned into `clang -E -P`), the
override tables reachable from the loader's lookups, the constructor registrations, the NSO dynamic symbols, the classes
pure / served-ipc / behind-takeover / UNCOVERED. This gate adds, for SW5's layout and SDK 10.6.0:

  modules   main, subsdk0 (libglslc), subsdk1 (NintendoSDK_movie), sdk: the movie library is subsdk1 here (Kirby's is
            subsdk0), so its NvMM / NvRm / raw HIPC imports are classed "behind-takeover" once main's movie::Decoder
            constructors are taken over. That class and rule 3's "unbound" go by name prefix and by module, not by reach:
            the names the roots outside the takeover do reach (subsdk0's and subsdk1's init_array, main's movie::Extractor
            and its other subsdk1 imports) are read statically by docs/review/scripts/p1_coverage_static.py reach and
            listed in the profile's reached_outside with the sdk definition's reach (no svc ...): those rows are pure with
            that reason, and the self-test (step S1) checks the list against the script. The imports of main and subsdk1
            are classified, subsdk0's under rule 3, and the sdk's own relocations for the switch rule and rule 4.
  rule 1    the namespace of a service object: when the build takes over the call that builds an SDK service object
            (nn::oe::Initialize, nn::account::Initialize, a constructor ...; SERVICES below), every other import of that
            namespace the build does not take over is UNCOVERED, even where a pure pattern matches it: the SDK's own
            version calls through the object, which was never built (docs/review/p0-imports.md:23,153). Only the value and
            argument classes the review found to touch no object (PURE entries marked data) are let through. This rule
            reads the direct imports (PLT); the calls through a vtable are the vtable check's.
  vtables   the virtual calls (rule 1 and 2 through a vtable; review 2026-12-04, G1): every vtable an object of main
            or subsdk1 can carry: the class of a constructor they import gets the vtable that constructor stores (the
            SDK's own when the build does not answer it; else what rule 4 found its answer stores), an imported _ZTV is
            used as it is. Each relocated word of such a vtable is a call the game makes without an import: a name the
            build answers (the loader binds the slot by name, loader.c relocate), or classified as an import would be (a
            slot of an nn::account class falls under rule 1, of the vibration graph under rule 2 ...); an unnamed slot
            (RELATIVE) passes only for a class a pure pattern covers. A slot left UNCOVERED passes only through the
            profile's vtable_allow (the code was read: module offset checked, STATIC async for AsyncContext D0Ev). A host
            vtable (HOST_VTABLES kind host: ngc) is not the SDK's words; the entry names the host test that checks it.
            The rule 1 namespaces' other sdk vtables are listed for the record: no module outside the sdk and no answer
            of the build installs them (a function that builds such an object and hands it back is not found by name).
  rule 2    hid: nn::hid::InitializeNpad is taken over, so the SDK never mapped the hid shared memory; an import of nn::hid
            the build does not take over in every switch state is UNCOVERED (a state reader reads the unmapped shared
            memory, RV-I:213), except the data classes and the vibration graph. The graph (VibrationPlayer,
            VibrationTarget, VibrationNode(Connection)) is the SDK's client code: it queues values and sends them through
            the sdk's own PLT to nn::hid::detail (nxnative hle_hid.c:789-791; RV-I 5.6), so it passes only when every
            vibration detail:: name the sdk defines is bound through an sdk relocation and answered in every state.
            The switch states (docs/DESIGN-SW5.md 5.3 "导入闸", R2): hid_feedback.c answers by TOTK_RUMBLE and TOTK_GYRO,
            so runtime_hid_feedback_override is evaluated by a small interpreter over its preprocessed text for all four
            combinations; a name answered in some states only is UNCOVERED, an import of main / subsdk1 or a name the
            sdk binds through its relocations (module "sdk" in the report: the sdk's own calls through its PLT).
            Any other lookup on runtime_override's chain that reads a switch (getenv, a runtime_*_enabled reader, itself
            or 3 calls deep) stops the gate (PROBLEM) when it is the first answer of a bound name: only the SWITCHED
            roots are evaluated state by state (review 2026-12-04, G3).
  rule 3    subsdk0 (libglslc) is "unbound" when no module imports any of its exports and none imports nn::ro (nothing
            can find glslcCompile), RV-I 5.18: its imports run only from its 20 glslc* entries, and from its init_array
            (4 entries, run at start): STATIC reach finds one name there, NvOsMutexCreate (reached_outside). With an
            import of a subsdk0 export (or of nn::ro) the rule is off and subsdk0's imports are classified like the others.
  rule 4    a constructor without its vtable: for every constructor of a class with a vtable symbol (_ZTV<class> in any
            module) that the build answers and some module binds (main's and subsdk1's imports, the sdk's own PLT
            calls), the first answer in lookup order (runtime_override's chain: the order in which the lookups pass the
            queried name on, a linker section's tables where its walker names __start_<section>; ksa_movie.c's
            registrations at their reader) and what it does to the object, following the calls that pass the object
            on: it runs an SDK constructor (a literal "_ZN...C1..." name: that class's vtable, read by the vtable check),
            or it writes +0 itself (the class must be in HOST_VTABLES), else it is UNCOVERED: the object keeps no vtable
            pointer (R16; offline_host.c's ngc constructor, docs/DESIGN-SW5.md X20), an empty function, a memset or any
            other body alike. It fails closed: no first answer, an answer that is no plain function name (casts are read
            through) or no function of the build stop the gate (PROBLEM); so does any overridden import whose answer the
            order does not reach (0 for SW5 and Kirby).
  data      an import defined as an object (STT_OBJECT) in the module that defines it is "data": nothing runs.
  SDK 10    nn::settings::LanguageCode::Make and both operator== are not pure on SDK 10.6.0 (they reach the set service,
            RV-I 5.9; on Kirby's SDK 4.4.1 as well, ksa_hle.c:76-80): Kirby's pure pattern for them is left out here.

--rules none is Kirby's gate exactly (its classify, its pattern lists) with the profile's module roles: on Kirby's
input it must reproduce ksa/import_coverage.py row for row (--selftest step K1). Only names, counts and classes are
written (no code bytes).

usage: python sw5/import_coverage_sw5.py [--version sw5196608|ksa327680] [--exefs DIR] [--out DIR] [--gpu vk|null]
                                         [--rules sw5|none] [--json FILE]
       python sw5/import_coverage_sw5.py --selftest [--ksa-exefs DIR]
  --exefs     the ExeFS (default prepared/sw5/update/exefs; for ksa327680 prepared/ksa/update/exefs, which the SW5 tree
              does not have: give Kirby's, e.g. <the KSA project>\\prepared\\ksa\\update\\exefs, read only)
  --out       the build tree this gate stages into (default artifacts/check-coverage-<version>); objects are never written
  --selftest  the calibration and the reverse controls (docs/DESIGN-SW5.md 10 P1 "两个覆盖闸先校准", R30), each in its
              own temporary --out: K1 Kirby with --rules none equals ksa/import_coverage.py row for row (classes,
              reasons, counts, override table); K2 Kirby with the rules, every changed row listed (for the record: the
              rules are SW5's); K3 one of Kirby's hooks (ksa_hle.c's web::ShowWebPage) taken out of the staged copy ->
              exactly that name more is UNCOVERED, in both modes; S0 SW5 as it is: 0 UNCOVERED, no PROBLEM; S1 the
              profile's reached_outside against STATIC reach (needs capstone and nxnative's dm/tools/nso.py); then on SW5,
              each must report exactly its names and only its rules (or the PROBLEM it names): R0 a plain hook out, in no
              rule's namespace (sw5_hle.c's GetHardwareOpusMultiStreamDecoderWorkBufferSize: no rule fires); R1
              sw5_hle.c's oe InitializeCopyrightFrameBuffer out with oe pretended pure (rule 1); R2 input.c's
              GetNpadState(FullKey) out and pretended pure (rule 2); R2S hid_feedback.c without sw5_feedback_quiet, R2M
              sw5_feedback_quiet reading the other switch (rule 2, the switch states: the 9 vibration graph imports, the
              graph's 8 vtable slots and the sdk's detail:: names); R2C input.c answering GetNpadStyleSet under
              runtime_gyro_enabled() (PROBLEM: a switch outside the evaluated lookups); R3 main pretending to import
              glslcCompile (rule 3 off: subsdk0's imports classified); R4 / R4A sw5_hle.c's ngc / AsyncContext constructor
              out, so offline_host.c's / account.c's empty one answers first; R4X AsyncContext answered with
              (void *)(uintptr_t)sw5_noop; R4M sw5_async_ctor only a memset; R4S sw5_ngc_ctor without its store to +0
              (rule 4); R4P an answer that is no plain function name (PROBLEM: rule 4 fails closed); V1 account.c's
              AsyncContext D2Ev answer out (the vtable check, rule 1: slot 0); V2 main pretending to import
              nn::account::ProfileEditor's vtable (the vtable check, rule 1: both slots).
Test-only options (the self-test's reverse controls; nothing in the tree changes): --mutate-json FILE (a list of
{"file": staged path under games/totk, "old": text, "new": text}, applied once to the staged copy before preprocessing;
the text must be there exactly once), --pretend-import MODULE:NAME (an undefined symbol added to a module's table),
--pretend-pure REGEX (a pure pattern without the data mark, tried first).
Exit status 1 when an import or a vtable slot is UNCOVERED or UNRESOLVED, a source could not be preprocessed or a check
of the gate itself failed (PROBLEM lines: the hid interpreter met code it does not understand, rule 4 cannot tell what a
constructor's answer does, a lookup reads a switch it does not evaluate, a table's address or evidence no longer holds ...).
"""
import argparse
import json
import os
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
from itertools import product
from pathlib import Path

import lz4.block

HERE = Path(__file__).resolve().parent          # native-harmonyos/sw5
NH = HERE.parent                                 # native-harmonyos
PORT = NH.parent                                 # the SW5 project root
sys.path.insert(0, str(NH))                      # ohos_env (the SDK path, for llvm-cxxfilt)
sys.path.insert(0, str(NH / "ksa"))
import import_coverage as base                   # noqa: E402  Kirby's gate: readers, scanners, classes

STATIC = "docs/review/scripts/p1_coverage_static.py"   # the static facts below come from it (names, addresses, counts)
PROFILES = {
    "sw5196608": dict(title="Samurai Warriors 5 1.03", exefs=PORT / "prepared" / "sw5" / "update" / "exefs",
                      modules=("main", "subsdk0", "subsdk1", "sdk"), checked=("main", "subsdk1"), movie="subsdk1",
                      unbound="subsdk0", sdk="sdk",
                      # The vtable check: a slot the rules leave UNCOVERED but whose code was read (module, the slot's
                      # function at this module offset, why). The gate stops when the symbol is elsewhere (another build).
                      vtable_allow={
                          ("2nn7account12AsyncContext", "_ZN2nn7account12AsyncContextD0Ev"): (
                              "sdk", 0x135f0,
                              "the deleting destructor: with the interface pointer at +0x18 zero it branches past both "
                              "indirect calls and calls only operator delete (_ZdlPv); the SDK constructor (sdk+0x13520, "
                              "sw5_hle.c answers C1Ev with it) zeros +0x18 and no host answer sets it (account.c answers "
                              f"every call that would); {STATIC} async"),
                      },
                      # Names the prefix rules would class behind-takeover / unbound, which run outside main's
                      # movie::Decoder takeover and outside subsdk0's own entries: (module, name) -> (the module defining
                      # it, its offset there, who reaches it, what the definition does). STATIC reach lists them (direct
                      # calls; the self-test's step S1 checks this table against it); pure on that reading.
                      reached_outside={
                          ("subsdk1", "NvRmChipGetCapabilityU32"): (
                              "sdk", 0x3e5290, "subsdk1's init_array entry subsdk1+0xeaef0 calls it (subsdk1+0xeaf08) at start",
                              "the sdk's definition: 732 bytes, reaches 4 functions, no svc, no call into another module, "
                              "1 indirect call not followed"),
                          ("subsdk1", "multimedia_GetAllocator"): (
                              "sdk", 0x3dbf00, "main's movie::Extractor (constructor, 16 vtable slots) and the other subsdk1 "
                              "functions main imports reach it (subsdk1+0x16b20)", "the sdk's definition: 12 bytes, no call"),
                          ("subsdk0", "NvOsMutexCreate"): (
                              "sdk", 0x3db0a0, "subsdk0's init_array entry subsdk0+0x75600 calls it (subsdk0+0x75610) at start",
                              "the sdk's definition: 88 bytes, reaches 7 functions, no svc, no call into another module, "
                              "2 indirect calls not followed"),
                      }),
    "ksa327680": dict(title="Kirby Star Allies 4.0.0", exefs=PORT / "prepared" / "ksa" / "update" / "exefs",
                      modules=("main", "subsdk0", "sdk"), checked=("main", "subsdk0"), movie="subsdk0",
                      unbound=None, sdk="sdk", vtable_allow={}, reached_outside={}),
}
KSA_EXEFS = PORT.parent / "KSA" / "prepared" / "ksa" / "update" / "exefs"   # the sibling Kirby project (read only)

# ---------- NSO: symbols with their type, and the names the relocations bind ----------
DT_HASH, DT_STRTAB, DT_SYMTAB, DT_GNU_HASH = 4, 5, 6, 0x6ffffef5
DT_RELA, DT_RELASZ, DT_JMPREL, DT_PLTRELSZ = 7, 8, 23, 2
BOUND_KINDS = (257, 1025, 1026)   # ABS64, GLOB_DAT, JUMP_SLOT: the kinds loader.c relocate asks runtime_override for
STT_OBJECT = 1


def nso_image(path):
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
        segs.append((moff, data))
    img = bytearray(max(m + len(d) for m, d in segs))
    for m, d in segs:
        img[m:m + len(d)] = d
    return img


def read_nso(path):
    """Kirby's reader (base.load_nso: names, defined, weak, the DT_HASH / NSO header cross-check), plus each symbol's type
    (and, when defined, its module offset and size: the vtable check reads a _ZTV symbol's words), the set of names the
    module's relocations bind (DT_RELA and DT_JMPREL entries of the kinds the loader asks runtime_override for) and every
    relocation by the offset it writes: {offset: (type, symbol name or None, addend)}. Returns (syms, relocated names,
    how, count, relocations)."""
    syms, how, nsyms = base.load_nso(path)
    img = nso_image(path)
    u32 = lambda o: struct.unpack_from("<I", img, o)[0]
    mod0 = u32(4)
    p, tags = mod0 + struct.unpack_from("<i", img, mod0 + 4)[0], {}
    while True:
        tag, val = struct.unpack_from("<qQ", img, p)
        p += 16
        if tag == 0:
            break
        tags.setdefault(tag, val)
    symtab, strtab = tags[DT_SYMTAB], tags[DT_STRTAB]
    names = []
    for k in range(nsyms):
        st_name, st_info, _o, shndx, value, size = struct.unpack_from("<IBBHQQ", img, symtab + 24 * k)
        name = img[strtab + st_name:img.index(0, strtab + st_name)].decode("ascii", "replace")
        names.append(name)
        if name in syms:
            syms[name]["type"] = st_info & 0xF
            if shndx:
                syms[name].setdefault("value", value)
                syms[name].setdefault("size", size)
    relocated, relocs = set(), {}
    for at, size in ((DT_RELA, DT_RELASZ), (DT_JMPREL, DT_PLTRELSZ)):
        if at not in tags:
            continue
        for o in range(tags[at], tags[at] + tags[size], 24):
            off, info, add = struct.unpack_from("<QQq", img, o)
            kind, si = info & 0xFFFFFFFF, info >> 32
            relocs[off] = (kind, names[si] if si else None, add)
            if kind in BOUND_KINDS and si:
                relocated.add(names[si])
    return syms, relocated, how, nsyms, relocs


# ---------- the build's sources, preprocessed (base.preprocess_build with a version, mutations and --only) ----------
def preprocess(out, gpu, version, mutations=(), only=None, name_of=lambda src, obj: obj.stem + ".i"):
    pp_dir = out / f"pp-{gpu}"
    pp_dir.mkdir(parents=True, exist_ok=True)
    for old in pp_dir.glob("*.i"):
        old.unlink()
    done, real_run, lock, applied = [], subprocess.run, threading.Lock(), []
    staged = out / "src" / "games" / "totk"

    def mutate():   # once, after build_ohos.py staged the tree and before the first source is read
        for m in mutations:
            f = staged / m["file"]
            with open(f, encoding="utf-8", newline="") as h:
                text = h.read()
            if text.count(m["old"]) != 1:
                raise RuntimeError(f"--mutate-json: the text is in {m['file']} {text.count(m['old'])} times, not once: {m['old'][:80]!r}")
            with open(f, "w", encoding="utf-8", newline="") as h:
                h.write(text.replace(m["old"], m["new"]))
            applied.append(m["file"])

    def run(cmd, *a, **k):
        if not (isinstance(cmd, list) and cmd and Path(str(cmd[0])).name.lower().startswith("clang") and "-c" in cmd):
            return real_run(cmd, *a, **k)
        with lock:
            if mutations and not applied:
                mutate()
        src = cmd[cmd.index("-c") + 1]
        if not src.endswith(".c"):
            return subprocess.CompletedProcess(cmd, 0, "", "")
        ipath = pp_dir / name_of(src, Path(cmd[cmd.index("-o") + 1]))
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
        done.append(dict(source=src, pp=str(ipath), rc=r.returncode,
                         errors=[l for l in r.stderr.splitlines() if "error" in l][:4]))
        return subprocess.CompletedProcess(cmd, r.returncode, "", r.stderr)

    argv, path0 = sys.argv, list(sys.path)
    subprocess.run = run
    sys.argv = [str(NH / "build_ohos.py"), "--gpu", gpu, "--version", version, "--out", str(out), "--no-link"] + \
        (["--only", only] if only else [])
    try:
        runpy.run_path(str(NH / "build_ohos.py"), run_name="__main__")
    except SystemExit:
        pass
    finally:
        subprocess.run, sys.argv, sys.path[:] = real_run, argv, path0
    if mutations and len(applied) != len(mutations):
        raise RuntimeError("--mutate-json: not applied (no source was compiled)")
    return done


# ---------- lookup order (rule 4) ----------
STR = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


def resolver(index):
    local, glob, _ = index
    return lambda f, w: local.get(f, {}).get(w) or glob.get(w, [])


def lookup_ranks(files, index, roots):
    """The order in which the loader's lookups consult their answers: from the roots, through every call that passes the
    queried name on (f(name ...), name being the caller's first parameter), the string literals of each function and of
    each file-scope table it names, in text order; a function that walks a linker section (TOTK_SECTION_TABLE: it names
    __start_<section>, gfx_bridge.c runtime_gfx_override) consults every table gathered into it at that point (their
    order among themselves is the link order, taken here as file order). A table reached only otherwise (sw5_hle.c's
    ngc slot map, read by the constructor it answers with) is no lookup answer and gets no rank. Returns
    ({(file, item, literal): rank}, {(file, item): rank})."""
    res = resolver(index)
    sections = index[2]
    rank_lit, rank_item, seq = {}, {}, [0]

    def tick():
        seq[0] += 1
        return seq[0]

    def walk(f, k):
        if (f, k) in rank_item:
            return
        rank_item[(f, k)] = tick()
        items = files[f][0]
        body, params = items[k][4], items[k][5]
        var = params[0] if params else ""
        ev = [(m.start(), "lit", m.group(1)) for m in STR.finditer(body)]
        if var:
            ev += [(m.start(), "call", m.group(1)) for m in re.finditer(r"\b([A-Za-z_]\w*)\s*\(\s*%s\s*[,)]" % re.escape(var), body)]
        ev += [(m.start(), "table", m.group()) for m in base.WORD.finditer(body)
               if any(files[g][0][j][1] == "table" for g, j in res(f, m.group()))]
        ev += [(m.start(), "section", m.group(1)) for m in re.finditer(r"\b__start_(\w+)", body)]
        for _pos, kind, x in sorted(ev, key=lambda e: e[0]):
            if kind == "lit":
                rank_lit.setdefault((f, k, x), tick())
            elif kind == "call":
                for g, j in res(f, x):
                    if files[g][0][j][1] == "function":
                        walk(g, j)
            elif kind == "section":
                for g, j in sorted(sections.get(x, [])):
                    if files[g][0][j][1] == "table" and (g, j) not in rank_item:
                        rank_item[(g, j)] = tick()
                        for m in STR.finditer(files[g][0][j][4]):
                            rank_lit.setdefault((g, j, m.group(1)), tick())
            else:
                for g, j in res(f, x):
                    if files[g][0][j][1] == "table" and (g, j) not in rank_item:
                        rank_item[(g, j)] = tick()
                        for m in STR.finditer(files[g][0][j][4]):
                            rank_lit.setdefault((g, j, m.group(1)), tick())

    for f, k in roots:
        walk(f, k)
    return rank_lit, rank_item


CAST = r'\(\s*(?:const\s+|volatile\s+|struct\s+|unsigned\s+)*[A-Za-z_]\w*(?:\s*\*\s*(?:const\s*)?)*\s*\)\s*'
ANSWER_TABLE = re.compile(r'\s*,\s*(?:%s)*&?\s*([A-Za-z_]\w*)\s*[,}]' % CAST)
ANSWER_STRCMP = re.compile(r'\s*\)\s*\)?\s*return\s+(?:%s)*&?\s*([A-Za-z_]\w*)\s*;' % CAST)


def answer_fn(body, lit, how):
    """The function an override entry answers with: the identifier after the literal in a {"name", fn} entry or in
    `if (!strcmp(name, "name")) return fn;`, through any chain of casts ((void *)(uintptr_t)fn); None when it is not that
    simple (an expression, a call, a parenthesised name): rule 4 then stops the gate (PROBLEM) instead of guessing."""
    for m in re.finditer(re.escape('"%s"' % lit), body):
        a = (ANSWER_TABLE if how == "table" else ANSWER_STRCMP).match(body, m.end())
        if a:
            return a.group(1)
    return None


EMPTY_STMT = re.compile(r"\(\s*void\s*\)\s*\w+|return(?:\s+(?:\(\s*\w+\s*\)\s*)?(?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*)?")


def is_empty_function(files, index, f, fn):
    """True when fn (resolved from file f) is a function whose body only discards its parameters and returns (nothing, or
    a constant): no store, no call. None when fn is no function of the build."""
    for g, j in resolver(index)(f, fn):
        it = files[g][0][j]
        if it[1] != "function":
            continue
        inner = it[4].strip()[1:-1]
        return all(not s.strip() or EMPTY_STMT.fullmatch(s.strip()) for s in inner.split(";")) and "{" not in inner
    return None


def ctor_effect(files, index, f, fn, classes, depth=0, seen=None):
    """What a constructor's answer fn (resolved from file f) does to the object its first parameter points to, following
    every call that passes that parameter on (as `p` or cast, 4 deep): (sdk, store, zero, where) where sdk is the set of
    classes with a vtable whose SDK constructor it names (a literal "_ZN...C1..." / "C2", as sw5_hle.c's sw5_sdk() and
    loader.c's runtime_symbol() take it: the SDK's own code then stores that class's vtable), store the functions that
    write +0 themselves (p[0] = ..., *p = ..., memcpy(p, ...)), zero those that memset p. None when fn is no function of
    the build (rule 4 stops the gate then)."""
    seen = set() if seen is None else seen
    fns = [(g, j) for g, j in resolver(index)(f, fn) if files[g][0][j][1] == "function"]
    if not fns:
        return None
    sdk, store, zero, where = set(), [], [], []
    g, j = fns[0]
    if (g, j) in seen:
        return sdk, store, zero, where
    seen.add((g, j))
    name, body, params = files[g][0][j][0], files[g][0][j][4], files[g][0][j][5]
    here = f"{Path(g).name}:{name}"
    where.append(here)
    for lit in STR.findall(body):
        nc = nested_class(lit)
        if nc in classes:
            sdk.add(nc)
    p = params[0] if params and params[0] else None
    if p:
        q = re.escape(p)
        cast = r"(?:\(\s*[^()]*\)\s*)*"
        if re.search(r"\b%s\s*\)?\s*\[\s*0\s*\]\s*=(?!=)|\*\s*%s\(?\s*%s\s*\)?\s*=(?!=)|\bmemcpy\s*\(\s*%s%s\s*," % (q, cast, q, cast, q), body):
            store.append(here)
        if re.search(r"\bmemset\s*\(\s*%s%s\s*," % (cast, q), body):
            zero.append(here)
        if depth < 4:
            for m in re.finditer(r"\b([A-Za-z_]\w*)\s*\(\s*%s%s\s*[,)]" % (cast, q), body):
                if m.group(1) in ("memcpy", "memset", "sizeof"):
                    continue
                sub = ctor_effect(files, index, g, m.group(1), classes, depth + 1, seen)
                if sub:
                    sdk |= sub[0]
                    store += sub[1]
                    zero += sub[2]
                    where += sub[3]
    return sdk, store, zero, where


# ---------- the switch states of hid_feedback.c (rule 2) ----------
SWITCHED = {"runtime_hid_feedback_override": {"runtime_rumble_enabled": "TOTK_RUMBLE", "runtime_gyro_enabled": "TOTK_GYRO"}}
TYPE_WORDS = {"static", "const", "volatile", "void", "_Bool", "bool", "char", "short", "int", "long", "unsigned", "signed",
              "float", "double", "size_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int32_t", "int64_t", "uintptr_t"}
TOK = re.compile(r'\s*(?:("(?:[^"\\]|\\.)*")|([A-Za-z_]\w*)|(?:(0[xX][0-9a-fA-F]+|\d+)[uUlL]*)\b|'
                 r'(==|!=|&&|\|\||\+\+|--|<=|>=|->|[{}()\[\];,?:!<>=*/.&+\-~%|^]))')


class EvalError(Exception):
    pass


class _Return(Exception):
    def __init__(self, value):
        super().__init__()
        self.value = value


def tokens(text):
    out, i, n = [], 0, len(text)
    while i < n:
        m = TOK.match(text, i)
        if not m or m.end() == i:
            if not text[i:].strip():
                break
            raise EvalError(f"cannot read {text[i:i + 40]!r}")
        i = m.end()
        s, ident, num, p = m.groups()
        out.append(("str", s[1:-1]) if s else ("id", ident) if ident else ("num", int(num, 0)) if num is not None else ("p", p))
    return out + [("end", "")]


def truthy(v):
    return v is not None and v != 0 and v is not False


class Interp:
    """Runs a lookup function of the build on a name, for one switch state: only what hid_feedback.c's lookups use
    (blocks, declarations with initializers, file-local tables of structs, if / else, `for (i = 0; i < sizeof T / sizeof
    *T; i++)`, return, ?:, !, &&, ||, ==, !=, casts, calls of strcmp, of the switch readers and of the build's own
    functions, T[i].field). Anything else raises EvalError: the gate stops rather than guess."""

    def __init__(self, files, index, readers, state):
        self.files, self.res, self.readers, self.state = files, resolver(index), readers, state
        self.cache, self.steps = {}, 0

    def call(self, f, k, args):
        name, kind, _s, _sec, body, params = self.files[f][0][k]
        if kind != "function" or len([p for p in params if p]) != len(args):
            raise EvalError(f"{name}: not a function of {len(args)} arguments")
        t = self.cache.get((f, k)) or self.cache.setdefault((f, k), tokens(body))
        env = dict(zip(params, args))
        try:
            p = self.stmt(t, 0, env, True, f)
        except _Return as r:
            return r.value
        raise EvalError(f"{name}: ends without return")

    def expect(self, t, p, punct):
        if t[p] != ("p", punct):
            raise EvalError(f"expected {punct!r}, found {t[p][1]!r}")
        return p + 1

    def stmt(self, t, p, env, run, f):
        self.steps += 1
        if self.steps > 2_000_000:
            raise EvalError("step budget")
        k, v = t[p]
        if (k, v) == ("p", "{"):
            p, scope = p + 1, dict(env)
            while t[p] != ("p", "}"):
                if t[p][0] == "end":
                    raise EvalError("unclosed block")
                p = self.stmt(t, p, scope, run, f)
            return p + 1
        if (k, v) == ("p", ";"):
            return p + 1
        if (k, v) == ("id", "if"):
            c, p = self.expr(t, self.expect(t, p + 1, "("), env, run, f)
            p = self.expect(t, p, ")")
            p = self.stmt(t, p, env, run and truthy(c), f)
            if t[p] == ("id", "else"):
                p = self.stmt(t, p + 1, env, run and not truthy(c), f)
            return p
        if (k, v) == ("id", "for"):
            q, depth = p + 1, 0
            while True:
                depth += t[q] == ("p", "(")
                depth -= t[q] == ("p", ")")
                q += 1
                if depth == 0:
                    break
            head = " ".join(str(x) for _, x in t[p + 2:q - 1])
            m = re.fullmatch(r"(?:unsigned|size_t|int|unsigned int)\s+(\w+)\s*=\s*0\s*;\s*\1\s*<\s*sizeof\s*\(?\s*(\w+)\s*\)?\s*/\s*"
                             r"sizeof\s*(?:\*\s*\2|\(\s*\2\s*\[\s*0\s*\]\s*\)|\(\s*\*\s*\2\s*\))\s*;\s*(?:\1\s*\+\+|\+\+\s*\1)", head)
            if not m:
                raise EvalError(f"for loop not understood: {head}")
            if run:
                rows = env.get(m.group(2))
                if not isinstance(rows, list):
                    raise EvalError(f"for loop over {m.group(2)}, which is no table here")
                for i in range(len(rows)):
                    self.stmt(t, q, dict(env, **{m.group(1): i}), True, f)
            return self.stmt(t, q, env, False, f)
        if (k, v) == ("id", "return"):
            if t[p + 1] == ("p", ";"):
                if run:
                    raise _Return(None)
                return p + 2
            val, p = self.expr(t, p + 1, env, run, f)
            p = self.expect(t, p, ";")
            if run:
                raise _Return(val)
            return p
        if k == "id" and (v in TYPE_WORDS or v == "struct"):
            return self.decl(t, p, env, run, f)
        raise EvalError(f"statement not understood at {v!r}")

    def decl(self, t, p, env, run, f):
        fields = None
        while t[p][0] == "id" and (t[p][1] in TYPE_WORDS or t[p][1] == "struct"):
            if t[p][1] == "struct":
                p += 1
                if t[p][0] == "id":
                    p += 1
                if t[p] == ("p", "{"):
                    p, fields = p + 1, []
                    while t[p] != ("p", "}"):
                        decl_ids = []
                        while t[p] != ("p", ";"):
                            if t[p][0] == "id" and t[p][1] not in TYPE_WORDS:
                                decl_ids.append(t[p][1])
                            if t[p] == ("p", ","):
                                fields.append(decl_ids[-1])
                                decl_ids = []
                            p += 1
                        fields.append(decl_ids[-1])
                        p += 1
                    p += 1
            else:
                p += 1
        while True:
            while t[p] == ("p", "*") or (t[p][0] == "id" and t[p][1] in ("const", "volatile")):
                p += 1
            if t[p][0] != "id":
                raise EvalError(f"declaration not understood at {t[p][1]!r}")
            name, p, array = t[p][1], p + 1, False
            if t[p] == ("p", "["):
                p, array = self.expect(t, p + 1, "]"), True
            value = None
            if t[p] == ("p", "="):
                if array:
                    p, rows = self.expect(t, p + 1, "{"), []
                    while t[p] != ("p", "}"):
                        p, row = self.expect(t, p, "{"), []
                        while t[p] != ("p", "}"):
                            x, p = self.expr(t, p, env, run, f)
                            row.append(x)
                            if t[p] == ("p", ","):
                                p += 1
                        p += 1
                        if run:
                            if fields is None or len(row) != len(fields):
                                raise EvalError(f"table {name}: a row of {len(row)} values for fields {fields}")
                            rows.append(dict(zip(fields, row)))
                        if t[p] == ("p", ","):
                            p += 1
                    p, value = p + 1, rows
                else:
                    value, p = self.expr(t, p + 1, env, run, f)
            if run:
                env[name] = value
            if t[p] == ("p", ","):
                p += 1
                continue
            return self.expect(t, p, ";")

    def expr(self, t, p, env, run, f):
        c, p = self.binary(t, p, env, run, f, 0)
        if t[p] == ("p", "?"):
            a, p = self.expr(t, p + 1, env, run and truthy(c), f)
            p = self.expect(t, p, ":")
            b, p = self.expr(t, p, env, run and not truthy(c), f)
            return ((a if truthy(c) else b) if run else None), p
        return c, p

    LEVELS = (("||",), ("&&",), ("==", "!="))

    def binary(self, t, p, env, run, f, level):
        if level == len(self.LEVELS):
            return self.unary(t, p, env, run, f)
        v, p = self.binary(t, p, env, run, f, level + 1)
        while t[p][0] == "p" and t[p][1] in self.LEVELS[level]:
            op = t[p][1]
            go = run and (op not in ("||", "&&") or (truthy(v) if op == "&&" else not truthy(v)))
            w, p = self.binary(t, p + 1, env, go, f, level + 1)
            if run:
                v = (int(truthy(v) and truthy(w)) if op == "&&" else int(truthy(v) or truthy(w)) if op == "||"
                     else int(v == w) if op == "==" else int(v != w))
        return v, p

    def unary(self, t, p, env, run, f):
        if t[p] == ("p", "!"):
            v, p = self.unary(t, p + 1, env, run, f)
            return (int(not truthy(v)) if run else None), p
        if t[p] == ("p", "(") and t[p + 1][0] == "id" and t[p + 1][1] in TYPE_WORDS:
            q = p + 1
            while t[q] != ("p", ")"):
                if not (t[q] == ("p", "*") or (t[q][0] == "id" and t[q][1] in TYPE_WORDS)):
                    raise EvalError(f"cast not understood at {t[q][1]!r}")
                q += 1
            pointer = ("p", "*") in t[p + 1:q]
            v, p = self.unary(t, q + 1, env, run, f)
            return (None if run and pointer and v == 0 else v), p
        return self.postfix(t, p, env, run, f)

    def postfix(self, t, p, env, run, f):
        k, v = t[p]
        if (k, v) == ("p", "("):
            val, p = self.expr(t, p + 1, env, run, f)
            p = self.expect(t, p, ")")
        elif k in ("str", "num"):
            val, p = v, p + 1
        elif k == "id":
            p += 1
            if t[p] == ("p", "("):
                args, p = [], p + 1
                while t[p] != ("p", ")"):
                    a, p = self.expr(t, p, env, run, f)
                    args.append(a)
                    if t[p] == ("p", ","):
                        p += 1
                p += 1
                val = self.invoke(v, args, env, f) if run else None
            else:
                val = self.lookup(v, env, f) if run else None
        else:
            raise EvalError(f"expression not understood at {v!r}")
        while True:
            if t[p] == ("p", "["):
                i, p = self.expr(t, p + 1, env, run, f)
                p = self.expect(t, p, "]")
                val = val[i] if run else None
            elif t[p] == ("p", ".") and t[p + 1][0] == "id":
                val, p = (val[t[p + 1][1]] if run else None), p + 2
            else:
                return val, p

    def lookup(self, name, env, f):
        if name in env:
            return env[name]
        if any(self.files[g][0][j][1] == "function" for g, j in self.res(f, name)):
            return ("fn", name)
        raise EvalError(f"unknown name {name}")

    def invoke(self, name, args, env, f):
        if name == "strcmp":
            if not all(isinstance(a, str) for a in args):
                raise EvalError("strcmp of something not a string")
            return 0 if args[0] == args[1] else 1
        if name in self.readers:
            return int(self.state[self.readers[name]])
        fns = [(g, j) for g, j in self.res(f, name) if self.files[g][0][j][1] == "function"]
        if len(fns) != 1:
            raise EvalError(f"call of {name}: {len(fns)} definitions")
        return self.call(*fns[0], args)


def switch_states(files, index, live):
    """{root: (readers, states, subtree items, {name: [states answered]}), ...} for each SWITCHED root of the build, the
    names being the literals of the functions the root passes the name to; problems as a list."""
    out, problems = {}, []
    res = resolver(index)
    for root, readers in SWITCHED.items():
        roots = [(f, k) for f, k in index[1].get(root, []) if (f, k) in live]
        if not roots:
            continue
        sub, todo = set(), list(roots)
        while todo:
            f, k = todo.pop()
            if (f, k) in sub:
                continue
            sub.add((f, k))
            body, params = files[f][0][k][4], files[f][0][k][5]
            if params and params[0]:
                for m in re.finditer(r"\b([A-Za-z_]\w*)\s*\(\s*%s\s*[,)]" % re.escape(params[0]), body):
                    todo += [(g, j) for g, j in res(f, m.group(1)) if files[g][0][j][1] == "function"]
        names = sorted({lit for f, k in sub for lit in STR.findall(files[f][0][k][4]) if base.IDENT.match(lit)})
        vars_ = sorted(set(readers.values()))
        states = [dict(zip(vars_, bits)) for bits in product((0, 1), repeat=len(vars_))]
        answered = {}
        try:
            for st in states:
                ip = Interp(files, index, readers, st)
                for n in names:
                    if truthy(ip.call(*roots[0], [n])):
                        answered.setdefault(n, []).append(st)
        except (EvalError, IndexError, KeyError, TypeError) as e:
            problems.append(f"{root}: the switch states could not be evaluated ({type(e).__name__}: {e})")
            continue
        out[root] = (readers, states, sub, answered, names)
    return out, problems


def state_text(st):
    return " ".join(f"{k}={v}" for k, v in st.items())


# ---------- classes (rules sw5) ----------
# (pattern, why, mark): mark "data" = a value or argument class that touches no SDK object (rule 1 and 2 let it through),
# "graph" = the hid vibration graph (rule 2), None = pure code of a namespace no rule watches.
PURE_KSA_DATA = {   # Kirby's patterns (base.PURE), with their marks
    r"_ZNK?2nn3hid13VibrationNode|_ZN2nn3hid18ParseVibrationFile|_ZN2nn3hid22RetrieveVibrationValue"
    r"|_ZN2nn3hid14SetExplainText|_ZN2nn3hid20ControllerSupportArg": None,   # split below
    r"_ZNK?2nn3web14ShowWebPageArg|_ZNK?2nn3web18WebPageReturnValue": "data",
    r"_ZNK?2nn5prepo10PlayReport(C[12]|D[012]|9SetBuffer|10SetEventId|3Add|8GetCount)": "data",
}
SETTINGS_KSA = r"_ZN2nn8settings12LanguageCode4Make|_ZN2nn8settingseq"
PURE_SW5 = [(p, w, PURE_KSA_DATA.get(p)) for p, w in base.PURE
            if p != SETTINGS_KSA and p not in (next(iter(PURE_KSA_DATA)),)] + [
    # Kirby's hid client data pattern, split: the data classes and the graph (rule 2)
    (r"_ZN2nn3hid18ParseVibrationFile|_ZN2nn3hid22RetrieveVibrationValue|_ZN2nn3hid14SetExplainText"
     r"|_ZN2nn3hid20ControllerSupportArg", "hid client data (vibration files, applet arguments): pure", "data"),
    (r"_ZNK?2nn3hid(13VibrationNode|15VibrationPlayer|15VibrationTarget|23VibrationNodeConnection)",
     "the SDK's vibration graph: client code over the sdk's own detail:: calls (RV-I 5.6)", "graph"),
    # SW5's main and subsdk1, from the import review's static reach (docs/review/p0-imports.md 3.2 "纯", 5.2-5.15)
    (r"nnos[A-Z]", "nn::os C interface: SVC-level (RV-I 3.2: nnos* 20, the runtime's SVCs)", None),
    (r"nnResult|nndetailDiag", "nnResult* / nndetailDiag*: pure (RV-I 3.2)", None),
    (r"_ZNK?2nn3err(18ErrorResultVariant|19ApplicationErrorArg)", "err argument objects: 1 function each, no SVC (RV-I 5.2 P 13)", "data"),
    (r"_ZN2nn6socket\d+(InetHtons|InetHtonl|InetNtohs|InetNtohl|InetPton|InetNtoa|InetAton|InetNtop|FreeAddrInfo"
     r"|GetLastErrno|GetLastError)E", "socket byte order / address text / FreeAddrInfo / errno: pure (RV-I 5.15, 11 of 38)", "data"),
    (r"nnsocket(InetHtons|InetHtonl|InetNtohs|InetNtohl|InetPton|InetNtop|InetAton|InetNtoa|FreeAddrInfo|GetLastErrno)",
     "socket C byte order / address text: pure (RV-I 5.15, 6 of 21)", "data"),
    (r"_ZN2nn3ldn\d+(MakeIpv4Address|MakeBroadcastAddress)E", "ldn address helpers: pure (RV-I 3.2, 2 of 26)", "data"),
    (r"_ZNK?2nn5codec22OpusMultiStreamDecoder|_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSize",
     "the sdk's software Opus decoder: no SVC (RV-I 5.8; sw5_hle.c builds the hardware one on it)", None),
    (r"_ZN2nn6crypto(\d+GenerateSha1HashE|6detail7Md5Impl)", "nn::crypto hashes: pure (RV-I 5.11)", None),
    (r"_ZN5movie\d+GetThreadPriorityE", "movie library settings: pure (RV-I 5.17)", None),
]
PURE_SW5 = [(p, "movie demuxer: the movie library's own code over nn::fs (nxnative keeps it, hle_movie.c:27-32; RV-I 5.17)", m)
            if p == r"_ZNK?5movie9Extractor" else (p, w, m) for p, w, m in PURE_SW5]
# Rule 1: (namespace, the imports it covers, the takeover that leaves the SDK's object unbuilt, source)
SERVICES = [
    ("nn::oe", r"_ZNK?2nn2oe", r"_ZN2nn2oe10InitializeEv", "RV-I 5.1"),
    ("nn::err", r"_ZNK?2nn3err", r"_ZN2nn2oe10InitializeEv", "RV-I 5.2: the error applet goes through the appletOE proxy"),
    ("nn::web", r"_ZNK?2nn3web", r"_ZN2nn2oe10InitializeEv", "RV-I 5.13: the web applet goes through the appletOE proxy"),
    ("nn::account", r"_ZNK?2nn7account", r"_ZN2nn7account10InitializeEv", "RV-I 5.3; AsyncContext's interface as well"),
    ("nn::time", r"_ZNK?2nn4time", r"_ZN2nn4time10InitializeEv", "RV-I 5.10"),
    ("nn::vi", r"_ZNK?2nn2vi", r"_ZN2nn2vi10InitializeEv", "RV-I 5.14"),
    ("nn::fs", r"_ZNK?2nn2fs", r"_ZN2nn2fs24InitializeForApplicationEv", "RV-I 5.4"),
    ("nn::aoc", r"_ZNK?2nn3aoc", r"_ZN2nn3aoc10InitializeEv", "RV-I 5.5"),
    ("nn::pctl", r"_ZNK?2nn4pctl", r"_ZN2nn4pctl10InitializeEv", "services.c host_pctl_init"),
    ("nn::socket", r"_ZNK?2nn6socket|nnsocket", r"_ZN2nn6socket10Initialize\w*", "RV-I 5.15"),
    ("nn::nifm", r"_ZNK?2nn4nifm", r"_ZN2nn4nifm10InitializeEv", "RV-I 5.15"),
    ("nn::ldn", r"_ZNK?2nn3ldn", r"_ZN2nn3ldn10InitializeEv", "RV-I 5.15"),
    ("nn::ssl", r"_ZNK?2nn3ssl|nnssl", r"_ZN2nn3ssl10InitializeEv|nnsslInitialize", "RV-I 5.15"),
    ("nn::friends", r"_ZNK?2nn7friends", r"_ZN2nn7friends10Initialize\w*", "RV-I 5.15"),
    ("nn::ngc::ProfanityFilter", r"_ZNK?2nn3ngc15ProfanityFilter", r"_ZN2nn3ngc15ProfanityFilter(10InitializeE\w*|C[12]Ev)", "RV-I 5.12"),
]
HID = r"_ZNK?2nn3hid"
HID_INIT = r"_ZN2nn3hid14InitializeNpadEv"
HID_SHARED = r"_ZN2nn3hid\d+Get\w*States?I?\w*E"
VIB_DETAIL = r"_ZN2nn3hid6detail\d+(InitializeVibrationDevice|SendVibrationValues?|GetActualVibrationValue|GetVibrationDeviceInfo|IsVibrationDeviceMounted|IsVibrationPermitted)E"
CTOR = re.compile(r"_ZN((?:\d+[A-Za-z_]\w*?)+?)C[12]E")
# Rule 4 and the vtable check: a constructor answer that writes +0 itself installs a vtable the gate cannot name from the
# source. Each such class is listed with what it installs and where that is checked: (kind, why, file under the project
# root, a text the file must hold; the gate stops with a PROBLEM when it does not). kind "sdk": the module's own vtable,
# whose slots the vtable check reads like any other; "host": a table the host builds (its slots are not the SDK's words;
# the host test named checks them).
HOST_VTABLES = {
    "5movie7Decoder": ("sdk", "ksa_movie.c md_ctor stores the movie library's own vtable (md_syms: _ZTVN5movie7DecoderE + 0x10), "
                       "whose slots the loader binds by name to the host's methods (ksa_movie.c:10)",
                       "native-harmonyos/overlay/runtime/ksa_movie.c", 'msym("_ZTVN5movie7DecoderE")'),
    "2nn3ngc15ProfanityFilter": ("host", "sw5_hle.c sw5_ngc_ctor stores the host vtable sw5_ngc_build makes from the SDK's (the "
                                 "slots the loader bound to the host by name kept, slot 0 paired with D1Ev's host version, the "
                                 "rest answer 0; docs/DESIGN-SW5.md 5.9); checked by the host test's ngc group",
                                 "tests/host/sw5_hle_test.c", "sw5_ngc_build"),
}
# A lookup function that reads a switch (an environment variable, a runtime_*_enabled reader) answers by state; only the
# SWITCHED roots are evaluated by state, every other one stops the gate when it is the first answer of a bound name.
SWITCH_READ = re.compile(r"\b(getenv|secure_getenv|runtime_\w*enabled\w*)\s*\(")


def nested_class(name):
    """'_ZN2nn3ngc15ProfanityFilterC1Ev' -> '2nn3ngc15ProfanityFilter' (the length-prefixed parts before C1/C2)."""
    m = re.match(r"_ZN", name)
    if not m:
        return None
    i, parts = 3, []
    while i < len(name) and name[i].isdigit():
        j = i
        while name[j].isdigit():
            j += 1
        n = int(name[i:j])
        parts.append(name[i:j + n])
        i = j + n
    return "".join(parts) if parts and re.match(r"C[12]E", name[i:i + 3]) else None


def first_rule(rules, name):
    for pat, why, mark in rules:
        if re.match(pat, name):
            return why, mark
    return None, None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--version", default="sw5196608", choices=tuple(PROFILES))
    ap.add_argument("--exefs", type=Path)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--gpu", default="vk", choices=("vk", "null"))
    ap.add_argument("--rules", default="sw5", choices=("sw5", "none"))
    ap.add_argument("--json", type=Path)
    ap.add_argument("--mutate-json", type=Path)
    ap.add_argument("--pretend-import", action="append", default=[])
    ap.add_argument("--pretend-pure", action="append", default=[])
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--ksa-exefs", type=Path, default=KSA_EXEFS)
    a = ap.parse_args(argv)
    if a.selftest:
        return selftest(a)
    prof = PROFILES[a.version]
    exefs = a.exefs or prof["exefs"]
    out = (a.out or PORT / "artifacts" / f"check-coverage-{a.version}").resolve()
    rules = a.rules == "sw5"
    problems = []

    # 1. the modules
    mods, relocated, relocs = {}, {}, {}
    for m in prof["modules"]:
        if not (exefs / m).exists():
            raise SystemExit(f"{exefs / m}: missing (--exefs; {prof['title']}'s ExeFS)")
        syms, rel, how, n, relocs[m] = read_nso(exefs / m)
        mods[m], relocated[m] = syms, rel
        print(f"{m}: {n} dynamic symbols ({how}), {sum(not s['defined'] for s in syms.values())} undefined, "
              f"{len(rel)} names bound through relocations")
    for spec in a.pretend_import:
        m, name = spec.split(":", 1)
        mods[m][name] = dict(defined=False, weak=False, type=0)
        print(f"PRETEND: {m} imports {name}")

    # 2. the build's sources and their override tables (as Kirby's gate)
    mutations = json.loads(a.mutate_json.read_text(encoding="utf-8")) if a.mutate_json else []
    try:
        done = preprocess(out, a.gpu, a.version, mutations)
    except RuntimeError as e:
        print(f"PROBLEM {e}")
        return 1
    for mu in mutations:
        print(f"MUTATED (staged copy only): {mu['file']}: {mu.get('what', '')}")
    failed = [d for d in done if d["rc"]]
    print(f"preprocessed {len(done) - len(failed)} of {len(done)} C sources of the {a.version} {a.gpu} build")
    files = {d["source"]: base.scan(Path(d["pp"]).read_text(errors="replace")) for d in done if not d["rc"]}
    index = base.symbol_index(files)
    roots = index[1].get("runtime_override", []) + index[1].get("runtime_observer", [])
    live = base.reachable_items(files, index, roots)
    ctor_live = base.reachable_items(files, index, [(f, k) for f, (items, _, _) in files.items()
                                                    for k, it in enumerate(items) if it[1] == "constructor" and it[4]])
    overrides, observed, dead, answers, string_lists = {}, {}, {}, {}, set()
    for f, (items, found, _) in files.items():
        for name, k, how in found:
            if how.startswith("call:"):
                continue
            cname = items[k][0]
            # Kirby's scan takes the first string of a plain string list ({"a", "b", ...}) for a {"name", fn} entry: with the
            # rules, a literal followed by another string is no answer (loader.c's sw5_left_on_purpose list would otherwise
            # count OpusMultiStreamDecoderC1Ev as taken over; movie_host.c's NAMES list the Decoder constructor)
            if rules and how == "table" and all(re.match(r'\s*,\s*"', items[k][4][m.end():])
                                                for m in re.finditer(re.escape('"%s"' % name), items[k][4])):
                string_lists.add((name, f"{Path(f).name}:{cname}"))
                continue
            target = dead if (f, k) not in live else observed if "observer" in cname else overrides
            target.setdefault(name, set()).add((f, cname, how))
            if target is overrides:
                answers.setdefault(name, []).append((f, k, how, answer_fn(items[k][4], name, how)))
    taken, unread = base.registrations(files, index, live, ctor_live)
    for target, src in ((overrides, taken), (dead, unread)):
        for name, v in src.items():
            target.setdefault(name, set()).update(v)
    res = resolver(index)
    for name, v in taken.items():   # a registration answers with its call's second argument, at its reader's turn
        fns = {how.split(":")[2] for f, (items, found, _) in files.items() for lit, k, how in found
               if lit == name and how.startswith("call:") and (f, k) in ctor_live}
        for fc, reader, _via in v:
            for g, j in res(fc, reader):
                for fn in sorted(fns) or [None]:
                    answers.setdefault(name, []).append((g, j, "register", fn))
    print(f"constructor registrations a lookup reads: {len(taken)} names; into tables no lookup reads: {len(unread)}")
    if rules:
        listed = sorted(n for n, _ in string_lists if base.IDENT.match(n) and (n.startswith("_Z") or n.startswith("nn")))
        print(f"string lists (no answer): {len(string_lists)} first elements, SDK names among them: " + (", ".join(listed) or "none"))
    gaps, served_notes = base.audio_gaps(files)
    print("IPC gaps: " + ("; ".join(f"{p}: {w}" for p, w in gaps) or "none")
          + ("; served: " + "; ".join(w for _, w in served_notes) if served_notes else ""))
    checked = list(prof["checked"]) + ([prof["unbound"]] if prof["unbound"] else [])
    imported = {n for m in checked for n, s in mods[m].items() if not s["defined"]}
    dead_tables = sorted({f"{Path(f).name}:{c}" for n, v in dead.items() if n in imported for f, c, _ in v})
    print("tables naming imports that no lookup reaches in this build: " + (", ".join(dead_tables) or "none"))
    decoder = [n for n, s in mods["main"].items() if not s["defined"] and n.startswith("_ZN5movie7DecoderC")]
    decoder_taken = bool(decoder) and all(n in overrides for n in decoder)
    print(f"main's movie::Decoder constructors: {len(decoder)}, " + ("all taken over" if decoder_taken else "not all taken over")
          + f" (the movie library: {prof['movie']})")

    # 3. the rules' inputs
    switched, sp = switch_states(files, index, live) if rules else ({}, [])
    problems += sp
    sw_sub = {(f, files[f][0][k][0]) for v in switched.values() for f, k in v[2]}   # (file, function) of the switched lookups
    sw_answers = {}
    for root, (readers, states, sub, answered, names) in switched.items():
        print(f"switch states of {root} ({', '.join(sorted(set(readers.values())))}): {len(names)} names, "
              f"{sum(len(v) == len(states) for v in answered.values())} answered in every state, "
              f"{sum(0 < len(v) < len(states) for v in answered.values())} in some")
        for n in names:
            sw_answers[n] = (answered.get(n, []), states)

    def states_of(name):
        """[] / the states it is answered in / None when the switches do not matter (answered elsewhere or not at all)"""
        if name not in sw_answers or any((f, c) not in sw_sub for f, c, _ in overrides.get(name, ())):
            return None
        return sw_answers[name][0]

    def all_states(name):
        st = states_of(name)
        return st is None or len(st) == len(sw_answers[name][1])

    rank_lit, rank_item = lookup_ranks(files, index, index[1].get("runtime_override", []))
    vtables = {n[5:-1] for m in mods.values() for n in m if n.startswith("_ZTVN") and n.endswith("E")}
    unbound_ok = None
    if rules and prof["unbound"]:
        u = prof["unbound"]
        exports = {n for n, s in mods[u].items() if s["defined"]}
        users = sorted(f"{m}:{n}" for m in mods if m != u for n, s in mods[m].items() if not s["defined"] and n in exports)
        ro = sorted(f"{m}:{n}" for m in mods for n, s in mods[m].items() if not s["defined"] and n.startswith("_ZN2nn2ro"))
        unbound_ok = not users and not ro
        print(f"rule 3: {u} exports {len(exports)} names; imported by other modules: {len(users)}"
              f"{' (' + ', '.join(users[:5]) + ')' if users else ''}; nn::ro imports: {len(ro)}"
              f" -> {u}'s imports are {'unbound' if unbound_ok else 'classified like the others'}")
    vib_required = sorted(n for n, s in mods[prof["sdk"]].items() if s["defined"] and re.match(VIB_DETAIL, n)) if rules else []
    vib_missing = []
    for n in vib_required:
        if n not in relocated[prof["sdk"]]:
            vib_missing.append((n, "no sdk relocation binds it, so the sdk's own calls stay the sdk's"))
        elif n not in overrides:
            vib_missing.append((n, "the build does not answer it"))
        elif not all_states(n):
            vib_missing.append((n, "not answered with " + " / ".join(state_text(s) for s in sw_answers[n][1] if s not in states_of(n))))
    if rules:
        print(f"rule 2: the sdk defines {len(vib_required)} vibration detail:: names; "
              + ("all bound and answered in every switch state" if not vib_missing else
                 f"{len(vib_missing)} not covered: " + "; ".join(f"{n} {w}" for n, w in vib_missing)))

    def winner(name):
        """the first answer of name in lookup order: (file, function it answers with, rank)"""
        best = None
        for f, k, how, fn in answers.get(name, []):
            r = rank_lit.get((f, k, name)) if how != "register" else rank_item.get((f, k))
            if r is not None and (best is None or r < best[2]):
                best = (f, fn, r)
        return best

    pure_rules = [(p, "pretended pure (--pretend-pure)", None) for p in a.pretend_pure] + PURE_SW5
    reach_sw5 = [(p, w.replace("subsdk0", prof["movie"])) for p, w in base.REACH]   # Kirby's texts name its movie module
    hid_unmapped = any(re.fullmatch(HID_INIT, o) for o in overrides)
    built_by = {ns: sorted(o for o in overrides if re.fullmatch(init, o)) for ns, _p, init, _s in SERVICES}
    if rules:
        print("rule 1: services whose object the build never lets the SDK build: "
              + ", ".join(f"{ns} ({v[0]})" for ns, v in built_by.items() if v) + f"; rule 2: InitializeNpad taken over: {hid_unmapped}")
        # an import the build answers but whose answer the order does not reach: rule 4 and the switch check read the
        # first answer, so the gate stops rather than take the order as complete (SW5 and Kirby: 0)
        unranked = sorted(n for n in overrides if n in imported and winner(n) is None)
        print(f"lookup order: {len(unranked)} of the overridden imports have no first answer the order reaches"
              + (": " + ", ".join(unranked) if unranked else ""))
        if unranked:
            problems.append(f"lookup order: no first answer for {len(unranked)} overridden imports ({', '.join(unranked)}): "
                            "lookup_ranks does not follow how the chain reaches their answers")

    # rule 4: every constructor of a class with a vtable that the build answers and some module binds (main's and
    # subsdk1's imports, the sdk's own PLT calls): what its first answer does to the object. It fails closed: no first
    # answer, an answer that is no plain function name or no function of the build stop the gate (PROBLEM).
    vt_def = {}   # class -> (module, offset, size) of its _ZTV symbol
    for m in prof["modules"]:
        for n, s in mods[m].items():
            if n.startswith("_ZTVN") and n.endswith("E") and s["defined"] and "value" in s:
                vt_def.setdefault(n[5:-1], (m, s["value"], s["size"]))
    if rules:
        for c, (kind, why, path, marker) in sorted(HOST_VTABLES.items()):
            ev = PORT / path
            if not ev.exists() or marker not in ev.read_text(encoding="utf-8", errors="replace"):
                problems.append(f"HOST_VTABLES {c}: {path} does not hold {marker!r}: the evidence the entry names moved")
    bound_any = set().union(*relocated.values()) | imported
    ctor_dec = {}
    for name in (sorted(overrides) if rules else []):
        nc = nested_class(name)
        if not (nc and nc in vtables and name in bound_any):
            continue
        w = winner(name)
        if w is None:
            dec = ("problem", "no first answer in lookup order (the gate's order of runtime_override does not reach its answer)", None)
        elif not w[1]:
            dec = ("problem", f"its first answer in {Path(w[0]).name} is not a plain function name", None)
        else:
            src = f"{Path(w[0]).name}:{w[1]}"
            eff = ctor_effect(files, index, w[0], w[1], set(vt_def))
            if eff is None:
                dec = ("problem", f"its first answer {src} is no function of the build", None)
            elif eff[0]:
                own = eff[0] == {nc}
                dec = ("ok", f"rule 4: the first answer {src} runs the SDK constructor of " + ", ".join(sorted(eff[0]))
                       + (" (the class's own: the SDK stores its vtable)" if own else " (built in place: that class's vtable)"), set(eff[0]))
            elif eff[1]:
                hv = HOST_VTABLES.get(nc)
                if hv:
                    dec = ("ok", f"rule 4: the first answer {src} writes +0 itself ({', '.join(eff[1])}): {hv[1]}",
                           {nc} if hv[0] == "sdk" else set())
                else:
                    dec = ("uncovered", f"rule 4: the constructor's first answer {src} writes +0 itself ({', '.join(eff[1])}) with a "
                           f"vtable the gate does not know: list _ZTVN{nc}E's class in HOST_VTABLES with where it is checked", None)
            else:
                what = ("a function with no effect" if is_empty_function(files, index, w[0], w[1]) else
                        f"which only zeros the object ({', '.join(eff[2])})" if eff[2] else
                        "which neither runs an SDK constructor nor writes +0")
                dec = ("uncovered", f"rule 4: the constructor's first answer is {src}, {what}, and the class has a vtable "
                       f"(_ZTVN{nc}E): the object keeps no vtable pointer", None)
        ctor_dec[name] = dec
        if dec[0] == "problem":
            problems.append(f"rule 4: {name}: {dec[1]}; the gate cannot tell what the object gets, so it stops")
    if rules:
        print(f"rule 4: {len(ctor_dec)} constructors of classes with a vtable are answered by the build and bound: "
              + ", ".join(f"{k} {sum(d[0] == k for d in ctor_dec.values())}" for k in ("ok", "uncovered", "problem")))

    # A lookup on the chain that reads a switch answers by state; only SWITCHED roots are evaluated state by state.
    chain = sorted((fk for fk in rank_item if files[fk[0]][0][fk[1]][1] == "function"), key=rank_item.get)

    def switch_reads(f, k, depth=0, seen=None):
        """The switch readers a function calls, itself or through the functions it calls (3 deep; the chain's other
        lookups are checked on their own)."""
        seen = set() if seen is None else seen
        if (f, k) in seen:
            return set()
        seen.add((f, k))
        body = files[f][0][k][4]
        out = set(SWITCH_READ.findall(body))
        if depth < 3:
            for w in set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", body)) - base.NOT_CALLS:
                for g, j in res(f, w):
                    if files[g][0][j][1] == "function" and (g, j) not in rank_item:
                        out |= switch_reads(g, j, depth + 1, seen)
        return out

    bound_names = imported | relocated[prof["sdk"]]
    conditional = []
    for f, k in (chain if rules else []):
        fname = files[f][0][k][0]
        if (f, fname) in sw_sub:
            continue
        reads = switch_reads(f, k)
        if not reads:
            continue
        mine = sorted({lit for (g, j, lit) in rank_lit if (g, j) == (f, k) and lit in bound_names and lit in overrides})
        wins = [lit for lit in mine if (winner(lit) or (None, None, None))[2] == rank_lit[(f, k, lit)]]
        conditional.append(dict(function=f"{Path(f).name}:{fname}", reads=sorted(reads), bound=mine, first_answer=wins))
        if wins:
            problems.append(f"{Path(f).name}:{fname} reads a switch ({', '.join(sorted(reads))}) and is the first answer of "
                            f"{len(wins)} bound names ({', '.join(wins)}): the gate evaluates "
                            f"switch states only for {', '.join(SWITCHED)}; answer them unconditionally or evaluate this lookup too")
    if rules:
        print("lookups that read a switch outside the evaluated ones: " + ("; ".join(
            f"{c['function']} ({', '.join(c['reads'])}): {len(c['bound'])} bound names, first answer of {len(c['first_answer'])}"
            for c in conditional) or "none"))

    def classify_sw5(name, m, defined_in, weak):
        notes = []
        partial = states_of(name)
        if name in overrides and partial is not None and len(partial) < len(sw_answers[name][1]):
            miss = [s for s in sw_answers[name][1] if s not in partial]
            return "UNCOVERED", ("rule 2 (switch states): answered only with " + (" / ".join(state_text(s) for s in partial) or "no state")
                                 + "; with " + " / ".join(state_text(s) for s in miss) + " it falls to the SDK's own (the hid service)"), ["2s"]
        if name in overrides:
            dec = ctor_dec.get(name)
            if dec and dec[0] == "uncovered":
                return "UNCOVERED", dec[1], ["4"]
            why = "; ".join(sorted({f"{Path(f).name}:{c}" for f, c, _ in overrides[name]}))
            if dec:
                why += f"; {dec[1]}" if dec[0] == "ok" else f"; rule 4 undecided (PROBLEM): {dec[1]}"
            return "overridden", why, []
        if not name.startswith("_Z"):
            if re.match(r"(__nnmusl_|__rel_|__nnDetail)", name):
                return "pure", "link-time / loader symbol", []
            if not re.match(r"(nn[a-z]|nv|Nv|glslc|multimedia_)", name):
                return ("pure" if defined_in else "unresolved-weak" if weak else "UNRESOLVED"), "C library (sdk's musl)", []
        if not defined_in:
            return ("unresolved-weak" if weak else "UNRESOLVED"), ("defined by no module: the loader binds 0" if weak
                                                                     else "strong import no module defines"), []
        if any(mods[o][name].get("type") == STT_OBJECT for o in defined_in):
            return "data", f"an object of {defined_in[0]} (STT_OBJECT): no code runs", []
        why, mark = first_rule(pure_rules, name)
        cls = "pure" if why else None
        if not why:
            why = base.first(base.SERVED, name)
            if why:
                gap = base.first(gaps, name, anywhere=True)
                if gap:
                    return "UNCOVERED", gap, []
                note = base.first(served_notes, name, anywhere=True)
                cls, why = "served-ipc", why + (f"; {note}" if note else "")
        # rule 2: hid
        if re.match(HID, name) and hid_unmapped and mark != "data":
            if mark == "graph":
                if vib_missing:
                    return "UNCOVERED", ("rule 2 (vibration graph): the SDK's graph sends through detail:: names the host does not "
                                         "answer in every state: " + "; ".join(f"{n} {w}" for n, w in vib_missing)), ["2g"]
                return "pure", why + f"; every one of the sdk's {len(vib_required)} vibration detail:: names is bound and answered in every switch state", []
            what = "reads the hid shared memory" if re.match(HID_SHARED, name) else "the SDK's own hid client"
            return "UNCOVERED", (f"rule 2: {what}, which nn::hid::InitializeNpad's takeover never mapped (RV-I:213)"
                                 + (f"; a pure pattern matched it: {why}" if cls == "pure" else "")), ["2"]
        # rule 1: a service object the build never lets the SDK build
        for ns, pat, init, src in SERVICES:
            if re.match(pat, name) and mark != "data":
                built = built_by[ns]
                if built:
                    return "UNCOVERED", (f"rule 1: {ns}'s object is never built ({built[0]} is taken over), and this function's own "
                                         f"version calls through it ({src}; RV-I:23)" + (f"; a pure pattern matched it: {why}" if cls else "")), ["1"]
        if cls:
            return cls, why, notes
        return "UNCOVERED", base.first(reach_sw5, name) or "unknown namespace: review", notes

    rows = []
    for m in checked:
        for name, s in sorted(mods[m].items()):
            if s["defined"]:
                continue
            defined_in = [o for o in prof["modules"] if o != m and mods[o].get(name, {}).get("defined")]
            if rules:
                cls, why, fired = classify_sw5(name, m, defined_in, s["weak"])
            else:
                (cls, why), fired = base.classify(name, overrides, defined_in, s["weak"], gaps, served_notes), []
            ro = prof["reached_outside"].get((m, name)) if rules else None
            if ro:   # reached outside the takeover / subsdk0's own entries: the definition was read (STATIC reach)
                at = mods[ro[0]].get(name, {}).get("value")
                if at != ro[1]:
                    problems.append(f"reached_outside {m}:{name}: the table reads {ro[0]}+{ro[1]:#x}, this build defines it at "
                                    + (f"{ro[0]}+{at:#x}" if at is not None else "no address") + f": rerun {STATIC} reach")
                cls, why, fired = "pure", (f"reached outside the takeover: {ro[2]}; {ro[3]} ({STATIC} reach; the name rules "
                                           f"said {cls}: {why})"), []
            if m == prof["movie"] and cls == "UNCOVERED" and re.match(r"(Nv|nvgr_|multimedia_|_ZNK?2nn2sf)", name):
                if decoder_taken:
                    cls, why = "behind-takeover", why + "; main's movie::Decoder constructors are taken over"
                else:
                    why += "; reached when main's movie::Decoder constructors are not taken over"
            if rules and m == prof["unbound"] and unbound_ok and cls not in ("overridden",) and not ro:
                cls, why, fired = "unbound", (f"rule 3: no module imports any {m} export and none imports nn::ro: only {m}'s own "
                                              f"entries reach it (was {cls}: {why})"), fired + ["3"]
            if name in observed and cls != "overridden":
                why += " (observed: runtime_observer wraps the original)"
            if name in dead and cls != "overridden":
                why += " (named only in a table no lookup reaches: " + ", ".join(sorted({f"{Path(f).name}:{c}" for f, c, _ in dead[name]})) + ")"
            rows.append(dict(module=m, name=name, cls=cls, why=why, defined_in=defined_in, weak=s["weak"], rules=fired))
    # rule 2 (switch states) for the names the sdk binds through its own relocations: the sdk's PLT calls
    if rules:
        for n in sorted(sw_answers):
            st = states_of(n)
            if n in relocated[prof["sdk"]] and st is not None and 0 < len(st) < len(sw_answers[n][1]) and n not in imported:
                miss = [s for s in sw_answers[n][1] if s not in st]
                rows.append(dict(module=prof["sdk"], name=n, cls="UNCOVERED", defined_in=[prof["sdk"]], weak=False, rules=["2s"],
                                 why=("rule 2 (switch states): the sdk binds it through its relocations (its own PLT calls); answered only "
                                      "with " + " / ".join(state_text(s) for s in st) + "; with " + " / ".join(state_text(s) for s in miss)
                                      + " the sdk's own version runs (the hid service)")))
        # rule 4 for the constructors only another module binds (the sdk's own PLT calls)
        for n, dec in sorted(ctor_dec.items()):
            if n not in imported and dec[0] == "uncovered":
                by = sorted(m for m in prof["modules"] if n in relocated[m])
                rows.append(dict(module=by[0], name=n, cls="UNCOVERED", defined_in=[m for m in prof["modules"] if mods[m].get(n, {}).get("defined")],
                                 weak=False, rules=["4"], why=dec[1] + f"; bound through the relocations of {', '.join(by)}"))

    # The vtable check (rule 1 and 2 for virtual calls; review 2026-12-04, G1): the vtables objects of main and
    # subsdk1 can carry. A class whose constructor main or subsdk1 imports gets the vtable its constructor stores: the
    # SDK's own when the build does not answer it, else what rule 4 found (an SDK constructor it runs, a HOST_VTABLES
    # entry of kind sdk; kind host: the host's table, checked by its host test); an imported _ZTV is used as it is. Every
    # word of such a vtable the loader relocates is a call target the game reaches without an import: a name the build
    # answers (the loader binds the slot by name, loader.c relocate) or one the rules above class like an import; a slot
    # they leave UNCOVERED passes only through the profile's vtable_allow (the code was read; the address is checked).
    installs, host_tables, vt_count, svc_only = {}, {}, {}, []
    if rules:
        for m in prof["checked"]:
            for n, s in sorted(mods[m].items()):
                if s["defined"]:
                    continue
                nc = nested_class(n)
                if nc and nc in vt_def:
                    dec = ctor_dec.get(n)
                    if dec:
                        for c in sorted(dec[2] or ()):
                            installs.setdefault(c, []).append(f"{m} imports {n}, answered by the build (rule 4)")
                        if dec[0] == "ok" and not dec[2]:
                            host_tables[nc] = dec[1]
                    elif n not in overrides:
                        installs.setdefault(nc, []).append(f"{m} imports {n}: the SDK's own constructor")
                if n.startswith("_ZTVN") and n.endswith("E") and n[5:-1] in vt_def:
                    installs.setdefault(n[5:-1], []).append(f"{m} imports {n}")
        for n, dec in sorted(ctor_dec.items()):
            if n not in imported:
                for c in sorted(dec[2] or ()):
                    installs.setdefault(c, []).append(f"{n}, bound by " + ", ".join(m for m in prof["modules"] if n in relocated[m])
                                                       + ", answered by the build (rule 4)")
        allow = prof["vtable_allow"]
        for c in sorted(installs):
            vm, va, vs = vt_def[c]
            for o in range(va + 0x10, va + vs, 8):
                kind, n2, add = relocs[vm].get(o, (None, None, 0))
                if kind is None:
                    vt_count["not relocated (offsets)"] = vt_count.get("not relocated (offsets)", 0) + 1
                    continue
                fired = []
                if kind == 1027 or not n2:   # R_AARCH64_RELATIVE: code of the vtable's module, no name
                    why, mark = first_rule(pure_rules, f"_ZTVN{c}E")
                    cls, why = ("pure", f"an unnamed slot ({vm}+{add:#x}) of a class a pure pattern covers: {why}") if why and mark is None \
                        else ("UNCOVERED", f"an unnamed slot ({vm}+{add:#x}): the gate cannot name the function and no pure pattern covers the class")
                elif n2 in overrides:
                    cls, why = "overridden", "the loader binds the slot by name to the host: " + "; ".join(
                        sorted({f"{Path(f).name}:{cn}" for f, cn, _ in overrides[n2]}))
                else:
                    defined_in = [x for x in prof["modules"] if mods[x].get(n2, {}).get("defined")]
                    cls, why, fired = classify_sw5(n2, vm, defined_in, False)
                    if cls in ("UNCOVERED", "UNRESOLVED") and (c, n2) in allow:
                        am, aat, awhy = allow[(c, n2)]
                        at = mods[am].get(n2, {}).get("value")
                        if at != aat:
                            problems.append(f"vtable_allow {c} {n2}: the table reads {am}+{aat:#x}, this build defines it at "
                                            + (f"{am}+{at:#x}" if at is not None else "no address") + f": rerun {STATIC}")
                        cls, why, fired = "allowed", f"{am}+{aat:#x}: {awhy} (the rules said: {why})", []
                bad_slot = cls in ("UNCOVERED", "UNRESOLVED")
                vt_count[cls] = vt_count.get(cls, 0) + 1
                rows.append(dict(module="vtable", name=f"_ZTVN{c}E+{o - va:#x} {n2 or '(unnamed)'}", cls=cls, defined_in=[vm],
                                 weak=False, rules=(fired + ["v"]) if bad_slot else [],
                                 why=f"{why} [installed by: {'; '.join(installs[c])}]"))
        svc_only = sorted(c for c, (vm, _a, _s) in vt_def.items() if vm == prof["sdk"] and c not in installs and c not in host_tables
                          and any(re.match(pat, "_ZN" + c) for _ns, pat, _i, _src in SERVICES))
        print(f"vtable check: {len(installs)} vtables installed on objects of main / {prof['movie']} ("
              + ", ".join(f"{c} {len(v)}" for c, v in sorted(installs.items())) + "); host tables: "
              + (", ".join(sorted(host_tables)) or "none") + "; words: " + ", ".join(f"{k} {v}" for k, v in sorted(vt_count.items())))
        print(f"vtable check, for the record: {len(svc_only)} vtables of the rule 1 namespaces in the sdk are installed by no "
              "module outside the sdk and by no answer of the build: only the sdk's own code builds them, entered through the "
              "imports classified here (a function that builds one and hands it back to main is not found by name)")

    from ohos_env import SDK   # noqa: E402
    dm = base.demangle(sorted({r["name"] for r in rows if r["cls"] in ("UNCOVERED", "UNRESOLVED")}), SDK)
    counts = {}
    for r in rows:
        counts.setdefault(r["module"], {}).setdefault(r["cls"], 0)
        counts[r["module"]][r["cls"]] += 1
        r["demangled"] = dm.get(r["name"], "")
    for m, c in counts.items():
        print(f"{m}: " + ", ".join(f"{k} {v}" for k, v in sorted(c.items())))
    bad = [r for r in rows if r["cls"] in ("UNCOVERED", "UNRESOLVED")]
    for r in bad:
        print(f"  {r['cls']:10} {r['module']:8} {r['name']}  [{r['why']}]" + (f"  {r['demangled']}" if r["demangled"] else ""))
    for d in failed:
        print(f"  NOT PREPROCESSED {d['source']}: " + " | ".join(d["errors"])[:300])
    for p in problems:
        print(f"PROBLEM {p}")
    report = dict(version=a.version, gpu=a.gpu, rules=a.rules, exefs=str(exefs), sources=len(done), failed_sources=failed,
                  counts=counts, unreachable_tables=dead_tables, ipc_gaps=[dict(pattern=p, why=w) for p, w in gaps],
                  ipc_served_notes=[dict(pattern=p, why=w) for p, w in served_notes],
                  decoder_constructors=dict(names=sorted(decoder), taken_over=decoder_taken), imports=rows,
                  switch_states={n: dict(answered=[state_text(s) for s in v[0]], of=len(v[1])) for n, v in sorted(sw_answers.items())},
                  vibration_detail=dict(required=vib_required, missing=[dict(name=n, why=w) for n, w in vib_missing]),
                  unbound_module=dict(module=prof["unbound"], unbound=unbound_ok), problems=problems,
                  rule4={n: dict(state=d[0], why=d[1], installs=sorted(d[2]) if d[2] is not None else None) for n, d in sorted(ctor_dec.items())},
                  vtables=dict(installed=installs, host_tables=host_tables, words=vt_count, rule1_sdk_only=svc_only),
                  conditional_lookups=conditional,
                  overrides={k: sorted(f"{Path(f).name}:{c}:{h}" for f, c, h in v) for k, v in sorted(overrides.items())})
    path = a.json or out / f"import-coverage-{a.gpu}.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(report, indent=1), encoding="utf-8")
    print(f"written {path}; {len(bad)} uncovered or unresolved imports, {len(failed)} sources not preprocessed, {len(problems)} problems")
    return 1 if bad or failed or problems else 0


# ---------- the calibration and the reverse controls ----------
def selftest(a):
    work = Path(tempfile.mkdtemp(prefix="sw5_impcov_"))
    results = []
    me = Path(__file__).resolve()

    def say(ok, text):
        results.append(ok)
        print(("PASS " if ok else "FAIL ") + text, flush=True)

    def gate(tag, *args, mutate=None):
        out = work / tag
        cmd = [sys.executable, "-B", str(me), "--out", str(out), "--json", str(out / "r.json"), *args]
        if mutate:
            out.mkdir(parents=True, exist_ok=True)
            (out / "m.json").write_text(json.dumps(mutate), encoding="utf-8")
            cmd += ["--mutate-json", str(out / "m.json")]
        r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
        rep = json.loads((out / "r.json").read_text(encoding="utf-8")) if (out / "r.json").exists() else None
        return r.returncode, r.stdout + r.stderr, rep

    def bad(rep):
        return {(r["module"], r["name"]): r for r in rep["imports"] if r["cls"] in ("UNCOVERED", "UNRESOLVED")} if rep else {}

    ksa = ["--version", "ksa327680", "--exefs", str(a.ksa_exefs)]
    if not (a.ksa_exefs / "main").exists():
        say(False, f"Kirby's ExeFS not found at {a.ksa_exefs} (--ksa-exefs)")
    else:
        # K1: Kirby with --rules none against Kirby's own gate, row for row
        ref = work / "ksa-ref"
        r = subprocess.run([sys.executable, "-B", str(NH / "ksa" / "import_coverage.py"), "--out", str(ref), "--exefs", str(a.ksa_exefs),
                            "--json", str(ref / "r.json")], capture_output=True, text=True, encoding="utf-8", errors="replace")
        rc, log, rep = gate("ksa-none", *ksa, "--rules", "none")
        if r.returncode or not (ref / "r.json").exists() or rep is None:
            say(False, f"K1: a gate did not run (ksa/import_coverage.py exit {r.returncode}, this gate exit {rc})\n{r.stdout[-2000:]}{log[-2000:]}")
        else:
            want = json.loads((ref / "r.json").read_text(encoding="utf-8"))
            key = lambda x: {(i["module"], i["name"]): (i["cls"], i["why"], i["defined_in"], i["weak"]) for i in x["imports"]}
            ka, kb = key(want), key(rep)
            diff = sorted(k for k in set(ka) | set(kb) if ka.get(k) != kb.get(k))
            same = not diff and want["counts"] == rep["counts"] and want["overrides"] == rep["overrides"] and rc == r.returncode
            say(same, f"K1 Kirby, --rules none = ksa/import_coverage.py: {len(ka)} rows, {len(diff)} differ, counts "
                      f"{'equal' if want['counts'] == rep['counts'] else 'differ'}, overrides {'equal' if want['overrides'] == rep['overrides'] else 'differ'}"
                      f" ({want['counts']})" + "".join(f"\n    {k}: {ka.get(k)} | {kb.get(k)}" for k in diff[:10]))
            # K2: Kirby with the rules: every difference listed (informational: Kirby's runtime is not this gate's target)
            rc2, log2, rep2 = gate("ksa-rules", *ksa)
            k2bad = set(bad(rep2))
            if rep2 is None:
                say(False, f"K2: the gate did not run\n{log2[-3000:]}")
            else:
                kc = {(i["module"], i["name"]): (i["cls"], i["why"]) for i in rep2["imports"]}
                changed = sorted(k for k in kc if kc[k][0] != (kb.get(k) or ("",))[0])
                say(not rep2["problems"], f"K2 Kirby with the SW5 rules: {len(changed)} rows change class, {len(bad(rep2))} UNCOVERED, "
                                          f"problems {rep2['problems']}" + "".join(f"\n    {k}: {(kb.get(k) or ('-',))[0]} -> {kc[k][0]}: {kc[k][1][:220]}" for k in changed))
            # K3: one of Kirby's hooks taken out (ksa_hle.c's web::ShowWebPage) -> UNCOVERED, in both modes (with the rules:
            # the one name more than K2)
            web = '{"_ZN2nn3web11ShowWebPageEPNS0_18WebPageReturnValueERKNS0_14ShowWebPageArgE",'
            for mode, before in (("none", set()), ("sw5", k2bad)):
                rc3, log3, rep3 = gate(f"ksa-k3-{mode}", *ksa, "--rules", mode, mutate=[dict(
                    file="runtime/ksa_hle.c", old=web, new='{"K3_TAKEN_OUT_ShowWebPage",', what="ksa_hle.c's web::ShowWebPage taken out")])
                got = sorted(n for _, n in set(bad(rep3)) - before)
                say(rc3 == 1 and got == ["_ZN2nn3web11ShowWebPageEPNS0_18WebPageReturnValueERKNS0_14ShowWebPageArgE"]
                    and before <= set(bad(rep3)), f"K3 Kirby --rules {mode}, ksa_hle.c's ShowWebPage taken out: exit {rc3}, UNCOVERED "
                    f"{'beyond K2 ' if before else ''}{got}" + ("" if got else f"\n{log3[-3000:]}"))

    # S0: SW5 as it is
    rc, log, rep = gate("sw5")
    n_bad = len(bad(rep)) if rep else -1
    say(rc == 0 and n_bad == 0, f"S0 SW5: exit {rc}, {n_bad} UNCOVERED / UNRESOLVED, counts {rep['counts'] if rep else '-'}"
        + ("" if rc == 0 else f"\n{log[-4000:]}"))
    # S1: the reach table (PROFILES reached_outside) against the static reach of the roots outside the takeover: every
    # name those roots call in another module is classed by something other than the prefix rules (behind-takeover,
    # unbound), and every entry of the table is one of them (STATIC reach, direct calls; needs capstone and nxnative's
    # dm/tools/nso.py, as the P1a scripts)
    if rep:
        sj = work / "reach.json"
        r = subprocess.run([sys.executable, "-B", str(PORT / STATIC), "reach", "--answered", str(work / "sw5" / "r.json"),
                            "--json", str(sj)], capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode or not sj.exists():
            say(False, f"S1: {STATIC} reach did not run (exit {r.returncode}): {(r.stdout + r.stderr)[-1500:]}")
        else:
            reach = json.loads(sj.read_text(encoding="utf-8"))
            cls_of = {(i["module"], i["name"]): i["cls"] for i in rep["imports"]}
            reached = {(g["module"], n) for g in reach["groups"] for n in g["reached"]}
            prefix = sorted(k for k in reached if cls_of.get(k) in ("behind-takeover", "unbound"))
            table = set(PROFILES["sw5196608"]["reached_outside"])
            stale = sorted(table - reached)
            say(not prefix and not stale, f"S1 the reach table against {STATIC} reach: {len(reached)} names reached in other modules "
                f"from " + ", ".join(f"{g['group'].split(' (')[0]} ({g['roots']} roots, {g['indirect']} indirect calls not followed)"
                                     for g in reach["groups"]) + f"; still classed by prefix {prefix}; table entries not reached {stale}")
    # reverse controls on SW5: each must report exactly its names (UNCOVERED rows) and only its rules, or the PROBLEM it names
    R0HOOK = '        {"_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiii", (void *)sw5_opus_size},\n'
    OE = '{"_ZN2nn2oe30InitializeCopyrightFrameBufferEPvm", (void *)sw5_noop}, '
    NGC = '        {"_ZN2nn3ngc15ProfanityFilterC1Ev", (void *)sw5_ngc_ctor},\n'
    ASYNC = '{"_ZN2nn7account12AsyncContextC1Ev", (void *)sw5_async_ctor},'
    ASYNC_FN = 'static void sw5_async_ctor(void *self) { ((sw5_obj_fn)sw5_sdk("_ZN2nn7account12AsyncContextC1Ev"))(self); }'
    QUIET = "    { void *quiet = sw5_feedback_quiet(name, rumble, gyro); if (quiet) return quiet; }\n"
    NPAD = '{"_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj",full_state},'
    STYLE = '{"_ZN2nn3hid15GetNpadStyleSetERKj",style},'
    FEEDBACK = ' void *feedback=runtime_hid_feedback_override(name);if(feedback)return feedback;\n'
    graph = {("main", n) for n in ("_ZN2nn3hid15VibrationPlayerC1Ev", "_ZN2nn3hid15VibrationPlayerD1Ev", "_ZN2nn3hid15VibrationPlayer7SetLoopEb",
                                   "_ZN2nn3hid15VibrationTargetC1Ev", "_ZN2nn3hid15VibrationTargetD1Ev",
                                   "_ZN2nn3hid15VibrationTarget24SetVibrationDeviceHandleERKNS0_21VibrationDeviceHandleE",
                                   "_ZN2nn3hid23VibrationNodeConnectionC1Ev", "_ZN2nn3hid23VibrationNodeConnectionD1Ev",
                                   "_ZN2nn3hid23VibrationNodeConnection7ConnectEPNS0_13VibrationNodeES3_")}
    # the graph's three vtables (8 slots, the SDK's own: main runs the SDK constructors) fail with the graph
    graph |= {("vtable", r["name"]) for r in (rep or {}).get("imports", []) if r["module"] == "vtable"
              and re.match(r"_ZTVN2nn3hid(15VibrationPlayer|15VibrationTarget|23VibrationNodeConnection)E\+", r["name"])}
    sdk_detail = {("sdk", n) for n in ("_ZN2nn3hid6detail25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE",
                                       "_ZN2nn3hid6detail18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE",
                                       "_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi",
                                       "_ZN2nn3hid6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE",
                                       "_ZN2nn3hid6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE",
                                       "_ZN2nn3hid6detail24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE",
                                       "_ZN2nn3hid6detail20IsVibrationPermittedEPb",
                                       "_ZN2nn3hid6detail18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE",
                                       "_ZN2nn3hid6detail17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE",
                                       "_ZN2nn3hid6detail22GetSixAxisSensorStatesEPiPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE",
                                       "_ZN2nn3hid6detail21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE")}
    sdk_detail = {(m, n) for m, n in sdk_detail if n in (rep or {}).get("switch_states", {})}
    AC1 = ("main", "_ZN2nn7account12AsyncContextC1Ev")
    # (id, what, args, mutations, the (module, name) set that must be UNCOVERED, the rules they must name (None: any),
    #  a PROBLEM text that must be printed (None: no PROBLEM))
    controls = [
        ("R0", "a plain hook out: sw5_hle.c's GetHardwareOpusMultiStreamDecoderWorkBufferSize (nn::codec: no rule's namespace)", [],
         [dict(file="runtime/sw5_hle.c", old=R0HOOK, new="")],
         {("main", "_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiii")}, set(), None),
        ("R1", "rule 1: sw5_hle.c's oe::InitializeCopyrightFrameBuffer out and oe pretended pure: the service object rule must still see it",
         ["--pretend-pure", r"_ZN2nn2oe"], [dict(file="runtime/sw5_hle.c", old=OE, new="")],
         {("main", "_ZN2nn2oe30InitializeCopyrightFrameBufferEPvm")}, {"1"}, None),
        ("R2", "rule 2: input.c's GetNpadState(FullKey) out and pretended pure: the shared memory rule must still see it",
         ["--pretend-pure", r"_ZN2nn3hid12GetNpadState"],
         [dict(file="runtime/input.c", old=NPAD, new="")], {("main", "_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj")}, {"2"}, None),
        ("R2S", "rule 2 (switch states): sw5_feedback_quiet not asked: the detail:: names with a switch off fall to the sdk",
         [], [dict(file="runtime/hid_feedback.c", old=QUIET, new="")], graph | sdk_detail, None, None),
        ("R2M", "rule 2 (switch states): sw5_feedback_quiet reads the other feature's switch: only the mixed states miss",
         [], [dict(file="runtime/hid_feedback.c", old="return (quiet[i].gyro ? gyro : rumble) ? NULL : quiet[i].fn;",
                   new="return (quiet[i].gyro ? rumble : gyro) ? NULL : quiet[i].fn;")], graph | sdk_detail, None, None),
        ("R2C", "a switch outside the evaluated lookups: input.c answers GetNpadStyleSet only with TOTK_GYRO on (its table entry "
                "out, a strcmp under runtime_gyro_enabled() in runtime_input_override)", [],
         [dict(file="runtime/input.c", old=STYLE, new=""),
          dict(file="runtime/input.c", old=FEEDBACK, new=FEEDBACK + ' if(!strcmp(name,"_ZN2nn3hid15GetNpadStyleSetERKj"))'
                                                                    'return runtime_gyro_enabled()?(void*)style:NULL;\n')],
         set(), None, r"input\.c:runtime_input_override reads a switch .*_ZN2nn3hid15GetNpadStyleSetERKj"),
        ("R3", "rule 3: main pretends to import glslcCompile: subsdk0's imports are classified like the others", ["--pretend-import", "main:glslcCompile"],
         [], None, None, None),
        ("R4", "rule 4: sw5_hle.c's ngc constructor taken out: offline_host.c's empty one answers first", [],
         [dict(file="runtime/sw5_hle.c", old=NGC, new="")], {("main", "_ZN2nn3ngc15ProfanityFilterC1Ev")}, {"4"}, None),
        ("R4A", "rule 4: sw5_hle.c's AsyncContext constructor taken out: account.c's empty one answers first", [],
         [dict(file="runtime/sw5_hle.c", old=ASYNC, new="")], {AC1}, {"4"}, None),
        ("R4X", "rule 4 through casts: sw5_hle.c answers AsyncContext's constructor with (void *)(uintptr_t)sw5_noop", [],
         [dict(file="runtime/sw5_hle.c", old=ASYNC, new='{"_ZN2nn7account12AsyncContextC1Ev", (void *)(uintptr_t)sw5_noop},')],
         {AC1}, {"4"}, None),
        ("R4M", "rule 4, not only empty functions: sw5_async_ctor only zeros the object (memset 0x20)", [],
         [dict(file="runtime/sw5_hle.c", old=ASYNC_FN, new="static void sw5_async_ctor(void *self) { memset(self, 0, 0x20); }")],
         {AC1}, {"4"}, None),
        ("R4S", "rule 4, a host vtable not stored: sw5_ngc_ctor without its memcpy to +0", [],
         [dict(file="runtime/sw5_hle.c", old="    memcpy(self, &vt, sizeof vt);\n", new="")],
         {("main", "_ZN2nn3ngc15ProfanityFilterC1Ev")}, {"4"}, None),
        ("R4P", "rule 4 fails closed: an answer that is no plain function name ((void *)(1 ? sw5_async_ctor : sw5_async_ctor))", [],
         [dict(file="runtime/sw5_hle.c", old=ASYNC, new='{"_ZN2nn7account12AsyncContextC1Ev", (void *)(1 ? sw5_async_ctor : sw5_async_ctor)},')],
         set(), None, r"rule 4: _ZN2nn7account12AsyncContextC1Ev: its first answer in sw5_hle\.c is not a plain function name"),
        ("V1", "the vtable check: account.c's AsyncContext D2Ev answer out: slot 0 of the vtable sw5_async_ctor installs is the sdk's, "
               "nn::account", [], [dict(file="runtime/account.c", old='{"_ZN2nn7account12AsyncContextD2Ev",async_noop},', new="")],
         {("vtable", "_ZTVN2nn7account12AsyncContextE+0x10 _ZN2nn7account12AsyncContextD2Ev")}, {"1", "v"}, None),
        ("V2", "the vtable check: main pretends to import nn::account::ProfileEditor's vtable (an object it would build inline)",
         ["--pretend-import", "main:_ZTVN2nn7account13ProfileEditorE"], [],
         {("vtable", "_ZTVN2nn7account13ProfileEditorE+0x10 _ZN2nn7account13ProfileEditorD2Ev"),
          ("vtable", "_ZTVN2nn7account13ProfileEditorE+0x18 _ZN2nn7account13ProfileEditorD0Ev")}, {"1", "v"}, None),
    ]
    for cid, what, args, muts, want, rules_want, problem in controls:
        for m in muts:
            m["what"] = what
        rc, log, rep_c = gate(f"sw5-{cid}", *args, mutate=muts or None)
        got = bad(rep_c)
        probs = (rep_c or {}).get("problems", [])
        if cid == "R3":
            sub0 = {k for k in got if k[0] == "subsdk0"}
            unbound = sum(1 for r in (rep_c or {}).get("imports", []) if r["cls"] == "unbound")
            # the pretended import itself is one of main's imports, a glslc name of no namespace: UNCOVERED too
            ok = rc == 1 and sub0 and unbound == 0 and {k for k in got if k[0] != "subsdk0"} == {("main", "glslcCompile")} and not probs
            say(ok, f"{cid} ({what}): exit {rc}, {len(sub0)} subsdk0 imports UNCOVERED, {unbound} left unbound, "
                    f"others UNCOVERED {sorted(k for k in got if k[0] != 'subsdk0')}" + ("" if ok else f"\n{log[-3000:]}"))
            continue
        fired = {r for k in got for r in got[k]["rules"]}
        prob_ok = (not probs) if problem is None else any(re.search(problem, p) for p in probs)
        ok = rc == 1 and set(got) == want and (rules_want is None or fired == rules_want) and prob_ok
        say(ok, f"{cid} ({what}): exit {rc}, UNCOVERED {len(got)} (want {len(want)}), rules {sorted(fired)}"
                + (f", PROBLEM {'as expected' if prob_ok else 'missing'}" if problem else f", problems {len(probs)}")
                + ("" if ok else f"\n    missing {sorted(want - set(got))}\n    extra {sorted(set(got) - want)}\n    problems {probs}\n{log[-3000:]}"))
    print(f"\n{'PASS' if all(results) else 'FAIL'}: {sum(results)} of {len(results)} passed; work folder {work}")
    shutil.rmtree(work, ignore_errors=True)
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
