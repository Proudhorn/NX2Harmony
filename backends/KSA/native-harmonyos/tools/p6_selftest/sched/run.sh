#!/bin/sh
# P6 C4 host check (sched_harness.c), inside mng-vk-host:lavapipe; run by ../run.py, which puts in /w (the work folder)
# ohos_sched_new.c (native-harmonyos/ohos/ohos_sched.c as it is), ohos_sched_old.c (git HEAD's) and ohos_sched_ng.c
# (NativeGames-harmonyos native-harmonyos/ohos/ohos_sched.c). The new file's mkw set is compared with HEAD's, its ng set
# (TOTK_OHOS_SCHED=ng) with Tears of the Kingdom's, by the EV lines (every affinity request, the keeper's CPU, the
# threads started); the start-up warnings are read from the file's log (stderr, log_<run>.txt).
set -e
cd /w
for v in new old ng; do gcc -std=gnu11 -O1 -g -Wall -Wno-unused-function -Wno-format-truncation -Istub -DTOTK_GAME_MKW=1 -DSRC="\"ohos_sched_$v.c\"" sched_harness.c -o h_$v -lpthread -ldl 2>build_$v.txt || { cat build_$v.txt; exit 1; }; done
fail=0; n=0
run() {   # run <label> <binary> <env...>
    lab=$1; bin=$2; shift 2
    env -i PATH=/usr/bin:/bin "$@" ./$bin 2>log_$lab.txt | grep '^EV' > ev_$lab.txt
}
cmp_pair() {   # cmp_pair <name> <a> <b> <expect same|diff>
    n=$((n+1))
    if diff -u ev_$2.txt ev_$3.txt > diff_$1.txt; then r=same; else r=diff; fi
    if [ "$r" = "$4" ]; then echo "PASS $1: $r ($(wc -l < ev_$2.txt) EV lines)"; else echo "FAIL $1: $r, expected $4 (diff_$1.txt)"; fail=$((fail+1)); fi
}
# mkw set (TOTK_OHOS_SCHED unset) against HEAD: switches whose meaning did not change
i=0
for cfg in "" "TOTK_OHOS_SPIN=0" "TOTK_OHOS_CRIT_PIN=0" "TOTK_OHOS_WALK_CORE=-1" "TOTK_OHOS_WALK_CORE=12" "TOTK_OHOS_WORKER_CPUS=4-7" \
           "TOTK_OHOS_SELF=0" "TOTK_OHOS_PIN=0 TOTK_OHOS_SELF=0" "TOTK_OHOS_MAIN_CORE=-1" "TOTK_OHOS_CRIT_QOS=0"; do
    i=$((i+1)); run new_m$i h_new $cfg; run old_m$i h_old $cfg; cmp_pair "mkw#$i[$cfg]" new_m$i old_m$i same
done
# ng set against Tears of the Kingdom's file, its switches with its meanings
i=0
for cfg in "" "TOTK_OHOS_SPIN=1" "TOTK_OHOS_CRIT_PIN=1" "TOTK_OHOS_WALK_CORE=12" "TOTK_OHOS_RECW_CPUS=10,8" "TOTK_OHOS_WORKER_CPUS=4-7" \
           "TOTK_OHOS_SELF_MS=50" "TOTK_OHOS_MAIN_CORE=12" "TOTK_OHOS_SPIN=1 TOTK_OHOS_MAIN_CORE=12" "TOTK_OHOS_SELF=0 TOTK_OHOS_SPIN=1" "TOTK_OHOS_PIN_EXTRA=0"; do
    i=$((i+1)); run new_n$i h_new TOTK_OHOS_SCHED=ng $cfg; run ng_n$i h_ng $cfg; cmp_pair "ng#$i[$cfg]" new_n$i ng_n$i same
done
# expected differences: PIN_EXTRA=1 also places totk-seed-drop (this file's old list); the mkw set against TotK's defaults
run new_x1 h_new TOTK_OHOS_SCHED=ng TOTK_OHOS_PIN_EXTRA=1; run ng_x1 h_ng TOTK_OHOS_PIN_EXTRA=1; cmp_pair "ng-extra[PIN_EXTRA=1]" new_x1 ng_x1 diff
grep '^[-+]EV' diff_ng-extra*.txt | grep -v seed-drop && { echo "FAIL ng-extra: a difference other than totk-seed-drop"; fail=$((fail+1)); } || echo "PASS ng-extra: only totk-seed-drop differs"
cmp_pair "mkw-vs-ng-defaults" new_m1 new_n1 diff
# a frequency keeper moved off its default core: the other game threads now leave its whole physical core (CPU 5 -> 4 and 5), before only CPU 5
run new_x2 h_new TOTK_OHOS_SPIN_CPU=5; run old_x2 h_old TOTK_OHOS_SPIN_CPU=5; cmp_pair "mkw-spin-core[SPIN_CPU=5]" new_x2 old_x2 diff
sed 's/<- 4,/<- /; s/mask 4,/mask /' ev_old_x2.txt > ev_old_x2s.txt; sed 's/<- 4,/<- /; s/mask 4,/mask /' ev_new_x2.txt > ev_new_x2s.txt
cmp_pair "mkw-spin-core: only CPU 4 (the keeper's sibling)" new_x2s old_x2s same
# integration review (2026-11-21): the start-up warnings about recorder workers sharing a physical core (log only)
chk() {   # chk <name> <run> <text> <1 present | 0 absent>
    n=$((n+1)); if grep -qF -- "$3" log_$2.txt; then r=1; else r=0; fi
    if [ "$r" = "$4" ]; then echo "PASS $1"; else echo "FAIL $1 (log_$2.txt)"; fail=$((fail+1)); fi
}
chk "mkw: worker 0 beside the frequency keeper" new_m1 "recorder worker 0 (cpu 11) shares a physical core with the frequency keeper (cpu 10" 1
chk "mkw: worker 0 not beside g-main" new_m1 "shares a physical core with g-main" 0
chk "ng: worker 0 beside g-main" new_n1 "recorder worker 0 (cpu 10) shares a physical core with g-main (cpu 11" 1
run new_x3 h_new TOTK_OHOS_RECW_CPUS=8; chk "mkw TOTK_OHOS_RECW_CPUS=8: no shared core" new_x3 "shares a physical core" 0
run new_x4 h_new TOTK_VK_REC_THREADS=3; chk "mkw 3 workers: 1 and 2 share a core" new_x4 "recorder workers 1 and 2 share a physical core (cpus 9 and 8" 1
run new_x5 h_new TOTK_VK_REC_THREADS=0; chk "mkw no workers: no warning" new_x5 "shares a physical core" 0
# TOTK_OHOS_CRIT_PIN outside 0/1/2: the mkw set as this file before P6 (narrowing, HEAD's), the ng set as Tears of the Kingdom's (1)
run new_m11 h_new TOTK_OHOS_CRIT_PIN=3; run old_m11 h_old TOTK_OHOS_CRIT_PIN=3; cmp_pair "mkw#11[TOTK_OHOS_CRIT_PIN=3]" new_m11 old_m11 same
chk "mkw TOTK_OHOS_CRIT_PIN=3 warned" new_m11 "TOTK_OHOS_CRIT_PIN=3 is not 0, 1 or 2: taken as 2" 1
run new_n12 h_new TOTK_OHOS_SCHED=ng TOTK_OHOS_CRIT_PIN=3; run ng_n12 h_ng TOTK_OHOS_CRIT_PIN=3; cmp_pair "ng#12[TOTK_OHOS_CRIT_PIN=3]" new_n12 ng_n12 same
echo "$n comparisons, $fail failed"
[ $fail = 0 ]
