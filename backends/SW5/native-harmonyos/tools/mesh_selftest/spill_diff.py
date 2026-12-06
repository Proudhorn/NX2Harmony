"""The lavapipe differential of the shared memory spill (docs/design/P2-spill.md 5.3.9; P2-spill-impl.md 5.3 C4), on the
synthetic kernels of spill_synth/ (written in GLSL twice: with the shared array, and spilled by hand into the storage
buffer as abi 1 puts it: overlay/android/gfx/vk_spill.h). csrun2.c binds the spill buffer and splits the dispatch with
the runtime's own functions (vk_spill_slices, vk_spill_run_direct).

Variants, each kernel at 16 KB (SIZE 4096) and 48 KB (12288, Mario Kart World's size), 64 x 1 x 1 threads:
  O       the shared array, one vkCmdDispatch (lavapipe declares 32 KB but builds the 48 KB pipeline: no validation layer)
  G       spilled, as many slices as workgroups, one vkCmdDispatch (nxnative's tg_spill: the independent reference)
  E       spilled, K = the workgroups, the runtime's direct path (one command)
  le      K = 16 over 13 x 1 x 1 workgroups: one command, no split
  z/y/x   K below the workgroups: the three rules of the split (4x2x7 K 16: along z; 5x7x2 K 12: along y; 23x2x2 K 7: along x)
  ind     vkCmdDispatchIndirect, K >= the workgroups (exact), and the runtime's feedback copy checked
  ind1    indirect with one slice, LP_NUM_THREADS=1 (the modulo when workgroups run one after another)
  W1      one slice, one vkCmdDispatch, LP_NUM_THREADS=1
  W2      two slices, one vkCmdDispatch, lavapipe's threads: the NEGATIVE control (workgroups two apart share a slice
          while running at once; expected to differ for kernels whose slices are written)
  NEGz/NEGy/NEGx  NEGATIVE controls of the split: the commands of z / y / x with their bases dropped (csrun2 -nobase:
          vkCmdDispatch of each command's count); the kernels tell workgroups apart by all three WorkgroupId
          components (common.glsl wg_index), so each must differ: the comparison sees a wrong base on every axis
The spilled variants run twice, the buffer filled with 0x00 and with 0xcd. Verdict per kernel and size: O = G = E = le = z =
y = x = ind = ind1 = W1, byte for byte (the output buffer; the spill buffer itself is not compared), NEGz, NEGy and NEGx
different from the reference, and the reference has
words that are neither 0 nor the fill. W (the words of a slice the 0xcd run of E rewrote) is reported for the bandwidth
estimate (5.3.3). nested.comp (Mario Kart World's F1 shape: barrier in a branch after an early return) is informational.

  docker run --rm -v <WT>:/repo mng-vk-host:lavapipe python3 /repo/native-harmonyos/tools/mesh_selftest/spill_diff.py \\
      [--out /repo/prepared/mkw/spill/t3] [--kernels seg,share] [--sizes 4096,12288] [--jobs N]
--jobs defaults to what the container has free now (CPUs minus the load average, four lavapipe threads a run)."""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
SYNTH = HERE / 'spill_synth'
KERNELS = ['seg', 'inter', 'share', 'reduce', 'early', 'narrow', 'nested']
INFO_ONLY = {'nested'}
SIZES = [4096, 12288]
FILL = (0x00, 0xcd)
OUT_BYTES, IN_WORDS = 1 << 18, 4096
LP_THREADS = '4'
# name: (grid, K or None for the workgroups, mode, LP_NUM_THREADS); the chunk cases and their command counts
CASES = {
    'E':    ((23, 2, 2), None, 'direct', LP_THREADS),
    'le':   ((13, 1, 1), 16, 'direct', LP_THREADS),
    'z':    ((4, 2, 7), 16, 'direct', LP_THREADS),
    'y':    ((5, 7, 2), 12, 'direct', LP_THREADS),
    'x':    ((23, 2, 2), 7, 'direct', LP_THREADS),
    'ind':  ((5, 3, 2), 32, 'indirect', LP_THREADS),
    'ind1': ((5, 3, 2), 1, 'indirect', '1'),
    'W1':   ((23, 2, 2), 1, 'whole', '1'),
    'W2':   ((23, 2, 2), 2, 'whole', LP_THREADS),
    'NEGz': ((4, 2, 7), 16, 'nobase', LP_THREADS),
    'NEGy': ((5, 7, 2), 12, 'nobase', LP_THREADS),
    'NEGx': ((23, 2, 2), 7, 'nobase', LP_THREADS),
}
EXPECT_CMDS = {'E': 1, 'le': 1, 'z': 4, 'y': 8, 'x': 16, 'ind': 1, 'ind1': 1, 'W1': 1, 'W2': 1, 'NEGz': 4, 'NEGy': 8, 'NEGx': 16}
MUST_EQUAL = ['E', 'le', 'z', 'y', 'x', 'ind', 'ind1', 'W1']
MUST_DIFFER = ['NEGz', 'NEGy', 'NEGx']   # the split's negative controls: each rule's commands with their bases dropped


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError(f'{" ".join(map(str, cmd))}\n{r.stdout}{r.stderr}')
    return r.stdout


def spirv_barriers(spv):
    """the semantics of every OpControlBarrier (a constant id resolved to its value)"""
    w = struct.unpack(f'<{len(spv) // 4}I', spv)
    consts, sem = {}, []
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if op == 43 and n == 4:
            consts[w[i + 2]] = w[i + 3]
        if op == 224:
            sem.append(consts.get(w[i + 3], -1))
        i += n
    return sem


def jobs_now():
    cpus = os.cpu_count() or 4
    try:
        load = float(open('/proc/loadavg').read().split()[0])
    except OSError:
        load = 0.0
    return max(1, int((cpus - load) // int(LP_THREADS)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', type=Path)
    ap.add_argument('--kernels', default=','.join(KERNELS))
    ap.add_argument('--sizes', default=','.join(map(str, SIZES)))
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--timeout', type=int, default=240)
    a = ap.parse_args()
    if not os.path.exists(os.environ.get('VK_ICD_FILENAMES', '')):
        os.environ['VK_ICD_FILENAMES'] = '/usr/share/vulkan/icd.d/lvp_icd.json'
    kernels, sizes = a.kernels.split(','), [int(s) for s in a.sizes.split(',')]
    jobs = a.jobs or jobs_now()
    t0 = time.time()
    tmp = Path(tempfile.mkdtemp(prefix='spill_diff_'))
    csrun2 = tmp / 'csrun2'
    run(['gcc', '-O1', '-Wall', '-Werror', '-o', str(csrun2), str(HERE / 'csrun2.c'), '-lvulkan'])
    (tmp / 'in.bin').write_bytes(struct.pack(f'<{IN_WORDS}I', *[(k * 2654435761 + 0x9e37) & 0xffffffff for k in range(IN_WORDS)]))
    modules, notes = {}, []
    for k in kernels:
        for s in sizes:
            for spill in (0, 1):
                spv = tmp / f'{k}-{s}-{"s" if spill else "o"}.spv'
                run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', f'-DSIZE={s}', *(['-DSPILL'] if spill else []),
                     f'-I{SYNTH}', '-S', 'comp', str(SYNTH / f'{k}.comp'), '-o', str(spv)])
                run(['spirv-val', '--target-env', 'vulkan1.1', str(spv)])
                if spill:   # the gate's checks (5.3.9 2): every barrier has UniformMemory, NumWorkgroups is there, Coherent
                    sem, dis = spirv_barriers(spv.read_bytes()), run(['spirv-dis', str(spv)])
                    if any(x == -1 or not x & 0x40 for x in sem) or 'BuiltIn NumWorkgroups' not in dis or 'Coherent' not in dis:
                        raise RuntimeError(f'{spv.name}: barriers {sem}, NumWorkgroups / Coherent missing')
                modules[(k, s, spill)] = spv
    print(f'{len(modules)} modules built and valid; {jobs} runs at a time', flush=True)

    def c0(grid, k):
        total = grid[0] * grid[1] * grid[2] * 64
        live = total - 37 if k in ('seg', 'inter', 'early', 'nested') else total
        return struct.pack('<8I', *grid, 0, live, 24, 0x5eed, 0)

    def one(task):
        k, s, name, spill, grid, K, mode, threads, fill = task
        d = tmp / f'{k}-{s}-{name}-{fill:02x}'
        d.mkdir()
        (d / 'c0.bin').write_bytes(c0(grid, k))
        cmd = [str(csrun2), str(modules[(k, s, spill)]), '-g', *map(str, grid)]
        if spill:
            cmd += ['-spill', '3', str(s * 4), str(K), '-fill', str(fill), '-mode', 'direct' if mode == 'nobase' else mode]
            cmd += ['-nobase'] if mode == 'nobase' else []
        cmd += ['0:u:256:c0.bin', f'1:s:{OUT_BYTES}', f'2:s:{IN_WORDS * 4}:{tmp / "in.bin"}']
        env = dict(os.environ, LP_NUM_THREADS=threads)
        try:
            r = subprocess.run(cmd, cwd=d, capture_output=True, text=True, env=env, timeout=a.timeout)
        except subprocess.TimeoutExpired:
            return task, None, 'over the time limit (hang?)', None
        if r.returncode:
            return task, None, (r.stdout + r.stderr).strip()[-300:], None
        out = (d / 'out_1.bin').read_bytes()
        spill_bytes = (d / 'spill_3.bin').read_bytes() if spill else None
        return task, out, r.stdout.strip().splitlines()[-1], spill_bytes

    tasks = []
    for k in kernels:
        for s in sizes:
            grids = sorted({c[0] for c in CASES.values()})
            for g in grids:
                total = g[0] * g[1] * g[2]
                tasks.append((k, s, f'O{g}', 0, g, None, 'whole', LP_THREADS, 0xcd))
                for f in FILL:
                    tasks.append((k, s, f'G{g}', 1, g, total, 'whole', LP_THREADS, f))
            for name, (g, K, mode, threads) in CASES.items():
                for f in FILL:
                    tasks.append((k, s, name, 1, g, K if K else g[0] * g[1] * g[2], mode, threads, f))
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(one, tasks))
    res = {(t[0], t[1], t[2], t[8]): (out, info, sp) for t, out, info, sp in results}
    report, bad = [], 0
    for k in kernels:
        for s in sizes:
            row = {'kernel': k, 'size': s, 'bytes': s * 4, 'verdict': 'ok', 'notes': []}
            ref_by_grid = {}
            for g in sorted({c[0] for c in CASES.values()}):
                o = res[(k, s, f'O{g}', 0xcd)]
                if o[0] is None:
                    row['notes'].append(f'O {g}: {o[1]}')
                gs = [res[(k, s, f'G{g}', f)] for f in FILL]
                ref = o[0] if o[0] is not None else gs[0][0]
                ref_by_grid[g] = ref
                for f, gg in zip(FILL, gs):
                    if gg[0] is None:
                        row['notes'].append(f'G {g} fill {f:#x}: {gg[1]}'); row['verdict'] = 'FAILED'
                    elif ref is not None and gg[0] != ref:
                        row['notes'].append(f'G {g} fill {f:#x} differs from O'); row['verdict'] = 'FAILED'
                if ref is not None:
                    words = struct.unpack(f'<{len(ref) // 4}I', ref)
                    row.setdefault('nontrivial', {})[str(g)] = sum(1 for w in words if w not in (0, 0xcdcdcdcd))
            for name, (g, K, mode, threads) in CASES.items():
                ref = ref_by_grid[g]
                for f in FILL:
                    out, info, sp = res[(k, s, name, f)]
                    cell = row.setdefault('variants', {}).setdefault(name, {})
                    if out is None:
                        cell[f'{f:#04x}'] = f'ran no: {info}'
                        if name != 'W2':
                            row['verdict'] = 'FAILED'
                        continue
                    same = ref is not None and out == ref
                    cmds = int(info.split(' commands')[0].rsplit(' ', 1)[1]) if ' commands' in info else -1
                    cell[f'{f:#04x}'] = ('equal' if same else 'DIFFERENT') + f', {cmds} command(s)'
                    if name in MUST_EQUAL and (not same or cmds != EXPECT_CMDS[name]):
                        row['verdict'] = 'FAILED'
                    if name in MUST_DIFFER and (same or cmds != EXPECT_CMDS[name]):   # the comparison must see the dropped base
                        row['verdict'] = 'FAILED'; row['notes'].append(f'{name} fill {f:#x}: the negative control came out equal')
                    if name == 'E' and f == 0xcd and sp is not None:
                        ws = struct.unpack(f'<{len(sp) // 4}I', sp)
                        nsl = len(ws) // s
                        row['W_words_per_slice'] = round(sum(1 for w in ws if w != 0xcdcdcdcd) / max(1, nsl), 1)
            if not row.get('nontrivial') or not all(row['nontrivial'].values()):
                row['verdict'] = 'FAILED'; row['notes'].append('a reference with no words that are neither 0 nor the fill')
            fills_differ = [n for n in MUST_EQUAL if len({v for kk, v in row['variants'][n].items() if kk.startswith('0x')}) > 1]
            if fills_differ:
                row['notes'].append(f'the fill changes the result of {fills_differ} (reads memory it never wrote)')
            if k in INFO_ONLY:
                row['verdict'] = 'info: ' + row['verdict']
            elif row['verdict'] != 'ok':
                bad += 1
            report.append(row)
    for row in report:
        v = row['variants']
        neg = ' '.join(f"{n}:{'/'.join(v[n].get(f, '?').split(',')[0][:4] for f in ('0x00', '0xcd'))}" for n in MUST_DIFFER)
        print(f"{row['kernel']:7s} {row['bytes']:6d} B  {row['verdict']:12s} W2(negative): {v['W2'].get('0x00', '?').split(',')[0]}/{v['W2'].get('0xcd', '?').split(',')[0]} {neg}"
              f"  W {row.get('W_words_per_slice')}  nontrivial {row.get('nontrivial')}", flush=True)
        for name in MUST_EQUAL:
            cells = v[name]
            if not all(str(x).startswith('equal') for kk, x in cells.items() if kk.startswith('0x')):
                print(f'    {name}: {cells}')
        for n in row['notes']:
            print(f'    note: {n}')
    summary = {'kernels': kernels, 'sizes': sizes, 'runs': len(tasks), 'jobs': jobs, 'seconds': round(time.time() - t0, 1),
               'failed': bad, 'rows': report}
    if a.out:
        a.out.mkdir(parents=True, exist_ok=True)
        (a.out / 'spill_diff.json').write_text(json.dumps(summary, indent=1))
    print(f'spill_diff: {len(tasks)} runs in {time.time() - t0:.0f} s: ' + ('ok' if not bad else f'FAILED ({bad})'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
