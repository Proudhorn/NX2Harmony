"""Swap2 structure check of the shared memory spill (docs/design/P2-spill.md 5.3.6 acceptance 3; P2-spill-impl.md 5.1 A3).

The spill (StructuredIr/SharedSpillInfo.cs) was carried over from Swap2-Native's translator into the nxnative base by
prepare_xlate_ns2.py. This compares, module by module, what the two bases make of the same requests:
  (i)   the Workgroup variables left (count and bytes);
  (ii)  the spill buffer: Coherent, its storage class and block decoration as the module's version wants them (SPIR-V
        1.4+: StorageBuffer + Block, else Uniform + BufferBlock), res.json's sbufs entry cb_slot 0xff / cb_offset 2, written;
  (iii) the slice base at the start of main (the WorkgroupId / NumWorkgroups loads, the linear index, ArrayLength, UDiv,
        ULessThan / Select, UMod, IMul, the Store), equal once ids are renumbered: types by structure, constants by value,
        globals by role, results in order of first appearance;
  (iv)  as many OpControlBarrier, every one's semantics with UniformMemory (0x40).
All four equal: the module passes. Access chains and atomics on the spill buffer are reported only: the frontends
(InstEmitAmpereMem, HelperFunctionManager, GlobalToStorage) differ between the bases anyway (design 5.3.2).

The Swap2 tree: no pristine Swap2-Native source is here, and the generated one (OoT's artifacts/xlate-src-ns2-swap2, made
by the 11-10 prepare_xlate_ns2.py) cannot be prepared again, so --prepare takes its vendor/ryujinx and the service
(games/totk/tools/totk_xlate) of a new prepare_xlate_ns2.py output, item 10 (the accessor) included.

  python -B native-harmonyos/xlate/spill_struct_cmp.py --prepare [--build]
  python -B native-harmonyos/xlate/spill_struct_cmp.py <nxnative dir> <swap2 dir> [--keys k48.txt] [--tsv out.tsv]

The module functions (parse, Module) are also used by xlate_regress.py."""
import argparse, json, os, shutil, struct, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WT = HERE.parents[1]
SWT = Path(os.environ.get('SWAP2_SRC') or WT.parent / 'OOT' / 'artifacts' / 'xlate-src-ns2-swap2')   # the OoT project beside this one
SRC = WT / 'artifacts' / 'xlate-src-ns2-spill'
SW_SRC = WT / 'artifacts' / 'xlate-src-ns2-swap2-spill'
SW_BIN = WT / 'artifacts' / 'xlate-ohos-ns2-swap2-spill'
DOTNET = 'mcr.microsoft.com/dotnet/sdk:10.0-noble-aot'

# SPIR-V numbers used here
SC = {0: 'UniformConstant', 1: 'Input', 2: 'Uniform', 3: 'Output', 4: 'Workgroup', 5: 'CrossWorkgroup', 6: 'Private',
      7: 'Function', 9: 'PushConstant', 12: 'StorageBuffer', 5349: 'PhysicalStorageBuffer'}
BUILTIN = {24: 'NumWorkgroups', 25: 'WorkgroupSize', 26: 'WorkgroupId', 27: 'LocalInvocationId', 28: 'GlobalInvocationId',
           29: 'LocalInvocationIndex', 36: 'SubgroupSize', 41: 'SubgroupLocalInvocationId'}
DEC_BLOCK, DEC_BUFFERBLOCK, DEC_BUILTIN, DEC_COHERENT, DEC_BINDING, DEC_SET = 2, 3, 11, 23, 33, 34
UNIFORM_MEMORY = 0x40
OP = dict(Name=5, EntryPoint=15, TypeVoid=19, TypeBool=20, TypeInt=21, TypeFloat=22, TypeVector=23, TypeMatrix=24,
          TypeArray=28, TypeRuntimeArray=29, TypeStruct=30, TypePointer=32, TypeFunction=33, ConstantTrue=41,
          ConstantFalse=42, Constant=43, ConstantComposite=44, ConstantNull=46, Function=54, FunctionEnd=56, Variable=59,
          Load=61, Store=62, AccessChain=65, InBoundsAccessChain=66, ArrayLength=68, Decorate=71, MemberDecorate=72,
          CompositeExtract=81, ControlBarrier=224, Label=248)
OPNAME = {v: k for k, v in OP.items()}
OPNAME.update({128: 'IAdd', 132: 'IMul', 134: 'UDiv', 137: 'UMod', 169: 'Select', 176: 'ULessThan'})
ATOMICS = set(range(227, 243)) | {318, 319, 5614, 5615, 6035}   # OpAtomicLoad .. OpAtomicXor, flag ops, float min / max / add
# opcodes with no result type / id (the ones a function body here may hold)
NO_RESULT = {62, 63, 224, 225, 228, 245, 246, 247, 249, 250, 251, 252, 253, 254, 255, 319, 56}
# operands from this index (after the result type and id) are literals
LITERALS_FROM = {OP['CompositeExtract']: 1, OP['ArrayLength']: 1, OP['Load']: 1, OP['Store']: 2}


class Module:
    """The parts of a SPIR-V module this check reads."""

    def __init__(self, data):
        w = struct.unpack(f'<{len(data) // 4}I', data)
        assert w[0] == 0x07230203, 'not SPIR-V'
        self.version = w[1]
        self.insts = []
        i = 5
        while i < len(w):
            n, op = w[i] >> 16, w[i] & 0xffff
            assert n, f'word count 0 at {i}'
            self.insts.append((op, list(w[i + 1:i + n])))
            i += n
        self.names, self.decos, self.types, self.consts, self.vars = {}, {}, {}, {}, {}
        self.entry, self.functions = None, {}
        fn = None
        for op, a in self.insts:
            if op == OP['Name']:
                self.names[a[0]] = _string(a[1:])
            elif op == OP['Decorate']:
                self.decos.setdefault(a[0], []).append((a[1], a[2:]))
            elif op == OP['EntryPoint']:
                name = _string(a[2:])
                self.entry = (a[0], a[1], name, a[2 + (len(name) + 4) // 4:])
            elif 19 <= op <= 39 and op != 35:   # types (OpTypeOpaque 31, OpTypeForwardPointer 39 not expected)
                self.types[a[0]] = (op, a[1:])
            elif op in (41, 42, 43, 44, 46):
                self.consts[a[1]] = (op, a[0], a[2:])
            elif op == OP['Function']:
                fn = a[1]; self.functions[fn] = []
            elif op == OP['FunctionEnd']:
                fn = None
            elif fn is not None:
                self.functions[fn].append((op, a))
            elif op == OP['Variable']:
                self.vars[a[1]] = (a[0], a[2])   # pointer type, storage class (globals only)
        self._desc = {}

    # ---- types and values
    def desc(self, t):
        if t in self._desc:
            return self._desc[t]
        op, a = self.types[t]
        if op == 19: d = 'void'
        elif op == 20: d = 'bool'
        elif op == 21: d = f'{"i" if a[1] else "u"}{a[0]}'
        elif op == 22: d = f'f{a[0]}'
        elif op in (23, 24): d = f'{"vec" if op == 23 else "mat"}{a[1]}<{self.desc(a[0])}>'
        elif op == 28: d = f'arr<{self.desc(a[0])},{self.value(a[1])}>'
        elif op == 29: d = f'rtarr<{self.desc(a[0])}>'
        elif op == 30: d = 'struct{' + ','.join(self.desc(m) for m in a) + '}'
        elif op == 32: d = f'ptr<{SC.get(a[0], a[0])},{self.desc(a[1])}>'
        elif op == 33: d = 'fn(' + ','.join(self.desc(m) for m in a) + ')'
        else: d = f'type{op}'
        self._desc[t] = d
        return d

    def value(self, c):
        op, t, lit = self.consts[c]
        if op in (41, 42):
            return op == 41
        if op == 46:
            return 'null'
        if op == 44:
            return tuple(self.value(x) for x in lit)
        return lit[0] if len(lit) == 1 else tuple(lit)

    def size(self, t):
        op, a = self.types[t]
        if op in (21, 22): return a[0] // 8
        if op in (23, 24): return a[1] * self.size(a[0])
        if op == 28: return self.value(a[1]) * self.size(a[0])
        if op == 30: return sum(self.size(m) for m in a)
        raise ValueError(f'no size for {self.desc(t)}')

    def pointee(self, var):
        return self.types[self.vars[var][0]][1][1]

    def deco(self, i, d):
        return [lit for dd, lit in self.decos.get(i, []) if dd == d]

    def builtin_var(self, name):
        for v in self.vars:
            for lit in self.deco(v, DEC_BUILTIN):
                if BUILTIN.get(lit[0]) == name:
                    return v
        return None

    # ---- what the checks read
    def workgroup(self):
        """the Workgroup variables' bytes, sorted"""
        return sorted(self.size(self.pointee(v)) for v, (_, sc) in self.vars.items() if sc == 4)

    def binding_var(self, binding, dset=0):
        found = [v for v in self.vars if [binding] in self.deco(v, DEC_BINDING) and [dset] in self.deco(v, DEC_SET)]
        return found[0] if len(found) == 1 else None

    def main(self):
        return self.functions[self.entry[1]]

    def barriers(self):
        """the semantics value of every OpControlBarrier"""
        return [self.value(a[2]) for f in self.functions.values() for op, a in f if op == OP['ControlBarrier']]


def _string(words):
    b = struct.pack(f'<{len(words)}I', *words)
    return b[:b.index(0)].decode('utf-8', 'replace') if 0 in b else b.decode('utf-8', 'replace')


def parse(path):
    return Module(Path(path).read_bytes())


def spill_sbuf(res):
    """res.json's sbufs entries under the sentinel slot at offset 2 (the spill buffer)"""
    return [b for b in res.get('sbufs') or [] if b.get('cb_slot') == 0xff and b.get('cb_offset') == 2]


def facts(m, res):
    """The structure of one spilled module: a dict of the (i)-(iv) items and the reported counts, or {'error': ...}."""
    out = {'version': f'{m.version >> 16 & 0xff}.{m.version >> 8 & 0xff}'}
    out['i'] = m.workgroup()
    sb = spill_sbuf(res)
    if len(sb) != 1:
        return dict(out, error=f'{len(sb)} spill sbufs in res.json')
    sb = sb[0]
    var = m.binding_var(sb['binding'])
    if var is None:
        return dict(out, error=f'no variable at binding {sb["binding"]}')
    ptr_sc = m.vars[var][1]
    block = m.pointee(var)
    modern = m.version >= 0x10400
    out['ii'] = dict(coherent=bool(m.deco(var, DEC_COHERENT)), storage=SC.get(ptr_sc, ptr_sc),
                     block='Block' if m.deco(block, DEC_BLOCK) else 'BufferBlock' if m.deco(block, DEC_BUFFERBLOCK) else '-',
                     cb=(sb['cb_slot'], sb['cb_offset']), written=bool(sb.get('flags', 0) & 1))
    ii = out['ii']
    out['ii_ok'] = (ii['coherent'] and ii['written'] and ii['storage'] == ('StorageBuffer' if modern else 'Uniform')
                    and ii['block'] == ('Block' if modern else 'BufferBlock'))
    # (iii) the slice base: from main's first instruction after its locals to the store into the Private spill base
    body = [(op, a) for op, a in m.main() if op not in (OP['Label'], OP['Variable'])]
    stores = [k for k, (op, a) in enumerate(body) if op == OP['Store'] and a[0] in m.vars and m.vars[a[0]][1] == 6]
    if not stores:
        return dict(out, error='no store into a Private word in main')
    seq = body[:stores[0] + 1]
    base_var = seq[-1][1][0]
    wg, nw = m.builtin_var('WorkgroupId'), m.builtin_var('NumWorkgroups')
    out['nw_in_interface'] = nw is not None and nw in m.entry[3]
    roles = {var: 'spillbuf', base_var: 'spillbase', wg: 'builtin:WorkgroupId', nw: 'builtin:NumWorkgroups'}
    local = {}

    def norm(i):
        if i in m.types: return 'T:' + m.desc(i)
        if i in m.consts: return f'C:{m.desc(m.consts[i][1])}={m.value(i)}'
        if i in roles: return 'V:' + roles[i]
        if i in m.vars: return f'V:{SC.get(m.vars[i][1])}:{m.desc(m.vars[i][0])}'
        if i not in local: local[i] = f'%{len(local)}'
        return local[i]

    out['iii'] = []
    for op, a in seq:
        if op in NO_RESULT:
            ids, lits = a, []
            if op in LITERALS_FROM:
                ids, lits = a[:LITERALS_FROM[op]], a[LITERALS_FROM[op]:]
            out['iii'].append((OPNAME.get(op, op), tuple(norm(x) for x in ids), tuple(lits)))
        else:
            rt, rid, rest = a[0], a[1], a[2:]
            ids, lits = rest, []
            if op in LITERALS_FROM:
                ids, lits = rest[:LITERALS_FROM[op]], rest[LITERALS_FROM[op]:]
            out['iii'].append((OPNAME.get(op, op), norm(rt), norm(rid), tuple(norm(x) for x in ids), tuple(lits)))
    out['iii_ops'] = [s[0] for s in out['iii']]
    # (iv) barriers
    sem = m.barriers()
    out['iv'] = dict(count=len(sem), all_uniform=all(isinstance(s, int) and s & UNIFORM_MEMORY for s in sem), semantics=sorted(set(sem)))
    # reported only: access chains on the spill buffer, atomics through them
    chains = set()
    for f in m.functions.values():
        for op, a in f:
            if op in (OP['AccessChain'], OP['InBoundsAccessChain']) and a[2] == var:
                chains.add(a[1])
    atomics = 0
    for f in m.functions.values():
        for op, a in f:
            if op in ATOMICS:
                ptr = a[0] if op in (228, 319) else a[2]
                atomics += ptr in chains
    out['chains'], out['atomics'] = len(chains), atomics
    return out


def compare(a_dir, b_dir, variants):
    """[(variant, verdict, detail)] for the variants both folders translated"""
    rows = []
    for v in variants:
        try:
            fa = facts(parse(a_dir / f'{v}.spv'), json.loads((a_dir / f'{v}.res.json').read_text()))
            fb = facts(parse(b_dir / f'{v}.spv'), json.loads((b_dir / f'{v}.res.json').read_text()))
        except FileNotFoundError as e:
            rows.append((v, 'missing', str(e))); continue
        if 'error' in fa or 'error' in fb:
            rows.append((v, 'error', f'nxnative: {fa.get("error", "-")}; swap2: {fb.get("error", "-")}')); continue
        bad = []
        if fa['i'] != fb['i']: bad.append(f'(i) {fa["i"]} vs {fb["i"]}')
        if not (fa['ii_ok'] and fb['ii_ok'] and fa['ii'] == fb['ii'] if fa['version'] == fb['version'] else fa['ii_ok'] and fb['ii_ok']):
            bad.append(f'(ii) {fa["ii"]} vs {fb["ii"]}')
        if fa['iii'] != fb['iii'] or not (fa['nw_in_interface'] and fb['nw_in_interface']):
            bad.append(f'(iii) {fa["iii_ops"]} vs {fb["iii_ops"]}, NumWorkgroups in the interface {fa["nw_in_interface"]} / {fb["nw_in_interface"]}')
        if fa['iv']['count'] != fb['iv']['count'] or not (fa['iv']['all_uniform'] and fb['iv']['all_uniform']):
            bad.append(f'(iv) {fa["iv"]} vs {fb["iv"]}')
        info = (f'v{fa["version"]}/{fb["version"]} wg {fa["i"]} ii {fa["ii"]["storage"]}+{fa["ii"]["block"]} '
                f'iii {len(fa["iii"])} ops iv {fa["iv"]["count"]} barriers {[hex(s) for s in fa["iv"]["semantics"]]} '
                f'chains {fa["chains"]}/{fb["chains"]} atomics {fa["atomics"]}/{fb["atomics"]}')
        rows.append((v, 'same' if not bad else 'DIFFERENT', info if not bad else '; '.join(bad)))
    return rows


def prepare(build):
    if not (SRC / 'games/totk/tools/totk_xlate/Program.cs').is_file():
        sys.exit(f'{SRC}: run prepare_xlate_ns2.py into it first')
    cg = (SWT / 'vendor/ryujinx/src/Ryujinx.Graphics.Shader/CodeGen/Spirv/CodeGenContext.cs').read_text(encoding='utf-8')
    assert 'BufferStorageClass(bool isBuffer)' in cg, f'{SWT} is not a Swap2-Native base'
    assert (SWT / 'vendor/ryujinx/src/Ryujinx.Graphics.Shader/StructuredIr/SharedSpillInfo.cs').is_file()
    prog = (SRC / 'games/totk/tools/totk_xlate/Program.cs').read_text(encoding='utf-8')
    assert 'TOTK_XLATE_SMEM_MAX' in prog and 'RecordSharedSpill' in prog, f'{SRC}: no item 10 in its Program.cs'
    if SW_SRC.exists():
        shutil.rmtree(SW_SRC)
    shutil.copytree(SWT / 'vendor', SW_SRC / 'vendor', ignore=shutil.ignore_patterns('bin', 'obj'))
    shutil.copytree(SRC / 'games', SW_SRC / 'games', ignore=shutil.ignore_patterns('bin', 'obj'))
    print('prepared', SW_SRC, '(vendor from', SWT, '; service from', SRC, ')')
    if build:
        SW_BIN.mkdir(parents=True, exist_ok=True)
        cmd = ['docker', 'run', '--rm', '-v', f'{SW_SRC.as_posix()}:/src:ro', '-v', f'{SW_BIN.as_posix()}:/out', DOTNET,
               'sh', '/src/games/totk/tools/totk_xlate/publish_native.sh', 'dotnet', '--out', '/out']
        with (SW_BIN / 'build.log').open('w') as log:
            r = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, env=dict(os.environ, MSYS_NO_PATHCONV='1'))
        print('build', 'ok' if r.returncode == 0 else f'failed ({r.returncode}), see {SW_BIN / "build.log"}')
        return r.returncode
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('dirs', nargs='*', type=Path, help='<nxnative dir> <swap2 dir>: <variant>.spv and .res.json in both')
    ap.add_argument('--prepare', action='store_true', help='make artifacts/xlate-src-ns2-swap2-spill')
    ap.add_argument('--build', action='store_true', help='with --prepare: publish it into artifacts/xlate-ohos-ns2-swap2-spill')
    ap.add_argument('--keys', type=Path, help='only the variants whose first 16 hex digits are listed')
    ap.add_argument('--tsv', type=Path, help='write variant, verdict, detail')
    a = ap.parse_args()
    if a.prepare:
        return prepare(a.build)
    if len(a.dirs) != 2:
        ap.error('two folders to compare')
    keys = set(a.keys.read_text().split()) if a.keys else None
    variants = sorted(p.name[:-len('.res.json')] for p in a.dirs[0].glob('*.res.json')
                      if (a.dirs[1] / p.name).is_file() and (keys is None or p.name[:16] in keys))
    variants = [v for v in variants if spill_sbuf(json.loads((a.dirs[0] / f'{v}.res.json').read_text()))
                or spill_sbuf(json.loads((a.dirs[1] / f'{v}.res.json').read_text()))]
    rows = compare(a.dirs[0], a.dirs[1], variants)
    if a.tsv:
        a.tsv.write_text(''.join(f'{v}\t{s}\t{d}\n' for v, s, d in rows), encoding='utf-8')
    verdicts = {}
    for _, s, _ in rows:
        verdicts[s] = verdicts.get(s, 0) + 1
    print(f'{len(rows)} spilled modules in both:', ', '.join(f'{k} {n}' for k, n in sorted(verdicts.items())))
    for v, s, d in rows:
        if s != 'same':
            print(f'  {v[:16]} {s}: {d[:300]}')
    if rows:
        print('e.g.', rows[0][0][:16], rows[0][2])
    return 0 if rows and all(s == 'same' for _, s, _ in rows) else 1


if __name__ == '__main__':
    sys.exit(main())
