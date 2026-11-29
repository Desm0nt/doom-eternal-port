// [ETERNAL route B] The recorder interface of our own driver (docs/NATIVE_PLAN_2026-11-25.md 3.2 / 3.8; owner: package 2.1, implemented
// in hle_etr_vkn_frame.c and hle_etr_vkn_pass.c). One recorder per engine context (13, plan 2.3); every NVN command-buffer entry of
// route B finds its recorder from the NVNcommandBuffer it gets and records Vulkan into the recorder's open primary buffer.
//   DM_VK_NATIVE=1: a recorder exists for a context buffer between the engine's BeginRecording and EndRecording; =0 / =2: never (NULL).
//   A command buffer that is not one of the 26 context buffers (13 x ring of 2) has no recorder: its entries stay on the old HLE.
// Rules for the users (packages 2.2, 2.3, 2.5):
//   - call etr_vkn_rec_outside_pass before anything Vulkan forbids inside a render pass (compute, copies, fills, barriers with layout
//     changes, image clears, query resets); call etr_vkn_rec_inside_pass before a draw (0 = the pass of the current targets is open;
//     -1 = drop the draw: no targets, a target without memory, a Vulkan failure - counted by vkn_rpass);
//   - every image rests in its resting layout (vkn_rpass.h vkn_rp_rest: GENERAL for storage images, SHADER_READ_ONLY_OPTIMAL for the
//     rest): descriptors name that layout, and whoever changes an image's layout changes it back inside the same command buffer;
//     before an image is first sampled / written outside a pass, call vkn_rp_use(img) (puts it into its resting layout in the frame
//     prologue, zero-filled if it is an attachment);
//   - the engine's targets come from nvnCommandBufferSetRenderTargets (hle_etr_vkn_pass.c, a native entry): a hook of W_SetRT
//     (0x3288d9c, package 2.2) must leave that call to the engine (or call etr_vkn_rec_targets itself);
//   - the engine's scissor: whoever implements nvnCommandBufferSetScissor calls etr_vkn_rec_scissor (the clears respect it, as NVN's).
#ifndef DM_HLE_ETR_VKN_REC_H
#define DM_HLE_ETR_VKN_REC_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_rpass.h"

typedef struct etr_vkn_rec etr_vkn_rec;              // one per game context (13), see plan 3.2
etr_vkn_rec *etr_vkn_rec_cur(void *nvn_cmdbuf);       // recorder for this NVNcommandBuffer, NULL = not recording natively (=0 / =2)
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r);       // the open primary VkCommandBuffer
void etr_vkn_rec_outside_pass(etr_vkn_rec *r);        // end an open render pass before compute / copy / barrier / clear-outside (2.4)
// [2.4 25.11] int instead of void (callers that ignore it compile unchanged): 0 = the pass of the current targets is open (begun now if
// needed: lazy begin), -1 = the draw must be dropped.
int  etr_vkn_rec_inside_pass(etr_vkn_rec *r);         // make sure the pass of the current targets is begun (lazy begin, 2.4)
// [4.2 27.11] the same for a draw that touches only rect (framebuffer texels; NULL = the whole target): the pass plan's render area
// (vkn_rpass.h) is proven by it; and the outside call naming why the pass ends (VKN_RP_WHY_*)
int  etr_vkn_rec_inside_pass_rect(etr_vkn_rec *r, const VkRect2D *rect);
void etr_vkn_rec_outside_pass_why(etr_vkn_rec *r, int why);
int  etr_vkn_pass_plan_vp(void);   // DM_VK_NATIVE_PLAN_VP (0 default: a draw's rectangle is its scissor alone)
int  etr_vkn_rec_ctx_index(etr_vkn_rec *r);           // 0..12, the game's context index

// ---- additions of 2.1 / 2.4 (additive; B and C may ignore them) ----
// The open pass (after etr_vkn_rec_inside_pass returned 0): render pass (pipelines: any pass with the same formats is compatible),
// colour / depth formats, samples, size. NULL = no pass open.
const vkn_rp_info *etr_vkn_rec_pass(etr_vkn_rec *r);
// The engine's scissor for the clears (x, y, w, h in the target's pixels; w or h < 0 = none).
void etr_vkn_rec_scissor(etr_vkn_rec *r, int32_t x, int32_t y, int32_t w, int32_t h);
// The current targets, from code that sets them without nvnCommandBufferSetRenderTargets (n colour slots; NULL img = unbound).
void etr_vkn_rec_targets(etr_vkn_rec *r, uint32_t n, const vkn_rp_att *color, const vkn_rp_att *depth);
// Our image of an NVN texture (hle_etr_vkn_tex.c; NULL = none).
struct vkn_img *etr_vkn_rec_texture(const void *nvn_texture);
// [С4/1 26.11] The number of the current recording (unique per BeginRecording of any context, never 0 while recording; 0 = none).
// The engine's ring of 2 hands a context the SAME VkCommandBuffer every other recording: a cache of "what is bound in this recording"
// keyed by the VkCommandBuffer alone survives a reset of that buffer when the recordings between touched nothing of ours (the menus) and
// skips vkCmdBindPipeline (crash27: vkCmdDispatch with no compute pipeline, Turnip tu_dispatch NULL+0x28). Such caches key on
// (VkCommandBuffer, serial). DM_VK_NATIVE_RECID=0 (etr_vkn_rec_serial_keyed() == 0): the old keying, for a bisect only.
uint64_t etr_vkn_rec_serial(etr_vkn_rec *r);
int etr_vkn_rec_serial_keyed(void);

// ---- inside route B (hle_etr_vkn.c, _frame.c, _pass.c) ----
vkn_rp_rec *etr_vkn_rec_rp(etr_vkn_rec *r);
// DM_VK_NATIVE_SUBMIT / _PASSLOG as decided at install
int etr_vkn_frame_submit_level(void);
int etr_vkn_pass_log_level(void);
// hle_etr_vkn.c etr_vkn_after_load, DM_VK_NATIVE=1 only, before the game resolves NVN names: switches, the native entries.
int etr_vkn_frame_install(const void *main_base, uint64_t main_size);
int etr_vkn_pass_install(void);
void etr_vkn_frame_census(void);   // the 10 s census thread (a line when frames ran)
// [fps 29.11] the newest finished frame's CPU time (ms: MAIN's begin -> its last QueueFlush minus the frame threads' GPU waits; -1 = none):
// the on-screen counter (hle_etr_vkn_pace.c). Returns the frames finished so far (0 = none).
uint64_t etr_vkn_frame_cpu_last(double *ms);
void etr_vkn_pass_census(void);
void etr_vkn_pass_frame_end(uint64_t frame);   // at every present: the cross-context counts, the PASSLOG=k frame dump
// The recorder of context i (0..12) even when it is not recording (NULL before install): the frame census of _pass.c.
etr_vkn_rec *etr_vkn_rec_of(int i);
#endif
