#!/bin/bash
# [ETERNAL defaults 3.12] Host test of the defaults table (hle_etr_defaults.{h,c}): WSL gcc, plain, ASan + UBSan, TSan; the env files of our runs
# (work/ab/play-fast44.env = the owner's games, work/ab/f36-base.env = the run base; ENV_FILES="<paths>" to name others) against an empty
# environment, and a source check: no built reader of route B names a key the table calls obsolete (category в / a diagnostic without a reader).
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/host/tests/etr_defaults_test.sh
# (a CRLF checkout: pipe it through tr -d '\r' first; WT=<tree> B=<build dir> when run from a copy)
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-defaults}; mkdir -p $B   # owner 26.11: nothing on C:
ENV_FILES=${ENV_FILES:-"$WT/../work/ab/play-fast44.env $WT/../work/ab/f36-base.env"}
cd "$WT"
D="-std=gnu11 -D_GNU_SOURCE -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -g -O1 -Wall -Wextra -Wno-unused-parameter -Idm/android/compat/include -Idm/host"
rc=0
for v in plain asan tsan; do
  case $v in plain) F="";; asan) F="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined";; tsan) F="-fsanitize=thread";; esac
  gcc $D $F dm/host/tests/etr_defaults_test.c -o $B/etr_defaults_$v -lpthread 2>$B/etr_defaults_$v.build.log || { echo "etr_defaults_test [$v]: BUILD FAILED"; grep -E "error" $B/etr_defaults_$v.build.log | head; rc=2; continue; }
  grep -i warning $B/etr_defaults_$v.build.log | head -10
  if ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" $B/etr_defaults_$v $ENV_FILES >$B/etr_defaults_$v.log 2>$B/etr_defaults_$v.err; then echo "etr_defaults_test [$v]: $(tail -1 $B/etr_defaults_$v.log)"
  else echo "etr_defaults_test [$v]: FAIL"; grep -E "FAIL|ERROR|runtime error|ThreadSanitizer" $B/etr_defaults_$v.log $B/etr_defaults_$v.err | head -20; rc=1; fi
done
# the source check: the readers route B builds (the Android CMake: dm/host/hle_*.c + the host core, dm/gfx/*.c, dm/gfx/nvn|tex|vkn, the
# presenter, the adapter's null backend, the engine's pure units) must not name an obsolete key; the translator's own files are not built
SRC=$(ls dm/host/*.c dm/host/*.cpp dm/gfx/*.c dm/gfx/nvn/*.c dm/gfx/tex/*.c dm/gfx/vkn/*.c dm/gfx/vkn/*.cpp dm/android/*.c dm/android/*.cpp \
        dm/gfx/vulkan/nvn_vk.c dm/gfx/vulkan/nvn_vk_absent.c dm/gfx/vulkan/engine/xbg_shader_key.c dm/gfx/vulkan/engine/xbg_texture.c \
        dm/gfx/vulkan/engine/xbg_spirv_{ldc,lone,peep,quad,temps,warp,wide}.cpp 2>/dev/null | grep -v -e hle_etr_defaults.c -e '/hle_nvn.c$')
bad=0
for k in $($B/etr_defaults_plain --old-keys | tr -d '\r'); do
  hits=$(grep -l "\"$k\"" $SRC 2>/dev/null | tr '\n' ' ')
  [ -n "$hits" ] && { echo "etr_defaults_test [source]: FAIL: $k is called obsolete, but $hits read it"; bad=1; }
done
[ $bad = 0 ] && echo "etr_defaults_test [source]: no built reader names an obsolete key ($($B/etr_defaults_plain --old-keys | wc -l) keys)" || rc=1
echo "table: $B/etr_defaults_plain.log, boot lines: $B/etr_defaults_plain.err"
exit $rc
