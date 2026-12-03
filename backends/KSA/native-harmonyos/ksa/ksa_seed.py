"""Kirby Star Allies 4.0.0's (Switch 1, NVN1, title 01007E3006DDA000, v327680) full shader seed for the HarmonyOS port,
translated on the PC for the default bind state. The stages follow mkw/mkw_seed.py (git 87c62fe; a Docker probe before each
stage, a queue of chunks on a named volume, workers that pull chunks, parallel spirv-val, the SSA pass, variants, the pack
and an offline check) with Z-A's NVN1 keys and requests (the LZA project's native-harmonyos/za/za_seed.py: the reference's
prepare_shader_seed.bnsh_shaders, request()) and Z-A's NVN1 tools/fill_xlate_in_container.py (here
tools/fill_xlate_nvn1_in_container.py). The NVN2-only stages of MKW (bindless pools, the shared-memory plan and gate, the
mesh kernels, the barrier exit, the spill) do not apply: Kirby's 71 compute shaders declare no shared memory. The runtime
looks for android/shaders/ksa327680/seed.vkpack and the loose sb-align.txt beside it (totk_napi.c GAME_DIR).

  S1/S2 --plan    the inventory, without extracting the RomFS: prepared/ksa/romfs/romfs.bin read through index.json (offset /
                  size rows, in name order, cut into runs as tools/seed_in_container.py inventory does) by host processes at
                  BELOW_NORMAL priority. HAL's .cmp files are a 4-byte size and an LZ4 frame (nxnative dm/gfx/tools/
                  shader_split.py:2569-2589, 3047: unsized); SARC members are scanned in turn and every BNSH in a blob is read
                  by prepare_shader_seed.bnsh_shaders (shader_split.py:2741-2767 scan_blob); main's image (the update ExeFS,
                  its three embedded BNSH) too (shader_split.py:3116). The key is the runtime's (vk_shader.c ctl_key_len:
                  sha256(control[0:ctl_key_len] + code[0:control+0x704])). Hard gates: the set of key[:16] equals nxnative's
                  dm/games/01007E3006DDA000/shader_map.tsv dm_ctl_sha16 (31,984: 11,420 vertex, 20,493 pixel, 71 compute),
                  every key's stage agrees, the compute thread groups equal shader_facts.tsv, no 16-hex prefix is shared by
                  two keys, no BNSH or container is unreadable. Then one default request per key (za_seed.py request,
                  depth_minus_w from KSA_DEPTH_MINUS_W, default 1: GL depth, unverified on the device), cut into chunks
                  -> <build>/inventory/{inventory.json, keys.tsv}, <build>/plan/{plan.json, chunk-NNNN.jsonl}
  S3 --translate  a fresh volume (ksa-seed-work); <containers> python:3.14 containers (ksa-seed-<run>-wNN, nice 10, --memory)
                  each take chunks in turn and run tools/fill_xlate_nvn1_in_container.py on <services> shards, one
                  translator each (artifacts/xlate-ohos/totk_xlate, Z-A's a728ad55 build), into /work/seed/ksa327680 on the
                  volume, with XLATE_ENV -> <build>/main-translate.json, failures.json
  S4 --check      spirv-val in parallel (mkw/spirv_val_par.sh; invalid modules to invalid-ksa327680), then the SSA pass
                  (tools/spirv_opt_seed.sh; originals to pre-opt-ksa327680), then the audits on the volume
                  (ksa_seed_in_container.py audit: the capability census against the Maleoon profile, VS Layer /
                  ViewportIndex, VS storage writes, binding kinds, 'Vector access is out of bounds' from spirv-val's log)
                  -> <build>/check.json, audit.json, spirv-val.txt, spirv-opt.txt; /work/seed/.ssa-done
  S6 --gbuffer    the G-buffer variants (nxnative README.md:27-28: 687 pixel shaders write the RGBA8Uint material bits at
                  colour 2): every pixel shader whose default .vv row lists fout:2 among 3 or more colour outputs gets the
                  answers {"fout":{"2":"uint"}} -> ksa/ksa327680-variants.tsv (variant <key>-<suffix of those answers>)
  S6b --attrint   integer vertex-input variants: every vertex shader whose default module uses input 2's bits as an integer
                  (skinned models' bone indices) gets attr:2=uint, with input 6 too under /gfx/Common/Hero/ also
                  attr:2=uint;attr:6=uint, input 15 attr:15=uint (read from the packed seed) -> ksa/ksa327680-variants.tsv
     --variants TSV  the listed variants through the same workers (one chunk), spirv-val and SSA on them, then the runtime's
                  choice checked offline: deps_match over the key's .vv rows picks the variant for its answers and the
                  default for none -> <build>/variants.json
  S9 --pack [--export]  the reference's pack_shader_seed.py from the volume -> <build>/shaders/ksa327680/{seed.vkpack,
                  sb-align.txt}, <build>/seed-report.json; --export also <build>/loose-ksa327680.tar (the volume's seed
                  folders, for later fill rounds: --restore puts them back on a fresh volume)
  E3 --fill DIR   the device's shader requests (shader-requests/<variant>.json) into the volume's seed: journaled
                  (fill-begin), translated by the same workers, spirv-val and SSA on the new modules, their rows checked
                  (fill-finish), packed, the new rows added to --fill-variants; any failure rolls the volume back. Refused
                  unless the volume, translator and XLATE_ENV are the ones <build>/seed-report.json records, and for a
                  request whose depth_minus_w is not the seed's (then the whole seed must be translated again)

Heavy stages wait first while KSA_YIELD_FILE exists (native-harmonyos/local.ohos.ps1: another project on this PC is
benchmarking; ksa/heavy_gate.ps1), and look again before each later stage.

Parallelism (never fixed; the user's rule): before each stage a throwaway container reports Docker's CPUs, MemAvailable and
load, docker stats the CPU of the containers that are not ours, and the PC reports its own load (a native Windows workload
Docker cannot see). busy = max(ceil(load1), others' CPU% / 100, ceil(cpus * PC load)); free = max(4, cpus - busy); budget =
MemAvailable - 2048 MiB; translators T = max(4, min(free, budget // 300)); containers = max(1, T // 4) with 4 translators
each; spirv-val / SSA / audit processes = max(2, min(free, budget // 200)). The inventory's processes from the PC: clamp(32 *
(1 - load), 4, 12), at most 2 per free GiB. --containers / --services / --jobs / --read-jobs (or KSA_SEED_CONTAINERS /
_SERVICES / _JOBS / _READ_JOBS) replace the probe.

usage (from the project root, Python 3.12 of PATH with lz4 in the user site; -B: nothing may write __pycache__ into
the totk-android checkout or nxnative):
  python -B native-harmonyos/ksa/ksa_seed.py --all [--clean]      (S1-S9 with the G-buffer variants and the export)
  python -B native-harmonyos/ksa/ksa_seed.py --plan | --translate | --check | --gbuffer | --variants TSV | --pack [--export]
  python -B native-harmonyos/ksa/ksa_seed.py --restore [--fill DIR]   (the exported tar back on the report's volume first)
  options: --sample N (N shaders of each stage: a trial), --volume NAME (default KSA_SEED_VOLUME, else the one
           <build>/seed-report.json names for --fill / --restore, else ksa-seed-work), --clean (remove the volume at the
           end), --resume (S3: keep the volume, retry the chunks without a report), --dry-run, --containers/--services/
           --jobs/--read-jobs N
  KSA_SEED_BUILD (default prepared/ksa/seed-build), KSA_XLATE (default artifacts/xlate-ohos/totk_xlate), KSA_SPIRV_CROSS,
  KSA_ROMFS (default prepared/ksa/romfs), KSA_MAIN (default prepared/ksa/update/exefs/main), NXNATIVE (default nxnative
  beside this project), KSA_VK_PROFILE (the device's Vulkan profile for the capability census; default
  artifacts/runs/vk-profile.json, skipped when missing), KSA_DEPTH_MINUS_W (1 GL depth, 0 near = 0), KSA_VARIANTS (the
  variants list S6 / --all rewrites and translates, and --fill adds to; default ksa/ksa327680-variants.tsv, the tracked
  one: a build that must leave the project as it is gives a copy, as NX2Harmony does).
Everything it writes is game-derived and stays under prepared/ and the Docker volume (ignored by git)."""
import sys
sys.dont_write_bytecode = True   # the imports below come from the totk-android checkout (read-only for this project)
import argparse, concurrent.futures as cf, hashlib, json, math, os, re, shutil, struct, subprocess, threading, time   # noqa: E402
from collections import Counter   # noqa: E402
from pathlib import Path   # noqa: E402

HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1]
MN = HERE.parent
sys.path.insert(0, str(MN))
from ohos_env import UPSTREAM, docker_path   # noqa: E402  (also loads local.ohos.ps1: KSA_YIELD_FILE)
sys.path.insert(0, str(UPSTREAM / 'games' / 'totk' / 'scripts'))
import prepare_shader_seed as pss   # noqa: E402  (bnsh_shaders, sarc, suffix)

VERSION = 'ksa327680'
TITLE = '01007E3006DDA000'
PREP = PORT / 'prepared' / 'ksa'
ROMFS = Path(os.environ['KSA_ROMFS']) if os.environ.get('KSA_ROMFS') else PREP / 'romfs'
MAIN_NSO = Path(os.environ['KSA_MAIN']) if os.environ.get('KSA_MAIN') else PREP / 'update' / 'exefs' / 'main'
NXNATIVE = Path(os.environ.get('NXNATIVE') or PORT.parent / 'nxnative')   # NX2Harmony sets it; else nxnative beside this project
PROFILE = NXNATIVE / 'dm' / 'games' / TITLE
BUILD = Path(os.environ['KSA_SEED_BUILD']).resolve() if os.environ.get('KSA_SEED_BUILD') else PREP / 'seed-build'
# Z-A's NVN1 translator (LZA artifacts/xlate-ohos, built 2026-11-09): TOTK's plus TOTK_XLATE_DRAW_PARAMS, both by environment
XLATE = Path(os.environ['KSA_XLATE']) if os.environ.get('KSA_XLATE') else PORT / 'artifacts' / 'xlate-ohos' / 'totk_xlate'
XLATE_SHA256 = 'a728ad55249644bce71dc1ae02fc22cf6c55246cdf7d4dc26ff21dea8b2dff9e'
SPIRV_CROSS = Path(os.environ['KSA_SPIRV_CROSS']) if os.environ.get('KSA_SPIRV_CROSS') else PREP / 'seed-build' / 'spirv-cross' / 'spirv-cross'
# the device's Vulkan profile (a vk-profile-<time>.json the Z-A port's device runs wrote); without one the census is skipped
VK_PROFILE = Path(os.environ.get('KSA_VK_PROFILE') or PORT / 'artifacts' / 'runs' / 'vk-profile.json')
# nvnDeviceSetDepthMode: the seed's depth_minus_w must be the game's (the variant suffix does not include it). GL (near -w)
# is the likely mode and nxnative's profile records none (docs review shaders.md 9); the device's requests tell (E3 refuses
# a request that disagrees: then the whole seed is translated again with KSA_DEPTH_MINUS_W=0)
DEPTH_MINUS_W = os.environ.get('KSA_DEPTH_MINUS_W', '1') != '0'
ANSWERS = dict(attr={}, fout={}, img={}, tex={})
SUFFIX = pss.suffix(ANSWERS)
# The G-buffer's material bits (nxnative README.md:27-28, docs/reference/shaders.md:797-803: mask 0b100): colour 2 RGBA8Uint
GBUF_ANSWERS = dict(attr={}, fout={'2': 'uint'}, img={}, tex={})
GBUF_SUFFIX = pss.suffix(GBUF_ANSWERS)
IMAGE, TOOLS = 'python:3.14', 'nativegames-tools:1'   # TOOLS: spirv-val, spirv-opt, glslangValidator
VSEED = f'/work/seed/{VERSION}'
CHUNK_UNITS = 8          # chunk sizes (not counts of anything running): 1/16 .. 1/96 of the work, see chunk_keys
SERVICE_MIB, TOOL_MIB, RESERVE_MIB, READER_MIB = 300, 200, 2048, 400
ENV = dict(os.environ, MSYS_NO_PATHCONV='1', PYTHONDONTWRITEBYTECODE='1')
FILL = 'fill_xlate_nvn1_in_container.py'
# Z-A's XLATE_ENV (za_seed.py:113): the seed's storage-buffer alignment (sb-align.txt), texture dependencies only the
# queried slots, the draw parameters (c0[0x644] base instance from BaseInstance). No pools, no shared-memory plan (NVN2 only)
XLATE_ENV = dict(TOTK_XLATE_SB_ALIGN='256', TOTK_VK_DEPS='queried', TOTK_XLATE_DRAW_PARAMS='1')
# the variants list: the tracked one, or a copy (KSA_VARIANTS) that --all / --gbuffer / --attrint / --fill rewrite instead
FILL_VARIANTS = Path(os.environ['KSA_VARIANTS']).resolve() if os.environ.get('KSA_VARIANTS') else HERE / f'{VERSION}-variants.tsv'
STAGE_OF = dict(vertex='vs', pixel='ps', compute='cs')
LZ4F = bytes.fromhex('04224d18')
ZSTD = bytes.fromhex('28b52ffd')
BNSH = b'BNSH\0\0\0\0'
NEST = 8


def say(*a):
    print(time.strftime('[%H:%M:%S]'), *a, flush=True)


def sha256(p):
    if not Path(p).is_file():
        return None
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 22), b''):
            h.update(b)
    return h.hexdigest()


def wait_heavy(what):
    """heavy_gate.ps1 Wait-HeavyGate: wait while the other project's flag (KSA_YIELD_FILE) exists"""
    flag = os.environ.get('KSA_YIELD_FILE')
    if not flag:
        return
    t0, said = time.monotonic(), False
    while Path(flag).exists():
        if not said:
            say(f'{what}: waiting, the other project is benchmarking ({flag} exists)'); said = True
        time.sleep(15)
    if said:
        say(f'{what}: going on after {time.monotonic() - t0:.0f} s')
        log_event('yield', dict(stage=what, seconds=round(time.monotonic() - t0)))


# ---------------------------------------------------------------- S1 inventory (host processes)

def below_normal():
    """this process at BELOW_NORMAL priority (Windows; the pool's processes inherit it)"""
    if os.name == 'nt':
        try:
            import ctypes
            k = ctypes.windll.kernel32
            k.SetPriorityClass(k.GetCurrentProcess(), 0x4000)
        except (OSError, AttributeError):
            pass


def unsized(raw, where, bad, st):
    """HAL's .cmp container (shader_split.py unsized): a 4-byte little-endian size, then an LZ4 frame -> the frame
    decompressed; bytes whose frame records another size are not such a container and stay as they are"""
    import lz4.frame
    n = struct.unpack_from('<I', raw)[0]
    try:
        info = lz4.frame.get_frame_info(raw[4:])
        if info.get('content_size') and info['content_size'] != n:
            st['lz4_other_size'] += 1
            return raw
        dec = lz4.frame.decompress(raw[4:])
    except Exception as e:   # noqa: BLE001 (lz4 raises RuntimeError and others)
        bad.append(f'{where}: the size-prefixed LZ4 frame did not open ({type(e).__name__}: {e})'); return None
    if len(dec) != n:
        bad.append(f'{where}: the size prefix says {n} bytes, the frame holds {len(dec)}'); return None
    st['cmp_bytes_out'] += n
    return dec


def scan_blob(d, label, out, bad, st, depth=0):
    """shader_split.py scan_blob, the parts Kirby's files use: SARC members in turn, then every BNSH in the blob
    (+0x1c its size, 'grsc' at +0x60) through prepare_shader_seed.bnsh_shaders (the runtime's key, stage, control, code)"""
    if depth > NEST:
        bad.append(f'{label}: archives nested more than {NEST} deep'); return
    if d[:4] == b'Yaz0':
        st['yaz0'] += 1   # none expected in Kirby (counted, not read: the gate shows what it would hold)
    if d[:4] == b'SARC':
        st['sarc'] += 1
        try:
            members = pss.sarc(d)
        except (ValueError, struct.error, UnicodeDecodeError) as e:
            bad.append(f'{label}: SARC not read ({e})'); return
        for nm, m in members.items():
            if m[4:8] in (LZ4F, ZSTD):
                st['sarc_member_prefixed'] += 1   # a .cmp inside a SARC: shader_split.py does not open it either
            scan_blob(m, f'{label}/{nm}', out, bad, st, depth + 1)
        return
    if d[:4] == b'BAHS':
        st['bahs'] += 1   # agl packages: none in Kirby's map (counted, not read)
    pos = d.find(BNSH)
    while pos >= 0:
        if pos + 0x20 <= len(d):
            size = struct.unpack_from('<I', d, pos + 0x1c)[0]
            if pos + size <= len(d) and d[pos + 0x60:pos + 0x64] == b'grsc':
                st['bnsh'] += 1
                try:
                    for key, stage, control, code in pss.bnsh_shaders(d[pos:pos + size]):
                        st['stage_entries'] += 1
                        if key not in out:
                            out[key] = (stage, control, code, f'{label}#BNSH@{pos:#x}')
                except (ValueError, struct.error) as e:
                    bad.append(f'{label}#BNSH@{pos:#x}: {e}')
            else:
                st['bnsh_magic_only'] += 1
        pos = d.find(BNSH, pos + 8)


def scan_rows(args):
    """one run of index.json rows (path, offset, size) of romfs.bin -> (shaders, stats, unreadable)"""
    below_normal()
    path, rows = args
    out, bad, st = {}, [], Counter()
    with open(path, 'rb') as f:
        for name, off, size in rows:
            f.seek(off); raw = f.read(size)
            st['files'] += 1; st['bytes_in'] += size
            where = '/' + name
            d = raw
            if raw[4:8] == LZ4F and raw[:4] != ZSTD:
                st['cmp'] += 1
                d = unsized(raw, where, bad, st)
                if d is None:
                    continue
            elif raw[4:8] == ZSTD and raw[:4] != ZSTD:
                st['zstd_prefixed'] += 1   # Kirby's .cmp are all LZ4 (review shaders.md 1): counted, not read
            if BNSH not in d and d[:4] != b'BAHS':
                continue
            st['files_with_bnsh'] += 1
            n0 = len(out)
            scan_blob(d, where, out, bad, st)
            st['files_with_shaders'] += len(out) > n0
    return out, st, bad


def nso_image(path):
    """an NSO's image (text, rodata, data at their memory offsets; LZ4 blocks), as nxnative dm/tools/nso.py loads it"""
    import lz4.block
    d = Path(path).read_bytes()
    if d[:4] != b'NSO0':
        sys.exit(f'{path}: not an NSO')
    flags = struct.unpack_from('<I', d, 0xc)[0]
    segs = [struct.unpack_from('<III', d, 0x10 + 0x10 * i) for i in range(3)]   # file offset, memory offset, size
    csz = struct.unpack_from('<3I', d, 0x60)
    img = bytearray(max(mo + sz for _, mo, sz in segs))
    for i, (fo, mo, sz) in enumerate(segs):
        raw = d[fo:fo + csz[i]]
        seg = lz4.block.decompress(raw, uncompressed_size=sz) if flags >> i & 1 else raw[:sz]
        if len(seg) != sz:
            sys.exit(f'{path}: segment {i} is {len(seg)} bytes, the header says {sz}')
        img[mo:mo + sz] = seg
    return bytes(img)


def runs_of(rows, procs):
    """seed_in_container.py inventory: rows in name order cut into runs of about total / (procs * 6) bytes"""
    total = sum(r[2] for r in rows)
    target = max(1, total // max(1, procs * 6))
    out, cur, size = [], [], 0
    for r in rows:
        cur.append(r); size += r[2]
        if size >= target:
            out.append(cur); cur, size = [], 0
    if cur:
        out.append(cur)
    return out


def oracle():
    """nxnative's tables: {sha16: stage}, {sha16: facts}"""
    smap, facts = {}, {}
    for line in (PROFILE / 'shader_map.tsv').read_text(encoding='utf-8', errors='replace').splitlines():
        f = line.split('\t')
        if len(f) == 5 and f[0].endswith('.bin') and len(f[3]) == 16:
            smap[f[3]] = STAGE_OF.get(f[2], f[2])
    for line in (PROFILE / 'shader_facts.tsv').read_text(encoding='utf-8', errors='replace').splitlines():
        if line and not line.startswith('#') and '\t' in line:
            k, v = line.split('\t', 1)
            facts[k] = json.loads(v)
    return smap, facts


def request(key, stage, control, code):
    """za_seed.py request() (the LZA project's native-harmonyos/za/za_seed.py:66-73), which writes what vk_shader.c
    request_miss writes for an NVN1 control: c1 and the code's end at +0x700 / +0x704, the graphics stages' code from +0x30,
    early fragment tests only from a 0x880 section's +0x718 (vk_earlyz.h), compute's thread group at +0x748. depth_minus_w
    is Kirby's (DEPTH_MINUS_W), not Z-A's near = 0."""
    c1, length = struct.unpack_from('<II', control, 0x700)
    rq = dict(variant=f'{key}-{SUFFIX}', stage=stage, depth_minus_w=DEPTH_MINUS_W,
              early_fragment_tests=stage == 'ps' and len(control) == 0x880 and bool(control[0x718]),
              c1=code[c1:length].hex(), code_hex=code[0 if stage == 'cs' else 0x30:length].hex(), **ANSWERS)
    if stage == 'cs':
        rq['local'] = list(struct.unpack_from('<III', control, 0x748))
    return rq


def read_jobs(a):
    if a.read_jobs:
        return a.read_jobs, None, None
    load, free = probe_host()
    j = max(4, min(12, round(32 * (1 - load / 100))))
    return max(1, min(j, int(free * 1024 // READER_MIB))), load, free


def inventory(a):
    """S1: every shader of the RomFS and main -> ({key: (stage, control, code, source)}, the inventory's record)"""
    t0 = time.monotonic()
    index = json.loads((ROMFS / 'index.json').read_text(encoding='utf-8'))
    if index.get('status') != 'pass':
        sys.exit(f'{ROMFS / "index.json"}: status {index.get("status")!r}, not pass')
    rows = sorted((r['path'], r['offset'], r['size']) for r in index['files'])
    j, load, free = read_jobs(a)
    runs = runs_of(rows, j)
    say(f'inventory: {len(rows)} files, {sum(r[2] for r in rows) / 2**30:.2f} GiB in {len(runs)} runs, {j} processes '
        f'(the PC at {load}% load, {free and round(free, 1)} GiB free)')
    log_event('inventory-start', dict(files=len(rows), runs=len(runs), procs=j, load=load, free_gib=free))
    below_normal()
    shaders, st, bad = {}, Counter(), []
    img = nso_image(MAIN_NSO)   # main first, as shader_split.py records it (its source column)
    mst = Counter()
    scan_blob(img, 'main', shaders, bad, mst)
    mout = dict(shaders)
    with cf.ProcessPoolExecutor(max_workers=j) as ex:
        for out, s, b in ex.map(scan_rows, [(str(ROMFS / 'romfs.bin'), r) for r in runs]):
            for k, v in out.items():   # runs in name order: the first source in name order wins
                shaders.setdefault(k, v)
            st.update(s); bad += b
    secs = time.monotonic() - t0
    smap, facts = oracle()
    ours16 = {}
    for k, (stage, *_rest) in shaders.items():
        ours16.setdefault(k[:16], []).append((k, stage))
    collide = sorted(p for p, v in ours16.items() if len(v) > 1)
    mine = {p: v[0][1] for p, v in ours16.items()}
    missing = sorted(set(smap) - set(mine))
    extra = sorted(set(mine) - set(smap))
    stage_diff = sorted(p for p in set(mine) & set(smap) if mine[p] != smap[p])
    by_stage = dict(sorted(Counter(v[0] for v in shaders.values()).items()))
    map_by_stage = dict(sorted(Counter(smap.values()).items()))
    cs = {k[:16]: list(struct.unpack_from('<III', v[1], 0x748)) for k, v in shaders.items() if v[0] == 'cs'}
    facts_diff = sorted(k for k in set(cs) | set(facts) if cs.get(k) != (facts.get(k) or {}).get('local'))
    shared = Counter((facts.get(k) or {}).get('shared') for k in cs)
    # transform feedback (Z-A vk_tf.inc): four u16 strides at +0x6dc, per buffer a count at +0x6e8+b, of vertex controls
    tf = sorted(k for k, v in shaders.items() if v[0] == 'vs' and (any(struct.unpack_from('<4H', v[1], 0x6dc)) or any(v[1][0x6e8:0x6ec])))
    ctl_len = Counter(f'{v[0]} {len(v[1]):#x}' for v in shaders.values())
    early = sum(1 for v in shaders.values() if v[0] == 'ps' and len(v[1]) == 0x880 and v[1][0x718])
    groups = Counter()
    for v in shaders.values():
        src = v[3]
        groups['main' if src.startswith('main') else src.split('/')[1]] += 1
    gates = dict(map_keys=len(smap), keys_16=len(mine), missing_from_inventory=len(missing), not_in_map=len(extra),
                 stage_differs=len(stage_diff), prefix_collisions=len(collide), compute_facts_differ=len(facts_diff),
                 unreadable=len(bad))
    passed = not (missing or extra or stage_diff or collide or facts_diff or bad) and by_stage == map_by_stage
    rec = dict(version=VERSION, title=TITLE, seconds=round(secs, 1), procs=j, runs=len(runs),
               romfs=dict(path=str(ROMFS / 'romfs.bin'), sha256=index.get('romfs_sha256'), files=len(rows),
                          bytes=sum(r[2] for r in rows)),
               main=dict(path=str(MAIN_NSO), sha256=sha256(MAIN_NSO), image_bytes=len(img), bnsh=mst['bnsh'],
                         shaders=len(mout), stage_entries=mst['stage_entries']),
               stats=dict(sorted(st.items())), keys=len(shaders), by_stage=by_stage, map_by_stage=map_by_stage,
               by_group=dict(sorted(groups.items())), control_key_len=dict(sorted(ctl_len.items())),
               code_bytes=sum(len(v[2]) for v in shaders.values()), early_fragment_tests=early,
               compute=dict(locals=dict(Counter(json.dumps(v) for v in cs.values())), facts_shared=dict(Counter(str(s) for s in shared.elements()))),
               transform_feedback_vs=dict(count=len(tf), keys=[k[:16] for k in tf[:64]]),
               gates=gates, gates_pass=passed,
               examples=dict(missing=missing[:12], not_in_map=extra[:12], stage_differs=stage_diff[:12], collisions=collide[:12],
                             facts_differ=facts_diff[:12], unreadable=bad[:40]),
               oracle=dict(shader_map=str(PROFILE / 'shader_map.tsv'), sha256=sha256(PROFILE / 'shader_map.tsv'),
                           facts_sha256=sha256(PROFILE / 'shader_facts.tsv'), nxnative=git_head(NXNATIVE)))
    return shaders, rec


def plan(a):
    """S1 + S2: the inventory and its gates, then the default requests in chunks"""
    wait_heavy('inventory')
    shaders, rec = inventory(a)
    inv = BUILD / 'inventory'
    inv.mkdir(parents=True, exist_ok=True)
    g = rec['gates']
    say(f'inventory in {rec["seconds"]:.0f} s: {rec["stats"].get("files")} files ({rec["stats"].get("cmp", 0)} LZ4 .cmp, '
        f'{rec["stats"].get("sarc", 0)} SARC, {rec["stats"].get("bnsh", 0)} BNSH) + main ({rec["main"]["bnsh"]} BNSH) -> '
        f'{rec["keys"]} keys {rec["by_stage"]} (map {rec["map_by_stage"]})')
    say(f'gates: {g} -> ' + ('PASS' if rec['gates_pass'] else 'FAIL'))
    if a.dry_run:
        return 0 if rec['gates_pass'] else 1
    (inv / 'inventory.json').write_text(json.dumps(rec, indent=1))
    with open(inv / 'keys.tsv', 'w', encoding='utf-8', newline='\n') as f:
        f.write('# key\tstage\tcontrol_key_len\tcode_len\tsource (first in name order)\n')
        for k in sorted(shaders):
            stage, control, code, src = shaders[k]
            f.write(f'{k}\t{stage}\t{len(control):#x}\t{len(code)}\t{src}\n')
    log_event('inventory', dict(seconds=rec['seconds'], keys=rec['keys'], gates=g, gates_pass=rec['gates_pass']))
    if not rec['gates_pass']:
        for k, v in rec['examples'].items():
            for x in v[:8]:
                print(f'  {k}: {x}')
        say(f'the inventory does not match nxnative\'s tables: no plan (see {inv / "inventory.json"})'); return 1
    todo = sorted(shaders.items())
    if a.sample:
        per = Counter(); keep = []
        for k, v in todo:
            if per[v[0]] < a.sample:
                per[v[0]] += 1; keep.append((k, v))
        todo = keep
    reqs = [request(k, v[0], v[1], v[2]) for k, v in todo]
    s = write_plan(BUILD / 'plan', 'main', reqs, CHUNK_UNITS,
                   dict(inventory_keys=len(shaders), sample=a.sample, by_stage=rec['by_stage'], depth_minus_w=DEPTH_MINUS_W,
                        xlate_sha256=sha256(XLATE), spirv_cross_sha256=sha256(SPIRV_CROSS)))
    say(f'plan: {s["requests"]} requests in {s["chunks"]} chunks, {sum(p.stat().st_size for p in (BUILD / "plan").glob("chunk-*.jsonl")) / 2**20:.0f} MiB')
    log_event('plan', dict(requests=s['requests'], chunks=s['chunks']))
    return 0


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


def plan_requests(keys, plan_dir=None):
    """the default requests of some keys, read back from the plan's chunks (the variants and the checks need no inventory)"""
    plan_dir = plan_dir or BUILD / 'plan'
    want, out = set(keys), {}
    for p in sorted(plan_dir.glob('chunk-*.jsonl')):
        with open(p, encoding='utf-8') as f:
            for line in f:
                if line[12:76] in want:   # {"variant":"<64 hex>-...
                    rq = json.loads(line)
                    out[rq['variant'][:64]] = rq
    return out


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
        if name and not name.startswith('ksa-seed-'):
            try:
                other += float(cpu.strip().rstrip('%')) / 100
            except ValueError:
                pass
            names.append(name)
    return cpus, mem, load1, other, names


def probe_host():
    """(load %, free GiB) of the PC: the median of three load readings a second apart (one reading taken just after a
    stage or a docker run counts that start-up as another workload's)"""
    r = subprocess.run(['powershell', '-NoProfile', '-Command',
                        '$l = 1..3 | ForEach-Object { (Get-CimInstance Win32_Processor | Measure-Object LoadPercentage -Average).Average; '
                        'Start-Sleep -Milliseconds 1000 }; ($l | Sort-Object)[1]; (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory'],
                       capture_output=True, text=True)
    v = r.stdout.split()
    try:
        return float(v[0]), int(v[1]) / 1024 / 1024
    except (IndexError, ValueError):
        return 0.0, 8.0


def allocate(a, what):
    """{containers, services, jobs, ...} for the next stage, from a fresh probe (or the options)"""
    wait_heavy(what)
    if a.dry_run:
        cpus, mem, load1, other, names, hload = os.cpu_count() or 4, 8192, 0.0, 0.0, [], 0.0
    else:
        hload = probe_host()[0]   # first: the probe container's own start-up is not another workload
        cpus, mem, load1, other, names = probe_docker()
    busy = max(math.ceil(load1), math.ceil(other), math.ceil(cpus * hload / 100))
    free = max(4, cpus - busy)
    budget = max(0, mem - RESERVE_MIB)
    t = max(4, min(free, budget // SERVICE_MIB))
    services = a.services or 4
    containers = a.containers or max(1, t // services)
    jobs = a.jobs or max(2, min(free, budget // TOOL_MIB))
    al = dict(stage=what, cpus=cpus, mem_available_mib=mem, load1=load1, other_cpu=round(other, 2), others=names, host_load=hload,
              busy=busy, free_cpus=free, translators=containers * services, containers=containers, services=services, jobs=jobs)
    say(f'{what}: Docker {cpus} CPUs, {mem / 1024:.1f} GiB available, load {load1:.1f}, others {other:.1f} CPUs '
        f'({", ".join(names) or "none"}), the PC at {hload:.0f}% -> {containers} containers x {services} translators, {jobs} jobs')
    if not a.dry_run:
        log_event('allocate', al)
    return al


# ---------------------------------------------------------------- Docker helpers (mkw_seed.py's, renamed)

def run_name(a):
    return 'ksa-seed-' + (a.volume[len('ksa-seed-'):] if a.volume.startswith('ksa-seed-') else a.volume)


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


def volume_exists(name):
    return subprocess.run(['docker', 'volume', 'inspect', name], capture_output=True, env=ENV).returncode == 0


def fresh_volume(a):
    """An empty work volume: an earlier run's claims, reports, a failure mark or seed would count for this one."""
    cleanup(a, True)
    if volume_exists(a.volume):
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


def git_head(repo):
    try:
        r = subprocess.run(['git', '-C', str(repo), 'rev-parse', 'HEAD'], capture_output=True, text=True)
    except OSError:   # no git on this PC (a packaged copy has no .git either): no commit to record
        return None
    return r.stdout.strip() or None


# ---------------------------------------------------------------- S3 translate

def worker_mounts(a, plan_dir):
    return [(UPSTREAM, '/android', True), (MN / 'tools', '/tools', True), (HERE, '/ksa', True), (plan_dir, '/in/plan', True),
            (XLATE.parent, '/in/xlate', True), (SPIRV_CROSS.parent, '/in/sc', True), vol(a)]


def translate(a, plan_dir, tag, fresh, containers=None):
    """S3 (and S6, E3): the plan's chunks by the workers"""
    for p, what in ((XLATE, 'translator'), (SPIRV_CROSS, 'SPIRV-Cross'), (plan_dir / 'plan.json', 'plan'), (MN / 'tools' / FILL, FILL)):
        if not p.is_file() and not a.dry_run:
            sys.exit(f'{what} missing: {p}')
    if XLATE.name != 'totk_xlate':
        sys.exit('the containers run /in/xlate/totk_xlate: name the translator totk_xlate')
    if not os.environ.get('KSA_XLATE') and sha256(XLATE) != XLATE_SHA256 and not a.dry_run:
        sys.exit(f'{XLATE}: sha256 {sha256(XLATE)}, not Z-A\'s {XLATE_SHA256[:12]}... (set KSA_XLATE to use another build)')
    planned = json.loads((plan_dir / 'plan.json').read_text())
    al = allocate(a, f'translate ({tag})')
    n, s = al['containers'], al['services']
    if containers:
        n = min(n, containers)
    n = max(1, min(n, planned['chunks'] or 1))
    if fresh and not a.dry_run:
        fresh_volume(a)
    elif not a.dry_run:   # keep the volume; chunks without a report are taken again (fill_xlate dedups .vv rows)
        run_container(a, f'{run_name(a)}-reset', [vol(a)], {}, IMAGE, ['sh', '-c',
                      f'rm -f /work/failed; mkdir -p /work/claims /work/reports; for c in /work/claims/{tag}-*; do '
                      f'[ -e "$c" ] || continue; b=$(basename "$c"); [ -f /work/reports/$b.json ] || rmdir "$c"; done'],
                      stage='translate')
    prefix = run_name(a)
    names = [f'{prefix}-w{i + 1:02d}' for i in range(n)]
    t0 = time.monotonic()
    mounts = worker_mounts(a, plan_dir)
    procs = [popen(docker_args(names[i], mounts, XLATE_ENV, IMAGE, ['nice', '-n', '10', 'python3', '/ksa/ksa_seed_in_container.py', 'work', str(s)],
                               memory=s * 320 + 256), a.dry_run) for i in range(n)]
    if a.dry_run:
        return 0
    (BUILD / 'logs').mkdir(parents=True, exist_ok=True)
    log = open(BUILD / 'logs' / f'translate-{tag}.log', 'a', encoding='utf-8')
    results, first = [None] * n, []

    def wait(i):
        results[i] = finish(procs[i], f'[w{i + 1:02d}]', log)
        if results[i][0] and not first:   # the others stop after their current chunk (/work/failed)
            first.append(i)
    threads = [threading.Thread(target=wait, args=(i,)) for i in range(n)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    log.close()
    secs = time.monotonic() - t0
    code, tail = run_container(a, f'{prefix}-collect', [vol(a), (plan_dir, '/in/plan', True), (HERE, '/ksa', True), (BUILD, '/out', False)],
                               {}, IMAGE, ['python3', '/ksa/ksa_seed_in_container.py', 'collect', tag], stage='translate')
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


# ---------------------------------------------------------------- S4 check and audits

def tool_ok(a):
    if a.dry_run:
        return True
    r = subprocess.run(['docker', 'run', '--rm', TOOLS, 'sh', '-c', 'command -v spirv-val && command -v spirv-opt'],
                       capture_output=True, text=True, errors='replace', env=ENV)
    if r.returncode:
        say(f'{TOOLS} lacks spirv-val / spirv-opt'); return False
    return True


def check(a, list_name=None, plan_dir=None, tag='variants'):
    """spirv-val in parallel, then the SSA pass (both on the volume); with list_name only the modules listed in
    <plan_dir>/<list_name> (the seed's own logs kept: this pass's go to <tag>-spirv-*.txt beside them); the whole seed's
    pass ends with the audits and /work/seed/.ssa-done"""
    if not tool_ok(a):
        return 1
    prefix = run_name(a)
    mounts = [vol(a), (MN / 'mkw', '/mkw', True), (MN / 'tools', '/tools', True)]
    lst = []
    if list_name:
        mounts.append((plan_dir, '/in/plan', True)); lst = [f'/in/plan/{list_name}']
    out = {}
    # first the capability fix (ksa_seed_in_container.py capfix_one: OpCapability StorageImageExtendedFormats where the
    # translator declares an extended image format without it), on the same modules as spirv-val
    cmounts = [vol(a), (HERE, '/ksa', True)] + ([(plan_dir, '/in/plan', True)] if list_name else [])
    r = subprocess.run(docker_args(f'{prefix}-capfix', cmounts, {}, IMAGE, ['python3', '/ksa/ksa_seed_in_container.py', 'capfix', lst[0] if lst else '-']),
                       capture_output=True, text=True, errors='replace', env=ENV) if not a.dry_run else None
    if r is not None:
        if r.returncode:
            say(f'capfix failed: {short(r.stdout + r.stderr)}'); return 1
        out['capfix'] = json.loads(r.stdout.strip().splitlines()[-1])
        log_event('capfix', dict(modules=out['capfix']['modules'], fixed=out['capfix']['storage_image_extended_formats']))
        say(f'capfix: StorageImageExtendedFormats added to {out["capfix"]["storage_image_extended_formats"]} of {out["capfix"]["modules"]} modules')
    for step, script, log in (('val', '/mkw/spirv_val_par.sh', 'spirv-val.txt'), ('opt', '/tools/spirv_opt_seed.sh', 'spirv-opt.txt')):
        al = allocate(a, f'spirv-{step}')
        jobs = al['jobs']
        inner = f'nice -n 10 sh {script} {VSEED} {jobs} {" ".join(lst)}'
        if list_name:   # keep the whole seed's log; this pass's beside it
            inner = (f'[ -f /work/seed/{log} ] && cp /work/seed/{log} /tmp/keep; {inner}; rc=$?; mv /work/seed/{log} /work/seed/{tag}-{log}; '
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
        if step == 'val' and not list_name and not a.dry_run:   # the rows of the modules spirv-val set aside go (the lists: fill-finish)
            r = subprocess.run(docker_args(f'{prefix}-prune', [vol(a), (HERE, '/ksa', True)], {}, IMAGE, ['python3', '/ksa/ksa_seed_in_container.py', 'prune-rows']),
                               capture_output=True, text=True, errors='replace', env=ENV)
            if r.returncode:
                say(f'prune-rows failed: {short(r.stdout + r.stderr)}'); return 1
            out['prune'] = json.loads(r.stdout.strip().splitlines()[-1])
            say(f'prune-rows: {len(out["prune"]["rows_removed"])} .vv rows of invalid modules removed, {len(out["prune"]["vv_removed"])} .vv left empty removed')
    if list_name:
        if not a.dry_run:
            (BUILD / f'{tag}-check.json').write_text(json.dumps(out, indent=1))
        return 0
    if audit(a):
        return 1
    code, _ = run_container(a, f'{prefix}-mark', [vol(a), (BUILD, '/out', False)], {}, IMAGE, ['sh', '-c',
                            'touch /work/seed/.ssa-done && cp /work/seed/spirv-val.txt /work/seed/spirv-opt.txt /out/'], stage='check')
    if not a.dry_run:
        (BUILD / 'check.json').write_text(json.dumps(out, indent=1))
    return code


# SPIR-V capabilities the census names, and what the device must offer for them (the Maleoon profile's feature names;
# None: core in Vulkan 1.1, an extension, or a translator form the runtime rewrites)
CAPS = {1: ('Shader', None), 2: ('Geometry', 'geometryShader'), 9: ('Float16', 'shaderFloat16'), 10: ('Float64', 'shaderFloat64'),
        11: ('Int64', 'shaderInt64'), 12: ('Int64Atomics', 'shaderInt64'), 22: ('Int16', 'shaderInt16'), 39: ('Int8', 'shaderInt8'),
        32: ('ClipDistance', 'shaderClipDistance'), 33: ('CullDistance', 'shaderCullDistance'), 35: ('SampleRateShading', 'sampleRateShading'),
        25: ('ImageGatherExtended', 'shaderImageGatherExtended'), 27: ('StorageImageMultisample', 'shaderStorageImageMultisample'),
        49: ('StorageImageExtendedFormats', 'shaderStorageImageExtendedFormats'),
        55: ('StorageImageReadWithoutFormat', 'shaderStorageImageReadWithoutFormat'),
        56: ('StorageImageWriteWithoutFormat', 'shaderStorageImageWriteWithoutFormat'), 57: ('MultiViewport', 'multiViewport'),
        53: ('TransformFeedback', None), 4427: ('DrawParameters', 'shaderDrawParameters'),
        5013: ('StencilExportEXT', 'VK_EXT_shader_stencil_export'), 5254: ('ShaderViewportIndexLayerEXT', 'VK_EXT_shader_viewport_index_layer'),
        69: ('ShaderLayer', 'shaderOutputLayer'), 70: ('ShaderViewportIndex', 'shaderOutputViewportIndex'),
        5347: ('PhysicalStorageBufferAddresses', 'bufferDeviceAddress'), 4433: ('StorageBuffer16BitAccess', 'storageBuffer16BitAccess'),
        4448: ('StorageBuffer8BitAccess', 'storageBuffer8BitAccess'), 5379: ('DemoteToHelperInvocation', 'shaderDemoteToHelperInvocation'),
        5345: ('VulkanMemoryModel', 'vulkanMemoryModel'), 46: ('SampledBuffer', None), 47: ('ImageBuffer', None), 50: ('ImageQuery', None),
        61: ('GroupNonUniform', None), 62: ('GroupNonUniformVote', None), 64: ('GroupNonUniformBallot', None),
        65: ('GroupNonUniformShuffle', None),
        # every pixel shader of this translator (IGpuAccessor QueryHostSupportsFragmentShaderInterlock's default), as in the
        # Z-A and TOTK seeds the same phone runs; the profile names no fragment_shader_interlock feature
        5378: ('FragmentShaderPixelInterlockEXT', None)}
# the ones the review names (shaders.md 13): any use is reported
WATCH = ('Int64', 'Float64', 'StencilExportEXT', 'ShaderViewportIndexLayerEXT', 'PhysicalStorageBufferAddresses')


def device_features():
    """{feature or extension name: value} from the device's Vulkan profile (every key of every level), or None"""
    if not VK_PROFILE.is_file():
        return None
    out = {}

    def walk(o):
        if isinstance(o, dict):
            for k, v in o.items():
                if isinstance(v, (bool, int)) and not isinstance(v, float):
                    out.setdefault(k, v)
                walk(v)
        elif isinstance(o, list):
            for v in o:
                walk(v)
    walk(json.loads(VK_PROFILE.read_text(encoding='utf-8', errors='replace')))
    return out


def audit(a):
    """the offline audits (review shaders.md 13, step 5) on the volume -> <build>/audit.json"""
    al = allocate(a, 'audit')
    jobs = al['jobs']
    t0 = time.monotonic()
    code, tail = run_container(a, f'{run_name(a)}-audit', [vol(a), (HERE, '/ksa', True), (BUILD, '/out', False)], {}, IMAGE,
                               ['nice', '-n', '10', 'python3', '/ksa/ksa_seed_in_container.py', 'audit', str(jobs)],
                               memory=jobs * 256 + 512, stage='check')
    if code or a.dry_run:
        return code
    au = json.loads((BUILD / 'audit-raw.json').read_text())
    dev = device_features()
    caps = {}
    for cid, n in sorted(au['capabilities'].items(), key=lambda kv: int(kv[0])):
        name, feat = CAPS.get(int(cid), (f'cap{cid}', None))
        have = None if dev is None or not feat else bool(dev.get(feat)) if feat in dev else False
        caps[name] = dict(id=int(cid), modules=n, by_stage=au['capabilities_by_stage'].get(cid), device_feature=feat, device=have)
    if 'Float64' in caps:   # vk_shader.c drops the capability where no 64-bit float type needs it
        caps['Float64']['modules_with_float64_types'] = au['float64_types']['count']
    unsupported = {k: (v['modules'] if k != 'Float64' else v['modules_with_float64_types']) for k, v in caps.items() if v['device'] is False}
    unsupported = {k: n for k, n in unsupported.items() if n}
    watch = {k: caps.get(k, {}).get('modules', 0) for k in WATCH}
    au.update(capability_census=caps, watch=watch, unsupported_on_device=unsupported, device_profile=str(VK_PROFILE) if dev else None,
              seconds=round(time.monotonic() - t0))
    inv = json.loads((BUILD / 'inventory' / 'inventory.json').read_text()) if (BUILD / 'inventory' / 'inventory.json').is_file() else {}
    au['transform_feedback_vs'] = inv.get('transform_feedback_vs')
    (BUILD / 'audit.json').write_text(json.dumps(au, indent=1))
    log_event('audit', dict(seconds=au['seconds'], watch=watch, unsupported=unsupported))
    say(f'audit: {au["modules"]} modules {au["by_stage"]}; watched capabilities {watch}; not on the device {unsupported or "none"}; '
        f'VS Layer {au["vs_layer"]["count"]}, ViewportIndex {au["vs_viewport_index"]["count"]}, VS storage writes '
        f'{au["vs_storage_writes"]["count"]}, VS image stores {au["vs_image_stores"]["count"]}, kind-0 bindings '
        f'{au["kind0"]["count"]}; 64-bit types: int {au["int64_types"]["count"]}, float {au["float64_types"]["count"]}; TF strides in VS controls {(au["transform_feedback_vs"] or {}).get("count")}; TXQ out of bounds '
        f'{au["txq_out_of_bounds"]["count"]}; BaseInstance readers {au["base_instance"]["count"]} ({au["seconds"]} s)')
    return 0


# ---------------------------------------------------------------- S6 G-buffer variants

def variant_rows(path):
    """oot_seed.py's: (variant, stage, answers, the answers flat, sha1 or '') of a variants list. KSA's third column is
    the request's answers (what the runtime answers for such a draw, the defaults left out), not the whole .vv row: the
    check is the runtime's choice (deps_match over the key's rows), see ksa_seed_in_container.py check-variants."""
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


def gbuffer(a, path=FILL_VARIANTS):
    """S6: the pixel shaders whose default .vv row lists fout:2 among 3 or more colour outputs -> the variants list"""
    if GBUF_SUFFIX != '3f38062d0133':
        sys.exit(f'the G-buffer answers hash to {GBUF_SUFFIX}, not the reported 3f38062d0133')
    r = subprocess.run(docker_args(f'{run_name(a)}-gb', [vol(a), (HERE, '/ksa', True)], {}, IMAGE,
                                   ['python3', '/ksa/ksa_seed_in_container.py', 'gbuffer', SUFFIX]),
                       capture_output=True, text=True, errors='replace', env=ENV)
    if r.returncode:
        say(f'gbuffer failed: {short(r.stdout + r.stderr)}'); return 1
    g = json.loads(r.stdout.strip().splitlines()[-1])
    keys = g['keys']
    head = ['# Kirby Star Allies 4.0.0 (ksa327680): variants translated after the full first pass (ksa_seed.py --variants),',
            '# written by ksa_seed.py --gbuffer from the seed\'s default .vv rows. variant <TAB> stage <TAB> answers [<TAB> sha1].',
            '# The G-buffer\'s material bits are an RGBA8Uint target at colour 2 (nxnative README.md:27-28; docs/reference/',
            '# shaders.md:797-803, mask 0b100): every pixel shader whose default row lists fout:2 among 3 or more colour outputs',
            '# (RGBA16F normals, RGBA8 sRGB albedo, RGBA8Uint bits, RG11B10F) gets fout:2=uint. The answers are the request\'s',
            '# (the runtime\'s defaults left out); the suffix is prepare_shader_seed.suffix() of them; the runtime picks a',
            '# variant by its .vv row (vk_shader.c deps_match), which lists every written colour.']
    lines = [f'{k}-{GBUF_SUFFIX}\tps\tfout:2=uint' for k in sorted(keys)]
    old = {l.split('\t', 1)[0]: l for l in Path(path).read_text(encoding='utf-8').splitlines() if l and not l.startswith('#')} if Path(path).is_file() else {}
    lines = [old.get(l.split('\t', 1)[0], l) if old.get(l.split('\t', 1)[0], '').startswith(l) else l for l in lines]   # keep a recorded sha1
    extra = [l for v, l in sorted(old.items()) if not v.endswith('-' + GBUF_SUFFIX)]   # rows of the device fills stay
    if not a.dry_run:
        tmp = Path(str(path) + '.tmp')
        tmp.write_bytes(('\n'.join(head + lines + extra) + '\n').encode('utf-8')); os.replace(tmp, path)
    say(f'gbuffer: {len(keys)} pixel shaders write fout:2 among 3+ colour outputs (fout sets {g["fout_sets"]}); '
        f'{len(extra)} other rows kept -> {path}')
    log_event('gbuffer', dict(keys=len(keys), fout_sets=g['fout_sets']))
    if len(keys) < 687:
        say(f'gbuffer: fewer than nxnative\'s 687'); return 1
    return 0


ATTR_INT_HEAD = '# S6b --attrint: integer vertex inputs (skinned models\' bone indices, NintendoWare G3d _i0 / _i1 as UINT formats)'


def spirv_int_inputs(words):
    """the input locations whose loaded bits a module uses as an integer (OpBitcast to an integer type, or a float-to-int
    conversion): the default modules declare every vertex input float (ANSWERS has no attr), so a shader that reads integer
    bone indices bitcasts them. Read-only; only locations come out."""
    n, i = len(words), 5
    loc, builtin, var_sc, var_type, ptr, scalar, vec_of, insts = {}, set(), {}, {}, {}, {}, {}, []
    while i < n:
        wc, op = words[i] >> 16, words[i] & 0xffff
        if wc == 0:
            break
        a = words[i + 1:i + wc]
        if op == 71 and len(a) >= 2:   # OpDecorate: Location 30, BuiltIn 11
            if a[1] == 30 and len(a) >= 3:
                loc[a[0]] = a[2]
            elif a[1] == 11:
                builtin.add(a[0])
        elif op == 21:
            scalar[a[0]] = 'i'
        elif op == 22:
            scalar[a[0]] = 'f'
        elif op == 23:
            vec_of[a[0]] = a[1]
        elif op == 32:
            ptr[a[0]] = a[2]
        elif op == 59:
            var_sc[a[1]] = a[2]; var_type[a[1]] = a[0]
        else:
            insts.append((op, a))
        i += wc
    owner = {v: loc[v] for v, sc in var_sc.items() if sc == 1 and v in loc and v not in builtin}   # Input storage class
    out = set()
    for op, a in insts:
        if len(a) < 3 or a[2] not in owner:
            continue
        if op in (65, 66, 61, 81, 79, 83):   # access chains, load, extract, shuffle, copy: follow the value
            owner[a[1]] = owner[a[2]]
        elif op == 124 and scalar.get(vec_of.get(a[0], a[0])) == 'i':   # OpBitcast to an integer type
            out.add(owner[a[2]])
        elif op in (109, 110):   # OpConvertFToU / FToS
            out.add(owner[a[2]])
    return out


def attrint(a, path=FILL_VARIANTS):
    """S6b: integer vertex-input variants. The runtime answers attr:N=uint for a UINT-format attribute (vk_shader.c
    answers_of) and a draw whose answers no .vv row matches is skipped until the PC fills it (ksa-boot2: Kirby's own model,
    /gfx/Common/Hero/Kirby/Base.bfres, missing for 3000 frames). Every vertex shader whose default module uses input 2's
    bits as an integer gets attr:2=uint; under /gfx/Common/Hero/ (the playable characters, the device's fills) one that also
    uses input 6 so gets attr:2=uint;attr:6=uint (a second bone-index set: Adeleine, Gooey); one that uses input 15 so gets
    attr:15=uint. The float defaults stay: a model that feeds float there (CutRope) still matches them. The rows go to the
    variants list after what is there (gbuffer() keeps rows it did not write), for --variants to translate."""
    pack_path = BUILD / 'shaders' / VERSION / 'seed.vkpack'
    keys_tsv = BUILD / 'inventory' / 'keys.tsv'
    if not pack_path.is_file() or not keys_tsv.is_file():
        say(f'attrint: needs {pack_path} and {keys_tsv} (S2 and S9 first)'); return 1
    src = {}
    for line in keys_tsv.read_text(encoding='utf-8').splitlines():
        if line.startswith('#'):
            continue
        p = line.split('\t')
        if len(p) >= 2 and p[1] == 'vs':
            src[p[0]] = p[4] if len(p) > 4 else ''
    flagged = {}
    with open(pack_path, 'rb') as f:
        magic, version, rsize, count, _ = struct.unpack('<8sIIQQ', f.read(32))
        if magic != b'TOTKVKP1' or version != 1 or rsize != 104:
            say(f'attrint: {pack_path} is not a TOTKVKP1 v1 pack'); return 1
        idx = f.read(104 * count)
        mods = []
        for i in range(count):
            rec = idx[104 * i:104 * (i + 1)]
            name = rec[:84].split(b'\0', 1)[0].decode()
            if name.endswith(f'-{SUFFIX}.spv') and name[:64] in src:
                _, off, length = struct.unpack_from('<IQQ', rec, 84)
                mods.append((off, length, name[:64]))
        for off, length, key in sorted(mods):
            f.seek(off); d = f.read(length)
            locs = spirv_int_inputs(struct.unpack('<%dI' % (len(d) // 4), d)) & {2, 6, 15}
            if locs:
                flagged[key] = locs
    want = []
    for key, locs in sorted(flagged.items()):
        if 2 in locs:
            want.append((key, {'2': 'uint'}))
            if 6 in locs and '/gfx/Common/Hero/' in src.get(key, ''):
                want.append((key, {'2': 'uint', '6': 'uint'}))
        if 15 in locs:
            want.append((key, {'15': 'uint'}))
    text = Path(path).read_text(encoding='utf-8') if Path(path).is_file() else ''
    have = {l.split('\t', 1)[0] for l in text.splitlines() if l and not l.startswith('#')}
    # a key a device fill already answered with exactly these of slots 2, 6 and 15 as uint (its row lists every attribute)
    # needs no row: the runtime matches by the .vv row, and --variants would remove the second module as shadowed
    filled = {}
    for line in text.splitlines():
        f = line.split('\t')
        if line and not line.startswith('#') and len(f) >= 3 and f[1] == 'vs':
            filled.setdefault(f[0][:64], []).append({d[5:-5] for d in f[2].split(';') if d.startswith('attr:') and d.endswith('=uint')} & {'2', '6', '15'})
    rows = []
    for key, attr in want:
        v = f'{key}-{pss.suffix(dict(attr=attr, fout={}, img={}, tex={}))}'
        if set(attr) in filled.get(key, []):
            continue
        if v not in have:
            rows.append(f'{v}\tvs\t' + ';'.join(f'attr:{s}=uint' for s in sorted(attr, key=int)))
    by = Counter(';'.join(sorted(attr, key=int)) for _, attr in want)
    say(f'attrint: {len(mods)} vertex shaders scanned, {len(flagged)} read input 2, 6 or 15 as an integer; '
        f'variants {dict(by)}; {len(rows)} new rows -> {path}')
    if rows and not a.dry_run:
        head = '' if ATTR_INT_HEAD in text else ATTR_INT_HEAD + '\n'
        tmp = Path(str(path) + '.tmp')
        tmp.write_bytes((text.rstrip('\n') + '\n' + head + '\n'.join(rows) + '\n').encode('utf-8')); os.replace(tmp, path)
    log_event('attrint', dict(scanned=len(mods), flagged=len(flagged), new=len(rows), variants=dict(by)))
    return 0


def variants(a, path):
    rows = variant_rows(path)
    base = plan_requests({v[:64] for v, *_ in rows})
    reqs, refused = [], []
    for variant, stage, answers, flat, sha in rows:
        rq = base.get(variant[:64])
        if rq is None or rq['stage'] != stage:
            refused.append(f'{variant}: ' + ('not in the plan' if rq is None else f'a {rq["stage"]} shader, not {stage}'))
            continue
        rq = dict(rq, variant=variant, **answers)
        reqs.append(rq)
    say(f'{path}: {len(rows)} variants, {len(reqs)} to translate, {len(refused)} refused')
    for r in refused[:20]:
        print('  refused', r)
    if a.dry_run:
        return 0
    pdir = BUILD / 'plan-variants'
    # a fresh tag: an earlier pass's claims and reports stay on the volume, and its chunk names would be taken as done
    tag = 'var' + time.strftime('%Y%m%d-%H%M%S')
    write_plan(pdir, tag, reqs, 1)
    (pdir / 'rows.json').write_text(json.dumps([[v, flat, sha] for v, _, _, flat, sha in rows]))
    (pdir / 'modules.txt').write_bytes(''.join(f'{rq["variant"]}.spv\n' for rq in reqs).encode())
    res = dict(rows=len(rows), refused=refused, shadowed=[], invalid=[], tag=tag)
    if reqs:
        if translate(a, pdir, tag, fresh=False, containers=max(1, len(reqs) // 200)):
            return 1
        if check(a, 'modules.txt', pdir):
            return 1
        # as the device fill's (fill-finish): a module spirv-val refused loses its row, one whose answers an earlier row
        # already has (fill_xlate added no row: the runtime would never pick it) is removed, so nothing unlisted is packed
        code, last = fill_step(a, 'vf', ['fill-finish', '/in/plan/modules.txt'], [(pdir, '/in/plan', True)])
        if code:
            say(f'variants: fill-finish failed: {last}'); return 1
        fin = json.loads(last)
        res.update(shadowed=sorted(v for v, f in fin.items() if f['status'] == 'shadowed'),
                   invalid=sorted(v for v, f in fin.items() if f['status'] == 'invalid'))
        gone = set(res['shadowed']) | set(res['invalid'])
        (pdir / 'rows.json').write_text(json.dumps([[v, flat, sha] for v, _, _, flat, sha in rows if v not in gone]))
    r = subprocess.run(docker_args(f'{run_name(a)}-cv', [vol(a), (pdir, '/in/plan', True), (HERE, '/ksa', True)], {}, IMAGE,
                                   ['python3', '/ksa/ksa_seed_in_container.py', 'check-variants', SUFFIX]),
                       capture_output=True, text=True, errors='replace', env=ENV)
    if r.returncode:
        say(f'check-variants failed: {short(r.stdout + r.stderr)}'); return 1
    res.update(json.loads(r.stdout.strip().splitlines()[-1]))
    (BUILD / 'variants.json').write_text(json.dumps(res, indent=1))
    log_event('variants', {k: (len(v) if isinstance(v, (list, dict)) else v) for k, v in res.items() if k != 'sha1'})
    res['tsv_rows'] = len(rows)   # res['rows']: the rows check-variants saw (without the removed ones)
    say(f'variants: {res["rows"] - len(res["missing"])} of {len(rows)} in the seed, '
        f'{len(res["shadowed"])} removed (an earlier row has their answers), {len(res["invalid"])} invalid, {len(res["unlisted"])} '
        f'without their .vv row, {len(res["not_chosen"])} the runtime would not choose, {len(res["default_lost"])} keys whose '
        f'default the runtime would no longer choose; {res["same"]} modules as recorded, {len(res["other"])} differ')
    return 0 if not (res['missing'] or res['unlisted'] or res['not_chosen'] or res['default_lost'] or res['shadowed'] or res['invalid']) else 1


# ---------------------------------------------------------------- S9 pack / export, the report

def pack(a, export):
    sh = (f'mkdir -p /out/shaders/{VERSION} && python3 /android/games/totk/scripts/pack_shader_seed.py {VSEED} '
          f'--output /out/shaders/{VERSION}/seed.vkpack && cp {VSEED}/sb-align.txt /out/shaders/{VERSION}/')
    if export:
        sh += f' && tar -C /work/seed -cf /out/loose-{VERSION}.tar . && ls -l /out/loose-{VERSION}.tar'
    t0 = time.monotonic()
    code, tail = run_container(a, f'{run_name(a)}-pack', [vol(a), (UPSTREAM, '/android', True), (BUILD, '/out', False)], {}, IMAGE,
                               ['sh', '-c', sh], stage='pack')
    log_event('pack', dict(code=code, export=export, seconds=round(time.monotonic() - t0)))
    if code or a.dry_run:
        return code
    report(a, export)
    return 0


def report(a, export=False):
    """<build>/seed-report.json: counts of every stage, the failures by error, the audits, identity, the seed"""
    seed = BUILD / 'shaders' / VERSION / 'seed.vkpack'
    jl = lambda p: json.loads(p.read_text()) if p.is_file() else None   # noqa: E731
    inv = jl(BUILD / 'inventory' / 'inventory.json') or {}
    plan_j = jl(BUILD / 'plan' / 'plan.json') or {}
    tr = jl(BUILD / 'main-translate.json') or {}
    var = jl(BUILD / 'variants.json')
    au = jl(BUILD / 'audit.json')
    val = (BUILD / 'spirv-val.txt').read_text().splitlines() if (BUILD / 'spirv-val.txt').is_file() else []
    opt = (BUILD / 'spirv-opt.txt').read_text().splitlines() if (BUILD / 'spirv-opt.txt').is_file() else []
    r = subprocess.run(docker_args(f'{run_name(a)}-stats', [vol(a), (HERE, '/ksa', True)], {}, IMAGE,
                                   ['python3', '/ksa/ksa_seed_in_container.py', 'stats']), capture_output=True, text=True, env=ENV)
    stats = json.loads(r.stdout.strip().splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else None
    with open(seed, 'rb') as f:
        head = f.read(32)
    count = struct.unpack_from('<Q', head, 16)[0]
    events = [json.loads(l) for l in events_path().read_text(encoding='utf-8').splitlines()] if events_path().is_file() else []
    old = jl(BUILD / 'seed-report.json') or {}
    loose = BUILD / f'loose-{VERSION}.tar'
    rep = dict(
        version=VERSION, title=TITLE, build=str(BUILD), volume=a.volume,
        seed=dict(path=str(seed), bytes=seed.stat().st_size, sha256=sha256(seed), entries=count,
                  sb_align=(BUILD / 'shaders' / VERSION / 'sb-align.txt').read_text().strip()),
        inventory={k: inv.get(k) for k in ('seconds', 'procs', 'keys', 'by_stage', 'map_by_stage', 'by_group', 'stats', 'main', 'gates',
                                           'gates_pass', 'control_key_len', 'code_bytes', 'early_fragment_tests', 'compute')},
        plan=dict(requests=plan_j.get('requests'), chunks=plan_j.get('chunks'), sample=plan_j.get('sample'), depth_minus_w=plan_j.get('depth_minus_w')),
        translate=dict(requests=tr.get('requests'), translated=tr.get('translated'), failed=tr.get('failed'),
                       errors={e: len(v) for e, v in (tr.get('errors') or {}).items()}, failed_variants=sorted(v for vs in (tr.get('errors') or {}).values() for v in vs)[:200]),
        capfix=(jl(BUILD / 'check.json') or {}).get('capfix', {}).get('storage_image_extended_formats'),
        capfix_variants=(jl(BUILD / 'variants-check.json') or {}).get('capfix', {}).get('storage_image_extended_formats'),
        spirv_val=dict(invalid=len(val), modules=val, rows_removed=len(((jl(BUILD / 'check.json') or {}).get('prune') or {}).get('rows_removed') or [])),
        ssa=dict(optimized=sum(1 for l in opt if l.startswith('opt ')), kept=sum(1 for l in opt if l.startswith('kept '))),
        audits={k: v for k, v in (au or {}).items() if k not in ('capabilities', 'capabilities_by_stage')} if au else None,
        variants={k: v for k, v in (var or {}).items() if k not in ('sha1', 'vv')} if var else None,
        volume_stats=stats,
        loose_tar=dict(path=str(loose), bytes=loose.stat().st_size, sha256=sha256(loose)) if export and loose.is_file() else old.get('loose_tar'),
        fills=[{k: v for k, v in (jl(f) or {}).items() if k in ('tag', 'time', 'requests', 'in_seed', 'invalid', 'shadowed', 'failed', 'seed_sha256')}
               for f in sorted(BUILD.glob('fill-fill*.json'))],
        identity=dict(translator=str(XLATE), translator_sha256=sha256(XLATE), spirv_cross_sha256=sha256(SPIRV_CROSS), upstream=git_head(UPSTREAM),
                      nxnative=git_head(NXNATIVE), xlate_env=XLATE_ENV, depth_minus_w=DEPTH_MINUS_W, fill_script_sha256=sha256(MN / 'tools' / FILL),
                      romfs=str(ROMFS), romfs_sha256=(inv.get('romfs') or {}).get('sha256'), main_sha256=(inv.get('main') or {}).get('sha256')),
        events=events)
    (BUILD / 'seed-report.json').write_text(json.dumps(rep, indent=1))
    say(f'seed: {seed} {seed.stat().st_size / 2**20:.1f} MiB, {count} files, sha256 {rep["seed"]["sha256"]}')


def restore(a):
    """--restore: the exported loose files (<build>/loose-ksa327680.tar) on a fresh volume (the one the report names), so
    that a later fill round adds to the seed it records"""
    tar = BUILD / f'loose-{VERSION}.tar'
    rep = json.loads((BUILD / 'seed-report.json').read_text()) if (BUILD / 'seed-report.json').is_file() else {}
    if not tar.is_file() or sha256(tar) != (rep.get('loose_tar') or {}).get('sha256'):
        say(f'restore: {tar} is missing or not the one seed-report.json records'); return 1
    if volume_exists(a.volume):
        say(f'restore: the volume {a.volume} exists already'); return 1
    if a.dry_run:
        say(f'restore: would untar {tar} into {a.volume}'); return 0
    subprocess.run(['docker', 'volume', 'create', a.volume], capture_output=True, env=ENV)
    code, tail = run_container(a, f'{run_name(a)}-restore', [vol(a), (BUILD, '/in', True)], {}, IMAGE,
                               ['sh', '-c', f'mkdir -p /work/seed && tar -C /work/seed -xf /in/loose-{VERSION}.tar && test -f /work/seed/.ssa-done'],
                               stage='restore')
    log_event('restore', dict(code=code, volume=a.volume))
    say(f'restore: {tar.name} -> {a.volume} ' + ('done' if not code else f'FAILED ({code})'))
    if code:
        subprocess.run(['docker', 'volume', 'rm', '-f', a.volume], capture_output=True, env=ENV)
    return code


# ---------------------------------------------------------------- E3 --fill (the device fill)

DEVICE_VARIANT = re.compile(r'^[0-9a-f]{64}-[0-9a-f]{12}$')


def fill_requests(req_dir):
    """The device's requests (shader-requests/<variant>.json, vk_shader.c request_miss) -> (requests, refused)"""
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
        if 'arch' in rq:
            refused.append(f'{p.name}: arch {rq.get("arch")!r} (an NVN1 request has none)'); continue
        if rq.get('depth_minus_w') is not DEPTH_MINUS_W:
            refused.append(f'{p.name}: depth_minus_w {rq.get("depth_minus_w")!r}, the seed has {DEPTH_MINUS_W}: '
                           f'translate the whole seed again (KSA_DEPTH_MINUS_W={int(bool(rq.get("depth_minus_w")))})'); continue
        reqs.append(rq)
    return reqs, refused


def add_variants(path, rows):
    """New rows (variant, stage, answers, sha1) at the end of a variants list; a variant already listed stays"""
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


def seed_identity_problems(a):
    p = BUILD / 'seed-report.json'
    if not p.is_file():
        return [f'{p} is missing: build the seed first (--all)']
    rep = json.loads(p.read_text())
    idt = rep.get('identity') or {}
    out = []
    if rep.get('volume') != a.volume:
        out.append(f'volume {a.volume}, but the seed of {BUILD} was built on {rep.get("volume")}')
    if idt.get('translator_sha256') != sha256(XLATE):
        out.append(f'translator {XLATE} is not the seed\'s ({str(idt.get("translator_sha256"))[:12]}...)')
    if idt.get('xlate_env') != XLATE_ENV or idt.get('depth_minus_w') != DEPTH_MINUS_W:
        out.append(f'XLATE_ENV / depth_minus_w {XLATE_ENV} {DEPTH_MINUS_W} are not the seed\'s ({idt.get("xlate_env")} {idt.get("depth_minus_w")})')
    if idt.get('fill_script_sha256') != sha256(MN / 'tools' / FILL):
        out.append(f'tools/{FILL} is not the one the seed was built with')
    return out


def report_volume():
    p = BUILD / 'seed-report.json'
    return json.loads(p.read_text()).get('volume') if p.is_file() else None


def fill_step(a, name, cmd, mounts=()):
    """one of ksa_seed_in_container.py's fill-* commands on the volume -> (exit code, its last stdout line)"""
    r = subprocess.run(docker_args(f'{run_name(a)}-{name}', [vol(a), (HERE, '/ksa', True), *mounts], {}, IMAGE,
                                   ['python3', '/ksa/ksa_seed_in_container.py', *cmd]),
                       capture_output=True, text=True, errors='replace', env=ENV)
    lines = r.stdout.strip().splitlines()
    return r.returncode, (lines[-1] if lines else '') + ('' if not r.returncode else ' ' + short(r.stderr))


def fill(a, req_dir):
    """E3 (mkw_seed.py fill without the NVN2 gate and barrier exit): journal, translate, spirv-val + SSA, rows, pack;
    a failure after the journal rolls the volume's seed back -> <build>/fill-<tag>.json, fill-last.json"""
    reqs, refused = fill_requests(req_dir)
    tag = 'fill' + time.strftime('%Y%m%d-%H%M%S')
    say(f'fill {tag}: {len(reqs)} requests from {req_dir}, {len(refused)} refused')
    for r in refused[:20]:
        print('  refused', r)
    res = dict(tag=tag, time=time.strftime('%Y-%m-%d %H:%M:%S'), volume=a.volume, requests=len(reqs), refused=refused, code=None,
               translated=[], failed={}, invalid=[], shadowed=[], in_seed=[], variants_added=[], seed_sha256=None, rolled_back=None)

    def done(code, last=True):
        res['code'] = code
        for f in (BUILD / f'fill-{tag}.json', *([BUILD / 'fill-last.json'] if last else [])):
            f.write_text(json.dumps(res, indent=1))
        return code

    def undo(why):
        code, last = fill_step(a, 'frb', ['fill-rollback', tag])
        res['rolled_back'] = json.loads(last) if code == 0 else f'FAILED: {last}'
        say(f'fill {tag}: {why}; ' + (f'the seed on {a.volume} rolled back ({last})' if code == 0 else
                                      f'ROLLBACK FAILED ({last}): build the seed again'))
        return done(1)
    if a.dry_run:
        say(f'fill: would translate {len(reqs)} requests into {a.volume}:{VSEED} (dry run)'); return 0
    if not reqs:
        return done(0 if not refused else 1)
    problems = seed_identity_problems(a)
    if problems:
        res['refused_fill'] = problems
        for p in problems:
            say(f'fill refused: {p}')
        return done(1)
    r = subprocess.run(docker_args(f'{run_name(a)}-fcheck', [vol(a)], {}, IMAGE, ['sh', '-c', f'test -d {VSEED} && test -f /work/seed/.ssa-done']),
                       capture_output=True, env=ENV)
    if r.returncode:
        say(f'fill: the volume {a.volume} has no finished seed ({VSEED}, .ssa-done): --restore it first'); return done(1)
    pdir = BUILD / 'plan-fill'
    write_plan(pdir, tag, reqs, 1, dict(source=str(req_dir)))
    code, last = fill_step(a, 'fbg', ['fill-begin', tag], [(pdir, '/in/plan', True)])
    if code:
        say(f'fill-begin failed: {last}'); return done(1)
    if translate(a, pdir, tag, fresh=False, containers=max(1, len(reqs) // 200)):
        return undo('translation failed')
    tr = json.loads((BUILD / f'{tag}-translate.json').read_text())
    res.update(translated=tr['done'], failed=tr['errors'])
    stage_of = {rq['variant']: rq['stage'] for rq in reqs}
    answers_of = {rq['variant']: ';'.join(f'{k}:{s}={v if not isinstance(v, dict) else v.get("type", "") + ("/" + v["fmt"] if v.get("fmt") else "")}'
                                          for k in ('attr', 'fout', 'img', 'tex') for s, v in sorted((rq.get(k) or {}).items(), key=lambda kv: int(kv[0])))
                  for rq in reqs}
    fin = {}
    if tr['done']:
        (pdir / 'modules.txt').write_bytes(''.join(f'{v}.spv\n' for v in tr['done']).encode())
        if check(a, 'modules.txt', pdir, tag=tag):
            return undo('spirv-val / SSA failed')
        code, last = fill_step(a, 'ff', ['fill-finish', '/in/plan/modules.txt'], [(pdir, '/in/plan', True)])
        if code:
            return undo(f'fill-finish failed: {last}')
        fin = json.loads(last)
        res.update(invalid=sorted(v for v, f in fin.items() if f['status'] == 'invalid'),
                   shadowed=sorted(v for v, f in fin.items() if f['status'] == 'shadowed'),
                   in_seed=sorted(v for v, f in fin.items() if f['status'] == 'listed'))
    if res['in_seed']:
        done(None, last=False)
        if pack(a, export=True):   # the loose tar too: --restore must give the next round this seed, not the one before
            return undo('the pack failed (seed.vkpack may be partly written: pack again after the rollback)')
        res['seed_sha256'] = sha256(BUILD / 'shaders' / VERSION / 'seed.vkpack')
        rows = [(v, stage_of.get(v, '?'), answers_of.get(v, ''), fin[v]['sha1']) for v in res['in_seed']]
        res['variants_added'] = [r[0] for r in add_variants(a.fill_variants, rows)]
    code, last = fill_step(a, 'fcm', ['fill-commit', tag])
    if code:
        say(f'fill-commit: {last} (the journal stays on the volume)')
    say(f'fill {tag}: {len(res["translated"])} translated, {sum(len(v) for v in res["failed"].values())} failed; {len(res["in_seed"])} in the '
        f'seed, {len(res["shadowed"])} covered by an earlier row, {len(res["invalid"])} invalid; {len(res["variants_added"])} rows added to {a.fill_variants}')
    return done(0)


# ---------------------------------------------------------------- --all

def run_all(a):
    t0 = time.monotonic()
    if plan(a):
        return 1
    if translate(a, BUILD / 'plan', 'main', fresh=not a.resume):
        return 1
    if check(a):
        return 1
    if not a.sample:
        if gbuffer(a):
            say('gbuffer: not complete; the seed goes on without the G-buffer variants')
        elif variants(a, FILL_VARIANTS):
            say('variants: not complete (see variants.json); the seed goes on without them')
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


def env_int(name):
    return int(os.environ[name]) if os.environ.get(name) else None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for s in ('plan', 'translate', 'check', 'audit', 'gbuffer', 'attrint', 'pack', 'export', 'restore', 'all'):
        ap.add_argument(f'--{s}', action='store_true')
    ap.add_argument('--variants', metavar='TSV')
    ap.add_argument('--fill', metavar='DIR', help='E3: the device shader requests in DIR into the seed on the volume')
    ap.add_argument('--fill-variants', metavar='TSV', default=str(FILL_VARIANTS), help='E3 adds the new variants here (default %(default)s)')
    ap.add_argument('--sample', type=int, default=0)
    ap.add_argument('--volume', help='the Docker volume (default KSA_SEED_VOLUME, else for --fill / --restore the one '
                                     '<build>/seed-report.json names, else ksa-seed-work)')
    ap.add_argument('--clean', action='store_true', help='remove the volume at the end')
    ap.add_argument('--resume', action='store_true', help='S3 on the existing volume: retry the chunks without a report')
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--containers', type=positive, default=env_int('KSA_SEED_CONTAINERS'))
    ap.add_argument('--services', type=positive, default=env_int('KSA_SEED_SERVICES'))
    ap.add_argument('--jobs', type=positive, default=env_int('KSA_SEED_JOBS'))
    ap.add_argument('--read-jobs', type=positive, default=env_int('KSA_SEED_READ_JOBS'))
    a = ap.parse_args(argv)
    if not a.volume:
        a.volume = os.environ.get('KSA_SEED_VOLUME') or ((a.fill or a.restore) and report_volume()) or 'ksa-seed-work'
    global DRY
    DRY = a.dry_run
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, 'reconfigure'):
            stream.reconfigure(errors='replace')
    BUILD.mkdir(parents=True, exist_ok=True); (BUILD / 'logs').mkdir(exist_ok=True)
    if not a.volume.startswith('ksa-seed-'):
        sys.exit('the volume name must start with ksa-seed- (the cleanup only touches that prefix)')
    try:
        if a.all:
            return run_all(a)
        if a.plan and plan(a):
            return 1
        if a.translate and translate(a, BUILD / 'plan', 'main', fresh=not a.resume):
            return 1
        if a.check and check(a):
            return 1
        if a.audit and not a.check and audit(a):
            return 1
        if a.gbuffer and gbuffer(a):
            return 1
        if a.attrint and attrint(a):
            return 1
        if a.variants and variants(a, a.variants):
            return 1
        if (a.pack or a.export) and pack(a, export=a.export):
            return 1
        if a.restore and restore(a):
            return 1
        if a.fill and fill(a, a.fill):
            return 1
        return 0
    finally:
        if not a.dry_run:
            cleanup(a, a.clean)


if __name__ == '__main__':
    sys.exit(main())
