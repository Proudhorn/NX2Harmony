#!/usr/bin/env python3
"""add_blocks_test.py -- a test of bcpack_build.py --add-blocks with synthetic miss blocks (runs in Docker).

  gen DIR --manifest M --romfs R   writes miss blocks the way vk_bcpack.h's bcpk_note_miss names them
               (<fmt>-<w>x<h>-<hash>.bc, tight block rows): synthetic pictures / random blocks from the bcx CLI (bcx gen) in
               several formats and odd sizes, plus one slice that is already in the pack (re-derived from the RomFS through
               the pack's manifest), and three that must be rejected (a wrong hash in the name, a short file, an sRGB format
               code the phone never writes); expected.json alongside
  verify DIR NEW BASE   the new pack: the reader's full checks; every status as expected; every base entry still there
               (same kind / size; payload bytes compared for 300 random ones and the first / last); every added block's
               payload equal to the bcx CLIs run directly (ETC2: the best of the base pack's candidates, each a static CLI
               run, bcpack_check.etc_expect; decodes: bcx-x64-sse41); the header's tool / quality kept from the base; the C
               reader (vk_bcpack.h) loads the new pack and hits the added blocks and the present one
  common option: --lib DIR (build_libbcx.sh's output; default /out/lib)
"""
import argparse
import json
import random
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import bcpack_ref as ref    # noqa: E402
import bcpack_read          # noqa: E402
import bcpack_check         # noqa: E402

SYN = [(0x44, 256, 128, 'pic'), (0x42, 64, 64, 'pic'), (0x4d, 128, 128, 'pic'), (0x49, 64, 32, 'pic'), (0x4b, 32, 32, 'pic'),
       (0x50, 16, 16, 'rnd'), (0x44, 6, 10, 'pic'), (0x4d, 1, 1, 'rnd'), (0x42, 2, 2, 'pic'), (0x43, 20, 12, 'rnd')]


def name(f, w, h, hs):
    return f'{f:02x}-{w}x{h}-{hs:016x}.bc'


def gen(d, manifest, romfs):
    XC = bcpack_check.XC
    d = Path(d)
    d.mkdir(parents=True, exist_ok=True)
    for p in d.glob('*.bc'):
        p.unlink()
    exp = {}
    tmp = Path('/tmp/addtest')
    tmp.mkdir(exist_ok=True)
    rows = bcpack_check.read_manifest(manifest)
    in_pack = {(r['hash'], r['w'], r['h'], ref.canon(r['fmt'])) for r in rows}
    for i, (f, w, h, kind) in enumerate(SYN):
        # a block that is not in the pack already (a tiny generated picture can equal a mip of the pack): other seeds, then
        # random blocks
        for k, seed in [(kind, 77 + i + 1000 * t) for t in range(8)] + [('rnd', 77 + i + 1000 * t) for t in range(8)]:
            subprocess.run([str(XC / 'bcx-x64-sse41'), 'gen', f'{f:#x}', str(w), str(h), k, str(seed), str(tmp / 'g.bin')], check=True, capture_output=True)
            b = (tmp / 'g.bin').read_bytes()
            if (ref.slice_hash(b), w, h, f) not in in_pack:
                break
        else:
            raise SystemExit(f'gen: every candidate block for {f:#x} {w}x{h} is in the pack already')
        n = name(f, w, h, ref.slice_hash(b))
        (d / n).write_bytes(b)
        exp[n] = 'added'
    # one slice already in the pack: from its manifest, re-derived from the RomFS
    r = random.Random(5).choice([r for r in rows if r['dup_of'] is None and r['src_bytes'] < 65536])
    src, rb, nrows = bcpack_check.RomFS(romfs).slice(r)
    n = name(ref.canon(r['fmt']), r['w'], r['h'], ref.slice_hash(src))
    (d / n).write_bytes(src)
    exp[n] = 'present in the base pack'
    # three to reject
    b = bytes(random.Random(9).getrandbits(8) for _ in range(16 // 4 * 16 * (64 // 4)))   # 0x44 16x64: 16 rows of 64 B
    n = name(0x44, 16, 64, ref.slice_hash(b) ^ 1)
    (d / n).write_bytes(b)
    exp[n] = 'rejected: key hash'
    n = name(0x44, 16, 64, ref.slice_hash(b[:200]))
    (d / n).write_bytes(b[:200])
    exp[n] = 'rejected: 200 bytes'
    n = name(0x48, 16, 64, ref.slice_hash(b))
    (d / n).write_bytes(b)
    exp[n] = 'rejected: fmt 0x48'
    (d / 'expected.json').write_text(json.dumps(exp, indent=1))
    print(f'gen: {len(exp)} blocks in {d}: {sum(v == "added" for v in exp.values())} new, 1 present, 3 to reject')


def verify(d, new, base):
    XC = bcpack_check.XC
    t0 = time.time()
    d = Path(d)
    exp = json.loads((d / 'expected.json').read_text())
    got = {}
    with open(str(new) + '.add.tsv', encoding='utf-8') as f:
        head = f.readline().rstrip('\n').split('\t')
        for line in f:
            c = dict(zip(head, line.rstrip('\n').split('\t')))
            got[c['file']] = c
    res, ok = {}, True
    st = {n: (got.get(n, {}).get('status', 'missing'), e) for n, e in exp.items()}
    res['statuses'] = {n: dict(got=g, expected=e, ok=g.startswith(e)) for n, (g, e) in st.items()}
    ok &= all(v['ok'] for v in res['statuses'].values())
    N, B = bcpack_read.Pack(new), bcpack_read.Pack(base)
    res['reader'] = dict(problems=N.problems, count=N.count, base_count=B.count, added=N.count - B.count)
    ok &= not N.problems and N.count == B.count + sum(e == 'added' for e in exp.values())
    nk = {e[:4]: e for e in N.entries}
    kept = all(k in nk and nk[k][4] == e[4] and nk[k][8] == e[8] for k, e in zip(B.keys, B.entries))
    rnd = random.Random(3)
    sample = [B.entries[0], B.entries[-1]] + rnd.sample(B.entries, min(300, len(B.entries)))
    with open(base, 'rb') as fb, open(new, 'rb') as fn:
        same = sum(B.payload(e, fb) == N.payload(nk[e[:4]], fn) for e in sample)
    res['base_entries'] = dict(all_kept_same_kind_size=kept, payloads_compared=len(sample), payloads_equal=same)
    ok &= kept and same == len(sample)
    # the added blocks against the CLIs, and cases for the C reader
    tmp = Path('/tmp/addtest')
    tmp.mkdir(exist_ok=True)
    cases, eq = [], 0
    cands = bcpack_check.CANDS_BY_HEADER.get((N.tool, (N.config >> 8) & 0xff))
    same_hdr = (N.tool, N.config) == (B.tool, B.config)
    lib = bcpack_check.BestLib(bcpack_check.LIB / 'libbcx-hq.so')
    for n, e in exp.items():
        if e not in ('added', 'present in the base pack'):
            continue
        f, wh, hs = n[:-3].split('-')
        f, (w, h), hs = int(f, 16), map(int, wh.split('x')), int(hs, 16)
        src = (d / n).read_bytes()
        ent = N.find(hs, w, h, f)
        k = ref.kind(f)
        if e == 'added' and cands:
            if k in (ref.ETC_RGB8, ref.ETC_RGBA8):   # the base pack's ETC2 encoder: best of its candidates, each run as the CLI
                want = bcpack_check.etc_expect(f, w, h, src, cands, tmp, lib)[1]
            else:
                want = bcpack_check.run_cli(XC / 'bcx-x64-sse41', ['xcode', f'{f:#x}', w, h, '-e', '1'], src, tmp)
            eq += ent is not None and N.payload(ent) == want
        if ent is not None:
            cases.append((f, w, h, k, hs, src, N.payload(ent)))
    n_added = sum(e == 'added' for e in exp.values())
    res['added_vs_cli'] = dict(blocks=n_added, equal=eq, etc2_candidates=list(cands or ()), header_same_as_base=same_hdr,
                               note='ETC2: the best of the base pack\'s candidate encoders, each run as the static CLI (bcpack_check.etc_expect)')
    ok &= eq == n_added and same_hdr
    with open(tmp / 'cases.bin', 'wb') as fo:
        fo.write(struct.pack('<I', len(cases)))
        for f, w, h, k, hs, src, pl in cases:
            rb = (w + 3) // 4 * ref.bpb(f)
            fo.write(struct.pack('<IIIIIQIII', f, w, h, k, rb, hs, 1, len(src), len(pl)))
            fo.write(src)
            fo.write(pl)
    exe = tmp / 'check_pack'
    subprocess.run(['gcc', '-O2', '-std=gnu11', '-Wall', f'-I{bcpack_check.HMAP}', str(TOOLS / 'src' / 'check_pack.c'), '-o', str(exe),
                    '-lpthread'], check=True, capture_output=True)
    run = subprocess.run([str(exe), str(new), str(tmp / 'cases.bin'), str(N.count), str(N.config)], capture_output=True, text=True)
    res['c_reader'] = json.loads(run.stdout.strip().splitlines()[-1]) if run.stdout.strip() else dict(stderr=run.stderr[-1000:])
    ok &= run.returncode == 0
    res['ok'] = bool(ok)
    res['seconds'] = round(time.time() - t0, 1)
    (d.parent / 'verify.json').write_text(json.dumps(res, indent=1))
    print(json.dumps(res, indent=1))
    print('ADD-BLOCKS TEST PASSED' if ok else 'ADD-BLOCKS TEST FAILED')
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('cmd', choices=['gen', 'verify'])
    ap.add_argument('args', nargs='+')
    ap.add_argument('--lib', default='/out/lib')
    ap.add_argument('--manifest', default='')
    ap.add_argument('--romfs', default='')
    a = ap.parse_args()
    bcpack_check.set_lib(a.lib)
    if a.cmd == 'gen':
        if not (a.manifest and a.romfs):
            raise SystemExit('gen DIR --manifest <pack folder>/manifest.tsv.gz --romfs <RomFS folder>')
        gen(a.args[0], a.manifest, a.romfs)
        return 0
    if len(a.args) != 3:
        raise SystemExit('verify DIR NEW BASE')
    return verify(*a.args)


if __name__ == '__main__':
    sys.exit(main())
