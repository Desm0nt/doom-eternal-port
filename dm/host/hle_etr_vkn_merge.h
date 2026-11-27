// [ETERNAL route B] Package 3.6б (docs/NATIVE_PLAN_2026-11-25.md stage 3 row 3.6, "3.6б"): runs of draws merged into one indirect
// multi-draw. hle_etr_vkn_merge.c; the shader side (records, deltas, VertexIndex) is hle_etr_vkn_mrg_spv.h.
//
// What a run is. Draws a context records one after another into the same pass (the draw path of package 2.3, hle_etr_vkn_draw.c) whose
// state is the same but for what a record can carry:
//   - the pipeline, its layout(s), the heap sets, the writer's set, the dynamic state, the index buffer and type: EQUAL;
//   - the program's set: equal up to the ranges of its "delta" blocks (the window set: the same set with those blocks at a 64 KB range,
//     made once per set content - equal window sets = equal sets otherwise);
//   - the index range: firstIndex = the draw's index offset / index size (the buffer bound at 0);
//   - the vertex streams the pipeline reads: the same buffers, every offset = the first draw's + vertexOffset x its stride (one
//     vertexOffset for all streams; a VS reading VertexIndex subtracts it back, hle_etr_vkn_mrg_spv.c);
//   - the dynamic offsets: a delta block (re-bound by the engine every draw: VS / FS slots 0, 1, 2, 8) at the first draw's offset + a
//     16-byte multiple, inside the window; any other dynamic offset EQUAL;
//   - the 32 push-constant bytes of package 3.7 and the "в" writer's stamp: anything (the record).
// Everything that could see the order: a run keeps arrival order; the draws are held exactly like the sort's (3.8) packets - only draws the
// visibility layer has nothing to record for, flushed by every hook that flushes the sort (vkn_rpass before a clear / the pass end, the
// visibility entries, a draw that is not held); the sort's held packets always come after a run (the flush order: run, then the list).
// Indirect draws, programs with a stage the rewrite refused or reading InstanceIndex / BaseInstance / DrawIndex / BaseVertex, pipelines with
// an instance-rate stream (firstInstance would shift it) or a geometry / tessellation stage are never merged.
//
// A run of n >= 2 is recorded as: the merged pipeline (key variant bit ETR_MRG_VARIANT: the merged modules + the record attributes, built
// on the merge's worker - until it exists the draws go one by one), the window set at the first draw's dynamic offsets, the streams at
// the first draw's offsets, the record buffer at binding ETR_MRG_REC_BINDING (instance rate), the index buffer at 0, one
// vkCmdDrawIndexedIndirect(n, stride 20) over commands {count, 1, firstIndex, vertexOffset, firstInstance = j}. A run of one draw is
// recorded as the draw path would (etr_vkn_draw_emit).
//
// Switch DM_VK_NATIVE_MERGE (read at install, DM_VK_NATIVE=1 only): 1 (default) = merge; 2 = verify: runs formed and checked (every
// draw's record and command decoded again and compared with what the draw binds: firstIndex, the stream offsets, each dynamic offset and
// range, the push constants, the stamp), drawn one by one; 0 = off (as before 3.6б). Needs multiDrawIndirect + drawIndirectFirstInstance
// (else off, a red line). DM_VK_NATIVE_MERGE_MAX (256): the longest run. The census every 10 s: `[vkn] merge/10s [3.6б]`.
#ifndef DM_HLE_ETR_VKN_MERGE_H
#define DM_HLE_ETR_VKN_MERGE_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_sort.h"
#include "hle_etr_vkn_mrg_spv.h"
#include "../gfx/vkn/vkn_pso.h"

enum { ETR_MRG_VARIANT = 0x40, ETR_MRG_REC_BINDING = 14, ETR_MRG_WIN = 65536 };

// a program's merge facts (hle_etr_vkn_draw.c gbuild: etr_vkn_merge_plan_prog, then the rewrites)
typedef struct etr_vkn_mprog {
    uint8_t ok, why;                    // ok: the merged modules exist; why: ETR_MRG_P_* of a program that is never merged
    VkShaderModule vs, fs;              // the merged vertex / fragment modules (fs NULL: no fragment stage of its own)
    uint8_t nvec, nf;                   // record vectors (record bytes = 16 x nvec), forwarded vectors (1..nf)
    uint8_t loc[ETR_MRG_VECS];          // the vertex input location of record vector v
    uint8_t fwd_loc;                    // the flat location of record vector 1 (the merged writer's input)
    int8_t vid_word;                    // record word of the vertexOffset (-1: the VS does not read VertexIndex)
    int8_t dword[ETR_SORT_NDYN];        // dynamic offset k (bind order) -> record word of its delta (-1: must stay equal in a run)
} etr_vkn_mprog;
enum { ETR_MRG_P_OK, ETR_MRG_P_OFF, ETR_MRG_P_STAGES, ETR_MRG_P_BUILTIN, ETR_MRG_P_NOROOM_IN, ETR_MRG_P_NOROOM_OUT, ETR_MRG_P_WORDS,
       ETR_MRG_P_SPV, ETR_MRG_P_MODULE, ETR_MRG_P_N };
const char *etr_vkn_merge_pwhy(int why);
// a dynamic binding of a program, in bind order (the set layout's dynamic descriptors)
typedef struct { uint32_t set, binding; uint8_t stage, delta; } etr_vkn_mdyn;   // stage: translator stage (0 VS, 4 FS); delta: a delta block
// The record layout and the two stage plans: words 0..3 VS push constants, 4..7 FS push constants (a writer: 4 = the stamp), FS deltas
// from 8 (4 a vector), then the vertexOffset word (VertexIndex readers) and the VS deltas. vs_inputs: the VS's own input locations;
// vs / fs: the scans of the stages after every other rewrite (fs NULL: no fragment stage); max_locs: the flat locations the device has
// (min(maxVertexOutputComponents, maxFragmentInputComponents) / 4). Pure. Returns ETR_MRG_P_OK or the reason.
int etr_vkn_merge_plan_prog(const etr_vkn_mdyn *d, uint32_t nd, uint16_t vs_inputs, const etr_mrg_scan_t *vs, const etr_mrg_scan_t *fs, uint32_t max_locs,
                            etr_vkn_mprog *mp, etr_mrg_plan *pvs, etr_mrg_plan *pfs);

// what the merge needs of a draw beyond its packet (the draw path fills it)
typedef struct etr_vkn_mx {
    const etr_vkn_mprog *mp;            // the program's facts (NULL / !ok: never merged)
    VkPipeline mpipe;                   // the merged pipeline (VK_NULL_HANDLE: not built yet)
    VkDescriptorSet wset;               // the window set (VK_NULL_HANDLE: none)
    uint32_t used;                      // the streams the pipeline reads (bit s)
    uint32_t stride[ETR_SORT_NVB];      // their strides
    uint16_t rows[ETR_SORT_NDYN];       // a dynamic uniform block's range in rows (the draw's own descriptor)
    uint16_t win[ETR_SORT_NDYN];        // its range in the window set, in rows (= rows: not windowed)
    uint32_t stamp;                     // the "в" writer's stamp
    uint8_t inst, gs;                   // an instance-rate stream; a geometry / tessellation stage
} etr_vkn_mx;

// ---- the draw path (hle_etr_vkn_draw.c) ----
int etr_vkn_merge_mode(void);                  // DM_VK_NATIVE_MERGE in effect (0 = off / no device support)
int etr_vkn_merge_held(int ctx);               // draws held in the context's run
// Hand over a draw recorded into cb inside the open pass (the visibility layer has nothing to record for it): 1 = taken (nothing to
// record now), 0 = not mergeable (the caller flushes - etr_vkn_sort_flush - and records it). A held run the draw cannot join is recorded
// first (the draw starts a new run).
int etr_vkn_merge_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x);
void etr_vkn_merge_flush(int ctx);             // record the held run (hle_etr_vkn_sort.c etr_vkn_sort_flush calls it first)
// The merged pipeline of a draw: the key with ETR_MRG_VARIANT; built on the worker on a miss (src: the merged modules, layout, pass, the
// record attributes); VK_NULL_HANDLE until it exists.
VkPipeline etr_vkn_merge_pipeline(const vkn_pso_key *base, const vkn_pso_src *src);
uint32_t etr_vkn_merge_max_locs(void);         // the flat locations the device has (min of VS outputs / FS inputs, in vec4s; <= 32)
void etr_vkn_merge_note_prog(int why);         // a ready program's ETR_MRG_P_* (the census)
// The merged writer fragment module (kind: package 3.5's writer kind; set: the writer's set index; loc: the program's fwd_loc).
VkShaderModule etr_vkn_merge_flag_module(int kind, uint32_t set, uint32_t loc);

// hle_etr_vkn_draw.c: the recording of a merged run (n >= 2; the records and commands are in the context's ring)
int etr_vkn_draw_emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *first, const etr_vkn_mx *fx, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff);
int etr_vkn_draw_ring(int ctx, uint64_t bytes, VkBuffer *buf, VkDeviceSize *off, void **cpu);   // 0 = ok (16-aligned, this recording's ring)

// ---- pure (host tests) ----
enum { ETR_MRG_R_OK, ETR_MRG_R_NOPROG, ETR_MRG_R_NOPIPE, ETR_MRG_R_INDIRECT, ETR_MRG_R_INST, ETR_MRG_R_STAGES, ETR_MRG_R_PIPE, ETR_MRG_R_LAYOUT,
       ETR_MRG_R_SET, ETR_MRG_R_WSET, ETR_MRG_R_DYNSTATE, ETR_MRG_R_IB, ETR_MRG_R_FIRSTIDX, ETR_MRG_R_VB, ETR_MRG_R_VBOFF, ETR_MRG_R_VID,
       ETR_MRG_R_DYN, ETR_MRG_R_WIN, ETR_MRG_R_FULL, ETR_MRG_R_N };
const char *etr_vkn_merge_rwhy(int why);
int etr_vkn_merge_alone(const etr_vkn_pkt *p, const etr_vkn_mx *x);   // ETR_MRG_R_OK = may be in a run at all
// May b join the run that a starts (a = the run's FIRST draw)? ETR_MRG_R_OK or the first reason it may not; *vo = b's vertexOffset.
int etr_vkn_merge_pair(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t *vo);
// The record (16 x mp->nvec bytes) and the command (5 words) of draw b of a run that a starts (vo from etr_vkn_merge_pair, j = its place).
void etr_vkn_merge_record(const etr_vkn_pkt *a, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t vo, uint32_t j, uint32_t *rec, uint32_t cmd[5]);
// The check of mode 2: the record + command decoded back against what b binds; 0 = equal, else the first field that differs (1..).
int etr_vkn_merge_check(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec, const uint32_t cmd[5], uint32_t j);

// ---- install / census ----
void etr_vkn_merge_install(void);     // hle_etr_vkn.c, mode 1 (after the device)
void etr_vkn_merge_census(void);      // every 10 s
uint64_t etr_vkn_merge_stat(const char *name);
void etr_vkn_merge_test_reset(int mode, int max_run);
#endif
