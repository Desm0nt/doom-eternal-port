#!/bin/bash
# [relmods 3.12, port-common start-files-check] Host test of dm/android/etr_start_check.h (DOOM Eternal's start check): WSL gcc, x86-64;
# plain and ASan + UBSan (gcc's format-truncation guesses and the module header's indentation warning off); the scratch folders live under the build dir (owner 26.11: nothing on C:, the WSL home is on C:).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "tr -d '\r' < <port root>/dm/android/tests/etr_start_check_test.sh | WT=<port root> bash"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-relmods/start}; mkdir -p $B
D="-std=gnu11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Wno-unused-function -Wno-unused-result -Wno-format-truncation -Wno-misleading-indentation -I$WT/dm/android"
rc=0
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
    if ! gcc $D $f -o $B/etr_start_check_test_$v $WT/dm/android/tests/etr_start_check_test.c > $B/build_$v.txt 2>&1; then echo "etr_start_check_test [$v]: BUILD FAILED"; head -30 $B/build_$v.txt; rc=2; continue; fi
    grep -E "warning" $B/build_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=1 timeout 60 $B/etr_start_check_test_$v $B/scratch_$v > $B/out_$v.txt 2>&1; r=$?
    echo "etr_start_check_test [$v]: $(grep -E '^etr_start_check_test:' $B/out_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_$v.txt | head -20; }
    rm -rf $B/scratch_$v
done
exit $rc
