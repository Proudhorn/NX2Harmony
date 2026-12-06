"""Reverse controls for sw5_seed.py's seed step S1 (design 7.3's ten gates and gate 11, the RDB index): a synthetic RomFS
(made here, no game content: fake IDRK entries, RDB indexes, GLSLC outputs and LINKDATA rows built byte by byte) read by
both readers, the gates on it, then one break at a time; every gate must fail on the break that targets it (and the clean
case must pass all eleven). The breaks go into the synthetic files where the readers can see them (corrupt chunks,
padding, a GLSLC magic in a LINKDATA row or in a container outside any output, bytes after a container's last output, a
control's stage, length or GPU code version, an index's count or records), else into what the readers collected (a
dropped output, a changed expected value).

Then S3's gate count (a combined slot read as 2D with the switches on fails the step) and S5's classification (the
txq-image-slot class needs a compute shader and its image-table note; a fallback class needs a sign-off; a kind-0
binding the image-table list cannot explain fails) on synthetic build folders.

usage: python -B native-harmonyos/sw5/sw5_seed_selftest.py [--keep DIR]     exit 0: every control as expected"""
import sys
sys.dont_write_bytecode = True
import copy, hashlib, json, os, re, struct, tempfile, zlib   # noqa: E402
from pathlib import Path   # noqa: E402

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
PROFILE = Path(tempfile.mkdtemp(prefix='sw5seed-profile-')) / '010089A0117D4000'
os.environ['SW5_NX_PROFILE'] = str(PROFILE)   # sw5_seed.py reads it at import; nxnative's shader_split.py needs a profile
import sw5_seed as S   # noqa: E402
S.write_nx_profile()

GLSLC = S.GLSLC_MAGIC
CTL = S.CTL_MAGIC
GFX = S.GFX_MAGIC


def control(stage_word, code_len, ver=(1, 16), ctl_len=0x880, local=(0, 0, 0), salt=0):
    """a control section of ctl_len bytes (its own length at +0x20): magic, GPU code version at +0x4 / +0x8, c1 and the code
    length at +0x700 / +0x704, the stage word at +0x714, compute's thread group at +0x748"""
    c = bytearray(ctl_len)
    c[0:4] = CTL
    struct.pack_into('<III', c, 4, ver[0], ver[1], 0x120)
    struct.pack_into('<I', c, 0x20, ctl_len)
    struct.pack_into('<II', c, 0x700, code_len - 0x40 if code_len > 0x80 else code_len, code_len)   # c1 at the code's end
    struct.pack_into('<I', c, 0x714, stage_word)
    struct.pack_into('<III', c, 0x748, *local)
    struct.pack_into('<I', c, 0x780, salt)   # makes keys differ
    return bytes(c)


def code_area(stage, n=0x200, salt=0):
    if stage == 'cs':   # headerless (SDK 10)
        b = bytearray(b'\x11' * n)
    else:
        b = bytearray(b'\x22' * n)
        b[0:4] = GFX
        sph_type = {'vs': 1, 'ps': 5, 'gs': 4}[stage]
        struct.pack_into('<I', b, 0x30, (sph_type << 10) | (1 if stage == 'vs' else 2))
    struct.pack_into('<I', b, n - 8, salt)
    return bytes(b)


def glslc(stage, salt, ver=(1, 16), word=None, ctl_len=0x880, ctl_ver=None):
    """one GLSLC output of one GPU code section: header 0x90, one section header, the control then the code"""
    code = code_area(stage, salt=salt)
    ctl = control({'vs': 0, 'ps': 1, 'cs': 5, 'gs': 2}[stage] if word is None else word, len(code), ctl_ver or ver, ctl_len,
                  (64, 1, 1) if stage == 'cs' else (0, 0, 0), salt)
    data_off = 0x120
    size = data_off + len(ctl) + len(code)
    h = bytearray(0x120)
    h[0:4] = GLSLC
    struct.pack_into('<I', h, 0x08, 0x2001d)
    struct.pack_into('<IIIII', h, 0x10, 17, 21, ver[0], ver[1], 0x51)
    struct.pack_into('<III', h, 0x44, size, data_off, 1)
    struct.pack_into('<III', h, 0x90, len(ctl) + len(code), data_off, 0)   # section 0: GPU code
    struct.pack_into('<IIII', h, 0x90 + 0x30, 0, len(ctl), len(code), len(ctl))
    return bytes(h) + ctl + code


def zchunks(data):
    out = bytearray()
    for i in range(0, len(data), 0x4000):
        z = zlib.compress(data[i:i + 0x4000])
        out += struct.pack('<I', len(z)) + z
    return bytes(out + struct.pack('<I', 0))


def idrk(payload, typ, compress=True, fid=0):
    data = zchunks(payload) if compress else payload
    head = bytearray(0x40)
    head[0:8] = S.IDRK
    esz = 0x40 + len(data)
    struct.pack_into('<QQQ', head, 8, esz, len(data), len(payload))
    struct.pack_into('<III', head, 0x24, fid, typ, 0x100000 if compress else 0)
    return bytes(head) + data


def rdb_index(records, count=None):
    """an RDB index ('_DRK0000', header length 0x20, 0x10, record count, an id, 'data/'): one IDRK record per (file KTID,
    type KTID, location or ''), 4-aligned"""
    out = bytearray(S.DRK + struct.pack('<IIII', 0x20, 0x10, len(records) if count is None else count, 0x1234) + b'data/\0\0\0')
    for fid, typ, loc in records:
        lb = loc.encode() + b'\0' if loc else b''
        params = struct.pack('<II', 0, 0)
        r = bytearray(0x30)
        r[0:8] = S.IDRK
        struct.pack_into('<QQQ', r, 8, 0x30 + len(params) + len(lb), len(lb), 1234)
        struct.pack_into('<IIII', r, 0x20, 0, fid, typ, 0x120000 if loc else 0x110000)
        out += r + params + lb
        out += b'\0' * (-len(out) % 4)
    return bytes(out)


def kt_gz(data, cs=0x10000):
    n = (len(data) + cs - 1) // cs
    chunks = []
    for i in range(n):
        part = data[i * cs:(i + 1) * cs]
        z = zlib.compress(part)
        chunks.append(struct.pack('<I', len(z)) + z)
    head = struct.pack('<III', cs, n, len(data)) + b''.join(struct.pack('<I', len(c)) for c in chunks)
    out = bytearray(head)
    out += b'\0' * (-len(out) % 0x80)
    for c in chunks:
        out += c
        out += b'\0' * (-len(out) % 0x80)
    return bytes(out)


def build(brk=None):
    """the synthetic RomFS -> (dir, files [(path, offset, size)], main image)"""
    other = 0xb1630f51
    s2g = (b'_S2G3000' + b'\0' * 8 + (GLSLC + b'\0' * 0x60 if brk == 'stray_magic' else b'')
           + glslc('vs', 1, word=(1 if brk == 'stage' else None), ctl_len=(0x7a0 if brk == 'ctl_len' else 0x880),
                   ctl_ver=((1, 17) if brk == 'ver_split' else None)) + glslc('ps', 2) + glslc('ps', 3)
           + (b'\0' * 16 if brk == 'tail' else b''))
    s2g_b = b'_S2G3000' + b'\0' * 8 + glslc('ps', 4, ver=(1, 17) if brk == 'ver_17' else (1, 16)) + glslc('vs', 5, ver=(1, 15))
    dok = b'_DOK0000' + b'\0' * 8 + glslc('cs', 6)
    plain = bytes(range(256)) * 300
    if brk == 'chunk':   # a corrupt zlib chunk in an entry no shader reader inflates (reader B inflates every entry)
        e_plain = bytearray(idrk(plain, other, fid=0x102)); e_plain[0x40 + 4 + 20] ^= 0xff; e_plain = bytes(e_plain)
    else:
        e_plain = idrk(plain, other, fid=0x102)
    sysbin = bytearray(S.PDRK + struct.pack('<II', 0x10, 0))
    recs = []   # system.rdb's records: (file KTID, type, location)

    def put(blob, e, fid, typ):
        recs.append((fid, typ, f'{len(blob):x}@{len(e):x}'))
        blob += e
    put(sysbin, idrk(s2g, S.TYPE_G2S, fid=0x101), 0x101, S.TYPE_G2S)
    put(sysbin, e_plain, 0x102, other)
    sysbin += b'\0' * (-len(sysbin) % 0x10000)   # 64 KB zero padding, as SW5's files have
    if brk == 'padding':
        sysbin[-5] = 1
    put(sysbin, idrk(s2g_b, S.TYPE_G2S, fid=0x103), 0x103, S.TYPE_G2S)
    put(sysbin, idrk(dok, S.TYPE_DOK, fid=0x104), 0x104, S.TYPE_DOK)
    if brk == 's2g_empty':
        put(sysbin, idrk(b'_S2G3000' + b'\0' * 64, S.TYPE_G2S, fid=0x105), 0x105, S.TYPE_G2S)
    recs.append((0x1ff, other, ''))   # a record without a location (as each SW5 index has)
    if brk == 'rdb_orphan':   # the second _S2G3000 entry's record left out: an entry no record locates
        recs = [r for r in recs if r[0] != 0x103]
    if brk == 'rdb_wrong':   # a G2S record whose location is the plain entry's
        recs = [(f, t, recs[1][2] if f == 0x103 else loc) for f, t, loc in recs]
    if brk == 'rdb_fid':   # the entry a record locates has another file KTID (fid 0x101's entry under 0x1a1)
        recs = [(0x1a1 if f == 0x101 else f, t, loc) for f, t, loc in recs]
    kids = bytearray(S.PDRK + struct.pack('<II', 0x10, 0))
    krecs = []

    def kput(e, fid, typ, listed=True):
        if listed:
            krecs.append((fid, typ, f'{len(kids):x}@{len(e):x}'))
        kids.extend(e)
    kput(idrk(b'_DOK0000' + b'\0' * 64, S.TYPE_DOK, fid=0x201), 0x201, S.TYPE_DOK)
    kput(idrk(b'_DOK0000' + b'\0' * 72, S.TYPE_DOK, fid=0x201), 0x201, S.TYPE_DOK, listed=False)   # an unlisted copy, as KIDS has 39
    kput(idrk(plain, other, compress=False, fid=0x202), 0x202, other)
    rows = [kt_gz(b'\x33' * 5000 + (GLSLC if brk == 'linkdata' else b'') + b'\x44' * 3000), b'\x55' * 600]
    blob, idx = b'', b''
    for i, r in enumerate(rows):
        inflated = 8000 + (4 if brk == 'linkdata' else 0) if i == 0 else len(r)
        idx += struct.pack('<QQQQ', len(blob), inflated, len(r), 1)
        blob += r
    img = b'\0' * 64 + glslc('gs', 7) + b'\0' * 64 + glslc('vs', 8)
    files = [('LINKDATA0.BIN', blob), ('LINKDATA0.IDX', idx), ('asset/release/KIDSSystemResource.rdb.bin', bytes(kids)),
             ('asset/release/system.rdb.bin', bytes(sysbin)),
             ('asset/release/system.rdb', rdb_index(recs, len(recs) + 1 if brk == 'rdb_count' else None)),
             ('asset/release/KIDSSystemResource.rdb', rdb_index(krecs))]
    return files, img


def run(tmp, brk=None, exp_all=None, aoc=None, mutate=None):
    files, img = build(brk)
    romfs = Path(tmp) / f'romfs-{brk or "none"}.bin'
    rows, off = [], 0
    with open(romfs, 'wb') as f:
        for name, data in sorted(files):
            rows.append((name, off, len(data))); f.write(data); off += len(data)
            pad = -off % 0x200; f.write(b'\0' * pad); off += pad
    rsha = S.sha256(romfs)
    data_rows = [r for r in rows if r[0].startswith('asset/release/') and re.search(r'\.rdb\.bin\d*(_\d+)?$|\.file$', r[0])]
    entries = {}
    units, walk_problems, padding = S.plan_units(str(romfs), data_rows, entries)
    d, shaders = S.collect(str(romfs), units, img, 0)
    d['problems'][:0] = walk_problems
    d.update(ld=S.linkdata_gate(str(romfs), rows), index=dict(status='pass', romfs_sha256=rsha), rsha=rsha,
             word={r['key']: r['word'] for r in d['a_out']}, rdb=S.rdb_index_gate(str(romfs), rows, entries))
    if mutate:
        mutate(d)
    if exp_all is None:   # the clean case defines the expected values
        keys = {r['key'] for r in d['a_out']}
        _, g, ex_, by_stage = S.gates(d, dict(romfs=dict(romfs_sha256=rsha), shaders={}), set())
        cont = {k: {f: v[f] for f in ('entries', 'with_outputs', 'outputs', 'keys')} for k, v in ex_['4_containers']['containers'].items()}
        exp_all = dict(romfs=dict(romfs_sha256=rsha), shaders=dict(
            keys=len(keys), by_stage=by_stage, sorted_keys_sha256=S.keys_sha(keys), sorted_prefix16_sha256=S.keys_sha({k[:16] for k in keys}),
            glslc_outputs=len(d['a_out']), containers=cont, aoc_overlap16=2,
            gpu_code_versions=dict(outputs=ex_['10_gpu_code']['outputs']),
            rdb_index={k: d['rdb'][k] for k in ('records', 'shader_records', 'unreferenced')}))
        aoc = {k[:16] for k in sorted(keys)[:2]} | {'0123456789abcdef'}
    exp_all = copy.deepcopy(exp_all)
    exp_all['romfs']['romfs_sha256'] = rsha if brk not in ('romfs_sha',) else '0' * 64
    passed, g, ex_, by_stage = S.gates(d, exp_all, aoc)
    return passed, g, ex_, exp_all, aoc, d


def step_controls(tmp):
    """S3's gate count and S5's classification on a synthetic build folder (no Docker: run_container and ctr answer from
    here). -> [(name, ok)]"""
    import argparse
    out = []
    saved = {k: getattr(S, k) for k in ('BUILD', 'FAILURES_TSV', 'IMG_HANDLE_TSV', 'SIGNOFF_TSV', 'run_container', 'ctr', 'XLATE_ENV')}
    a = argparse.Namespace(dry_run=False, volume='sw5-seed-selftest', sample=0)
    note48 = '贴图句柄 48（常量段 -1，槽 -1）无 PC 类型，按 2D'
    k = lambda i: f'{i:064x}'   # noqa: E731
    v = lambda i: f'{k(i)}-{S.SUFFIX}'   # noqa: E731
    val_txq = 'error: line 7: Vector access is out of bounds, vector size is 2, but access index is 2   %9 = OpCompositeExtract %int %8 2'

    def build(name, val, notes, kind0, errors=None, signoff=None, stages=None):
        b = Path(tmp) / f'steps-{name}'
        (b / 'inventory').mkdir(parents=True, exist_ok=True)
        st = {1: 'cs', 2: 'cs', 3: 'cs', 4: 'ps', 5: 'cs', **(stages or {})}
        (b / 'inventory' / 'keys.tsv').write_text('# key\tstage\n' + ''.join(f'{k(i)}\t{s_}\n' for i, s_ in st.items()), encoding='utf-8')
        (b / 'spirv-val.txt').write_text(''.join(f'{v(i)}.spv\t{m}\n' for i, m in val), encoding='utf-8')
        (b / 'main-translate.json').write_text(json.dumps(dict(errors=errors or {}, unmapped_examples={v(i): n for i, n in notes.items()})), encoding='utf-8')
        S.BUILD, S.FAILURES_TSV, S.IMG_HANDLE_TSV = b, b / 'failures.tsv', b / 'img.tsv'
        S.SIGNOFF_TSV = b / 'signoff.tsv'
        if signoff:
            S.SIGNOFF_TSV.write_text(''.join(f'{v(i)}\t{c}\tselftest: signed\n' for i, c in signoff), encoding='utf-8')
        S.ctr = lambda a_, name_, cmd, mounts=(), capture=True: (0, json.dumps({v(i): b_ for i, b_ in kind0.items()}), '')
        return b
    try:
        clean = dict(val=[(1, val_txq), (2, val_txq)], notes={1: note48, 2: note48, 3: note48}, kind0={3: [[1, 1]]})
        cases = [
            ('classify: clean (2 set aside, 1 kind 0, all with the image-table note)', clean, 0),
            ('classify: the out-of-bounds TXQ in a pixel shader (stage check)', dict(clean, stages={1: 'ps'}), 1),
            ('classify: the out-of-bounds TXQ without its image-table note', dict(clean, notes={2: note48, 3: note48}), 1),
            ('classify: the note on a separate-texture handle, not the image table',
             dict(clean, notes={1: note48.replace('48', '5A'), 2: note48, 3: note48}), 1),
            ('classify: a kind-0 binding without the note', dict(clean, kind0={3: [[1, 1]], 5: [[2, 1]]}), 1),
            ('classify: a kind-0 storage buffer beside the note', dict(clean, kind0={3: [[1, 7]]}), 1),
            ('classify: spirv-val:other (fallback) not signed off', dict(clean, val=clean['val'] + [(4, 'error: line 3: ID 5 has not been defined')]), 1),
            ('classify: spirv-val:other signed off', dict(clean, val=clean['val'] + [(4, 'error: line 3: ID 5 has not been defined')],
                                                         signoff=[(4, 'spirv-val:other')]), 0),
            ('classify: a translator exception (fallback) not signed off', dict(clean, errors={'InvalidOperationException: x': [v(5)]}), 1),
            ('classify: a message no rule knows', dict(clean, errors={'something else': [v(5)]}), 1),
        ]
        for name, c, want in cases:
            build(name.split(':')[1].strip()[:20].replace(' ', '_'), c['val'], c['notes'], c['kind0'], c.get('errors'), c.get('signoff'), c.get('stages'))
            got = S.classify(a)
            text = S.FAILURES_TSV.read_text(encoding='utf-8') if S.FAILURES_TSV.is_file() else ''
            ok = got == want and '%' not in ''.join(l for l in text.splitlines() if not l.startswith('#'))
            out.append((f'{name}: exit {got}, want {want}', ok))
        # S3's gate count: a combined slot read as 2D with the switches on fails the step
        for name, env, unmapped, want in (('translate: switches on, 0 combined slots as 2D', 'on', 0, 0),
                                          ('translate: switches on, 3 combined slots as 2D', 'on', 3, 1),
                                          ('translate: switches off (a control), 3 combined slots as 2D', 'off', 3, 0)):
            b = Path(tmp) / 'steps-translate'
            b.mkdir(parents=True, exist_ok=True)
            S.BUILD = b
            S.XLATE_ENV = dict(saved['XLATE_ENV'])
            if env == 'off':
                S.XLATE_ENV.pop('TOTK_XLATE_COMBINED_TEX', None); S.XLATE_ENV.pop('TOTK_XLATE_REG_OFFSET', None)
            else:
                S.XLATE_ENV.update(TOTK_XLATE_COMBINED_TEX='1', TOTK_XLATE_REG_OFFSET='1')
            rep = dict(translated=1, requests=1, failed=0, chunk_seconds=dict(sum=1, max=1), errors={}, missing=[],
                       notes_total=dict(tex_2d_combined_unmapped=unmapped) if unmapped else {}, notes_variants={})
            (b / 'x-translate.json').write_text(json.dumps(rep), encoding='utf-8')
            S.run_container = lambda *a_, **k_: (0, [])
            got = S.collect_reports(a, b, 'x')
            out.append((f'{name}: exit {got}, want {want}', got == want))
    finally:
        for key, val in saved.items():
            setattr(S, key, val)
    return out


def main():
    keep = sys.argv[sys.argv.index('--keep') + 1] if '--keep' in sys.argv else None
    tmp = keep or tempfile.mkdtemp(prefix='sw5seed-')
    Path(tmp).mkdir(parents=True, exist_ok=True)
    passed, g, ex_, exp_all, aoc, d = run(tmp)
    results, bad = [], []
    results.append(('(none)', passed, g))
    if not passed:
        bad.append(f'(none): the clean synthetic RomFS fails {[k for k, v in g.items() if not v]}')
    first = exp_all['romfs']['romfs_sha256']

    def drop_b(dd): dd['b_out'] = dd['b_out'][:-1]
    def collide(dd):   # two keys that share their first 16 hex digits
        r = copy.deepcopy(dd['a_out'][0]); r['key'] = r['key'][:16] + 'f' * 48; r['sha16'] = r['key'][:16]
        dd['a_out'].append(r); dd['b_out'].append((r['key'], r['hdr_ver'], r['word'])); dd['word'][r['key']] = r['word']
    def cs_header(dd):
        for r in dd['a_out']:
            if r['word'] == 'cs':
                r['cs_header'] = True
    controls = [
        ('1_romfs', 'romfs_sha', None, 'the romfs sha256 is not the expected one'),
        ('2_readers', None, drop_b, 'reader B lost one output'),
        ('3_expected', 'exp_keys', None, 'the expected sorted-key sha256 differs'),
        ('4_containers', 's2g_empty', None, 'an _S2G3000 entry without outputs'),
        ('4_containers', 'stray_magic', None, 'a GLSLC magic in a container that starts no output'),
        ('4_containers', 'tail', None, 'bytes after a container\'s last output'),
        ('5_key_rules', 'ctl_len', None, 'a control length in [0x760, 0x7cc)'),
        ('5_key_rules', None, collide, 'two keys share a 16-hex prefix'),
        ('6_stage', 'stage', None, 'a vertex shader whose control says pixel'),
        ('6_stage', None, cs_header, 'a compute shader with a code header'),
        ('7_unreadable', 'chunk', None, 'a corrupt zlib chunk in a non-shader entry'),
        ('7_unreadable', 'padding', None, 'a nonzero byte in the padding between entries'),
        ('8_linkdata', 'linkdata', None, 'a GLSLC magic inside a kt_gz LINKDATA row'),
        ('9_aoc', 'aoc', None, 'the AoC overlap is not the expected one'),
        ('10_gpu_code', 'ver_17', None, 'a GPU code version 1.17'),
        ('10_gpu_code', 'ver_split', None, 'header and control disagree on the GPU code version'),
        ('11_rdb_index', 'rdb_count', None, 'an index header counting one record more than it holds'),
        ('11_rdb_index', 'rdb_orphan', None, 'an _S2G3000 entry no index record locates'),
        ('11_rdb_index', 'rdb_wrong', None, 'a G2S record locating an entry of another type'),
        ('11_rdb_index', 'rdb_fid', None, 'a record locating an entry of another file KTID'),
    ]
    for gate, brk, mutate, what in controls:
        e = copy.deepcopy(exp_all)
        a2 = set(aoc)
        if brk == 'exp_keys':
            e['shaders']['sorted_keys_sha256'] = '0' * 64
        if brk == 'aoc':
            a2.discard(sorted(a2)[0] if sorted(a2)[0] != '0123456789abcdef' else sorted(a2)[1])
        fbrk = brk if brk in ('romfs_sha', 's2g_empty', 'ctl_len', 'stage', 'chunk', 'padding', 'linkdata', 'ver_17', 'ver_split', 'stray_magic',
                              'tail', 'rdb_count', 'rdb_orphan', 'rdb_wrong', 'rdb_fid') else None
        p2, g2, ex2, *_ = run(tmp, fbrk, e, a2, mutate)
        ok = not g2[gate]
        results.append((f'{gate}: {what}', ok, g2))
        if not ok:
            bad.append(f'{gate} did not fail on: {what}')
    for name, ok, gg in results:
        fails = [k for k, v in gg.items() if not v]
        print(f'{"ok  " if (name == "(none)" and ok) or (name != "(none)" and ok) else "BAD "} {name}   (failing: {", ".join(fails) or "none"})')
    for name, ok in step_controls(tmp):
        results.append((name, ok, {}))
        print(f'{"ok  " if ok else "BAD "} {name}')
        if not ok:
            bad.append(name)
    print(f'{len(results)} cases, {len(bad)} unexpected' + (f' (synthetic files in {tmp})' if keep else ''))
    for b in bad:
        print('  ' + b)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
