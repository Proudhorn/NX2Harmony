#!/usr/bin/env python3
"""Inspect Diablo III 2.7.7 (v1441792) NSO modules (main, sdk):
segment sizes, build IDs, SHA-256, and key Horizon SDK imports/exports.
"""
import hashlib
import json
import struct
import lz4.block
from pathlib import Path


def parse_nso(path: Path):
    raw = path.read_bytes()
    assert raw[:4] == b'NSO0'
    flags = struct.unpack_from('<I', raw, 0xc)[0]
    bid = raw[0x40:0x50].hex()
    segs = []
    for i in range(3):
        foff, moff, dsz = struct.unpack_from('<III', raw, 0x10 + i * 16)
        csz = struct.unpack_from('<I', raw, 0x60 + i * 4)[0]
        data = raw[foff:foff + csz]
        if flags & (1 << i):
            data = lz4.block.decompress(data, uncompressed_size=dsz)
        segs.append((moff, data))
    bss = struct.unpack_from('<I', raw, 0x3c)[0]
    total = segs[2][0] + len(segs[2][1]) + bss
    img = bytearray(max(m + len(d) for m, d in segs))
    for m, d in segs:
        img[m:m + len(d)] = d
    mod_off = struct.unpack_from('<I', img, 4)[0]
    assert img[mod_off:mod_off + 4] == b'MOD0'
    dyn_off = mod_off + struct.unpack_from('<i', img, mod_off + 4)[0]
    strtab = symtab = strsz = syment = None
    pos = dyn_off
    while True:
        tag, val = struct.unpack_from('<qQ', img, pos)
        pos += 16
        if tag == 0:
            break
        if tag == 5:
            strtab = val
        elif tag == 6:
            symtab = val
        elif tag == 10:
            strsz = val
        elif tag == 11:
            syment = val
    imports, exports = [], []
    p = symtab
    while p < strtab:
        st_name, st_info, st_other, st_shndx, st_val, st_size = struct.unpack_from('<IBBHQQ', img, p)
        p += syment or 24
        if st_name == 0 or st_name >= strsz:
            continue
        end = img.find(b'\x00', strtab + st_name)
        name = img[strtab + st_name:end].decode('utf-8', 'replace')
        if st_shndx == 0:
            imports.append(name)
        else:
            exports.append(name)
    info = dict(
        sha256=hashlib.sha256(raw).hexdigest(),
        build_id=bid,
        flags=flags,
        text=len(segs[0][1]),
        rodata=len(segs[1][1]),
        data=len(segs[2][1]),
        bss=bss,
        size=total,
    )
    return info, imports, exports


def main():
    exefs = Path(__file__).resolve().parents[2] / "prepared/d3/update/exefs"
    m_info, main_imp, main_exp = parse_nso(exefs / 'main')
    s_info, sdk_imp, sdk_exp = parse_nso(exefs / 'sdk')
    print('=== NSO Layout ===')
    print('main:', json.dumps(m_info))
    print('sdk: ', json.dumps(s_info))
    print(f'main: {len(main_imp)} imports, {len(main_exp)} exports')
    print(f'sdk:  {len(sdk_imp)} imports, {len(sdk_exp)} exports')

    print('\n=== nn::init::Start in sdk exports ===')
    for s in sdk_exp:
        if 'init5Start' in s:
            print(' ', s)

    for kw in ['aoc', 'AddOnContent', 'SharedFont', '2pl', 'swkbd', 'DesiredLanguage', 'LanguageCode',
               'movie', 'AudioOut', 'AudioRenderer', 'AllocateAddressRegion', 'SetHeapSize', 'nvnBootstrap',
               '2oe', 'account', 'codec', 'ngc', 'socket', 'nifm', 'bcat', 'friend', 'ldn']:
        hits = [s for s in main_imp if kw in s]
        if hits:
            print(f"\n=== main imports matching '{kw}' ({len(hits)}) ===")
            for s in hits[:20]:
                print(' ', s)


if __name__ == '__main__':
    main()
