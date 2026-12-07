#!/usr/bin/env python3
"""Rewrite Diablo III: Eternal Collection 2.7.7 (v1441792, NintendoSDK 8.2.0) modules (main, sdk)
for the HarmonyOS host inside nativegames-tools:1.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
EXPECTED = ROOT / 'assets' / 'expected-d3-v1441792.json'
ALL_MODULES = ('main', 'sdk')

ap = argparse.ArgumentParser()
ap.add_argument('--exefs', required=True, type=Path)
ap.add_argument('--out', required=True, type=Path)
ap.add_argument('--record', action='store_true')
ap.add_argument('--skip-equiv', action='store_true')
ap.add_argument('--modules', default=','.join(ALL_MODULES))
ap.add_argument('--equiv-jobs', type=int, default=0)
a = ap.parse_args()
MODULES = tuple(a.modules.split(','))
d2r = HERE.parent / 'oot' / 'd2r'
expected = json.loads(EXPECTED.read_text(encoding='utf-8'))
assert expected['modules'] == list(ALL_MODULES), f'{EXPECTED.name} lists {expected["modules"]}'
if not a.skip_equiv and importlib.util.find_spec('unicorn') is None:
    sys.exit('no unicorn in this Python: build nativegames-tools:1 or pass --skip-equiv')


def sha256(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def run(cmd, log, env):
    t = time.time()
    with open(log, 'w', encoding='utf-8') as f:
        r = subprocess.run([str(c) for c in cmd], stdout=f, stderr=subprocess.STDOUT, env=env)
    print(f'  {Path(log).name}: rc={r.returncode} {time.time() - t:.0f}s', flush=True)
    if r.returncode:
        tail = Path(log).read_text(encoding='utf-8', errors='replace').splitlines()[-30:]
        sys.exit(f'failed: {" ".join(map(str, cmd))} (see {log})\n' + '\n'.join(tail))


for name in MODULES:
    raw = (a.exefs / name).read_bytes()
    assert hashlib.sha256(raw).hexdigest() == expected['exefs_sha256'][name], f'{name}: ExeFS differs from {EXPECTED.name}'
    bid = raw[0x40:0x50].hex()
    assert bid == expected['build_id'][name], f'{name}: build id {bid}'
    flags = int.from_bytes(raw[0xc:0x10], 'little')
    assert raw[:4] == b'NSO0' and flags == 0x3F, f'{name}: unexpected flags {flags:#x}'
    u32 = lambda o: int.from_bytes(raw[o:o + 4], 'little')
    seg = [(u32(0x10 + 16 * i + 4), u32(0x10 + 16 * i + 8)) for i in range(3)]
    bss = u32(0x3c)
    want = expected['image'][name]
    assert (seg[0][1], seg[1][1], seg[2][1], bss, seg[2][0] + seg[2][1] + bss) == \
           (want['text'], want['rodata'], want['data'], want['bss'], want['size']), f'{name}: segment layout'
print('ExeFS matches', EXPECTED.name, flush=True)

base_env = dict(os.environ, DM_RULESET='native', DM_PRIVATE_GATES='0', LLVM_BIN='/usr/bin',
                DM_VCACHE=str(a.out / 'cache'), PYTHONDONTWRITEBYTECODE='1')
base_env.pop('DM_HOST_TP', None)
darwin, ohos, logs = a.out / 'rewritten-darwin', a.out / 'rewritten', a.out / 'logs'
for d in (darwin, ohos, logs):
    d.mkdir(parents=True, exist_ok=True)

recorded = dict(expected.get('rewritten_sha256') or {})
for name in MODULES:
    img = darwin / f'{name}.patched.bin'
    want = recorded.get(f'{name}.patched.bin')
    if not (img.exists() and want and sha256(img) == want):
        run([sys.executable, d2r / 'patch_nso.py', a.exefs / name, darwin, name], logs / f'darwin-{name}.log', base_env)
    got = sha256(img)
    if want:
        assert got == want, f'{name}: Darwin rewrite mismatch'
    elif a.record:
        recorded[f'{name}.patched.bin'] = got
    else:
        sys.exit(f'{name}: no recorded Darwin image hash; run with --record')
if a.record and recorded != expected.get('rewritten_sha256'):
    expected['rewritten_sha256'] = recorded
    EXPECTED.write_text(json.dumps(expected, indent=2) + '\n', encoding='utf-8')
    print('recorded Darwin hashes in', EXPECTED.name, flush=True)


def site_lists(folder, name):
    out = {}
    for kind in ('sites', 'cuts', 'params', 'obs'):
        p = folder / f'{name}.{kind}.tsv'
        out[kind] = sorted(p.read_text().splitlines()) if p.exists() else []
    g = folder / f'{name}.gates.tsv'
    out['gates'] = sorted(' '.join(l.split()[1:]) for l in g.read_text().splitlines()) if g.exists() else []
    return out


wrapper = HERE.parent / 'd2r_ohos.py'
host_reads, sets = {}, {}
for name in MODULES:
    run([sys.executable, wrapper, d2r, 'patch_nso.py', a.exefs / name, ohos, name], logs / f'ohos-{name}.log', base_env)
    x, y = site_lists(darwin, name), site_lists(ohos, name)
    for kind in x:
        assert x[kind] == y[kind], f'{name}: HarmonyOS rewrite differs in {kind}'
    da, oa = (darwin / f'{name}.patched.bin').read_bytes(), (ohos / f'{name}.patched.bin').read_bytes()
    assert len(da) == len(oa)
    words = 0
    for o in range(0, len(da) - 3, 4):
        if da[o:o + 4] != oa[o:o + 4]:
            dw, ow = int.from_bytes(da[o:o + 4], 'little'), int.from_bytes(oa[o:o + 4], 'little')
            assert dw & ~31 == 0xD53BD060 and ow == 0xD53BD040 | (dw & 31), f'{name}+{o:#x}: {dw:08x} -> {ow:08x}'
            words += 1
    assert da[len(da) & ~3:] == oa[len(oa) & ~3:]
    assert words > 0 or not x['sites'], f'{name}: {len(x["sites"])} sites but no host-register read'
    host_reads[name], sets[name] = words, {k: len(v) for k, v in x.items()}
    print(f'  {name}: identical to Darwin except {words} host-register reads; '
          + ', '.join(f'{k} {len(v)}' for k, v in x.items()), flush=True)
    run([sys.executable, wrapper, d2r, 'structck.py', ohos, name, a.exefs / name], logs / f'structck-{name}.log', base_env)

NOP, RET = 0xD503201F, 0xD65F03C0
PAC_HINTS = {8, 10, 12, 14, 24, 25, 26, 27, 28, 29, 30, 31, 7}


def pac_kind(w):
    if (w & 0xFFFFF01F) == 0xD503201F and ((w >> 5) & 0x7F) in PAC_HINTS:
        return 'hint', NOP
    if w in (0xD65F0BFF, 0xD65F0FFF):
        return 'retab/retaa', RET
    if (w & 0xFFFFC000) == 0xDAC10000:
        return 'register', NOP
    if (w & 0xFFFFFBE0) == 0xDAC143E0:
        return 'xpaci/xpacd', NOP
    if (w & 0xFFE0FC00) == 0x9AC03000:
        return 'pacga', 0xCA000000 | (w & 0x001F03FF)
    return None, None


def pac_left(w):
    return ((w & 0xFFFFFC1F) in (0xD63F081F, 0xD63F0C1F, 0xD61F081F, 0xD61F0C1F) or (w & 0xFEDFF800) == 0xD61F0800
            or (w & 0xFF200400) == 0xF8200400 or (w & 0xFFFFFBFF) == 0xD69F0BFF)


def fixup(name, key):
    for line in (ohos / f'{name}.fixups.tsv').read_text().splitlines():
        q = line.split()
        if len(q) == 3 and q[1] == key:
            return int(q[2], 16)
    raise KeyError(key)


pac = {}
for name in MODULES:
    img = bytearray((ohos / f'{name}.patched.bin').read_bytes())
    counts = {}
    for lo, hi in ((0, fixup(name, 'TEXT_END')), (fixup(name, 'PATCH_OFF'), len(img) & ~3)):
        for o in range(lo, hi & ~3, 4):
            w = int.from_bytes(img[o:o + 4], 'little')
            kind, rep = pac_kind(w)
            if kind:
                img[o:o + 4] = rep.to_bytes(4, 'little')
                counts[kind] = counts.get(kind, 0) + 1
            elif lo == 0 and pac_left(w):
                counts.setdefault('left', []).append(hex(o))
    assert 'left' not in counts, f'{name}: {counts}'
    (ohos / f'{name}.patched.bin').write_bytes(bytes(img))
    pac[name] = counts
    print(f'  {name}: PAC removed {counts}', flush=True)

equiv = {}
if not a.skip_equiv:
    EQUIV_LINE = re.compile(r'^EQUIV (\S+) (OK|FAIL) 站点=(\d+) 试验=(\d+) 有效试验=(\d+) 双异常=(\d+) 有效≥1站点=(\d+) '
                            r'有效≥(\d+)站点=(\d+) 零有效=(\d+) 分歧站点=(\d+) 门站点\(结构核对\)=(\d+) 已登记剪口\(结构核对\)=(\d+) '
                            r'观测门\(结构核对\)=(\d+) 变异=(\d+)（(.*?)） 抓到=(\d+) 漏抓=(\d+) seed=(\d+)\s*$', re.M)
    for name in MODULES:
        image, nso = darwin / f'{name}.patched.bin', a.exefs / name
        args = ['--seed', '1', '--min-eff', '2', '--max-extra', '16', '--mutate', '200' if name == 'main' else '100']
        jobs = a.equiv_jobs or max(1, min(os.cpu_count() or 2, 4))
        log = logs / f'equiv-{name}.log'
        print(f'  equiv {name}: running ({jobs} workers)...', flush=True)
        run([sys.executable, d2r / 'equiv.py', darwin, name, nso, '--jobs', jobs, *args, '--tsv', logs / f'equiv-{name}.tsv'],
            log, base_env)
        hits = EQUIV_LINE.findall(log.read_text(encoding='utf-8', errors='replace'))
        assert len(hits) == 1 and hits[0][0] == name
        (_, verdict, sites, trials, eff, both, eff1, min_eff, eff_min, zero, diverged, gate_sites, cut_sites, obs_sites,
         mutations, mut_by, caught, missed, seed) = hits[0]
        equiv[name] = dict(ok=verdict == 'OK', sites=int(sites), trials=int(trials), effective_trials=int(eff),
                           divergent_sites=int(diverged), zero_effective_sites=int(zero),
                           mutations_caught=int(caught), mutations_missed=int(missed))
        assert equiv[name]['ok'] and not equiv[name]['divergent_sites'] and not equiv[name]['mutations_missed']
        print(f'  equiv {name}: OK ({sites} sites, 0 divergent)', flush=True)

report = dict(
    format=1, status='pass', game='Diablo III: Eternal Collection', rom_version='v1441792', sdk='8.2.0',
    host='harmonyos-musl (tpidr_el0 slot base)',
    host_register_reads=host_reads, site_sets=sets, equiv=equiv, pointer_authentication_removed=pac,
    darwin_image_sha256={n: sha256(darwin / f'{n}.patched.bin') for n in MODULES},
    module_file_sha256={**{f'exefs/{n}': expected['exefs_sha256'][n] for n in MODULES},
                        **{f'rewritten/{n}.patched.bin': sha256(ohos / f'{n}.patched.bin') for n in MODULES}}
)
(ohos / 'phase12-validation.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
print('REWRITE D3 OK -> phase12-validation.json written', flush=True)
