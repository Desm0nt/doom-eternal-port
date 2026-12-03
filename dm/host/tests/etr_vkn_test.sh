#!/bin/bash
# [ETERNAL route B] Host test of dm/host/hle_etr_vkn.c (+ _stack.c, _cmd.c with the core's vkn_mt.c, vkn_core.c for the mode word): WSL gcc,
# plain, ASan + UBSan and TSan (the owner check across two threads). Vulkan is not linked (no device here: dm_vk_handles is absent).
# [1.3] + etr_vkn_pool_test.c: hle_etr_vkn_pool.c on a fake main image with the mock Vulkan (dm/gfx/vkn/tests/vkn_mock_vk.h), plain and ASan.
# [1.5] + etr_vkn_tex_test.c: hle_etr_vkn_tex.c / _create.c the same way (textures, heaps, signals, TEXSIG, reuse, samplers, modules, waits).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/host/tests/etr_vkn_test.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
B=${B:-$WT/../work/hosttest-etr}; mkdir -p $B/inc   # owner 26.11: nothing on C: (the WSL home lives on C:)
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
rm -rf $B/src; mkdir -p $B/src/dm/gfx $B/src/dm/android/compat
cp -r "$WT/dm/host" $B/src/dm/; cp -r "$WT/dm/gfx/vkn" $B/src/dm/gfx/; cp -r "$WT/dm/android/compat/include" $B/src/dm/android/compat/
mkdir -p $B/src/dm/gfx/nvn $B/src/dm/gfx/vulkan/engine; cp -r "$WT/dm/gfx/nvn/include" "$WT"/dm/gfx/nvn/nvn_obj.h "$WT"/dm/gfx/nvn/nvn_tex.h "$WT"/dm/gfx/nvn/nvn_tex.c "$WT"/dm/gfx/nvn/nvn_pace.h $B/src/dm/gfx/nvn/   # [1.5] [pace 26.11] nvn_pace.h
cp "$WT"/dm/gfx/vulkan/engine/xbg_shader_key.c "$WT"/dm/gfx/vulkan/engine/xbg_pipecheck.h $B/src/dm/gfx/vulkan/engine/   # [2.2] xbg_pipecheck.h
mkdir -p $B/src/dm/gfx/tex $B/src/dm/third_party; cp "$WT"/dm/gfx/tex/nvn_deswizzle.[ch] "$WT"/dm/gfx/tex/nvn_bcdec.[ch] $B/src/dm/gfx/tex/; cp -r "$WT/dm/third_party/bcdec" $B/src/dm/third_party/   # [2.12]
cp -r "$WT/dm/third_party/xxhash" $B/src/dm/third_party/   # [acache 3.12] vkn_acache.c (XXH3)
cp "$WT"/dm/gfx/vulkan/engine/xbg_deswizzle_spv.h "$WT"/dm/gfx/vulkan/engine/xbg_deswizzle_math.h $B/src/dm/gfx/vulkan/engine/   # [2.12] the GPU de-swizzle shader
cd $B/src
COMMON="dm/host/hle_etr_vkn.c dm/host/hle_etr_vkn_stack.c dm/host/hle_etr_vkn_cmd.c dm/host/hle_etr_vkn_pool.c dm/host/hle_etr_vkn_tex.c dm/host/hle_etr_vkn_create.c dm/host/hle_etr_vkn_frame.c dm/host/hle_etr_vkn_pass.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mt.c dm/gfx/vkn/vkn_mtf.c dm/gfx/vkn/vkn_rpass.c dm/gfx/vkn/vkn_pool.c dm/gfx/vkn/vkn_heap.c dm/gfx/nvn/nvn_tex.c dm/gfx/vulkan/engine/xbg_shader_key.c dm/host/hle_etr_vkn_state.c dm/gfx/vkn/vkn_pso.c dm/gfx/vkn/vkn_smod.c"   # [2.2] _state.c, vkn_pso.c; [1.3 27.11] vkn_smod.c
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host -Idm/gfx/nvn/include"
COMMON="$COMMON dm/host/hle_etr_vkn_rec_ops.c dm/host/hle_etr_vkn_comp.c dm/gfx/vkn/vkn_sync.c"   # [2.5] hle_etr_vkn.c calls package 2.5
COMMON="$COMMON dm/host/hle_etr_vkn_prof.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c dm/gfx/vkn/vkn_pool_st.c"   # [2.8 / 2.10 / 2.11] the profiler, the dump, the second-buffer pool test
COMMON="$COMMON dm/host/hle_etr_vkn_draw.c"   # [2.3] hle_etr_vkn.c calls package 2.3
COMMON="$COMMON dm/host/hle_etr_vkn_vb1.c"   # [1.4 27.11] vertex streams once per buffer (the draws call it)
COMMON="$COMMON dm/host/hle_etr_vkn_vis.c dm/gfx/vkn/vkn_vis.c"   # [2.6] hle_etr_vkn.c calls package 2.6
COMMON="$COMMON dm/host/hle_etr_vkn_texfill.c dm/gfx/tex/nvn_deswizzle.c dm/gfx/tex/nvn_bcdec.c"   # [2.12] hle_etr_vkn_tex.c calls the fill
COMMON="$COMMON dm/gfx/vkn/vkn_astc.c"   # [2.12b] vkn_astc_sanitize (all-zero ASTC blocks)
COMMON="$COMMON dm/host/hle_etr_vkn_pace.c"   # [pace 26.11] the window pacing of n_acquire / n_present
COMMON="$COMMON dm/host/hle_etr_vkn_view.c dm/host/hle_etr_vkn_fault.c dm/host/hle_etr_vkn_stale.c"   # [pic29] stale sampled images; [С4/1 fast28] storage views / shapes; faults, zero sink
COMMON="$COMMON dm/host/hle_etr_vkn_tick.c"   # [owner 26.11] the game speed census of n_present
COMMON="$COMMON dm/host/hle_etr_vkn_parrec.c"   # [P3] chunks of the pre-pass / shading (hle_etr_vkn.c installs it; etr_ctx_engine / etr_ctx_name)
COMMON="$COMMON dm/host/hle_etr_vkn_tline.c"   # [ovl 27.11] the frame timeline (hle_etr_vkn_frame.c feeds it)
COMMON="$COMMON dm/host/hle_etr_vkn_alias.c"   # [С4/1 fast30] textures over the same storage (hle_etr_vkn_tex.c calls it)
COMMON="$COMMON dm/host/hle_etr_vkn_ghost.c"   # [fast33] the ghost's storage watch (draw / alias / tex / pool / rec_ops call it, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_rtdump.c"   # [ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT (pass / draw calls, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_warm.c"   # [3.3] the warm-up (hle_etr_vkn.c installs it at =1; the draws' build hook)
COMMON="$COMMON dm/host/hle_etr_vkn_pc16.c"   # [3.7] the block-8 rewrite of the draws' programs
COMMON="$COMMON dm/host/hle_etr_vkn_make.c dm/host/hle_etr_vkn_shlib.c"   # [3.1] creation by our functions (hle_etr_vkn.c installs it at =1); [3.2] the shader library
COMMON="$COMMON dm/host/hle_etr_vkn_sort.c"   # [3.6 / 3.8 26.11] the sort of order-free draws, the pass census
COMMON="$COMMON dm/host/hle_etr_vkn_light1.c"   # [4.4 29.11] the light and the fog application in one pass (the draws / barriers / the sort's hook call it)
COMMON="$COMMON dm/host/hle_etr_vkn_merge.c dm/host/hle_etr_vkn_mrg_spv.c"   # [3.6б 27.11] runs merged into indirect multi-draws + their SPIR-V rewrite
COMMON="$COMMON dm/host/hle_etr_vkn_pre2.c"   # [5.4 30.11] the shading draws of surfaces hidden for a while as series (the draws / the vis / the sort hook call it)
COMMON="$COMMON dm/host/hle_etr_vkn_hiz.c dm/gfx/vkn/vkn_hiz.c"   # [5.4г 1.12] the two-phase pre-pass (the loop / pre2 / merge / draws / vis call it, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_rec1.c"   # [5.15 30.11] own-loop draws through the merged pipeline with their record (the draws call it, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_vtx.c"   # [5.15д 1.12] vertex pulling in the merged VS (the draws / the merge call it, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_tricull.c"   # [3.15 26.11] the pre-pass without the culling geometry stage
COMMON="$COMMON dm/host/hle_etr_vkn_nonvn.c"   # [3.4] the path without NVN (hle_etr_vkn.c boots / installs it at =1)
COMMON="$COMMON dm/host/hle_etr_vkn_shcache.c"   # [4.6 27.11] the shadow cache (hle_etr_vkn.c installs it at =1; the draws hand it the atlas draws)
COMMON="$COMMON dm/host/hle_etr_vkn_nvnd.c"   # [7.3 3.12] route B's NVN loader, the command memory left alone, the census (hle_etr_vkn.c boots / installs it)
COMMON="$COMMON dm/host/hle_etr_vkn_direct.c"   # [1.1 27.11] NVN calls straight into our driver (hle_etr_vkn.c boots it, the state hooks ask it)
COMMON="$COMMON dm/host/hle_etr_vkn_texmem.c"   # [0.7 27.11] DM_VK_NATIVE_TEXMEM (hle_etr_vkn_tex.c's census calls it)
COMMON="$COMMON dm/host/hle_etr_vkn_loadclr.c"   # [ghost6 29.11] DM_VK_NATIVE_LOADCLEAR (hle_etr_vkn_pass.c calls it, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_fxpass.c"   # [5.8 2.12] DM_VK_NATIVE_FXPASS (hle_etr_vkn_pass.c / _draw.c call it, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_rtalias.c"   # [3.1 29.11] DM_VK_NATIVE_RTALIAS (hle_etr_vkn_tex.c calls it)
COMMON="$COMMON dm/host/hle_etr_vkn_ceil.c"   # [5.1 29.11] DM_VK_NATIVE_CEIL (the draws / the state / the census call it)
COMMON="$COMMON dm/host/hle_etr_vkn_fsout.c"   # [5.3 30.11] DM_VK_NATIVE_FSOUT (the draws call it)
COMMON="$COMMON dm/host/hle_etr_vkn_gbuf.c"   # [5.3b 30.11] DM_VK_NATIVE_GBUF (the draws call it)
COMMON="$COMMON dm/host/hle_etr_vkn_lod.c"   # [lod 29.11] the LOD census (hle_etr_vkn.c installs it, census every 10 s)
COMMON="$COMMON dm/host/hle_etr_vkn_smerge.c"   # [5.4а 30.11] the static-geometry census (hle_etr_vkn.c installs it; reads the LOD job block)
COMMON="$COMMON dm/host/hle_etr_vkn_tpp.c"   # [5.9 2.12] triangles a pixel + DM_VK_NATIVE_LODBIAS (hle_etr_vkn.c installs it; reads the LOD job block)
COMMON="$COMMON dm/host/hle_etr_vkn_vslite.c"   # [5.4b 30.11] DM_VK_NATIVE_VSLITE: light vertex modules (the program build / the draws call it, weak)
COMMON="$COMMON dm/host/hle_etr_vkn_fsprog.c dm/host/hle_etr_vkn_visbuf.c"   # [5.20 V0 1.12] DM_VK_NATIVE_FSPROG / DM_VK_NATIVE_VISBUF (the state / the draws / the frame call them)
COMMON="$COMMON dm/host/hle_etr_vkn_vbr.c dm/host/hle_etr_vkn_vbr_spv.c dm/host/hle_etr_vkn_vbr_ad.c"   # [5.20 V1 2.12] DM_VK_NATIVE_VISBUF=1 / 2 (the draws / the vis / parrec call it, weak)
# [7.3б 3.12] what moved out of gfx/nvn/hle_nvn.c (every build has it; DOOM Eternal's default has no hle_nvn.c): the tests that link the REAL
# HLE link it as one object with these (hle_obj); the "nohle" ones link these alone, as the game build does
NVNSVC="dm/gfx/nvn/nvn_present.c dm/gfx/nvn/nvn_sparse.c dm/gfx/nvn/nvn_host.c"
hle_obj() {   # $1 variant, $2 sanitizer flags -> $B/hle_nvn_$1.o (relocatable: hle_nvn.c + NVNSVC); 0 = built
    local v=$1 f=$2 parts="" s o
    : > $B/build_hle_nvn_$v.txt
    mkdir -p $B/src/dm/gfx/nvn; cp "$WT"/dm/gfx/nvn/*.c "$WT"/dm/gfx/nvn/*.h "$WT"/dm/gfx/nvn/names.txt $B/src/dm/gfx/nvn/; cp "$WT"/dm/gfx/xtrace.h $B/src/dm/gfx/; mkdir -p $B/src/dm/gfx/vulkan/engine; cp "$WT"/dm/gfx/vulkan/engine/xbg_draw_plan.h $B/src/dm/gfx/vulkan/engine/
    for s in dm/gfx/nvn/hle_nvn.c $NVNSVC; do o=$B/part_$(basename $s .c)_$v.o; gcc $D $f -w -c $s -o $o >> $B/build_hle_nvn_$v.txt 2>&1 || return 1; parts="$parts $o"; done
    ld -r -o $B/hle_nvn_$v.o $parts >> $B/build_hle_nvn_$v.txt 2>&1
}
nvnsvc_obj() {   # $1 variant, $2 sanitizer flags -> $B/nvnsvc_$1.o: NVNSVC alone, as DOOM Eternal's build (-DDM_NO_HLE_NVN, no translator)
    local v=$1 f=$2 parts="" s o
    for s in $NVNSVC; do o=$B/nh_$(basename $s .c)_$v.o; gcc $D $f -DDM_NO_HLE_NVN=1 -DDM_NO_TRANSLATOR=1 -w -c $s -o $o >> $B/build_nvnsvc_$v.txt 2>&1 || return 1; parts="$parts $o"; done
    ld -r -o $B/nvnsvc_$v.o $parts >> $B/build_nvnsvc_$v.txt 2>&1
}
rc=0
for t in ${ETR_ONLY:-etr_vkn_test etr_vkn_pool_test etr_vkn_tex_test etr_vkn_frame_test etr_vkn_parrec_test etr_vkn_state_test etr_vkn_prof_test etr_vkn_draw_test etr_vkn_texfill_test etr_vkn_drawfast_test etr_vkn_lod_test etr_vkn_smerge_test etr_vkn_tpp_test etr_vkn_ib1_test etr_vkn_hh_test}; do   # [5.12 30.11] etr_vkn_ib1_test (plain, ASan, TSan); [hh 3.12] etr_vkn_hh_test (targets change size between frames; plain, ASan, TSan); [P3] etr_vkn_parrec_test (plain, ASan, TSan); ETR_ONLY=<tests>: only these, then stop   # [2.8] etr_vkn_prof_test, [2.3] etr_vkn_draw_test, [2.12] etr_vkn_texfill_test; [3.14] etr_vkn_drawfast_test (plain, ASan, TSan)
for v in plain asan tsan; do
    [ $t != etr_vkn_test ] && [ $t != etr_vkn_frame_test ] && [ $t != etr_vkn_parrec_test ] && [ $t != etr_vkn_prof_test ] && [ $t != etr_vkn_draw_test ] && [ $t != etr_vkn_texfill_test ] && [ $t != etr_vkn_drawfast_test ] && [ $t != etr_vkn_ib1_test ] && [ $t != etr_vkn_tpp_test ] && [ $t != etr_vkn_hh_test ] && [ $v = tsan ] && continue   # [2.1] the frame test records on 3 threads: TSan too; [2.8] the prof test too
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "^FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -20; }
done
done
[ -n "${ETR_ONLY:-}" ] && { echo "etr_vkn_test.sh rc $rc (ETR_ONLY)"; exit $rc; }
# [2.5] etr_vkn_ops_test.c: package 2.5 (hle_etr_vkn_rec_ops.c, _comp.c, vkn_sync.c) on the mock's command journal + validator; it stubs the
# entry table of hle_etr_vkn.c and the recorder of package 2.1 itself, so it links its own file list. Plain, ASan and TSan.
OPS="dm/host/hle_etr_vkn_shlib.c dm/host/hle_etr_vkn_view.c dm/host/hle_etr_vkn_fault.c dm/host/hle_etr_vkn_rec_ops.c dm/host/hle_etr_vkn_comp.c dm/host/hle_etr_vkn_clu.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_sync.c dm/gfx/vkn/vkn_pool.c dm/gfx/vkn/vkn_heap.c dm/gfx/vulkan/engine/xbg_shader_key.c dm/gfx/vkn/vkn_pool_st.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c"   # [2.8 / 2.11]; [5.6 2.12] _clu.c
t=etr_vkn_ops_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $OPS -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^(native|barrier|verify|wide|ssbo|clu)" $B/out_${t}_$v.txt | tr '
' ';'; echo
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|failed|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [2.6] etr_vkn_vis_test.c: package 2.6 (hle_etr_vkn_vis.c, vkn_vis.c) on the mock's journal + validator; it stubs the recorder, the pass
# layer's hook and the entry table itself, so it links its own file list. Plain, ASan and TSan.
VIS="dm/host/hle_etr_vkn_vis.c dm/gfx/vkn/vkn_vis.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_pool.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_pso.c"   # [3.5b 26.11] vkn_pso_decode (the VIS=2 check names a bracket)
t=etr_vkn_vis_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $VIS -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^(scheme|no ext|OPS|class|mode 2)" $B/out_${t}_$v.txt | tr '
' ';'; echo
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|validat|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [pace 26.11] etr_vkn_pace_test.c: hle_etr_vkn_pace.c alone on a mock clock (it defines the platform doors itself). Plain, ASan and TSan.
t=etr_vkn_pace_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_pace.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^  (rate60|slow|eco30|period|unpaced)" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [5.1 29.11] etr_vkn_ceil_test.c: DM_VK_NATIVE_CEIL, each bit of the mask (and 0, and 0x77) on the draw test's whole stack (it includes
# etr_vkn_draw_test.c): only the bit's pass changes, the validator stays clean. Plain, ASan and TSan.
# [5.1b 30.11] it includes etr_vkn_dl_test.c (the twins) and drives PARREC with real draws: + hle_etr_vkn_wrap.c; "PATHS" lines = every path.
t=etr_vkn_ceil_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON dm/host/hle_etr_vkn_wrap.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^CEIL |^PATHS |^  coverage" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [5.3 30.11] etr_vkn_fsout_test.c: DM_VK_NATIVE_FSOUT - the SPIR-V output mask (plain / array / built-in / input / bad words) and the count
# against the target count, with chunk recorders, on 4 threads (it includes etr_vkn_draw_test.c: a G-buffer-like program in a 2-target pass). Plain, ASan, TSan.
t=etr_vkn_fsout_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^FSOUT " $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [5.20 V0 1.12] etr_vkn_visbuf_test.c: DM_VK_NATIVE_FSPROG (the SPIR-V facts, Fable's rule, the query spans of armed recordings: inside the
# pass, one of each type, the rows by program) and DM_VK_NATIVE_VISBUF=3 (the id target of the pre-pass, the id writers, OPAQUE untouched, the
# refusal without geometryShader) on the draw test's stack (it includes etr_vkn_draw_test.c). Plain, ASan, TSan.
t=etr_vkn_visbuf_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^SCAN |^FPROW |^  \[vkn\] (fsprog|visbuf)|^  VB f" $B/out_${t}_$v.txt | cut -c1-400
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR|ThreadSanitizer|VALIDATION" $B/out_${t}_$v.txt | head -30; }
done
# [5.4b 30.11] etr_vkn_vslite_stack_test.c: DM_VK_NATIVE_VSLITE in the draw stack (it includes etr_vkn_draw_test.c): program B gets a real
# vertex module with two Location outputs; =1 / =2 build it light and its pre-pass draws go with it, =0 leaves it. Plain, ASan, TSan.
# (the rewrite itself, the packs, spirv-val: etr_vkn_vslite_test.sh)
t=etr_vkn_vslite_stack_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^VSLITE |vslite/10s" $B/out_${t}_$v.txt | cut -c1-600
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [5.3b 30.11] etr_vkn_gbuf_test.c: DM_VK_NATIVE_GBUF - the tile budget by family / name, the colour bits of a pass, the count of OPAQUE
# draws (chunk recorders too, vector writers by location 1, direct indices) on 4 threads, the census line; the draw stack (etr_vkn_draw_test.c
# included) with a five-output program in a five-target pass. Plain, ASan, TSan.
t=etr_vkn_gbuf_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^GBUF " $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [3.3 26.11] etr_vkn_warm_test.c: the warm-up's first / second launch (and off, =2, driver update, seed, seed verify, torn list, "в") on
# the draw test's whole stack (it includes etr_vkn_draw_test.c) with the mock's pipeline cache model. Plain, ASan and TSan.
t=etr_vkn_warm_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^first launch" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR|ThreadSanitizer|first:|second:|v1:|v2:" $B/out_${t}_$v.txt | head -30; }
done
# [1.3 27.11] etr_vkn_spvkeep_test.c: SPIR-V not kept after the build (DM_VK_NATIVE_SPV_KEEP 1 / 0 / 0 with budget 0 / 2, the draw test's
# cases at budget 0, the warm-up's second launch making its modules again on its threads) on the draw test's stack. Plain, ASan and TSan.
t=etr_vkn_spvkeep_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^pipelines " $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR|ThreadSanitizer|k1:|k0:|k2:|wfirst:|wsecond:" $B/out_${t}_$v.txt | head -30; }
done
# [3.2 26.11] etr_vkn_shlib_unit_test.c: hle_etr_vkn_shlib.c alone (checks, cache, eviction, spv-override, off modes, 4 threads). The
# comparison against the translator's loader over the whole pack is dm/host/tests/etr_vkn_shlib_test.sh (needs the pack; minutes; [7.4] a
# translator test, not in this set since the translator left the Eternal build: by hand after a change of the SPIR-V chain).
t=etr_vkn_shlib_unit_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_shlib.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "shlib \(3.2\): bundle requests" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [ovl 27.11] etr_vkn_tline_test.c: hle_etr_vkn_tline.c alone (the frame timeline on fake per-thread clocks: a serial and an overlapped
# frame model, 3 recording threads). Plain, ASan and TSan.
t=etr_vkn_tline_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_tline.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(serial|overlap):" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [owner 26.11: no frame cap] etr_vkn_tick_test.c: hle_etr_vkn_tick.c alone (the adaptive tick range, the game speed model and census on a
# fake main image). Plain, ASan and TSan.
t=etr_vkn_tick_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_tick.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^  (range|speed|estimate|held|\[dm\])" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [С4/1 fast28 26.11] etr_vkn_level_test.c: hle_etr_vkn_view.c / _fault.c, the device-lost latch of vkn_mtf.c, vkn_rpass.c's 3D-target refusal;
# it stubs hle_etr_vkn_tex.c's accessor itself, so it links its own file list. Plain, ASan and TSan.
LVL="dm/host/hle_etr_vkn_view.c dm/host/hle_etr_vkn_fault.c dm/host/hle_etr_vkn_stale.c dm/gfx/vkn/vkn_mtf.c dm/gfx/vkn/vkn_mt.c dm/gfx/vkn/vkn_rpass.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c"
t=etr_vkn_level_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $LVL -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -v mk_live | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^(rules|spv|bind|rpass|lost|stale):" $B/out_${t}_$v.txt | tr '
' ';'; echo
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [С4/1 fast30 26.11] etr_vkn_alias_test.c: hle_etr_vkn_alias.c (textures over the same storage: one image, copy links, the census) with
# vkn_rpass's written hook and an alias's attachment format, on the mock's validator. Its own file list. Plain, ASan and TSan.
ALS="dm/host/hle_etr_vkn_alias.c dm/host/hle_etr_vkn_rtalias.c dm/gfx/nvn/nvn_tex.c dm/gfx/vkn/vkn_mtf.c dm/gfx/vkn/vkn_mt.c dm/gfx/vkn/vkn_rpass.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c"
t=etr_vkn_alias_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $ALS -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^(share|kept|off):" $B/out_${t}_$v.txt | tr '
' ';'; echo
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [fast33 27.11] etr_vkn_ghost_test.c: hle_etr_vkn_ghost.c (the ghost's storage watch) with hle_etr_vkn_alias.c marking the images over a watched
# range, on the mock. The alias list + the watch. Plain, ASan and TSan.
t=etr_vkn_ghost_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $ALS dm/host/hle_etr_vkn_ghost.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^(off|watch|threads):" $B/out_${t}_$v.txt | tr '
' ';'; echo
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [ghost 27.11] etr_vkn_rtdump_test.c: hle_etr_vkn_rtdump.c (DM_VK_NATIVE_DRAWDUMP_RT) with the real pass recorder on the mock (validator on):
# the window, the lines of listed images only, the picture (blit + copy outside the pass, the files 8 presents later). Plain, ASan, TSan.
t=etr_vkn_rtdump_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $ALS dm/host/hle_etr_vkn_rtdump.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [ghost6 29.11] etr_vkn_loadclr_test.c: hle_etr_vkn_loadclr.c (DM_VK_NATIVE_LOADCLEAR) with the real pass recorder / frame queue on the mock
# (validator on): which marked targets a level-load anchor clears in the prologue. Plain, ASan, TSan.
t=etr_vkn_loadclr_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $ALS dm/host/hle_etr_vkn_loadclr.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [3.1 29.11] etr_vkn_rtalias_test.c: hle_etr_vkn_rtalias.c (render targets over shared memory) with vkn_heap's groups, vkn_rpass's first-use
# rule, the alias module's written hook and LOADCLEAR's newest-writer rule on the mock (validator on). Plain, ASan, TSan.
t=etr_vkn_rtalias_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $ALS dm/host/hle_etr_vkn_loadclr.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [3.1 26.11] etr_vkn_make_test.c: hle_etr_vkn_make.c against the REAL HLE (gfx/nvn/hle_nvn.c linked in, its translator / page-watch calls
# stubbed and counted): every creation entry byte for byte; runs of its own for DM_VK_NATIVE_CREATE=0 and a mask. Plain, ASan and TSan.
cp "$WT"/dm/gfx/nvn/*.c "$WT"/dm/gfx/nvn/*.h "$WT"/dm/gfx/nvn/names.txt $B/src/dm/gfx/nvn/; cp "$WT"/dm/gfx/xtrace.h $B/src/dm/gfx/; cp "$WT"/dm/gfx/vulkan/engine/xbg_draw_plan.h $B/src/dm/gfx/vulkan/engine/
{ echo "const char *nvn_names[523] = {"; tr -d '\015' < dm/gfx/nvn/names.txt | sed 's/.*/    "&",/'; echo "};"; echo "void *nvn_thunk[523];"; } > dm/host/tests/nvn_names_gen.inc
t=etr_vkn_make_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! hle_obj $v "$f"; then echo "$t [$v]: hle_nvn.c BUILD FAILED"; head -20 $B/build_hle_nvn_$v.txt; rc=2; continue; fi
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_make.c dm/gfx/nvn/nvn_tex.c dm/gfx/tex/nvn_deswizzle.c $B/hle_nvn_$v.o -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    for a in "" off mask; do
        ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v $a > $B/out_${t}_$v$a.txt 2>&1; r=$?
        echo "$t [$v $a]: $(tail -1 $B/out_${t}_$v$a.txt) (exit $r)"
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer|difference" $B/out_${t}_$v$a.txt | head -30; }
    done
    [ $v = plain ] && grep -E "^(install|pools|textures|WriteTexels|programs|buffers)" $B/out_${t}_plain.txt
    # the chain at =1: the real entry table (hle_etr_vkn.c) -> an alongside wrapper -> our function (the HLE's not called); "off" = CREATE=0
    c=etr_vkn_make_chain_test
    if ! gcc $D $f -no-pie -o $B/${c}_$v dm/host/tests/$c.c dm/host/hle_etr_vkn.c dm/host/hle_etr_vkn_make.c dm/gfx/nvn/nvn_tex.c dm/gfx/tex/nvn_deswizzle.c $B/hle_nvn_$v.o -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${c}_$v.txt 2>&1; then echo "$c [$v]: BUILD FAILED"; head -40 $B/build_${c}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${c}_$v.txt | head -10
    for a in "" off; do
        ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${c}_$v $a > $B/out_${c}_$v$a.txt 2>&1; r=$?
        echo "$c [$v $a]: $(tail -1 $B/out_${c}_$v$a.txt) (exit $r)"
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${c}_$v$a.txt | head -30; }
    done
done
# [3.4 26.11] etr_vkn_nonvn_test.c: hle_etr_vkn_nonvn.c against the REAL HLE (hle_nvn.c, as the make test) and the REAL pool core on the mock
# Vulkan (its dma-buf export = a memfd): the 58 entries byte for byte, command memory, fallbacks, physical pools on neighbouring arena slices
# aliased by a virtual pool and joined by our page map, the boot tests; runs "off" (DM_VK_NATIVE_NONVN=0) and "junk". Plain, ASan, TSan.
t=etr_vkn_nonvn_test
NV="dm/host/hle_etr_vkn_nonvn.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_pool.c dm/gfx/vkn/vkn_pool_st.c"
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    [ -f $B/hle_nvn_$v.o ] || hle_obj $v "$f"   # [7.3б] + what moved out of it
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $NV $B/hle_nvn_$v.o -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -v vkn_mock_vk.h | head -10
    for a in "" off junk late nocmd; do   # [7.3] nocmd: DM_VK_NATIVE_NVNDIRECT bit 2
        ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v $a > $B/out_${t}_$v$a.txt 2>&1; r=$?
        echo "$t [$v $a]: $(tail -1 $B/out_${t}_$v$a.txt) (exit $r)"
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer|difference|mock error" $B/out_${t}_$v$a.txt | head -30; }
    done
    [ $v = plain ] && grep -E "^(install|entries|cmdmem|fallbacks|phys|selftests)" $B/out_${t}_plain.txt
done
# [pic29 26.11] etr_vkn_spv_test.cpp: the compute chain of hle_etr_vkn_spv.cpp (lone-lane / warp32 opt-ins / tidy-ups as the old path's loader)
# with the translator's SPIR-V rewriters as they are. g++; plain, ASan + UBSan, TSan.
cp "$WT"/dm/gfx/vulkan/engine/xbg_spirv_*.cpp "$WT"/dm/gfx/vulkan/engine/xbg_spirv_*.h "$WT"/dm/gfx/vulkan/engine/xbg_adreno_policy.h $B/src/dm/gfx/vulkan/engine/
SPV="dm/host/hle_etr_vkn_spv.cpp dm/gfx/vulkan/engine/xbg_spirv_lone.cpp dm/gfx/vulkan/engine/xbg_spirv_warp.cpp dm/gfx/vulkan/engine/xbg_spirv_ldc.cpp dm/gfx/vulkan/engine/xbg_spirv_peep.cpp dm/gfx/vulkan/engine/xbg_spirv_quad.cpp dm/gfx/vulkan/engine/xbg_spirv_temps.cpp"
SPV="$SPV dm/gfx/vulkan/engine/xbg_spirv_wide.cpp"   # [wide ballot 26.11]
SPV="$SPV dm/host/hle_etr_vkn_sh_spv.cpp"   # [3.13] our exact patches after the chain
SPV="$SPV dm/host/hle_etr_vkn_mp_spv.cpp"   # [4.8] RelaxedPrecision, the last rewrite of the graphics chain
t=etr_vkn_spv_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! g++ -std=gnu++17 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wno-unused-parameter -Wno-misleading-indentation -Wno-enum-compare -I$B/inc -Idm/android/compat/include $f -no-pie -o $B/${t}_$v dm/host/tests/$t.cpp $SPV -lpthread > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [wide ballot 26.11] etr_vkn_wide_test.cpp: the wide-ballot rewrite alone (CPU model at widths 8..128, the fixtures of tests/wide, and with
# the extracted pack in work/wideballot/spv the 62 compute modules); the rewritten modules go through spirv-val when the Vulkan SDK's is there.
t=etr_vkn_wide_test
PACK="$WT/../work/wideballot/spv"; [ -d "$PACK" ] || PACK=""
WOUT=$B/wide_out; rm -rf $WOUT; mkdir -p $WOUT
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! g++ -std=gnu++17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Wno-unused-parameter $f -no-pie -o $B/${t}_$v dm/host/tests/$t.cpp dm/gfx/vulkan/engine/xbg_spirv_wide.cpp -lpthread > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" ETR_WIDE_PACK="$PACK" WIDE_OUT=$WOUT $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(model|fixtures|pack):" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
VAL=${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}/spirv-val.exe
if [ -x $VAL ] && command -v wslpath > /dev/null; then
    nv=0; nbad=0; for m in $WOUT/*.spv; do [ -f "$m" ] || continue; nv=$((nv + 1)); cp "$m" "$WT/../work/wide_val.spv" 2>/dev/null || continue
        if ! $VAL --target-env vulkan1.1 "$(wslpath -w "$WT/../work/wide_val.spv")" > $B/val.txt 2>&1; then nbad=$((nbad + 1)); echo "spirv-val: $(basename $m) INVALID"; head -5 $B/val.txt; rc=1; fi; done
    rm -f "$WT/../work/wide_val.spv"; echo "spirv-val (vulkan1.1): $nv rewritten modules, $nbad invalid"
else echo "spirv-val: not found, skipped"; fi
# [3.13 26.11] etr_vkn_sh_test.cpp: our exact patches over translated compute modules (hle_etr_vkn_sh_spv.cpp): the CPU model of the
# identities, fixtures in the translator's shape (tests/sh, raw / warp32 / lone-lane / wide), with the extracted pack work/s3h/w32/all the
# 62 subgroup compute modules in four forms; every rewritten module through spirv-val. Plain, ASan + UBSan, TSan.
t=etr_vkn_sh_test
SPACK="$WT/../work/s3h/w32/all"; [ -d "$SPACK" ] || SPACK=""
SOUT=$B/sh_out; rm -rf $SOUT; mkdir -p $SOUT
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! g++ -std=gnu++17 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-enum-compare $f -no-pie -o $B/${t}_$v dm/host/tests/$t.cpp dm/host/hle_etr_vkn_sh_spv.cpp dm/gfx/vulkan/engine/xbg_spirv_warp.cpp dm/gfx/vulkan/engine/xbg_spirv_lone.cpp dm/gfx/vulkan/engine/xbg_spirv_wide.cpp -lpthread > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -v xbg_spirv_lone | head -10
    pk="$SPACK"; [ $v != plain ] && pk=""   # (the pack once: plain)
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" ETR_SH_PACK="$pk" SH_OUT=$SOUT $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(model|pack)" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
if [ -x $VAL ] && command -v wslpath > /dev/null; then
    nv=0; nbad=0; for m in $SOUT/*.spv; do [ -f "$m" ] || continue; nv=$((nv + 1)); cp "$m" "$WT/../work/sh_val.spv" 2>/dev/null || continue
        if ! $VAL --target-env vulkan1.1 "$(wslpath -w "$WT/../work/sh_val.spv")" > $B/val.txt 2>&1; then nbad=$((nbad + 1)); echo "spirv-val: $(basename $m) INVALID"; head -5 $B/val.txt; rc=1; fi; done
    rm -f "$WT/../work/sh_val.spv"; echo "spirv-val (vulkan1.1, 3.13): $nv patched modules, $nbad invalid"
else echo "spirv-val (3.13): not found, skipped"; fi
# [3.7] etr_vkn_pc16_test.c: the block-8 -> push-constant rewrite alone (hle_etr_vkn_pc16.c): synthetic modules + the whole pack when
# PACK (default work/shaders-live65k) exists. Plain, ASan + UBSan. spirv-val over the whole pack: SPIRV_VAL / SPIRV_TMP / SPIRV_TMP_WIN (the test's header).
t=etr_vkn_pc16_test
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_pc16.c > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(synth|pack):" $B/out_${t}_$v.txt | tail -2
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
done
# [3.7] the same on the final form: the pack through the graphics chain of hle_etr_vkn_spv.cpp first (g++ link with the rewriters above)
v=chain
if gcc $D -DPC16_CHAIN -c -o $B/${t}_chain.o dm/host/tests/$t.c > $B/build_${t}_$v.txt 2>&1 && gcc $D -c -o $B/pc16_chain.o dm/host/hle_etr_vkn_pc16.c >> $B/build_${t}_$v.txt 2>&1 && g++ -std=gnu++17 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wno-unused-parameter -Wno-misleading-indentation -Wno-enum-compare -I$B/inc -Idm/android/compat/include -no-pie -o $B/${t}_$v $B/${t}_chain.o $B/pc16_chain.o $SPV -lpthread >> $B/build_${t}_$v.txt 2>&1; then
    $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^pack:" $B/out_${t}_$v.txt | tail -1
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
else echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; fi
# [3.6б 27.11] etr_vkn_merge_test.c: hle_etr_vkn_merge.c alone (the record plan of a program, every run rule, records decoded back over a random
# walk, runs through stub emitters, the longest run, mode 2, two contexts on two threads). Plain, ASan + UBSan, TSan.
t=etr_vkn_merge_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_merge.c dm/host/hle_etr_vkn_mrg_spv.c dm/host/hle_etr_vkn_rec1.c dm/host/hle_etr_vkn_vtx.c -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi   # [5.15 30.11] + hle_etr_vkn_rec1.c (its rules); [5.15д] + _vtx.c
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [5.15д 1.12] etr_vkn_vtx_test.c: hle_etr_vkn_vtx.c (the format table against the reference conversion, the layout plan, the slots' record
# words, the census) with vkn_pso.c's format table and create info (a pulled source: the records only, the specialization). Plain, ASan, TSan.
t=etr_vkn_vtx_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_vtx.c dm/gfx/vkn/vkn_pso.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [5.4 30.11] etr_vkn_pre2_test.c: hle_etr_vkn_pre2.c + hle_etr_vkn_merge.c (the predictor, the grouping order, frames where a surface comes out
# from behind a corner - exact every frame -, two programs, mode 2, two recording threads + a feedback thread; [5.5f.7] every allocation of a
# frame failed in turn). Plain, ASan + UBSan, TSan.
t=etr_vkn_pre2_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    # [5.5f.7] the failing allocator (dm/gfx/vkn/tests/vkn_fail_alloc.h)
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_pre2.c dm/host/hle_etr_vkn_merge.c dm/host/hle_etr_vkn_mrg_spv.c dm/host/hle_etr_vkn_vtx.c -Wl,--wrap=malloc,--wrap=realloc,--wrap=calloc -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [1.4 27.11] etr_vkn_vb1_test.c: the planner of hle_etr_vkn_vb1.c alone (cases by hand + a random walk checked against the exact binding).
t=etr_vkn_vb1_test
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_vb1.c > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^walk:" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
done
# [3.6б 27.11] etr_vkn_mrg_spv_test.c: the merge's SPIR-V rewrite (hle_etr_vkn_mrg_spv.c) on package 3.7's synthetic module and on the whole pack
# (pc16 first, then the plan a program would get), spirv-val on every 5th pair; "chain": the pack through the graphics chain first.
t=etr_vkn_mrg_spv_test
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_mrg_spv.c dm/host/hle_etr_vkn_pc16.c > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    sv=""; [ $v = plain ] && [ -x $VAL ] && sv="SPIRV_VAL=$VAL SPIRV_TMP=$WT/../work SPIRV_TMP_WIN=$(wslpath -w "$WT/../work" | tr '\' '/') SPIRV_VAL_EVERY=5"
    env $sv ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(synth|pack)" $B/out_${t}_$v.txt | tail -3 | cut -c1-500
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
    if [ $v = plain ]; then   # [5.15в 30.11] the pack again with every block through its device address (PACK_BDA=1), spirv-val on every 5th pair
        env $sv PACK_BDA=1 $B/${t}_$v > $B/out_${t}_bda.txt 2>&1; r=$?
        echo "$t [bda]: $(tail -1 $B/out_${t}_bda.txt) (exit $r)"; grep -E "^pack:" $B/out_${t}_bda.txt | tail -1 | cut -c1-500
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|fails spirv-val" -A3 $B/out_${t}_bda.txt | head -30; }
        # [5.15д 1.12] and with every vertex stage pulling its inputs (PACK_PULL=1): 0 refusals, spirv-val on every 5th pair
        env $sv PACK_BDA=1 PACK_PULL=1 $B/${t}_$v > $B/out_${t}_pull.txt 2>&1; r=$?
        echo "$t [pull]: $(tail -1 $B/out_${t}_pull.txt) (exit $r)"; grep -E "^pack:" $B/out_${t}_pull.txt | tail -1 | grep -o "spirv-val.*" | cut -c1-400
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|fails spirv-val" -A3 $B/out_${t}_pull.txt | head -30; }
    fi
done
v=chain
if gcc $D -DMRG_CHAIN -c -o $B/${t}_chain.o dm/host/tests/$t.c > $B/build_${t}_$v.txt 2>&1 && gcc $D -c -o $B/mrg_chain.o dm/host/hle_etr_vkn_mrg_spv.c >> $B/build_${t}_$v.txt 2>&1 && gcc $D -c -o $B/mrg_pc16.o dm/host/hle_etr_vkn_pc16.c >> $B/build_${t}_$v.txt 2>&1 && g++ -std=gnu++17 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wno-unused-parameter -Wno-misleading-indentation -Wno-enum-compare -I$B/inc -Idm/android/compat/include -no-pie -o $B/${t}_$v $B/${t}_chain.o $B/mrg_chain.o $B/mrg_pc16.o $SPV -lpthread >> $B/build_${t}_$v.txt 2>&1; then
    $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^pack:" $B/out_${t}_$v.txt | tail -1 | cut -c1-400
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
else echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; fi
# [3.6 / 3.8 26.11] etr_vkn_sort_test.c: hle_etr_vkn_sort.c alone (the class of a draw, the replay order and its checks, lists through a
# journalling emitter, the cuts, mode 2, the census; two recording threads + a census thread). Plain, ASan and TSan.
t=etr_vkn_sort_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_sort.c dm/gfx/vkn/vkn_pso.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [4.4 29.11] etr_vkn_light1_test.c: hle_etr_vkn_light1.c alone (the complement of every stencil compare, the =3 rules on the state words, the
# picture of the two passes against the merged stream on random stencil buffers, the stream per mode through a model of the pass layer and
# the draw path's order, every refusal = the stream of =0). Plain, ASan and TSan.
t=etr_vkn_light1_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_light1.c dm/gfx/vkn/vkn_pso.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; grep -E "^picture:" $B/out_${t}_$v.txt | head -1
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [5.3в 30.11] etr_vkn_light1_flow_test.c: DM_VK_NATIVE_LIGHT1 on the whole draw stack (it includes etr_vkn_draw_test.c): the context
# LIGHTATLAS_FOG_DEFERRED as the phone records it (the light not a reader of the depth, the fog sampling the depth in place, no barrier
# between them) - one pass at =1 / =3, two at =0, the fog never held as a light when the pass ends before it (the reason named). Plain, ASan.
t=etr_vkn_light1_flow_test
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^flow1 +L1 journal" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
done
# [5.8 2.12] etr_vkn_fxpass_test.c: hle_etr_vkn_fxpass.c alone (the pass layer stubbed): DM_VK_NATIVE_FXPASS at install, the census of the
# draws that end a pass from 4 threads (exact counts), the full table, the 10 s line. Plain, ASan and TSan.
t=etr_vkn_fxpass_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_fxpass.c -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    TSAN_OPTIONS="halt_on_error=1" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [4.6 27.11] etr_vkn_shcache_test.c: hle_etr_vkn_shcache.c alone (XXH64, held draws and the decision through a model atlas, lost references,
# the GPU-write registry and the late check, the budget, =2, a random walk against the cache-free picture; a census and a writer thread).
t=etr_vkn_shcache_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_shcache.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [Р8 2.12] etr_vkn_rsort_test.c: hle_etr_vkn_rsort.h alone (the radix sort of the address indexes against a stable reference; the time
# of qsort / radix on 25 000 spans is printed). Plain, ASan and TSan.
t=etr_vkn_rsort_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^25000 spans" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [2.6 count 27.11] etr_vkn_prebig_test.c: hle_etr_vkn_prebig.c (+ vkn_pso.c for the word decode) alone: classes, the clipped area, the
# flag verdict, the twin table, the visibility queue, 6 threads at once, the census lines. Plain, ASan, TSan.
t=etr_vkn_prebig_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_prebig.c dm/gfx/vkn/vkn_pso.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [3.15 26.11] etr_vkn_tricull_test.c: hle_etr_vkn_tricull.c alone (the pass-through proof on tests/tricull's shaders, the records check on a
# fake image, the verdicts and the A/B classes; with the pack in work/shaders-live65k every geometry bundle must be proven). Plain, ASan, TSan.
# etr_vkn_tricull_chain_test.cpp: the same proof after the graphics chain of hle_etr_vkn_spv.cpp (g++ with the rewriters above).
TCPACK="$WT/../work/shaders-live65k"; [ -d "$TCPACK" ] || TCPACK=""
t=etr_vkn_tricull_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_tricull.c -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" ETR_TC_PACK="$TCPACK" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^pack:" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [2.5 28.11] etr_vkn_gsdead_test.c: hle_etr_vkn_gsdead.c (the decision, the sink of the compacted index buffer on tests/gsdead's shaders
# and on every geometry bundle of the pack, the verdict of hle_etr_vkn_tricull.c unchanged by it). Plain, ASan, TSan.
t=etr_vkn_gsdead_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_gsdead.c dm/host/hle_etr_vkn_tricull.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" ETR_TC_PACK="$TCPACK" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^pack:" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
t=etr_vkn_tricull_chain_test
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if gcc $D $f -c -o $B/tricull_$v.o dm/host/hle_etr_vkn_tricull.c > $B/build_${t}_$v.txt 2>&1 && gcc $D $f -c -o $B/gsdead_$v.o dm/host/hle_etr_vkn_gsdead.c >> $B/build_${t}_$v.txt 2>&1 && g++ -std=gnu++17 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wno-unused-parameter -Wno-misleading-indentation -Wno-enum-compare -I$B/inc -Idm/android/compat/include $f -no-pie -o $B/${t}_$v dm/host/tests/$t.cpp $B/tricull_$v.o $B/gsdead_$v.o $SPV -lpthread >> $B/build_${t}_$v.txt 2>&1; then
        ASAN_OPTIONS=detect_leaks=0 ETR_TC_PACK="$TCPACK" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
        echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^chain" $B/out_${t}_$v.txt
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
    else echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; fi
done
# [3.15б 27.11] etr_vkn_ncull_test.cpp: hle_etr_vkn_ncull.c + _ncull_ref.cpp on a fake device whose device addresses are host pointers (every
# vkCmdDispatch runs the kernel on the CPU): the pure parts, the kernel's SPIR-V layout, the engine path from the note to the records the
# shading pass consumes against an independent reference + rasteriser, the identity / lost / copy paths, mode 2's verify. Plain, ASan, TSan.
t=etr_vkn_ncull_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if gcc $D $f -c -o $B/ncull_$v.o dm/host/hle_etr_vkn_ncull.c > $B/build_${t}_$v.txt 2>&1 && g++ -std=gnu++17 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wno-unused-parameter -I$B/inc -Idm/android/compat/include -Idm/host $f -no-pie -o $B/${t}_$v -DETR_NC_PROBE5 dm/host/tests/$t.cpp dm/host/hle_etr_vkn_ncull_ref.cpp $B/ncull_$v.o -lpthread >> $B/build_${t}_$v.txt 2>&1; then
        grep -i warning $B/build_${t}_$v.txt | head -10
        ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" ETR_NC_PACK="$TCPACK" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
        echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(engine|verify|paths|layout)" $B/out_${t}_$v.txt
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
    else echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; fi
done
# [4.1 27.11] etr_vkn_policy_test.c: the family policy (vkn_policy.h's class rule + table, hle_etr_vkn_policy.c's hook, model, notes) on the
# mock device with vkn_core.c; and the visibility test again with the policy linked (-DETR_VKN_POL41: the class cases + the models)
for t in etr_vkn_policy_test etr_vkn_vis_pol; do
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if [ $t = etr_vkn_policy_test ]; then src="dm/host/tests/etr_vkn_policy_test.c dm/host/hle_etr_vkn_policy.c dm/gfx/vkn/vkn_core.c"; x=""
    else src="dm/host/tests/etr_vkn_vis_test.c $VIS dm/host/hle_etr_vkn_policy.c"; x="-DETR_VKN_POL41"; fi
    if ! gcc $D $f $x -no-pie -o $B/${t}_$v $src -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
done
# [4.3 27.11] etr_vkn_drv_test.c: route B's driver corrections (hle_etr_vkn_drv.c) with the 4.1 policy on the mock device; etr_vkn_bc_test.c: BC on
# a device without BC (hle_etr_vkn_bc.c + vkn_bcgpu.c + its real doors vkn_shlib_bc.cpp), the decoder / encoder dispatches run on the CPU by
# etr_vkn_bc_emu.cpp (the GLSL through glsl_shim.h). Plain, ASan, TSan.
cp "$WT"/dm/gfx/vulkan/engine/xbg_bc_*.h "$WT"/dm/gfx/vulkan/engine/xbg_bc_*.glsl "$WT"/dm/gfx/vulkan/engine/xbg_astc_ref_decode.h "$WT"/dm/gfx/vulkan/engine/xbg_texture.[ch] $B/src/dm/gfx/vulkan/engine/
mkdir -p $B/src/dm/gfx/vulkan/engine/tests; cp "$WT"/dm/gfx/vulkan/engine/tests/glsl_shim.h $B/src/dm/gfx/vulkan/engine/tests/
X="-std=gnu++20 -fsigned-char -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DDM_VKN_CORE=1 -g -O1 -Wall -Wno-unused-parameter -Wno-unused-function -I$B/inc"
for t in etr_vkn_drv_test etr_vkn_bc_test vkn_acache_test; do   # [acache 3.12] vkn_acache_test: the lazy ASTC cache's files / index / writer alone
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if [ $t = etr_vkn_drv_test ]; then
        ok=0; gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_drv.c dm/host/hle_etr_vkn_policy.c dm/gfx/vkn/vkn_core.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1 && ok=1
    elif [ $t = vkn_acache_test ]; then
        ok=0; gcc $D $f -no-pie -o $B/${t}_$v dm/gfx/vkn/tests/$t.c dm/gfx/vkn/vkn_acache.c dm/gfx/vkn/vkn_astc.c dm/gfx/vkn/vkn_core.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1 && ok=1
    else
        ok=0; g++ $X $f -c -o $B/bcemu_$v.o dm/host/tests/etr_vkn_bc_emu.cpp > $B/build_${t}_$v.txt 2>&1 && g++ $X $f -c -o $B/shlibbc_$v.o dm/gfx/vkn/vkn_shlib_bc.cpp >> $B/build_${t}_$v.txt 2>&1 &&
        gcc $D $f -fsigned-char -Idm -c -o $B/xbgtex_$v.o dm/gfx/vulkan/engine/xbg_texture.c >> $B/build_${t}_$v.txt 2>&1 &&
        gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $COMMON dm/host/hle_etr_vkn_bc.c dm/host/hle_etr_vkn_drv.c dm/host/hle_etr_vkn_policy.c dm/gfx/vkn/vkn_bcgpu.c dm/gfx/vkn/vkn_acache.c $B/bcemu_$v.o $B/shlibbc_$v.o $B/xbgtex_$v.o -Wl,--unresolved-symbols=ignore-all -lstdc++ -lpthread -lm >> $B/build_${t}_$v.txt 2>&1 && ok=1
    fi
    if [ $ok = 0 ]; then echo "$t [$v]: BUILD FAILED"; grep -E "error" $B/build_${t}_$v.txt | head -30; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -v mk_live | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" ACACHE_TMP=$B/acache-tmp-$v $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(encoder self-test|GPU decoder vs|speed|evict|cache)" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|mock error|ThreadSanitizer|missing" $B/out_${t}_$v.txt | head -30; }
done
done
# [1.1 27.11] etr_vkn_direct_test.c: DM_VK_NATIVE_DIRECT against the REAL HLE (hle_nvn.c: nvn_lookup, the host-stack registry) and the
# real entry table: what the game's GetProcAddress gives, threads on their own host stack with a driver-deep call; runs off / count.
t=etr_vkn_direct_test
DR="dm/host/hle_etr_vkn.c dm/host/hle_etr_vkn_direct.c dm/host/hle_etr_vkn_stack.c dm/gfx/nvn/nvn_tex.c dm/gfx/tex/nvn_deswizzle.c"
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    [ -f $B/hle_nvn_$v.o ] || hle_obj $v "$f"   # [7.3б] + what moved out of it
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $DR $B/hle_nvn_$v.o -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    for a in "" off count; do
        ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v $a > $B/out_${t}_$v$a.txt 2>$B/err_${t}_$v$a.txt; r=$?
        echo "$t [$v $a]: $(tail -1 $B/out_${t}_$v$a.txt) (exit $r)"
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v$a.txt $B/err_${t}_$v$a.txt | head -30; }
    done
    [ $v = plain ] && grep -E "^thread" $B/out_${t}_plain.txt
done
# [7.3 3.12] etr_vkn_nvnd_test.c: route B's NVN loader against the REAL HLE (nvn_lookup asks route B first) and the real entry table; runs
# off / cen (DM_VK_NATIVE_NVNCEN); "nohle": built without hle_nvn.o (-DNOHLE): our red stubs for the names without a function.
t=etr_vkn_nvnd_test
ND="dm/host/hle_etr_vkn.c dm/host/hle_etr_vkn_direct.c dm/host/hle_etr_vkn_stack.c dm/host/hle_etr_vkn_nvnd.c dm/gfx/nvn/nvn_tex.c dm/gfx/tex/nvn_deswizzle.c"
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    [ -f $B/hle_nvn_$v.o ] || hle_obj $v "$f"   # [7.3б] + what moved out of it
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $ND $B/hle_nvn_$v.o -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    nvnsvc_obj $v "$f" || { echo "$t nohle [$v]: NVNSVC BUILD FAILED"; head -20 $B/build_nvnsvc_$v.txt; rc=2; continue; }
    if ! gcc $D $f -DNOHLE -DDM_NO_HLE_NVN=1 -no-pie -o $B/${t}_nohle_$v dm/host/tests/$t.c $ND $B/nvnsvc_$v.o -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_nohle_$v.txt 2>&1; then echo "$t nohle [$v]: BUILD FAILED"; head -40 $B/build_${t}_nohle_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt $B/build_${t}_nohle_$v.txt | head -10
    for a in "" off cen nohle; do
        x=$B/${t}_$v; [ "$a" = nohle ] && x=$B/${t}_nohle_$v
        ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $x $a > $B/out_${t}_$v$a.txt 2>$B/err_${t}_$v$a.txt; r=$?
        echo "$t [$v $a]: $(tail -1 $B/out_${t}_$v$a.txt) (exit $r)"
        [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v$a.txt $B/err_${t}_$v$a.txt | head -30; }
    done
done
# [7.3б 3.12] etr_vkn_nohle_test.c: what moved out of gfx/nvn/hle_nvn.c (nvn_host.c, nvn_sparse.c, nvn_present.c) linked WITHOUT it (+ hle_etr_vkn_direct.c), as
# DOOM Eternal's default build: the sparse pools (memfd aliasing, the reverse map, unmap, finalize), the present service (frame counter,
# on-screen counter, period, the acquire's sleep, the cap), the graphics hold and its gate, the host-stack registry. Plain, ASan, TSan.
t=etr_vkn_nohle_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    [ -f $B/nvnsvc_$v.o ] || nvnsvc_obj $v "$f" || { echo "$t [$v]: NVNSVC BUILD FAILED"; head -20 $B/build_nvnsvc_$v.txt; rc=2; continue; }
    if ! gcc $D $f -DDM_NO_HLE_NVN=1 -no-pie -o $B/${t}_$v dm/host/tests/$t.c $B/nvnsvc_$v.o dm/host/hle_etr_vkn_direct.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(sparse|present|hold|stack|direct)" $B/out_${t}_plain.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [2.1 27.11] etr_vkn_wrap_test.c: the C twins of the five draw wrappers (hle_etr_vkn_wrap.c) against the game's own code: the fixtures of
# etr_vkn_wrap_ref.py (unicorn on main.raw; regenerate: python dm/host/tests/etr_vkn_wrap_ref.py <main.raw> dm/host/tests/etr_vkn_wrap_fix.inc 24).
t=etr_vkn_wrap_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_wrap.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $v = plain ] && grep -E "^(table|fused|verify|np0|threads)" $B/out_${t}_plain.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [2.3 27.11] etr_vkn_loop_pre_test.c: our own pre-pass surface loop (hle_etr_vkn_loop_pre.c) against the game's own code: the fixtures of
# etr_vkn_loop_pre_ref.py (unicorn on main.raw; regenerate: python dm/host/tests/etr_vkn_loop_pre_ref.py <main.raw> dm/host/tests/etr_vkn_loop_pre_fix.inc 30).
t=etr_vkn_loop_pre_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_loop_pre.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $v = plain ] && grep -E "^(image|verify|parrec|threads|preorder)" $B/out_${t}_plain.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [2.4 28.11] etr_vkn_loop_shade_test.c: our own shading surface loops (hle_etr_vkn_loop_shade.c) against the game's own code: the fixtures of
# etr_vkn_loop_shade_ref.py (unicorn on main.raw; regenerate: python dm/host/tests/etr_vkn_loop_shade_ref.py <main.raw> dm/host/tests/etr_vkn_loop_shade_fix.inc 30).
t=etr_vkn_loop_shade_test
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_loop_shade.c -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>$B/err_${t}_$v.txt; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"
    [ $v = plain ] && grep -E "^(image|verify|debug|threads)" $B/out_${t}_plain.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt $B/err_${t}_$v.txt | head -30; }
done
# [0.5 / 0.7 27.11] etr_vkn_r05_test.c: the guest thread's host name (hle_thread_name.h) and the texture memory census report on a mock
# table (hle_etr_vkn_texmem.c); plain and ASan. + hle_thread.c with the naming in t_condvar.
t=etr_vkn_r05_test
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_texmem.c -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^names" $B/out_${t}_$v.txt
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|missing|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
done
# [4.3 28.11] etr_vkn_post_test.c: the driver side of "the reduction chains as compute" (hle_etr_vkn_post.c + its SPIR-V side) with the real
# core (vkn_rpass.c, vkn_heap.c, vkn_mtf.c) on the mock's journal + validator. Plain, ASan + UBSan, TSan.
t=etr_vkn_post_test
PSRC="dm/host/hle_etr_vkn_post.c dm/host/hle_etr_vkn_post_spv.c dm/gfx/vkn/vkn_mtf.c dm/gfx/vkn/vkn_rpass.c dm/gfx/vkn/vkn_mt.c dm/gfx/vkn/vkn_heap.c dm/gfx/vkn/vkn_core.c dm/gfx/vkn/vkn_mprof.c dm/gfx/vkn/vkn_mprof_dump.c dm/gfx/vkn/vkn_pso.c dm/gfx/vkn/vkn_sync.c"
for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    if ! gcc $D $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c $PSRC -Wl,--unresolved-symbols=ignore-all -lpthread -lm > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | grep -v vkn_mock_vk.h | head -10
    ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 die_after_fork=0" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^(programs|on|verify):" $B/out_${t}_$v.txt | cut -c1-400
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|VALIDATION|runtime error|ERROR|ThreadSanitizer" $B/out_${t}_$v.txt | head -30; }
done
# [4.3 28.11] etr_vkn_post_spv_test.c: the SPIR-V side of "the reduction chains as compute" (hle_etr_vkn_post_spv.c): the class of a fragment
# module, the compute module made of it, the copying vertex stage, the triangle cover test; with the pack (work/shaders-live65k) every
# fragment / vertex module; every written compute module through spirv-val. Plain, ASan + UBSan.
t=etr_vkn_post_spv_test
PPACK="$WT/../work/shaders-live65k"; [ -d "$PPACK" ] || PPACK=""
POUT=$B/post_out; rm -rf $POUT; mkdir -p $POUT
for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    if ! gcc -std=gnu11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Wno-unused-parameter $f -no-pie -o $B/${t}_$v dm/host/tests/$t.c dm/host/hle_etr_vkn_post_spv.c > $B/build_${t}_$v.txt 2>&1; then echo "$t [$v]: BUILD FAILED"; head -40 $B/build_${t}_$v.txt; rc=2; continue; fi
    grep -i warning $B/build_${t}_$v.txt | head -10
    pk="$PPACK"; po=$POUT; [ $v != plain ] && { pk=""; po=""; }   # (the pack and the files once: plain)
    ASAN_OPTIONS=detect_leaks=0 POST_PACK="$pk" POST_OUT="$po" $B/${t}_$v > $B/out_${t}_$v.txt 2>&1; r=$?
    echo "$t [$v]: $(tail -1 $B/out_${t}_$v.txt) (exit $r)"; [ $v = plain ] && grep -E "^pack" $B/out_${t}_$v.txt | cut -c1-700
    [ $r -ne 0 ] && { rc=1; grep -E "FAIL|runtime error|ERROR" $B/out_${t}_$v.txt | head -30; }
done
PVAL=${VULKAN_SDK_BIN:-/opt/VulkanSDK/1.4.363.1/Bin}/spirv-val.exe
if [ -x $PVAL ] && command -v wslpath > /dev/null; then
    nv=0; nbad=0; for m in $POUT/*.spv; do [ -f "$m" ] || continue; nv=$((nv + 1)); cp "$m" "$WT/../work/post_val_$$.spv" 2>/dev/null || continue
        if ! $PVAL --target-env vulkan1.1 "$(wslpath -w "$WT/../work/post_val_$$.spv")" > $B/val.txt 2>&1; then nbad=$((nbad + 1)); echo "spirv-val: $(basename $m) INVALID"; head -5 $B/val.txt; rc=1; fi; done
    rm -f "$WT/../work/post_val_$$.spv"; echo "spirv-val (vulkan1.1, 4.3): $nv compute modules, $nbad invalid"
else echo "spirv-val (4.3): not found, skipped"; fi
# hle_thread.c (thread names) with the condition-variable test t_condvar.c (as dm/host/tests/Makefile, glibc: the Android-only calls stubbed)
printf '#define _GNU_SOURCE\n#include <pthread.h>\n#include <unistd.h>\npid_t pthread_gettid_np(pthread_t t) { (void)t; return gettid(); }\nint task_threads(void) { return 1; }\nint thread_get_state(void) { return 1; }\nint thread_info(void) { return 1; }\nint thread_resume(void) { return 1; }\nint thread_suspend(void) { return 1; }\n' > $B/glibc_stubs.c
if gcc -std=gnu11 -D_GNU_SOURCE -O1 -w -DDM_TEST_HOOKS -Idm/host -Idm/android/compat/include -o $B/t_condvar dm/host/tests/t_condvar.c dm/host/tests/t_condvar_stub.c dm/host/hle_thread.c $B/glibc_stubs.c -lpthread > $B/build_t_condvar.txt 2>&1; then
    timeout 300 $B/t_condvar > $B/out_t_condvar.txt 2>&1; r=$?; echo "t_condvar (hle_thread.c): $(tail -1 $B/out_t_condvar.txt) (exit $r)"; [ $r -ne 0 ] && rc=1
else echo "t_condvar (hle_thread.c): BUILD FAILED"; grep -E "error" $B/build_t_condvar.txt | head -10; rc=2; fi
# [4.8 29.11] etr_vkn_mp_test.sh: RelaxedPrecision on the colour math (hle_etr_vkn_mp_spv.cpp): fixtures, the interpreter, the pack census and
# verdicts, the chain with DM_VK_NATIVE_MEDIUMP=1, the allow list current, spirv-val (several minutes with the pack)
if B=$B/mp WT="$WT" bash <(tr -d '\r' < "$WT/dm/host/tests/etr_vkn_mp_test.sh") > $B/out_etr_vkn_mp.txt 2>&1; then echo "etr_vkn_mp_test: $(grep -E '^etr_vkn_mp_test rc' $B/out_etr_vkn_mp.txt)"
else echo "etr_vkn_mp_test: FAILED"; grep -E "FAIL|DIFFERS|INVALID|BUILD" $B/out_etr_vkn_mp.txt | head -20; rc=1; fi
# [Р1 2.12] etr_hangwatch_test.sh: the hang watch (hle_hangwatch.c) and its report body (hle_thread.c dm_thread_hang_report); plain, ASan, TSan
if B=$B/hangwatch WT="$WT" bash <(tr -d '\r' < "$WT/dm/host/tests/etr_hangwatch_test.sh") > $B/out_etr_hangwatch.txt 2>&1; then grep -E "^etr_hangwatch_test" $B/out_etr_hangwatch.txt
else echo "etr_hangwatch_test: FAILED"; grep -E "FAIL|BUILD|ThreadSanitizer|ERROR" $B/out_etr_hangwatch.txt | head -20; rc=1; fi
# [6.7 3.12] etr_jobs_test.sh: the job worker layout DM_JOB_THREADS and the job census (hle_etr_jobs.c); plain, ASan, TSan
if B=$B/jobs WT="$WT" bash <(tr -d '\r' < "$WT/dm/host/tests/etr_jobs_test.sh") > $B/out_etr_jobs.txt 2>&1; then grep -E "^etr_jobs_test" $B/out_etr_jobs.txt
else echo "etr_jobs_test: FAILED"; grep -E "FAIL|BUILD|ThreadSanitizer|ERROR" $B/out_etr_jobs.txt | head -20; rc=1; fi
# [5.7 2.12] etr_vkn_taalite_test.sh: DM_VK_NATIVE_TAALITE - our TAA / last-pass modules against the translated ones in the interpreter (both packs),
# the interface check, the chain, the driver side on the mock (plain, ASan, TSan), the generated words current, spirv-val
if B=$B/taalite WT="$WT" bash <(tr -d '\r' < "$WT/dm/host/tests/etr_vkn_taalite_test.sh") > $B/out_etr_vkn_taalite.txt 2>&1; then echo "etr_vkn_taalite_test: $(grep -E '^etr_vkn_taalite_test rc' $B/out_etr_vkn_taalite.txt)"
else echo "etr_vkn_taalite_test: FAILED"; grep -E "FAIL|DIFFERS|INVALID|BUILD" $B/out_etr_vkn_taalite.txt | head -20; rc=1; fi
# [7.1/7.2 3.12] etr_vkn_gext_test.sh: DM_VK_NATIVE_GATHEREXT - modules without ImageGatherExtended (our TAA module + the whole pack, the
# interpreter: the same bits), the driver side on the mock (plain, ASan, TSan), spirv-val
if B=$B/gext WT="$WT" bash <(tr -d '\r' < "$WT/dm/host/tests/etr_vkn_gext_test.sh") > $B/out_etr_vkn_gext.txt 2>&1; then echo "etr_vkn_gext_test: $(grep -E '^etr_vkn_gext_test rc' $B/out_etr_vkn_gext.txt)"
else echo "etr_vkn_gext_test: FAILED"; grep -E "FAIL|differs|INVALID|BUILD" $B/out_etr_vkn_gext.txt | head -20; rc=1; fi
# [6.8 3.12] etr_gfast_test.sh: DM_GAME_FAST (hle_etr_gfast.c: stub words, modes, live A/B) + DM_GAME_PCPROF (hle_etr_gprof.c: codes, frame walk); plain, ASan, TSan
if B=$B/gfast WT="$WT" bash <(tr -d '' < "$WT/dm/host/tests/etr_gfast_test.sh") > $B/out_etr_gfast.txt 2>&1; then grep -E "^etr_gfast_test|^game_hot" $B/out_etr_gfast.txt
else echo "etr_gfast_test: FAILED"; grep -E "FAIL|BUILD|ThreadSanitizer|ERROR" $B/out_etr_gfast.txt | head -20; rc=1; fi
# [dup 3.12] etr_dup_test.sh: DM_ETR_DUP_TCREC (mode, trampoline words), the census by state, DM_ETR_JOBPROF (job stacks, ring pump); plain, ASan,
# TSan. The trampolines against the game's own block in unicorn: Windows python dm/host/tests/etr_dup_tc_ref.py work/exefs-update/main.raw <B>/dup/tc_page.bin
if B=$B/dup WT="$WT" bash <(tr -d '\r' < "$WT/dm/host/tests/etr_dup_test.sh") > $B/out_etr_dup.txt 2>&1; then grep -E "^etr_dup_test" $B/out_etr_dup.txt
else echo "etr_dup_test: FAILED"; grep -E "FAIL|BUILD|ThreadSanitizer|ERROR" $B/out_etr_dup.txt | head -20; rc=1; fi
# [jobs2 3.12] etr_jobs2_test.sh: the job-system trampolines (words, list, A/B, the chain census); plain, ASan (the unicorn run of them on
# main.raw: dm/host/tests/jobs2_loop_check.py <B>/jobs2/tramps.bin, Windows python)
if B=$B/jobs2 WT="$WT" bash <(tr -d '\r' < "$WT/dm/host/tests/etr_jobs2_test.sh") > $B/out_etr_jobs2.txt 2>&1; then grep -E "^etr_jobs2_test" $B/out_etr_jobs2.txt
else echo "etr_jobs2_test: FAILED"; grep -E "FAIL|BUILD|ERROR" $B/out_etr_jobs2.txt | head -20; rc=1; fi
echo "etr_vkn_test rc $rc"
exit $rc
