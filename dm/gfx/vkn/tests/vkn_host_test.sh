#!/bin/bash
# [ETERNAL route B] Host tests of the shared native Vulkan core (dm/gfx/vkn) as this port builds it (DM_VKN_CORE): vkn_core_test.c three
# times - plain (-O1 -g), ASan + UBSan, TSan (the 5-thread arena / retire / upload part); vkn_pool_test.c (package 1.3: pools, memory
# types, self-tests, page map, 10 threads) and vkn_mt_test.c (package 1.4: recording from 13 contexts on 5 threads, the owner check, the
# lock-free table, the recorder pools) the same three times. WSL gcc, as DOS2 builds its vkn tests (Windows
# clang has no pthread.h); the NDK's Vulkan headers only. The tree is copied into the Linux file system first (gcc's #pragma once is
# not reliable on /mnt drives).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/gfx/vkn/tests/vkn_host_test.sh
# Env: WT = the worktree (/mnt/<drive>/... form; default: the one this script is in), B = the build directory (default ~/vkn-etr-test).
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../../.." && pwd)}
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
B=${B:-$WT/../work/hosttest-vkn}; mkdir -p $B/inc $B/src   # owner 26.11: nothing on C: (the WSL home lives on C:)
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
rm -rf $B/src/dm; mkdir -p $B/src/dm/gfx $B/src/dm/host
cp -r "$WT/dm/gfx/vkn" $B/src/dm/gfx/
cp "$WT"/dm/host/hle_etr_vkn_mode.h $B/src/dm/host/
cd $B/src
SRC="dm/gfx/vkn/tests/vkn_core_test.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mirror.c dm/gfx/vkn/vkn_astc.c"
SRC_POOL="dm/gfx/vkn/tests/vkn_pool_test.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_pool.c dm/gfx/vkn/vkn_pool_st.c"   # [2.11] vkn_pool_st.c
D="-std=c11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I$B/inc"
rc=0
SRC_MT="dm/gfx/vkn/tests/vkn_mt_test.c dm/gfx/vkn/vkn_mt.c dm/gfx/vkn/vkn_core.c"
SRC_HEAP="dm/gfx/vkn/tests/vkn_heap_test.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c"   # [1.5]
SRC_MTF="dm/gfx/vkn/tests/vkn_mtf_test.c dm/gfx/vkn/vkn_mtf.c dm/gfx/vkn/vkn_rpass.c dm/gfx/vkn/vkn_mt.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c"   # [2.1 / 2.4]; [2.8] vkn_mprof*.c (vkn_rpass.c calls the profiler)
SRC_PSO="dm/gfx/vkn/tests/vkn_pso_test.c dm/gfx/vkn/vkn_pso.c dm/gfx/vkn/vkn_core.c"   # [2.2]
SRC_SMOD="dm/gfx/vkn/tests/vkn_smod_test.c dm/gfx/vkn/vkn_smod.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c"   # [1.3 27.11]
SRC_HIZ="dm/gfx/vkn/tests/vkn_hiz_test.c dm/gfx/vkn/vkn_hiz.c dm/gfx/vkn/vkn_core.c"   # [5.4г 1.12] the two-phase pre-pass: pyramid + box test (the test hands the flag buffer)
run() {   # test, name, extra flags, environment
    local t=$1 n=$2 f=$3; shift 3
    local s="$SRC"; [ $t = vkn_pool_test ] && s="$SRC_POOL"; [ $t = vkn_mt_test ] && s="$SRC_MT"; [ $t = vkn_heap_test ] && s="$SRC_HEAP"; [ $t = vkn_mtf_test ] && s="$SRC_MTF"; [ $t = vkn_rplan_test ] && s="${SRC_MTF/vkn_mtf_test.c/vkn_rplan_test.c}"; [ $t = vkn_rodepth_test ] && s="${SRC_MTF/vkn_mtf_test.c/vkn_rodepth_test.c}"; [ $t = vkn_fxpass_test ] && s="${SRC_MTF/vkn_mtf_test.c/vkn_fxpass_test.c}"; [ $t = vkn_onchip_test ] && s="${SRC_MTF/vkn_mtf_test.c/vkn_onchip_test.c}"; [ $t = vkn_pso_test ] && s="$SRC_PSO"; [ $t = vkn_smod_test ] && s="$SRC_SMOD"; [ $t = vkn_hiz_test ] && s="$SRC_HIZ"; [ $t = vkn_present_test ] && s="dm/gfx/vkn/tests/vkn_present_test.c"
    local x=""; grep -q vkn_fail_alloc.h dm/gfx/vkn/tests/$t.c && x="-Wl,--wrap=malloc,--wrap=realloc,--wrap=calloc"   # [5.5f.7] the failing allocator
    if ! gcc $D $f -o $B/${t}_$n $s $x -lpthread -lm > $B/build_${t}_$n.txt 2>&1; then echo "$t [$n]: BUILD FAILED"; cat $B/build_${t}_$n.txt | head -30; rc=2; return; fi
    grep -i "warning" $B/build_${t}_$n.txt | head -10
    env "$@" $B/${t}_$n > $B/out_${t}_$n.txt 2>&1; local r=$?
    echo "$t [$n]: $(grep "$t:" $B/out_${t}_$n.txt | tail -1) (exit $r)"
    [ $t = vkn_mt_test ] && grep -E "^(race|cost):" $B/out_${t}_$n.txt
    if [ $r -ne 0 ]; then rc=1; grep -E "^FAIL|ERROR|WARNING: ThreadSanitizer|runtime error|MOCK ERROR|mock error" $B/out_${t}_$n.txt | head -20; fi
}
for t in ${VKN_ONLY:-vkn_core_test vkn_pool_test vkn_mt_test vkn_heap_test vkn_mtf_test vkn_pso_test vkn_rplan_test vkn_rodepth_test vkn_fxpass_test vkn_onchip_test vkn_smod_test vkn_present_test vkn_hiz_test}; do   # [5.17] vkn_rodepth_test; [5.8] vkn_fxpass_test; [5.3а] vkn_onchip_test; VKN_ONLY = a list of these to run   # [4.2] vkn_rplan_test: the pass plan on the depth model; [1.5 27.11]
    run $t plain "-O1"
    run $t asan "-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined -DVKN_MT_NO_COST" ASAN_OPTIONS=detect_leaks=0
    run $t tsan "-O1 -fsanitize=thread -DVKN_MT_NO_COST" TSAN_OPTIONS=halt_on_error=1
done
echo "vkn_host_test rc $rc"
exit $rc
