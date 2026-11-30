#!/bin/bash
# [ETERNAL route B, 5.4b 30.11] Host test of hle_etr_vkn_vslite.c (DM_VK_NATIVE_VSLITE, light vertex modules): etr_vkn_vslite_test.cpp -
# fixtures (tests/vslite/*.spvasm assembled with spirv-as + sed variants), the census, the packs through the phone's graphics chain
# (PACK = work/shaders-live65k, PACK2 = the phone's work/shaders-precise/deploy; NAMES pairs each vertex bundle with its program's fragment one).
# Plain (fixtures + census + packs), ASan + UBSan and TSan (fixtures + census). spirv-val over every light module written (fixtures and the
# first VSL_VAL of each pack). KEYS (comma list): <key>.full.spv / <key>.lite.spv into $B/vsl_out for tu_stats.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> B=<build dir> bash <(tr -d '\r' < .../dm/host/tests/etr_vkn_vslite_test.sh)"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-vslite}; mkdir -p $B/inc
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
SDK=${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}
PACK=${PACK:-$WT/../work/shaders-live65k}; [ -d "$PACK" ] || PACK=""
PACK2=${PACK2:-$WT/../work/shaders-precise/deploy}; [ -d "$PACK2" ] || PACK2=""
NAMES=${NAMES:-$WT/../work/shaders-nx/shaders.tsv}; [ -f "$NAMES" ] || NAMES=""
cd "$WT"; rc=0; t=etr_vkn_vslite_test
FX=$B/vsl_fx; OUT=$B/vsl_out; rm -rf $FX $OUT; mkdir -p $FX $OUT
# the fixtures and their variants (spirv-as needs Windows paths; the work tree is on G:)
TMPD=$WT/../work/vsl_tmp; rm -rf $TMPD; mkdir -p $TMPD
S=dm/host/tests/vslite
tr -d '\r' < $S/vs_basic.spvasm > $TMPD/vs_basic.spvasm
sed '/OpMemberDecorate %PV 0 Invariant/d' $TMPD/vs_basic.spvasm > $TMPD/vs_noinv.spvasm
sed -e '/OpMemberDecorate %PV 0 Invariant/d' -e 's/^\( *\)OpDecorate %ubo DescriptorSet 0/\1OpDecorate %m NoContraction\n\1OpDecorate %p NoContraction\n&/' $TMPD/vs_basic.spvasm > $TMPD/vs_nocontr.spvasm
sed 's/%out0 %out1 %pv$/%out0 %out1 %pv %ubo/' $TMPD/vs_basic.spvasm > $TMPD/vs_v15.spvasm
sed 's/^\( *\)%a = OpLoad %v4float %in0/&\n\1%cp = OpCopyObject %ptr_O_v4 %out1/' $TMPD/vs_basic.spvasm > $TMPD/vs_copy.spvasm
for f in vs_readback vs_block fs_in; do tr -d '\r' < $S/$f.spvasm > $TMPD/$f.spvasm; done
sed '/OpDecorate %i2 Location 2/d' $TMPD/fs_in.spvasm > $TMPD/fs_blk.spvasm
for f in $TMPD/*.spvasm; do
    n=$(basename $f .spvasm); env=vulkan1.1; [ $n = vs_v15 ] && env=vulkan1.2
    if ! $SDK/spirv-as.exe --target-env $env "$(wslpath -w $f)" -o "$(wslpath -w $TMPD/$n.spv)" > $B/as_$n.txt 2>&1; then echo "spirv-as $n FAILED"; cat $B/as_$n.txt; rc=2; fi
    [ $n = fs_blk ] || if ! $SDK/spirv-val.exe --target-env $env "$(wslpath -w $TMPD/$n.spv)" > $B/val_$n.txt 2>&1; then echo "spirv-val fixture $n INVALID"; head -5 $B/val_$n.txt; rc=2; fi   # (fs_blk: invalid on purpose - an input without Location)
    cp $TMPD/$n.spv $FX/ 2>/dev/null
done
SPV="dm/host/hle_etr_vkn_spv.cpp dm/gfx/vulkan/engine/xbg_spirv_lone.cpp dm/gfx/vulkan/engine/xbg_spirv_warp.cpp dm/gfx/vulkan/engine/xbg_spirv_ldc.cpp dm/gfx/vulkan/engine/xbg_spirv_peep.cpp dm/gfx/vulkan/engine/xbg_spirv_quad.cpp dm/gfx/vulkan/engine/xbg_spirv_temps.cpp dm/gfx/vulkan/engine/xbg_spirv_wide.cpp dm/host/hle_etr_vkn_sh_spv.cpp dm/host/hle_etr_vkn_mp_spv.cpp"
D="-D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -I$B/inc -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include -g -Wall -Wextra -Wno-unused-parameter"
for v in plain asan tsan; do
    f="-O2"; [ $v = asan ] && f="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-O1 -fsanitize=thread"
    ch=""; src="dm/host/tests/$t.cpp $B/vslite_$v.o"
    [ $v = plain ] && { ch="-DVSL_CHAIN"; src="$src $SPV"; }
    if ! gcc -std=gnu11 $D $f -c -o $B/vslite_$v.o dm/host/hle_etr_vkn_vslite.c > $B/build_vslite_$v.txt 2>&1 ||
       ! g++ -std=gnu++17 $D -Wno-misleading-indentation -Wno-enum-compare $ch $f -no-pie -o $B/${t}_$v $src -lpthread >> $B/build_vslite_$v.txt 2>&1; then
        echo "$t [$v]: BUILD FAILED"; head -40 $B/build_vslite_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_vslite_$v.txt | grep -vE "dm/gfx/vulkan/engine|vkn_policy.h|hle_etr_vkn_spv.cpp|hle_etr_vkn_sh_spv|hle_etr_vkn_mp_spv" | head -10
    pk=""; pk2=""; nm=""; [ $v = plain ] && { pk="$PACK"; pk2="$PACK2"; nm="$NAMES"; }
    env ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" VSL_FX=$FX VSL_OUT=$OUT VSL_PACK="$pk" VSL_PACK2="$pk2" VSL_NAMES="$nm" VSL_TSV=$B/vsl \
        VSL_KEYS="${KEYS:-}" VSL_VAL=${VSL_VAL:-300} $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(pack|census|  )" $B/out_${t}_$v.txt | cut -c1-700
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
if [ -x $SDK/spirv-val.exe ]; then
    nv=0; nbad=0
    for m in $OUT/*.spv; do
        [ -f "$m" ] || continue; case $m in *.full.spv) continue ;; esac
        env=vulkan1.1; case $(basename $m) in fx_v15*) env=vulkan1.2 ;; esac
        nv=$((nv + 1)); cp "$m" $TMPD/val.spv
        if ! $SDK/spirv-val.exe --target-env $env "$(wslpath -w $TMPD/val.spv)" > $B/val.txt 2>&1; then nbad=$((nbad + 1)); echo "spirv-val: $(basename $m) INVALID"; head -5 $B/val.txt; rc=1; fi
    done
    echo "spirv-val (5.4b): $nv light modules, $nbad invalid"
else echo "spirv-val (5.4b): not found, skipped"; fi
rm -rf $TMPD
echo "etr_vkn_vslite_test rc $rc"
exit $rc
