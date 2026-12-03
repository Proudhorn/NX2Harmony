#!/usr/bin/env python3
"""Kirby Star Allies (01007E3006DDA000): read a combined card image ("1G+1U": base game and an update in one XCI) in
place and write what the port needs to know about it, without game content in the report:

  <out>/xci-inventory.json    every NCA of the secure partition (type, title, key generation, SDK add-on version, BKTR)
                              and the count of the update partition's system NCAs
  <out>/base/exefs/           the base Program NCA's ExeFS (hash-verified), extraction-manifest.json beside it
  <out>/<ver>/exefs/          the update Program NCA's ExeFS (hash-verified)
  <out>/control/              the update's control data: control.nacp, the icons (local only, never committed)
  <out>/control.json          NACP facts: titles, display version, save sizes, languages

The NCA readers are totk-android's games/totk/scripts (read-only, imported, as NativeGames-harmonyos's
v143/merge_base_xci.py does); only the choice of the Program NCA is replaced, because those scripts accept one TOTK
Program NCA per package. The version is decided later by hashes, never by the file name.

usage: python -B inspect_xci_ksa.py <game.xci> --keys <prod.keys> --out <prepared/ksa> [--reference <totk-android>]
(-B: the readers are imported from the totk-android checkout, which stays as it is)
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ohos_env import UPSTREAM   # noqa: E402  (the totk-android checkout: TOTK_UPSTREAM, local.ohos.ps1 / .env, ../totk-android)

BASE_TITLE = '01007E3006DDA000'
UPDATE_TITLE = '01007E3006DDA800'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game', type=Path)
    ap.add_argument('--keys', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--reference', type=Path, default=UPSTREAM, help='the totk-android checkout (default: ohos_env.py UPSTREAM)')
    a = ap.parse_args()
    sys.path.insert(0, str(a.reference / 'games' / 'totk' / 'scripts'))
    import extract_exefs as ex  # noqa: E402
    from extract_romfs import index_romfs  # noqa: E402
    from extract_shared_fonts import Slice, nca_romfs  # noqa: E402

    keys = ex.load_keys(a.keys)
    a.out.mkdir(parents=True, exist_ok=True)
    with a.game.open('rb') as f:
        size = a.game.stat().st_size
        kind, entries = ex.container_entries(f, size)
        tickets = ex.common_tickets(f, entries)
        records = ex.nca_inventory(f, entries, keys)
        # the update partition of a card image holds the system update the card carries (fonts come from there)
        root = ex.hfs(f, ex.read_at(f, 0x130, 8) and struct.unpack('<Q', ex.read_at(f, 0x130, 8))[0], size)
        parts = {name: (off, ln) for name, off, ln in root}
        upd_count = len(ex.hfs(f, parts['update'][0], parts['update'][0] + parts['update'][1])) if 'update' in parts else 0

    def bktr(h):
        return any(h[0x400 + i * 512 + 4] == 4 for i in range(4))

    inv = []
    for r, h in records:
        sdk = struct.unpack_from('<I', h, 0x21C)[0]
        inv.append(dict(name=r['name'], size=r['size'], content_type=r['content_type'],
                        content_kind={0: 'program', 1: 'meta', 2: 'control', 3: 'manual', 4: 'data', 5: 'public_data'}
                        .get(r['content_type'], str(r['content_type'])),
                        title_id=r['title_id'], key_generation=max(h[0x206], h[0x220]),
                        sdk_addon=f'{sdk >> 24}.{(sdk >> 16) & 0xff}.{(sdk >> 8) & 0xff}.{sdk & 0xff}',
                        rights_managed=h[0x230:0x240] != bytes(16), bktr=bktr(h)))
    (a.out / 'xci-inventory.json').write_text(json.dumps(
        dict(container=kind, source_size=size, secure_ncas=inv, update_partition_ncas=upd_count), indent=2) + '\n')
    for e in inv:
        print(f"{e['content_kind']:8} {e['title_id']} gen {e['key_generation']:2} sdk {e['sdk_addon']:10} "
              f"bktr {int(e['bktr'])} {e['size']:>12,}")
    print(f'update partition: {upd_count} system NCAs')

    programs = [(r, h) for r, h in records if r['content_type'] == 0]
    base = [(r, h) for r, h in programs if r['title_id'] == BASE_TITLE and not bktr(h)]
    upd = [(r, h) for r, h in programs if r['title_id'] in (BASE_TITLE, UPDATE_TITLE) and bktr(h)]
    ex.require(len(base) == 1, f'expected one base Program NCA, found {len(base)}')
    ex.require(len(upd) <= 1, f'expected at most one update Program NCA, found {len(upd)}')

    # the update's version comes from its Meta NCA's content meta later; here the folder is named by the meta title
    # version in the file name only for reading: the caller re-checks hashes
    def extract(choice, out):
        if (out / 'exefs').exists():
            print(f'{out / "exefs"} exists, kept')
            return
        out.mkdir(parents=True, exist_ok=True)
        ex.program_nca = lambda recs, update=False: choice
        sys.argv = ['extract_exefs.py', str(a.game), '--keys', str(a.keys), '--output', str(out / 'exefs')]
        ex.main()

    extract(base[0], a.out / 'base')
    if upd:
        extract(upd[0], a.out / 'update')

    # control data: the update's control NCA follows its Program NCA in the file (as totk-android's
    # extract_app_icon.control_nca decides for a card image with base and update)
    order = [r for r, _ in records]
    controls = [r for r, _ in records if r['content_type'] == 2 and r['title_id'] in (BASE_TITLE, UPDATE_TITLE)]
    ex.require(controls, 'no control NCA for this title')
    if upd:
        later = [r for r in controls if order.index(r) > order.index(upd[0][0])]
        control = (later or controls)[0]
    else:
        control = controls[0]
    cdir = a.out / 'control'
    cdir.mkdir(parents=True, exist_ok=True)
    image = a.out / 'control.romfs.tmp'
    nca_romfs(Slice(a.game, control['nca_offset']), keys, image, tickets)
    try:
        ents = index_romfs(image)
        with image.open('rb') as f:
            for e in ents:
                data = ex.read_at(f, e['offset'], e['size'])
                (cdir / Path(e['path']).name).write_bytes(data)
    finally:
        image.unlink(missing_ok=True)
    nacp = (cdir / 'control.nacp').read_bytes()
    langs = ['AmericanEnglish', 'BritishEnglish', 'Japanese', 'French', 'German', 'LatinAmericanSpanish', 'Spanish',
             'Italian', 'Dutch', 'CanadianFrench', 'Portuguese', 'Russian', 'Korean', 'TraditionalChinese',
             'SimplifiedChinese', 'BrazilianPortuguese']

    def text(off, n):
        return nacp[off:off + n].split(b'\0', 1)[0].decode('utf-8', 'replace')

    titles = {langs[i]: text(i * 0x300, 0x200) for i in range(16) if text(i * 0x300, 0x200)}
    facts = dict(control_nca=control['name'], control_title_id=control['title_id'],
                 nacp_sha256=hashlib.sha256(nacp).hexdigest(), titles=titles,
                 publisher=text(0x200, 0x100), display_version=text(0x3060, 0x10),
                 supported_language_flag=f'0x{struct.unpack_from("<I", nacp, 0x302C)[0]:08x}',
                 startup_user_account=nacp[0x3025], user_save_size=struct.unpack_from('<Q', nacp, 0x3080)[0],
                 user_journal_size=struct.unpack_from('<Q', nacp, 0x3088)[0],
                 device_save_size=struct.unpack_from('<Q', nacp, 0x3090)[0],
                 files=sorted(p.name for p in cdir.iterdir()))
    (a.out / 'control.json').write_text(json.dumps(facts, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    print(json.dumps({k: v for k, v in facts.items() if k != 'titles'}, indent=2, ensure_ascii=False))
    print('titles:', ', '.join(f'{k}={v}' for k, v in titles.items() if k in ('AmericanEnglish', 'Japanese',
                                                                             'SimplifiedChinese', 'TraditionalChinese')))


if __name__ == '__main__':
    main()
