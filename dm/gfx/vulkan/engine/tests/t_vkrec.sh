#!/bin/sh
# [ETERNAL record-thread] Offline test of the DM_GFX_RECORD_THREAD packet protocol (xbg_game.cpp namespace vkrec) against mock Vulkan calls.
# Linux / WSL:  sh t_vkrec.sh   (set VK_INC to a directory holding vulkan/vulkan.h, e.g. the NDK sysroot/usr/include)
set -e
cd "$(dirname "$0")"
VK_INC=${VK_INC:-/usr/include}   # CXXEXTRA=-fsanitize=thread for a race check
awk '/^\/\/ \[ETERNAL record-thread\] DM_GFX_RECORD_THREAD=0\|1\|2/{p=1} /^struct Slot \{/{p=0} p' ../xbg_game.cpp | tr -d '\r' > /tmp/vkrec_block.inc
g++ -std=c++17 -O2 -g $CXXEXTRA -Wall -Wno-unused-function -pthread -idirafter "$VK_INC" -I/tmp -o /tmp/t_vkrec t_vkrec.cpp
/tmp/t_vkrec
