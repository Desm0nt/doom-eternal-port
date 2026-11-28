#!/bin/bash
# [ETERNAL route B dl 28.11] The host test of SET0FAST / DIRECTDRAW only (owner 28.11: run what a change touches): etr_vkn_dl_test (the draw
# stack + hle_etr_vkn_wrap.c), plain (with the benches), ASan + UBSan, TSan. The other tests the change touches: etr_vkn_draw_test,
# etr_vkn_drawfast_test (ETR_ONLY in etr_vkn_test.sh), etr_vkn_wrap_test (LS_ONLY in etr_vkn_loop_shade_test.sh).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c 'tr -d "\r" < .../src-dl/dm/host/tests/etr_vkn_dl_test.sh > /tmp/dl.sh; WT=... B=.../work/hosttest-dl bash /tmp/dl.sh'
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-dl}; mkdir -p $B/inc   # owner 26.11: nothing on C:
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
cd "$WT"
COMMON=$(sed -n 's/^COMMON="\(\$COMMON \)\?\([^"]*\)".*/\2/p' dm/host/tests/etr_vkn_test.sh | tr -d '\r' | tr '\n' ' ')
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include"
rc=0; t=etr_vkn_dl_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON dm/host/hle_etr_vkn_wrap.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $v = plain ] && grep -E "^(journal|BENCH)|set0 \[dl\] DM|TWSTATS" $B/out_${t}_plain.txt | cut -c1-300
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
echo "etr_vkn_dl_test.sh rc $rc"
exit $rc
