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
typedef struct etr_vkn_vis_writer { VkShaderModule fs; VkDescriptorSetLayout dsl; VkDescriptorSet set; uint32_t dyn; uint8_t variant; uint32_t stamp; } etr_vkn_vis_writer;   // [3.6б] stamp: the bracket's (a merged run carries it in the record)
int  etr_vkn_vis_writer_get(etr_vkn_rec *r, uint32_t set_index, etr_vkn_vis_writer *w);
void etr_vkn_vis_writer_done(etr_vkn_rec *r, int written);
// [3.5 26.11] Before etr_vkn_vis_writer_get: the size of the coming draw (indices; indirect = 1: the GPU's count). DM_VK_NATIVE_VIS_WMIN=N:
// a direct draw of fewer than N indices gets no writer (its bracket stays "unknown" = visible; counted "small").
void etr_vkn_vis_draw_size(etr_vkn_rec *r, int count, int indirect);
// [3.8 26.11] 1 = etr_vkn_vis_draw_begin would record nothing for the coming draw (no condition, no block, no query): the sort
// (hle_etr_vkn_sort.c) may hold it. Every entry of this file that records into the pass replays the sort's held draws first.
int  etr_vkn_vis_draw_plain(etr_vkn_rec *r);
int  etr_vkn_vis_sort_off(int ctx);   // [3.8 26.11] 1 = the recording's A/B class leaves its draws unsorted ("б unsorted")

// ---- package 2.5 (dispatches; hle_etr_vkn_rec_ops.c): a compute dispatch under an engine condition (the view pass 0x33551f0) ----
// After etr_vkn_rec_outside_pass, before the dispatch: 1 = skip (rendering disabled); else 0, a conditional block may be open around it
// (DM_VK_NATIVE_VIS_DISP=1, default). etr_vkn_vis_dispatch_end right after the dispatch closes it (never left open outside a pass).
int  etr_vkn_vis_dispatch_begin(etr_vkn_rec *r);
void etr_vkn_vis_dispatch_end(etr_vkn_rec *r);

// ---- packages 2.1 / 2.4 (hle_etr_vkn_frame.c, vkn_rpass.c) ----
void etr_vkn_vis_rec_begin(etr_vkn_rec *r, VkCommandBuffer cb, uint32_t slot);   // after vkBeginCommandBuffer (nothing recorded yet)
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
#endif
