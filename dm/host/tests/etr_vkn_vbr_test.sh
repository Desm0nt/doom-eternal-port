#!/bin/bash
# [ETERNAL route B 5.20 V1 2.12] Host tests of the visibility buffer's resolve module (hle_etr_vkn_vbr_spv.c / _ad.c): etr_vkn_vbr_spv_test.c
# plain + ASan (the glue, the 4 fit programs of s66 from the pack: merged as the draw path plans them, fused, spirv-val) and the chain build
# (the pack through the graphics chain first, as on the phone). Run from Git Bash:
#   MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> B=<build dir> bash <(tr -d '\r' < .../dm/host/tests/etr_vkn_vbr_test.sh)"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-vbr}; mkdir -p $B/inc $B/out
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
VAL=${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}/spirv-val.exe
cd "$WT"; rc=0; t=etr_vkn_vbr_spv_test
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include"
SRC="dm/host/hle_etr_vkn_vbr_spv.c dm/host/hle_etr_vkn_vbr_ad.c dm/host/hle_etr_vkn_mrg_spv.c dm/host/hle_etr_vkn_pc16.c"
sv="VBR_VAL=$VAL VBR_TMP=$WT/../work VBR_TMP_WIN=$(wslpath -w "$WT/../work" | tr '\' '/') PACK=$WT/../work/shaders-live65k"
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $SRC > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    env $sv ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^pack" $B/out_${t}_$v.txt | cut -c1-400
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|error:" $B/out_${t}_$v.txt | head -30; }
done
SPV="dm/host/hle_etr_vkn_spv.cpp dm/gfx/vulkan/engine/xbg_spirv_lone.cpp dm/gfx/vulkan/engine/xbg_spirv_warp.cpp dm/gfx/vulkan/engine/xbg_spirv_ldc.cpp dm/gfx/vulkan/engine/xbg_spirv_peep.cpp dm/gfx/vulkan/engine/xbg_spirv_quad.cpp dm/gfx/vulkan/engine/xbg_spirv_temps.cpp dm/gfx/vulkan/engine/xbg_spirv_wide.cpp dm/host/hle_etr_vkn_sh_spv.cpp dm/host/hle_etr_vkn_mp_spv.cpp"
v=chain; o=""
for s in dm/host/tests/$t.c $SRC; do x=$B/c_$(basename $s .c).o; e=""; [ $s = dm/host/tests/$t.c ] && e="-DVBR_CHAIN"; gcc $D $e -c -o $x $s >> $B/build_${t}_$v.txt 2>&1 || { echo "$t [$v]: BUILD FAILED"; tail -20 $B/build_${t}_$v.txt; exit 2; }; o="$o $x"; done
if [ ! -f $B/spv_chain.a ] || [ -n "${REBUILD_CHAIN:-}" ]; then rm -f $B/spv_chain.a; for s in $SPV; do g++ -std=gnu++17 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wno-unused-parameter -Wno-misleading-indentation -Wno-enum-compare -I$B/inc -Idm/android/compat/include -c -o $B/s_$(basename $s .cpp).o $s || exit 2; done; ar rcs $B/spv_chain.a $B/s_*.o; fi
if g++ -no-pie -o $B/${t}_$v $o $B/spv_chain.a -lpthread >> $B/build_${t}_$v.txt 2>&1; then
    env $sv VBR_OUT=$B/out $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^pack" $B/out_${t}_$v.txt | cut -c1-400
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|error:" $B/out_${t}_$v.txt | head -30; }
else echo "$t [$v]: BUILD FAILED"; tail -30 $B/build_${t}_$v.txt; rc=2; fi
# the interpreter: the fused modules of the chain build against their separate stages (plain + ASan)
t=etr_vkn_vbr_interp_test
for v in plain asan; do
    f="-O2"; [ $v = asan ] && f="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! g++ -std=gnu++17 -g $f -Wall -Wno-unused-function -Wno-unused-parameter -o $B/${t}_$v dm/host/tests/$t.cpp > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -30 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -5
    VBR_OUT=$B/out ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(interp|deriv)" $B/out_${t}_$v.txt | grep -v "case" | cut -c1-300
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|case" $B/out_${t}_$v.txt | head -20; }
done
echo "etr_vkn_vbr_test.sh rc $rc"; exit $rc
