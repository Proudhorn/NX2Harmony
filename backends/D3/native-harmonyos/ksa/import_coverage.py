#!/usr/bin/env python3
"""The offline import coverage gate for Kirby Star Allies (docs/review/critic.md finding 12): which of the SDK functions
main and subsdk0 import does the runtime of the KSA build take over, and which would run the SDK's own client code into a
service this runtime does not serve (IPC through sm, hid shared memory, nvdrv)?

  1. The build's own sources and flags: build_ohos.py --version ksa327680 runs in this process with every compile turned
     into `clang -E -P` (the same command line, the same staged tree under <out>/src), so the gate sees exactly the
     runtime, gfx and HarmonyOS frontend sources the KSA build compiles, with its defines (TOTK_GAME_KSA, GPU_VK,
     TOTK_ANDROID_APP ...). Nothing is compiled or linked.
  2. The takeovers: every quoted name in an override table of the preprocessed sources: an initializer entry {"name", ...}
     or a strcmp(name, "name") test, with the function (or file-scope table) that holds it, counted only when that holder
     is reachable from the loader's lookups (runtime_override, runtime_observer: loader.c relocate) through the names the
     bodies use, or through a linker section a reachable function walks (TOTK_SECTION_TABLE). A table compiled into the
     build but chained only under another game's condition (the GAME_NS2 chain in services.c) does not count.
     runtime_observer's entries wrap the original and do not count as a takeover either.
     Also the names registered before main: a function marked __attribute__((constructor)) runs whatever looks it up, so
     constructors are roots of their own; a quoted name passed as the first argument of a call they reach (ksa_movie.c's
     HLE_FORCE: a constructor calling km_add("name", fn)) is a takeover when the callee stores into a file-scope table that
     a function reachable from the loader's lookups also reads (ksa_movie_override, through runtime_ksa_override).
  3. The imports: the dynamic symbol tables of main, subsdk0 and sdk (NSO segments, LZ4 where flagged; MOD0 -> dynamic ->
     DT_SYMTAB / DT_STRTAB, the count from DT_HASH or DT_GNU_HASH, checked against the NSO header's dynsym extent).
  4. Each import of main and subsdk0: overridden; pure client code (the C library and C++ runtime, nn::os / util / mem,
     data classes, the ShowWebPageArg setters ... the list below); served by this runtime's IPC (audren:u, audout:u),
     with the gaps decided from the preprocessed sources (IAudioRenderer command 11, audin:u); unresolved weak (no module
     defines it: the loader binds 0); behind-takeover (subsdk0's NvMM / NvRm / raw HIPC imports, which only subsdk0's own
     decoder reaches, once every movie::Decoder constructor main imports is taken over); or UNCOVERED, with the service it
     would reach.
Only names, counts and classes are written (no code bytes).

usage: python ksa/import_coverage.py [--out <dir>] [--gpu vk|null] [--exefs <dir>] [--json <file>]
  --out    the build tree this gate stages into (default artifacts/check-coverage); keep it separate from real builds:
           objects are never written there, so every source is preprocessed on each run
  --exefs  the ExeFS with main, subsdk0, sdk (default prepared/ksa/update/exefs)
Exit status 1 when an import is UNCOVERED or a source of the build could not be preprocessed.
"""
import argparse
import json
import re
import runpy
import struct
import subprocess
import sys
from pathlib import Path

import lz4.block

HERE = Path(__file__).resolve().parent          # native-harmonyos/ksa
NH = HERE.parent                                 # native-harmonyos
PORT = NH.parent                                 # the KSA project root
VERSION = "ksa327680"
sys.path.insert(0, str(NH))   # ohos_env (the SDK path, for llvm-cxxfilt)

# ---------- NSO dynamic symbols ----------
DT_NULL, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_GNU_HASH = 0, 4, 5, 6, 10, 0x6ffffef5


def load_nso(path):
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
    u32 = lambda o: struct.unpack_from("<I", img, o)[0]
    mod0 = u32(4)
    if img[mod0:mod0 + 4] != b"MOD0":
        raise SystemExit(f"{path}: no MOD0 at {mod0:#x}")
    dyn = mod0 + struct.unpack_from("<i", img, mod0 + 4)[0]
    tags, p = {}, dyn
    while True:
        tag, val = struct.unpack_from("<qQ", img, p)
        p += 16
        if tag == DT_NULL:
            break
        tags.setdefault(tag, val)
    symtab, strtab = tags[DT_SYMTAB], tags[DT_STRTAB]
    if DT_HASH in tags:
        nsyms, how = u32(tags[DT_HASH] + 4), "DT_HASH"
    elif DT_GNU_HASH in tags:
        h = tags[DT_GNU_HASH]
        nb, symoff, bloom = u32(h), u32(h + 4), u32(h + 8)
        buckets = h + 16 + 8 * bloom
        top = max([u32(buckets + 4 * k) for k in range(nb)] or [0])
        nsyms, how = symoff, "DT_GNU_HASH"
        if top >= symoff:
            chains = buckets + 4 * nb
            while not u32(chains + 4 * (top - symoff)) & 1:
                top += 1
            nsyms = top + 1
    else:
        raise SystemExit(f"{path}: no DT_HASH / DT_GNU_HASH")
    ro_moff = segs[1][0]
    hdr_sym_off, hdr_sym_size = struct.unpack_from("<II", b, 0x98)
    if ro_moff + hdr_sym_off != symtab or hdr_sym_size != 24 * nsyms:
        raise SystemExit(f"{path}: dynsym from {how} ({symtab:#x}, {nsyms}) disagrees with the NSO header "
                         f"({ro_moff + hdr_sym_off:#x}, {hdr_sym_size // 24})")
    syms = {}
    for k in range(1, nsyms):
        st_name, st_info, _other, st_shndx, _value, _size = struct.unpack_from("<IBBHQQ", img, symtab + 24 * k)
        end = img.index(0, strtab + st_name)
        name = img[strtab + st_name:end].decode("ascii", "replace")
        if name:
            syms[name] = dict(defined=st_shndx != 0, weak=st_info >> 4 == 2)
    return syms, how, nsyms


# ---------- the build's sources, preprocessed ----------
def preprocess_build(out, gpu):
    pp_dir = out / f"pp-{gpu}"
    pp_dir.mkdir(parents=True, exist_ok=True)
    for old in pp_dir.glob("*.i"):
        old.unlink()
    done = []
    real_run = subprocess.run

    def run(cmd, *a, **k):
        if not (isinstance(cmd, list) and cmd and Path(str(cmd[0])).name.lower().startswith("clang") and "-c" in cmd):
            return real_run(cmd, *a, **k)
        src = cmd[cmd.index("-c") + 1]
        if not src.endswith(".c"):   # assembly and the C++ texture encoder hold no override tables
            return subprocess.CompletedProcess(cmd, 0, "", "")
        obj = Path(cmd[cmd.index("-o") + 1])
        ipath = pp_dir / (obj.stem + ".i")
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
    sys.argv = [str(NH / "build_ohos.py"), "--gpu", gpu, "--version", VERSION, "--out", str(out), "--no-link"]
    try:
        runpy.run_path(str(NH / "build_ohos.py"), run_name="__main__")
    except SystemExit:
        pass
    finally:
        subprocess.run, sys.argv, sys.path[:] = real_run, argv, path0
    return done


IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]{3,}\Z")
WORD = re.compile(r"[A-Za-z_]\w*")
ATTR = re.compile(r"__attribute__\s*\(\(.*?\)\)", re.S)
SECTION = re.compile(r'section\s*\(\s*"([^"]+)"')
CTOR = re.compile(r"\b(?:__)?constructor(?:__)?\b")
CALL = re.compile(r"([A-Za-z_]\w*)\s*\(\s*$")   # a call whose first argument follows
# the second argument of a registration: a function, maybe cast or with &: ", (void *)h_movie_C1)"
FN_ARG = re.compile(r"\s*,\s*(?:\(\s*(?:const\s+)?void\s*\*\s*\)\s*)?&?\s*([A-Za-z_]\w*)\s*[,)]")
NOT_CALLS = {"if", "while", "for", "switch", "return", "sizeof", "_Alignof", "__attribute__", "section", "asm", "__asm__",
             "_Static_assert", "_Generic", "strcmp"}


def params_of(header, name):
    """The parameter names of the function `name` a header declares ("static void km_add(const char *name, void *fn)")."""
    m = re.search(r"\b%s\s*\(" % re.escape(name), header)
    if not m:
        return []
    depth, i, start, out = 1, m.end(), m.end(), []
    while i < len(header) and depth:
        c = header[i]
        depth += c == "("
        depth -= c == ")"
        if (c == "," and depth == 1) or depth == 0:
            ids = WORD.findall(re.sub(r"\[[^\]]*\]|\([^()]*\)", " ", header[start:i]))
            out.append(ids[-1] if ids and ids[-1] != "void" else "")
            start = i + 1
        i += 1
    return out


def item_of(header):
    """The top-level item a '{' at file scope opens: (name, kind, static, section, parameters); kind is table, function,
    or constructor (a function marked __attribute__((constructor)), which runs before main whatever looks it up)."""
    h = ATTR.sub(" ", header)
    sec = SECTION.search(header)
    static = re.search(r"static", h) is not None
    eq, par = h.find("="), h.find("(")
    if eq >= 0 and (par < 0 or eq < par):   # a file-scope initializer: "static const struct ... table[] ="
        m = re.findall(r"([A-Za-z_]\w*)\s*(?:\[[^\]]*\])*\s*=", h)
        return (m[-1] if m else "?"), "table", static, sec.group(1) if sec else None, []
    m = re.search(r"([A-Za-z_]\w*)\s*\(", h)
    ctor = any(CTOR.search(x) for x in ATTR.findall(header))
    name = m.group(1) if m else "?"
    return name, "constructor" if ctor else "function", static, None, params_of(h, name) if m else []


def decl_names(decl):
    """The objects a file-scope declaration without a body declares ("static km_entry g_km_tab[40];"): none for a
    prototype, a typedef, an extern or a tag declaration."""
    h = ATTR.sub(" ", decl).strip()
    if not h or re.match(r"(typedef|extern)\b", h) or re.fullmatch(r"(struct|union|enum)\s+\w+", h):
        return []
    h = re.sub(r"=[^,]*", "", h)
    if "(" in h:
        return []
    return [m.group(1) for m in re.finditer(r"([A-Za-z_]\w*)\s*(?:\[[^\]]*\]\s*)*(?:,|$)", h)]


def scan(text):
    """The top-level items with bodies (functions, file-scope initializers) and, inside them, every {"name", ...} table
    entry, strcmp(x, "name") test and call with a quoted name as its first argument and a function as its second
    (f("name", fn): a registration when f stores the name into a table a lookup reads, decided by registrations()), and
    the file-scope objects: (items [(name, kind, static, section, body, parameters)], entries [(name, item index, how)],
    objects {name})."""
    items, found, objects, depth, head, cur, body0 = [], [], set(), 0, 0, -1, 0
    typedef_tail = False   # the declarators after a typedef's closing brace name types, not objects
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c in "\"'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            lit = text[i + 1:j]
            if c == '"' and depth > 0 and IDENT.match(lit):
                before = text[max(0, i - 64):i].rstrip()
                after = text[j + 1:j + 8].lstrip()
                call = CALL.search(before)
                fn = FN_ARG.match(text, j + 1) if call else None
                if before.endswith("{") and after.startswith(","):
                    found.append((lit, cur, "table"))
                elif re.search(r"strcmp\s*\(\s*[A-Za-z_]\w*\s*,\s*$", before):
                    found.append((lit, cur, "strcmp"))
                elif call and fn and call.group(1) not in NOT_CALLS:
                    found.append((lit, cur, f"call:{call.group(1)}:{fn.group(1)}"))
            i = j + 1
            continue
        if c == "{":
            if depth == 0:
                header = text[head:i]
                name, kind, static, sec, params = item_of(header)
                items.append([name, kind, static, sec, "", params])
                cur, body0 = len(items) - 1, i
                typedef_tail = re.match(r"\s*typedef\b", ATTR.sub(" ", header)) is not None
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                items[cur][4] = text[body0:i + 1]
                head = i + 1
        elif c == ";" and depth == 0:
            if not typedef_tail:
                objects.update(decl_names(text[head:i]))
            typedef_tail = False
            head = i + 1
        i += 1
    objects.update(it[0] for it in items if it[1] == "table" and it[0] != "?")
    return [tuple(it) for it in items], found, objects


def symbol_index(files):
    """Each file's static items by name, the global items by name, and the items gathered into each linker section."""
    local, glob, sections = {}, {}, {}
    for f, (items, _, _) in files.items():
        for k, (name, kind, static, sec, body, _params) in enumerate(items):
            if name == "?" or not body:
                continue
            if static:
                local.setdefault(f, {}).setdefault(name, []).append((f, k))
            else:
                glob.setdefault(name, []).append((f, k))
            if sec:
                sections.setdefault(sec, []).append((f, k))
    return local, glob, sections


def reachable_items(files, index, roots):
    """Which items the roots reach: through every identifier a body names (a static one in its own file first), and from
    a function that names __start_<section> to every entry the linker gathers into that section (platform.h
    TOTK_SECTION_TABLE)."""
    local, glob, sections = index
    seen, todo = set(), list(roots)
    while todo:
        f, k = todo.pop()
        if (f, k) in seen:
            continue
        seen.add((f, k))
        for w in set(WORD.findall(files[f][0][k][4])):
            if w.startswith("__start_"):
                todo += sections.get(w[8:], [])
            todo += local.get(f, {}).get(w) or glob.get(w, [])
    return seen


def stored_tables(body, param, objects):
    """The file-scope objects a function body assigns with its parameter `param` on the right-hand side
    ("g_km_tab[g_km_ntab++] = (km_entry){name, fn};" stores name into g_km_tab)."""
    out = set()
    if not param:
        return out
    for stmt in body.split(";"):   # not at braces: a compound literal "(km_entry){name, fn}" is one right-hand side
        m = re.search(r"(?<![=!<>+\-*/%&|^])=(?!=)", stmt)
        if m and param in WORD.findall(stmt[m.end():]):
            out |= set(WORD.findall(stmt[:m.start()])) & objects
    return out


def registrations(files, index, live, ctor_live):
    """The names registered before main: f("name", fn), with a function as the second argument, in a function a
    constructor reaches (ksa_movie.c's HLE_FORCE: a constructor calling km_add("name", fn)), where f assigns its first
    parameter into a file-scope object of its file (g_km_tab) that a function reachable from the loader's lookups names
    (ksa_movie_override). Returns (taken over {name: {(file, reader, how)}}, registered into a table no reachable lookup
    reads {name: {(file, registrar, how)}})."""
    local, glob, _ = index
    taken, unread = {}, {}
    for f, (items, found, _) in files.items():
        for name, k, how in found:
            if not how.startswith("call:") or (f, k) not in ctor_live:
                continue
            _, callee, fn = how.split(":")
            if not (local.get(f, {}).get(fn) or glob.get(fn)):
                continue   # the second argument is no function of the build
            for fc, kc in local.get(f, {}).get(callee) or glob.get(callee, []):
                reg_items, _, reg_objects = files[fc]
                params = reg_items[kc][5]
                table = stored_tables(reg_items[kc][4], params[0] if params else "", reg_objects)
                if not table:
                    continue   # the callee does not store its first argument into a file-scope table
                readers = sorted(reg_items[j][0] for (g, j) in live
                                 if g == fc and j != kc and set(WORD.findall(reg_items[j][4])) & table)
                via = f"register:{callee}<-{items[k][0]}"
                if readers:
                    taken.setdefault(name, set()).add((fc, readers[0], via))
                else:
                    unread.setdefault(name, set()).add((fc, callee, via))
    return taken, unread


def block_at(text, i):
    """The balanced {...} block that starts at the first '{' from i (string and character literals skipped)."""
    i = text.find("{", i)
    if i < 0:
        return ""
    depth, j, n = 0, i, len(text)
    while j < n:
        c = text[j]
        if c in "\"'":
            k = j + 1
            while k < n and text[k] != c:
                k += 2 if text[k] == "\\" else 1
            j = k + 1
            continue
        depth += c == "{"
        depth -= c == "}"
        if depth == 0:
            return text[i:j + 1]
        j += 1
    return text[i:]


def top_level_cases(switch_body):
    """The case labels directly in a switch body (a nested switch's own labels sit one brace deeper)."""
    cases, depth = set(), 0
    for m in re.finditer(r"\{|\}|\bcase\s+((?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*)\s*:", switch_body):
        if m.group(0) == "{":
            depth += 1
        elif m.group(0) == "}":
            depth -= 1
        elif depth == 1:
            cases.add(int(m.group(1).rstrip("uUlL"), 0))
    return cases


def audio_gaps(files):
    """The nn::audio imports the runtime's IPC does not serve, decided from the build's preprocessed sources:
    ExecuteAudioRendererRendering is IAudioRenderer command 11, served when a handler passed to
    runtime_ipc_new_session("IAudioRenderer", handler, ...) has `case 11` in its command switch; nn::audio's AudioIn
    calls need audin:u, served when some source registers it (runtime_ipc_register("audin:u", ...)).
    Returns ([(pattern, why UNCOVERED)], [(pattern, note for served)])."""
    gaps, served = [], []
    handlers = sorted({(f, m.group(1)) for f, (items, _, _) in files.items() for it in items
                       for m in re.finditer(r'runtime_ipc_new_session\s*\(\s*"IAudioRenderer"\s*,\s*([A-Za-z_]\w*)', it[4])})
    with11 = []
    for f, h in handlers:
        for name, kind, _static, _sec, body, _params in files[f][0]:
            sw = re.search(r"\bswitch\s*\(", body) if name == h and kind == "function" else None
            if sw and 11 in top_level_cases(block_at(body, sw.end())):
                with11.append(f"{Path(f).name}:{h}")
    if with11:
        served.append(("ExecuteAudioRendererRendering", "IAudioRenderer command 11: case 11 in " + ", ".join(sorted(set(with11)))))
    elif handlers:
        gaps.append(("ExecuteAudioRendererRendering", "IAudioRenderer command 11 is not served: no case 11 in "
                     + ", ".join(f"{Path(f).name}:{h}" for f, h in handlers)))
    else:
        gaps.append(("ExecuteAudioRendererRendering", "IAudioRenderer command 11: no source of this build opens an IAudioRenderer session"))
    if not any(re.search(r'runtime_ipc_register\s*\(\s*"audin:u"', it[4]) for items, _, _ in files.values() for it in items):
        gaps.append(("AudioIn", "audin:u is not served (no source of this build registers it)"))
    return gaps, served


# ---------- classes ----------
# Pure client code: SDK functions that compute in the game's memory or end in SVCs this runtime implements.
PURE = [
    (r"_ZNK?2nn2os", "nn::os: SVC-level (threads, events, memory; the runtime's SVCs)"),
    (r"_ZNK?2nn4util", "nn::util: pure"),
    (r"_ZNK?2nn3mem", "nn::mem: pure allocator"),
    (r"_ZNK?2nn4lmem", "nn::lmem: pure allocator"),
    (r"_ZNK?2nn6fontll", "nn::fontll: pure font engine"),
    (r"_ZN2nn6detail21UnexpectedDefaultImpl", "SDK abort path (svcBreak)"),
    (r"_ZN2nn4diag6detail(9AbortImpl|10VAbortImpl)", "SDK abort path (svcBreak)"),
    (r"_ZN2nn4diag6detail7LogImpl", "diag::detail::LogImpl formats in the SDK; its output reaches PutImpl through sdk's PLT, taken over"),
    (r"_ZN2nn8settings12LanguageCode4Make|_ZN2nn8settingseq", "settings::LanguageCode: pure"),
    (r"_ZNK?2nn3hid13VibrationNode|_ZN2nn3hid18ParseVibrationFile|_ZN2nn3hid22RetrieveVibrationValue"
     r"|_ZN2nn3hid14SetExplainText|_ZN2nn3hid20ControllerSupportArg", "hid client data (vibration files, applet arguments): pure"),
    (r"_ZNK?2nn3web14ShowWebPageArg|_ZNK?2nn3web18WebPageReturnValue", "web applet argument / return value objects: pure"),
    (r"_ZNK?2nn5prepo10PlayReport(C[12]|D[012]|9SetBuffer|10SetEventId|3Add|8GetCount)", "prepo::PlayReport encoding: pure"),
    (r"_ZNK?5movie6Buffer|_ZNK?5movie9MediaData", "movie data containers: pure"),
    (r"_ZNK?5movie9Extractor", "movie demuxer: subsdk0's own code over nn::fs (nxnative keeps it, hle_movie.c:27-32)"),
    (r"_ZN5movie11SetCoreMask|_ZN5movie12SetAllocator", "movie library settings: pure"),
    (r"_ZSt|_ZNSt|_ZNKSt|_ZTVN10__cxxabiv1|_ZTI|_ZTS|_Znwm|_Znam|_ZdlPv|_ZdaPv|_ZT[hv][0-9n_]*_?NSt", "C++ runtime (sdk's libc++)"),
    (r"_ZNK?7android|_ZT[ISTV]N7android|_ZT[hv][0-9n_]*_?N7android", "android utility classes (sdk; the movie library's stagefright base): pure"),
]
# Served by this runtime's IPC servers (runtime_ipc_register: audio_renderer.c, audio_out_ohos.c); the gaps come from
# audio_gaps() over the preprocessed sources.
SERVED = [(r"_ZNK?2nn5audio", "nn::audio: audren:u / audout:u (served by the runtime's IPC)")]
# What an UNCOVERED import would reach.
REACH = [
    (r"_ZNK?2nn3hid", "hid shared memory / the hid service"), (r"_ZNK?2nn7account", "acc:u0"), (r"_ZNK?2nn2fs", "fsp-srv"),
    (r"_ZNK?2nn2vi", "vi:u"), (r"_ZNK?2nn5prepo", "prepo:u"), (r"_ZNK?2nn3nfp", "nfp:user"), (r"_ZNK?2nn3web", "a library applet (appletOE)"),
    (r"_ZNK?2nn2oe", "appletOE"), (r"_ZNK?2nn3err", "the error applet / report service"), (r"_ZNK?2nn4time", "time:u"),
    (r"_ZNK?2nn8settings", "set"), (r"_ZNK?2nn2pl", "pl:u"), (r"_ZNK?2nn4diag6detail7(Put|Log)Impl", "lm"),
    (r"_ZNK?2nn4diag", "diag (stack walk / lm)"), (r"_ZNK?2nn2sf", "raw HIPC through sm (subsdk0's mm:u client)"),
    (r"_ZNK?5movie", "subsdk0's decoder (NvMM over nvdrv, mm:u)"), (r"_ZNK?2nv", "nvdrv"), (r"nvn", "NVN (the gfx layer's table)"),
    (r"Nv|nvgr_|multimedia_", "NvMM / NvRm (nvdrv), subsdk0's decoder only"),
]


def first(rules, name, anywhere=False):
    for pat, why in rules:
        if (re.search if anywhere else re.match)(pat, name):
            return why
    return None


def classify(name, overrides, defined_in, weak, gaps, served_notes):
    if name in overrides:
        return "overridden", "; ".join(sorted({f"{Path(f).name}:{c}" for f, c, _ in overrides[name]}))
    if not name.startswith("_Z"):
        if re.match(r"(__nnmusl_|__rel_|__nnDetail)", name):
            return "pure", "link-time / loader symbol"
        if not re.match(r"(nn[a-z]|nv|Nv|glslc|multimedia_)", name):
            return ("pure" if defined_in else "unresolved-weak" if weak else "UNRESOLVED"), "C library (sdk's musl)"
    if not defined_in:
        return ("unresolved-weak" if weak else "UNRESOLVED"), "defined by no module: the loader binds 0" if weak else "strong import no module defines"
    why = first(PURE, name)
    if why:
        return "pure", why
    why = first(SERVED, name)
    if why:
        gap = first(gaps, name, anywhere=True)
        if gap:
            return "UNCOVERED", gap
        note = first(served_notes, name, anywhere=True)
        return "served-ipc", why + (f"; {note}" if note else "")
    return "UNCOVERED", first(REACH, name) or "unknown namespace: review"


def demangle(names, sdk):
    tool = sdk / "llvm" / "bin" / "llvm-cxxfilt.exe"
    if not tool.exists():
        tool = sdk / "llvm" / "bin" / "llvm-cxxfilt"
    if not tool.exists() or not names:
        return {}
    r = subprocess.run([str(tool)], input="\n".join(names), capture_output=True, text=True)
    out = r.stdout.splitlines()
    return dict(zip(names, out)) if r.returncode == 0 and len(out) == len(names) else {}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", type=Path, default=PORT / "artifacts" / "check-coverage")
    ap.add_argument("--gpu", default="vk", choices=("vk", "null"))
    ap.add_argument("--exefs", type=Path, default=PORT / "prepared" / "ksa" / "update" / "exefs")
    ap.add_argument("--json", type=Path, help="default <out>/import-coverage-<gpu>.json")
    a = ap.parse_args()

    mods = {}
    for m in ("main", "subsdk0", "sdk"):
        syms, how, n = load_nso(a.exefs / m)
        mods[m] = syms
        print(f"{m}: {n} dynamic symbols ({how}), {sum(not s['defined'] for s in syms.values())} undefined")

    done = preprocess_build(a.out.resolve(), a.gpu)
    failed = [d for d in done if d["rc"]]
    print(f"preprocessed {len(done) - len(failed)} of {len(done)} C sources of the {VERSION} {a.gpu} build")
    files = {d["source"]: scan(Path(d["pp"]).read_text(errors="replace")) for d in done if not d["rc"]}
    index = symbol_index(files)
    live = reachable_items(files, index, index[1].get("runtime_override", []) + index[1].get("runtime_observer", []))
    ctor_live = reachable_items(files, index, [(f, k) for f, (items, _, _) in files.items()
                                               for k, it in enumerate(items) if it[1] == "constructor" and it[4]])
    overrides, observed, dead = {}, {}, {}
    for f, (items, found, _) in files.items():
        for name, k, how in found:
            if how.startswith("call:"):
                continue   # registrations(): only a call that stores into a table a lookup reads counts
            cname = items[k][0]
            target = dead if (f, k) not in live else observed if "observer" in cname else overrides
            target.setdefault(name, set()).add((f, cname, how))
    taken, unread = registrations(files, index, live, ctor_live)
    for target, src in ((overrides, taken), (dead, unread)):
        for name, v in src.items():
            target.setdefault(name, set()).update(v)
    nreg = sum(len(v) for v in taken.values())
    print(f"constructor registrations a lookup reads: {len(taken)} names ({nreg} entries); into tables no lookup reads: {len(unread)}")
    gaps, served_notes = audio_gaps(files)
    print("IPC gaps: " + ("; ".join(f"{p}: {w}" for p, w in gaps) or "none")
          + ("; served: " + "; ".join(w for _, w in served_notes) if served_notes else ""))
    imported = {n for m in ("main", "subsdk0") for n, s in mods[m].items() if not s["defined"]}
    dead_tables = sorted({f"{Path(f).name}:{c}" for n, v in dead.items() if n in imported for f, c, _ in v})
    print("tables naming imports that no lookup reaches in this build: " + (", ".join(dead_tables) or "none"))

    # subsdk0's own decoder (DecoderImpl: NvMM, NvRm, the raw mm:u client) runs only through main's movie::Decoder
    # constructors; once every one main imports is taken over, those imports sit behind the takeover.
    decoder = [n for n, s in mods["main"].items() if not s["defined"] and n.startswith("_ZN5movie7DecoderC")]
    decoder_taken = bool(decoder) and all(n in overrides for n in decoder)
    print(f"main's movie::Decoder constructors: {len(decoder)}, " + ("all taken over" if decoder_taken else "not all taken over"))
    rows = []
    for m in ("main", "subsdk0"):
        for name, s in sorted(mods[m].items()):
            if s["defined"]:
                continue
            defined_in = [o for o in ("main", "subsdk0", "sdk") if o != m and mods[o].get(name, {}).get("defined")]
            cls, why = classify(name, overrides, defined_in, s["weak"], gaps, served_notes)
            if m == "subsdk0" and cls == "UNCOVERED" and re.match(r"(Nv|nvgr_|multimedia_|_ZNK?2nn2sf)", name):
                if decoder_taken:
                    cls, why = "behind-takeover", why + "; main's movie::Decoder constructors are taken over"
                else:
                    why += "; reached when main's movie::Decoder constructors are not taken over"
            if name in observed and cls != "overridden":
                why += " (observed: runtime_observer wraps the original)"
            if name in dead and cls != "overridden":
                why += " (named only in a table no lookup reaches: " + ", ".join(sorted({f"{Path(f).name}:{c}" for f, c, _ in dead[name]})) + ")"
            rows.append(dict(module=m, name=name, cls=cls, why=why, defined_in=defined_in, weak=s["weak"]))

    from ohos_env import SDK   # noqa: E402
    dm = demangle(sorted({r["name"] for r in rows if r["cls"] in ("UNCOVERED", "UNRESOLVED")}), SDK)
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
    report = dict(version=VERSION, gpu=a.gpu, exefs=str(a.exefs), sources=len(done), failed_sources=failed,
                  counts=counts, unreachable_tables=dead_tables, ipc_gaps=[dict(pattern=p, why=w) for p, w in gaps],
                  ipc_served_notes=[dict(pattern=p, why=w) for p, w in served_notes],
                  decoder_constructors=dict(names=sorted(decoder), taken_over=decoder_taken), imports=rows,
                  overrides={k: sorted(f"{Path(f).name}:{c}:{h}" for f, c, h in v) for k, v in sorted(overrides.items())})
    path = a.json or a.out / f"import-coverage-{a.gpu}.json"
    path.write_text(json.dumps(report, indent=1), encoding="utf-8")
    print(f"written {path}; {len(bad)} uncovered or unresolved imports, {len(failed)} sources not preprocessed")
    return 1 if bad or failed else 0


if __name__ == "__main__":
    sys.exit(main())
