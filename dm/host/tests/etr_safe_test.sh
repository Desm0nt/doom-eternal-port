#!/bin/bash
# [ETERNAL 7.4 3.12] Host test of route B's safe-mode ladder (hle_etr_safe.h / hle_etr_safe.c) and of route B only in a build without the
# translator: WSL gcc, plain, ASan + UBSan, TSan, each with -DDM_NO_TRANSLATOR (the eternal default, dm/android/CMakeLists.txt
# DM_WITH_TRANSLATOR=OFF) and without it.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> bash <(tr -d '\r' < <port root>/dm/host/tests/etr_safe_test.sh)"
set -u
here=$(cd "$(dirname "$0")" 2>/dev/null && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-s74}; mkdir -p $B   # owner 26.11: nothing on C:
cd "$WT"
SRC="dm/host/tests/etr_safe_test.c dm/host/hle_etr_safe.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include"
rc=0
for tr in notr tr; do
  case $tr in notr) T="-DDM_NO_TRANSLATOR=1 -DDM_NO_HLE_NVN=1";; tr) T="";; esac   # [7.3б] notr = the eternal default: no translator, no HLE NVN
  for v in plain asan tsan; do
    case $v in plain) F="";; asan) F="-fsanitize=address,undefined -fno-omit-frame-pointer";; tsan) F="-fsanitize=thread";; esac
    exe=$B/etr_safe_${tr}_$v; mkdir -p $B/safe_${tr}_$v
    gcc $D $T $F $SRC -o $exe -ldl -lpthread 2>$exe.build.log || { echo "etr_safe $tr $v: BUILD FAILED"; head -30 $exe.build.log; rc=1; continue; }
    grep -i "warning" $exe.build.log && echo "(etr_safe $tr $v: warnings above)"
    if $exe $B/safe_${tr}_$v >$exe.log 2>&1; then echo "etr_safe $tr $v: PASS ($(tail -1 $exe.log))"
    else echo "etr_safe $tr $v: FAIL"; grep -E "FAIL|ERROR|WARNING: ThreadSanitizer|runtime error" $exe.log | head -20; rc=1; fi
  done
done
echo "etr_safe_test rc $rc"
exit $rc
