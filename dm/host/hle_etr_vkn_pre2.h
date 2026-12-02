// [ETERNAL route B] Roadmap 5.4, first half (docs/NATIVE_ROADMAP_2026-11-27.md stage 5 row 5.4, "[5.4 30.11]"; the rest of the step -
// the two-phase pre-pass - is planned in docs/STAGE5_4_HANDOFF.md): the shading draws a surface hidden for a while makes, held and recorded
// as SERIES (indirect multi-draws of a merged program, package 3.6б's runs) instead of one draw command each. hle_etr_vkn_pre2.c.
//
// Why (work/gpu-breakdown-2026-11-29.md "fast53"): OPAQUE spends ~2.1 ms of GPU on its ~4000 draw commands even when every one of them has
// zero instances (5.1b bit 0x40), and ~59 % of them ARE zero - the "в" visibility of 2.2 (VIS_FOLD) sets instanceCount = 0, but the command,
// its state and its binds stay; the CPU records each one too (~8000 draws a frame, ~21-22 ms of recording).
//
// What is held (all of it, else the draw goes its usual way):
//   - a draw of a context whose recording is armed by the visibility counter (VIS_FOLD = 1: the apply sets instanceCount from THIS frame's
//     pre-pass flag) and whose only visibility work is a "в" condition (no query, no open bracket);
//   - direct, no geometry stage, no "в" writer, the program has its merged modules (3.6б) and the draw could be in a run
//     (etr_vkn_merge_alone == OK: merged pipeline built, window set, ...);
//   - its pipeline state is the EQUAL class of 3.8 (depth test EQUAL, no depth write, no blending, no storage written by its fragment
//     stage; [5.16 30.11] a stencil test only if it writes on depth pass alone - the phone's OPAQUE: ALWAYS + REPLACE on depth pass, which
//     made every predicted draw "not EQUAL" on s55-02): such draws commute with each other - except where two of them have exactly the same depth at a sample (then
//     the first one drawn wins the colour; the owner's rule of 29.11 accepts that, PRE2=2 shows it alone);
//   - the predictor says "hidden for a while": the last DM_VK_NATIVE_PRE2_N (2) verdicts of the GPU for the same surface (a signature of
//     program, index buffer, count - the slot as well with DM_VK_NATIVE_PRE2_KEY=1) were "hidden". N = 0: every eligible draw is held.
// Exactness: the predictor only chooses WHICH draws are recorded as series; whether a draw is drawn is still decided on the GPU by the
// apply of 2.2 from this frame's pre-pass flag (its command's instanceCount). A surface that comes out from behind a corner is drawn in
// that very frame - by its series, through the merged program (3.6б, exact by its own tests and MERGE=2).
// Order: the held draws are recorded later in the same pass - at the pass end / a clear (vkn_rpass's flush hook), before a draw of the
// context that does NOT commute with them (any class but EQUAL, or one with other visibility work), before a visibility entry that records
// into the pass (a query end, a block end, a GPU stamp), when the list is full. At that moment whatever the sort (3.8) / the merge hold is
// recorded first, an open conditional block ends, and the held draws are grouped (stable: by merged pipeline, window set, buffers,
// equal dynamic offsets, dynamic state) and recorded as runs of neighbours by the run rules of 3.6б (etr_vkn_merge_series).
// Feedback: every shading draw through the counter tags its record (entry word 3, vkn_vis_c_tag: the signature, bit 0 = held); at the
// next begin of the same (context, ring slot) - the GPU finished it - the verdicts (record word 1 after the apply; the shadow in mode 2)
// update the table. A host barrier at the recording's end makes the apply's writes visible to the CPU.
//
// Switch DM_VK_NATIVE_PRE2 (read at install, DM_VK_NATIVE=1 only): 1 (default) = series; 2 = verify: held and grouped as 1, every run's
// records checked (etr_vkn_merge_check - MISMATCHES must be 0), the draws recorded one by one in the grouped order (only the order differs
// from 0: a picture difference is the ties' share); 0 = off (the draws as before, nothing tagged). DM_VK_NATIVE_PRE2_N (2), _KEY (0).
// Needs the merged modules: with PRE2 != 0 they are made even at DM_VK_NATIVE_MERGE=0 (merged pipelines on the merge's worker, on demand).
// Census every 10 s: "[vkn] pre2/10s [5.4]".
//
// [5.4в 1.12] DM_VK_NATIVE_PRE2_MIN: the PRE-PASS as series too (docs/STAGE5_4C_HANDOFF.md). A draw that would go through its record
// (REC1, 5.15: an own-loop pass, merged program, direct, no other visibility work) and whose class is MIN or MAX (3.8: depth test LESS(EQUAL)
// / GREATER(EQUAL) with a depth write, no blending of a colour it writes, no stencil; a "в" writer allowed) is held in the same per-context
// list instead (a list holds one class: a draw of another class or with other visibility work flushes it first, as do the pass end and a
// visibility entry). Such draws commute: the depth left is the min / max of all of them in any order; the "в" flag a writer sets is
// conservative in any order (a fragment that fails now fails against the final depth too); colour / flag ties at exactly equal depth -
// the owner's rule of 29.11 (=2 shows them alone). The pass's own draw order (front to back) is lost inside a list: the GPU may test more
// fragments of the pre-pass and flag more surfaces visible - the run shows it (gpu by pass, the visible share of PRE2).
// Grouping for both lists: etr_vkn_pre2_group (+ the writer's dynamic offset for MIN) and, with DM_VK_NATIVE_PRE2_VB=1 (default), the
// streams' BASE class: m = the smallest vbo / stride of the strided streams, base = vbo - m x stride per stream - two draws of equal bases
// share one vertexOffset (else a run ends: "stream offsets (not one vertexOffset)" was 767 of ~810 run ends of PRE2 on fast60). =0 as before.
// A held MIN draw keeps its full program set unmade (5.15б); a run of one is drawn as a run (the window set), never one by one - only =2
// (verify: records checked, the draws one by one in the grouped order) makes the full sets. Switch read at install: 1 (default) = series,
// 2 = verify, 0 = off (the pre-pass through the record as before). Census: "[vkn] pre2 min/10s [5.4в]".
#ifndef DM_HLE_ETR_VKN_PRE2_H
#define DM_HLE_ETR_VKN_PRE2_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_sort.h"
#include "hle_etr_vkn_merge.h"

// why a held list was recorded (the census)
// [5.4г] HIZ: the end of a pre-pass loop call (hle_etr_vkn_hiz.c): phase 1 recorded, the phase-2 draws kept for the boundary
enum { ETR_PRE2_W_PASS, ETR_PRE2_W_KEEP, ETR_PRE2_W_VIS, ETR_PRE2_W_FULL, ETR_PRE2_W_CB, ETR_PRE2_W_HIZ, ETR_PRE2_W_N };
// what the draw path saw (etr_vkn_pre2_note): a "в" draw through the counter; predicted hidden; not held because: not the EQUAL class,
// no merged program, not runnable (etr_vkn_merge_alone), held
enum { ETR_PRE2_K_SEEN, ETR_PRE2_K_PRED, ETR_PRE2_K_NOTEQ, ETR_PRE2_K_NOPROG, ETR_PRE2_K_ALONE, ETR_PRE2_K_TAKEN, ETR_PRE2_K_N };
enum { ETR_PRE2_CAP = 1024, ETR_PRE2_TBITS = 15 };

int etr_vkn_pre2_mode(void);   // DM_VK_NATIVE_PRE2 in effect (0 = off)
int etr_vkn_pre2_min_mode(void);   // [5.4в] DM_VK_NATIVE_PRE2_MIN in effect (0 = off)
int etr_vkn_pre2_held_class(int ctx);   // [5.4в] the class of what ctx holds (ETR_SORT_C_*; KEEP = nothing held)
// [5.4в] hand over a MIN / MAX draw (cls) of the pre-pass: 1 = taken (a list of another class was recorded first)
int etr_vkn_pre2_take_min(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, int cls);
void etr_vkn_pre2_note_min(int ctx, int what);           // ETR_PRE2_K_* of the MIN census (SEEN: a MIN draw offered, ALONE / NOPROG / TAKEN)
// The signature tag of a draw (never 0; bit 0 clear: etr_vkn_pre2_take sets it on the held copy). slot: the "в" slot (used at KEY=1).
uint32_t etr_vkn_pre2_sig(const void *prog, uint64_t ib, uint32_t count, uint32_t slot);
int etr_vkn_pre2_want(uint32_t tag);                     // 1 = hold it (hidden for N verdicts in a row, or N = 0)
int etr_vkn_pre2_held(int ctx);                          // draws held on ctx
void etr_vkn_pre2_note(int ctx, int what);               // ETR_PRE2_K_*
// Hand over a draw of ctx recorded into cb inside the open pass (p / x as the merge's take wants them, x->tag = its signature): 1 = taken.
int etr_vkn_pre2_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x);
void etr_vkn_pre2_flush(int ctx, int why);               // record what ctx holds (nothing held: one branch)
// [5.4г 1.12] the two-phase pre-pass (hle_etr_vkn_hiz.h): a held MIN / MAX draw the predictor calls hidden (etr_vkn_hiz_take) is a
// phase-2 draw: a flush for a full list (FULL) or the loop's end (HIZ) records the others and keeps it in the context's phase-2 list; any
// other flush (a pass end - but the boundary's own -, a draw that does not commute, a visibility entry) records the phase-2 list with it,
// as before (no test). The boundary: etr_vkn_pre2_hz_pending (how many, the command buffer, the class, the first draw's dynamic state)
// and etr_vkn_pre2_hz_emit (recorded now, inside the reopened pass: cull = their runs through the boundary's region and test).
uint32_t etr_vkn_pre2_hz_pending(int ctx, VkCommandBuffer *cb, int *cls, etr_vkn_dynv *dv);
void etr_vkn_pre2_hz_emit(int ctx, int cull);   // (cull -1: dropped - no pass to record them into; counted lost)
// The verdicts of a (context, ring slot) region (vkn_vis.h words) at its next begin; fold_mode 1 / 2 (record word 1 / the shadow).
void etr_vkn_pre2_feedback(int vctx, uint32_t *words, uint32_t cap, int fold_mode);
void etr_vkn_pre2_install(void);
void etr_vkn_pre2_census(void);
// ---- pure / host tests ----
uint64_t etr_vkn_pre2_group(const etr_vkn_pkt *p, const etr_vkn_mx *x);   // what must be equal in a run (a hash; 0 never)
// The recording order of n held draws: groups in the order of their first draws, each group's draws in arrival order (stable). Pure.
void etr_vkn_pre2_order(const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, uint32_t *order);
// [5.4в] the group of a held draw: min = a MIN / MAX list (+ the writer's offset), vb = + the streams' base class (DM_VK_NATIVE_PRE2_VB)
uint64_t etr_vkn_pre2_group2(const etr_vkn_pkt *p, const etr_vkn_mx *x, int min, int vb);
void etr_vkn_pre2_order2(const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, uint32_t *order, int min, int vb);
uint64_t etr_vkn_pre2_stat(const char *name);   // "min:<name>": the MIN list's
void etr_vkn_pre2_test_reset(int mode, int n_hidden, int key_slot);
void etr_vkn_pre2_test_min(int min_mode, int vb);   // [5.4в] (after etr_vkn_pre2_test_reset)
void etr_vkn_pre2_test_noset(int on);   // [5.4г] a held MIN draw keeps no full program set (the phone's 5.15б deferral)
#endif
