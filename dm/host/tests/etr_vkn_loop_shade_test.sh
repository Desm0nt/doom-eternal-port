#!/bin/bash
# [ETERNAL route B 2.4 28.11] The standalone host tests of the own loops and the draw twins only (owner 28.11: run what a change touches):
# etr_vkn_loop_shade_test (hle_etr_vkn_loop_shade.c), etr_vkn_loop_pre_test (hle_etr_vkn_loop_pre.c), etr_vkn_wrap_test (hle_etr_vkn_wrap.c);
# plain, ASan + UBSan, TSan. The fixtures: python dm/host/tests/etr_vkn_loop_shade_ref.py <main.raw> dm/host/tests/etr_vkn_loop_shade_fix.inc 30.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c 'B=<build dir> bash <port root>/dm/host/tests/etr_vkn_loop_shade_test.sh'
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-shade}; mkdir -p $B/inc   # owner 26.11: nothing on C:
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
cd "$WT"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include"
rc=0
for t in ${LS_ONLY:-etr_vkn_loop_shade_test etr_vkn_loop_pre_test etr_vkn_wrap_test}; do
    src=dm/host/hle_${t%_test}.c
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $src -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $v = plain ] && grep -E "^(image|verify|debug|parrec|threads|table|fused|np0)" $B/out_${t}_plain.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
done
echo "etr_vkn_loop_shade_test.sh rc $rc"
exit $rc
