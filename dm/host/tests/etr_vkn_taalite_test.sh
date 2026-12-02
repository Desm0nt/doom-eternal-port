#!/bin/bash
# [ETERNAL route B, roadmap 5.7 2.12] Host test of DM_VK_NATIVE_TAALITE:
#   etr_vkn_taalite_test.cpp  our modules against the player's translated ones in the SPIR-V interpreter (both packs: work/shaders-precise/deploy
#                             = the phone's, work/shaders-live65k), the tables, the interface check, the chain of hle_etr_vkn_spv.cpp (plain);
#                             plain (+ chain) and ASan + UBSan
#   etr_vkn_taalite_drv_test.c the driver side (hle_etr_vkn_taalite.c: the module swap, =2 dispatch + comparison) on the mock's journal +
#                             validator; plain, ASan + UBSan, TSan
#   gen.py                    hle_etr_vkn_taalite_spv.inc is current (regenerated into $B and compared); spirv-val over our modules, their
#                             form after the chain and their compute form (=2)
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> B=<build dir> bash <(tr -d '\r' < .../dm/host/tests/etr_vkn_taalite_test.sh)"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-taalite}; mkdir -p $B/inc
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
PACK=${PACK:-$WT/../work/shaders-precise/deploy}; [ -d "$PACK" ] || PACK=""
PACK2=${PACK2:-$WT/../work/shaders-live65k}; [ -d "$PACK2" ] || PACK2=""
cd "$WT"; rc=0
OUT=$B/tl_out; rm -rf $OUT; mkdir -p $OUT
SPV="dm/host/hle_etr_vkn_spv.cpp dm/gfx/vulkan/engine/xbg_spirv_lone.cpp dm/gfx/vulkan/engine/xbg_spirv_warp.cpp dm/gfx/vulkan/engine/xbg_spirv_ldc.cpp dm/gfx/vulkan/engine/xbg_spirv_peep.cpp dm/gfx/vulkan/engine/xbg_spirv_quad.cpp dm/gfx/vulkan/engine/xbg_spirv_temps.cpp dm/gfx/vulkan/engine/xbg_spirv_wide.cpp dm/host/hle_etr_vkn_sh_spv.cpp dm/host/hle_etr_vkn_mp_spv.cpp"
t=etr_vkn_taalite_test
for v in plain asan; do
    f="-O2"; [ $v = asan ] && f="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    ch=""; src="dm/host/tests/$t.cpp"
    [ $v = plain ] && { ch="-DTL_CHAIN -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -I$B/inc -Idm/android/compat/include"; src="$src $SPV"; }
    gcc -std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter $f -c dm/host/hle_etr_vkn_taalite_spv.c -o $B/tl_spv_$v.o > $B/build_tlspv_$v.txt 2>&1 &&
    gcc -std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter $f -c dm/host/hle_etr_vkn_post_spv.c -o $B/tl_post_$v.o >> $B/build_tlspv_$v.txt 2>&1 ||
        { echo "$t [$v]: BUILD FAILED (C)"; head -30 $B/build_tlspv_$v.txt; rc=2; continue; }
    if ! g++ -std=gnu++17 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter -Wno-misleading-indentation -Wno-enum-compare $ch $f -no-pie -o $B/${t}_$v $src $B/tl_spv_$v.o $B/tl_post_$v.o -lpthread > $B/build_${t}_$v.txt 2>&1; then
        echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    cat $B/build_tlspv_$v.txt $B/build_${t}_$v.txt | grep -i warning | grep -vE "dm/gfx/vulkan/engine|vkn_policy.h" | head -10
    s=300; o=$OUT; [ $v = asan ] && { s=40; o=""; }
    ASAN_OPTIONS=detect_leaks=0 TL_PACK="$PACK" TL_PACK2="$PACK2" TL_SEEDS=$s TL_OUT="$o" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(module|interp|chain|pack)" $B/out_${t}_$v.txt | cut -c1-700
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
done
# the driver side
t=etr_vkn_taalite_drv_test
if [ -f dm/host/tests/$t.c ]; then
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include"
DSRC="dm/host/hle_etr_vkn_taalite.c dm/host/hle_etr_vkn_taalite_spv.c dm/host/hle_etr_vkn_post_spv.c dm/gfx/vkn/vkn_mtf.c dm/gfx/vkn/vkn_rpass.c dm/gfx/vkn/vkn_mt.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c dm/gfx/vkn/vkn_pso.c dm/gfx/vkn/vkn_sync.c"
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $DSRC -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -v vkn_mock_vk.h | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(census|verify):" $B/out_${t}_$v.txt | cut -c1-500
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|VALIDATION|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
fi
# the generated words are current
mkdir -p $B/gen; if command -v python3 > /dev/null && TAALITE_TMP=$B python3 dm/host/tests/taalite/gen.py $B/gen > /dev/null 2>$B/gen.txt; then
    for g in hle_etr_vkn_taalite_spv.inc hle_etr_vkn_taalite_cmp.inc; do
        if cmp -s <(tr -d '\r' < $B/gen/$g) <(tr -d '\r' < dm/host/$g); then echo "gen: dm/host/$g is current"
        else echo "gen: DIFFERS from dm/host/$g (regenerate: python dm/host/tests/taalite/gen.py)"; rc=1; fi
    done
else echo "gen: not run ($(head -c 300 $B/gen.txt))"; fi
VAL=${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}/spirv-val.exe
if [ -x $VAL ] && command -v wslpath > /dev/null; then
    nv=0; nbad=0; for m in $OUT/*.spv; do [ -f "$m" ] || continue; nv=$((nv + 1)); cp "$m" "$WT/../work/tl_val_$$.spv" 2>/dev/null || continue
        if ! $VAL --target-env vulkan1.1 "$(wslpath -w "$WT/../work/tl_val_$$.spv")" > $B/val.txt 2>&1; then nbad=$((nbad + 1)); echo "spirv-val: $(basename $m) INVALID"; head -5 $B/val.txt; rc=1; fi; done
    rm -f "$WT/../work/tl_val_$$.spv"; echo "spirv-val (vulkan1.1, 5.7): $nv modules, $nbad invalid"
else echo "spirv-val (5.7): not found, skipped"; fi
echo "etr_vkn_taalite_test rc $rc"
exit $rc
