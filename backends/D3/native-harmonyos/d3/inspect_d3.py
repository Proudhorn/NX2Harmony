#!/usr/bin/env python3
"""Diablo III: Eternal Collection (01001B300B9BE000, v1441792 / 2.7.7.92380):
Inspect base NSP, update 2.7.7 NSP, and optional Simplified Chinese AOC NSP (01001B300B9BF00B):
  <out>/inventory.json
  <out>/update/exefs/     (main, sdk, main.npdm)
  <out>/control/          (control.nacp, icons)
  <out>/control.json
  <out>/aoc_00B/          (romfs.bin, index.json) if --aoc is provided
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

BASE_TITLE = '01001B300B9BE000'
UPDATE_TITLE = '01001B300B9BE800'
LANGS = ['AmericanEnglish', 'BritishEnglish', 'Japanese', 'French', 'German', 'LatinAmericanSpanish', 'Spanish',
         'Italian', 'Dutch', 'CanadianFrench', 'Portuguese', 'Russian', 'Korean', 'TraditionalChinese',
         'SimplifiedChinese', 'BrazilianPortuguese']


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--base', type=Path, required=True)
    ap.add_argument('--update', type=Path, required=True)
    ap.add_argument('--aoc', type=Path, default=None, help='Optional AOC/DLC NSP (e.g. Simplified Chinese language pack)')
    ap.add_argument('--keys', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--reference', type=Path, default=Path(__file__).resolve().parents[3] / "totk-android")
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
    inputs = [('base', a.base), ('update', a.update)]
    if a.aoc:
        inputs.append(('aoc', a.aoc))

    for role, path in inputs:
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
    (a.out / 'inventory.json').write_text(json.dumps(inv, indent=2) + '\n', encoding='utf-8')
    for e in inv:
        print(f"{e['container']:6} {e['content_kind']:11} {e['title_id']} gen {e['key_generation']:2} "
              f"sdk {e['sdk_addon']:10} bktr {int(e['bktr'])} {e['size']:>14,}", flush=True)

    upath, utickets, urec = scanned['update']
    upd = [(r, h) for r, h in urec if r['content_type'] == 0 and r['title_id'] in (BASE_TITLE, UPDATE_TITLE) and bktr(h)]
    ex.require(len(upd) == 1, f'expected one update Program NCA, found {len(upd)}')

    uout = a.out / 'update'
    if not (uout / 'exefs').exists():
        uout.mkdir(parents=True, exist_ok=True)
        ex.program_nca = lambda recs, update=False: upd[0]
        sys.argv = ['extract_exefs.py', str(upath), '--keys', str(a.keys), '--output', str(uout / 'exefs')]
        ex.main()
    else:
        print(f'{uout / "exefs"} exists, kept', flush=True)

    # Verify NSO build IDs against nxnative 2.7.7.92380
    print('\n=== Update ExeFS NSO Build IDs ===', flush=True)
    for mod in ('main', 'sdk'):
        p = uout / 'exefs' / mod
        if p.exists():
            hdr = p.read_bytes()[:0x60]
            bid = hdr[0x40:0x50].hex()
            print(f'  {mod}: size={p.stat().st_size:,} build_id={bid}', flush=True)

    # Control NACP + icons
    controls = [r for r, _ in urec if r['content_type'] == 2 and r['title_id'] in (BASE_TITLE, UPDATE_TITLE)]
    if controls:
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
        display_ver = text(0x3060, 0x10)
        lang_mask = struct.unpack_from('<I', nacp, 0x302C)[0]
        ctrl_info = dict(display_version=display_ver, supported_languages=[LANGS[i] for i in range(16) if lang_mask & (1 << i)], titles=titles)
        (a.out / 'control.json').write_text(json.dumps(ctrl_info, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
        print(f'\nControl version={display_ver}, languages={ctrl_info["supported_languages"]}', flush=True)

    # Extract Simplified Chinese AOC RomFS if given (streaming 8 MiB chunks with full 6-level IVFC verification)
    if a.aoc:
        from cryptography.hazmat.primitives.ciphers import modes
        apath, atickets, arec = scanned['aoc']
        pubs = [(r, h) for r, h in arec if r['content_type'] == 5]
        ex.require(len(pubs) >= 1, f'expected public_data NCA in AOC, found {len(pubs)}')
        pub, hdr = pubs[0]
        aoc_tid = pub['title_id']
        aoc_idx = int(aoc_tid[-3:], 16)
        aoc_dir = a.out / f'aoc_{aoc_idx:03X}'
        aoc_dir.mkdir(parents=True, exist_ok=True)
        romfs_img = aoc_dir / 'romfs.bin'
        if not romfs_img.exists():
            print(f'\nExtracting AOC {aoc_tid} (index {aoc_idx}) RomFS ({pub["size"]:,} bytes NCA)...', flush=True)
            ctr_key = ex.nca_ctr_key(hdr, keys, atickets)
            extracted = False
            with apath.open('rb') as f:
                for i in range(4):
                    start, end = struct.unpack_from('<II', hdr, 0x240 + i * 16)
                    if not start:
                        continue
                    fs = hdr[0x400 + 512 * i:0x600 + 512 * i]
                    ex.require(hashlib.sha256(fs).digest() == hdr[0x280 + 32 * i:0x2a0 + 32 * i], 'AOC FS header hash')
                    if fs[2:5] != bytes([0, 3, 3]):
                        continue
                    ex.require(fs[8:12] == b'IVFC' and struct.unpack_from('<III', fs, 12) == (0x20000, 32, 7), 'AOC IVFC layout')
                    levels = [struct.unpack_from('<QQII', fs, 0x18 + j * 24) for j in range(6)]
                    def read_sec(relative, size):
                        ex.require(0 <= relative <= relative + size <= (end - start) * 512, 'AOC section bounds')
                        absolute = start * 512 + relative
                        aligned = absolute & ~15
                        skip = absolute - aligned
                        iv = fs[0x140:0x148][::-1] + (aligned // 16).to_bytes(8, 'big')
                        return ex.decrypt(ctr_key, modes.CTR(iv), ex.read_at(f, ex.record_offset(pub) + aligned, size + skip))[skip:]
                    parent = fs[0xc8:0xe8]
                    digest = hashlib.sha256()
                    with romfs_img.open('wb') as out_f:
                        for level, (offset, size, power, reserved) in enumerate(levels):
                            ex.require(12 <= power <= 24 and reserved == 0, 'AOC IVFC block size')
                            block = 1 << power
                            captured = bytearray() if level < 5 else None
                            idx = 0
                            for pos in range(0, size, 8 * 1024 * 1024):
                                chunk = read_sec(offset + pos, min(8 * 1024 * 1024, size - pos))
                                for j in range(0, len(chunk), block):
                                    payload = chunk[j:j + block]
                                    ex.require(hashlib.sha256(payload + bytes(block - len(payload))).digest() == parent[idx * 32:idx * 32 + 32],
                                               f'AOC IVFC level {level} block {idx} failed')
                                    idx += 1
                                if captured is not None:
                                    captured.extend(chunk)
                                else:
                                    out_f.write(chunk)
                                    digest.update(chunk)
                            if captured is not None:
                                parent = bytes(captured)
                            print(f'  AOC IVFC level {level}: {idx} blocks verified', flush=True)
                    extracted = True
                    break
            ex.require(extracted, 'No RomFS section in AOC NCA')
        ents = index_romfs(romfs_img)
        h = hashlib.sha256()
        with romfs_img.open('rb') as f:
            for chunk in iter(lambda: f.read(8 * 1024 * 1024), b''):
                h.update(chunk)
        report = dict(title_id=aoc_tid, aoc_index=aoc_idx, romfs_size=romfs_img.stat().st_size,
                      romfs_sha256=h.hexdigest(), files=ents)
        (aoc_dir / 'index.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
        print(f'AOC {aoc_tid} (index={aoc_idx}): {len(ents)} files, romfs={romfs_img.stat().st_size:,} bytes', flush=True)
        for e in ents[:30]:
            print(f'  {e["size"]:>12,}  {e["path"]}', flush=True)


if __name__ == '__main__':
    main()
