#!/bin/sh
# tools/spirv_val_seed.sh in parallel (xargs -P, the same --one form as tools/spirv_opt_seed.sh): validate every SPIR-V
# module of a seed folder with spirv-val and move the ones that fail, with their .vk, into <seed>/../invalid-<name>/;
# the failures go to <seed>/../spirv-val.txt (module, first error line), sorted. The target env follows the module's
# version as spirv_val_seed.sh chooses it (Vulkan 1.1 for SPIR-V 1.3, Vulkan 1.3 for 1.4 and up). spirv_val_seed.sh itself
# is not run in shards: it empties the shared log first. Runs in nativegames-tools:1 (spirv-val).
#   sh spirv_val_par.sh <seed shaders/<version> dir> [jobs] [list file (one .spv name a line)]
set -eu
if [ "$1" = "--one" ]; then   # xargs: one module
  bad=$2; s=$3
  [ -f "$s" ] || exit 0
  ver=$(od -An -tx4 -j4 -N4 "$s" | tr -d ' \n')
  env=vulkan1.1; [ "$ver" \> "000103ff" ] && env=vulkan1.3
  if e=$(spirv-val --target-env $env "$s" 2>&1); then
    echo "ok $(basename "$s")"
  else
    printf 'bad\t%s\t%s\n' "$(basename "$s")" "$(printf '%s' "$e" | tr '\n' ' ' | cut -c1-240)"
    mv "$s" "$bad/"
    v="${s%.spv}.vk"; [ -f "$v" ] && mv "$v" "$bad/"
  fi
  exit 0
fi
seed=$1
jobs=${2:-8}
list=${3:-}
out=$(dirname "$seed")/spirv-val.txt
raw=$(dirname "$seed")/spirv-val.raw
bad=$(dirname "$seed")/invalid-$(basename "$seed")
mkdir -p "$bad"
if [ -n "$list" ]; then tr -d '\r' < "$list"; else ls "$seed" | grep '\.spv$'; fi | sed "s|^|$seed/|" | \
  xargs -P "$jobs" -n 1 sh "$0" --one "$bad" > "$raw" 2>&1
grep '^bad	' "$raw" | cut -f2- | sort > "$out" || true
n=$(grep -c -E '^(ok|bad)' "$raw" || true)
f=$(grep -c '^bad	' "$raw" || true)
echo "$n modules, $f invalid (moved to $bad, listed in $out)"
