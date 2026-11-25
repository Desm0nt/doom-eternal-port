#!/bin/bash
# [ETERNAL route B] Host test of dm/host/hle_etr_vkn.c (+ _stack.c, the core's vkn_core.c for the mode word): WSL gcc, plain and
# ASan + UBSan. Vulkan is not linked (no device here: dm_vk_handles is absent, the core never calls it).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/host/tests/etr_vkn_test.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
B=${B:-$HOME/etr-vkn-test}; mkdir -p $B/inc
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
rm -rf $B/src; mkdir -p $B/src/dm/gfx $B/src/dm/android/compat
cp -r "$WT/dm/host" $B/src/dm/; cp -r "$WT/dm/gfx/vkn" $B/src/dm/gfx/; cp -r "$WT/dm/android/compat/include" $B/src/dm/android/compat/
cd $B/src
SRC="dm/host/tests/etr_vkn_test.c dm/host/hle_etr_vkn.c dm/host/hle_etr_vkn_stack.c dm/gfx/vkn/vkn_core.c"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc $D $f -no-pie -o $B/etr_vkn_test_$v $SRC -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_$v.txt 2>&1; then echo "etr_vkn_test [$v]: BUILD FAILED"; head -40 $B/build_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 $B/etr_vkn_test_$v > $B/out_$v.txt 2>&1; r=$?
    echo "etr_vkn_test [$v]: $(tail -1 $B/out_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "^FAIL|runtime error|ERROR" $B/out_$v.txt | head -20; }
done
echo "etr_vkn_test rc $rc"
exit $rc
