cmake_minimum_required(VERSION 3.22)
project(dm_vulkan LANGUAGES C CXX)
set(E ${CMAKE_CURRENT_SOURCE_DIR}/engine)
if(DM_NO_TRANSLATOR)
  # [ETERNAL 7.4] no translator (dm/android/CMakeLists.txt DM_WITH_TRANSLATOR=OFF): only the engine's pure units route B links (the SPIR-V
  # rewrites of hle_etr_vkn_spv.cpp / _sh_spv.cpp / _mp_spv.cpp, the shader key; the answers to the old code's remaining calls into the
  # translator are in dmcore, gfx/vulkan/nvn_vk_absent.c). xbg_texture.c: the CPU BC block decoder (route B's GPU BC self-test
  # vkn_shlib_bc.cpp checks against it). Not built: xbg_game.cpp (the translator), xbg_vulkan.cpp, xbg_command_clone.c, xbg_draw_plan.c, xbg_quad.c, xbg_stages.cpp, xbg_clear.cpp,
  # xbg_blit.cpp, xbg_depth.c, xbg_framebuffer.c, xbg_nvn.cpp, xbg_sampler.cpp, xbg_vertex.c and the rewrites only the translator ran.
  add_library(dm_vulkan_engine STATIC
   ${E}/xbg_shader_key.c ${E}/xbg_texture.c
   ${E}/xbg_spirv_quad.cpp ${E}/xbg_spirv_warp.cpp ${E}/xbg_spirv_lone.cpp ${E}/xbg_spirv_ldc.cpp ${E}/xbg_spirv_temps.cpp ${E}/xbg_spirv_peep.cpp)
else()
add_library(dm_vulkan_engine STATIC
 ${E}/xbg_game.cpp ${E}/xbg_shader_key.c ${E}/xbg_command_clone.c
 ${E}/xbg_draw_plan.c ${E}/xbg_vertex.c ${E}/xbg_quad.c ${E}/xbg_stages.cpp
 ${E}/xbg_clear.cpp ${E}/xbg_blit.cpp ${E}/xbg_texture.c ${E}/xbg_depth.c
 ${E}/xbg_framebuffer.c ${E}/xbg_vulkan.cpp ${E}/xbg_nvn.cpp ${E}/xbg_sampler.cpp ${E}/xbg_spirv_quad.cpp ${E}/xbg_spirv_warp.cpp ${E}/xbg_spirv_lone.cpp ${E}/xbg_spirv_ldc.cpp ${E}/xbg_spirv_temps.cpp ${E}/xbg_spirv_raster.cpp ${E}/xbg_spirv_gspass.cpp ${E}/xbg_spirv_poolidx.cpp ${E}/xbg_spirv_peep.cpp ${E}/xbg_spirv_bda.cpp ${E}/xbg_spirv_poolfb.cpp ${E}/xbg_spirv_occb.cpp)
endif()
target_include_directories(dm_vulkan_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ../nvn/include)
target_compile_features(dm_vulkan_engine PUBLIC cxx_std_17)
target_compile_options(dm_vulkan_engine PRIVATE -O2 -fno-strict-aliasing -Wall -Wextra -Wno-missing-field-initializers -Wno-format)
set_source_files_properties(${E}/xbg_texture.c PROPERTIES COMPILE_OPTIONS -fsigned-char)
set_target_properties(dm_vulkan_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(dm_vulkan_engine PUBLIC log nativewindow)   # Vulkan: trampolines in the Android host (vk_driver.c)
# nvn_vk.c is compiled in dmcore (host compatibility flags); engine deliberately
# reuses dmcore's nvn_tex.c / nvn_deswizzle.c rather than duplicate definitions.
