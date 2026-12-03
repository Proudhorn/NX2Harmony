"""Mario Kart World 1.8.0's (Switch 2, NVN2, title 0400C3F00006E000) base shader seed for the HarmonyOS port, translated on
the PC for the default bind state. Derived from oot/oot_seed.py (the keys, the requests, XLATE_ENV are the same); the
parallel part follows NativeGames-harmonyos build_seed.py + tools/seed_in_container.py (probe Docker at run time, a queue
of chunks, a named volume for the ~35,000 loose files). Every .zs of the 1.8.0 dump is plain zstd (no dictionary), so the
seed is made from the PC's files only. The runtime looks for android/shaders/mkw917504/seed.vkpack (GameProfile.ets) and
the loose sb-align.txt beside it (totk_napi.c).

  S1 --split      nxnative's dm/gfx/tools/shader_split.py (MIT; DM_GAME=0400C3F00006E000, the repository's profile, no
                  derive_profile tables) over the dump's RomFS and its original ExeFS main (the only module with shaders),
                  on the PC (the dump is on a local disk), at BELOW_NORMAL priority, J from the PC's load and free memory
                  -> prepared/mkw/shader-split/{pkg/<stage>_<group>.bin, shader_map.tsv, facts.tsv, pairs.tsv, pso_pairs.tsv,
                  log.txt}; stops on a [RED] line
  S2 --plan       the package's records -> NVN2 keys and requests (oot_seed.py's rules), whole keys cut into chunks
                  (largest code first, sizes falling as seed_in_container.py's chunk_keys) -> <build>/plan/{plan.json,
                  chunk-NNNN.jsonl}; the compute shaders whose facts declare more than 32 KB of shared memory are listed
  S3 --translate  a fresh volume; <containers> python:3.14 containers (mkw-seed-<run>-wNN, nice 10, --memory) each take
                  chunks in turn and run tools/fill_xlate_in_container.py on <services> shards of a chunk, one translator
                  each, into /work/seed/mkw917504 on the volume -> <build>/main-translate.json, failures.json. Every
                  compute request goes through the shared-memory plan there (SMEM_PLAN, below)
  S4 --check      spirv-val in parallel (mkw/spirv_val_par.sh; invalid modules to invalid-mkw917504), then the SSA pass
                  (tools/spirv_opt_seed.sh; originals to pre-opt-mkw917504), then the barrier exit (tools/barrier_exit.py,
                  P2-spill-impl.md 9, on every spilled kernel with a barrier: an early return ahead of a barrier nested
                  in control flow becomes a live flag, so every invocation reaches the barrier; the others are checked
                  as they are by tools/barrier_uniform.py; each one passing is marked (OpModuleProcessed "barrier_exit 1
                  rewritten|uniform"), and the runtime runs a spilled barrier kernel only with a marker. spirv-val, the
                  SSA pass again (a fixpoint), the independent checks on each result; originals to pre-bexit-mkw917504;
                  every one must pass -> <build>/bexit.{txt,json}), then /work/seed/.ssa-done
  S6 --variants TSV  (optional) the listed variants (mkw/mkw917504-variants.tsv: dcb0504c844f1ecc's fout:0=uint) through
                  the same workers (one chunk), spirv-val and SSA on them, then their .vv rows and hashes checked
  S3m/S7/S7i      mkw/mkw_mesh.py: the task / mesh kernels (translated, validated, --wrap, --install into the volume's
                  seed after .ssa-done); --all runs it beside S3-S5
  S8 --gate       tools/smem_gate.py: modules with more than 32 KB of Workgroup storage (the SPIR-V's own) set aside to
                  oversize-mkw917504 with their .vv rows (the runtime skips their dispatches: [shader-miss] + a shader
                  request) and the step fails (after the spill none should be over); the spilled modules checked (spill
                  line and binding, Coherent, NumWorkgroups, barriers with UniformMemory, atomics on the spill buffer) and
                  every planned key's class against the plan; the whole seed checked -> <build>/smem-oversize.tsv,
                  smem-audit.tsv (every compute module), seed-gate.json
  S9 --pack --export  the reference's pack_shader_seed.py from the volume -> <build>/shaders/mkw917504/{seed.vkpack,
                  sb-align.txt}; --export also <build>/loose-mkw917504.tar (the volume's seed folders, for the next round);
                  <build>/seed-report.json
  E3 --fill DIR   the device fill (fill_shaders_ohos.py --version mkw917504 runs it): the shader requests in DIR (the
                  device's shader-requests/<variant>.json) translated by the same workers into the volume's seed with
                  TOTK_SMEM_MODE=fill, spirv-val, SSA and the barrier exit on the new modules (its refused / unverified
                  kernels stay, skipped by the runtime, and are listed: fill-<tag>.json barrier_exit, <tag>-bexit.json),
                  their rows and hashes (rows another row
                  already covers, and modules spirv-val refused, dropped), the gate on the new modules only (over 32 KB:
                  set aside, not packed, listed), the new variants added to --fill-variants (default
                  mkw/mkw917504-variants.tsv, for the next build's S6), the volume packed again and seed-report.json
                  written -> <build>/fill-<tag>.json and fill-last.json. It never touches the phone. Refused unless the
                  volume, translator, plan and barrier exit (tools/barrier_exit.py, barrier_uniform.py) are the ones
                  <build>/seed-report.json records; the touched keys are journaled
                  on the volume first and a failure at any later step rolls the volume's seed back (nothing that did not
                  pass the gate stays there to be packed by a later pack).
  --fork BUILD    (before E3) BUILD's seed, its volume and its pack, copied to a new --volume and this MKW_SEED_BUILD (the
                  file lists of both volumes compared, BUILD's records taken along, the report naming the new volume and
                  forked_from): E3 then fills the copy and BUILD stays as it was. Refused unless E3 would fill BUILD itself.
The 48 KB shared memory (docs/design/P2-spill.md 5.3; P2-spill-impl.md): XLATE_ENV gives every translation the plan
SMEM_PLAN (mkw/smem_plan-mkw917504.tsv, mounted at /in/smem/smem_plan.tsv; tools/ns2_request.py apply_smem_plan: B ->
smem_max 4096, the shared memory moves to a storage buffer slice per workgroup) and the translator's fallback
TOTK_XLATE_SMEM_MAX=32768 (a kernel the plan misses still never keeps more than 32 KB of Workgroup storage). The
translator must be one with the spill (artifacts/xlate-ohos-ns2-spill, the default MKW_XLATE): the production one
ignores both, and S8 then fails on the 168 kernels it leaves at 48 KB.
Not in this round: --smem (P keys; the plan has none), first_store, per-primitive attributes of the mesh shaders.

Parallelism (never fixed; the user's rule): before each stage a throwaway container reports Docker's CPUs, MemAvailable and
load, and docker stats the CPU of the containers that are not ours (another workflow may be running). busy = max(ceil(load1),
others' CPU% / 100); free = max(4, cpus - busy); budget = MemAvailable - 2048 MiB; translators T = max(4, min(free,
budget // 300)); containers = max(1, T // 4) with 4 translators each; spirv-val / SSA / wrap processes = max(2, min(free,
budget // 200)). The split's J from the PC: clamp(32 * (1 - load), 4, 16), at most the free GiB. --containers / --services
/ --jobs / --split-jobs (or MKW_SEED_CONTAINERS / _SERVICES / _JOBS / _SPLIT_JOBS) replace the probe.

usage (from the project root, Python 3.12 of PATH; -B: nothing may write __pycache__ into the totk-android checkout):
  python -B native-harmonyos/mkw/mkw_seed.py --all [--variants native-harmonyos/mkw/mkw917504-variants.tsv]
  python -B native-harmonyos/mkw/mkw_seed.py --split | --plan | --translate | --check | --gate | --pack --export
  python -B native-harmonyos/mkw/mkw_seed.py --fill DIR [--fill-variants TSV]   (E3; fill_shaders_ohos.py --version mkw917504)
  MKW_SEED_BUILD=<new build> python -B native-harmonyos/mkw/mkw_seed.py --fork <built seed's build> --volume mkw-seed-<new> [--fill DIR]
  options: --sample N (N shaders of each stage: a trial), --volume NAME (default MKW_SEED_VOLUME, else for --fill the volume
           <build>/seed-report.json names, else mkw-seed-work), --keep-work (default) /
           --clean (remove the volume at the end), --resume (S3: keep the volume, retry the chunks without a report),
           --dry-run (print the containers), --containers/--services/--jobs/--split-jobs N
  MKW_SEED_BUILD (default prepared/mkw/seed-build), MKW_MESH_BUILD (default prepared/mkw/mesh-build), MKW_XLATE
  (default artifacts/xlate-ohos-ns2-spill/totk_xlate), MKW_SPIRV_CROSS, MKW_SPLIT (default prepared/mkw/shader-split; another
  checkout's split, read only: --split refuses then), MKW_SMEM_PLAN (default mkw/smem_plan-mkw917504.tsv), MKW_POOL_TEX /
  MKW_POOL_SAMP (the bindless pools' sizes once the phone has logged them).
A rebuild for the byte-for-byte check: MKW_SEED_BUILD=prepared/mkw/seed-build-rerun MKW_MESH_BUILD=prepared/mkw/seed-build-rerun/mesh-build
  python -B native-harmonyos/mkw/mkw_seed.py --all --volume mkw-seed-rerun
Everything it writes is game-derived and stays under prepared/ and the Docker volume (ignored by git)."""
import sys
sys.dont_write_bytecode = True   # some imports below come from the totk-android checkout (read-only for this project)
import argparse, hashlib, json, math, os, re, shutil, struct, subprocess, threading, time   # noqa: E402
from pathlib import Path   # noqa: E402

HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1]
MN = HERE.parent
sys.path.insert(0, str(MN))
sys.path.insert(0, str(MN / 'tools'))
from ohos_env import UPSTREAM, docker_path   # noqa: E402
import ns2_request   # noqa: E402  (load_smem_plan: the plan is checked on the PC before the containers read it)
sys.path.insert(0, str(UPSTREAM / 'games' / 'totk' / 'scripts'))
import prepare_shader_seed as pss   # noqa: E402  (suffix() only)

VERSION = 'mkw917504'
TITLE = '0400C3F00006E000'
# MKW_DUMP: the folder with the update's romfs/ and exefs/ (the console dump's updates/917504, or the NUP's unpacked part:
# tools/nup_extract.py --parts update, the default here); NXNATIVE: NX2Harmony sets it, else the checkout beside this one
DUMP = Path(os.environ.get('MKW_DUMP') or PORT / 'prepared' / 'nup' / f'{TITLE}-v917504-update')
NXNATIVE = Path(os.environ.get('NXNATIVE') or PORT.parent / 'nxnative')
# MKW_SPLIT: another checkout's split (a git worktree has none of its own): read only, --split refuses to write it
SPLIT_OVERRIDE = bool(os.environ.get('MKW_SPLIT'))
SPLIT = Path(os.environ['MKW_SPLIT']).resolve() if SPLIT_OVERRIDE else PORT / 'prepared' / 'mkw' / 'shader-split'
BUILD = Path(os.environ['MKW_SEED_BUILD']).resolve() if os.environ.get('MKW_SEED_BUILD') else PORT / 'prepared' / 'mkw' / 'seed-build'
MESH_BUILD = Path(os.environ['MKW_MESH_BUILD']).resolve() if os.environ.get('MKW_MESH_BUILD') else PORT / 'prepared' / 'mkw' / 'mesh-build'
# the translator with the shared memory spill (docs/design/P2-spill-impl.md 4.8); the production one has none
XLATE = Path(os.environ['MKW_XLATE']) if os.environ.get('MKW_XLATE') else PORT / 'artifacts' / 'xlate-ohos-ns2-spill' / 'totk_xlate'
SPIRV_CROSS = Path(os.environ['MKW_SPIRV_CROSS']) if os.environ.get('MKW_SPIRV_CROSS') else \
    PORT / 'prepared' / 'mkw' / 'seed-build' / 'spirv-cross' / 'spirv-cross'
K48 = HERE / 'design-scripts' / 'k48.txt'
ANSWERS = dict(attr={}, fout={}, img={}, tex={})
SUFFIX = pss.suffix(ANSWERS)
CTL_MAGIC = bytes.fromhex('34127698')
IMAGE, TOOLS = 'python:3.14', 'nativegames-tools:1'   # TOOLS: spirv-val, spirv-opt, glslangValidator
VSEED = f'/work/seed/{VERSION}'
SMEM_LIMIT = 32768
CHUNK_UNITS = 8          # chunk sizes (not counts of anything running): 1/16 .. 1/96 of the work, see chunk_keys
SERVICE_MIB, TOOL_MIB, RESERVE_MIB = 300, 200, 2048
ENV = dict(os.environ, MSYS_NO_PATHCONV='1', PYTHONDONTWRITEBYTECODE='1')

# Bindless pools (prepare_xlate_ns2.py): descriptor set 2 and the pools' sizes. OoT's values (33068 / 4096) until the phone
# logs MKW's (P4); MKW_POOL_TEX / MKW_POOL_SAMP rebuild with those
POOL_TEX = os.environ.get('MKW_POOL_TEX') or '33068'
POOL_SAMP = os.environ.get('MKW_POOL_SAMP') or '4096'
# The shared-memory plan (docs/design/P2-spill.md 5.3.4-5.3.5): mkw/smem_classify_mkw.py's frozen table, one row a key
# (MKW's 168 48 KB kernels: all B), mounted read-only into every translating container at SMEM_PLAN_IN
SMEM_PLAN = Path(os.environ['MKW_SMEM_PLAN']).resolve() if os.environ.get('MKW_SMEM_PLAN') else HERE / f'smem_plan-{VERSION}.tsv'
SMEM_PLAN_IN = '/in/smem/smem_plan.tsv'
SMEM_FALLBACK = '32768'   # Maleoon's maxComputeSharedMemorySize (P2-spill.md 5.3.1)
# oot_seed.py's XLATE_ENV: the seed's storage-buffer alignment (sb-align.txt), texture dependencies only the queried slots,
# the pools, the draw parameters (BaseInstance). fill_xlate_in_container.py reads the POOL_* itself to classify bindings.
# MKW adds the shared memory spill (P2-spill-impl.md 4.7): the translator's fallback limit, which spills any compute kernel
# over 32 KB whatever its request says, and the plan fill_xlate_in_container.py applies to each request before the
# translator (TOTK_SMEM_MODE seed; the device fill runs with fill). OoT sets none of the three.
XLATE_ENV = dict(TOTK_XLATE_SB_ALIGN='256', TOTK_VK_DEPS='queried', TOTK_XLATE_POOL_SET='2', TOTK_XLATE_POOL_TEX=POOL_TEX,
                 TOTK_XLATE_POOL_SAMP=POOL_SAMP, TOTK_XLATE_DRAW_PARAMS='1', TOTK_XLATE_SMEM_MAX=SMEM_FALLBACK,
                 TOTK_SMEM_PLAN=SMEM_PLAN_IN, TOTK_SMEM_MODE='seed')


def smem_mounts():
    """The plan, read-only at SMEM_PLAN_IN (every container that runs fill_xlate_in_container.py or the gate)"""
    return [(SMEM_PLAN, SMEM_PLAN_IN, True)]


def say(*a):
    print(time.strftime('[%H:%M:%S]'), *a, flush=True)


# ---------------------------------------------------------------- the package (oot_seed.py's rules)

def records(split=SPLIT):
    """(stage, group, control, code) of every record in the package; the group is the file name's second half
    (<stage>_<group>.bin: shader / effect / lib / layout / main / other)."""
    for f in sorted((split / 'pkg').glob('*.bin')):
        stage, group = f.stem.split('_', 1)
        d = f.read_bytes()
        at = d.find(b'BTCDBTCD')
        while at >= 0:
            nxt = d.find(b'BTCDBTCD', at + 8)
            nctl, ncode = struct.unpack_from('<II', d, at + 0x28)
            code = d[at + 0x38:at + 0x38 + ncode]
            ctl = d[at + 0x38 + ncode:at + 0x38 + ncode + nctl]
            assert ctl[:4] == CTL_MAGIC, f'{f.name}@{at:#x}: no control section'
            yield stage, group, ctl, code
            at = nxt


def nvn2_key(ctl, code):
    k = bytearray(ctl[:0x48]); k[0x30:0x34] = bytes(4)
    n = struct.unpack_from('<I', ctl, 0x44)[0]
    return hashlib.sha256(bytes(k) + code[:n]).hexdigest()


def facts(split=SPLIT):
    out = {}
    for line in (split / 'facts.tsv').read_text(encoding='utf-8', errors='replace').splitlines():
        if line and not line.startswith('#'):
            k, v = line.split('\t', 1)
            out[k] = json.loads(v)
    return out


def source_map(split=SPLIT):
    """16-hex key -> shader_map.tsv column 5 (where the key first appeared)"""
    out = {}
    for line in (split / 'shader_map.tsv').read_text(encoding='utf-8', errors='replace').splitlines():
        c = line.split('\t')
        if len(c) >= 5 and len(c[3]) == 16:
            out.setdefault(c[3], c[4])
    return out


def src_group(source):
    """The group of a shader_map.tsv source (shader / effect / lib / layout / main). shader_split.py's own groups match
    '/Shader/' etc., which Windows paths (romfs\\Shader\\...) never do: on the PC every RomFS record is in <stage>_other.bin,
    so the counts by group come from the map's sources instead."""
    if not source:
        return 'main'
    parts = [p for p in re.split(r'[\\/]', source) if p]
    for p in parts:
        if p.lower() in ('shader', 'effect', 'lib', 'layout'):
            return p.lower()
    return 'other'


def request(key, stage, ctl, code, fact):
    inst = struct.unpack_from('<I', ctl, 0x38)[0]
    a, e = struct.unpack_from('<II', ctl, 0x40)
    rq = dict(variant=f'{key}-{SUFFIX}', stage=stage, arch='sm86', depth_minus_w=True, early_fragment_tests=False,
              c1=code[a:e].hex() if a <= e <= len(code) else '', code_hex=code[:inst].hex(), **ANSWERS)
    if stage == 'cs':
        rq['nvn2_cs'] = [ctl[0xb1], ctl[0xb2], ctl[0xb3], struct.unpack_from('<H', ctl, 0xba)[0], ctl[0xa9] * 4, ctl[0xb4], ctl[0xb5]]
        rq['local'] = fact['local'] if fact else list(struct.unpack_from('<III', ctl, 0x58))
        if fact and fact.get('shared'):
            rq['shared'] = fact['shared']   # smem_max: from the plan, in the container (tools/ns2_request.py apply_smem_plan)
    return rq


def package():
    """({key: (stage, group, control, code)} of the vertex / pixel / compute shaders, counts by stage and group)"""
    shaders, count, src = {}, {}, source_map()
    for stage, group, ctl, code in records():
        group = src_group(src.get(nvn2_key(ctl, code)[:16])) if group != 'main' else 'main'
        c = count.setdefault(stage, {}); c[group] = c.get(group, 0) + 1
        if stage not in ('vs', 'ps', 'cs'):
            continue
        shaders.setdefault(nvn2_key(ctl, code), (stage, group, ctl, code))
    return shaders, count


def chunk_keys(weight, units):
    """seed_in_container.py's chunk_keys with code bytes for the weight: heaviest keys first, chunk sizes falling from
    1/(2*units) of the work to a floor of 1/(12*units), so the last chunks, which decide when the step ends, are small."""
    order = sorted(weight, key=lambda k: (-weight[k], k))
    total = sum(weight.values()); floor = max(1, total // (12 * units))
    out, cur, size, remaining = [], [], 0, total
    target = max(floor, remaining // (2 * units))
    for key in order:
        cur.append(key); size += weight[key]
        if size >= target:
            out.append(cur); remaining -= size
            cur, size = [], 0
            target = max(floor, remaining // (2 * units))
    if cur:
        out.append(cur)
    return out


def write_plan(plan_dir, tag, reqs, units, extra=None):
    """Requests into chunk files of whole keys (one JSON request a line, in key order) + plan.json"""
    if plan_dir.exists():
        shutil.rmtree(plan_dir)
    plan_dir.mkdir(parents=True)
    by_key = {}
    for rq in reqs:
        by_key.setdefault(rq['variant'][:64], []).append(rq)
    weight = {k: sum(len(rq['code_hex']) // 2 + 4096 for rq in v) for k, v in by_key.items()}
    cut = chunk_keys(weight, units) if reqs else []
    for i, keys in enumerate(cut):
        with open(plan_dir / f'chunk-{i:04d}.jsonl', 'w', encoding='utf-8', newline='\n') as f:
            for k in sorted(keys):
                for rq in sorted(by_key[k], key=lambda r: r['variant']):
                    f.write(json.dumps(rq, separators=(',', ':')) + '\n')
    summary = dict(tag=tag, requests=len(reqs), keys=len(by_key), chunks=len(cut), xlate_env=XLATE_ENV, **(extra or {}))
    (plan_dir / 'plan.json').write_text(json.dumps(summary, indent=1))
    return summary


# ---------------------------------------------------------------- probing and allocation

def probe_docker():
    """(cpus, MemAvailable MiB, load1, other containers' CPUs, their names) as Docker's VM sees them"""
    r = subprocess.run(['docker', 'run', '--rm', IMAGE, 'sh', '-c', 'nproc; grep MemAvailable /proc/meminfo; cat /proc/loadavg'],
                       capture_output=True, text=True, env=ENV)
    if r.returncode:
        sys.exit(f'docker run {IMAGE} failed: {(r.stdout + r.stderr).strip()[-500:]}')
    lines = r.stdout.split('\n')
    cpus, mem, load1 = int(lines[0]), int(lines[1].split()[1]) // 1024, float(lines[2].split()[0])
    s = subprocess.run(['docker', 'stats', '--no-stream', '--format', '{{.Name}}\t{{.CPUPerc}}'], capture_output=True, text=True, env=ENV)
    other, names = 0.0, []
    for line in s.stdout.splitlines():
        name, _, cpu = line.partition('\t')
        if name and not name.startswith('mkw-seed-'):
            try:
                other += float(cpu.strip().rstrip('%')) / 100
            except ValueError:
                pass
            names.append(name)
    return cpus, mem, load1, other, names


def allocate(a, what):
    """{containers, services, jobs, ...} for the next stage, from a fresh probe (or the options)"""
    if a.dry_run:
        cpus, mem, load1, other, names = os.cpu_count() or 4, 8192, 0.0, 0.0, []
    else:
        cpus, mem, load1, other, names = probe_docker()
    busy = max(math.ceil(load1), math.ceil(other))
    free = max(4, cpus - busy)
    budget = max(0, mem - RESERVE_MIB)
    t = max(4, min(free, budget // SERVICE_MIB))
    services = a.services or 4
    containers = a.containers or max(1, t // services)
    jobs = a.jobs or max(2, min(free, budget // TOOL_MIB))
    al = dict(stage=what, cpus=cpus, mem_available_mib=mem, load1=load1, other_cpu=round(other, 2), others=names, busy=busy,
              free_cpus=free, translators=containers * services, containers=containers, services=services, jobs=jobs)
    say(f'{what}: Docker {cpus} CPUs, {mem / 1024:.1f} GiB available, load {load1:.1f}, others {other:.1f} CPUs '
        f'({", ".join(names) or "none"}) -> {containers} containers x {services} translators, {jobs} jobs')
    if not a.dry_run:
        log_event('allocate', al)
    return al


def probe_host():
    """(load %, free GiB) of the PC"""
    r = subprocess.run(['powershell', '-NoProfile', '-Command',
                        '(Get-CimInstance Win32_Processor | Measure-Object LoadPercentage -Average).Average; '
                        '(Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory'], capture_output=True, text=True)
    v = r.stdout.split()
    return float(v[0]), int(v[1]) / 1024 / 1024


# ---------------------------------------------------------------- Docker helpers (build_seed.py's, renamed)

def run_name(a):
    return 'mkw-seed-' + (a.volume[len('mkw-seed-'):] if a.volume.startswith('mkw-seed-') else a.volume)


def events_path():
    return BUILD / 'logs' / 'events.jsonl'


DRY = False   # --dry-run: no event is recorded


def log_event(kind, data):
    if DRY:
        return
    events_path().parent.mkdir(parents=True, exist_ok=True)
    with open(events_path(), 'a', encoding='utf-8') as f:
        f.write(json.dumps(dict(t=time.strftime('%Y-%m-%d %H:%M:%S'), kind=kind, **data)) + '\n')


def docker_args(name, mounts, env, image, cmd, memory=None):
    args = ['docker', 'run', '--rm', '--name', name]
    if memory:
        args += ['--memory', f'{memory}m']
    for host, guest, ro in mounts:
        src = host if isinstance(host, str) and not re.search(r'[\\/:]', host) else docker_path(host)
        args += ['-v', f'{src}:{guest}' + (':ro' if ro else '')]
    for k, v in (env or {}).items():
        args += ['-e', f'{k}={v}']
    return args + [image] + cmd


def popen(args, dry):
    if dry:
        say('$', ' '.join(args)); return None
    return subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding='utf-8', errors='replace', env=ENV)


def relay(proc, prefix, tail, log):
    """The container's output line by line, with its name, into the console and the stage's log; read to the end
    whatever printing does (a container whose pipe is not read blocks)."""
    for line in proc.stdout:
        line = line.rstrip()
        tail.append(line); del tail[:-60]
        try:
            print(f'{prefix} {line}', flush=True)
        except (OSError, ValueError):
            pass
        if log:
            log.write(f'{prefix} {line}\n'); log.flush()


def finish(proc, prefix, log=None):
    tail = []
    t = threading.Thread(target=relay, args=(proc, prefix, tail, log), daemon=True); t.start()
    proc.wait(); t.join()
    return proc.returncode, tail


def run_container(a, name, mounts, env, image, cmd, memory=None, stage='run'):
    """One container to its end -> (exit code, its last lines)"""
    args = docker_args(name, mounts, env, image, cmd, memory)
    p = popen(args, a.dry_run)
    if p is None:
        return 0, []
    (BUILD / 'logs').mkdir(parents=True, exist_ok=True)
    with open(BUILD / 'logs' / f'{stage}.log', 'a', encoding='utf-8') as log:
        log.write('$ ' + ' '.join(args) + '\n')
        return finish(p, f'[{name}]', log)


def ours(prefix):
    r = subprocess.run(['docker', 'ps', '-aq', '--filter', f'name={prefix}-'], capture_output=True, text=True, env=ENV)
    return r.stdout.split()


def cleanup(a, remove_volume):
    ids = ours(run_name(a))
    if ids:
        subprocess.run(['docker', 'rm', '-f', *ids], capture_output=True, env=ENV)
    if remove_volume:
        subprocess.run(['docker', 'volume', 'rm', '-f', a.volume], capture_output=True, env=ENV)


def fresh_volume(a):
    """An empty work volume: an earlier run's claims, reports, a failure mark or seed would count for this one."""
    cleanup(a, True)
    if subprocess.run(['docker', 'volume', 'inspect', a.volume], capture_output=True, env=ENV).returncode == 0:
        r = subprocess.run(['docker', 'ps', '-a', '--filter', f'volume={a.volume}', '--format', '{{.Names}}'],
                           capture_output=True, text=True, env=ENV)
        sys.exit(f'the Docker volume {a.volume} is still in use by: {" ".join(r.stdout.split()) or "?"}')
    r = subprocess.run(['docker', 'volume', 'create', a.volume], capture_output=True, text=True, env=ENV)
    if r.returncode:
        sys.exit(f'docker volume create {a.volume}: {r.stderr.strip()}')


def vol(a):
    return (a.volume, '/work', False)


def short(text, n=400):
    return text if len(text) <= n else '...' + text[-n:]


# ---------------------------------------------------------------- S1 split

def split(a):
    if SPLIT_OVERRIDE:
        say(f'split: MKW_SPLIT={SPLIT} is read only here; run --split without MKW_SPLIT (or there)'); return 1
    if a.split_jobs:
        j, load, free = a.split_jobs, None, None
    else:
        load, free = probe_host()
        j = max(4, min(16, round(32 * (1 - load / 100))))
        j = max(1, min(j, int(free)))
    say(f'split: the PC at {load}% load, {free and round(free, 1)} GiB free -> J={j}')
    if not a.dry_run:
        log_event('split', dict(load=load, free_gib=free, J=j))
    out = SPLIT
    cmd = [sys.executable, '-B', str(NXNATIVE / 'dm' / 'gfx' / 'tools' / 'shader_split.py'), str(DUMP / 'romfs'), str(DUMP / 'exefs' / 'main'),
           str(out / 'pkg'), str(out / 'shader_map.tsv'), str(out / 'facts.tsv'), str(out / 'pairs.tsv'), str(out / 'pso_pairs.tsv')]
    env = dict(ENV, DM_GAME=TITLE, J=str(j))
    env.pop('DM_GAMES_DIR', None)
    if a.dry_run:
        say('$', ' '.join(cmd)); return 0
    (out / 'pkg').mkdir(parents=True, exist_ok=True)
    for p in (out / 'pkg').glob('*.bin'):   # shader_split.py appends to nothing, but a file of an earlier group set would stay
        p.unlink()
    t0 = time.monotonic()
    with open(out / 'log.txt', 'w', encoding='utf-8') as log:
        r = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, env=env,
                           creationflags=getattr(subprocess, 'BELOW_NORMAL_PRIORITY_CLASS', 0))
    text = (out / 'log.txt').read_text(encoding='utf-8', errors='replace')
    secs = time.monotonic() - t0
    log_event('split-done', dict(seconds=round(secs), code=r.returncode))
    if r.returncode or '[RED]' in text:
        say(f'split failed ({r.returncode}): {short(text)}'); return 1
    say(f'split in {secs:.0f} s: {short(text.strip().splitlines()[-1] if text.strip() else "", 300)}')
    return 0


def split_ok():
    log = SPLIT / 'log.txt'
    return (SPLIT / 'shader_map.tsv').is_file() and log.is_file() and '[RED]' not in log.read_text(encoding='utf-8', errors='replace')


# ---------------------------------------------------------------- S2 plan

def plan(a):
    t0 = time.monotonic()
    fx, src = facts(), source_map()
    shaders, count = package()
    todo = sorted(shaders.items())
    if a.sample:
        per = {}
        todo = [t for t in todo if per.setdefault(t[1][0], []).__len__() < a.sample and not per[t[1][0]].append(t)]
    reqs, over = [], []
    for key, (stage, group, ctl, code) in todo:
        f = fx.get(key[:16])
        reqs.append(request(key, stage, ctl, code, f))
        if stage == 'cs' and f and (f.get('shared') or 0) > SMEM_LIMIT:
            over.append(dict(key=key, shared=f['shared'], local=f.get('local'), group=group, source=src.get(key[:16], '')))
    stages = {s: sum(g.values()) for s, g in sorted(count.items())}
    by_group = {f'{s}_{g}': n for s, gs in sorted(count.items()) for g, n in sorted(gs.items())}
    k48 = set(K48.read_text().split()) if K48.is_file() else set()
    smem_plan = ns2_request.load_smem_plan(SMEM_PLAN)   # here too: a broken plan stops the build before the containers
    cs_keys = {key for key, (stage, *_rest) in todo if stage == 'cs'}
    extra = dict(stages=stages, groups=by_group, keys_vs_ps_cs=len(shaders), sample=a.sample,
                 smem_over_facts=len(over), smem_over_in_k48=sum(1 for o in over if o['key'][:16] in k48),
                 smem_over=over, xlate_sha256=sha256(XLATE), spirv_cross_sha256=sha256(SPIRV_CROSS),
                 smem_plan=dict(path=str(SMEM_PLAN), sha256=sha256(SMEM_PLAN), keys=len(smem_plan),
                                classes={c: sum(1 for r in smem_plan.values() if r['class'] == c) for c in 'PSB'},
                                planned_requests=sum(1 for k in smem_plan if k in cs_keys),
                                planned_not_in_package=sorted(k for k in smem_plan if k not in cs_keys) if not a.sample else None,
                                over_not_planned=sorted(o['key'] for o in over if o['key'] not in smem_plan)))
    if a.dry_run:   # nothing written: the plan folder stays as it is
        say(f'package: {stages}; {len(reqs)} requests; {len(over)} compute shaders declare > {SMEM_LIMIT} B shared (dry run)')
        return 0
    s = write_plan(BUILD / 'plan', 'main', reqs, CHUNK_UNITS, extra)
    sp = extra['smem_plan']
    say(f'package: {", ".join(f"{k} {v}" for k, v in stages.items())} -> {len(shaders)} vertex / pixel / compute keys; '
        f'{s["requests"]} requests in {s["chunks"]} chunks; {len(over)} compute shaders declare > {SMEM_LIMIT} B shared '
        f'({extra["smem_over_in_k48"]} of them in k48.txt); the plan has {sp["planned_requests"]} of its {sp["keys"]} keys here, '
        f'{len(sp["over_not_planned"])} over {SMEM_LIMIT} B not planned (the translator\'s fallback takes them); {time.monotonic() - t0:.0f} s')
    if sp['planned_not_in_package']:
        say(f'plan keys not in the package: {len(sp["planned_not_in_package"])} (e.g. {sp["planned_not_in_package"][0][:16]})')
    log_event('plan', dict(requests=s['requests'], chunks=s['chunks'], seconds=round(time.monotonic() - t0)))
    return 0


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest() if Path(p).is_file() else None


# ---------------------------------------------------------------- S3 translate

def worker_mounts(a, plan_dir):
    return [(UPSTREAM, '/android', True), (MN / 'tools', '/tools', True), (HERE, '/mkw', True), (plan_dir, '/in/plan', True),
            (XLATE.parent, '/in/xlate', True), (SPIRV_CROSS.parent, '/in/sc', True), *smem_mounts(), vol(a)]


def translate(a, plan_dir, tag, fresh, containers=None, env=None):
    """S3 (and S6, E3): the plan's chunks by the workers. env: XLATE_ENV with changes (E3: TOTK_SMEM_MODE=fill)"""
    env = dict(XLATE_ENV, **(env or {}))
    for p, what in ((XLATE, 'translator'), (SPIRV_CROSS, 'SPIRV-Cross'), (plan_dir / 'plan.json', 'plan'), (SMEM_PLAN, 'shared-memory plan')):
        if not p.is_file() and not a.dry_run:
            sys.exit(f'{what} missing: {p}')
    if XLATE.name != 'totk_xlate':
        sys.exit('the containers run /in/xlate/totk_xlate: name the translator totk_xlate')
    planned = json.loads((plan_dir / 'plan.json').read_text())
    al = allocate(a, f'translate ({tag})')
    n, s = al['containers'], al['services']
    if containers:
        n = min(n, containers)
    n = max(1, min(n, planned['chunks'] or 1))
    if fresh and not a.dry_run:
        fresh_volume(a)
    elif not a.dry_run:   # keep the volume; chunks without a report are taken again (fill_xlate dedups .vv rows)
        code, tail = run_container(a, f'{run_name(a)}-reset', [vol(a)], {}, IMAGE, ['sh', '-c',
                                   f'rm -f /work/failed; mkdir -p /work/claims /work/reports; for c in /work/claims/{tag}-*; do '
                                   f'[ -e "$c" ] || continue; b=$(basename "$c"); [ -f /work/reports/$b.json ] || rmdir "$c"; done'],
                                   stage='translate')
    prefix = run_name(a)
    names = [f'{prefix}-w{i + 1:02d}' for i in range(n)]
    t0 = time.monotonic()
    mounts = worker_mounts(a, plan_dir)
    procs = [popen(docker_args(names[i], mounts, env, IMAGE, ['nice', '-n', '10', 'python3', '/mkw/mkw_seed_in_container.py', 'work', str(s)],
                               memory=s * 320 + 256), a.dry_run) for i in range(n)]
    if a.dry_run:
        return 0
    (BUILD / 'logs').mkdir(parents=True, exist_ok=True)
    log = open(BUILD / 'logs' / f'translate-{tag}.log', 'a', encoding='utf-8')
    results, first = [None] * n, []

    def wait(i):
        results[i] = finish(procs[i], f'[w{i + 1:02d}]', log)
        if results[i][0] and not first:   # the others stop after their current chunk (/work/failed); docker kill is faster
            first.append(i)
    threads = [threading.Thread(target=wait, args=(i,)) for i in range(n)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    log.close()
    secs = time.monotonic() - t0
    code, tail = run_container(a, f'{prefix}-collect', [vol(a), (plan_dir, '/in/plan', True), (HERE, '/mkw', True), (BUILD, '/out', False)],
                               {}, IMAGE, ['python3', '/mkw/mkw_seed_in_container.py', 'collect', tag], stage='translate')
    log_event('translate', dict(tag=tag, containers=n, services=s, seconds=round(secs), failed_container=first[0] + 1 if first else None))
    if first:
        i = first[0]
        print(f'--- w{i + 1:02d} exited {results[i][0]}:\n' + '\n'.join(results[i][1][-25:]), flush=True)
        say(f'translation ({tag}) failed in w{i + 1:02d}; run again with --resume to retry the chunks without a report')
        return 1
    r = json.loads((BUILD / f'{tag}-translate.json').read_text())
    say(f'translated ({tag}) {r["translated"]} of {r["requests"]} requests, {r["failed"]} failed, in {secs:.0f} s '
        f'({n} containers x {s}); chunk time sum {r["chunk_seconds"]["sum"]} s, longest {r["chunk_seconds"]["max"]} s')
    for e, v in list(r['errors'].items())[:15]:
        print(f'  {len(v):5d}  {e}   e.g. {v[0]}')
    if tag == 'main':
        (BUILD / 'failures.json').write_text(json.dumps(r['errors'], indent=1))
    return 1 if code or r['missing'] else 0


# ---------------------------------------------------------------- S4 / S5 check

def tool_ok(a):
    if a.dry_run:
        return True
    r = subprocess.run(['docker', 'run', '--rm', TOOLS, 'sh', '-c', 'command -v spirv-val && command -v spirv-opt && command -v glslangValidator'],
                       capture_output=True, text=True, errors='replace', env=ENV)
    if r.returncode:
        say(f'{TOOLS} lacks spirv-val / spirv-opt / glslangValidator'); return False
    return True


BEXIT_KEEP = f'/work/seed/pre-bexit-{VERSION}'
BEXIT_TOOLS = ('barrier_exit.py', 'barrier_uniform.py')   # the T4 step's code: its sha256 is part of the seed's identity


def bexit_result(path):
    """what the barrier exit step did (barrier_exit.py --json), for fill-<tag>.json and seed-report.json, or None"""
    j = json.loads(Path(path).read_text()) if Path(path).is_file() else None
    if not j:
        return None
    return dict(summary=j.get('summary'), code=j.get('code'), counts=j.get('counts'), others=j.get('others'),
                **{k: sorted(n[:16] for n in (j.get('modules') or {}).get(k, [])) for k in ('bexit', 'uniform', 'refused', 'unverified', 'stale', 'error')},
                reasons={n[:16]: t for n, t in (j.get('reasons') or {}).items()}, barrier_exit_sha256=j.get('barrier_exit_sha256'),
                barrier_uniform_sha256=j.get('barrier_uniform_sha256'), spirv_opt=j.get('spirv_opt'))


def check(a, list_name=None, plan_dir=None, tag='variants'):
    """spirv-val in parallel, then the SSA pass, then the barrier exit (tools/barrier_exit.py, P2-spill-impl.md 9, on the
    spilled modules with a barrier: an early return ahead of a nested barrier made a live flag, the others checked as they
    are, the checked ones marked for the runtime; on the whole seed every one must be rewritten or uniform: --require-all);
    with list_name only the modules listed in <plan_dir>/<list_name> (and the seed's own logs kept: this pass's go to
    variants-spirv-*.txt and <build>/<tag>-bexit.{txt,json})"""
    if not tool_ok(a):
        return 1
    prefix = run_name(a)
    mounts = [vol(a), (HERE, '/mkw', True), (MN / 'tools', '/tools', True)]
    lst = []
    if list_name:
        mounts.append((plan_dir, '/in/plan', True)); lst = [f'/in/plan/{list_name}']
    out = {}
    for step, script, log in (('val', '/mkw/spirv_val_par.sh', 'spirv-val.txt'), ('opt', '/tools/spirv_opt_seed.sh', 'spirv-opt.txt')):
        al = allocate(a, f'spirv-{step}')
        jobs = al['jobs']
        inner = f'nice -n 10 sh {script} {VSEED} {jobs} {" ".join(lst)}'
        if list_name:   # keep the whole seed's log; this pass's beside it
            inner = (f'[ -f /work/seed/{log} ] && cp /work/seed/{log} /tmp/keep; {inner}; rc=$?; mv /work/seed/{log} /work/seed/variants-{log}; '
                     f'[ -f /tmp/keep ] && cp /tmp/keep /work/seed/{log}; exit $rc')
        t0 = time.monotonic()
        code, tail = run_container(a, f'{prefix}-{step}', mounts, {}, TOOLS, ['sh', '-c', inner], memory=jobs * 256 + 512, stage='check')
        secs = time.monotonic() - t0
        last = tail[-1] if tail else ''
        out[step] = dict(code=code, last=last, seconds=round(secs), jobs=jobs)
        log_event(f'spirv-{step}', out[step])
        say(f'spirv-{step}: {last} ({secs:.0f} s, {jobs} jobs)')
        if code:
            return 1
    # T4 (P2-spill-impl.md 9): after the SSA pass, which it relies on (no function variables in the way) and which it runs
    # once more on what it rewrites (a fixpoint: a later --check or --resume leaves the module as it is)
    al = allocate(a, 'barrier-exit')
    jobs = al['jobs']
    log, js = (f'/out/{tag}-bexit.txt', f'/out/{tag}-bexit.json') if list_name else ('/work/seed/bexit.txt', '/work/seed/bexit.json')
    inner = (f'nice -n 10 python3 -B /tools/barrier_exit.py --seed {VSEED} --spill-only --keep {BEXIT_KEEP} --log {log} --json {js} '
             f'--jobs {jobs} ' + (f'--list {lst[0]}' if lst else '--require-all'))
    t0 = time.monotonic()
    code, tail = run_container(a, f'{prefix}-bexit', mounts + ([(BUILD, '/out', False)] if list_name else []), {}, TOOLS,
                               ['sh', '-c', inner], memory=jobs * 128 + 512, stage='check')
    last = tail[-1] if tail else ''
    out['bexit'] = dict(code=code, last=last, seconds=round(time.monotonic() - t0), jobs=jobs)
    log_event('barrier-exit', out['bexit'])
    say(f'barrier exit: {last} ({out["bexit"]["seconds"]} s, {jobs} jobs)')
    if code:
        return 1
    if not list_name:
        code, _ = run_container(a, f'{prefix}-mark', [vol(a), (BUILD, '/out', False)], {}, IMAGE, ['sh', '-c',
                                'touch /work/seed/.ssa-done && cp /work/seed/spirv-val.txt /work/seed/spirv-opt.txt /work/seed/bexit.txt '
                                '/work/seed/bexit.json /out/'], stage='check')
        if not a.dry_run:
            (BUILD / 'check.json').write_text(json.dumps(out, indent=1))
        return code
    return 0


# ---------------------------------------------------------------- S6 variants

def variant_rows(path):
    """oot_seed.py's: (variant, stage, answers, the .vv row's answers, sha1 or '') of a variants list"""
    rows = []
    for n, line in enumerate(Path(path).read_text(encoding='utf-8').splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        f = line.split('\t')
        if len(f) < 3 or not re.fullmatch(r'[0-9a-f]{64}-[0-9a-f]{12}', f[0]) or f[1] not in ('vs', 'ps', 'cs'):
            sys.exit(f'{path}:{n}: not "variant<TAB>stage<TAB>answers[<TAB>sha1]"')
        answers = {kind: {} for kind in ANSWERS}
        for dep in filter(None, f[2].split(';')):   # as a .vv row (vk_reflect.flat_deps) and vk_shader.c deps_match have them
            m = re.fullmatch(r'(attr|fout|img|tex):([0-9]+)=([^;=\s]+)', dep)
            if not m:
                sys.exit(f'{path}:{n}: not an answer: {dep}')
            kind, slot, value = m.groups()
            if kind == 'img' and '/' in value:
                t, fmt = value.split('/', 1)
                value = dict(type=t, fmt=fmt)
            answers[kind][slot] = value
        rows.append((f[0], f[1], answers, f[2], f[3].strip() if len(f) > 3 else ''))
    return rows


def variants(a, path):
    rows = variant_rows(path)
    fx, (shaders, _) = facts(), package()
    reqs, refused = [], []
    for variant, stage, answers, flat, sha in rows:
        key = variant[:64]
        if key not in shaders or shaders[key][0] != stage:
            refused.append(f'{variant}: ' + ('not in the package' if key not in shaders else f'a {shaders[key][0]} shader, not {stage}'))
            continue
        st, group, ctl, code = shaders[key]
        rq = request(key, st, ctl, code, fx.get(key[:16]))
        rq.update(answers, variant=variant)
        reqs.append(rq)
    say(f'{path}: {len(rows)} variants, {len(reqs)} to translate, {len(refused)} refused')
    for r in refused:
        print('  refused', r)
    if a.dry_run:
        return 0
    pdir = BUILD / 'plan-variants'
    write_plan(pdir, 'variants', reqs, 1)
    (pdir / 'rows.json').write_text(json.dumps([[v, flat, sha] for v, _, _, flat, sha in rows]))
    (pdir / 'modules.txt').write_bytes(''.join(f'{rq["variant"]}.spv\n' for rq in reqs).encode())
    res = dict(rows=len(rows), refused=refused)
    if reqs:
        if translate(a, pdir, 'variants', fresh=False, containers=1):
            return 1
        if check(a, 'modules.txt', pdir):
            return 1
    r = subprocess.run(docker_args(f'{run_name(a)}-cv', [vol(a), (pdir, '/in/plan', True), (HERE, '/mkw', True)], {}, IMAGE,
                                   ['python3', '/mkw/mkw_seed_in_container.py', 'check-variants']),
                       capture_output=True, text=True, errors='replace', env=ENV)
    if r.returncode:
        say(f'check-variants failed: {short(r.stdout + r.stderr)}'); return 1
    res.update(json.loads(r.stdout.strip().splitlines()[-1]))
    (BUILD / 'variants.json').write_text(json.dumps(res, indent=1))
    say(f'variants: {res["rows"] - len(res["missing"])} of {res["rows"]} in the seed, {len(res["unlisted"])} without their .vv row; '
        f'.vv rows: {res["vv"]}')
    return 0 if not res['missing'] and not res['unlisted'] else 1


# ---------------------------------------------------------------- S8 gate, S9 pack / export

GATE_CODES = {0: 'clean', 3: 'the seed is inconsistent', 4: 'modules over 32 KB of Workgroup storage',
              5: 'a spill / binding kind / plan check failed'}


def gate(a, keep=False, only=None, tag='seed', mode='seed', aside=None, mounts_extra=()):
    """S8 (tools/smem_gate.py; exit codes GATE_CODES): with only (a list on the volume or a mount) the modules listed, the
    device fill's (E3); the outputs <build>/<tag>-gate.json (S8: seed-gate.json), smem-oversize.tsv / <tag>-oversize.tsv
    and smem-audit.tsv / <tag>-audit.tsv"""
    # k48.txt (design-scripts: the design's list of the 168 48 KB kernels) only labels the report; a copy without the
    # design records (NX2Harmony's) has none, and docker would make the missing folder an empty one
    ds = [(HERE / 'design-scripts', '/in/ds', True)] if K48.is_file() else []
    mounts = [vol(a), (MN / 'tools', '/tools', True), (SPLIT, '/in/split', True), *ds,
              (BUILD, '/out', False), *smem_mounts(), *mounts_extra]
    out = 'smem' if tag == 'seed' else tag
    cmd = ['python3', '/tools/smem_gate.py', VSEED, '--limit', str(SMEM_LIMIT), '--aside', aside or f'/work/seed/oversize-{VERSION}',
           '--tsv', f'/out/{out}-oversize.tsv', '--json', f'/out/{tag}-gate.json', '--audit', f'/out/{out}-audit.tsv',
           '--map', '/in/split/shader_map.tsv', '--facts', '/in/split/facts.tsv', *(['--k48', '/in/ds/k48.txt'] if ds else []),
           '--plan', SMEM_PLAN_IN, '--mode', mode] + ([] if keep else ['--move']) + (['--only', only] if only else [])
    t0 = time.monotonic()
    code, tail = run_container(a, f'{run_name(a)}-gate', mounts, {}, IMAGE, cmd, stage='gate')
    log_event('gate', dict(tag=tag, code=code, seconds=round(time.monotonic() - t0)))
    if code and not a.dry_run:
        say(f'gate ({tag}): exit {code}, {GATE_CODES.get(code, "?")} (see {BUILD / f"{tag}-gate.json"})')
    return code


def pack(a, export):
    sh = (f'mkdir -p /out/shaders/{VERSION} && python3 /android/games/totk/scripts/pack_shader_seed.py {VSEED} '
          f'--output /out/shaders/{VERSION}/seed.vkpack && cp {VSEED}/sb-align.txt /out/shaders/{VERSION}/')
    if export:
        sh += f' && tar -C /work/seed -cf /out/loose-{VERSION}.tar .'
    t0 = time.monotonic()
    code, tail = run_container(a, f'{run_name(a)}-pack', [vol(a), (UPSTREAM, '/android', True), (BUILD, '/out', False)], {}, IMAGE,
                               ['sh', '-c', sh], stage='pack')
    log_event('pack', dict(code=code, seconds=round(time.monotonic() - t0)))
    if code or a.dry_run:
        return code
    report(a)
    return 0


def git_head(repo):
    """the checkout's commit, or None (a copy without .git, as NX2Harmony's package brings, or no git on the PC)"""
    try:
        r = subprocess.run(['git', '-C', str(repo), 'rev-parse', 'HEAD'], capture_output=True, text=True)
    except OSError:
        return None
    return r.stdout.strip() or None


def report(a):
    """<build>/seed-report.json: counts of every stage, the failures by error, the gate, the mesh kernels, identity, the seed"""
    seed = BUILD / 'shaders' / VERSION / 'seed.vkpack'
    jl = lambda p: json.loads(p.read_text()) if p.is_file() else None
    plan_j = jl(BUILD / 'plan' / 'plan.json') or {}
    tr = jl(BUILD / 'main-translate.json') or {}
    gate_j = jl(BUILD / 'seed-gate.json') or {}
    mesh = jl(MESH_BUILD / 'mesh-report.json')
    var = jl(BUILD / 'variants.json')
    val = (BUILD / 'spirv-val.txt').read_text().splitlines() if (BUILD / 'spirv-val.txt').is_file() else []
    opt = (BUILD / 'spirv-opt.txt').read_text().splitlines() if (BUILD / 'spirv-opt.txt').is_file() else []
    r = subprocess.run(docker_args(f'{run_name(a)}-stats', [vol(a), (HERE, '/mkw', True)], {}, IMAGE,
                                   ['python3', '/mkw/mkw_seed_in_container.py', 'stats']), capture_output=True, text=True, env=ENV)
    stats = json.loads(r.stdout.strip().splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else None
    with open(seed, 'rb') as f:
        head = f.read(32)
    count = struct.unpack_from('<Q', head, 16)[0]
    events = [json.loads(l) for l in events_path().read_text(encoding='utf-8').splitlines()] if events_path().is_file() else []
    forked = (jl(BUILD / 'seed-report.json') or {}).get('forked_from')   # --fork: where this build's seed came from
    rep = dict(
        version=VERSION, title=TITLE, build=str(BUILD), volume=a.volume,
        seed=dict(path=str(seed), bytes=seed.stat().st_size, sha256=sha256(seed), entries=count,
                  sb_align=(BUILD / 'shaders' / VERSION / 'sb-align.txt').read_text().strip()),
        split=dict(stages=plan_j.get('stages'), groups=plan_j.get('groups'), keys_vs_ps_cs=plan_j.get('keys_vs_ps_cs'),
                   log_tail=(SPLIT / 'log.txt').read_text(encoding='utf-8', errors='replace').strip().splitlines()[-3:] if (SPLIT / 'log.txt').is_file() else None),
        plan=dict(requests=plan_j.get('requests'), chunks=plan_j.get('chunks'), sample=plan_j.get('sample'),
                  smem_over_facts=plan_j.get('smem_over_facts'), smem_over_in_k48=plan_j.get('smem_over_in_k48')),
        translate=dict(requests=tr.get('requests'), translated=tr.get('translated'), failed=tr.get('failed'),
                       errors={e: len(v) for e, v in (tr.get('errors') or {}).items()}),
        spirv_val=dict(invalid=len(val), modules=val),
        ssa=dict(optimized=sum(1 for l in opt if l.startswith('opt ')), kept=sum(1 for l in opt if l.startswith('kept '))),
        barrier_exit=bexit_result(BUILD / 'bexit.json'),
        gate={k: v for k, v in gate_j.items() if k not in ('oversize', 'spill_modules')}, oversize=len(gate_j.get('oversize') or []),
        spill=dict(modules=gate_j.get('spilled'), slices=gate_j.get('spill_slices'), barriers=gate_j.get('spill_barriers'),
                   barriers_uniform=gate_j.get('spill_barriers_uniform'), atomics=gate_j.get('spill_atomics'),
                   plan=(gate_j.get('plan') or {}).get('modules_by_class'), plan_mismatch=len((gate_j.get('plan') or {}).get('mismatch') or []),
                   translate_plan=tr.get('smem_plan')),
        mesh=mesh, variants=var, volume_stats=stats,
        fills=[{k: v for k, v in (jl(f) or {}).items() if k in ('tag', 'time', 'requests', 'in_seed', 'gated', 'invalid', 'shadowed', 'failed',
                                                                'seed_sha256', 'barrier_exit')}
               for f in sorted(BUILD.glob('fill-fill*.json'))],
        identity=dict(translator=str(XLATE), translator_sha256=sha256(XLATE), spirv_cross_sha256=sha256(SPIRV_CROSS), upstream=git_head(UPSTREAM),
                      nxnative=git_head(NXNATIVE), xlate_env=XLATE_ENV, dump=str(DUMP), split=str(SPLIT),
                      smem_plan=str(SMEM_PLAN), smem_plan_sha256=sha256(SMEM_PLAN), smem_max_fallback=XLATE_ENV['TOTK_XLATE_SMEM_MAX'],
                      **{f'{t[:-3]}_sha256': sha256(MN / 'tools' / t) for t in BEXIT_TOOLS}),
        **({'forked_from': forked} if forked else {}), events=events)
    (BUILD / 'seed-report.json').write_text(json.dumps(rep, indent=1))
    say(f'seed: {seed} {seed.stat().st_size / 2**20:.1f} MiB, {count} files, sha256 {rep["seed"]["sha256"]}')


# ---------------------------------------------------------------- E3 --fill (the device fill)

FILL_VARIANTS = HERE / f'{VERSION}-variants.tsv'
DEVICE_VARIANT = re.compile(r'^[0-9a-f]{64}-[0-9a-f]{12}$')


def fill_requests(req_dir):
    """The device's requests (shader-requests/<variant>.json, vk_shader.c vk_shader_request) -> (requests, refused)"""
    reqs, refused = [], []
    for p in sorted(Path(req_dir).glob('*.json')):
        try:
            rq = json.loads(p.read_text(encoding='utf-8'))
        except ValueError as e:
            refused.append(f'{p.name}: not JSON ({e})'); continue
        v = rq.get('variant') if isinstance(rq, dict) else None
        if not isinstance(v, str) or not DEVICE_VARIANT.match(v) or p.name != f'{v}.json':
            refused.append(f'{p.name}: not a request for <key>-<12 hex>'); continue
        if rq.get('stage') not in ('vs', 'ps', 'cs') or not isinstance(rq.get('code_hex'), str):
            refused.append(f'{p.name}: stage {rq.get("stage")!r} or no code'); continue
        if rq.get('arch') != 'sm86':
            refused.append(f'{p.name}: arch {rq.get("arch")!r} (an NVN2 request has sm86)'); continue
        reqs.append(rq)
    return reqs, refused


def add_variants(path, rows):
    """New rows (variant, stage, answers, sha1) at the end of a variants list (S6's input, variant_rows); a variant already
    listed is left as it is -> the rows added"""
    path = Path(path)
    text = path.read_text(encoding='utf-8') if path.is_file() else ''
    have = {l.split('\t', 1)[0] for l in text.splitlines() if l and not l.startswith('#')}
    new = [r for r in rows if r[0] not in have]
    if new:
        if text and not text.endswith('\n'):
            text += '\n'
        text += ''.join('\t'.join(r) + '\n' for r in new)
        tmp = path.with_suffix(path.suffix + '.tmp')
        tmp.write_bytes(text.encode('utf-8')); os.replace(tmp, path)
    return new


def seed_identity_problems(a, build=None, volume=None):
    """E3 adds to the seed <build>/seed-report.json describes, on its volume, with its translator, plan and barrier exit:
    anything else (another worktree's volume, a seed built by another translator, plan or barrier exit, or before the
    barrier exit) is refused -> the problems ([] = the same). build / volume: another build and its volume (--fork's base)"""
    build = build or BUILD
    p = build / 'seed-report.json'
    if not p.is_file():
        return [f'{p} is missing: build the seed first (--all)']
    rep = json.loads(p.read_text())
    idt = rep.get('identity') or {}
    out = []
    volume = volume or a.volume
    if rep.get('volume') != volume:
        out.append(f'volume {volume}, but the seed of {build} was built on {rep.get("volume")}')
    if idt.get('translator_sha256') != sha256(XLATE):
        out.append(f'translator {XLATE} is not the seed\'s ({idt.get("translator")}, sha256 {str(idt.get("translator_sha256"))[:12]}...)')
    if idt.get('smem_plan_sha256') != sha256(SMEM_PLAN):
        out.append(f'plan {SMEM_PLAN} is not the seed\'s ({idt.get("smem_plan")}, sha256 {str(idt.get("smem_plan_sha256"))[:12]}...)')
    for t in BEXIT_TOOLS:   # T4: the barrier exit the fill runs must be the one the seed was built with
        key = f'{t[:-3]}_sha256'
        if not idt.get(key):
            out.append(f'the seed\'s report has no {key}: built before the barrier exit (P2-spill-impl.md 9) or by an older one; build the seed again')
        elif idt[key] != sha256(MN / 'tools' / t):
            out.append(f'tools/{t} is not the one the seed was built with (sha256 {idt[key][:12]}...)')
    return out


def report_volume():
    """the volume <build>/seed-report.json names (E3's default), or None"""
    p = BUILD / 'seed-report.json'
    return json.loads(p.read_text()).get('volume') if p.is_file() else None


# the base build's records a fork takes along (report() reads them; the seed and sb-align.txt as packed)
FORK_FILES = ('plan/plan.json', 'main-translate.json', 'failures.json', 'check.json', 'spirv-val.txt', 'spirv-opt.txt',
              'bexit.txt', 'bexit.json', 'seed-gate.json', 'smem-oversize.tsv', 'smem-audit.tsv', 'variants.json',
              'logs/events.jsonl', f'shaders/{VERSION}/seed.vkpack', f'shaders/{VERSION}/sb-align.txt')
TREE_SUM = 'cd {0} && find . -type f -printf "%s %P\\n" | LC_ALL=C sort | sha256sum'


def fork(a, base):
    """--fork BASE: the seed BASE/seed-report.json describes, its volume and its pack, copied to --volume (a new volume)
    and this build (MKW_SEED_BUILD, without a seed-report.json yet), so that E3 (--fill) adds to the copy and BASE, its
    volume and its seed.vkpack stay as they were. Refused unless E3 would fill BASE itself (its translator, plan and barrier
    exit are the ones of this run), its seed.vkpack is the one its report names and its volume has a finished seed and no
    fill journal. The copy is checked file by file (sizes and names); BASE's records come along and the report names the
    new volume and forked_from (kept by later reports) -> 0, or 1 (nothing left behind)"""
    base = Path(base).resolve()
    if base == BUILD:
        say(f'fork: {base} is this build (MKW_SEED_BUILD): fork into another one'); return 1
    p = base / 'seed-report.json'
    if not p.is_file():
        say(f'fork: {p} is missing'); return 1
    rep = json.loads(p.read_text())
    src = rep.get('volume')
    if not src:
        say(f'fork: {p} names no volume'); return 1
    if (BUILD / 'seed-report.json').is_file():
        say(f'fork: {BUILD} already has a seed-report.json'); return 1
    if a.volume == src or subprocess.run(['docker', 'volume', 'inspect', a.volume], capture_output=True, env=ENV).returncode == 0:
        say(f'fork: the volume {a.volume} exists (or is the base\'s): name a new one'); return 1
    problems = seed_identity_problems(a, base, src)
    seed = base / 'shaders' / VERSION / 'seed.vkpack'
    if sha256(seed) != (rep.get('seed') or {}).get('sha256'):
        problems.append(f'{seed} is not the seed its report names ({str((rep.get("seed") or {}).get("sha256"))[:12]}...)')
    r = subprocess.run(docker_args(f'{run_name(a)}-fkchk', [(src, '/from', True)], {}, IMAGE, ['sh', '-c',
                       f'test -d /from/seed/{VERSION} && test -f /from/seed/.ssa-done && ! ls /from/journal/*/journal.json >/dev/null 2>&1']),
                       capture_output=True, env=ENV)
    if r.returncode:
        problems.append(f'the volume {src} has no finished seed (.ssa-done) or keeps a fill journal (a fill in progress or not rolled back)')
    if problems:
        for t in problems:
            say(f'fork refused: {t}')
        return 1
    if a.dry_run:
        say(f'fork: would copy {src} -> {a.volume} and {base} -> {BUILD} (dry run)'); return 0
    t0 = time.monotonic()
    r = subprocess.run(['docker', 'volume', 'create', a.volume], capture_output=True, text=True, env=ENV)
    if r.returncode:
        say(f'docker volume create {a.volume}: {r.stderr.strip()}'); return 1
    sums = f'{TREE_SUM.format("/from")}; {TREE_SUM.format("/to")}'
    code, tail = run_container(a, f'{run_name(a)}-fork', [(src, '/from', True), (a.volume, '/to', False)], {}, IMAGE,
                               ['sh', '-c', f'cp -a /from/. /to/ && {sums}'], stage='fork')
    got = [l.split()[0] for l in tail if re.fullmatch(r'[0-9a-f]{64}\s+-', l.strip())]
    if code or len(got) != 2 or got[0] != got[1]:
        subprocess.run(['docker', 'volume', 'rm', '-f', a.volume], capture_output=True, env=ENV)
        say(f'fork: copying {src} to {a.volume} failed (exit {code}, file lists {got}); the new volume removed'); return 1
    for rel in FORK_FILES + tuple(f.name for f in base.glob('fill-fill*.json')):
        if (base / rel).is_file():
            (BUILD / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(base / rel, BUILD / rel)
    rep.update(build=str(BUILD), volume=a.volume, forked_from=dict(build=str(base), volume=src, seed_sha256=rep['seed']['sha256'],
                                                                  files=got[0], time=time.strftime('%Y-%m-%d %H:%M:%S')))
    rep['seed']['path'] = str(BUILD / 'shaders' / VERSION / 'seed.vkpack')
    (BUILD / 'seed-report.json').write_text(json.dumps(rep, indent=1))
    log_event('fork', dict(rep['forked_from'], seconds=round(time.monotonic() - t0)))
    say(f'fork: {src} -> {a.volume}, {base} -> {BUILD} (seed {rep["seed"]["sha256"][:16]}..., file list {got[0][:12]}... on both) '
        f'in {time.monotonic() - t0:.0f} s')
    return 0


def fill_step(a, name, cmd, mounts=()):
    """one of mkw_seed_in_container.py's fill-* commands on the volume -> (exit code, its last stdout line)"""
    r = subprocess.run(docker_args(f'{run_name(a)}-{name}', [vol(a), (HERE, '/mkw', True), *mounts], {}, IMAGE,
                                   ['python3', '/mkw/mkw_seed_in_container.py', *cmd]),
                       capture_output=True, text=True, errors='replace', env=ENV)
    lines = r.stdout.strip().splitlines()
    return r.returncode, (lines[-1] if lines else '') + ('' if not r.returncode else ' ' + short(r.stderr))


def fill(a, req_dir):
    """E3 (P2-spill.md 5.3.5): the device's shader requests into the volume's seed, through the plan in fill mode (a P key
    is left to the translator's fallback: this path has no private-array pass), validated, SSA, gated, recorded and packed
    -> 0, or 1 when a step failed. Refused unless the volume, translator, plan and barrier exit are the ones
    <build>/seed-report.json records (seed_identity_problems). Before translating, the keys it touches are journaled on the volume (fill-begin);
    a failure after that rolls the volume's seed back to what it was (fill-rollback: nothing of this fill stays to be
    packed later), success packs it and drops the journal. The new variants are added to --fill-variants only once
    packed. The result, whatever happened (not with --dry-run): <build>/fill-<tag>.json and fill-last.json (seed_sha256
    set when the seed was packed again, rolled_back when it was undone)."""
    reqs, refused = fill_requests(req_dir)
    tag = 'fill' + time.strftime('%Y%m%d-%H%M%S')   # a fresh tag: an earlier fill's claims and reports stay on the volume
    say(f'fill {tag}: {len(reqs)} requests from {req_dir}, {len(refused)} refused')
    for r in refused[:20]:
        print('  refused', r)
    res = dict(tag=tag, time=time.strftime('%Y-%m-%d %H:%M:%S'), volume=a.volume, requests=len(reqs), refused=refused, code=None,
               translated=[], failed={}, invalid=[], shadowed=[], gated=[], in_seed=[], variants_added=[], seed_sha256=None,
               smem_plan=None, rolled_back=None)

    def finish(code, last=True):
        res['code'] = code
        for f in (BUILD / f'fill-{tag}.json', *([BUILD / 'fill-last.json'] if last else [])):
            f.write_text(json.dumps(res, indent=1))
        return code

    def undo(why):   # after fill-begin: the volume's seed as it was, then the failure recorded
        code, last = fill_step(a, 'frb', ['fill-rollback', tag])
        res['rolled_back'] = json.loads(last) if code == 0 else f'FAILED: {last}'
        say(f'fill {tag}: {why}; ' + (f'the seed on {a.volume} rolled back ({last})' if code == 0 else
                                      f'ROLLBACK FAILED ({last}): the volume keeps modules that were not gated; build the seed again'))
        return finish(1)
    if a.dry_run:
        say(f'fill: would translate {len(reqs)} requests into {a.volume}:{VSEED} (dry run)'); return 0
    if not reqs:
        return finish(0)
    problems = seed_identity_problems(a)
    if problems:
        res['refused_fill'] = problems
        for p in problems:
            say(f'fill refused: {p}')
        return finish(1)
    r = subprocess.run(docker_args(f'{run_name(a)}-fcheck', [vol(a)], {}, IMAGE,
                                   ['sh', '-c', f'test -d {VSEED} && test -f /work/seed/.ssa-done']), capture_output=True, env=ENV)
    if r.returncode:
        say(f'fill: the volume {a.volume} has no finished seed ({VSEED}, /work/seed/.ssa-done): build it first (--all)')
        return finish(1)
    pdir = BUILD / 'plan-fill'
    write_plan(pdir, tag, reqs, 1, dict(source=str(req_dir), smem_mode='fill'))
    code, last = fill_step(a, 'fbg', ['fill-begin', tag], [(pdir, '/in/plan', True)])
    if code:
        say(f'fill-begin failed: {last}'); return finish(1)
    if translate(a, pdir, tag, fresh=False, containers=1, env=dict(TOTK_SMEM_MODE='fill')):
        return undo('translation failed')
    tr = json.loads((BUILD / f'{tag}-translate.json').read_text())
    res.update(translated=tr['done'], failed=tr['errors'], smem_plan=tr.get('smem_plan'))
    stage_of = {rq['variant']: rq['stage'] for rq in reqs}
    if tr['done']:
        (pdir / 'modules.txt').write_bytes(''.join(f'{v}.spv\n' for v in tr['done']).encode())
        failed = check(a, 'modules.txt', pdir, tag=tag)
        # the barrier exit on the new spilled barrier kernels: refused / unverified ones stay (the runtime skips their
        # dispatches, red); recorded here and in seed-report.json so that they show before the phone does
        res['barrier_exit'] = bexit_result(BUILD / f'{tag}-bexit.json')
        if failed:
            return undo('spirv-val / SSA / barrier exit failed')
        code, last = fill_step(a, 'ff', ['fill-finish', '/in/plan/modules.txt'], [(pdir, '/in/plan', True)])
        if code:
            return undo(f'fill-finish failed: {last}')
        fin = json.loads(last)
        res.update(invalid=sorted(v for v, f in fin.items() if f['status'] == 'invalid'),
                   shadowed=sorted(v for v, f in fin.items() if f['status'] == 'shadowed'))
        listed = sorted(v for v, f in fin.items() if f['status'] == 'listed')
        if listed:
            (pdir / 'gate-list.txt').write_bytes(''.join(f'{v}.spv\n' for v in listed).encode())
            code = gate(a, only='/in/plan/gate-list.txt', tag=tag, mode='fill', aside=f'/work/seed/oversize-{tag}',
                        mounts_extra=[(pdir, '/in/plan', True)])
            gj = json.loads((BUILD / f'{tag}-gate.json').read_text())
            res['gated'] = sorted(o['variant'] for o in gj.get('oversize') or [])
            res['gate'] = dict(code=code, check_failed=gj.get('check_failed'), plan_mismatch=(gj.get('plan') or {}).get('mismatch'))
            failing = set(gj.get('check_failed') or {}) | {m.split(':', 1)[0] for m in (gj.get('plan') or {}).get('mismatch') or []}
            if code == 5 and failing <= set(res['gated']):   # only modules the gate set aside failed (e.g. not spilled, 48 KB)
                code = 4
            if code not in (0, 4):   # 4: modules over 32 KB, set aside (not packed); anything else stops the fill
                return undo(f'the gate failed (exit {code}, {GATE_CODES.get(code, "?")})')
        res['in_seed'] = [v for v in listed if v not in set(res['gated'])]
    rows = [(v, stage_of.get(v, '?'), fin[v]['deps'], fin[v]['sha1']) for v in res['in_seed']]
    if res['in_seed']:   # the seed on the volume has new modules (the others left it as it was): pack it again
        finish(None, last=False)   # first: seed-report.json lists the fills
        if pack(a, export=False):
            return undo('the pack failed (seed.vkpack may be partly written: pack again after the rollback)')
        res['seed_sha256'] = sha256(BUILD / 'shaders' / VERSION / 'seed.vkpack')
        res['variants_added'] = [r[0] for r in add_variants(a.fill_variants, rows)]   # only what was packed
    code, last = fill_step(a, 'fcm', ['fill-commit', tag])
    if code:
        say(f'fill-commit: {last} (the journal stays on the volume)')
    bx = res.get('barrier_exit') or {}
    say(f'fill {tag}: {len(res["translated"])} translated, {sum(len(v) for v in res["failed"].values())} failed; '
        f'{len(res["in_seed"])} in the seed, {len(res["shadowed"])} covered by an earlier row, {len(res["invalid"])} invalid, '
        f'{len(res["gated"])} over {SMEM_LIMIT} B set aside (not packed); {len(res["variants_added"])} rows added to {a.fill_variants}; '
        f'barrier exit: {bx.get("summary") or "nothing to do"}')
    for v in res['gated']:
        print('  over 32 KB, not packed:', v)
    for k in ('refused', 'unverified'):
        for v in bx.get(k) or []:
            print(f'  spilled barrier kernel {k} by the barrier exit (the runtime skips its dispatches): {v} {bx["reasons"].get(v, "")[:160]}')
    return finish(0)


# ---------------------------------------------------------------- --all

def mesh_cmd(a, *extra):
    cmd = [sys.executable, '-B', str(HERE / 'mkw_mesh.py'), '--volume', a.volume, *extra]
    if a.dry_run:
        cmd.append('--dry-run')
    if a.sample:
        cmd += ['--sample', str(a.sample)]
    if a.jobs:
        cmd += ['--jobs', str(a.jobs)]
    return cmd


def run_all(a):
    t0 = time.monotonic()
    if a.split or not split_ok():
        if split(a):
            return 1
    else:
        say(f'split: reusing {SPLIT} (--split to make it again)')
    if plan(a):
        return 1
    # the mesh kernels beside the main translation: translate + validate + wrap on the PC's folder (a few dozen files)
    menv = dict(ENV, MKW_SEED_BUILD=str(BUILD), MKW_MESH_BUILD=str(MESH_BUILD))
    mesh_log = open(BUILD / 'logs' / 'mesh.log', 'a', encoding='utf-8')
    mesh = None if a.dry_run else subprocess.Popen(mesh_cmd(a, '--wrap'), stdout=mesh_log, stderr=subprocess.STDOUT, env=menv)
    if translate(a, BUILD / 'plan', 'main', fresh=not a.resume):
        return 1
    if check(a):
        return 1
    if a.variants and variants(a, a.variants):
        say('variants: not complete (see variants.json); the seed goes on without them')
    if mesh:
        mesh.wait(); mesh_log.close()
        if mesh.returncode:
            say(f'mkw_mesh.py --wrap failed ({mesh.returncode}); see {BUILD / "logs" / "mesh.log"}'); return 1
    r = subprocess.run(mesh_cmd(a, '--install'), env=menv)
    if r.returncode:
        return 1
    if gate(a, keep=a.gate_keep):
        say('gate: not clean (see seed-gate.json)'); return 1
    if pack(a, export=True):
        return 1
    if not a.dry_run:
        log_event('all', dict(seconds=round(time.monotonic() - t0)))
    say(f'all in {time.monotonic() - t0:.0f} s')
    return 0


def positive(text):
    n = int(text)
    if n < 1:
        raise argparse.ArgumentTypeError('must be 1 or more')
    return n


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for s in ('split', 'plan', 'translate', 'check', 'gate', 'pack', 'export', 'all'):
        ap.add_argument(f'--{s}', action='store_true')
    ap.add_argument('--variants', metavar='TSV')
    ap.add_argument('--fill', metavar='DIR', help='E3: the device shader requests in DIR into the seed on the volume (fill_shaders_ohos.py)')
    ap.add_argument('--fill-variants', metavar='TSV', default=str(FILL_VARIANTS), help='E3 adds the new variants here (default %(default)s)')
    ap.add_argument('--fork', metavar='BUILD', help='copy the seed of BUILD (its volume and pack) to --volume and MKW_SEED_BUILD first, '
                                                    'for E3 to fill the copy (BUILD stays as it was)')
    ap.add_argument('--sample', type=int, default=0)
    ap.add_argument('--volume', help='the Docker volume (default MKW_SEED_VOLUME, else for --fill the one <build>/seed-report.json '
                                     'names, else mkw-seed-work)')
    ap.add_argument('--keep-work', action='store_true', default=True)
    ap.add_argument('--clean', action='store_true', help='remove the volume at the end')
    ap.add_argument('--resume', action='store_true', help='S3 on the existing volume: retry the chunks without a report')
    ap.add_argument('--gate-keep', action='store_true', help='S8 lists the oversize modules but leaves them in the seed')
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--containers', type=positive, default=os.environ.get('MKW_SEED_CONTAINERS') and int(os.environ['MKW_SEED_CONTAINERS']))
    ap.add_argument('--services', type=positive, default=os.environ.get('MKW_SEED_SERVICES') and int(os.environ['MKW_SEED_SERVICES']))
    ap.add_argument('--jobs', type=positive, default=os.environ.get('MKW_SEED_JOBS') and int(os.environ['MKW_SEED_JOBS']))
    ap.add_argument('--split-jobs', type=positive, default=os.environ.get('MKW_SEED_SPLIT_JOBS') and int(os.environ['MKW_SEED_SPLIT_JOBS']))
    a = ap.parse_args(argv)
    if a.fork and not a.volume:
        sys.exit('--fork needs --volume (a new volume for the copy)')
    if not a.volume:   # E3 fills the seed <build> was packed from, on its own volume (seed_identity_problems checks it again)
        a.volume = os.environ.get('MKW_SEED_VOLUME') or (a.fill and report_volume()) or 'mkw-seed-work'
    global DRY
    DRY = a.dry_run
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, 'reconfigure'):
            stream.reconfigure(errors='replace')
    BUILD.mkdir(parents=True, exist_ok=True); (BUILD / 'logs').mkdir(exist_ok=True)
    if not a.volume.startswith('mkw-seed-'):
        sys.exit('the volume name must start with mkw-seed- (the cleanup only touches that prefix)')
    try:
        if a.all:
            return run_all(a)
        if a.split and split(a):
            return 1
        if a.plan and plan(a):
            return 1
        if a.translate and translate(a, BUILD / 'plan', 'main', fresh=not a.resume):
            return 1
        if a.check and check(a):
            return 1
        if a.variants and variants(a, a.variants):
            return 1
        if a.gate and gate(a, keep=a.gate_keep):
            return 1
        if (a.pack or a.export) and pack(a, export=a.export):
            return 1
        if a.fork and fork(a, a.fork):
            return 1
        if a.fill and fill(a, a.fill):
            return 1
        return 0
    finally:
        if not a.dry_run:
            cleanup(a, a.clean)


if __name__ == '__main__':
    sys.exit(main())
