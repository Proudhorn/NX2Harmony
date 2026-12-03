"""Translator regression for the shared memory spill (docs/design/P2-spill.md 5.3.6 acceptance 1, 2, 4;
docs/design/P2-spill-impl.md 5.1 A1, A1', A2, A2', A4; A3 is spill_struct_cmp.py, run by the k48 case).

The same requests go to two or more totk_xlate builds through the translation service's Metal path (--service with the
seed's SPIRV-Cross: the MSL and its reflection, Service.cs), as fill_xlate_in_container.py runs it, and the .spv,
.res.json and _b.json each build makes are compared byte for byte (_b.metal reported too). A NativeAOT build is not
reproducible byte for byte, so the regression compares what the builds make, never the binaries.

Cases (each writes prepared/mkw/spill/t1/<case>/: report.json, one <run>.tsv per run, the kept modules in <run>/):
  oot    A1: Ocarina of Time's every compute shader, its task / mesh kernels (oot_mesh.py's requests) and 500 other
         shaders (random seed 20261120): production (74074ab0) and the spill build, no smem_max, no TOTK_XLATE_SMEM_MAX.
         Pass: every file the same.
  mkw    A1': Mario Kart World's 11,577 requests (the seed plan's chunks): production as it is, the spill build with
         TOTK_XLATE_SMEM_MAX=32768. Pass: only the 168 k48 variants differ, and exactly their res.json have "spill".
  k48    A2, A4 (and A3's input): the 168 with smem_max=4096 through the spill build and the Swap2-base build, and the
         spill build with TOTK_XLATE_SMEM_MAX=32768 alone. Pass: all translated (the MSL path included), spirv-val valid,
         no Workgroup variable left, "spill" {49152, 0, 49152, 4096, 1}, one written cb_slot 255 / cb_offset 2 storage
         buffer; the 32768 modules the same as the 4096 ones; spill_struct_cmp.py (i)-(iv) the same for all 168; with
         smem_max 0 over TOTK_XLATE_SMEM_MAX=32768, production's files byte for byte.
  force  A2': every other compute shader of MKW and OoT and OoT's task / mesh kernels, through the spill build plainly
         and with smem_max=1. Pass: each that uses shared memory spills (a task / mesh kernel never), translates and is
         spirv-val valid (also against vulkan1.3); SPIR-V 1.5 modules among them, with the buffer StorageBuffer + Block
         and NumWorkgroups in the interface (1.3: Uniform + BufferBlock); every barrier with UniformMemory; a module
         that did not spill is byte for byte its plain translation; no "indexes, not 1" refusal.

  python -B native-harmonyos/xlate/xlate_regress.py <oot|mkw|k48|force> [--workers N]

The translations run in python:3.14 (one container, nice 10; services and output in the container's own file system,
only the kept modules written back through the bind mount), spirv-val in nativegames-tools:1. Workers: the container's
CPUs and available memory at run time (300 MiB a service, 2 GiB kept free), unless --workers. Inputs, read-only:
the totk-android checkout (the chain name), the main tree's MKW plan, SPIRV-Cross and production translator, OoT's
shader split, nxnative's dmsh_meshstage.py. Everything written is game-derived and stays under prepared/ (ignored)."""
import argparse, hashlib, json, os, queue, random, shutil, subprocess, sys, threading, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
WT = HERE.parents[1] if len(HERE.parents) > 1 else HERE   # in the container the script is /s/xlate_regress.py
T1 = WT / 'prepared' / 'mkw' / 'spill' / 't1'
MKW = Path(os.environ.get('MKW_MAIN') or WT)                 # the main tree (a worktree names it: MKW_MAIN)
OOT = Path(os.environ.get('OOT_MAIN') or WT.parent / 'OOT')   # the OoT project beside this one
PROD = MKW / 'artifacts' / 'xlate-ohos-ns2' / 'totk_xlate'
PROD_SHA = '74074ab02e2989bedbffb460b2eef190a4f78775c6cef9579c385066cf760861'
SPILL = WT / 'artifacts' / 'xlate-ohos-ns2-spill' / 'totk_xlate'
SWAP2 = WT / 'artifacts' / 'xlate-ohos-ns2-swap2-spill' / 'totk_xlate'
PLAN = MKW / 'prepared' / 'mkw' / 'seed-build' / 'plan'
SC = MKW / 'prepared' / 'mkw' / 'seed-build' / 'spirv-cross'
OOT_SPLIT = OOT / 'prepared' / 'oot' / 'shader-split'
K48 = WT / 'native-harmonyos' / 'mkw' / 'design-scripts' / 'k48.txt'
PY, TOOLS = 'python:3.14', 'nativegames-tools:1'
# mkw_seed.py's (and oot_seed.py's) XLATE_ENV
XLATE_ENV = dict(TOTK_XLATE_SB_ALIGN='256', TOTK_VK_DEPS='queried', TOTK_XLATE_POOL_SET='2', TOTK_XLATE_POOL_TEX='33068',
                 TOTK_XLATE_POOL_SAMP='4096', TOTK_XLATE_DRAW_PARAMS='1')
SERVICE_MIB, RESERVE_MIB = 300, 2048
FILES = ('.spv', '.res.json', '_b.json', '_b.metal')
COMPARED = FILES[:3]
SPILL_K48 = {'slice': 49152, 'left': 0, 'declared': 49152, 'smem_max': 4096, 'abi': 1}


def say(*a):
    print(time.strftime('[%H:%M:%S]'), *a, flush=True)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


# ---------------------------------------------------------------------------------------------------- in the container
def worker(spec_path):
    """python:3.14: translate spec['requests'] with every run's build, one service per run in each worker thread; write
    /t1/<run>.tsv (variant, ok, error, sha256 of each of FILES or -, res.json "spill" or -, SPIR-V version) and the
    files of the variants the run keeps into /t1/<run>/"""
    os.nice(10)
    spec = json.loads(Path(spec_path).read_text())
    sys.path.insert(0, '/android/games/totk/scripts')
    from prepare_shader_seed import CHAIN
    reqs = []
    for p in spec['requests']:
        with open(p) as f:
            for line in f:
                if line.strip():
                    reqs.append(json.loads(line))
    if spec.get('select') is not None:
        sel = set(spec['select'])
        reqs = [r for r in reqs if r['variant'] in sel]
    cpus = len(os.sched_getaffinity(0))
    avail = next(int(l.split()[1]) // 1024 for l in open('/proc/meminfo') if l.startswith('MemAvailable:'))
    runs = spec['runs']
    workers = spec.get('workers') or max(1, min(cpus * 3 // 4, (avail - RESERVE_MIB) // (SERVICE_MIB * len(runs))))
    workers = min(workers, len(reqs)) or 1
    print(f'{len(reqs)} requests, {len(runs)} runs, {workers} workers ({cpus} CPUs, {avail} MiB available)', flush=True)
    code = Path('/tmp/code'); code.mkdir(parents=True, exist_ok=True)
    for r in runs:
        Path(f'/tmp/out/{r["name"]}').mkdir(parents=True, exist_ok=True)
        if r.get('keep', 'none') != 'none':
            Path(f'/t1/{r["name"]}').mkdir(parents=True, exist_ok=True)
    rows = {r['name']: {} for r in runs}
    todo = queue.Queue()
    for i in range(len(reqs)):
        todo.put(i)
    done = [0]
    lock = threading.Lock()

    def start(r):
        env = dict(os.environ, **spec['base_env'], **r.get('env', {}))
        return subprocess.Popen([r['bin'], '--service', '--spirv-cross', spec['spirv_cross'], '--out', f'/tmp/out/{r["name"]}', '--chain', CHAIN],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, env=env)

    def keep(r, variant, res):
        k = r.get('keep', 'none')
        return k == 'all' or (k == 'keys' and variant[:16] in r['keys']) or (k == 'spilled' and res is not None and 'spill' in res)

    def one(procs, rq):
        variant = rq['variant']
        c = code / f'{variant}.code'
        c.write_bytes(bytes.fromhex(rq['code_hex']))
        base = {k: v for k, v in rq.items() if k != 'code_hex'}
        base['code'] = str(c)
        for k, r in enumerate(runs):
            q = dict(base, **r.get('set', {}))
            p = procs[k]
            try:
                p.stdin.write(json.dumps(q) + '\n'); p.stdin.flush()
                line = p.stdout.readline()
            except (BrokenPipeError, OSError):
                line = ''
            if not line:   # the service died: note it and start another
                p.kill(); procs[k] = start(r)
                reply = {'ok': False, 'error': 'service died'}
            else:
                reply = json.loads(line)
            out = Path(f'/tmp/out/{r["name"]}')
            hashes, res, ver = [], None, '-'
            for suf in FILES:
                f = out / f'{variant}{suf}'
                hashes.append(sha(f) if f.is_file() else '-')
            rf = out / f'{variant}.res.json'
            if rf.is_file():
                res = json.loads(rf.read_text())
            sf = out / f'{variant}.spv'
            if sf.is_file():
                v = int.from_bytes(sf.read_bytes()[4:8], 'little')
                ver = f'{v >> 16 & 0xff}.{v >> 8 & 0xff}'
            if keep(r, variant, res):
                for suf in FILES:
                    f = out / f'{variant}{suf}'
                    if f.is_file():
                        shutil.copyfile(f, f'/t1/{r["name"]}/{variant}{suf}')
            for suf in FILES:
                (out / f'{variant}{suf}').unlink(missing_ok=True)
            spill = json.dumps(res['spill'], sort_keys=True, separators=(',', ':')) if res and 'spill' in res else '-'
            err = (reply.get('error') or '').replace('\t', ' ').replace('\n', ' ')[:300] if not reply.get('ok') else ''
            with lock:
                rows[r['name']][variant] = '\t'.join([variant, '1' if reply.get('ok') else '0', err or '-', *hashes, spill, ver])
        c.unlink(missing_ok=True)

    def loop():
        procs = [start(r) for r in runs]
        while True:
            try:
                i = todo.get_nowait()
            except queue.Empty:
                break
            one(procs, reqs[i])
            with lock:
                done[0] += 1
                if done[0] % 500 == 0:
                    print(f'  {done[0]}/{len(reqs)}', flush=True)
        for p in procs:
            p.stdin.close(); p.wait()

    t0 = time.monotonic()
    threads = [threading.Thread(target=loop) for _ in range(workers)]
    for t in threads: t.start()
    for t in threads: t.join()
    for r in runs:
        Path(f'/t1/{r["name"]}.tsv').write_text(''.join(rows[r['name']][v] + '\n' for v in sorted(rows[r['name']])))
    print(f'translated {len(reqs)} x {len(runs)} in {time.monotonic() - t0:.0f} s', flush=True)
    return 0


def validate(folder, out):
    """nativegames-tools:1: spirv-val every .spv of a folder, against the seed's target env (Vulkan 1.1 for SPIR-V 1.3,
    1.3 above: spirv_val_seed.sh) and against vulkan1.3 -> <out> (name, version env result, vulkan1.3 result)"""
    from concurrent.futures import ThreadPoolExecutor
    files = sorted(Path(folder).glob('*.spv'))

    def val(f):
        v = int.from_bytes(f.read_bytes()[4:8], 'little')
        res = []
        for env in ('vulkan1.1' if v < 0x10400 else 'vulkan1.3', 'vulkan1.3'):
            r = subprocess.run(['spirv-val', '--target-env', env, str(f)], capture_output=True, text=True)
            res.append('ok' if r.returncode == 0 else ('FAIL ' + (r.stdout + r.stderr).replace('\n', ' ').replace('\t', ' ')[:240]))
        return f'{f.name}\t' + '\t'.join(res)

    with ThreadPoolExecutor(max(1, len(os.sched_getaffinity(0)) * 3 // 4)) as ex:
        lines = list(ex.map(val, files))
    Path(out).write_text(''.join(l + '\n' for l in lines))
    bad = sum('FAIL' in l for l in lines)
    print(f'{len(lines)} modules, {bad} invalid')
    return 0


# ---------------------------------------------------------------------------------------------------- on the PC
def dp(p):
    return str(Path(p).resolve()).replace('\\', '/')


def run_container(case, requests, runs, mounts, select=None, workers=None):
    """Translate in one python:3.14 container -> {run: {variant: row dict}}"""
    out = T1 / case
    out.mkdir(parents=True, exist_ok=True)
    for r in runs:
        shutil.rmtree(out / r['name'], ignore_errors=True)
        (out / f'{r["name"]}.tsv').unlink(missing_ok=True)
    spec = dict(requests=requests, runs=runs, base_env=XLATE_ENV, spirv_cross='/sc/spirv-cross', select=select, workers=workers)
    (out / 'spec.json').write_text(json.dumps(spec, indent=1))
    sys.path.insert(0, str(WT / 'native-harmonyos'))
    from ohos_env import UPSTREAM
    args = ['docker', 'run', '--rm', '-v', f'{dp(HERE)}:/s:ro', '-v', f'{dp(UPSTREAM)}:/android:ro',
            '-v', f'{dp(SC)}:/sc:ro', '-v', f'{dp(out)}:/t1']
    for host, inner in mounts:
        args += ['-v', f'{dp(host)}:{inner}:ro']
    args += [PY, 'python3', '-B', '/s/xlate_regress.py', '--worker', '/t1/spec.json']
    say('translate:', case, ', '.join(r['name'] for r in runs))
    r = subprocess.run(args, env=dict(os.environ, MSYS_NO_PATHCONV='1'))
    if r.returncode:
        sys.exit(f'the container failed ({r.returncode})')
    return {r_['name']: load_tsv(out / f'{r_["name"]}.tsv') for r_ in runs}


def load_tsv(path):
    rows = {}
    for line in path.read_text().splitlines():
        f = line.split('\t')
        rows[f[0]] = dict(ok=f[1] == '1', error=f[2], hashes=dict(zip(FILES, f[3:7])), spill=None if f[7] == '-' else json.loads(f[7]), version=f[8])
    return rows


def spirv_val(folder):
    """spirv-val a folder in nativegames-tools:1 -> {module name: (seed env result, vulkan1.3 result)}"""
    out = Path(folder).parent / f'spirv-val-{Path(folder).name}.tsv'
    args = ['docker', 'run', '--rm', '-v', f'{dp(HERE)}:/s:ro', '-v', f'{dp(folder)}:/m:ro', '-v', f'{dp(out.parent)}:/o',
            TOOLS, 'python3', '-B', '/s/xlate_regress.py', '--validate', '/m', f'/o/{out.name}']
    r = subprocess.run(args, env=dict(os.environ, MSYS_NO_PATHCONV='1'), capture_output=True, text=True)
    if r.returncode:
        sys.exit(f'spirv-val failed: {r.stdout}{r.stderr}')
    return {l.split('\t')[0]: tuple(l.split('\t')[1:3]) for l in out.read_text().splitlines()}


def diff_rows(a, b, files=COMPARED):
    """variants whose status or compared files differ between two runs' rows"""
    out = []
    for v in sorted(set(a) | set(b)):
        x, y = a.get(v), b.get(v)
        if x is None or y is None or x['ok'] != y['ok'] or any(x['hashes'][f] != y['hashes'][f] for f in files):
            out.append(v)
    return out


def failures(rows):
    return {v: r['error'] for v, r in rows.items() if not r['ok']}


def check_bin(path, want=None):
    if not Path(path).is_file():
        sys.exit(f'no translator at {path}')
    h = sha(path)
    if want and h != want:
        sys.exit(f'{path}: sha256 {h}, expected {want}')
    return h


def oot_requests():
    """(requests, kinds): OoT's every compute shader, task / mesh kernels and 500 other shaders, as oot_seed.py and
    oot_mesh.py make them"""
    sys.path.insert(0, str(WT / 'native-harmonyos')); sys.path.insert(0, str(WT / 'native-harmonyos' / 'oot'))
    import oot_seed
    oot_seed.SPLIT = OOT_SPLIT
    import oot_mesh
    fx, shaders = oot_seed.facts(), oot_seed.package()
    reqs, kinds = [], {}
    for key, (stage, ctl, code) in sorted(shaders.items()):
        if stage == 'cs':
            reqs.append(oot_seed.request(key, stage, ctl, code, fx.get(oot_seed.nx_key(ctl, code)))); kinds[reqs[-1]['variant']] = 'cs'
    others = sorted(k for k, (stage, _, _) in shaders.items() if stage != 'cs')
    random.Random(20261120).shuffle(others)
    for key in others[:500]:
        stage, ctl, code = shaders[key]
        reqs.append(oot_seed.request(key, stage, ctl, code, None)); kinds[reqs[-1]['variant']] = stage
    import struct
    for stage, ctl, code in oot_seed.records():
        if stage not in ('ts', 'ms'):
            continue
        key = oot_seed.nvn2_key(ctl, code)
        info = oot_mesh.meshstage.info(ctl, code)
        lay, size = oot_mesh.meshstage.memory(info)
        inst = struct.unpack_from('<I', ctl, 0x38)[0]
        if oot_mesh.meshstage.own_shared(code[0x80:inst]):
            continue
        rq = oot_mesh.request(key, ctl, code, info, lay, size)
        if rq['variant'] not in kinds:
            reqs.append(rq); kinds[rq['variant']] = stage
    return reqs, kinds


def write_jsonl(path, reqs):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('w', newline='\n') as f:
        for rq in reqs:
            f.write(json.dumps(rq) + '\n')


def mkw_plan():
    return [f'/plan/{p.name}' for p in sorted(PLAN.glob('chunk-*.jsonl'))]


def report(case, data):
    (T1 / case / 'report.json').write_text(json.dumps(data, indent=1))
    say(f'{case}: {"PASS" if data["pass"] else "FAIL"}  ({T1 / case / "report.json"})')
    return 0 if data['pass'] else 1


def case_oot(a):
    h_prod, h_spill = check_bin(PROD, PROD_SHA), check_bin(SPILL)
    reqs, kinds = oot_requests()
    write_jsonl(T1 / 'oot' / 'requests.jsonl', reqs)
    count = {}
    for k in kinds.values():
        count[k] = count.get(k, 0) + 1
    say('OoT requests:', len(reqs), count)
    rows = run_container('oot', ['/t1/requests.jsonl'], [dict(name='prod', bin='/x/prod/totk_xlate'), dict(name='spill', bin='/x/spill/totk_xlate')],
                         [(PROD.parent, '/x/prod'), (SPILL.parent, '/x/spill')], workers=a.workers)
    d = diff_rows(rows['prod'], rows['spill'])
    metal = diff_rows(rows['prod'], rows['spill'], ('_b.metal',))
    spilled = [v for v, r in rows['spill'].items() if r['spill']]
    data = dict(case='A1 OoT unchanged', prod=h_prod, spill=h_spill, requests=len(reqs), kinds=count,
                translated={n: sum(r['ok'] for r in rows[n].values()) for n in rows}, failed={n: failures(rows[n]) for n in rows},
                differ=d, differ_metal=metal, spilled=spilled, files_compared=sum(len([h for h in r['hashes'].values() if h != '-']) for r in rows['spill'].values()))
    data['pass'] = not d and not spilled and failures(rows['prod']) == failures(rows['spill'])
    say(f'{len(reqs)} requests: {data["translated"]}; differ {len(d)} (MSL {len(metal)}); spilled {len(spilled)}; failed {[len(f) for f in data["failed"].values()]}')
    return report('oot', data)


def case_mkw(a):
    h_prod, h_spill = check_bin(PROD, PROD_SHA), check_bin(SPILL)
    k48 = sorted(K48.read_text().split())
    rows = run_container('mkw', mkw_plan(), [dict(name='prod', bin='/x/prod/totk_xlate', keep='keys', keys=k48),
                                             dict(name='spill32k', bin='/x/spill/totk_xlate', env=dict(TOTK_XLATE_SMEM_MAX='32768'), keep='keys', keys=k48)],
                         [(PROD.parent, '/x/prod'), (SPILL.parent, '/x/spill'), (PLAN, '/plan')], workers=a.workers)
    d = diff_rows(rows['prod'], rows['spill32k'])
    ks = set(k48)
    outside = [v for v in d if v[:16] not in ks]
    k48_vars = [v for v in rows['prod'] if v[:16] in ks]
    k48_same = [v for v in k48_vars if v not in d]
    spilled = sorted(v for v, r in rows['spill32k'].items() if r['spill'])
    spill_vals = sorted({json.dumps(rows['spill32k'][v]['spill'], sort_keys=True) for v in spilled})
    data = dict(case="A1' only the k48 differ under TOTK_XLATE_SMEM_MAX=32768", prod=h_prod, spill=h_spill, requests=len(rows['prod']),
                translated={n: sum(r['ok'] for r in rows[n].values()) for n in rows}, failed={n: failures(rows[n]) for n in rows},
                differ=len(d), differ_outside_k48=outside, k48_variants=len(k48_vars), k48_unchanged=k48_same,
                spilled=len(spilled), spilled_outside_k48=[v for v in spilled if v[:16] not in ks], spill_values=spill_vals,
                prod_spilled=[v for v, r in rows['prod'].items() if r['spill']])
    data['pass'] = (not outside and not k48_same and len(spilled) == len(k48_vars) == 168 and not data['spilled_outside_k48']
                    and not data['prod_spilled'] and failures(rows['prod']) == failures(rows['spill32k']))
    say(f'{len(rows["prod"])} requests: {data["translated"]}; differ {len(d)} ({len(outside)} outside k48); spilled {len(spilled)}; {spill_vals}')
    return report('mkw', data)


def case_k48(a):
    h_spill, h_swap2 = check_bin(SPILL), check_bin(SWAP2)
    k48 = set(K48.read_text().split())
    plan = []
    for p in sorted(PLAN.glob('chunk-*.jsonl')):
        for line in p.read_text().splitlines():
            if line.strip():
                rq = json.loads(line)
                if rq['variant'][:16] in k48:
                    plan.append(rq)
    write_jsonl(T1 / 'k48' / 'requests.jsonl', plan)
    rows = run_container('k48', ['/t1/requests.jsonl'], [
        dict(name='spill', bin='/x/spill/totk_xlate', set=dict(smem_max=4096), keep='all'),
        dict(name='swap2', bin='/x/swap2/totk_xlate', set=dict(smem_max=4096), keep='all'),
        dict(name='spill32k', bin='/x/spill/totk_xlate', env=dict(TOTK_XLATE_SMEM_MAX='32768'), keep='all'),
        # smem_max 0 is off over the environment (the classification's and the P class's translation): production's modules
        dict(name='off0', bin='/x/spill/totk_xlate', env=dict(TOTK_XLATE_SMEM_MAX='32768'), set=dict(smem_max=0)),
        dict(name='prod', bin='/x/prod/totk_xlate')],
        [(SPILL.parent, '/x/spill'), (SWAP2.parent, '/x/swap2'), (PROD.parent, '/x/prod')], workers=a.workers)
    sys.path.insert(0, str(HERE))
    import spill_struct_cmp as ssc
    val = {n: spirv_val(T1 / 'k48' / n) for n in ('spill', 'swap2', 'spill32k')}
    bad_val = {n: {m: r for m, r in v.items() if r[0] != 'ok' or r[1] != 'ok'} for n, v in val.items()}
    checks, problems = {}, []
    for v, r in sorted(rows['spill'].items()):
        res = json.loads((T1 / 'k48' / 'spill' / f'{v}.res.json').read_text()) if r['ok'] else {}
        m = ssc.parse(T1 / 'k48' / 'spill' / f'{v}.spv') if r['ok'] else None
        wg = m.workgroup() if m else None
        sb = ssc.spill_sbuf(res)
        ok = (r['ok'] and r['spill'] == SPILL_K48 and wg == [] and len(sb) == 1 and sb[0].get('flags', 0) & 1 and r['version'] == '1.3'
              and m.barriers() == [s for s in m.barriers() if s & ssc.UNIFORM_MEMORY])
        checks[v] = dict(ok=bool(ok), workgroup=wg, spill=r['spill'], sbuf=sb, version=r['version'], barriers=[hex(s) for s in m.barriers()] if m else None)
        if not ok:
            problems.append(v)
    # the environment's fallback makes the same module (only res.json's smem_max differs)
    same32 = [v for v in rows['spill'] if rows['spill'][v]['hashes']['.spv'] == rows['spill32k'][v]['hashes']['.spv']
              and rows['spill32k'][v]['spill'] == dict(SPILL_K48, smem_max=32768)]
    variants = sorted(v for v in rows['spill'] if rows['spill'][v]['ok'] and rows['swap2'][v]['ok'])
    cmp_rows = ssc.compare(T1 / 'k48' / 'spill', T1 / 'k48' / 'swap2', variants)
    (T1 / 'k48' / 'struct_cmp.tsv').write_text(''.join(f'{v}\t{s}\t{d}\n' for v, s, d in cmp_rows), encoding='utf-8')
    verdict = {}
    for _, s, _ in cmp_rows:
        verdict[s] = verdict.get(s, 0) + 1
    barriers = {}
    for c in checks.values():
        k = len(c['barriers'] or [])
        barriers[k] = barriers.get(k, 0) + 1
    off0 = diff_rows(rows['off0'], rows['prod'])
    data = dict(case='A2 168 spilled at smem_max=4096, A3 Swap2 structure, A4 the MSL path', spill=h_spill, swap2=h_swap2, requests=len(plan),
                smem_max0_over_env_differ_from_prod=off0, smem_max0_spilled=[v for v, r in rows['off0'].items() if r['spill']],
                translated={n: sum(r['ok'] for r in rows[n].values()) for n in rows}, failed={n: failures(rows[n]) for n in rows},
                spirv_val_invalid={n: len(b) for n, b in bad_val.items()}, spirv_val_examples={n: dict(list(b.items())[:3]) for n, b in bad_val.items()},
                a2_problems=problems, barriers_per_module=barriers, env32k_same_module=len(same32), a3=verdict,
                a3_different=[(v, d) for v, s, d in cmp_rows if s != 'same'][:20], example=cmp_rows[0] if cmp_rows else None,
                checks=checks)
    data['pass'] = (len(plan) == 168 and all(data['translated'][n] == 168 for n in rows) and not any(bad_val.values()) and not problems
                    and len(same32) == 168 and verdict.get('same') == 168 and not off0 and not data['smem_max0_spilled'])
    say(f'k48: {data["translated"]}; spirv-val invalid {data["spirv_val_invalid"]}; A2 problems {len(problems)}; 32k same {len(same32)}; smem_max 0 vs production differ {len(off0)}; A3 {verdict}; barriers {barriers}')
    return report('k48', data)


def case_force(a):
    h_spill = check_bin(SPILL)
    k48 = set(K48.read_text().split())
    reqs, kinds = [], {}
    for p in sorted(PLAN.glob('chunk-*.jsonl')):
        for line in p.read_text().splitlines():
            if line.strip():
                rq = json.loads(line)
                if rq['stage'] == 'cs' and rq['variant'][:16] not in k48:
                    reqs.append(rq); kinds[rq['variant']] = 'mkw cs'
    oot, ok_kinds = oot_requests()
    for rq in oot:
        k = ok_kinds[rq['variant']]
        if k in ('cs', 'ts', 'ms') and rq['variant'] not in kinds:
            reqs.append(rq); kinds[rq['variant']] = f'oot {k}'
    write_jsonl(T1 / 'force' / 'requests.jsonl', reqs)
    write_jsonl(T1 / 'force' / 'kinds.jsonl', [dict(variant=v, kind=k) for v, k in sorted(kinds.items())])
    count = {}
    for k in kinds.values():
        count[k] = count.get(k, 0) + 1
    say('requests:', len(reqs), count)
    rows = run_container('force', ['/t1/requests.jsonl'], [
        dict(name='plain', bin='/x/spill/totk_xlate'),
        dict(name='forced', bin='/x/spill/totk_xlate', set=dict(smem_max=1), keep='spilled')],
        [(SPILL.parent, '/x/spill')], workers=a.workers)
    sys.path.insert(0, str(HERE))
    import spill_struct_cmp as ssc
    plain, forced = rows['plain'], rows['forced']
    spilled = sorted(v for v, r in forced.items() if r['spill'])
    unspilled_diff = [v for v in diff_rows(plain, forced) if v not in spilled]
    mesh_spilled = [v for v in spilled if kinds[v] in ('oot ts', 'oot ms')]
    new_fail = {v: forced[v]['error'] for v in forced if not forced[v]['ok'] and plain[v]['ok']}
    index_refusals = {v: e for v, e in failures(forced).items() if 'indexes, not 1' in e}
    val = spirv_val(T1 / 'force' / 'forced')
    bad_val = {m: r for m, r in val.items() if r[0] != 'ok' or r[1] != 'ok'}
    by_version, problems, wg_left, barrier_mods = {}, [], {}, 0
    for v in spilled:
        res = json.loads((T1 / 'force' / 'forced' / f'{v}.res.json').read_text())
        m = ssc.parse(T1 / 'force' / 'forced' / f'{v}.spv')
        f = ssc.facts(m, res)
        by_version.setdefault(f['version'], []).append(v)
        if 'error' in f or not f['ii_ok'] or not f['nw_in_interface'] or not f['iv']['all_uniform'] or f['iii_ops'][-1] != 'Store':
            problems.append((v, f.get('error') or dict(ii=f['ii'], nw=f['nw_in_interface'], iv=f['iv'])))
        wg_left[str(f['i'])] = wg_left.get(str(f['i']), 0) + 1
        barrier_mods += f['iv']['count'] > 0
        if res['spill']['left'] != sum(f['i']) or res['spill']['slice'] % 4:
            problems.append((v, f'res spill {res["spill"]} vs Workgroup left {f["i"]}'))
    v15 = by_version.get('1.5', [])
    data = dict(case="A2' forced spill (smem_max=1) of every other compute kernel", spill=h_spill, requests=len(reqs), kinds=count,
                translated={n: sum(r['ok'] for r in rows[n].values()) for n in rows}, failed={n: failures(rows[n]) for n in rows},
                spilled=len(spilled), spilled_by_kind={k: sum(kinds[v] == k for v in spilled) for k in sorted(set(kinds.values()))},
                by_version={k: len(v) for k, v in by_version.items()}, v15_examples=v15[:5], workgroup_left=wg_left, with_barriers=barrier_mods,
                unspilled_differ=unspilled_diff, mesh_spilled=mesh_spilled, new_failures=new_fail, index_refusals=index_refusals,
                spirv_val_invalid=len(bad_val), spirv_val_examples=dict(list(bad_val.items())[:5]), problems=problems[:20])
    data['pass'] = (not unspilled_diff and not mesh_spilled and not new_fail and not index_refusals and not bad_val and not problems
                    and len(v15) > 0 and len(spilled) > 0)
    say(f'{len(reqs)} requests: {data["translated"]}; spilled {len(spilled)} {data["spilled_by_kind"]}; versions {data["by_version"]}; '
        f'unspilled differ {len(unspilled_diff)}; new failures {len(new_fail)}; spirv-val invalid {len(bad_val)}; problems {len(problems)}')
    return report('force', data)


def main():
    if len(sys.argv) > 2 and sys.argv[1] == '--worker':
        return worker(sys.argv[2])
    if len(sys.argv) > 3 and sys.argv[1] == '--validate':
        return validate(sys.argv[2], sys.argv[3])
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('case', choices=('oot', 'mkw', 'k48', 'force'))
    ap.add_argument('--workers', type=int, help='translation workers (default: from the container\'s CPUs and memory)')
    a = ap.parse_args()
    return dict(oot=case_oot, mkw=case_mkw, k48=case_k48, force=case_force)[a.case](a)


if __name__ == '__main__':
    sys.exit(main())
