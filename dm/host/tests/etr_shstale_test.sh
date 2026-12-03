#!/bin/bash
# [ETERNAL shad 3.12] Host test of the engine's shadow update throttle (hle_etr_shstale.c): WSL gcc, plain, ASan + UBSan, TSan.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/host/tests/etr_shstale_test.sh
# (a CRLF checkout: pipe it through tr -d '\r' first; WT=<tree> B=<build dir> when run from a copy)
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-shad}; mkdir -p $B   # owner 26.11: nothing on C:
cd "$WT"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan tsan; do
  case $v in plain) F="";; asan) F="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined";; tsan) F="-fsanitize=thread";; esac
  gcc $D $F -no-pie dm/host/tests/etr_shstale_test.c -o $B/etr_shstale_$v -Wl,--unresolved-symbols=ignore-all -lpthread -lm 2>$B/etr_shstale_$v.build.log || { echo "etr_shstale_test [$v]: BUILD FAILED"; grep -E "error" $B/etr_shstale_$v.build.log | head; rc=2; continue; }
  grep -i warning $B/etr_shstale_$v.build.log | head -10
  if ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" $B/etr_shstale_$v >$B/etr_shstale_$v.log 2>&1; then echo "etr_shstale_test [$v]: $(tail -1 $B/etr_shstale_$v.log)"
  else echo "etr_shstale_test [$v]: FAIL"; grep -E "FAIL|ERROR|runtime error|ThreadSanitizer" $B/etr_shstale_$v.log | head -20; rc=1; fi
done
exit $rc
