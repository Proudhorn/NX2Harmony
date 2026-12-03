# Rewrite Mario Kart World 1.8.0's (v917504, SDK 21.4.0) four code modules (main, subsdk0, subsdk1, sdk) for the HarmonyOS
# host, inside the nativegames-tools:1 container (tools/docker/d2r.Dockerfile). Derived from oot/rewrite_oot.py
# (docs/DESIGN-MKW.md 4.1). The inputs are the dump's ExeFS NSOs as they are: three LZ4 segments, no ZBIC
# (assets/expected-mkw-v917504.json), which patch_nso.py, structck.py and equiv.py decompress themselves
# (oot/d2r/patch_nso.py:34-42, oot/d2r/nsoimg.py load), so there is no --plain copy and no plain_sha256. Steps:
#   1. the ExeFS modules against assets/expected-mkw-v917504.json: SHA-256, the 16-byte NSO build id (header 0x40-0x50),
#      NSO0 with flags 0x3F, and the segment sizes of its "image" table;
#   2. the Darwin rewrite (DM_RULESET=native, DM_PRIVATE_GATES=0): with --record its image hashes are written to the
#      expected file the first time (only its "rewritten_sha256" entry changes); afterwards they must reproduce;
#   3. the HarmonyOS rewrite (../d2r_ohos.py: the Darwin form with tpidr_el0);
#   4. the same site / cut / param / obs / gate sets as the Darwin rewrite, and the same image word for word except the
#      host-register reads (mrs xN, tpidrro_el0 -> mrs xN, tpidr_el0);
#   5. structck.py, word by word, with the HarmonyOS register layout;
#   6. pointer authentication removed from the HarmonyOS images: the same rules as oot/rewrite_oot.py step 7. This game
#      signs with the B key only (pacibsp / autibsp / retab and the hint forms), which the rules cover; pac_left stays
#      the gate for an authenticated branch or load nothing here handles. Before step 7 because it takes seconds and
#      step 7 hours: a module this gate stops costs no equivalence run;
#   7. equiv.py, new for this game (Z-A and OoT never ran it): every rewrite site run in unicorn against its original
#      instructions from random states (registers, flags, vector registers, memory writes, end PC, faults), plus the
#      mutation controls; the gate is "EQUIV <module> OK": 0 divergent sites, 0 sites without an effective trial, every
#      control caught (as totk-android's scripts/verify_rewrites.py:67-77 reads it). It runs on the Darwin image:
#      equiv.py emulates the two host layouts hostreg.py knows, Darwin (slot base = TPIDRRO_EL0) and Linux / Android
#      (slot base = *(TPIDR_EL0 + 16)); the HarmonyOS form (slot base = TPIDR_EL0 itself, d2r_ohos.py) is neither, and
#      under d2r_ohos.py equiv.py would place the slot block in TPIDRRO_EL0 while the code reads TPIDR_EL0. Step 4 has
#      shown that the HarmonyOS image is the Darwin image except those register reads; what the runtime puts in TPIDR_EL0
#      is checked on the device (runtime/host_tp.c, loader.c check_host_register). Step 6's replacements are not part
#      of it (each is the instruction with nothing signed, as on OoT). A passing run is remembered in
#      <out>/logs/equiv-<module>.json (image, NSO and tool hashes, arguments) and not repeated. --skip-equiv (NX2Harmony's
#      builds) leaves step 7 out: the rewrite is deterministic, and step 2 has then reproduced every module's recorded
#      Darwin image (rewritten_sha256, the images this project's equiv run passed on), so the same bytes need no new
#      proof; the report's equiv entry of each module says so (skipped, the image hash). Not with --record, and no
#      unicorn needed;
#   8. <out>/rewritten/phase12-validation.json with steps 4-7's counts (what prepare_runtime_mkw.py and
#      gen_embed_ohos.py bind to).
# Everything written here is game material: it stays under prepared/ (ignored), never committed or published.
# usage (in the container; the dump's exefs mounted read-only):
#   python3 rewrite_mkw.py --exefs <exefs folder> --out <folder> [--record] [--modules main,subsdk0,subsdk1,sdk]
#                          [--equiv-jobs N | --skip-equiv] [--android /android (accepted, unused)]
import argparse, hashlib, importlib.util, json, os, re, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
EXPECTED = ROOT / 'assets' / 'expected-mkw-v917504.json'
ALL_MODULES = ('main', 'subsdk0', 'subsdk1', 'sdk')   # runtime/loader.c names[NM] under TOTK_GAME_MKW

ap = argparse.ArgumentParser()
ap.add_argument('--android', type=Path, help='accepted for the command line the other drivers take; unused')
ap.add_argument('--exefs', required=True, type=Path, help="the dump's updates/917504/exefs (read only)")
ap.add_argument('--out', required=True, type=Path)
ap.add_argument('--record', action='store_true', help='write the Darwin image hashes the first time')
ap.add_argument('--modules', default=','.join(ALL_MODULES))
ap.add_argument('--equiv-jobs', type=int, default=0, help='equiv.py worker processes (default: by CPUs and free memory)')
ap.add_argument('--skip-equiv', action='store_true',
                help='leave out step 7 (equiv.py, hours): only with every Darwin image reproducing its recorded hash')
a = ap.parse_args()
if a.skip_equiv and a.record:
    sys.exit('--skip-equiv needs the recorded Darwin image hashes: not with --record')
MODULES = tuple(a.modules.split(','))
d2r = HERE.parent / 'oot' / 'd2r'   # the reference's d2r copy with the Z-A additions (README.md there lists them)
expected = json.loads(EXPECTED.read_text(encoding='utf-8'))
assert expected['modules'] == list(ALL_MODULES), f'{EXPECTED.name} lists {expected["modules"]}'
assert set(MODULES) <= set(ALL_MODULES) and len(set(MODULES)) == len(MODULES), f'--modules {a.modules}'
if not a.skip_equiv and importlib.util.find_spec('unicorn') is None:   # step 7; checked before steps 2-6 run
    sys.exit('no unicorn in this Python: rebuild nativegames-tools:1 from tools/docker/d2r.Dockerfile')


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
        sys.exit(f'failed: {" ".join(map(str, cmd))} (see {log})')


for name in MODULES:   # 1
    raw = (a.exefs / name).read_bytes()
    assert hashlib.sha256(raw).hexdigest() == expected['exefs_sha256'][name], f'{name}: ExeFS differs from {EXPECTED.name}'
    bid = raw[0x40:0x50].hex()
    assert bid == expected['build_id'][name], f'{name}: build id {bid}'
    flags = int.from_bytes(raw[0xc:0x10], 'little')
    assert raw[:4] == b'NSO0' and flags == 0x3F, f'{name}: not an NSO with three LZ4 segments (flags {flags:#x})'
    u32 = lambda o: int.from_bytes(raw[o:o + 4], 'little')
    seg = [(u32(0x10 + 16 * i + 4), u32(0x10 + 16 * i + 8)) for i in range(3)]   # (memory offset, size): text, rodata, data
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


def record(hashes):
    """Write only the expected file's "rewritten_sha256" entry, the rest of the file as it is; a plain rewrite of the
    whole file if that entry cannot be found as one flat object."""
    text = EXPECTED.read_text(encoding='utf-8')
    block = json.dumps(hashes, indent=2).replace('\n', '\n  ')
    new, n = re.subn(r'"rewritten_sha256":\s*\{[^{}]*\}', lambda m: f'"rewritten_sha256": {block}', text, count=1)
    whole = dict(expected, rewritten_sha256=hashes)
    if n != 1 or json.loads(new) != whole:
        new = json.dumps(whole, indent=2) + '\n'
    EXPECTED.write_text(new, encoding='utf-8')


recorded = dict(expected.get('rewritten_sha256') or {})
for name in MODULES:   # 2
    img = darwin / f'{name}.patched.bin'
    want = recorded.get(f'{name}.patched.bin')
    if not (img.exists() and want and sha256(img) == want):
        run([sys.executable, d2r / 'patch_nso.py', a.exefs / name, darwin, name], logs / f'darwin-{name}.log', base_env)
    got = sha256(img)
    if want:
        assert got == want, f'{name}: the Darwin rewrite does not reproduce the recorded image'
    elif a.record:
        recorded[f'{name}.patched.bin'] = got
    else:
        sys.exit(f'{name}: no recorded Darwin image hash; run again with --record after checking the logs')
if a.record and recorded != expected.get('rewritten_sha256'):
    record(recorded)
    expected['rewritten_sha256'] = recorded
    print('recorded the Darwin image hashes in', EXPECTED.name, flush=True)
print('Darwin rewrite matches the recorded hashes', flush=True)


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
for name in MODULES:   # 3-5
    run([sys.executable, wrapper, d2r, 'patch_nso.py', a.exefs / name, ohos, name], logs / f'ohos-{name}.log', base_env)
    x, y = site_lists(darwin, name), site_lists(ohos, name)
    for kind in x:
        assert x[kind] == y[kind], f'{name}: HarmonyOS rewrite has different {kind} ({len(x[kind])} vs {len(y[kind])})'
    da, oa = (darwin / f'{name}.patched.bin').read_bytes(), (ohos / f'{name}.patched.bin').read_bytes()
    assert len(da) == len(oa), f'{name}: image size differs from the Darwin rewrite'
    words = 0
    for o in range(0, len(da) - 3, 4):
        if da[o:o + 4] != oa[o:o + 4]:
            dw, ow = int.from_bytes(da[o:o + 4], 'little'), int.from_bytes(oa[o:o + 4], 'little')
            assert dw & ~31 == 0xD53BD060 and ow == 0xD53BD040 | (dw & 31), f'{name}+{o:#x}: {dw:08x} -> {ow:08x}'
            words += 1
    assert da[len(da) & ~3:] == oa[len(oa) & ~3:] and words > 0
    host_reads[name], sets[name] = words, {k: len(v) for k, v in x.items()}
    print(f'  {name}: identical to the Darwin image except {words} host-register reads; '
          + ', '.join(f'{k} {len(v)}' for k, v in x.items()), flush=True)
    run([sys.executable, wrapper, d2r, 'structck.py', ohos, name, a.exefs / name], logs / f'structck-{name}.log', base_env)


# 6. Pointer authentication: the Switch 2's Cortex-A78C signs return addresses, and the phone may have no PAC (retab,
# pacia, autib, xpaci are then undefined instructions) or keys the host's own code does not share, so every PAC
# instruction becomes the instruction it is with nothing signed: the hint forms, the register forms and xpac nop (a
# pointer stays unsigned, as it already is), retaa / retab ret, pacga eor (below). Text and the rewriter's patch area (it
# copies original instructions); counted per kind. Same rules as oot/rewrite_oot.py:117-158.
NOP, RET = 0xD503201F, 0xD65F03C0
PAC_HINTS = {8, 10, 12, 14, 24, 25, 26, 27, 28, 29, 30, 31, 7}   # pacia1716 .. autibsp, xpaclri (hint #imm)
def pac_kind(w):
    if (w & 0xFFFFF01F) == 0xD503201F and ((w >> 5) & 0x7F) in PAC_HINTS: return 'hint', NOP
    if w in (0xD65F0BFF, 0xD65F0FFF): return 'retab/retaa', RET
    if (w & 0xFFFFC000) == 0xDAC10000: return 'register', NOP   # pacia .. autdzb Xd, Xn|sp (opcode 0..15)
    if (w & 0xFFFFFBE0) == 0xDAC143E0: return 'xpaci/xpacd', NOP
    # pacga Xd, Xn, Xm|sp: the sdk's setjmp / longjmp checksum the saved registers with it and compare; both sides run
    # the same code, so any deterministic mix keeps them equal: eor Xd, Xn, Xm (no Xm = sp expected).
    if (w & 0xFFE0FC00) == 0x9AC03000:
        assert (w >> 16) & 31 != 31, f'pacga with sp: {w:08x}'
        return 'pacga', 0xCA000000 | (w & 0x001F03FF)
    return None, None
def pac_left(w):   # what nothing above handles: authenticated branches and loads (fail if one appears in the text)
    return ((w & 0xFFFFFC1F) in (0xD63F081F, 0xD63F0C1F, 0xD61F081F, 0xD61F0C1F) or (w & 0xFEDFF800) == 0xD61F0800
            or (w & 0xFF200400) == 0xF8200400 or (w & 0xFFFFFBFF) == 0xD69F0BFF)
def fixup(name, key):
    for line in (ohos / f'{name}.fixups.tsv').read_text().splitlines():
        q = line.split()
        if len(q) == 3 and q[1] == key: return int(q[2], 16)
    raise KeyError(key)
pac = {}
for name in MODULES:   # 6
    img = bytearray((ohos / f'{name}.patched.bin').read_bytes())
    counts = {}
    for lo, hi in ((0, fixup(name, 'TEXT_END')), (fixup(name, 'PATCH_OFF'), len(img) & ~3)):
        for o in range(lo, hi & ~3, 4):
            w = int.from_bytes(img[o:o + 4], 'little')
            kind, rep = pac_kind(w)
            if kind:
                img[o:o + 4] = rep.to_bytes(4, 'little'); counts[kind] = counts.get(kind, 0) + 1
            elif lo == 0 and pac_left(w):
                counts.setdefault('left (authenticated branch / load)', []).append(hex(o))
    assert 'left (authenticated branch / load)' not in counts, f'{name}: {counts}'
    (ohos / f'{name}.patched.bin').write_bytes(bytes(img))
    pac[name] = counts
    print(f'  {name}: pointer authentication removed {counts}', flush=True)

# 7. Emulator equivalence (see the header). One module at a time, each using the container's processors: the worker
# count follows the CPUs this container may use and its free memory (each worker holds two emulators with the image
# mapped, two 16 MiB arenas and the image copies; about three images plus 128 MiB is assumed per worker).
EQUIV_LINE = re.compile(r'^EQUIV (\S+) (OK|FAIL) 站点=(\d+) 试验=(\d+) 有效试验=(\d+) 双异常=(\d+) 有效≥1站点=(\d+) '
                        r'有效≥(\d+)站点=(\d+) 零有效=(\d+) 分歧站点=(\d+) 门站点\(结构核对\)=(\d+) 已登记剪口\(结构核对\)=(\d+) '
                        r'观测门\(结构核对\)=(\d+) 变异=(\d+)（(.*?)） 抓到=(\d+) 漏抓=(\d+) seed=(\d+)\s*$', re.M)
EQUIV_TOOLS = ('equiv.py', 'nsoimg.py', 'hostreg.py', 'relr.py')


def equiv_jobs(image_bytes):
    cpus = len(os.sched_getaffinity(0)) if hasattr(os, 'sched_getaffinity') else (os.cpu_count() or 1)
    avail = None
    try:
        for line in open('/proc/meminfo'):
            if line.startswith('MemAvailable:'):
                avail = int(line.split()[1]) * 1024
    except OSError:
        pass
    per = 3 * image_bytes + (128 << 20)
    return max(1, min(cpus, int(avail * 0.75) // per if avail else cpus)), cpus, avail


equiv = {}
for name in MODULES if a.skip_equiv else ():
    # step 2 asserted this image against its recorded hash (and --record is refused with --skip-equiv): the bytes the
    # project's own equiv run passed on
    got = sha256(darwin / f'{name}.patched.bin')
    assert got == recorded.get(f'{name}.patched.bin'), f'{name}: --skip-equiv without the recorded Darwin image'
    equiv[name] = dict(ok=True, skipped='--skip-equiv', image='rewritten-darwin', image_sha256=got,
                       basis=f'the recorded rewritten_sha256 of {EXPECTED.name}: the image equiv.py passed on')
    print(f'  equiv {name}: skipped (--skip-equiv): the Darwin image is the recorded one', flush=True)
for name in () if a.skip_equiv else MODULES:
    image, nso = darwin / f'{name}.patched.bin', a.exefs / name
    args = ['--seed', '1', '--min-eff', '2', '--max-extra', '16', '--mutate', '300' if name == 'main' else '150']
    key = dict(image=sha256(image), nso=expected['exefs_sha256'][name], args=args,
               tools={t: sha256(d2r / t) for t in EQUIV_TOOLS})
    stamp = logs / f'equiv-{name}.json'
    old = json.loads(stamp.read_text()) if stamp.exists() else {}
    if old.get('key') == key and old.get('result', {}).get('ok'):
        equiv[name] = old['result']
        print(f'  equiv {name}: passed before with these inputs ({stamp.name})', flush=True)
        continue
    jobs, cpus, avail = equiv_jobs(image.stat().st_size)
    jobs = a.equiv_jobs or jobs
    nsites = sum(1 for _ in open(darwin / f'{name}.sites.tsv'))
    print(f'  equiv {name}: {nsites} site lines, {jobs} workers ({cpus} CPUs, '
          f'{avail / 2**30:.1f} GiB available)' if avail else f'  equiv {name}: {nsites} site lines, {jobs} workers', flush=True)
    log = logs / f'equiv-{name}.log'
    run([sys.executable, d2r / 'equiv.py', darwin, name, nso, '--jobs', jobs, *args, '--tsv', logs / f'equiv-{name}.tsv'],
        log, base_env)
    hits = EQUIV_LINE.findall(log.read_text(encoding='utf-8', errors='replace'))
    assert len(hits) == 1 and hits[0][0] == name, f'{name}: no single EQUIV summary line in {log}'
    (_, verdict, sites, trials, eff, both, eff1, min_eff, eff_min, zero, diverged, gate_sites, cut_sites, obs_sites,
     mutations, mut_by, caught, missed, seed) = hits[0]
    result = dict(ok=verdict == 'OK', sites=int(sites), trials=int(trials), effective_trials=int(eff),
                  both_fault_trials=int(both), sites_effective_ge1=int(eff1), sites_effective_ge_min=int(eff_min),
                  min_eff=int(min_eff), zero_effective_sites=int(zero), divergent_sites=int(diverged),
                  host_gate_sites=int(gate_sites), cut_sites=int(cut_sites), observation_sites=int(obs_sites),
                  mutations=int(mutations), mutations_by_kind=mut_by, mutations_caught=int(caught),
                  mutations_missed=int(missed), seed=int(seed), image='rewritten-darwin', log_sha256=sha256(log))
    assert result['ok'] and not result['divergent_sites'] and not result['zero_effective_sites'] \
        and not result['mutations_missed'] and result['mutations_caught'] == result['mutations'], f'{name}: {result} (see {log})'
    stamp.write_text(json.dumps(dict(key=key, result=result), indent=1) + '\n')
    equiv[name] = result
    print(f'  equiv {name}: OK, {sites} sites, {trials} trials ({eff} effective), 0 divergent, '
          f'{caught}/{mutations} mutations caught', flush=True)

report = dict(format=1, status='pass', game='Mario Kart World', rom_version='v917504', sdk='21.4.0',
              host='harmonyos-musl (tpidr_el0 slot base, key page = TP offsets of the runtime library TLS slots)',
              scope='Darwin image (recorded) word for word except host-register reads; same sites; structck; pointer '
                    'authentication removed; ' + ('equiv not run (--skip-equiv): the Darwin images are the recorded ones'
                    if a.skip_equiv else 'equiv on the Darwin image (0 divergent sites, every mutation caught)'),
              host_register_reads=host_reads, site_sets=sets, equiv=equiv, pointer_authentication_removed=pac,
              darwin_image_sha256={n: sha256(darwin / f'{n}.patched.bin') for n in MODULES},
              module_file_sha256={**{f'exefs/{n}': expected['exefs_sha256'][n] for n in MODULES},
                                  **{f'rewritten/{n}.patched.bin': sha256(ohos / f'{n}.patched.bin') for n in MODULES}})
(ohos / 'phase12-validation.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps(report, indent=1))
