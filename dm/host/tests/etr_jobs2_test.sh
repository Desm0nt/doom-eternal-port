#!/bin/bash
# [jobs2 3.12] Host test of dm/host/hle_etr_jobs2.c (pure parts: trampolines, list, A/B phase, the chain census): WSL gcc, x86-64; plain,
# ASan + UBSan. The trampolines for tools/jobs2_loop_check.py (unicorn on main.raw, Windows python) go to $B/tramps.bin.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "tr -d '\r' < <port root>/dm/host/tests/etr_jobs2_test.sh | WT=<port root> bash"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-jobs2}; mkdir -p $B   # owner 26.11: nothing on C:
SRC="$WT/dm/host/tests/etr_jobs2_test.c $WT/dm/host/hle_etr_jobs2.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -fno-omit-frame-pointer -I$WT/dm/host"
rc=0
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
    if ! gcc $D $f -o $B/etr_jobs2_test_$v $SRC > $B/build_$v.txt 2>&1; then echo "etr_jobs2_test [$v]: BUILD FAILED"; head -40 $B/build_$v.txt; rc=2; continue; fi
    grep -E "warning" $B/build_$v.txt | head -20
    ASAN_OPTIONS=detect_leaks=1 timeout 60 $B/etr_jobs2_test_$v $B/tramps.bin > $B/out_$v.txt 2>&1; r=$?
    echo "etr_jobs2_test [$v]: $(grep -E '^etr_jobs2_test:' $B/out_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_$v.txt | head -20; }
done
[ $rc = 0 ] && grep "chain/10s" $B/out_plain.txt | head -1
exit $rc
