#!/bin/bash
# [5.5f.3 / 5.5f.4 / 5.5f.5] Host tests of hle_fs.c (descriptor tables, the save commit over Android's clonefile) and hle_audio.c (AAudio queue
# ownership and device recovery on a mock AAudio) with WSL gcc: plain, ASan + UBSan, TSan (audio only).
#   t_fs_f345   - tests/t_fs_f345.c + t_fs_stub.c + t_clonefile_inj.c (clonefile.c with an injectable readdir)
#   t_fs_f6a    - tests/t_fs_f6a.c + t_fs_stub.c + t_clonefile_inj.c ([5.5f.11]: RomFS name index, commit under its mount's lock)
#   t_fs_s64    - tests/t_fs_s64.c + t_fs_stub.c + t_clonefile_inj.c ([6.4]: RomFS closes by a closer thread, opens without the mount's lock)
#   t_aaudio    - tests/t_aaudio.c (includes hle_audio.c; aaudio_mock/aaudio/AAudio.h)
# Run from Git Bash:  MSYS_NO_PATHCONV=1 wsl bash <port root>/dm/host/tests/fs_audio_wsl_test.sh
# ONLY=t_fs_f345 / ONLY=t_aaudio runs one. Build output in $B (default <tree>/../work/hosttest-fsau); the file tests' scratch files in /dev/shm
# (tmpfs, memory: renameat2 RENAME_EXCHANGE does not work on the /mnt/g 9p mount, and nothing goes to C:).
set -u
here=$(cd "$(dirname "$0")" && pwd)
WT=${WT:-$(cd "$here/../../.." && pwd)}
B=${B:-$WT/../work/hosttest-fsau}; mkdir -p $B
H=$WT/dm/host; T=$H/tests
D="-std=gnu11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare -Wno-missing-field-initializers -I$H -I$WT/dm/android/compat/include"
rc=0
run() {   # name variant cmd...
  local t=$1 v=$2; shift 2
  "$@" > $B/out_${t}_$v.txt 2>&1; local r=$?
  echo "$t [$v]: $(grep -E '^== ' $B/out_${t}_$v.txt | tail -1) (exit $r)"
  if [ $r != 0 ]; then grep -E "FAIL|ERROR|Sanitizer|WARNING: ThreadSanitizer|runtime error" $B/out_${t}_$v.txt | head -20; rc=1; fi
}
SHM=$(mktemp -d /dev/shm/fsau.XXXXXX)
if [ -z "${ONLY:-}" ] || [ "$ONLY" = t_fs_f345 ]; then
  t=t_fs_f345
  for v in plain asan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
    gcc $D $f -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -include $T/linux_compat/linux_compat.h -o $B/${t}_$v $T/t_fs_f345.c $T/t_fs_stub.c $T/t_clonefile_inj.c -lpthread > $B/build_${t}_$v.txt 2>&1 \
      || { echo "$t [$v]: BUILD FAILED"; grep -E "error" $B/build_${t}_$v.txt | head; rc=1; continue; }
    grep -E "warning" $B/build_${t}_$v.txt | head -5
    run $t $v env TMPDIR=$SHM ASAN_OPTIONS=detect_leaks=0 $B/${t}_$v
  done
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = t_fs_f6a ]; then   # [5.5f.11] RomFS name index, the save commit under its mount's lock (TSan: a commit thread)
  t=t_fs_f6a
  for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    gcc $D $f -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -include $T/linux_compat/linux_compat.h -o $B/${t}_$v $T/t_fs_f6a.c $T/t_fs_stub.c $T/t_clonefile_inj.c -lpthread > $B/build_${t}_$v.txt 2>&1       || { echo "$t [$v]: BUILD FAILED"; grep -E "error" $B/build_${t}_$v.txt | head; rc=1; continue; }
    grep -E "warning" $B/build_${t}_$v.txt | head -5
    run $t $v env TMPDIR=$SHM ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" $B/${t}_$v
  done
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = t_fs_s64 ]; then   # [6.4] RomFS closes by the closer thread, opens without the mount's lock, the .holes probe, fadvise
  t=t_fs_s64
  for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    gcc $D $f -DDM_GAME_DOOM=1 -DDM_GAME_ETERNAL=1 -include $T/linux_compat/linux_compat.h -o $B/${t}_$v $T/t_fs_s64.c $T/t_fs_stub.c $T/t_clonefile_inj.c -lpthread > $B/build_${t}_$v.txt 2>&1       || { echo "$t [$v]: BUILD FAILED"; grep -E "error" $B/build_${t}_$v.txt | head; rc=1; continue; }
    grep -E "warning" $B/build_${t}_$v.txt | head -5
    run $t $v env TMPDIR=$SHM ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1" $B/${t}_$v
  done
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = t_aaudio ]; then
  t=t_aaudio
  for v in plain asan tsan; do
    f=""; [ $v = asan ] && f="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"; [ $v = tsan ] && f="-fsanitize=thread"
    gcc $D $f -I$T/aaudio_mock -o $B/${t}_$v $T/t_aaudio.c -lpthread > $B/build_${t}_$v.txt 2>&1 \
      || { echo "$t [$v]: BUILD FAILED"; grep -E "error" $B/build_${t}_$v.txt | head; rc=1; continue; }
    grep -E "warning" $B/build_${t}_$v.txt | head -5
    run $t $v env ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1" $B/${t}_$v
  done
fi
rm -rf $SHM
exit $rc
