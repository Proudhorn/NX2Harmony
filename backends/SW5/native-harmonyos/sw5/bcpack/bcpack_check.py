#!/usr/bin/env python3
"""bcpack_check.py -- self-checks of a built SW5 BC pack (runs in Docker, nativegames-tools:1; the driver starts it).

  1 reader    bcpack_read.py (independent of the builder): header, config, sorted unique keys, every record inside
              the file, 16-aligned, no overlaps, index checksum (pure-Python XXH64); build.json agrees
  2 manifest  every row's key is in the pack at the row's payload offset / size; owners = entries, one each
  3 RomFS     N random slice occurrences re-derived from the RomFS with this file's own code (IDRK entry, inflate,
              g1t_parse, mip-major slice offsets), hashed with the pure-Python reference (bcpack_ref.slice_hash), then
              looked up: found, kind and payload size right, at the manifest's offset
  4 C reader  vk_bcpack.h (the tree's, as libbcx was built with it: <lib>/include) compiled with gcc: bcpk_load accepts the pack (all its checks), bcpk_find finds every
              entry by its key, and vk_bcpack_lookup on the step-3 slices (source rows at a random pitch) hits and
              returns the Python reader's payload bytes; two synthetic slices must miss
  5 decode    M random decode-class slices (BC4 -> R8, BC5 -> RG8, BC6H -> E5): payload == <lib>/bcx-x64-sse41 (the static
              CLI, byte-identical to the phone) run directly on the slice
  6 ETC2      K random ETC2 slices (every size, at least 10 a format), against the candidate encoders the header names
              (tool / quality: 2/1 hq alone, 3/2 best of hq and q0, 3/3 best of hq, q0, q1), each run directly as the
              static CLI (hq = bcx-x64-hq -q 1, q0 = bcx-x64-sse41 -q 0: the phone's bytes, q1 = bcx-x64-sse41 -q 1):
                - every 4x4 block of the payload is the block one of the candidates wrote at that place (none from nowhere)
                - the payload == libbcx-hq bcx_best_of run on the CLIs' payloads (hq alone: == bcx-x64-hq -q 1)
                - its squared error against the BC decode (libbcx-hq bcx_etc2_se) is <= every candidate's, RGB + A, and
                  RGB alone <= q0's (alpha alone == q0's): never worse than what the phone makes live
                - bcx_etc2_se agrees with `bcx eval` (the CLIs' own PSNR loop) for the hq and q0 candidates
              plus PSNR means of pack / hq / q0 and the ETC2 modes (bcx eval)

  python3 -B bcpack_check.py --pack /out/pack/sw5.bcpack [--romfs /romfs] [--lib /out/lib] [--slices 500] [--decode 100] [--etc 40]
                             [--seed 1206] [--header-dir DIR]
"""
import argparse
import gzip
import json
import os
import random
import struct
import subprocess
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import g1t_scan            # noqa: E402
import bcpack_ref as ref   # noqa: E402
import bcpack_read         # noqa: E402

LIB = XC = Path('/out/lib')       # build_libbcx.sh's output: the static CLIs bcx-x64-sse41 / bcx-x64-hq, libbcx-hq.so
HMAP = str(LIB / 'include')       # nvn_hmap.h and vk_bcpack.h as libbcx was compiled with them


def set_lib(path):
    global LIB, XC, HMAP
    LIB = XC = Path(path)
    HMAP = str(LIB / 'include')
# the pack header's (tool, ETC2 quality) -> the ETC2 candidates it was built from; each candidate as a static CLI run
CANDS_BY_HEADER = {(2, 1): ('hq',), (3, 2): ('hq', 'q0'), (3, 3): ('hq', 'q0', 'q1')}
CAND_CLI = {'hq': ('bcx-x64-hq', 1), 'q0': ('bcx-x64-sse41', 0), 'q1': ('bcx-x64-sse41', 1)}


class BestLib:
    """libbcx-hq's bcx_best_of / bcx_etc2_se (src/bcx_best.c), bound here with the checker's own ctypes"""

    def __init__(self, path):
        import ctypes as c
        self.c = c
        L = c.CDLL(str(path))
        L.bcx_best_of.restype = c.c_int
        L.bcx_best_of.argtypes = [c.c_uint32, c.c_char_p, c.c_size_t, c.c_uint32, c.c_uint32, c.POINTER(c.c_void_p), c.c_int, c.c_void_p, c.POINTER(c.c_uint64)]
        L.bcx_etc2_se.restype = c.c_int
        L.bcx_etc2_se.argtypes = [c.c_uint32, c.c_char_p, c.c_size_t, c.c_uint32, c.c_uint32, c.c_char_p, c.POINTER(c.c_uint64)]
        self.L = L

    def best_of(self, fmt, src, rb, w, h, pays):
        c = self.c
        bufs = [c.create_string_buffer(p, len(p)) for p in pays]
        arr = (c.c_void_p * len(bufs))(*[c.addressof(b) for b in bufs])
        st = (c.c_uint64 * 16)()
        if self.L.bcx_best_of(fmt, src, rb, w, h, arr, len(bufs), bufs[0], st):
            raise RuntimeError('bcx_best_of failed')
        return bufs[0].raw[:len(pays[0])]

    def se(self, fmt, src, rb, w, h, pay):
        se = (self.c.c_uint64 * 2)()
        if self.L.bcx_etc2_se(fmt, src, rb, w, h, pay, se):
            raise RuntimeError('bcx_etc2_se failed')
        return se[0], se[1]


def psnr_of(se, n):
    import math
    return round(10 * math.log10(255.0 * 255.0 * n / se), 3) if se else 99.0


def etc_expect(fmt, w, h, src, cands, tmp, lib):
    """the candidates' payloads (static CLIs) and the expected pack payload (best of them; hq alone: the hq CLI's)"""
    pays = {k: run_cli(XC / CAND_CLI[k][0], ['xcode', f'{fmt:#x}', w, h, '-q', str(CAND_CLI[k][1])], src, tmp) for k in cands}
    if len(cands) == 1:
        return pays, pays[cands[0]]
    rb = (w + 3) // 4 * ref.bpb(fmt)
    return pays, lib.best_of(fmt, src, rb, w, h, [pays[k] for k in cands])
DECODE_FMTS = (0x49, 0x4a, 0x4b, 0x4c, 0x4f, 0x50)


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


class RomFS:
    """this checker's own G1T access: index.json -> file offset, the IDRK entry, inflate, g1t_parse"""

    def __init__(self, d):
        idx = json.loads((Path(d) / 'index.json').read_text(encoding='utf-8'))
        self.off = {}
        for f in idx['files']:
            if f['path'].startswith('asset/release/'):
                self.off.setdefault(f['path'].split('/')[-1], []).append(f['offset'])
        self.f = open(Path(d) / 'romfs.bin', 'rb')
        self.cache = {}

    def g1t(self, name, entry):
        k = (name, entry)
        if k not in self.cache:
            if len(self.cache) > 64:
                self.cache.clear()
            (fo,) = self.off[name]
            self.f.seek(fo + entry)
            h = self.f.read(0x30)
            assert h[:8] == b'IDRK0000', f'{name}@{entry:#x}: no IDRK'
            esz, csz = struct.unpack_from('<QQ', h, 8)
            flags = struct.unpack_from('<I', h, 0x2c)[0]
            self.f.seek(fo + entry)
            d = self.f.read(esz)
            x = g1t_scan.inflate(d, esz - csz, esz, flags)
            facts, texs, probs = g1t_scan.g1t_parse(x)
            self.cache[k] = (x, {t['idx']: t for t in texs})
        return self.cache[k]

    def slice(self, r):
        """manifest row -> the slice's tight block rows, located from the G1T header alone (mip-major)"""
        x, texs = self.g1t(r['file'], r['entry'])
        t = texs[r['tex']]
        ty = g1t_scan.TYPES[t['typ']]
        assert ty[3] is not None and ref.canon(ty[3]) == ref.canon(r['fmt']), f'type {t["typ"]:#x} vs fmt {r["fmt"]:#x}'
        lv = r['mip']
        chain = [g1t_scan.mip_bytes(ty[1], ty[2], t['w'], t['h'], t['d'], m) for m in range(t['mips'])]
        nl = t['layers'] * t['faces']
        d = max(t['d'] >> lv, 1) if t['kind'] == 2 else 1
        w, h = max(t['w'] >> lv, 1), max(t['h'] >> lv, 1)
        rb, rows = (w + 3) // 4 * ref.bpb(r['fmt']), (h + 3) // 4
        assert (w, h) == (r['w'], r['h']) and chain[lv] == rb * rows * d, 'mip geometry'
        o = t['data'] + sum(chain[:lv]) * nl + (r['layer'] * t['faces'] + r['face']) * chain[lv] + r['depth'] * rb * rows
        return bytes(x[o:o + rb * rows]), rb, rows


def read_manifest(path):
    rows = []
    with gzip.open(path, 'rt', encoding='utf-8') as f:
        head = f.readline().rstrip('\n').split('\t')
        for line in f:
            c = dict(zip(head, line.rstrip('\n').split('\t')))
            rows.append(dict(row=int(c['row']), hash=int(c['hash'], 16), fmt=int(c['fmt'], 16), w=int(c['w']), h=int(c['h']), kind=c['kind'],
                             file=c['file'], entry=int(c['entry'], 16), tex=int(c['tex']), mip=int(c['mip']), layer=int(c['layer']),
                             face=int(c['face']), depth=int(c['depth']), src_bytes=int(c['src_bytes']), payload_off=int(c['payload_off']),
                             payload_size=int(c['payload_size']), dup_of=None if c['dup_of'] == '-' else int(c['dup_of'])))
    return rows


def pick(rows, n, rnd, per_fmt=20, pred=lambda r: True):
    pool = [r for r in rows if pred(r)]
    by = defaultdict(list)
    for r in pool:
        by[r['fmt']].append(r)
    got = {}
    for f in sorted(by):
        for r in rnd.sample(by[f], min(per_fmt, len(by[f]))):
            got[r['row']] = r
    rest = [r for r in pool if r['row'] not in got]
    for r in rnd.sample(rest, max(0, min(n - len(got), len(rest)))):
        got[r['row']] = r
    return [got[k] for k in sorted(got)][:max(n, len(by) * per_fmt)]


def run_cli(binary, args, src, tmp):
    p_in, p_out = tmp / 'cli-in.bin', tmp / 'cli-out.bin'
    p_in.write_bytes(src)
    subprocess.run([str(binary)] + [args[0], str(args[1]), str(args[2]), str(args[3]), str(p_in), str(p_out)] + list(args[4:]),
                   check=True, capture_output=True)
    return p_out.read_bytes()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--pack', default='/out/pack/sw5.bcpack')
    ap.add_argument('--lib', default='/out/lib')
    ap.add_argument('--romfs', default='/romfs')
    ap.add_argument('--slices', type=int, default=500)
    ap.add_argument('--decode', type=int, default=100)
    ap.add_argument('--etc', type=int, default=40)
    ap.add_argument('--seed', type=int, default=1206)
    ap.add_argument('--out', default='')
    ap.add_argument('--header-dir', default='', help="where vk_bcpack.h comes from (default: <lib>/include, the tree's as libbcx was built)")
    a = ap.parse_args()
    set_lib(a.lib)
    a.header_dir = a.header_dir or HMAP
    t_start = time.time()
    pack_path = Path(a.pack)
    tmp = Path('/tmp/bcpack-check')
    tmp.mkdir(parents=True, exist_ok=True)
    rnd = random.Random(a.seed)
    res, ok = dict(pack=str(pack_path), seed=a.seed), True

    # 1 the independent reader
    t0 = time.time()
    P = bcpack_read.Pack(pack_path)
    s = P.summary()
    bj_path = pack_path.parent / 'build.json'
    bj = json.loads(bj_path.read_text()) if bj_path.exists() else {}
    agree = dict(entries=bj.get('entries') == P.count, file_size=bj.get('file_size') == P.file_size,
                 index_xxh=bj.get('header', {}).get('index_xxh') == f'{P.index_xxh:#018x}')
    res['reader'] = dict(ok=not P.problems, problems=P.problems, count=P.count, file_size=P.file_size, config=s['config'], quality=s['quality'],
                         tool=s['tool'], index_xxh=s['index_xxh'], data_off=P.data_off, payload_bytes=s['payload_bytes'], by_fmt_kind=s['by_fmt_kind'],
                         agrees_with_build_json=agree, seconds=round(time.time() - t0, 1))
    ok &= not P.problems and all(agree.values())
    log(f'1 reader: {P.count} entries, {P.file_size / 1048576:.1f} MiB, config {s["config"]}, problems {len(P.problems)}; build.json agrees {agree}')

    # 2 the manifest against the pack
    t0 = time.time()
    rows = read_manifest(pack_path.parent / 'manifest.tsv.gz')
    owners = [r for r in rows if r['dup_of'] is None]
    bad = 0
    seen = set()
    for r in rows:
        e = P.find(r['hash'], r['w'], r['h'], r['fmt'])
        if not e or e[6] != r['payload_off'] or e[8] != r['payload_size'] or bcpack_read.KIND_NAME[e[4]] != r['kind']:
            bad += 1
        if r['dup_of'] is None:
            seen.add((r['hash'], r['w'], r['h'], ref.canon(r['fmt'])))
        elif rows[r['dup_of']]['dup_of'] is not None or rows[r['dup_of']]['hash'] != r['hash']:
            bad += 1
    res['manifest'] = dict(rows=len(rows), owners=len(owners), entries=P.count, rows_not_matching=bad,
                           owners_cover_index=seen == set(P.keys), seconds=round(time.time() - t0, 1))
    ok &= not bad and len(owners) == P.count and seen == set(P.keys)
    log(f'2 manifest: {len(rows)} rows, {len(owners)} owners, {bad} rows disagree, owners cover the index: {seen == set(P.keys)}')

    # 3 re-derive random slices from the RomFS
    t0 = time.time()
    R = RomFS(a.romfs)
    picks = pick(rows, a.slices, rnd)
    picks.sort(key=lambda r: (r['file'], r['entry']))
    rd = Counter()
    cases = []
    fail3 = []
    for r in picks:
        src, rb, nrows = R.slice(r)
        hs = ref.slice_hash(src)
        e = P.find(hs, r['w'], r['h'], r['fmt'])
        kind = ref.kind(r['fmt'])
        good = (hs == r['hash'] and e is not None and e[4] == kind and e[8] == ref.out_bytes(kind, r['w'], r['h'])
                and e[6] == r['payload_off'] and len(src) == r['src_bytes'])
        rd['ok' if good else 'bad'] += 1
        rd[f'{r["fmt"]:#04x}'] += 1
        if not good:
            fail3.append(r['row'])
        else:
            cases.append((r, src, rb, nrows, e))
    res['romfs_rederive'] = dict(picked=len(picks), ok=rd['ok'], bad=rd['bad'], by_fmt={k: v for k, v in rd.items() if k.startswith('0x')},
                                 src_mib=round(sum(len(c[1]) for c in cases) / 1048576, 1), failed_rows=fail3[:20],
                                 dup_occurrences=sum(1 for c in cases if c[0]['dup_of'] is not None), seconds=round(time.time() - t0, 1))
    ok &= not rd['bad']
    log(f'3 RomFS: {len(picks)} slices re-derived and hashed in pure Python: {rd["ok"]} found with the right kind / size / offset, {rd["bad"]} bad')

    # 4 the C reader (vk_bcpack.h) on those slices, pitched
    t0 = time.time()
    cpath = tmp / 'cases.bin'
    with open(cpath, 'wb') as fo, open(pack_path, 'rb') as fp:
        fo.write(struct.pack('<I', len(cases) + 2))
        for r, src, rb, nrows, e in cases:
            extra = rnd.choice((0, 0, 16, 48, 100, 256))
            pitch = rb + extra
            buf = b''.join(src[i * rb:(i + 1) * rb] + bytes([0xa5]) * extra for i in range(nrows))
            pl = P.payload(e, fp)
            fo.write(struct.pack('<IIIIIQIII', r['fmt'], r['w'], r['h'], e[4], pitch, r['hash'], 1, len(buf), len(pl)))
            fo.write(buf)
            fo.write(pl)
        for f, w, h in ((0x44, 64, 64), (0x4b, 16, 8)):   # synthetic: must miss
            rb, nrows = (w + 3) // 4 * ref.bpb(f), (h + 3) // 4
            src = bytes(rnd.getrandbits(8) for _ in range(rb * nrows))
            k = ref.kind(f)
            fo.write(struct.pack('<IIIIIQIII', f, w, h, k, rb, ref.slice_hash(src), 0, len(src), ref.out_bytes(k, w, h)))
            fo.write(src)
            fo.write(bytes(ref.out_bytes(k, w, h)))
    exe = tmp / 'check_pack'
    cc = subprocess.run(['gcc', '-O2', '-std=gnu11', '-Wall', f'-I{HMAP}', f'-I{a.header_dir}', str(TOOLS / 'src' / 'check_pack.c'), '-o', str(exe), '-lpthread'],
                        capture_output=True, text=True)
    if cc.returncode:
        res['c_reader'] = dict(ok=False, compile=cc.stderr[-2000:])
        ok = False
        log('4 C reader: compile failed\n' + cc.stderr[-2000:])
    else:
        run = subprocess.run([str(exe), str(pack_path), str(cpath), str(P.count), str(P.config)], capture_output=True, text=True)
        cres = json.loads(run.stdout.strip().splitlines()[-1]) if run.stdout.strip() else {}
        cres.update(ok=run.returncode == 0, header=str(Path(a.header_dir) / 'vk_bcpack.h'), exit=run.returncode, stderr_tail=run.stderr.strip().splitlines()[-6:],
                    compiler=subprocess.run(['gcc', '--version'], capture_output=True, text=True).stdout.splitlines()[0],
                    seconds=round(time.time() - t0, 1))
        res['c_reader'] = cres
        ok &= run.returncode == 0
        log(f'4 C reader (vk_bcpack.h, gcc): {json.dumps({k: v for k, v in cres.items() if k != "stderr_tail"})}')
    cpath.unlink(missing_ok=True)

    # 5 decode classes against bcx-x64-sse41 (the phone's bytes)
    t0 = time.time()
    dec = pick(owners, a.decode, rnd, per_fmt=25, pred=lambda r: r['fmt'] in DECODE_FMTS)
    d5 = Counter()
    f5 = []
    with open(pack_path, 'rb') as fp:
        for r in dec:
            src, rb, nrows = R.slice(r)
            e = P.find(r['hash'], r['w'], r['h'], r['fmt'])
            got = run_cli(XC / 'bcx-x64-sse41', ['xcode', f'{r["fmt"]:#x}', r['w'], r['h'], '-e', '1'], src, tmp)
            eq = got == P.payload(e, fp)
            d5['equal' if eq else 'differ'] += 1
            d5[f'{r["fmt"]:#04x}'] += 1
            if not eq:
                f5.append(r['row'])
    res['decode_vs_bcx_x64_sse41'] = dict(slices=len(dec), equal=d5['equal'], differ=d5['differ'], by_fmt={k: v for k, v in d5.items() if k.startswith('0x')},
                                         failed_rows=f5[:20], binary=str(XC / 'bcx-x64-sse41'), seconds=round(time.time() - t0, 1))
    ok &= not d5['differ'] and len(dec) > 0
    log(f'5 decode: {len(dec)} slices vs bcx-x64-sse41: {d5["equal"]} equal, {d5["differ"]} differ ({dict((k, v) for k, v in d5.items() if k.startswith("0x"))})')

    # 6 ETC2 against the candidate encoders run directly, and what the blocks are worth
    t0 = time.time()
    cands = CANDS_BY_HEADER.get((P.tool, (P.config >> 8) & 0xff))
    lib = BestLib(LIB / 'libbcx-hq.so')
    etc = pick(owners, a.etc, rnd, per_fmt=10, pred=lambda r: r['fmt'] not in DECODE_FMTS)
    d6, f6, ev, blk = Counter(), [], [], Counter()
    if cands is None:
        f6.append(f'header tool {P.tool} quality {(P.config >> 8) & 0xff}: no known candidate set')
        etc = []
    with open(pack_path, 'rb') as fp:
        for r in etc:
            fmt, w, h = r['fmt'], r['w'], r['h']
            src, rb, nrows = R.slice(r)
            e = P.find(r['hash'], w, h, fmt)
            pay = P.payload(e, fp)
            pays, want = etc_expect(fmt, w, h, src, cands, tmp, lib)
            bb = 16 if e[4] == ref.ETC_RGBA8 else 8
            nowhere = 0
            for i in range(0, len(pay), bb):
                b = pay[i:i + bb]
                src_k = next((k for k in cands if pays[k][i:i + bb] == b), None)
                blk[src_k or 'nowhere'] += 1
                nowhere += src_k is None
            se = {k: lib.se(fmt, src, rb, w, h, v) for k, v in pays.items()}
            se['pack'] = lib.se(fmt, src, rb, w, h, pay)
            sp = se['pack']
            never_worse = all(sp[0] + sp[1] <= v[0] + v[1] for v in se.values())
            q0_ok = 'q0' not in se or (sp[0] <= se['q0'][0] and sp[1] == se['q0'][1])
            # bcx_etc2_se against the CLIs' own PSNR loop (bcx eval) for hq and q0
            (tmp / 'cli-in.bin').write_bytes(src)
            jj = {}
            for k, (binary, q) in (('hq', ('bcx-x64-hq', 1)), ('q0', ('bcx-x64-sse41', 0))):
                o = subprocess.run([str(XC / binary), 'eval', f'{fmt:#x}', str(w), str(h), str(tmp / 'cli-in.bin'), '-q', str(q)], capture_output=True, text=True)
                jj[k] = json.loads(o.stdout) if o.returncode == 0 else None
            se_k = {k: se[k] if k in se else lib.se(fmt, src, rb, w, h, run_cli(XC / CAND_CLI[k][0], ['xcode', f'{fmt:#x}', w, h, '-q', str(CAND_CLI[k][1])], src, tmp))
                    for k in ('hq', 'q0')}
            eval_agrees = all(jj[k] is not None and abs(jj[k]['psnr_rgb'] - min(99.0, psnr_of(se_k[k][0], 3 * w * h))) < 0.0015 for k in ('hq', 'q0'))
            good = pay == want and not nowhere and never_worse and q0_ok and eval_agrees
            d6['ok' if good else 'bad'] += 1
            d6['equal_hq_cli'] += pay == pays.get('hq', pay)
            for n, v in (('payload_differs_from_expected', pay != want), ('blocks_from_nowhere', nowhere), ('worse_than_a_candidate', not never_worse),
                         ('worse_than_q0', not q0_ok), ('se_disagrees_with_bcx_eval', not eval_agrees)):
                d6[n] += bool(v)
            if not good:
                f6.append(r['row'])
            n3, n1 = 3 * w * h, w * h
            ev.append((fmt, psnr_of(sp[0], n3), psnr_of(se_k['hq'][0], n3), psnr_of(se_k['q0'][0], n3), jj['hq']['modes'] if jj['hq'] else {},
                       psnr_of(sp[1], n1) if bb == 16 else 99.0, psnr_of(se_k['q0'][1], n1) if bb == 16 else 99.0))
    modes = Counter()
    for x in ev:
        modes.update(x[4])
    by = defaultdict(list)
    for x in ev:
        by[f'{x[0]:#04x}'].append(x)

    def mean(v, i):
        return round(sum(min(99.0, x[i]) for x in v) / len(v), 2)
    res['etc2_vs_candidates'] = dict(
        slices=len(etc), ok=d6['ok'], bad=d6['bad'], candidates=list(cands or ()), header_tool=P.tool, header_quality=(P.config >> 8) & 0xff,
        failures={k: v for k, v in d6.items() if k not in ('ok', 'bad', 'equal_hq_cli')}, slices_equal_to_hq_cli=d6['equal_hq_cli'],
        blocks_by_source=dict(blk), failed_rows=f6[:20], clis={k: str(XC / CAND_CLI[k][0]) + f' -q {CAND_CLI[k][1]}' for k in (cands or ())},
        sizes=dict(min=min((r['w'] * r['h'] for r in etc), default=0), max=max((r['w'] * r['h'] for r in etc), default=0)),
        psnr_rgb_mean_by_fmt={k: mean(v, 1) for k, v in sorted(by.items())},
        psnr_rgb_hq_mean_by_fmt={k: mean(v, 2) for k, v in sorted(by.items())},
        psnr_rgb_phone_q0_mean_by_fmt={k: mean(v, 3) for k, v in sorted(by.items())},
        psnr_a_mean_by_fmt={k: mean(v, 5) for k, v in sorted(by.items())}, psnr_a_phone_q0_mean_by_fmt={k: mean(v, 6) for k, v in sorted(by.items())},
        min_rgb_delta_pack_minus_q0=round(min((x[1] - x[3] for x in ev), default=0.0), 3),
        modes_hq=dict(modes), seconds=round(time.time() - t0, 1),
        note='PSNR against the BC decode over the in-image texels (99 when exact); phone_q0 = what the phone makes live (TOTK_OHOS_ETC_QUALITY 0)')
    ok &= not d6['bad'] and len(etc) > 0
    r6 = res['etc2_vs_candidates']
    log(f'6 ETC2: {len(etc)} slices vs the candidates {cands} run directly: {d6["ok"]} ok, {d6["bad"]} bad {r6["failures"]}; blocks by source {dict(blk)}; '
        f'RGB PSNR pack {r6["psnr_rgb_mean_by_fmt"]} hq {r6["psnr_rgb_hq_mean_by_fmt"]} phone q0 {r6["psnr_rgb_phone_q0_mean_by_fmt"]}; '
        f'min pack - q0 {r6["min_rgb_delta_pack_minus_q0"]} dB')

    res['ok'] = bool(ok)
    res['seconds'] = round(time.time() - t_start, 1)
    out = Path(a.out) if a.out else pack_path.parent / 'check.json'
    out.write_text(json.dumps(res, indent=1), encoding='utf-8')
    log(f'{"ALL CHECKS PASSED" if ok else "CHECKS FAILED"} ({res["seconds"]} s) -> {out}')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
