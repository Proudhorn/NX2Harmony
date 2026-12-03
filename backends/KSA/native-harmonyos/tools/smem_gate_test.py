"""smem_gate.py's spill / kind / plan checks (docs/design/P2-spill.md 5.3.9) on hand-made SPIR-V modules shaped like the
translator's spill (Swap2-Native's Declarations.DeclareSharedSpill: a Coherent storage buffer, NumWorkgroups in the
interface, barriers with UniformMemory); no game data. The modules are assembled with spirv-as and validated with
spirv-val in nativegames-tools:1 (Docker); the gate runs here (the PC's Python 3.12).
  python -B native-harmonyos/tools/smem_gate_test.py [--out DIR]   (default: a temporary folder, removed afterwards)"""
import argparse, json, os, shutil, subprocess, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
GATE = HERE / 'smem_gate.py'
OUT = None   # run(): --out, or a temporary folder
SUF = 'b7530f698e76'

ASM = '''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %wgid {iface}
OpExecutionMode %main LocalSize 64 1 1
OpName %spill "cp_s0"
OpDecorate %wgid BuiltIn WorkgroupId
OpDecorate %nwg BuiltIn NumWorkgroups
OpDecorate %rta ArrayStride 4
OpMemberDecorate %blk 0 Offset 0
OpDecorate %blk BufferBlock
OpDecorate %spill DescriptorSet 0
OpDecorate %spill Binding 3
{coherent}
%void = OpTypeVoid
%fn = OpTypeFunction %void
%u32 = OpTypeInt 32 0
%v3 = OpTypeVector %u32 3
%pv3 = OpTypePointer Input %v3
%wgid = OpVariable %pv3 Input
%nwg = OpVariable %pv3 Input
%rta = OpTypeRuntimeArray %u32
%blk = OpTypeStruct %rta
%pblk = OpTypePointer Uniform %blk
%spill = OpVariable %pblk Uniform
%pu = OpTypePointer Uniform %u32
%c0 = OpConstant %u32 0
%c1 = OpConstant %u32 1
%c2 = OpConstant %u32 2
%c64 = OpConstant %u32 64
%sem = OpConstant %u32 {sem}
%msem = OpConstant %u32 {msem}
%arr = OpTypeArray %u32 %c64
%pwa = OpTypePointer Workgroup %arr
{wgvar}
%main = OpFunction %void None %fn
%l = OpLabel
%id = OpLoad %v3 %wgid
{nload}
%x = OpCompositeExtract %u32 %id 0
%p = OpAccessChain %pu %spill %c0 %x
OpStore %p %c1
OpControlBarrier %c2 %c2 %sem
{membar}
{atomic}
OpReturn
OpFunctionEnd
'''
GOOD = dict(nload='%n = OpLoad %v3 %nwg', iface='%nwg', coherent='OpDecorate %spill Coherent', sem='0x148', wgvar='',
            atomic='%a = OpAtomicIAdd %u32 %p %c1 %c0 %c1', membar='', msem='0x148')
VK = ('vk 1\nstage 5\nlocal 64 1 1\nc1 \nvin \nfout \ndepth 0\n'
      'b 0 1 6 4 -1 -1 0 0 1 0 0\n'
      'b 3 {count} {dtype} {kind} -1 -1 0 {rw} 1 0 4\n')


def vk_of(kind):
    """the .vk text with binding 3 of kind, or of (kind, count, dtype, rw); else one writable storage buffer"""
    kind, count, dtype, rw = kind if isinstance(kind, tuple) else (kind, 1, 7, 1)
    return VK.format(kind=kind, count=count, dtype=dtype, rw=rw)


# name -> (asm overrides, binding 3 (vk_of), the spill line or '', the expected problem fragments)
CASES = {
    'good':          ({}, 25, 'spill 256 0 1\n', []),
    'no_coherent':   (dict(coherent=''), 25, 'spill 256 0 1\n', ['not Coherent']),
    'no_nwg':        (dict(iface='', nload=''), 25, 'spill 256 0 1\n', ['NumWorkgroups']),
    'sem_108':       (dict(sem='0x108'), 25, 'spill 256 0 1\n', ['without UniformMemory']),
    'line_missing':  ({}, 25, '', ['without a spill line']),
    'kind_missing':  ({}, 6, 'spill 256 0 1\n', ['0 spill bindings']),
    'abi_2':         ({}, 25, 'spill 256 0 2\n', ['abi 1']),
    'two_lines':     ({}, 25, 'spill 256 0 1\nspill 256 0 1\n', ['2 spill lines']),
    'left_wrong':    (dict(wgvar='%wg = OpVariable %pwa Workgroup'), 25, 'spill 256 0 1\n', ['256 bytes of Workgroup storage left']),
    'left_right':    (dict(wgvar='%wg = OpVariable %pwa Workgroup'), 25, 'spill 256 256 1\n', []),
    'kind_0':        ({}, 0, '', ['kind 0']),
    'kind_26':       ({}, 26, '', ['kind 26']),
    'spill_ro':      ({}, (25, 1, 7, 0), 'spill 256 0 1\n', ['one writable storage buffer']),   # vk_spill.h kind_bad
    'spill_array':   ({}, (25, 2, 7, 1), 'spill 256 0 1\n', ['one writable storage buffer']),
    'spill_ubo':     ({}, (25, 1, 6, 1), 'spill 256 0 1\n', ['one writable storage buffer']),
    'membar_108':    (dict(membar='OpMemoryBarrier %c2 %msem', msem='0x108'), 25, 'spill 256 0 1\n', ['OpMemoryBarrier']),
    'membar_148':    (dict(membar='OpMemoryBarrier %c2 %msem'), 25, 'spill 256 0 1\n', []),
    'membar_plain':  (dict(iface='', nload='', coherent='', sem='0x108', membar='OpMemoryBarrier %c2 %msem', msem='0x108'), 6, '', []),
    'plain':         (dict(iface='', nload='', coherent='', sem='0x108'), 6, '', []),   # not spilled: nothing asked of it
    'plain_wg':      (dict(iface='', nload='', coherent='', sem='0x108', wgvar='%wg = OpVariable %pwa Workgroup'), 6, '', []),
}
KEYS = {name: f'{i + 1:02x}' * 32 for i, name in enumerate(CASES)}


def assemble():
    src = OUT / 'asm'
    src.mkdir(parents=True, exist_ok=True)
    for name, (ov, kind, line, _) in CASES.items():
        (src / f'{name}.spvasm').write_text(ASM.format(**dict(GOOD, **ov)), newline='\n')
    sh = ('set -e; for f in /f/asm/*.spvasm; do b=/f/asm/$(basename $f .spvasm).spv; spirv-as --target-env vulkan1.1 $f -o $b; '
          'spirv-val --target-env vulkan1.1 $b || echo "INVALID $b"; done; echo assembled')
    r = subprocess.run(['docker', 'run', '--rm', '-v', f'{str(OUT).replace(chr(92), "/")}:/f', 'nativegames-tools:1', 'sh', '-c', sh],
                       capture_output=True, text=True, env=dict(os.environ, MSYS_NO_PATHCONV='1'))
    print(r.stdout.strip(), r.stderr.strip())
    if r.returncode or 'INVALID' in r.stdout + r.stderr:
        sys.exit('assembly / validation failed')


def seed_of(names):
    d = OUT / ('seed-' + '-'.join(names))[:60]
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    for name in names:
        ov, kind, line, _ = CASES[name]
        v = f'{KEYS[name]}-{SUF}'
        shutil.copyfile(OUT / 'asm' / f'{name}.spv', d / f'{v}.spv')
        (d / f'{v}.vk').write_text(vk_of(kind) + line, newline='\n')
        (d / f'{KEYS[name]}.vv').write_text(f'{v}\t\n', newline='\n')
    return d


def gate(d, *extra):
    r = subprocess.run([sys.executable, '-B', str(GATE), str(d), '--json', str(d / 'gate.json'), '--audit', str(d / 'audit.tsv'), *extra],
                       capture_output=True, text=True)
    return r.returncode, json.loads((d / 'gate.json').read_text()), r.stdout + r.stderr


def plan_file(rows):
    p = OUT / 'plan.tsv'
    head = ['# smem_plan v1 (fixture)', '# -', '\t'.join(['key', 'class', 'declared', 'proven', 'slot', 'shared', 'smem_max', 'barriers',
            'nested', 'early_return', 'rt_barrier', 'subgroup', 'atomics', 'bindings', 'reason'])]
    body = ['\t'.join([k, c, str(dec), '-', '-', str(sh), str(mx), '0', '0', '0', '0', '-', '0', '-', '-']) for k, c, dec, sh, mx in rows]
    p.write_text('\n'.join(head + body) + '\n', newline='\n')
    return p


def main():
    global OUT
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', type=Path, help='keep the modules and the gate outputs in this folder')
    a = ap.parse_args()
    OUT = a.out.resolve() if a.out else Path(tempfile.mkdtemp(prefix='smem_gate_test_'))
    try:
        return run()
    finally:
        if not a.out:
            shutil.rmtree(OUT, ignore_errors=True)


def run():
    assemble()
    fails = 0
    for name, (ov, kind, line, want) in CASES.items():
        d = seed_of([name])
        code, j, out = gate(d)
        probs = j['check_failed'].get(f'{KEYS[name]}-{SUF}', [])
        ok = (code == (5 if want else 0)) and all(any(w in p for p in probs) for w in want) and (bool(probs) == bool(want))
        fails += not ok
        print(f'{"ok  " if ok else "FAIL"} {name:14s} exit {code} spilled {j["spilled"]} atomics {j["spill_atomics"]} problems {probs}')
    # plan: good (spilled) as B passes, as S / P(seed) fails; plain as B fails; P(fill) over the limit must spill
    d = seed_of(['good', 'plain', 'plain_wg'])
    g, p, q = KEYS['good'], KEYS['plain'], KEYS['plain_wg']
    for rows, mode, want_code, what in (
            ([(g, 'B', 49152, 49152, 4096)], 'seed', 0, 'B spilled'),
            ([(g, 'S', 49152, 2048, 0)], 'seed', 5, 'S spilled'),
            ([(g, 'P', 49152, 49152, 0)], 'seed', 5, 'P(seed) spilled'),
            ([(g, 'P', 49152, 49152, 0)], 'fill', 0, 'P(fill) over the limit spilled'),
            ([(g, 'P', 8192, 8192, 0)], 'fill', 5, 'P(fill) under the limit spilled'),
            ([(p, 'B', 49152, 49152, 4096)], 'seed', 5, 'B not spilled'),
            ([(p, 'S', 49152, 2048, 0)], 'seed', 0, 'S not spilled, within its bytes'),
            ([(q, 'S', 49152, 16, 0)], 'seed', 5, 'S over its proven bytes'),
            ([(q, 'S', 49152, 256, 0)], 'seed', 0, 'S at its proven bytes'),
            ([(p, 'P', 8192, 8192, 0)], 'fill', 0, 'P(fill) under the limit not spilled'),
            ([], 'seed', 0, 'no row: the good one spilled unplanned (listed)')):
        code, j, out = gate(d, '--plan', str(plan_file(rows)), '--mode', mode)
        ok = code == want_code
        fails += not ok
        print(f'{"ok  " if ok else "FAIL"} plan {what:45s} exit {code} {j["plan"]["mismatch"]} unplanned {len(j["plan"]["spilled_unplanned"])} '
              f'absent {len(j["plan"]["keys_absent"])}')
    # over the limit: exit 4 with --move too, and the module set aside with its row
    d = seed_of(['left_right'])
    code, j, out = gate(d, '--limit', '128', '--aside', str(d / 'aside'), '--move', '--tsv', str(d / 'over.tsv'))
    ok = code == 4 and j['moved'] and not any(d.glob('*.spv')) and not any(d.glob('*.vv')) and (d / 'aside').is_dir()
    fails += not ok
    print(f'{"ok  " if ok else "FAIL"} over the limit, moved: exit {code}; tsv tail {(d / "over.tsv").read_text().splitlines()[1].split(chr(9))[-4:]}')
    # over the limit, not moved: exit 4
    d = seed_of(['left_right'])
    code, j, out = gate(d, '--limit', '128')
    ok = code == 4 and not j['moved'] and any(d.glob('*.spv'))
    fails += not ok
    print(f'{"ok  " if ok else "FAIL"} over the limit, kept: exit {code}')
    # --only: a listed module only
    d = seed_of(['good', 'no_coherent'])
    (d / 'list.txt').write_text(f'{KEYS["good"]}-{SUF}.spv\n')
    code, j, out = gate(d, '--only', str(d / 'list.txt'))
    ok = code == 0 and j['scanned'] == 1 and j['spilled'] == 1
    fails += not ok
    print(f'{"ok  " if ok else "FAIL"} --only: exit {code}, scanned {j["scanned"]}, spilled {j["spilled"]}')
    # a dangling .vv row: exit 3
    d = seed_of(['good'])
    (d / f'{KEYS["good"]}.vv').write_text(f'{KEYS["good"]}-{SUF}\t\n{KEYS["good"]}-000000000000\t\n')
    code, j, out = gate(d)
    ok = code == 3
    fails += not ok
    print(f'{"ok  " if ok else "FAIL"} dangling row: exit {code}')
    print(f'{fails} failed')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
