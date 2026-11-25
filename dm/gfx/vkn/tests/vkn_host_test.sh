#!/bin/bash
# [ETERNAL route B] Host tests of the shared native Vulkan core (dm/gfx/vkn) as this port builds it (DM_VKN_CORE): vkn_core_test.c three
# times - plain (-O1 -g), ASan + UBSan, TSan (the 5-thread arena / retire / upload part). WSL gcc, as DOS2 builds its vkn tests (Windows
# clang has no pthread.h); the NDK's Vulkan headers only. The tree is copied into the Linux file system first (gcc's #pragma once is
# not reliable on /mnt drives).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/gfx/vkn/tests/vkn_host_test.sh
# Env: WT = the worktree (/mnt/<drive>/... form; default: the one this script is in), B = the build directory (default ~/vkn-etr-test).
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../../.." && pwd)}
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
B=${B:-$HOME/vkn-etr-test}; mkdir -p $B/inc $B/src
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
rm -rf $B/src/dm; mkdir -p $B/src/dm/gfx $B/src/dm/host
cp -r "$WT/dm/gfx/vkn" $B/src/dm/gfx/
cp "$WT"/dm/host/hle_etr_vkn_mode.h $B/src/dm/host/
cd $B/src
SRC="dm/gfx/vkn/tests/vkn_core_test.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mirror.c dm/gfx/vkn/vkn_astc.c"
D="-std=c11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I$B/inc"
rc=0
run() {   # name, extra flags, environment
    local n=$1 f=$2; shift 2
    if ! gcc $D $f -o $B/vkn_core_test_$n $SRC -lpthread -lm > $B/build_$n.txt 2>&1; then echo "vkn_core_test [$n]: BUILD FAILED"; cat $B/build_$n.txt | head -30; rc=2; return; fi
    grep -i "warning" $B/build_$n.txt | head -10
    env "$@" $B/vkn_core_test_$n > $B/out_$n.txt 2>&1; local r=$?
    echo "vkn_core_test [$n]: $(grep 'vkn_core_test:' $B/out_$n.txt | tail -1) (exit $r)"
    if [ $r -ne 0 ]; then rc=1; grep -E "^FAIL|ERROR|WARNING: ThreadSanitizer|runtime error|mock error" $B/out_$n.txt | head -20; fi
}
run plain "-O1"
run asan "-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined" ASAN_OPTIONS=detect_leaks=0
run tsan "-O1 -fsanitize=thread" TSAN_OPTIONS=halt_on_error=1
echo "vkn_host_test rc $rc"
exit $rc
