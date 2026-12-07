"""Samurai Warriors 5 1.03's (Switch 1, NVN1, KTGL, title 010089A0117D4000, v196608) full shader seed for the HarmonyOS port,
translated on the PC for the default bind state (docs/DESIGN-SW5.md 7, 10 P3). Seed steps S2-S9 and E3 are Kirby's
(ksa/ksa_seed.py, ksa_seed_in_container.py: a Docker probe before each stage, a queue of chunks on a named volume, workers
that pull chunks, parallel spirv-val, the SSA pass, variants, the pack, the offline check; NVN1 keys and requests as Kirby's)
with MKW's --fork (mkw/mkw_seed.py). Seed step S1 is new: KTGL keeps its shaders as GLSLC outputs in the IDRK entries of an
AoC-style RDB (asset/release/*.rdb.bin*, asset/release/data/*.file: _S2G3000 containers and one _DOK0000) and in main, not
as BNSH (review p0-shaders.md 2, 5). The runtime looks for android/shaders/sw5196608/seed.vkpack and the loose sb-align.txt
beside it (totk_napi.c GAME_DIR).

  S1/S2 --plan    the inventory, read twice from prepared/sw5/romfs/romfs.bin through index.json (no extraction): (A) nxnative's
                  own readers, imported read-only (dm/gfx/tools/shader_split.py: idrk_entries, idrk_data, glslc_shaders,
                  glslc_section, skey, kt_gz; its idrk_shaders is those three on an mmap of a file, here the same three on a
                  byte range of romfs.bin), with a throwaway profile <prep>/nx-profile/010089A0117D4000/game.tsv (title_id,
                  modules, shader_groups, shader_note: no game content); (B) this file's own reader (b_*: the IDRK walk by
                  length, only zero padding between entries, the next entry 16-aligned within 64 KB (SW5's are all at 64 KB
                  boundaries), zlib chunks inflated whole, every entry, GLSLC outputs read through their section
                  headers; nxnative shader_split.py:330-404, 494-539 describe the same layout). Work units are byte ranges of
                  about 64 MB of one data file cut at entry boundaries, pulled by a pool of host processes at BELOW_NORMAL
                  priority; main's image (the update ExeFS) is read too. Eleven gates (design 7.3's ten; the magic count of 4
                  and gate 11 from the review of track p3), any failure stops the plan:
                   1 index.json status pass; its romfs sha256 and the whole romfs.bin's (hashed beside the readers) = expected
                   2 the two readers' sets of 64-hex keys are the same (and their output counts per entry)
                   3 keys, keys by stage, sorted-key sha256 = expected-sw5-v196608.json's shaders block
                   4 every _S2G3000 entry has at least 1 output; exactly 1 _DOK0000 entry has outputs (256); KIDS's _DOK none;
                     in every _S2G / _DOK entry and in main the GLSLC magics = the outputs reader A accepted (no magic left
                     over), an entry's outputs do not overlap and the last one ends where the entry's data ends
                   5 nxnative's key = the runtime key's first 16 hex digits; no 16-digit prefix is shared by two keys; no
                     control length (+0x20) in [0x760, 0x7cc)
                   6 the SPH's stage = the control section's stage word (+0x714); every compute shader is headerless
                   7 no unreadable entry (reader B inflates every compressed entry: a length that is not the header's counts)
                   8 LINKDATA0{,JP,TC}.BIN through their .IDX (32-byte rows): kt_gz-inflated where it opens, else the stored
                     bytes, zlib and raw deflate tried; GLSLC magic 0, _S2G 0, SPKG 0; coverage "checked / non-empty"
                   9 the 16-digit keys shared with nxnative's AoC shader_map.tsv = expected (32,602; a reader check only)
                  10 every GLSLC output's GPU code version (GLSLCversion at header +0x10: api major/minor, GPU code major/minor at
                     +0x18 / +0x1c, package; nxnative dm/host/hle_glslc.c:26 names the fields) equals its control section's
                     (+0x4 / +0x8), all <= 1.16 (design S14); the distribution = expected (recorded from S1's first full
                     run: only the bound and the header = control agreement are independent of it)
                  11 the RDB indexes (asset/release/*.rdb, _DRK0000: u32 header length, u32 0x10, u32 record count; IDRK
                     records 4-aligned, each with its file KTID +0x24, type KTID +0x28 and a location "<offset hex>@<entry
                     length hex>[#<bin>[&<part>]]" into <name>.rdb.bin<bin>[_<part>]): records walked = the header's count
                     in every index; the _S2G3000 and _DOK0000 records by index = expected (system 27,644 and 33, KIDS 6,135),
                     each locating an IDRK entry of its file KTID, type and entry length; the _S2G3000 / _DOK0000 data
                     entries no record locates = expected (0, except KIDS's 39 _DOK0000: 38 whose file KTID the index locates
                     in another entry, 1 whose KTID no record names; gate 4 reads them all: 0 outputs)
                  Then one default request per key except the 2 geometry shaders (the runtime skips stage 2, vk_shader.c), as
                  the runtime writes it (vk_shader.c request_miss: c1 and the code's end at +0x700 / +0x704, graphics code
                  from +0x30, early fragment tests only for a 0x880 control's +0x718, compute's thread group at +0x748,
                  depth_minus_w false: the game sets NEAR_IS_ZERO, design 7.4 / O5), cut into chunks
                  -> <build>/inventory/{inventory.json, keys.tsv, outputs.tsv.gz}, <build>/plan/{plan.json, chunk-NNNN.jsonl}
  S3 --translate  a fresh volume (sw5-seed-work); python:3.14 containers each take chunks and run sw5/fill_xlate_sw5_in_container.py
                  (tools/fill_xlate_nvn1_in_container.py plus a count of the translator's notes) on <services> shards, one
                  translator each (artifacts/xlate-ohos/totk_xlate: Kirby's NVN1 build with the two SW5 switches), XLATE_ENV
                  -> <build>/main-translate.json, failures.json, notes.json. With the two switches on, a note of a combined
                  handle the translator did not map (class tex_2d_combined_unmapped: design 7.4 "the gate's count") fails it
     --collect    the volume's translation reports into main-translate.json again (as the end of S3 does)
  S4 --check      capfix, spirv-val in parallel (invalid modules set aside, their rows pruned), the SSA pass, the audits (the
                  capability census against the Maleoon profile, ...), as Kirby's -> check.json, audit.json
  S5 --classify   every failed translation and every module spirv-val set aside, by error, into sw5/sw5196608-xlate-failures.tsv
                  (variant, stage, class, how it is handled, the error and its line); a failure no rule classifies fails the
                  step, and so does one only a fallback class (spirv-val:other, xlate:exception) matches unless
                  sw5/sw5196608-xlate-signoff.tsv signs it off. The txq-image-slot class needs a compute shader and its
                  translator note of a handle in c[2]'s image table. Every default compute module with that note, set aside
                  or in the seed with a kind-0 combined sampler, -> sw5/sw5196608-img-handle-cs.tsv (a kind-0 binding or
                  such a note it cannot explain fails the step)
  S6 --texbuf     the buffer-texture variants (design 7.4): the default .vv rows' texture slots counted; every key whose
                  default row lists a slot of SW5_TEXBUF_SLOTS (16-21: KTGL's light and decal lists in AoC, README.md:54)
                  gets those slots answered buffer -> sw5/sw5196608-variants.tsv
  S6b --attrint   integer vertex inputs v1 (design 7.4; Kirby's a1f755d): every default vertex module's inputs whose bits it
                  uses as an integer (all locations, not Kirby's 2 / 6 / 15) -> <build>/attrint-locations.tsv; each such key
                  gets one variant with all those inputs uint -> sw5/sw5196608-variants.tsv
     --variants TSV  the listed variants through the same workers, spirv-val and SSA, the runtime's choice checked offline
  S7 --pairs      the single-stage pairing count (design 10 P3, risk 16): each default pixel shader's input locations
                  against the output locations of the default vertex shaders -> <build>/pairs.json
  S9 --pack [--export]  pack_shader_seed.py from the volume -> <build>/shaders/sw5196608/{seed.vkpack, sb-align.txt},
                  <build>/seed-report.json; --export also <build>/loose-sw5196608.tar
  --fork BUILD    (before E3) BUILD's seed, its volume and its pack copied to a new --volume and this SW5_SEED_BUILD (mkw_seed.py's)
  E3 --fill DIR   the device's shader requests into the volume's seed (Kirby's, journaled, rolled back on failure), refused
                  unless the volume, translator, XLATE_ENV and fill script are the seed's, and for a request whose
                  depth_minus_w is not the seed's

Heavy stages wait first while KSA_YIELD_FILE exists (ksa/heavy_gate.ps1), and look again before each later stage.

Parallelism (never fixed): as Kirby's (a probe container's CPUs, MemAvailable, load; docker stats of the containers not ours;
the PC's own load), and then only SW5_SEED_SHARE of it (default 0.5: the machine is shared with other work): busy =
max(ceil(load1), others' CPUs, ceil(cpus * PC load)); free = max(4, min(cpus - busy, cpus * share)); budget =
min(MemAvailable - 2048 MiB, MemAvailable * share); translators T = max(4, min(free, budget // 300)); containers = max(1, T // 4)
with 4 translators each; spirv-val / SSA / audit processes = max(2, min(free, budget // 200)). S1's host processes:
clamp(32 * (1 - load) * share, 4, 12), at most 1 per 600 MiB free. --containers / --services / --jobs / --read-jobs (or
SW5_SEED_CONTAINERS / _SERVICES / _JOBS / _READ_JOBS) replace the probe.

usage (from the SW5 worktree, Python 3.12 of PATH with lz4; -B: nothing may write __pycache__ into the totk-android
checkout or nxnative):
  python -B native-harmonyos/sw5/sw5_seed.py --all [--clean]     (S1-S9: texbuf and attrint variants, the export)
  python -B native-harmonyos/sw5/sw5_seed.py --plan | --translate | --collect | --check | --classify | --texbuf | --attrint |
                                             --variants TSV | --pairs | --pack [--export]
  python -B native-harmonyos/sw5/sw5_seed.py --fork <built seed's build> --volume sw5-seed-<new> [--fill DIR]
  options: --sample N (N shaders of each stage: a trial), --no-export (--all without the loose tar), --volume NAME (default SW5_SEED_VOLUME, else the one
           <build>/seed-report.json names for --fill / --restore, else sw5-seed-work), --clean, --resume, --dry-run,
           --containers/--services/--jobs/--read-jobs N
  SW5_PREP (default prepared/sw5 of this tree), SW5_SEED_BUILD (default <prep>/seed-build), SW5_ROMFS (<prep>/romfs),
  SW5_MAIN (<prep>/update/exefs/main), SW5_XLATE (artifacts/xlate-ohos/totk_xlate), SW5_SPIRV_CROSS (<build>/spirv-cross/
  spirv-cross), SW5_VK_PROFILE (the device's Vulkan profile for the capability census; default artifacts/runs/vk-profile.json,
  the device part of the census skipped when missing), SW5_EXPECTED (assets/expected-sw5-v196608.json), SW5_XLATE_GATES=0 (a control without the two
  SW5 switches: seed_check_sw5.py refuses a seed built so), SW5_TEXBUF_SLOTS (16-21), SW5_SEED_SHARE (0.5), SW5_DOCKER_STAGE
  (optional, a fallback for when Docker Desktop stops sharing a drive: the containers' read-only folders are copied to a
  folder on a drive it still shares and mounted from there; the build must be on that drive), NXNATIVE (default nxnative
  beside this project), SW5_VARIANTS, SW5_FAILURES_TSV, SW5_IMG_HANDLE_TSV (other copies of the three lists below: the
  variants list S6 / S6b / --all rewrite and translate and --fill adds to, and the two lists S5 writes; a build that must
  leave the project as it is gives copies, as NX2Harmony does; seed_check_sw5.py reads the same names).
Everything it writes is game-derived and stays under prepared/ and the Docker volume (ignored by git), except the three
lists in this folder (sw5196608-variants.tsv, sw5196608-xlate-failures.tsv, sw5196608-img-handle-cs.tsv: keys, answers,
error classes and lines, slots)."""
import sys
sys.dont_write_bytecode = True   # nxnative is imported from its own checkout (read-only for this project)
import argparse, concurrent.futures as cf, gzip, hashlib, json, math, os, re, shutil, struct, subprocess, threading, time, zlib   # noqa: E402
from collections import Counter, defaultdict   # noqa: E402
from pathlib import Path   # noqa: E402

HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1]
MN = HERE.parent
sys.path.insert(0, str(MN))
from ohos_env import UPSTREAM, docker_path   # noqa: E402  (also loads local.ohos.ps1: KSA_YIELD_FILE)
sys.path.insert(0, str(UPSTREAM / 'games' / 'totk' / 'scripts'))
import prepare_shader_seed as pss   # noqa: E402  (suffix)

VERSION = 'sw5196608'
TITLE = '010089A0117D4000'
PREP = Path(os.environ['SW5_PREP']) if os.environ.get('SW5_PREP') else PORT / 'prepared' / 'sw5'
ROMFS = Path(os.environ['SW5_ROMFS']) if os.environ.get('SW5_ROMFS') else PREP / 'romfs'
MAIN_NSO = Path(os.environ['SW5_MAIN']) if os.environ.get('SW5_MAIN') else PREP / 'update' / 'exefs' / 'main'
NXNATIVE = Path(os.environ.get('NXNATIVE') or PORT.parent / 'nxnative')   # NX2Harmony sets it; else nxnative beside this project
NX_PROFILE = Path(os.environ['SW5_NX_PROFILE']) if os.environ.get('SW5_NX_PROFILE') else PREP / 'nx-profile' / TITLE
AOC_MAP = NXNATIVE / 'dm' / 'games' / '01002B00111A2000' / 'shader_map.tsv'
BUILD = Path(os.environ['SW5_SEED_BUILD']).resolve() if os.environ.get('SW5_SEED_BUILD') else PREP / 'seed-build'
EXPECTED = Path(os.environ['SW5_EXPECTED']) if os.environ.get('SW5_EXPECTED') else PORT / 'assets' / 'expected-sw5-v196608.json'
# Kirby's NVN1 translator (Z-A's a728ad55: TOTK's plus TOTK_XLATE_DRAW_PARAMS) rebuilt with xlate/xlate_edits.py's two SW5
# switches (TOTK_XLATE_COMBINED_TEX, TOTK_XLATE_REG_OFFSET); with both unset it rebuilds Kirby's seed byte for byte (4.5 c5)
XLATE = Path(os.environ['SW5_XLATE']) if os.environ.get('SW5_XLATE') else PORT / 'artifacts' / 'xlate-ohos' / 'totk_xlate'
XLATE_SHA256 = 'bfacfb67b609e949303cdb1bb0da4aad81640318b9fd4e3611262721d0abd853'
SPIRV_CROSS = Path(os.environ['SW5_SPIRV_CROSS']) if os.environ.get('SW5_SPIRV_CROSS') else BUILD / 'spirv-cross' / 'spirv-cross'
# the device's Vulkan profile (a vk-profile-<time>.json the Z-A port's device runs wrote); without one the census's device
# part is skipped (audit: census_skipped), the capabilities it does not know still fail it
VK_PROFILE = Path(os.environ.get('SW5_VK_PROFILE') or PORT / 'artifacts' / 'runs' / 'vk-profile.json')
# nvnDeviceSetDepthMode(dev, NEAR_IS_ZERO) right after the device is made (O5, docs/review/p1a-frame-nvn-threads.md): the
# seed is translated near = 0; E3 refuses a request that says otherwise (then the whole seed would be translated again)
DEPTH_MINUS_W = os.environ.get('SW5_DEPTH_MINUS_W', '0') != '0'
ANSWERS = dict(attr={}, fout={}, img={}, tex={})
SUFFIX = pss.suffix(ANSWERS)   # b7530f698e76, the runtime's default variant
IMAGE, TOOLS = 'python:3.14', 'nativegames-tools:1'   # TOOLS: spirv-val, spirv-opt
VSEED = f'/work/seed/{VERSION}'
CHUNK_UNITS = 8
SERVICE_MIB, TOOL_MIB, RESERVE_MIB, READER_MIB = 300, 200, 2048, 600
SHARE = float(os.environ.get('SW5_SEED_SHARE') or 0.5)
ENV = dict(os.environ, MSYS_NO_PATHCONV='1', PYTHONDONTWRITEBYTECODE='1')
FILL = 'fill_xlate_sw5_in_container.py'   # in this folder (mounted at /sw5)
# Kirby's XLATE_ENV and the two SW5 switches (design 7.4): combined handles get their slot's type; register texel offsets
XLATE_ENV = dict(TOTK_XLATE_SB_ALIGN='256', TOTK_VK_DEPS='queried', TOTK_XLATE_DRAW_PARAMS='1')
if os.environ.get('SW5_XLATE_GATES', '1') != '0':
    XLATE_ENV.update(TOTK_XLATE_COMBINED_TEX='1', TOTK_XLATE_REG_OFFSET='1')
# the tracked lists, or copies (SW5_VARIANTS, SW5_FAILURES_TSV) that --all / --texbuf / --attrint / --classify / --fill write
# instead
FILL_VARIANTS = Path(os.environ['SW5_VARIANTS']).resolve() if os.environ.get('SW5_VARIANTS') else HERE / f'{VERSION}-variants.tsv'
FAILURES_TSV = (Path(os.environ['SW5_FAILURES_TSV']).resolve() if os.environ.get('SW5_FAILURES_TSV')
                else HERE / f'{VERSION}-xlate-failures.tsv')
TEXBUF_SLOTS = [int(x) for x in re.split(r'[ ,]+', os.environ.get('SW5_TEXBUF_SLOTS') or '16 17 18 19 20 21') if x]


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


def u32(d, o):
    return struct.unpack_from('<I', d, o)[0]


def wait_heavy(what):
    flag = os.environ.get('KSA_YIELD_FILE')
    if not flag:
        return
    t0, said = time.monotonic(), False
    while Path(flag).exists():
        if not said:
            say(f'{what}: waiting, the other project is benchmarking ({flag} exists)'); said = True
        time.sleep(15)
    if said:
        log_event('yield', dict(stage=what, seconds=round(time.monotonic() - t0)))


def below_normal():
    if os.name == 'nt':
        try:
            import ctypes
            k = ctypes.windll.kernel32
            k.SetPriorityClass(k.GetCurrentProcess(), 0x4000)
        except (OSError, AttributeError):
            pass


# ---------------------------------------------------------------- S1: shared definitions

IDRK, PDRK = b'IDRK0000', b'PDRK0000'
GLSLC_MAGIC = b'\x91\x68\x86\x19'
CTL_MAGIC, GFX_MAGIC, CS_MAGIC = bytes.fromhex('34127698'), bytes.fromhex('78563412'), bytes.fromhex('79563412')
G2S, DOK, SPKG = b'_S2G', b'_DOK', b'SPKG'
TYPE_G2S, TYPE_DOK = 0x7bcd279f, 0x20a6a0bb   # the entries' type KTID (+0x28), review p0-shaders.md 2.3
STAGE_WORD = {0: 'vs', 1: 'ps', 2: 'gs', 5: 'cs'}   # the control section's stage (+0x714), vk_shader.c ctl_nvn_stage
UNIT_BYTES = 64 << 20
HEAD_BYTES = 1 << 16   # an entry bigger than a unit: its header and this much of its data first
PAD_MAX = 0x10000   # zero padding between two entries: at most to the next 64 KB boundary


def ctl_key_len(ctl):
    """vk_shader.c ctl_key_len: the control's own length (+0x20) when it is in [0x7cc, 0x880), else 0x880"""
    n = u32(ctl, 0x20)
    return n if 0x7cc <= n < 0x880 else 0x880


def runtime_key(ctl, code):
    """vk_shader.c: sha256(control[0:ctl_key_len] + code[0:control + 0x704])"""
    return hashlib.sha256(ctl[:ctl_key_len(ctl)] + code[:u32(ctl, 0x704)]).hexdigest()


_SS = None


def nx():
    """nxnative's shader_split.py, imported read-only with the throwaway profile (DM_GAME as a path: dm/games/game.py
    find_dir takes a name with a path separator as it is; DM_GAMES_DIR splits at ':' and cannot hold D:\\...)"""
    global _SS
    if _SS is None:
        if not (NX_PROFILE / 'game.tsv').is_file():
            raise SystemExit(f'{NX_PROFILE / "game.tsv"} is missing (sw5_seed.py --plan writes it)')
        os.environ['DM_GAME'] = str(NX_PROFILE)
        sys.path.insert(0, str(NXNATIVE / 'dm' / 'gfx' / 'tools'))
        import shader_split   # noqa: E402
        _SS = shader_split
    return _SS


def write_nx_profile():
    """the throwaway profile shader_split.py needs at import (review p0-shaders.md 5.2 A): no game content"""
    NX_PROFILE.mkdir(parents=True, exist_ok=True)
    text = ('# Throwaway nxnative profile for native-harmonyos/sw5/sw5_seed.py (Samurai Warriors 5 1.03, KTGL, NVN1): only what\n'
            '# dm/gfx/tools/shader_split.py reads at import. No game content.\n'
            f'title_id\t{TITLE}\nmodules\tmain subsdk0 subsdk1 sdk\n'
            'shader_groups\t/asset/release/system.rdb=system /asset/release/KIDSSystemResource.rdb=kids\n'
            'shader_note\tSW5 1.03 (v196608), read by sw5_seed.py S1\n')
    p = NX_PROFILE / 'game.tsv'
    if not p.is_file() or p.read_text(encoding='utf-8') != text:
        p.write_text(text, encoding='utf-8', newline='\n')


# ---------------------------------------------------------------- S1: reader B (this file's own)
# The layout as nxnative shader_split.py:494-539 (IDRK) and :330-404 (GLSLC) describe it, read another way: entries walked
# by their lengths with only zero padding between them, the next entry 16-aligned within 64 KB (no search past that; SW5's
# padding all ends at 64 KB boundaries), every zlib chunk inflated to its end, GLSLC outputs only through their section
# headers (nxnative reads the control section after the magic first).

def b_entry_heads(d, base=0):
    """the IDRK entries of a data file's bytes d (d[0] is file offset base): [(offset in d, entry length, stored length,
    length, type KTID, flags)], and a problem string or None. A data file may start with a 16-byte PDRK header."""
    o, out = 0, []
    if base == 0 and d[:8] == PDRK:
        o = 16
    while o < len(d):
        if d[o:o + 8] != IDRK:   # zero padding to the next entry, which starts 16-aligned within 64 KB (SW5: at 64 KB boundaries)
            nxt = d.find(IDRK, o, o + PAD_MAX + 8)
            if nxt < 0 and not any(d[o:]):   # zeros to the end of the range
                break
            if nxt < 0 or (base + nxt) % 16 or any(d[o:nxt]):
                return out, f'no IDRK entry at {base + o:#x} (next {nxt if nxt < 0 else base + nxt:#x})'
            o = nxt; continue
        if o + 0x30 > len(d):
            return out, f'entry header at {base + o:#x} cut'
        esz, csz, length = struct.unpack_from('<QQQ', d, o + 8)
        typ, flags = struct.unpack_from('<II', d, o + 0x28)
        if esz < 0x30 or csz > esz - 0x30:
            return out, f'entry at {base + o:#x}: entry length {esz:#x}, stored {csz:#x}'
        out.append((o, esz, csz, length, typ, flags))
        o += esz
    return out, None


def b_inflate(d, a, b, flags):
    """an entry's data: stored (flags 0), or zlib chunks (0x100000: u32 stored length + one zlib stream, at most 16 KB each,
    a zero length ends) -> bytes; ValueError for anything else"""
    if flags == 0:
        return bytes(d[a:b])
    if flags != 0x100000:
        raise ValueError(f'flags {flags:#x}')
    out, p = [], a
    while True:
        if p + 4 > b:
            raise ValueError('chunk list runs past the entry')
        cs = u32(d, p); p += 4
        if not cs:
            break
        if p + cs > b:
            raise ValueError(f'chunk of {cs:#x} bytes runs past the entry')
        z = zlib.decompressobj()
        c = z.decompress(d[p:p + cs])
        if not z.eof or z.unused_data or len(c) > 0x4000:
            raise ValueError(f'chunk at +{p - a:#x}: {len(c)} bytes, end {z.eof}')
        out.append(c); p += cs
    return b''.join(out)


def b_glslc(x):
    """GLSLC outputs (magic 0x19866891) by their section headers: +0x44 the output's length, +0x4c the section count, section
    i's header at +0x90 + 0x90 i = {size, data offset, type (0: GPU code)}, a GPU code header's +0x30 control offset, +0x34
    code offset, +0x38 code length, +0x3c control length (from the section's data). -> [(output offset, control, code)]
    for the outputs of one GPU code section that pass control magic and +0x704 = code length; outputs follow each other"""
    out, p = [], x.find(GLSLC_MAGIC)
    while p >= 0:
        nxt = p + 4
        if p + 0x90 <= len(x):
            size, nsec = u32(x, p + 0x44), u32(x, p + 0x4c)
            if 0 < nsec <= 16 and 0x90 * (nsec + 1) <= size <= len(x) - p:
                gpu = []
                for i in range(nsec):
                    s = p + 0x90 + 0x90 * i
                    ssz, soff, typ = struct.unpack_from('<3I', x, s)
                    if typ:
                        continue
                    co, ko, kn, cn = struct.unpack_from('<4I', x, s + 0x30)
                    if soff + ssz > size or co + cn > ssz or ko + kn > ssz:
                        gpu = None; break
                    ctl, code = x[p + soff + co:p + soff + co + cn], x[p + soff + ko:p + soff + ko + kn]
                    gpu.append((ctl, code))
                if gpu and len(gpu) == 1 and gpu[0][0][:4] == CTL_MAGIC and len(gpu[0][0]) >= 0x760 and u32(gpu[0][0], 0x704) == len(gpu[0][1]):
                    out.append((p, gpu[0][0], gpu[0][1]))
                    nxt = p + size
        p = x.find(GLSLC_MAGIC, nxt)
    return out


# ---------------------------------------------------------------- S1: the work units and the worker

def plan_units(romfs_bin, rows, entries=None):
    """rows: [(path, offset, size)] of the data files (name order) -> (units [(path, file offset, unit start, unit end,
    entries, single giant entry)], problems): each unit about UNIT_BYTES of one file, cut at entry boundaries, from the
    entries' headers only (reader B's walk). entries (a dict, gate 11): {(path, offset in the file): (entry length, file
    KTID, type KTID)} of every entry walked"""
    units, problems, pads = [], [], Counter()
    with open(romfs_bin, 'rb') as f:
        for path, off, size in rows:
            f.seek(off); head = f.read(16)
            o = 16 if head[:8] == PDRK else 0
            starts = []
            while o < size:
                f.seek(off + o); h = f.read(0x40)
                if h[:8] != IDRK:   # zero padding to the next entry (b_entry_heads' rule)
                    f.seek(off + o); w = f.read(min(size - o, PAD_MAX + 8))
                    k = w.find(IDRK)
                    if k < 0 and len(w) == size - o and not any(w):
                        break
                    if k < 0 or (o + k) % 16 or any(w[:k]):
                        problems.append(f'/{path}: no IDRK entry at {o:#x}'); break
                    pads[(o + k) % 0x10000 == 0] += 1
                    o += k; continue
                esz = struct.unpack_from('<Q', h, 8)[0]
                if esz < 0x30 or o + esz > size:
                    problems.append(f'/{path}: entry at {o:#x} of length {esz:#x} runs past the file'); break
                starts.append((o, esz))
                if entries is not None:
                    entries[(path, o)] = (esz, *struct.unpack_from('<II', h, 0x24))
                o += esz
            cur, cs = [], None
            for o, esz in starts:
                if esz > UNIT_BYTES:
                    if cur:
                        units.append((path, off, cs, o, len(cur), False)); cur = []
                    units.append((path, off, o, o + esz, 1, True)); cs = None
                    continue
                if cur and o + esz - cs > UNIT_BYTES:
                    units.append((path, off, cs, o, len(cur), False)); cur = []
                if not cur:
                    cs = o
                cur.append(o)
            if cur:
                units.append((path, off, cs, starts[-1][0] + starts[-1][1], len(cur), False))
    return units, problems, dict(padded_entries=sum(pads.values()), at_64k=pads[True], other_16=pads[False])


def group_of(path):
    """the source group of a data file, as the profile's shader_groups name them (system, kids, other)"""
    n = path.split('/')[-1]
    return 'system' if n.startswith('system.rdb.bin') else 'kids' if n.startswith('KIDSSystemResource.rdb.bin') else 'other'


def out_record(x, h, label, st, ctl, code, ss):
    """one GLSLC output's facts (reader A): key, sha16, SPH stage, control stage, control length, GPU code versions, CS header"""
    return dict(key=runtime_key(ctl, code), sha16=ss.skey(ctl, code), sph=st, word=STAGE_WORD.get(u32(ctl, 0x714), str(u32(ctl, 0x714))),
                ctl20=u32(ctl, 0x20), hdr_ver=(u32(x, h + 0x18), u32(x, h + 0x1c)), ctl_ver=(u32(ctl, 4), u32(ctl, 8)),
                api=(u32(x, h + 0x10), u32(x, h + 0x14)), cs_header=code[:4] in (CS_MAGIC, GFX_MAGIC), label=label)


def magic_facts(x, starts):
    """gate 4's completeness facts of one container's bytes x and the offsets of the outputs reader A accepted: (GLSLC
    magics in x, outputs accepted, bytes after the last output's end (+0x44 its length; None without outputs), outputs
    overlapping the one before). A magic no accepted output starts with would be an output the readers left out"""
    mags, p = 0, x.find(GLSLC_MAGIC)
    while p >= 0:
        mags += 1; p = x.find(GLSLC_MAGIC, p + 1)
    spans = sorted((h, h + u32(x, h + 0x44)) for h in starts)
    over = sum(1 for (a0, a1), (b0, _) in zip(spans, spans[1:]) if b0 < a1)
    return mags, len(starts), (len(x) - max(e for _, e in spans) if spans else None), over


def scan_unit(args):
    """one unit, both readers -> dict(a_outputs, a_entries, a_magic, a_bytes {key: (word, ctl, code, label)}, b_outputs,
    b_entries, b_stats, problems)"""
    below_normal()
    romfs_bin, (path, off, start, end, n_entries, giant), want_bytes = args
    ss = nx()
    res = dict(a_out=[], a_entries=[], a_magic=[], a_bytes={}, b_out=[], b_entries=[], b_stats=Counter(), problems=[], unit=(path, start, end))
    grp = group_of(path)
    with open(romfs_bin, 'rb') as f:
        f.seek(off + start)
        d = f.read(min(end - start, 0x30 + HEAD_BYTES) if giant else end - start)
        if giant:   # one entry bigger than a unit: only its head unless it is a shader container
            esz, csz = struct.unpack_from('<QQ', d, 8)
            flags = u32(d, 0x2c)
            a0 = esz - csz
            try:
                head = ss.idrk_data(d, a0, esz, flags, 4) if a0 + 4 <= len(d) else b''
            except BaseException as e:   # noqa: BLE001 (nxnative's red() raises SystemExit)
                head = b''; res['problems'].append(f'A /{path}#IDRK@{start + a0:#x}: head ({type(e).__name__}: {e})')
            if head in (G2S, DOK) or flags != 0:
                f.seek(off + start); d = f.read(end - start)
    # reader A: nxnative's functions on the unit's bytes (its idrk_shaders on a byte range)
    seen_a = set()
    try:
        ents = list(ss.idrk_entries(d))
    except BaseException as e:   # noqa: BLE001
        ents = []; res['problems'].append(f'A /{path}@{start:#x}: idrk_entries ({type(e).__name__}: {e})')
    for a, b, flags in ents:
        label = f'/{path}#IDRK@{start + a:#x}'
        if b > len(d):
            if not giant:
                res['problems'].append(f'A {label}: entry runs past its unit')
            continue
        try:
            head = ss.idrk_data(d, a, b, flags, 4)
            if head not in (G2S, DOK):
                continue
            x = ss.idrk_data(d, a, b, flags)
            outs = ss.glslc_shaders(x, label, need=False)
        except BaseException as e:   # noqa: BLE001
            res['problems'].append(f'A {label}: {type(e).__name__}: {e}'); continue
        res['a_entries'].append((label, head.decode(), grp, len(outs)))
        res['a_magic'].append((label, head.decode(), *magic_facts(x, [int(lab.rsplit('#GLSLC@', 1)[1], 16) for lab, *_ in outs])))
        for lab, st, ctl, code in outs:
            h = int(lab.rsplit('#GLSLC@', 1)[1], 16)
            r = out_record(x, h, lab, st, ctl, code, ss)
            r['container'] = head.decode(); r['group'] = grp
            res['a_out'].append(r)
            if want_bytes and r['key'] not in seen_a:
                seen_a.add(r['key'])
                res['a_bytes'][r['key']] = (r['word'], bytes(ctl), bytes(code), lab)
    # reader B: this file's walk, every entry inflated, GLSLC by section headers
    heads, prob = b_entry_heads(d, start)
    if prob and not giant:
        res['problems'].append(f'B /{path}: {prob}')
    st = res['b_stats']
    for o, esz, csz, length, typ, flags in heads:
        st['entries'] += 1; st[f'type {typ:#010x}'] += 1; st[f'flags {flags:#x}'] += 1
        a, b = o + esz - csz, o + esz
        label = f'/{path}#IDRK@{start + a:#x}'
        if b > len(d):   # a giant entry whose head was enough: it is stored (flags 0), its first bytes say what it is
            first = d[a:a + 8]
            st['giant_head_only'] += 1
            if flags != 0 or length != csz:   # read only in part: stored, and its length the header's
                res['problems'].append(f'B {label}: an entry read only in part with flags {flags:#x}, length {length}, stored {csz}')
            if first[:4] in (G2S, DOK, SPKG) or first[:4] == GLSLC_MAGIC:
                res['problems'].append(f'B {label}: a shader magic in an entry read only in part')
            continue
        try:
            x = b_inflate(d, a, b, flags)
        except (ValueError, zlib.error) as e:
            res['problems'].append(f'B {label}: unreadable ({e})'); st['unreadable'] += 1; continue
        if len(x) != length:
            res['problems'].append(f'B {label}: {len(x)} bytes, the header says {length}'); st['unreadable'] += 1; continue
        st['inflated_bytes'] += len(x)
        mag = x[:4]
        if mag in (G2S, DOK):
            st[f'magic {mag.decode()}'] += 1
            if (mag == G2S) != (typ == TYPE_G2S) or (mag == DOK) != (typ == TYPE_DOK):
                res['problems'].append(f'B {label}: magic {mag!r} with type {typ:#x}')
            outs = b_glslc(x)
            res['b_entries'].append((label, mag.decode(), grp, len(outs)))
            for p, ctl, code in outs:
                res['b_out'].append((runtime_key(ctl, code), (u32(x, p + 0x18), u32(x, p + 0x1c)), STAGE_WORD.get(u32(ctl, 0x714), '?')))
        else:
            if x[:4] in (SPKG, GLSLC_MAGIC) or x[:8] in (b'_S2G3000', b'_DOK0000') or typ in (TYPE_G2S, TYPE_DOK):
                res['problems'].append(f'B {label}: a shader container by magic or type outside _S2G / _DOK')
            if GLSLC_MAGIC in x:
                st['other_with_glslc_magic'] += 1   # counted: the magic is 4 bytes and may occur by chance
    return res


def nso_image(path):
    """an NSO's image (text, rodata, data at their memory offsets; LZ4 blocks) as ksa_seed.py loads it"""
    import lz4.block
    d = Path(path).read_bytes()
    if d[:4] != b'NSO0':
        sys.exit(f'{path}: not an NSO')
    flags = struct.unpack_from('<I', d, 0xc)[0]
    segs = [struct.unpack_from('<III', d, 0x10 + 0x10 * i) for i in range(3)]
    csz = struct.unpack_from('<3I', d, 0x60)
    img = bytearray(max(mo + sz for _, mo, sz in segs))
    for i, (fo, mo, sz) in enumerate(segs):
        raw = d[fo:fo + csz[i]]
        seg = lz4.block.decompress(raw, uncompressed_size=sz) if flags >> i & 1 else raw[:sz]
        if len(seg) != sz:
            sys.exit(f'{path}: segment {i} is {len(seg)} bytes, the header says {sz}')
        img[mo:mo + sz] = seg
    return bytes(img)


def linkdata_gate(romfs_bin, files):
    """gate 8: LINKDATA0{,JP,TC}.BIN through their .IDX (32-byte rows {offset, inflated length, stored length, compressed};
    nxnative's linkdata_index does not map these names, review p0-mac-aoc.md 4.9). Each non-empty row: kt_gz (nxnative) where
    it opens, else zlib and raw deflate tried, else the stored bytes as they are (their first 8 bytes and the whole of them
    searched). -> record"""
    ss = nx()
    by = {r[0]: r for r in files}
    rec = dict(archives={}, rows=0, nonempty=0, checked=0, kt_gz=0, zlib=0, deflate=0, stored=0, unchecked=[], glslc=0, s2g=0, spkg=0,
               first8_shader=0)
    with open(romfs_bin, 'rb') as f:
        for name in sorted(p for p in by if re.fullmatch(r'LINKDATA0[A-Z]*\.BIN', p)):
            idx_name = name[:-4] + '.IDX'
            if idx_name not in by:
                rec['unchecked'].append(f'{name}: no {idx_name}'); continue
            _, ioff, isz = by[idx_name]; _, boff, bsz = by[name]
            f.seek(ioff); idx = f.read(isz)
            f.seek(boff); blob = f.read(bsz)
            n = len(idx) // 32
            a = dict(rows=n, nonempty=0, kt_gz=0, zlib=0, deflate=0, stored=0, unchecked=0)
            for i in range(n):
                o, inflated, stored, comp = struct.unpack_from('<QQQQ', idx, i * 32)
                if not inflated:
                    continue
                a['nonempty'] += 1
                raw = blob[o:o + (stored if comp else inflated)]
                if len(raw) != (stored if comp else inflated):
                    rec['unchecked'].append(f'{name}#{i}: row past the archive ({o:#x} + {stored if comp else inflated:#x})'); a['unchecked'] += 1; continue
                datas, how = [], None
                z = ss.kt_gz(raw) if comp else None
                if z is not None:
                    datas, how = [z], 'kt_gz'
                else:
                    for kind, wbits in (('zlib', 15), ('deflate', -15)):
                        try:
                            zz = zlib.decompressobj(wbits); y = zz.decompress(raw)
                            if zz.eof and len(y) == inflated:
                                datas, how = [y], kind; break
                        except zlib.error:
                            pass
                if how is None and (not comp or stored == inflated):
                    how = 'stored'   # not compressed, or flagged but as long as its data (kt_gz adds a header): the bytes as they are
                rec['first8_shader'] += raw[:4] in (G2S, DOK, SPKG, GLSLC_MAGIC)
                datas.append(raw)   # the stored bytes are searched too, in any case
                for y in datas:
                    rec['glslc'] += y.count(GLSLC_MAGIC); rec['s2g'] += y.count(b'_S2G3000'); rec['spkg'] += y.count(SPKG)
                if how:
                    a[how] += 1
                else:
                    a['unchecked'] += 1
                    rec['unchecked'].append(f'{name}#{i}: stored {stored} B, inflated {inflated} B, compressed {comp}: no decoder opens it')
            rec['archives'][name] = a
            for k in ('rows', 'nonempty', 'kt_gz', 'zlib', 'deflate', 'stored'):
                rec[k] += a[k]
    rec['checked'] = rec['kt_gz'] + rec['zlib'] + rec['deflate'] + rec['stored']
    rec['coverage'] = f'{rec["checked"]} / {rec["nonempty"]}'
    return rec


DRK = b'_DRK0000'
LOCATION = re.compile(rb'([0-9a-f]+)@([0-9a-f]+)(?:#([0-9a-f]+)(?:&([0-9a-f]+))?)?')
SHADER_TYPES = {TYPE_G2S: 'g2s', TYPE_DOK: 'dok'}


def rdb_index_gate(romfs_bin, files, entries):
    """gate 11: the RDB indexes (asset/release/<name>.rdb) against the data entries reader B's walk saw (entries
    {(path, offset): (entry length, file KTID, type KTID)}, plan_units). An index: '_DRK0000', u32 header length (the first
    record), u32 0x10, u32 record count; IDRK records 4-aligned with zero padding, each 'IDRK0000', u64 record length, u64
    location length, u64 data length, u32, u32 file KTID (+0x24), u32 type KTID (+0x28), u32 flags, parameter words, then
    the location: '<entry offset hex>@<entry length hex>[#<bin>[&<part>]]' and a 0 into <name>.rdb.bin<bin>[_<part>]
    (no location: the data is elsewhere or not in this RomFS; only other types have none). -> record"""
    by = {p: (off, size) for p, off, size in files}
    file_of = {}   # data/0x<KTID>.file entries by file KTID (a record without a location may name one)
    for (p, o), (esz, fid, typ) in entries.items():
        if p.startswith('asset/release/data/'):
            file_of[fid] = p
    rec = dict(indexes={}, records=0, located=0, located_found=0, located_missing_bin=0, located_no_entry=0, located_other_entry=0,
               no_location=0, no_location_file=0, unparsed=0, problems=[], shader_records={}, shader_unlocated=[], unreferenced={},
               unreferenced_fid_elsewhere={})
    referenced, named_files = set(), set()
    with open(romfs_bin, 'rb') as f:
        for name in sorted(p for p in by if p.startswith('asset/release/') and p.endswith('.rdb')):
            off, size = by[name]
            f.seek(off); d = f.read(size)
            stem = name[len('asset/release/'):-len('.rdb')]
            ix = Counter()
            if d[:8] != DRK or size < 0x20:
                rec['problems'].append(f'/{name}: not an _DRK0000 index'); continue
            first, _, count = struct.unpack_from('<III', d, 8)
            o, n = first, 0
            while o < size:
                if d[o:o + 8] != IDRK or o + 0x30 > size:
                    rec['problems'].append(f'/{name}: no IDRK record at {o:#x} (record {n})'); break
                rs, ls, _ = struct.unpack_from('<QQQ', d, o + 8)
                fid, typ = struct.unpack_from('<II', d, o + 0x24)
                if rs < 0x30 or ls > rs - 0x30 or o + rs > size:
                    rec['problems'].append(f'/{name}: record {n} at {o:#x}: length {rs:#x}, location {ls:#x}'); break
                n += 1
                kind = SHADER_TYPES.get(typ)
                if kind:
                    ix[kind] += 1
                loc = d[o + rs - ls:o + rs].rstrip(b'\0')
                if not loc:
                    rec['no_location'] += 1
                    if fid in file_of:
                        named_files.add(fid)
                    if kind:
                        rec['shader_unlocated'].append(f'/{name} record {n - 1}: {kind} without a location')
                else:
                    m = LOCATION.fullmatch(loc)
                    if not m:
                        rec['unparsed'] += 1
                        rec['problems'].append(f'/{name} record {n - 1}: location {len(loc)} bytes not "<hex>@<hex>[#<bin>[&<part>]]"')
                    else:
                        rec['located'] += 1
                        eo, el = int(m.group(1), 16), int(m.group(2), 16)
                        data = f'{name}.bin' + (m.group(3).decode() if m.group(3) else '') + ('_' + m.group(4).decode() if m.group(4) else '')
                        e = entries.get((data, eo))
                        if data not in by:
                            rec['located_missing_bin'] += 1   # a bin this RomFS does not have (CharacterEditor's .bin3 ...)
                            if kind:
                                rec['shader_unlocated'].append(f'/{name} record {n - 1}: {kind} in /{data}, not in the RomFS')
                        elif e is None:
                            rec['located_no_entry'] += 1
                            rec['problems'].append(f'/{name} record {n - 1}: no entry at /{data} {eo:#x}')
                        elif e != (el, fid, typ):
                            rec['located_other_entry'] += 1
                            rec['problems'].append(f'/{name} record {n - 1}: the entry at /{data} {eo:#x} has length {e[0]:#x}, KTID {e[1]:#x}, '
                                                   f'type {e[2]:#x}; the record {el:#x}, {fid:#x}, {typ:#x}')
                        else:
                            rec['located_found'] += 1
                            referenced.add((data, eo))
                end = o + rs
                o = (end + 3) & ~3
                if any(d[end:min(o, size)]):
                    rec['problems'].append(f'/{name}: nonzero padding after record {n - 1}')
            if n != count:
                rec['problems'].append(f'/{name}: {n} records walked, the header says {count}')
            rec['records'] += n
            rec['indexes'][stem] = dict(records=n, header_count=count, **ix)
            for kind in ('g2s', 'dok'):
                if ix[kind]:
                    rec['shader_records'].setdefault(kind, {})[stem] = ix[kind]
    fids_located = {entries[k][1] for k in referenced}
    for (p, o), (esz, fid, typ) in sorted(entries.items()):
        kind = SHADER_TYPES.get(typ)
        if kind and (p, o) not in referenced:
            stem = p[len('asset/release/'):].split('.rdb')[0]
            rec['unreferenced'].setdefault(kind, Counter())[stem] += 1
            rec['unreferenced_fid_elsewhere'].setdefault(kind, Counter())[stem] += fid in fids_located
    rec['unreferenced'] = {k: dict(v) for k, v in rec['unreferenced'].items()}
    rec['unreferenced_fid_elsewhere'] = {k: dict(v) for k, v in rec['unreferenced_fid_elsewhere'].items()}
    rec['no_location_file'] = len(named_files)
    rec['data_entries'] = len(entries)
    rec['data_entries_referenced'] = len(referenced) + len(named_files)
    return rec


def hash_romfs(path, out):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 24), b''):
            h.update(b)
    out['sha256'] = h.hexdigest()


def read_jobs(a):
    if a.read_jobs:
        return a.read_jobs, None, None
    load, free = probe_host()
    j = max(4, min(12, round(32 * (1 - load / 100) * SHARE)))
    return max(1, min(j, int(free * 1024 // READER_MIB))), load, free


def expected_shaders():
    try:
        return json.loads(EXPECTED.read_text(encoding='utf-8')).get('shaders') or {}
    except (OSError, ValueError):
        return {}


def keys_sha(keys):
    """the sorted keys one a line ('\\n'-joined and ended), sha256 (review p0-shaders.md 3, keyhash.py)"""
    return hashlib.sha256(''.join(k + '\n' for k in sorted(keys)).encode()).hexdigest()


def collect(romfs_bin, units, img, procs):
    """both readers over main's image and the units (in name order; procs 0: in this process) -> (d for gates(): a_out,
    a_entries, b_out, b_entries, b_stats, problems, main_counts; {key: (stage, control, code, first source)})"""
    ss = nx()
    # main first (shader_split.py records it so: its source column), both readers
    a_out, a_entries, a_magic, b_out, b_entries, problems = [], [], [], [], [], []
    b_stats = Counter()
    shaders = {}
    for lab, st, ctl, code in ss.glslc_shaders(img, 'main', need=False):
        h = int(lab.rsplit('#GLSLC@', 1)[1], 16)
        r = out_record(img, h, lab, st, ctl, code, ss); r['container'] = 'main'; r['group'] = 'main'
        a_out.append(r)
        shaders.setdefault(r['key'], (r['word'], bytes(ctl), bytes(code), lab))
    for p, ctl, code in b_glslc(img):
        b_out.append((runtime_key(ctl, code), (u32(img, p + 0x18), u32(img, p + 0x1c)), STAGE_WORD.get(u32(ctl, 0x714), '?')))
    main_counts = dict(a=len(a_out), b=len(b_out), magics=magic_facts(img, [])[0])
    with (cf.ProcessPoolExecutor(max_workers=procs) if procs else _InProcess()) as ex:
        for res in ex.map(scan_unit, [(romfs_bin, u, True) for u in units]):
            a_out += res['a_out']; a_entries += res['a_entries']; a_magic += res['a_magic']; b_out += res['b_out']; b_entries += res['b_entries']
            b_stats.update(res['b_stats']); problems += res['problems']
            for k, v in res['a_bytes'].items():   # units in name order: the first source in name order wins
                shaders.setdefault(k, v)
    return dict(a_out=a_out, a_entries=a_entries, a_magic=a_magic, b_out=b_out, b_entries=b_entries, b_stats=b_stats, problems=problems,
                main_counts=main_counts), shaders


class _InProcess:
    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False

    def map(self, f, it):
        return map(f, it)


def aoc_keys():
    """the 16-hex keys of nxnative's AoC shader_map.tsv (gate 9)"""
    aoc = set()
    for line in AOC_MAP.read_text(encoding='utf-8', errors='replace').splitlines():
        f = line.split('\t')
        if len(f) == 5 and len(f[3]) == 16 and not line.startswith('#'):
            aoc.add(f[3])
    return aoc


def gates(d, exp_all, aoc, sample=False):
    """the eleven gates over what the readers collected (d: a_out, a_entries, a_magic, b_out, b_entries, b_stats, problems, ld, index,
    rsha, main_counts, word {key: control stage}, rdb) -> (passed, {gate: bool}, {gate: values}, by_stage). sw5_seed_selftest.py
    breaks what each gate guards and checks that gate, and only it, fails"""
    a_out, a_entries, b_out, b_entries, b_stats = d['a_out'], d['a_entries'], d['b_out'], d['b_entries'], d['b_stats']
    problems, ld, index, rsha, main_counts = d['problems'], d['ld'], d['index'], d['rsha'], d['main_counts']
    exp = exp_all.get('shaders') or {}
    a = argparse.Namespace(sample=sample)
    g, ex_ = {}, {}
    keys_a = {r['key'] for r in a_out}
    keys_b = {k for k, _, _ in b_out}
    by_stage = dict(sorted(Counter(d['word'][k] for k in keys_a).items()))
    # 1
    g['1_romfs'] = index.get('status') == 'pass' and index.get('romfs_sha256') == exp_all['romfs']['romfs_sha256'] and (a.sample or rsha == exp_all['romfs']['romfs_sha256'])
    ex_['1_romfs'] = dict(status=index.get('status'), index_sha256=index.get('romfs_sha256'), file_sha256=rsha, expected=exp_all['romfs']['romfs_sha256'])
    # 2
    per_entry_a = {lab: n for lab, *_m, n in a_entries}
    per_entry_b = {lab: n for lab, *_m, n in b_entries}
    entry_diff = sorted(k for k in set(per_entry_a) | set(per_entry_b) if per_entry_a.get(k) != per_entry_b.get(k))
    g['2_readers'] = keys_a == keys_b and len(a_out) == len(b_out) and not entry_diff and main_counts['a'] == main_counts['b']
    ex_['2_readers'] = dict(keys_a=len(keys_a), keys_b=len(keys_b), only_a=sorted(keys_a - keys_b)[:8], only_b=sorted(keys_b - keys_a)[:8],
                            outputs_a=len(a_out), outputs_b=len(b_out), entries_differ=len(entry_diff), entry_examples=entry_diff[:8], main=main_counts)
    # 3
    ksha = keys_sha(keys_a)
    psha = keys_sha({k[:16] for k in keys_a})
    g['3_expected'] = (bool(exp) and len(keys_a) == exp.get('keys') and by_stage == exp.get('by_stage') and ksha == exp.get('sorted_keys_sha256')
                       and psha == exp.get('sorted_prefix16_sha256') and len(a_out) == exp.get('glslc_outputs'))
    ex_['3_expected'] = dict(keys=len(keys_a), by_stage=by_stage, sorted_keys_sha256=ksha, sorted_prefix16_sha256=psha, glslc_outputs=len(a_out),
                             expected={k: exp.get(k) for k in ('keys', 'by_stage', 'sorted_keys_sha256', 'sorted_prefix16_sha256', 'glslc_outputs')})
    # 4
    cont = defaultdict(lambda: dict(entries=0, with_outputs=0, outputs=0, keys=set()))
    for lab, magic, grp, n in a_entries:
        c = cont[f'{magic}3000' if magic == '_S2G' else f'{magic}0000 {grp}']
        c['entries'] += 1; c['with_outputs'] += n > 0; c['outputs'] += n
    for r in a_out:
        cname = 'main' if r['container'] == 'main' else f'{r["container"]}3000' if r['container'] == '_S2G' else f'{r["container"]}0000 {r["group"]}'
        cont[cname]['keys'].add(r['key'])
        if cname == 'main':
            cont['main']['outputs'] += 1
    containers = {k: dict(v, keys=len(v['keys'])) for k, v in sorted(cont.items())}
    s2g = containers.get('_S2G3000', {})
    dok_sys = containers.get('_DOK0000 system', {})
    dok_kids = containers.get('_DOK0000 kids', {})
    other_dok = {k: v for k, v in containers.items() if k.startswith('_DOK0000') and k not in ('_DOK0000 system', '_DOK0000 kids') and v['outputs']}
    # completeness (review of track p3): every GLSLC magic in a container or in main starts an output reader A accepted,
    # an entry's outputs do not overlap and run to the end of its data
    am = d.get('a_magic') or []
    mag = Counter()
    for lab, magic, m, n, after, over in am:
        mag[f'{magic} magics'] += m; mag[f'{magic} accepted'] += n; mag[f'{magic} overlapping'] += over
        mag[f'{magic} entries with bytes after the last output'] += bool(n and after)
    left = sorted(lab for lab, _, m, n, _, _ in am if m != n)
    tail = sorted(lab for lab, _, _, n, after, _ in am if n and after)
    over = sorted(lab for lab, *_, o in am if o)
    main_left = main_counts.get('magics', main_counts['a']) - main_counts['a']
    complete = not left and not tail and not over and main_left == 0 and len(am) == len(a_entries)
    # the counts themselves (27,644 entries, 256 outputs of the one _DOK0000 with outputs, ...) are the expected file's
    g['4_containers'] = (s2g.get('entries', 0) > 0 and s2g.get('with_outputs') == s2g.get('entries') and dok_sys.get('with_outputs') == 1
                         and dok_kids.get('outputs', 0) == 0 and not other_dok and complete)
    if exp.get('containers') and not a.sample:
        g['4_containers'] = g['4_containers'] and all(containers.get(k, {}).get(f) == v.get(f) for k, v in exp['containers'].items() for f in v)
    ex_['4_containers'] = dict(containers=containers, expected=exp.get('containers'), other_dok_with_outputs=other_dok,
                               magics=dict(sorted(mag.items()), main=main_counts.get('magics'), main_accepted=main_counts['a']),
                               entries_with_magics_left=len(left), left_examples=left[:8], entries_with_tail=len(tail), tail_examples=tail[:8],
                               entries_with_overlap=len(over), overlap_examples=over[:8])
    # 5
    sha_bad = [r['label'] for r in a_out if r['sha16'] != r['key'][:16]]
    pre = defaultdict(set)
    for k in keys_a:
        pre[k[:16]].add(k)
    coll = sorted(p for p, v in pre.items() if len(v) > 1)
    low = sorted({r['key'] for r in a_out if 0x760 <= r['ctl20'] < 0x7cc})
    g['5_key_rules'] = not sha_bad and not coll and not low
    ex_['5_key_rules'] = dict(sha16_differs=len(sha_bad), examples=sha_bad[:8], prefix_collisions=len(coll), collision_examples=coll[:8],
                              control_len_760_7cc=len(low), control_len=dict(sorted(Counter(f'{r["word"]} {r["ctl20"]:#x}' for r in a_out).items())))
    # 6
    st_bad = [r['label'] for r in a_out if r['sph'] != r['word']]
    cs_head = [r['label'] for r in a_out if r['word'] == 'cs' and r['cs_header']]
    g['6_stage'] = not st_bad and not cs_head
    ex_['6_stage'] = dict(stage_differs=len(st_bad), examples=st_bad[:8], compute_with_header=len(cs_head), cs_examples=cs_head[:8])
    # 7
    g['7_unreadable'] = not problems and b_stats['unreadable'] == 0
    ex_['7_unreadable'] = dict(problems=len(problems), examples=problems[:40], entries=b_stats['entries'], inflated_bytes=b_stats['inflated_bytes'],
                               giant_head_only=b_stats['giant_head_only'], other_with_glslc_magic=b_stats['other_with_glslc_magic'])
    # 8
    g['8_linkdata'] = ld['glslc'] == 0 and ld['s2g'] == 0 and ld['spkg'] == 0 and ld['first8_shader'] == 0 and ld['nonempty'] > 0
    ex_['8_linkdata'] = ld
    # 9
    ov = len({k[:16] for k in keys_a} & aoc)
    g['9_aoc'] = exp.get('aoc_overlap16') is not None and ov == exp.get('aoc_overlap16')
    ex_['9_aoc'] = dict(overlap16=ov, aoc_keys=len(aoc), expected=exp.get('aoc_overlap16'))
    # 10
    ver = Counter(f'{r["hdr_ver"][0]}.{r["hdr_ver"][1]}' for r in a_out)
    ver_b = Counter(f'{v[0]}.{v[1]}' for _, v, _ in b_out)
    vdiff = [r['label'] for r in a_out if r['hdr_ver'] != r['ctl_ver']]
    top = max((tuple(map(int, v.split('.'))) for v in ver), default=(0, 0))
    by_key_ver = Counter()
    seen = set()
    for r in a_out:
        if r['key'] not in seen:
            seen.add(r['key']); by_key_ver[f'{r["ctl_ver"][0]}.{r["ctl_ver"][1]}'] += 1
    api = Counter(f'{r["api"][0]}.{r["api"][1]}' for r in a_out)
    g['10_gpu_code'] = not vdiff and ver == ver_b and top <= (1, 16) and (not exp.get('gpu_code_versions') or a.sample or dict(sorted(ver.items())) == exp['gpu_code_versions'].get('outputs'))
    ex_['10_gpu_code'] = dict(outputs=dict(sorted(ver.items())), keys=dict(sorted(by_key_ver.items())), reader_b=dict(sorted(ver_b.items())),
                              header_vs_control_differ=len(vdiff), examples=vdiff[:8], newest=f'{top[0]}.{top[1]}', glslc_api=dict(sorted(api.items())),
                              expected=exp.get('gpu_code_versions'))
    # 11
    rdb = d.get('rdb') or {}
    erdb = exp.get('rdb_index') or {}
    g['11_rdb_index'] = (bool(rdb.get('indexes')) and not rdb.get('problems') and not rdb.get('shader_unlocated')
                         and rdb.get('shader_records') == erdb.get('shader_records') and rdb.get('unreferenced') == erdb.get('unreferenced')
                         and (erdb.get('records') is None or rdb.get('records') == erdb.get('records')))
    ex_['11_rdb_index'] = dict({k: v for k, v in rdb.items() if k != 'problems'}, problems=len(rdb.get('problems') or []),
                               problem_examples=(rdb.get('problems') or [])[:20], expected=erdb or None)
    passed = all(g.values()) if not sample else all(v for k, v in g.items() if k not in ('3_expected', '4_containers', '9_aoc', '11_rdb_index'))
    return passed, g, ex_, by_stage


def inventory(a):
    """S1: both readers over the RomFS and main, the eleven gates -> ({key: (stage, control, code, source)}, record)"""
    t0 = time.monotonic()
    write_nx_profile()
    index = json.loads((ROMFS / 'index.json').read_text(encoding='utf-8'))
    exp_all = json.loads(EXPECTED.read_text(encoding='utf-8'))
    exp = exp_all.get('shaders') or {}
    romfs_bin = str(ROMFS / 'romfs.bin')
    files = sorted((r['path'], r['offset'], r['size']) for r in index['files'])
    data_rows = [r for r in files if r[0].startswith('asset/release/') and re.search(r'\.rdb\.bin\d*(_\d+)?$|\.file$', r[0]) and r[2] > 16]
    entries = {}
    units, walk_problems, padding = plan_units(romfs_bin, data_rows, entries)
    if a.sample:
        units = [u for u in units if group_of(u[0]) == 'system'][:2]
    j, load, free = read_jobs(a)
    say(f'inventory: {len(data_rows)} data files, {sum(r[2] for r in data_rows) / 2**30:.2f} GiB, {len(units)} units, {j} processes '
        f'(the PC at {load}% load, {free and round(free, 1)} GiB free); romfs.bin hashed beside them')
    log_event('inventory-start', dict(files=len(data_rows), units=len(units), procs=j, load=load, free_gib=free))
    below_normal()
    rh = {}
    hasher = threading.Thread(target=hash_romfs, args=(romfs_bin, rh), daemon=True)
    if not a.sample:
        hasher.start()
    img = nso_image(MAIN_NSO)
    d, shaders = collect(romfs_bin, units, img, j)
    d['problems'][:0] = walk_problems
    a_out, b_stats, main_counts = d['a_out'], d['b_stats'], d['main_counts']
    if hasher.is_alive():
        hasher.join()
    secs = time.monotonic() - t0
    word = {r['key']: r['word'] for r in a_out}
    rsha = rh.get('sha256')
    d.update(ld=linkdata_gate(romfs_bin, files), index=index, rsha=rsha, word=word, rdb=rdb_index_gate(romfs_bin, files, entries))
    passed, g, ex_, by_stage = gates(d, exp_all, aoc_keys(), a.sample)
    ex_['9_aoc']['shader_map_sha256'] = sha256(AOC_MAP)
    keys_a = {r['key'] for r in a_out}
    geo = sorted(k for k in keys_a if shaders[k][0] == 'gs')
    tf = sorted(k for k in keys_a if shaders[k][0] == 'vs' and (any(struct.unpack_from('<4H', shaders[k][1], 0x6dc)) or any(shaders[k][1][0x6e8:0x6ec])))
    early = sum(1 for k in keys_a if shaders[k][0] == 'ps' and ctl_key_len(shaders[k][1]) == 0x880 and shaders[k][1][0x718])
    cs = {k: list(struct.unpack_from('<III', shaders[k][1], 0x748)) for k in keys_a if shaders[k][0] == 'cs'}
    shared = Counter(u32(shaders[k][1], 0x754) for k in cs)
    rec = dict(version=VERSION, title=TITLE, seconds=round(secs, 1), procs=j, units=len(units), sample=a.sample,
               romfs=dict(path=romfs_bin, sha256=index.get('romfs_sha256'), file_sha256=rsha, files=len(files), data_files=len(data_rows),
                          data_bytes=sum(r[2] for r in data_rows)),
               main=dict(path=str(MAIN_NSO), sha256=sha256(MAIN_NSO), image_bytes=len(img), outputs=main_counts['a']),
               nxnative=dict(head=git_head(NXNATIVE), shader_split_sha256=sha256(NXNATIVE / 'dm' / 'gfx' / 'tools' / 'shader_split.py'),
                             profile=str(NX_PROFILE), dirty=git_dirty(NXNATIVE)),
               reader_b=dict(sorted(b_stats.items()), padding=padding), keys=len(keys_a), outputs=len(a_out), by_stage=by_stage,
               geometry=dict(count=len(geo), keys=geo), code_bytes=sum(len(shaders[k][2]) for k in keys_a), early_fragment_tests=early,
               compute=dict(locals=dict(Counter(json.dumps(v) for v in cs.values()).most_common()), shared_bytes=dict(sorted(shared.items())),
                            max_invocations=max((v[0] * v[1] * v[2] for v in cs.values()), default=0)),
               transform_feedback_vs=dict(count=len(tf), keys=[k[:16] for k in tf[:64]]),
               gates=g, gates_pass=passed, gate_values=ex_)
    return shaders, rec, a_out


def request(key, stage, control, code):
    """vk_shader.c request_miss for an NVN1 control (the runtime's request, so a device fill and the seed agree): c1 and
    the code's end at +0x700 / +0x704, graphics code from +0x30, early fragment tests only where ctl_key_len is 0x880 and
    +0x718 is set (vk_earlyz.h), compute's thread group at +0x748, depth_minus_w the seed's (false)"""
    c1, length = struct.unpack_from('<II', control, 0x700)
    rq = dict(variant=f'{key}-{SUFFIX}', stage=stage, depth_minus_w=DEPTH_MINUS_W,
              early_fragment_tests=stage == 'ps' and ctl_key_len(control) == 0x880 and bool(control[0x718]),
              c1=code[c1:length].hex(), code_hex=code[0 if stage == 'cs' else 0x30:length].hex(), **ANSWERS)
    if stage == 'cs':
        rq['local'] = list(struct.unpack_from('<III', control, 0x748))
    return rq


def plan(a):
    """S1 + S2: the inventory and its gates, then the default requests in chunks"""
    wait_heavy('inventory')
    shaders, rec, outs = inventory(a)
    inv = BUILD / 'inventory'
    inv.mkdir(parents=True, exist_ok=True)
    say(f'inventory in {rec["seconds"]:.0f} s: {rec["outputs"]} outputs, {rec["keys"]} keys {rec["by_stage"]}; reader B '
        f'{rec["reader_b"].get("entries")} entries, {rec["reader_b"].get("inflated_bytes", 0) / 2**30:.1f} GiB inflated')
    for k, v in rec['gates'].items():
        say(f'  gate {k}: {"pass" if v else "FAIL"}')
    if a.dry_run:
        return 0 if rec['gates_pass'] else 1
    (inv / 'inventory.json').write_text(json.dumps(rec, indent=1))
    with open(inv / 'keys.tsv', 'w', encoding='utf-8', newline='\n') as f:
        f.write('# key\tstage\tcontrol_key_len\tcode_len\tsource (first in name order)\n')
        for k in sorted(shaders):
            stage, control, code, src = shaders[k]
            f.write(f'{k}\t{stage}\t{ctl_key_len(control):#x}\t{len(code)}\t{src}\n')
    with gzip.open(inv / 'outputs.tsv.gz', 'wt', encoding='utf-8', newline='\n') as f:   # every output: where, key, stage, versions
        f.write('# source\tkey\tstage\tcontrol +0x20\tGPU code version\tGLSLC API\n')
        for r in outs:
            f.write(f'{r["label"]}\t{r["key"]}\t{r["word"]}\t{r["ctl20"]:#x}\t{r["hdr_ver"][0]}.{r["hdr_ver"][1]}\t{r["api"][0]}.{r["api"][1]}\n')
    log_event('inventory', dict(seconds=rec['seconds'], keys=rec['keys'], gates=rec['gates'], gates_pass=rec['gates_pass']))
    if not rec['gates_pass']:
        say(f'the inventory fails its gates: no plan (see {inv / "inventory.json"})'); return 1
    todo = sorted((k, v) for k, v in shaders.items() if v[0] in ('vs', 'ps', 'cs'))   # the 2 geometry shaders are not planned
    if a.sample:
        per = Counter(); keep = []
        for k, v in todo:
            if per[v[0]] < a.sample:
                per[v[0]] += 1; keep.append((k, v))
        todo = keep
    s = write_plan(BUILD / 'plan', 'main', ((k, v[0], v[1], v[2]) for k, v in todo),
                   dict(inventory_keys=len(shaders), sample=a.sample, by_stage=rec['by_stage'], geometry_not_planned=rec['geometry']['keys'],
                        depth_minus_w=DEPTH_MINUS_W, xlate_sha256=sha256(XLATE), spirv_cross_sha256=sha256(SPIRV_CROSS)))
    say(f'plan: {s["requests"]} requests in {s["chunks"]} chunks, {sum(p.stat().st_size for p in (BUILD / "plan").glob("chunk-*.jsonl")) / 2**20:.0f} MiB')
    log_event('plan', dict(requests=s['requests'], chunks=s['chunks']))
    return 0


def chunk_keys(weight, units):
    """ksa_seed.py's: heaviest keys first, chunk sizes falling from 1/(2*units) of the work to a floor of 1/(12*units)"""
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


def write_plan(plan_dir, tag, items, extra=None, units=CHUNK_UNITS, reqs=None):
    """Requests into chunk files of whole keys (one JSON request a line, in key order) + plan.json. items: (key, stage,
    control, code) for default requests made one key at a time (S2: the 700 MB of code is not turned into text at once),
    or reqs: ready requests (variants, fills)"""
    if plan_dir.exists():
        shutil.rmtree(plan_dir)
    plan_dir.mkdir(parents=True)
    if reqs is not None:
        by_key = defaultdict(list)
        for rq in reqs:
            by_key[rq['variant'][:64]].append(rq)
        weight = {k: sum(len(rq['code_hex']) // 2 + 4096 for rq in v) for k, v in by_key.items()}
        make = lambda k: sorted(by_key[k], key=lambda r: r['variant'])   # noqa: E731
        n = len(reqs)
    else:
        items = list(items)
        src = {k: (st, ctl, code) for k, st, ctl, code in items}
        weight = {k: u32(ctl, 0x704) - (0 if st == 'cs' else 0x30) + 4096 for k, st, ctl, code in items}
        make = lambda k: [request(k, *src[k])]   # noqa: E731
        n = len(items)
    cut = chunk_keys(weight, units) if weight else []
    for i, keys in enumerate(cut):
        with open(plan_dir / f'chunk-{i:04d}.jsonl', 'w', encoding='utf-8', newline='\n') as f:
            for k in sorted(keys):
                for rq in make(k):
                    f.write(json.dumps(rq, separators=(',', ':')) + '\n')
    summary = dict(tag=tag, requests=n, keys=len(weight), chunks=len(cut), xlate_env=XLATE_ENV, **(extra or {}))
    (plan_dir / 'plan.json').write_text(json.dumps(summary, indent=1))
    return summary


def plan_requests(keys, plan_dir=None):
    plan_dir = plan_dir or BUILD / 'plan'
    want, out = set(keys), {}
    for p in sorted(plan_dir.glob('chunk-*.jsonl')):
        with open(p, encoding='utf-8') as f:
            for line in f:
                if line[12:76] in want:
                    rq = json.loads(line)
                    out[rq['variant'][:64]] = rq
    return out


# ---------------------------------------------------------------- probing and allocation (Kirby's, with the share)

def probe_docker():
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
        if name and not name.startswith('sw5-seed-'):
            try:
                other += float(cpu.strip().rstrip('%')) / 100
            except ValueError:
                pass
            names.append(name)
    return cpus, mem, load1, other, names


def probe_host():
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
    wait_heavy(what)
    if a.dry_run:
        cpus, mem, load1, other, names, hload = os.cpu_count() or 4, 8192, 0.0, 0.0, [], 0.0
    else:
        hload = probe_host()[0]
        cpus, mem, load1, other, names = probe_docker()
    busy = max(math.ceil(load1), math.ceil(other), math.ceil(cpus * hload / 100))
    free = max(4, min(cpus - busy, int(cpus * SHARE)))
    budget = max(0, min(mem - RESERVE_MIB, int(mem * SHARE)))
    t = max(4, min(free, budget // SERVICE_MIB))
    services = a.services or 4
    containers = a.containers or max(1, t // services)
    jobs = a.jobs or max(2, min(free, budget // TOOL_MIB))
    al = dict(stage=what, cpus=cpus, mem_available_mib=mem, load1=load1, other_cpu=round(other, 2), others=names, host_load=hload,
              busy=busy, free_cpus=free, budget_mib=budget, share=SHARE, translators=containers * services, containers=containers,
              services=services, jobs=jobs)
    say(f'{what}: Docker {cpus} CPUs, {mem / 1024:.1f} GiB available, load {load1:.1f}, others {other:.1f} CPUs '
        f'({", ".join(names) or "none"}), the PC at {hload:.0f}%, share {SHARE} -> {containers} containers x {services} translators, {jobs} jobs')
    if not a.dry_run:
        log_event('allocate', al)
    return al


# ---------------------------------------------------------------- Docker helpers (Kirby's)

def run_name(a):
    return 'sw5-seed-' + (a.volume[len('sw5-seed-'):] if a.volume.startswith('sw5-seed-') else a.volume)


def events_path():
    return BUILD / 'logs' / 'events.jsonl'


DRY = False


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


# Docker Desktop lost its D: share on 2026-12-04 (the VM's 9p mount of D: answers I/O errors; C: still mounts; a restart
# would stop the other tracks' containers). SW5_DOCKER_STAGE=<folder on another drive>: every folder a container mounts
# read-only is copied there first (code, the reference's games/totk/android and scripts, translator, SPIRV-Cross; a few
# tens of MB) and mounted from the copy; the build (SW5_SEED_BUILD) must then be on that drive too.
STAGE = Path(os.environ['SW5_DOCKER_STAGE']) if os.environ.get('SW5_DOCKER_STAGE') else None
_staged = {}


def src(p):
    """the host folder a container mounts read-only: p, or with SW5_DOCKER_STAGE its copy (made once per process)"""
    p = Path(p)
    if STAGE is None:
        return p
    if p not in _staged:
        dst = STAGE / 'ro' / re.sub(r'[^A-Za-z0-9]+', '_', str(p.resolve())).strip('_')[-90:]
        if dst.exists():
            shutil.rmtree(dst)
        if p.resolve() == UPSTREAM.resolve():   # the containers use games/totk/android and games/totk/scripts of it
            for sub in ('games/totk/android', 'games/totk/scripts'):
                shutil.copytree(p / sub, dst / sub, ignore=shutil.ignore_patterns('__pycache__'))
        else:
            shutil.copytree(p, dst, ignore=shutil.ignore_patterns('__pycache__'))
        _staged[p] = dst
    return _staged[p]


def popen(args, dry):
    if dry:
        say('$', ' '.join(args)); return None
    return subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding='utf-8', errors='replace', env=ENV)


def relay(proc, prefix, tail, log):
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


def git_dirty(repo):
    try:
        r = subprocess.run(['git', '-C', str(repo), 'status', '--porcelain', '--untracked-files=no'], capture_output=True, text=True)
    except OSError:
        return None
    return bool(r.stdout.strip())


def ctr(a, name, cmd, mounts=(), capture=True):
    """one sw5_seed_in_container.py command on the volume -> (exit code, its last stdout line, all stdout)"""
    r = subprocess.run(docker_args(f'{run_name(a)}-{name}', [vol(a), (src(HERE), '/sw5', True), (src(MN / 'ksa'), '/ksa', True), *mounts], {}, IMAGE,
                                   ['python3', '/sw5/sw5_seed_in_container.py', *cmd]),
                       capture_output=True, text=True, errors='replace', env=ENV)
    lines = r.stdout.strip().splitlines()
    return r.returncode, (lines[-1] if lines else '') + ('' if not r.returncode else ' ' + short(r.stderr)), r.stdout


# ---------------------------------------------------------------- S3 translate

def worker_mounts(a, plan_dir):
    return [(src(UPSTREAM), '/android', True), (src(MN / 'tools'), '/tools', True), (src(HERE), '/sw5', True), (src(MN / 'ksa'), '/ksa', True),
            (plan_dir, '/in/plan', True), (src(XLATE.parent), '/in/xlate', True), (src(SPIRV_CROSS.parent), '/in/sc', True), vol(a)]


def translate(a, plan_dir, tag, fresh, containers=None):
    for p, what in ((XLATE, 'translator'), (SPIRV_CROSS, 'SPIRV-Cross'), (plan_dir / 'plan.json', 'plan'), (HERE / FILL, FILL)):
        if not p.is_file() and not a.dry_run:
            sys.exit(f'{what} missing: {p}')
    if XLATE.name != 'totk_xlate':
        sys.exit('the containers run /in/xlate/totk_xlate: name the translator totk_xlate')
    if not os.environ.get('SW5_XLATE') and sha256(XLATE) != XLATE_SHA256 and not a.dry_run:
        sys.exit(f'{XLATE}: sha256 {sha256(XLATE)}, not the SW5 build {XLATE_SHA256[:12]}... (set SW5_XLATE to use another build)')
    planned = json.loads((plan_dir / 'plan.json').read_text())
    al = allocate(a, f'translate ({tag})')
    n, s = al['containers'], al['services']
    if containers:
        n = min(n, containers)
    n = max(1, min(n, planned['chunks'] or 1))
    if fresh and not a.dry_run:
        fresh_volume(a)
    elif not a.dry_run:
        run_container(a, f'{run_name(a)}-reset', [vol(a)], {}, IMAGE, ['sh', '-c',
                      f'rm -f /work/failed; mkdir -p /work/claims /work/reports; for c in /work/claims/{tag}-*; do '
                      f'[ -e "$c" ] || continue; b=$(basename "$c"); [ -f /work/reports/$b.json ] || rmdir "$c"; done'],
                      stage='translate')
    prefix = run_name(a)
    names = [f'{prefix}-w{i + 1:02d}' for i in range(n)]
    t0 = time.monotonic()
    mounts = worker_mounts(a, plan_dir)
    procs = [popen(docker_args(names[i], mounts, XLATE_ENV, IMAGE, ['nice', '-n', '10', 'python3', '/sw5/sw5_seed_in_container.py', 'work', str(s)],
                               memory=s * 400 + 256), a.dry_run) for i in range(n)]
    if a.dry_run:
        return 0
    (BUILD / 'logs').mkdir(parents=True, exist_ok=True)
    log = open(BUILD / 'logs' / f'translate-{tag}.log', 'a', encoding='utf-8')
    results, first = [None] * n, []

    def wait(i):
        results[i] = finish(procs[i], f'[w{i + 1:02d}]', log)
        if results[i][0] and not first:
            first.append(i)
    threads = [threading.Thread(target=wait, args=(i,)) for i in range(n)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    log.close()
    secs = time.monotonic() - t0
    log_event('translate', dict(tag=tag, containers=n, services=s, seconds=round(secs), failed_container=first[0] + 1 if first else None))
    if first:
        collect_reports(a, plan_dir, tag)
        i = first[0]
        print(f'--- w{i + 1:02d} exited {results[i][0]}:\n' + '\n'.join(results[i][1][-25:]), flush=True)
        say(f'translation ({tag}) failed in w{i + 1:02d}; run again with --resume to retry the chunks without a report')
        return 1
    return collect_reports(a, plan_dir, tag, f' in {secs:.0f} s ({n} containers x {s})')


def gates_on():
    """the two SW5 switches are in XLATE_ENV (SW5_XLATE_GATES unset or not 0)"""
    return XLATE_ENV.get('TOTK_XLATE_COMBINED_TEX') == '1' and XLATE_ENV.get('TOTK_XLATE_REG_OFFSET') == '1'


def collect_reports(a, plan_dir, tag, how=''):
    """the chunks' reports on the volume -> <build>/<tag>-translate.json (and for main failures.json, notes.json). With the
    switches on, a note of a combined handle the translator did not map (class tex_2d_combined_unmapped, design 7.4 "the
    gate's count: combined slots as 2D = 0") fails the step: the translator or its environment is not the seed's"""
    code, tail = run_container(a, f'{run_name(a)}-collect', [vol(a), (plan_dir, '/in/plan', True), (src(HERE), '/sw5', True), (src(MN / 'ksa'), '/ksa', True), (BUILD, '/out', False)],
                               {}, IMAGE, ['python3', '/sw5/sw5_seed_in_container.py', 'collect', tag], stage='translate')
    if a.dry_run:
        return 0
    r = json.loads((BUILD / f'{tag}-translate.json').read_text())
    say(f'translated ({tag}) {r["translated"]} of {r["requests"]} requests, {r["failed"]} failed{how}; '
        f'chunk time sum {r["chunk_seconds"]["sum"]} s, longest {r["chunk_seconds"]["max"]} s; notes {r.get("notes_total")}')
    for e, v in list(r['errors'].items())[:15]:
        print(f'  {len(v):5d}  {e}   e.g. {v[0]}')
    if tag == 'main':
        (BUILD / 'failures.json').write_text(json.dumps(r['errors'], indent=1))
        (BUILD / 'notes.json').write_text(json.dumps(dict(totals=r.get('notes_total'), examples=r.get('notes_examples')), indent=1))
    unmapped = (r.get('notes_total') or {}).get('tex_2d_combined_unmapped', 0)
    if gates_on() and unmapped:
        say(f'translation ({tag}): {unmapped} notes of a combined slot read as 2D with TOTK_XLATE_COMBINED_TEX=1 in '
            f'{(r.get("notes_variants") or {}).get("tex_2d_combined_unmapped")} variants (design 7.4: must be 0): the step fails')
        log_event('translate-gate', dict(tag=tag, tex_2d_combined_unmapped=unmapped))
        return 1
    return 1 if code or r['missing'] else 0


# ---------------------------------------------------------------- S4 check and audits (Kirby's)

def tool_ok(a):
    if a.dry_run:
        return True
    r = subprocess.run(['docker', 'run', '--rm', TOOLS, 'sh', '-c', 'command -v spirv-val && command -v spirv-opt'],
                       capture_output=True, text=True, errors='replace', env=ENV)
    if r.returncode:
        say(f'{TOOLS} lacks spirv-val / spirv-opt'); return False
    return True


def check(a, list_name=None, plan_dir=None, tag='variants'):
    if not tool_ok(a):
        return 1
    prefix = run_name(a)
    mounts = [vol(a), (src(MN / 'mkw'), '/mkw', True), (src(MN / 'tools'), '/tools', True)]
    lst = []
    if list_name:
        mounts.append((plan_dir, '/in/plan', True)); lst = [f'/in/plan/{list_name}']
    out = {}
    if not a.dry_run:
        code, last, _ = ctr(a, 'capfix', ['capfix', lst[0] if lst else '-'], [(plan_dir, '/in/plan', True)] if list_name else [])
        if code:
            say(f'capfix failed: {last}'); return 1
        out['capfix'] = json.loads(last)
        log_event('capfix', dict(modules=out['capfix']['modules'], fixed=out['capfix']['storage_image_extended_formats']))
        say(f'capfix: StorageImageExtendedFormats added to {out["capfix"]["storage_image_extended_formats"]} of {out["capfix"]["modules"]} modules')
    for step, script, log in (('val', '/mkw/spirv_val_par.sh', 'spirv-val.txt'), ('opt', '/tools/spirv_opt_seed.sh', 'spirv-opt.txt')):
        al = allocate(a, f'spirv-{step}')
        jobs = al['jobs']
        inner = f'nice -n 10 sh {script} {VSEED} {jobs} {" ".join(lst)}'
        if list_name:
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
        if step == 'val' and not list_name and not a.dry_run:
            code, last, _ = ctr(a, 'prune', ['prune-rows'])
            if code:
                say(f'prune-rows failed: {last}'); return 1
            out['prune'] = json.loads(last)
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


# SPIR-V capabilities the census names, and the device feature each needs (Kirby's table, ksa_seed.py CAPS)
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
        65: ('GroupNonUniformShuffle', None), 5378: ('FragmentShaderPixelInterlockEXT', None)}
WATCH = ('Int64', 'Float64', 'StencilExportEXT', 'ShaderViewportIndexLayerEXT', 'PhysicalStorageBufferAddresses')


def device_features():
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
    al = allocate(a, 'audit')
    jobs = al['jobs']
    t0 = time.monotonic()
    code, tail = run_container(a, f'{run_name(a)}-audit', [vol(a), (src(HERE), '/sw5', True), (src(MN / 'ksa'), '/ksa', True), (BUILD, '/out', False)], {}, IMAGE,
                               ['nice', '-n', '10', 'python3', '/sw5/sw5_seed_in_container.py', 'audit', str(jobs)],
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
    if 'Float64' in caps:
        caps['Float64']['modules_with_float64_types'] = au['float64_types']['count']
    unknown = sorted(n for n, v in caps.items() if n.startswith('cap'))
    unsupported = {k: (v['modules'] if k != 'Float64' else v['modules_with_float64_types']) for k, v in caps.items() if v['device'] is False}
    unsupported = {k: n for k, n in unsupported.items() if n}
    watch = {k: caps.get(k, {}).get('modules', 0) for k in WATCH}
    # without the device's profile (SW5_VK_PROFILE missing) the device part is skipped, not failed; a capability the table
    # does not know fails the census either way
    au.update(capability_census=caps, watch=watch, unsupported_on_device=unsupported, unknown_capabilities=unknown,
              device_profile=str(VK_PROFILE) if dev else None, census_skipped=dev is None,
              census_pass=not unknown and (dev is None or not unsupported),
              seconds=round(time.monotonic() - t0))
    inv = json.loads((BUILD / 'inventory' / 'inventory.json').read_text()) if (BUILD / 'inventory' / 'inventory.json').is_file() else {}
    au['transform_feedback_vs'] = inv.get('transform_feedback_vs')
    (BUILD / 'audit.json').write_text(json.dumps(au, indent=1))
    log_event('audit', dict(seconds=au['seconds'], watch=watch, unsupported=unsupported, census_pass=au['census_pass']))
    say(f'audit: {au["modules"]} modules {au["by_stage"]}; watched {watch}; not on the device {unsupported or "none"}; unknown {unknown or "none"}; '
        f'VS Layer {au["vs_layer"]["count"]}, ViewportIndex {au["vs_viewport_index"]["count"]}, VS storage writes {au["vs_storage_writes"]["count"]}, '
        f'kind-0 {au["kind0"]["count"]}; 64-bit types: int {au["int64_types"]["count"]}, float {au["float64_types"]["count"]}; '
        f'TXQ out of bounds {au["txq_out_of_bounds"]["count"]}; census {"pass" if au["census_pass"] else "FAIL"}'
        + (f' (no device profile {VK_PROFILE}: the device part skipped)' if dev is None else ''))
    return 0 if au['census_pass'] else 1


# ---------------------------------------------------------------- S5 the failures, classified

IMG_BASE, IMG_TOP = 0x120, 0x168   # c[2]: NVN's image handle table, 8 bytes a slot, up to the separate textures (vk_reflect.py IMG_BASE, TEX_BASE)
NOTE_HANDLE = re.compile(r'贴图句柄 (-?[0-9A-F]+)（常量段 (-?\d+)，槽 (-?\d+)）无 PC 类型，按 2D')   # Program.cs QuerySamplerType


def image_handle_slot(note):
    """the image slot of a texture type query the translator could not map (Program.cs: handle, constant bank -1, slot -1)
    whose handle is in c[2]'s image table (+0x120 + 8 N), else None"""
    m = NOTE_HANDLE.search(note or '')
    if not m or int(m.group(2)) != -1 or int(m.group(3)) != -1:
        return None
    b = (int(m.group(1), 16) & 0x3fff) * 4
    return (b - IMG_BASE) // 8 if IMG_BASE <= b < IMG_TOP and (b - IMG_BASE) % 8 == 0 else None


# (class, how it is handled, test on (stage, message, the variant's unmapped-handle note), fallback). The first that matches.
# A failure none matches is unclassified; one only a fallback class matches counts as unclassified too unless it is signed
# off in sw5/sw5196608-xlate-signoff.tsv (variant <TAB> class <TAB> who and why): the classes are there to name it, not to
# pass it (review of track p3).
FAIL_RULES = [
    ('spirv-val:offset-not-constant', 'texel offset from a register on a sample (not a fetch or gather): no valid Vulkan form; '
     'the draw is skipped and requested; an offset-into-coordinates rewrite per sampler type would be a later translator edit',
     lambda st, m, note: m.startswith('spirv-val') and 'Offset' in m and ('Gather' in m or 'Offset-10213' in m or 'constant' in m.lower()), False),
    ('spirv-val:txq-image-slot', 'a compute shader\'s size query (TXQ) on the handle in c[2]\'s image table (+0x120 + 8 N; '
     'vk_reflect.py IMG_BASE) asks for a third component: TexSlot maps no image handle, so the type query answers 2D (the '
     'note "handle 48 (bank -1, slot -1)") and the translator extracts component 2 of a 2-vector (spirv-val "Vector access '
     'is out of bounds"). Set aside: the dispatch is skipped and requested, and a device fill fails the same way. Listed '
     'with the 24 of the same handle that stay in the seed in sw5196608-img-handle-cs.tsv; the fix proposed for P4 '
     '(track-p3.md section 9 item 5)',
     lambda st, m, note: st == 'cs' and m.startswith('spirv-val') and 'Vector access is out of bounds' in m and image_handle_slot(note) is not None, False),
    ('spirv-val:other', 'a translator output spirv-val refuses for another reason: set aside, the draw skipped and requested; '
     'needs a sign-off', lambda st, m, note: m.startswith('spirv-val'), True),
    ('xlate:exception', 'the translator throws: no module, the draw skipped and requested (the device fill fails the same); '
     'needs a sign-off', lambda st, m, note: bool(re.match(r'\w+(Exception|Error)\b', m)), True),
]
IMG_HANDLE_TSV = (Path(os.environ['SW5_IMG_HANDLE_TSV']).resolve() if os.environ.get('SW5_IMG_HANDLE_TSV')
                  else HERE / f'{VERSION}-img-handle-cs.tsv')
SIGNOFF_TSV = HERE / f'{VERSION}-xlate-signoff.tsv'


def short_message(msg):
    """the failure's class and place only (no disassembly of the game's shader): 'spirv-val error: line N: <what>' up to
    the first comma, or the exception's type"""
    m = re.match(r'spirv-val (\w+): line (\d+): ([^,%\t]*)', msg)
    if m:
        return f'spirv-val {m.group(1)}: line {m.group(2)}: {m.group(3).strip()}'
    m = re.match(r'(\w+(?:Exception|Error))\b', msg)
    if m:
        return m.group(1)
    return re.split(r'[%\t]', msg, 1)[0].strip()[:80]


def classify(a):
    """S5: the main pass's failed translations (main-translate.json) and the modules spirv-val set aside (spirv-val.txt),
    each classified -> sw5/sw5196608-xlate-failures.tsv; and every default compute module whose texture type query hit
    c[2]'s image table (set aside, or in the seed with a kind-0 binding) -> sw5/sw5196608-img-handle-cs.tsv. 1 if a failure
    is unclassified (or only a fallback class matches it and it is not signed off), or a kind-0 binding or an image-table
    note is not explained"""
    tr = json.loads((BUILD / 'main-translate.json').read_text()) if (BUILD / 'main-translate.json').is_file() else {}
    val = (BUILD / 'spirv-val.txt').read_text(errors='replace').splitlines() if (BUILD / 'spirv-val.txt').is_file() else []
    if 'unmapped_examples' not in tr:
        say(f'classify: {BUILD / "main-translate.json"} has no unmapped_examples (collected before the review of track p3): '
            'run sw5_seed.py --collect first'); return 1
    notes = tr['unmapped_examples']
    signed = {}
    if SIGNOFF_TSV.is_file():
        for line in SIGNOFF_TSV.read_text(encoding='utf-8').splitlines():
            f = line.split('\t')
            if line and not line.startswith('#') and len(f) >= 3 and f[2].strip():
                signed[(f[0], f[1])] = f[2]
    stage = {}
    keys = BUILD / 'inventory' / 'keys.tsv'
    if keys.is_file():
        for line in keys.read_text(encoding='utf-8').splitlines():
            if not line.startswith('#'):
                f = line.split('\t'); stage[f[0]] = f[1]
    rows = []
    for err, variants in (tr.get('errors') or {}).items():
        for v in variants:
            rows.append((v, stage.get(v[:64], '?'), 'xlate', err))
    for line in val:
        if line.strip():
            name, _, msg = line.partition('\t')
            v = name[:-4] if name.endswith('.spv') else name
            rows.append((v, stage.get(v[:64], '?'), 'spirv-val', 'spirv-val ' + (msg.strip() or '?')))
    out, unclassified, unsigned = [], [], []
    for v, st, where, msg in sorted(rows):
        rule = next((r for r in FAIL_RULES if r[2](st, msg, notes.get(v))), None)
        if rule is None:
            unclassified.append((v, st, where, short_message(msg))); continue
        if rule[3] and (v, rule[0]) not in signed:
            unsigned.append((v, st, rule[0], short_message(msg)))
        out.append(f'{v}\t{st}\t{rule[0]}\t{where}\t{short_message(msg)}')
    head = ['# Samurai Warriors 5 1.03 (sw5196608): every default variant the full seed does not hold (sw5_seed.py --classify):',
            '# the translator failed on it, or spirv-val set the module aside. variant <TAB> stage <TAB> class <TAB> where <TAB> message',
            '# (the error and its line only). How each class is handled (a fallback class needs a sign-off in '
            f'{SIGNOFF_TSV.name}):'] + [f'#   {r[0]}: {r[1]}' for r in FAIL_RULES]
    by = Counter(l.split('\t')[2] for l in out)
    # the image-table handle: every default variant with the note, against the set-aside list and the kind-0 bindings
    code, last, _ = ctr(a, 'kind0', ['kind0', SUFFIX]) if not a.dry_run else (0, '{}', '')
    if code:
        say(f'classify: kind0 failed: {last}'); return 1
    k0 = json.loads(last or '{}')
    set_aside = {l.split('\t')[0]: l.split('\t')[2] for l in out}
    img_rows, unexplained = [], []
    for v in sorted(set(notes) | set(k0)):
        if not v.endswith('-' + SUFFIX):
            continue
        slot = image_handle_slot(notes.get(v))
        binds = k0.get(v) or []
        comb = [b for b in binds if b[1] == 1]   # VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
        st = stage.get(v[:64], '?')
        if slot is not None and st == 'cs' and set_aside.get(v) == 'spirv-val:txq-image-slot' and not binds:
            img_rows.append(f'{v}\t{st}\tset-aside\t{slot}\t-')
        elif slot is not None and st == 'cs' and v not in set_aside and comb and len(comb) == len(binds):
            img_rows.append(f'{v}\t{st}\tin-seed-kind0\t{slot}\t' + ','.join(f'{b[0]}' for b in comb))
        else:
            unexplained.append((v, st, slot, binds, set_aside.get(v), short_message(notes.get(v) or '')[:60]))
    ihead = ['# Samurai Warriors 5 1.03 (sw5196608): the default compute modules whose texture type query took a handle from c[2]\'s',
             '# image table (+0x120 + 8 N, vk_reflect.py IMG_BASE; Program.cs TexSlot maps none: note "handle 48 (bank -1, slot -1)")',
             '# (sw5_seed.py --classify). All of them only query the size (OpImageQuerySizeLod) of image slot N. variant <TAB> stage',
             '# <TAB> status <TAB> image slot <TAB> kind-0 bindings. status set-aside: the TXQ wants a third component, spirv-val',
             '# refused the module (sw5196608-xlate-failures.tsv, txq-image-slot), the dispatch is skipped and requested.',
             '# status in-seed-kind0: valid, but the reflection gives that combined sampler kind 0 (its decode_tex reads the image',
             '# table only for storage images) and the runtime binds a dummy there: the size the shader reads is the dummy\'s.',
             '# seed_check_sw5.py lists these as known and fails on any other kind-0 binding. A known risk, not fixed in seed v1',
             '# (track-p3.md 4.3 and section 9 item 5).']
    if not a.dry_run:
        FAILURES_TSV.write_bytes(('\n'.join(head + out) + '\n').encode('utf-8'))
        IMG_HANDLE_TSV.write_bytes(('\n'.join(ihead + img_rows) + '\n').encode('utf-8'))
    img_by = Counter(r.split('\t')[2] for r in img_rows)
    res = dict(failures=len(rows), classified=len(out) - len(unsigned), unclassified=len(unclassified), fallback_unsigned=len(unsigned),
               by_class=dict(by), unclassified_examples=unclassified[:20], unsigned_examples=unsigned[:20],
               image_table=dict(img_by, unexplained=len(unexplained), unexplained_examples=[list(map(str, u)) for u in unexplained[:20]]))
    (BUILD / 'classify.json').write_text(json.dumps(res, indent=1, ensure_ascii=False))
    log_event('classify', {k: v for k, v in res.items() if not k.endswith('_examples')})
    say(f'classify: {len(rows)} failures, {len(out)} with a class {dict(by)}, {len(unclassified)} unclassified, {len(unsigned)} only in a '
        f'fallback class without a sign-off -> {FAILURES_TSV}; the image-table handle: {dict(img_by)}, {len(unexplained)} unexplained -> {IMG_HANDLE_TSV}')
    for u in unclassified[:10]:
        print('  unclassified', u)
    for u in unsigned[:10]:
        print('  fallback class, not signed off', u)
    for u in unexplained[:10]:
        print('  image table / kind 0 not explained', u)
    return 1 if unclassified or unsigned or unexplained else 0


# ---------------------------------------------------------------- S6 variants: buffer textures, integer inputs

def variant_rows(path):
    rows = []
    for n, line in enumerate(Path(path).read_text(encoding='utf-8').splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        f = line.split('\t')
        if len(f) < 3 or not re.fullmatch(r'[0-9a-f]{64}-[0-9a-f]{12}', f[0]) or f[1] not in ('vs', 'ps', 'cs'):
            sys.exit(f'{path}:{n}: not "variant<TAB>stage<TAB>answers[<TAB>sha1]"')
        answers = {kind: {} for kind in ANSWERS}
        for dep in filter(None, f[2].split(';')):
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


def merge_variant_rows(path, head, mine_suffix_of, new_rows, what):
    """new_rows (variant, stage, flat answers) into the variants list after the rows that are not this step's (a row this
    step wrote before and writes again keeps its recorded sha1); head lines once"""
    path = Path(path)
    text = path.read_text(encoding='utf-8') if path.is_file() else ''
    lines = [l for l in text.splitlines() if l]
    old = {l.split('\t', 1)[0]: l for l in lines if not l.startswith('#')}
    comments = [l for l in lines if l.startswith('#')]
    keep = [l for v, l in old.items() if not mine_suffix_of(l)]
    mine = []
    for v, st, flat in new_rows:
        o = old.get(v, '')
        mine.append(o if o.startswith(f'{v}\t{st}\t{flat}') else f'{v}\t{st}\t{flat}')
    for h in head:
        if h not in comments:
            comments.append(h)
    body = sorted(set(keep) | set(mine))
    tmp = Path(str(path) + '.tmp')
    tmp.write_bytes(('\n'.join(comments + body) + '\n').encode('utf-8')); os.replace(tmp, path)
    say(f'{what}: {len(mine)} rows of this step, {len(keep)} other rows kept -> {path}')


TEXBUF_HEAD = ['# --texbuf (design 7.4): KTGL reads its light and decal lists from buffer textures on combined-handle slots (AoC',
               '# README.md:54: slots 16-21); with TOTK_XLATE_COMBINED_TEX=1 the default .vv row lists such a queried slot as tex:N=2d,',
               '# so every key whose default row lists one of SW5_TEXBUF_SLOTS gets a variant answering all of those slots buffer.']
ATTRINT_HEAD = ['# --attrint (design 7.4, v1 as Kirby a1f755d): every default vertex module whose inputs are used as an integer gets one',
                '# variant with all those inputs uint (<build>/attrint-locations.tsv); sint and mixed answers wait for the device (v2).']


def texbuf_row(line):
    """a row --texbuf writes: every answer tex:N=buffer with N one of SW5_TEXBUF_SLOTS. A device fill that answers other
    slots buffer (a compute shader's tex:0=buffer;tex:1=buffer, from the first battle's fills) is not one, so a later --texbuf / --all keeps
    it instead of dropping it with the rows it rewrites"""
    return all((m := re.fullmatch(r'tex:(\d+)=buffer', x)) and int(m.group(1)) in TEXBUF_SLOTS for x in line.split('\t')[2].split(';'))


def texbuf(a, path=FILL_VARIANTS):
    """S6: the buffer-texture variants from the default .vv rows on the volume"""
    code, last, _ = ctr(a, 'texbuf', ['texbuf', SUFFIX, ','.join(map(str, TEXBUF_SLOTS))])
    if code:
        say(f'texbuf failed: {last}'); return 1
    t = json.loads(last)
    rows = []
    for key, stage, slots in t['keys']:
        ans = {str(s): 'buffer' for s in slots}
        v = f'{key}-{pss.suffix(dict(attr={}, fout={}, img={}, tex=ans))}'
        rows.append((v, stage, ';'.join(f'tex:{s}=buffer' for s in sorted(slots))))
    (BUILD / 'texbuf.json').write_text(json.dumps({k: v for k, v in t.items() if k != 'keys'}, indent=1))
    if not a.dry_run:
        merge_variant_rows(path, TEXBUF_HEAD, texbuf_row, rows, 'texbuf')
    say(f'texbuf: queried texture slots in default rows by stage {t["slots_by_stage"]}; {len(rows)} keys list one of {TEXBUF_SLOTS} '
        f'(slot sets {t["slot_sets"]})')
    log_event('texbuf', dict(keys=len(rows), slots_by_stage=t['slots_by_stage'], slot_sets=t['slot_sets']))
    return 0


def attrint(a, path=FILL_VARIANTS):
    """S6b: the integer-input table of every default vertex module and its uint variants"""
    code, last, out = ctr(a, 'intin', ['intinputs', SUFFIX])
    if code:
        say(f'attrint failed: {last}'); return 1
    t = json.loads(last)
    with open(BUILD / 'attrint-locations.tsv', 'w', encoding='utf-8', newline='\n') as f:
        f.write('# key\tinput locations used as an integer (default module)\n')
        for key, locs in sorted(t['keys'].items()):
            f.write(f'{key}\t{",".join(map(str, locs))}\n')
    rows = []
    for key, locs in sorted(t['keys'].items()):
        ans = {str(l): 'uint' for l in locs}
        v = f'{key}-{pss.suffix(dict(attr=ans, fout={}, img={}, tex={}))}'
        rows.append((v, 'vs', ';'.join(f'attr:{l}=uint' for l in sorted(locs))))
    if not a.dry_run:
        merge_variant_rows(path, ATTRINT_HEAD, lambda l: l.split('\t')[1] == 'vs' and all(x.startswith('attr:') and x.endswith('=uint') for x in l.split('\t')[2].split(';')), rows, 'attrint')
    by_loc = Counter(l for locs in t['keys'].values() for l in locs)
    sets = Counter(','.join(map(str, locs)) for locs in t['keys'].values())
    say(f'attrint: {t["scanned"]} default vertex modules, {len(rows)} use an input as an integer; by location {dict(sorted(by_loc.items()))}; '
        f'{len(sets)} location sets')
    rec = dict(scanned=t['scanned'], flagged=len(rows), by_location=dict(sorted(by_loc.items())), sets=dict(sets.most_common(40)))
    (BUILD / 'attrint.json').write_text(json.dumps(rec, indent=1))
    log_event('attrint', rec)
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
        reqs.append(dict(rq, variant=variant, **answers))
    say(f'{path}: {len(rows)} variants, {len(reqs)} to translate, {len(refused)} refused')
    for r in refused[:20]:
        print('  refused', r)
    if a.dry_run:
        return 0
    pdir = BUILD / 'plan-variants'
    tag = 'var' + time.strftime('%Y%m%d-%H%M%S')
    write_plan(pdir, tag, None, units=4, reqs=reqs)   # SW5: ~21,000 variants; units 1 left half of them in one chunk
    (pdir / 'rows.json').write_text(json.dumps([[v, flat, sha] for v, _, _, flat, sha in rows]))
    (pdir / 'modules.txt').write_bytes(''.join(f'{rq["variant"]}.spv\n' for rq in reqs).encode())
    res = dict(rows=len(rows), refused=refused, shadowed=[], invalid=[], tag=tag)
    if reqs:
        if translate(a, pdir, tag, fresh=False, containers=max(1, len(reqs) // 200)):
            return 1
        tr = json.loads((BUILD / f'{tag}-translate.json').read_text())
        res['failed'] = tr['errors']
        if check(a, 'modules.txt', pdir):
            return 1
        code, last, _ = ctr(a, 'vf', ['fill-finish', '/in/plan/modules.txt'], [(pdir, '/in/plan', True)])
        if code:
            say(f'variants: fill-finish failed: {last}'); return 1
        fin = json.loads(last)
        res.update(shadowed=sorted(v for v, f in fin.items() if f['status'] == 'shadowed'),
                   invalid=sorted(v for v, f in fin.items() if f['status'] == 'invalid'))
        gone = set(res['shadowed']) | set(res['invalid']) | {v for vs in tr['errors'].values() for v in vs}
        (pdir / 'rows.json').write_text(json.dumps([[v, flat, sha] for v, _, _, flat, sha in rows if v not in gone]))
    code, last, _ = ctr(a, 'cv', ['check-variants', SUFFIX], [(pdir, '/in/plan', True)])
    if code:
        say(f'check-variants failed: {last}'); return 1
    res.update(json.loads(last))
    (BUILD / 'variants.json').write_text(json.dumps(res, indent=1))
    log_event('variants', {k: (len(v) if isinstance(v, (list, dict)) else v) for k, v in res.items() if k != 'sha1'})
    say(f'variants: {res["rows"] - len(res["missing"])} of {len(rows)} in the seed, {len(res["shadowed"])} removed (an earlier row has their '
        f'answers), {len(res["invalid"])} invalid, {sum(len(v) for v in (res.get("failed") or {}).values())} failed to translate, '
        f'{len(res["unlisted"])} without their .vv row, {len(res["not_chosen"])} not chosen, {len(res["default_lost"])} defaults lost')
    return 0 if not (res['missing'] or res['unlisted'] or res['not_chosen'] or res['default_lost']) else 1


# ---------------------------------------------------------------- S7 single-stage pairing

def pairs(a):
    code, last, _ = ctr(a, 'pairs', ['pairs', SUFFIX], [(BUILD, '/out', False)])
    if code:
        say(f'pairs failed: {last}'); return 1
    p = json.loads(last)
    log_event('pairs', {k: v for k, v in p.items() if not k.endswith('examples')})
    say(f'pairs: {p["ps"]} default pixel shaders, {p["vs"]} vertex; input locations no vertex shader writes: {p["locations_never_written"]}; '
        f'pixel shaders that read one: {p["ps_reading_unwritten"]}; with no vertex shader writing all their inputs: {p["ps_without_cover"]}')
    return 0


# ---------------------------------------------------------------- S9 pack / export, the report

def pack(a, export):
    sh = (f'mkdir -p /out/shaders/{VERSION} && python3 /android/games/totk/scripts/pack_shader_seed.py {VSEED} '
          f'--output /out/shaders/{VERSION}/seed.vkpack && cp {VSEED}/sb-align.txt /out/shaders/{VERSION}/')
    if export:
        # without pre-opt-<version> (the SSA pass's originals, about as big again: --restore and E3 do not need them)
        sh += f' && tar -C /work/seed --exclude=./pre-opt-{VERSION} -cf /out/loose-{VERSION}.tar . && ls -l /out/loose-{VERSION}.tar'
    t0 = time.monotonic()
    code, tail = run_container(a, f'{run_name(a)}-pack', [vol(a), (src(UPSTREAM), '/android', True), (BUILD, '/out', False)], {}, IMAGE,
                               ['sh', '-c', sh], stage='pack')
    log_event('pack', dict(code=code, export=export, seconds=round(time.monotonic() - t0)))
    if code or a.dry_run:
        return code
    report(a, export)
    return 0


def report(a, export=False):
    seed = BUILD / 'shaders' / VERSION / 'seed.vkpack'
    jl = lambda p: json.loads(p.read_text()) if p.is_file() else None   # noqa: E731
    inv = jl(BUILD / 'inventory' / 'inventory.json') or {}
    plan_j = jl(BUILD / 'plan' / 'plan.json') or {}
    tr = jl(BUILD / 'main-translate.json') or {}
    var = jl(BUILD / 'variants.json')
    au = jl(BUILD / 'audit.json')
    val = (BUILD / 'spirv-val.txt').read_text().splitlines() if (BUILD / 'spirv-val.txt').is_file() else []
    opt = (BUILD / 'spirv-opt.txt').read_text().splitlines() if (BUILD / 'spirv-opt.txt').is_file() else []
    code, last, _ = ctr(a, 'stats', ['stats'])
    stats = json.loads(last) if code == 0 and last.strip() else None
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
        inventory={k: inv.get(k) for k in ('seconds', 'procs', 'units', 'keys', 'outputs', 'by_stage', 'geometry', 'gates', 'gates_pass',
                                           'code_bytes', 'early_fragment_tests', 'compute', 'reader_b')},
        gate_values=inv.get('gate_values'),
        plan=dict(requests=plan_j.get('requests'), chunks=plan_j.get('chunks'), sample=plan_j.get('sample'), depth_minus_w=plan_j.get('depth_minus_w')),
        translate=dict(requests=tr.get('requests'), translated=tr.get('translated'), failed=tr.get('failed'),
                       errors={e: len(v) for e, v in (tr.get('errors') or {}).items()}, failed_variants=sorted(v for vs in (tr.get('errors') or {}).values() for v in vs)[:400],
                       notes=tr.get('notes_total')),
        classify=jl(BUILD / 'classify.json'),
        capfix=(jl(BUILD / 'check.json') or {}).get('capfix', {}).get('storage_image_extended_formats'),
        spirv_val=dict(invalid=len(val), modules=val[:400], rows_removed=len(((jl(BUILD / 'check.json') or {}).get('prune') or {}).get('rows_removed') or [])),
        ssa=dict(optimized=sum(1 for l in opt if l.startswith('opt ')), kept=sum(1 for l in opt if l.startswith('kept '))),
        audits={k: v for k, v in (au or {}).items() if k not in ('capabilities', 'capabilities_by_stage')} if au else None,
        texbuf=jl(BUILD / 'texbuf.json'), attrint=jl(BUILD / 'attrint.json'), pairs=jl(BUILD / 'pairs.json'),
        variants={k: v for k, v in (var or {}).items() if k not in ('sha1', 'vv')} if var else None,
        volume_stats=stats,
        loose_tar=dict(path=str(loose), bytes=loose.stat().st_size, sha256=sha256(loose)) if export and loose.is_file() else old.get('loose_tar'),
        fills=[{k: v for k, v in (jl(f) or {}).items() if k in ('tag', 'time', 'requests', 'in_seed', 'invalid', 'shadowed', 'failed', 'seed_sha256')}
               for f in sorted(BUILD.glob('fill-fill*.json'))],
        forked_from=old.get('forked_from'),
        identity=dict(translator=str(XLATE), translator_sha256=sha256(XLATE), spirv_cross_sha256=sha256(SPIRV_CROSS), upstream=git_head(UPSTREAM),
                      nxnative=git_head(NXNATIVE), xlate_env=XLATE_ENV, depth_minus_w=DEPTH_MINUS_W, fill_script_sha256=sha256(HERE / FILL),
                      container_script_sha256=sha256(HERE / 'sw5_seed_in_container.py'), romfs=str(ROMFS),
                      romfs_sha256=(inv.get('romfs') or {}).get('sha256'), main_sha256=(inv.get('main') or {}).get('sha256')),
        events=events)
    (BUILD / 'seed-report.json').write_text(json.dumps(rep, indent=1))
    say(f'seed: {seed} {seed.stat().st_size / 2**20:.1f} MiB, {count} files, sha256 {rep["seed"]["sha256"]}')


def restore(a):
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


# ---------------------------------------------------------------- --fork (mkw_seed.py's) and E3 --fill (Kirby's)

DEVICE_VARIANT = re.compile(r'^[0-9a-f]{64}-[0-9a-f]{12}$')


def fill_requests(req_dir):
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
                           f'translate the whole seed again (SW5_DEPTH_MINUS_W={int(bool(rq.get("depth_minus_w")))})'); continue
        reqs.append(rq)
    return reqs, refused


def add_variants(path, rows):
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
        out.append(f'translator {XLATE} is not the seed\'s ({str(idt.get("translator_sha256"))[:12]}...)')
    if idt.get('xlate_env') != XLATE_ENV or idt.get('depth_minus_w') != DEPTH_MINUS_W:
        out.append(f'XLATE_ENV / depth_minus_w {XLATE_ENV} {DEPTH_MINUS_W} are not the seed\'s ({idt.get("xlate_env")} {idt.get("depth_minus_w")})')
    if idt.get('fill_script_sha256') != sha256(HERE / FILL):
        out.append(f'sw5/{FILL} is not the one the seed was built with')
    return out


def report_volume():
    p = BUILD / 'seed-report.json'
    return json.loads(p.read_text()).get('volume') if p.is_file() else None


FORK_FILES = ('plan/plan.json', 'main-translate.json', 'failures.json', 'notes.json', 'check.json', 'spirv-val.txt', 'spirv-opt.txt', 'audit.json',
              'classify.json', 'texbuf.json', 'attrint.json', 'attrint-locations.tsv', 'pairs.json', 'variants.json', 'logs/events.jsonl',
              'inventory/inventory.json', 'inventory/keys.tsv', f'shaders/{VERSION}/seed.vkpack', f'shaders/{VERSION}/sb-align.txt')
TREE_SUM = 'cd {0} && find . -type f -printf "%s %P\\n" | LC_ALL=C sort | sha256sum'


def fork(a, base):
    """mkw_seed.py fork: BASE's seed, its volume and its pack copied to --volume (new) and this build, so that E3 adds to the
    copy; refused unless E3 would fill BASE itself and BASE's volume has a finished seed and no fill journal"""
    base = Path(base).resolve()
    if base == BUILD:
        say(f'fork: {base} is this build (SW5_SEED_BUILD): fork into another one'); return 1
    p = base / 'seed-report.json'
    if not p.is_file():
        say(f'fork: {p} is missing'); return 1
    rep = json.loads(p.read_text())
    src = rep.get('volume')
    if not src:
        say(f'fork: {p} names no volume'); return 1
    if (BUILD / 'seed-report.json').is_file():
        say(f'fork: {BUILD} already has a seed-report.json'); return 1
    if a.volume == src or volume_exists(a.volume):
        say(f'fork: the volume {a.volume} exists (or is the base\'s): name a new one'); return 1
    problems = seed_identity_problems(a, base, src)
    seed = base / 'shaders' / VERSION / 'seed.vkpack'
    if sha256(seed) != (rep.get('seed') or {}).get('sha256'):
        problems.append(f'{seed} is not the seed its report names ({str((rep.get("seed") or {}).get("sha256"))[:12]}...)')
    r = subprocess.run(docker_args(f'{run_name(a)}-fkchk', [(src, '/from', True)], {}, IMAGE, ['sh', '-c',
                       f'test -d /from/seed/{VERSION} && test -f /from/seed/.ssa-done && ! ls /from/journal/*/journal.json >/dev/null 2>&1']),
                       capture_output=True, env=ENV)
    if r.returncode:
        problems.append(f'the volume {src} has no finished seed (.ssa-done) or keeps a fill journal')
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
    say(f'fork: {src} -> {a.volume}, {base} -> {BUILD} (seed {rep["seed"]["sha256"][:16]}...) in {time.monotonic() - t0:.0f} s')
    return 0


def fill(a, req_dir):
    """E3 (Kirby's): journal, translate, spirv-val + SSA, rows, pack; a failure after the journal rolls the volume back"""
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
        code, last, _ = ctr(a, 'frb', ['fill-rollback', tag])
        res['rolled_back'] = json.loads(last) if code == 0 else f'FAILED: {last}'
        say(f'fill {tag}: {why}; ' + (f'the seed on {a.volume} rolled back ({last})' if code == 0 else f'ROLLBACK FAILED ({last}): build the seed again'))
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
    write_plan(pdir, tag, None, dict(source=str(req_dir)), units=1, reqs=reqs)
    code, last, _ = ctr(a, 'fbg', ['fill-begin', tag], [(pdir, '/in/plan', True)])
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
        code, last, _ = ctr(a, 'ff', ['fill-finish', '/in/plan/modules.txt'], [(pdir, '/in/plan', True)])
        if code:
            return undo(f'fill-finish failed: {last}')
        fin = json.loads(last)
        res.update(invalid=sorted(v for v, f in fin.items() if f['status'] == 'invalid'),
                   shadowed=sorted(v for v, f in fin.items() if f['status'] == 'shadowed'),
                   in_seed=sorted(v for v, f in fin.items() if f['status'] == 'listed'))
    if res['in_seed']:
        done(None, last=False)
        if pack(a, export=True):
            return undo('the pack failed (seed.vkpack may be partly written: pack again after the rollback)')
        res['seed_sha256'] = sha256(BUILD / 'shaders' / VERSION / 'seed.vkpack')
        rows = [(v, stage_of.get(v, '?'), answers_of.get(v, ''), fin[v]['sha1']) for v in res['in_seed']]
        res['variants_added'] = [r[0] for r in add_variants(a.fill_variants, rows)]
    code, last, _ = ctr(a, 'fcm', ['fill-commit', tag])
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
    if classify(a):
        say('classify: an unclassified failure (see classify.json); the seed goes on, the step fails the build')
        a.failed_steps.append('classify')
    if not a.sample:
        if texbuf(a) or attrint(a):
            say('variants: the lists are not complete; the seed goes on without them'); a.failed_steps.append('texbuf/attrint')
        elif variants(a, FILL_VARIANTS):
            say('variants: not complete (see variants.json)'); a.failed_steps.append('variants')
        if pairs(a):
            a.failed_steps.append('pairs')
    if pack(a, export=not a.no_export):
        return 1
    if not a.dry_run:
        log_event('all', dict(seconds=round(time.monotonic() - t0), failed_steps=a.failed_steps))
    say(f'all in {time.monotonic() - t0:.0f} s' + (f'; steps that failed: {a.failed_steps}' if a.failed_steps else ''))
    return 1 if a.failed_steps else 0


def positive(text):
    n = int(text)
    if n < 1:
        raise argparse.ArgumentTypeError('must be 1 or more')
    return n


def env_int(name):
    return int(os.environ[name]) if os.environ.get(name) else None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for s in ('plan', 'translate', 'collect', 'check', 'audit', 'classify', 'texbuf', 'attrint', 'pairs', 'pack', 'export', 'restore', 'all'):
        ap.add_argument(f'--{s}', action='store_true')
    ap.add_argument('--variants', metavar='TSV')
    ap.add_argument('--fill', metavar='DIR', help='E3: the device shader requests in DIR into the seed on the volume')
    ap.add_argument('--fill-variants', metavar='TSV', default=str(FILL_VARIANTS), help='E3 adds the new variants here (default %(default)s)')
    ap.add_argument('--fork', metavar='BUILD', help='copy the seed of BUILD (its volume and pack) to --volume and SW5_SEED_BUILD first')
    ap.add_argument('--sample', type=int, default=0)
    ap.add_argument('--volume')
    ap.add_argument('--clean', action='store_true', help='remove the volume at the end')
    ap.add_argument('--no-export', action='store_true', help='--all without the loose tar')
    ap.add_argument('--resume', action='store_true')
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--containers', type=positive, default=env_int('SW5_SEED_CONTAINERS'))
    ap.add_argument('--services', type=positive, default=env_int('SW5_SEED_SERVICES'))
    ap.add_argument('--jobs', type=positive, default=env_int('SW5_SEED_JOBS'))
    ap.add_argument('--read-jobs', type=positive, default=env_int('SW5_SEED_READ_JOBS'))
    a = ap.parse_args(argv)
    a.failed_steps = []
    if a.fork and not a.volume:
        sys.exit('--fork needs --volume (a new volume for the copy)')
    if not a.volume:
        a.volume = os.environ.get('SW5_SEED_VOLUME') or ((a.fill or a.restore) and report_volume()) or 'sw5-seed-work'
    global DRY
    DRY = a.dry_run
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, 'reconfigure'):
            stream.reconfigure(errors='replace')
    BUILD.mkdir(parents=True, exist_ok=True); (BUILD / 'logs').mkdir(exist_ok=True)
    if not a.volume.startswith('sw5-seed-'):
        sys.exit('the volume name must start with sw5-seed- (the cleanup only touches that prefix)')
    try:
        if a.all:
            return run_all(a)
        if a.plan and plan(a):
            return 1
        if a.translate and translate(a, BUILD / 'plan', 'main', fresh=not a.resume):
            return 1
        if a.collect and not a.translate and collect_reports(a, BUILD / 'plan', 'main'):
            return 1
        if a.check and check(a):
            return 1
        if a.audit and not a.check and audit(a):
            return 1
        if a.classify and classify(a):
            return 1
        if a.texbuf and texbuf(a):
            return 1
        if a.attrint and attrint(a):
            return 1
        if a.variants and variants(a, a.variants):
            return 1
        if a.pairs and pairs(a):
            return 1
        if (a.pack or a.export) and pack(a, export=a.export):
            return 1
        if a.fork and fork(a, a.fork):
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
