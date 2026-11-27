// [ETERNAL route B 4.3 27.11] The driver corrections of route B (hle_etr_vkn_drv.c; docs/NATIVE_PLAN_2026-11-25.md §5 "[4.3 27.11]", §8 row
// 4.3): route B's twin of the DOS2 core's vkn_drv.c (that file needs DOS2's vkn_state / vkn_shader and stays DOS2-only). Same switch names
// and the same rules as DOS2 / the old path (xbg_vendor_policy.h), the defaults now rows of the 4.1 table (vkn_policy.h "ETR 4.1"): the class
// of the driver decides, DM_GFX_SIM_GPU models a class on any device, a set environment variable always wins.
//   correction                          switch                 default (class: unknown turnip stock mali powervr xclipse)   where
//   colour mask 0 for a pipeline whose  DM_GFX_NOOUT_MASK      1 0 0 1 1 1 (DOS2: every family but Adreno)                  vkn_pso.c build -> vkn_drv_pso_noout
//     fragment stage writes no colour                                                                                     (facts: vkn_heap.c / vkn_vis.c modules)
//     (Mali writes 0 there, d2r #179)
//   modules + pipelines under one lock  DM_GFX_PIPE_SERIAL     0 0 0 0 1 0 (PowerVR: its compiler is not thread-safe)       every vkCreateShaderModule /
//                                                                                                                         vkCreate*Pipelines of route B
//   forget the bound state after an     DM_GFX_CLEAR_REBIND    -1 0 1 0 -1 0 (-1: the driverID rule: Qualcomm / AMD /        vkn_rpass.c after each
//     in-pass vkCmdClearAttachments                            Imagination's own drivers)                                  vkCmdClearAttachments
//   depth bias constant x2              DM_GFX_DEPTH_BIAS_X2   -1 0 0 -1 0 -1 (-1: PanVK / RADV by driverID)                hle_etr_vkn_state.c vkCmdSetDepthBias
// Not ported (see the plan): DM_GFX_UBO_DYNAMIC / DM_NR_UBODYN (route B's dynamic blocks are visible only to the one stage whose module
// declares the binding - hle_etr_vkn_draw.c layouts: stageFlags = that stage - so the PowerVR overrun of a dynamic block visible to a stage
// that never declared it cannot happen; a block a stage declares but never reads still could: a candidate for a PowerVR phone, unchanged),
// DM_VK_NATIVE_FB_EXACT (route B already makes every framebuffer with the very render pass it begins: vkn_rpass.c).
// Decided ONCE, at the first use after the 4.1 policy decided (any thread; one line "[vkn] driver corrections (4.3): ..."), DM_VK_NATIVE=1
// only (=2: decided and logged, nothing applied; =0: nothing). Before that every answer is "nothing changes" (not latched). The 10 s census
// line "[vkn] driver corrections:" counts what each did. Hot path: nothing per draw (a build / a clear / a bias change reads one word).
// Every function is weak where the core calls it: a link without this file (other packages' host tests) changes nothing.
#ifndef DM_HLE_ETR_VKN_DRV_H
#define DM_HLE_ETR_VKN_DRV_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_drv.h"   // vkn_drv(), vkn_drv_lock / _unlock, vkn_drv_bias_scale, vkn_drv_cleared_ctx, vkn_drv_stats, vkn_drv_test_set
#ifdef __cplusplus
extern "C" {
#endif

// The colour-output fact of a SPIR-V module (pure): 1 = a fragment entry point and no Output variable other than FragDepth /
// FragStencilRef (no colour, no sample mask), 0 = a fragment module that writes colour (or a sample mask), -1 = not a fragment module /
// not SPIR-V.
int etr_vkn_drv_spv_noout(const uint32_t *words, size_t n);
// Module creation (vkn_heap.c vkn_module_create, vkn_vis.c): the fact of a new module is kept by its handle; destroy forgets it.
void vkn_drv_module_note(VkShaderModule m, const uint32_t *words, size_t n);
void vkn_drv_module_forget(VkShaderModule m);
// vkn_pso.c build, after vkn_pso_fill_ci: DM_GFX_NOOUT_MASK -> every one of the natt colour attachments' write masks 0 when the fragment
// module is absent or writes no colour (the key is unchanged: the same key always builds the same pipeline). 1 = masked. Counted.
int vkn_drv_pso_noout(VkShaderModule fs, uint32_t natt, VkPipelineColorBlendAttachmentState *att);
// The draw path's caches of context ctx (hle_etr_vkn_draw.c): what it bound in the current recording is forgotten (the next draw binds
// pipeline, sets, streams, index buffer and dynamic state again). Recording thread of ctx.
void etr_vkn_draw_forget_binds(int ctx);
void etr_vkn_drv_census(void);   // the 10 s census (hle_etr_vkn.c)
// Host tests: forget the decision, the facts and the counters (the next use decides again).
void etr_vkn_drv_test_reset(void);

#ifdef __cplusplus
}
#endif
#endif
