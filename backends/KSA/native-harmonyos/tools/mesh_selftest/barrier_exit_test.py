"""Checks of tools/barrier_exit.py (an early return ahead of a nested workgroup barrier made a live flag; MKW P2 T4,
docs/design/P2-spill-impl.md 9) on small compute shaders, no game data. Each is compiled the way the seed's modules are
made (glslang, then the passes of tools/spirv_opt_seed.sh).

1. 'f1': the form of Mario Kart World's 84 barrier kernels (if (gid >= count) return; ... if (non-uniform) { if (uniform)
   { do { barrier; read the parent's word, write one's own } while (i < rounds) } }), race free (the words of a round in
   one half of a buffer, the next round's in the other). transform() (what the seed gets) must rewrite it: spirv-val;
   vk_shader.c's analysis -1 before, 0 after; one return; the marker; barrier_uniform.py finds the barrier uniform and the
   dead invocations idle (and the barrier not uniform before); the SSA pass leaves it as it is; deterministic; a second
   transform has nothing to do; SSA_PASSES are tools/spirv_opt_seed.sh's. On lavapipe, for counts that are and are not
   multiples of 64 (with workgroups past the count) and rounds 0, 1, 2, 5, the module after must give exactly what a
   Python model of the original gives, every output word and every word of the shared buffer. The module before is run
   too: lavapipe runs it right only when no 8-wide vector of the last workgroup has returned whole (bexit_diff.py), and
   must agree there.
2. Negative controls (bexit_mutants.py): seven wrong versions of f1's module after; each must be caught by the static
   checks (spirv-val, barrier_uniform.py) or by lavapipe against the model. A check that went blind would show here.
3. Forms the review raised that must come out right: two non-uniform selections around the barrier, the kept
   selection's uniform condition computed in R1, the outermost header's control value also used by R1's work (it is
   copied into J). Rewritten, valid, the independent checks clean, and on lavapipe the same as the module before where
   that is valid.
4. Forms that must be REFUSED: two barriers, a non-empty else arm around the barrier, a loop exit that is not uniform, an
   early return inside another construct, an early return that is not alone in its block, a return inside the
   flattened selection (after the loop: bone 0 would read its null condition and leave), a second, non-uniform return in
   R1 whose block is laid out after the barrier (the regions go by the control flow graph, not the layout).
5. Forms with nothing to do (left to the runtime): a barrier at the top level after the early return, a nested barrier
   without an early return.
6. The seed step (--seed, --spill-only, --keep, --log, --json) on a folder of such modules with .vk files: rewritten,
   uniform (marked), refused, unverified and 'other' as they should be; originals kept; a second run changes nothing and
   writes the same log; --require-all fails on the refused / unverified; tools/spirv_opt_seed.sh leaves the modules the
   step wrote as they are; a module whose kept original gives another result, one rewritten without a marker and one
   with another version's marker are 'stale' (an error); leftovers of a killed run are removed; --scan writes nothing.

  docker run --rm -v <port>:/repo mng-vk-host:lavapipe python3 /repo/native-harmonyos/tools/mesh_selftest/barrier_exit_test.py"""
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))
import barrier_exit as BX      # noqa: E402
import barrier_uniform as BU   # noqa: E402
import bexit_mutants as BM     # noqa: E402

SEED_PASSES = ['--eliminate-local-single-block', '--eliminate-local-single-store', '--eliminate-local-multi-store', '--eliminate-dead-code-aggressive',
               '--merge-blocks', '--simplify-instructions', '--eliminate-dead-code-aggressive']
HEAD = """#version 450
layout(local_size_x = 64) in;
layout(set = 0, binding = 0, std140) uniform U { uint count; uint rounds; uint n; uint pad; } u;
layout(set = 0, binding = 1, std430) coherent buffer S { uint s[]; } sp;
layout(set = 0, binding = 2, std430) buffer O { uint o[]; } ob;
"""
LOOP = """            uint parent = base + (gid - base - 1u) / 2u;
            uint i = 0u;
            do {
                memoryBarrierBuffer();
                barrier();
                uint v = sp.s[(i & 1u) * u.n + parent];
                acc = acc * 31u + v;
                sp.s[((i + 1u) & 1u) * u.n + gid] = acc;
                i++;
            } while (i < u.rounds);
"""
F1 = HEAD + """void main()
{
    uint gid = gl_WorkGroupID.x * 64u + gl_LocalInvocationID.x;
    if (gid >= u.count)
        return;
    uint base = gl_WorkGroupID.x * 64u;
    uint acc = gid * 2654435761u;
    sp.s[gid] = acc;
    if (gid != base) {
        if (u.rounds != 0u) {
""" + LOOP + """        }
    }
    ob.o[gid] = acc ^ 0x5bd1e995u;
}
"""
RIGHT = {   # 3: rewritten, and right
    'two flattened': F1.replace("""    if (gid != base) {
        if (u.rounds != 0u) {
""" + LOOP + """        }
    }
""", """    if (gid != base) {
        uint t = acc;
        if (gid != base + 5u) {
            if (u.rounds != 0u) {
""" + LOOP + """            }
        }
        acc = acc + (t & 1u);
    }
"""),
    'uniform cond in R1': F1.replace('    sp.s[gid] = acc;\n    if (gid != base) {\n        if (u.rounds != 0u) {',
                                     '    sp.s[gid] = acc;\n    bool go = u.rounds != 0u;\n    if (gid != base) {\n        if (go) {'),
    'ctl shared with R1 work': F1.replace('    uint acc = gid * 2654435761u;\n    sp.s[gid] = acc;\n    if (gid != base) {\n        if (u.rounds != 0u) {',
                                          '    uint r = u.rounds;\n    uint acc = gid * 2654435761u + r;\n    sp.s[gid] = acc;\n'
                                          '    if (gid != base) {\n        if (r != 0u) {').replace('} while (i < u.rounds);', '} while (i < r);'),
}
REFUSED = {
    'two barriers': F1.replace('                i++;\n', '                barrier();\n                i++;\n'),
    'a non-empty other arm': F1.replace('        }\n    }\n    ob.o[gid]', '        }\n    } else {\n        sp.s[gid] = 7u;\n    }\n    ob.o[gid]', 1),
    'a non-uniform loop exit': F1.replace('while (i < u.rounds)', 'while (i < u.rounds + (gid & 1u))'),
    'a nested early return': F1.replace('    if (gid >= u.count)\n        return;\n',
                                        '    if (u.rounds < 100u) {\n        if (gid >= u.count)\n            return;\n    }\n'),
    'an early return with work': F1.replace('    if (gid >= u.count)\n        return;\n',
                                            '    if (gid >= u.count) {\n        ob.o[gid] = 1u;\n        return;\n    }\n'),
    'a return in the flattened arm': F1.replace(LOOP + '        }\n    }\n', LOOP + '        }\n        if ((acc & 3u) != 1u) {\n'
                                                '            sp.s[gid] = acc;\n        } else {\n            return;\n        }\n    }\n'),
    'a return in R1 laid out after the barrier': F1.replace('    sp.s[gid] = acc;\n    if (gid != base) {',
                                                            '    sp.s[gid] = acc;\n    if (gid == base + 3u)\n        return;\n    if (gid != base) {'),
}
NOTHING = {
    'a top-level barrier': HEAD + """void main()
{
    uint gid = gl_WorkGroupID.x * 64u + gl_LocalInvocationID.x;
    if (gid >= u.count)
        return;
    sp.s[gid] = gid;
    barrier();
    ob.o[gid] = sp.s[gid ^ 1u];
}
""",
    'no early return': F1.replace('    if (gid >= u.count)\n        return;\n', ''),
}
UNIFORM = HEAD + """void main()
{
    uint gid = gl_WorkGroupID.x * 64u + gl_LocalInvocationID.x;
    sp.s[gid] = gid;
    for (uint i = 0u; i < u.rounds; i++) {
        barrier();
        sp.s[u.n + gid] = sp.s[gid ^ 1u] + i;
    }
    ob.o[gid] = sp.s[gid];
}
"""


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError(f'{" ".join(map(str, cmd))}\n{r.stdout}{r.stderr}')
    return r.stdout


def compile_seed_form(src, work, name):
    comp, spv, opt = work / f'{name}.comp', work / f'{name}.spv', work / f'{name}.opt.spv'
    comp.write_text(src)
    run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', '-S', 'comp', str(comp), '-o', str(spv)])
    run(['spirv-opt', '--target-env=vulkan1.1', *SEED_PASSES, str(spv), '-o', str(opt)])
    run(['spirv-val', '--target-env', 'vulkan1.1', str(opt)])
    return opt.read_bytes()


def return_after_barrier(b):
    """b with its second lone-OpReturn block (a return in R1) moved to the end of the entry function"""
    m = BX.Module(b)
    rets = [x for x in m.blocks if BX.op(x.term) == BX.OpReturn and not x.body and not x.phis]
    if len(rets) < 2:
        raise RuntimeError('no second return block')
    m.blocks.remove(rets[1])
    m.blocks.append(rets[1])
    return m.serialize()


def model(count, rounds, X):
    """the original's result: (o words, s words) with the buffers' first contents 0xcdcdcdcd"""
    n = X * 64
    M = 0xffffffff
    s = [0xcdcdcdcd] * (2 * n)
    o = [0xcdcdcdcd] * n
    acc = {}
    for g in range(min(count, n)):
        acc[g] = (g * 2654435761) & M
        s[g] = acc[g]
    for w in range(X):
        base = w * 64
        kids = [g for g in range(base + 1, min(base + 64, count, n))]
        if rounds:
            for i in range(rounds):
                read = {g: s[(i & 1) * n + base + (g - base - 1) // 2] for g in kids}
                for g in kids:
                    acc[g] = (acc[g] * 31 + read[g]) & M
                    s[((i + 1) & 1) * n + g] = acc[g]
    for g in acc:
        o[g] = acc[g] ^ 0x5bd1e995
    return o, s


def lavapipe(spv_path, csrun2, count, rounds, X, work):
    n = X * 64
    d = Path(tempfile.mkdtemp(prefix=f'run-{spv_path.stem}-{count}-{rounds}-{X}-', dir=work))
    (d / 'u.bin').write_bytes(struct.pack('<4I', count, rounds, n, 0))
    r = subprocess.run([str(csrun2), str(spv_path), '-g', str(X), '1', '1', f'0:u:16:{d / "u.bin"}', f'1:s:{8 * n}', f'2:s:{4 * n}'],
                       cwd=d, capture_output=True, text=True, timeout=120)
    if r.returncode:
        raise RuntimeError(r.stdout + r.stderr)
    rd = lambda f: list(struct.unpack(f'<{(d / f).stat().st_size // 4}I', (d / f).read_bytes()))
    out = rd('out_2.bin'), rd('out_1.bin')
    shutil.rmtree(d)
    return out


def main():
    os.environ.setdefault('VK_ICD_FILENAMES', '/usr/share/vulkan/icd.d/lvp_icd.json')
    work = Path(tempfile.mkdtemp(prefix='bexit_test_'))
    fails = []

    def check(cond, what):
        print(('ok    ' if cond else 'FAIL  ') + what, flush=True)
        if not cond:
            fails.append(what)

    # 0. the pass's SSA passes are the seed's
    sh = (HERE.parent / 'spirv_opt_seed.sh').read_text()
    m = re.search(r'spirv-opt --target-env=\$env (.*?) "\$s" -o', sh.replace('\\\n', ' '), re.S)
    check(m is not None and m.group(1).split() == BX.SSA_PASSES, 'SSA_PASSES are tools/spirv_opt_seed.sh\'s')
    # 1. the F1 form
    before = compile_seed_form(F1, work, 'f1')
    check(BX.runtime_check(before) == -1, 'f1 before: vk_shader.c analysis -1 (an early return ahead of a nested barrier)')
    check(len(BU.barrier_problems(before)) == 2, f'f1 before: barrier_uniform finds the barrier not uniform ({len(BU.barrier_problems(before))} branches)')
    r = BX.transform(before)
    check(r is not None, 'f1: rewritten ' + (BX.describe(r[1]) if r else ''))
    after = r[0]
    (work / 'f1.after.spv').write_bytes(after)
    (work / 'f1.before.spv').write_bytes(before)
    check(BX.validate(after) is None, 'f1 after: spirv-val')
    check(BX.runtime_check(after) == 0, 'f1 after: vk_shader.c analysis 0')
    check(BX.verify_uniform_path(after) is None, 'f1 after: one return, every construct around the barrier uniform (the pass\'s check)')
    check(BX.marker(after) == '1 rewritten', 'f1 after: marker "barrier_exit 1 rewritten"')
    check(BU.barrier_problems(after) == [] and BU.dead_guard_problems(after, before) == [],
          'f1 after: barrier_uniform: the barrier uniform, the dead invocations idle ' + '; '.join(BU.barrier_problems(after) + BU.dead_guard_problems(after, before))[:200])
    check(BX.ssa(after) == after, 'f1 after: the SSA pass leaves it as it is')
    check(BX.transform(after) is None, 'f1 after: a second pass has nothing to do')
    check(BX.transform(before)[0] == after, 'f1: the pass is deterministic')
    csrun2 = work / 'csrun2'
    run(['gcc', '-O1', '-Wall', '-Werror', '-o', str(csrun2), str(HERE / 'csrun2.c'), '-lvulkan'])
    lanes = 8
    agree = lost = 0
    for count in (1, 7, 8, 9, 56, 57, 63, 64, 65, 100, 120, 127, 128, 200):
        for rounds in (0, 1, 2, 5):
            X = math.ceil(count / 64) + 1
            want = model(count, rounds, X)
            got = lavapipe(work / 'f1.after.spv', csrun2, count, rounds, X, work)
            check(got == want, f'f1 after = the model: count {count} rounds {rounds} groups {X}')
            old = lavapipe(work / 'f1.before.spv', csrun2, count, rounds, X, work)
            valid = count % 64 == 0 or count % 64 > 64 - lanes or rounds <= 1
            if valid:
                check(old == want, f'f1 before = the model where lavapipe runs it right: count {count} rounds {rounds}')
                agree += 1
            else:
                lost += old != want
    print(f'      f1 before on lavapipe: {agree} runs where it must be right (all were), {lost} other runs lost work '
          '(a whole vector returned: lavapipe stops the workgroup)')
    # 2. negative controls
    for name in BM.NAMES:
        mut = BM.mutate(after, name)
        p = work / f'mut_{name}.spv'
        p.write_bytes(mut)
        static = BM.static_problems(mut, before)
        dynamic = None   # both kinds of check, so that the report says which of them see it
        for count in (1, 9, 57, 63, 64, 65, 100, 128):
            for rounds in (0, 1, 2):
                X = math.ceil(count / 64) + 1
                try:
                    got = lavapipe(p, csrun2, count, rounds, X, work)
                except RuntimeError as e:
                    dynamic = f'count {count} rounds {rounds}: did not run ({str(e)[-80:]})'
                    break
                if got != model(count, rounds, X):
                    dynamic = f'count {count} rounds {rounds}'
                    break
            if dynamic:
                break
        check(bool(static or dynamic), f'negative control {name}: caught (static: {"; ".join(static)[:120] or "-"}; lavapipe: {dynamic or "-"})')
    # 3. forms that must come out right
    for name, src in RIGHT.items():
        b = compile_seed_form(src, work, name.replace(' ', '_'))
        try:
            r = BX.transform(b)
        except BX.Refused as e:
            check(False, f'{name}: refused ({e})')
            continue
        check(r is not None, f'{name}: rewritten ' + (BX.describe(r[1]) if r else ''))
        if not r:
            continue
        a = r[0]
        pa, pb = work / f'{name.replace(" ", "_")}.after.spv', work / f'{name.replace(" ", "_")}.before.spv'
        pa.write_bytes(a)
        pb.write_bytes(b)
        check(BX.validate(a) is None and BU.barrier_problems(a) == [] and BU.dead_guard_problems(a, b) == [],
              f'{name}: spirv-val, barrier_uniform clean')
        same = runs = 0
        for count in (64, 128, 121, 63, 60):   # the last workgroup has no whole 8-wide vector returned: before is right
            for rounds in (0, 1, 3):
                X = math.ceil(count / 64)
                runs += 1
                same += lavapipe(pa, csrun2, count, rounds, X, work) == lavapipe(pb, csrun2, count, rounds, X, work)
        check(same == runs, f'{name}: after = before on lavapipe in {same} of {runs} runs')
    # 4. refused
    for name, src in REFUSED.items():
        b = compile_seed_form(src, work, name.replace(' ', '_'))
        if name == 'a return in R1 laid out after the barrier':
            b = return_after_barrier(b)
            m = BX.Module(b)
            order = [x.label for x in m.blocks]
            bar = next(x.label for x in m.blocks if any(BX.op(y) == BX.OpControlBarrier for y in x.body))
            rets = [x.label for x in m.blocks if BX.op(x.term) == BX.OpReturn]
            check(BX.validate(b) is None and BX.runtime_check(b) == -1 and len(rets) == 3 and
                  sum(order.index(r) < order.index(bar) for r in rets) == 1,
                  f'{name}: the stand-in is valid, the analysis -1, one return ahead of the barrier by the layout')
        try:
            BX.transform(b)
            check(BX.runtime_check(b) != -1, f'{name}: not rewritten (vk_shader.c analysis {BX.runtime_check(b)})')
        except BX.Refused as e:
            check(True, f'{name}: refused ({e})')
    # 5. nothing to do
    for name, src in NOTHING.items():
        b = compile_seed_form(src, work, name.replace(' ', '_'))
        check(BX.transform(b) is None, f'{name}: nothing to do (vk_shader.c analysis {BX.runtime_check(b)})')
    # 6. the seed step
    seed_step(work, check)
    print(f'barrier_exit_test: {"ok" if not fails else f"FAILED ({len(fails)})"}')
    return 1 if fails else 0


def seed_step(work, check):
    root = work / 'seedstep'
    d, keep = root / 'shaders', root / 'pre-bexit'
    d.mkdir(parents=True)
    spill, plain = 'stage 5\nlocal 64 1 1\nspill 49152 0 1\n', 'stage 5\nlocal 64 1 1\n'
    forms = {'f1-spill': (F1, spill), 'uniform-spill': (UNIFORM, spill), 'twobar-spill': (REFUSED['two barriers'], spill),
             'noret-spill': (NOTHING['no early return'], spill), 'toplevel-spill': (NOTHING['a top-level barrier'], spill),
             'f1-plain': (F1, plain), 'nobar-spill': (F1.replace('                barrier();\n', ''), spill)}
    orig = {}
    for name, (src, vk) in forms.items():
        orig[name] = compile_seed_form(src, work, f'seed_{name}')
        (d / f'{name}.spv').write_bytes(orig[name])
        (d / f'{name}.vk').write_text(vk)
    (d / '.x.spv.bexit-tmp').write_bytes(b'left')
    (d / 'y.spv.bexit').write_bytes(b'left')
    want = dict(bexit=['f1-spill.spv'], uniform=['uniform-spill.spv'], refused=['twobar-spill.spv'],
                unverified=['noret-spill.spv', 'toplevel-spill.spv'], stale=[], error=[])

    def step(*extra, log='log.txt', js='step.json'):
        args = ['--seed', str(d), '--spill-only', '--keep', str(keep), '--log', str(root / log), '--json', str(root / js), '--jobs', '2', *extra]
        code = BX.main(args)
        return code, json.loads((root / js).read_text())
    snap = lambda: {p.name: p.read_bytes() for p in d.iterdir()}
    # --scan: nothing written
    s0 = snap()
    BX.main(['--scan', str(d), '--spill-only'])
    check(snap() == s0, 'seed step --scan: nothing written')
    code, j = step()
    check(code == 0 and j['modules'] == want and j['other_modules'] == ['f1-plain.spv'],
          f'seed step: statuses as expected (exit {code}): ' + json.dumps(j['modules']) + ' other ' + json.dumps(j['other_modules']))
    check(not (d / '.x.spv.bexit-tmp').exists() and not (d / 'y.spv.bexit').exists(), 'seed step: a killed run\'s leftovers removed')
    f1 = (d / 'f1-spill.spv').read_bytes()
    check(f1 == BX.transform(orig['f1-spill'])[0] and (keep / 'f1-spill.spv').read_bytes() == orig['f1-spill'], 'seed step: f1 rewritten, its original kept')
    u = (d / 'uniform-spill.spv').read_bytes()
    check(BX.marker(u) == '1 uniform' and u == BX.add_marker(orig['uniform-spill'], 'uniform') and BX.validate(u) is None
          and not (keep / 'uniform-spill.spv').exists(),
          'seed step: the uniform kernel marked "barrier_exit 1 uniform" (nothing else changed, no original kept), valid')
    check(all((d / f'{n}.spv').read_bytes() == orig[n] for n in ('twobar-spill', 'noret-spill', 'toplevel-spill', 'f1-plain', 'nobar-spill')),
          'seed step: refused, unverified, other and barrier-less modules left as they are')
    log1 = (root / 'log.txt').read_text()
    s1 = snap()
    code, j2 = step(log='log2.txt', js='step2.json')
    check(code == 0 and snap() == s1 and (root / 'log2.txt').read_text() == log1,
          'seed step again (a --check on the same volume): nothing changes, the same log')
    code, _ = step('--require-all', log='log3.txt', js='step3.json')
    check(code == 1, 'seed step --require-all: refused / unverified kernels are an error')
    # the seed's SSA script after the step leaves what it wrote as it is (a later --check or --resume)
    r = subprocess.run(['sh', str(HERE.parent / 'spirv_opt_seed.sh'), str(d), '2'], capture_output=True, text=True)
    check(r.returncode == 0 and (d / 'f1-spill.spv').read_bytes() == f1 and (d / 'uniform-spill.spv').read_bytes() == u,
          'tools/spirv_opt_seed.sh after the step: the rewritten and the marked modules kept as they are')
    # stale: another original kept; a rewrite without a marker; another version's marker
    (keep / 'f1-spill.spv').write_bytes(orig['twobar-spill'])
    code, j = step(log='log4.txt', js='step4.json')
    check(code == 1 and j['modules']['stale'] == ['f1-spill.spv'], f'stale: a kept original that gives another module ({j["modules"]["stale"]})')
    (keep / 'f1-spill.spv').write_bytes(orig['f1-spill'])
    (keep / 'noret-spill.spv').write_bytes(orig['noret-spill'])
    code, j = step(log='log5.txt', js='step5.json')
    check(code == 1 and j['modules']['stale'] == ['noret-spill.spv'], f'stale: no marker but an original kept ({j["modules"]["stale"]})')
    (keep / 'noret-spill.spv').unlink()
    (d / 'twobar-spill.spv').write_bytes(BX.add_marker(orig['twobar-spill'], 'rewritten').replace(b'barrier_exit 1', b'barrier_exit 2'))
    code, j = step(log='log6.txt', js='step6.json')
    check(code == 1 and j['modules']['stale'] == ['twobar-spill.spv'], f'stale: another version\'s marker ({j["modules"]["stale"]})')


if __name__ == '__main__':
    sys.exit(main())
