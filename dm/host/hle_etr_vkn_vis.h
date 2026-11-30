// [ETERNAL route B] Package 2.6: visibility of our own driver (docs/NATIVE_PLAN_2026-11-25.md 4.5 - 4.7, row 2.6; docs/native/ETR-MAP-3.md
// 4; core: dm/gfx/vkn/vkn_vis.h). The owner of the NVN entries ResetCounter, ReportCounter, ReportValue, SetRenderEnable and
// SetRenderEnableConditional at DM_VK_NATIVE=1 (hle_etr_vkn_vis.c), and of the D <-> E interface of work/wave2-brief.md.
#ifndef DM_HLE_ETR_VKN_VIS_H
#define DM_HLE_ETR_VKN_VIS_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_rec.h"

// ---- package 2.3 (draws): the interface fixed in work/wave2-brief.md ----
// Right before writing each draw (after the pipeline / binds, inside the pass: etr_vkn_rec_inside_pass returned 0; before vkCmdDraw*).
// 0 = write the draw, 1 = skip it (the engine disabled rendering: SetRenderEnable(false)). Scheme "а" / "в": may begin conditional
// rendering on r's command buffer (kept open across consecutive draws under one engine condition; ended by the next change, the
// pass end or the recording end) and the occlusion query of the open counter bracket.
int  etr_vkn_vis_draw_begin(etr_vkn_rec *r);
void etr_vkn_vis_draw_end(etr_vkn_rec *r);     // matching end (nothing to undo today: the block stays for the next draw)

// ---- package 2.3, optional (scheme "в", plan 4.5): the pre-pass flag writer ----
// Before choosing the pipeline of a draw: 1 = this draw is a counted pre-pass draw under "в" - draw it with the VARIANT pipeline: the
// draw's own vertex stages, fragment stage = w->fs when the draw has no fragment shader of its own, layout = the draw's set layouts with
// w->dsl appended at set_index (the first free set; the same push-constant ranges), w->set bound there with the one dynamic offset
// w->dyn; then etr_vkn_vis_writer_done(r, 1). A draw with its own fragment shader (alpha-tested) or a variant that cannot be built:
// etr_vkn_vis_writer_done(r, 0) - the slot then stays "unknown" = visible (never hidden). Not calling it at all = every slot unknown:
// "в" draws what "б" draws.
// [3.5 26.11] variant: the pipeline key's variant byte for this writer (1 + its kind: vkn_vis.h VKN_VIS_W_*; another module = another
// pipeline of the same draw state).
// [5.13 30.11] pc: the writer module reads the stamp from push constants (DM_VK_NATIVE_VIS_WPC, vkn_vis.h vkn_vis_v_pc_config): the draw
// pushes `stamp` at byte ETR_PC16_FS_OFF of its 32 bytes (the FS half: a writer program has no fragment stage of its own); dyn is then 0
// at WPC=1 (the set is the same for every bracket and may stay bound), the bracket's ring entry at WPC=2 (verify).
typedef struct etr_vkn_vis_writer { VkShaderModule fs; VkDescriptorSetLayout dsl; VkDescriptorSet set; uint32_t dyn; uint8_t variant; uint32_t stamp; uint8_t pc; } etr_vkn_vis_writer;   // [3.6б] stamp: the bracket's (a merged run carries it in the record)
int  etr_vkn_vis_writer_get(etr_vkn_rec *r, uint32_t set_index, etr_vkn_vis_writer *w);
void etr_vkn_vis_writer_done(etr_vkn_rec *r, int written);
// [3.5 26.11] Before etr_vkn_vis_writer_get: the size of the coming draw (indices; indirect = 1: the GPU's count). DM_VK_NATIVE_VIS_WMIN=N:
// a direct draw of fewer than N indices gets no writer (its bracket stays "unknown" = visible; counted "small").
void etr_vkn_vis_draw_size(etr_vkn_rec *r, int count, int indirect);
// [3.8 26.11] 1 = etr_vkn_vis_draw_begin would record nothing for the coming draw (no condition, no block, no query): the sort
// (hle_etr_vkn_sort.c) may hold it. Every entry of this file that records into the pass replays the sort's held draws first.
int  etr_vkn_vis_draw_plain(etr_vkn_rec *r);
int  etr_vkn_vis_sort_off(int ctx);   // [3.8 26.11] 1 = the recording's A/B class leaves its draws unsorted ("б unsorted")

// ---- [2.2 27.11] roadmap 2.2: the "в" visibility into the indirect counter (DM_VK_NATIVE_VIS_FOLD; vkn_vis.h "the counter") ----
// The draw path (hle_etr_vkn_draw.c), right before etr_vkn_vis_draw_begin of a draw: 0 = as before; 1 / 2 = the draw's only visibility
// work is a "в" condition (*cw = (pred slot + 1) | inverted << 31) and the counter is on (2 = verify). Then take a record
// (etr_vkn_vis_fold_take; it fails while the recording is not armed - that arms the next one - or full: draw as before), write the
// command into it, name the condition (etr_vkn_vis_fold_cond; an indirect draw: its record's device address as the source, from
// etr_vkn_vis_fold_src - 0 = none: draw as before) and draw indirectly from it; with 1 call etr_vkn_vis_draw_fold_taken instead of
// etr_vkn_vis_draw_begin (no conditional block), with 2 call etr_vkn_vis_draw_begin as before (the condition stays).
int  etr_vkn_vis_draw_fold(etr_vkn_rec *r, uint32_t *cw);
void etr_vkn_vis_draw_fold_taken(etr_vkn_rec *r);
// n consecutive records (stride 20) of context ctx's recording: 0 = ok (*first = the first's index, *buf / *off its place, *cmd its words)
int  etr_vkn_vis_fold_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first);
void etr_vkn_vis_fold_cond(int ctx, uint32_t rec, uint32_t cw, uint64_t src);
// [5.4 30.11] roadmap 5.4 (hle_etr_vkn_pre2.h): the predictor's tag of a record (0 = none); an open conditional block of ctx ends now (the
// held draws of 5.4 are recorded outside any block); 1 = an occlusion query of ctx is active now
void etr_vkn_vis_fold_tag(int ctx, uint32_t rec, uint32_t tag);
// [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT: draw n consecutive counter records at (buf, off) of ctx's recording with only their visible ones
// (vkn_vis_c_draw_run): 0 = drawn; -1 = the caller draws them as before
int etr_vkn_vis_fold_run(int ctx, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n);
void etr_vkn_vis_cond_close(int ctx);
int  etr_vkn_vis_q_busy(int ctx);
int  etr_vkn_vis_cond_opened(int ctx);   // [5.16 30.11] 1 = a conditional block of ctx is open now (its end would be recorded by the next entry)
uint64_t etr_vkn_vis_fold_src(VkBuffer b, VkDeviceSize off);   // the device address of an indirect draw's record (0 = none)
int  etr_vkn_vis_fold_mode(int ctx);    // DM_VK_NATIVE_VIS_FOLD in effect for ctx's recording (0 = off / no "в")
int  etr_vkn_vis_fold_armed(int ctx);   // its records can be taken now
enum { ETR_VIS_F_ONE, ETR_VIS_F_IND, ETR_VIS_F_RUN, ETR_VIS_F_RUNREC, ETR_VIS_F_RUNNO, ETR_VIS_F_BACK, ETR_VIS_F_N };   // the census (one, indirect, runs, ...)
void etr_vkn_vis_fold_note(int kind, uint32_t n);

// ---- package 2.5 (dispatches; hle_etr_vkn_rec_ops.c): a compute dispatch under an engine condition (the view pass 0x33551f0) ----
// After etr_vkn_rec_outside_pass, before the dispatch: 1 = skip (rendering disabled); else 0, a conditional block may be open around it
// (DM_VK_NATIVE_VIS_DISP=1, default). etr_vkn_vis_dispatch_end right after the dispatch closes it (never left open outside a pass).
int  etr_vkn_vis_dispatch_begin(etr_vkn_rec *r);
void etr_vkn_vis_dispatch_end(etr_vkn_rec *r);

// ---- packages 2.1 / 2.4 (hle_etr_vkn_frame.c, vkn_rpass.c) ----
void etr_vkn_vis_rec_begin(etr_vkn_rec *r, VkCommandBuffer cb, uint32_t slot);   // after vkBeginCommandBuffer (nothing recorded yet)
void etr_vkn_vis_rec_split_begin(etr_vkn_rec *r, VkCommandBuffer cb, uint32_t slot, uint32_t tail);   // [fast40] P3 tail buffer: own vkn_vis_rec so part A's fold header is not clobbered
void etr_vkn_vis_rec_end(etr_vkn_rec *r);   // after vkn_rp_rec_close (outside a pass), before vkEndCommandBuffer: results written

// ---- install / census ----
// hle_etr_vkn.c etr_vkn_after_load, modes 1 and 2, before the game resolves NVN names: the switches, the native entries (mode 1), the
// counting wrappers (mode 2 with DM_VK_NATIVE_VISCHECK=1), the pass-end hook.
void etr_vkn_vis_install(const void *main_base, uint64_t main_size);
void etr_vkn_vis_census(void);
// DM_VK_NATIVE_VIS in effect: 0 "б" (draw what Umbra gave: no surface queries, no conditions), 1 "а" (the Switch scheme: queries +
// conditional rendering), 2 "в" compared against "а", 3 "в"; -1 = not decided yet (decided at the first recording with a device: the
// GPU class, the extension).
int etr_vkn_vis_scheme(void);

// ---- host-test doors ----
uint64_t etr_vkn_vis_stat(const char *name);   // the counters by name (census names)
void etr_vkn_vis_test_reset(void);             // forget the decision and the per-context state (a new mock device)
void *etr_vkn_vis_native_fn(const char *name); // the native function of an entry of this package (NULL = none)
void *etr_vkn_vis_test_rec(int ctx);           // [2.2 27.11] the context's vkn_vis_rec (vkn_vis_test_cbuf)
#endif
