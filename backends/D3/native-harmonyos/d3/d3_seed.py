#!/usr/bin/env python3
"""Diablo III: Eternal Collection 2.7.7 (v1441792, Switch 1 NVN1):
Extract all shaders directly from prepared/d3/romfs/romfs.bin (using nxnative's d3cpk.py),
emit NVN1 shader request JSONs (depth_minus_w=False), translate via totk_xlate + spirv-cross
in Docker (TOTK_XLATE_SB_ALIGN=256, TOTK_XLATE_DRAW_PARAMS=1, TOTK_VK_DEPS=queried),
validate with spirv-val, optimize with spirv-opt, and pack into seed.vkpack + sb-align.txt.
"""
import argparse
import concurrent.futures as cf
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1]
PREP = PORT / 'prepared' / 'd3'
ROMFS = PREP / 'romfs'
BUILD = PREP / 'seed-build'
XLATE = PORT / 'artifacts' / 'xlate-ohos' / 'totk_xlate'
SPIRV_CROSS = BUILD / 'spirv-cross' / 'spirv-cross'
TOTK_ANDROID = Path(os.environ.get('TOTK_UPSTREAM', str(Path(__file__).resolve().parents[3] / 'totk-android')))
NXNATIVE = Path(os.environ.get('NXNATIVE', str(Path(__file__).resolve().parents[3] / 'nxnative')))

sys.path.insert(0, str(NXNATIVE / 'dm' / 'gfx' / 'tools'))
sys.path.insert(0, str(TOTK_ANDROID / 'games' / 'totk' / 'scripts'))
import d3cpk  # noqa: E402
import prepare_shader_seed as pss  # noqa: E402

CTL_MAGIC = struct.pack('<I', 0x98761234)
STAGE_MAP = {0: 'vs', 1: 'ps', 2: 'gs', 3: 'tcs', 4: 'tes', 5: 'cs'}
ANSWERS = dict(attr={}, fout={}, img={}, tex={})
SUFFIX = pss.suffix(ANSWERS)
VERSION = 'd31441792'


def ctl_key_len(ctl: bytes) -> int:
    n = struct.unpack_from('<I', ctl, 0x20)[0]
    return n if 0x7CC <= n < 0x880 else 0x880


def scan_range(args):
    romfs_bin, rel, file_off, start, end = args
    found = {}
    with open(romfs_bin, 'rb') as f:
        f.seek(file_off + start)
        data = f.read(end - start + d3cpk.SPAN)
    for p, _, x in d3cpk.streams(data, 0, end - start, start):
        for m in re.finditer(re.escape(CTL_MAGIC), x):
            c = m.start()
            if c + 0x718 > len(x):
                continue
            n = struct.unpack_from('<I', x, c + 0x20)[0]
            k = struct.unpack_from('<I', x, c + 0x704)[0]
            if not (0x760 <= n <= 0x880) or k == 0 or c + n + k > len(x):
                continue
            st_num = struct.unpack_from('<I', x, c + 0x714)[0]
            stage = STAGE_MAP.get(st_num)
            if not stage:
                continue
            ctl = x[c:c + n]
            code = x[c + n:c + n + k]
            key = hashlib.sha256(ctl[:ctl_key_len(ctl)] + code).hexdigest()
            if key not in found:
                c1, length = struct.unpack_from('<II', ctl, 0x700)
                if length != k or c1 > length or (stage != 'cs' and 0x30 > length):
                    continue
                rq = dict(
                    variant=f'{key}-{SUFFIX}',
                    stage=stage,
                    depth_minus_w=False,  # Diablo III sets nvnDeviceSetDepthMode(ZERO_TO_ONE) at boot
                    early_fragment_tests=(stage == 'ps' and len(ctl) == 0x880 and bool(ctl[0x718])),
                    c1=code[c1:length].hex(),
                    code_hex=code[0 if stage == 'cs' else 0x30:length].hex(),
                    **ANSWERS,
                )
                if stage == 'cs':
                    rq['local'] = list(struct.unpack_from('<III', ctl, 0x748))
                found[key] = (stage, f'{rel}@{start + p:#x}+0x{c:x}', rq)
    return found


def extract_requests():
    t0 = time.monotonic()
    idx = json.loads((ROMFS / 'index.json').read_text(encoding='utf-8'))
    romfs_bin = ROMFS / 'romfs.bin'
    cpks = []
    with romfs_bin.open('rb') as f:
        for e in idx['files']:
            if not e['path'].lower().endswith('.cpk'):
                continue
            f.seek(e['offset'])
            head = f.read(8)
            if d3cpk.is_d3cpk(head):
                cpks.append((e['path'], e['offset'], e['size']))
    print(f'Found {len(cpks)} Diablo III CPK archives ({sum(s for *_, s in cpks) / 1e9:.2f} GB)', flush=True)
    step = 64 * 1024 * 1024  # 64 MiB chunks
    jobs = []
    for rel, foff, fsz in cpks:
        for a in range(0, fsz, step):
            jobs.append((str(romfs_bin), rel, foff, a, min(a + step, fsz)))

    all_shaders = {}
    workers = max(2, min(os.cpu_count() or 4, 8))
    print(f'Scanning {len(jobs)} chunks across {workers} worker processes...', flush=True)
    with cf.ProcessPoolExecutor(max_workers=workers) as ex:
        for part in ex.map(scan_range, jobs):
            for k, v in part.items():
                if k not in all_shaders:
                    all_shaders[k] = v

    counts = {}
    for st, _, _ in all_shaders.values():
        counts[st] = counts.get(st, 0) + 1
    print(f'Extracted {len(all_shaders)} unique shaders in {time.monotonic() - t0:.1f}s: {counts}', flush=True)

    req_dir = BUILD / 'requests'
    if req_dir.exists():
        shutil.rmtree(req_dir)
    req_dir.mkdir(parents=True)
    for k, (st, src, rq) in sorted(all_shaders.items()):
        (req_dir / f'{rq["variant"]}.json').write_text(json.dumps(rq), encoding='utf-8')
    (BUILD / 'inventory.json').write_text(
        json.dumps(dict(total=len(all_shaders), by_stage=counts, depth_minus_w=False), indent=2) + '\n',
        encoding='utf-8',
    )
    return len(all_shaders)


def translate_and_pack():
    docker_bin = r'C:\Program Files\Docker\Docker\resources\bin\docker.exe'
    if not Path(docker_bin).exists():
        docker_bin = 'docker'
    assert XLATE.exists(), f'Missing {XLATE}'
    assert SPIRV_CROSS.exists(), f'Missing {SPIRV_CROSS}'

    inner_sh = r'''
set -eu
mkdir -p /build/seed/__VERSION__ /build/out_xlate /build/shaders/__VERSION__
echo "=== [1/4] Translating shaders with totk_xlate (4 parallel shards) ==="
python3 - <<'PY'
import concurrent.futures as cf, json, os, shutil, subprocess, sys
from pathlib import Path
req_dir = Path('/build/requests')
reqs = sorted(req_dir.glob('*.json'))
shards = 4
shard_dirs = []
for i in range(shards):
    sd = Path(f'/tmp/shard_{i}')
    sd.mkdir(parents=True, exist_ok=True)
    shard_dirs.append(sd)
for idx, p in enumerate(reqs):
    shutil.copy2(p, shard_dirs[idx % shards] / p.name)

def run_shard(i):
    out_i = Path(f'/tmp/out_{i}')
    seed_i = Path(f'/tmp/seed_{i}')
    seed_i.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([
        sys.executable, '/repo/native-harmonyos/tools/fill_xlate_nvn1_in_container.py',
        str(shard_dirs[i]), str(seed_i), str(out_i),
        '/xlate/totk_xlate', '/build/spirv-cross/spirv-cross'
    ], capture_output=True, text=True)
    print(f'[shard {i}] rc={r.returncode}\n' + r.stdout.strip(), flush=True)
    if r.stderr.strip(): print(r.stderr.strip(), file=sys.stderr, flush=True)
    if r.returncode != 0: raise RuntimeError(f'shard {i} failed')
    return seed_i

with cf.ThreadPoolExecutor(max_workers=shards) as ex:
    sdirs = list(ex.map(run_shard, range(shards)))

dst = Path('/build/seed/__VERSION__')
for sd in sdirs:
    for f in sd.iterdir():
        shutil.copy2(f, dst / f.name)
print('Merged translated shaders:', len(list(dst.glob('*.spv'))), flush=True)
PY

echo "=== [2/4] Validating SPIR-V with spirv-val ==="
mkdir -p /build/invalid___VERSION__
python3 - <<'PY'
import concurrent.futures as cf, shutil, subprocess
from pathlib import Path
dst = Path('/build/seed/__VERSION__')
spvs = sorted(dst.glob('*.spv'))
def val(p):
    r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(p)], capture_output=True, text=True)
    return p, r.returncode, r.stderr.strip()
bad = []
with cf.ThreadPoolExecutor(max_workers=8) as ex:
    for p, rc, err in ex.map(val, spvs):
        if rc != 0:
            bad.append((p.name, err))
            shutil.move(str(p), f'/build/invalid___VERSION__/{p.name}')
            vk = p.with_suffix('.vk')
            if vk.exists(): shutil.move(str(vk), f'/build/invalid___VERSION__/{vk.name}')
print(f'spirv-val: {len(spvs) - len(bad)}/{len(spvs)} valid, {len(bad)} invalid', flush=True)
for name, err in bad[:10]:
    print('  INVALID:', name, err[:160])
PY

echo "=== [3/4] Running spirv-opt SSA pass ==="
python3 - <<'PY'
import concurrent.futures as cf, subprocess
from pathlib import Path
dst = Path('/build/seed/__VERSION__')
spvs = sorted(dst.glob('*.spv'))
def opt(p):
    tmp = p.with_suffix('.opt.spv')
    r = subprocess.run(['spirv-opt', '--target-env=vulkan1.1', '--ssa-rewrite', str(p), '-o', str(tmp)], capture_output=True)
    if r.returncode == 0 and tmp.exists():
        tmp.replace(p)
        return 1
    tmp.unlink(missing_ok=True)
    return 0
with cf.ThreadPoolExecutor(max_workers=8) as ex:
    ok = sum(ex.map(opt, spvs))
print(f'spirv-opt SSA: {ok}/{len(spvs)} optimized', flush=True)
PY

echo "=== [4/4] Packing seed.vkpack ==="
python3 - <<'PY'
import shutil, sys
from pathlib import Path
sys.path.insert(0, '/android/games/totk/scripts')
from pack_shader_seed import pack_seed
src = Path('/build/seed/__VERSION__')
out = Path('/build/shaders/__VERSION__')
if out.exists(): shutil.rmtree(out)
shutil.copytree(src, out)
res = pack_seed(out)
(out / 'sb-align.txt').write_text('256\n')
print('PACKED SEED:', res, flush=True)
PY
ls -lh /build/shaders/__VERSION__/seed.vkpack /build/shaders/__VERSION__/sb-align.txt
'''.replace('__VERSION__', VERSION)

    cmd = [
        docker_bin, 'run', '--rm',
        '-e', 'TOTK_XLATE_SB_ALIGN=256',
        '-e', 'TOTK_XLATE_DRAW_PARAMS=1',
        '-e', 'TOTK_VK_DEPS=queried',
        '-v', f'{TOTK_ANDROID}:/android:ro',
        '-v', f'{PORT}:/repo:ro',
        '-v', f'{XLATE.parent}:/xlate:ro',
        '-v', f'{BUILD}:/build',
        'nativegames-tools:1',
        'sh', '-c', inner_sh
    ]
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit(f'translate_and_pack failed with rc={r.returncode}')


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--extract-only', action='store_true')
    ap.add_argument('--pack-only', action='store_true')
    args = ap.parse_args()
    if not args.pack_only:
        extract_requests()
    if not args.extract_only:
        translate_and_pack()
