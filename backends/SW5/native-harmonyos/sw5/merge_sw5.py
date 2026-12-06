"""totk-android's scripts/extract_update_romfs.py for Samurai Warriors 5 (base card image + 1.03 update NSP).

The reference merges a base XCI/NSP with an update NSP, exactly this game's inputs, but accepts only Tears of the
Kingdom's Program NCAs. Only that choice is replaced: the base side takes the one Program NCA of 010089A0117D4000
without a BKTR section, the update side the one with it. Everything else (hactool's BKTR merge, the six IVFC levels,
the image SHA-256, the index) runs unchanged. Run from the reference's games/totk/scripts directory:
  python merge_sw5.py <base.xci> <update.nsp> --keys prod.keys --hactool hactool --output <romfs dir>
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path('.').resolve()))
import extract_update_romfs as m  # noqa: E402

TITLES = ('010089A0117D4000', '010089A0117D4800')


def bktr(h):
    return any(h[0x400 + i * 512 + 4] == 4 for i in range(4))


def program(records, update=False):
    picks = [(r, h) for r, h in records
             if r['content_type'] == 0 and r['title_id'] in TITLES and bktr(h) == update]
    m.require(len(picks) == 1, f'expected one {"update" if update else "base"} Program NCA, found {len(picks)}')
    print(f'{"update" if update else "base"} Program NCA {picks[0][0]["name"]} ({picks[0][0]["size"]} bytes)', flush=True)
    return picks[0]


m.program_nca = program
if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('base', type=Path)
    ap.add_argument('update', type=Path)
    ap.add_argument('--keys', required=True, type=Path)
    ap.add_argument('--hactool', required=True, type=Path)
    ap.add_argument('--output', required=True, type=Path)
    a = ap.parse_args()
    m.merge(a.base, a.update, a.keys, a.hactool, a.output)
