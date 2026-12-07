#!/usr/bin/env python3
"""Generate runtime-index.bin and game-data/romfs-config.txt for Diablo III 2.7.7."""
import hashlib
import json
import struct
from pathlib import Path

romfs = Path(__file__).resolve().parents[2] / "prepared/d3/romfs"
out = Path(__file__).resolve().parents[2] / "prepared/d3/game-data"
m = json.loads((romfs / 'index.json').read_text(encoding='utf-8'))
assert m['status'] == 'pass' and (romfs / 'romfs.bin').stat().st_size == m['romfs_size']
strings, rows = bytearray(), bytearray()
for item in sorted(m['files'], key=lambda i: i['path'].encode()):
    name = item['path'].encode() + b'\0'
    rows.extend(struct.pack('<QQII', item['offset'], item['size'], len(strings), len(name)))
    strings.extend(name)
index = struct.pack('<8sQQ', b'TOTKRFS1', len(m['files']), 24 + len(rows)) + rows + strings
(romfs / 'runtime-index.bin').write_bytes(index)
idx_sha = hashlib.sha256(index).hexdigest()
(out / 'romfs-config.txt').write_bytes(
    f'ROMFS_IMAGE_SIZE {m["romfs_size"]}\nROMFS_IMAGE_SHA256 {m["romfs_sha256"]}\nROMFS_INDEX_SHA256 {idx_sha}\n'.encode()
)
print(f'romfs-config.txt OK: files={len(m["files"])}, size={m["romfs_size"]:,}, idx_sha={idx_sha}')
