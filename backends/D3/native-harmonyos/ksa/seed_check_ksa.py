"""Checks Kirby Star Allies' shader seed against the way the runtime reads it (an offline audit: reads the seed only).
From mkw/seed_check_mkw.py (git 87c62fe) without its NVN2 rules (the -meshvs modules, the shared memory spill): an NVN1
seed has neither, so a mesh or spill line or a binding kind the NVN1 reflection never writes is a finding.

  folder      <build>/shaders/<GAME_DIR>/: GAME_DIR is ohos/totk_napi.c's for TOTK_GAME_KSA (the device reads
              <work>/shaders/<GAME_DIR>/seed.vkpack and sb-align.txt, totk_napi.c); ksa327680 while totk_napi.c has no
              TOTK_GAME_KSA block yet (reported)
  sb-align    sb-align.txt read as totk_napi.c reads it (fgets, cut at CR / LF / space, TOTK_VK_SB_ALIGN): a positive
              number, and the TOTK_XLATE_SB_ALIGN the seed was translated with (seed-report.json) when that is known
  pack        seed.vkpack checked as android/gfx/vk_seed_pack.h vk_seed_pack_open does: "TOTKVKP1", version 1, 104-byte
              records, total size = file size, names [A-Za-z0-9_.-] of 1..83 bytes NUL-padded ending .spv / .vk / .vv in
              strictly increasing byte order, reserved 0, offsets 8-aligned past the index, no overlap (a pack it refuses
              is skipped: the device falls back to loose files and draws nothing)
  names       <key>-<12 hex>.spv / .vk (77: vk_shader.c vk_shader_seed's length), <key>.vv; key = 64 lowercase hex
  modules     every .spv has its .vk and the reverse; SPIR-V magic, whole words, at least 20 bytes (shader_load_k)
  .vk         as shader_load_k parses it: "stage" 0 / 1 / 5, "b" lines of at least 10 numbers, no "mesh" or "spill" line
              (NVN2 only), binding kinds 1..13 (vk_reflect.py RB: the NVN1 reflection's), no storage buffer of kind 0 (the
              reflection left it unclassified: the runtime binds 256 bytes of zeros)
  .vv         as variants_of / deps_match read it: "<variant>\\t<deps>", the variant in the pack with its .spv and .vk and of
              the same key, deps "kind:slot=value" joined by ";" with kind tex (slot < 128) / img (< 32) / attr (< 16) /
              fout (< 8) (an unknown kind never matches: dead row), no row shadowed by an earlier row whose deps are a subset
              of its own (the first match wins), the default variant (the empty answers' suffix) listed for every key
  inventory   with <build>/inventory/keys.tsv (ksa_seed.py --plan): every key of the pack is one of the game's, of the
              stage the inventory says; the keys without their default variant are counted (the translation failures and
              the modules spirv-val refused, seed-report.json)
  variants    every row of ksa/ksa327680-variants.tsv (or the copy KSA_VARIANTS names, as ksa_seed.py) in the pack is
              the one the runtime picks for its answers
              (deps_match over the key's rows, a missing answer the default), and the default is still picked for none

usage (from the project root, PATH's Python 3.12):
  python -B native-harmonyos/ksa/seed_check_ksa.py [<build>/shaders/<GAME_DIR> folder]
Exit 1 on any finding (printed, and the counts)."""
import hashlib, json, os, re, struct, sys
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1]
MN = PORT / 'native-harmonyos'
sys.path.insert(0, str(MN))
from ohos_env import UPSTREAM   # noqa: E402
sys.path.insert(0, str(UPSTREAM / 'games' / 'totk' / 'android'))
import vk_reflect   # noqa: E402  (RB, STORAGE_BUFFER: the NVN1 reflection's binding kinds)
BUILD = PORT / 'prepared' / 'ksa' / 'seed-build'
VERSION = 'ksa327680'
DEFAULT_SUFFIX = 'b7530f698e76'   # prepare_shader_seed.py suffix() of the empty answers (ksa_seed.py SUFFIX)
RB_LAST = max(vk_reflect.RB.values())
STAGES = dict(vs=0, ps=1, cs=5)
KEY = re.compile(r'^[0-9a-f]{64}$')
VARIANT = re.compile(r'^([0-9a-f]{64})-([0-9a-f]{12})$')
NAMECH = re.compile(rb'^[A-Za-z0-9_.-]{1,83}$')
DEP = re.compile(r'^(tex|img|attr|fout):(\d+)=(.+)$')
SLOTS = dict(tex=128, img=32, attr=16, fout=8)
DEFAULT = dict(tex='2d', img='', attr='float', fout='float')


def game_dir():
    """totk_napi.c: the GAME_DIR of the TOTK_GAME_KSA block (None while it has none)"""
    s = (MN / 'ohos' / 'totk_napi.c').read_text(encoding='utf-8', errors='replace')
    m = re.search(r'#(?:el)?if defined\(TOTK_GAME_KSA\)\n(?:.*\n)*?#define GAME_DIR "([^"]+)"', s)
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


def parse_deps(deps):
    out = {k: {} for k in SLOTS}
    for it in [x for x in deps.split(';') if x]:
        m = re.fullmatch(r'([a-z]+):(-?\d+)=(.*)', it)
        if not m:
            return None
        out.setdefault(m.group(1), {})[int(m.group(2))] = m.group(3)
    return out


def chosen(rows, answers):
    """vk_shader.c: the first row whose dependencies all match the answers (a missing answer is the default)"""
    for var, deps in rows:
        d = parse_deps(deps)
        if d is None:
            continue
        ok = True
        for kind, slots in d.items():
            for slot, want in slots.items():
                if kind not in SLOTS:
                    ok = False; break
                have = answers.get(kind, {}).get(slot, DEFAULT[kind]) if 0 <= slot < SLOTS[kind] else DEFAULT[kind]
                if kind == 'tex' and want in ('*', '*_depth'):
                    ok = have.endswith('_depth') == (want == '*_depth')
                else:
                    ok = have == want
                if not ok:
                    break
            if not ok:
                break
        if ok:
            return var
    return None


def main():
    folder = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else BUILD / 'shaders' / VERSION
    build = folder.parents[1]
    bad, info = [], []
    gd = game_dir()
    if gd is None:
        info.append(f'totk_napi.c has no TOTK_GAME_KSA block yet: expecting shaders/{VERSION}')
        gd = VERSION
    if folder.name != gd:
        bad.append(f'folder {folder.name}: totk_napi.c reads shaders/{gd}')
    info.append(f'folder shaders/{folder.name} (GAME_DIR for TOTK_GAME_KSA: {gd})')
    # sb-align.txt
    report = build / 'seed-report.json'
    want, rep = None, {}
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
    if rep and rep.get('seed', {}).get('sha256') not in (None, hashlib.sha256(d).hexdigest()):
        bad.append('pack sha256 differs from seed-report.json')

    def data(name):
        off, n = ents[name]
        return d[off:off + n]
    by_ext = defaultdict(set)
    for n in ents:
        stem, ext = n.rsplit('.', 1)
        by_ext[ext].add(stem)
    for stem in sorted(by_ext['spv'] | by_ext['vk']):
        if not VARIANT.match(stem):
            bad.append(f'{stem}: not <key>-<12 hex>')
    for stem in sorted(by_ext['vv']):
        if not KEY.match(stem):
            bad.append(f'{stem}.vv: not a 64-hex key')
    for stem in sorted(by_ext['spv'] ^ by_ext['vk']):
        bad.append(f'{stem}: {".spv" if stem in by_ext["spv"] else ".vk"} without its pair')
    # modules and reflections
    stage, kinds = {}, Counter()
    for stem in sorted(by_ext['spv'] & by_ext['vk']):
        s = data(stem + '.spv')
        if len(s) < 20 or len(s) % 4 or s[:4] != b'\x03\x02\x23\x07':
            bad.append(f'{stem}.spv: not SPIR-V ({len(s)} bytes)')
        st = None
        for line in data(stem + '.vk').decode('ascii', 'replace').splitlines():
            if line.startswith('stage '):
                st = int(line[6:])
            elif line.startswith(('mesh ', 'spill ')) or line in ('mesh', 'spill'):
                bad.append(f'{stem}.vk: {line.split()[0]} line in an NVN1 seed')
            elif line.startswith('b '):
                f = line[2:].split()
                if len(f) < 10 or not all(re.match(r'^-?\d+$', x) for x in f):
                    bad.append(f'{stem}.vk: b line {line!r}')
                else:
                    k = int(f[3])
                    kinds[k] += 1
                    if k > RB_LAST or k < 0:
                        bad.append(f'{stem}.vk: binding {f[0]} kind {k} (the NVN1 reflection writes 1..{RB_LAST})')
                    elif k == 0 and int(f[2]) == vk_reflect.STORAGE_BUFFER:
                        bad.append(f'{stem}.vk: binding {f[0]} a storage buffer of kind 0 (unclassified: the runtime binds zeros)')
        stage[stem] = st
        if st not in (0, 1, 5):
            bad.append(f'{stem}.vk: stage {st}')
    # variant lists
    rows_total, dead, shadowed, deps_kinds, listed, rows_of = 0, [], [], Counter(), set(), {}
    no_default = []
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
            for pv, pd in parsed:
                if pd <= ds:
                    shadowed.append(f'{var} after {pv}')
            parsed.append((var, ds))
        rows_of[key] = [(r.partition('\t')[0], r.partition('\t')[2]) for r in rows]
        if not any(var.endswith('-' + DEFAULT_SUFFIX) for var, _ in parsed):
            no_default.append(key)
    bad += [f'.vv dead row (kind or slot the runtime never matches): {x}' for x in dead]
    bad += [f'.vv row shadowed (an earlier row matches whenever it does): {x}' for x in shadowed]
    if no_default:
        info.append(f'{len(no_default)} keys without a default variant (-{DEFAULT_SUFFIX}), e.g. {no_default[0][:16]}')
    keys_spv = {s[:64] for s in by_ext['spv'] if VARIANT.match(s)}
    for k in sorted(keys_spv - by_ext['vv']):
        bad.append(f'{k}: variants in the pack but no .vv (the runtime never finds them)')
    for s in sorted(s for s in by_ext['spv'] if VARIANT.match(s) and s not in listed):
        bad.append(f'{s}: in the pack but in no .vv row')
    # the inventory: every key the game's, of its stage
    inv = build / 'inventory' / 'keys.tsv'
    if inv.is_file():
        game = {}
        for line in inv.read_text(encoding='utf-8').splitlines():
            if line and not line.startswith('#'):
                f = line.split('\t')
                game[f[0]] = STAGES.get(f[1])
        for k in sorted(keys_spv - set(game)):
            bad.append(f'{k}: not a shader of the inventory')
        wrong = sorted(s for s, st in stage.items() if s[:64] in game and st != game[s[:64]])
        for s in wrong[:20]:
            bad.append(f'{s}: stage {stage[s]}, the inventory says {game[s[:64]]}')
        lacking = sorted(k for k in game if f'{k}-{DEFAULT_SUFFIX}' not in by_ext['spv'])
        by_st = Counter({0: 'vs', 1: 'ps', 5: 'cs'}[game[k]] for k in lacking)
        info.append(f'inventory {len(game)} keys: {len(game) - len(lacking)} with their default variant in the pack, '
                    f'{len(lacking)} without ({dict(by_st)})' + (f', e.g. {lacking[0][:16]}' if lacking else ''))
        if rep:
            known = set((rep.get('translate') or {}).get('failed_variants') or []) | {l.split('\t')[0][:-4] for l in (rep.get('spirv_val') or {}).get('modules') or []}
            unexplained = [k for k in lacking if f'{k}-{DEFAULT_SUFFIX}' not in known]
            if unexplained and (rep.get('plan') or {}).get('sample') == 0:
                bad.append(f'{len(unexplained)} keys without a default variant that seed-report.json neither lists as failed nor invalid, e.g. {unexplained[0][:16]}')
    else:
        info.append(f'{inv} missing: the inventory check is skipped')
    # the variants list: the runtime's choice
    tsv = Path(os.environ['KSA_VARIANTS']) if os.environ.get('KSA_VARIANTS') else HERE / f'{VERSION}-variants.tsv'   # as ksa_seed.py
    if tsv.is_file():
        n = ok = 0
        for line in tsv.read_text(encoding='utf-8').splitlines():
            if not line or line.startswith('#'):
                continue
            f = line.split('\t')
            var = f[0]
            if var not in by_ext['spv']:
                continue
            n += 1
            ans = parse_deps(f[2]) if len(f) > 2 else None
            rows = rows_of.get(var[:64], [])
            if ans is None or chosen(rows, ans) != var:
                bad.append(f'{var}: the runtime would not pick it for {f[2] if len(f) > 2 else "?"} (it picks {chosen(rows, ans or {})})')
            elif f'{var[:64]}-{DEFAULT_SUFFIX}' in by_ext['spv'] and chosen(rows, {}) != f'{var[:64]}-{DEFAULT_SUFFIX}':
                bad.append(f'{var}: with no answers the runtime would no longer pick the default variant')
            else:
                ok += 1
        info.append(f'{tsv.name}: {n} of its variants in the pack, {ok} picked by the runtime for their answers')
    info.append(f'{len(by_ext["spv"])} .spv, {len(by_ext["vk"])} .vk, {len(by_ext["vv"])} .vv ({rows_total} rows; deps by kind '
                f'{dict(deps_kinds)}); stages {dict(sorted(Counter(stage.values()).items(), key=lambda kv: (kv[0] is None, kv[0] or 0)))}; '
                f'.vk b kinds {dict(sorted(kinds.items()))}')
    for x in info:
        print(x)
    print(f'{len(bad)} finding(s)')
    for x in bad[:60]:
        print('  ' + x)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
