# 安卓宿主构建（NDK，arm64-v8a）。源文件清单不手抄：从 dm/host/Makefile 的 SRC / GFX / LIBDEFLATE 取（与 iOS 的 ios/tools/gen_build.py 同一思路），
# 排除 Mac 专用（*_mac.*）、Objective-C（*.m，安卓另有实现）与 main.c（单独编：命令行 dmhost 用原名 main，App 的 libdm.so 以 -Dmain=dm_main 编）。
# 汇编（Mach-O 写法）经 tools/asm_elf.py 转 ELF 后编；compat/ 只在安卓构建的头文件路径里，苹果构建看不到。
#
# 必需：-DDM_GEN_DIR=<目录>，内含由游戏文件生成的 dm_vault_tab.h / dm_hud_exp.h / dm_bright_levels.inc（生成方法同 dm/host/Makefile 对应规则，不入库）。
# 产物：dmhost（命令行，adb shell 跑，开发验证用）；libdm.so（App 的 JNI 宿主）。
#
# Android host build (NDK, arm64-v8a). The source list is not copied by hand: it is taken from SRC / GFX / LIBDEFLATE in dm/host/Makefile (the same idea as iOS's ios/tools/gen_build.py),
# excluding Mac-only files (*_mac.*), Objective-C (*.m, Android has its own implementations) and main.c (built separately: the command-line dmhost keeps the name main, the App's libdm.so is built with -Dmain=dm_main).
# Assembly (Mach-O syntax) is converted to ELF by tools/asm_elf.py before assembling; compat/ is only on the Android build's header path, invisible to Apple builds.
#
# Required: -DDM_GEN_DIR=<directory> containing dm_vault_tab.h / dm_hud_exp.h / dm_bright_levels.inc generated from the game files (generated as by the matching rules in dm/host/Makefile, not committed).
# Outputs: dmhost (command line, run from adb shell, for development checks); libdm.so (the App's JNI host).
cmake_minimum_required(VERSION 3.22)
project(dm_android C CXX ASM)
# [DOOM] Target game: d2r (upstream default, unchanged) | doom (lean core: no D2R feature code, no D2R-derived generated headers).
set(DM_GAME "d2r" CACHE STRING "Target game: d2r | doom | eternal")
set_property(CACHE DM_GAME PROPERTY STRINGS d2r doom eternal)
# [ETERNAL] DOOM Eternal (id Tech 7, same Switch port family) builds on the DOOM code base plus DM_GAME_ETERNAL for its differences.
if(DM_GAME STREQUAL "doom" OR DM_GAME STREQUAL "eternal")
  set(DM_GAME_DOOM ON)
  add_compile_definitions(DM_GAME_DOOM=1)
  if(DM_GAME STREQUAL "eternal")
    add_compile_definitions(DM_GAME_ETERNAL=1)
    # [route B] the shared native Vulkan core dm/gfx/vkn (from DOS2): its live modules build here (the rest stays DOS2-only until a package
    # lifts it); DM_VK_NATIVE (dm/host/hle_etr_vkn.c, default 0) decides at run time whether any of it runs.
    add_compile_definitions(DM_VKN_CORE=1)
  endif()
  # [ETERNAL 7.4 3.12, owner: "ideally replace the whole NVN with native"] DM_WITH_TRANSLATOR: the NVN -> Vulkan translator (route A, the
  # old path: gfx/vulkan/engine xbg_game.cpp / xbg_vulkan.cpp and what only they call) in the build. OFF by default for eternal: route B
  # (DM_VK_NATIVE=1) is the only path - host/hle_etr_safe.c forces it before every reader, the adapter gfx/vulkan/nvn_vk.c runs as the
  # null backend (its doors are counted no-ops), gfx/vulkan/nvn_vk_absent.c answers the adapter's remaining calls into the translator.
  # The engine's pure units route B links (SPIR-V rewrites, shader keys, BC / de-swizzle tables) stay. The code stays in the tree.
  # ON = the old build (DM_VK_NATIVE=0 / 2 reachable), for a bisect. Other games: ON (their only path).
  if(DM_GAME STREQUAL "eternal")
    set(DM_WITH_TRANSLATOR_DEFAULT OFF)
  else()
    set(DM_WITH_TRANSLATOR_DEFAULT ON)
  endif()
  set(DM_WITH_TRANSLATOR ${DM_WITH_TRANSLATOR_DEFAULT} CACHE BOOL "Build the NVN -> Vulkan translator (route A); eternal: OFF")
  if(NOT DM_WITH_TRANSLATOR)
    add_compile_definitions(DM_NO_TRANSLATOR=1)
    set(DM_NO_TRANSLATOR ON)
  endif()
  message(STATUS "DM_WITH_TRANSLATOR=${DM_WITH_TRANSLATOR} (DM_GAME=${DM_GAME})")
  # [ETERNAL 7.3б 3.12, owner: "NVN fully native, no old HLE NVN in the build"] DM_WITH_HLE_NVN: the old HLE NVN (gfx/nvn/hle_nvn.c: the
  # game's NVN loader and its 523 counting thunks gfx/nvn/nvn_thunks.S + nvn_entry.S, the NVN objects and the command recording the
  # translator replays). OFF by default for eternal without the translator: route B answers the loader itself (host/hle_etr_vkn_nvnd.c
  # takes the nvnBootstrapLoader import at DM_NO_HLE_NVN) and calls only what moved out of it - the present service gfx/nvn/nvn_present.c,
  # the sparse pools gfx/nvn/nvn_sparse.c, the host stacks / serials / graphics hold gfx/nvn/nvn_host.c (every game builds those).
  # The translator records through the HLE: DM_WITH_TRANSLATOR=ON needs DM_WITH_HLE_NVN=ON. Other games: ON (their only path).
  if(DM_GAME STREQUAL "eternal" AND NOT DM_WITH_TRANSLATOR)
    set(DM_WITH_HLE_NVN_DEFAULT OFF)
  else()
    set(DM_WITH_HLE_NVN_DEFAULT ON)
  endif()
  set(DM_WITH_HLE_NVN ${DM_WITH_HLE_NVN_DEFAULT} CACHE BOOL "Build the old HLE NVN (gfx/nvn/hle_nvn.c + its thunks); eternal without the translator: OFF")
  if(DM_WITH_TRANSLATOR AND NOT DM_WITH_HLE_NVN)
    message(FATAL_ERROR "DM_WITH_TRANSLATOR=ON needs DM_WITH_HLE_NVN=ON (the translator replays the HLE's command records)")
  endif()
  if(NOT DM_WITH_HLE_NVN)
    add_compile_definitions(DM_NO_HLE_NVN=1)
    set(DM_NO_HLE_NVN ON)
  endif()
  message(STATUS "DM_WITH_HLE_NVN=${DM_WITH_HLE_NVN} (DM_GAME=${DM_GAME})")
  # Empty stand-in gen dir (no game content); only needed so the include path / prefix map stay valid.
  if(NOT DM_GEN_DIR AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libadrenotools/CMakeLists.txt)
    get_filename_component(DM_GEN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../work/gen ABSOLUTE)   # public repository: <repository>/work/gen
  endif()
  if(NOT DM_GEN_DIR)
    get_filename_component(DM_GEN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../work/gen-doom ABSOLUTE)
  endif()
  file(MAKE_DIRECTORY ${DM_GEN_DIR})
elseif(NOT DM_GAME STREQUAL "d2r")
  message(FATAL_ERROR "DM_GAME must be d2r, doom or eternal (got '${DM_GAME}')")
endif()
# 产物里不留本机路径（断言带的 __FILE__、调试信息里的源文件 / 生成目录 / NDK 路径都会编进 libdm.so，暴露用户名与目录结构）：
# 一律换成中性前缀。长的在前（构建目录在源码树里面）。发布包核对见 tools/shell_apk.sh。
# No local paths in the products (__FILE__ in assertions and the source / generated / NDK paths in debug info all end up in libdm.so,
# exposing the user name and directory layout): replace them with neutral prefixes, longer ones first (the build directory is inside
# the source tree). The release package check is in tools/shell_apk.sh.
get_filename_component(DM_PATH_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
foreach(map "${CMAKE_BINARY_DIR}=build" "${DM_GEN_DIR}=gen" "${CMAKE_ANDROID_NDK}=ndk" "${DM_PATH_ROOT}=src")
  add_compile_options("-ffile-prefix-map=${map}")
endforeach()
add_subdirectory(../gfx/vulkan ${CMAKE_CURRENT_BINARY_DIR}/vulkan)

set(DM ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(HOST ${DM}/host)
if(NOT DM_GAME_DOOM AND (NOT DM_GEN_DIR OR NOT EXISTS ${DM_GEN_DIR}/dm_vault_tab.h))
  message(FATAL_ERROR "要 -DDM_GEN_DIR=<由游戏文件生成的宿主表头目录>（dm_vault_tab.h / dm_hud_exp.h / dm_bright_levels.inc，见 dm/host/Makefile）")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# App 与资源共享公开生成源码的指纹；输入清单由同一工具提供，变动会重新生成头文件。
# The app and resources share a fingerprint of public generator inputs; one tool supplies the dependencies.
set(DM_OVERLAY_TOOL ${DM}/ios/tools/overlay_contract.py)
get_filename_component(DM_REPO_ROOT ${DM}/.. ABSOLUTE)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DM_OVERLAY_TOOL})
execute_process(COMMAND ${Python3_EXECUTABLE} ${DM_OVERLAY_TOOL} --inputs
  OUTPUT_VARIABLE overlay_inputs RESULT_VARIABLE overlay_result OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT overlay_result EQUAL 0)
  message(FATAL_ERROR "Cannot read overlay contract dependencies")
endif()
string(REPLACE "\r\n" "\n" overlay_inputs "${overlay_inputs}")
string(REPLACE "\n" ";" overlay_inputs "${overlay_inputs}")
list(TRANSFORM overlay_inputs PREPEND "${DM_REPO_ROOT}/")
set(DM_OVERLAY_HEADER ${CMAKE_CURRENT_BINARY_DIR}/dm_overlay_contract.h)
add_custom_command(OUTPUT ${DM_OVERLAY_HEADER}
  COMMAND ${Python3_EXECUTABLE} ${DM_OVERLAY_TOOL} --repo-root ${DM_REPO_ROOT} --header ${DM_OVERLAY_HEADER}
  DEPENDS ${overlay_inputs} VERBATIM)

# Python 保留 Makefile 续行边界，避免 CMake 列表的反斜杠转义吞掉源码行。
# Python preserves Makefile continuations instead of CMake list escaping joining them.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${HOST}/Makefile ${CMAKE_CURRENT_SOURCE_DIR}/tools/host_sources.py)
execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/host_sources.py
  ${HOST}/Makefile ${CMAKE_CURRENT_BINARY_DIR}/host_sources.cmake
  RESULT_VARIABLE parse_result)
if(NOT parse_result EQUAL 0)
  message(FATAL_ERROR "Cannot parse host sources for Android")
endif()
include(${CMAKE_CURRENT_BINARY_DIR}/host_sources.cmake)
file(GLOB HLE_SRCS CONFIGURE_DEPENDS ${HOST}/hle_*.c)
file(GLOB GFX_SRCS CONFIGURE_DEPENDS ${DM}/gfx/*.c ${DM}/gfx/nvn/*.c ${DM}/gfx/tex/*.c ${DM}/gfx/vkn/*.c)
if(DM_NO_HLE_NVN)   # [ETERNAL 7.3б] no old HLE NVN: its file and its thunks (below) stay out
  list(REMOVE_ITEM GFX_SRCS ${DM}/gfx/nvn/hle_nvn.c)
endif()
if(DM_GAME_DOOM)
  # [DOOM] Lean core: explicit allowlist instead of the Makefile list (diag.c, dm_*.c game features, ios touch-game bridge are D2R-only).
  set(HOST_SRCS
    ${HOST}/crash.c ${HOST}/hle.c ${HOST}/loader.c ${HOST}/thread.c ${HOST}/dm_prof.c
    ${HOST}/dm_movie_decode.c
    ${DM}/ios/Sources/dm_touch_controls.c
    ${HOST}/doom_stubs.c)
  # D2R-only service-layer files (TACT/CASC, Granny, character name, private aim, target ranking).
  list(REMOVE_ITEM HLE_SRCS ${HOST}/hle_tact.c ${HOST}/hle_granny.c ${HOST}/hle_charname.c ${HOST}/hle_private_aim.c ${HOST}/hle_target.c)
  # libdeflate was only used by hle_tact.c (BLTE zlib blocks).
  set(LIBDEFLATE_SRCS)
  # hid six-axis / vibration-info entries live in hle_hid.c (gyro from the phone); hle_doom.c carried placeholder stubs for them.
  # A symbol may be force-taken only once (loader.c force_init dies on duplicates), so hle_hid.c registers its versions only once
  # hle_doom.c no longer has the placeholders. Re-checked whenever hle_doom.c changes.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${HOST}/hle_doom.c)
  file(READ ${HOST}/hle_doom.c DM_HLE_DOOM_TEXT)
  string(FIND "${DM_HLE_DOOM_TEXT}" "_ZN2nn3hid23GetSixAxisSensorHandles" DM_DOOM_SIX_STUB)
  string(FIND "${DM_HLE_DOOM_TEXT}" "_ZN2nn3hid22GetVibrationDeviceInfo" DM_DOOM_VIBINFO_STUB)
  if(DM_DOOM_SIX_STUB EQUAL -1)
    add_compile_definitions(DM_HID_SIXAXIS_HERE=1)
  else()
    message(STATUS "hle_doom.c still stubs the six-axis sensor: gyro (hle_hid.c) stays off")
  endif()
  if(DM_DOOM_VIBINFO_STUB EQUAL -1)
    add_compile_definitions(DM_HID_VIBINFO_HERE=1)
  endif()
endif()

# ---- 汇编：Mach-O → ELF | Assembly: Mach-O → ELF ----
set(ASM_SRCS)
set(NVN_ASM ${DM}/gfx/nvn/nvn_entry.S ${DM}/gfx/nvn/nvn_thunks.S)   # the HLE NVN's thunks (they jump into hle_nvn.c's slot table)
if(DM_NO_HLE_NVN)
  set(NVN_ASM)
endif()
foreach(s ${HOST}/entry.S ${NVN_ASM})
  get_filename_component(n ${s} NAME)
  set(out ${CMAKE_CURRENT_BINARY_DIR}/asm/${n})
  add_custom_command(OUTPUT ${out} COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/asm_elf.py ${s} ${out}
                     DEPENDS ${s} ${CMAKE_CURRENT_SOURCE_DIR}/tools/asm_elf.py VERBATIM)
  list(APPEND ASM_SRCS ${out})
endforeach()

set(ANDROID_SRCS
  ${CMAKE_CURRENT_SOURCE_DIR}/front_android.c
  ${CMAKE_CURRENT_SOURCE_DIR}/touch_android.c
  ${CMAKE_CURRENT_SOURCE_DIR}/haptics_android.c
  ${CMAKE_CURRENT_SOURCE_DIR}/perf_android.c
  ${CMAKE_CURRENT_SOURCE_DIR}/gpu_floor.c   # [gpu-floor] PNH-C01 (port-common gpu-floor)
  ${CMAKE_CURRENT_SOURCE_DIR}/stall_android.c
  ${CMAKE_CURRENT_SOURCE_DIR}/vulkan_present.cpp
  ${HOST}/hle_etr_vkn_spv.cpp   # [ETERNAL route B 2.5] compute SPIR-V rewrites (C door into the translator's pure rewrite)
  ${HOST}/hle_etr_vkn_sh_spv.cpp   # [ETERNAL route B 3.13] our exact patches over translated compute modules (DM_VK_NATIVE_SH)
  ${HOST}/hle_etr_vkn_mp_spv.cpp   # [ETERNAL route B 4.8] RelaxedPrecision on the colour math of fragment modules (DM_VK_NATIVE_MEDIUMP)
  ${HOST}/hle_etr_vkn_ncull_ref.cpp   # [ETERNAL route B 3.15б] the compute cull's CPU reference (the decompiled pre-pass vertex shader as C++)
  ${DM}/gfx/vkn/vkn_shlib_bc.cpp   # [ETERNAL route B 4.3 27.11] the GPU BC decoder / ASTC 4x4 encoder doors of vkn_bcgpu.c (SPIR-V, tables, self-test sets)
  ${DM}/gfx/vulkan/engine/xbg_spirv_wide.cpp   # [ETERNAL route B, wide ballot 26.11] the warp-aggregated append on the full subgroup (route B only)
  ${CMAKE_CURRENT_SOURCE_DIR}/vk_driver.c
  ${CMAKE_CURRENT_SOURCE_DIR}/vk_tramp.S
  ${CMAKE_CURRENT_SOURCE_DIR}/compat/clonefile.c
  ${CMAKE_CURRENT_SOURCE_DIR}/compat/digest.c
  ${CMAKE_CURRENT_SOURCE_DIR}/compat/mach_thread.c
  ${CMAKE_CURRENT_SOURCE_DIR}/compat/mach_symbols.c
  ${DM}/gfx/vulkan/nvn_vk.c)
if(DM_NO_TRANSLATOR)   # [ETERNAL 7.4] the translator's entry points the adapter still names, answered without it (never reached: the null backend)
  list(APPEND ANDROID_SRCS ${DM}/gfx/vulkan/nvn_vk_absent.c)
endif()

# 技能索引由玩家资源在仓外生成；公共只读桥复用同一套身份与过期校验。
# Generate the skill index outside the repository from the player's files; share identity and freshness checks.
if(NOT DM_GAME_DOOM)   # [DOOM] D2R skill-art bridge (reads D2R main+0x... addresses) and generated art table: not built for doom
if(NOT EXISTS ${DM_GEN_DIR}/dm_touch_native_art.c)
  message(FATAL_ERROR "Generate native_art/generate.py <romfs> --output-dir <DM_GEN_DIR> first")
endif()
list(APPEND ANDROID_SRCS
  ${DM}/ios/Sources/dm_touch_game_state.c
  ${DM}/ios/Sources/dm_touch_game_identity.c
  ${DM}/ios/Sources/dm_touch_game_bridge.c
  ${DM_GEN_DIR}/dm_touch_native_art.c)
endif()

add_library(dmcore STATIC ${HOST_SRCS} ${HLE_SRCS} ${GFX_SRCS} ${LIBDEFLATE_SRCS} ${ASM_SRCS} ${ANDROID_SRCS})
list(REMOVE_DUPLICATES HOST_SRCS)
target_include_directories(dmcore PUBLIC ${HOST} ${DM}/gfx/nvn/include ${CMAKE_CURRENT_SOURCE_DIR}/compat/include ${DM_GEN_DIR})
target_include_directories(dmcore PUBLIC ${DM}/ios/Sources)
# 与 Makefile 同档优化（-O1 -g）；dm_android_compat.h 强制包含；-fno-strict-aliasing 同苹果 clang 缺省行为下宿主对客体内存的读写习惯
# Same optimization level as the Makefile (-O1 -g); dm_android_compat.h force-included; -fno-strict-aliasing matches the host's habit of reading and writing guest memory under Apple clang's default behaviour
# [5.15e 1.12] DM_OPT: dmcore optimisation level (owner 1.12: -O2 by default after fast62-o2: CPU -0.3..0.6 ms, +0.5 fps; -O1 = DM_OPT=-O1)
set(DM_OPT "-O2" CACHE STRING "dmcore optimisation flag")
set(DM_CFLAGS ${DM_OPT} -g -Wall -Wno-unused-function -fno-strict-aliasing -include ${CMAKE_CURRENT_SOURCE_DIR}/compat/include/dm_android_compat.h)
target_compile_options(dmcore PUBLIC $<$<COMPILE_LANGUAGE:C>:${DM_CFLAGS} -std=gnu17>)
# [DOOM] Vulkan through trampolines (vk_tramp.S + vk_driver.c): the system loader or a custom driver (Turnip) through
# libadrenotools (BSD-2, third_party/libadrenotools); its hook libraries are packaged next to libdm.so (tools/build_apk.ps1).
set(BUILD_SHARED_LIBS_SAVED ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
# the public repository keeps it at <repository>/third_party (git submodule); the development tree one folder up
if(EXISTS ${DM_PATH_ROOT}/third_party/libadrenotools/CMakeLists.txt)
  set(DM_ADRENOTOOLS_DIR ${DM_PATH_ROOT}/third_party/libadrenotools)
else()
  set(DM_ADRENOTOOLS_DIR ${DM_PATH_ROOT}/../third_party/libadrenotools)
endif()
add_subdirectory(${DM_ADRENOTOOLS_DIR} ${CMAKE_CURRENT_BINARY_DIR}/adrenotools)
if(DM_GAME_DOOM)
  # [DOOM] zlib-ng 2.3.3 (zlib license, third_party/zlib-ng, third_party/README.md): NEON inflate for the game's zlib 1.2.3
  # (host/hle_zlib.c, DM_ZLIB_FAST; DOOM and DOOM Eternal). Native zng_* API (ZLIB_COMPAT OFF), so nothing clashes with the system
  # libz; static, built with the toolchain's Release flags (-O3), not dmcore's -O1. Only the library target is built (EXCLUDE_FROM_ALL).
  set(ZLIB_COMPAT OFF CACHE BOOL "" FORCE)
  set(ZLIB_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
  set(ZLIBNG_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
  set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(WITH_GTEST OFF CACHE BOOL "" FORCE)
  set(WITH_GZFILEOP OFF CACHE BOOL "" FORCE)
  set(WITH_NATIVE_INSTRUCTIONS OFF CACHE BOOL "" FORCE)
  set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
  add_subdirectory(${DM}/third_party/zlib-ng ${CMAKE_CURRENT_BINARY_DIR}/zlib-ng EXCLUDE_FROM_ALL)
  set_target_properties(zlib-ng PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_link_libraries(dmcore PRIVATE zlib-ng)
endif()
set(BUILD_SHARED_LIBS ${BUILD_SHARED_LIBS_SAVED})
target_compile_definitions(dmcore PRIVATE DM_ADRENOTOOLS=1)
target_link_libraries(dmcore PUBLIC dm_vulkan_engine adrenotools aaudio android log m dl)

# 命令行宿主：main.c 原样 | Command-line host: main.c as is
add_executable(dmhost ${HOST}/main.c)
target_link_libraries(dmhost PRIVATE -Wl,--whole-archive dmcore -Wl,--no-whole-archive)
target_link_options(dmhost PRIVATE -Wl,--no-undefined -Wl,-z,nostart-stop-gc -Wl,--export-dynamic)   # 导出符号：崩溃回溯里 dladdr 能认出宿主函数 | export symbols: dladdr in crash backtraces can name host functions

# App 用的共享库：main.c 以 -Dmain=dm_main 编（同 iOS），JNI 入口 jni_android.c
# Shared library for the App: main.c built with -Dmain=dm_main (as on iOS), JNI entry jni_android.c
# 独立目标只重命名 App 入口，避免影响同目录的命令行目标。
# Keep the renamed entry in a separate target: source properties would also
# rename main in the command-line dmhost target in this directory.
add_library(dm_app_main OBJECT ${HOST}/main.c)
target_link_libraries(dm_app_main PRIVATE dmcore)
target_compile_definitions(dm_app_main PRIVATE main=dm_main)
if(DM_GAME_DOOM)   # [DOOM] no D2R overlay contract / touch-art validation
  add_library(dm SHARED $<TARGET_OBJECTS:dm_app_main> ${CMAKE_CURRENT_SOURCE_DIR}/jni_android.c ${CMAKE_CURRENT_SOURCE_DIR}/text_input_jni.c ${CMAKE_CURRENT_SOURCE_DIR}/touch_android_jni.c)
else()
add_library(dm SHARED $<TARGET_OBJECTS:dm_app_main> ${CMAKE_CURRENT_SOURCE_DIR}/jni_android.c ${CMAKE_CURRENT_SOURCE_DIR}/text_input_jni.c ${CMAKE_CURRENT_SOURCE_DIR}/touch_android_jni.c ${CMAKE_CURRENT_SOURCE_DIR}/overlay_validate.c ${DM_OVERLAY_HEADER})
endif()
target_include_directories(dm PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(dm PRIVATE $<$<CONFIG:Debug>:DM_ANDROID_DEBUG_ENV=1>)
target_link_libraries(dm PRIVATE -Wl,--whole-archive dmcore -Wl,--no-whole-archive android)
target_link_options(dm PRIVATE -Wl,--no-undefined -Wl,-z,nostart-stop-gc -Wl,-Bsymbolic)   # 汇编按页寻址宿主全局（adrp + :lo12:）：库内符号就地绑定，不许被抢占 | assembly addresses host globals by page (adrp + :lo12:): symbols bind locally inside the library and cannot be preempted
