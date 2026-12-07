"""The static shared-memory gate of a seed folder (docs/design/P2-spill.md 5.3.9; P2-spill-impl.md 5.2 item 3): every
module's Workgroup storage (the OpVariables of storage class Workgroup, summed by their types' sizes), read from the
SPIR-V itself, not from the facts (an HMMA scratch array can add to the declared size, and Lib / Effect / Layout shaders
were not in the design's scan). Maleoon builds no pipeline with more than 32 KB of it (45.5 KB failed,
docs/DESIGN-OOT.md), so a module above --limit fails the gate and, with --move, is set aside with its .vk into --aside;
its row leaves its key's .vv (the original .vv is kept in --aside; a .vv left with no row goes too), so the replay takes
the variant for one not in the seed: one [shader-miss] and one shader request a variant, and the dispatch skipped
(vk_shader.c), instead of a .vv row whose module is missing (vk_shader.c "SPIR-V or reflection missing"). Then the whole
seed is checked: every .vv row has its .spv and .vk, every .spv its .vk and every .vk its .spv, every mesh kernel (a .vk
"mesh 7" line) its <key>-meshvs.spv / .vk.

The shared memory spill (P2-spill.md 5.3.6-5.3.8; tools/ns2_request.py): a module whose .vk has a "spill <slice> <left>
<abi>" line must have exactly one binding of kind RB_SPILL (25), one writable storage buffer (the runtime refuses any
other), and that one line, be a compute module (stage 5, no mesh line), abi 1, a positive whole-word slice, its storage
buffer variable Coherent, NumWorkgroups in its entry point's interface, every OpControlBarrier's semantics with
UniformMemory (0x40), every OpMemoryBarrier that orders WorkgroupMemory (0x100) with it too, and the Workgroup bytes left
the line's <left>;
the atomics on the spill buffer are counted (0 expected: MKW's 168 have none, and a narrow store's compare-and-swap helper
would show here). A kind-25 binding without the line fails too, as does a storage buffer the reflection left of kind 0
(ns2_kinds missed it: the runtime binds 256 bytes of zeros) and a kind past RB_SPILL (the runtime refuses the module).
--plan: the smem_plan.tsv (mkw/smem_plan-mkw917504.tsv) each planned key's compute modules are checked against: B spilled,
S and P not (S within its proven bytes), and with --mode fill a P key over --limit spilled (the device fill's fallback,
P2-spill.md 5.3.5); a module that spilled without a plan row is listed (the translator's fallback took it), not failed.

Pure Python (python:3.14 container or the PC), no spirv-tools:
  python3 smem_gate.py <seed dir> [--limit 32768] [--aside DIR] [--move] [--tsv OUT] [--json OUT] [--audit OUT]
                       [--map shader_map.tsv] [--facts facts.tsv] [--k48 k48.txt] [--plan smem_plan.tsv] [--mode seed|fill]
                       [--only LIST]
--tsv: the modules over --limit: key16, key64, variant, local, the facts' shared bytes, the SPIR-V's Workgroup bytes,
Workgroup variables, the source (shader_map.tsv column 5), whether the key is in k48.txt (the base game's 168 48 KB
kernels), then the plan's class, the spill slice, OpControlBarriers, atomics on the spill buffer ('-' where none applies).
--audit: every compute module (stage 5, task and mesh kernels too): key16, key64, variant, kind (cs / task / mesh), local,
class, Workgroup bytes, Workgroup variables, slice, left, barriers, barriers with UniformMemory, spill atomics.
--only LIST: scan only the modules listed (one .spv name a line: a device fill's new modules, P2-spill.md 5.3.5 layer 3);
the whole-seed check still covers everything.
Exit 0 clean; 3 the seed is inconsistent (or a module unreadable); 5 a spill / binding kind / plan check failed; 4 a module
is over --limit (moved or not: after the spill none should be)."""
import argparse, json, os, re, shutil, struct, sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ns2_request   # noqa: E402  (RB_SPILL, RB_LAST, load_smem_plan)

WORKGROUP = 4
OP_ENTRY, OP_BOOL, OP_INT, OP_FLOAT, OP_VEC, OP_MAT, OP_ARRAY, OP_STRUCT, OP_PTR, OP_CONST, OP_VAR = 15, 20, 21, 22, 23, 24, 28, 30, 32, 43, 59
OP_DECORATE, OP_MEMBER_DECORATE, OP_CONTROL_BARRIER, OP_MEMORY_BARRIER, OP_ATOMIC_STORE, OP_FLAG_CLEAR = 71, 72, 224, 225, 228, 319
POINTER_OPS = {65, 66, 67, 70, 83}    # OpAccessChain, OpInBoundsAccessChain, OpPtrAccessChain, OpInBoundsPtrAccessChain, OpCopyObject
ATOMICS = (set(range(227, 243)) - {OP_ATOMIC_STORE}) | {318, 5614, 5615, 6035}   # result type, result, pointer, ...
DEC_BUILTIN, DEC_COHERENT, DEC_BINDING, DEC_SET = 11, 23, 33, 34
BUILTIN_NUM_WORKGROUPS = 24
UNIFORM_MEMORY, WORKGROUP_MEMORY = 0x40, 0x100
VARIANT = re.compile(r'^([0-9a-f]{64})-[0-9a-f]{12}$')


def analyse(b):
    """One module's facts: Workgroup bytes and variables, OpControlBarrier semantics (values; None when not a constant),
    descriptor variables {(set, binding): [ids]}, Coherent ids (variables, or a struct with a Coherent member), whether an
    entry point's interface has a NumWorkgroups variable, and the atomics by the variable their pointer comes from."""
    n = len(b) // 4
    w = struct.unpack_from(f'<{n}I', b)
    if n < 5 or w[0] != 0x07230203:
        raise ValueError('not SPIR-V')
    size, const, ptr = {}, {}, {}
    total = nvars = 0
    deco, member_coherent, interface, var_type = {}, set(), set(), {}
    barriers, membarriers, base, atom_vars = [], [], {}, []
    i = 5
    while i < n:
        op, wc = w[i] & 0xffff, w[i] >> 16
        if wc == 0 or i + wc > n:
            raise ValueError(f'bad instruction at word {i}')
        a = w[i + 1:i + wc]
        if op == OP_BOOL:
            size[a[0]] = 4
        elif op in (OP_INT, OP_FLOAT):
            size[a[0]] = a[1] // 8
        elif op in (OP_VEC, OP_MAT):
            size[a[0]] = size.get(a[1], 0) * a[2]
        elif op == OP_ARRAY:
            size[a[0]] = size.get(a[1], 0) * const.get(a[2], 0)
        elif op == OP_STRUCT:
            size[a[0]] = sum(size.get(m, 0) for m in a[1:])
        elif op == OP_PTR:
            ptr[a[0]] = (a[1], a[2])
        elif op == OP_CONST and len(a) >= 3:
            const[a[1]] = a[2]
        elif op == OP_VAR and len(a) >= 3:
            var_type[a[1]] = a[0]; base[a[1]] = a[1]
            if a[2] == WORKGROUP:
                nvars += 1
                total += size.get(ptr.get(a[0], (0, 0))[1], 0)
        elif op == OP_DECORATE and len(a) >= 2:
            deco.setdefault(a[0], {})[a[1]] = a[2] if len(a) > 2 else True
        elif op == OP_MEMBER_DECORATE and len(a) >= 3 and a[2] == DEC_COHERENT:
            member_coherent.add(a[0])
        elif op == OP_ENTRY:
            for j in range(2, len(a)):   # the name: a nul-terminated string in whole words, then the interface ids
                if any(((a[j] >> s) & 0xff) == 0 for s in (0, 8, 16, 24)):
                    interface.update(a[j + 1:])
                    break
        elif op in POINTER_OPS and len(a) >= 3 and a[2] in base:
            base[a[1]] = base[a[2]]
        elif op == OP_CONTROL_BARRIER and len(a) >= 3:
            barriers.append(a[2])
        elif op == OP_MEMORY_BARRIER and len(a) >= 2:
            membarriers.append(a[1])
        elif op in ATOMICS and len(a) >= 3:
            atom_vars.append(base.get(a[2]))
        elif op in (OP_ATOMIC_STORE, OP_FLAG_CLEAR) and a:
            atom_vars.append(base.get(a[0]))
        i += wc
    descriptors, coherent = {}, set()
    for v, t in var_type.items():
        d = deco.get(v, {})
        if DEC_BINDING in d:
            descriptors.setdefault((d.get(DEC_SET, 0), d[DEC_BINDING]), []).append(v)
        if d.get(DEC_COHERENT) or ptr.get(t, (0, 0))[1] in member_coherent:
            coherent.add(v)
    num_wg = any(deco.get(v, {}).get(DEC_BUILTIN) == BUILTIN_NUM_WORKGROUPS for v in interface)
    return dict(workgroup=total, variables=nvars, barriers=[const.get(s) for s in barriers],
                membarriers=[const.get(s) for s in membarriers], descriptors=descriptors,
                coherent=coherent, num_workgroups=num_wg, atom_vars=atom_vars)


def workgroup(b):
    """(bytes, variables) of a module's Workgroup storage."""
    m = analyse(b)
    return m['workgroup'], m['variables']


def vk_read(vk):
    """A .vk as the gate needs it: stage, local ('XxYxZ'), the mesh line, the spill lines (fields), the b lines as
    (binding, dtype, kind, count, rw)."""
    out = dict(stage=None, local='', mesh=None, spill=[], binds=[])
    if vk.is_file():
        for line in vk.read_text(errors='replace').splitlines():
            if line.startswith('stage '):
                out['stage'] = int(line.split()[1])
            elif line.startswith('local '):
                out['local'] = 'x'.join(line.split()[1:4])
            elif line.startswith('mesh '):
                out['mesh'] = line.split()
            elif line.startswith('spill ') or line == 'spill':
                out['spill'].append(line.split()[1:])
            elif line.startswith('b '):
                f = line.split()[1:]
                if len(f) >= 8 and all(re.match(r'^-?\d+$', x) for x in f[:8]):
                    out['binds'].append((int(f[0]), int(f[2]), int(f[3]), int(f[1]), int(f[7])))
    return out


def vk_info(vk):
    v = vk_read(vk)
    return v['stage'], v['local'], v['mesh']


def spill_check(m, v):
    """(the spill facts of one module, its problems): P2-spill.md 5.3.9 item 2, item 3, the kinds the runtime refuses"""
    spill_binds = [b for b in v['binds'] if b[2] == ns2_request.RB_SPILL]
    probs = []
    for binding, dtype, kind, _count, _rw in v['binds']:
        if kind == 0 and dtype == ns2_request.STORAGE_BUFFER:
            probs.append(f'binding {binding}: a storage buffer of kind 0 (unclassified; ns2_kinds)')
        elif kind > ns2_request.RB_LAST or kind < 0:
            probs.append(f'binding {binding}: kind {kind} (the runtime refuses kinds past {ns2_request.RB_LAST})')
    facts = None
    if v['spill'] or spill_binds:
        f = v['spill'][0] if v['spill'] else []
        nums = [int(x) for x in f] if len(f) == 3 and all(re.match(r'^\d+$', x) for x in f) else None
        slice_, left, abi = nums if nums else (None, None, None)
        sbuf_vars = m['descriptors'].get((0, spill_binds[0][0]), []) if spill_binds else []
        sv = sbuf_vars[0] if len(sbuf_vars) == 1 else None
        uniform = sum(1 for s in m['barriers'] if s is not None and s & UNIFORM_MEMORY)
        atomics = sum(1 for x in m['atom_vars'] if sv is not None and x == sv)
        facts = dict(slice=slice_, left=left, abi=abi, barriers=len(m['barriers']), barriers_uniform=uniform, spill_atomics=atomics,
                     memory_barriers=len(m['membarriers']))
        if len(v['spill']) != 1:
            probs.append(f'{len(v["spill"])} spill lines' if v['spill'] else f'{len(spill_binds)} spill binding(s) without a spill line')
        if nums is None and v['spill']:
            probs.append(f'spill line {" ".join(f)!r}: not "spill <slice> <left> <abi>"')
        if nums and (abi != ns2_request.SPILL_ABI or slice_ <= 0 or slice_ % 4):
            probs.append(f'spill {slice_} {left} {abi}: abi {ns2_request.SPILL_ABI} and a positive whole-word slice expected')
        if len(spill_binds) != 1:
            probs.append(f'{len(spill_binds)} spill bindings (kind {ns2_request.RB_SPILL})')
        elif spill_binds[0][1:2] + spill_binds[0][3:] != (ns2_request.STORAGE_BUFFER, 1, 1):   # vk_spill.h kind_bad: the runtime refuses it
            b = spill_binds[0]
            probs.append(f'spill binding {b[0]}: dtype {b[1]}, count {b[3]}, rw {b[4]} (one writable storage buffer expected)')
        if v['stage'] != 5 or v['mesh']:
            probs.append(f'spill on stage {v["stage"]}' + (' with a mesh line' if v['mesh'] else ''))
        if spill_binds and sv is None:
            probs.append(f'binding {spill_binds[0][0]} of set 0: {len(sbuf_vars)} variables')
        elif sv is not None and sv not in m['coherent']:
            probs.append('the spill buffer is not Coherent')
        if not m['num_workgroups']:
            probs.append('NumWorkgroups is not in the entry point interface')
        if uniform != len(m['barriers']):
            probs.append(f'{len(m["barriers"]) - uniform} of {len(m["barriers"])} OpControlBarrier without UniformMemory (0x40)')
        # OpMemoryBarrier (MEMBAR, GroupMemoryBarrier): one that orders workgroup memory must order the spill buffer too
        mem_bad = [s for s in m['membarriers'] if s is None or (s & WORKGROUP_MEMORY and not s & UNIFORM_MEMORY)]
        if mem_bad:
            probs.append(f'{len(mem_bad)} of {len(m["membarriers"])} OpMemoryBarrier with WorkgroupMemory (0x100) without UniformMemory (0x40)')
        if nums and m['workgroup'] != left:
            probs.append(f'{m["workgroup"]} bytes of Workgroup storage left, the spill line says {left}')
    return facts, probs


def table(path, sep_json=False):
    out = {}
    if path and Path(path).is_file():
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            if not line or line.startswith('#'):
                continue
            c = line.split('\t')
            if sep_json:
                out[c[0]] = json.loads(c[1])
            elif len(c) >= 5 and len(c[3]) == 16:
                out.setdefault(c[3], c[4])
    return out


def plan_check(plan, mode, mods, limit, whole):
    """mods: {variant: (workgroup bytes, spilled)} of the scanned plain compute modules -> (mismatches, unplanned spills,
    planned keys with no module (whole-seed scans only), counts by class)"""
    by_key = {}
    for variant, info in mods.items():
        by_key.setdefault(variant[:64], []).append((variant, *info))
    bad, unplanned, by_class = [], [], {}
    for key, rows in sorted(by_key.items()):
        p = plan.get(key)
        if p is None:
            unplanned += [variant for variant, wg, spilled in rows if spilled]
            continue
        cls = p['class']
        by_class[cls] = by_class.get(cls, 0) + len(rows)
        for variant, wg, spilled in rows:
            want = cls == 'B' or (cls == 'P' and mode == 'fill' and p['declared'] > limit)
            if spilled != want:
                bad.append(f'{variant}: class {cls} ({mode}) {"spilled" if spilled else "not spilled"}')
            elif cls == 'S' and wg > p['shared']:
                bad.append(f'{variant}: class S, {wg} bytes of Workgroup storage over the proven {p["shared"]}')
    absent = sorted(k for k in plan if k not in by_key) if whole else []
    return bad, unplanned, absent, by_class


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('seed', type=Path)
    ap.add_argument('--limit', type=int, default=32768)
    ap.add_argument('--aside', type=Path)
    ap.add_argument('--move', action='store_true', help='set the modules above the limit aside (else only report them)')
    ap.add_argument('--tsv', type=Path)
    ap.add_argument('--json', type=Path)
    ap.add_argument('--audit', type=Path, help='every compute module: Workgroup bytes, class, spill, barriers')
    ap.add_argument('--map', help='shader_map.tsv (the source column)')
    ap.add_argument('--facts', help='facts.tsv (the shared bytes the control section declares)')
    ap.add_argument('--k48', help='k48.txt (keys, one a line)')
    ap.add_argument('--plan', help='smem_plan.tsv: check each planned key\'s compute modules against its class')
    ap.add_argument('--mode', choices=ns2_request.MODES, default='seed', help='the plan mode the modules were translated in')
    ap.add_argument('--only', type=Path, help='scan only the modules listed (one .spv name a line)')
    a = ap.parse_args()
    seed = a.seed
    src, facts = table(a.map), table(a.facts, True)
    k48 = set(Path(a.k48).read_text().split()) if a.k48 and Path(a.k48).is_file() else set()
    k48 = {k[:16] for k in k48}
    plan = ns2_request.load_smem_plan(a.plan) if a.plan else None
    only = None
    if a.only:
        only = {l.strip() for l in a.only.read_text().splitlines() if l.strip().endswith('.spv')}
    over, hist, bad = [], {}, []
    spilled, failed, audit, plan_mods = [], {}, [], {}
    for spv in sorted(seed.glob('*.spv')):
        if only is not None and spv.name not in only:
            continue
        try:
            m = analyse(spv.read_bytes())
        except ValueError as e:
            bad.append(f'{spv.name}: {e}'); continue
        nbytes, nvars = m['workgroup'], m['variables']
        if nbytes:
            b = '>32K' if nbytes > 32768 else '>16K' if nbytes > 16384 else '>4K' if nbytes > 4096 else '<=4K'
            hist[b] = hist.get(b, 0) + 1
        stem = spv.name[:-4]
        key = stem.split('-')[0]
        v = vk_read(spv.with_suffix('.vk'))
        sf, probs = spill_check(m, v)
        if probs:
            failed[stem] = probs
        cls = (plan.get(key) or {}).get('class', '-') if plan else '-'
        if sf:
            spilled.append(dict(variant=stem, **sf))
        if v['stage'] == 5:
            kind = 'task' if v['mesh'] and v['mesh'][1:2] == ['6'] else 'mesh' if v['mesh'] else 'cs'
            audit.append([key[:16], key, stem, kind, v['local'], cls, nbytes, nvars, *(
                [sf['slice'], sf['left'], sf['barriers'], sf['barriers_uniform'], sf['spill_atomics']] if sf else
                ['-', '-', len(m['barriers']), sum(1 for s in m['barriers'] if s is not None and s & UNIFORM_MEMORY), '-'])])
            if kind == 'cs' and VARIANT.match(stem):
                plan_mods[stem] = (nbytes, bool(sf))
        if nbytes > a.limit:
            over.append(dict(key16=key[:16], key64=key, variant=stem, local=v['local'], shared=(facts.get(key[:16]) or {}).get('shared'),
                             workgroup=nbytes, variables=nvars, source=src.get(key[:16], ''), k48=key[:16] in k48,
                             stage=v['stage'], mesh=bool(v['mesh']), cls=cls, slice=sf['slice'] if sf else '-',
                             barriers=len(m['barriers']), spill_atomics=sf['spill_atomics'] if sf else '-'))
    moved_vv, emptied_vv = 0, 0
    if a.move and over:
        if not a.aside:
            sys.exit('--move needs --aside')
        a.aside.mkdir(parents=True, exist_ok=True)
        by_key = {}
        for o in over:
            by_key.setdefault(o['key64'], set()).add(o['variant'])
            for ext in ('.spv', '.vk'):
                p = seed / f'{o["variant"]}{ext}'
                if p.is_file():
                    shutil.move(str(p), str(a.aside / p.name))
        for key, variants in sorted(by_key.items()):
            vv = seed / f'{key}.vv'
            if not vv.is_file():
                continue
            shutil.copyfile(vv, a.aside / vv.name)
            rows = [r for r in vv.read_text().splitlines() if r]
            keep = [r for r in rows if r.split('\t', 1)[0] not in variants]
            moved_vv += 1
            if keep:
                tmp = vv.with_suffix('.vv-gate'); tmp.write_text('\n'.join(keep) + '\n'); os.replace(tmp, vv)
            else:
                vv.unlink(); emptied_vv += 1
    # the whole seed, after the move
    spvs = {p.name[:-4] for p in seed.glob('*.spv')}
    vks = {p.name[:-3] for p in seed.glob('*.vk')}
    dangling, rows = [], 0
    for vv in sorted(seed.glob('*.vv')):
        for r in vv.read_text().splitlines():
            if not r:
                continue
            rows += 1
            v = r.split('\t', 1)[0]
            if v not in spvs or v not in vks:
                dangling.append(v)
    no_vk = sorted(spvs - vks)
    no_spv = sorted(vks - spvs)
    mesh_missing, mesh_kernels = [], 0
    for stem in sorted(vks):
        stage, local, mesh = vk_info(seed / f'{stem}.vk')
        if mesh and mesh[1] == '7':
            mesh_kernels += 1
            k = stem.split('-')[0]
            if f'{k}-meshvs' not in spvs or f'{k}-meshvs' not in vks:
                mesh_missing.append(stem)
    res = dict(seed=str(seed), limit=a.limit, modules=len(spvs), over=len(over), moved=bool(a.move and over),
               over_in_k48=sum(1 for o in over if o['k48']), k48=len(k48), k48_not_over=sorted(k48 - {o['key16'] for o in over}),
               vv_rewritten=moved_vv, vv_emptied=emptied_vv, workgroup_histogram=hist, unreadable=bad,
               vv_rows=rows, dangling_vv_rows=dangling, spv_without_vk=no_vk, vk_without_spv=no_spv,
               mesh_kernels=mesh_kernels, mesh_without_meshvs=mesh_missing,
               over_sources={s: sum(1 for o in over if o['source'].split('#')[0] == s)
                             for s in sorted({o['source'].split('#')[0] for o in over})},   # by archive (each record's place is in the tsv)
               over_workgroup={str(b): sum(1 for o in over if o['workgroup'] == b) for b in sorted({o['workgroup'] for o in over})},
               over_local={l: sum(1 for o in over if o['local'] == l) for l in sorted({o['local'] for o in over})})
    # the spill (P2-spill.md 5.3.9 items 2-4): new keys after the first version's
    res.update(scanned=len(only) if only is not None else None,
               spilled=len(spilled), spill_slices={str(s): sum(1 for x in spilled if x['slice'] == s) for s in sorted({x['slice'] for x in spilled if x['slice'] is not None})},
               spill_barriers=sum(x['barriers'] for x in spilled), spill_barriers_uniform=sum(x['barriers_uniform'] for x in spilled),
               spill_modules_with_barriers=sum(1 for x in spilled if x['barriers']), spill_atomics=sum(x['spill_atomics'] for x in spilled),
               check_failed=failed)
    if plan is not None:
        mismatch, unplanned, absent, by_class = plan_check(plan, a.mode, plan_mods, a.limit, only is None)
        res.update(plan=dict(path=a.plan, mode=a.mode, keys=len(plan), modules_by_class=by_class, mismatch=mismatch,
                             spilled_unplanned=unplanned, keys_absent=absent))
    if a.tsv:
        cols = ['key16', 'key64', 'variant', 'local', 'shared', 'workgroup', 'variables', 'source', 'k48', 'cls', 'slice', 'barriers', 'spill_atomics']
        a.tsv.write_text('\t'.join(cols) + '\n' + ''.join('\t'.join(str(o[c]) for c in cols) + '\n' for o in over))
    if a.audit:
        cols = ['key16', 'key64', 'variant', 'kind', 'local', 'class', 'workgroup', 'variables', 'slice', 'left', 'barriers',
                'barriers_uniform', 'spill_atomics']
        a.audit.write_text('\t'.join(cols) + '\n' + ''.join('\t'.join(str(x) for x in r) + '\n' for r in audit))
    if a.json:
        a.json.write_text(json.dumps(dict(res, oversize=over, spill_modules=spilled), indent=1))
    show = {k: (v if not isinstance(v, list) or len(v) < 12 else f'{len(v)} items') for k, v in res.items() if k not in ('plan', 'check_failed')}
    show['check_failed'] = len(failed)
    if plan is not None:
        show['plan'] = {k: (v if not isinstance(v, list) or len(v) < 12 else f'{len(v)} items') for k, v in res['plan'].items()}
    print(json.dumps(show))
    for stem, probs in sorted(failed.items())[:20]:
        print(f'  {stem}: {"; ".join(probs)}')
    if plan is not None:
        for x in res['plan']['mismatch'][:20]:
            print(f'  plan: {x}')
    if bad or dangling or no_vk or no_spv or mesh_missing:
        return 3
    if failed or (plan is not None and res['plan']['mismatch']):
        return 5
    return 4 if over else 0


if __name__ == '__main__':
    sys.exit(main())
