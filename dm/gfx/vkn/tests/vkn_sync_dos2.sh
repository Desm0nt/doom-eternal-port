#!/bin/bash
# [ETERNAL route B] What dm/gfx/vkn took from DOS2 and how it differs now. Base: dos2-port wt-vk, branch dos2-vk, commit BASE below
# (files copied 25.11.2026, package 1.2 of docs/NATIVE_PLAN_2026-11-25.md). For a later sync: run this, read the diffs, take DOS2's
# newer commits file by file (git -C $DOS2 log BASE..dos2-vk -- dm/gfx/vkn/<file>), keep the [ETERNAL] lines, move BASE here.
#   live   built in this port (guard DM_GAME_DOS2 || DM_VKN_CORE) and covered by tests/vkn_core_test.c;
#   inert  copied byte for byte, still DM_GAME_DOS2 only (compile to nothing here): each needs DOS2 modules this port does not have
#          (vkn_draw / vkn_fx / vkn_ui / vkn_post / vkn_rt / vkn_state / vkn_tex / vkn_shader, nr/*, nb/*, translator xbg_* headers);
#          the package that needs one lifts it (1.3-1.5: none; 2.1 frame, 2.4 pass, 2.8 prof, 3.2 shlib, 3.3 warm / seed, 4.3 bcgpu / drv);
#   test   the DOS2 mock (tests/vkn_mock_vk.h) with its DOS2 shader-loader part behind VKN_MOCK_SHLIB.
# Usage (Git Bash): bash dm/gfx/vkn/tests/vkn_sync_dos2.sh [-d]   (-d: print the diffs, not only the status)
BASE=65843fe3ab54bd70d70717b6b1b6e2c039a41c6d
DOS2=${DOS2:?set DOS2 to the DOS2 port tree (its wt-vk worktree)}
here=$(cd "$(dirname "$0")/.." && pwd)
LIVE="vkn.h vkn_core.c vkn_mirror.c vkn_mirror.h vkn_astc.c vkn_astc.h vkn_policy.h vkn_bcgpu.c vkn_bcgpu.h vkn_shlib_bc.cpp vkn_drv.h"   # [4.3 27.11] + bcgpu / shlib_bc (live), vkn_drv.h (DOS2 parts guarded; route B twin dm/host/hle_etr_vkn_drv.c)
INERT="vkn_frame.c vkn_frame.h vkn_pass.c vkn_pass.h vkn_pass_tile.inc vkn_pass_tile_head.inc vkn_read.c vkn_read.h vkn_warm.c vkn_warm.h
       vkn_seed.c vkn_seed.h vkn_prof.c vkn_prof.h vkn_shlib.cpp vkn_shlib.h vkn_drv.c"
show() {   # kind, our path, DOS2 path
    local t; t=$(mktemp)
    git -C "$DOS2" show "$BASE:$3" > "$t" 2>/dev/null || { echo "$1  $2: not in DOS2 $BASE"; rm -f "$t"; return; }
    local n; n=$(diff --strip-trailing-cr "$t" "$here/$2" | grep -c '^[<>]')
    local head; head=$(git -C "$DOS2" log -1 --format=%h dos2-vk -- "$3" 2>/dev/null)
    echo "$1  $2: $n changed lines vs $BASE; DOS2 dos2-vk last touched it in $head"
    [ "$D" = 1 ] && [ "$n" != 0 ] && diff --strip-trailing-cr -u "$t" "$here/$2" | sed 's/^/    /'
    rm -f "$t"
}
D=0; [ "${1:-}" = -d ] && D=1
for f in $LIVE; do show live "$f" "dm/gfx/vkn/$f"; done
for f in $INERT; do show inert "$f" "dm/gfx/vkn/$f"; done
show test tests/vkn_mock_vk.h dm/gfx/vulkan/engine/tests/vkn_mock_vk.h
