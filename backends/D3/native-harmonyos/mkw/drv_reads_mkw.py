"""Which words of the NVN driver constant segments (c0, c2) Mario Kart World's seed reads, against what the host fills:
oot/drv_reads.py for the MKW seed (an offline audit; reads SPIR-V and reflection only, writes one report).

A word a shader reads that the host leaves 0 is silent: Ocarina of Time's SH producer 21d9f83e read the dispatch's
workgroup counts at c0 + 4 / + 8 (NVN2's place), took its sample count as 0 and blacked out the 3D world (oot-a47 .. a61).

Differences from oot/drv_reads.py:
  - reads the packed seed (seed.vkpack, format TOTKVKP1 v1: android/gfx/vk_seed_pack.h) or a loose folder;
  - a bank variable may carry a suffix (cp_c0_1: the wrapped task / mesh kernels, tools/mesh_wrap_in_container.py);
  - the host stage comes from the module's .vk, not from the SPIR-V prefix: a wrapped task / mesh kernel is a compute
    module whose "mesh" line says task (6) or mesh (7), and the host fills its bank at the task / mesh place
    (stages 3 / 4: SSBO tables at 0x670 / 0x770, vk_draw.c mesh_dispatch bind_stage(..., 3 / 4));
  - the fill table follows this tree's overlay/android/gfx/vk_draw.c driver_bank_fill (oot/drv_reads.py listed fp c0 +
    0x610 as filled; the host writes 0x610 (point size limit) for the vertex stage only); c2's rows are 8 bytes with one
    32-bit handle word each (the high word stays 0);
  - an access chain through a partial chain (var, 0, element) and then (component) is resolved too;
  - every other use of a bank pointer or of a loaded vec4 (one this reader cannot place) is reported as "unresolved",
    so a read cannot hide from the audit;
  - a read the host does not fill is listed with how its value is used (the opcodes of its users); a gap in ACCEPTED is
    reported but does not fail the audit while every module still uses it that way;
  - the bindings: each descriptor variable of set 0 must have a .vk "b" line the host binds (vk_draw.c bind_stage: kind
    RB_DRV0 for c0, RB_C1 for c1, RB_DRV2 for c2, RB_CBUF reg n - 3 for c3 .. c18, RB_PUSH for c24, no kind 0: a kind the
    host does not know binds zeros), and a c1 read must lie inside the .vk's c1 bytes (the host's c1 block is that long);
  - the shared memory spill (docs/design/P2-spill.md 5.3.7): the spill buffer is a storage buffer of kind RB_SPILL (25),
    and a module has it exactly when its .vk has one "spill <slice> <left> <abi>" line (three whole numbers, a positive
    whole-word slice, abi 1), only on a compute module (stage 5, no mesh line). The spill reads no driver bank: its slice
    comes from WorkgroupId and NumWorkgroups (builtins), so the c0 / c2 audit is unchanged.

usage (from the project root, PATH's Python 3.12):
  python -B native-harmonyos/mkw/drv_reads_mkw.py [seed.vkpack or shaders/<version> folder] [--jobs N] [--list KEY]
The report goes beside the seed's shaders/ folder: <seed-build>/drv-reads.json (--out elsewhere). Exit 1 when a constant
read is not filled (and not accepted), a use is unresolved, a binding is wrong or a c1 read passes the c1 bytes.
--jobs defaults to the host's logical CPUs minus two (probed at run time)."""
import argparse, json, mmap, os, re, struct, sys
from collections import Counter, defaultdict
from multiprocessing import Pool
from pathlib import Path

PORT = Path(__file__).resolve().parents[2]
DEFAULT = PORT / 'prepared' / 'mkw' / 'seed-build' / 'shaders' / 'mkw917504' / 'seed.vkpack'
NAME = re.compile(r'^([a-z]+)_c(\d+)(?:_\d+)?$')
AUDITED = (0, 1, 2)   # c0 / c2: driver segments; c1: the shader's own constants (checked against the .vk's c1 bytes)

# overlay/android/gfx/vk_draw.c driver_bank_fill (keep in step): (bank, host stage or None for any) -> [lo, hi)
#   host stages: 0 vertex, 1 fragment, 3 task, 4 mesh, 5 compute
FILLED = {
    (0, 0): [(0x110, 0x210), (0x610, 0x614)],                          # SSBO table; point size limit
    (0, 1): [(0x510, 0x610)],                                          # SSBO table
    (0, 3): [(0x670, 0x770)],                                          # task SSBO table (DMSH_C0_SSBO_TS)
    (0, 4): [(0x770, 0x870)],                                          # mesh SSBO table (DMSH_C0_SSBO_MS)
    # NVN2 grid (written when vk_nvn2: every MKW shader is NVN2; an indirect dispatch copies its GPU counts to both
    # places, vk_draw.c dispatch), Maxwell grid, UBO table, SSBO table
    (0, 5): [(0x004, 0x010), (0x200, 0x20c), (0x210, 0x310), (0x310, 0x410)],
    (2, None): [(0x020, 0x120), (0x168, 0x568), (0x568, 0x968)],       # combined (32), separate texture, sampler handles
}
C2_ROW = 8   # c2: one 32-bit handle word every 8 bytes (dmsh_abi.h DMSH_C2_ROW); driver_bank_fill writes only that word
STAGE_NAME = {0: 'vs', 1: 'ps', 3: 'task', 4: 'mesh', 5: 'cs'}
EXEC_MODEL = {0: 0, 1: 4, 3: 5, 4: 5, 5: 5}   # host stage -> SPIR-V execution model (Vertex, Fragment, GLCompute)

# Gaps reviewed by hand: (stage, bank, offset) -> (the use tags every module must still show, why it is harmless)
ACCEPTED = {
    ('vs', 0, 0x644): ({'Phi(sel)'},
        "NVN's base instance (dmsh_abi.h DMSH_C0_BASE_INSTANCE). TOTK_XLATE_DRAW_PARAMS=1 turned the shaders' instance "
        "index reads into Vulkan's BaseInstance (every one of these modules declares it); what is left is one load per "
        "module whose only use is the incoming value from the header of a selection-merge phi: the default of a run-time "
        "indexed uniform read lowered to a compare chain (025c052e91c65e6f: c14[284 + BaseInstance], 48 cases at "
        "(16 + BaseInstance) << 4 == 0 .. 752), taken only when the index matches no case (there: base instance >= 32, "
        "past the game's 32-entry table). Exact again if the host writes the draw's base instance at c0 + 0x644 "
        "(nxnative does; the runtime here only with TOTK_OHOS_C0_BASE_INSTANCE=1, vk_draw.c c0_base_instance: off by "
        "default, its cost per draw not measured, P2-spill-impl.md 5.4)."),
}

# vk_int.h RB_* (the .vk "b" line's kind)
RB = dict(SUPPORT=1, CBUF=2, C1=3, DRV0=4, DRV2=5, SBUF=6, SBUF_UBO=7, UBO_PTR=8, TEX=9, TBUF=10, IMG=11, SAMP=12,
          TEXSAMP=13, ALPHA=14, PUSH=15, GMEM=16, GMEML=17, POOLTEX=18, POOLSAMP=19, POOLUSED=20, MESH_IN=21,
          MESH_VTX=22, MESH_IDX=23, MESH_PAR=24, SPILL=25)
RB_KNOWN = set(RB.values())
OPNAME = {245: 'Phi', 169: 'Select', 124: 'Bitcast', 62: 'Store', 80: 'Construct', 12: 'ExtInst', 57: 'Call',
          110: 'Convert', 111: 'Convert', 112: 'Convert', 113: 'Convert', 114: 'Convert', 115: 'Convert', 116: 'Convert'}

# ---------------------------------------------------------------- the seed (pack or loose)

def seed_entries(seed):
    """{name: (offset, length)} of a pack, or {name: None} of a loose folder."""
    seed = Path(seed)
    if seed.is_dir():
        return {p.name: None for p in seed.iterdir() if p.suffix in ('.spv', '.vk', '.vv')}
    with open(seed, 'rb') as f:
        head = f.read(32)
        magic, version, size, count, total = struct.unpack('<8sIIQQ', head)
        if magic != b'TOTKVKP1' or version != 1 or size != 104:
            raise SystemExit(f'{seed}: not a TOTKVKP1 v1 pack')
        index = f.read(104 * count)
    out = {}
    for i in range(count):
        name, _, off, length = struct.unpack_from('<84sIQQ', index, 104 * i)
        out[name.rstrip(b'\0').decode('ascii')] = (off, length)
    return out


_MAP = None


def _open(seed):
    global _MAP
    seed = Path(seed)
    if seed.is_file():
        f = open(seed, 'rb')
        _MAP = (seed, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ))
    else:
        _MAP = (seed, None)


def read_entry(name, where):
    seed, m = _MAP
    if m is None:
        return (seed / name).read_bytes()
    off, length = where
    return bytes(m[off:off + length])


# ---------------------------------------------------------------- SPIR-V (oot/drv_reads.py, extended)

def _ids(op, i, n, w):
    """The words of an instruction in a function body that can be ids it uses (literals left out)."""
    if op in (8, 317, 246, 247, 248, 249):   # OpLine, OpNoLine, merges, OpLabel, OpBranch
        return ()
    if op == 62:                              # OpStore pointer object [memory access]
        return w[i + 1:i + 3]
    if op in (250, 251, 254):                 # OpBranchConditional, OpSwitch (selector), OpReturnValue
        return w[i + 1:i + 2]
    if op == 61:                              # OpLoad: pointer [memory access]
        return w[i + 3:i + 4]
    if op == 81:                              # OpCompositeExtract: composite, literal indices
        return w[i + 3:i + 4]
    if op == 79:                              # OpVectorShuffle: two vectors, literal components
        return w[i + 3:i + 5]
    if op == 82:                              # OpCompositeInsert: object, composite, literal indices
        return w[i + 3:i + 5]
    if op == 12:                              # OpExtInst: set, literal instruction, operands
        return w[i + 5:i + n]
    if 87 <= op <= 103 or 305 <= op <= 316:   # image instructions: image, coordinate, [literal mask, operands]
        return tuple(w[i + 3:i + 5]) + tuple(w[i + 6:i + n])
    if op == 245:                             # OpPhi: (value, parent) pairs
        return w[i + 3:i + n:2]
    return w[i + 3:i + n]


def analyse(d):
    """One module's bytes -> dict(reads={(prefix, bank, off or 'dyn')}, uses={(prefix, bank, off): {tag}},
    unresolved={(prefix, bank)}, model=execution model, vars={binding: (set, name)})."""
    w = struct.unpack_from(f'<{len(d) // 4}I', d)
    names, consts, ptr_to, var_bank, chain, loaded = {}, {}, {}, {}, {}, {}
    dset, dbind, variables, model = {}, {}, {}, None
    out, uses, unresolved, scalar = set(), defaultdict(set), set(), {}
    insts, i, body = [], 5, None
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xffff
        if n == 0:
            break
        if op == 54 and body is None:   # OpFunction: the function bodies start here
            body = len(insts)
        insts.append((op, i, n))
        i += n
    for op, i, n in insts:
        if op == 5:      # OpName
            names[w[i + 1]] = b''.join(struct.pack('<I', x) for x in w[i + 2:i + n]).split(b'\0')[0].decode('utf-8', 'replace')
        elif op == 43 and n == 4:   # OpConstant, one word
            consts[w[i + 2]] = w[i + 3]
        elif op == 46:   # OpConstantNull
            consts[w[i + 2]] = 0
        elif op == 32:   # OpTypePointer
            ptr_to[w[i + 1]] = w[i + 3]
        elif op == 15 and model is None:   # OpEntryPoint
            model = w[i + 1]
        elif op == 71 and w[i + 2] == 34:  # DescriptorSet
            dset[w[i + 1]] = w[i + 3]
        elif op == 71 and w[i + 2] == 33:  # Binding
            dbind[w[i + 1]] = w[i + 3]
    for op, i, n in insts:
        if op == 59:     # OpVariable: named itself, or through its struct type
            nm = names.get(w[i + 2]) or names.get(ptr_to.get(w[i + 1], 0), '')
            variables[w[i + 2]] = nm
            m = NAME.match(nm)
            if m and int(m.group(2)) in AUDITED:
                var_bank[w[i + 2]] = (m.group(1), int(m.group(2)))
    bindings = {dbind[v]: (dset.get(v, 0), nm) for v, nm in variables.items() if v in dbind}
    res = dict(reads=out, uses=uses, unresolved=unresolved, model=model, vars=bindings)
    if not var_bank:
        return res
    fn = insts[body or 0:]
    for op, i, n in fn:
        if op in (65, 66) and w[i + 3] in var_bank:   # OpAccessChain / OpInBoundsAccessChain: var, 0, element[, component]
            pre, bank = var_bank[w[i + 3]]
            idx = [consts.get(x) for x in w[i + 4:i + n]]
            if len(idx) < 2 or idx[1] is None:
                out.add((pre, bank, 'dyn'))
            elif len(idx) >= 3 and idx[2] is not None:
                scalar[w[i + 2]] = (pre, bank, idx[1] * 16 + idx[2] * 4)
                out.add(scalar[w[i + 2]])
            elif len(idx) >= 3:
                out.add((pre, bank, 'dyn'))
            else:
                chain[w[i + 2]] = (pre, bank, idx[1] * 16)
        elif op in (65, 66) and w[i + 3] in chain:    # a chain on the element's chain: (component)
            pre, bank, base = chain[w[i + 3]]
            c = consts.get(w[i + 4]) if n > 4 else None
            if c is not None:
                scalar[w[i + 2]] = (pre, bank, base + c * 4)
                out.add(scalar[w[i + 2]])
            else:
                out.add((pre, bank, 'dyn'))
        elif op == 61 and w[i + 3] in chain:          # OpLoad of a whole vec4 element
            loaded[w[i + 2]] = chain[w[i + 3]]
        elif op == 81 and w[i + 3] in loaded:         # OpCompositeExtract: its component
            pre, bank, base = loaded[w[i + 3]]
            scalar[('x', w[i + 2])] = (pre, bank, base + w[i + 4] * 4)
            out.add((pre, bank, base + w[i + 4] * 4))
        elif op == 79 and (w[i + 3] in loaded or w[i + 4] in loaded):   # OpVectorShuffle: components picked from it
            for c in w[i + 5:i + n]:
                src = w[i + 3] if c < 4 else w[i + 4]
                if src in loaded and c != 0xffffffff:
                    pre, bank, base = loaded[src]
                    out.add((pre, bank, base + (c & 3) * 4))
    # the values: a scalar load of a resolved word, or a component extracted from a loaded element
    value = {}
    for op, i, n in fn:
        if op == 61 and w[i + 3] in scalar:
            value[w[i + 2]] = scalar[w[i + 3]]
        elif op == 81 and ('x', w[i + 2]) in scalar:
            value[w[i + 2]] = scalar[('x', w[i + 2])]
    # blocks: loop headers and selection-merge targets (for the phi tags)
    loop_heads, sel_merges, label = set(), set(), None
    for op, i, n in fn:
        if op == 248:
            label = w[i + 1]
        elif op == 246:
            loop_heads.add(label)
        elif op == 247:
            sel_merges.add(w[i + 1])
    tracked = set(var_bank) | set(chain) | set(loaded)
    label = None
    for op, i, n in fn:
        if op == 248:
            label = w[i + 1]
            continue
        handled = (op in (65, 66) and (w[i + 3] in var_bank or w[i + 3] in chain)) or \
                  (op == 61 and w[i + 3] in chain) or (op == 81 and w[i + 3] in loaded) or \
                  (op == 79 and (w[i + 3] in loaded or w[i + 4] in loaded))
        ids = _ids(op, i, n, w)
        if not handled:
            for x in ids:
                if x in tracked:
                    src = var_bank.get(x) or chain.get(x) or loaded.get(x)
                    unresolved.add(src[:2])
        for x in ids:
            if x in value:
                tag = OPNAME.get(op, f'op{op}')
                if op == 245:
                    tag = 'Phi(loop)' if label in loop_heads else 'Phi(sel)' if label in sel_merges else 'Phi'
                uses[value[x]].add(tag)
    return res


def host_stage(vk_text, prefix):
    """The host stage driver_bank_fill fills for this module: from the .vk ("stage", "mesh")."""
    stage, mesh = None, None
    for line in vk_text.splitlines():
        if line.startswith('stage '):
            stage = int(line[6:])
        elif line.startswith('mesh '):
            f = line[5:].split()
            if len(f) == 7:
                mesh = int(f[0])
    if mesh == 6:
        return 3
    if mesh == 7:
        return 4
    if stage is not None:
        return stage
    return {'vp': 0, 'fp': 1, 'cp': 5}.get(prefix, -1)


def spill_problems(vk_text, binds):
    """The .vk "spill" line against the kind-25 bindings and the stage (vk_shader.c's load checks, P2-spill.md 5.3.8)"""
    lines = [l[6:].split() for l in vk_text.splitlines() if l.startswith('spill ') or l == 'spill']
    n = sum(1 for kind, reg in binds.values() if kind == RB['SPILL'])
    if not lines and not n:
        return []
    out = []
    stage = next((int(l[6:]) for l in vk_text.splitlines() if l.startswith('stage ')), None)
    mesh = any(l.startswith('mesh ') for l in vk_text.splitlines())
    f = lines[0] if lines else []
    if len(lines) != 1:
        out.append(f'{len(lines)} spill lines')
    elif not (len(f) == 3 and all(x.isdigit() for x in f) and int(f[0]) > 0 and int(f[0]) % 4 == 0 and int(f[2]) == 1):
        out.append(f'spill line {" ".join(f)!r} (slice > 0 in whole words, left, abi 1)')
    if n != 1:
        out.append(f'spill line with {n} kind-{RB["SPILL"]} bindings')
    for l in vk_text.splitlines():   # vk_spill.h kind_bad: one writable storage buffer (dtype 7, count 1, rw 1)
        f = l.split()[1:] if l.startswith('b ') else []
        if len(f) >= 8 and f[3] == str(RB['SPILL']) and (f[2], f[1], f[7]) != ('7', '1', '1'):
            out.append(f'spill binding {f[0]}: dtype {f[2]}, count {f[1]}, rw {f[7]}')
    if stage != 5 or mesh:
        out.append(f'spill line on stage {stage}' + (' with a mesh line' if mesh else ''))
    return out


def vk_binds(vk_text):
    """.vk "b" lines -> {binding: (kind, reg)}; the c1 bytes' length"""
    b, c1 = {}, 0
    for line in vk_text.splitlines():
        if line.startswith('b '):
            f = line[2:].split()
            b[int(f[0])] = (int(f[3]), int(f[4]))
        elif line.startswith('c1 '):
            c1 = len(line[3:].strip()) // 2
    return b, c1


def binding_problems(vars_, binds):
    """The set-0 descriptor variables the host would not bind as the shader means (vk_draw.c bind_stage)."""
    bad = []
    for bnd, (s, nm) in sorted(vars_.items()):
        if s != 0:
            if s != 2:   # set 2: the bindless pools (vk_res.c), outside the stage's set
                bad.append(f'{nm}: descriptor set {s}')
            continue
        if bnd not in binds:
            bad.append(f'{nm}: binding {bnd} has no .vk "b" line')
            continue
        kind, reg = binds[bnd]
        if kind not in RB_KNOWN:
            bad.append(f'{nm}: binding {bnd} kind {kind} (the host binds zeros)')
            continue
        m = NAME.match(nm)
        if not m:
            continue
        c = int(m.group(2))
        want = {0: RB['DRV0'], 1: RB['C1'], 2: RB['DRV2'], 24: RB['PUSH']}.get(c, RB['CBUF'] if 3 <= c <= 18 else None)
        if want is not None and kind != want:
            bad.append(f'{nm}: binding {bnd} kind {kind}, not {want}')
        elif want == RB['CBUF'] and reg != c - 3:
            bad.append(f'{nm}: binding {bnd} uniform slot {reg}, not {c - 3}')
    return bad


def one(job):
    spv, vk, where_spv, where_vk = job
    try:
        a = analyse(read_entry(spv, where_spv))
        vk_text = read_entry(vk, where_vk).decode('ascii', 'replace') if vk else ''
        binds, c1 = vk_binds(vk_text)
        rows = []
        for pre, bank, off in a['reads']:
            st = host_stage(vk_text, pre)
            rows.append((pre, bank, off, st, sorted(a['uses'].get((pre, bank, off), ()))))
        st = host_stage(vk_text, '')
        problems = binding_problems(a['vars'], binds) + spill_problems(vk_text, binds) if vk else ['no .vk']
        if a['model'] is not None and st in EXEC_MODEL and EXEC_MODEL[st] != a['model']:
            problems.append(f'execution model {a["model"]}, .vk stage {st}')
        c1_max = max((off for pre, bank, off in a['reads'] if bank == 1 and isinstance(off, int)), default=-1)
        if c1_max >= 0 and c1_max + 4 > c1:
            problems.append(f'reads c1 + {c1_max:#x}; the .vk has {c1} bytes of c1')
        return spv, rows, sorted(a['unresolved']), problems, None
    except Exception as e:   # noqa: BLE001
        return spv, [], [], [], f'{type(e).__name__}: {e}'[:120]


def filled(stage, bank, off):
    for lo, hi in FILLED.get((bank, stage), []) + FILLED.get((bank, None), []):
        if lo <= off < hi and (bank != 2 or (off - lo) % C2_ROW < 4):
            return True
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('seed', nargs='?', default=str(DEFAULT))
    ap.add_argument('--jobs', type=int, default=0, help='worker processes (default: logical CPUs minus two, probed)')
    ap.add_argument('--list', default='', help='print the modules of one report key, e.g. cs:0:0x4')
    ap.add_argument('--out', default='', help='the report (default: <seed-build>/drv-reads.json beside shaders/)')
    a = ap.parse_args()
    seed = Path(a.seed).resolve()
    ents = seed_entries(seed)
    jobs = a.jobs or max(1, (os.cpu_count() or 4) - 2)
    work = [(n, n[:-4] + '.vk', ents[n], ents.get(n[:-4] + '.vk')) for n in sorted(ents) if n.endswith('.spv')]
    work = [(s, v if v in ents else None, ws, wv) for s, v, ws, wv in work]
    by, use_by, unres, probs, errors = defaultdict(set), defaultdict(lambda: defaultdict(set)), defaultdict(set), {}, {}
    with Pool(jobs, initializer=_open, initargs=(str(seed),)) as pool:
        for spv, rs, un, pr, err in pool.imap_unordered(one, work, chunksize=64):
            if err:
                errors[spv] = err
            for pre, bank, off, st, tags in rs:
                k = (STAGE_NAME.get(st, f'st{st}'), st, bank, off)
                by[k].add(spv[:-4])
                use_by[k][tuple(tags)].add(spv[:-4])
            for pre, bank in un:
                unres[f'{pre}:c{bank}'].add(spv[:-4])
            if pr:
                probs[spv[:-4]] = pr
    driver = {k: v for k, v in by.items() if k[2] in (0, 2)}
    rep = {f'{sn}:{bank}:{off if isinstance(off, str) else hex(off)}': sorted(v) for (sn, st, bank, off), v in driver.items()}
    rows = sorted(driver.items(), key=lambda kv: (kv[0][1], kv[0][2], kv[0][3] if isinstance(kv[0][3], int) else -1))
    gaps, accepted = [], []
    for k, v in rows:
        if not isinstance(k[3], int) or filled(k[1], k[2], k[3]):
            continue
        acc = ACCEPTED.get((k[0], k[2], k[3]))
        tags = set().union(*(set(t) for t in use_by[k]))
        (accepted if acc and tags <= acc[0] and () not in use_by[k] else gaps).append((k, v))
    out = Path(a.out) if a.out else (seed.parent if seed.is_file() else seed).parents[1] / 'drv-reads.json'
    out.write_text(json.dumps(dict(
        seed=str(seed), modules=len(work), jobs=jobs, errors=errors, reads=rep,
        gaps={f'{k[0]}:c{k[2]}+{k[3]:#x}': dict(modules=sorted(v), uses={'+'.join(t) or '-': len(m) for t, m in use_by[k].items()})
              for k, v in gaps},
        accepted={f'{k[0]}:c{k[2]}+{k[3]:#x}': dict(modules=sorted(v), why=ACCEPTED[(k[0], k[2], k[3])][1]) for k, v in accepted},
        unresolved={k: sorted(v) for k, v in unres.items()}, bindings=probs,
        c1_reads={f'{k[0]}:+{k[3] if isinstance(k[3], str) else hex(k[3])}': len(v) for k, v in by.items() if k[2] == 1}), indent=0))
    print(f'{len(work)} modules ({jobs} processes); {len(errors)} unreadable; report {out}')
    print('constant-offset driver reads the host does NOT fill (stage:bank+offset  modules  e.g.  uses):')
    for (sn, st, bank, off), v in gaps:
        u = ', '.join(f'{"+".join(t) or "-"} {len(m)}' for t, m in use_by[(sn, st, bank, off)].items())
        print(f'  {sn}:c{bank}+{off:#06x}  {len(v):6d}   {sorted(v)[0][:16]}   {u}')
    if not gaps:
        print('  none')
    print('not filled, accepted (ACCEPTED: every module still uses the value only so):')
    for (sn, st, bank, off), v in accepted:
        print(f'  {sn}:c{bank}+{off:#06x}  {len(v):6d}   {sorted(v)[0][:16]}   {ACCEPTED[(sn, bank, off)][1][:110]}...')
    if not accepted:
        print('  none')
    print('run-time indexed driver reads (stage:bank  modules):')
    dyn = [(k, v) for k, v in rows if k[3] == 'dyn']
    for (sn, st, bank, off), v in dyn:
        print(f'  {sn}:c{bank}  {len(v)}   e.g. {sorted(v)[0][:16]}')
    if not dyn:
        print('  none')
    print('bank uses this reader cannot place (unresolved; stage prefix:bank  modules):')
    for k, v in sorted(unres.items()):
        print(f'  {k}  {len(v)}   e.g. {sorted(v)[0][:16]}')
    if not unres:
        print('  none')
    print('bindings the host would not bind as the shader means, c1 reads past the .vk c1 bytes, stage mismatches:')
    for k, v in sorted(probs.items())[:20]:
        print(f'  {k[:16]}: {"; ".join(v)}')
    print(f'  {len(probs)} modules' if probs else '  none')
    tab = Counter()
    for (sn, st, bank, off), v in rows:
        if isinstance(off, int) and filled(st, bank, off):
            lo = next(lo for lo, hi in FILLED.get((bank, st), []) + FILLED.get((bank, None), []) if lo <= off < hi)
            tab[(st, sn, bank, lo)] += len(v)
    print('filled reads by table (stage:bank table: module-reads):')
    for (st, sn, bank, lo), n in sorted(tab.items()):
        print(f'  {sn}:c{bank} {lo:#x}: {n}')
    print('every constant driver offset read (stage:bank+offset modules):')
    print('  ' + ', '.join(f'{sn}:c{bank}+{off:#x} {len(v)}' for (sn, st, bank, off), v in rows if isinstance(off, int)))
    c1 = [(k, v) for k, v in by.items() if k[2] == 1]
    print(f'c1 reads: {sum(len(v) for k, v in c1 if isinstance(k[3], int))} constant (all inside the .vk c1 bytes unless listed '
          f'above), {sum(len(v) for k, v in c1 if k[3] == "dyn")} module(s) with run-time indexed c1 reads')
    if a.list:
        for k in rep.get(a.list, []):
            print(k)
    return 1 if gaps or errors or unres or probs else 0


if __name__ == '__main__':
    sys.exit(main())
