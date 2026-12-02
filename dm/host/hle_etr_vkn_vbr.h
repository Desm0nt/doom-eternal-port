// [ETERNAL route B 5.20 V1 2.12] The visibility buffer at run time (docs/NATIVE_ROADMAP_2026-11-27.md 5.20, work/v1-brief.md). Switch
// DM_VK_NATIVE_VISBUF (read with the draws' install):
//   1  V1 (default 0 until the runs): the pre-pass writes the id ((stamp & 0x7fff) << 17 | triangle) into the R32UI target of V0b's mode 4
//      (cleared with the depth, only the "в" writers of draws >= DM_VK_NATIVE_VISBUF_MINIDX indices write it); a bracket of ONE draw tells
//      the stamp map its occlusion slot (hle_etr_vkn_vis.c); an OPAQUE draw of a P3 CHUNK (the L3 list) whose program has a resolve module
//      (hle_etr_vkn_vbr_spv.h; programs DM_VK_NATIVE_VISBUF_PROGS), drawn through REC1 under a plain "в" condition (not inverted), direct,
//      >= MINIDX indices, its index buffer in our pools, is NOT recorded: its entry (the record, the index buffer's address, firstIndex) goes
//      into the frame's table (slot -> entry: one draw a slot, the second goes the old path) and its BUCKET (program, vertex layout, render
//      pass, window set and the other dynamic offsets, viewport) gets one full-screen draw; after the chunks the resolve is recorded on a
//      spare chunk recorder and put FIRST among them (part A, the resolve, the chunks, the tail): the old path's draws that follow overwrite
//      (depth EQUAL) whatever a stale id painted. Its depth test (GEQUAL for reverse depth, DM_VK_NATIVE_VISBUF_REVERSE) against its own
//      gl_FragDepth keeps a stale id behind the visible surface out.
//   2  verify: as 1 for the id, the table and the resolve, but the covered draws ARE recorded too (after the resolve: they overwrite it) - the
//      image is the old path's; `gpu by pass` shows the resolve's price on top, the census what would be covered.
//   3 / 4 / 5  V0 / V0b diagnostics (hle_etr_vkn_visbuf.h).
// The resolve's pipelines are built on a worker of ours (a covered draw needs its bucket's pipeline ready: until then the old path).
// Census `[vkn] visbuf V1 [5.20]/10s`.
#ifndef DM_HLE_ETR_VKN_VBR_H
#define DM_HLE_ETR_VKN_VBR_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_merge.h"
#include "hle_etr_vkn_rec.h"
#ifdef __cplusplus
extern "C" {
#endif
void etr_vkn_vbr_install(void);        // hle_etr_vkn_draw.c's install (after etr_vkn_visbuf_install)
int etr_vkn_vbr_mode(void);            // 1 / 2 in effect (0 = off)
void etr_vkn_vbr_test_set(int mode);   // host tests
// hle_etr_vkn_vis.c: a pre-pass bracket was listed (stamp, its occlusion slot; one = it had exactly one draw, with the writer)
void etr_vkn_vbr_bracket(uint32_t stamp, int slot, int one);
// hle_etr_vkn_draw.c mrg_build: a program's merged modules were made - its resolve module (NULL = not a program of ours / refused, counted)
typedef struct etr_vbr_prog_in {
    const void *g; uint64_t fs_key; uint32_t si; int heaps; VkDescriptorSetLayout hl[2], dsl;
    const etr_vkn_mprog *mp; const etr_mrg_plan *pv, *pf;
    const uint32_t *vw, *fw; size_t vn, fn;
} etr_vbr_prog_in;
void *etr_vkn_vbr_program(const etr_vbr_prog_in *in);
// hle_etr_vkn_draw.c draw_body, a REC1 draw of an OPAQUE chunk with a plain "в" condition: 1 = covered (taken: record nothing for it at =1;
// at =2 it is recorded as before and 1 means "would be"). vtx: its pipeline's vertex layout id; ib / isz: its guest index address and size.
int etr_vkn_vbr_take(int ctx, void *vp, const etr_vkn_pkt *q, const etr_vkn_mx *x, uint32_t vtx, const vkn_rp_info *pi, uint64_t ib, uint32_t isz,
                     uint32_t count, uint32_t cw);
// hle_etr_vkn_parrec.c: a split of pass w begins (the chunks not started) / its chunks ended (before vkn_mtf_split): the resolve recorder's
// context to put first among the chunks (-1 = none: nothing covered, or it could not be recorded - then counted LOST: the covered draws are gone)
void etr_vkn_vbr_split_begin(int w, uint32_t K);
int etr_vkn_vbr_split_end(int w, etr_vkn_rec *p, uint32_t K);
void etr_vkn_vbr_census(void);
uint64_t etr_vkn_vbr_stat(int k);
enum { ETR_VBR_N_TAKEN, ETR_VBR_N_SEEN, ETR_VBR_N_NOPROG, ETR_VBR_N_NOPIPE, ETR_VBR_N_SMALL, ETR_VBR_N_COND, ETR_VBR_N_IB, ETR_VBR_N_SLOT, ETR_VBR_N_FULL,
       ETR_VBR_N_BUCKET, ETR_VBR_N_NOSPLIT, ETR_VBR_N_RESOLVES, ETR_VBR_N_LOST, ETR_VBR_N_SPLITS, ETR_VBR_N_MAP1, ETR_VBR_N_MAPN, ETR_VBR_N_PROG_OK,
       ETR_VBR_N_PROG_NO, ETR_VBR_N_PIPE_OK, ETR_VBR_N_PIPE_NO, ETR_VBR_N_VP, ETR_VBR_N_N };
#ifdef __cplusplus
}
#endif
#endif
