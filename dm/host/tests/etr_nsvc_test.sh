#!/bin/bash
# [ETERNAL 6.2, 3.12] Host tests of DM_NATIVE_SVC (hle_nsvc.c): etr_nsvc_test.c with the real handlers (hle_svc.c - a copy with its arm64
# counter reads made constants -, hle_thread.c, hle_nativeos.c, hle_os.c + hle_ntime.c, hle_svc_census.c); plain, ASan + UBSan, TSan;
# modes eq / det / hold (see the test). The arm64 entry and the block rewrite: python nsvc_emu.py <libdm.so> <sdk.patched.bin> <sdk.gates.tsv>
# (unicorn, Windows Python; NSVC_SO / NSVC_IMG below run it from here when python3 has unicorn). WSL gcc, x86-64.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "tr -d '\r' < <port root>/dm/host/tests/etr_nsvc_test.sh | WT=<port root> bash"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-s62/nsvc}; mkdir -p $B/tmp; export TMPDIR=$B/tmp   # owner 26.11: nothing on C: (the WSL home lives on C:)
IMG=${NSVC_IMG:-$WT/../work/patched/sdk.patched.bin}
rm -rf $B/src; mkdir -p $B/src/dm/android/compat; cp -r "$WT/dm/host" $B/src/dm/; cp -r "$WT/dm/android/compat/include" $B/src/dm/android/compat/
cd $B/src
sed -E 's/__asm__ volatile\("mrs %0, cnt(vct|frq)_el0" : "=r"\(([a-z_0-9]+)\)\);/\2 = 19200000;/g' dm/host/hle_svc.c > dm/host/hle_svc_x86.c
SRC="dm/host/tests/etr_nsvc_test.c dm/host/hle_nsvc.c dm/host/hle_svc_census.c dm/host/hle_svc_x86.c dm/host/hle_thread.c dm/host/hle_nativeos.c dm/host/hle_os.c dm/host/hle_ntime.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-format -Wno-sign-compare -fno-omit-frame-pointer -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -o $B/etr_nsvc_test_$v $SRC -lpthread > $B/build_$v.txt 2>&1; then echo "etr_nsvc_test [$v]: BUILD FAILED"; grep -E "error|undefined" $B/build_$v.txt | head -30; rc=2; continue; fi
    grep -E "warning" $B/build_$v.txt | grep -E "hle_nsvc|hle_svc_census|etr_nsvc_test" | head -10
    for m in eq det hold; do
        ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" timeout 300 $B/etr_nsvc_test_$v $m $IMG > $B/out_${v}_$m.txt 2>&1; r=$?
        echo "etr_nsvc_test [$v, $m]: $(grep -E '^etr_nsvc_test' $B/out_${v}_$m.txt) (exit $r)"
        [ $v = plain ] && [ $m = eq ] && grep -E "\[os\] (gate|svc direct)/10s" $B/out_${v}_$m.txt | cut -c1-400
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|FATAL|runtime error|ERROR|WARNING: ThreadSanitizer" $B/out_${v}_$m.txt | head -20; }
    done
done
echo "etr_nsvc_test.sh rc $rc"
exit $rc
