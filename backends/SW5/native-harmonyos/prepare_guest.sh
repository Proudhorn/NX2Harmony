#!/bin/sh
# After rewrite_ohos.py: export main's patched text (tools/export_text.c, game patches at build), the runtime tables
# (scripts/prepare_runtime.py), the guest library sources (gen_embed_ohos.py) and the game data folder
# (game_data_ohos.py), all under prepared/harmonyos-v143 (game material, never published). Run from Git Bash.
#   sh prepare_guest.sh v143
#   sh prepare_guest.sh oot131072   Ocarina of Time (Switch 2): as za202 (prepared/oot/x0, prepared/oot/embed; game_patches_oot.c)
#   sh prepare_guest.sh mkw917504   Mario Kart World 1.8.0: as oot131072 (prepared/mkw/x0, prepared/mkw/embed with four
#                                   modules; game_patches_mkw.c); its tables are mkw/prepare_runtime_mkw.py's (mkw/README.md)
#   sh prepare_guest.sh za202   Pokémon Legends: Z-A 2.0.2: only main's exported text (overlay/runtime/game_patches_za.c: the
#                               wide-screen camera stubs) and the guest library sources prepared/za/embed; its runtime
#                               tables and game data are za/prepare_runtime_za.py's and za/pack_romfs_za.py's
#   sh prepare_guest.sh ksa327680   Kirby Star Allies 4.0.0 (Switch 1, v327680): as v143 with Z-A's game layer: main's
#                                   exported text (game_patches_ksa.c), the runtime tables (ksa/prepare_runtime_ksa.py, in
#                                   the container), prepared/ksa/embed (three modules) and the game data folder from
#                                   prepared/ksa/romfs and prepared/ksa/shared-fonts, all under prepared/ksa
#   sh prepare_guest.sh sw5196608   Samurai Warriors 5 1.03 (Switch 1, v196608; docs/DESIGN-SW5.md 6 step 7): as ksa327680
#                                   with four modules: main's exported text (game_patches_sw5.c, empty so far), the
#                                   runtime tables (sw5/prepare_runtime_sw5.py, in the container), prepared/sw5/embed and
#                                   the game data folder from prepared/sw5/romfs and prepared/sw5/shared-fonts
# runtime/game_patches_v143.c, exported as the upstream's iOS
# export does it on the Mac (TOTK_EXPORT_IOS=1: the core patches and their veneers go into the text, the phone only checks
# them; overlay/runtime/game_patches_v143.c takes those iOS branches on HarmonyOS) plus the ultrawide stubs
# (runtime/aspect_patch.h; the ratio stays on the data page). TOTK_RENDER_RES at the export puts the render-size patch in,
# so the device can pick any size at start (it writes the size to the data page). The v143 export also writes the
# switchable renderer veneers (overlay game_patches_v143.c patch_ohos_render_switches, TOTK_OHOS_EXPORT).
set -eu
VER=${1:-v143}
EMBED_VER=   # gen_embed_ohos.py's module table: its default (oot131072's three) unless the version names another
FONTS_DEFAULT=prepared/totk-v143/shared-fonts   # game_data_ohos.py's shared-fonts folder unless the version names another
PORT=$(cd "$(dirname "$0")/.." && pwd)   # the project root
case "$VER" in
  v143) V=prepared/harmonyos-v143; EXEFS=prepared/totk-v143/extracted/v143/exefs; ROMFS=prepared/totk-v143/extracted/v143/romfs
        PATCHES=\$P/native-harmonyos/overlay/runtime/game_patches_v143.c; DEFS="-DTOTK_GAME_V143=1 -DTOTK_OHOS_EXPORT=1 -I\$P/native-harmonyos/overlay/runtime"
        XENV="TOTK_EXPORT_IOS=1 TOTK_RENDER_RES=1280x720"; REW=$V/rewritten ;;
  za202) V=prepared/za; REW=$V/rewrite/rewritten; EXEFS=; ROMFS=
        PATCHES=\$P/native-harmonyos/overlay/runtime/game_patches_za.c; DEFS="-DTOTK_GAME_ZA=1 -DTOTK_OHOS_EXPORT=1 -I\$P/native-harmonyos/overlay/runtime"
        XENV="TOTK_EXPORT_ZA=1" ;;
  oot131072) V=prepared/oot; REW=$V/rewrite/rewritten; EXEFS=; ROMFS=
        PATCHES=/tmp/rt/game_patches_oot.c; DEFS="-DTOTK_GAME_OOT=1 -DGAME_NS2=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt"
        XENV="TOTK_EXPORT_OOT=1" ;;
  mkw917504) V=prepared/mkw; REW=$V/rewrite/rewritten; EXEFS=; ROMFS=
        PATCHES=/tmp/rt/game_patches_mkw.c; DEFS="-DTOTK_GAME_MKW=1 -DGAME_NS2=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt"
        XENV="TOTK_EXPORT_MKW=1"; EMBED_VER=mkw917504 ;;
  ksa327680) V=prepared/ksa; REW=$V/rewrite/rewritten; EXEFS=$V/update/exefs; ROMFS=$V/romfs; FONTS_DEFAULT=$V/shared-fonts
        PATCHES=/tmp/rt/game_patches_ksa.c; DEFS="-DTOTK_GAME_KSA=1 -DGAME_SDK_OLD=1 -DGAME_INIT_START4=1 -DGAME_MOVIE_HOST=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt"
        XENV="TOTK_EXPORT_KSA=1"; EMBED_VER=ksa327680 ;;
  sw5196608) V=prepared/sw5; REW=$V/rewrite/rewritten; EXEFS=$V/update/exefs; ROMFS=$V/romfs; FONTS_DEFAULT=$V/shared-fonts
        PATCHES=/tmp/rt/game_patches_sw5.c; DEFS="-DTOTK_GAME_SW5=1 -DGAME_SDK_OLD=1 -DGAME_MOVIE_HOST=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt"
        XENV="TOTK_EXPORT_SW5=1"; EMBED_VER=sw5196608 ;;
  *) echo "usage: prepare_guest.sh v143|za202|oot131072|mkw917504|ksa327680|sw5196608"; exit 2 ;;
esac
FONTS=${TOTK_SHARED_FONTS:-$FONTS_DEFAULT}   # the console's shared fonts (prepare_v143.py step fonts; TOTK_SHARED_FONTS picks another folder)
cd "$PORT"
# machine values: TOTK_UPSTREAM (the totk-android checkout) from the environment or native-harmonyos/local.ohos.env
HERE=$(cd "$(dirname "$0")" && pwd)
# read only TOTK_UPSTREAM: the file also holds paths with spaces (D:/Program Files/...), which sh cannot source
[ -z "${TOTK_UPSTREAM:-}" ] && [ -f "$HERE/local.ohos.env" ] && TOTK_UPSTREAM=$(sed -n 's/^TOTK_UPSTREAM=//p' "$HERE/local.ohos.env" | tr -d '\r')
REPO_ROOT=$PORT; UPSTREAM=${TOTK_UPSTREAM:-$PORT/../totk-android}
if command -v cygpath >/dev/null 2>&1; then REPO_ROOT=$(cygpath -m "$REPO_ROOT"); UPSTREAM=$(cygpath -m "$UPSTREAM"); fi
python -I "$HERE/upstream.py" --check || { [ "${TOTK_UPSTREAM_UNPINNED:-0}" = 1 ] || { echo "the totk-android checkout is not at the pinned commit (native-harmonyos/UPSTREAM_PIN)"; exit 2; }; }
MSYS_NO_PATHCONV=1 docker run --rm -v "$REPO_ROOT:/repo" -v "$UPSTREAM:/android:ro" "${TOTK_D2R_IMAGE:-nativegames-tools:1}" sh -c "
  set -e; T=/android/games/totk; P=/repo; V=\$P/$V; mkdir -p \$V/x0 \$V/game-data /tmp/b
  cp -r \$T/runtime /tmp/rt && cp \$P/native-harmonyos/overlay/runtime/* /tmp/rt/   # the runtime as build_ohos.py stages it (overlay files win)
  gcc -std=gnu11 -O1 -Wall -D_GNU_SOURCE $DEFS -I\$T/runtime $PATCHES \$P/native-harmonyos/tools/export_text.c -o /tmp/b/export_text -lm
  cd /tmp && if ! env $XENV /tmp/b/export_text \$P/$REW \$V/x0 > /tmp/b/export.log 2>&1; then tail -40 /tmp/b/export.log; echo 'export_text failed'; exit 1; fi; tail -12 /tmp/b/export.log   # its own status: a pipe into tail hid a failed export
  [ $VER = za202 ] || [ $VER = oot131072 ] || [ $VER = mkw917504 ] && exit 0
  if [ $VER = ksa327680 ]; then   # the MKW table writer's KSA copy: three modules, the symbol visibility, the equiv report
    python3 -B \$P/native-harmonyos/ksa/prepare_runtime_ksa.py --rewritten \$P/$REW --report \$P/$REW/phase12-validation.json \
      --out \$V/game-data --exefs \$P/$EXEFS
    exit 0
  fi
  if [ $VER = sw5196608 ]; then   # the KSA writer's SW5 copy: four modules, the symbol visibility, the equiv report
    python3 -B \$P/native-harmonyos/sw5/prepare_runtime_sw5.py --rewritten \$P/$REW --report \$P/$REW/phase12-validation.json \
      --out \$V/game-data --exefs \$P/$EXEFS
    exit 0
  fi
  python3 \$T/scripts/prepare_runtime.py --version $VER --rewritten \$V/rewritten --report \$V/rewritten/phase12-validation.json \
    --out \$V/game-data --exefs \$P/$EXEFS"
python -I native-harmonyos/gen_embed_ohos.py $REW $V/x0 $V/embed ${EMBED_VER:-}
{ [ "$VER" = za202 ] || [ "$VER" = oot131072 ] || [ "$VER" = mkw917504 ]; } && exit 0
python -I native-harmonyos/game_data_ohos.py $ROMFS $FONTS $V/game-data
