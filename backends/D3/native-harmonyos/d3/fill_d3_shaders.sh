#!/usr/bin/env bash
set -euo pipefail

REQ_DIR="$1"
SEED_DIR="/d3/prepared/d3/seed-build/shaders/d31441792"
OUT_DIR="$2"

export TOTK_XLATE_SB_ALIGN=256
export TOTK_XLATE_DRAW_PARAMS=1
export TOTK_VK_DEPS=queried

python3 /d3/native-harmonyos/sw5/fill_xlate_sw5_in_container.py \
  "$REQ_DIR" \
  "$SEED_DIR" \
  "$OUT_DIR" \
  /d3/artifacts/xlate-ohos/totk_xlate \
  /d3/prepared/d3/seed-build/spirv-cross/spirv-cross

echo "Validating and optimizing .spv files in parallel..."
export SEED_DIR
find "$OUT_DIR" -maxdepth 1 -name '*.spv' -print0 | xargs -0 -P 12 -I{} bash -c '
  f="$1"
  if spirv-val "$f"; then
    spirv-opt --ssa-rewrite "$f" -o "$f.opt" && mv "$f.opt" "$f"
    cp "$f" "$SEED_DIR/$(basename "$f")"
  else
    echo "INVALID: $f" >&2
    exit 1
  fi
' _ {}

echo "All validated+optimized!"
python3 /android/games/totk/scripts/pack_shader_seed.py "$SEED_DIR"
ls -lh "$SEED_DIR/seed.vkpack"
