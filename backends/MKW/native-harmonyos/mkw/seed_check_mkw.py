"""Checks Mario Kart World's shader seed against the way the runtime reads it (an offline audit: reads the seed only).

  folder      <build>/shaders/<GAME_DIR>/: GAME_DIR is ohos/totk_napi.c's for TOTK_GAME_MKW (the device reads
              <work>/shaders/<GAME_DIR>/seed.vkpack and sb-align.txt, totk_napi.c)
  sb-align    sb-align.txt read as totk_napi.c reads it (fgets, cut at CR / LF / space, TOTK_VK_SB_ALIGN): a positive
              number, and the TOTK_XLATE_SB_ALIGN the seed was translated with (seed-report.json) when that is known
  pack        seed.vkpack checked as android/gfx/vk_seed_pack.h vk_seed_pack_open does: "TOTKVKP1", version 1, 104-byte
              records, total size = file size, names [A-Za-z0-9_.-] of 1..83 bytes NUL-padded ending .spv / .vk / .vv in
              strictly increasing byte order, reserved 0, offsets 8-aligned past the index, no overlap (a pack it refuses
              is skipped: the device falls back to loose files and draws nothing)
  names       <key>-<12 hex>.spv / .vk (77: vk_shader.c vk_shader_seed's length), <key>-meshvs.spv / .vk (vk_shader_mesh_vs),
              <key>.vv; key = 64 lowercase hex
  modules     every .spv has its .vk and the reverse; SPIR-V magic, whole words, at least 20 bytes (shader_load_k)
  .vk         as shader_load_k parses it: "stage" 0 / 1 / 5, "b" lines of at least 10 numbers, a "mesh" line of 7 (task 6,
              mesh 7) only on stage 5; a mesh kernel has its <key>-meshvs of stage 0; a -meshvs is no .vv row; no binding
              kind past RB_SPILL (25: the runtime refuses the module) and no storage buffer of kind 0 (the reflection
              left it unclassified: the runtime binds 256 bytes of zeros); the shared memory spill (docs/design/
              P2-spill.md 5.3.7-5.3.8): at most one "spill <slice> <left> <abi>" line, three whole numbers, a positive
              whole-word slice, abi 1, only on stage 5 without a mesh line, and with exactly one kind-25 binding, one
              writable storage buffer (count 1, rw 1: vk_spill.h's kind_bad); a kind-25 binding needs the line
  .vv         as variants_of / deps_match read it: "<variant>\\t<deps>", the variant in the pack with its .spv and .vk and of
              the same key, deps "kind:slot=value" joined by ";" with kind tex (slot < 128) / img (< 32) / attr (< 16) /
              fout (< 8) (an unknown kind never matches: dead row), no row shadowed by an earlier row whose deps are a subset
              of its own (the first match wins), the default variant (the empty answers' suffix) listed for every key

usage (from the project root, PATH's Python 3.12):
  python -B native-harmonyos/mkw/seed_check_mkw.py [<build>/shaders/<GAME_DIR> folder]
Exit 1 on any finding (printed, and the counts)."""
import hashlib, json, re, struct, sys
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True
PORT = Path(__file__).resolve().parents[2]
MN = PORT / 'native-harmonyos'
sys.path.insert(0, str(MN / 'tools'))
import ns2_request   # noqa: E402  (RB_SPILL, RB_LAST, SPILL_ABI, STORAGE_BUFFER)
BUILD = PORT / 'prepared' / 'mkw' / 'seed-build'
DEFAULT_SUFFIX = 'b7530f698e76'   # prepare_shader_seed.py suffix() of the empty answers (mkw_seed.py SUFFIX)
KEY = re.compile(r'^[0-9a-f]{64}$')
VARIANT = re.compile(r'^([0-9a-f]{64})-([0-9a-f]{12})$')
MESHVS = re.compile(r'^([0-9a-f]{64})-meshvs$')
NAMECH = re.compile(rb'^[A-Za-z0-9_.-]{1,83}$')
DEP = re.compile(r'^(tex|img|attr|fout):(\d+)=(.+)$')
SLOTS = dict(tex=128, img=32, attr=16, fout=8)


def game_dir():
    """totk_napi.c: the GAME_DIR of the TOTK_GAME_MKW block"""
    s = (MN / 'ohos' / 'totk_napi.c').read_text(encoding='utf-8', errors='replace')
    m = re.search(r'#if defined\(TOTK_GAME_MKW\)\n(?:.*\n)*?#define GAME_DIR "([^"]+)"', s)
    return m.group(1) if m else None


def pack_index(path, bad):
    """vk_seed_pack_open's checks; {name: (offset, length)}"""
    d = path.read_bytes()
    if len(d) < 32:
        bad.append('pack: shorter than its header'); return {}, d
    magic, version, rsize, count, total = struct.unpack_from('<8sIIQQ', d)
    if magic != b'TOTKVKP1' or version != 1 or rsize != 104 or total != len(d) or count > (len(d) - 32) // 104:
        bad.append(f'pack header: {magic!r} v{version} record {rsize} total {total} (file {len(d)}) count {count}')
        return {}, d
    end_index, prev, ranges, out = 32 + 104 * count, None, [], {}
    for i in range(count):
        rec = d[32 + 104 * i:32 + 104 * (i + 1)]
        raw = rec[:84]; name = raw.split(b'\0', 1)[0]
        reserved, off, length = struct.unpack_from('<IQQ', rec, 84)
        if not NAMECH.match(name) or raw[len(name):].strip(b'\0') or not name.endswith((b'.spv', b'.vk', b'.vv')) or name in (b'.spv', b'.vk', b'.vv'):
            bad.append(f'pack record {i}: name {raw[:90]!r}')
        if prev is not None and not prev < name:
            bad.append(f'pack record {i}: {name!r} not after {prev!r}')
        if reserved or off % 8 or off < end_index or off + length > len(d):
            bad.append(f'pack record {i} {name!r}: reserved {reserved} offset {off} length {length}')
        prev = name
        if length:
            ranges.append((off, off + length))
        out[name.decode('ascii', 'replace')] = (off, length)
    ranges.sort()
    for (a0, a1), (b0, b1) in zip(ranges, ranges[1:]):
        if b0 < a1:
            bad.append(f'pack: payloads overlap at {b0:#x}'); break
    return out, d


def main():
    folder = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else BUILD / 'shaders' / 'mkw917504'
    bad, info = [], []
    gd = game_dir()
    if folder.name != gd:
        bad.append(f'folder {folder.name}: totk_napi.c reads shaders/{gd}')
    info.append(f'folder shaders/{folder.name} (totk_napi.c GAME_DIR for TOTK_GAME_MKW: {gd})')
    # sb-align.txt
    report = folder.parents[1] / 'seed-report.json'
    want = None
    if report.is_file():
        rep = json.loads(report.read_text(encoding='utf-8'))
        want = (rep.get('identity', {}).get('xlate_env') or {}).get('TOTK_XLATE_SB_ALIGN')
    sb = folder / 'sb-align.txt'
    v = ''
    if sb.is_file():
        v = sb.read_bytes()[:31].decode('ascii', 'replace').split('\n', 1)[0]
        v = re.split(r'[\r\n ]', v, 1)[0]
    if not v.isdigit() or int(v) <= 0:
        bad.append(f'sb-align.txt: {v!r} (TOTK_VK_SB_ALIGN would be unset or 0)')
    elif want is not None and v != str(want):
        bad.append(f'sb-align.txt {v}, translated with TOTK_XLATE_SB_ALIGN {want}')
    info.append(f'sb-align.txt {v!r} (translated with TOTK_XLATE_SB_ALIGN {want})')
    # the pack
    pack = folder / 'seed.vkpack'
    ents, d = pack_index(pack, bad)
    info.append(f'pack {pack.stat().st_size} bytes, {len(ents)} records, sha256 {hashlib.sha256(d).hexdigest()}')
    if report.is_file() and rep.get('seed', {}).get('sha256') not in (None, hashlib.sha256(d).hexdigest()):
        bad.append('pack sha256 differs from seed-report.json')

    def data(name):
        off, n = ents[name]
        return d[off:off + n]
    by_ext = defaultdict(set)
    for n in ents:
        stem, ext = n.rsplit('.', 1)
        by_ext[ext].add(stem)
    for stem in sorted(by_ext['spv'] | by_ext['vk']):
        if not (VARIANT.match(stem) or MESHVS.match(stem)):
            bad.append(f'{stem}: not <key>-<12 hex> or <key>-meshvs')
    for stem in sorted(by_ext['vv']):
        if not KEY.match(stem):
            bad.append(f'{stem}.vv: not a 64-hex key')
    for stem in sorted(by_ext['spv'] ^ by_ext['vk']):
        bad.append(f'{stem}: {".spv" if stem in by_ext["spv"] else ".vk"} without its pair')
    # modules and reflections
    stage, mesh, kinds, spills = {}, {}, Counter(), Counter()
    for stem in sorted(by_ext['spv'] & by_ext['vk']):
        s = data(stem + '.spv')
        if len(s) < 20 or len(s) % 4 or s[:4] != b'\x03\x02\x23\x07':
            bad.append(f'{stem}.spv: not SPIR-V ({len(s)} bytes)')
        st, ms, sp, nspill = None, None, [], 0
        for line in data(stem + '.vk').decode('ascii', 'replace').splitlines():
            if line.startswith('stage '):
                st = int(line[6:])
            elif line.startswith('mesh '):
                f = line[5:].split()
                ms = int(f[0]) if len(f) == 7 and f[0].isdigit() else -1
            elif line.startswith('spill ') or line == 'spill':
                sp.append(line[6:].split())
            elif line.startswith('b '):
                f = line[2:].split()
                if len(f) < 10 or not all(re.match(r'^-?\d+$', x) for x in f):
                    bad.append(f'{stem}.vk: b line {line!r}')
                else:
                    k = int(f[3])
                    kinds[k] += 1
                    nspill += k == ns2_request.RB_SPILL
                    if k == ns2_request.RB_SPILL and (int(f[2]), int(f[1]), int(f[7])) != (ns2_request.STORAGE_BUFFER, 1, 1):
                        bad.append(f'{stem}.vk: spill binding {f[0]}: dtype {f[2]}, count {f[1]}, rw {f[7]} (the runtime wants one writable storage buffer)')
                    if k > ns2_request.RB_LAST or k < 0:
                        bad.append(f'{stem}.vk: binding {f[0]} kind {k} (the runtime refuses kinds past {ns2_request.RB_LAST})')
                    elif k == 0 and int(f[2]) == ns2_request.STORAGE_BUFFER:
                        bad.append(f'{stem}.vk: binding {f[0]} a storage buffer of kind 0 (unclassified: the runtime binds zeros)')
        stage[stem], mesh[stem] = st, ms
        if st not in (0, 1, 5):
            bad.append(f'{stem}.vk: stage {st}')
        if ms is not None and (st != 5 or ms not in (6, 7)):
            bad.append(f'{stem}.vk: mesh line {ms} on stage {st}')
        if sp or nspill:   # the shared memory spill: what vk_shader.c's loader checks (P2-spill.md 5.3.8)
            f = sp[0] if sp else []
            nums = [int(x) for x in f] if len(f) == 3 and all(x.isdigit() for x in f) else None
            if len(sp) != 1:
                bad.append(f'{stem}.vk: {len(sp)} spill lines')
            elif nums is None or nums[0] <= 0 or nums[0] % 4 or nums[2] != ns2_request.SPILL_ABI:
                bad.append(f'{stem}.vk: spill line {" ".join(f)!r} (slice > 0 in whole words, left, abi {ns2_request.SPILL_ABI})')
            if nspill != 1:
                bad.append(f'{stem}.vk: spill line with {nspill} kind-{ns2_request.RB_SPILL} bindings')
            if st != 5 or ms is not None:
                bad.append(f'{stem}.vk: spill line on stage {st}' + (f' with a mesh line {ms}' if ms is not None else ''))
            if nums and len(sp) == 1:
                spills[tuple(nums)] += 1
        if MESHVS.match(stem) and st != 0:
            bad.append(f'{stem}: a -meshvs of stage {st} (vk_shader_mesh_vs wants 0)')
    meshk = [s for s, m in mesh.items() if m == 7]
    for s in meshk:
        if s[:64] + '-meshvs' not in stage:
            bad.append(f'{s}: mesh kernel without {s[:64]}-meshvs')
    for s in stage:
        if MESHVS.match(s) and not any(k[:64] == s[:64] for k in meshk):
            bad.append(f'{s}: no mesh kernel of that key')
    # variant lists
    rows_total, dead, shadowed, deps_kinds, listed = 0, [], [], Counter(), set()
    for key in sorted(by_ext['vv']):
        rows = [r for r in data(key + '.vv').decode('ascii', 'replace').split('\n') if r]
        if not rows:
            bad.append(f'{key}.vv: empty')
        parsed = []
        for r in rows:
            rows_total += 1
            var, _, deps = r.partition('\t')
            listed.add(var)
            if var[:64] != key or not VARIANT.match(var) or var not in by_ext['spv'] or var not in by_ext['vk']:
                bad.append(f'{key}.vv: row {var!r} is not one of its variants in the pack')
            ds = set()
            for it in [x for x in deps.split(';') if x] if deps else []:
                m = DEP.match(it)
                if not m or int(m.group(2)) >= SLOTS[m.group(1)]:
                    dead.append(f'{var}: {it!r}')
                else:
                    deps_kinds[m.group(1)] += 1
                ds.add(it)
            for j, (pv, pd) in enumerate(parsed):
                if pd <= ds:
                    shadowed.append(f'{var} after {pv}')
            parsed.append((var, ds))
        if not any(var.endswith('-' + DEFAULT_SUFFIX) for var, _ in parsed):
            info.append(f'{key}.vv: no default variant (-{DEFAULT_SUFFIX})')
    bad += [f'.vv dead row (kind or slot the runtime never matches): {x}' for x in dead]
    bad += [f'.vv row shadowed (an earlier row matches whenever it does): {x}' for x in shadowed]
    keys_spv = {s[:64] for s in by_ext['spv'] if VARIANT.match(s)}
    for k in sorted(keys_spv - by_ext['vv']):
        bad.append(f'{k}: variants in the pack but no .vv (the runtime never finds them)')
    unlisted = sorted(s for s in by_ext['spv'] if VARIANT.match(s) and s not in listed)
    for s in unlisted:
        bad.append(f'{s}: in the pack but in no .vv row')
    info.append(f'{len(by_ext["spv"])} .spv, {len(by_ext["vk"])} .vk, {len(by_ext["vv"])} .vv ({rows_total} rows; deps by kind '
                f'{dict(deps_kinds)}); stages {dict(Counter(stage.values()))}; task kernels {sum(m == 6 for m in mesh.values())}, '
                f'mesh kernels {len(meshk)}, -meshvs {sum(bool(MESHVS.match(s)) for s in stage)}; .vk b kinds {dict(sorted(kinds.items()))}')
    info.append(f'shared memory spill: {sum(spills.values())} modules' +
                ''.join(f'; {n} x "spill {sl} {lf} {abi}"' for (sl, lf, abi), n in sorted(spills.items())))
    for x in info:
        print(x)
    print(f'{len(bad)} finding(s)')
    for x in bad[:60]:
        print('  ' + x)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
