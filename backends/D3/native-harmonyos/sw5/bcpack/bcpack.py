"""bcpack.py -- Samurai Warriors 5's offline BC pack: one command from the player's merged game files to the pack the phone
reads (overlay/android/gfx/vk_bcpack.h). Host Python 3.8+ (standard library); Docker (nativegames-tools:1) does the work.

  python -B native-harmonyos/sw5/bcpack/bcpack.py build      the pack, from the repository root:
        sync check -> census (when the RomFS changed) -> libbcx (when its sources changed) -> sizing probe -> builder ->
        sha256 -> self-checks; prints the timings and the sha256; exit 0 only when every check passed
      [--out DIR] [--workers N] [--per-worker-mb 256] [--chunk-mb 32] [--etc-candidates hq,q0,q1 | hq,q0 | hq]
      [--recensus] [--rebuild-lib] [--no-check] [--expect-sha256 HEX] [--skip-sync-check] [--sample K (a partial trial)]
  python -B .../bcpack.py census | lib | probe | sync-check     one step alone (census / lib: always run)
  python -B .../bcpack.py check [--slices 500] [--decode 100] [--etc 40]   the self-checks of <out>/pack/sw5.bcpack
  python -B .../bcpack.py selftest       everything that needs no game data: unit checks, then a synthetic RomFS through
                                         census, build, checks and the --add-blocks test (<out>/selftest/)
  python -B .../bcpack.py add-blocks DIR --new PACK [--base PACK]   a top-up from the miss blocks the phone wrote
                                         (TOTK_SW5_BCPACK_MISS_BLOCKS=1, pulled with bcpack_push.ps1 -PullMiss <Tag>)
  python -B .../bcpack.py test-add [--keep]   the --add-blocks test against <out>/pack/sw5.bcpack (copies it: 3.7 GB)

Inputs:  SW5_PREP (default <repo>/prepared/sw5), SW5_ROMFS (default <prep>/romfs: romfs.bin + index.json, the merge's output);
         the Android port checkout (TOTK_UPSTREAM, native-harmonyos/upstream.py; or a phone build's staged
         artifacts/harmonyos-native/src) for nvn_bcdec.c, bcdec.h, nvn_hmap.h; this tree's etcpak, ohos/etc_encode.cpp and
         overlay/android/gfx/vk_bcpack.h. SW5_BCPACK_IMAGE (default nativegames-tools:1).
Outputs: SW5_BCPACK_OUT or --out (default <prep>/bcpack): census/ lib/ pack/ logs/ (selftest/, test-add/). Game-derived:
         an output folder inside this repository must be ignored by git (prepared/ is), or the driver refuses it.
Shared PC: SW5_BCPACK_GATE=<file>: while it exists a step starts reduced (<= 8 workers, --cpus 8, < 6 GB) and the builder's
         workers 8 and up park; KSA_YIELD_FILE (env or native-harmonyos/local.ohos.ps1, as ksa/heavy_gate.ps1): every heavy
         step waits while that file exists. Neither set: no gate.
Workers: probed at run time in a throwaway container: min(nproc - 1, (MemAvailable - 2 GiB) / --per-worker-mb); the census
         uses at most 16 of them.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent            # native-harmonyos/sw5/bcpack
NH = HERE.parents[1]                              # native-harmonyos
REPO = NH.parent
sys.path[:0] = [str(HERE), str(NH)]
import ohos_env      # noqa: E402  TOTK_UPSTREAM, KSA_YIELD_FILE (env, else native-harmonyos/local.ohos.ps1 / local.ohos.env)
import sync_check    # noqa: E402

MiB = 1 << 20
IMAGE = os.environ.get('SW5_BCPACK_IMAGE') or 'nativegames-tools:1'
PREP = Path(os.environ.get('SW5_PREP') or REPO / 'prepared' / 'sw5')
ROMFS = Path(os.environ.get('SW5_ROMFS') or PREP / 'romfs')
GATE = os.environ.get('SW5_BCPACK_GATE') or ''
YIELD = os.environ.get('KSA_YIELD_FILE') or ''
T_BCPACK = '/sw5/native-harmonyos/sw5/bcpack'     # this folder in the containers (the repository is mounted read-only)
# the self-test's synthetic pack (selftest.py romfs: generated pictures and random blocks, no game data) as built on 2026-12-06
# with nativegames-tools:1 (image f45e0def3b99, Debian clang 19.1.7) from this tree: a different value on another PC means its
# encoders write other bytes (compiler, image or sources), so its game pack would differ from this PC's too
SYNTH_SHA256 = 'd047f1806abd1e7fa7b76391b3d3c6ca38c65b0852c1bae87d1e172c622453f3'
LIB_OUTPUTS = ('libbcx-sse41.so', 'libbcx-hq.so', 'bcx-x64-sse41', 'bcx-x64-hq', 'libbcx.json', 'include/nvn_hmap.h', 'include/vk_bcpack.h')
UPSTREAM_FILES = ('third_party/d2r_gfx/gfx/tex/nvn_bcdec.c', 'third_party/d2r_gfx/gfx/tex/nvn_bcdec.h',
                  'third_party/d2r_gfx/third_party/bcdec/bcdec.h', 'third_party/d2r_gfx/gfx/nvn/nvn_hmap.h')


def say(*a):
    print('[bcpack]', *a, flush=True)


def sha256_file(p, nocr=False):
    h = hashlib.sha256()
    if nocr:
        h.update(Path(p).read_bytes().replace(b'\r', b''))
        return h.hexdigest()
    with open(p, 'rb', buffering=0) as f:
        while True:
            b = f.read(64 * MiB)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def dpath(p):
    return str(Path(p).resolve()).replace('\\', '/')


class Ctx:
    """where things are: on this host, and in the containers (/out = the output folder, /romfs, /sw5 = this repository)"""

    def __init__(self, out, romfs=ROMFS, root=None, lib=None):
        self.out = Path(out).resolve()
        self.root = Path(root).resolve() if root else self.out      # census/ and pack/ live here (selftest: <out>/selftest)
        self.census, self.pack_dir = self.root / 'census', self.root / 'pack'
        self.lib = Path(lib).resolve() if lib else self.out / 'lib'
        self.logs = self.out / 'logs'
        self.romfs = Path(romfs).resolve()
        self.pack = self.pack_dir / 'sw5.bcpack'

    def c(self, p):
        p = Path(p).resolve()
        for base, mnt in ((self.out, '/out'), (self.romfs, '/romfs'), (REPO.resolve(), '/sw5')):
            try:
                rel = p.relative_to(base)
            except ValueError:
                continue
            if mnt == '/romfs' and self.romfs_inside_out():
                continue
            return mnt + ('/' + rel.as_posix() if rel.parts else '')
        raise SystemExit(f'{p}: not under the output folder {self.out}, the RomFS folder or this repository')

    def romfs_inside_out(self):
        try:
            self.romfs.relative_to(self.out)
            return True
        except ValueError:
            return False

    def mounts(self, romfs=True, up=None):
        m = ['-v', f'{dpath(REPO)}:/sw5:ro', '-v', f'{dpath(self.out)}:/out']
        if romfs and not self.romfs_inside_out():
            m += ['-v', f'{dpath(self.romfs)}:/romfs:ro']
        if up:
            m += ['-v', f'{dpath(up)}:/up:ro']
        env = ['-e', 'PYTHONDONTWRITEBYTECODE=1']
        if GATE and Path(GATE).parent.is_dir():
            m += ['-v', f'{dpath(Path(GATE).parent)}:/gate:ro']
            env += ['-e', f'BCPACK_GATE=/gate/{Path(GATE).name}']
        return m + env


# ------------------------------------------------------------------------------------------------ shared-PC rules
def gate_on():
    return bool(GATE) and Path(GATE).exists()


def wait_yield(what):
    """ksa/heavy_gate.ps1 Wait-HeavyGate: wait while KSA_YIELD_FILE exists"""
    if not YIELD:
        return 0.0
    t0, said = time.time(), False
    while Path(YIELD).exists():
        if not said:
            say(f'{what}: waiting, the other project is benchmarking ({YIELD} exists)')
            said = True
        time.sleep(15)
    if not said:
        return 0.0
    say(f'{what}: going on after {time.time() - t0:.0f} s')
    return time.time() - t0


def git(*args):
    """git's output, or None (no git, not a checkout)"""
    try:
        r = subprocess.run(['git'] + list(args), capture_output=True, text=True)
    except OSError:
        return None
    return r.stdout if r.returncode == 0 else None


def guard_out(out):
    """game-derived output must not land in a tracked part of this repository"""
    try:
        rel = Path(out).resolve().relative_to(REPO.resolve())
    except ValueError:
        return
    try:
        r = subprocess.run(['git', '-C', str(REPO), 'check-ignore', '-q', (rel / 'probe.bin').as_posix()], capture_output=True)
    except OSError:
        say(f'note: no git here to tell whether {out} is ignored; keep game-derived output out of tracked folders')
        return
    if r.returncode == 1:
        raise SystemExit(f'{out}: inside this repository and not ignored by git; game-derived output goes under prepared/ '
                         f'(or outside the repository): --out / SW5_BCPACK_OUT')


# ------------------------------------------------------------------------------------------------ docker
def docker_ok():
    r = subprocess.run(['docker', 'image', 'inspect', '--format', '{{.Id}}', IMAGE], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f'Docker image {IMAGE} not found (or Docker is not running): build it from NativeGames-harmonyos '
                         f'tools/docker/d2r.Dockerfile (docker build -t nativegames-tools:1 -f tools/docker/d2r.Dockerfile tools/docker)')
    return r.stdout.strip()


def run(ctx, step, args):
    """docker run, the output to the console and to <out>/logs/<step>-<time>.log; (exit code, seconds)"""
    ctx.logs.mkdir(parents=True, exist_ok=True)
    lp = ctx.logs / f'{step}-{time.strftime("%Y%m%d-%H%M%S")}.log'
    cmd = ['docker', 'run', '--rm', '--name', f'sw5-bcpack-{step}-{os.getpid()}'] + args
    t0 = time.time()
    with open(lp, 'w', encoding='utf-8') as lf:
        lf.write('$ ' + ' '.join(cmd) + '\n')
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace')
        for line in p.stdout:
            sys.stdout.write(line)
            sys.stdout.flush()
            lf.write(line)
        rc = p.wait()
        lf.write(f'# exit {rc}, {time.time() - t0:.1f} s\n')
    say(f'{step}: exit {rc}, {time.time() - t0:.1f} s, log {lp}')
    return rc, round(time.time() - t0, 1)


def probe(override=0, per_worker_mb=256, quiet=False):
    """Docker's CPUs and free memory, measured now in a throwaway container; the worker count follows from them"""
    out = subprocess.run(['docker', 'run', '--rm', IMAGE, 'sh', '-c', 'nproc; grep MemAvailable /proc/meminfo'],
                         capture_output=True, text=True, check=True).stdout.split()
    nproc, mem = int(out[0]), int(out[2]) * 1024
    s = dict(source='driver probe (throwaway container)', nproc=nproc, mem_available_mib=mem // MiB, per_worker_mb=per_worker_mb,
             rule=f'min(nproc - 1, (MemAvailable - 2 GiB) / {per_worker_mb} MiB)')
    w = max(1, min(nproc - 1, (mem - 2048 * MiB) // (per_worker_mb * MiB)))
    limits = dict(memory_mib=int(max(1024 * MiB, min(mem - 512 * MiB, w * per_worker_mb * MiB + 2048 * MiB)) // MiB), cpus=None)
    if gate_on():
        w = min(w, 8)
        limits = dict(memory_mib=6 * 1024 - 512, cpus=8)
        s['gate'] = f'{GATE} present: <= 8 workers, --cpus 8, < 6 GB'
    if override:
        s['override'] = override
        w = override
    s['workers'] = int(w)
    s['docker_limits'] = limits
    if not quiet:
        say(f'sizing: {json.dumps(s)}')
    return s


def limit_args(s):
    a = ['--memory', f'{s["docker_limits"]["memory_mib"]}m']
    if s['docker_limits'].get('cpus'):
        a += ['--cpus', str(s['docker_limits']['cpus'])]
    return a


# ------------------------------------------------------------------------------------------------ steps
def upstream_src():
    """games/totk of the Android port: the TOTK_UPSTREAM checkout, else a phone build's staged tree"""
    for c, how in ((Path(ohos_env.UPSTREAM) / 'games' / 'totk', 'TOTK_UPSTREAM checkout'),
                   (REPO / 'artifacts' / 'harmonyos-native' / 'src' / 'games' / 'totk', "a phone build's staged tree")):
        if all((c / f).is_file() or (NH / 'overlay' / f).is_file() for f in UPSTREAM_FILES):
            return c.resolve(), how
    raise SystemExit(f'the Android port checkout is missing ({ohos_env.UPSTREAM}): `python native-harmonyos/upstream.py` clones it at '
                     f'native-harmonyos/UPSTREAM_PIN (TOTK_UPSTREAM moves it); libbcx needs its nvn_bcdec.c, bcdec.h and nvn_hmap.h')


def upstream_head(up):
    pin = (NH / 'UPSTREAM_PIN').read_text(encoding='utf-8').split()[0]
    head = (git('-C', str(up), 'rev-parse', 'HEAD') or '').strip() or None
    return dict(head=head, pin=pin, at_pin=head == pin)


def do_sync_check(skip):
    up, how = upstream_src()
    lines = []
    bad = sync_check.check(up, say=lines.append)
    if bad:
        for ln in lines:
            say('  ' + ln)
        if skip:
            say(f'sync check: {bad} change(s), going on (--skip-sync-check)')
            return 0
        say(f'sync check: {bad} change(s): the converter may no longer be the phone\'s code; see README.md ("When the phone\'s code '
            f'changes"); --skip-sync-check builds anyway')
        return 3
    say(f'sync check: phone_glue.c matches vk_res.c / vk_fmt.c, encoder sources at their pins ({len(lines) - 1} checks; Android port: {up}, {how})')
    return 0


def census_key(ctx):
    st = (ctx.romfs / 'romfs.bin').stat()
    return dict(romfs_bin_size=st.st_size, romfs_bin_mtime_ns=st.st_mtime_ns, index_json_sha256=sha256_file(ctx.romfs / 'index.json'),
                census_tool_sha256=sha256_file(HERE / 'g1t_scan.py', nocr=True))


def do_census(ctx, force=False):
    """(rc, seconds or None when up to date)"""
    for f in ('romfs.bin', 'index.json'):
        if not (ctx.romfs / f).is_file():
            raise SystemExit(f'{ctx.romfs / f} is missing: the merged RomFS (romfs.bin and index.json, the output of the SW5 merge, '
                             f'native-harmonyos/sw5/merge_sw5.py --output <prep>/romfs); SW5_PREP / SW5_ROMFS point elsewhere')
    key, kp, tsv = census_key(ctx), ctx.census / 'key.json', ctx.census / 'textures.tsv.gz'
    if not force and tsv.is_file() and kp.is_file():
        old = json.loads(kp.read_text(encoding='utf-8'))
        if {k: old.get(k) for k in key} == key:
            say(f'census: up to date ({tsv}; romfs.bin {key["romfs_bin_size"]:,} B, index.json and g1t_scan.py unchanged)')
            return 0, None
    wait_yield('census')
    s = probe(quiet=True)
    jobs = max(1, min(16, s['workers']))
    kp.unlink(missing_ok=True)
    rc, sec = run(ctx, 'census', ctx.mounts() + limit_args(s) +
                  [IMAGE, 'python3', '-B', f'{T_BCPACK}/g1t_scan.py', '--romfs', ctx.c(ctx.romfs), '--out', ctx.c(ctx.census), '--jobs', str(jobs)])
    if rc == 0:
        kp.write_text(json.dumps(dict(key, jobs=jobs, seconds=sec, written=time.strftime('%Y-%m-%d %H:%M:%S')), indent=1), encoding='utf-8')
    return rc, sec


def lib_inputs(up):
    files = [HERE / 'build_libbcx.sh', HERE / 'etcpak-full-search.patch'] + sorted((HERE / 'src').glob('*'))
    files += sorted((NH / 'third_party' / 'etcpak').glob('*.[ch]pp')) + [NH / 'ohos' / 'etc_encode.cpp', NH / 'overlay' / 'android' / 'gfx' / 'vk_bcpack.h']
    named = {p.resolve().relative_to(REPO.resolve()).as_posix(): p for p in files if p.is_file()}
    for rel in UPSTREAM_FILES:
        o = NH / 'overlay' / rel
        named[('native-harmonyos/overlay/' if o.is_file() else 'upstream:') + rel] = o if o.is_file() else up / rel
    return named


def do_lib(ctx, image_id, force=False):
    """(rc, seconds or None when up to date)"""
    up, how = upstream_src()
    key = dict(image=IMAGE, image_id=image_id, files={n: sha256_file(p, nocr=True) for n, p in sorted(lib_inputs(up).items())})
    kp = ctx.lib / 'key.json'
    if not force and kp.is_file() and all((ctx.lib / f).is_file() for f in LIB_OUTPUTS):
        old = json.loads(kp.read_text(encoding='utf-8'))
        if old.get('image_id') == key['image_id'] and old.get('files') == key['files']:
            say(f'libbcx: up to date ({ctx.lib}; sources and image unchanged)')
            return 0, None
    wait_yield('libbcx')
    ctx.lib.mkdir(parents=True, exist_ok=True)
    kp.unlink(missing_ok=True)
    cpus = ['--cpus', '8'] if gate_on() else []
    rc, sec = run(ctx, 'lib', ctx.mounts(romfs=False, up=up) + cpus +
                  ['-e', f'BCX_OUT={ctx.c(ctx.lib)}', IMAGE, 'sh', '-c', f"tr -d '\\r' < {T_BCPACK}/build_libbcx.sh | sh"])
    if rc == 0:
        kp.write_text(json.dumps(dict(key, upstream=dict(path=str(up), how=how, **upstream_head(up)), seconds=sec,
                                      written=time.strftime('%Y-%m-%d %H:%M:%S')), indent=1), encoding='utf-8')
    return rc, sec


def do_check(ctx, slices=500, decode=100, etc=40):
    wait_yield('check')
    return run(ctx, 'check', ctx.mounts() + ['--memory', '4g', IMAGE, 'python3', '-B', f'{T_BCPACK}/bcpack_check.py', '--pack', ctx.c(ctx.pack),
                                             '--romfs', ctx.c(ctx.romfs), '--lib', ctx.c(ctx.lib), '--slices', str(slices),
                                             '--decode', str(decode), '--etc', str(etc)])


def git_state():
    head = (git('-C', str(REPO), 'rev-parse', 'HEAD') or '').strip() or None
    st = git('-C', str(REPO), 'status', '--porcelain', '--', 'native-harmonyos/sw5/bcpack', 'native-harmonyos/overlay/android/gfx/vk_bcpack.h',
             'native-harmonyos/third_party/etcpak', 'native-harmonyos/ohos/etc_encode.cpp') or ''
    return dict(head=head, builder_sources_uncommitted=[ln[3:] for ln in st.splitlines()])


def cmd_build(a, ctx, selftest=False, check_args=(500, 100, 40)):
    t0 = time.time()
    steps = {}
    image_id = docker_ok()
    say(f'build: RomFS {ctx.romfs} -> {ctx.pack} (census {ctx.census}, lib {ctx.lib}, logs {ctx.logs}); image {IMAGE}; '
        f'gate {GATE or "none"}; KSA_YIELD_FILE {YIELD or "none"}')
    if not selftest:
        t = time.time()
        if do_sync_check(a.skip_sync_check):
            return 3
        steps['sync_check'] = round(time.time() - t, 1)
    rc, sec = do_census(ctx, a.recensus)
    if rc:
        return rc
    steps['census'] = sec if sec is not None else 'up to date'
    if not selftest:
        rc, sec = do_lib(ctx, image_id, a.rebuild_lib)
        if rc:
            return rc
        steps['lib'] = sec if sec is not None else 'up to date'
    w = wait_yield('build')
    s = probe(a.workers, a.per_worker_mb)
    ctx.pack_dir.mkdir(parents=True, exist_ok=True)
    rc, steps['build'] = run(ctx, 'build', ctx.mounts() + limit_args(s) +
                             [IMAGE, 'python3', '-B', f'{T_BCPACK}/bcpack_build.py', '--romfs', ctx.c(ctx.romfs),
                              '--tsv', ctx.c(ctx.census / 'textures.tsv.gz'), '--lib', ctx.c(ctx.lib), '--pack', ctx.c(ctx.pack),
                              '--per-worker-mb', str(a.per_worker_mb), '--chunk-mb', str(a.chunk_mb), '--sample', str(a.sample),
                              '--sizing', json.dumps(s)] + (['--etc-candidates', a.etc_candidates] if a.etc_candidates else []))
    if rc:
        return rc
    t = time.time()
    digest = sha256_file(ctx.pack)
    Path(str(ctx.pack) + '.sha256').write_text(f'{digest}  {ctx.pack.name}\n', encoding='utf-8')
    steps['sha256'] = round(time.time() - t, 1)
    say(f'sha256 {digest} ({steps["sha256"]} s)')
    rc = 0
    if not a.no_check:
        rc, steps['check'] = do_check(ctx, *check_args)
    bj_path = ctx.pack_dir / 'build.json'
    bj = json.loads(bj_path.read_text(encoding='utf-8'))
    steps['total'] = round(time.time() - t0, 1)
    if w:
        steps['waited_for_yield_file'] = round(w, 1)
    bj['sha256'] = digest
    bj['driver_seconds'] = steps
    bj['driver'] = dict(tool='native-harmonyos/sw5/bcpack/bcpack.py', repo=git_state(), image=IMAGE, image_id=image_id, out=str(ctx.out),
                        romfs=str(ctx.romfs), census_key=json.loads((ctx.census / 'key.json').read_text(encoding='utf-8')),
                        lib_key_upstream=(json.loads((ctx.lib / 'key.json').read_text(encoding='utf-8')).get('upstream')
                                          if (ctx.lib / 'key.json').is_file() else None),
                        checks='skipped' if a.no_check else ('passed' if rc == 0 else 'FAILED'), gate=GATE or None, yield_file=YIELD or None,
                        python=sys.version.split()[0], host=sys.platform)
    bj_path.write_text(json.dumps(bj, indent=1), encoding='utf-8')
    tim = ', '.join(f'{k} {v}' + ('' if isinstance(v, str) else ' s') for k, v in steps.items())
    say(f'done: {tim}')
    say(f'pack {ctx.pack}: {bj["file_size"]:,} B, {bj["entries"]:,} entries (tool {bj["header"]["tool"]}, quality {bj["header"]["quality"]}, '
        f'config {bj["header"]["config"]}); sha256 {digest}; checks {bj["driver"]["checks"]}')
    if a.expect_sha256:
        if digest != a.expect_sha256.lower():
            say(f'sha256 differs from --expect-sha256 {a.expect_sha256}')
            return 4
        say('sha256 equals --expect-sha256')
    return rc


def cmd_add(a, ctx):
    image_id = docker_ok()
    rc, _ = do_lib(ctx, image_id)
    if rc:
        return rc
    blocks = Path(a.dir).resolve()
    base = Path(a.base).resolve() if a.base else ctx.pack
    new = Path(a.new).resolve()
    if new == base:
        raise SystemExit('--new must differ from --base (the base pack is never edited in place)')
    for p in (base, new):
        try:
            p.relative_to(ctx.out)
        except ValueError:
            raise SystemExit(f'{p}: keep packs under the output folder {ctx.out}')
    try:
        bdir = ctx.c(blocks)
        extra = []
    except SystemExit:
        bdir, extra = '/blocks', ['-v', f'{dpath(blocks)}:/blocks:ro']
    wait_yield('add-blocks')
    s = probe(a.workers, a.per_worker_mb)
    rc, _ = run(ctx, 'add-blocks', ctx.mounts(romfs=False) + extra + limit_args(s) +
                [IMAGE, 'python3', '-B', f'{T_BCPACK}/bcpack_build.py', '--add-blocks', bdir, '--base', ctx.c(base), '--out', ctx.c(new),
                 '--lib', ctx.c(ctx.lib), '--sizing', json.dumps(s)])
    return rc


def cmd_test_add(a, ctx, tag='test-add'):
    d = ctx.root / tag
    blocks, new = d / 'blocks', d / 'sw5-test-add.bcpack'
    rc, _ = run(ctx, f'{tag}-gen', ctx.mounts() + [IMAGE, 'python3', '-B', f'{T_BCPACK}/add_blocks_test.py', 'gen', ctx.c(blocks), '--lib', ctx.c(ctx.lib),
                                                   '--manifest', ctx.c(ctx.pack_dir / 'manifest.tsv.gz'), '--romfs', ctx.c(ctx.romfs)])
    if rc:
        return rc
    a.dir, a.base, a.new = str(blocks), str(ctx.pack), str(new)
    rc = cmd_add(a, ctx)
    if rc:
        return rc
    rc, _ = run(ctx, f'{tag}-verify', ctx.mounts(romfs=False) + [IMAGE, 'python3', '-B', f'{T_BCPACK}/add_blocks_test.py', 'verify', ctx.c(blocks),
                                                                 ctx.c(new), ctx.c(ctx.pack), '--lib', ctx.c(ctx.lib)])
    if not getattr(a, 'keep', False) and new.exists():
        new.unlink()
        say(f'removed {new} (a copy of the base pack plus the test blocks); --keep keeps it')
    return rc


def cmd_selftest(a, ctx):
    """no game data: unit checks, then a synthetic RomFS through census, build, checks and the --add-blocks test"""
    t0 = time.time()
    image_id = docker_ok()
    res = {}
    t = time.time()
    if do_sync_check(a.skip_sync_check):
        return 3
    res['sync_check'] = round(time.time() - t, 1)
    rc, sec = do_lib(ctx, image_id, a.rebuild_lib)
    if rc:
        return rc
    res['lib'] = sec if sec is not None else 'up to date'
    root = ctx.out / 'selftest'
    if root.exists():
        shutil.rmtree(root)
    st = Ctx(ctx.out, romfs=root / 'romfs', root=root, lib=ctx.lib)
    rc, res['unit'] = run(st, 'selftest-unit', st.mounts(romfs=False) + [IMAGE, 'python3', '-B', f'{T_BCPACK}/selftest.py', 'unit',
                                                                        st.c(root / 'unit'), '--lib', st.c(st.lib)])
    if rc:
        return rc
    rc, res['romfs'] = run(st, 'selftest-romfs', st.mounts(romfs=False) + [IMAGE, 'python3', '-B', f'{T_BCPACK}/selftest.py', 'romfs',
                                                                          st.c(st.romfs), '--lib', st.c(st.lib)])
    if rc:
        return rc
    a.workers = a.workers or 4
    a.no_check = False
    a.etc_candidates, a.sample, a.expect_sha256 = '', 1, ''
    rc = cmd_build(a, st, selftest=True, check_args=(60, 20, 20))
    bj = json.loads((st.pack_dir / 'build.json').read_text(encoding='utf-8')) if (st.pack_dir / 'build.json').is_file() else {}
    res['build'] = bj.get('driver_seconds')
    if rc:
        return rc
    rc = cmd_test_add(a, st, tag='test-add')
    res['test_add'] = 'passed' if rc == 0 else 'FAILED'
    res['synthetic_pack'] = dict(sha256=bj.get('sha256'), entries=bj.get('entries'), slices=bj.get('slices_total'), file_size=bj.get('file_size'),
                                 reference_sha256=SYNTH_SHA256, equals_reference=bj.get('sha256') == SYNTH_SHA256)
    if bj.get('sha256') != SYNTH_SHA256:
        say(f'WARNING: the sha256 of the synthetic pack differs from the reference {SYNTH_SHA256} (made on 2026-12-06 with nativegames-tools:1, '
            f'clang 19.1.7): the encoders write other bytes here (another compiler or image, or changed sources), so a game pack built '
            f'here would differ from one built there too. The checks above still judge the pack of this PC on its own.')
    res['seconds'] = round(time.time() - t0, 1)
    res['ok'] = rc == 0
    (root / 'selftest.json').write_text(json.dumps(res, indent=1), encoding='utf-8')
    say(f'selftest {"PASSED" if rc == 0 else "FAILED"} in {res["seconds"]} s: synthetic pack {res["synthetic_pack"]}; {root / "selftest.json"}')
    return rc


def main():
    ap = argparse.ArgumentParser(description='SW5 offline BC pack (see the module text)')
    ap.add_argument('cmd', choices=['build', 'census', 'lib', 'check', 'selftest', 'add-blocks', 'test-add', 'probe', 'sync-check'])
    ap.add_argument('dir', nargs='?', default='', help='add-blocks: the folder of <fmt>-<w>x<h>-<hash>.bc files')
    ap.add_argument('--out', default='', help='output folder (default SW5_BCPACK_OUT, else <SW5_PREP>/bcpack)')
    ap.add_argument('--workers', type=int, default=0, help='override the probe\'s decision')
    ap.add_argument('--per-worker-mb', type=int, default=256)
    ap.add_argument('--chunk-mb', type=int, default=32)
    ap.add_argument('--sample', type=int, default=1, help='build: every K-th chunk only (a partial trial pack)')
    ap.add_argument('--etc-candidates', default='', choices=['', 'hq,q0,q1', 'hq,q0', 'hq'], help='ETC2 encoders, best of per block (default hq,q0,q1)')
    ap.add_argument('--recensus', action='store_true')
    ap.add_argument('--rebuild-lib', action='store_true')
    ap.add_argument('--no-check', action='store_true')
    ap.add_argument('--skip-sync-check', action='store_true')
    ap.add_argument('--expect-sha256', default='')
    ap.add_argument('--slices', type=int, default=500)
    ap.add_argument('--decode', type=int, default=100)
    ap.add_argument('--etc', type=int, default=40)
    ap.add_argument('--base', default='', help='add-blocks: the base pack (default <out>/pack/sw5.bcpack)')
    ap.add_argument('--new', default='', help='add-blocks: the new pack (under the output folder)')
    ap.add_argument('--keep', action='store_true', help='test-add: keep the test pack')
    a = ap.parse_args()
    out = Path(a.out or os.environ.get('SW5_BCPACK_OUT') or PREP / 'bcpack')
    if a.cmd == 'sync-check':
        return do_sync_check(False)
    if a.cmd == 'probe':
        docker_ok()
        probe(a.workers, a.per_worker_mb)
        return 0
    guard_out(out)
    out.mkdir(parents=True, exist_ok=True)
    ctx = Ctx(out)
    if a.cmd == 'build':
        return cmd_build(a, ctx)
    if a.cmd == 'census':
        docker_ok()
        return do_census(ctx, force=True)[0]
    if a.cmd == 'lib':
        return do_lib(ctx, docker_ok(), force=True)[0]
    if a.cmd == 'check':
        rc, _ = do_lib(ctx, docker_ok())
        return rc or do_check(ctx, a.slices, a.decode, a.etc)[0]
    if a.cmd == 'selftest':
        return cmd_selftest(a, ctx)
    if a.cmd == 'add-blocks':
        if not a.dir or not a.new:
            raise SystemExit('add-blocks DIR --new <out>/pack/NEW.bcpack [--base <out>/pack/sw5.bcpack]')
        return cmd_add(a, ctx)
    if a.cmd == 'test-add':
        rc, _ = do_lib(ctx, docker_ok())
        return rc or cmd_test_add(a, ctx)
    return 2


if __name__ == '__main__':
    sys.exit(main())
