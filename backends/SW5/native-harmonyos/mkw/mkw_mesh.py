"""Mario Kart World's NVN2 task and mesh shaders as compute kernels (derived from oot/oot_mesh.py; docs/DESIGN-OOT.md,
"网格 / 任务着色器在 Maleoon 上的做法"; MKW: docs/design/P2-shaders.md). Maleoon has no VK_EXT_mesh_shader, so a mesh draw
becomes compute dispatches and an indexed draw (overlay android/gfx/vk_draw.c mesh_draw).

  1. every task ('ts') and mesh ('ms') record of the package (prepared/mkw/shader-split/pkg, mkw_seed.records());
  2. each one's facts and stage memory layout from nxnative's dm/gfx/tools/dmsh_meshstage.py (MIT; info(), memory());
     two groups are only noted, not refused: the mesh shaders with per-primitive attributes (wrapped, the attributes are
     not passed on: per-primitive B is the next round's) and the 8-thread mesh shaders (a shape the wrapper had not met);
  3. translated as compute (arch sm86, the code without its 0x80-byte SPH, local [threads, 1, 1], shared = the stage
     memory) by one python:3.14 container running mkw_seed_in_container.py work (fill_xlate_in_container.py, the seed's
     XLATE_ENV) into <mesh build>/shaders/mkw917504 (a few dozen files: the PC's folder), a second round for the texture
     kinds the kernels sample (oot_mesh.py texture_variants), then spirv-val (mkw/spirv_val_par.sh);
  4. <mesh build>/mesh-info.json: per key the facts the wrapper and the runtime need;
  5. --wrap: tools/mesh_wrap_in_container.py (default modes bytes,inputs,direct,whole,payload) -> <mesh build>/wrapped
     (each mesh kernel with its <key>-meshvs);
  6. --install: the wrapped modules into the volume's seed (/work/seed/mkw917504), refused before the SSA pass is done
     (/work/seed/.ssa-done: spirv_opt_seed.sh must not take them again; the wrapper ran spirv-opt -O itself).
<mesh build>/mesh-report.json records every step. mkw_seed.py --all runs "--wrap" beside the main translation and
"--install" after its SSA pass.

usage: python -B native-harmonyos/mkw/mkw_mesh.py [--jobs N] [--sample N] [--wrap] [--install] [--volume mkw-seed-work]
MKW_MESH_BUILD (default prepared/mkw/mesh-build). Everything it writes is game-derived and stays under prepared/ (ignored)."""
import sys
sys.dont_write_bytecode = True
import argparse, json, os, shutil, struct, time   # noqa: E402
from pathlib import Path   # noqa: E402

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import mkw_seed   # noqa: E402  (records, nvn2_key, SUFFIX, ANSWERS, XLATE_ENV, allocate, docker helpers)

NXNATIVE = mkw_seed.NXNATIVE
sys.path.insert(0, str(NXNATIVE / 'dm' / 'gfx' / 'tools'))
import dmsh_meshstage as meshstage   # noqa: E402

BUILD = mkw_seed.MESH_BUILD
VERSION = mkw_seed.VERSION
SEED = BUILD / 'shaders' / VERSION
TARGETS = {0: '1d', 2: '3d', 3: '1darray', 4: '2darray', 5: '2dms', 6: '2dmsarray', 8: 'cube', 9: 'cubearray', 10: 'buffer'}


def request(key, ctl, code, info, lay, size, answers=None):
    inst = struct.unpack_from('<I', ctl, 0x38)[0]
    a, e = struct.unpack_from('<II', ctl, 0x40)
    answers = answers or mkw_seed.ANSWERS
    return dict(variant=f'{key}-{mkw_seed.pss.suffix(answers)}', stage='cs', arch='sm86', depth_minus_w=True, early_fragment_tests=False,
                c1=code[a:e].hex() if a <= e <= len(code) else '', code_hex=code[0x80:inst].hex(),   # the SPH taken off
                local=[info['threads'], 1, 1], shared=size, stage_memory=lay, **answers)


def texture_variants(shaders):
    """oot_mesh.py's: the variant translated with the texture kind a kernel samples where its default variant's list depends
    on a size query's 2d answer"""
    out = []
    for key, (ctl, code, info, lay, size) in sorted(shaders.items()):
        vv, vk = SEED / f'{key}.vv', SEED / f'{key}-{mkw_seed.SUFFIX}.vk'
        if not vv.is_file() or not vk.is_file():
            continue
        rows = [r.split('\t') for r in vv.read_text().splitlines() if r]
        base = next((r[1] if len(r) > 1 else '' for r in rows if r[0] == f'{key}-{mkw_seed.SUFFIX}'), None)
        if not base:
            continue
        targets = {int(b[5]): int(b[9]) for b in (l.split() for l in vk.read_text().splitlines() if l.startswith('b ')) if int(b[4]) in (9, 13)}
        tex = {}
        for dep in base.split(';'):
            kind, _, rest = dep.partition(':')
            slot, _, value = rest.partition('=')
            if kind == 'tex' and value == '2d' and targets.get(int(slot), 1) in TARGETS:
                tex[slot] = TARGETS[targets[int(slot)]]
        if not tex:
            continue
        answers = dict(mkw_seed.ANSWERS, tex=tex)
        if not (SEED / f'{key}-{mkw_seed.pss.suffix(answers)}.spv').is_file():
            out.append((key, (ctl, code, info, lay, size), answers))
    return out


def run_name(a):
    return 'mkw-seed-mesh-' + (a.volume[len('mkw-seed-'):] if a.volume.startswith('mkw-seed-') else a.volume)


def translate_round(a, tag, todo, rep):
    pdir = BUILD / f'plan-{tag}'
    reqs = [request(key, ctl, code, info, lay, size, answers) for key, (ctl, code, info, lay, size), answers in todo]
    mkw_seed.write_plan(pdir, tag, reqs, 1)
    work = BUILD / 'work'
    if work.exists():
        shutil.rmtree(work)
    al = mkw_seed.allocate(a, f'mesh translate ({tag})')
    services = max(1, min(al['jobs'], len(reqs), 16))
    mounts = [(mkw_seed.UPSTREAM, '/android', True), (mkw_seed.MN / 'tools', '/tools', True), (HERE, '/mkw', True), (pdir, '/in/plan', True),
              (mkw_seed.XLATE.parent, '/in/xlate', True), (mkw_seed.SPIRV_CROSS.parent, '/in/sc', True), (BUILD, '/m', False), (BUILD, '/out', False),
              *mkw_seed.smem_mounts()]   # XLATE_ENV names the plan (TOTK_SMEM_PLAN); a task / mesh request is never planned
    env = dict(mkw_seed.XLATE_ENV, MKW_WORK='/m/work', MKW_SEED_DIR=f'/m/shaders/{VERSION}')
    t0 = time.monotonic()
    code, tail = mkw_seed.run_container(a, f'{run_name(a)}-{tag}', mounts, env, mkw_seed.IMAGE,
                                        ['sh', '-c', f'nice -n 10 python3 /mkw/mkw_seed_in_container.py work {services} && '
                                                     f'python3 /mkw/mkw_seed_in_container.py collect {tag}'],
                                        memory=services * 320 + 256, stage='mesh')
    secs = time.monotonic() - t0
    if a.dry_run:
        return 0
    r = json.loads((BUILD / f'{tag}-translate.json').read_text()) if (BUILD / f'{tag}-translate.json').is_file() else {}
    rep[tag] = dict(requests=len(reqs), translated=r.get('translated'), failed=r.get('failed'), errors=r.get('errors'),
                    services=services, seconds=round(secs), code=code)
    print(f'translated {r.get("translated")} kernels ({tag}), {r.get("failed")} failed, in {secs:.0f} s ({services} translators)')
    for e, names in list((r.get('errors') or {}).items())[:12]:
        print(f'  {len(names):4d}  {e}   e.g. {names[0][:16]}')
    shutil.rmtree(work, ignore_errors=True)
    return code


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--jobs', type=int, default=0, help='processes (default: the probe)')
    ap.add_argument('--sample', type=int, default=0, help='only the first N of each kind (a check)')
    ap.add_argument('--wrap', action='store_true', help='wrap the kernels for the replay (step 5)')
    ap.add_argument('--install', action='store_true', help='copy the wrapped modules into the volume\'s seed (step 6)')
    ap.add_argument('--volume', default='mkw-seed-work')
    ap.add_argument('--dry-run', action='store_true')
    a = ap.parse_args()
    a.containers = a.services = None
    mkw_seed.DRY = a.dry_run
    a.jobs = a.jobs or None
    rep_path = BUILD / 'mesh-report.json'
    if a.install:   # only the install: everything else is done
        rep = json.loads(rep_path.read_text()) if rep_path.is_file() else {}
        wrapped = BUILD / 'wrapped'
        args = mkw_seed.docker_args(f'{run_name(a)}-install', [(a.volume, '/work', False), (wrapped, '/in/wrapped', True), (HERE, '/mkw', True)],
                                    {}, mkw_seed.IMAGE, ['python3', '/mkw/mkw_seed_in_container.py', 'install', '/in/wrapped'])
        if a.dry_run:
            print('$', ' '.join(args)); return 0
        if not wrapped.is_dir() or not any(wrapped.glob('*.spv')):
            print('nothing to install: run --wrap first'); return 1
        r = mkw_seed.subprocess.run(args, capture_output=True, text=True, errors='replace', env=mkw_seed.ENV)
        out = (r.stdout + r.stderr).strip()
        print('install:', out[-400:])
        rep['install'] = dict(code=r.returncode, result=out.splitlines()[-1] if out else '')
        rep_path.write_text(json.dumps(rep, indent=1))
        return r.returncode
    t_all = time.monotonic()
    shaders, infos, refused, notes = {}, {}, {}, {'primitive': [], 'threads8': []}
    for stage, group, ctl, code in mkw_seed.records():
        if stage not in ('ts', 'ms'):
            continue
        key = mkw_seed.nvn2_key(ctl, code)
        if key in shaders or key in refused:
            continue
        info = meshstage.info(ctl, code)
        lay, size = meshstage.memory(info)
        inst = struct.unpack_from('<I', ctl, 0x38)[0]
        if meshstage.own_shared(code[0x80:inst]):
            refused[key] = 'shared memory of its own'
            continue
        shaders[key] = (ctl, code, info, lay, size)
        infos[key] = dict(info, stage_memory=lay, shared=size,
                          vertex=[[n if n is not None else 'pos', c] for n, c in info.get('vertex', [])],
                          primitive=[[n, c] for n, c in info.get('primitive', [])])
        if info.get('primitive'):
            notes['primitive'].append(key[:16])   # wrapped; the per-primitive attributes are not passed on (next round: per-primitive B)
        if info['kind'] == 'ms' and info['threads'] == 8:
            notes['threads8'].append(key[:16])    # a new shape for the wrapper: its result is recorded below
    kinds = {k: sum(1 for v in shaders.values() if v[2]['kind'] == k) for k in ('ts', 'ms')}
    print(f'package: {kinds["ts"]} task, {kinds["ms"]} mesh shaders; refused {len(refused)}; '
          f'{len(notes["primitive"])} with per-primitive attributes, {len(notes["threads8"])} 8-thread mesh shaders')
    if a.dry_run:   # nothing removed or written
        return 0
    if SEED.exists():
        shutil.rmtree(SEED)
    for d in ('wrapped', f'shaders/invalid-{VERSION}'):
        shutil.rmtree(BUILD / d, ignore_errors=True)
    SEED.mkdir(parents=True)
    (BUILD / 'mesh-info.json').write_text(json.dumps(infos, indent=0))
    (SEED / 'sb-align.txt').write_text('256\n')
    rep = dict(task=kinds['ts'], mesh=kinds['ms'], refused=refused, notes=notes,
               shapes={k[:16]: dict(kind=v[2]['kind'], threads=v[2]['threads'], max_v=v[2].get('max_v'), max_p=v[2].get('max_p'),
                                    task=v[2].get('task'), payload=v[2]['payload'], shared=v[4], primitive=len(v[2].get('primitive') or []))
                       for k, v in sorted(shaders.items())})
    todo = [(k, v, None) for k, v in sorted(shaders.items())]
    if a.sample:
        per = {}
        todo = [t for t in todo if len(per.setdefault(t[1][2]['kind'], [])) < a.sample and not per[t[1][2]['kind']].append(t)]
    rounds = {}
    if todo and translate_round(a, 'mesh', todo, rounds):
        return 1
    more = [] if a.dry_run else texture_variants(dict((k, v) for k, v, _ in todo))
    if more:
        print(f'{len(more)} more variants for the texture kinds the kernels sample: ' + ' '.join(k[:16] for k, _, _ in more))
        if translate_round(a, 'mesh2', more, rounds):
            return 1
    rep['translate'] = rounds
    al = mkw_seed.allocate(a, 'mesh spirv-val')
    code, tail = mkw_seed.run_container(a, f'{run_name(a)}-val', [(BUILD, '/m', False), (HERE, '/mkw', True)], {}, mkw_seed.TOOLS,
                                        ['sh', '/mkw/spirv_val_par.sh', f'/m/shaders/{VERSION}', str(al['jobs'])], stage='mesh')
    print('spirv-val:', tail[-1] if tail else '')
    val = BUILD / 'shaders' / 'spirv-val.txt'
    rep['spirv_val'] = dict(code=code, last=tail[-1] if tail else '', invalid=val.read_text().splitlines() if val.is_file() else [])
    if a.wrap and not a.dry_run:
        al = mkw_seed.allocate(a, 'mesh wrap')
        jobs = max(1, min(al['jobs'], len(shaders)))
        t0 = time.monotonic()
        code, tail = mkw_seed.run_container(a, f'{run_name(a)}-wrap', [(BUILD, '/m', False), (mkw_seed.MN / 'tools', '/tools', True),
                                                                       (mkw_seed.SPIRV_CROSS.parent, '/in/sc', True)], {}, mkw_seed.TOOLS,
                                            ['nice', '-n', '10', 'python3', '/tools/mesh_wrap_in_container.py', f'/m/shaders/{VERSION}', '/m/wrapped',
                                             '/m/mesh-info.json', '/in/sc/spirv-cross', str(jobs)], memory=jobs * 512 + 512, stage='mesh')
        print('\n'.join(tail[-20:]))
        wj = BUILD / 'wrapped' / 'wrapped.json'
        w = json.loads(wj.read_text()) if wj.is_file() else {}
        rep['wrap'] = dict(code=code, jobs=jobs, seconds=round(time.monotonic() - t0), done=len(w.get('done') or []),
                           failed=w.get('failed'), census=w.get('census'), tail=tail[-12:],
                           threads8={k: ('wrapped' if any(d.startswith(k) for d in w.get('done') or []) else
                                         next((e for d, e in w.get('failed') or [] if d.startswith(k)), 'not wrapped'))
                                     for k in notes['threads8']},
                           meshvs=sorted(p.name[:16] for p in (BUILD / 'wrapped').glob('*-meshvs.spv')))
        if code:
            rep_path.write_text(json.dumps(rep, indent=1)); return 1
    rep['seconds'] = round(time.monotonic() - t_all)
    rep_path.write_text(json.dumps(rep, indent=1))
    return 0


if __name__ == '__main__':
    sys.exit(main())
