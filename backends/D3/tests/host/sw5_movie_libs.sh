#!/bin/sh
# The host (x86-64 Linux) libraries of Samurai Warriors 5's movie test (tests/host/run_sw5_movie.py; docs/DESIGN-SW5.md
# section 10 P2): libvpx v1.15.0, the release build_vpx_ohos.sh builds for the phone, here with its VP9 encoder as well
# (the test clips are made with it) and in plain C (--target=generic-gnu: the image has no yasm / nasm; VP9 decoding is
# bit-exact whatever the SIMD), and libogg 1.3.6 + libvorbis 1.3.7 (the encoder behind oggenc, and libvorbis' decoder as
# the test's reference). Run in nativegames-tools:1; nothing is downloaded: the three source archives are given.
#   sh sw5_movie_libs.sh <src folder> <out folder>
#     <src>/libvpx-v1.15.0.tar     git -C <a libvpx clone> -c core.autocrlf=false archive --format=tar --prefix=libvpx/ v1.15.0
#                                   (v1.15.0 = 9f9b7e9ba2eb9d01640a9e69a3d655866265cf7f)
#     <src>/libogg-1.3.6.tar.xz    the release archive (SHA-512 as VLC's contrib/src/ogg/SHA512SUMS lists it)
#     <src>/libvorbis-1.3.7.tar.xz the release archive (SHA-512 as VLC's contrib/src/vorbis/SHA512SUMS lists it)
#   -> <out>/include, <out>/lib/{libvpx,libogg,libvorbis,libvorbisenc}.a and <out>/STAMP (the archives' hashes)
# Jobs: native-harmonyos/loadsched.py (what the machine has free now), at most half the processors.
set -eu
SRC=$1
OUT=$2
HERE=$(cd "$(dirname "$0")" && pwd)
LOADSCHED=$HERE/../../native-harmonyos/loadsched.py
JOBS=$(python3 "$LOADSCHED" --jobs 2>/dev/null || echo 4)
HALF=$(( $(nproc) / 2 )); [ "$HALF" -lt 1 ] && HALF=1
[ "$JOBS" -gt "$HALF" ] && JOBS=$HALF

check() {   # file, algorithm, expected digest
  got=$("$2sum" "$1" | cut -d' ' -f1)
  if [ "$got" != "$3" ]; then echo "sw5_movie_libs.sh: $1: $2 $got, expected $3" >&2; exit 1; fi
}
check "$SRC/libogg-1.3.6.tar.xz" sha512 2168548e57e23fadca4aa66351214b23d699bc3aa47f5d065f8b583a3fe85c99333014a6aa38e4021b0e3750115b88258a6c00cac1e1496cdee5f12cdc633814
check "$SRC/libvorbis-1.3.7.tar.xz" sha512 bbf5f11f623d959b3ba98d6b52806521b0b918b59b867f0658c153ea1013293364eead4987e9e71f8798021379310860a2e548fcf89d10caf23d45e41aba45cd
check "$SRC/libvpx-v1.15.0.tar" sha256 7b47c4bb47a31b4406e9c49541ab4783c4a8f5431d2786f2120b78f2b960d1d2
STAMP="libvpx-v1.15.0 libogg-1.3.6 libvorbis-1.3.7 generic-gnu vp9-enc-dec"
if [ -f "$OUT/STAMP" ] && [ "$(cat "$OUT/STAMP")" = "$STAMP" ] && [ -f "$OUT/lib/libvpx.a" ] && [ -f "$OUT/lib/libvorbisenc.a" ]; then
  echo "sw5_movie_libs.sh: $OUT is up to date"; exit 0
fi

W=$(mktemp -d /tmp/sw5libs.XXXXXX)
trap 'rm -rf "$W"' EXIT
rm -rf "$OUT"; mkdir -p "$OUT"
tar -C "$W" -xf "$SRC/libvpx-v1.15.0.tar"
tar -C "$W" -xJf "$SRC/libogg-1.3.6.tar.xz"
tar -C "$W" -xJf "$SRC/libvorbis-1.3.7.tar.xz"

mkdir -p "$W/vpx-build" && cd "$W/vpx-build"
"$W/libvpx/configure" --target=generic-gnu --prefix="$OUT" --enable-static --disable-shared --enable-pic \
  --disable-examples --disable-tools --disable-docs --disable-unit-tests --disable-vp8 --enable-vp9 \
  --disable-webm-io --disable-libyuv >/dev/null
nice -n 10 make -j"$JOBS" >/dev/null
make install >/dev/null

cd "$W/libogg-1.3.6"
./configure --prefix="$OUT" --disable-shared --enable-static --with-pic >/dev/null
nice -n 10 make -j"$JOBS" >/dev/null && make install >/dev/null
cd "$W/libvorbis-1.3.7"
./configure --prefix="$OUT" --disable-shared --enable-static --with-pic --with-ogg="$OUT" --disable-docs --disable-examples \
  --disable-oggtest >/dev/null
nice -n 10 make -j"$JOBS" >/dev/null && make install >/dev/null

echo "$STAMP" > "$OUT/STAMP"
ls -l "$OUT/lib/"*.a
echo "sw5_movie_libs.sh: built into $OUT ($JOBS jobs)"
