"""lavapipe differential of tools/barrier_exit.py on Mario Kart World's 84 spilled skinning kernels with a barrier (F1 of
docs/design/P2-spill-impl.md 3; T4): the spilled module BEFORE the rewrite (an early return, then the barrier in a loop in
two selections) and AFTER it (a live flag; every invocation reaches the barrier) run on the same synthetic skeletons
(spill_e2e.py's inputs), with the spill buffer bound and the dispatch split as the runtime does (csrun2.c). Every output
storage buffer and the spill buffer must be equal byte for byte.

lavapipe does not hang on the early return, but it does not run it right either: llvmpipe runs a workgroup as coroutines
of one SIMD vector each (8 invocations at 256 bits) and stops resuming the workgroup's coroutines once it meets a finished
one (lp_state_cs.c: "if done destroy and force loop exit"), so where a whole vector has returned the other invocations
never finish their barrier rounds (no outputs, half-updated slices). The module BEFORE is therefore a valid reference only
when the last workgroup's live count r = bones mod 64 is 0 or leaves no vector without a live invocation (r >= 57 at 8
lanes); those scenarios still have invocations that return. For every bone count there is a second, independent
reference, GA: SPIRV-Cross GLSL of the module BEFORE, its early 'return;' made 'bx_alive = false;' and every storage
buffer store made 'if (bx_alive) ...' (a dead invocation keeps running, reads what it likes: llvmpipe bounds-checks
buffer reads; writes nothing), compiled by glslang. Verdict: AFTER = GA everywhere; AFTER = BEFORE where BEFORE is valid;
where it is not, BEFORE is expected to lose work (counted, not a failure).

Static checks, per kernel:
  - the runtime's own view (TOTK_OHOS, VK_SPILL): vk_spill.h vk_spill_bexit_take (the marker, taken out) and then
    vk_shader.c's spirv_barrier_safe_returns (its text taken from the source), compiled here with gcc, and
    vk_spill_barrier_state / _runs on them: before -1, no marker, skipped (red); after 0 (nothing to do: no early return
    ahead of the barrier, no red line), marker "rewritten", run, and skipped with TOTK_OHOS_SPILL_BEXIT=skip;
  - barrier_exit.verify_uniform_path on the module after: one return, every construct around the barrier uniform;
  - barrier_uniform.py (written apart from the pass): before, the barrier depends on a branch that may differ in a
    workgroup; after, on none, and the invocations the early return ended do no memory access;
  - spirv-val; the seed's SSA pass leaves the module after as it is; barrier_exit.transform(before) is the module after,
    byte for byte (the seed's step is the pass).
Negative controls (--mutants K, default 3: the first K kernels): bexit_mutants.py's seven wrong versions of each module
after, run on the same scenarios against GA; every one must be caught, by a static check (spirv-val, barrier_uniform.py)
or by a difference from GA, or the run fails (a check gone blind). lavapipe alone sees a barrier only some invocations
reach (barrier_under_P) only where a whole 8-wide vector of them is dead; barrier_uniform.py sees it always.

Scenarios (a bone is an invocation, gid = WorkGroupID.x * 64 + LocalInvocationID.x; c3[0] bones, c3[1] rounds): bone
counts that are and are not multiples of 64 (random ones, some with r >= 57 so that BEFORE is valid), with 0-2 more
workgroups that are all past the bones; rounds = the tree's depth + 3 (converged: the race inside a round, the game's
own, settles) with lavapipe's threads; and, with one thread (LP_NUM_THREADS=1), rounds 0 (no loop), 1 and random ones
below the depth (unconverged: the coroutines' fixed order makes them reproducible). Each with the spill buffer filled
0x00 and 0xcd.

  docker run --rm -v <MKW spill worktree>:/repo mng-vk-host:lavapipe python3 \\
      /repo/native-harmonyos/tools/mesh_selftest/bexit_diff.py --before DIR|seed.vkpack --after DIR|seed.vkpack \\
      [--keys 16hex,...] [--out DIR] [--jobs N] [--mutants K]
DIR: the modules (<variant>.spv and .vk) by name; a .vkpack: a seed. The keys default to every module of --before with a
spill line whose barrier analysis gives -1 (the dispatches the runtime skips)."""
import argparse
import hashlib
import json
import math
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(TOOLS))
import spill_e2e as E          # noqa: E402  (inputs, .vk, .vkpack)
import barrier_exit as BX      # noqa: E402
import barrier_uniform as BU   # noqa: E402
import bexit_mutants as BM     # noqa: E402

VK_SHADER = TOOLS.parent / 'overlay' / 'android' / 'gfx' / 'vk_shader.c'
VK_SPILL_H = TOOLS.parent / 'overlay' / 'android' / 'gfx' / 'vk_spill.h'
UBO_BYTES, OUT_BYTES, SLICE = E.UBO_BYTES, E.OUT_BYTES, E.SLICE
NCAP = 512
LP = '4'


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError(f'{" ".join(map(str, cmd))}\n{r.stdout}{r.stderr}')
    return r.stdout


def runtime_checker(tmp):
    """the runtime's view of a spilled kernel's barriers, compiled from its own sources (vk_spill.h, vk_shader.c's
    spirv_barrier_safe_returns): prints "analysis marker barriers state runs runs-with-TOTK_OHOS_SPILL_BEXIT=skip" for each
    module given, in the order shader_load_k does it"""
    src = VK_SHADER.read_text(encoding='utf-8')
    m = re.search(r'^static int spirv_barrier_safe_returns\(uint32_t \*\*pw, size_t \*pnw\) \{.*?^\}\n', src, re.S | re.M)
    if not m:
        raise RuntimeError(f'spirv_barrier_safe_returns not found in {VK_SHADER}')
    c = tmp / 'rtcheck.c'
    c.write_text(f'#include "{VK_SPILL_H}"\n' + m.group(0) +
                 'int main(int argc, char **argv) {\n'
                 '    for (int a = 1; a < argc; a++) {\n'
                 '        FILE *f = fopen(argv[a], "rb"); if (!f) { perror(argv[a]); return 2; }\n'
                 '        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);\n'
                 '        uint32_t *w = malloc((size_t)n); if (fread(w, 1, (size_t)n, f) != (size_t)n) return 2; fclose(f);\n'
                 '        size_t nw = (size_t)n / 4; int bars = 0, mark = vk_spill_bexit_take(w, &nw, &bars);\n'
                 '        int r = spirv_barrier_safe_returns(&w, &nw);\n'
                 '        int st = bars ? vk_spill_barrier_state(mark, r) : VK_SPILL_BARRIER_NONE;\n'
                 '        printf("%d %d %d %d %d %d %s\\n", r, mark, bars, st, vk_spill_barrier_runs(st, 1, 0), vk_spill_barrier_runs(st, 0, 0), argv[a]);\n'
                 '        free(w);\n'
                 '    }\n    return 0;\n}\n')
    exe = tmp / 'rtcheck'
    run(['gcc', '-O1', '-Wall', '-Werror', '-o', str(exe), str(c)])
    return exe


def make_ga(before_spv, work):
    """the independent reference GA (module docstring) -> (its .spv, facts)"""
    glsl = run(['spirv-cross', '--vulkan-semantics', str(before_spv)])
    head, sep, body = glsl.partition('\nvoid main()\n{\n')
    if not sep:
        raise RuntimeError('no main() in the GLSL')
    bar = body.find('barrier();')
    rets = [m.start() for m in re.finditer(r'\breturn;', body)]
    if bar < 0 or len([r for r in rets if r < bar]) != 1:
        raise RuntimeError('not one return ahead of the barrier in main()')
    ret = rets[0]
    if 'imageStore' in body or 'atomic' in body:
        raise RuntimeError('image stores or atomics in main()')
    body = body[:ret] + 'bx_alive = false;' + body[ret + len('return;'):]
    ssbos = set(re.findall(r'^layout\([^)]*\) (?:coherent )?buffer \w+\n\{[^}]*\} (\w+);', head, re.M))
    stores = 0
    out = []
    for line in body.split('\n'):
        m = re.match(r'^(\s*)(\w+)\._m0\[.*\] = .*;$', line)
        if m and m.group(2) in ssbos:
            line = f'{m.group(1)}if (bx_alive) {line.strip()}'
            stores += 1
        out.append(line)
    if not stores or not ssbos:
        raise RuntimeError(f'no storage buffer stores found ({sorted(ssbos)})')
    src = work / 'ga.comp'
    src.write_text(head + sep + '    bool bx_alive = true;\n' + '\n'.join(out))
    spv = work / 'ga.spv'
    run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', '-S', 'comp', str(src), '-o', str(spv)])
    run(['spirv-val', '--target-env', 'vulkan1.1', str(spv)])
    return spv, dict(guarded_stores=stores, buffers=sorted(ssbos))


def load(src, keys=None):
    """{stem: (spv bytes, vk text)} of a folder or a .vkpack"""
    p = Path(src)
    out = {}
    if p.is_dir():
        for s in sorted(p.glob('*.spv')):
            if keys is None or s.name[:16] in keys:
                vk = s.with_suffix('.vk')
                out[s.name[:-4]] = (s.read_bytes(), vk.read_text() if vk.is_file() else None)
        return out
    files = E.vkpack(p, keys if keys is not None else _Every())
    for name, data in files.items():
        if name.endswith('.spv'):
            stem = name[:-4]
            out[stem] = (data, files.get(stem + '.vk', b'').decode() or None)
    return out


class _Every:
    """every key (spill_e2e.vkpack's filter)"""

    def __contains__(self, k):
        return True


def scenarios(key):
    rng = random.Random(int(hashlib.sha256(f'bexit/{key}'.encode()).hexdigest()[:16], 16))

    def odd(lo, hi, valid=None):
        """a bone count that is no multiple of 64; valid: whose last workgroup leaves no 8-wide vector without a live
        invocation (r >= 57: BEFORE is a valid reference on lavapipe), or does (r <= 56)"""
        while True:
            b = rng.randint(lo, hi)
            if b % 64 and (valid is None or (b % 64 >= 57) == valid):
                return b
    out = []
    for name, B, extra in (('b61', 61, 0), ('b64', 64, 0), ('b64x2', 64, 1), ('b1', 1, 0), ('b573', 573, 1),
                           ('v1', odd(65, 585, True), rng.randint(0, 2)), ('v2', odd(65, 585, True), 0),
                           ('r1', odd(65, 585), rng.randint(0, 2)), ('r2', odd(129, 585, False), 0), ('r3', odd(2, 56), 2)):
        out.append(dict(name=name, bones=B, X=math.ceil(B / 64) + extra, rounds=None, lp=LP))
    for name, B, rounds in (('s0', odd(65, 585), 0), ('s1', odd(65, 585), 1), ('sr', odd(65, 585, True), -1),
                            ('sr2', odd(2, 63), -1)):
        out.append(dict(name=name, bones=B, X=math.ceil(B / 64) + rng.randint(0, 1), rounds=rounds, lp='1',
                        pick=rng.random()))
    return out


def before_valid(bones, lanes):
    """lavapipe runs BEFORE right unless a whole vector of the last workgroup has returned"""
    r = bones % 64
    return r == 0 or r > 64 - lanes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--before', required=True)
    ap.add_argument('--after', required=True)
    ap.add_argument('--keys')
    ap.add_argument('--out', type=Path)
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--timeout', type=int, default=600)
    ap.add_argument('--mutants', type=int, default=3, help='negative controls on the first K kernels (0: none)')
    a = ap.parse_args()
    if not os.path.exists(os.environ.get('VK_ICD_FILENAMES', '')):
        os.environ['VK_ICD_FILENAMES'] = '/usr/share/vulkan/icd.d/lvp_icd.json'
    t0 = time.time()
    tmp = Path(tempfile.mkdtemp(prefix='bexit_diff_'))
    csrun2 = tmp / 'csrun2'
    run(['gcc', '-O1', '-Wall', '-Werror', '-o', str(csrun2), str(HERE / 'csrun2.c'), '-lvulkan'])
    rtcheck = runtime_checker(tmp)
    keys = set(a.keys.split(',')) if a.keys else None
    before = load(a.before, keys)
    if keys is None:   # the spilled kernels vk_shader.c skips: a spill line, and the analysis -1
        before = {s: v for s, v in before.items() if v[1] and any(l.startswith('spill ') for l in v[1].splitlines())
                  and BX.runtime_check(v[0]) == -1}
        keys = {s[:16] for s in before}
    after = load(a.after, keys)
    jobs = a.jobs or E.jobs_now()
    print(f'{len(before)} kernels (before {a.before}, after {a.after}), {jobs} runs at a time', flush=True)

    kern, tasks, report = {}, [], []
    for stem in sorted(before):
        key = stem[:16]
        b_spv, b_vk = before[stem]
        if stem not in after:
            report.append(dict(key=key, verdict='FAILED', notes=['not in --after']))
            continue
        a_spv, a_vk = after[stem]
        work = tmp / key
        work.mkdir()
        (work / 'before.spv').write_bytes(b_spv)
        (work / 'after.spv').write_bytes(a_spv)
        st = dict(vk_same=b_vk == a_vk)
        st['rt'] = {}
        for which in ('before', 'after'):
            f = run([str(rtcheck), str(work / f'{which}.spv')]).split()
            st['rt'][which] = dict(analysis=int(f[0]), marker=int(f[1]), barriers=int(f[2]), state=int(f[3]), runs=int(f[4]),
                                   runs_bexit_skip=int(f[5]))
        try:
            r = BX.transform(b_spv)
            st['pass_is_after'] = r is not None and r[0] == a_spv
        except BX.Refused as e:
            st['pass_is_after'] = f'refused: {e}'
        st['uniform_path'] = BX.verify_uniform_path(a_spv) or 'ok'
        st['marker'] = BX.marker(a_spv)
        st['indep_before'] = len(BU.barrier_problems(b_spv))
        st['indep_after'] = '; '.join(BU.barrier_problems(a_spv) + BU.dead_guard_problems(a_spv, b_spv))[:300] or 'ok'
        st['ssa_fixpoint'] = BX.ssa(a_spv) == a_spv
        env = 'vulkan1.3' if struct.unpack_from('<I', a_spv, 4)[0] > 0x10300 else 'vulkan1.1'
        v = subprocess.run(['spirv-val', '--target-env', env, str(work / 'after.spv')], capture_output=True, text=True)
        st['spirv_val'] = 'ok' if v.returncode == 0 else (v.stdout + v.stderr).strip()[:300]
        vk = E.parse_vk(a_vk)
        nsb = sum(1 for b in vk['b'] if b['kind'] == 6)
        ntx = sum(1 for b in vk['b'] if b['kind'] == 13)
        fam = dict(barrier=True, sbufs=nsb, textures=ntx)
        sb = next(b['binding'] for b in vk['b'] if b['kind'] == 25)
        ga_spv, st['ga'] = make_ga(work / 'before.spv', work)
        os.replace(ga_spv, work / 'ga.spv')
        whiches, mutants = ['before', 'after', 'ga'], None
        if sum(1 for k in kern.values() if k['mutants'] is not None) < a.mutants:   # the negative controls: the first K kernels
            mutants = {}
            for name in BM.NAMES:
                mut = BM.mutate(a_spv, name)
                (work / f'mut_{name}.spv').write_bytes(mut)
                mutants[name] = BM.static_problems(mut, b_spv)
                whiches.append(f'mut_{name}')
        kern[key] = dict(stem=stem, vk=vk, fam=fam, sb=sb, static=st, mutants=mutants)
        for sc in scenarios(key):
            for fill in (0x00, 0xcd):
                for which in whiches:
                    tasks.append((key, sc['name'], which, fill))
    print(f'{len(tasks)} runs', flush=True)

    def inputs(key, sc):
        k = kern[key]
        grid = (sc['X'], 1, 1)
        base = dict(name=f'bx-{sc["name"]}', bones=sc['bones'], instance=1, X=sc['X'])
        inp = E.scenario_inputs(k['fam'], base, key, grid)
        D = inp['depth']
        rounds = D + 3 if sc['rounds'] is None else sc['rounds'] if sc['rounds'] >= 0 else int(sc['pick'] * (D + 1))
        c3 = bytearray(inp['cbuf'][0])
        struct.pack_into('<I', c3, 4, rounds)
        inp['cbuf'][0] = bytes(c3)
        return grid, inp, D, rounds

    def specs(k, inp, d):
        out = []
        for b in k['vk']['b']:
            if b['kind'] == 25:
                continue
            if b['dtype'] == 6:
                f = d / f'u{b["binding"]}.bin'
                f.write_bytes(inp['support'] if b['kind'] == 1 else inp['c0'] if b['kind'] == 4 else inp['cbuf'][b['reg']])
                out.append(f'{b["binding"]}:u:{UBO_BYTES}:{f}')
            elif b['dtype'] == 7 and b['kind'] == 6:
                out.append(f'{b["binding"]}:s:{OUT_BYTES}')
            elif b['dtype'] == 1 and b['kind'] == 13:
                f = d / f't{b["binding"]}.bin'
                f.write_bytes(inp['tex'][b['reg']])
                out.append(f'{b["binding"]}:t:2daf:{E.TEX_W}x{E.TEX_H}x{E.TEX_L}:{f}')
            else:
                raise RuntimeError(f'binding {b}')
        return out

    scs = {key: {sc['name']: sc for sc in scenarios(key)} for key in kern}

    def one(task):
        key, scn, which, fill = task
        k = kern[key]
        sc = scs[key][scn]
        grid, inp, D, rounds = inputs(key, sc)
        d = tmp / key / f'{scn}-{which}-{fill}'
        d.mkdir()
        cmd = [str(csrun2), str(tmp / key / f'{which}.spv'), '-g', *map(str, grid), '-spill', str(k['sb']), str(SLICE), str(NCAP),
               '-fill', str(fill), '-mode', 'direct'] + specs(k, inp, d)
        t1 = time.time()
        try:
            r = subprocess.run(cmd, cwd=d, capture_output=True, text=True, env=dict(os.environ, LP_NUM_THREADS=sc['lp']), timeout=a.timeout)
        except subprocess.TimeoutExpired:
            return task, None, 'over the time limit (hang?)', time.time() - t1
        if r.returncode:
            return task, None, (r.stdout + r.stderr).strip()[-400:], time.time() - t1
        outs = {}
        for f in sorted(d.glob('out_*.bin')) + sorted(d.glob('spill_*.bin')):
            data = f.read_bytes()
            nz = sum(1 for x in struct.unpack(f'<{len(data) // 4}I', data) if x not in (0, 0xcdcdcdcd)) if f.name.startswith('out_') else None
            outs[f.name] = (hashlib.sha256(data).hexdigest(), nz)
        for f in d.iterdir():
            f.unlink()
        return task, outs, dict(depth=D, rounds=rounds, grid=grid, out=r.stdout.strip()[-300:]), time.time() - t1

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(one, tasks))
    res = {r[0]: r for r in results}
    bits = next((int(m.group(1)) for r in results if r[1] is not None for m in [re.search(r'(\d+) bits\)', r[2]['out'])] if m), 256)
    lanes = bits // 32

    failed = sum(1 for r in report if r['verdict'] != 'ok')
    neg = {n: [0, 0] for n in BM.NAMES}
    neg_static, neg_lvp = {n: 0 for n in BM.NAMES}, {n: 0 for n in BM.NAMES}
    tally = dict(after_eq_ga=0, after_ne_ga=0, after_eq_before_valid=0, after_ne_before_valid=0, before_invalid_lost=0,
                 before_invalid_same=0)
    for key in sorted(kern):
        k = kern[key]
        st = k['static']
        row = dict(key=key, stem=k['stem'], static=st, scenarios={}, verdict='ok', notes=[])
        rb_, ra_ = st['rt']['before'], st['rt']['after']
        if (rb_['analysis'], rb_['marker'], rb_['state'], rb_['runs']) != (-1, 0, 3, 0) or \
                (ra_['analysis'], ra_['marker'], ra_['state'], ra_['runs'], ra_['runs_bexit_skip']) != (0, 1, 1, 1, 0):
            row['verdict'] = 'FAILED'
            row['notes'].append(f'the runtime\'s view {json.dumps(st["rt"])} (want before -1, no marker, nested, skipped; after 0, '
                                'marker rewritten, run, skipped with TOTK_OHOS_SPILL_BEXIT=skip)')
        if st['pass_is_after'] is not True or st['uniform_path'] != 'ok' or st['spirv_val'] != 'ok' or not st['vk_same'] or \
                st['marker'] != '1 rewritten' or not st['indep_before'] or st['indep_after'] != 'ok' or not st['ssa_fixpoint']:
            row['verdict'] = 'FAILED'
            row['notes'].append('static: ' + json.dumps({x: st[x] for x in ('pass_is_after', 'uniform_path', 'spirv_val', 'vk_same', 'marker',
                                                                             'indep_before', 'indep_after', 'ssa_fixpoint')}))
        nontrivial = 0
        for scn, sc in scs[key].items():
            valid = before_valid(sc['bones'], lanes)
            cell = dict(before_valid=valid)
            for fill in (0x00, 0xcd):
                rb, ra, rg = (res[(key, scn, w, fill)] for w in ('before', 'after', 'ga'))
                bad = [w for w, x in (('before', rb), ('after', ra), ('ga', rg)) if x[1] is None]
                if bad:
                    cell[f'{fill:#04x}'] = 'ran no: ' + '; '.join(f'{w}: {x[2]}' for w, x in (('before', rb), ('after', ra), ('ga', rg)) if x[1] is None)
                    row['verdict'] = 'FAILED'
                    continue
                h = {w: {n: v[0] for n, v in x[1].items()} for w, x in (('before', rb), ('after', ra), ('ga', rg))}
                nz = sum(v for _, v in ra[1].values() if v)
                nontrivial += nz
                a_ga = h['after'] == h['ga']
                a_b = h['after'] == h['before']
                tally['after_eq_ga' if a_ga else 'after_ne_ga'] += 1
                if valid:
                    tally['after_eq_before_valid' if a_b else 'after_ne_before_valid'] += 1
                else:
                    tally['before_invalid_same' if a_b else 'before_invalid_lost'] += 1
                cell[f'{fill:#04x}'] = (f'after{"=" if a_ga else "!="}GA after{"=" if a_b else "!="}before'
                                        f' ({len(ra[1])} buffers, {nz} nontrivial words)')
                if not a_ga or (valid and not a_b):
                    row['verdict'] = 'FAILED'
                cell['info'] = {x: ra[2][x] for x in ('depth', 'rounds', 'grid')}
            row['scenarios'][scn] = dict(bones=sc['bones'], X=sc['X'], LP_NUM_THREADS=sc['lp'], **cell)
        if not nontrivial:
            row['verdict'] = 'FAILED'; row['notes'].append('no output word that is neither 0 nor the fill')
        for name, static in (k['mutants'] or {}).items():   # the negative controls: each one caught
            seen = []
            for scn in scs[key]:
                for fill in (0x00, 0xcd):
                    rm, rg = res[(key, scn, f'mut_{name}', fill)], res[(key, scn, 'ga', fill)]
                    if rm[1] is None or rg[1] is None or {n: v[0] for n, v in rm[1].items()} != {n: v[0] for n, v in rg[1].items()}:
                        seen.append(f'{scn}/{fill:#04x}')
            caught = bool(static or seen)
            neg[name][0 if caught else 1] += 1
            neg_static[name] += bool(static)
            neg_lvp[name] += bool(seen)
            row.setdefault('negative', {})[name] = dict(static='; '.join(static)[:200] or None, lavapipe=len(seen), caught=caught)
            if not caught:
                row['verdict'] = 'FAILED'; row['notes'].append(f'negative control {name} NOT caught: a check went blind')
        if row['verdict'] != 'ok':
            failed += 1
        report.append(row)

        def mark(s):
            cs = [s[f] for f in ('0x00', '0xcd') if f in s]
            if not all(c.startswith('after=GA') for c in cs):
                return '!GA'
            if s['before_valid']:
                return '' if all('after=before' in c for c in cs) else '!B'
            return '~' if any('after!=before' in c for c in cs) else '='
        print(f"{key}  {row['verdict']:6s}  rt {st['rt']['before']['analysis']} -> {st['rt']['after']['analysis']} runs {st['rt']['before']['runs']} -> {st['rt']['after']['runs']}  uniform {st['uniform_path']}  val {st['spirv_val']}"
              f"  pass=after {st['pass_is_after']}  " + ' '.join(f"{n}:{s['bones']}/{s['X']}{mark(s)}" for n, s in row['scenarios'].items()),
              flush=True)
        for n in row['notes']:
            print(f'    note: {n}')
    secs = time.time() - t0
    print(f'lavapipe {bits} bits ({lanes} lanes a coroutine); runs compared: {json.dumps(tally)}')
    if any(sum(v) for v in neg.values()):
        print('negative controls, kernels caught / missed (by a static check, by lavapipe): ' +
              ', '.join(f'{n} {c}/{m} ({neg_static[n]}, {neg_lvp[n]})' for n, (c, m) in neg.items()))
    print('marks: (none) after = GA = before; "=" after = GA = before though before may lose work there; "~" after = GA, before '
          'lost work (lavapipe, a whole vector returned); "!GA" / "!B" a difference that fails the kernel')
    summary = dict(kernels=len(report), runs=len(tasks), jobs=jobs, seconds=round(secs, 1), failed=failed, ncap=NCAP, lanes=lanes,
                   tally=tally, negative=dict(caught_missed=neg, static=neg_static, lavapipe=neg_lvp),
                   run_seconds=round(sum(r[3] for r in results), 1), rows=report)
    if a.out:
        a.out.mkdir(parents=True, exist_ok=True)
        (a.out / 'bexit_diff.json').write_text(json.dumps(summary, indent=1, default=str))
    print(f'bexit_diff: {len(report)} kernels, {len(tasks)} runs in {secs:.0f} s: ' + ('ok' if not failed else f'FAILED ({failed})'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
