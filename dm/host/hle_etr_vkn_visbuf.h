// [ETERNAL route B 5.20 V0 1.12] DM_VK_NATIVE_VISBUF: the visibility buffer (docs/NATIVE_ROADMAP_2026-11-27.md "5.20 итог разведки"; plan
// work/visbuf-study/NOTES.md section 9). V0 / V0b build only "the price of the number" (modes 3..5); the buffer itself (1, 2) is step V1.
//   3  (V0) the pre-pass (DEPTH_OCCLUSION and its P3 chunks) writes, besides its depth, the number of the draw and the triangle into an R32UI
//      target: a pass of the pre-pass whose targets are depth only (no colour target set by the engine) at >= 640x360 gets our id image as
//      colour slot 0 (one per size, made once, never read); the "в" writer of its draws (vkn_vis_flag_id.frag / hle_etr_vkn_mflag.frag ID)
//      writes stamp << 18 | gl_PrimitiveID & 0x3ffff there; every other draw of such a pass keeps the slot masked (a program with its own
//      fragment stage - the alpha-tested ones - writes no id). Nothing reads the image. s65 (fast65): DEPTH_OCCLUSION +1.20 ms (gate 3 needs
//      <= 0.8). Already R32 (14 bits draw + 18 bits triangle), not R32G32: the width is not what costs.
//   4  [5.20 V0b 2.12] what V1 would really pay, cheaper: the id target is CLEARED with the engine's depth clear of such a pass (0xffffffff =
//      "no id": V1's resolve needs a defined value where no id writer drew; it also checks the triangle's depth against the buffer, so a
//      stale id under a draw without one is harmless) and only the "в" writers of BIG draws write the id: >= DM_VK_NATIVE_VISBUF_MINIDX
//      indices (default 1024; indirect draws count as big). 2.6's count (lobby): draws < 1K indices are 64 % of the pre-pass draws but 13 %
//      of its pixels; < 256: 37 % / 1.8 %. A small draw keeps the plain writer and the slot masked (key nibble | ETR_VISBUF_NOID). The
//      census (DM_VK_NATIVE_FSPROG) gives the fit shares in draws >= 1K / >= 256 for the same threshold. GATE 3 MEASURES THIS MODE.
//   5  [5.20 V0b] the attachment alone: the id target set and cleared as at 4, no draw writes it (every writer plain, the slot masked) - the
//      cost of the target without the writes (a diagnostic split of 4: 4 - 5 = the writes, 5 - base = the attachment + its clear).
//   0  (default) nothing. 1 / 2: step V1 (hle_etr_vkn_vbr.h) - the id target as at 4; [5.20 V1 2.12] the id of every mode is now
//      (stamp & 0x7fff) << 17 | triangle & 0x1ffff (draws of more than 2^17 triangles write none).
// Modes 3..5 are diagnostics: only by an explicit DM_VK_NATIVE_VISBUF (owner rule: the census runs by default, a cost mode on request).
// The key of a draw in such a pass carries ETR_VISBUF_VARIANT (hle_etr_vkn_state.c key_of: one R32UI target, the writer writes it, other
// draws mask it; a writer kind with ETR_VISBUF_NOID masks it too), so its pipelines are its own and the warm-up never lists them
// (hle_etr_vkn_warm.c). The census line also gives the real limits of the id: draws with the id a frame (max) and triangles in one id draw
// (max) against the 14 / 18 bit layout.
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_rpass.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_VISBUF_VARIANT = 0x80, ETR_VISBUF_NOID = 0x08, ETR_VISBUF_NVN_FMT = 0xB /* NVN_FORMAT_R32UI */, ETR_VISBUF_MIN_W = 640, ETR_VISBUF_MIN_H = 360,
       ETR_VISBUF_MINIDX = 1024, ETR_VISBUF_DRAW_BITS = 15, ETR_VISBUF_TRI_BITS = 17 };   // [5.20 V1] 15 / 17 (was 14 / 18)
enum { ETR_VB_N_PASS_SETS, ETR_VB_N_DRAWS, ETR_VB_N_WRITER, ETR_VB_N_OWNFS, ETR_VB_N_NOFS, ETR_VB_N_NOMOD, ETR_VB_N_NOIMG,
       ETR_VB_N_SMALL, ETR_VB_N_CLEARS, ETR_VB_N };   // [5.20 V0b] SMALL: writers without the id (small draws at 4, all at 5); CLEARS: id clears

void etr_vkn_visbuf_install(void);   // reads DM_VK_NATIVE_VISBUF / _MINIDX once (the draw install)
int etr_vkn_visbuf_mode(void);       // 3..5 = the id target is on; 0 = off (also after a refusal)
void etr_vkn_visbuf_test_set(int mode, uint32_t min_w, uint32_t min_h);   // host tests: the mode / the smallest depth target after the install, counters cleared
void etr_vkn_visbuf_test_minidx(uint32_t minidx);                         // [5.20 V0b] host tests: the threshold of mode 4
// hle_etr_vkn_pass.c, nvnCommandBufferSetRenderTargets of recorder ctx: n colour targets (the engine's), the depth target. A set of the
// pre-pass with no colour target and a depth of at least ETR_VISBUF_MIN_W x _H gets the id image as colour slot 0 (*n = 1). 1 = changed.
int etr_vkn_visbuf_targets(int ctx, uint32_t *n, vkn_rp_att *color, const vkn_rp_att *depth);
int etr_vkn_visbuf_is(const vkn_img *im);   // 1 = one of the id images
vkn_img *etr_vkn_visbuf_img(uint32_t w, uint32_t h);   // [5.20 V1 2.12] the id image of a size (NULL = none)
// 1 = the current targets of rp are an id set (its colour slot 0 is an id image): the coming draw is a draw of such a pass
static inline int etr_vkn_visbuf_set(const vkn_rp_rec *rp) { return etr_vkn_visbuf_mode() >= 3 && rp && etr_vkn_visbuf_is(vkn_rp_target0(rp)); }
// [5.20 V0b] 1 = the "в" writer of this draw (count indices, indirect) writes the id (3: always; 4: a big draw; 5: never); counted
int etr_vkn_visbuf_wants_id(int count, int indirect);
// [5.20 V0b] hle_etr_vkn_pass.c: the engine cleared the depth of rp's current set; an id set at 4 / 5 clears its id slot too (0xffffffff)
void etr_vkn_visbuf_depth_cleared(vkn_rp_rec *rp, int depth_on);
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
