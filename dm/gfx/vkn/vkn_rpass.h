// [ETERNAL route B] vkn_rpass: render passes of the multi-context recording (docs/NATIVE_PLAN_2026-11-25.md 3.8, package 2.4). Shared
// core (dm/gfx/vkn rules): no game addresses, no NVN; dm/host/hle_etr_vkn_pass.c resolves the engine's targets to vkn_img + level /
// layer and calls in here. One vkn_rp_rec per engine context; a rec is used only by the thread that writes its context.
//
// The rules:
//   - RESTING LAYOUTS. Contexts are recorded at the same time on different threads and executed later in array order, so no recorder can
//     know the layout another context leaves an image in. Every image therefore has one resting layout (vkn_rp_rest: GENERAL for
//     storage images, DEPTH_STENCIL_READ_ONLY_OPTIMAL for sampled depth, SHADER_READ_ONLY_OPTIMAL for sampled colour, else the
//     attachment layout) and every command buffer leaves every image in it: a render pass has initial = final = rest (subpass:
//     attachment-optimal), a copy / clear-image transitions rest -> TRANSFER -> rest around itself. An image enters rest once, in the
//     frame prologue (vkn_mtf_prologue) at its first use: UNDEFINED -> rest, colour / depth attachments ZERO-FILLED on the way
//     ("ни разу не писанная цель заливается нулями"); vkn_rp_use (packages 2.3 / 2.5 call it for what they sample / write).
//   - LAZY BEGIN. vkn_rp_targets only remembers the set (ends an open pass of another set); the pass begins at the first
//     vkn_rp_inside (the first draw) with the current set.
//   - CLEARS FOLD. A clear while no pass is open is remembered; the pass that opens on that attachment begins with loadOp CLEAR (no pass
//     of its own: the PC build opens 9 clear-only passes of 34). A clear while the pass is open: vkCmdClearAttachments. A remembered clear
//     that no pass takes (the set changes, vkn_rp_outside, the recording closes) runs as vkCmdClearColorImage /
//     vkCmdClearDepthStencilImage outside a pass; a partial one (the engine's scissor smaller than the target) as a pass of its own with
//     vkCmdClearAttachments (counted "clear-only pass").
//   - Load / store: LOAD unless CLEAR (the content is always defined: zero-filled or written); STORE always. Discards are package 4.2
//     ([4.2 27.11]: not by prediction - see the plan block below; what 4.2 changes is the render area, exactly).
//   - Dependencies of every pass: the external ones cover earlier attachment / transfer / shader writes and reads of its attachments
//     and make its writes visible to every later stage (the engine's own barriers do the rest, package 2.5).
//   - Framebuffers are made per pass begin and live with the recording (destroyed when the same ring slot begins again: the GPU is done
//     then); render passes are cached for good (key: formats, samples, load ops, resting layouts).
//   - Dynamic rendering is not used: VK_KHR_dynamic_rendering is not in the device's extension set (android/vulkan_present.cpp) nor in
//     the trampoline list (android/vk_tramp_names.h), and the stock Adreno 6xx / older Mali drivers lack it; render pass objects are
//     what tile GPUs read their load / store plan from (package 4.2) anyway. vkn_rp_caps says so in the log.
#ifndef DM_VKN_RPASS_H
#define DM_VKN_RPASS_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "vkn_heap.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_RP_COLORS = 8 };
VkImageLayout vkn_rp_rest(const vkn_img *im);           // the image's resting layout (by usage and format)
VkImageAspectFlags vkn_rp_aspects(VkFormat f);          // every aspect of the format
// The image has entered its resting layout or will before anything queued after this call runs (the init is put into the prologue
// once). 0 = ok; -1 = no memory bound / no device (the caller must not use it).
int vkn_rp_use(vkn_img *im);

// img NULL = slot unbound. [С4/1 fast30] fmt: the format the attachment is rendered in (0 = the image's own): an engine texture sharing
// another one's image over the same storage in another format of its size class (MUTABLE_FORMAT image; dm/host/hle_etr_vkn_alias.c)
typedef struct vkn_rp_att { vkn_img *img; uint32_t level, layer; VkFormat fmt; } vkn_rp_att;
typedef struct vkn_rp_info {
    VkRenderPass rp; uint32_t ncolor;                   // the open pass (pipelines: any pass of the same formats is compatible)
    VkFormat color[VKN_RP_COLORS]; VkFormat depth;      // VK_FORMAT_UNDEFINED = unbound slot / no depth
    VkSampleCountFlagBits samples; uint32_t w, h;
} vkn_rp_info;

typedef struct vkn_rp_rec vkn_rp_rec;
vkn_rp_rec *vkn_rp_rec_new(uint32_t ctx);
// A recording of the rec's context began in cb on ring slot `slot` (the GPU finished that slot's last recording: its framebuffers go).
void vkn_rp_rec_begin(vkn_rp_rec *r, VkCommandBuffer cb, uint32_t slot);
void vkn_rp_rec_switch(vkn_rp_rec *r, VkCommandBuffer cb);   // [P3] same recording, a new buffer (the split): the pass ends, targets stay
void vkn_rp_rec_inherit(vkn_rp_rec *r, const vkn_rp_rec *parent);   // [P3 fast36] a chunk starts on the parent's targets / scissor
void vkn_rp_rec_close(vkn_rp_rec *r);                   // before vkEndCommandBuffer: ends the pass, runs remembered clears
// The engine's targets (SetRenderTargets): n colour slots (color[i].img NULL = unbound), depth (NULL / .img NULL = none).
void vkn_rp_targets(vkn_rp_rec *r, uint32_t n, const vkn_rp_att *color, const vkn_rp_att *depth);
void vkn_rp_scissor(vkn_rp_rec *r, int32_t x, int32_t y, int32_t w, int32_t h);   // the engine's scissor (clears respect it, as NVN's)
void vkn_rp_scissor_reset(vkn_rp_rec *r);              // no scissor (whole target)
// Clears of the current targets. Colour: slot idx, the value as the engine gave it (float bits), mask of R G B A (only 0xf folds;
// another mask is counted and executed as a full clear). Depth / stencil: which aspects.
void vkn_rp_clear_color(vkn_rp_rec *r, uint32_t idx, const VkClearColorValue *v, uint32_t mask);
void vkn_rp_clear_ds(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil);
// [Р10 2.12] the rectangle a clear would cover now (the scissor inside the current set; *full = the whole set) and a depth / stencil clear
// of a given rectangle (the shadow cache records a clear it held at its decision: the scissor then may be another one)
VkRect2D vkn_rp_clear_area(const vkn_rp_rec *r, int *full);
void vkn_rp_clear_ds_rect(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil, const VkRect2D *rect);
// The pass of the current targets is open (begun now if needed). 0 = open (*info filled when info != NULL); -1 = no targets / no
// memory / failure (the draw must be dropped; counted).
int vkn_rp_inside(vkn_rp_rec *r, vkn_rp_info *info);
// Outside any pass: ends an open pass and runs remembered clears (compute, copies, barriers, image clears follow).
void vkn_rp_outside(vkn_rp_rec *r);
int vkn_rp_is_open(const vkn_rp_rec *r);
const vkn_rp_info *vkn_rp_open_info(const vkn_rp_rec *r);   // the open pass, NULL = none
// The set this recording opened its first / last pass on (0 = none): the frame census counts neighbouring contexts whose passes
// could be one (package 4.2).
uint64_t vkn_rp_first_set(const vkn_rp_rec *r);
uint64_t vkn_rp_last_set(const vkn_rp_rec *r);
// [fast31] the current set's first bound target (colour, else depth); NULL = none (the stale census names what a stale read draws into)
vkn_img *vkn_rp_target0(const vkn_rp_rec *r);
// [3.14 26.11] im is a bound target of the current set: 1 a colour target, 2 the depth target, 0 neither (the feedback-loop census of the draws)
int vkn_rp_is_target(const vkn_rp_rec *r, const vkn_img *im);

// The NVN viewport in Vulkan (the old path's xbg_nvn_viewport: NDC +1 at the top row, negative height, maintenance1 / Vulkan 1.1).
static inline VkViewport vkn_rp_viewport(float x, float y, float w, float h, float zn, float zf) {
    VkViewport v = {x, y + h, w, -h, zn, zf}; return v;
}

// [4.3 28.11] A compute dispatch in place of a one-draw full-target pass (dm/host/hle_etr_vkn_post.c).
// vkn_rp_cur: the current set as vkn_rp_targets left it, whether or not a pass is open (color: VKN_RP_COLORS entries; 0 = ok).
// vkn_rp_replace_begin: the dispatch is about to write EVERY texel of colour slot idx: an open pass ends first; a remembered full clear of
//   that slot is dropped (nothing can see it: counted `clears_dropped_replace`), the other remembered clears run as vkn_rp_outside.
//   0 = go on (outside any pass); -1 = no such slot / no recording.
// vkn_rp_replace_end: after the dispatch: the write stamp of the image (as a pass's) and the written hook (the aliasing copies).
int vkn_rp_cur(const vkn_rp_rec *r, uint32_t *ncolor, vkn_rp_att *color, vkn_rp_att *depth, int *has_depth);
int vkn_rp_replace_begin(vkn_rp_rec *r, uint32_t idx);
void vkn_rp_replace_end(vkn_rp_rec *r, uint32_t idx);
void vkn_rp_caps(void);   // one log line: what the device offers and what is used (at the first recording with a device)
// [2.6] Called right before every vkCmdEndRenderPass with the rec's context (an occlusion query or a conditional block begun inside the
// pass must end there: vkn_vis.h). One hook (package 2.6 sets it at install); NULL = none.
void vkn_rp_set_end_hook(void (*fn)(uint32_t ctx));
// [3.8 26.11] Called before anything vkn_rpass records into an open pass that must stay after the draws recorded so far (vkCmdClearAttachments,
// vkCmdEndRenderPass - before the end hook): the sort (dm/host/hle_etr_vkn_sort.c) replays its deferred draws there. NULL = none.
void vkn_rp_set_flush_hook(void (*fn)(uint32_t ctx));
// [С4/1 fast30] Called right AFTER every vkCmdEndRenderPass and after every image clear that ran outside a pass, outside any pass, with
// the images that pass / clear wrote (the storage-aliasing copies of dm/host/hle_etr_vkn_alias.c record there). NULL = none.
void vkn_rp_set_written_hook(void (*fn)(VkCommandBuffer cb, uint32_t ctx, vkn_img *const *imgs, uint32_t n));
// [ghost 27.11] DM_VK_NATIVE_GHOST: 1 (default) = a remembered clear (its pass not begun) that a later clear of the same target does not
// cover runs first; 0 = it is replaced (fast35 and earlier: its texels stay as they were). Counted either way (clears_replaced).
void vkn_rp_ghost_set(int on);
// [ghost2 27.11] DM_VK_NATIVE_FBBREAK: 1 (default) = a draw that samples a target of its own pass after that pass wrote it ends the pass
// first (vkn_rp_feedback before the draw's vkn_rp_inside*; 1 = the pass was ended / a remembered clear ran), as the old path's
// prepare_read; 0 = read in place (counted as stale). vkn_rp_note_depth_write after a draw with depth / stencil writes.
void vkn_rp_fbbreak_set(int on);
int vkn_rp_fbbreak(void);
int vkn_rp_feedback(vkn_rp_rec *r, const vkn_img *im);
void vkn_rp_note_depth_write(vkn_rp_rec *r);
// [ghost5 28.11] DM_VK_NATIVE_FBDEPTH: 1 (default; acts with FBBREAK=1) = a draw sampling the depth of its own open pass that the pass has
// not written ends the pass first when the pass holds a draw that does not read that depth (vkn_rp_feedback returns 1, counted
// fb_dep_breaks); 0 = read in place (counted fb_in_place, fast38).
void vkn_rp_fbdepth_set(int on);
int vkn_rp_fbdepth(void);
// [ghostfix] DM_VK_NATIVE_DEPTH_GENERAL: 1 (default) = depth images rest in GENERAL and render passes use GENERAL for depth
// initial/final/subpass layouts + FRAGMENT_SHADER/SHADER_READ in dep[0] (matching the old path); 0 = legacy SHADER_READ_ONLY /
// DEPTH_STENCIL_ATTACHMENT_OPTIMAL.
void vkn_rp_depth_general_set(int on);
int vkn_rp_depth_general(void);
int vkn_rp_ghost(void);
// [ghost 27.11] Pass events for DM_VK_NATIVE_DRAWDUMP_RT (dm/host/hle_etr_vkn_rtdump.c): every begin (load ops, render area), end, clear
// (in a pass, remembered, as an image clear, replaced). img[0..natt) the colour targets, img[VKN_RP_COLORS] the depth one (or NULL);
// att = the colour index or VKN_RP_COLORS for depth / stencil. Called on the recording thread; the hook filters.
enum { VKN_RP_EV_BEGIN, VKN_RP_EV_END, VKN_RP_EV_CLEAR_ATT, VKN_RP_EV_CLEAR_IMG, VKN_RP_EV_CLEAR_PEND, VKN_RP_EV_CLEAR_REPLACED, VKN_RP_EV_N };
typedef struct vkn_rp_ev {
    int kind; uint32_t ctx, natt, att, w, h; vkn_img *img[VKN_RP_COLORS + 1];
    uint8_t load[VKN_RP_COLORS + 1]; VkClearValue lv[VKN_RP_COLORS + 1];   // BEGIN: 1 = CLEAR (depth: bit 0 depth, bit 1 stencil)
    VkRect2D area, rect, rect_old; VkClearValue v; int clear_only, grow, narrowed, why, fixed, sc_on;
} vkn_rp_ev;
void vkn_rp_set_ev_hook(void (*fn)(const vkn_rp_ev *e));
uint32_t vkn_rp_set_imgs(const vkn_rp_rec *r, vkn_img **out, uint32_t cap);   // the current set's images (colours, then depth)
// [3.15б 27.11] Called right AFTER every vkCmdEndRenderPass (before the written hook), outside any pass: the compute cull of the shading
// pass dispatches the pre-pass packets of the pass that just ended (dm/host/hle_etr_vkn_ncull.c). NULL = none.
void vkn_rp_set_after_hook(void (*fn)(VkCommandBuffer cb, uint32_t ctx));
// ---- [4.4 29.11] a dependency held across the open pass (DM_VK_NATIVE_LIGHT1, dm/host/hle_etr_vkn_light1.c) ----
// The game side proved that an engine barrier recorded between two draws of the open pass orders nothing the next draws of that pass
// read: the pass stays open and fn(cb, u) records the barrier right AFTER the pass ends (after the end / after / written hooks, before
// anything else is recorded: every command that must be outside a pass ends it first), so every later command still finds it before
// itself. One held at a time per rec. 1 = held; 0 = refused (no open pass / one already held / fn NULL).
int vkn_rp_hold(vkn_rp_rec *r, void (*fn)(VkCommandBuffer cb, void *u), void *u);
int vkn_rp_held(const vkn_rp_rec *r);
// +1 at every pass begin, every vkn_rp_outside* call and every remembered clear run as an image clear: what this rec put into its
// command buffer outside the draws of a pass (monotonic for the rec's life). The game side compares it at a barrier with its value at the
// last barrier recorded: "the open pass is the only work since that barrier".
uint64_t vkn_rp_work(const vkn_rp_rec *r);
uint32_t vkn_rp_pass_draws(const vkn_rp_rec *r);   // draws (vkn_rp_inside*) of the open pass instance so far; 0 = none / not open
// ---- [5.3в 30.11] (DM_VK_NATIVE_LIGHT1, dm/host/hle_etr_vkn_light1.c) ----
// The ONE draw of the open pass so far is proven by the caller to write neither depth nor stencil (its pipeline is built from a state word
// with no depth write and no stencil test) and the pass wrote neither yet (no CLEAR load, no clear): FBDEPTH (ghost5) then no longer counts
// it as "a draw that could have written the depth unnoticed", so a later draw sampling that depth in place does not end the pass (memory =
// the begin, as for the first draw of a pass). Returns 1 when FBDEPTH would have ended the pass at such a read (the flag was set), else 0.
int vkn_rp_note_no_ds_write(vkn_rp_rec *r);
// Why the last pass of r ended (VKN_RP_WHY_*); *fb: 0 = not a feedback read, else VKN_RP_FB_* (the read that ended it, vkn_rp_feedback;
// [5.17] RO_WRITE: a depth / stencil writer, or a draw that did not say, after in-place reads of the depth - vkn_rp_draw_ds).
enum { VKN_RP_FB_NONE, VKN_RP_FB_COLOUR, VKN_RP_FB_DEPTH_IN_PLACE, VKN_RP_FB_DEPTH_WRITTEN, VKN_RP_FB_RO_WRITE };
// ---- [5.17 30.11] DM_VK_NATIVE_RODEPTH: the depth of a pass nobody writes is a READ-ONLY depth (docs/NATIVE_ROADMAP_2026-11-27.md 5.17) ----
// Vulkan lets a subpass sample its own depth attachment when (a) the attachment's subpass layout is GENERAL (the feedback-loop layout of
// core Vulkan; DEPTH_STENCIL_READ_ONLY_OPTIMAL too) and the descriptor names the same layout, and (b) NO command of that subpass writes it
// (VUID-vkCmdDraw-None-06538 / 06539: depth writes, stencil writes, depth / stencil clears, a CLEAR load). With DM_VK_NATIVE_DEPTH_GENERAL=1
// (the default) (a) holds for every pass: depth rests in GENERAL, the pass uses GENERAL, the heap's descriptors say GENERAL
// (vkn_rp_rest) - DEPTH_STENCIL_READ_ONLY_OPTIMAL is no option, the descriptors would not match it. What FBDEPTH (ghost5) lacked is (b):
// it ends a pass at an in-place depth read whenever the pass holds a draw that does not read the depth, because such a draw MIGHT have
// written it unnoticed. The draw path now SAYS before each draw whether it writes depth or stencil (vkn_rp_draw_ds, from the state word the
// draw's pipeline is built from), so:
//   - a read of the depth in place (the pass has not written it) ends the pass only when the pass holds a draw that did not say (the
//     shadow cache's page draws, the light pass's own reopen; never a draw of hle_etr_vkn_draw.c) - else it stays in the pass (counted
//     ro_kept, the tile model bytes of the reopen it saved ro_saved_bytes);
//   - a draw that writes depth / stencil, or one that did not say, after an in-place read of the depth in the open pass ends the pass
//     first (ro_wr_ends; it reopens with LOAD): such a pass never holds a write of the depth it samples (rule (b)). The old rules made it
//     possible (a reader, then a writer, in one subpass): counted ro_wr_left under =0 / =2.
//   1 = on (the default on every class: exact - an in-place read sees what memory holds at the begin, and nothing of the pass wrote the
//       depth; acts with DEPTH_GENERAL=1, FBDEPTH as it was otherwise);  2 = count only: FBDEPTH as it was, ro_would / ro_would_bytes =
//       what =1 would keep;  0 = FBDEPTH as it was (ghost5), nothing counted but ro_wr_left.
// Colour feedback is not touched: a draw writes its colour targets, a read of a colour target the pass wrote ends it (FBBREAK).
void vkn_rp_rodepth_set(int mode);
int vkn_rp_rodepth(void);
int vkn_rp_rodepth_acts(void);   // 1 = =1 and DEPTH_GENERAL=1
// The coming draw (its vkn_rp_inside* follows; after its vkn_rp_feedback calls) writes depth or stencil (1) or neither (0). 1 = the pass
// was ended first (the rule above), else 0. A vkn_rp_inside* without it: "did not say".
int vkn_rp_draw_ds(vkn_rp_rec *r, int writes);
int vkn_rp_last_end(const vkn_rp_rec *r, int *fb);

// ---- [5.8 2.12] DM_VK_NATIVE_FXPASS: depth and stencil are separate image subresources (docs/NATIVE_ROADMAP_2026-11-27.md 5.8) ----
// The transparent part of a frame broke into ~24 passes in the owner's fight (2.12, play-1202: 13 at the spot), ~10-16 ends a frame by a
// draw sampling the depth after a depth / stencil write of its pass and ~5 by a writer after in-place depth reads (5.17): 7 MB LOAD + up to
// 7 MB STORE of the tile model each (+133 MB a frame in the fight). The rules of 5.17 / ghost5 knew "the pass wrote its depth / stencil"
// as one bit. Vulkan's feedback rules (VUID-vkCmdDraw-None-06538 / 06539) are per IMAGE SUBRESOURCE, and the depth and the stencil aspect
// of a depth / stencil image are different subresources (core 1.1 even names the layout for "sample the depth, write the stencil":
// DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL; GENERAL takes every access). So, with the draws' aspects said:
//   - a draw sampling the DEPTH aspect of its pass's attachment after the pass wrote only its STENCIL (a stencil-marking draw) reads it in
//     place - memory holds the depth as of the begin, nothing of the pass changed it (fx_kept_fb);
//   - a draw writing only the STENCIL after in-place reads of the DEPTH in the subpass stays in it (fx_kept_ro).
// A read of the stencil aspect, a depth write, a draw that did not say (any aspect) and the old calls (vkn_rp_feedback,
// vkn_rp_draw_ds, vkn_rp_note_depth_write: both aspects) act as before.
//   1 = on (the default: exact - every read sees what it saw before; acts with DEPTH_GENERAL=1);  2 = count only (fx_would_*: what =1 would
//   keep);  0 = off (5.17 as it was).
// The census (always): every pass end by why and by context (fx_why), every end by a read / a writer by category and context (fx_end);
// draws that sample their pass's depth AND write depth / stencil (fx_rw: depth, stencil only, not known apart).
enum { VKN_RP_FX_COL, VKN_RP_FX_Z_Z, VKN_RP_FX_Z_S, VKN_RP_FX_S, VKN_RP_FX_INPLACE, VKN_RP_FX_RO_Z, VKN_RP_FX_RO_S, VKN_RP_FX_RO_U, VKN_RP_FX_N,
       VKN_RP_FX_CTX = 16 };
// (categories: a colour read after a colour write; a depth read after a depth write; a depth read after only stencil writes (=1 keeps it);
// a stencil read after a write; an in-place depth read after a draw that did not say (FBDEPTH); a writer after in-place reads: depth,
// stencil only (=1 keeps it), not said)
void vkn_rp_fxpass_set(int mode);
int vkn_rp_fxpass(void);
int vkn_rp_fxpass_acts(void);   // 1 = =1 and DEPTH_GENERAL=1
// vkn_rp_feedback with the aspect the draw's view samples (1 depth, 2 stencil, 0 not known = both; a colour target: ignored)
int vkn_rp_feedback_asp(vkn_rp_rec *r, const vkn_img *im, int asp);
// vkn_rp_draw_ds with the aspects: wz the draw writes depth, ws it writes stencil
int vkn_rp_draw_dsa(vkn_rp_rec *r, int wz, int ws);
// vkn_rp_note_depth_write by aspect (after the draw)
void vkn_rp_note_ds_write(vkn_rp_rec *r, int wz, int ws);
// The category (VKN_RP_FX_*) of the end the last vkn_rp_feedback* / vkn_rp_draw_ds* call that returned 1 made; -1 = none
int vkn_rp_last_fx(const vkn_rp_rec *r);

// ---- [5.3а 30.11] DM_VK_NATIVE_ONCHIP (store part): an attachment a pass never writes is not stored (docs/NATIVE_ROADMAP_2026-11-27.md 5.3а,
// docs/STAGE5_3A_HANDOFF.md) ----
// Every pass stored every attachment (package 2.4: STORE always). A tile GPU writes each stored attachment of every pass back from its tile
// memory: the depth of the light pass, of most transparent passes, the motion-vector target #1cd of an OPAQUE chunk without a moving object -
// written by nobody in that pass - cost a full write-back each (3.5 MB for 1280x720x4 bytes). VK_ATTACHMENT_STORE_OP_NONE (VK_EXT / VK_KHR
// load_store_op_none, VK_QCOM_render_pass_store_ops; the device must enable one of them) leaves an attachment NOBODY WROTE IN THE PASS as it is
// in memory - exact. Written, it acts as DONT_CARE, so the rule must hold for every command of the pass:
//   - the begin PREDICTS which attachments the pass instance does not write from its last instances (the 4.2 history key: the target set +
//     which time the recording begins it; needs DM_VK_NATIVE_PLAN >= 1, 2 instances seen, no back-off), minus what it knows it writes (CLEAR
//     load ops, folded partial clears, the first draw); those begin with STORE_OP_NONE (store and stencil store);
//   - every draw SAYS what it writes before its vkn_rp_inside* (vkn_rp_draw_ds: depth / stencil, vkn_rp_draw_cw: colour slots; a draw that did
//     not say writes everything bound), every clear in the pass is a write; a write of an attachment begun NONE SPLITS the pass first: it
//     ends (nothing of that attachment written - NONE kept memory as it was) and reopens at once with LOAD and STORE for what was written
//     (the same instance: the 4.2 area and history go on), so a NONE attachment is never written in its pass. Counted ws_splits; 2 splits in
//     the last 16 instances of a key = 64 instances without the rule (ws_backoff).
//   0 = off (STORE always, package 2.4);  1 = on (the game's default where the device has the op: exact on every class; on Turnip in sysmem
//   the store is the write itself - nothing changes but the split cost);  2 = count only: STORE always, ws_would_bytes / ws_would_splits =
//   what 1 would save / split.
// have_none: the device takes VK_ATTACHMENT_STORE_OP_NONE (the game side knows the extensions); mode 1 without it acts as 2.
enum { VKN_RP_WS_OFF = 0, VKN_RP_WS_ON = 1, VKN_RP_WS_COUNT = 2 };
void vkn_rp_wstore_set(int mode, int have_none);
int vkn_rp_wstore(void);        // the mode set
int vkn_rp_wstore_acts(void);   // 1 = mode 1 with the op
// The coming draw (its vkn_rp_inside* follows) writes the colour slots of mask (bit i = slot i of the current set; 0 = none: no fragment stage,
// all channels masked or no output for a bound slot). Not said = every bound slot. Said once per draw, with vkn_rp_draw_ds.
void vkn_rp_draw_cw(vkn_rp_rec *r, uint32_t mask);
int vkn_rp_store_none_mask(const vkn_rp_rec *r);   // the open pass's attachments begun STORE_OP_NONE (bit i colour slot i, bit 8 depth / stencil); -1 = none open
// (the current set: vkn_rp_cur, 4.3; restored with vkn_rp_targets)

// ---- [4.2 27.11] the pass plan (DM_VK_NATIVE_PLAN; the game side sets it at install, the core's default is 0 = package 2.4 as it was) ----
// The render area of a pass is the union of what its draws and clears can touch, not the whole target: a tile GPU loads and stores
// only the area (Vulkan: the attachments outside the render area are left as they are), so a pass that draws into a few pages of a
// 4096x2048 shadow atlas stops loading and storing all 16 MB of it twice. The area is PREDICTED from the same pass of the last
// recordings (key: the target set + which time this recording begins it) and PROVEN at every draw / clear: a draw or clear that
// reaches outside the area ends the pass and reopens it on the whole target (LOAD - what the first part stored is there), counted as
// a grow; a key that grew twice in its last 16 begins keeps the whole target for its next 64. Exact on every GPU: nothing is
// discarded, no load / store op changes; a pass with a folded full clear (loadOp CLEAR) always takes the whole target.
//   0 = off (every pass on the whole target, byte for byte package 2.4);  1 = on (the default on every GPU class: on Turnip sysmem
//   the area changes nothing but the bins / autotune input, on tile GPUs it is the load / store traffic);  2 = verify: the passes stay
//   on the whole target (the picture = 0) while the prediction is checked against every draw (would-grow, would-save MB counted).
// The draw's rectangle (vkn_rp_inside_rect, hle_etr_vkn_draw.c): the scissor it is emitted with (so the scissor lies inside the area);
// DM_VK_NATIVE_PLAN_VP=1 (off) also cuts it by the viewport for triangle topologies (+1 texel). NULL = the whole target.
enum { VKN_RP_PLAN_OFF = 0, VKN_RP_PLAN_ON = 1, VKN_RP_PLAN_VERIFY = 2 };
void vkn_rp_plan_set(int mode);
int vkn_rp_plan(void);
int vkn_rp_inside_rect(vkn_rp_rec *r, vkn_rp_info *info, const VkRect2D *rect);   // = vkn_rp_inside, the draw touching rect only
// Why a pass ended (the census names each end; a reopen of the same set is counted by why the previous pass ended).
enum { VKN_RP_WHY_SET, VKN_RP_WHY_CLOSE, VKN_RP_WHY_BARRIER, VKN_RP_WHY_DISPATCH, VKN_RP_WHY_COPY, VKN_RP_WHY_VIS, VKN_RP_WHY_WAIT,
       VKN_RP_WHY_OTHER, VKN_RP_WHY_GROW, VKN_RP_WHY_CLEARONLY, VKN_RP_WHY_STORE /* [5.3а] a write of an attachment begun STORE_OP_NONE */, VKN_RP_WHY_N };
extern const char *const vkn_rp_why_name[VKN_RP_WHY_N];
void vkn_rp_outside_why(vkn_rp_rec *r, int why);   // = vkn_rp_outside, naming the outside call

// ---- [4.1 29.11] the area of an ATLAS pass (DM_VK_NATIVE_SHADOWAREA; acts with DM_VK_NATIVE_PLAN=1; the core's default is 0) ----
// An atlas pass = a pass with no colour attachment bound, a depth attachment, the target at least min_texels (the game: 1024x1024 -
// the 4096x2048 D16 shadow atlas). The engine draws it page by page with the page as its scissor; the atlas keeps the pages of earlier
// frames (the engine's own cache), which only the render area keeps safe: Vulkan leaves the attachments outside it as they are.
// 4.2's history (the union of the last 4 instances of the pass) is a bounding box over pages that move from frame to frame (phone
// 28.11, f37b-r17: 1536x1536 for 4 page draws). The rule here takes no history: the area of a begin = what it knows it touches (the
// first draw's rectangle, the partial clears it folds, the hint below); a draw / clear outside the open area SPLITS the pass - it ends
// and reopens (LOAD; what the first part stored is in memory) on that draw's rectangle (+ the hint) instead of the whole atlas, without
// the 4.2 back-off; after VKN_RP_SA_SPLITS splits in one instance the reopen takes the bounding box of 4.2's area + what was touched.
// Exact on every GPU for the same reason as 4.2 (nothing is discarded; every draw / clear lies inside the area it is recorded in).
//   0 = 4.2 as it was;  1 = the rule above (the game's default);  2 = 4.2's areas, the rule above run alongside (its bytes counted).
// The census (vkn_rp_stats sa_*): atlas pass instances, begins, splits, hints, the model bytes (texel bytes x area for every LOAD and
// STORE attachment) of what ran, of the other rule (=1: 4.2's, =2: this one) and of the whole atlas; draws with no rectangle (the whole
// atlas) and draws whose viewport is much tighter than their scissor (vkn_rp_note_vp: the viewport cut would narrow them).
enum { VKN_RP_SA_OFF = 0, VKN_RP_SA_ON = 1, VKN_RP_SA_VERIFY = 2, VKN_RP_SA_SPLITS = 8 };
void vkn_rp_shadowarea_set(int mode, uint64_t min_texels);
int vkn_rp_shadowarea(void);
// The exact union of what the coming draws of this recording touch (the shadow cache knows it before it emits the page draws it held:
// dm/host/hle_etr_vkn_shcache.c); the next begin / split of an atlas pass takes it in its area. NULL = no hint (after the emission).
void vkn_rp_area_hint(vkn_rp_rec *r, const VkRect2D *u);
int vkn_rp_atlas_open(const vkn_rp_rec *r);   // the open pass is an atlas pass under SHADOWAREA >= 1 (the draw path's census door)
void vkn_rp_note_vp(vkn_rp_rec *r, int tighter);   // after a draw's vkn_rp_inside_rect: its viewport would cut its rectangle to <= 3/4
// The last atlas instance as text (its begins' areas, its draws' rectangles; for the census line). Returns the length.
int vkn_rp_sa_last(char *buf, int cap);

// [5.5f.9 2.12] (review 28, 29) the framebuffers of a context: DM_VK_NATIVE_FBCACHE (the game side sets it; default 1 here too).
//   1  a cache per context keyed by (render pass, size, the views and their images' serials vkn_img.uid): a pass begin that finds its key
//      takes that framebuffer (no vkCreateFramebuffer); an entry remembers the ring slots whose recording used it (cleared at that slot's
//      next vkn_rp_rec_begin: the GPU finished it) and goes when no slot holds it and this context did not use it for VKN_RP_FB_AGE
//      recordings (an image gone: its views die with it, the entry is never matched again - its serial is not reused - and ages out), or
//      when more than VKN_RP_FB_SOFT entries are idle (the oldest first). Exact: the same object the create would make.
//   0  as before: one framebuffer a begin, all of a slot destroyed at its next begin (the list grows: no limit of 128 a recording).
enum { VKN_RP_FB_AGE = 8, VKN_RP_FB_SOFT = 64 };
void vkn_rp_fbcache_set(int on);
int vkn_rp_fbcache(void);
typedef struct vkn_rp_stats {
    uint64_t begins, ends, sets, reopen_same, clears_folded, clears_att, clears_img, clear_only_passes, clears_mask, clears_lost;
    uint64_t inits, zero_fills, no_targets, no_view, no_memory, size_mismatch, rp_made, rp_fail, fb_made, fb_fail, draws_inside, outside_ends;
    uint64_t clears_flushed_outside;
    uint64_t fb_reads, fb_in_place, fb_breaks, fb_stale, fb_dep_breaks;   // [ghost2 27.11] a draw reads a target of its own set: in place (not written by the pass), the pass broken (FBBREAK=1), read stale (FBBREAK=0)
    uint64_t clears_replaced, clears_replaced_run;   // [ghost 27.11] a remembered clear met a later one that does not cover it; of those, run first (GHOST=1)
    uint64_t begins_ctx[32];
    // [4.2 27.11] ends by why, reopens of the same set by why the previous pass ended; the plan; the tile-traffic model (bytes: texel
    // bytes x the render area for every LOAD attachment and every STORE attachment, as vkn_mprof_pass_mb; full = on the whole target)
    uint64_t ends_why[VKN_RP_WHY_N], reopen_why[VKN_RP_WHY_N];
    uint64_t plan_narrowed, plan_grows, plan_backoff, plan_would, plan_would_grow, plan_clear_only_narrowed;
    uint64_t model_load, model_store, model_full_load, model_full_store, model_would_saved;
    uint64_t holds, holds_refused, holds_run;   // [4.4 29.11] vkn_rp_hold: held, refused, run at a pass end
    uint64_t clears_dropped_replace;   // [4.3 28.11] a remembered full clear dropped: a dispatch writes every texel of that target (vkn_rp_replace_begin)
    // [4.1 29.11] atlas passes (SHADOWAREA >= 1): instances, begins (with splits / grows), splits, splits over the cap, begins with a hint,
    // begins on the whole atlas; model bytes of what ran, of the other rule, of the whole atlas; draws, draws with no rectangle, draws the
    // viewport would cut
    uint64_t sa_inst, sa_begins, sa_splits, sa_split_cap, sa_hint, sa_whole, sa_bytes, sa_alt_bytes, sa_full_bytes, sa_draws, sa_draw_norect, sa_draw_vp;
    // [5.17 30.11] DM_VK_NATIVE_RODEPTH: in-place depth reads kept in the pass (=1) / that =1 would keep (=2), the tile model bytes of the
    // reopens that saves (LOAD + STORE of every attachment over the area); a writer / a draw that did not say after in-place reads: the
    // pass ended (=1) / left in it (=0, =2: a sampled depth written in the same subpass); of the enders, draws that read and write the depth
    // they sample (a loop, as on the Switch); draws that said they write / do not write, draws that did not say
    uint64_t ro_kept, ro_would, ro_saved_bytes, ro_would_bytes, ro_wr_ends, ro_wr_left, ro_loops, ro_decl_w, ro_decl_n, ro_undecl;
    // [5.3а 30.11] DM_VK_NATIVE_ONCHIP stores: pass pieces begun with at least one STORE_OP_NONE attachment, such attachments (colour, depth),
    // the tile model bytes not stored (texel bytes x area of every NONE attachment of every piece), splits (a write of a NONE attachment),
    // begins without the rule for a back-off, pieces / bytes / splits =2 would have; draws that said their colour writes / did not;
    // a depth write noted after a draw that said "neither" in a NONE pass (red: must stay 0)
    uint64_t ws_pieces, ws_none_col, ws_none_ds, ws_saved_bytes, ws_splits, ws_backoff, ws_would_pieces, ws_would_bytes, ws_would_splits, ws_cw_said, ws_cw_unsaid, ws_late;
    // [5.8 2.12] DM_VK_NATIVE_FXPASS: ends by why and by context; ends by a read / a writer by category and context; reads / writers kept in
    // the pass by the aspect rule (=1) / that =1 would keep (=2), the tile model bytes of the reopens that saves; draws that sample their
    // pass's depth and write depth / stencil only / not known apart
    uint64_t fx_why[VKN_RP_WHY_N][VKN_RP_FX_CTX], fx_end[VKN_RP_FX_N][VKN_RP_FX_CTX];
    uint64_t fx_kept_fb, fx_kept_ro, fx_would_fb, fx_would_ro, fx_kept_bytes, fx_would_bytes, fx_rw[3];
    uint64_t fb_hits, fb_evicted, fb_ns, fb_live;   // [5.5f.9] begins that found their framebuffer; destroyed by age / the cap; ns in vkCreate / vkDestroyFramebuffer; alive now
} vkn_rp_stats;
void vkn_rp_stats_get(vkn_rp_stats *s);
// [3.3 26.11] the warm-up (dm/host/hle_etr_vkn_warm.c): the formats / samples of a render pass this file made (rp, ncolor, color, depth,
// samples; 0 = ok, -1 = not one of its passes), and a pass compatible with such a description (an existing pass of the same formats per
// slot and samples, else a new one with LOAD ops; VK_NULL_HANDLE = no device / no attachment / the cache full)
int vkn_rp_desc(VkRenderPass rp, vkn_rp_info *out);
VkRenderPass vkn_rp_compatible(const vkn_rp_info *in);
// The pass log (DM_VK_NATIVE_PASSLOG >= 2): every pass begun while armed, in begin order. vkn_rp_log_arm(n) records the next n
// begins; vkn_rp_log_take copies what was recorded (and disarms).
typedef struct vkn_rp_log { uint32_t ctx, ncolor, w, h, loads, clears, draws; VkFormat color0, depth; uint64_t set;
                            VkRect2D area; uint32_t why, grow; } vkn_rp_log;   // [4.2] the render area, why it ended (VKN_RP_WHY_*), 1 = a grow reopen
void vkn_rp_log_arm(uint32_t n);
uint32_t vkn_rp_log_take(vkn_rp_log *out, uint32_t cap);

#ifdef __cplusplus
}
#endif
#endif
