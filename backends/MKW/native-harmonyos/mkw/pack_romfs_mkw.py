#!/usr/bin/env python3
"""Pack Mario Kart World 1.8.0's RomFS (the console dump's romfs/ folder, D5, or the NUP's update part as
tools/nup_extract.py unpacks it, prepared/nup/0400C3F00006E000-v917504-update) into the single image the runtime's
RomFS backend reads (runtime/romfs.c through game-data/romfs-config.txt and runtime-index.bin), the same output as
oot/pack_romfs_za.py:

  romfs.bin    every file's bytes, 16-byte aligned, in path order (by the path's UTF-8 bytes, as romfs.c compares)
  index.json   {"status":"pass","romfs_size","romfs_sha256","files":[{"path","offset","size"}...]} as game_data_ohos.py reads it

The dump has no digest record, so every file is checked against the SHA-256 the player's NUP package records for it
(read from the NUP's table of contents only; nothing is unpacked). The file set must be exactly the NUP's RomFS: a
file the NUP does not list (the dump's FTP ".listing" files) is skipped and counted, a NUP file missing from the dump
stops the run. The NUP's unpacked part (NX2Harmony's builds: no console dump) is the same file set, checked the same
way; from either folder romfs.bin is the same, byte for byte (only index.json's "integrity" note names the source).
Game material: the output stays under prepared/, never committed or published.

usage: python pack_romfs_mkw.py <dump folder or unpacked NUP part, with romfs/> <the NUP> <out folder>
"""
import hashlib
import json
import os
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / 'tools'))
from nup_extract import Nup  # noqa: E402

ALIGN = 16
CHUNK = 8 << 20


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    dump, nup_path, out = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    src = dump / 'romfs'
    n = Nup(nup_path)
    parts = [p for p in n.parts if p['type'] == 'update']
    if len(parts) != 1:
        sys.exit(f'{nup_path}: expected one update part, found {[n.part_dir(p) for p in n.parts]}')
    want = {rel[len('romfs/'):]: r['sha256'] for rel, r in n.part_files(parts[0]) if rel.startswith('romfs/')}
    print(f'{n.part_dir(parts[0])}: {len(want)} RomFS files in the package', flush=True)

    found, skipped = {}, []
    for p in src.rglob('*'):
        if p.is_file():
            rel = p.relative_to(src).as_posix()
            (found.__setitem__(rel, p) if rel in want else skipped.append(rel))
    missing = sorted(set(want) - set(found))
    if missing:
        sys.exit(f'{len(missing)} package files missing from the dump, first: {missing[:5]}')
    if any(not s.endswith('.listing') for s in skipped):
        sys.exit(f'files in the dump the package does not list: {[s for s in skipped if not s.endswith(".listing")][:5]}')
    print(f'dump: {len(found)} files match the package list; {len(skipped)} FTP .listing files skipped', flush=True)

    out.mkdir(parents=True, exist_ok=True)
    order = sorted(found, key=lambda r: r.encode('utf-8'))
    image, tmp = out / 'romfs.bin', out / 'romfs.partial'
    whole = hashlib.sha256()
    rows, offset, t0, last = [], 0, time.monotonic(), 0.0
    with open(tmp, 'wb') as w:
        for i, rel in enumerate(order, 1):
            pad = -offset % ALIGN
            if pad:
                w.write(bytes(pad)); whole.update(bytes(pad)); offset += pad
            h, size = hashlib.sha256(), 0
            with open(found[rel], 'rb') as r:
                for b in iter(lambda: r.read(CHUNK), b''):
                    w.write(b); whole.update(b); h.update(b); size += len(b)
            if h.hexdigest() != want[rel]:
                sys.exit(f'{rel}: differs from the package record')
            rows.append(dict(path=rel, offset=offset, size=size))
            offset += size
            now = time.monotonic()
            if now - last > 10 or i == len(order):
                last = now
                print(f'[{i}/{len(order)}] {offset / 2**30:.2f} GiB, {offset / 2**20 / max(now - t0, 1e-3):.0f} MiB/s', flush=True)
    os.replace(tmp, image)
    for stale in ('runtime-index.bin',):   # game_data_ohos.py writes it again from this index
        if (out / stale).exists():
            (out / stale).unlink()
    unpacked = (dump / '.part.json').is_file()   # tools/nup_extract.py's part folder, not a console dump
    manifest = dict(status='pass', romfs_size=offset, romfs_sha256=whole.hexdigest(), files=rows,
                    integrity=('files unpacked from the NUP' if unpacked else 'files from the console dump')
                    + ', each SHA-256 checked against the NUP package record')
    (out / 'index.json').write_text(json.dumps(manifest, indent=1) + '\n')
    print(json.dumps(dict(files=len(rows), romfs_size=offset, romfs_sha256=manifest['romfs_sha256'],
                          seconds=round(time.monotonic() - t0))), flush=True)


if __name__ == '__main__':
    main()
