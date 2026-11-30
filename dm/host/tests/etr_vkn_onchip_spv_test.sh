#!/bin/bash
# [ETERNAL route B, 5.3а 30.11] Host test of hle_etr_vkn_onchip_spv.c (texelFetch of the own pixel -> subpassLoad): etr_vkn_onchip_spv_test.cpp -
# fixtures (tests/onchip, gen.sh), the interpreter's equivalence, the live light module (LIVE, default work/shader-study/tmp/chained/
# 4d47d50a08522a1c.spv when present). Plain, ASan + UBSan, TSan; spirv-val (vulkan1.1, the Vulkan SDK of the host) over every rewritten module.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> B=<build dir> bash <(tr -d '\r' < .../dm/host/tests/etr_vkn_onchip_spv_test.sh)"
set -u
WT=${WT:-$(cd "$(dirname "$0")/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-onchip}; mkdir -p $B
LIVE=${LIVE:-$WT/../work/shader-study/tmp/chained/4d47d50a08522a1c.spv}; [ -f "$LIVE" ] || LIVE=""
SDK=${SDK:-${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}}
cd "$WT"; rc=0; t=etr_vkn_onchip_spv_test
OUT=$B/onchip_out; rm -rf $OUT; mkdir -p $OUT
for v in plain asan tsan; do
    f="-O1"; [ $v = asan ] && f="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-O1 -fsanitize=thread"
    if ! gcc -std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter $f -c -o $B/onchip_spv_$v.o dm/host/hle_etr_vkn_onchip_spv.c > $B/build_onchip_c_$v.txt 2>&1 ||
       ! g++ -std=gnu++17 -D_GNU_SOURCE -g -Wall -Wextra -Wno-unused-parameter -Wno-misleading-indentation $f -no-pie -o $B/${t}_$v dm/host/tests/$t.cpp $B/onchip_spv_$v.o -lpthread > $B/build_${t}_$v.txt 2>&1; then
        echo "$t [$v]: BUILD FAILED"; cat $B/build_onchip_c_$v.txt $B/build_${t}_$v.txt | head -40; rc=2; continue; fi
    cat $B/build_onchip_c_$v.txt $B/build_${t}_$v.txt | grep -i warning | head -10
    env ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" ETR_ONCHIP_LIVE="$LIVE" ONCHIP_OUT=$OUT $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "rewrite|interpreter|negative" $B/out_${t}_$v.txt | cut -c1-300
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
if [ -x $SDK/spirv-val.exe ]; then
    n=0; for s in $OUT/*.spv; do [ -f "$s" ] || continue; n=$((n + 1))
        if ! $SDK/spirv-val.exe --target-env vulkan1.1 "$(wslpath -w $s)" > $B/val_$(basename $s .spv).txt 2>&1; then echo "spirv-val $(basename $s) INVALID"; head -8 $B/val_$(basename $s .spv).txt; rc=2; fi
    done
    echo "spirv-val: $n rewritten module(s) checked"
else echo "spirv-val: not found at $SDK (skipped)"; fi
echo "etr_vkn_onchip_spv_test.sh rc $rc"
exit $rc
