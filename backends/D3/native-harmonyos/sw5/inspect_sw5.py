#!/usr/bin/env python3
"""Samurai Warriors 5 (010089A0117D4000): read the base card image and the update package in place and write what the
port needs to know about them, without game content in the report:

  <out>/inventory.json    every NCA of both containers (type, title, key generation, SDK add-on version, BKTR)
  <out>/base/exefs/       the base Program NCA's ExeFS (hash-verified), extraction-manifest.json beside it
  <out>/update/exefs/     the update Program NCA's ExeFS (hash-verified)
  <out>/control/          the update's control data: control.nacp, the icons (local only, never committed)
  <out>/control.json      NACP facts: titles, display version, save sizes, languages

Kirby's ksa/inspect_xci_ksa.py for a base card image plus a separate update NSP (the update NSZ is first decompressed
with nsz -D, hash-verified, as NativeGames-harmonyos v143/extract_v143.sh does). The NCA readers are totk-android's
games/totk/scripts (read-only, imported); only the choice of the Program NCA is replaced, because those scripts accept
one TOTK Program NCA per package. The version is decided later by hashes, never by the file name.

usage: python -B inspect_sw5.py --base <game.xci> --update <update.nsp> --keys <prod.keys> --out <prepared/sw5>
       [--reference <totk-android>]
(-B: the readers are imported from the totk-android checkout, which stays as it is; the update NSZ becomes the NSP with
sw5/decompress_sw5.sh)
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ohos_env import UPSTREAM   # noqa: E402  (the totk-android checkout: TOTK_UPSTREAM, local.ohos.ps1 / .env, ../totk-android)

BASE_TITLE = '010089A0117D4000'
UPDATE_TITLE = '010089A0117D4800'
LANGS = ['AmericanEnglish', 'BritishEnglish', 'Japanese', 'French', 'German', 'LatinAmericanSpanish', 'Spanish',
         'Italian', 'Dutch', 'CanadianFrench', 'Portuguese', 'Russian', 'Korean', 'TraditionalChinese',
         'SimplifiedChinese', 'BrazilianPortuguese']


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--base', type=Path, required=True)
    ap.add_argument('--update', type=Path, required=True)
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

    def bktr(h):
        return any(h[0x400 + i * 512 + 4] == 4 for i in range(4))

    def scan(path):
        with path.open('rb') as f:
            kind, entries = ex.container_entries(f, path.stat().st_size)
            tickets = ex.common_tickets(f, entries)
            records = ex.nca_inventory(f, entries, keys)
        return kind, tickets, records

    inv, scanned = [], {}
    for role, path in (('base', a.base), ('update', a.update)):
        kind, tickets, records = scan(path)
        scanned[role] = (path, tickets, records)
        for r, h in records:
            sdk = struct.unpack_from('<I', h, 0x21C)[0]
            inv.append(dict(container=role, container_kind=kind, name=r['name'], size=r['size'],
                            content_kind={0: 'program', 1: 'meta', 2: 'control', 3: 'manual', 4: 'data',
                                          5: 'public_data'}.get(r['content_type'], str(r['content_type'])),
                            title_id=r['title_id'], key_generation=max(h[0x206], h[0x220]),
                            sdk_addon=f'{sdk >> 24}.{(sdk >> 16) & 0xff}.{(sdk >> 8) & 0xff}.{sdk & 0xff}',
                            rights_managed=h[0x230:0x240] != bytes(16), bktr=bktr(h)))
    (a.out / 'inventory.json').write_text(json.dumps(inv, indent=2) + '\n')
    for e in inv:
        print(f"{e['container']:6} {e['content_kind']:8} {e['title_id']} gen {e['key_generation']:2} "
              f"sdk {e['sdk_addon']:10} bktr {int(e['bktr'])} {e['size']:>14,}")

    bpath, _, brec = scanned['base']
    upath, utickets, urec = scanned['update']
    base = [(r, h) for r, h in brec if r['content_type'] == 0 and r['title_id'] == BASE_TITLE and not bktr(h)]
    upd = [(r, h) for r, h in urec if r['content_type'] == 0 and r['title_id'] in (BASE_TITLE, UPDATE_TITLE)
           and bktr(h)]
    ex.require(len(base) == 1, f'expected one base Program NCA, found {len(base)}')
    ex.require(len(upd) == 1, f'expected one update Program NCA, found {len(upd)}')

    def extract(container, choice, out):
        if (out / 'exefs').exists():
            print(f'{out / "exefs"} exists, kept')
            return
        out.mkdir(parents=True, exist_ok=True)
        ex.program_nca = lambda recs, update=False: choice
        sys.argv = ['extract_exefs.py', str(container), '--keys', str(a.keys), '--output', str(out / 'exefs')]
        ex.main()

    extract(bpath, base[0], a.out / 'base')
    extract(upath, upd[0], a.out / 'update')

    controls = [r for r, _ in urec if r['content_type'] == 2 and r['title_id'] in (BASE_TITLE, UPDATE_TITLE)]
    ex.require(len(controls) == 1, f'expected one control NCA in the update, found {len(controls)}')
    control = controls[0]
    cdir = a.out / 'control'
    cdir.mkdir(parents=True, exist_ok=True)
    image = a.out / 'control.romfs.tmp'
    nca_romfs(Slice(upath, control['nca_offset']), keys, image, utickets)
    try:
        ents = index_romfs(image)
        with image.open('rb') as f:
            for e in ents:
                (cdir / Path(e['path']).name).write_bytes(ex.read_at(f, e['offset'], e['size']))
    finally:
        image.unlink(missing_ok=True)
    nacp = (cdir / 'control.nacp').read_bytes()

    def text(off, n):
        return nacp[off:off + n].split(b'\0', 1)[0].decode('utf-8', 'replace')

    titles = {LANGS[i]: text(i * 0x300, 0x200) for i in range(16) if text(i * 0x300, 0x200)}
    facts = dict(control_nca=control['name'], control_title_id=control['title_id'],
                 nacp_sha256=hashlib.sha256(nacp).hexdigest(), titles=titles,
                 publisher=text(0x200, 0x100), display_version=text(0x3060, 0x10),
                 supported_language_flag=f'0x{struct.unpack_from("<I", nacp, 0x302C)[0]:08x}',
                 supported_languages=[LANGS[i] for i in range(16)
                                      if struct.unpack_from('<I', nacp, 0x302C)[0] >> i & 1],
                 startup_user_account=nacp[0x3025], user_save_size=struct.unpack_from('<Q', nacp, 0x3080)[0],
                 user_journal_size=struct.unpack_from('<Q', nacp, 0x3088)[0],
                 device_save_size=struct.unpack_from('<Q', nacp, 0x3090)[0],
                 files=sorted(p.name for p in cdir.iterdir()))
    (a.out / 'control.json').write_text(json.dumps(facts, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    print(json.dumps({k: v for k, v in facts.items() if k != 'titles'}, indent=2, ensure_ascii=False))
    print('titles:', ', '.join(f'{k}={v}' for k, v in titles.items()))


if __name__ == '__main__':
    main()
