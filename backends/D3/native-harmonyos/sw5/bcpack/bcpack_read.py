"""bcpack_read.py -- an independent reader / validator of SW5BCPK1 packs (native-harmonyos/overlay/android/gfx/vk_bcpack.h),
standard library only.

It shares no code with the builder: the layout comes from bcpack_ref.py (HDR, ENT, the pure-Python XXH64,
canon / kind / out_bytes), and every rule vk_bcpack.h's bcpk_load enforces is checked again here, plus a few the phone
does not need (16-byte aligned payloads, no overlaps, canonical formats, kinds that match the phone's conversion).

    python -B bcpack_read.py PACK            validate and print a summary (JSON)
    python -B bcpack_read.py PACK --quick    skip the pure-Python index checksum (~20 MB/s)
"""
import bisect
import json
import os
import struct
import sys
from collections import Counter
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import bcpack_ref as ref  # noqa: E402

KIND_NAME = ['ETC2_RGB8', 'ETC2_RGBA8', 'R8', 'RG8', 'RGBA8', 'RGBA16F', 'E5B9G9R9']
BC_FMTS = list(range(0x41, 0x51))


class Pack:
    """the header fields, the index as a list of tuples (hash, w, h, fmt, kind, flags, off, size, raw), and problems"""

    def __init__(self, path, checksum=True):
        self.path = str(path)
        self.problems = []
        self.file_size = os.path.getsize(self.path)
        with open(self.path, 'rb') as f:
            hb = f.read(ref.HDR.size)
            if len(hb) < ref.HDR.size:
                raise ValueError(f'{path}: shorter than a header')
            (self.magic, self.version, self.config, self.count, self.index_off, self.data_off, self.hdr_file_size,
             self.index_xxh, self.tool, self.pad) = ref.HDR.unpack(hb)
            n = self.count * ref.ENT.size
            if self.index_off != ref.HDR.size or n > self.file_size:
                raise ValueError(f'{path}: index_off {self.index_off}, count {self.count}: not a readable pack')
            f.seek(self.index_off)
            self.index_bytes = f.read(n)
        self.entries = list(ref.ENT.iter_unpack(self.index_bytes))
        self.keys = [(e[0], e[1], e[2], e[3]) for e in self.entries]
        self._check(checksum)

    # -------------------------------------------------------------- the rules
    def _bad(self, msg):
        if len(self.problems) < 50:
            self.problems.append(msg)

    def _check(self, checksum):
        cfg = self.config
        if self.magic != b'SW5BCPK1':
            self._bad(f'magic {self.magic!r}')
        if self.version != 1:
            self._bad(f'version {self.version}')
        if cfg & 0xff != (ref.CFG_ETC | ref.CFG_E5):   # the phone: colour BC -> ETC2, BC6H_UFLOAT -> E5 (vk_fmt.c defaults on Maleoon)
            self._bad(f'config bits {cfg & 0xff:#x}: not ETC2 + E5 (the phone would refuse it)')
        if (cfg >> 16) & 0xff != 1:
            self._bad(f'hash algorithm {(cfg >> 16) & 0xff} (1 = xxh64-tree-64k)')
        if self.hdr_file_size != self.file_size:
            self._bad(f'header file_size {self.hdr_file_size} != {self.file_size} on disk')
        end_index = self.index_off + self.count * ref.ENT.size
        if self.data_off < end_index or self.data_off > self.file_size:
            self._bad(f'data_off {self.data_off} outside [{end_index}, {self.file_size}]')
        if self.data_off % 16:
            self._bad(f'data_off {self.data_off} not 16-aligned')
        if checksum:
            x = ref.xxh64(self.index_bytes)
            if x != self.index_xxh:
                self._bad(f'index checksum {x:#018x} != header {self.index_xxh:#018x}')
        prev = None
        spans = []
        for i, (hs, w, h, fmt, kind, flags, off, size, raw) in enumerate(self.entries):
            k = (hs, w, h, fmt)
            if prev is not None and not k > prev:
                self._bad(f'entry {i}: key not above the previous one (sorted, unique)')
            prev = k
            if fmt not in BC_FMTS or ref.canon(fmt) != fmt:
                self._bad(f'entry {i}: fmt {fmt:#x} not a canonical BC format')
                continue
            if not w or not h:
                self._bad(f'entry {i}: {w}x{h}')
            if kind != ref.kind(fmt, etc=True, e5=True):
                self._bad(f'entry {i}: kind {kind} for fmt {fmt:#x}, the phone makes {ref.kind(fmt)}')
            if flags or size != raw or not raw:
                self._bad(f'entry {i}: flags {flags}, size {size}, raw {raw}')
            if raw != ref.out_bytes(kind, w, h):
                self._bad(f'entry {i}: raw {raw} != out_bytes({kind}, {w}, {h}) = {ref.out_bytes(kind, w, h)}')
            if off < self.data_off or off > self.file_size or raw > self.file_size - off:
                self._bad(f'entry {i}: payload [{off}, +{raw}) outside the data region')
            if off % 16:
                self._bad(f'entry {i}: payload offset {off} not 16-aligned')
            spans.append((off, raw, i))
        spans.sort()
        for (o0, r0, i0), (o1, r1, i1) in zip(spans, spans[1:]):
            if o0 + r0 > o1:
                self._bad(f'entries {i0} and {i1}: payloads overlap')

    # -------------------------------------------------------------- use
    def find(self, hs, w, h, fmt):
        k = (hs, w, h, ref.canon(fmt))
        i = bisect.bisect_left(self.keys, k)
        return self.entries[i] if i < len(self.keys) and self.keys[i] == k else None

    def payload(self, e, f=None):
        own = f is None
        f = f or open(self.path, 'rb')
        try:
            f.seek(e[6])
            b = f.read(e[8])
        finally:
            if own:
                f.close()
        if len(b) != e[8]:
            raise ValueError('short payload read')
        return b

    def summary(self):
        by = Counter()
        by_bytes = Counter()
        for e in self.entries:
            by[f'{e[3]:#04x} {KIND_NAME[e[4]]}'] += 1
            by_bytes[f'{e[3]:#04x} {KIND_NAME[e[4]]}'] += e[8]
        return dict(path=self.path, magic=self.magic.decode('latin1'), version=self.version, config=f'{self.config:#x}',
                    etc=bool(self.config & ref.CFG_ETC), e5=bool(self.config & ref.CFG_E5), quality=(self.config >> 8) & 0xff,
                    hash_algo=(self.config >> 16) & 0xff, tool=self.tool, count=self.count, index_off=self.index_off,
                    data_off=self.data_off, file_size=self.file_size, index_xxh=f'{self.index_xxh:#018x}',
                    payload_bytes=sum(e[8] for e in self.entries),
                    by_fmt_kind={k: dict(entries=v, mib=round(by_bytes[k] / 1048576, 2)) for k, v in sorted(by.items())},
                    problems=self.problems, ok=not self.problems)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    p = Pack(sys.argv[1], checksum='--quick' not in sys.argv)
    print(json.dumps(p.summary(), indent=1))
    return 0 if not p.problems else 1


if __name__ == '__main__':
    sys.exit(main())
