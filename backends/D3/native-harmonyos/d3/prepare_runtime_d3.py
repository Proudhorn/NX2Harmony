#!/usr/bin/env python3
"""Generate <game-data>/runtime-tables.bin for Diablo III: Eternal Collection 2.7.7 (v1441792, SDK 8.2.0).
Two modules: main, sdk. Mark: 'd3144179' (first 8 bytes of TOTK_GAME_DIR 'd31441792').
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'oot' / 'd2r'))
from relr import decode_relr

MODULES = ['main', 'sdk']
TOTK_GAME_DIR = 'd31441792'
EXPECTED = ROOT.parent / 'assets' / 'expected-d3-v1441792.json'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--version', choices=(TOTK_GAME_DIR,), default=TOTK_GAME_DIR)
    parser.add_argument('--rewritten', required=True)
    parser.add_argument('--report', required=True)
    parser.add_argument('--out', required=True)
    parser.add_argument('--exefs', required=True)
    args = parser.parse_args()

    MARK = args.version.encode()[:8]
    assert MARK == b'd3144179'
    OUT = Path(args.out)
    OUT.mkdir(parents=True, exist_ok=True)
    REWRITTEN = Path(args.rewritten).resolve()
    REPORT = Path(args.report)
    EXEFS = Path(args.exefs)

    report = json.loads(REPORT.read_text(encoding='utf-8'))
    assert report['status'] == 'pass' and report['rom_version'] == 'v1441792'
    expected = json.loads(EXPECTED.read_text(encoding='utf-8'))
    assert expected['modules'] == MODULES and expected['version'] == 'v1441792'

    modules = []
    for name in MODULES:
        path = REWRITTEN / f'{name}.patched.bin'
        image = path.read_bytes()
        digest = hashlib.sha256(image).hexdigest()
        assert digest == report['module_file_sha256'][f'rewritten/{name}.patched.bin'], f'{name}: unverified rewrite'
        layout = {}
        for line in (REWRITTEN / f'{name}.fixups.tsv').read_text().splitlines():
            _, key, value = line.split()
            layout[key] = int(value, 0)
        mod0 = struct.unpack_from('<I', image, 4)[0]
        assert image[mod0:mod0 + 4] == b'MOD0'
        dyn = mod0 + struct.unpack_from('<i', image, mod0 + 4)[0]
        tags = {}
        for offset in range(dyn, dyn + 4096 * 16, 16):
            tag, value = struct.unpack_from('<qQ', image, offset)
            if tag == 0:
                break
            tags[tag] = value
        else:
            raise ValueError('Unterminated dynamic table')
        raw = (EXEFS / name).read_bytes()
        assert hashlib.sha256(raw).hexdigest() == expected['exefs_sha256'][name]
        _, _, symbol_offset, symbol_size = struct.unpack_from('<IIII', raw, 0x90)
        assert layout['RO_OFF'] + symbol_offset == tags[6] and symbol_size % 24 == 0
        nsym = symbol_size // 24
        if 4 in tags:
            assert struct.unpack_from('<I', image, tags[4] + 4)[0] == nsym
        symbols = []
        for i in range(nsym):
            no, info, other, section, value, size = struct.unpack_from('<IBBHQQ', image, tags[6] + 24 * i)
            end = image.index(0, tags[5] + no, tags[5] + tags[10])
            symbols.append(dict(name=image[tags[5] + no:end].decode(), value=value, size=size,
                                defined=bool(section), binding=info >> 4, type=info & 15, visibility=other & 3))
        relocs = [dict(where=where, kind=1027, symbol=0, addend=addend)
                  for where, addend in decode_relr(image, tags, layout['DATA_OFF'], layout['KEY_PAGE_OFF'])]
        relocated = {r['where'] for r in relocs}
        for address, size in [(tags.get(7, 0), tags.get(8, 0)), (tags.get(23, 0), tags.get(2, 0))]:
            if not size:
                continue
            assert size % 24 == 0
            for offset in range(address, address + size, 24):
                where, info, addend = struct.unpack_from('<QQq', image, offset)
                kind, si = info & 0xffffffff, info >> 32
                assert kind in [257, 1025, 1026, 1027] and si < nsym
                assert layout['DATA_OFF'] <= where <= layout['KEY_PAGE_OFF'] - 8
                assert where not in relocated
                relocated.add(where)
                relocs.append(dict(where=where, kind=kind, symbol=si, addend=addend))
        gates = []
        for line in (REWRITTEN / f'{name}.gates.tsv').read_text().splitlines():
            ret, kind, arg, original = line.split()
            assert kind in ['cntpct', 'cntvct', 'svc']
            gates.append(dict(ret=int(ret, 0), timer=kind != 'svc', arg=int(arg), original=int(original, 0)))
        gates.sort(key=lambda g: g['ret'])
        ctor_flag = 0
        dt_init_form = None
        if 12 in tags:
            for adrp_offset, flag_reg, load_offset in ((16, 19, 20), (16, 20, 24), (20, 19, 24), (20, 20, 28)):
                a_w, w = struct.unpack_from('<I', image, tags[12] + adrp_offset)[0], struct.unpack_from('<I', image, tags[12] + load_offset)[0]
                if a_w & 0x9f00001f == 0x90000000 | flag_reg and w & 0xffc003ff == 0xb9400008 | (flag_reg << 5):
                    imm = ((a_w >> 29) & 3) | (((a_w >> 5) & 0x7ffff) << 2)
                    imm = (imm ^ (1 << 20)) - (1 << 20)
                    ctor_flag = ((tags[12] + adrp_offset) & ~4095) + (imm << 12) + ((w >> 10) & 0xfff) * 4
                    dt_init_form = [adrp_offset, flag_reg, load_offset]
                    break
            assert dt_init_form is not None, f'{name}: unrecognized DT_INIT form at {tags[12]:#x}'
        modules.append(dict(name=name, sha256=digest, size=len(image), ctor_flag=ctor_flag, layout=layout, tags=tags,
                            symbols=symbols, relocs=relocs, gates=gates, dt_init_form=dt_init_form))

    main_m = modules[0]
    target = '_ZN2nn2os13GetSystemTickEv'
    slot = next((r['where'] for r in main_m['relocs'] if main_m['symbols'][r['symbol']]['name'] == target and r['kind'] == 1026), 0)
    plt_addr = 0
    if slot:
        image = (REWRITTEN / 'main.patched.bin').read_bytes()
        for address in range(max(0, main_m['layout']['TEXT_END'] - 0x20000), main_m['layout']['TEXT_END'] - 12, 4):
            a_w, b_w, c_w, d_w = struct.unpack_from('<IIII', image, address)
            if a_w & 0x9f00001f != 0x90000010 or b_w & 0xffc003ff != 0xf9400211 or d_w != 0xd61f0220:
                continue
            imm = ((a_w >> 29) & 3) | (((a_w >> 5) & 0x7ffff) << 2)
            imm = (imm ^ (1 << 20)) - (1 << 20)
            referenced = (address & ~4095) + (imm << 12) + ((b_w >> 10) & 0xfff) * 8
            if referenced == slot:
                plt_addr = address
                break

    HEADER, RECORD = 64, 208
    strings, arrays, records = bytearray(), bytearray(), []

    def place(blob):
        arrays.extend(bytes(-len(arrays) % 8))
        arrays.extend(blob)
        return HEADER + RECORD * len(modules) + len(arrays) - len(blob)

    for m in modules:
        names = []
        for s in m['symbols']:
            names.append(len(strings))
            strings.extend(s['name'].encode() + b'\0')
        symbols_b = b''.join(struct.pack('<QQIBBBB', s['value'], s['size'], n, int(s['defined']), s['binding'], s['type'], s['visibility'])
                             for s, n in zip(m['symbols'], names))
        relocs_b = b''.join(struct.pack('<QIIq', r['where'], r['kind'], r['symbol'], r['addend']) for r in m['relocs'])
        gates_b = b''.join(struct.pack('<QQII', g['ret'], g['original'], int(g['timer']), g['arg']) for g in m['gates'])
        l, t = m['layout'], m['tags']
        records.append(struct.pack('<16s72s13Q4I', m['name'].encode(), m['sha256'].encode(), m['size'], l['TEXT_END'], l['RO_OFF'],
                                   l['DATA_OFF'], l['PATCH_OFF'] % 2**64, l['KEY_PAGE_OFF'], t.get(12, 0), m['ctor_flag'], t.get(25, 0),
                                   t.get(27, 0), place(symbols_b), place(relocs_b), place(gates_b), len(m['symbols']), len(m['relocs']),
                                   len(m['gates']), 0))
    arrays.extend(bytes(-len(arrays) % 8))
    strings_offset = HEADER + RECORD * len(modules) + len(arrays)
    size = strings_offset + len(strings)
    assert len(modules) == 2
    header = struct.pack('<8s8sIIQQQQQ', b'TOTKTAB1', MARK, len(modules), 1, plt_addr, slot, strings_offset, len(strings), size)
    tables = OUT / 'runtime-tables.bin'
    tables.with_suffix('.partial').write_bytes(header + b''.join(records) + arrays + strings)
    tables.with_suffix('.partial').replace(tables)
    print(json.dumps(dict(version=args.version, mark=MARK.decode(), modules=[m['name'] for m in modules],
                          relocations=sum(len(m['relocs']) for m in modules),
                          symbols={m['name']: len(m['symbols']) for m in modules},
                          gates={m['name']: len(m['gates']) for m in modules},
                          dt_init_form={m['name']: m['dt_init_form'] for m in modules},
                          probe_plt=hex(plt_addr), probe_slot=hex(slot),
                          sha256=hashlib.sha256(tables.read_bytes()).hexdigest())))


if __name__ == '__main__':
    main()
