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
// [1.4 27.11] DM_VK_NATIVE_VB1=1 (hle_etr_vkn_vb1.h): the streams are bound at the lowest base of their buffer instead of the first draw's
// offsets, every command and the VertexIndex record word carry V0 + k (etr_vkn_draw_run_v0 / etr_vkn_draw_emit_run2) - a run never reads
// below its binding (3.6б: a later mesh lower in the buffer had k < 0), and consecutive runs / single draws of one buffer share the binding.
//
// Switch DM_VK_NATIVE_MERGE (read at install, DM_VK_NATIVE=1 only): 1 = merge; 2 = verify: runs formed and checked (every draw's record
// and command decoded again and compared with what the draw binds: firstIndex, the stream offsets, each dynamic offset and range, the push
// constants, the stamp, [3.6б-2] the texture handles and the condition), drawn one by one; 0 (default since 3.6б-2, until the phone proves
// the runs) = off (as before 3.6б). Needs multiDrawIndirect + drawIndirectFirstInstance (else off, a red line). DM_VK_NATIVE_MERGE_MAX
// (256): the longest run. The census every 10 s: `[vkn] merge/10s [3.6б]`.
// [3.6б-2 27.11] What made runs happen (С11 / fast35: 0 runs - reasons pipeline 27-43 %, set 18-37 %, window 26-71 %):
//   - the window: the engine binds every per-draw block at 64 KB, so "delta + the draw's range inside a 64 KB window" held no second draw;
//     now delta + min(the rows the stage reads - its footprint from the SPIR-V, constant rows -, the draw's range) must fit;
//   - the set: the sampled textures of a program (combined image samplers, S_TEX_UBO / S_TEXTURE) are read from the bindless heaps by the
//     NVN handle in the record (DM_VK_NATIVE_MERGE_TEX, 1); a draw joins only when the heaps hold exactly what it would bind (view, layout,
//     sampler; else alone, counted); the window set has a placeholder there, so materials of one program share it;
//   - OPAQUE: every draw there sits under a "в" condition (one block a draw) - never offered before. Now the condition is a record word and
//     the merged VS reads the predicate (DM_VK_NATIVE_MERGE_COND, 1; set + 1 of programs with their own fragment stage) and discards a
//     failed draw by a position outside the clip volume (no primitive, no fragment: what conditional rendering gives);
//   - the pipeline: the order-free draws of 3.8's sorted lists go through the runs in the sorted order (equal pipelines are neighbours).
// The census line per context adds "finer" reasons (which kind of descriptor made two sets differ, where a delta fell out of the window,
// which dynamic offset differed) and the draws never offered (under a condition / other visibility work / program not merged / ...).
#ifndef DM_HLE_ETR_VKN_MERGE_H
#define DM_HLE_ETR_VKN_MERGE_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_sort.h"
#include "hle_etr_vkn_mrg_spv.h"
#include "../gfx/vkn/vkn_pso.h"

enum { ETR_MRG_VARIANT = 0x40, ETR_MRG_REC_BINDING = 14, ETR_MRG_WIN = 65536 };
enum { ETR_MRG_VARIANT_PULL = 0x20 };   // [5.15д 1.12] key variant bit of a pulled program's merged pipelines (with ETR_MRG_VARIANT; 0x80 is
                                        // ETR_VISBUF_VARIANT of 5.20 V0, 0x10 ETR_TC_VARIANT_GS, 0x0f the writer's kind)
_Static_assert((int)ETR_MRG_VECS == (int)VKN_PSO_REC_MAX, "a record vector a vertex input of the merged pipeline");
enum { ETR_MRG_TEXN = 16 };   // [3.6б-2] bindless textures a program at most (both stages)

// a program's merge facts (hle_etr_vkn_draw.c gbuild: etr_vkn_merge_plan_prog, then the rewrites)
typedef struct etr_vkn_mprog {
    uint8_t ok, why;                    // ok: the merged modules exist; why: ETR_MRG_P_* of a program that is never merged
    VkShaderModule vs, fs;              // the merged vertex / fragment modules (fs NULL: no fragment stage of its own)
    uint8_t nvec, nf;                   // record vectors (record bytes = 16 x nvec), forwarded vectors (1..nf)
    uint8_t loc[ETR_MRG_VECS];          // the vertex input location of record vector v
    uint8_t fwd_loc;                    // the flat location of record vector 1 (the merged writer's input)
    int8_t vid_word;                    // record word of the vertexOffset (-1: the VS does not read VertexIndex)
    int8_t dword[ETR_SORT_NDYN];        // dynamic offset k (bind order) -> record word of its delta (-1: must stay equal in a run)
    uint16_t foot[ETR_SORT_NDYN];       // [3.6б-2] a delta block's footprint in rows (both stages: the larger; ETR_MRG_FOOT_ANY = any row);
                                        // a run's window holds delta + min(footprint, the draw's range)
    // [3.6б-2] bindless textures: binding index tb[t] (the program's binding list = the resolved descriptors) -> record word tword[t]
    // (the NVN handle: texture id | sampler id << 20); the merged stages read them from the heaps, the window set holds a placeholder there
    uint8_t ntex, tb[ETR_MRG_TEXN]; int8_t tword[ETR_MRG_TEXN]; uint16_t tunused;   // tunused: bit t = no stage reads texture t (not checked)
    // [3.6б-2] the "в" condition in the record (cond_word >= 0): the merged VS reads the predicate (the layout has the predicate set at
    // the program's set + 1) and discards a draw whose condition fails - a conditional draw (OPAQUE) can be in a run
    int8_t cond_word;
    uint16_t dcode[ETR_SORT_NDYN];      // [5.15б 30.11] dynamic offset k's binding for the census: stage (0 VS, 1 FS) << 12 | source << 8 | slot (hle_etr_vkn_rec1.h)
    // [5.15в 30.11] bda = 1: every delta block is read through its DEVICE ADDRESS (hle_etr_vkn_mrg_spv.h etr_mrg_plan.bda): two record words
    // a block - dword[k] = the address bits 0..31, dword[k] + 1 = bits 32..47 | the draw's range in rows << 16 (etr_vkn_merge_bda_words).
    // Such a block needs no window: any buffer, any offset (the window set holds a fixed buffer there, bound at dynamic offset 0)
    uint8_t bda;
    // [5.15д 1.12] pull = 1: the merged VS PULLS its vertex attributes (hle_etr_vkn_vtx.h): the record carries pull_n stream slots from word
    // pull_word (etr_vkn_vtx_nwords(pull_n) words: slot 0's address, the others' offsets from it), no vertexOffset word (vid_word -1: its
    // commands carry vertexOffset 0, VertexIndex is the index); its pipelines (key variant | ETR_MRG_VARIANT_PULL) have no stream of the
    // engine and the layout's formats as specialization constants. vlocs: the merged VS's input locations (every program: =2 plans them)
    uint8_t pull, pull_n; int8_t pull_word; uint16_t vlocs;
} etr_vkn_mprog;
// [5.15в] the two record words of a block at device address a (16-byte aligned, < 2^48) with a range of rows rows
static inline void etr_vkn_merge_bda_words(uint64_t a, uint32_t rows, uint32_t *w) { w[0] = (uint32_t)a; w[1] = (uint32_t)(a >> 32 & 0xffff) | rows << 16; }
// [3.6б-2] what the plan may put into the record besides deltas (etr_vkn_merge_plan_prog2): textures (stage 0 / 4, set, binding, the
// program's binding index), the condition (the predicate set index), the heaps (their sets and lengths)
typedef struct { uint32_t set, binding; uint8_t stage, b; } etr_vkn_mtex;
typedef struct {
    const etr_vkn_mtex *tex; uint32_t ntex;
    int cond; uint32_t cond_set;
    uint32_t tex_set, samp_set, tex_cap, samp_cap;
    int bda;   // [5.15в 30.11] the delta blocks through their device addresses (two words a block)
    int pull; uint32_t pull_n;   // [5.15д 1.12] the VS pulls its inputs: pull_n stream slots in the record (after the VS textures), no vertexOffset word
} etr_vkn_mplan_in;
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
// [3.6б-2] + the textures / the condition (in NULL = none, as above). Record: words 0..3 VS push constants, 4..7 FS push constants, from 8
// the FS deltas then the FS texture handles (forwarded, 4 a vector), then the vertexOffset word, the condition word, the VS deltas, the
// VS texture handles.
int etr_vkn_merge_plan_prog2(const etr_vkn_mdyn *d, uint32_t nd, uint16_t vs_inputs, const etr_mrg_scan_t *vs, const etr_mrg_scan_t *fs, uint32_t max_locs,
                             const etr_vkn_mplan_in *in, etr_vkn_mprog *mp, etr_mrg_plan *pvs, etr_mrg_plan *pfs);

// what the merge needs of a draw beyond its packet (the draw path fills it)
// [5.15з 2.12] Layout: the head (every scalar, the per-stream / per-texture / census arrays: ~0.25 KB) up to `rows`, then the five per-dynamic-
// offset arrays (rows .. addr: entries 0..ndyn-1 hold the draw's, the rest are NOT kept - stale), then the tail (any field added after addr).
// The draw path clears the head, entries 0..ndyn-1 and the tail (etr_vkn_mx_clear), never the whole ~1.2 KB; a held copy is the same parts
// (etr_vkn_mx_copy). Readers index the dynamic arrays below the packet's ndyn only (the merge, REC1, the census).
typedef struct etr_vkn_mx {
    const etr_vkn_mprog *mp;            // the program's facts (NULL / !ok: never merged)
    VkPipeline mpipe;                   // the merged pipeline (VK_NULL_HANDLE: not built yet)
    VkDescriptorSet wset;               // the window set (VK_NULL_HANDLE: none)
    VkDescriptorSet cset;               // [3.6б-2] the predicate set (mp->cond_word >= 0), bound at the program's set + 1 with cpl
    VkPipelineLayout cpl;
    uint32_t used;                      // the streams the pipeline reads (bit s)
    uint32_t stamp;                     // the "в" writer's stamp
    uint32_t cw;                        // [3.6б-2] the condition word (0 = none; (pred slot + 1) | inverted << 31)
    uint32_t tag;                       // [5.4 30.11] the predictor's tag of the draw's counter record (hle_etr_vkn_pre2.h; 0 = none)
    uint8_t inst, gs;                   // an instance-rate stream; a geometry / tessellation stage
    uint8_t tbad;                       // [3.6б-2] a bindless texture the heaps do not hold as the draw binds it (view, layout, sampler): alone
    uint8_t shno;                       // [mrg3 27.11] sh not made for this draw (the census hashes 64 draws of every 512): no finer "set" reason
    uint8_t fold;                       // [2.2 27.11] the visibility counter carries cw (instanceCount; hle_etr_vkn_vis.h): a program without a condition word may join
    uint32_t stride[ETR_SORT_NVB];      // their strides
    uint64_t sh[4];                     // [3.6б-2] the census: a hash of the draw's descriptors of each kind (ETR_MRG_SC_*; what made two sets differ)
    uint32_t th[ETR_MRG_TEXN];          // [3.6б-2] the handles of the program's bindless textures (mp->tb order)
    uint16_t rows[ETR_SORT_NDYN];       // a dynamic uniform block's range in rows (the draw's own descriptor)
    uint16_t win[ETR_SORT_NDYN];        // its range in the window set, in rows (= rows: not windowed)
    uint32_t po[ETR_SORT_NDYN], pr[ETR_SORT_NDYN];   // [5.15б 30.11] REC1's window rule: a windowed block's pool start / end as buffer offsets (the base's bounds)
    uint64_t addr[ETR_SORT_NDYN];       // [5.15в 30.11] mp->bda: a delta block's device address (its buffer's + its offset; 0 = none: never merged)
    // [5.15д 1.12] mp->pull: the draw's stream slots - vn of them, slot k = stream vstr[k] at vaddr[k] (its buffer's device address vdev[k] + its
    // bound offset); vbad: why this draw cannot pull (hle_etr_vkn_vtx.h ETR_VTX_L_* / ETR_VTX_D_*; 0 = it can) - such a draw goes the old path
    uint64_t vaddr[ETR_MRG_PULL_SLOTS], vdev[ETR_MRG_PULL_SLOTS]; uint8_t vstr[ETR_MRG_PULL_SLOTS], vn, vbad;
} etr_vkn_mx;
enum { ETR_MRG_SC_TEX, ETR_MRG_SC_UBO, ETR_MRG_SC_SSBO, ETR_MRG_SC_OTHER, ETR_MRG_SC_N };
// [5.15з 2.12] the parts of an etr_vkn_mx that hold the draw (the layout note above): nd = its dynamic offsets (the packet's ndyn)
#define ETR_MX_TAIL_ (offsetof(etr_vkn_mx, addr) + sizeof(((etr_vkn_mx *)0)->addr))
static inline void etr_vkn_mx_clear(etr_vkn_mx *x, uint32_t nd) {
    if (nd > ETR_SORT_NDYN) nd = ETR_SORT_NDYN;
    memset(x, 0, offsetof(etr_vkn_mx, rows));
    memset(x->rows, 0, sizeof *x->rows * nd); memset(x->win, 0, sizeof *x->win * nd); memset(x->po, 0, sizeof *x->po * nd); memset(x->pr, 0, sizeof *x->pr * nd);
    memset(x->addr, 0, sizeof *x->addr * nd);
    if (sizeof *x > ETR_MX_TAIL_) memset((char *)x + ETR_MX_TAIL_, 0, sizeof *x - ETR_MX_TAIL_);
}
static inline void etr_vkn_mx_copy(etr_vkn_mx *d, const etr_vkn_mx *s, uint32_t nd) {
    if (nd > ETR_SORT_NDYN) nd = ETR_SORT_NDYN;
    memcpy(d, s, offsetof(etr_vkn_mx, rows));
    memcpy(d->rows, s->rows, sizeof *s->rows * nd); memcpy(d->win, s->win, sizeof *s->win * nd); memcpy(d->po, s->po, sizeof *s->po * nd); memcpy(d->pr, s->pr, sizeof *s->pr * nd);
    memcpy(d->addr, s->addr, sizeof *s->addr * nd);
    if (sizeof *s > ETR_MX_TAIL_) memcpy((char *)d + ETR_MX_TAIL_, (const char *)s + ETR_MX_TAIL_, sizeof *s - ETR_MX_TAIL_);
}

// ---- the draw path (hle_etr_vkn_draw.c) ----
int etr_vkn_merge_mode(void);                  // DM_VK_NATIVE_MERGE in effect (0 = off / no device support)
int etr_vkn_merge_held(int ctx);               // draws held in the context's run
// Hand over a draw recorded into cb inside the open pass (the visibility layer has nothing to record for it): 1 = taken (nothing to
// record now), 0 = not mergeable (the caller flushes - etr_vkn_sort_flush - and records it). A held run the draw cannot join is recorded
// first (the draw starts a new run).
int etr_vkn_merge_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x);
void etr_vkn_merge_flush(int ctx);             // record the held run (hle_etr_vkn_sort.c etr_vkn_sort_flush calls it first)
// [5.4 30.11] roadmap 5.4 (hle_etr_vkn_pre2.c): n draws held by 5.4, in recording order, recorded as runs of neighbours (the rules of a run as
// above, any DM_VK_NATIVE_MERGE); verify: the records checked, the draws one by one. st (NULL: none) += what was made.
typedef struct etr_vkn_series_st { uint64_t runs, run_draws, single, alone, checks, bad, why[24]; } etr_vkn_series_st;   // why: ETR_MRG_R_* that ended a run
void etr_vkn_merge_series(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, int verify, etr_vkn_series_st *st);
// [5.4г 1.12] the two-phase pre-pass (hle_etr_vkn_hiz.h): a phase-2 draw's world box (lo xyz, hi xyz), its bracket's stamp, VKN_HIZ_F_*
typedef struct etr_vkn_hzd { float box[6]; uint32_t stamp, flags; } etr_vkn_hzd;
// the same with hz[k] per draw (hz NULL: as etr_vkn_merge_series): a run of such draws takes its commands from the boundary's region
// (etr_vkn_hiz_cmd_take), writes each draw's entry, and a run of one goes as a run too (its instanceCount is the test's)
void etr_vkn_merge_series2(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, int verify, etr_vkn_series_st *st,
                           const etr_vkn_hzd *const *hz);
// [3.6б-2] a draw never offered to the merge, by reason (the census: what the runs cannot see)
// [mrg3 27.11] ETR_MRG_K_LONE: a lone program's draw (below)
enum { ETR_MRG_K_COND, ETR_MRG_K_VIS, ETR_MRG_K_PROG, ETR_MRG_K_IND, ETR_MRG_K_GS, ETR_MRG_K_SORT, ETR_MRG_K_LONE, ETR_MRG_K_N };
// [mrg3 27.11] Lone programs (MERGE=1 only; =2 offers everything): a held draw that ends alone costs its packet, its merge facts, its copy
// into the run and a second recording pass (fast36: 5332 of 8532 draws a frame ended alone). A program of a context whose last
// ETR_MRG_LONE_N runs were all single draws is not offered for its next 32 draws (doubling while it stays alone, up to 256; a run of 2+
// sets it back): those draws are recorded at once as at MERGE=0. Exact either way (the order and every bind are the draw path's).
enum { ETR_MRG_LONE_N = 8 };
void etr_vkn_draw_mfate(int ctx, const etr_vkn_mprog *mp, uint32_t n);   // hle_etr_vkn_draw.c (weak in hle_etr_vkn_merge.c)
void etr_vkn_merge_note_skip(int ctx, int why);
// The merged pipeline of a draw: the key with ETR_MRG_VARIANT; built on the worker on a miss (src: the merged modules, layout, pass, the
// record attributes); VK_NULL_HANDLE until it exists.
VkPipeline etr_vkn_merge_pipeline(const vkn_pso_key *base, const vkn_pso_src *src);
uint32_t etr_vkn_merge_max_locs(void);         // the flat locations the device has (min of VS outputs / FS inputs, in vec4s; <= 32)
int etr_vkn_merge_dev_ok(void);                // [5.4 30.11] the device has multiDrawIndirect + drawIndirectFirstInstance (5.4's series need it at any MERGE)
void etr_vkn_merge_test_dev(int ok, uint32_t locs);   // host tests: the device check's verdict and the flat locations
void etr_vkn_merge_note_prog(int why);         // a ready program's ETR_MRG_P_* (the census)
int etr_vkn_merge_tex_on(void);                // [3.6б-2] DM_VK_NATIVE_MERGE_TEX (1): bindless textures in the record
int etr_vkn_merge_cond_on(void);               // [3.6б-2] DM_VK_NATIVE_MERGE_COND (1): the "в" condition in the record
void etr_vkn_merge_note_feat(int ntex, int cond, int fell);   // [3.6б-2] a merged program's record (fell: 1 = without its textures, 2 = without both)
// The merged writer fragment module (kind: package 3.5's writer kind; set: the writer's set index; loc: the program's fwd_loc). [5.20 V0 1.12]
// kind + 3: the id writer of DM_VK_NATIVE_VISBUF=3 (etr_vkn_mrg_flag_spv).
VkShaderModule etr_vkn_merge_flag_module(int kind, uint32_t set, uint32_t loc);

// hle_etr_vkn_draw.c: the recording of a merged run (n >= 2; the records and commands are in the context's ring)
int etr_vkn_draw_emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *first, const etr_vkn_mx *fx, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff);
int etr_vkn_draw_ring(int ctx, uint64_t bytes, VkBuffer *buf, VkDeviceSize *off, void **cpu);   // 0 = ok (16-aligned, this recording's ring)

// ---- pure (host tests) ----
enum { ETR_MRG_R_OK, ETR_MRG_R_NOPROG, ETR_MRG_R_NOPIPE, ETR_MRG_R_INDIRECT, ETR_MRG_R_INST, ETR_MRG_R_STAGES, ETR_MRG_R_PIPE, ETR_MRG_R_LAYOUT,
       ETR_MRG_R_SET, ETR_MRG_R_WSET, ETR_MRG_R_DYNSTATE, ETR_MRG_R_IB, ETR_MRG_R_FIRSTIDX, ETR_MRG_R_VB, ETR_MRG_R_VBOFF, ETR_MRG_R_VID,
       ETR_MRG_R_DYN, ETR_MRG_R_WIN, ETR_MRG_R_FULL, ETR_MRG_R_TEXHEAP, ETR_MRG_R_COND, ETR_MRG_R_NOADDR, ETR_MRG_R_VTX, ETR_MRG_R_N };   // [5.15в] NOADDR: a BDA block without a device address
// [5.15д] R_VTX: a pulled program's draw whose layout / streams cannot be pulled (x->vbad says why: the census `[vkn] vtx`)
const char *etr_vkn_merge_rwhy(int why);
int etr_vkn_merge_alone(const etr_vkn_pkt *p, const etr_vkn_mx *x);   // ETR_MRG_R_OK = may be in a run at all
// May b join the run that a starts (a = the run's FIRST draw)? ETR_MRG_R_OK or the first reason it may not; *vo = b's vertexOffset.
int etr_vkn_merge_pair(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t *vo);
// [3.6б-2] the same + *sub (NULL: not wanted) = a finer reason (ETR_MRG_S_*) for R_WIN / R_SET / R_DYN, 0 otherwise (the census)
enum { ETR_MRG_S_NONE, ETR_MRG_S_NOWIN, ETR_MRG_S_BELOW, ETR_MRG_S_ABOVE, ETR_MRG_S_ALIGN, ETR_MRG_S_SET_TEX, ETR_MRG_S_SET_UBO, ETR_MRG_S_SET_SSBO,
       ETR_MRG_S_SET_OTHER, ETR_MRG_S_DYN_UBO, ETR_MRG_S_DYN_SSBO, ETR_MRG_S_N };
int etr_vkn_merge_pair2(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t *vo, int *sub);
// [3.6б-2] a ready program's footprints (after both rewrites; pf / rf NULL: no fragment stage)
void etr_vkn_merge_set_foot(etr_vkn_mprog *mp, const etr_mrg_plan *pv, const etr_mrg_res *rv, const etr_mrg_plan *pf, const etr_mrg_res *rf);
// The record (16 x mp->nvec bytes) and the command (5 words) of draw b of a run that a starts (vo from etr_vkn_merge_pair, j = its place).
void etr_vkn_merge_record(const etr_vkn_pkt *a, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t vo, uint32_t j, uint32_t *rec, uint32_t cmd[5]);
// The check of mode 2: the record + command decoded back against what b binds; 0 = equal, else the first field that differs (1..).
int etr_vkn_merge_check(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec, const uint32_t cmd[5], uint32_t j);
int etr_vkn_merge_check_pull(const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec);   // [5.15д] the stream slots of a pulled draw (0 = equal)

// ---- install / census ----
void etr_vkn_merge_install(void);     // hle_etr_vkn.c, mode 1 (after the device)
void etr_vkn_merge_census(void);      // every 10 s
uint64_t etr_vkn_merge_stat(const char *name);
void etr_vkn_merge_test_reset(int mode, int max_run);
#endif
