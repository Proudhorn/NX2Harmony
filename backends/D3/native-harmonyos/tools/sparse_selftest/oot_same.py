"""T6 (docs/design/P3-phase1-plan.md 9, 10 item 2), extended for SW5 (docs/DESIGN-SW5.md 4.5 items 1-8): the compile
units of Ocarina of Time, Mario Kart World and Kirby Star Allies are the same, token for token, before and after a change.
Runs on the Windows host with the OHOS SDK's clang (ohos_env.py: TOTK_OHOS_SDK, TOTK_UPSTREAM; Python 3.12 from PATH).

    python native-harmonyos/tools/sparse_selftest/oot_same.py [--rev HEAD] [--version oot131072|mkw917504|ksa327680|sw5196608] [--no-cmds] [--keep]
    python native-harmonyos/tools/sparse_selftest/oot_same.py [--rev HEAD] --selftest [--keep]

Two trees: --rev's (git archive of native-harmonyos/, read only) and the working tree's. Each is staged as build_ohos.py
stages it (the Android port's games/totk at the pin, the tree's overlay on top) and preprocessed (clang -E -P) with its
own inputs: the version's vdef and extra backend files come from that tree's build_ohos.py GAMES table (4.5 item 2: a
vdef changed by mistake shows up instead of being applied to both sides), the assembly list GFX_S from the same file, the
export flags from that tree's prepare_guest.sh, the compat and ohos/shaders folders from that tree.
Both scripts are read, not run, and the reading fails closed (a value it cannot see stops the run instead of being
guessed).
  build_ohos.py: GAMES and GFX_S must each be one top-level assignment of literals that no later statement changes: an
    assignment, deletion or += into them or into a name that may hold a part of them, a mutating method called on such
    a name or taken as a value (f = x.append; map(x.append, ...)), getattr on one, handing one to the script's own
    functions, exec/eval/globals anywhere. A name may hold a part when it is bound (=, :=, for, with, a comprehension)
    to a subscript, attribute or method result of such a name, to a display or comprehension that holds one, or to a
    copy ({**x}, dict(x), list(x), sorted(x), x.copy(), copy.copy(x): a shallow copy shares the inner lists), followed
    to a fixed point. Not seen: a part unpacked into a display ([*x], whose elements are shared), changes made through
    code outside the script (operator.iadd, functools), names computed at run time, a loop variable handed to the
    script's own function. build_ohos.py's command lines are compared by --cmds (on by default), so such a change still
    shows there. The version's vdef and backend must be literal lists of strings.
  prepare_guest.sh: the version's arm of `case "$VER"` must come before every arm whose pattern is a glob and hold
    exactly one DEFS="..." and one PATCHES=; anywhere else the two names may only be expanded ($DEFS, ${DEFS}), never
    named (DEFS+=, export DEFS, read DEFS, ${DEFS:=...} all stop the run; the arms of the other versions do not run);
    no eval, source or `.` anywhere, no ;& or ;;& in the case; the one gcc line must use $DEFS once and have only
    -o <file> and -l<library> after its source file (gcc applies options that follow the sources too). --cmds does not
    run prepare_guest.sh, so for the export this reading is the only check.
The outputs are compared byte for byte after runs of blank lines are folded into one (item 5); paths are mapped to fixed
names (-ffile-prefix-map / -fmacro-prefix-map), so only the text counts. Compared:
  - every C file build_ohos.py can compile, for the vk and the null backend: runtime/ (all of it, the extra files compare
    the same, but the Android app frontend the reference Makefile picks with APP=1, which build_ohos.py:107 drops), every
    .c of gfx/nvn and gfx/tex, the backend's android/gfx files (the Makefile's vk list plus GAMES[version]["backend"],
    build_ohos.py:120, item 4);
  - the assembly files: the Makefile's RUNTIME_S and build_ohos.py's fixed GFX_S (build_ohos.py:117,127), with COMMON
    only, as build_ohos.py:152,154 compile them, preprocessed as assembler-with-cpp;
  - the HarmonyOS frontend's own files (native-harmonyos/ohos/*.c, not in the overlay), as build_ohos.py:128,155 compile
    them;
  - the export (item 3): the game-patch file and tools/export_text.c as prepare_guest.sh:56-57 builds them in the
    container (its gcc line and the version's DEFS). The container's gcc is an x86-64 host compiler, so the SDK's clang
    preprocesses them for x86_64-linux-ohos; the libc headers are the SDK's musl, the same for both trees.
A file compiled only in the working tree must preprocess to exactly what an empty file of the same folder gives (the
forced includes): nvn_sparse.c adds nothing outside Mario Kart World, the SW5 files nothing outside SW5. A file compiled
only in --rev must have given that too (a rename shows as a removed and a new file). A unit that fails to preprocess is a
failure even when it fails in both trees (item 6: without the native libraries under artifacts/, ns2_av1.c, ns2_codec.c and
ns2_opus_ms.c fail on both sides and used to compare the same).
Exit status 0: no difference and no failure. Differences are written to <work>/diff/ (kept with --keep or on failure).

--cmds, on by default (--no-cmds turns it off; a --rev before dd57ec2 has no --print-cmds and needs it), also compares
the full command lines (item 8), the flags this script copies from build_ohos.py included, and so whatever build_ohos.py
does to its tables when it runs (the reading above only sees the literals): each tree's own build_ohos.py --print-cmds
for the version, vk and null. How: both runs use the same checkouts of the Android
port and the SDK (this machine's ohos_env values, passed to --rev's copy through the environment); --rev's build_ohos.py
runs from its git archive, the working tree's from the project; each run gets a new, empty --out (a reused one keeps the
staged files of the other tree, and build_ohos.py:124 globs GFX_C from the staged tree); in both outputs the --out folder
and the tree's root are replaced by fixed names (<OUT>, <ROOT>); then the two lists are compared line by line
(<work>/diff/cmds-<version>-<gpu>.diff). A difference makes the exit status 1; an intended one (a vdef changed on
purpose) is judged by hand from that file.

--selftest runs the reverse controls of item 7 (a check that cannot fail proves nothing: PB:426, OPT-PLAYBOOK 14 step 3).
The working tree neither matters nor is written: each control compares --rev's tree, or a copy of it with one change (in
the work folder), with itself or with another such copy; some also change a side's staged copy. First
OOT_SAME_SELFTEST_UNSEEN (UNSEEN below) is checked to appear nowhere in --rev's tree (the staged files, compat, ohos,
tools/export_text.c, the vdefs, prepare_guest.sh): only the controls put it in. --version, --cmds, --no-cmds are ignored.
  (none) oot131072, mkw917504, ksa327680 unchanged: nothing differs, and no group is missing a file: the ohos files x
      backends (frontend_* vk only), the 2 export files and (RUNTIME_S + GFX_S) x 2 assembly files, counted from the
      tree and the Makefile, not from units(); for ksa327680 runtime/input.c and gfx/nvn/hle_nvn.c are identical for vk
      and null (the negative half of (a) and (m));
  (a) ksa327680: the first GAME_SDK_OLD in the condition of an #if/#elif line of runtime/input.c (a file that includes no
      game header, docs/review/p0-gates.md:110-116) becomes UNSEEN: exactly runtime/input.c differs, for both backends,
      with both sides preprocessing (exit 0 / 0);
  (m) ksa327680: the same with the first GAME_MOVIE_HOST of gfx/nvn/hle_nvn.c (the macro comes from the vdef only):
      exactly that file differs;
  (b) oot131072, mkw917504, ksa327680: runtime/ gets a non-empty .c with no gate: exactly that file is reported, as a new
      file that adds bytes (exit 0), for both backends;
  (s) ksa327680: a line added to the second side's staged first RUNTIME_S file: exactly that assembly file differs;
  (o) ksa327680, against a copy whose first non-frontend ohos/*.c has a line added (ohos/ is not staged): exactly that
      file differs;
  (e) ksa327680, against a copy whose tools/export_text.c has a line added: exactly the export of export_text.c differs;
  (k) ksa327680, against a copy whose compat/ohos_compat.h (forced into every C unit) has a line added: every C unit and
      ohos file differs, no assembly and no export file (each tree's own compat folder);
  (g) ksa327680, against a copy whose build_ohos.py GFX_S lacks its last file: exactly that file, reported as removed
      (each tree's own GFX_S);
  (v) ksa327680, copy against copy, both with an `#ifdef UNSEEN` line added to input.c, hle_nvn.c, the first RUNTIME_S
      file (staged) and that ohos file, the second copy's build_ohos.py ksa327680 vdef also with -DUNSEEN=1: exactly
      those four files differ, for both backends, and no export file (each tree's own vdef, in every group that uses it);
  (x) ksa327680, the same with game_patches_ksa.c (staged) and tools/export_text.c, the flag in the second copy's
      prepare_guest.sh ksa327680 DEFS: exactly the two export files differ, and game_patches_ksa.c compiled as a runtime
      unit stays identical (each tree's own DEFS);
  (r) the reading: variants of --rev's build_ohos.py and prepare_guest.sh, each with one change the reading must refuse
      (the kinds listed above as seen), a few reads it must accept, and the unchanged scripts, which it must accept;
  (c0) ksa327680, --cmds of --rev against a copy of itself: no line differs, vk and null;
  (c) ksa327680, --cmds with -DUNSEEN=1 added to the copy's vdef: exactly the lines that carry the vdef differ, and only
      by that flag.
Every control also needs errs=0 and the exit status each expected report has. Exit status 0 when every control passes.
The compiler flags are copied from build_ohos.py (COMMON, WARN, COMPAT, BACKEND_DEF; -g and -W switches do not change the
preprocessed text): keep them in step with it; --cmds shows when they drift."""
import argparse, ast, concurrent.futures as cf, difflib, io, os, re, shutil, subprocess, sys, tarfile, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MN = HERE.parents[1]
PORT = MN.parent
sys.path.insert(0, str(MN))
from ohos_env import UPSTREAM, SDK   # noqa: E402

# sw5196608 is reserved (4.5 item 1): it compares once both trees' build_ohos.py and prepare_guest.sh name it.
VERSIONS = ("oot131072", "mkw917504", "ksa327680", "sw5196608")
ap = argparse.ArgumentParser()
ap.add_argument("--rev", default="HEAD")
ap.add_argument("--version", default="oot131072", choices=VERSIONS)
ap.add_argument("--cmds", action="store_true", help="the default (kept so older command lines still work)")
ap.add_argument("--no-cmds", action="store_true", help="do not compare both trees' build_ohos.py --print-cmds (4.5 item 8)")
ap.add_argument("--selftest", action="store_true", help="the reverse controls (4.5 item 7) instead of one comparison")
ap.add_argument("--keep", action="store_true")
a = ap.parse_args()
REF = UPSTREAM / "games" / "totk"
CC = SDK / "llvm" / "bin" / "clang.exe"
SYSROOT = SDK / "sysroot"
STAGE_DIRS = ("runtime", "third_party/d2r_gfx", "android/gfx", "android/compat", "android/libtotk.map")
GPUS = ("vk", "null")
UNSEEN = "OOT_SAME_SELFTEST_UNSEEN"   # --selftest: a macro no file and no flag defines (checked before each use)
# resolved: build_ohos.py prints its own root resolved (Path(__file__).resolve()), and --cmds maps roots by their text
work = Path(tempfile.mkdtemp(prefix="oot_same_")).resolve()


class Refused(SystemExit):
    """A script this tool cannot read safely: stops the run (the reading fails closed), or is expected by --selftest (r)."""


class Computed:
    """A value in build_ohos.py's tables that is not a literal (a name, a call, an unpacking): it is only known by running
    the script, so whatever needs it stops instead of guessing."""
    def __init__(self, node): self.src = ast.unparse(node)[:120]
    def __repr__(self): return f"<not a literal: {self.src}>"


def literal(n):
    """The value of a literal node of build_ohos.py's tables (dict(...) calls, dicts, lists, tuples, constants); a Computed
    for anything else, a ** or * unpacking included."""
    if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id == "dict" and not n.args \
            and all(k.arg is not None for k in n.keywords):
        return {k.arg: literal(k.value) for k in n.keywords}
    if isinstance(n, ast.Dict) and all(k is not None for k in n.keys):
        return {literal(k): literal(v) for k, v in zip(n.keys, n.values)}
    if isinstance(n, (ast.List, ast.Tuple)) and not any(isinstance(e, ast.Starred) for e in n.elts):
        return [literal(e) for e in n.elts]
    return n.value if isinstance(n, ast.Constant) else Computed(n)


def str_list(v):
    return isinstance(v, list) and all(isinstance(s, str) for s in v)


# methods that change a list, dict or set in place
MUTATORS = {"append", "extend", "insert", "remove", "pop", "popitem", "clear", "update", "setdefault", "sort", "reverse",
            "add", "discard", "__setitem__", "__delitem__", "__iadd__"}
DYNAMIC = {"exec", "eval", "globals", "vars", "locals", "setattr", "delattr", "__import__"}
# calls whose result can hold parts of their arguments: copies (a shallow copy shares the inner lists) and the builtins
# that hand back elements or iterate them (copy: copy.copy, or `from copy import copy`)
SHARING = {"dict", "list", "tuple", "set", "frozenset", "sorted", "reversed", "iter", "next", "filter", "enumerate", "zip",
           "min", "max", "copy"}


def roots(n):
    """The names an expression's value can hold a part of: GAMES for GAMES["x"]["vdef"], GAMES["x"].get("backend", []),
    GAMES.copy(), dict(GAMES), copy.copy(GAMES), {**GAMES}, [GAMES], [g for g in GAMES.values()] or `x or GAMES`;
    nothing for a new value (a sum, a string method's result, a call of another function). An element unpacked into a
    display ([*x]) is not followed: build_ohos.py builds COMMON from *VDEF (strings), and following it would make every
    list of flags a part of GAMES (module docstring: --cmds sees what this misses)."""
    if isinstance(n, (ast.Subscript, ast.Attribute, ast.Starred)): return roots(n.value)
    if isinstance(n, ast.Call):
        args = [*n.args, *(k.value for k in n.keywords)]
        if isinstance(n.func, ast.Attribute):   # a method's result (x.get(), x.values(), x.copy()); copy.copy(x) holds x too
            return roots(n.func.value) | (set().union(*map(roots, args)) if n.func.attr in SHARING else set())
        return set().union(*map(roots, args)) if isinstance(n.func, ast.Name) and n.func.id in SHARING else set()
    if isinstance(n, ast.BoolOp): return set().union(*map(roots, n.values))
    if isinstance(n, ast.IfExp): return roots(n.body) | roots(n.orelse)
    if isinstance(n, ast.NamedExpr): return roots(n.value)
    if isinstance(n, (ast.List, ast.Tuple, ast.Set)): return set().union(*(roots(e) for e in n.elts if not isinstance(e, ast.Starred)))
    if isinstance(n, ast.Dict): return set().union(*map(roots, n.values))   # {**x} holds x's values
    if isinstance(n, (ast.ListComp, ast.SetComp, ast.GeneratorExp)): return roots(n.elt)
    if isinstance(n, ast.DictComp): return roots(n.key) | roots(n.value)
    return {n.id} if isinstance(n, ast.Name) else set()


def changes(mod: ast.Module, name: str, top: ast.Assign):
    """The places where build_ohos.py could change the table `name` after its top-level assignment `top` (4.5 item 2:
    oot_same.py reads the literal, the build runs the script): a rebinding, an assignment, deletion or += into it or into
    a name that may hold a part of it (roots()), a mutating method of either called or taken as a value, getattr on
    either, handing either to one of the script's own functions, and exec/eval/globals anywhere. Names that may hold a
    part are followed through =, :=, for, with and comprehensions, to a fixed point."""
    binds = []   # (value, target, a loop variable)
    for n in ast.walk(mod):
        if n is top: continue
        if isinstance(n, ast.Assign): binds += [(n.value, t, False) for t in n.targets]
        elif isinstance(n, (ast.AnnAssign, ast.NamedExpr)) and n.value is not None: binds.append((n.value, n.target, False))
        elif isinstance(n, (ast.For, ast.AsyncFor, ast.comprehension)): binds.append((n.iter, n.target, True))   # loop variables
        elif isinstance(n, ast.withitem) and n.optional_vars is not None: binds.append((n.context_expr, n.optional_vars, False))

    def bound(loops):
        tracked, grew = {name}, True
        while grew:
            grew = False
            for value, target, loop in binds:
                if (loops or not loop) and roots(value) & tracked:
                    for t in ast.walk(target):
                        if isinstance(t, ast.Name) and t.id not in tracked: tracked.add(t.id); grew = True
        return tracked
    # every name that can hold a part of the table, for the in-place changes; without the loop variables (each holds one
    # element, often a string, and the names are reused for other loops) for the hand-over to the script's functions
    tracked, held = bound(True), bound(False)
    own = {n.name for n in ast.walk(mod) if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef))}
    called = {id(n.func) for n in ast.walk(mod) if isinstance(n, ast.Call)}
    out = []
    for n in ast.walk(mod):
        hit = False
        if isinstance(n, (ast.Global, ast.Nonlocal)): hit = name in n.names
        elif isinstance(n, ast.Name) and n.id == name and isinstance(n.ctx, (ast.Store, ast.Del)): hit = n is not top.targets[0]
        elif isinstance(n, (ast.Subscript, ast.Attribute)) and isinstance(n.ctx, (ast.Store, ast.Del)): hit = bool(roots(n) & tracked)
        elif isinstance(n, ast.Attribute) and n.attr in MUTATORS and id(n) not in called:
            hit = bool(roots(n.value) & tracked)   # f = x.append; map(x.append, ...): the method runs later, unseen
        elif isinstance(n, ast.AugAssign): hit = bool(roots(n.target) & tracked)
        elif isinstance(n, ast.Call):
            f = n.func
            if isinstance(f, ast.Attribute) and f.attr in MUTATORS: hit = bool(roots(f.value) & tracked)
            elif isinstance(f, ast.Name) and f.id in DYNAMIC: hit = True
            elif isinstance(f, ast.Name) and f.id == "getattr": hit = bool(n.args and roots(n.args[0]) & tracked)
            elif isinstance(f, ast.Name) and f.id in own:
                hit = any(roots(x) & held for x in [*n.args, *(k.value for k in n.keywords)])
        if hit: out.append(f"build_ohos.py:{n.lineno}: {ast.unparse(n)[:120]}")
    return sorted(set(out))


class Tree:
    """One side: root is the folder holding native-harmonyos/ (the project root, or --rev's archive)."""
    def __init__(self, label: str, root: Path):
        self.label, self.root, self.mn = label, root, root / "native-harmonyos"
        mod = ast.parse((self.mn / "build_ohos.py").read_text(encoding="utf-8"))
        self.games = self.table(mod, "GAMES")
        if not isinstance(self.games, dict): self.fail(f"build_ohos.py GAMES is not a literal table: {self.games!r}")
        self.gfx_s = self.table(mod, "GFX_S")
        if not str_list(self.gfx_s): self.fail(f"build_ohos.py GFX_S is not a literal list of strings: {self.gfx_s!r}")
        self.prep = (self.mn / "prepare_guest.sh").read_text(encoding="utf-8").replace("\r\n", "\n")

    def fail(self, why: str):
        raise Refused(f"{self.label}: {why}")

    def table(self, mod: ast.Module, name: str):
        """The literal value of build_ohos.py's top-level `name = ...`, read without running the script (it stages and
        compiles when run); stops when there is not exactly one such assignment or a later statement changes it."""
        tops = [s for s in mod.body if isinstance(s, ast.Assign) and any(isinstance(t, ast.Name) and t.id == name for t in s.targets)]
        if len(tops) != 1 or len(tops[0].targets) != 1:
            self.fail(f"build_ohos.py needs exactly one top-level `{name} = ...` with one target, found {len(tops)}")
        bad = changes(mod, name, tops[0])
        if bad: self.fail(f"build_ohos.py may change {name} after assigning it; oot_same.py reads the literal:\n  " + "\n  ".join(bad))
        return literal(tops[0].value)

    def game(self, ver: str):
        g = self.games.get(ver)
        if not isinstance(g, dict) or not str_list(g.get("vdef")):
            self.fail(f"build_ohos.py GAMES has no literal vdef for {ver}: {g!r}")
        if "backend" in g and not str_list(g["backend"]):
            self.fail(f"build_ohos.py GAMES[{ver!r}]['backend'] is not a literal list of strings: {g['backend']!r}")
        return g

    def export(self, ver: str, src_root: Path):
        """prepare_guest.sh's export build of ver (the case at prepare_guest.sh:27-44; :56 stages the container's runtime
        as /tmp/rt, the reference runtime/ with overlay/runtime on top, which is src_root/runtime here; :57 the gcc line):
        (the gcc flags with $DEFS expanded, the game-patch file, export_text.c). $P is the project root, $T games/totk.
        Fails closed (module docstring): anything that could change DEFS, PATCHES or the gcc flags unseen stops the run."""
        code = "\n".join(l for l in self.prep.split("\n") if not l.lstrip().startswith("#"))
        # the script runs under Git Bash's sh, a bash: DEFS+=, ${DEFS:=...}, read, export, eval all exist there
        if re.search(r"(?<![\w$./-])(eval|source)(?![\w./-])|(?:^|[;&|(])[ \t]*\.[ \t]+\S", code, re.M):
            self.fail("prepare_guest.sh: eval, source or `.` (values this tool cannot read)")
        cases = list(re.finditer(r'^\s*case "\$VER" in[ \t]*$(.*?)^\s*esac\b', code, re.M | re.S))
        if len(cases) != 1: self.fail(f'prepare_guest.sh: expected one `case "$VER" in ... esac`, found {len(cases)}')
        case = cases[0]
        if re.search(r";;?&", case.group(1)): self.fail("prepare_guest.sh: ;& or ;;& in the version case (an arm that runs on)")
        arm = None
        for m in re.finditer(r"^\s*([^\s()]+)\)(.*?);;", case.group(1), re.M | re.S):
            if ver in m.group(1).split("|"):
                if arm: self.fail(f"prepare_guest.sh has more than one case arm for {ver}")
                arm = m
            elif arm is None and re.search(r"[*?\[]", m.group(1)):   # the shell takes the first arm that matches
                self.fail(f"prepare_guest.sh: the arm `{m.group(1)})` comes before {ver}'s and could match it")
        if arm is None: self.fail(f"prepare_guest.sh has no case arm for {ver}")
        lo, hi = case.start(1) + arm.start(2), case.start(1) + arm.end(2)
        found = {}
        for var, value in (("DEFS", r'="[^"]*"'), ("PATCHES", r"=[^;\s]+")):
            mine = []
            for m in re.finditer(r"(?<!\w)%s(?!\w)" % var, code):
                p, e = m.start(), m.end()
                if code[p - 1:p] == "$" and code[p - 2:p - 1] != "\\": continue   # $DEFS, expanded
                if code[p - 2:p] == "${" and code[e:e + 1] == "}" and code[p - 3:p - 2] != "\\": continue   # ${DEFS}
                if lo <= p < hi: mine.append(m)
                elif not case.start() <= p < case.end():   # (in another version's arm it does not run for ver)
                    self.fail(f"prepare_guest.sh names {var} outside the version case, where it may only be expanded "
                              f"($VAR, ${{VAR}}): {code[max(0, p - 40):e + 40]!r}")
            if len(mine) != 1: self.fail(f"prepare_guest.sh {ver}: {var} is named {len(mine)} times in the case arm, expected one {var}=")
            p, v = mine[0].start(), re.match(value, code[mine[0].end():])
            if not v or (p and code[p - 1] not in " \t\n;"):
                self.fail(f"prepare_guest.sh {ver}: {var} in the case arm is not a plain {var}{value}: {code[p:p + 80]!r}")
            found[var] = v.group(0)[1:]
        defs, patches = found["DEFS"], found["PATCHES"]
        gccs = [l.split() for l in code.split("\n") if re.match(r"\s*gcc\s", l)]
        if len(gccs) != 1: self.fail(f"prepare_guest.sh: expected one gcc line, found {len(gccs)}")
        toks = gccs[0]
        if toks.count("$PATCHES") != 1 or toks.count("$DEFS") != 1:
            self.fail(f"prepare_guest.sh: the gcc line must use $PATCHES and $DEFS once each: {' '.join(toks)}")
        i = toks.index("$PATCHES")
        if i + 1 >= len(toks): self.fail("prepare_guest.sh: the gcc line has no source after $PATCHES")
        if toks.index("$DEFS") > i: self.fail("prepare_guest.sh: $DEFS after the sources on the gcc line")
        tail, j = toks[i + 2:], 0
        while j < len(tail):   # after the sources only the output and the libraries (gcc applies later options too)
            if tail[j] == "-o" and j + 1 < len(tail): j += 2
            elif re.fullmatch(r"-l[\w.+-]+", tail[j]): j += 1
            else: self.fail(f"prepare_guest.sh: {tail[j]!r} after the sources on the gcc line (only -o <file> and -l<lib>)")

        def place(s):
            rest = s.replace("\\$P", "").replace("/tmp/rt", "").replace("\\$T", "")
            if "$" in rest or "/tmp/" in rest: self.fail(f"prepare_guest.sh {ver}: cannot place {s}")
            return s.replace("\\$P", self.root.as_posix()).replace("/tmp/rt", (src_root / "runtime").as_posix()).replace("\\$T", REF.as_posix())
        flags = []
        for tok in toks[1:i]:
            flags += [place(d) for d in defs.strip('"').split()] if tok == "$DEFS" else [place(tok)]
        return flags, Path(place(patches)), Path(place(toks[i + 1]))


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


def prefix_maps(*pairs):
    m = []
    for p, name in pairs:
        for v in {str(p), p.as_posix()}: m += ["-ffile-prefix-map=%s=%s" % (v, name), "-fmacro-prefix-map=%s=%s" % (v, name)]
    return m


def flags(t: Tree, src_root: Path, kind: str, gpu: str, vdef):
    out = src_root.parent
    common = ["--target=aarch64-linux-ohos", "--sysroot=" + str(SYSROOT), "-O2", "-fPIC", "-fno-emulated-tls", "-Dmain=totk_host_main",
              "-fno-omit-frame-pointer", "-D_GNU_SOURCE", "-DTOTK_DEV_BUILD=1", "-DTOTK_OHOS=1", *vdef,
              "-I" + str(out), "-I" + str(src_root / "runtime"), "-I" + str(src_root / "third_party/d2r_gfx/gfx/nvn"),
              "-I" + str(src_root / "third_party/d2r_gfx/gfx/nvn/include"), "-DTOTK_PSO_COLLECT_DEFAULT=0", "-I" + str(t.mn / "compat"),
              "-I" + str(PORT / "artifacts/native-opus/source/opus-1.6.1/include"), "-I" + str(PORT / "artifacts/native-vpx/ohos/include"),
              "-I" + str(PORT / "artifacts/native-dav1d/ohos/include"), "-I" + str(t.mn / "ohos" / "shaders"), *(["-DTOTK_ANDROID_APP"] if gpu == "vk" else [])]
    warn = ["-include", str(t.mn / "compat" / "ohos_compat.h"), "-std=gnu11"]
    compat = ["-I" + str(src_root / "android/compat/include"), "-include", str(src_root / "android/compat/include/darwin_compat.h"),
              "-I" + str(src_root / "third_party/d2r_gfx/host")]
    backend = ['-DGPU_LOG_PREFIX="[nvn-vk] "', "-DGPU_VK"] if gpu == "vk" else []
    maps = prefix_maps((src_root, "SRC"), (out, "OUT"), (t.mn, "MN"))
    if kind == "asm":   # build_ohos.py:152,154: COMMON only; -x before the file, as the driver does for .S
        return ["-x", "assembler-with-cpp"] + common + maps
    return (warn + common if kind == "runtime" else warn + common + compat + backend) + maps


def makefile() -> str:
    return (REF / "android" / "Makefile").read_text(encoding="utf-8").replace("\\\n", " ")


def makefile_runtime_s(mk: str):
    return re.search(r"^RUNTIME_S :=(.*)$", mk, re.M).group(1).split()   # build_ohos.py mk_list("RUNTIME_S")


def units(root: Path, extra_vk, gfx_s):
    """(file, kind, backends) of what build_ohos.py compiles: runtime/ (all of it here, the extra files compare the same,
    but the APP=1 Android frontend, build_ohos.py:107), every .c of gfx/nvn and gfx/tex but fps_overlay.c and
    totk_sysload.c, of android/gfx the Makefile's vk list plus the version's GAMES backend files (build_ohos.py:120,
    vk_sparse.c for mkw917504) for vk, nvn_null.c for null, nvn_stubs.c for both; and the assembly, the Makefile's
    RUNTIME_S (build_ohos.py:117) and the tree's GFX_S (build_ohos.py:127), for both."""
    mk = makefile()
    block = re.search(r"ifeq \(\$\(GPU\),vk\)(.*?)else ifeq", mk, re.S).group(1)
    vk = {t.replace("$(TOTK)/", "") for t in block.split() if t.endswith(".c")} | set(extra_vk)
    app = set(re.search(r"\$\(if \$\(filter 1,\$\(APP\)\),([^,]*),", mk).group(1).split())   # frontend_android.c, companion_jni.c, ...
    runtime_s = makefile_runtime_s(mk)
    out = [(p.relative_to(root).as_posix(), "runtime", GPUS) for p in sorted((root / "runtime").glob("*.c"))
           if p.relative_to(root).as_posix() not in app]
    for d in ("third_party/d2r_gfx/gfx/nvn", "third_party/d2r_gfx/gfx/tex"):
        out += [(p.relative_to(root).as_posix(), "gfx", GPUS) for p in sorted((root / d).glob("*.c"))
                if p.name not in ("fps_overlay.c", "totk_sysload.c")]
    for p in sorted((root / "android/gfx").glob("*.c")):
        r = p.relative_to(root).as_posix()
        g = tuple(x for x, on in (("vk", r in vk or p.name == "nvn_stubs.c"), ("null", p.name in ("nvn_null.c", "nvn_stubs.c"))) if on)
        if g: out.append((r, "gfx", g))
    out += [(r, "asm", GPUS) for r in runtime_s + list(gfx_s)]
    missing = sorted(r for r in [*extra_vk, *runtime_s, *gfx_s] if not (root / r).is_file())
    if missing: sys.exit(f"build_ohos.py's backend or assembly files missing from the staged tree {root}: {missing}")
    return out


def fold(text: bytes) -> bytes:
    """LF line endings (clang on Windows writes those of the main file, CRLF when it has none), and each run of blank lines
    as one empty line: -P keeps some of the blank lines a removed directive leaves (4.5 item 5)."""
    out, blank = [], False
    for line in text.replace(b"\r\n", b"\n").split(b"\n"):
        if line.strip(): out.append(line); blank = False
        elif not blank: out.append(b""); blank = True
    return b"\n".join(out)


def pre(fl, path: Path):
    r = subprocess.run([str(CC), *fl, "-E", "-P", str(path)], capture_output=True)
    return r.returncode, fold(r.stdout), r.stderr


def empty_for(wdir: Path, path: Path, tag: str) -> Path:
    """An empty .c in the unit's folder when that folder is a staged copy (as before); a scratch folder otherwise, so the
    working tree is never written."""
    d = path.parent if wdir in path.parents else wdir / "empty" / tag
    d.mkdir(parents=True, exist_ok=True)
    (d / "__empty__.c").write_bytes(b"\n")
    return d / "__empty__.c"


def run(old: Tree, new: Tree, ver: str, wdir: Path, mutate=None, both=False):
    """One comparison of old and new for ver in wdir. mutate(src) changes new's staged copy first, and with both old's
    too (--selftest); it returns what it did. Returns {diffs: {(unit, backend): {kind, rcs, added, text}}, errs: {...},
    new_ok: [...], same: {group: count}, same_keys: {(unit, backend)}, group: {(unit, backend): group}, did}."""
    ga, gb = old.game(ver), new.game(ver)
    A, B = wdir / "a" / "src", wdir / "b" / "src"
    stage(old.mn / "overlay", A)
    stage(new.mn / "overlay", B)
    if mutate and both: mutate(A)
    did = mutate(B) if mutate else None
    # tasks: (key, group) -> {"a": (flags, path), "b": (flags, path)}; a side missing means the unit is only in the other
    tasks = {}
    for side, t, root, g in (("a", old, A, ga), ("b", new, B, gb)):
        for rel, kind, gpus in units(root, g.get("backend") or [], t.gfx_s):
            for gpu in gpus:
                tasks.setdefault(((rel, gpu), "asm" if kind == "asm" else "unit"), {})[side] = (flags(t, root, kind, gpu, g["vdef"]), root / rel)
        # the frontend (native-harmonyos/ohos/*.c, frontend_* for vk only): WARN + COMMON + the sysroot's include folder
        home = t.mn / "ohos"
        for p in sorted(home.glob("*.c")):
            for gpu in (("vk",) if p.name.startswith("frontend_") else GPUS):
                fl = prefix_maps((home, "OHOS")) + flags(t, root, "runtime", gpu, g["vdef"]) + ["-I" + str(SYSROOT / "usr" / "include")]
                tasks.setdefault((("native-harmonyos/ohos/" + p.name, gpu), "ohos"), {})[side] = (fl, p)
        # the export: x86-64 like the container's gcc; the same names for the paths as above
        gflags, patches, export_c = t.export(ver, root)
        fl = ["--target=x86_64-linux-ohos", "--sysroot=" + str(SYSROOT), *gflags] + prefix_maps((root, "SRC"), (t.mn, "MN"))
        for p in (patches, export_c):
            rel = p.relative_to(root).as_posix() if root in p.parents else p.relative_to(t.root).as_posix()
            tasks.setdefault(((rel, "export"), "export"), {})[side] = (fl, p)
    jobs = []
    for (key, group), sides in tasks.items():
        for side, (fl, p) in sides.items():
            jobs.append((key, group, side, fl, p))
            if len(sides) == 1: jobs.append((key, group, side + "-empty", fl, empty_for(wdir, p, side + "-" + group)))
    with cf.ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) - 2)) as ex:
        res = dict(zip([(j[0], j[1], j[2]) for j in jobs], ex.map(lambda j: pre(j[3], j[4]), jobs)))
    (wdir / "diff").mkdir(exist_ok=True)
    r = dict(diffs={}, errs={}, new_ok=[], same={"unit": 0, "asm": 0, "ohos": 0, "export": 0}, same_keys=set(), group={}, did=did)
    for (key, group), sides in sorted(tasks.items()):
        rel, gpu = key
        r["group"][key] = group
        label = f"{rel} [{gpu}]"
        if len(sides) == 1:   # only in one tree: must give what an empty file gives
            side = next(iter(sides))
            rc, o, e = res[(key, group, side)]
            empty = res[(key, group, side + "-empty")][1]
            if rc or o != empty:
                kind = "new" if side == "b" else "removed"
                what = "new file adds" if side == "b" else "removed file dropped"
                r["diffs"][key] = dict(kind=kind, rcs=(rc,), added=len(o) - len(empty),
                                       text=f"{label}: {what} {len(o) - len(empty)} bytes for {ver} (exit {rc})")
            elif side == "b": r["new_ok"].append(label)
            continue
        ra, oa, ea = res[(key, group, "a")]
        rb, ob, eb = res[(key, group, "b")]
        if (ra != 0) != (rb != 0) or oa != ob:
            name = rel.replace("/", "_") + f".{gpu}.diff"
            text = "".join(difflib.unified_diff(oa.decode(errors="replace").splitlines(True), ob.decode(errors="replace").splitlines(True), "rev", "worktree", n=2))
            if ra: text += "\n--- rev stderr\n" + ea.decode(errors="replace")
            if rb: text += "\n--- worktree stderr\n" + eb.decode(errors="replace")
            (wdir / "diff" / name).write_text(text, encoding="utf-8")
            r["diffs"][key] = dict(kind="differs", rcs=(ra, rb), added=len(ob) - len(oa),
                                   text=f"{label}: differs (exit {ra} / {rb}; {wdir / 'diff' / name})")
        elif ra:   # the same, but failing in both trees: a failure all the same (item 6)
            first = next((l for l in ea.decode(errors="replace").splitlines() if "error" in l), "exit %d" % ra)
            r["errs"][key] = f"{label}: fails to preprocess in both trees: {first[:300]}"
        else:
            r["same"][group] += 1
            r["same_keys"].add(key)
    return r


def report(ver, r, against):
    for k in sorted(r["diffs"]): print("DIFF", r["diffs"][k]["text"])
    for k in sorted(r["errs"]): print("ERR", r["errs"][k])
    for n in sorted(r["new_ok"]): print(f"NEW (adds nothing for {ver})", n)
    s = r["same"]
    print(f"{ver}: native-harmonyos/ohos: {s['ohos']} files x backends identical after preprocessing")
    print(f"{ver}: export (prepare_guest.sh): {s['export']} files identical after preprocessing")
    print(f"{ver}: assembly (RUNTIME_S, GFX_S): {s['asm']} files x backends identical after preprocessing")
    print(f"{ver}: {s['unit']} compile units x backends identical after preprocessing, {len(r['new_ok'])} new ones adding nothing, "
          f"{len(r['diffs'])} different, errs={len(r['errs'])} (failing to preprocess); {against}")


# ---- --cmds: build_ohos.py --print-cmds of both trees (4.5 item 8) ----
def print_cmds(root: Path, ver: str, gpu: str, out: Path):
    """root's own build_ohos.py --print-cmds for ver and gpu, staging into the new folder out: (exit status, the command
    lines with out and root replaced by <OUT> and <ROOT>, stderr). Both trees get this machine's upstream checkout and SDK
    (ohos_env), so only what the trees themselves do can differ."""
    if out.exists(): sys.exit(f"--cmds: {out} already exists; every run needs a new --out")
    env = dict(os.environ, TOTK_UPSTREAM=str(UPSTREAM), TOTK_OHOS_SDK=str(SDK))
    r = subprocess.run([sys.executable, "-B", str(root / "native-harmonyos" / "build_ohos.py"), "--print-cmds", "--version", ver,
                        "--gpu", gpu, "--out", str(out)], capture_output=True, text=True, errors="replace", env=env, cwd=str(root))
    text = r.stdout
    for p, name in ((out, "<OUT>"), (root.resolve(), "<ROOT>")):   # the longer, more specific folder first
        for v in sorted({str(p), p.as_posix()}, key=len, reverse=True): text = text.replace(v, name)
    return r.returncode, text.splitlines(), r.stderr


def cmds(root_a: Path, root_b: Path, ver: str, wdir: Path):
    """Both trees' command lists for ver, vk and null, compared line by line: {gpu: {rcs, a, b, changed, diff, err}}."""
    (wdir / "diff").mkdir(parents=True, exist_ok=True)
    res = {}
    for gpu in GPUS:
        (rca, la, ea), (rcb, lb, eb) = (print_cmds(root, ver, gpu, wdir / f"cmds-{tag}-{gpu}") for tag, root in (("a", root_a), ("b", root_b)))
        ops = difflib.SequenceMatcher(None, la, lb, autojunk=False).get_opcodes()
        changed = sum(max(i2 - i1, j2 - j1) for tag, i1, i2, j1, j2 in ops if tag != "equal")
        path = wdir / "diff" / f"cmds-{ver}-{gpu}.diff"
        diff = list(difflib.unified_diff(la, lb, "rev", "worktree", n=0, lineterm=""))
        if diff: path.write_text("\n".join(diff) + "\n", encoding="utf-8")
        err = "\n".join(x.strip()[-600:] for x in (ea, eb) if x.strip())
        res[gpu] = dict(rcs=(rca, rcb), a=la, b=lb, changed=changed, diff=diff, path=path, err=err)
    return res


def report_cmds(ver, res, label_a, label_b) -> bool:
    bad = False
    for gpu, c in res.items():
        if c["rcs"] != (0, 0) or not c["a"] or not c["b"]:
            print("ERR", f"cmds {ver} [{gpu}]: build_ohos.py --print-cmds exit {c['rcs'][0]} ({label_a}) / {c['rcs'][1]} ({label_b}), "
                  f"{len(c['a'])} / {len(c['b'])} lines (a --rev before dd57ec2 has no --print-cmds: --no-cmds): {c['err'][-600:]}")
            bad = True
            continue
        if c["changed"]:
            bad = True
            print("CMDS DIFF", f"{ver} [{gpu}]: {c['changed']} lines differ ({c['path']})")
            for l in [l for l in c["diff"] if l[:1] in "+-" and l[:3] not in ("+++", "---")][:4]: print("   ", l[:300])
        print(f"{ver}: build_ohos.py --print-cmds [{gpu}]: {len(c['a'])} command lines from {label_a}, {len(c['b'])} from "
              f"{label_b}, {c['changed']} differ")
    return bad


# ---- --selftest (4.5 item 7) ----
def code_of(line: bytes) -> bytes:
    """A directive line without its comment, where a macro name in the text would not count."""
    return line.split(b"/*")[0].split(b"//")[0]


def unseen_nowhere(t: Tree, versions):
    """UNSEEN must really be undefined in --rev's tree: in the reference files it stages, its overlay, compat, ohos,
    tools/export_text.c, the versions' vdef flags and prepare_guest.sh. The controls then put it only where they say."""
    files = [p for rel in STAGE_DIRS for p in ([REF / rel] if (REF / rel).is_file() else (REF / rel).rglob("*"))]
    files += [p for d in ("overlay", "compat", "ohos") for p in (t.mn / d).rglob("*")] + [t.mn / "tools" / "export_text.c"]
    hits = [str(p) for p in files if p.is_file() and UNSEEN.encode() in p.read_bytes()]
    hits += [f"{v} vdef {f}" for v in versions for f in t.game(v)["vdef"] if UNSEEN in f] + (["prepare_guest.sh"] if UNSEEN in t.prep else [])
    if hits: sys.exit(f"selftest: {UNSEEN} is not unseen: {hits[:5]}")


def swap_gate(rel: str, macro: str):
    """A mutation: the first `macro` in the condition of an #if/#ifdef/#ifndef/#elif line of rel becomes UNSEEN."""
    def mutate(src: Path):
        p = src / rel
        lines = p.read_bytes().split(b"\n")
        name = re.compile(rb"\b%s\b" % macro.encode())
        i = next((i for i, l in enumerate(lines) if re.match(rb"\s*#\s*(if|ifdef|ifndef|elif)\b", l) and name.search(code_of(l))), None)
        if i is None: sys.exit(f"selftest: {rel} has no #if line testing {macro}")
        code = code_of(lines[i])
        lines[i] = name.sub(UNSEEN.encode(), code, count=1) + lines[i][len(code):]
        p.write_bytes(b"\n".join(lines))
        return f"{rel}:{i + 1} {macro} -> {UNSEEN}"
    return mutate


UNGATED = "runtime/oot_same_selftest_ungated.c"


def add_ungated(src: Path):
    """A mutation: a runtime file that compiles into every version."""
    (src / UNGATED).write_text("/* oot_same.py --selftest (b): a runtime file with no gate */\n"
                               "int oot_same_selftest_ungated(void) { return 1; }\n", encoding="utf-8")
    return f"{UNGATED} added"


def appended(data: bytes, rel: str, guarded: bool) -> bytes:
    """data with a line that shows in rel's preprocessed text (an assembler directive in a .S); with guarded only when
    UNSEEN is defined."""
    line = b".set oot_same_selftest, 1\n" if rel.endswith(".S") else b"int oot_same_selftest;\n"
    if guarded: line = b"#ifdef %s\n%s#endif\n" % (UNSEEN.encode(), line)
    return data + (b"" if data.endswith(b"\n") else b"\n") + line


def append_to(rels, guarded: bool):
    """A mutation: appended() to each of rels in a staged copy."""
    def mutate(src: Path):
        for rel in rels: (src / rel).write_bytes(appended((src / rel).read_bytes(), rel, guarded))
        return f"{'an #ifdef ' + UNSEEN + ' line' if guarded else 'a line'} added to {', '.join(rels)} (staged)"
    return mutate


def tail(guarded: bool):
    """An edit of a copied file: appended()."""
    return lambda data, rel: appended(data, rel, guarded)


def once(old: bytes, new: bytes):
    """An edit of a copied file: old, which must be there exactly once, becomes new."""
    def edit(data: bytes, rel: str) -> bytes:
        if data.count(old) != 1: sys.exit(f"selftest: {old!r} is in {rel} {data.count(old)} times, expected once")
        return data.replace(old, new)
    return edit


def copy_tree(old_root: Path, name: str, *edits):
    """A copy of --rev's native-harmonyos/ in the work folder with edits [(path under native-harmonyos/, edit)]: its
    Tree and root."""
    root = work / "trees" / name
    shutil.copytree(old_root / "native-harmonyos", root / "native-harmonyos")
    for rel, edit in edits:
        p = root / "native-harmonyos" / rel
        p.write_bytes(edit(p.read_bytes(), rel))
    return Tree(f"copy {name} ({', '.join(rel for rel, _ in edits) or 'unchanged'})", root), root


def reader_controls(old_root: Path, versions, ver: str):
    """(r): [(variant, what the refusal must say or None when it must be accepted, the refusal or None)]. Each variant
    is --rev's build_ohos.py and prepare_guest.sh with one change, read as a Tree (all versions' vdef and backend, the
    export of every version)."""
    bo0 = (old_root / "native-harmonyos" / "build_ohos.py").read_text(encoding="utf-8")
    pg0 = (old_root / "native-harmonyos" / "prepare_guest.sh").read_text(encoding="utf-8").replace("\r\n", "\n")
    first = Tree("--rev", old_root).game(ver)["vdef"][0]

    def sub(old, new):
        def edit(text):
            if text.count(old) != 1: sys.exit(f"selftest (r): {old!r} is in the script {text.count(old)} times, expected once")
            return text.replace(old, new)
        return edit
    end = lambda stmt: (lambda text: text.rstrip("\n") + "\n" + stmt + "\n")
    after = lambda stmt: sub("\nesac\n", "\nesac\n" + stmt + "\n")
    arm = re.search(r"^[ \t]*%s\)(.*?);;" % re.escape(ver), pg0, re.M | re.S)
    in_arm = lambda stmt: (lambda text: text[:arm.end() - 2] + stmt + " " + text[arm.end() - 2:])
    glob_before = lambda text: text[:arm.start()] + "  k*) V=x ;;\n" + text[arm.start():]
    runs_on = lambda text: (lambda i: text[:i] + ";&" + text[i + 2:])(text.rindex(";;", 0, arm.start()))
    changes_games = "may change GAMES after assigning it"
    build = [
        ("unchanged", None, None),
        ("reads only", end('n = len(GAMES)\nk = sorted(GAMES)\nf0 = GAMES["oot131072"]["vdef"][0]\ny = list(GAME["vdef"]) + ["-DX=1"]\n'
                           'print(n, k, f0, y, *VDEF, *GAME.get("libs", []))'), None),
        ("GAMES[v][vdef].append", end(f'GAMES["{ver}"]["vdef"].append("-DX=1")'), changes_games),
        ("GAME[vdef] += (GAME = GAMES[a.version])", end('GAME["vdef"] += ["-DX=1"]'), changes_games),
        ("VDEF.append (VDEF = GAME[vdef])", end('VDEF.append("-DX=1")'), changes_games),
        ("dict(GAMES[v]) then +=", end('G2 = dict(GAMES[a.version])\nG2["vdef"] += ["-DX=1"]'), changes_games),
        ("{**GAMES[v]} then append", end('G2 = {**GAMES[a.version]}\nG2["vdef"].append("-DX=1")'), changes_games),
        ("GAME.copy() then append", end('G2 = GAME.copy()\nG2["vdef"].append("-DX=1")'), changes_games),
        ("copy.copy(GAME) then append", end('import copy\nG2 = copy.copy(GAME)\nG2["vdef"].append("-DX=1")'), changes_games),
        ("a method taken as a value", end('f = GAME["vdef"].append\nf("-DX=1")'), changes_games),
        ("getattr", end('getattr(GAME["vdef"], "append")("-DX=1")'), changes_games),
        ("map(x.append, ...)", end('any(map(GAME["vdef"].append, ["-DX=1"]))'), changes_games),
        ("held in a display", end('L = [GAME]\nL[0]["vdef"].append("-DX=1")'), changes_games),
        ("held by a comprehension", end('L = [g for g in GAMES.values()]\nL[0]["vdef"].append("-DX=1")'), changes_games),
        ("a for loop", end('for g in GAMES.values(): g["vdef"].append("-DX=1")'), changes_games),
        ("handed to the script's function", end(f'def tweak(t): t["{ver}"]["vdef"].append("-DX=1")\ntweak(GAMES)'), changes_games),
        ("del", end('del GAMES["oot131072"]'), changes_games),
        ("exec", end('exec("pass")'), changes_games),
        ("a second top-level GAMES =", end("GAMES = dict(GAMES)"), "exactly one top-level `GAMES = ...`"),
        ("GFX_S.append", end('GFX_S.append("third_party/x.S")'), "may change GFX_S after assigning it"),
        ("a vdef with a * unpacking", sub(f'vdef=["{first}",', f'vdef=[*["{first}"],'), f"has no literal vdef for {ver}"),
        ("a computed backend", sub("backend=[", "backend=EXTRA + ["), "['backend'] is not a literal list of strings"),
    ]
    prep = [
        ("unchanged", None, None),
        ("DEFS+= in the arm", in_arm('; DEFS+=" -DX=1"'), "DEFS is named 2 times in the case arm"),
        ("a second DEFS= in the arm", in_arm('; DEFS="-DX=1"'), "DEFS is named 2 times in the case arm"),
        ("PATCHES+= in the arm", in_arm("; PATCHES+=x"), "PATCHES is named 2 times in the case arm"),
        ("DEFS+= after esac", after('DEFS+=" -DX=1"'), "names DEFS outside the version case"),
        ("DEFS= after esac", after('DEFS="$DEFS -DX=1"'), "names DEFS outside the version case"),
        ("PATCHES= after esac", after("PATCHES=/tmp/rt/x.c"), "names PATCHES outside the version case"),
        ("export DEFS", after("export DEFS"), "names DEFS outside the version case"),
        ("read DEFS", after("read -r DEFS < /dev/null || :"), "names DEFS outside the version case"),
        ("${PATCHES:=...}", after(': "${PATCHES:=/tmp/rt/x.c}"'), "names PATCHES outside the version case"),
        ("eval", after("eval 'DE''FS=-DX=1'"), "eval, source or `.`"),
        ("source", after("source ./defs.sh"), "eval, source or `.`"),
        (". file", after(". ./defs.sh"), "eval, source or `.`"),
        ("the arm before runs on (;&)", runs_on, ";& or ;;&"),
        ("a glob arm before", glob_before, "could match it"),
        ("-DX=1 after the sources", sub("-o /tmp/b/export_text -lm", "-o /tmp/b/export_text -lm -DX=1"), "after the sources on the gcc line"),
    ]
    out = []
    for script, base, variants in (("build_ohos.py", bo0, build), ("prepare_guest.sh", pg0, prep)):
        for name, edit, must in variants:
            root = work / "reader" / f"{len(out):02d}"
            (root / "native-harmonyos").mkdir(parents=True)
            texts = {"build_ohos.py": bo0, "prepare_guest.sh": pg0}
            if edit: texts[script] = edit(base)
            for fn, text in texts.items(): (root / "native-harmonyos" / fn).write_text(text, encoding="utf-8", newline="\n")
            try:
                t = Tree(f"(r) {script}: {name}", root)
                for v in versions: t.game(v); t.export(v, root / "src")
                got = None
            except Refused as e:
                got = str(e.code)
            out.append((f"{script}: {name}", must, got))
    return out


def selftest(OLD: Tree, old_root: Path) -> bool:
    """True when a control fails (module docstring)."""
    three, ksa = ("oot131072", "mkw917504", "ksa327680"), "ksa327680"
    unseen_nowhere(OLD, three)
    input_c, hle_nvn = "runtime/input.c", "third_party/d2r_gfx/gfx/nvn/hle_nvn.c"
    runtime_s = makefile_runtime_s(makefile())
    asm = runtime_s[0]
    ohos_c = next(p.name for p in sorted((OLD.mn / "ohos").glob("*.c")) if not p.name.startswith("frontend_"))
    ohos_key = "native-harmonyos/ohos/" + ohos_c
    patches = "runtime/" + OLD.export(ksa, work / "src")[1].name   # staged, as /tmp/rt/<file> (prepare_guest.sh:56)
    export_c = ("native-harmonyos/tools/export_text.c", "export")
    first, flag = OLD.game(ksa)["vdef"][0].encode(), f"-D{UNSEEN}=1".encode()
    vdef_flag = ("build_ohos.py", once(b'"%s"' % first, b'"%s", "%s"' % (first, flag)))
    defs_flag = ("prepare_guest.sh", once(b'DEFS="%s ' % first, b'DEFS="%s %s ' % (first, flag)))
    # what each group must hold, counted from the tree and the Makefile rather than by units() and run()
    counts = dict(ohos=sum(1 if p.name.startswith("frontend_") else len(GPUS) for p in (OLD.mn / "ohos").glob("*.c")),
                  export=2, asm=len(GPUS) * (len(runtime_s) + len(OLD.gfx_s)))
    both = lambda *rels, kind="differs": {(rel, g): kind for rel in rels for g in GPUS}
    every_c = lambda r: {k: "differs" for k, g in r["group"].items() if g in ("unit", "ohos")}
    copy = lambda name, *edits: (lambda: copy_tree(old_root, name, *edits)[0])
    controls = [dict(name="none", ver=v, counts=True, keep=both(input_c, hle_nvn) if v == ksa else {}) for v in three]
    controls += [dict(name="a", ver=ksa, mutate=swap_gate(input_c, "GAME_SDK_OLD"), expect=both(input_c)),
                 dict(name="m", ver=ksa, mutate=swap_gate(hle_nvn, "GAME_MOVIE_HOST"), expect=both(hle_nvn))]
    controls += [dict(name="b", ver=v, mutate=add_ungated, expect=both(UNGATED, kind="new")) for v in three]
    controls += [
        dict(name="s", ver=ksa, mutate=append_to([asm], False), expect=both(asm)),
        dict(name="o", ver=ksa, b=copy("o", (f"ohos/{ohos_c}", tail(False))), expect=both(ohos_key)),
        dict(name="e", ver=ksa, b=copy("e", ("tools/export_text.c", tail(False))), expect={export_c: "differs"}),
        dict(name="k", ver=ksa, b=copy("k", ("compat/ohos_compat.h", tail(False))), expect=every_c),
        dict(name="g", ver=ksa, b=copy("g", ("build_ohos.py", once(b', "%s"]' % OLD.gfx_s[-1].encode(), b"]"))),
             expect=both(OLD.gfx_s[-1], kind="removed")),
        dict(name="v", ver=ksa, a=copy("va", (f"ohos/{ohos_c}", tail(True))), b=copy("vb", (f"ohos/{ohos_c}", tail(True)), vdef_flag),
             mutate=append_to([input_c, hle_nvn, asm], True), both=True, expect=both(input_c, hle_nvn, asm, ohos_key)),
        dict(name="x", ver=ksa, a=copy("xa", ("tools/export_text.c", tail(True))), b=copy("xb", ("tools/export_text.c", tail(True)), defs_flag),
             mutate=append_to([patches], True), both=True, expect={(patches, "export"): "differs", export_c: "differs"}, keep=both(patches)),
    ]
    passed = total = 0
    for c in controls:
        ta, tb = c["a"]() if "a" in c else OLD, c["b"]() if "b" in c else OLD
        r = run(ta, tb, c["ver"], work / f"selftest-{c['name']}-{c['ver']}", c.get("mutate"), c.get("both", False))
        expect = c["expect"](r) if callable(c.get("expect")) else c.get("expect", {})
        keep = c.get("keep", {})
        why = []
        if r["errs"]: why.append(f"errs={len(r['errs'])}")
        extra, missing = sorted(set(r["diffs"]) - set(expect)), sorted(set(expect) - set(r["diffs"]))
        if extra: why.append(f"{len(extra)} unexpected differences")
        if missing: why.append(f"{len(missing)} not reported: " + ", ".join(f"{u} [{g}]" for u, g in missing[:6]))
        if not expect and c["name"] != "none": why.append("nothing expected")
        for k in sorted(set(expect) & set(r["diffs"])):
            d, kind = r["diffs"][k], expect[k]
            if d["kind"] != kind or any(d["rcs"]) or (kind in ("new", "removed") and d["added"] <= 0):
                why.append(f"{k[0]} [{k[1]}] reported wrongly: {d['text']}")
        why += [f"{u} [{g}] not identical" for u, g in sorted(keep) if (u, g) not in r["same_keys"]]
        if c.get("counts"):
            why += [f"{g}: {r['same'][g]} identical, expected {n}" for g, n in counts.items() if r["same"][g] != n]
            if not r["same"]["unit"]: why.append("no compile unit compared")
        total += 1
        passed += not why
        sides = "" if ta is OLD and tb is OLD else f" [{ta.label if ta is not OLD else '--rev'} vs {tb.label}]"
        print(f"selftest ({c['name']}) {c['ver']}{sides}: {r['did'] or 'no staged change'}: {'ok' if not why else 'FAILED (' + '; '.join(why) + ')'}")
        for k in sorted(expect)[:8]: print(f"    {r['diffs'][k]['text'] if k in r['diffs'] else f'{k[0]} [{k[1]}]: no difference'}")
        if len(expect) > 8: print(f"    ... {len(expect) - 8} more expected differences, {len(set(expect) & set(r['diffs'])) - 8} more reported")
        for u, g in sorted(keep): print(f"    {u} [{g}]: {'identical' if (u, g) in r['same_keys'] else 'NOT identical'}")
        for k in extra[:10]: print("    unexpected:", r["diffs"][k]["text"])
        for k in sorted(r["errs"])[:10]: print("    ERR", r["errs"][k])
        s = r["same"]
        print(f"    identical: {s['unit']} units, {s['ohos']} ohos, {s['export']} export, {s['asm']} assembly"
              + (f" (expected ohos {counts['ohos']}, export {counts['export']}, assembly {counts['asm']})" if c.get("counts") else "")
              + f"; {len(r['diffs'])} different, errs={len(r['errs'])}")
    # (r): the reading of both scripts
    res = reader_controls(old_root, three, ksa)
    wrong = [(n, must, got) for n, must, got in res if (got is None) != (must is None) or (must and must not in got)]
    total += 1
    passed += not wrong
    print(f"selftest (r) the reading: {len(res) - len(wrong)} of {len(res)} variants as expected "
          f"({sum(m is not None for _, m, _ in res)} must be refused, {sum(m is None for _, m, _ in res)} accepted): {'ok' if not wrong else 'FAILED'}")
    for n, must, got in res:
        bad = (n, must, got) in wrong
        state = "refused" if got else "accepted"
        print(f"    {'FAILED ' if bad else ''}{state}: {n}" + (f" (expected {'accepted' if must is None else repr(must)}; {got or 'no refusal'})" if bad else ""))
    # (c0), (c): --cmds against a copy of --rev's native-harmonyos
    croot = copy_tree(old_root, "c")[1]
    for name in ("c0", "c"):
        if name == "c":
            bo = croot / "native-harmonyos" / "build_ohos.py"
            bo.write_bytes(vdef_flag[1](bo.read_bytes(), "build_ohos.py"))
        res = cmds(old_root, croot, ksa, work / f"selftest-{name}")
        why, lines = [], []
        for gpu, c in res.items():
            if c["rcs"] != (0, 0) or not c["a"]:
                why.append(f"[{gpu}] exit {c['rcs']}, {len(c['a'])} lines: {c['err'][-300:]}")
            elif name == "c0" and c["changed"]:
                why.append(f"[{gpu}] {c['changed']} lines differ")
            elif name == "c":
                f0, fl = first.decode(), flag.decode()
                carry, flagged = sum(f0 in l.split() for l in c["a"]), sum(fl in l.split() for l in c["b"])
                stripped = [" ".join(x for x in l.split(" ") if x != fl) for l in c["b"]]
                if not (carry and flagged == carry == c["changed"] and stripped == c["a"]):
                    why.append(f"[{gpu}] {c['changed']} lines differ, {flagged} carry the flag, {carry} carry the vdef, "
                               f"same once the flag is removed: {stripped == c['a']}")
            lines.append(f"    [{gpu}] {len(c['a'])} / {len(c['b'])} command lines, {c['changed']} differ")
        total += 1
        passed += not why
        what = "a copy of itself" if name == "c0" else f"the copy's {ksa} vdef + {flag.decode()}"
        print(f"selftest ({name}) {ksa} --cmds against {what}: {'ok' if not why else 'FAILED (' + '; '.join(why) + ')'}")
        for l in lines: print(l)
    print(f"selftest: {passed} of {total} reverse controls passed")
    return passed != total


def main() -> bool:
    """True when something differs or fails (or, with --selftest, a control fails)."""
    # --rev's native-harmonyos/, read from git without touching the working tree
    old_root = work / "old"
    tar = subprocess.run(["git", "-C", str(PORT), "archive", a.rev, "native-harmonyos"], capture_output=True, check=True).stdout
    with tarfile.open(fileobj=io.BytesIO(tar)) as t: t.extractall(old_root, filter="data")
    OLD = Tree(a.rev, old_root)
    if a.selftest:
        return selftest(OLD, old_root)
    NEW = Tree("working tree", PORT)
    r = run(OLD, NEW, a.version, work / a.version)
    report(a.version, r, f"{a.rev} vs the working tree")
    bad = bool(r["diffs"] or r["errs"])
    if not a.no_cmds:   # on by default (module docstring): build_ohos.py's real command lines, not only its literals
        bad |= report_cmds(a.version, cmds(old_root, PORT, a.version, work / a.version), a.rev, "the working tree")
    return bad


try:
    bad = main()
except BaseException:   # a setup error (a bad --rev, a version or a file one tree lacks) or an interrupt: nothing to keep
    shutil.rmtree(work, ignore_errors=True)
    raise
if bad or a.keep: print("work folder:", work)
else: shutil.rmtree(work, ignore_errors=True)
sys.exit(1 if bad else 0)
