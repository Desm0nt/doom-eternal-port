#!/bin/bash
# [ETERNAL 6.5, 3.12] Host test of DM_ALIAS_KEEP_MB (hle_svc.c): WSL gcc, plain and ASan + UBSan; runs with a 1 MB cap and with 0 (off).
# hle_svc.c's arm64 counter reads (mrs cntvct / cntfrq, diagnostics only) are replaced by a constant in a copy for x86.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/host/tests/etr_alias_keep_test.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-s635}; mkdir -p $B   # owner 26.11: nothing on C:
cd "$WT"
sed -E 's/__asm__ volatile\("mrs %0, cnt(vct|frq)_el0" : "=r"\(([a-z_0-9]+)\)\);/\2 = 19200000;/g' dm/host/hle_svc.c > $B/hle_svc_x86.c
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-format -Wno-sign-compare -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan; do
  case $v in plain) F="";; asan) F="-fsanitize=address,undefined -fno-omit-frame-pointer";; esac
  gcc $D $F dm/host/tests/etr_alias_keep_test.c $B/hle_svc_x86.c -o $B/etr_alias_keep_$v -lpthread 2>$B/etr_alias_keep_$v.build.log || { echo "build $v FAILED"; grep error $B/etr_alias_keep_$v.build.log | head; rc=1; continue; }
  for k in 1 0; do
    if ASAN_OPTIONS=detect_leaks=0 $B/etr_alias_keep_$v $k >$B/etr_alias_keep_$v.$k.log 2>&1; then echo "etr_alias_keep $v keep $k MB: PASS ($(grep -c '\[mem\] alias 1 s' $B/etr_alias_keep_$v.$k.log) alias lines)"
    else echo "etr_alias_keep $v keep $k MB: FAIL"; grep -E "FAIL|ERROR|runtime error" $B/etr_alias_keep_$v.$k.log | head -20; rc=1; fi
  done
done
exit $rc
