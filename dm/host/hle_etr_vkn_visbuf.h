// [ETERNAL route B 5.20 V0 1.12] DM_VK_NATIVE_VISBUF: the visibility buffer (docs/NATIVE_ROADMAP_2026-11-27.md "5.20 итог разведки"; plan
// work/visbuf-study/NOTES.md section 9). V0 builds only mode 3 - "the price of the number":
//   3  the pre-pass (DEPTH_OCCLUSION and its P3 chunks) writes, besides its depth, the number of the draw and the triangle into an R32UI
//      target: a pass of the pre-pass whose targets are depth only (no colour target set by the engine) at >= 640x360 gets our id image as
//      colour slot 0 (one per size, made once, never read); the "в" writer of its draws (vkn_vis_flag_id.frag / hle_etr_vkn_mflag.frag ID)
//      writes stamp << 18 | gl_PrimitiveID & 0x3ffff there; every other draw of such a pass keeps the slot masked (a program with its own
//      fragment stage - the alpha-tested ones - writes no id). Nothing reads the image: a run against the base shows what the attachment
//      and the writes cost on the GPU (DEPTH_OCCLUSION in "gpu by pass", gate (3) of V0: <= 0.8 ms). The picture does not change.
//      Needs the device's geometryShader (gl_PrimitiveID in a fragment shader); without it the mode is refused (red line, = 0).
//   0  (default) nothing. 1 / 2 (the buffer itself / its check) are step V1, not built: refused (= 0).
// Mode 3 is diagnostics: only by an explicit DM_VK_NATIVE_VISBUF=3 (owner rule: the census runs by default, a cost mode on request).
// The key of a draw in such a pass carries ETR_VISBUF_VARIANT (hle_etr_vkn_state.c key_of: one R32UI target, the writer writes it, other
// draws mask it), so its pipelines are its own and the warm-up never lists them (hle_etr_vkn_warm.c).
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_rpass.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_VISBUF_VARIANT = 0x80, ETR_VISBUF_NVN_FMT = 0xB /* NVN_FORMAT_R32UI */, ETR_VISBUF_MIN_W = 640, ETR_VISBUF_MIN_H = 360 };
enum { ETR_VB_N_PASS_SETS, ETR_VB_N_DRAWS, ETR_VB_N_WRITER, ETR_VB_N_OWNFS, ETR_VB_N_NOFS, ETR_VB_N_NOMOD, ETR_VB_N_NOIMG, ETR_VB_N };

void etr_vkn_visbuf_install(void);   // reads DM_VK_NATIVE_VISBUF once (the draw install)
int etr_vkn_visbuf_mode(void);       // 3 = the id target is on; 0 = off (also after a refusal)
void etr_vkn_visbuf_test_set(int mode, uint32_t min_w, uint32_t min_h);   // host tests: the mode / the smallest depth target after the install, counters cleared
// hle_etr_vkn_pass.c, nvnCommandBufferSetRenderTargets of recorder ctx: n colour targets (the engine's), the depth target. A set of the
// pre-pass with no colour target and a depth of at least ETR_VISBUF_MIN_W x _H gets the id image as colour slot 0 (*n = 1). 1 = changed.
int etr_vkn_visbuf_targets(int ctx, uint32_t *n, vkn_rp_att *color, const vkn_rp_att *depth);
int etr_vkn_visbuf_is(const vkn_img *im);   // 1 = one of the id images
// 1 = the current targets of rp are an id set (its colour slot 0 is an id image): the coming draw is a draw of such a pass
static inline int etr_vkn_visbuf_set(const vkn_rp_rec *rp) { return etr_vkn_visbuf_mode() == 3 && rp && etr_vkn_visbuf_is(vkn_rp_target0(rp)); }
// The id writer module of the "в" writer of kind `kind` (package 3.5's 0..2) at set index `set` (merged: the merged writer at its fwd_loc);
// VK_NULL_HANDLE = not made (counted: the draw then keeps the plain writer and its slot gets nothing).
VkShaderModule etr_vkn_visbuf_writer(uint32_t set, int kind);
VkShaderModule etr_vkn_visbuf_mwriter(int kind, uint32_t set, uint32_t loc);
void etr_vkn_visbuf_note(int what, uint32_t n);
uint64_t etr_vkn_visbuf_stat(int what);
void etr_vkn_visbuf_census(void);    // the 10 s line while the mode is on

#ifdef __cplusplus
}
#endif
