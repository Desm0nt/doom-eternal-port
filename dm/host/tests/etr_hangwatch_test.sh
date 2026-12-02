#!/bin/bash
# [Р1 2.12] Host test of the hang watch (dm/host/hle_hangwatch.c + the report body in dm/host/hle_thread.c): WSL gcc, x86-64; plain, ASan + UBSan,
# TSan. Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "tr -d '\r' < <port root>/dm/host/tests/etr_hangwatch_test.sh | WT=<port root> bash"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-r1}; mkdir -p $B   # owner 26.11: nothing on C: (the WSL home lives on C:)
rm -rf $B/src; mkdir -p $B/src/dm/android/compat; cp -r "$WT/dm/host" $B/src/dm/; cp -r "$WT/dm/android/compat/include" $B/src/dm/android/compat/
cd $B/src
SRC="dm/host/tests/etr_hangwatch_test.c dm/host/hle_hangwatch.c dm/host/hle_thread.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -fno-omit-frame-pointer -rdynamic -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -o $B/etr_hangwatch_test_$v $SRC -lpthread > $B/build_$v.txt 2>&1; then echo "etr_hangwatch_test [$v]: BUILD FAILED"; head -40 $B/build_$v.txt; rc=2; continue; fi
    # warnings of the new / changed code only (hle_thread.c's older ones are counted by the full suites)
    grep -E "warning" $B/build_$v.txt | grep -E "hle_hangwatch|etr_hangwatch_test|hr_|hang_report|nativeos_thread_ops" | head -20
    rm -rf $B/rt_$v; ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="report_signal_unsafe=0" timeout 120 $B/etr_hangwatch_test_$v $B/rt_$v > $B/out_$v.txt 2>&1; r=$?
    echo "etr_hangwatch_test [$v]: $(grep -E '^etr_hangwatch_test:' $B/out_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|WARNING: ThreadSanitizer" $B/out_$v.txt | head -20; }
done
exit $rc
