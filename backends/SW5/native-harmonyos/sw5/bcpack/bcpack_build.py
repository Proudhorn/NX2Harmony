#!/usr/bin/env python3
"""bcpack_build.py -- Samurai Warriors 5: every BC texture of the RomFS converted offline into the phone's staging bytes,
in one SW5BCPK1 pack (native-harmonyos/overlay/android/gfx/vk_bcpack.h is the format authority). Runs in Docker
(nativegames-tools:1); the driver bcpack.py (this folder) starts it. Game data: everything it writes goes to the output
folder (default prepared/sw5/bcpack, gitignored), never git or the network.

  input   <out>/census/textures.tsv.gz (the G1T census, g1t_scan.py: one row per texture, not rescanned) + the RomFS
          (romfs.bin, index.json) + <out>/lib (build_libbcx.sh: libbcx-sse41.so, libbcx-hq.so)
  slices  every BC texture, mip-major data: for each mip l, every layer x face (2D, arrays, cubes) or every depth slice
          (3D, depth max(d >> l, 1)); w = max(w >> l, 1), h = max(h >> l, 1); tight block rows (pitch-linear G1T data).
          The slice bytes of a texture must add up to its data size (asserted).
  key     (NVN format, sRGB folded, w, h, xxh64-tree-64k of the slice's block rows), computed by libbcx (vk_bcpack.h's
          own code).
  pass A  workers pull chunks of G1T entries (one data file, ascending offsets: streaming reads), inflate, slice, hash.
  layout  global dedup: the owner of a key is its first slice in the canonical order (file, entry, texture, mip,
          layer, face, depth); owners' payloads are laid out in that order, 16-byte aligned, after the sorted index.
          The whole file (header, index, checksum, every payload offset) is fixed before anything is encoded, so the
          pack's bytes depend neither on the worker count nor on the chunking.
  pass B  workers pull the chunks that own keys, inflate again, check each owned slice's hash, transcode it and pwrite the
          payload at its offset in the one output file (no shard files, no merge copy). Decode classes: libbcx-sse41, the
          phone's bytes. ETC2 classes: best of (--etc-candidates, default hq,q0,q1): the slice is encoded by every candidate
          encoder (hq = libbcx-hq full search at quality 1; q0 = libbcx-sse41 at quality 0, the phone's own live bytes;
          q1 = libbcx-sse41 at quality 1, stock etcpak), then libbcx-hq's bcx_best_of keeps per 4x4 block the candidate
          whose decode (bcx's ETC2 decoder) has the least RGB + A squared error against the phone's BC decode, ties to hq.
          So no block, and no slice, is worse than the phone's quality 0 by that measure.
  finish  header written last, fsync, rename <pack>.tmp -> <pack>; manifest.tsv.gz (one row per slice occurrence) and
          build.json (counts, bytes, phase seconds, sizing, encoders).

  --add-blocks DIR   top-up: miss blocks the phone wrote (<fmt>-<w>x<h>-<hash>.bc: tight block rows, vk_bcpack.h
          bcpk_note_miss) are checked (name, size, key), transcoded and written with the old entries into a NEW pack
          (--out); the base pack is only read.

  python3 -B bcpack_build.py --romfs /romfs --tsv /out/census/textures.tsv.gz --lib /out/lib --pack /out/pack/sw5.bcpack
                             [--workers N] [--sample K] [--chunk-mb M] [--etc-candidates hq,q0 | hq,q0,q1 | hq]
  python3 -B bcpack_build.py --add-blocks DIR --base /out/pack/sw5.bcpack --out /out/pack/sw5-add.bcpack [--workers N]
  python3 -B bcpack_build.py --selftest --lib /out/lib     the libraries against bcpack_ref.py and bcx_best_of's rules only

  header  tool and the config's ETC2 quality byte record the ETC2 encoder (vk_bcpack.h: record only, never validated):
          tool 2 quality 1 = hq alone (the a11 pack, sw5-a11.bcpack); tool 3 quality 2 = best of hq, q0;
          tool 3 quality 3 = best of hq, q0, q1.
"""
import argparse
import array
import ctypes
import gzip
import json
import multiprocessing as mp
import os
import re
import resource
import struct
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import g1t_scan            # noqa: E402  the census reader (inflate, g1t_parse, IDRK, TYPE_G1T), reused read-only
import bcpack_ref as ref   # noqa: E402  the format reference (HDR, ENT, canon, bpb, kind, out_bytes, slice_hash)

MiB = 1 << 20
# ETC2 candidate encoders: name -> (library, TOTK_OHOS_ETC_QUALITY passed to bcx_transcode)
ENCODERS = {'hq': ('hq', 1),     # libbcx-hq: etcpak ETCPAK_FULL_SEARCH (planar, ETC1, T/H on every block, by etcpak's luma error)
            'q0': ('sse', 0),    # libbcx-sse41 at quality 0: the phone's own live bytes (its default)
            'q1': ('sse', 1)}    # libbcx-sse41 at quality 1: stock etcpak with its mode heuristics
# candidate set -> header (tool, recorded ETC2 quality). Record only: vk_bcpack.h never validates either field.
CAND_SETS = {'hq': (2, 1),            # the a11 builder: hq alone (no best-of)
             'hq,q0': (3, 2),         # best of hq and the phone's quality 0, per block
             'hq,q0,q1': (3, 3)}      # the same plus stock quality 1
DEFAULT_CANDS = 'hq,q0,q1'   # q1 adds little (+0.02 dB over all texels) but costs little (+3 s a build)
CANDS = DEFAULT_CANDS.split(',')
TOOL, QUALITY = CAND_SETS[DEFAULT_CANDS]
CONFIG = ref.CFG_ETC | ref.CFG_E5 | QUALITY << 8 | 1 << 16
BO_ST_N = 16               # src/bcx_best.c: the stats array of bcx_best_of (picks [0, 4), SE [4, 8), SE kept 8, alpha halves
                           # differing 9, blocks 10, all candidates equal 11, RGB / A SE kept 12 / 13, texels 14)


def set_candidates(spec):
    """the ETC2 candidate set for this run (module globals: the workers inherit them through fork)"""
    global CANDS, TOOL, QUALITY, CONFIG
    if spec not in CAND_SETS:
        raise SystemExit(f'--etc-candidates {spec}: one of {", ".join(CAND_SETS)}')
    CANDS = spec.split(',')
    TOOL, QUALITY = CAND_SETS[spec]
    CONFIG = ref.CFG_ETC | ref.CFG_E5 | QUALITY << 8 | 1 << 16


KIND_NAME = ['ETC2_RGB8', 'ETC2_RGBA8', 'R8', 'RG8', 'RGBA8', 'RGBA16F', 'E5B9G9R9']
ETC_KINDS = (ref.ETC_RGB8, ref.ETC_RGBA8)
GATE = os.environ.get('BCPACK_GATE', '')   # the shared-PC signal file (bcpack.py: SW5_BCPACK_GATE, mounted read-only); '' = none
GATE_WORKERS = 8           # while it exists only workers 0-7 run (<= 8 threads; well under 6 GB)
LIBDIR = Path('/out/lib')  # --lib
BC_FMTS = list(range(0x41, 0x51))


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


def a16(n):
    return (n + 15) & ~15


# ------------------------------------------------------------------------------------------------ libbcx
class Bcx:
    def __init__(self, path):
        c = ctypes
        L = c.CDLL(str(path))
        L.bcx_tree_hash.restype = c.c_uint64
        L.bcx_tree_hash.argtypes = [c.c_void_p, c.c_size_t, c.c_size_t, c.c_size_t]
        L.bcx_xxh64.restype = c.c_uint64
        L.bcx_xxh64.argtypes = [c.c_void_p, c.c_size_t]
        L.bcx_transcode.restype = c.c_int
        L.bcx_transcode.argtypes = [c.c_uint32, c.c_void_p, c.c_size_t, c.c_uint32, c.c_uint32, c.c_void_p, c.c_int, c.c_int]
        L.bcx_out_size.restype = c.c_size_t
        L.bcx_out_size.argtypes = [c.c_uint32, c.c_uint32, c.c_uint32, c.c_int]
        for n in ('bcx_pk_canon', 'bcx_pk_bpb', 'bcx_pk_etc'):
            getattr(L, n).restype = c.c_int
            getattr(L, n).argtypes = [c.c_int]
        L.bcx_pk_kind.restype = c.c_int
        L.bcx_pk_kind.argtypes = [c.c_int, c.c_int, c.c_int]
        L.bcx_pk_out_bytes.restype = c.c_size_t
        L.bcx_pk_out_bytes.argtypes = [c.c_int, c.c_uint32, c.c_uint32]
        L.bcx_pk_sizes.restype = c.c_int
        L.bcx_lib_variant.restype = c.c_char_p
        L.bcx_lib_flags.restype = c.c_char_p
        self.has_best = hasattr(L, 'bcx_best_of')    # libbcx-hq only (src/bcx_best.c)
        if self.has_best:
            L.bcx_bestof_abi.restype = c.c_int
            L.bcx_best_of.restype = c.c_int
            L.bcx_best_of.argtypes = [c.c_uint32, c.c_void_p, c.c_size_t, c.c_uint32, c.c_uint32, c.POINTER(c.c_void_p), c.c_int, c.c_void_p,
                                      c.POINTER(c.c_uint64)]
            L.bcx_etc2_se.restype = c.c_int
            L.bcx_etc2_se.argtypes = [c.c_uint32, c.c_void_p, c.c_size_t, c.c_uint32, c.c_uint32, c.c_void_p, c.POINTER(c.c_uint64)]
        self.L, self.path = L, str(path)
        self.variant, self.flags = L.bcx_lib_variant().decode(), L.bcx_lib_flags().decode()

    def tree_hash(self, address, pitch, row_bytes, rows):
        return self.L.bcx_tree_hash(address, pitch, row_bytes, rows)

    def xxh64(self, b):
        return self.L.bcx_xxh64(addr(b), len(b))

    def transcode(self, fmt, address, pitch, w, h, kind, quality=0):
        """quality: TOTK_OHOS_ETC_QUALITY for the ETC2 classes (ignored by the decode classes)"""
        n = ref.out_bytes(kind, w, h)
        out = ctypes.create_string_buffer(n)
        r = self.L.bcx_transcode(fmt, address, pitch, w, h, out, 1, quality if kind in ETC_KINDS else 0)
        if r:
            raise RuntimeError(f'bcx_transcode {fmt:#x} {w}x{h} q{quality}: {r}')
        return out, n

    def best_of(self, fmt, address, pitch, w, h, bufs, st):
        """per block the best of the candidate payloads bufs (ctypes buffers), written into bufs[0]; st: BO_ST_N counters, added to"""
        arr = (ctypes.c_void_p * len(bufs))(*[ctypes.addressof(b) for b in bufs])
        r = self.L.bcx_best_of(fmt, address, pitch, w, h, arr, len(bufs), bufs[0], st)
        if r:
            raise RuntimeError(f'bcx_best_of {fmt:#x} {w}x{h}: {r}')

    def etc2_se(self, fmt, address, pitch, w, h, payload_address):
        """(RGB, A) squared error of an ETC2 payload against the BC decode, in-image texels"""
        se = (ctypes.c_uint64 * 2)()
        if self.L.bcx_etc2_se(fmt, address, pitch, w, h, payload_address, se):
            raise RuntimeError(f'bcx_etc2_se {fmt:#x} {w}x{h}')
        return se[0], se[1]

    def selftest(self):
        """the library against the published XXH64 values and bcpack_ref.py (the pure-Python reference)"""
        assert self.xxh64(b'') == 0xEF46DB3751D8E999 and self.xxh64(b'abc') == 0x44BC2CF5AD770999, 'XXH64 known values'
        assert self.L.bcx_pk_sizes() == (64 << 8 | 32), 'header / entry sizes'
        import random
        r = random.Random(1206)
        for size, extra in ((7, 0), (100, 0), (ref.LEAF, 0), (3 * ref.LEAF + 77, 0), (5000, 48), (300000, 16)):
            rows = 3
            rb = size // rows or 1
            pitch = rb + extra
            src = bytes(r.getrandbits(8) for _ in range(pitch * rows))
            want = ref.slice_hash(b''.join(src[i * pitch:i * pitch + rb] for i in range(rows)))
            got = self.tree_hash(addr(src), pitch, rb, rows)
            assert got == want, f'tree hash {size} {extra}: {got:#x} != {want:#x}'
        for f in BC_FMTS:
            etc = self.L.bcx_pk_etc(f)
            assert self.L.bcx_pk_canon(f) == ref.canon(f) and self.L.bcx_pk_bpb(f) == ref.bpb(f), f'fmt {f:#x}'
            k = self.L.bcx_pk_kind(f, etc, f == 0x50)
            assert k == ref.kind(f, etc=True, e5=True), f'kind {f:#x}: lib {k}, ref {ref.kind(f)}'
            for w, h in ((1, 1), (2, 2), (5, 3), (64, 32), (512, 512)):
                assert self.L.bcx_pk_out_bytes(k, w, h) == ref.out_bytes(k, w, h) == self.L.bcx_out_size(f, w, h, 1), f'out {f:#x} {w}x{h}'
        return True


def selftest_best(hq, sse):
    """bcx_best_of on random BC blocks (BC3 RGBA, BC1 RGB, BC7; odd sizes): every output block is one of the candidates'
    blocks at that place, never worse than any of them (bcx_etc2_se), and a candidate set of two equal payloads gives it back"""
    import random
    assert hq.has_best and hq.L.bcx_bestof_abi() == (1 << 8 | BO_ST_N), 'libbcx-hq without bcx_best_of (rebuild: bcpack.py lib)'
    r = random.Random(612)
    for fmt, w, h in ((0x44, 37, 21), (0x41, 16, 12), (0x4d, 8, 8), (0x42, 5, 3)):
        rb, rows = (w + 3) // 4 * ref.bpb(fmt), (h + 3) // 4
        src = bytes(r.getrandbits(8) for _ in range(rb * rows))
        if fmt == 0x4d:   # BC7: a valid mode bit in every block
            src = bytearray(src)
            for i in range(0, len(src), 16):
                src[i] = (src[i] & 0xc0) | 0x40
            src = bytes(src)
        kind = ref.kind(fmt)
        bb = 16 if kind == ref.ETC_RGBA8 else 8
        a, n = hq.transcode(fmt, addr(src), rb, w, h, kind, 1)
        b, _ = sse.transcode(fmt, addr(src), rb, w, h, kind, 0)
        A, B = bytes(a.raw[:n]), bytes(b.raw[:n])
        st = (ctypes.c_uint64 * BO_ST_N)()
        o = ctypes.create_string_buffer(A, n)
        hq.best_of(fmt, addr(src), rb, w, h, [o, ctypes.create_string_buffer(A, n)], st)
        assert o.raw[:n] == A and st[0] == st[10] and st[11] == st[10], f'best_of of two equal payloads {fmt:#x}'
        st = (ctypes.c_uint64 * BO_ST_N)()
        o = ctypes.create_string_buffer(A, n)
        hq.best_of(fmt, addr(src), rb, w, h, [o, ctypes.create_string_buffer(B, n)], st)
        O = o.raw[:n]
        assert all(O[i:i + bb] in (A[i:i + bb], B[i:i + bb]) for i in range(0, n, bb)), f'best_of {fmt:#x}: a block from nowhere'
        se = [sum(hq.etc2_se(fmt, addr(src), rb, w, h, addr(x))) for x in (O, A, B)]
        assert se[0] <= se[1] and se[0] <= se[2] and se[0] == st[8], f'best_of {fmt:#x}: SE {se} st {list(st)[:12]}'
        assert st[10] == (w + 3) // 4 * rows and st[14] == w * h, f'best_of {fmt:#x}: block / texel counts'
    return True


def encode(fmt, address, pitch, w, h, kind, acc):
    """one slice -> (payload buffer, size). Decode classes: libbcx-sse41 (the phone's bytes). ETC2 classes: every candidate
    of CANDS, then bcx_best_of (in place into the first). acc: per-format counters (bcx_best_of stats, encoder seconds)."""
    if kind not in ETC_KINDS:
        return G['sse'].transcode(fmt, address, pitch, w, h, kind)
    bufs = []
    for name in CANDS:
        lib, q = ENCODERS[name]
        t = time.time()
        b, n = G[lib].transcode(fmt, address, pitch, w, h, kind, q)
        acc[f'{name}_s'] += time.time() - t
        bufs.append(b)
    if len(bufs) > 1:
        t = time.time()
        st = (ctypes.c_uint64 * BO_ST_N)()
        G['hq'].best_of(fmt, address, pitch, w, h, bufs, st)
        acc['best_of_s'] += time.time() - t
        for i, v in enumerate(st):
            if v:
                acc[i] += v
    return bufs[0], n


def best_report(acc_by_fmt, cands):
    """build.json's etc2_best_of: per format and in all, blocks taken from each candidate, the squared error each would have
    had alone and the error kept, as PSNR over the in-image texels (RGB + A: 4 channels for RGBA8, 3 for RGB8)"""
    import math

    def psnr(se, n):
        return round(10 * math.log10(255 * 255 * n / se), 3) if se and n else 99.0
    out, tot = {}, Counter()
    for f in sorted(acc_by_fmt):
        a = acc_by_fmt[f]
        if not a.get(10):
            continue
        ch = 3 if f in (0x41, 0x45) else 4
        tot.update({k: v for k, v in a.items()})
        tot['channels_texels'] += ch * a[14]
        out[f'{f:#04x}'] = _best_one(a, cands, ch * a[14], psnr)
    if tot.get(10):
        out['ALL'] = _best_one(tot, cands, tot['channels_texels'], psnr)
    return out


def _best_one(a, cands, n, psnr):
    d = dict(blocks=a[10], texels=a[14], blocks_all_candidates_same=a[11], blocks_alpha_halves_differ=a[9],
             blocks_taken={c: a[i] for i, c in enumerate(cands)},
             blocks_taken_share={c: round(a[i] / a[10], 5) for i, c in enumerate(cands)},
             se={c: a[4 + i] for i, c in enumerate(cands)}, se_kept=a[8], se_kept_rgb=a[12], se_kept_a=a[13],
             psnr_rgba={c: psnr(a[4 + i], n) for i, c in enumerate(cands)}, psnr_rgba_kept=psnr(a[8], n),
             encoder_worker_seconds={c: round(a.get(f'{c}_s', 0.0), 2) for c in cands})
    d['encoder_worker_seconds']['best_of'] = round(a.get('best_of_s', 0.0), 2)
    return d


def addr(b):
    """the address of a bytes object's data (CPython: no copy); the caller keeps b alive"""
    return ctypes.cast(ctypes.c_char_p(b), ctypes.c_void_p).value


# ------------------------------------------------------------------------------------------------ the plan
class Tex:
    __slots__ = ('file', 'entry', 'idx', 'typ', 'fmt', 'kind', 'w', 'h', 'd', 'layers', 'faces', 'mips', 'data_off', 'bytes',
                 'cls', 's0', 's1')


def read_textures(tsv):
    texs = []
    with gzip.open(tsv, 'rt', encoding='utf-8') as f:
        head = f.readline().rstrip('\n').split('\t')
        col = {n: i for i, n in enumerate(head)}
        for line in f:
            c = line.rstrip('\n').split('\t')
            if c[col['class']] == '-':
                continue
            t = Tex()
            t.file, t.entry, t.idx = c[col['file']], int(c[col['entry']], 16), int(c[col['idx']])
            t.typ, t.cls, t.fmt = int(c[col['type']], 16), c[col['class']], int(c[col['nvn']], 16)
            t.kind = c[col['kind']]
            t.w, t.h, t.d = int(c[col['w']]), int(c[col['h']]), int(c[col['d']])
            t.layers, t.faces, t.mips = int(c[col['layers']]), int(c[col['faces']]), int(c[col['mips']])
            t.data_off, t.bytes = int(c[col['data_off']], 16), int(c[col['bytes']])
            texs.append(t)
    return texs


def tex_slices(t):
    """[(mip, layer, face, depth, w, h, offset in the texture's data, row bytes, rows)] in data order (mip-major)"""
    bpb, out, off = ref.bpb(t.fmt), [], 0
    for lv in range(t.mips):
        w, h = max(t.w >> lv, 1), max(t.h >> lv, 1)
        d = max(t.d >> lv, 1) if t.kind == '3D' else 1
        rb, rows = (w + 3) // 4 * bpb, (h + 3) // 4
        for layer in range(t.layers):
            for face in range(t.faces):
                for z in range(d):
                    out.append((lv, layer, face, z, w, h, off, rb, rows))
                    off += rb * rows
    if off != t.bytes:
        raise ValueError(f'{t.file}@{t.entry:#x}#{t.idx}: slices add up to {off} B, the texture has {t.bytes}')
    return out


class Plan:
    """textures, chunks of G1T entries, and the flat slice table in canonical order"""

    def __init__(self, tsv, romfs, chunk_bytes, sample=1):
        idx = json.loads((Path(romfs) / 'index.json').read_text(encoding='utf-8'))
        by_name = defaultdict(list)
        for f in idx['files']:
            by_name[f['path'].split('/')[-1]].append((f['path'], f['offset'], f['size']))
        self.romfs_sha256 = idx.get('romfs_sha256')
        texs = read_textures(tsv)
        entries = defaultdict(list)
        for t in texs:
            entries[(t.file, t.entry)].append(t)
        self.file_off = {}
        for name in {k[0] for k in entries}:
            rows = [r for r in by_name.get(name, []) if r[0].startswith('asset/release/')]
            if len(rows) != 1:
                raise ValueError(f'{name}: {len(rows)} RomFS files of that name under asset/release/')
            self.file_off[name] = rows[0][1]
        chunks, cur = [], None
        for (name, eo) in sorted(entries):
            ts = sorted(entries[(name, eo)], key=lambda t: t.idx)
            b = sum(t.bytes for t in ts)
            if cur is None or cur['file'] != name or (cur['bytes'] + b > chunk_bytes and cur['entries']):
                cur = dict(file=name, file_off=self.file_off[name], entries=[], bytes=0)
                chunks.append(cur)
            cur['entries'].append((eo, ts))
            cur['bytes'] += b
        if sample > 1:
            chunks = chunks[::sample]
        self.chunks = chunks
        self.textures = [t for c in chunks for _, ts in c['entries'] for t in ts]
        # the slice table: one row per slice in canonical order; per chunk a [s0, s1) range
        self.sl = []
        for ci, c in enumerate(chunks):
            c['id'], c['s0'] = ci, len(self.sl)
            for ei, (eo, ts) in enumerate(c['entries']):
                for t in ts:
                    t.s0 = len(self.sl)
                    for s in tex_slices(t):
                        self.sl.append((ci, ei, t) + s)
                    t.s1 = len(self.sl)
            c['s1'] = len(self.sl)


# ------------------------------------------------------------------------------------------------ workers
G = {}   # per process: the plan (inherited through fork), the libraries, the RomFS handle, the output fd


def worker_init(counter, romfs_bin, out_path):
    with counter.get_lock():
        G['index'] = counter.value
        counter.value += 1
    G['romfs'] = open(romfs_bin, 'rb', buffering=0)
    G['out'] = os.open(out_path, os.O_WRONLY) if out_path else None
    G['paused'] = 0.0


def gate():
    """the shared-PC rule: while the gate file exists, only workers 0-7 take chunks; the others park with their heap trimmed"""
    if not GATE or G['index'] < GATE_WORKERS or not os.path.exists(GATE):
        return
    t0 = time.time()
    try:
        ctypes.CDLL('libc.so.6').malloc_trim(0)
    except OSError:
        pass
    print(f'worker {G["index"]}: {GATE} exists: parked', flush=True)
    while os.path.exists(GATE):
        time.sleep(5)
    G['paused'] += time.time() - t0
    print(f'worker {G["index"]}: resumed after {time.time() - t0:.0f} s', flush=True)


def read_exact(f, off, n):
    buf = bytearray(n)
    mv, got = memoryview(buf), 0
    f.seek(off)
    while got < n:
        k = f.readinto(mv[got:])
        if not k:
            raise EOFError(f'romfs.bin: short read at {off + got:#x}')
        got += k
    return buf


def read_g1t(f, file_off, entry_off):
    """one IDRK entry -> (the inflated G1T container, compressed bytes read)"""
    h = bytes(read_exact(f, file_off + entry_off, 0x30))
    if h[:8] != g1t_scan.IDRK:
        raise ValueError(f'no IDRK entry at {file_off + entry_off:#x}')
    esz, csz = struct.unpack_from('<QQ', h, 8)
    typ, flags = struct.unpack_from('<II', h, 0x28)
    if typ != g1t_scan.TYPE_G1T:
        raise ValueError(f'entry at {file_off + entry_off:#x}: type {typ:#x}, not G1T')
    d = read_exact(f, file_off + entry_off, esz)
    x = g1t_scan.inflate(d, esz - csz, esz, flags)
    return bytes(x), esz


def check_g1t(x, ts):
    """the container's own headers against the census row (type, size, mips, data offset, bytes)"""
    facts, parsed, probs = g1t_scan.g1t_parse(x)
    by_idx = {p['idx']: p for p in parsed}
    for t in ts:
        p = by_idx.get(t.idx)
        if (not p or p['typ'] != t.typ or (p['w'], p['h'], p['d'], p['layers'], p['faces'], p['mips']) != (t.w, t.h, t.d, t.layers, t.faces, t.mips)
                or p['data'] != t.data_off or p.get('bytes') != t.bytes or len(x) < t.data_off + t.bytes):
            raise ValueError(f'{t.file}@{t.entry:#x}#{t.idx}: the G1T header disagrees with textures.tsv.gz')


def pass_a(ci):
    gate()
    plan, sse = G['plan'], G['sse']
    c = plan.chunks[ci]
    t0 = time.time()
    hashes = array.array('Q')
    rd = inf = hs = 0.0
    nread = ninf = 0
    for eo, ts in c['entries']:
        t1 = time.time()
        x, esz = read_g1t(G['romfs'], c['file_off'], eo)
        t2 = time.time()
        check_g1t(x, ts)
        base = addr(x)
        for t in ts:
            for s in plan.sl[t.s0:t.s1]:
                _, _, _, lv, layer, face, z, w, h, off, rb, rows = s
                hashes.append(sse.tree_hash(base + t.data_off + off, rb, rb, rows))
        t3 = time.time()
        rd += t2 - t1
        hs += t3 - t2
        nread += esz
        ninf += len(x)
    return ci, hashes.tobytes(), dict(read_inflate_s=rd, hash_s=hs, read=nread, inflated=ninf, wall=time.time() - t0, pid=os.getpid())


def pass_b(ci):
    gate()
    plan, owned, sse = G['plan'], G['owned'], G['sse']
    c = plan.chunks[ci]
    t0 = time.time()
    st = defaultdict(lambda: [0, 0, 0, 0, 0.0])   # fmt -> slices, texels, src bytes, out bytes, seconds
    bo = defaultdict(Counter)                     # fmt -> bcx_best_of stats and per-encoder seconds (ETC2 classes)
    rd = wr = 0.0
    nread = ninf = 0
    want = owned[ci]                              # {slice index: (hash, payload offset)}
    for ei, (eo, ts) in enumerate(c['entries']):
        mine = [s for t in ts for s in range(t.s0, t.s1) if s in want]
        if not mine:
            continue
        t1 = time.time()
        x, esz = read_g1t(G['romfs'], c['file_off'], eo)
        rd += time.time() - t1
        nread += esz
        ninf += len(x)
        base = addr(x)
        for s in mine:
            _, _, t, lv, layer, face, z, w, h, off, rb, rows = plan.sl[s]
            hs, poff = want[s]
            a = base + t.data_off + off
            if sse.tree_hash(a, rb, rb, rows) != hs:
                raise ValueError(f'{t.file}@{t.entry:#x}#{t.idx} mip {lv}: the slice hashed differently in pass B')
            kind = ref.kind(t.fmt)
            t2 = time.time()
            out, n = encode(t.fmt, a, rb, w, h, kind, bo[t.fmt])
            t3 = time.time()
            os.pwrite(G['out'], memoryview(out)[:n], poff)
            wr += time.time() - t3
            e = st[t.fmt]
            e[0] += 1
            e[1] += w * h
            e[2] += rb * rows
            e[3] += n
            e[4] += t3 - t2
    return ci, dict(st), dict(read_inflate_s=rd, write_s=wr, read=nread, inflated=ninf, wall=time.time() - t0, pid=os.getpid(),
                              best_of={f: dict(v) for f, v in bo.items()})


# ------------------------------------------------------------------------------------------------ sizing
def probe():
    n = os.cpu_count() or 1
    try:
        n = len(os.sched_getaffinity(0))
    except AttributeError:
        pass
    mem = 0
    with open('/proc/meminfo') as f:
        for line in f:
            if line.startswith('MemAvailable:'):
                mem = int(line.split()[1]) * 1024
    return n, mem


def decide_workers(override, per_worker_mb, sizing_json):
    if sizing_json:
        s = json.loads(sizing_json)
    else:
        n, mem = probe()
        s = dict(source='in-container probe', nproc=n, mem_available_mib=mem // MiB)
        s['workers'] = max(1, min(n - 1, (mem - 2048 * MiB) // (per_worker_mb * MiB)))
        s['rule'] = f'min(nproc - 1, (MemAvailable - 2 GiB) / {per_worker_mb} MiB)'
    if override:
        s['override'] = override
        s['workers'] = override
    if GATE and os.path.exists(GATE):
        s['gate_file_at_start'] = True
    return s


def run_pool(fn, jobs, workers, romfs_bin, out_path, on_result, label, total):
    ctx = mp.get_context('fork')
    counter = ctx.Value('i', 0)
    done = 0
    t0 = time.time()
    step = max(1, total // 10)
    with ctx.Pool(workers, initializer=worker_init, initargs=(counter, romfs_bin, out_path)) as pool:
        for r in pool.imap_unordered(fn, jobs, chunksize=1):
            on_result(r)
            done += 1
            if done % step == 0 or done == total:
                log(f'{label}: {done}/{total} chunks, {time.time() - t0:.1f} s')
        pool.close()
        pool.join()


# ------------------------------------------------------------------------------------------------ the build
def build(a):
    T, t_start = {}, time.time()
    out = Path(a.pack)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = Path(str(out) + '.tmp')
    sse, hq = Bcx(LIBDIR / 'libbcx-sse41.so'), Bcx(LIBDIR / 'libbcx-hq.so')
    sse.selftest()
    hq.selftest()
    log(f'libbcx: {sse.variant} ({sse.flags}); {hq.variant} ({hq.flags}); self-test ok (XXH64 values, tree hash = bcpack_ref.py, kinds, sizes)')
    if len(CANDS) > 1:
        selftest_best(hq, sse)
    log(f'ETC2: {"best of " if len(CANDS) > 1 else ""}{", ".join(f"{c} ({ENCODERS[c][0]} q{ENCODERS[c][1]})" for c in CANDS)}; '
        f'header tool {TOOL}, quality {QUALITY}, config {CONFIG:#x}{"; bcx_best_of self-test ok" if len(CANDS) > 1 else ""}')
    sizing = decide_workers(a.workers, a.per_worker_mb, a.sizing)
    W = int(sizing['workers'])
    log(f'workers: {W} ({json.dumps(sizing)})')

    t0 = time.time()
    plan = Plan(a.tsv, a.romfs, a.chunk_mb * MiB, a.sample)
    T['plan'] = time.time() - t0
    nsl = len(plan.sl)
    log(f'plan: {len(plan.textures)} BC textures in {sum(len(c["entries"]) for c in plan.chunks)} G1T entries, {len(plan.chunks)} chunks '
        f'(~{a.chunk_mb} MiB of BC data each), {nsl} slices, {sum(t.bytes for t in plan.textures) / MiB:.1f} MiB of BC data'
        f'{f" (sample 1/{a.sample})" if a.sample > 1 else ""}')
    G['plan'], G['sse'], G['hq'] = plan, sse, hq
    romfs_bin = str(Path(a.romfs) / 'romfs.bin')

    # ---- pass A: keys
    t0 = time.time()
    H = array.array('Q', bytes(8 * nsl))
    A = Counter()

    def got_a(r):
        ci, hb, st = r
        c = plan.chunks[ci]
        H[c['s0']:c['s1']] = array.array('Q', hb)
        for k in ('read', 'inflated', 'read_inflate_s', 'hash_s'):
            A[k] += st[k]
    jobs = sorted(range(len(plan.chunks)), key=lambda ci: -plan.chunks[ci]['bytes'])
    run_pool(pass_a, jobs, W, romfs_bin, None, got_a, 'pass A (keys)', len(jobs))
    T['pass_a_keys'] = time.time() - t0
    log(f'pass A: {A["read"] / MiB:.0f} MiB read, {A["inflated"] / MiB:.0f} MiB inflated, worker time read+inflate {A["read_inflate_s"]:.0f} s, '
        f'hash {A["hash_s"]:.1f} s; {T["pass_a_keys"]:.1f} s')

    # ---- layout: dedup, payload offsets, index
    t0 = time.time()
    first = {}
    owner = bytearray(nsl)
    for s in range(nsl):
        t, w, h = plan.sl[s][2], plan.sl[s][7], plan.sl[s][8]
        k = (H[s], w, h, ref.canon(t.fmt))
        if k not in first:
            first[k] = s
            owner[s] = 1
    count = len(first)
    data_off = a16(ref.HDR.size + count * ref.ENT.size)
    poff = array.array('Q', bytes(8 * nsl))
    off = data_off
    owned = defaultdict(dict)
    for s in range(nsl):
        if owner[s]:
            ci, t, w, h = plan.sl[s][0], plan.sl[s][2], plan.sl[s][7], plan.sl[s][8]
            poff[s] = off
            owned[ci][s] = (H[s], off)
            off += a16(ref.out_bytes(ref.kind(t.fmt), w, h))
    file_size = off
    ents = []
    for k in sorted(first):
        s = first[k]
        t, w, h = plan.sl[s][2], plan.sl[s][7], plan.sl[s][8]
        kind = ref.kind(t.fmt)
        n = ref.out_bytes(kind, w, h)
        ents.append(ref.ENT.pack(k[0], w, h, k[3], kind, 0, poff[s], n, n))
    index = b''.join(ents)
    index_xxh = sse.xxh64(index)
    header = ref.HDR.pack(b'SW5BCPK1', 1, CONFIG, count, ref.HDR.size, data_off, file_size, index_xxh, TOOL, 0)
    with open(tmp, 'wb') as f:
        f.write(bytes(ref.HDR.size))          # the header goes in last
        f.write(index)
        f.write(bytes(data_off - ref.HDR.size - len(index)))
        f.truncate(file_size)
    T['layout'] = time.time() - t0
    log(f'layout: {nsl} slices -> {count} unique keys; index {len(index) / MiB:.1f} MiB, payloads {(file_size - data_off) / MiB:.1f} MiB, '
        f'file {file_size / MiB:.1f} MiB; index xxh64 {index_xxh:#018x}; {T["layout"]:.1f} s')

    # ---- pass B: transcode the owners, pwrite at their offsets; the manifest meanwhile
    t0 = time.time()
    G['owned'] = owned
    B, enc, chunk_walls = Counter(), defaultdict(lambda: [0, 0, 0, 0, 0.0]), []
    bo = defaultdict(Counter)
    cost_mpx = {0x42: 1 / 80, 0x44: 1 / 36, 0x4d: 1 / 26, 0x43: 1 / 36, 0x49: 1 / 2000, 0x4b: 1 / 1500, 0x50: 1 / 50}
    est = {ci: sum(plan.sl[s][7] * plan.sl[s][8] * cost_mpx.get(plan.sl[s][2].fmt, 1 / 30) for s in d) for ci, d in owned.items()}
    jobs = sorted(owned, key=lambda ci: -est[ci])

    def got_b(r):
        ci, st, io = r
        for f, v in st.items():
            e = enc[f]
            for i in range(5):
                e[i] += v[i]
        for k in ('read', 'inflated', 'read_inflate_s', 'write_s'):
            B[k] += io[k]
        for f, v in io['best_of'].items():
            bo[f].update(v)
        B['written'] += sum(v[0] for v in st.values())
        chunk_walls.append((io['wall'], ci))
    tm = time.time()
    manifest_rows = write_manifest(out.parent / 'manifest.tsv.gz', plan, H, owner, poff, first)
    T['manifest'] = time.time() - tm
    run_pool(pass_b, jobs, W, romfs_bin, str(tmp), got_b, 'pass B (transcode + write)', len(jobs))
    T['pass_b_transcode_write'] = time.time() - t0
    if B['written'] != count:
        raise RuntimeError(f'pass B wrote {B["written"]} payloads, the index has {count}')
    log(f'pass B: {B["written"]} payloads, {sum(v[3] for v in enc.values()) / MiB:.0f} MiB; worker time transcode '
        f'{sum(v[4] for v in enc.values()):.0f} s, read+inflate {B["read_inflate_s"]:.0f} s, write {B["write_s"]:.0f} s; {T["pass_b_transcode_write"]:.1f} s')
    best = best_report(bo, CANDS) if len(CANDS) > 1 else None
    if best:
        al = best['ALL']
        log(f'ETC2 best of {",".join(CANDS)}: {al["blocks"]} blocks, taken {al["blocks_taken"]}, alpha halves differ in {al["blocks_alpha_halves_differ"]}; '
            f'RGB+A PSNR alone {al["psnr_rgba"]} -> kept {al["psnr_rgba_kept"]}; worker s {al["encoder_worker_seconds"]}')

    # ---- finish
    t0 = time.time()
    with open(tmp, 'r+b') as f:
        f.write(header)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, out)
    T['finish'] = time.time() - t0
    T['total'] = time.time() - t_start

    # ---- build.json
    per = defaultdict(lambda: Counter())
    per_kind = defaultdict(lambda: Counter())
    per_tex = defaultdict(lambda: Counter())
    for s in range(nsl):
        t, w, h, rb, rows = plan.sl[s][2], plan.sl[s][7], plan.sl[s][8], plan.sl[s][10], plan.sl[s][11]
        kind = ref.kind(t.fmt)
        n = ref.out_bytes(kind, w, h)
        for d, k in ((per, f'{t.fmt:#04x}'), (per_kind, KIND_NAME[kind]), (per_tex, t.kind)):
            d[k]['slices'] += 1
            d[k]['src_bytes'] += rb * rows
            d[k]['out_bytes_if_no_dedup'] += n
            if owner[s]:
                d[k]['unique'] += 1
                d[k]['unique_src_bytes'] += rb * rows
                d[k]['payload_bytes'] += n
    rep = dict(
        pack=str(out), file_size=file_size, entries=count, slices_total=nsl, slices_unique=count,
        header=dict(magic='SW5BCPK1', version=1, config=f'{CONFIG:#x}', etc=True, e5=True, quality=QUALITY, hash_algo=1,
                    tool=TOOL, index_off=ref.HDR.size, data_off=data_off, index_xxh=f'{index_xxh:#018x}'),
        textures=len(plan.textures), g1t_entries=sum(len(c['entries']) for c in plan.chunks), chunks=len(plan.chunks),
        chunk_mb=a.chunk_mb, sample=a.sample, romfs_sha256=plan.romfs_sha256,
        bc_data_bytes=sum(t.bytes for t in plan.textures),
        bytes_in=dict(pass_a_read=A['read'], pass_a_inflated=A['inflated'], pass_b_read=B['read'], pass_b_inflated=B['inflated']),
        bytes_out=dict(payload=sum(v[3] for v in enc.values()), file=file_size, index=len(index)),
        by_fmt={k: dict(v) for k, v in sorted(per.items())}, by_kind={k: dict(v) for k, v in sorted(per_kind.items())},
        by_texture_kind={k: dict(v) for k, v in sorted(per_tex.items())},
        encode_by_fmt={f'{f:#04x}': dict(slices=v[0], texels=v[1], src_bytes=v[2], out_bytes=v[3], worker_seconds=round(v[4], 2),
                                          mpx_per_worker_s=round(v[1] / 1e6 / v[4], 1) if v[4] else None) for f, v in sorted(enc.items())},
        seconds={k: round(v, 2) for k, v in T.items()},
        worker_seconds=dict(pass_a_read_inflate=round(A['read_inflate_s'], 1), pass_a_hash=round(A['hash_s'], 1),
                            pass_b_read_inflate=round(B['read_inflate_s'], 1), pass_b_write=round(B['write_s'], 1),
                            pass_b_transcode=round(sum(v[4] for v in enc.values()), 1)),
        slowest_chunks=[dict(chunk=ci, seconds=round(w, 2), file=plan.chunks[ci]['file'], entries=len(plan.chunks[ci]['entries']))
                        for w, ci in sorted(chunk_walls, reverse=True)[:8]],
        sizing=sizing, workers=W, per_worker_mb_estimate=a.per_worker_mb,
        max_rss_mib=dict(main=round(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss / 1024, 1),
                         largest_worker=round(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss / 1024, 1)),
        encoders=dict(etc2=etc2_record(hq, sse),
                      decode=dict(lib=sse.path, variant=sse.variant, flags=sse.flags,
                                  note='the phone\'s bcdec / e5_pack code, x86 SSE4.1 build with -funsigned-char: byte-identical to the phone')),
        etc2_best_of=best,
        libbcx=json.loads((LIBDIR / 'libbcx.json').read_text()) if (LIBDIR / 'libbcx.json').exists() else None,
        manifest=dict(path=str(out.parent / 'manifest.tsv.gz'), rows=manifest_rows),
        python=sys.version.split()[0])
    (out.parent / 'build.json').write_text(json.dumps(rep, indent=1), encoding='utf-8')
    log(f'wrote {out} ({file_size / MiB:.1f} MiB, {count} entries from {nsl} slices), manifest.tsv.gz, build.json; total {T["total"]:.1f} s')


def etc2_record(hq, sse):
    libs = {'hq': hq, 'sse': sse}
    cand = {c: dict(lib=libs[ENCODERS[c][0]].path, variant=libs[ENCODERS[c][0]].variant, flags=libs[ENCODERS[c][0]].flags, quality=ENCODERS[c][1])
            for c in CANDS}
    if len(CANDS) == 1:
        return dict(cand['hq'], candidates=CANDS, header_tool=TOOL, header_quality=QUALITY,
                    note='etcpak full search (ETCPAK_FULL_SEARCH: planar, ETC1, T/H on every block); valid ETC2, not the phone\'s bytes')
    return dict(candidates=CANDS, candidate_encoders=cand, selector=dict(lib=hq.path, function='bcx_best_of (src/bcx_best.c)'),
                header_tool=TOOL, header_quality=QUALITY,
                note=('per 4x4 block the candidate whose decode (bcx.c\'s ETC2 / EAC decoder) has the least RGB + A squared error against '
                      'the phone\'s BC decode (nvn_bc_decode), in-image texels only; ties to the first candidate (hq). q0 = the phone\'s own '
                      'live bytes, so no block is worse than what the phone makes live. Every block is a candidate\'s block: valid ETC2.'))


def write_manifest(path, plan, H, owner, poff, first):
    rows = 0
    with gzip.open(str(path) + '.tmp', 'wt', encoding='utf-8', compresslevel=6) as f:
        f.write('row\thash\tfmt\tw\th\tkind\tfile\tentry\ttex\tmip\tlayer\tface\tdepth\tsrc_bytes\tpayload_off\tpayload_size\tdup_of\n')
        for s, (ci, ei, t, lv, layer, face, z, w, h, off, rb, rows_) in enumerate(plan.sl):
            kind = ref.kind(t.fmt)
            o = first[(H[s], w, h, ref.canon(t.fmt))]
            f.write(f'{s}\t{H[s]:016x}\t{t.fmt:#04x}\t{w}\t{h}\t{KIND_NAME[kind]}\t{t.file}\t{t.entry:#x}\t{t.idx}\t{lv}\t{layer}\t{face}\t{z}\t'
                    f'{rb * rows_}\t{poff[o]}\t{ref.out_bytes(kind, w, h)}\t{"-" if owner[s] else o}\n')
            rows += 1
    os.replace(str(path) + '.tmp', path)
    return rows


# ------------------------------------------------------------------------------------------------ --add-blocks
NAME_RE = re.compile(r'^([0-9a-f]{2})-(\d+)x(\d+)-([0-9a-f]{16})\.bc$')


def copy_range(job):
    src, dst, s0, d0, n = job
    with open(src, 'rb', buffering=0) as fi:
        fo = os.open(dst, os.O_WRONLY)
        try:
            done = 0
            while done < n:
                k = min(16 * MiB, n - done)
                b = os.pread(fi.fileno(), k, s0 + done)
                if len(b) != k:
                    raise EOFError('short read copying the base pack')
                os.pwrite(fo, b, d0 + done)
                done += k
        finally:
            os.close(fo)
    return n


def add_blocks(a):
    t_start = time.time()
    import bcpack_read
    sse, hq = Bcx(LIBDIR / 'libbcx-sse41.so'), Bcx(LIBDIR / 'libbcx-hq.so')
    sse.selftest()
    hq.selftest()
    G['sse'], G['hq'] = sse, hq
    base = bcpack_read.Pack(a.base)
    if base.problems:
        raise SystemExit(f'{a.base}: not a valid pack: {base.problems[:5]}')
    if base.config & 0xff00ff != CONFIG & 0xff00ff:
        raise SystemExit(f'{a.base}: config {base.config:#x} (this builder makes {CONFIG:#x})')
    # the added blocks get the base pack's ETC2 encoder (its header's tool / quality), so the header stays true for every entry
    by_hdr = {v: k for k, v in CAND_SETS.items()}
    base_cands = by_hdr.get((base.tool, (base.config >> 8) & 0xff))
    if base_cands is None:
        raise SystemExit(f'{a.base}: tool {base.tool}, quality {(base.config >> 8) & 0xff}: not a header this builder writes ({by_hdr})')
    if a.etc_candidates and a.etc_candidates != base_cands:
        raise SystemExit(f'--etc-candidates {a.etc_candidates}: the base pack was built with {base_cands}; a mixed pack would mislabel its header')
    set_candidates(base_cands)
    if len(CANDS) > 1:
        selftest_best(hq, sse)
    log(f'add-blocks: ETC2 as the base pack: {",".join(CANDS)} (tool {TOOL}, quality {QUALITY})')
    bo = defaultdict(Counter)
    out = Path(a.out)
    if out.resolve() == Path(a.base).resolve():
        raise SystemExit('--out must differ from --base (the base pack is not edited in place)')
    have = set(base.keys)
    new, rows = {}, []
    for name in sorted(os.listdir(a.add_blocks)):
        p = Path(a.add_blocks) / name
        m = NAME_RE.match(name)
        if not m:
            if name.endswith('.bc'):
                rows.append((name, 'rejected: name', '', '', '', '', '', '', ''))
            continue
        fmt, w, h, hs = int(m[1], 16), int(m[2]), int(m[3]), int(m[4], 16)
        st, kind, payload = None, None, None
        if fmt not in BC_FMTS or ref.canon(fmt) != fmt:
            st = f'rejected: fmt {fmt:#x} (not a canonical BC format)'
        elif not (1 <= w <= 0xffff and 1 <= h <= 0xffff):
            st = 'rejected: size out of range'
        else:
            rb, nrows = (w + 3) // 4 * ref.bpb(fmt), (h + 3) // 4
            data = p.read_bytes()
            kind = ref.kind(fmt)
            if len(data) != rb * nrows:
                st = f'rejected: {len(data)} bytes, {w}x{h} of {fmt:#x} is {rb * nrows}'
            elif sse.tree_hash(addr(data), rb, rb, nrows) != hs:
                st = f'rejected: key hash {sse.tree_hash(addr(data), rb, rb, nrows):016x} != the name\'s'
            elif (hs, w, h, fmt) in have:
                st = 'present in the base pack'
            elif (hs, w, h, fmt) in new:
                st = 'duplicate of another block'
            else:
                o, n = encode(fmt, addr(data), rb, w, h, kind, bo[fmt])
                payload = bytes(memoryview(o)[:n])
                new[(hs, w, h, fmt)] = (kind, payload)
                st = 'added'
        rows.append((name, st, f'{hs:016x}', f'{fmt:#04x}', w, h, KIND_NAME[kind] if kind is not None else '', '', len(payload) if payload else ''))
    count = base.count + len(new)
    data_off = a16(ref.HDR.size + count * ref.ENT.size)
    delta = data_off - base.data_off
    off = base.file_size + delta
    ents = {e[:4]: (e[4], e[6] + delta, e[8]) for e in base.entries}
    new_off = {}
    for k in sorted(new):
        kind, payload = new[k]
        ents[k] = (kind, off, len(payload))
        new_off[k] = off
        off += a16(len(payload))
    file_size = off
    index = b''.join(ref.ENT.pack(k[0], k[1], k[2], k[3], v[0], 0, v[1], v[2], v[2]) for k, v in sorted(ents.items()))
    index_xxh = sse.xxh64(index)
    header = ref.HDR.pack(b'SW5BCPK1', 1, base.config, count, ref.HDR.size, data_off, file_size, index_xxh, base.tool, 0)
    tmp = str(out) + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(bytes(ref.HDR.size))
        f.write(index)
        f.write(bytes(data_off - ref.HDR.size - len(index)))
        f.truncate(file_size)
    # the base's data region, in parallel ranges, then the new payloads
    t0 = time.time()
    span = base.file_size - base.data_off
    sizing = decide_workers(a.workers, a.per_worker_mb, a.sizing)
    W = max(1, min(int(sizing['workers']), 16))
    step = max(64 * MiB, a16(span // (W * 4) + 1))
    jobs = [(a.base, tmp, base.data_off + i, data_off + i, min(step, span - i)) for i in range(0, span, step)]
    with mp.get_context('fork').Pool(W) as pool:
        copied = sum(pool.imap_unordered(copy_range, jobs))
    fd = os.open(tmp, os.O_WRONLY)
    try:
        for k, o in new_off.items():
            os.pwrite(fd, new[k][1], o)
        os.pwrite(fd, header, 0)
        os.fsync(fd)
    finally:
        os.close(fd)
    os.replace(tmp, out)
    t_copy = time.time() - t0
    # each added row: its payload offset in the new pack
    rows = [r[:7] + (str(new_off[(int(r[2], 16), r[4], r[5], int(r[3], 16))]) if r[1] == 'added' else '-', r[8]) for r in rows]
    with open(str(out) + '.add.tsv', 'w', encoding='utf-8') as f:
        f.write('file\tstatus\thash\tfmt\tw\th\tkind\tpayload_off\tpayload_size\n')
        for r in rows:
            f.write('\t'.join(str(x) for x in r) + '\n')
    chk = bcpack_read.Pack(out)
    st = Counter(r[1].split(':')[0] for r in rows)
    rep = dict(base=str(a.base), out=str(out), blocks_dir=str(a.add_blocks), statuses=dict(st), base_entries=base.count, added=len(new),
               entries=count, file_size=file_size, copied_bytes=copied, copy_seconds=round(t_copy, 2), workers=W,
               seconds=round(time.time() - t_start, 2), reader_problems=chk.problems, index_xxh=f'{index_xxh:#018x}',
               etc2_candidates=CANDS, header_tool=base.tool, header_quality=(base.config >> 8) & 0xff,
               etc2_best_of=best_report(bo, CANDS) if len(CANDS) > 1 else None)
    Path(str(out) + '.add.json').write_text(json.dumps(rep, indent=1), encoding='utf-8')
    log(f'add-blocks: {dict(st)}; {base.count} + {len(new)} = {count} entries -> {out} ({file_size / MiB:.1f} MiB); '
        f'reader: {"ok" if not chk.problems else chk.problems[:3]}; {rep["seconds"]} s')
    if chk.problems:
        raise SystemExit(1)


def selftest(a):
    """the libraries alone: XXH64 values, tree hash = bcpack_ref.py, kinds and sizes, bcx_best_of's rules (no game data)"""
    t0 = time.time()
    sse, hq = Bcx(LIBDIR / 'libbcx-sse41.so'), Bcx(LIBDIR / 'libbcx-hq.so')
    sse.selftest()
    hq.selftest()
    selftest_best(hq, sse)
    log(f'libbcx self-test ok: {sse.variant} ({sse.flags}); {hq.variant} ({hq.flags}); XXH64 values, tree hash = bcpack_ref.py, '
        f'kinds, sizes, bcx_best_of (every block a candidate\'s, never worse, equal candidates kept); {time.time() - t0:.1f} s')


def main():
    global LIBDIR
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--romfs', default='/romfs')
    ap.add_argument('--tsv', default='/out/census/textures.tsv.gz')
    ap.add_argument('--pack', default='/out/pack/sw5.bcpack')
    ap.add_argument('--lib', default='/out/lib', help='libbcx-sse41.so, libbcx-hq.so, libbcx.json (build_libbcx.sh)')
    ap.add_argument('--selftest', action='store_true')
    ap.add_argument('--workers', type=int, default=0, help='override the sizing decision')
    ap.add_argument('--sizing', default='', help='the driver\'s probe and decision (JSON)')
    ap.add_argument('--per-worker-mb', type=int, default=256)
    ap.add_argument('--chunk-mb', type=int, default=32)
    ap.add_argument('--sample', type=int, default=1, help='every K-th chunk only (a trial; not a complete pack)')
    ap.add_argument('--add-blocks', default='', metavar='DIR')
    ap.add_argument('--base', default='/out/pack/sw5.bcpack')
    ap.add_argument('--out', default='')
    ap.add_argument('--etc-candidates', default='', choices=[''] + list(CAND_SETS),
                    help=f'ETC2 candidate encoders, best of per block (default {DEFAULT_CANDS}; add-blocks: the base pack\'s)')
    a = ap.parse_args()
    LIBDIR = Path(a.lib)
    if a.selftest:
        return selftest(a)
    if a.add_blocks:
        if not a.out:
            raise SystemExit('--add-blocks needs --out (a new pack; the base is not edited in place)')
        add_blocks(a)
    else:
        set_candidates(a.etc_candidates or DEFAULT_CANDS)
        build(a)


if __name__ == '__main__':
    main()
