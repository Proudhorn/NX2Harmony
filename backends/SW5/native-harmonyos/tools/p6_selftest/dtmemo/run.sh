#!/bin/sh
# P6 C3 host check (dt_harness.c), inside mng-vk-host:lavapipe; run by ../run.py: /w = the work folder, /src = a staged
# games/totk (build_ohos.py --gpu vk --version mkw917504 ...), /mn = native-harmonyos. vk_shader_depth_tests with its
# 64-entry memo against TOTK_VK_OFF=dtmemo, for TOTK_OHOS_EARLYZ_AUTO unset, 2 and 9: the results must be the same.
set -e
cd /w
FL="-fno-pie -no-pie -std=gnu11 -O1 -g -w -D_GNU_SOURCE -DTOTK_OHOS=1 -DTOTK_GAME_MKW=1 -DGAME_NS2=1 -DGPU_VK -DTOTK_DEV_BUILD=1 -DTOTK_ANDROID_APP -DTOTK_PSO_COLLECT_DEFAULT=0"
INC="-Istub -I/src/android/gfx -I/src/runtime -I/src/third_party/d2r_gfx/gfx/nvn -I/src/third_party/d2r_gfx/gfx/nvn/include -I/mn/compat -I/mn/ohos/shaders -I/src/android/compat/include -I/src/third_party/d2r_gfx/host -include /mn/compat/ohos_compat.h -include /src/android/compat/include/darwin_compat.h"
gcc $FL $INC '-DGPU_LOG_PREFIX="[nvn-vk] "' dt_harness.c -o dt -Wl,--unresolved-symbols=ignore-all -lpthread -ldl -lm 2> build.txt || { head -40 build.txt; exit 1; }
fail=0
for ez in "" 2 9; do
    env TOTK_OHOS_EARLYZ_AUTO=$ez ./dt > memo_$ez.txt 2> memo_$ez.err
    env TOTK_OHOS_EARLYZ_AUTO=$ez TOTK_VK_OFF=dtmemo ./dt > plain_$ez.txt 2> plain_$ez.err
    a=$(tail -1 memo_$ez.txt); b=$(tail -1 plain_$ez.txt)
    head -n -1 memo_$ez.txt | tail -n +2 > r_memo_$ez.txt; head -n -1 plain_$ez.txt | tail -n +2 > r_plain_$ez.txt
    if cmp -s r_memo_$ez.txt r_plain_$ez.txt; then echo "PASS EARLYZ_AUTO=${ez:-unset}: $(wc -l < r_memo_$ez.txt) results the same; memo $a, no memo $b"; else echo "FAIL EARLYZ_AUTO=${ez:-unset}: results differ"; fail=1; fi
    grep -h "depth-test twins" memo_$ez.err plain_$ez.err | sort | uniq -c
    tail -1 memo_$ez.err
done
[ $fail = 0 ]
