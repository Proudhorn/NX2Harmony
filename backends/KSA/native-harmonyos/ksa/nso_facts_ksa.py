#!/usr/bin/env python3
"""Facts about an extracted ExeFS that decide how the port is built, written without game content (only names,
sizes, hashes, build IDs, counts and offsets):

  - each NSO: build ID, segment sizes, compression, SHA-256 of the file and of each decompressed segment
  - NintendoSDK / middleware version strings found in the modules (module names such as "SDK MW+Vendor+Name")
  - instruction counts the rewriter cares about: mrs xN, tpidrro_el0 / tpidr_el0, PAC instructions
  - main.npdm: address space type, main thread priority / core / stack, system resource size, the services the
    program may open (SAC) and the kernel capabilities' memory map count

usage: python nso_facts_ksa.py <exefs dir> [--json out.json]
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import lz4.block


def nso(path):
    data = path.read_bytes()
    if data[:4] != b'NSO0':
        return None
    flags = struct.unpack_from('<I', data, 0xC)[0]
    segs = []
    out = {}
    for i, name in enumerate(('text', 'rodata', 'data')):
        foff, moff, dsize = struct.unpack_from('<III', data, 0x10 + i * 0x10)
        csize = struct.unpack_from('<I', data, 0x60 + i * 4)[0]
        raw = data[foff:foff + (csize if flags & (1 << i) else dsize)]
        seg = lz4.block.decompress(raw, uncompressed_size=dsize) if flags & (1 << i) else raw
        segs.append(dict(name=name, mem_offset=moff, size=dsize, compressed=bool(flags & (1 << i)),
                         sha256=hashlib.sha256(seg).hexdigest()))
        out[name] = seg
    bss = struct.unpack_from('<I', data, 0x3C)[0]
    build_id = data[0x40:0x60].hex()
    text = out['text']
    words = struct.unpack(f'<{len(text) // 4}I', text[:len(text) // 4 * 4])
    tpidrro = sum(1 for w in words if (w & 0xFFFFFFE0) == 0xD53BD060)
    tpidr = sum(1 for w in words if (w & 0xFFFFFFE0) == 0xD53BD040)
    # PAC: paciasp/autiasp/pacibsp/autibsp hint forms and the register forms (pacia/autia/... with Rn) and retaa/retab
    pac_hint = sum(1 for w in words if w in (0xD503233F, 0xD50323BF, 0xD503237F, 0xD50323FF))
    pac_reg = sum(1 for w in words if (w & 0xFFFFC000) == 0xDAC10000)
    ret_pac = sum(1 for w in words if w in (0xD65F0BFF, 0xD65F0FFF))
    strings = sorted(set(s.decode() for s in re.findall(rb'SDK MW\+[ -~]{3,80}', out['rodata'])))
    return dict(file_size=len(data), file_sha256=hashlib.sha256(data).hexdigest(), build_id=build_id,
                bss=bss, segments=segs, mrs_tpidrro_el0=tpidrro, mrs_msr_tpidr_el0=tpidr,
                pac_hint=pac_hint, pac_register=pac_reg, ret_pac=ret_pac, sdk_module_strings=strings)


def npdm(path):
    d = path.read_bytes()
    assert d[:4] == b'META'
    flags = d[0xC]
    aci_off, aci_size, acid_off, acid_size = struct.unpack_from('<IIII', d, 0x70)
    a = d[aci_off:aci_off + aci_size]
    assert a[:4] == b'ACI0'
    program_id = struct.unpack_from('<Q', a, 0x10)[0]
    fah_off, fah_size, sac_off, sac_size, kc_off, kc_size = struct.unpack_from('<IIIIII', a, 0x20)
    sac = a[sac_off:sac_off + sac_size]
    services, i = [], 0
    while i < len(sac):
        ctl = sac[i]
        n = (ctl & 7) + 1
        services.append(('server:' if ctl & 0x80 else '') + sac[i + 1:i + 1 + n].decode('ascii', 'replace'))
        i += 1 + n
    kc = a[kc_off:kc_off + kc_size]
    caps = struct.unpack(f'<{len(kc) // 4}I', kc)
    kinds = {}
    for c in caps:
        low = (~c & (c + 1)).bit_length() - 1 if c != 0xFFFFFFFF else 32
        kinds[low] = kinds.get(low, 0) + 1
    names = {3: 'core/priority', 4: 'syscalls', 6: 'map_range', 7: 'map_page', 10: 'irq', 13: 'program_type',
             14: 'kernel_version', 15: 'handle_table', 16: 'debug_flags'}
    return dict(name=d[0x20:0x30].split(b'\0')[0].decode(), flags=f'0x{flags:02x}', is_64bit=bool(flags & 1),
                address_space_type=(flags >> 1) & 7,
                address_space={0: '32-bit', 1: '64-bit old (36-bit)', 2: '32-bit without reserved', 3: '39-bit'}
                .get((flags >> 1) & 7, '?'),
                main_thread_priority=d[0xE], main_thread_core=d[0xF],
                system_resource_size=struct.unpack_from('<I', d, 0x14)[0],
                version=struct.unpack_from('<I', d, 0x18)[0],
                main_thread_stack_size=struct.unpack_from('<I', d, 0x1C)[0],
                program_id=f'{program_id:016X}', services=services,
                kernel_capabilities={names.get(k, str(k)): v for k, v in sorted(kinds.items())})


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('exefs', type=Path)
    ap.add_argument('--json', type=Path)
    a = ap.parse_args()
    facts = {}
    for p in sorted(a.exefs.iterdir()):
        if p.name == 'main.npdm':
            facts[p.name] = npdm(p)
        elif p.is_file():
            facts[p.name] = nso(p) or dict(file_size=p.stat().st_size, note='not an NSO')
    if a.json:
        a.json.write_text(json.dumps(facts, indent=2) + '\n')
    for name, f in facts.items():
        if name == 'main.npdm':
            print(f"main.npdm: {f['name']} {f['address_space']} prio {f['main_thread_priority']} core "
                  f"{f['main_thread_core']} stack 0x{f['main_thread_stack_size']:x} sysres 0x{f['system_resource_size']:x}")
            print('  services:', ' '.join(f['services']))
            print('  kernel caps:', f['kernel_capabilities'])
        elif 'build_id' in f:
            print(f"{name}: build {f['build_id'][:32]} size {f['file_size']:,} text {f['segments'][0]['size']:,} "
                  f"tpidrro {f['mrs_tpidrro_el0']} tpidr {f['mrs_msr_tpidr_el0']} pac {f['pac_hint']}/"
                  f"{f['pac_register']}/{f['ret_pac']}")
            for s in f['sdk_module_strings']:
                print('   ', s)


if __name__ == '__main__':
    main()
