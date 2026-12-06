#!/usr/bin/env python3
"""selftest.py -- the parts of the BC pack builder that need no game data (runs in Docker; `bcpack.py selftest` drives it).

  unit WORK --lib LIB      bcpack_ref.py's XXH64 vectors and tree hash; libbcx against bcpack_ref.py and bcx_best_of's rules
                           (bcpack_build.py --selftest); a test pack of random bytes (bcpack_ref.py mkcases) through the
                           independent reader (bcpack_read.py) and the phone's own reader (vk_bcpack.h, src/check_pack.c with
                           gcc: load, find every entry, pitched lookups hit with the right bytes, a left-out key misses)
  romfs DIR --lib LIB      a synthetic RomFS (romfs.bin + index.json) in SW5's layout, made only of generated pictures and
                           random blocks: two data files (one with a PDRK prefix) of IDRK entries, zlib-chunked and stored,
                           holding G1T containers of every BC type the game uses (BC1, BC2, BC3, BC4, BC5, BC6H, BC7) as 2D
                           textures with mip chains, a 2D array with two equal layers, a cube, a 3D texture, a non-power-of-two
                           size, a texture repeated in the other file (dedup), an RGBA8 texture (not BC: skipped) and an entry
                           of another type. bcpack.py then runs the census, the build, the checks and the --add-blocks test
                           on it exactly as on the game's RomFS.
Everything it writes is synthetic (no game bytes)."""
import argparse
import hashlib
import json
import random
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import bcpack_ref as ref   # noqa: E402
import bcpack_read         # noqa: E402

IDRK, TYPE_G1T = b'IDRK0000', 0xafbec60c
NVN = {0x59: 0x42, 0x5a: 0x43, 0x5b: 0x44, 0x5c: 0x49, 0x5d: 0x4b, 0x5e: 0x50, 0x5f: 0x4d}


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


def run(cmd, **kw):
    log('$ ' + ' '.join(str(c) for c in cmd))
    return subprocess.run([str(c) for c in cmd], **kw)


# ------------------------------------------------------------------------------------------------ unit
def unit(work, lib):
    work = Path(work)
    work.mkdir(parents=True, exist_ok=True)
    res, ok = {}, True
    r = run([sys.executable, '-B', TOOLS / 'bcpack_ref.py', 'selftest'], capture_output=True, text=True)
    res['bcpack_ref'] = dict(ok=r.returncode == 0, out=r.stdout.strip()[-300:])
    ok &= r.returncode == 0
    r = run([sys.executable, '-B', TOOLS / 'bcpack_build.py', '--selftest', '--lib', lib], capture_output=True, text=True)
    res['libbcx'] = dict(ok=r.returncode == 0, out=(r.stdout + r.stderr).strip()[-600:])
    ok &= r.returncode == 0
    r = run([sys.executable, '-B', TOOLS / 'bcpack_ref.py', 'mkcases', work], capture_output=True, text=True)
    ok &= r.returncode == 0
    P = bcpack_read.Pack(work / 'test.bcpack')
    res['reader'] = dict(ok=not P.problems, count=P.count, config=f'{P.config:#x}', problems=P.problems)
    ok &= not P.problems
    exe = work / 'check_pack'
    cc = run(['gcc', '-O2', '-std=gnu11', '-Wall', f'-I{Path(lib) / "include"}', TOOLS / 'src' / 'check_pack.c', '-o', exe, '-lpthread'],
             capture_output=True, text=True)
    if cc.returncode:
        res['c_reader'] = dict(ok=False, compile=cc.stderr[-1500:])
        ok = False
    else:
        r = run([exe, work / 'test.bcpack', work / 'cases.bin', P.count, P.config], capture_output=True, text=True)
        c = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
        c.update(ok=r.returncode == 0 and c.get('hits') == 9 and c.get('misses_ok') == 1, exit=r.returncode,
                 stderr_tail=r.stderr.strip().splitlines()[-3:])
        res['c_reader'] = c
        ok &= c['ok']
    res['ok'] = bool(ok)
    (work / 'unit.json').write_text(json.dumps(res, indent=1), encoding='utf-8')
    for k, v in res.items():
        if k != 'ok':
            log(f'unit {k}: {"ok" if v.get("ok") else "FAILED"} {json.dumps({x: y for x, y in v.items() if x not in ("ok", "out", "stderr_tail")})[:300]}')
    log('UNIT TESTS PASSED' if ok else 'UNIT TESTS FAILED')
    return 0 if ok else 1


# ------------------------------------------------------------------------------------------------ synthetic RomFS
def bc_slice(cli, fmt, w, h, seed, tmp):
    """w x h texels of tight BC block rows: a generated picture (bcx gen pic), random blocks for BC6H"""
    kind = 'rnd' if fmt == 0x50 else 'pic'
    subprocess.run([str(cli), 'gen', f'{fmt:#x}', str(w), str(h), kind, str(seed), str(tmp)], check=True, capture_output=True)
    b = tmp.read_bytes()
    assert len(b) == (w + 3) // 4 * ((h + 3) // 4) * ref.bpb(fmt), (fmt, w, h, len(b))
    return b


def texture(cli, tmp, typ, kind, w, h, mips, layers=1, d=1, seed=1, same_layers=False, explicit=False):
    """a G1T texture record: header word, flags, extension and its data in mip-major order (mip, layer, face, depth)"""
    faces = 6 if kind in (1, 4) else 1
    data = []
    if typ == 0x01:   # RGBA8: not BC, the builder skips it
        r = random.Random(seed)
        for lv in range(mips):
            data.append(bytes(r.getrandbits(8) for _ in range(max(w >> lv, 1) * max(h >> lv, 1) * 4 * layers * faces)))
    else:
        fmt = NVN[typ]
        for lv in range(mips):
            lw, lh, ld = max(w >> lv, 1), max(h >> lv, 1), max(d >> lv, 1) if kind == 2 else 1
            for layer in range(layers):
                for face in range(faces):
                    for z in range(ld):
                        s = seed * 1000 + lv * 100 + (0 if same_layers and layer == layers - 1 else layer) * 10 + face * 3 + z
                        data.append(bc_slice(cli, fmt, lw, lh, s, tmp))
    l2 = lambda v: max(v - 1, 0).bit_length()   # noqa: E731
    w0 = kind | mips << 4 | typ << 8 | l2(w) << 16 | l2(h) << 20 | (l2(d) if kind == 2 else 0) << 24
    flags, ext = 0, b''
    if layers > 1 or explicit:
        flags = 0x10000000
        ext = struct.pack('<IIIII', 0x14, 0, layers << 4, w, h) if explicit else struct.pack('<III', 0xc, 0, layers << 4)
    return struct.pack('<II', w0, flags) + ext + b''.join(data)


def g1t(texs):
    n = len(texs)
    tbl = 0x1c + 4 * n
    offs, pos = [], tbl + 4 * n
    for t in texs:
        offs.append(pos - tbl)
        pos += len(t)
    return b'GT1G0600' + struct.pack('<5I', pos, tbl, n, 0, 0) + bytes(4 * n) + struct.pack(f'<{n}I', *offs) + b''.join(texs)


def idrk(x, typ, ktid, zipped):
    """one IDRK entry: the 0x30-byte header, then the data stored (flags 0) or as 16 KiB zlib chunks (flags 0x100000)"""
    if zipped:
        body = b''.join(struct.pack('<I', len(c)) + c for c in (zlib.compress(x[i:i + 0x4000], 6) for i in range(0, len(x), 0x4000)))
        body += struct.pack('<I', 0)
    else:
        body = x
    h = IDRK + struct.pack('<QQQ', 0x30 + len(body), len(body), len(x)) + struct.pack('<IIII', 0, ktid, typ, 0x100000 if zipped else 0)
    return h + body


def data_file(entries, pdrk=False):
    out = bytearray(b'PDRK0000' + bytes(8) if pdrk else b'')
    for e in entries:
        out += e
        out += bytes(-len(out) % 16)
    return bytes(out + bytes(32))


def romfs(d, lib):
    d = Path(d)
    d.mkdir(parents=True, exist_ok=True)
    cli = Path(lib) / 'bcx-x64-sse41'
    tmp = Path('/tmp/selftest-gen.bin')
    t0 = time.time()
    bc1 = texture(cli, tmp, 0x59, 0, 128, 128, 8, seed=1)
    a = [idrk(g1t([bc1]), TYPE_G1T, 0x1001, True),
         idrk(g1t([texture(cli, tmp, 0x5b, 0, 64, 32, 3, seed=2), texture(cli, tmp, 0x5c, 0, 64, 64, 7, seed=3)]), TYPE_G1T, 0x1002, False),
         idrk(bytes(random.Random(4).getrandbits(8) for _ in range(40000)), 0x11111111, 0x1003, True),
         idrk(g1t([texture(cli, tmp, 0x5f, 3, 32, 32, 2, layers=3, seed=5, same_layers=True)]), TYPE_G1T, 0x1004, True),
         idrk(g1t([texture(cli, tmp, 0x5e, 1, 16, 16, 5, seed=6)]), TYPE_G1T, 0x1005, True)]
    b = [idrk(g1t([texture(cli, tmp, 0x5d, 2, 16, 16, 3, d=8, seed=7)]), TYPE_G1T, 0x2001, True),
         idrk(g1t([bc1]), TYPE_G1T, 0x2002, True),
         idrk(g1t([texture(cli, tmp, 0x59, 0, 40, 24, 1, seed=8, explicit=True), texture(cli, tmp, 0x01, 0, 8, 8, 1, seed=9),
                   texture(cli, tmp, 0x5a, 0, 8, 8, 2, seed=10)]), TYPE_G1T, 0x2003, False)]
    files = [('asset/release/synth.rdb.bin', data_file(a, pdrk=True)), ('asset/release/data/0001.file', data_file(b)),
             ('other/readme.bin', b'synthetic RomFS of selftest.py: no game data\n')]
    blob, rows = bytearray(bytes(0x200)), []
    for path, content in files:
        blob += bytes(-len(blob) % 0x200)
        rows.append(dict(path=path, offset=len(blob), size=len(content)))
        blob += content
    (d / 'romfs.bin').write_bytes(bytes(blob))
    idx = dict(status='synthetic', romfs_size=len(blob), romfs_sha256=hashlib.sha256(blob).hexdigest(), files=rows,
               integrity='selftest.py: generated pictures and random blocks, no game data')
    (d / 'index.json').write_text(json.dumps(idx, indent=1), encoding='utf-8')
    log(f'synthetic RomFS: {len(blob):,} B, {len(rows)} files, {len(a) + len(b)} entries (7 G1T containers, 10 textures, 9 of them BC) -> {d}; '
        f'{time.time() - t0:.1f} s')
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('cmd', choices=['unit', 'romfs'])
    ap.add_argument('dir')
    ap.add_argument('--lib', default='/out/lib')
    a = ap.parse_args()
    return unit(a.dir, a.lib) if a.cmd == 'unit' else romfs(a.dir, a.lib)


if __name__ == '__main__':
    sys.exit(main())
