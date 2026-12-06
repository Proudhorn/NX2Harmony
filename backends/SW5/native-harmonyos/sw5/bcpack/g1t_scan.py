"""g1t_scan.py -- the census of Samurai Warriors 5's G1T textures that the offline BC pack builder reads (read-only).

Trimmed from the census of 2026-12-06 (prepared/sw5/bcpack/g1t_scan.py): the walk, the G1T parse and the table are the
same code, so textures.tsv.gz has the same rows and columns; the research parts (--deep nested search, LINKDATA, the
swizzle / layer-order tests and their PNG previews) are left out. The builder and the checks import inflate, g1t_parse,
mip_bytes, TYPES, IDRK and TYPE_G1T from here.

Reads romfs.bin through index.json (no extraction). Walks every IDRK entry of asset/release/*.rdb.bin* and
asset/release/data/*.file (zero padding between entries, the next entry 16-aligned within 64 KB, zlib in 16 KB chunks when
flags = 0x100000), reads the type-KTID-0xafbec60c entries as G1T ('GT1G' + version) and parses every texture header the way
main's loader does (docs/review/p4-textures.md 2):

  container: 'GT1G', version '0600' (u32 LE compared), u32 total, u32 table offset (= 0x1c + 4n), u32 n, u32 platform,
             u32 global extension size; at the table offset n u32 offsets (relative to the table)
  texture:   u32 word0 = kind 0-3 (0 2D, 1 cube, 2 3D, 3 2D array, 4 cube array), mips 4-7, G1T type 8-15, log2 w 16-19,
             log2 h 20-23, log2 d 24-27, 28-31 extra; u32 flags; for version >= 0600 and flags >> 28 != 0 an extension
             (u32 size, u32, u32 layers in bits 4-15 (0 = 1), width +0xc / height +0x10 when size > 0xc); data follows
  data size  = layers x faces x sum over mips of (BC: blocks x 8|16; else w x h x d x bpp / 8); checked against the bytes
             up to the next texture (or the container's end) for every texture

Every other entry is looked at too: its first bytes (one zlib chunk) for a 'GT1G' magic. The RDB indexes
(asset/release/*.rdb, _DRK0000) are walked: every G1T record must locate a G1T entry the walk saw.

Writes <out>/census.json (counts, sizes, problems; no texture bytes) and <out>/textures.tsv.gz (one row per texture: data
file, entry offset, file KTID, index, type, class, NVN format, kind, w, h, d, layers, faces, mips, flags, data offset in the
inflated G1T, bytes, BLAKE2b-128 of the payload, BC1 transparent blocks (with --bc1-alpha, else '-'), per-mip BLAKE2b-64).
Both are game-derived metadata: they stay under prepared/ (gitignored), never git or the network.

usage (Python 3.12+, standard library; bcpack.py runs it in Docker):
  python3 -B g1t_scan.py --romfs DIR --out DIR [--jobs N] [--sample K] [--bc1-alpha]
    --romfs  folder with romfs.bin and index.json
    --out    where census.json and textures.tsv.gz go
    --jobs   worker processes (bcpack.py passes its probe's decision; default min(8, CPUs - 1))
    --sample K   only every K-th work unit (a trial: the census and any pack built from it are partial)
    --bc1-alpha  count the BC1 blocks that use the transparent index (the census of 2026-12-06 did; the builder does not
                 need it)
"""
import argparse
import concurrent.futures as cf
import gzip
import hashlib
import json
import multiprocessing as mp
import os
import struct
import sys
import time
import zlib
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True
MiB = 1 << 20

IDRK, PDRK, DRK, G1T = b'IDRK0000', b'PDRK0000', b'_DRK0000', b'GT1G'
TYPE_G1T = 0xafbec60c
UNIT = 64 << 20
HEAD = 1 << 16
PAD_MAX = 0x10000
WINDOW = 256 << 10                   # plan_file's read-ahead
VER_EXT = 0x30303630                 # '0600' as a u32 LE: versions >= this may carry a per-texture extension

# G1T type -> (name, BC class or None, bits per texel, NVN format main maps it to (sRGB variant in parentheses)).
# The ten seen in SW5 are main's own table (p4-textures.md 2.2); the rest are the community's names (gust_tools g1t.c,
# Noesis), listed so an unexpected one is named, never seen here.
TYPES = {
    0x00: ('RGBA8 (alt order)', None, 32, None), 0x01: ('RGBA8', None, 32, 0x25), 0x02: ('R32F', None, 32, 0x0a),
    0x03: ('RGBA16F', None, 64, 0x29), 0x04: ('RGBA32F', None, 128, 0x2e),
    0x06: ('BC1 (DXT1)', 'BC1', 4, 0x42), 0x07: ('BC2 (DXT3)', 'BC2', 8, 0x43), 0x08: ('BC3 (DXT5)', 'BC3', 8, 0x44),
    0x59: ('BC1', 'BC1', 4, 0x42), 0x5a: ('BC2', 'BC2', 8, 0x43), 0x5b: ('BC3', 'BC3', 8, 0x44), 0x5c: ('BC4', 'BC4', 4, 0x49),
    0x5d: ('BC5', 'BC5', 8, 0x4b), 0x5e: ('BC6H UF16', 'BC6H', 8, 0x50), 0x5f: ('BC7', 'BC7', 8, 0x4d),
    0x60: ('BC1 (PS4 tiled, community)', 'BC1', 4, None), 0x62: ('BC3 (PS4 tiled, community)', 'BC3', 8, None),
}
KIND = {0: '2D', 1: 'cube', 2: '3D', 3: '2D array', 4: 'cube array'}
FACES = {1: 6, 4: 6}
TSV_HEAD = ('file\tentry\tktid\tidx\ttype\tclass\tnvn\tkind\tw\th\td\tlayers\tfaces\tmips\tflags\tword0_top\text\tdata_off\tbytes\t'
            'blake2b128\tbc1_transparent_blocks\tmip_slice_blake2b64\n')


# ---------------------------------------------------------------- the IDRK walk
def plan_file(args):
    """one data file's IDRK entries -> ([(path, file offset, start, end, entries, giant)] of about UNIT bytes each, cut at
    entry boundaries; problems). One header read per entry: the files are walked in parallel (the reads are small, and
    through a Docker bind mount each one costs a round trip)"""
    romfs_bin, path, off, size = args
    units, problems = [], []
    win, wo = b'', 0                 # a read-ahead window of the file at offset wo: runs of small entries cost one read

    def at(o, n):
        nonlocal win, wo
        if not (wo <= o and o + n <= wo + len(win)):
            wo, win = o, os.pread(fd, max(n, min(WINDOW, size - o)), off + o)
        return win[o - wo:o - wo + n]
    with open(romfs_bin, 'rb', buffering=0) as f:
        fd = f.fileno()
        o = 16 if at(0, 16)[:8] == PDRK else 0
        starts = []
        while o < size:
            h = at(o, 0x30)
            if h[:8] != IDRK:
                w = at(o, min(size - o, PAD_MAX + 8))
                k = w.find(IDRK)
                if k < 0 and len(w) == size - o and not any(w):
                    break
                if k < 0 or (o + k) % 16 or any(w[:k]):
                    problems.append(f'/{path}: no IDRK entry at {o:#x}')
                    break
                o += k
                continue
            esz = struct.unpack_from('<Q', h, 8)[0]
            if esz < 0x30 or o + esz > size:
                problems.append(f'/{path}: entry at {o:#x} of length {esz:#x} runs past the file')
                break
            starts.append((o, esz))
            o += esz
    cur, cs = [], None
    for o, esz in starts:
        if esz > UNIT:
            if cur:
                units.append((path, off, cs, o, len(cur), False))
                cur = []
            units.append((path, off, o, o + esz, 1, True))
            continue
        if cur and o + esz - cs > UNIT:
            units.append((path, off, cs, o, len(cur), False))
            cur = []
        if not cur:
            cs = o
        cur.append(o)
    if cur:
        units.append((path, off, cs, starts[-1][0] + starts[-1][1], len(cur), False))
    return units, problems


def plan_units(romfs_bin, rows, sample=1, ex=None):
    """every data file's units, in index order (plan_file, in the pool ex when given: the largest files first); every K-th
    unit with sample K"""
    order = sorted(range(len(rows)), key=lambda i: -rows[i][2])
    jobs = [(romfs_bin,) + tuple(rows[i]) for i in order]
    got = dict(zip(order, ex.map(plan_file, jobs) if ex else map(plan_file, jobs)))
    res = [got[i] for i in range(len(rows))]
    units = [u for r in res for u in r[0]]
    problems = [p for r in res for p in r[1]]
    if sample > 1:
        units = units[::sample]
    return units, problems


def inflate(d, a, b, flags, head=0):
    """an entry's data: stored (flags 0) or zlib chunks (0x100000). head: only about that many first bytes"""
    if flags == 0:
        return bytes(d[a:min(b, a + head) if head else b])
    if flags != 0x100000:
        raise ValueError(f'flags {flags:#x}')
    out, p, n = [], a, 0
    while True:
        if p + 4 > b:
            raise ValueError('chunk list runs past the entry')
        cs = struct.unpack_from('<I', d, p)[0]
        p += 4
        if not cs:
            break
        if p + cs > b:
            raise ValueError(f'chunk of {cs:#x} B runs past the entry')
        z = zlib.decompressobj()
        c = z.decompress(d[p:p + cs])
        if not z.eof or z.unused_data or len(c) > 0x4000:
            raise ValueError(f'chunk at +{p - a:#x}')
        out.append(c)
        n += len(c)
        p += cs
        if head and n >= head:
            break
    return b''.join(out)


# ---------------------------------------------------------------- G1T
def mip_bytes(cls, bpp, w, h, d, lv):
    lw, lh, ld = max(1, w >> lv), max(1, h >> lv), max(1, d >> lv)
    if cls:
        return ((lw + 3) // 4) * ((lh + 3) // 4) * (bpp * 2) * ld
    return lw * lh * ld * bpp // 8


def g1t_parse(x):
    """one container -> (facts, [texture dicts], problems)"""
    if len(x) < 0x1c or x[:4] != G1T:
        return None, [], ['no GT1G magic']
    ver_u32 = struct.unpack_from('<I', x, 4)[0]
    total, tbl, n, plat, gext = struct.unpack_from('<5I', x, 8)
    facts = dict(ver=x[4:8].decode('latin1'), n=n, plat=plat, gext=gext, tbl_ok=tbl == 0x1c + 4 * n, total_short=len(x) - total)
    probs = []
    if tbl + 4 * n > len(x):
        return facts, [], ['offset table past the end']
    offs = struct.unpack_from(f'<{n}I', x, tbl)
    pre = struct.unpack_from(f'<{n}I', x, 0x1c) if tbl >= 0x1c + 4 * n else ()
    starts = sorted(set(tbl + o for o in offs))
    nxt = {s: (starts[k + 1] if k + 1 < len(starts) else len(x)) for k, s in enumerate(starts)}
    texs = []
    for i, o in enumerate(offs):
        a = tbl + o
        if a + 8 > len(x):
            probs.append(f'texture {i} header past the end')
            continue
        w0, flags = struct.unpack_from('<II', x, a)
        kind, mips, typ = w0 & 0xf, (w0 >> 4) & 0xf, (w0 >> 8) & 0xff
        dx, dy, dz, top = (w0 >> 16) & 0xf, (w0 >> 20) & 0xf, (w0 >> 24) & 0xf, w0 >> 28
        w, h, d = 1 << dx, 1 << dy, (1 << dz) if kind == 2 else 1
        p, ext, lw, ew1 = a + 8, 0, 0, 0
        if ver_u32 >= VER_EXT and flags >> 28:
            ext, ew1, lw = struct.unpack_from('<III', x, p)
            if ext > 0xc:
                w, h = struct.unpack_from('<II', x, p + 0xc)
            p += ext
        layers = ((lw >> 4) & 0xfff) or 1
        faces = FACES.get(kind, 1)
        t = dict(idx=i, typ=typ, kind=kind, mips=max(1, mips), mips_raw=mips, w=w, h=h, d=d, layers=layers, faces=faces,
                 ext=ext, ext_w1=ew1, ext_w2=lw, flags=flags, top=top, pre=pre[i] if pre else None, data=p, have=nxt[a] - p)
        ty = TYPES.get(typ)
        if not ty:
            probs.append(f'texture {i}: unknown G1T type {typ:#x}')
            t['bytes'] = None
        else:
            chain = [mip_bytes(ty[1], ty[2], w, h, d, lv) for lv in range(t['mips'])]
            t['chain'] = chain
            t['bytes'] = sum(chain) * layers * faces
            if t['bytes'] != t['have']:
                probs.append(f'texture {i} type {typ:#x} {KIND.get(kind, kind)} {w}x{h}x{d} mips {mips} layers {layers}: '
                             f'{t["bytes"]} B by the header, {t["have"]} B in the container')
        texs.append(t)
    return facts, texs, probs


def bc1_alpha(buf):
    """(blocks, 3-colour blocks (c0 <= c1), blocks using index 3 = transparent black)"""
    n3 = nt = 0
    for c0, c1, idx in struct.iter_unpack('<HHI', buf):
        if c0 <= c1:
            n3 += 1
            if idx & (idx >> 1) & 0x55555555:
                nt += 1
    return len(buf) // 8, n3, nt


# ---------------------------------------------------------------- worker
def scan_unit(args):
    romfs_bin, (path, off, start, end, nent, giant), bc1a = args
    res = dict(tex=[], g1t=[], probs=[], types=Counter(), entries=0, head_g1t_other=0, inflated=0)
    with open(romfs_bin, 'rb') as f:
        f.seek(off + start)
        if giant:
            d = f.read(min(end - start, 0x30 + HEAD))
            typ = struct.unpack_from('<I', d, 0x28)[0]
            if typ == TYPE_G1T:
                f.seek(off + start)
                d = f.read(end - start)
        else:
            d = f.read(end - start)
    o = 0
    while o < len(d):
        if d[o:o + 8] != IDRK:
            k = d.find(IDRK, o, o + PAD_MAX + 8)
            if k < 0:
                break
            o = k
            continue
        esz, csz, length = struct.unpack_from('<QQQ', d, o + 8)
        fk, typ, flags = struct.unpack_from('<III', d, o + 0x24)
        a, b = o + esz - csz, o + esz
        res['entries'] += 1
        res['types'][typ] += 1
        label = f'/{path}@{start + o:#x}'
        full = typ == TYPE_G1T
        try:
            if b > len(d):   # a giant entry read only in part
                x = inflate(d, a, len(d), flags, 16)
                full = False
            else:
                x = inflate(d, a, b, flags, 0 if full else 16)
        except (ValueError, zlib.error) as e:
            res['probs'].append(f'{label}: unreadable ({e})')
            o += esz
            continue
        if full and len(x) != length:
            res['probs'].append(f'{label}: {len(x)} B inflated, header says {length}')
        if typ == TYPE_G1T or x[:4] == G1T:
            if typ != TYPE_G1T:
                res['head_g1t_other'] += 1
                res['probs'].append(f'{label}: GT1G magic in type {typ:#x}')
                o += esz
                continue
            if x[:4] != G1T:
                res['probs'].append(f'{label}: G1T type without GT1G magic')
                o += esz
                continue
            res['inflated'] += len(x)
            facts, texs, probs = g1t_parse(x)
            res['probs'] += [f'{label}: {p}' for p in probs]
            if facts:
                facts.update(path=path, entry=start + o, ktid=fk, size=len(x), csize=csz, flags=flags)
                res['g1t'].append(facts)
            for t in texs:
                t.update(path=path, entry=start + o, ktid=fk)
                if t.get('bytes') is not None and t['bytes'] == t['have']:
                    payload = memoryview(x)[t['data']:t['data'] + t['bytes']]
                    t['hash'] = hashlib.blake2b(payload, digest_size=16).hexdigest()
                    nl, p0, mh = t['layers'] * t['faces'], 0, []
                    for c in t['chain']:
                        mh.append(hashlib.blake2b(payload[p0:p0 + c * nl], digest_size=8).hexdigest())
                        p0 += c * nl
                    t['mip_hashes'] = ','.join(mh)
                    if bc1a and TYPES[t['typ']][1] == 'BC1':
                        t['bc1'] = bc1_alpha(payload)
                t.pop('chain', None)
                res['tex'].append(t)
        o += esz
    res['types'] = dict(res['types'])
    return res


def rdb_indexes(romfs_bin, files, g1t_entries):
    """G1T records of the RDB indexes against the walk's G1T entries {(path, entry offset): ktid}"""
    import re
    loc_re = re.compile(rb'([0-9a-f]+)@([0-9a-f]+)(?:#([0-9a-f]+)(?:&([0-9a-f]+))?)?')
    by = {p: (o, s) for p, o, s in files}
    out = dict(indexes=0, g1t_records=0, g1t_located=0, g1t_found=0, g1t_missing_bin=0, g1t_no_location=0, g1t_mismatch=0, problems=[])
    hit = set()
    with open(romfs_bin, 'rb') as f:
        for name in sorted(p for p in by if p.startswith('asset/release/') and p.endswith('.rdb')):
            off, size = by[name]
            f.seek(off)
            d = f.read(size)
            if d[:8] != DRK:
                out['problems'].append(f'/{name}: not _DRK0000')
                continue
            out['indexes'] += 1
            first, _, count = struct.unpack_from('<III', d, 8)
            o, n = first, 0
            while o + 0x30 <= size and d[o:o + 8] == IDRK:
                rs, ls = struct.unpack_from('<QQ', d, o + 8)
                fid, typ = struct.unpack_from('<II', d, o + 0x24)
                n += 1
                if typ == TYPE_G1T:
                    out['g1t_records'] += 1
                    loc = d[o + rs - ls:o + rs].rstrip(b'\0')
                    m = loc_re.fullmatch(loc) if loc else None
                    if not m:
                        out['g1t_no_location'] += 1
                    else:
                        out['g1t_located'] += 1
                        eo = int(m.group(1), 16)
                        data = f'{name}.bin' + (m.group(3).decode() if m.group(3) else '') + ('_' + m.group(4).decode() if m.group(4) else '')
                        if data not in by:
                            out['g1t_missing_bin'] += 1
                        elif g1t_entries.get((data, eo)) == fid:
                            out['g1t_found'] += 1
                            hit.add((data, eo))
                        else:
                            out['g1t_mismatch'] += 1
                o = (o + rs + 3) & ~3
            if n != count:
                out['problems'].append(f'/{name}: {n} records walked, header says {count}')
    out['g1t_entries_unreferenced'] = len(set(g1t_entries) - hit)
    return out


def default_jobs():
    n = os.cpu_count() or 2
    try:
        n = len(os.sched_getaffinity(0))
    except AttributeError:
        pass
    return max(1, min(8, n - 1))


def main():
    ap = argparse.ArgumentParser(description='SW5 G1T census for the BC pack builder')
    ap.add_argument('--romfs', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--sample', type=int, default=1)
    ap.add_argument('--bc1-alpha', action='store_true')
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    romfs = Path(a.romfs)
    romfs_bin = str(romfs / 'romfs.bin')
    idx = json.loads((romfs / 'index.json').read_text(encoding='utf-8'))
    files = [(f['path'], f['offset'], f['size']) for f in idx['files']]
    data = [r for r in files if r[0].startswith('asset/release/') and not r[0].endswith('.rdb') and r[2] > 16]
    jobs = a.jobs or default_jobs()
    t0 = time.time()
    tex, g1t, problems = [], [], []
    types, tot = Counter(), Counter()
    ctx = mp.get_context('fork') if 'fork' in mp.get_all_start_methods() else None
    with cf.ProcessPoolExecutor(jobs, mp_context=ctx) as ex:
        units, probs = plan_units(romfs_bin, data, a.sample, ex)
        t_plan = time.time() - t0
        problems += probs
        print(f'census: {len(data)} data files, {sum(r[2] for r in data):,} B; {len(units)} units (sample 1/{a.sample}); {jobs} workers; '
              f'walk problems {len(probs)}; plan {t_plan:.1f} s', flush=True)
        for r in ex.map(scan_unit, [(romfs_bin, u, a.bc1_alpha) for u in sorted(units, key=lambda u: u[2] - u[3])]):
            tex += r['tex']
            g1t += r['g1t']
            problems += r['probs']
            types.update(r['types'])
            for k in ('entries', 'head_g1t_other', 'inflated'):
                tot[k] += r[k]
    t1 = time.time()
    print(f'census: {tot["entries"]:,} entries in {t1 - t0:.1f} s ({tot["inflated"] / MiB:,.0f} MiB of G1T inflated); G1T containers '
          f'{len(g1t):,}, textures {len(tex):,}; problems {len(problems)}', flush=True)
    for p in problems[:20]:
        print('  problem:', p)
    rep = dict(romfs_sha256=idx.get('romfs_sha256'), romfs_size=idx.get('romfs_size'), sample=a.sample, bc1_alpha=a.bc1_alpha, jobs=jobs,
               data_files=len(data), units=len(units), entries=tot['entries'], g1t_containers=len(g1t), textures=len(tex),
               problems=problems[:200], problem_count=len(problems), entry_types={f'{k:#010x}': v for k, v in types.most_common()},
               gt1g_head_in_other_types=tot['head_g1t_other'], g1t_inflated_bytes=tot['inflated'])
    if a.sample == 1:
        rep['rdb'] = rdb_indexes(romfs_bin, files, {(g['path'], g['entry']): g['ktid'] for g in g1t})
    sized = [t for t in tex if t.get('bytes') is not None]
    rep['size_check'] = dict(textures=len(tex), sized=len(sized), equal=sum(1 for t in sized if t['bytes'] == t['have']))
    by = defaultdict(Counter)
    for t in sized:
        e = by[f'{t["typ"]:#04x}']
        e['textures'] += 1
        e['bytes'] += t['bytes']
    rep['by_type'] = {k: dict(v, name=TYPES[int(k, 16)][0], bc=TYPES[int(k, 16)][1]) for k, v in sorted(by.items())}
    bc = [t for t in sized if TYPES[t['typ']][1]]
    rep['bc_total'] = dict(textures=len(bc), bytes=sum(t['bytes'] for t in bc))
    rep['seconds'] = dict(plan=round(t_plan, 1), scan=round(t1 - t0 - t_plan, 1), total=round(time.time() - t0, 1))
    try:
        import resource
        rep['max_rss_mib'] = dict(main=round(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss / 1024, 1),
                                  largest_worker=round(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss / 1024, 1))
    except ImportError:
        pass
    tmp = out / 'textures.tsv.gz.tmp'
    with gzip.open(tmp, 'wt', encoding='utf-8') as f:
        f.write(TSV_HEAD)
        for t in sorted(tex, key=lambda t: (t['path'], t['entry'], t['idx'])):
            ty = TYPES.get(t['typ'], ('?', None, 0, None))
            nvn = f'{ty[3]:#04x}' if ty[3] else '-'
            f.write(f'{t["path"].split("/")[-1]}\t{t["entry"]:#x}\t{t["ktid"]:#010x}\t{t["idx"]}\t{t["typ"]:#04x}\t{ty[1] or "-"}\t{nvn}\t')
            f.write(f'{KIND.get(t["kind"], t["kind"])}\t{t["w"]}\t{t["h"]}\t{t["d"]}\t{t["layers"]}\t{t["faces"]}\t{t["mips"]}\t'
                    f'{t["flags"]:#010x}\t{t["top"]}\t{t["ext"]}\t{t["data"]:#x}\t{t.get("bytes")}\t{t.get("hash", "-")}\t'
                    f'{t["bc1"][2] if "bc1" in t else "-"}\t{t.get("mip_hashes", "-")}\n')
    os.replace(tmp, out / 'textures.tsv.gz')
    (out / 'census.json').write_text(json.dumps(rep, indent=1), encoding='utf-8')
    print(f'census: wrote {out / "textures.tsv.gz"} and census.json; {len(sized):,} sized textures, BC {rep["bc_total"]}; '
          f'{rep["seconds"]["total"]} s', flush=True)
    bad = rep['size_check']['equal'] != len(tex) or (rep.get('rdb') or {}).get('g1t_mismatch')
    if bad:
        print('census: WARNING: textures whose size disagrees with their container, or RDB records that do not match the walk', flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
