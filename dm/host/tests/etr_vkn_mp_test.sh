#!/bin/bash
# [ETERNAL route B, 4.8] Host test of hle_etr_vkn_mp_spv.cpp (RelaxedPrecision on the colour math): etr_vkn_mp_test.cpp - fixtures,
# the interpreter, the packs (census, interpreter verdicts, the table MP_TSV) and the chain (each pack through the graphics chain of
# hle_etr_vkn_spv.cpp with DM_VK_NATIVE_MEDIUMP=1: only allow-listed modules marked, judged again on the final module).
# Packs: work/shaders-live65k (PACK) and the phone's work/shaders-precise/deploy (PACK2; the same keys, other NoContraction decorations).
# Plain (packs + chain), ASan + UBSan (fixtures + every 10th module of PACK), TSan (fixtures). spirv-val (vulkan1.1) over the written modules.
# The allow list is regenerated from both tables into $B and compared with dm/host/hle_etr_vkn_mp_allow.inc. Several minutes.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> B=<build dir> bash <(tr -d '\r' < .../dm/host/tests/etr_vkn_mp_test.sh)"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-mp}; mkdir -p $B/inc
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
PACK=${PACK:-$WT/../work/shaders-live65k}; [ -d "$PACK" ] || PACK=""
PACK2=${PACK2:-$WT/../work/shaders-precise/deploy}; [ -d "$PACK2" ] || PACK2=""
cd "$WT"; rc=0; t=etr_vkn_mp_test
OUT=$B/mp_out; rm -rf $OUT; mkdir -p $OUT
SPV="dm/host/hle_etr_vkn_spv.cpp dm/gfx/vulkan/engine/xbg_spirv_lone.cpp dm/gfx/vulkan/engine/xbg_spirv_warp.cpp dm/gfx/vulkan/engine/xbg_spirv_ldc.cpp dm/gfx/vulkan/engine/xbg_spirv_peep.cpp dm/gfx/vulkan/engine/xbg_spirv_quad.cpp dm/gfx/vulkan/engine/xbg_spirv_temps.cpp dm/gfx/vulkan/engine/xbg_spirv_wide.cpp dm/host/hle_etr_vkn_sh_spv.cpp"
runone() {   # variant, pack, every, table tag
    env ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" ETR_MP_PACK="$2" MP_EVERY=$3 MP_SAMPLES=8 MP_TSV=$B/mp_$4.tsv MP_DENY=$B/mp_deny_$4.txt MP_OUT=$OUT \
        $B/${t}_$1 > $B/out_${t}_$4.txt 2>&1; local r=$?
    echo "$t [$4]: $(tail -1 $B/out_${t}_$4.txt) (exit $r)"; [ $1 = plain ] && grep -E "^(pack|chain)" $B/out_${t}_$4.txt | cut -c1-600
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$4.txt | head -30; }
}
for v in plain asan tsan; do
    f="-O2"; [ $v = asan ] && f="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-O1 -fsanitize=thread"
    ch=""; src="dm/host/tests/$t.cpp dm/host/hle_etr_vkn_mp_spv.cpp"
    [ $v = plain ] && { ch="-DMP_CHAIN -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -I$B/inc -Idm/android/compat/include"; src="$src $SPV"; }
    if ! g++ -std=gnu++17 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter -Wno-misleading-indentation -Wno-enum-compare $ch $f -no-pie -o $B/${t}_$v $src -lpthread > $B/build_${t}_$v.txt 2>&1; then
        echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -vE "dm/gfx/vulkan/engine|vkn_policy.h" | head -10
    case $v in
    plain) runone plain "$PACK" 1 live65k; [ -n "$PACK2" ] && runone plain "$PACK2" 1 precise ;;
    asan) runone asan "$PACK" 10 asan ;;
    tsan) runone tsan "" 1 tsan ;;
    esac
done
tabs=""; for x in live65k precise; do [ -f $B/mp_$x.tsv ] && tabs="$tabs $B/mp_$x.tsv"; done
if [ -n "$tabs" ]; then
    python3 dm/host/tests/mp/allow.py $B/mp_allow.inc $tabs > /dev/null
    if cmp -s <(tr -d '\r' < $B/mp_allow.inc) <(tr -d '\r' < dm/host/hle_etr_vkn_mp_allow.inc); then echo "allow list: dm/host/hle_etr_vkn_mp_allow.inc is current ($(grep -c '0x' $B/mp_allow.inc) entries)"
    else echo "allow list: DIFFERS from dm/host/hle_etr_vkn_mp_allow.inc (regenerate: python dm/host/tests/mp/allow.py dm/host/hle_etr_vkn_mp_allow.inc$tabs)"; rc=1; fi
fi
VAL=${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}/spirv-val.exe
if [ -x $VAL ] && command -v wslpath > /dev/null; then
    nv=0; nbad=0; for m in $OUT/*.spv; do [ -f "$m" ] || continue; nv=$((nv + 1)); cp "$m" "$WT/../work/mp_val.spv" 2>/dev/null || continue
        if ! $VAL --target-env vulkan1.1 "$(wslpath -w "$WT/../work/mp_val.spv")" > $B/val.txt 2>&1; then nbad=$((nbad + 1)); echo "spirv-val: $(basename $m) INVALID"; head -5 $B/val.txt; rc=1; fi; done
    rm -f "$WT/../work/mp_val.spv"; echo "spirv-val (vulkan1.1, 4.8): $nv decorated modules, $nbad invalid"
else echo "spirv-val (4.8): not found, skipped"; fi
echo "etr_vkn_mp_test rc $rc"
exit $rc
