// [ETERNAL route B 5.15 30.11] The draw's record as data in our own loops (docs/NATIVE_ROADMAP_2026-11-27.md step 5.15,
// work/drawcall-study/NOTES.md): every draw of the pre-pass and of OPAQUE (the engine contexts 5 / 7 and the PARREC chunk recorders:
// etr_vkn_ceil_pass >= 0 - the draws our loops 2.3 / 2.4 make) goes through the MERGED pipeline of package 3.6б-2 as a run of one, recorded
// at once - no packet is held:
//   - the record (16 x nvec bytes, hle_etr_vkn_merge.h etr_vkn_merge_record): the 32 push-constant bytes of package 3.7, the "в" writer's
//     stamp, the deltas of the per-draw blocks (VS / FS slots 0, 1, 2, 8: the draw's dynamic offset - the BOUND window set's, in 16-byte
//     rows, with the draw's range), the vertexOffset of a VS reading VertexIndex, the "в" condition word, the bindless texture handles
//     (the merged stages read the heaps by the handle the engine wrote into the material block);
//   - the records go into a chunk of the context's ring (64 a chunk) bound at binding ETR_MRG_REC_BINDING (instance rate); the draw is
//     vkCmdDrawIndexed(count, 1, firstIndex, vertexOffset, firstInstance = its place in the chunk) - or, under a "в" condition the
//     visibility counter carries (VIS_FOLD=1, armed), the same command in a record of the counter (one indirect draw, the apply sets
//     instanceCount; the merged VS no longer reads the predicate);
//   - THE WINDOW SET (the draw's set with its delta blocks at a 64 KB range and the textures as a placeholder) is bound with the "anchor"
//     draw's dynamic offsets and stays bound while the next draws keep it (etr_vkn_rec1_keep: the same program / layout / window set, every
//     other dynamic offset equal, every delta >= 0, a 16-byte step and its footprint inside the window); it is bound again when the program,
//     the window set or the 64 KB window changes, or something else bound the program set meanwhile (an old-path draw, a run). The streams,
//     the index buffer (at 0 + firstIndex), the pipeline, the dynamic state, the writer's / predicate set at si + 1 are bound through the
//     draw path's bound-state caches: only when they change.
// A draw with other visibility work (a query bracket, a conditional block) goes too: its visibility entry (etr_vkn_vis_draw_begin) is
// made right before its command, as the old path makes it (nothing is held). Old path (counted by reason, the census): indirect draws, a
// geometry stage back, a program whose rewrite refused (no merged modules), the light / fog of 4.4, the CEIL diagnostics, MERGE != 0 (its runs), and every reason of
// etr_vkn_merge_alone (instance-rate stream, a texture the heaps do not hold as the draw binds it, the merged pipeline not built yet - the
// merge's worker builds it, the warm-up 3.3 lists and builds these pipelines for the next launch, ...).
// What can see the order: nothing moves - every draw is recorded where it arrives (no hold, no sort list; what the sort held is recorded
// first). Exact: the record carries what the old path would bind (=2 decodes it back against the draw's own binds).
//
// Switch DM_VK_NATIVE_REC1 (read at the draws' install, DM_VK_NATIVE=1; needs multiDrawIndirect + drawIndirectFirstInstance, else off):
//   1 (default)  as above;
//   2            verify: every draw is planned as =1 would (its own anchor / chunk, shadowed), its record and command made and decoded back
//                against what the old path binds (firstIndex, the stream offsets, each dynamic offset and range inside the window, the push
//                constants, the stamp, the vertexOffset word, the condition, the texture handles), then drawn by the old path;
//   0            the old path (as before 5.15).
// Census `[vkn] rec1 [5.15]/10s`: own-loop draws a frame through the record / old path (by reason), window set binds a frame (by cause),
// record chunks, the CPU of draw_body a draw (1 of 64 timed: record against old path), [=2] checks and mismatches.
//
// [5.16 30.11] SERIES in our own loops (docs/NATIVE_ROADMAP_2026-11-27.md row 5.16): with the record path above, neighbouring draws of
// one merged program differ only by their record and their command. So a record draw does not draw at once: its command (20 bytes) goes
// into the command area of its record chunk (ETR_R1_CHUNK x 20 bytes right after the records) - or, under a "в" condition the counter
// carries, into the counter's record as before - and the draws are drawn as ONE vkCmdDrawIndexedIndirect(n, stride 20) when the series
// ends. A draw joins the open series when nothing at all would be recorded for it before its command: the same recording, the same
// merged pipeline and dynamic state (etr_vkn_state_would_record), no window set bound again (etr_vkn_rec1_keep == OK), the same record
// chunk, the heap / writer / predicate sets, streams, index buffer as bound, its visibility entry records nothing (a "в" condition in the
// record or the counter; a query / conditional block of its own ends the series and draws alone), and its command lies right after the
// series' last one (the next counter record / the next place of the chunk). Hidden draws stay in their series (instanceCount 0 from the
// apply of 2.2: the CP skips them). The series ends - is drawn - before ANYTHING else is recorded into the pass: a draw that does not
// join, an old-path draw, the sort's / the merge's / PRE2's recording (etr_vkn_sort_flush closes it first), a visibility entry that
// records (hle_etr_vkn_vis.c calls the sort flush), the pass end / a clear (vkn_rpass's flush hook), a new recording (counted LOST: none
// expected). Exact: every draw keeps its place and reads exactly the state it read as a single draw (the series is only drawn later,
// with nothing recorded in between); the same records, the same commands.
// Switch DM_VK_NATIVE_RUNS (read at install with REC1; needs REC1=1): 1 (default) series; 2 verify - every draw recorded at once as a
// single command decoded from its series place (the ring command / the counter record), the series of =1 shadowed: a draw =1 would have
// joined must record nothing before its command (its binds counted) - MISMATCHES must be 0, the commands equal; 0 = single draws (5.15).
// Census `[vkn] runs [5.16]/10s`.
#ifndef DM_HLE_ETR_VKN_REC1_H
#define DM_HLE_ETR_VKN_REC1_H
#include <stdint.h>
#include "hle_etr_vkn_merge.h"

enum { ETR_R1_CHUNK = 64 };   // records a ring chunk
// why the bound window set cannot take draw b (the anchor's binding a): bound again
enum { ETR_R1_OK, ETR_R1_PROG, ETR_R1_SET, ETR_R1_DYN, ETR_R1_BELOW, ETR_R1_ABOVE, ETR_R1_ALIGN, ETR_R1_FIRST, ETR_R1_GONE, ETR_R1_N };
// why a draw of an own-loop pass went the old path (beyond the ETR_MRG_R_* reasons of etr_vkn_merge_alone, counted at 32 + reason)
enum { ETR_R1_O_IND, ETR_R1_O_GS, ETR_R1_O_PROG, ETR_R1_O_VIS, ETR_R1_O_L1, ETR_R1_O_CEIL, ETR_R1_O_MERGE, ETR_R1_O_NOPKT, ETR_R1_O_RING, ETR_R1_O_FOLD,
       ETR_R1_O_N, ETR_R1_O_ALONE = 32 };

int etr_vkn_rec1_mode(void);            // DM_VK_NATIVE_REC1 in effect (0 = off / no device support)
void etr_vkn_rec1_install(void);        // hle_etr_vkn_draw.c's install (after the device)
void etr_vkn_rec1_census(void);         // every 10 s (hle_etr_vkn_draw.c's census)
void etr_vkn_rec1_test_set(int mode);   // host tests: the mode, the counters cleared
uint64_t etr_vkn_rec1_stat(const char *name);   // "draws", "fold", "binds", "chunks", "checks", "bad", "old", "old:<k>", "bind:<k>"

// ---- the counters (a context's own line: one writer) ----
enum { ETR_R1_S_DRAWS, ETR_R1_S_FOLD, ETR_R1_S_BINDS, ETR_R1_S_CHUNKS, ETR_R1_S_CHECKS, ETR_R1_S_BAD, ETR_R1_S_OLD, ETR_R1_S_SHBINDS,
       ETR_R1_S_T_R1N, ETR_R1_S_T_R1NS, ETR_R1_S_T_OLDN, ETR_R1_S_T_OLDNS, ETR_R1_S_N };
void etr_vkn_rec1_note(int ctx, int k, uint64_t n);
void etr_vkn_rec1_note_old(int ctx, int why);   // ETR_R1_O_* or ETR_R1_O_ALONE + ETR_MRG_R_*
void etr_vkn_rec1_note_bind(int ctx, int why);  // ETR_R1_* (a window set bound / =2: would be)
void etr_vkn_rec1_note_bad(int ctx, int field); // =2: the first field that differs (etr_vkn_rec1_check)

// ---- pure (host tests) ----
// May draw b record against the window binding of anchor a (a's window set bound with a's dynamic offsets)? ETR_R1_OK or the reason.
int etr_vkn_rec1_keep(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx);
// The check of =2: b's record + command (made against anchor a, place j, vertexOffset cmd[3]) decoded back against what b binds; vbase:
// the offsets its streams are bound at (NULL: not checked). 0 = equal, else the first field that differs (1..).
// ---- [5.16 30.11] the series (DM_VK_NATIVE_RUNS) ----
// why a series ended: the merged pipeline / dynamic state, the window set bound again, a new record chunk, other binds (heaps, writer /
// predicate set, streams, index buffer), not the next command (counter record / ring), a draw with other visibility work, the old path
// (a draw not through the record), something else recorded into the pass (the sort / PRE2 / a visibility entry / the pass end), full
enum { ETR_RN_W_PIPE, ETR_RN_W_WIN, ETR_RN_W_CHUNK, ETR_RN_W_BIND, ETR_RN_W_BUF, ETR_RN_W_VIS, ETR_RN_W_OLD, ETR_RN_W_OUT, ETR_RN_W_N };
enum { ETR_RN_S_DRAWS, ETR_RN_S_CMDS, ETR_RN_S_SERIES, ETR_RN_S_SDRAWS, ETR_RN_S_FOLD, ETR_RN_S_LOST, ETR_RN_S_JOINS, ETR_RN_S_BAD, ETR_RN_S_LONGEST, ETR_RN_S_N };
int etr_vkn_runs_mode(void);                      // DM_VK_NATIVE_RUNS in effect (0 = off; needs REC1 = 1)
void etr_vkn_runs_note(int ctx, int k, uint64_t n);   // ETR_RN_S_* (ETR_RN_S_LONGEST: a maximum)
void etr_vkn_runs_note_end(int ctx, int why);     // ETR_RN_W_*
void etr_vkn_runs_test_set(int mode);             // host tests: the mode, the counters cleared
uint64_t etr_vkn_runs_stat(const char *name);     // "draws", "cmds", "series", "sdraws", "fold", "lost", "joins", "bad", "longest", "end:<k>"
void etr_vkn_runs_census(void);                   // every 10 s (with the rec1 census)
// hle_etr_vkn_draw.c: draw ctx's open series now (nothing open: one branch); why: ETR_RN_W_*. The sort's flush, its hook and PRE2 call it.
void etr_vkn_draw_runs_close(int ctx, int why);
int etr_vkn_rec1_check(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec, const uint32_t cmd[5], uint32_t j,
                       const uint64_t *vbase);
#endif
