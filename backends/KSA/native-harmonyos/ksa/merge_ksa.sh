#!/bin/sh
# Kirby Star Allies, data step: the card's base RomFS merged with its 4.0.0 update's BKTR patch by the pinned hactool
# (the reference's patched build, as NativeGames-harmonyos v143/merge_v143.sh builds it), every IVFC level verified.
# The first run records the image's size and SHA-256 in /repo/assets/expected-ksa-v327680.json; later runs
# must match it.
# Container: python:3.14 with /android (totk-android, read-only), /keys (prod.keys folder, read-only), /base (the XCI's
# folder, read-only), /work (prepared/ksa), /venv (cached virtualenv), /xci (a Docker volume: hactool reads the base in
# 4 KiB pieces, slow through a Windows bind mount, so the XCI is copied into the volume in 16 MiB blocks first and the
# copy removed after a verified merge), /repo (the project).
set -eu
W=/work
mkdir -p "$W/src" "$W/logs"
if [ ! -x /venv/bin/python ]; then
  python3 -m venv /venv
  /venv/bin/pip install -q cryptography==50.0.2 lz4==4.4.5 capstone==5.0.9 nsz==5.0.0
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
print('hactool source', b.HACTOOL[1][:12], 'patched')
EOF
  cd "$W/src/hactool"
  [ -f config.mk ] || cp config.mk.template config.mk
  make -j"$(nproc)" CC=gcc > "$W/logs/hactool-build.log" 2>&1 || { tail -20 "$W/logs/hactool-build.log"; exit 1; }
fi
BASE=$(ls /base/*.xci | head -1)
LOCAL="/xci/game.xci"
if [ "$(stat -c %s "$LOCAL" 2>/dev/null || echo 0)" != "$(stat -c %s "$BASE")" ]; then
  echo "copying the XCI into the volume"; dd if="$BASE" of="$LOCAL" bs=16M status=none
fi
if [ ! -s "$W/romfs/romfs.bin" ]; then
  rm -rf "$W/romfs"
  cd /android/games/totk/scripts
  /venv/bin/python /repo/native-harmonyos/ksa/merge_xci_ksa.py "$LOCAL" --keys /keys/prod.keys \
    --hactool "$W/src/hactool/hactool" --output "$W/romfs" > "$W/logs/update-romfs.log" 2>&1 \
    || { tail -30 "$W/logs/update-romfs.log"; exit 1; }
fi
/venv/bin/python - <<'EOF'
import json
from pathlib import Path
exp = Path('/repo/assets/expected-ksa-v327680.json')
r = json.loads(Path('/work/romfs/index.json').read_text())
got = {'romfs_size': r['romfs_size'], 'romfs_sha256': r['romfs_sha256'], 'files': len(r['files'])}
if exp.exists():
    want = json.loads(exp.read_text())['romfs']
    ok = all(want[k] == got[k] for k in got)
    print('merged RomFS', got, 'matches the recorded 4.0.0 image' if ok else f'DIFFERS from the recorded {want}')
    raise SystemExit(0 if ok else 1)
exp.write_text(json.dumps({'title': '01007E3006DDA000', 'version': 'v327680 (4.0.0)', 'romfs': got,
                           'note': 'recorded by merge_ksa.sh from a verified BKTR merge (all six IVFC levels)'},
                          indent=2) + '\n')
print('merged RomFS', got, 'recorded in', exp.name)
EOF
rm -f /xci/game.xci
