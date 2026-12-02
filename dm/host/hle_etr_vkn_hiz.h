// [ETERNAL route B 5.4г 1.12] The two-phase pre-pass (roadmap 5.4, the main part; docs/STAGE5_4D_HANDOFF.md). hle_etr_vkn_hiz.c; the GPU
// side is dm/gfx/vkn/vkn_hiz.[ch] (the pyramid, the box test, the compaction).
//
// Why: the pre-pass (DEPTH_OCCLUSION) runs every surface's vertices - 4211 draws, 4.7 ms of GPU on fast61 - though ~59 % of them end up
// hidden (their "в" flag 0); 5.4б / 5.4в already removed the hidden ones from OPAQUE and made the pre-pass series.
// What: phase 1 = the surfaces that were visible last time (their "в" flag), drawn as before; phase 2 = the others, held to the END OF
// THE LOOP CALL (hle_etr_vkn_loop_pre.c: each of the engine's pre-pass loops A / B / C, each PARREC chunk of A), then: the pass ends, the
// depth pyramid of what phase 1 left is built and every phase-2 draw's world box is tested against it on the GPU (vkn_hiz), the pass
// reopens (LOAD) and phase 2 is drawn as series whose instanceCount the test set - with VK_KHR_draw_indirect_count the hidden ones are
// compacted away (the 5.4б way: vkCmdDrawIndexedIndirectCount).
// The surface's box (recon, docs/STAGE5_4D_HANDOFF.md "where the box is"): the loop's record gives the entity (lo) and the world surface
// (idx) of a draw; the render world (arg+0x18) holds per surface its local box (world+0x2438 + 0x18 idx: lo xyz, hi xyz) and per entity
// its transform (world+0x108 + 0x3c lo: origin, 3x3 axes, scale) and its world box (world+0x30 + 0x18 lo) - the frustum test of the
// engine's own frontend (0x331f420) uses exactly these: centre / extents x scale, through the axes, + origin. The view's clip matrix is the
// frontend view's +0x13c (rows; clip = M (x, y, z, 1), z in [0, w]): the view is the backend view struct at arg[1] + 0x2d0 (the frontend
// fills it: 0x32829c0; checked per loop call: its +0x30 = the world arg+0x18, its +0x250 = the list arg+0x68). The draw's own viewport
// maps it to pixels (the port's vkn_rp_viewport).
// [Р14 2.12] That matrix is a FORWARD one (z_clip = A w + B, s65: A 1.00001, B -0.06015 - near 0.06, far 6015) but the pre-pass buffer is
// REVERSE (GREATER): until Р14 the test compared a box's forward depth (~0.94 .. 0.9999) with the reverse pyramid (6e-5 .. 0.06) and hid
// nothing (s65: 0 of 2650 a frame). Each boundary now fits the matrix to the buffer (vkn_hiz_view_fit: the box's depth = K / w, an upper
// bound for a reverse projection with the same near plane); a convention it cannot tell -> no boundary ("bnd_conv"). Census
// "[vkn] pre2 hiz conv/10s [Р14]": remapped / refused boundaries, how far behind the pyramid the hidden boxes are, the margin a BAD needed.
// Which box (the engine's own rule): the surface's box through the transform when the entity's flags have neither bit 0 nor bit 4 (the
// frontend tests surfaces only then), else the entity's world box. Never culled: a skinned surface (record bit 30: joints), an entity
// whose transform / world box changed in the last 2 frames (a moving one: the game updates the world while the backend records - the
// box must be this frame's), no writer stamp (no verdict to learn from), a box that is not finite.
// Exact: a surface is hidden only when no fragment of its box can pass against the depth phase 1 already wrote (vkn_hiz.h); its "в"
// flag stays unwritten - the engine's OPAQUE draw then hides it exactly as if its query gave 0. The order of the pre-pass draws changes
// (MAX / MIN class: they commute; the flags are conservative - 5.4в's rule).
// The predictor: per world surface (idx, 18 bits) the last verdict of its "в" flag, read on the CPU (the flag buffer is host-visible) at
// the next begin of the same (context, ring slot): the GPU finished it. Unknown = phase 1.
//
// Switch DM_VK_NATIVE_PRE2_HIZ (read at install; needs PRE2_MIN != 0): 1 (default; tile GPUs - Mali / PowerVR / Qualcomm's driver - 0:
// a boundary is one more load and store of every attachment) = cull; 2 = verify: phase 2 is drawn whole, the test only gives verdicts and
// a check at the recording's end counts "hidden by the test but its flag set" (BAD, must be 0 - the depth and the flags are then those of
// drawing it); 0 = off (5.4в as it was). DM_VK_NATIVE_PRE2_HIZ_MIN (32): phase-2 draws a loop call needs for a boundary (fewer: drawn at
// once, no test). DM_VK_NATIVE_PRE2_HIZ_SPOT (0 = off): at =1, every N-th recording of a context verifies (=2 for that recording); a BAD
// turns the test off for good (red line). Census every 10 s: "[vkn] pre2 hiz/10s [5.4г]".
#ifndef DM_HLE_ETR_VKN_HIZ_H
#define DM_HLE_ETR_VKN_HIZ_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_sort.h"
#include "hle_etr_vkn_merge.h"

void etr_vkn_hiz_install(void);
int etr_vkn_hiz_mode(void);   // in effect (0 = off)
void etr_vkn_hiz_census(void);
// hle_etr_vkn_loop_pre.c (the real loop only): a loop call of kind w (A / B / C) on arg, each surface around its W_Draw_C, the call's end
void etr_vkn_hiz_loop_begin(const uint8_t *arg, int w);
void etr_vkn_hiz_surf(uint32_t lo, uint32_t idx, uint64_t r1);
void etr_vkn_hiz_surf_end(void);
void etr_vkn_hiz_loop_end(uint8_t *ctx);
// hle_etr_vkn_pre2.c (a MIN / MAX draw held): 1 = a phase-2 draw (*hz: its world box, its bracket's stamp, VKN_HIZ_F_BOX)
int etr_vkn_hiz_take(int ctx, const etr_vkn_pkt *p, etr_vkn_hzd *hz);
int etr_vkn_hiz_holding(int ctx);   // 1 = a boundary of ctx is under way (the pass end it makes keeps the phase-2 list)
// hle_etr_vkn_merge.c / _draw.c: a phase-2 run's commands from the boundary's region, its entries, its draw
int etr_vkn_hiz_cmd_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first);
void etr_vkn_hiz_cmd_box(int ctx, uint32_t rec, const etr_vkn_pkt *p, const etr_vkn_hzd *hz);
int etr_vkn_hiz_run(int ctx, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n);
// hle_etr_vkn_vis.c: the recordings (vi: the visibility context - a P3 tail buffer has its own; serial: the recording's)
void etr_vkn_hiz_rec_begin(int ctx, int vi, VkCommandBuffer cb, uint32_t slot, uint64_t serial);
void etr_vkn_hiz_rec_end(int ctx);
// ---- pure / host tests ----
// The world box of a surface from the engine's tables (the frontend's arithmetic): 0 = box made, else why not (ETR_HIZ_B_*)
enum { ETR_HIZ_B_OK, ETR_HIZ_B_SKIN, ETR_HIZ_B_MOVED, ETR_HIZ_B_BAD, ETR_HIZ_B_N };
int etr_vkn_hiz_box_of(const uint8_t *L, uint32_t lo, uint32_t idx, uint64_t r1, float box[6]);
uint64_t etr_vkn_hiz_stat(const char *name);
void etr_vkn_hiz_test_set(int mode, int min, int spot);   // host tests: the switches (installed), the tables forgotten
void etr_vkn_hiz_test_hist(uint32_t idx, int vis);       // host tests: the predictor's verdict of a surface (0 hidden, 1 seen, -1 unknown)
void etr_vkn_hiz_test_view(const float m[16]);           // host tests: the next loop calls' view matrix (no engine view struct)
void etr_vkn_hiz_test_frame(uint64_t f);                  // host tests: the frame number (0 = the presents)
uint32_t *etr_vkn_hiz_test_region(int vi, uint32_t slot, uint32_t *cap);   // host tests: the region of a visibility context's slot
#endif
