#!/bin/bash
# [dup 3.12] Host test of hle_etr_dup.c + hle_etr_jobprof.c: WSL gcc, x86-64; plain, ASan + UBSan, TSan. Writes the trampoline page
# the unicorn reference (etr_dup_tc_ref.py, Windows python with unicorn) runs against the game's block: $B/tc_page.bin.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "tr -d '\r' < <port root>/dm/host/tests/etr_dup_test.sh | WT=<port root> bash"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-dup}; mkdir -p $B   # owner 26.11: nothing on C: (the WSL home lives on C:)
rm -rf $B/src; mkdir -p $B/src/dm/android/compat; cp -r "$WT/dm/host" $B/src/dm/; cp -r "$WT/dm/android/compat/include" $B/src/dm/android/compat/
cd $B/src
SRC="dm/host/tests/etr_dup_test.c dm/host/hle_etr_dup.c dm/host/hle_etr_jobprof.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_HOST_TEST=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -fno-omit-frame-pointer -rdynamic -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -o $B/etr_dup_test_$v $SRC -lpthread > $B/build_$v.txt 2>&1; then echo "etr_dup_test [$v]: BUILD FAILED"; head -40 $B/build_$v.txt; rc=2; continue; fi
    grep -E "warning" $B/build_$v.txt | grep -E "hle_etr_dup|hle_etr_jobprof|etr_dup_test" | head -20
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="report_signal_unsafe=0" timeout 120 $B/etr_dup_test_$v $B/page_$v > $B/out_$v.txt 2>&1; r=$?
    echo "etr_dup_test [$v]: $(grep -E '^etr_dup_test:' $B/out_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|WARNING: ThreadSanitizer" $B/out_$v.txt | head -20; }
done
cp -f $B/page_plain/tc_page.bin $B/tc_page.bin 2>/dev/null
exit $rc
