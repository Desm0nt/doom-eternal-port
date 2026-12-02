#!/bin/bash
# [ETERNAL route B 3.2] The shader library's comparison test (etr_vkn_shlib_test.cpp: route B's library + chain against the translator's
# loader, word for word, over the whole pack): build under WSL and run it for every device model.
# [7.4 3.12] A translator test: not in the Eternal set since the translator left the build (dm/android/CMakeLists.txt DM_WITH_TRANSLATOR=OFF).
# It compiles xbg_game.cpp itself (the code stays in the tree), so it still works as a frozen reference: run it by hand after a change of
# route B's SPIR-V chain (hle_etr_vkn_spv.cpp, the xbg_spirv_* rewrites) to see the chain still matches what the translator gave.
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash -c "WT=<port root> bash <(tr -d '\r' < .../dm/host/tests/etr_vkn_shlib_test.sh) [limit] [models...]"
# Env: WT = the worktree (/mnt/<drive>/... form), B = the build / copy directory (default ~/etr-shlib-test), SHADERS = the pack (default
# <doom-eternal-port>/work/shaders-vk: the pack the phone has as dm/shaders). The tree and the pack are copied into the Linux file system
# first (gcc's #pragma once on /mnt is unreliable; the 1.1 GB pack reads much faster there; the test writes its spv-override next to it).
set -u
here=$(cd "$(dirname "$0")" 2>/dev/null && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
PORT=$(dirname "$WT")
SHADERS=${SHADERS:-$PORT/work/shaders-vk}
LIMIT=${1:-0}; shift || true
MODELS=${*:-turnip stock stock-warp32 mali nodev turnip-tidy0}
NDK=${ANDROID_NDK_HOME:-/opt/android-ndk-r29}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include
B=${B:-$HOME/etr-shlib-test}; mkdir -p $B/inc/android $B/obj $B/pack/shaders $B/src/dm
[ -d $B/inc/vulkan ] || cp -r $NDK/vulkan $NDK/vk_video $B/inc/
[ -f $B/inc/zlib.h ] || cp $NDK/zlib.h $NDK/zconf.h $B/inc/
cat > $B/inc/android/hardware_buffer.h <<'EOF'
// host shim of the NDK header: only what xbg_game.cpp names (never called by this test)
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct AHardwareBuffer AHardwareBuffer;
typedef struct AHardwareBuffer_Desc { uint32_t width, height, layers, format; uint64_t usage; uint32_t stride, rfu0; uint64_t rfu1; } AHardwareBuffer_Desc;
enum { AHARDWAREBUFFER_FORMAT_BLOB = 0x21 };
enum { AHARDWAREBUFFER_USAGE_CPU_READ_RARELY = 2ULL, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN = 3ULL, AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY = 2ULL << 4,
       AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN = 3ULL << 4, AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER = 1ULL << 24 };
int AHardwareBuffer_allocate(const AHardwareBuffer_Desc *desc, AHardwareBuffer **out);
void AHardwareBuffer_release(AHardwareBuffer *buffer);
void AHardwareBuffer_describe(const AHardwareBuffer *buffer, AHardwareBuffer_Desc *desc);
int AHardwareBuffer_lock(AHardwareBuffer *buffer, uint64_t usage, int32_t fence, const void *rect, void **out);
int AHardwareBuffer_unlock(AHardwareBuffer *buffer, int32_t *fence);
int AHardwareBuffer_sendHandleToUnixSocket(const AHardwareBuffer *buffer, int socketFd);
#ifdef __cplusplus
}
#endif
EOF
rsync -a --delete --exclude ios --exclude third_party/zlib-ng "$WT/dm/" $B/src/dm/
rsync -a --delete "$SHADERS/" $B/pack/shaders/
cd $B/src
D="-D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -DVK_USE_PLATFORM_ANDROID_KHR -O1 -g -w -I$B/inc -Idm/gfx/vulkan -Idm/gfx/nvn/include -Idm/host -Idm -Idm/android/compat/include"
OBJS=""
for f in dm/gfx/vulkan/engine/*.cpp dm/gfx/vulkan/engine/*.c dm/host/hle_etr_vkn_spv.cpp dm/host/hle_etr_vkn_shlib.c dm/host/tests/etr_vkn_shlib_test.cpp; do
  b=$(basename $f); case $b in xbg_game.cpp) continue;; esac   # (the test includes it)
  o=$B/obj/$b.o; OBJS="$OBJS $o"
  dep=$f; [ $b = etr_vkn_shlib_test.cpp ] && dep=dm/gfx/vulkan/engine/xbg_game.cpp
  [ $o -nt $f ] && [ $o -nt $dep ] && continue
  if [[ $f == *.cpp ]]; then g++ -std=c++17 $D -c $f -o $o || exit 2; else gcc -std=gnu11 $D -c $f -o $o || exit 2; fi
done
g++ -no-pie -rdynamic -o $B/etr_vkn_shlib_test $OBJS -Wl,--unresolved-symbols=ignore-all -lpthread -ldl -l:libz.so.1 || exit 2
rc=0
for m in $MODELS; do
  $B/etr_vkn_shlib_test $m $B/pack/shaders $LIMIT > $B/out_$m.txt 2>&1; r=$?
  grep -v "^DIFF\|^\[dm\]\|^\[xbg\]" $B/out_$m.txt | tail -5
  [ $r -ne 0 ] && { rc=1; grep "^DIFF\|FAIL\|signal\|Segmentation" $B/out_$m.txt | head -20; }
done
echo "etr_vkn_shlib_test rc $rc"
exit $rc
