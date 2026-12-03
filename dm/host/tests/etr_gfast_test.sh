#!/bin/bash
# [6.8 3.12] Host test of DM_GAME_FAST (dm/host/hle_etr_gfast.c) + DM_GAME_PCPROF (dm/host/hle_etr_gprof.c): WSL gcc, x86-64; plain,
# ASan + UBSan, TSan. The plain run also writes a synthetic gprof.bin and, where python3 has numpy, checks tools/game_hot.py on it
# (else run tools/game_hot_test.py from Windows). Run from Git Bash:
#   MSYS_NO_PATHCONV=1 wsl bash -c "tr -d '\r' < <port root>/dm/host/tests/etr_gfast_test.sh | WT=<port root> bash"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-s68}; mkdir -p $B   # owner 26.11: nothing on C: (the WSL home lives on C:)
rm -rf $B/src; mkdir -p $B/src/dm/android/compat; cp -r "$WT/dm/host" $B/src/dm/; cp -r "$WT/dm/android/compat/include" $B/src/dm/android/compat/
cd $B/src
SRC="dm/host/tests/etr_gfast_test.c dm/host/hle_etr_gfast.c dm/host/hle_etr_gprof.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_HOST_TEST=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -fno-omit-frame-pointer -rdynamic -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -o $B/etr_gfast_test_$v $SRC -lpthread > $B/build_$v.txt 2>&1; then echo "etr_gfast_test [$v]: BUILD FAILED"; head -40 $B/build_$v.txt; rc=2; continue; fi
    grep -E "warning" $B/build_$v.txt | grep -E "hle_etr_gfast|hle_etr_gprof|etr_gfast_test" | head -20
    arg=""; [ $v = plain ] && arg=$B/gprof_sample.bin
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="report_signal_unsafe=0" timeout 120 $B/etr_gfast_test_$v $arg > $B/out_$v.txt 2>&1; r=$?
    echo "etr_gfast_test [$v]: $(grep -E '^etr_gfast_test:' $B/out_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|WARNING: ThreadSanitizer" $B/out_$v.txt | head -20; }
done
if python3 -c "import numpy" 2>/dev/null; then
    python3 "$WT/../tools/game_hot_test.py" $B/gprof_sample.bin || rc=1
else echo "game_hot_test: python3 without numpy here - run tools/game_hot_test.py $B/gprof_sample.bin from Windows"; fi
exit $rc
