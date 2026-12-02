#!/bin/bash
# [ETERNAL route B, roadmap 7.1 / 7.2 3.12] Host test of DM_VK_NATIVE_GATHEREXT (modules for a device without shaderImageGatherExtended):
#   etr_vkn_gext_test.cpp      the lowering: our TAA module and every bundle of the pack (work/shaders-precise/deploy), the interpreter
#                              comparison (the same bits), refusals; plain and ASan + UBSan
#   etr_vkn_gext_drv_test.c    the driver side through vkn_module_create on the mock: the decision by switch and feature, threads;
#                              plain, ASan + UBSan, TSan
#   spirv-val                  the lowered modules (the gather ones, ours, a sample of plain ones), vulkan1.1
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> B=<build dir> bash <(tr -d '\r' < .../dm/host/tests/etr_vkn_gext_test.sh)"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-gext}; mkdir -p $B/inc
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
PACK=${PACK:-$WT/../work/shaders-precise/deploy}; [ -d "$PACK" ] || PACK=""
cd "$WT"; rc=0
OUT=$B/gx_out; rm -rf $OUT; mkdir -p $OUT
t=etr_vkn_gext_test
for v in plain asan; do
    f="-O2"; [ $v = asan ] && f="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    gcc -std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter $f -c dm/host/hle_etr_vkn_gext_spv.c -o $B/gx_spv_$v.o > $B/build_gxspv_$v.txt 2>&1 &&
    gcc -std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter $f -c dm/host/hle_etr_vkn_taalite_spv.c -o $B/gx_tl_$v.o >> $B/build_gxspv_$v.txt 2>&1 ||
        { echo "$t [$v]: BUILD FAILED (C)"; head -30 $B/build_gxspv_$v.txt; rc=2; continue; }
    if ! g++ -std=gnu++17 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter -Wno-misleading-indentation $f -no-pie -o $B/${t}_$v dm/host/tests/$t.cpp $B/gx_spv_$v.o $B/gx_tl_$v.o -lpthread > $B/build_${t}_$v.txt 2>&1; then
        echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    cat $B/build_gxspv_$v.txt $B/build_${t}_$v.txt | grep -i warning | head -10
    s=64; o=$OUT; [ $v = asan ] && { s=8; o=""; }
    ASAN_OPTIONS=detect_leaks=1 GX_PACK="$PACK" GX_SEEDS=$s GX_OUT="$o" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(ours|pack)" $B/out_${t}_$v.txt | cut -c1-400
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|differs|not runnable" $B/out_${t}_$v.txt | head -30; }
done
t=etr_vkn_gext_drv_test
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include"
DSRC="dm/host/hle_etr_vkn_gext.c dm/host/hle_etr_vkn_gext_spv.c dm/host/hle_etr_vkn_taalite_spv.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c dm/gfx/vkn/vkn_sync.c"
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $DSRC -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -v vkn_mock_vk.h | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "gather-extended" $B/out_${t}_$v.txt | head -3 | cut -c1-400
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|VALIDATION|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
VAL=${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}/spirv-val.exe
if [ -x $VAL ] && command -v wslpath > /dev/null; then
    nv=0; nbad=0; for m in $OUT/*.spv; do [ -f "$m" ] || continue; nv=$((nv + 1)); cp "$m" "$WT/../work/gx_val_$$.spv" 2>/dev/null || continue
        if ! $VAL --target-env vulkan1.1 "$(wslpath -w "$WT/../work/gx_val_$$.spv")" > $B/val.txt 2>&1; then nbad=$((nbad + 1)); echo "spirv-val: $(basename $m) INVALID"; head -5 $B/val.txt; rc=1; fi; done
    rm -f "$WT/../work/gx_val_$$.spv"; echo "spirv-val (vulkan1.1, 7.1/7.2): $nv modules, $nbad invalid"
else echo "spirv-val (7.1/7.2): not found, skipped"; fi
echo "etr_vkn_gext_test rc $rc"
exit $rc
