#!/bin/sh
# P6 A1 host self-test (docs/design/P6-A1-async-lq.md 14.1), inside mng-vk-host:lavapipe. Run by ../run.py (or by hand):
# /src = a staged games/totk (build_ohos.py; the NVN headers), /t = the work folder holding t_a1.c (gen.py lifts the code from
# the overlay as it is). Builds it with ASan+UBSan and with TSan and runs every scenario against the reference (the
# synchronous replay with logical queues): T18 with A1_SEEDS random scripts (200; TSan: A1_TSAN_SEEDS, 60). Then the
# negative control t_a1_neg.c (gen.py: the release, the deferred binds and the poll gate as before the S3 boot fix and its
# review): T16, T22 and T22tok must stop on a heap-use-after-free, T23 must differ from the reference, T24 must fail its checks.
set -e
NVN=/src/third_party/d2r_gfx/gfx/nvn
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable -Wno-sign-compare -Wno-missing-field-initializers -Wno-unused-but-set-variable -D_GNU_SOURCE -pthread -DTOTK_OHOS=1 -DTOTK_GAME_MKW=1 -DGAME_NS2=1 -DGAME_NS2_EPD=1 -DGPU_VK -I/t -I$NVN -I$NVN/include"
mkdir -p /tmp/a1
gcc $FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -o /tmp/a1/t_a1_san /t/t_a1.c
gcc $FLAGS -fsanitize=thread -o /tmp/a1/t_a1_tsan /t/t_a1.c
gcc $FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -o /tmp/a1/t_a1_neg /t/t_a1_neg.c
echo "== AddressSanitizer + UBSan"
rc=0
ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 /tmp/a1/t_a1_san /tmp/a1/san "${A1_SEEDS:-200}" || rc=1
echo "== ThreadSanitizer"
# The synchronous path reads event words in memory without a lock while the CPU / GPU write them (as on the console): those
# readers are suppressed; A1's own accesses are atomic.
printf 'race:ev_logical\nrace:ev_set_logical\nrace:lq_cpu_signal\nrace:lq_explain\nrace:mkw_d2_note\n' > /tmp/a1/tsan.supp
if setarch -R true 2>/dev/null; then
  TSAN_OPTIONS="halt_on_error=1:abort_on_error=1:suppressions=/tmp/a1/tsan.supp" setarch -R /tmp/a1/t_a1_tsan /tmp/a1/tsan "${A1_TSAN_SEEDS:-60}" || rc=1
else echo "SKIP tsan (setarch -R not allowed)"; fi
echo "== negative control (the copies, deferred binds and poll gate before the S3 boot fix and its review)"
# t16: a stopped item resumed (lq_pump -> lq_run, the phone's crash path); t22: a logged submission not applied yet;
# t22tok: the same released by the copy-mark sweep on the translation thread
for t in t16 t22 t22tok; do
  if ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 /tmp/a1/t_a1_neg /tmp/a1/neg 0 $t > /tmp/a1/neg-$t.txt 2>&1; then
    echo "FAIL negative control $t: the old release passes"; rc=1
  elif grep -q "heap-use-after-free" /tmp/a1/neg-$t.txt; then
    echo "ok   negative control $t: the old release stops on a heap-use-after-free ($(grep -m1 -o 'READ of size [0-9]* at [0-9a-fx]* thread T[0-9]*' /tmp/a1/neg-$t.txt))"
    grep -m1 -A4 "heap-use-after-free" /tmp/a1/neg-$t.txt | sed -n '1p;3,5p' | cut -c1-160
  else
    echo "FAIL negative control $t: it failed, but not on a use after free:"; tail -20 /tmp/a1/neg-$t.txt; rc=1
  fi
done
if /tmp/a1/t_a1_neg /tmp/a1/neg 0 t24 > /tmp/a1/neg-t24.txt 2>&1; then
  echo "FAIL negative control t24: the old poll gate passes"; rc=1
elif grep -q "^FAIL t24 a1poll: exit 0 K t24-the-8th-read-sees-the-write 0" /tmp/a1/neg-t24.txt || grep -q "^FAIL t24 a1poll: exit 0 K t24-gated-once 0" /tmp/a1/neg-t24.txt; then
  echo "ok   negative control t24: the old poll gate lets a reader that never submitted through ($(grep -h -m1 '^N t24' /tmp/a1/neg/t24-a1poll.txt))"
else
  echo "FAIL negative control t24: it failed otherwise:"; tail -20 /tmp/a1/neg-t24.txt; rc=1
fi
/tmp/a1/t_a1_neg /tmp/a1/neg 0 t23 > /tmp/a1/neg-t23.txt 2>&1 || true
grep '^X' /tmp/a1/neg/t23-0-ref.txt > /tmp/a1/neg-t23-ref.x 2>/dev/null || true
grep '^X' /tmp/a1/neg/t23-0-a1.txt > /tmp/a1/neg-t23-a1.x 2>/dev/null || true
if [ ! -s /tmp/a1/neg-t23-ref.x ] || [ ! -s /tmp/a1/neg-t23-a1.x ]; then
  echo "FAIL negative control t23: no streams to compare"; tail -20 /tmp/a1/neg-t23.txt; rc=1
elif cmp -s /tmp/a1/neg-t23-ref.x /tmp/a1/neg-t23-a1.x; then
  echo "FAIL negative control t23: deferred binds written in place give the reference's stream"; rc=1
else
  echo "ok   negative control t23: written in place, the earlier submissions replay the later handles (reference | A1 bind lines):"
  grep '^X H' /tmp/a1/neg-t23-ref.x | tr '\n' ' '; echo "|"; grep '^X H' /tmp/a1/neg-t23-a1.x | tr '\n' ' '; echo
fi
exit $rc
