#!/bin/sh
# build_libbcx.sh -- the encoders of the SW5 offline BC pack, built from this tree's own sources inside nativegames-tools:1
# (Debian clang 19.1.7). bcpack.py runs it (`bcpack.py lib`, or `build` when the sources changed); by hand:
#   docker run --rm -v <repo>:/sw5:ro -v <totk-android>/games/totk:/up:ro -v <out>:/out nativegames-tools:1 \
#     sh -c "tr -d '\r' < /sw5/native-harmonyos/sw5/bcpack/build_libbcx.sh | sh"
# Inputs (read only):
#   /sw5  this repository: native-harmonyos/third_party/etcpak (+ etcpak-full-search.patch, applied to a copy here),
#         native-harmonyos/ohos/etc_encode.cpp, native-harmonyos/overlay/android/gfx/vk_bcpack.h (#included as is),
#         native-harmonyos/sw5/bcpack/src (phone_glue.c, bcx.c, bcx_lib.c, bcx_best.c, libbcx.map)
#   /up   games/totk of the Android port checkout (TOTK_UPSTREAM, pinned by native-harmonyos/UPSTREAM_PIN) or of a phone
#         build's staged tree: third_party/d2r_gfx/gfx/tex/nvn_bcdec.{c,h}, third_party/d2r_gfx/third_party/bcdec/bcdec.h,
#         third_party/d2r_gfx/gfx/nvn/nvn_hmap.h; a file of native-harmonyos/overlay/ of the same name wins, as in
#         build_ohos.py's staging
# Outputs (/out/lib):
#   libbcx-sse41.so  the phone's conversion (phone_glue.c, stock etcpak, bcdec, e5_pack), x86-64 SSE4.1, -funsigned-char:
#                    the decode classes (BC4 -> R8, BC5 -> RG8, BC6H_UFLOAT -> E5B9G9R9) byte-identical to the phone, and
#                    ETC2 candidates q0 (the phone's live bytes) and q1 (stock etcpak quality 1)
#   libbcx-hq.so     the same with etcpak's full search (-DETCPAK_FULL_SEARCH) + bcx_best.c (bcx_best_of, bcx_etc2_se)
#   bcx-x64-sse41, bcx-x64-hq   static CLIs (bcx.c) of the same two builds, compiled separately without -fPIC: the
#                    self-checks run them directly as the independent reference
#   include/         nvn_hmap.h and vk_bcpack.h as compiled in (check_pack.c is built against them)
#   libbcx.json      compiler, flags, the sha256 of every source and output
# Both .so export only bcx_* (libbcx.map, -Bsymbolic), so the two load side by side in one process.
set -e
T=${BCX_TREE:-/sw5}; UP=${BCX_UP:-/up}; OUT=${BCX_OUT:-/out/lib}
NH=$T/native-harmonyos; ETC=$NH/third_party/etcpak; S=$NH/sw5/bcpack
W=/tmp/bcx; ST=$W/stage; L=$W/log; O=$W/obj; R=$W/res
rm -rf $W; mkdir -p $ST $L $O $R $W/hq $W/src
# ---- the sources: upstream files with the overlay on top (build_ohos.py's rule); vk_bcpack.h from the overlay
for rel in third_party/d2r_gfx/gfx/tex/nvn_bcdec.c third_party/d2r_gfx/gfx/tex/nvn_bcdec.h \
           third_party/d2r_gfx/third_party/bcdec/bcdec.h third_party/d2r_gfx/gfx/nvn/nvn_hmap.h; do
  mkdir -p $ST/$(dirname $rel)
  if [ -f $NH/overlay/$rel ]; then cp $NH/overlay/$rel $ST/$rel; echo "overlay:$rel" >> $W/from
  elif [ -f $UP/$rel ]; then cp $UP/$rel $ST/$rel; echo "upstream:$rel" >> $W/from
  else echo "build_libbcx.sh: $rel is in neither $NH/overlay nor $UP (the Android port checkout, games/totk)" >&2; exit 2; fi
done
mkdir -p $ST/rt && cp $NH/overlay/android/gfx/vk_bcpack.h $ST/rt/
HMAP=$ST/third_party/d2r_gfx/gfx/nvn; BCDEC=$ST/third_party/d2r_gfx/gfx/tex/nvn_bcdec.c; RT=$ST/rt
for f in bcx.c bcx.h phone_glue.c bcx_lib.c bcx_best.c; do cp $S/src/$f $W/src/; done
tr -d '\r' < $S/src/libbcx.map > $W/libbcx.map
# ---- etcpak's full search: the patch applied to a copy (CR stripped first, so a CRLF checkout applies the same)
tr -d '\r' < $ETC/ProcessRGB.cpp > $W/hq/ProcessRGB.cpp
tr -d '\r' < $S/etcpak-full-search.patch > $W/hq/full-search.patch
(cd $W/hq && { git apply full-search.patch 2>/dev/null || patch -s -p1 < full-search.patch; } && rm full-search.patch)
grep -q ETCPAK_FULL_SEARCH $W/hq/ProcessRGB.cpp || { echo "build_libbcx.sh: etcpak-full-search.patch did not apply" >&2; exit 2; }
SRC=$W/src
# ---- compile, in parallel (each job's output in $L/<job>.log; a failure is listed in $W/failed)
pids=""
bg() { j=$1; shift; ( "$@" > $L/$j.log 2>&1 || { echo "$j" >> $W/failed; echo "FAILED $j: $*"; cat $L/$j.log; } ) & pids="$pids $!"; }
waitall() { for p in $pids; do wait $p || true; done; pids=""; if [ -s $W/failed ]; then echo "build_libbcx.sh: failed: $(cat $W/failed | tr '\n' ' ')" >&2; exit 1; fi; }
BASE="-O3 -march=x86-64 -msse4.1 -funsigned-char -fPIC"
CXXF="-std=c++20 -fno-exceptions -fno-rtti -DNDEBUG -w"
for v in sse41 hq; do
  o=$O/$v; mkdir -p $o
  CF="$BASE -DBCX_VARIANT=\"$v\""
  if [ $v = hq ]; then prgb=$W/hq/ProcessRGB.cpp; extra=-DETCPAK_FULL_SEARCH; else prgb=$ETC/ProcessRGB.cpp; extra=; fi
  bg $v-phone_glue clang $CF -D_GNU_SOURCE -std=gnu11 -c $SRC/phone_glue.c -o $o/phone_glue.o
  bg $v-bcx_lib clang $CF -D_GNU_SOURCE -std=gnu11 -Wall -I$HMAP -I$RT "-DBCX_FLAGS=\"$BASE $extra\"" -c $SRC/bcx_lib.c -o $o/bcx_lib.o
  bg $v-ProcessRGB clang++ $BASE $CXXF $extra -I$ETC -c $prgb -o $o/etcpak_ProcessRGB.o
  for f in Dither Tables; do bg $v-$f clang++ $BASE $CXXF -c $ETC/$f.cpp -o $o/etcpak_$f.o; done
  bg $v-etc_encode clang++ $BASE $CXXF -c $NH/ohos/etc_encode.cpp -o $o/etc_encode.o
  bg $v-nvn_bcdec clang $BASE -D_GNU_SOURCE -std=gnu11 -w -c $BCDEC -o $o/nvn_bcdec.o
  if [ $v = hq ]; then bg hq-bcx_best clang $CF -D_GNU_SOURCE -std=gnu11 -Wall -I$SRC -c $SRC/bcx_best.c -o $o/bcx_best.o; fi
done
# the static CLIs (no -fPIC): the flags of the earlier xcode/tools/build_x64.sh x64-sse41 / x64-hq
F="-O3 -march=x86-64 -msse4.1 -funsigned-char"
c=$O/cli; mkdir -p $c/common $c/sse41 $c/hq
bg cli-phone_glue clang $F -D_GNU_SOURCE -std=gnu11 -c $SRC/phone_glue.c -o $c/common/phone_glue.o
bg cli-bcx clang $F -D_GNU_SOURCE -std=gnu11 -c $SRC/bcx.c -o $c/common/bcx.o
for f in Dither Tables; do bg cli-$f clang++ $F -std=c++20 -fno-exceptions -fno-rtti -DNDEBUG -w -c $ETC/$f.cpp -o $c/common/etcpak_$f.o; done
bg cli-etc_encode clang++ $F -std=c++20 -fno-exceptions -fno-rtti -DNDEBUG -w -c $NH/ohos/etc_encode.cpp -o $c/common/etc_encode.o
bg cli-nvn_bcdec clang $F -D_GNU_SOURCE -std=gnu11 -w -c $BCDEC -o $c/common/nvn_bcdec.o
bg cli-sse41-ProcessRGB clang++ $F -std=c++20 -fno-exceptions -fno-rtti -DNDEBUG -w -c $ETC/ProcessRGB.cpp -o $c/sse41/etcpak_ProcessRGB.o
bg cli-hq-ProcessRGB clang++ $F -std=c++20 -fno-exceptions -fno-rtti -DNDEBUG -DETCPAK_FULL_SEARCH -w -I$ETC -c $W/hq/ProcessRGB.cpp -o $c/hq/etcpak_ProcessRGB.o
waitall
echo "compiled $(ls $O/sse41 $O/hq $c/common $c/sse41 $c/hq | grep -c '\.o$') objects"
for v in sse41 hq; do cp $c/common/*.o $c/$v/; done   # each CLI links its own folder's objects in name order, as build_x64.sh did
# ---- link
for v in sse41 hq; do
  bg link-$v clang++ -shared -Wl,--version-script=$W/libbcx.map -Wl,-Bsymbolic -Wl,-z,defs $O/$v/*.o -lm -o $R/libbcx-$v.so
done
for v in sse41 hq; do
  bg link-cli-$v clang++ -static -pthread $c/$v/*.o -lm -o $R/bcx-x64-$v
done
waitall
mkdir -p $R/include && cp $HMAP/nvn_hmap.h $RT/vk_bcpack.h $R/include/
# ---- the record
sha() { sha256sum "$1" | cut -c1-64; }
{
  echo "{"
  echo " \"image\": \"nativegames-tools:1\","
  echo " \"clang\": \"$(clang --version | head -1)\","
  echo " \"common_flags\": \"$BASE\","
  echo " \"cxx_flags\": \"$CXXF\","
  echo " \"c_flags\": \"-D_GNU_SOURCE -std=gnu11\","
  echo " \"cli_flags\": \"$F (static, -pthread)\","
  echo " \"link\": \"clang++ -shared -Wl,--version-script=src/libbcx.map -Wl,-Bsymbolic -Wl,-z,defs -lm\","
  echo " \"variants\": {\"sse41\": \"etcpak ProcessRGB.cpp as in the phone build (decode classes byte-identical to the phone; ETC2 q0 / q1)\","
  echo "              \"hq\": \"ProcessRGB.cpp + etcpak-full-search.patch, -DETCPAK_FULL_SEARCH (ETC2 at quality 1: planar, ETC1, T/H on every block) + src/bcx_best.c (bcx_best_of, bcx_etc2_se)\"},"
  echo " \"staged_from\": \"$(cat $W/from | tr '\n' ' ')\","
  echo " \"sources\": {"
  first=1
  for f in $SRC/phone_glue.c $SRC/bcx_lib.c $SRC/bcx_best.c $SRC/bcx.c $SRC/bcx.h $W/libbcx.map $RT/vk_bcpack.h $HMAP/nvn_hmap.h \
           $ETC/ProcessRGB.cpp $W/hq/ProcessRGB.cpp $ETC/Dither.cpp $ETC/Tables.cpp $NH/ohos/etc_encode.cpp $BCDEC \
           $ST/third_party/d2r_gfx/gfx/tex/nvn_bcdec.h $ST/third_party/d2r_gfx/third_party/bcdec/bcdec.h; do
    [ $first = 1 ] || echo ","; first=0
    n=$(echo $f | sed -e "s|^$W/hq/|patched:|" -e "s|^$ST/rt/|native-harmonyos/overlay/android/gfx/|" -e "s|^$ST/|staged:|" -e "s|^$W/src/|src/|" -e "s|^$W/|src/|" -e "s|^$T/||")
    printf '  "%s": "%s"' "$n" "$(sha $f)"
  done
  echo ""; echo " },"
  printf ' "outputs": {'
  first=1
  for f in libbcx-sse41.so libbcx-hq.so bcx-x64-sse41 bcx-x64-hq; do [ $first = 1 ] || printf ', '; first=0; printf '"%s": "%s"' $f "$(sha $R/$f)"; done
  echo "}"
  echo "}"
} > $R/libbcx.json
python3 -c "import json,sys; json.load(open(sys.argv[1]))" $R/libbcx.json
for v in sse41 hq; do printf 'libbcx-%s.so exports: ' $v; nm -D --defined-only $R/libbcx-$v.so | awk '{print $3}' | tr '\n' ' '; echo; done
# ---- into place (the driver writes key.json after this)
mkdir -p $OUT/include
for f in libbcx-sse41.so libbcx-hq.so bcx-x64-sse41 bcx-x64-hq libbcx.json include/nvn_hmap.h include/vk_bcpack.h; do
  cp $R/$f $OUT/$f.tmp && mv $OUT/$f.tmp $OUT/$f
done
chmod +x $OUT/bcx-x64-sse41 $OUT/bcx-x64-hq
echo "built $OUT: libbcx-sse41.so libbcx-hq.so bcx-x64-sse41 bcx-x64-hq ($(cat $W/from | tr '\n' ' '))"
