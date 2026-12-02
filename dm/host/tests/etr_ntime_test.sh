#!/bin/bash
# [ETERNAL 6.3, 3.12] Host test of DM_NATIVE_TIME (hle_os.c + hle_ntime.c): WSL gcc, plain, ASan + UBSan, TSan; three modes each
# (1 = DM_NATIVE_TIME=1, 0 = =0, c = =1 with DM_TIME_CENSUS=1). The arm64 part: python ntime_fast_emu.py <libdm.so> (unicorn).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/host/tests/etr_ntime_test.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-s635}; mkdir -p $B   # owner 26.11: nothing on C:
cd "$WT"
SRC="dm/host/tests/etr_ntime_test.c dm/host/hle_os.c dm/host/hle_ntime.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-implicit-function-declaration -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan tsan; do
  case $v in plain) F="";; asan) F="-fsanitize=address,undefined -fno-omit-frame-pointer";; tsan) F="-fsanitize=thread";; esac
  gcc $D $F $SRC -o $B/etr_ntime_$v -lpthread 2>$B/etr_ntime_$v.build.log || { echo "build $v FAILED"; cat $B/etr_ntime_$v.build.log; rc=1; continue; }
  grep -i "warning" $B/etr_ntime_$v.build.log | grep -v "arc4random" && echo "($v: warnings above)"
  for m in 1 0 c; do
    if $B/etr_ntime_$v $m >$B/etr_ntime_$v.$m.log 2>&1; then echo "etr_ntime $v mode $m: PASS ($(grep '^\[test\] mode' $B/etr_ntime_$v.$m.log | cut -c1-140))"
    else echo "etr_ntime $v mode $m: FAIL"; grep -E "FAIL|ERROR|WARNING: ThreadSanitizer|runtime error" $B/etr_ntime_$v.$m.log | head -20; rc=1; fi
  done
done
exit $rc
