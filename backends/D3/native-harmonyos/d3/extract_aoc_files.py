#!/usr/bin/env python3
"""Unpack the 14 verified Simplified Chinese ztCN_*.cpk files from prepared/d3/aoc_00B/romfs.bin
into prepared/d3/aoc_00B/files/ for direct read-only AOC mounting (M_AOC) on HarmonyOS.
"""
import json
from pathlib import Path

base = Path(__file__).resolve().parents[2] / "prepared/d3/aoc_00B"
idx = json.loads((base / 'index.json').read_text(encoding='utf-8'))
out = base / 'files'
out.mkdir(exist_ok=True)
with (base / 'romfs.bin').open('rb') as f:
    for e in idx['files']:
        dst = out / e['path']
        if dst.exists() and dst.stat().st_size == e['size']:
            print(f'kept {e["path"]} ({e["size"]:,} bytes)', flush=True)
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        f.seek(e['offset'])
        rem = e['size']
        with dst.open('wb') as wf:
            while rem > 0:
                chunk = f.read(min(8 * 1024 * 1024, rem))
                if not chunk:
                    break
                wf.write(chunk)
                rem -= len(chunk)
        print(f'extracted {e["path"]} ({e["size"]:,} bytes)', flush=True)
print('ALL SIMPLIFIED CHINESE CPKs READY in', out)
