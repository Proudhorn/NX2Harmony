"""totk-android's scripts/extract_update_romfs.py for Diablo III: Eternal Collection (base NSP + 2.7.7 update NSP).

Usage (from totk-android/games/totk/scripts):
  python merge_d3.py <base.nsp> <update.nsp> --keys prod.keys --hactool hactool --output <romfs dir>
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path('.').resolve()))
import extract_update_romfs as m  # noqa: E402

TITLES = ('01001B300B9BE000', '01001B300B9BE800')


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
