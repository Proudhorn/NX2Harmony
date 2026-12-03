"""Lavapipe differential of the TRANSLATOR's slice base on game kernels that see their slice (docs/design/P2-spill.md
5.3.9; the P2 review's point that Mario Kart World's 168 skinning kernels cannot see a wrong slice mapping: they address
their shared array by the global invocation number, so different workgroups never meet in it, and they read only
WorkgroupId.x, so a y / z split is an empty test for them; spill_e2e.py says so in its report).

Here other compute kernels of Mario Kart World 1.8.0 and Ocarina of Time (the A2' set: xlate_regress.py force, every
compute kernel with smem_max=1) whose shared memory is indexed by the invocation's place IN its workgroup: every
workgroup uses the same words, so two workgroups that share a slice while they run corrupt each other. Each picked
request is translated twice by the translator under test, through the production fill path
(tools/fill_xlate_in_container.py: vk_reflect, ns2_kinds, the "spill" line): plain (smem_max 0, the shared array in
Workgroup storage) and spilled (smem_max 1, the array in the spill buffer, Swap2-Native's slice base). csrun2.c runs both
on the same pseudo-random inputs, binding the spill buffer and splitting the dispatch with the runtime's own functions
(overlay/android/gfx/vk_spill.h).

Cases per kernel (the spilled module with its buffer filled 0xcd, E also 0x00), each against the plain module on the
same grid:
  O1     plain, LP_NUM_THREADS=1: the plain module is deterministic here (else the kernel is not judged)
  E      K = the workgroups (4 x 2 x 2): one command
  z/y/x  the runtime's three split rules: 2 x 2 x 6 with K 8 (3 commands), 3 x 6 x 2 with K 6 (6), 7 x 2 x 2 with K 3 (12)
  W1     one slice, one vkCmdDispatch, LP_NUM_THREADS=1 (workgroups one after another)
  W2     NEGATIVE control: two slices for 16 workgroups, 8 threads: workgroups two apart share a slice while running.
         Expected to differ for a kernel that keeps data in its slice across a barrier: the comparison sees slice
         collisions in the translator's own spill code
  NEGx/NEGy/NEGz  NEGATIVE controls of the split: x / y / z's commands with their bases dropped (reported: a kernel that
         ignores an axis cannot show it)
Verdict per kernel: E, z, y, x and W1 equal to the plain module (every storage buffer and storage image byte for byte)
and the kernel did something (words its outputs changed). Overall: every judged kernel passes, and W2 differs for at
least one of them (else the set proves nothing about slices).

SPIR-V 1.5 kernels: the A2' set's 54 are all ones whose global memory goes through the memory pool table (device
addresses, RB_GMEM), which csrun2 cannot build; the structure of their spill (StorageBuffer + Block, NumWorkgroups in the
interface) is checked by xlate_regress.py force and the gate.

  docker run --rm -v <this project>:/repo -v <totk-android>:/android:ro \\
      -v <the main tree>/prepared/mkw/seed-build/spirv-cross:/sc:ro mng-vk-host:lavapipe \\
      python3 /repo/native-harmonyos/tools/mesh_selftest/spill_game_diff.py [--keys 16hex,...] [--out DIR] [--jobs N]
The requests: prepared/mkw/spill/t1/force/requests.jsonl (game-derived, git-ignored); the translator:
artifacts/xlate-ohos-ns2-spill/totk_xlate; --jobs defaults to the CPUs free now / 4."""
import argparse
import hashlib
import json
import os
import random
import struct
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
WT = HERE.parents[2]
REQUESTS = WT / 'prepared/mkw/spill/t1/force/requests.jsonl'
XLATE = WT / 'artifacts/xlate-ohos-ns2-spill/totk_xlate'
FILL = WT / 'native-harmonyos/tools/fill_xlate_in_container.py'
SPIRV_CROSS = Path('/sc/spirv-cross')
# mkw_seed.py XLATE_ENV without the plan and the fallback (smem_max decides here)
XLATE_ENV = dict(TOTK_XLATE_SB_ALIGN='256', TOTK_VK_DEPS='queried', TOTK_XLATE_POOL_SET='2', TOTK_XLATE_POOL_TEX='33068',
                 TOTK_XLATE_POOL_SAMP='4096', TOTK_XLATE_DRAW_PARAMS='1')
# shared memory indexed by the invocation's place in its workgroup, storage buffer or storage image outputs, set 0 only
# (A2' set): 0eb2d7a3 32 x 8 x 1 with narrow stores (compare-and-swap on the spill buffer), 13e45b20 4 x 4 x 4 writing 3D
# images, 3e72f1b1 256 x 1 x 1 one barrier, e697fe65 and 6e01045e 16 x 16 x 1 one barrier; b54a37f9 (no barrier),
# f8965bff (192 x 1 x 1) and 908e359f (16 x 16 x 1, 4.5 KB) are tried too and reported when they cannot be judged on these
# inputs. Left out: 1b773c43's family (atomics on the spill buffer: loops bounded by its inputs ran minutes a dispatch on
# random data), 4d5b7186 (a cube array texture csrun2 does not make)
PICK = ['0eb2d7a3bfe3b555', '13e45b2011069fdf', '3e72f1b1061c7004', 'e697fe655b1e24bd', '6e01045e823cd37a',
        'b54a37f922266528', 'f8965bffbdf51d78', '908e359f1f05b584']
LP = '4'
UBO_BYTES, SBUF_BYTES = 65536, 1 << 18
IMG = {1: ('2d', '64x64x1'), 2: ('3d', '16x16x16')}            # vk_reflect image_target -> csrun2 storage image
TEX = {1: '2d', 2: '3d', 4: '2da'}                            # -> csrun2 texture (RGBA8 / float sampled types only)
KINDS_OK = {1, 2, 3, 4, 5, 6, 7, 8, 11, 13, 15, 25}
# name: (grid, K (None: the workgroups), mode, LP_NUM_THREADS, plain?)
CASES = {
    'O':    ((4, 2, 2), None, 'whole', LP, True),
    'O1':   ((4, 2, 2), None, 'whole', '1', True),
    'Oz':   ((2, 2, 6), None, 'whole', LP, True),
    'Oy':   ((3, 6, 2), None, 'whole', LP, True),
    'Ox':   ((7, 2, 2), None, 'whole', LP, True),
    'E':    ((4, 2, 2), None, 'direct', LP, False),
    'E00':  ((4, 2, 2), None, 'direct', LP, False),
    'z':    ((2, 2, 6), 8, 'direct', LP, False),
    'y':    ((3, 6, 2), 6, 'direct', LP, False),
    'x':    ((7, 2, 2), 3, 'direct', LP, False),
    'W1':   ((4, 2, 2), 1, 'whole', '1', False),
    'W2':   ((4, 2, 2), 2, 'whole', '8', False),
    'Ob':   ((32, 4, 1), None, 'whole', LP, True),
    'W2b':  ((32, 4, 1), 2, 'whole', '16', False),
    'NEGz': ((2, 2, 6), 8, 'nobase', LP, False),
    'NEGy': ((3, 6, 2), 6, 'nobase', LP, False),
    'NEGx': ((7, 2, 2), 3, 'nobase', LP, False),
}
REF = {'W2b': 'Ob', 'O1': 'O', 'E': 'O', 'E00': 'O', 'z': 'Oz', 'y': 'Oy', 'x': 'Ox', 'W1': 'O', 'W2': 'O', 'NEGz': 'Oz', 'NEGy': 'Oy', 'NEGx': 'Ox'}
MUST_EQUAL = ['E', 'E00', 'z', 'y', 'x', 'W1']
EXPECT_CMDS = {'E': 1, 'E00': 1, 'z': 3, 'y': 6, 'x': 12, 'W1': 1, 'W2': 1}


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError(f'{" ".join(map(str, cmd))}\n{r.stdout[-2000:]}{r.stderr[-2000:]}')
    return r.stdout


def translate(reqs, tmp):
    """{variant: {'plain': (spv path, vk text), 'spill': ...}} through fill_xlate_in_container.py (the production path)"""
    out = {}
    for mode, smm in (('plain', 0), ('spill', 1)):
        rd, sd, od = tmp / f'req-{mode}', tmp / f'seed-{mode}', tmp / f'out-{mode}'
        for d in (rd, sd, od):
            d.mkdir()
        for rq in reqs:
            (rd / f'{rq["variant"]}.json').write_text(json.dumps(dict(rq, smem_max=smm)))
        log = run(['python3', str(FILL), str(rd), str(sd), str(od), str(XLATE), str(SPIRV_CROSS)], env=dict(os.environ, **XLATE_ENV))
        filled = json.loads((od / 'filled.json').read_text())
        if filled['failed']:
            print(f'{mode}: failed {filled["failed"]}', flush=True)
        for n in filled['done']:
            v = n[:-len('.json')]
            out.setdefault(v, {})[mode] = (od / f'{v}.spv', (od / f'{v}.vk').read_text())
        print(f'{mode}: {len(filled["done"])} translated ({log.strip().splitlines()[-1] if log.strip() else ""})', flush=True)
    return out


def parse_vk(text):
    r = {'b': [], 'spill': None, 'local': None}
    for line in text.splitlines():
        p = line.split()
        if p and p[0] == 'b':
            v = list(map(int, p[1:12]))
            r['b'].append(dict(binding=v[0], count=v[1], dtype=v[2], kind=v[3], reg=v[4], off=v[6], rw=v[7], target=v[8], int=v[9]))
        elif p and p[0] == 'spill':
            r['spill'] = tuple(map(int, p[1:]))
        elif p and p[0] == 'local':
            r['local'] = tuple(map(int, p[1:4]))
    return r


def why_not(vk):
    """'' when csrun2 can bind every binding of the module, else why not"""
    for b in vk['b']:
        if b['kind'] not in KINDS_OK or b['count'] != 1:
            return f'binding {b["binding"]}: kind {b["kind"]}, count {b["count"]}'
        if b['dtype'] == 1 and (b['target'] not in TEX or b['int']):
            return f'texture binding {b["binding"]}: target {b["target"]}, int {b["int"]}'
        if b['dtype'] == 3 and b['target'] not in IMG:
            return f'image binding {b["binding"]}: target {b["target"]}'
        if b['dtype'] not in (1, 3, 6, 7):
            return f'binding {b["binding"]}: descriptor type {b["dtype"]}'
    return ''


def words(seed, n):
    """pseudo-random words that are useful both ways: half small integers (indices, counts), half floats in [0, 2)"""
    rng = random.Random(seed)
    out = []
    for _ in range(n):
        out.append(rng.randrange(64) if rng.random() < 0.5 else struct.unpack('<I', struct.pack('<f', rng.random() * 2))[0])
    return struct.pack(f'<{n}I', *out)


TEX_SIZE = {'2d': (256, 256, 1), '3d': (64, 64, 64), '2da': (128, 128, 4)}   # RGBA8 texels: csrun2's sizes


def specs(vk, d, grid, key):
    """csrun2 specs of a module's set-0 bindings (the spill buffer is csrun2's -spill), their input files and the outputs
    to compare. Everything is named by what the binding is (kind, reg, off), never by its binding number: the spilled
    module's binding numbers are not the plain one's (the spill buffer takes one of the translator's storage buffer
    bindings before the game's: xlate_regress.py k48)"""
    out, outputs = [], []
    for b in vk['b']:
        n, role = b['binding'], f'{b["dtype"]}:{b["kind"]}:{b["reg"]}:{b["off"]}'
        if b['kind'] == 25:
            continue
        if b['dtype'] == 6:   # uniform buffers: c0 with the grid where NVN2's driver puts it (vk_draw.c driver_bank_fill)
            if b['kind'] == 4:
                c0 = bytearray(UBO_BYTES)
                c0[4:16] = struct.pack('<3I', *grid); c0[0x200:0x20c] = struct.pack('<3I', *grid)
                data = bytes(c0)
            elif b['kind'] in (1, 3, 5, 15):   # support, c1, c2 (handles), push: zeros
                data = bytes(UBO_BYTES)
            else:
                data = words(f'{key}:{role}', UBO_BYTES // 4)
            f = d / f'u{n}.bin'; f.write_bytes(data)
            out.append(f'{n}:u:{UBO_BYTES}:{f}')
        elif b['dtype'] == 7:   # storage buffers: in and out
            f = d / f's{n}.bin'; f.write_bytes(words(f'{key}:{role}', SBUF_BYTES // 4))
            out.append(f'{n}:s:{SBUF_BYTES}:{f}'); outputs.append((n, f, role))
        elif b['dtype'] == 1:   # the texels from a file: csrun2's own are seeded by the binding number
            sub = TEX[b['target']]; w, h, l = TEX_SIZE[sub]
            f = d / f't{n}.bin'; f.write_bytes(random.Random(f'{key}:{role}').randbytes(w * h * l * 4))
            out.append(f'{n}:t:{sub}:{w}x{h}x{l}:{f}')
        elif b['dtype'] == 3:
            sub, size = IMG[b['target']]
            out.append(f'{n}:i:{sub}:{size}'); outputs.append((n, None, role))
    return out, outputs


def jobs_now():
    cpus = os.cpu_count() or 4
    try:
        load = float(open('/proc/loadavg').read().split()[0])
    except OSError:
        load = 0.0
    return max(1, int((cpus - load) // int(LP)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--keys', default=','.join(PICK))
    ap.add_argument('--out', type=Path)
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--timeout', type=int, default=300)
    a = ap.parse_args()
    if not os.path.exists(os.environ.get('VK_ICD_FILENAMES', '')):
        os.environ['VK_ICD_FILENAMES'] = '/usr/share/vulkan/icd.d/lvp_icd.json'
    t0 = time.time()
    keys = a.keys.split(',')
    jobs = a.jobs or jobs_now()
    tmp = Path(tempfile.mkdtemp(prefix='spill_game_'))
    csrun2 = tmp / 'csrun2'
    run(['gcc', '-O1', '-Wall', '-Werror', '-o', str(csrun2), str(HERE / 'csrun2.c'), '-lvulkan'])
    reqs = [json.loads(l) for l in REQUESTS.read_text().splitlines() if l.strip()]
    reqs = [rq for rq in reqs if rq['variant'][:16] in keys]
    print(f'{len(reqs)} requests of {len(keys)} keys; translator sha256 {hashlib.sha256(XLATE.read_bytes()).hexdigest()}; {jobs} runs at a time', flush=True)
    mods = translate(reqs, tmp)

    kern, skipped = {}, {}
    for v, m in sorted(mods.items()):
        if set(m) != {'plain', 'spill'}:
            skipped[v[:16]] = f'translated only {sorted(m)}'; continue
        vp, vs = parse_vk(m['plain'][1]), parse_vk(m['spill'][1])
        why = why_not(vp) or why_not(vs) or ('' if vs['spill'] else 'the spilled module has no spill line')
        if why:
            skipped[v[:16]] = why; continue
        sb = next(b['binding'] for b in vs['b'] if b['kind'] == 25)
        kern[v[:16]] = dict(variant=v, plain=m['plain'][0], spill=m['spill'][0], vp=vp, vs=vs, spill_binding=sb,
                            slice=vs['spill'][0], left=vs['spill'][1], local=vs['local'],
                            spirv=dict(plain=len(m['plain'][0].read_bytes()), spill=len(m['spill'][0].read_bytes())))
    for k, why in skipped.items():
        print(f'skipped {k}: {why}', flush=True)

    def one(task):
        key, name = task
        k = kern[key]
        grid, K, mode, thr, plain = CASES[name]
        d = tmp / key / name
        d.mkdir(parents=True)
        vk = k['vp'] if plain else k['vs']
        sp, outputs = specs(vk, d, grid, key)
        groups = grid[0] * grid[1] * grid[2]
        cmd = [str(csrun2), str(k['plain'] if plain else k['spill']), '-g', *map(str, grid)]
        if not plain:
            cmd += ['-spill', str(k['spill_binding']), str(k['slice']), str(K or groups), '-fill', '0' if name == 'E00' else '0xcd',
                    '-mode', 'direct' if mode == 'nobase' else mode] + (['-nobase'] if mode == 'nobase' else [])
        cmd += sp
        t1 = time.time()
        try:
            r = subprocess.run(cmd, cwd=d, capture_output=True, text=True, env=dict(os.environ, LP_NUM_THREADS=thr), timeout=a.timeout)
        except subprocess.TimeoutExpired:
            return task, None, 'over the time limit', time.time() - t1
        if r.returncode:
            return task, None, (r.stdout + r.stderr).strip()[-300:], time.time() - t1
        res = {}
        for n, inp, role in outputs:
            v = (d / f'out_{n}.bin').read_bytes()
            ws = struct.unpack(f'<{len(v) // 4}I', v)
            if inp is not None:
                w0 = struct.unpack(f'<{len(v) // 4}I', inp.read_bytes()[:len(v)])
                changed = sum(1 for x, y in zip(ws, w0) if x != y)
            else:
                changed = sum(1 for x in ws if x)
            res[role] = (hashlib.sha256(v).hexdigest(), changed)
        for p in d.iterdir():
            p.unlink()
        info = r.stdout.strip().splitlines()[-1]
        return task, res, info, time.time() - t1

    tasks = [(key, name) for key in kern for name in CASES]
    print(f'{len(kern)} kernels, {len(tasks)} runs', flush=True)
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(one, tasks))
    res = {t: (out, info, secs) for t, out, info, secs in results}

    report, failed, w2_seen = [], 0, 0
    for key, k in kern.items():
        row = dict(key=key, variant=k['variant'], local=k['local'], slice=k['slice'], left=k['left'], spirv_bytes=k['spirv'], cases={}, verdict='ok', notes=[])
        for name in CASES:
            out, info, secs = res[(key, name)]
            if out is None:
                row['cases'][name] = f'ran no: {info}'
                continue
            cmds = int(info.split(' commands')[0].rsplit(' ', 1)[1]) if ' commands' in info else -1
            ref = res[(key, REF[name])][0] if name in REF else None
            same = ref is not None and out == ref
            row['cases'][name] = ('reference' if name not in REF else 'equal' if same else 'DIFFERENT') + f', {cmds} command(s), {secs:.1f} s'
            if name == 'O':
                row['changed'] = {str(n): c for n, (h, c) in out.items()}
        o, o1 = res[(key, 'O')][0], res[(key, 'O1')][0]
        if o is None or o1 is None:
            row['verdict'] = 'not judged: the plain module did not run'
        elif o != o1:
            row['verdict'] = 'not judged: the plain module is not deterministic (1 thread vs 4)'
        elif not any(c for h, c in o.values()):
            row['verdict'] = 'not judged: the outputs did not change'
        else:
            for name in MUST_EQUAL:
                out, info, _ = res[(key, name)]
                cmds = int(info.split(' commands')[0].rsplit(' ', 1)[1]) if out is not None and ' commands' in info else -1
                if out is None or out != res[(key, REF[name])][0] or cmds != EXPECT_CMDS[name]:
                    row['verdict'] = 'FAILED'; row['notes'].append(f'{name}: {row["cases"][name]}')
            w2 = res[(key, 'W2')][0]
            w2b, ob = res[(key, 'W2b')][0], res[(key, 'Ob')][0]
            row['w2_differs'] = (w2 is not None and w2 != o) or (w2b is not None and ob is not None and w2b != ob)
            w2_seen += row['w2_differs']
            if row['verdict'] == 'FAILED':
                failed += 1
        report.append(row)
    judged = sum(1 for r in report if not r['verdict'].startswith('not judged'))
    ok = failed == 0 and judged > 0 and w2_seen > 0
    for r in report:
        print(f"{r['key']} local {r['local']} slice {r['slice']}: {r['verdict']}; W2 {'differs' if r.get('w2_differs') else 'equal' if 'w2_differs' in r else '-'}; "
              f"NEG z/y/x {'/'.join(r['cases'].get(n, '?').split(',')[0][:4] for n in ('NEGz', 'NEGy', 'NEGx'))}; changed {r.get('changed')}", flush=True)
        for n in r['notes']:
            print('   ', n)
    summary = dict(translator_sha256=hashlib.sha256(XLATE.read_bytes()).hexdigest(), keys=keys, kernels=len(kern), skipped=skipped,
                   judged=judged, failed=failed, w2_differs=w2_seen, runs=len(tasks), jobs=jobs, seconds=round(time.time() - t0, 1),
                   verdict='ok' if ok else 'FAILED', rows=report)
    if a.out:
        a.out.mkdir(parents=True, exist_ok=True)
        (a.out / 'spill_game_diff.json').write_text(json.dumps(summary, indent=1))
    print(f'spill_game_diff: {judged} kernels judged, {failed} failed, W2 differs for {w2_seen}; {len(tasks)} runs in {time.time() - t0:.0f} s: '
          + ('ok' if ok else 'FAILED'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
