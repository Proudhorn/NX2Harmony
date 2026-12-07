"""Checks Samurai Warriors 5's shader seed against the way the runtime reads it (an offline audit: reads the seed only).
Kirby's ksa/seed_check_ksa.py (an NVN1 seed: no mesh or spill line, the NVN1 reflection's binding kinds) with the pack
mapped rather than read (SW5's is several GB) and two more checks (review p0-shaders.md R9, design 7.4 "检查"):

  folder      <build>/shaders/<GAME_DIR>/: GAME_DIR is ohos/totk_napi.c's for TOTK_GAME_SW5 (sw5196608)
  identity    <build>/seed-report.json is there; its identity.xlate_env has the two SW5 switches (TOTK_XLATE_COMBINED_TEX=1,
              TOTK_XLATE_REG_OFFSET=1: a seed built with SW5_XLATE_GATES=0 is refused) and its translator_sha256 is
              sw5_seed.py's XLATE_SHA256 (review of track p3)
  sb-align    sb-align.txt as totk_napi.c reads it: a positive number, and the TOTK_XLATE_SB_ALIGN of seed-report.json
  pack        seed.vkpack as android/gfx/vk_seed_pack.h vk_seed_pack_open checks it ("TOTKVKP1", version 1, 104-byte
              records, names [A-Za-z0-9_.-] 1..83 bytes ending .spv / .vk / .vv in strictly increasing order, reserved 0,
              offsets 8-aligned past the index, no overlap), and its sha256 = seed-report.json's
  names       <key>-<12 hex>.spv / .vk, <key>.vv; key = 64 lowercase hex
  modules     every .spv has its .vk and the reverse; SPIR-V magic, whole words, at least 20 bytes
  .vk         "stage" 0 / 1 / 5, "b" lines of at least 10 numbers, no "mesh" or "spill" line, binding kinds 1..13, no
              binding of kind 0 except the combined samplers of the compute modules sw5/sw5196608-img-handle-cs.tsv lists
              as in-seed-kind0 (a size query on c[2]'s image table; printed as known, not passed silently); every module it
              lists so has such a binding, every one it lists set-aside is in the failures list and not in the pack
  .vv         "<variant>\\t<deps>", the variant in the pack, deps tex (< 128) / img (< 32) / attr (< 16) / fout (< 8), no row
              shadowed by an earlier row whose deps are a subset of its own, the default variant listed for every key
  default     prepare_shader_seed.suffix() of the empty answers is still b7530f698e76 (the runtime's default variant)
  inventory   with <build>/inventory/keys.tsv: every key of the pack is one of the game's, of its stage, or listed in
              sw5/sw5196608-runtime-keys.tsv (keys the device proved exist outside the inventory; none yet); the keys
              without their default variant are the geometry shaders (not planned) and the classified failures
              (sw5/sw5196608-xlate-failures.tsv) and nothing else
  variants    every row of sw5/sw5196608-variants.tsv in the pack is the one the runtime picks for its answers, and the
              default is still picked for none

usage: python -B native-harmonyos/sw5/seed_check_sw5.py [<build>/shaders/<GAME_DIR> folder]
SW5_IMG_HANDLE_TSV, SW5_FAILURES_TSV: other copies of the two lists (the reverse controls, seed_check_sw5_selftest.py);
SW5_VARIANTS: another copy of the variants list (sw5_seed.py's, as NX2Harmony gives it).
Exit 1 on any finding (printed, and the counts)."""
import hashlib, json, mmap, os, re, struct, sys
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1]
MN = PORT / 'native-harmonyos'
sys.path.insert(0, str(MN))
from ohos_env import UPSTREAM   # noqa: E402
sys.path.insert(0, str(UPSTREAM / 'games' / 'totk' / 'android'))
sys.path.insert(0, str(UPSTREAM / 'games' / 'totk' / 'scripts'))
import vk_reflect   # noqa: E402
import prepare_shader_seed as pss   # noqa: E402
PREP = Path(os.environ['SW5_PREP']) if os.environ.get('SW5_PREP') else PORT / 'prepared' / 'sw5'
BUILD = Path(os.environ['SW5_SEED_BUILD']).resolve() if os.environ.get('SW5_SEED_BUILD') else PREP / 'seed-build'
VERSION = 'sw5196608'
DEFAULT_SUFFIX = 'b7530f698e76'
RB_LAST = max(vk_reflect.RB.values())
STAGES = dict(vs=0, ps=1, cs=5, gs=2)
KEY = re.compile(r'^[0-9a-f]{64}$')
VARIANT = re.compile(r'^([0-9a-f]{64})-([0-9a-f]{12})$')
NAMECH = re.compile(rb'^[A-Za-z0-9_.-]{1,83}$')
DEP = re.compile(r'^(tex|img|attr|fout):(\d+)=(.+)$')
SLOTS = dict(tex=128, img=32, attr=16, fout=8)
DEFAULT = dict(tex='2d', img='', attr='float', fout='float')
SWITCHES = dict(TOTK_XLATE_COMBINED_TEX='1', TOTK_XLATE_REG_OFFSET='1')
IMG_HANDLE_TSV = Path(os.environ.get('SW5_IMG_HANDLE_TSV') or HERE / f'{VERSION}-img-handle-cs.tsv')
FAILURES_TSV = Path(os.environ.get('SW5_FAILURES_TSV') or HERE / f'{VERSION}-xlate-failures.tsv')


def xlate_sha256():
    """sw5_seed.py's XLATE_SHA256 (read, not imported: the seed script reads its environment at import)"""
    m = re.search(r"^XLATE_SHA256 = '([0-9a-f]{64})'", (HERE / 'sw5_seed.py').read_text(encoding='utf-8'), re.M)
    return m.group(1) if m else None


def game_dir():
    s = (MN / 'ohos' / 'totk_napi.c').read_text(encoding='utf-8', errors='replace')
    m = re.search(r'#(?:el)?if defined\(TOTK_GAME_SW5\)\n(?:.*\n)*?#define GAME_DIR "([^"]+)"', s)
    return m.group(1) if m else None


def pack_index(d, bad):
    if len(d) < 32:
        bad.append('pack: shorter than its header'); return {}
    magic, version, rsize, count, total = struct.unpack_from('<8sIIQQ', d)
    if magic != b'TOTKVKP1' or version != 1 or rsize != 104 or total != len(d) or count > (len(d) - 32) // 104:
        bad.append(f'pack header: {magic!r} v{version} record {rsize} total {total} (file {len(d)}) count {count}')
        return {}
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
    return out


def parse_deps(deps):
    out = {k: {} for k in SLOTS}
    for it in [x for x in deps.split(';') if x]:
        m = re.fullmatch(r'([a-z]+):(-?\d+)=(.*)', it)
        if not m:
            return None
        out.setdefault(m.group(1), {})[int(m.group(2))] = m.group(3)
    return out


def chosen(rows, answers):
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


def tsv_variants(p):
    return {l.split('\t')[0]: l.split('\t') for l in p.read_text(encoding='utf-8').splitlines() if l and not l.startswith('#')} if p.is_file() else {}


def main():
    folder = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else BUILD / 'shaders' / VERSION
    build = folder.parents[1]
    bad, info = [], []
    gd = game_dir()
    if gd is None:
        bad.append('totk_napi.c has no TOTK_GAME_SW5 block')
        gd = VERSION
    if folder.name != gd:
        bad.append(f'folder {folder.name}: totk_napi.c reads shaders/{gd}')
    info.append(f'folder shaders/{folder.name} (GAME_DIR for TOTK_GAME_SW5: {gd})')
    if pss.suffix(dict(attr={}, fout={}, img={}, tex={})) != DEFAULT_SUFFIX:
        bad.append(f'the empty answers hash to {pss.suffix(dict(attr={}, fout={}, img={}, tex={}))}, not {DEFAULT_SUFFIX}')
    report = build / 'seed-report.json'
    want, rep = None, {}
    if report.is_file():
        rep = json.loads(report.read_text(encoding='utf-8'))
        want = (rep.get('identity', {}).get('xlate_env') or {}).get('TOTK_XLATE_SB_ALIGN')
        idt = rep.get('identity') or {}
        env = idt.get('xlate_env') or {}
        off = {k: env.get(k) for k, v in SWITCHES.items() if env.get(k) != v}
        if off:
            bad.append(f'seed-report.json: translated without the SW5 switches {off} (SW5_XLATE_GATES=0 is a control, not a seed)')
        if idt.get('translator_sha256') != xlate_sha256():
            bad.append(f'seed-report.json: translator sha256 {str(idt.get("translator_sha256"))[:16]}..., sw5_seed.py XLATE_SHA256 {str(xlate_sha256())[:16]}...')
        info.append(f'identity: switches {({k: env.get(k) for k in SWITCHES})}, translator {str(idt.get("translator_sha256"))[:16]}...')
    else:
        bad.append(f'{report} is missing: the translator and its switches are not known')
    sb = folder / 'sb-align.txt'
    v = ''
    if sb.is_file():
        v = re.split(r'[\r\n ]', sb.read_bytes()[:31].decode('ascii', 'replace').split('\n', 1)[0], 1)[0]
    if not v.isdigit() or int(v) <= 0:
        bad.append(f'sb-align.txt: {v!r} (TOTK_VK_SB_ALIGN would be unset or 0)')
    elif want is not None and v != str(want):
        bad.append(f'sb-align.txt {v}, translated with TOTK_XLATE_SB_ALIGN {want}')
    info.append(f'sb-align.txt {v!r} (translated with TOTK_XLATE_SB_ALIGN {want})')
    pack = folder / 'seed.vkpack'
    with open(pack, 'rb') as fh, mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ) as d:
        ents = pack_index(d, bad)
        digest = hashlib.sha256(d).hexdigest()
        info.append(f'pack {len(d)} bytes, {len(ents)} records, sha256 {digest}')
        if rep and rep.get('seed', {}).get('sha256') not in (None, digest):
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
        stage, kinds = {}, Counter()
        img_list = {l.split('\t')[0]: l.split('\t') for l in IMG_HANDLE_TSV.read_text(encoding='utf-8').splitlines()
                    if l and not l.startswith('#')} if IMG_HANDLE_TSV.is_file() else {}
        known_k0 = {v for v, f in img_list.items() if len(f) > 2 and f[2] == 'in-seed-kind0'}
        k0_seen = defaultdict(list)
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
                        elif k == 0 and int(f[2]) == vk_reflect.COMBINED and stem in known_k0:
                            k0_seen[stem].append(int(f[0]))
                        elif k == 0:
                            bad.append(f'{stem}.vk: binding {f[0]} (vk type {f[2]}) of kind 0 that {IMG_HANDLE_TSV.name} does not list (the runtime binds a dummy)')
            stage[stem] = st
            if st not in (0, 1, 5):
                bad.append(f'{stem}.vk: stage {st}')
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
    for v in sorted(known_k0 - set(k0_seen)):
        bad.append(f'{v}: {IMG_HANDLE_TSV.name} lists it in-seed-kind0, but the pack has no kind-0 combined sampler of it')
    failures = tsv_variants(FAILURES_TSV)
    aside = sorted(v for v, f in img_list.items() if len(f) > 2 and f[2] == 'set-aside')
    for v in aside:
        if v not in failures or v in by_ext['spv']:
            bad.append(f'{v}: {IMG_HANDLE_TSV.name} lists it set-aside, but it is {"in the pack" if v in by_ext["spv"] else "not in " + FAILURES_TSV.name}')
    if k0_seen:
        info.append(f'known: {len(k0_seen)} compute modules with a kind-0 combined sampler (a size query on c[2]\'s image table, '
                    f'{IMG_HANDLE_TSV.name}; the runtime binds a dummy there): ' + ' '.join(sorted(v[:16] for v in k0_seen)))
    info.append(f'{IMG_HANDLE_TSV.name}: {len(known_k0)} in-seed-kind0, {len(aside)} set-aside' if IMG_HANDLE_TSV.is_file() else f'{IMG_HANDLE_TSV.name}: none')
    bad += [f'.vv dead row (kind or slot the runtime never matches): {x}' for x in dead]
    bad += [f'.vv row shadowed (an earlier row matches whenever it does): {x}' for x in shadowed]
    if no_default:
        info.append(f'{len(no_default)} keys without a default variant (-{DEFAULT_SUFFIX}), e.g. {no_default[0][:16]}')
    keys_spv = {s[:64] for s in by_ext['spv'] if VARIANT.match(s)}
    for k in sorted(keys_spv - by_ext['vv']):
        bad.append(f'{k}: variants in the pack but no .vv (the runtime never finds them)')
    for s in sorted(s for s in by_ext['spv'] if VARIANT.match(s) and s not in listed):
        bad.append(f'{s}: in the pack but in no .vv row')
    inv = build / 'inventory' / 'keys.tsv'
    runtime_keys = HERE / f'{VERSION}-runtime-keys.tsv'
    allowed = {l.split('\t')[0] for l in runtime_keys.read_text(encoding='utf-8').splitlines() if l and not l.startswith('#')} if runtime_keys.is_file() else set()
    info.append(f'{runtime_keys.name}: {len(allowed)} keys' if runtime_keys.is_file() else f'{runtime_keys.name}: none (no key outside the inventory is allowed)')
    if inv.is_file():
        game = {}
        for line in inv.read_text(encoding='utf-8').splitlines():
            if line and not line.startswith('#'):
                f = line.split('\t')
                game[f[0]] = STAGES.get(f[1])
        for k in sorted(keys_spv - set(game) - allowed):
            bad.append(f'{k}: not a shader of the inventory nor of {runtime_keys.name}')
        wrong = sorted(s for s, st in stage.items() if s[:64] in game and st != game[s[:64]])
        for s in wrong[:20]:
            bad.append(f'{s}: stage {stage[s]}, the inventory says {game[s[:64]]}')
        lacking = sorted(k for k in game if f'{k}-{DEFAULT_SUFFIX}' not in by_ext['spv'])
        geo = [k for k in lacking if game[k] == 2]
        by_st = Counter({0: 'vs', 1: 'ps', 5: 'cs', 2: 'gs'}[game[k]] for k in lacking)
        info.append(f'inventory {len(game)} keys: {len(game) - len(lacking)} with their default variant in the pack, '
                    f'{len(lacking)} without ({dict(by_st)}; {len(geo)} geometry, not planned)')
        known = set(tsv_variants(FAILURES_TSV))
        unexplained = [k for k in lacking if game[k] != 2 and f'{k}-{DEFAULT_SUFFIX}' not in known]
        if unexplained and (rep.get('plan') or {}).get('sample', 0) == 0:
            bad.append(f'{len(unexplained)} keys without a default variant that {VERSION}-xlate-failures.tsv does not list, e.g. {unexplained[0][:16]}')
    else:
        info.append(f'{inv} missing: the inventory check is skipped')
    tsv = Path(os.environ.get('SW5_VARIANTS') or HERE / f'{VERSION}-variants.tsv')
    if tsv.is_file():
        n = ok = 0
        for var, f in tsv_variants(tsv).items():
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
        info.append(f'{tsv.name}: {len(tsv_variants(tsv))} rows, {n} of its variants in the pack, {ok} picked by the runtime for their answers')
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
