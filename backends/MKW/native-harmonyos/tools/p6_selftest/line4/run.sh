#!/bin/sh
# P6 line 4 host self-test (L0 frame-end sync, L1 TOTK_FRAME_LAG refusal, TOTK_OHOS_MKW_FE, D1-D3), inside
# mng-vk-host:lavapipe. Run by ../run.py: /repo = the MKW repo, /src = a staged games/totk (build_ohos.py; the NVN
# headers), /t = the work folder holding t_line4.c (gen.py lifts the code from the overlay as it is).
set -e
NVN=/src/third_party/d2r_gfx/gfx/nvn
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare -Wno-missing-field-initializers -D_GNU_SOURCE -pthread -DTOTK_OHOS=1 -DTOTK_GAME_MKW=1 -DGAME_NS2=1 -DGPU_VK -I/t -I$NVN -I$NVN/include"
mkdir -p /tmp/l4
gcc $FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -o /tmp/l4/t_line4_san /t/t_line4.c
gcc $FLAGS -fsanitize=thread -o /tmp/l4/t_line4_tsan /t/t_line4.c
echo "== AddressSanitizer + UBSan"
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 /tmp/l4/t_line4_san /repo/prepared/mkw/rewrite/rewritten/main.patched.bin
echo "== ThreadSanitizer"
if setarch -R true 2>/dev/null; then TSAN_OPTIONS=halt_on_error=1 setarch -R /tmp/l4/t_line4_tsan /repo/prepared/mkw/rewrite/rewritten/main.patched.bin; else echo "SKIP tsan (setarch -R not allowed)"; fi
