#!/bin/bash
# [6.1 3.12] Host tests of DM_NATIVE_OS (default on) and its sleep bookkeeping: t_nativeos.c (hle_nativeos.c alone: every primitive, both
# DM_NATIVE_OS_FAST passes, the herd) and etr_nos_test.c (hle_thread.c + hle_nativeos.c + hle_svc_census.c: guest threads, the emulated
# core counts, sleeps without G); plain, ASan + UBSan, TSan; etr_nos_test with DM_NATIVE_OS_FAST and _WAKE both 1, then both 0 (WAKE defaults to 0: an A/B switch). WSL gcc, x86-64.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "tr -d '\r' < <port root>/dm/host/tests/etr_nos_test.sh | WT=<port root> bash"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-s61/nos}; mkdir -p $B   # owner 26.11: nothing on C: (the WSL home lives on C:)
rm -rf $B/src; mkdir -p $B/src/dm/android/compat; cp -r "$WT/dm/host" $B/src/dm/; cp -r "$WT/dm/android/compat/include" $B/src/dm/android/compat/
cd $B/src
rc=0
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    # t_nativeos.c includes hle_nativeos.c
    if ! gcc -std=gnu11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function $f -o $B/t_nativeos_$v dm/host/tests/t_nativeos.c -lpthread > $B/build_t_nativeos_$v.txt 2>&1; then
        echo "t_nativeos [$v]: BUILD FAILED"; head -30 $B/build_t_nativeos_$v.txt; rc=2; continue; fi
    grep -E "warning" $B/build_t_nativeos_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" timeout 300 $B/t_nativeos_$v > $B/out_t_nativeos_$v.txt 2>&1; r=$?
    echo "t_nativeos [$v]: $(grep -E '^\[t\] (ok|FAIL):' $B/out_t_nativeos_$v.txt | tail -1) (exit $r)"
    [ $v = plain ] && grep -E "herd" $B/out_t_nativeos_$v.txt | grep -v FAIL
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|HANG|runtime error|ERROR|WARNING: ThreadSanitizer" $B/out_t_nativeos_$v.txt | head -20; }
    # etr_nos_test.c: hle_thread.c (Eternal) + hle_nativeos.c + hle_svc_census.c
    SRC="dm/host/tests/etr_nos_test.c dm/host/hle_thread.c dm/host/hle_nativeos.c dm/host/hle_svc_census.c"
    D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -fno-omit-frame-pointer -Idm/android/compat/include -Idm/host"
    if ! gcc $D $f -o $B/etr_nos_test_$v $SRC -lpthread > $B/build_etr_nos_$v.txt 2>&1; then echo "etr_nos_test [$v]: BUILD FAILED"; grep -E "error|undefined" $B/build_etr_nos_$v.txt | head -30; rc=2; continue; fi
    grep -E "warning" $B/build_etr_nos_$v.txt | grep -E "hle_svc_census|hle_nativeos|etr_nos_test|vrun|nos_wait|g_census|G_wait|gstat" | head -10
    for fast in 1 0; do
        DM_NATIVE_OS_FAST=$fast DM_NATIVE_OS_WAKE=$fast ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" timeout 300 $B/etr_nos_test_$v > $B/out_etr_nos_${v}_$fast.txt 2>&1; r=$?
        echo "etr_nos_test [$v, FAST=$fast]: $(grep -E '^etr_nos_test' $B/out_etr_nos_${v}_$fast.txt) (exit $r)"
        [ $v = plain ] && grep -E "\[os\] (G|nativeos|gate)/10s" $B/out_etr_nos_${v}_$fast.txt | cut -c1-420
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|FATAL|runtime error|ERROR|WARNING: ThreadSanitizer" $B/out_etr_nos_${v}_$fast.txt | head -20; }
    done
done
echo "etr_nos_test.sh rc $rc"
exit $rc
