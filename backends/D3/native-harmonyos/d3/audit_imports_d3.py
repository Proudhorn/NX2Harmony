#!/usr/bin/env python3
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import nso_facts_d3 as nf

exefs = Path(__file__).resolve().parents[2] / "prepared/d3/update/exefs"
_, main_imp, _ = nf.parse_nso(exefs / 'main')
_, _, sdk_exp = nf.parse_nso(exefs / 'sdk')
sdk_set = set(sdk_exp)

hle_syms = set()
for base in [Path(__file__).resolve().parents[2] / "native-harmonyos/overlay/runtime",
             Path(__file__).resolve().parents[3] / "totk-android/games/totk/runtime"]:
    for p in base.glob('*.c'):
        txt = p.read_text(encoding='utf-8', errors='replace')
        for m in re.findall(r'"(_Z[A-Za-z0-9_]+|nn[A-Za-z0-9_]+|nvn[A-Za-z0-9_]+)"', txt):
            hle_syms.add(m)

nn_imp = [s for s in main_imp if s.startswith('_ZN2nn') or s.startswith('_ZNK2nn') or s.startswith('nn')]
covered = [s for s in nn_imp if s in hle_syms]
sdk_only = [s for s in nn_imp if s not in hle_syms and s in sdk_set]
missing = [s for s in main_imp if s not in hle_syms and s not in sdk_set]
print(f'Total main imports: {len(main_imp)}')
print(f'nn:: imports: {len(nn_imp)} | HLE-mentioned: {len(covered)} | SDK-only: {len(sdk_only)} | Missing everywhere: {len(missing)}')
if missing:
    print('\n=== Missing everywhere ===')
    for s in missing:
        print(' ', s)
print('\n=== SDK-only nn:: imports (excluding os/util/diag/init/mem/crypto) ===')
by_ns = {}
for s in sdk_only:
    m = re.match(r'_ZN[K]?2nn(\d+[a-zA-Z0-9_]+)', s)
    ns = m.group(1) if m else s[:16]
    by_ns.setdefault(ns, []).append(s)
for ns, items in sorted(by_ns.items()):
    if ns in {'2os', '4util', '4diag', '4init', '3mem', '6crypto'}:
        continue
    print(f'  [{ns}] ({len(items)}):')
    for it in items:
        print('    ', it)
