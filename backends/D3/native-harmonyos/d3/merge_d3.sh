#!/bin/sh
# Diablo III: Eternal Collection (01001B300B9BE000, update 2.7.7 / v1441792):
# Merge base NSP + update 2.7.7 NSP RomFS with pinned hactool (BKTR + all 6 IVFC levels verified).
# Mounts:
#   /android  totk-android (ro)
#   /keys     prod.keys folder (ro)
#   /in       prepared/d3/containers (ro, holds base + update NSPs)
#   /work     prepared/d3
#   /repo     D3 project (ro)
#   /venv     cached Docker volume for python packages
#   /nsp      cached Docker volume for fast local copy of large NSPs during hactool 4KiB reads
set -eu
W=/work
mkdir -p "$W/src" "$W/logs"
if [ ! -x /venv/bin/python ]; then
  python3 -m venv /venv
  /venv/bin/pip install -q cryptography==50.0.2 lz4==4.4.5 capstone==5.0.9
fi
if [ ! -x "$W/src/hactool/hactool" ]; then
  /venv/bin/python - <<'EOF'
import sys
from pathlib import Path
sys.path.insert(0, '/android')
import build_app as b
src = Path('/work/src/hactool')
b.git_fetch(*b.HACTOOL, src, Path('/work/logs/fetch-hactool.log'))
b.patch_hactool(src, Path('/work/logs'))
print('hactool source', b.HACTOOL[1][:12], 'patched', flush=True)
EOF
  cd "$W/src/hactool"
  [ -f config.mk ] || cp config.mk.template config.mk
  make -j"$(nproc)" CC=gcc > "$W/logs/hactool-build.log" 2>&1 || { tail -20 "$W/logs/hactool-build.log"; exit 1; }
  echo "hactool built"
fi
BASE=$(ls /in/*01001B300B9BE000*.nsp | head -1)
UPD=$(ls /in/*01001B300B9BE800*.nsp | head -1)
echo "BASE=$BASE"
echo "UPD=$UPD"
LBASE="/nsp/base.nsp"
LUPD="/nsp/update.nsp"
if [ "$(stat -c %s "$LBASE" 2>/dev/null || echo 0)" != "$(stat -c %s "$BASE")" ]; then
  echo "copying base NSP into Docker volume for fast hactool I/O..."
  dd if="$BASE" of="$LBASE" bs=16M status=none
fi
if [ "$(stat -c %s "$LUPD" 2>/dev/null || echo 0)" != "$(stat -c %s "$UPD")" ]; then
  echo "copying update NSP into Docker volume..."
  dd if="$UPD" of="$LUPD" bs=16M status=none
fi
if [ ! -s "$W/romfs/romfs.bin" ]; then
  rm -rf "$W/romfs"
  cd /android/games/totk/scripts
  echo "running BKTR merge_d3.py (base + 2.7.7 update)..."
  /venv/bin/python /repo/native-harmonyos/d3/merge_d3.py "$LBASE" "$LUPD" --keys /keys/prod.keys \
    --hactool "$W/src/hactool/hactool" --output "$W/romfs" > "$W/logs/update-romfs.log" 2>&1 \
    || { tail -40 "$W/logs/update-romfs.log"; exit 1; }
fi
/venv/bin/python - <<'EOF'
import json
from pathlib import Path
r = json.loads(Path('/work/romfs/index.json').read_text())
print(f"MERGED ROMFS OK: {len(r['files'])} files, size={r['romfs_size']:,} bytes, sha256={r['romfs_sha256']}")
for e in r['files'][:45]:
    print(f"  {e['size']:>12,}  {e['path']}")
EOF
rm -f "$LBASE" "$LUPD"
