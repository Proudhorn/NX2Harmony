#!/bin/sh
# Samurai Warriors 5, the 1.03 update as it is usually stored (an NSZ) made the NSP inspect_sw5.py and merge_sw5.sh read:
# NSZ's hash-verified NCA conversion (nsz -D), as NativeGames-harmonyos v143/extract_v143.sh and merge_v143.sh do it for
# Tears of the Kingdom. The hand port ran the same nsz -D outside the scripts (assets/expected-sw5-v196608.json "note").
# Container: python:3.14 with /keys (the prod.keys folder, read-only), /in (the NSZ's folder, read-only), /work
# (prepared/sw5) and /venv (merge_sw5.sh's virtualenv volume: the same pinned packages, made here when this runs first).
#   sh decompress_sw5.sh <the .nsz file's name in /in>
#   -> /work/containers/<its stem>.nsp, the only .nsp there (merge_sw5.sh mounts that folder as /update and takes its first
#      *.nsp), and <stem>.nsp.done beside it: the source's name, size and time (SW5_UPDATE_ID gives another mark), written
#      last. A run whose mark is already there does nothing; any other run makes the folder anew.
# nsz -D reports an NCA whose hash does not match as [CORRUPTED] and still exits 0: that fails here. nsz 5.0.0 resolves
# the path it is given (links too) and takes a file only when its own name ends in a lower-case .nsz, skipping any other
# without an error: a lower-case one is read where it is, whatever else its name holds (the card's Japanese title,
# brackets, full-width digits); one named otherwise (.NSZ, .Nsz) is copied to /tmp/nx2h-in/<stem>.nsz in the container
# first (the update is about 0.3 GB).
# "nsz ready" is printed once the Python packages are there: a failure before it is the package index's or the file's
# (NX2Harmony tries PyPI's own index once more), one after it is the conversion's. Logs: /work/logs/decompress-update.log.
set -eu
NAME=${1:?usage: decompress_sw5.sh <the .nsz in /in>}
SRC0="/in/$NAME"
if [ ! -f "$SRC0" ]; then echo "no $NAME in /in" >&2; exit 1; fi
case "$NAME" in
  *.[nN][sS][zZ]) ;;
  *) echo "$NAME is not an .nsz" >&2; exit 1 ;;
esac
if [ ! -x /venv/bin/python ]; then
  python3 -m venv /venv
  /venv/bin/pip install -q cryptography==50.0.2 lz4==4.4.5 capstone==5.0.9 nsz==5.0.0   # merge_sw5.sh's line
fi
if [ ! -x /venv/bin/nsz ]; then /venv/bin/pip install -q nsz==5.0.0; fi
echo "nsz ready"
W=/work
mkdir -p "$W/logs"
STEM=${NAME%.*}
OUT="$W/containers"
NSP="$OUT/$STEM.nsp"
ID=${SW5_UPDATE_ID:-"$NAME $(stat -c '%s %Y' "$SRC0")"}
if [ -s "$NSP" ] && [ "$(cat "$NSP.done" 2>/dev/null || true)" = "$ID" ]; then
  echo "$(basename "$NSP") is there (made from this $NAME)"; exit 0
fi
PART="$W/containers.part"
COPY=/tmp/nx2h-in
rm -rf "$PART" "$COPY"
mkdir -p "$PART"
case "$NAME" in
  *.nsz) IN="$SRC0" ;;
  *) mkdir -p "$COPY"; IN="$COPY/$STEM.nsz"; cp "$SRC0" "$IN" ;;
esac
echo "decompressing $NAME (hash-verified NCA conversion)"
/venv/bin/nsz -D --keys /keys/prod.keys -o "$PART" "$IN" > "$W/logs/decompress-update.log" 2>&1 \
  || { tail -30 "$W/logs/decompress-update.log"; rm -rf "$PART" "$COPY"; exit 1; }
rm -rf "$COPY"
if grep -q 'CORRUPTED' "$W/logs/decompress-update.log"; then
  grep 'CORRUPTED' "$W/logs/decompress-update.log" | head -5 >&2
  echo "$NAME failed NSZ's NCA hash check: a damaged download or dump" >&2
  rm -rf "$PART"; exit 1
fi
if [ ! -s "$PART/$STEM.nsp" ]; then echo "nsz wrote no $STEM.nsp" >&2; ls -la "$PART" >&2; rm -rf "$PART"; exit 1; fi
printf '%s\n' "$ID" > "$PART/$STEM.nsp.done"
rm -rf "$OUT"
mv "$PART" "$OUT"
ls -l "$NSP"
