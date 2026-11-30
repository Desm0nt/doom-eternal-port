// [ETERNAL route B 5.1 29.11] DM_VK_NATIVE_CEIL=<mask> (docs/NATIVE_ROADMAP_2026-11-27.md, stage 5, row 5.1): the ceilings of the two
// geometry passes. Each bit takes one kind of GPU work out of one pass, so a series of phone runs (PROF=3, the owner's spot) gives the
// table "pass: vertices / triangle setup / pixels / empty draws" by the difference with the base (mask 0) in `gpu by pass: by context`.
// DIAGNOSTICS ONLY: with any bit the picture is broken (that is expected); default 0 = nothing changes, no command is added.
//
//   bit    pass (context)              what the draws of that pass become                      what the difference with the base is
//   0x01   DEPTH_OCCLUSION (5)         cull FRONT_AND_BACK (pipeline key)                       triangle setup + rasterisation + depth
//   0x02   DEPTH_OCCLUSION (5)         scissor 1x1 at the draw's scissor origin                 rasterisation + depth (setup stays)
//   0x04   DEPTH_OCCLUSION (5)         instanceCount 0 (indirect from our record)               everything but the empty draw itself
//   0x10   OPAQUE (7)                  cull FRONT_AND_BACK                                      setup + raster + pixel shading + G-buffer
//   0x20   OPAQUE (7)                  scissor 1x1                                              raster + pixel shading + G-buffer writes
//   0x40   OPAQUE (7)                  instanceCount 0                                          everything but the empty draws
//   0x80   OPAQUE (7)                  fragment stage = a constant writer (own FS only)         the material's pixel shader text
//   0x100  the full-screen light       fragment stage = a constant writer                       the light shader text
//          (fs key DM_VK_NATIVE_CEIL_LIGHT, default 4d47d50a08522a1c, any context)
//   0x200  [5.11] both passes          the program's set is not bound again when only its       GPU + CPU cost of re-binding the set for the
//          (5 / 7 and the chunks)      dynamic offsets changed (the same set and layout: the     offsets (the ceiling of step 5.15); the blocks
//                                      draw reads the previous draw's blocks - wrong picture)    read are wrong: geometry / materials jump
//   0x400  [5.11] the passes whose     a draw recorded with instanceCount 0 binds nothing (no    the pure cost of the empty command (run Д6:
//          zero bit (0x04 / 0x40) is   pipeline / dynamic state / heaps / sets / push / streams  0x444) against 0.85 / 0.50 us of the
//          on                          / index buffer) once one draw of the same VkRenderPass    empty draw with its state today
//                                      in this recording bound them; alone (no zero bit): nothing
// [5.1b 30.11] "DEPTH_OCCLUSION (5)" / "OPAQUE (7)" = the pass: the engine context AND PARREC's chunk recorders of it (13..16 / 17..20,
// hle_etr_vkn_ctx.h) - on the phone the lists are recorded on the chunks (5.1 changed only the 1-3 % of the draws left on 5 / 7).
// "instanceCount 0": every draw of the pass is recorded as vkCmdDrawIndexedIndirect of a record of the context's ring {indexCount (the
// direct draw's count, 0 for an indirect one: the GPU's count is not known here), 0, 0, 0, 0} - the shape of a hidden "в" draw (vis fold).
// The scissor bits change only what reaches the command buffer (hle_etr_vkn_state.c flush / packet values); the pass plan's render area,
// the clears and the stored values stay the game's. The cull / stub bits are vkn_pso_key.ceil bits (another pipeline of the same draw).
// A draw of a merged run (DM_VK_NATIVE_MERGE=1, off by default) keeps its merged fragment module (the stub bits are not applied to runs:
// counted as "runs").
// Interactions to keep in mind when reading a run: bits 0x01 / 0x02 leave the depth buffer and the "в" flags empty, so OPAQUE also changes
// (read only DEPTH_OCCLUSION's line); bit 0x40 changes nothing before OPAQUE. Combinations are allowed (the mask is a set).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    ETR_CEIL_PRE_CULL = 0x01, ETR_CEIL_PRE_SC1 = 0x02, ETR_CEIL_PRE_ZERO = 0x04,
    ETR_CEIL_OPQ_CULL = 0x10, ETR_CEIL_OPQ_SC1 = 0x20, ETR_CEIL_OPQ_ZERO = 0x40, ETR_CEIL_OPQ_FS = 0x80,
    ETR_CEIL_LIGHT_FS = 0x100,
    ETR_CEIL_KEEPSET = 0x200, ETR_CEIL_BARE = 0x400,   // [5.11 30.11]
    ETR_CEIL_ALL = 0x7f7
};
enum { ETR_CEIL_CTX_PRE = 5, ETR_CEIL_CTX_OPQ = 7 };
// counters (etr_vkn_ceil_note / _stat)
enum { ETR_CEIL_N_CULL, ETR_CEIL_N_SC1, ETR_CEIL_N_ZERO, ETR_CEIL_N_ZERO_NOROOM, ETR_CEIL_N_FS, ETR_CEIL_N_FS_NONE, ETR_CEIL_N_RUN,
       ETR_CEIL_N_KEEPSET, ETR_CEIL_N_BARE, ETR_CEIL_N };   // [5.11] set binds left out (0x200); draws recorded with no bind at all (0x400)

// Reads DM_VK_NATIVE_CEIL / DM_VK_NATIVE_CEIL_LIGHT once (hle_etr_vkn_draw.c's install; later calls do nothing) and logs the line.
void etr_vkn_ceil_install(void);
uint32_t etr_vkn_ceil_mask(void);   // 0 until installed / off
// The vkn_pso_key.ceil bits of a draw of context ctx whose program's fragment key is fs_key (has_fs 0: no fragment stage of its own).
uint8_t etr_vkn_ceil_key(int ctx, uint64_t fs_key, int has_fs);
// The scissor of a draw of context ctx as it is recorded: 1 = *r became 1x1 at its origin (an empty one stays empty).
int etr_vkn_ceil_scissor(int ctx, VkRect2D *r);
int etr_vkn_ceil_zero(int ctx);   // 1 = the draws of ctx are recorded with instanceCount 0
// [5.11 30.11] 1 = a draw of ctx keeps the program set bound before it when only the dynamic offsets differ (0x200, both passes)
int etr_vkn_ceil_keepset(int ctx);
// [5.11 30.11] 1 = the zero draws of ctx bind nothing once the pass bound them (0x400 with the pass's zero bit)
int etr_vkn_ceil_bare(int ctx);
// [5.1b 30.11] the pass of a recorder index: 0 = the pre-pass (DEPTH_OCCLUSION 5 and PARREC's pre-pass chunks 13..16), 1 = OPAQUE (7 and the
// shading chunks 17..20), -1 = another context. Every answer above goes by it.
int etr_vkn_ceil_pass(int ctx);
// [5.1b] the coverage: called once for every draw at the point its pipeline bits are chosen (key = its vkn_pso_key.ceil, fs_key = its
// program's fragment key); counted by pass: on the engine context / on a chunk, changed by a bit of the mask. out = {context, chunks, changed}.
void etr_vkn_ceil_draw(int ctx, uint8_t key, uint64_t fs_key);
void etr_vkn_ceil_cov(int pass, uint64_t out[3]);
// The stub fragment module with nrt colour outputs (0..8; made once each, any thread). VK_NULL_HANDLE = not made (counted).
VkShaderModule etr_vkn_ceil_fs(uint32_t nrt);
const uint32_t *etr_vkn_ceil_fs_words(uint32_t nrt, size_t *n);   // its SPIR-V (host tests)
void etr_vkn_ceil_note(int what, uint32_t n);
uint64_t etr_vkn_ceil_stat(int what);
void etr_vkn_ceil_census(void);   // a line every 10 s while the mask is not 0 (hle_etr_vkn_draw.c's census)
void etr_vkn_ceil_test_set(uint32_t mask, uint64_t light_key);   // host tests: the switch after the install (the light key is the bundles')

#ifdef __cplusplus
}
#endif
