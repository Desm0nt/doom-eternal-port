// [ETERNAL route B 5.20 V0 1.12] DM_VK_NATIVE_FSPROG: the census of the visibility-buffer study (docs/NATIVE_ROADMAP_2026-11-27.md,
// "5.20 итог разведки"; plan work/visbuf-study/NOTES.md section 9, step V0 (а) + (в)). Measured on the GPU, nothing in the picture changes.
//
// What it answers (the gates of V0):
//   - the share of OPAQUE's visible pixels each program (vertex key + fragment key) draws, and how many programs cover 60 % / 80 %;
//   - which of them are "fit" for the buffer (Fable's rule: a fragment stage that writes no motion vectors (no output at location 1), a
//     vertex stage that samples no image and is short (SPIR-V instructions <= ETR_FSPROG_VS_MAX: the fit 337d08f4 has 885 SPIR-V
//     instructions after our chain = 76 Turnip instructions, the unfit eaea9bf0 2554 with 16 3D samples), see etr_vkn_fsprog_fit);
//   - the extra pixels: fragment-shader invocations per visible pixel (overdraw + the 2x2 quads at the edges of small triangles), with
//     the pixels per triangle of each program (the quad model's input).
// How: on a sampled frame (one of every DM_VK_NATIVE_FSPROG frames, never the profiler's detailed frame) the recordings of the pre-pass
// (DEPTH_OCCLUSION, context 5) and of OPAQUE (context 7) are ARMED: every stretch of draws with the same pipeline bound inside one render
// pass ("span") is bracketed by an occlusion query (PRECISE: the samples that passed depth / stencil = visible pixels, OPAQUE draws with
// depth EQUAL after the pre-pass) and a pipeline statistics query (input-assembly primitives, vertex-shader invocations, clipping
// invocations / primitives, fragment-shader invocations). A span ends at a pipeline change, at the pass end (before vkCmdEndRenderPass)
// and before the visibility layer begins a query of its own. The results are read at the next begin of the same ring slot (the GPU
// finished it: vkn_mtf_begin waited), without waiting, with availability, and summed per program and pass; the census line every 10 s.
// The pipeline -> program map is noted by the draw path whenever a pipeline is taken for a draw of an armed context.
// Rules kept: the queries begin and end inside one render pass (the port's tiler rule); query pools are reset at the recording's begin
// (outside any pass); only the recording's own command buffer is armed (a P3 split tail / chunk is not: PROF >= 1 turns P3 off anyway).
//
// Switch: DM_VK_NATIVE_FSPROG=<period in frames>; default 31 while DM_VK_NATIVE_PROF >= 1 (the census runs with the profiler, as the brief
// asks: "переписи по умолчанию при PROF>=1"), 0 otherwise; 0 = off (no query, no scan, nothing noted).
// [5.20 V0b 2.12] (work/v0b-brief.md; s65: V0 saw 9 draws of OPAQUE's ~4200 - "in another buffer 1560": PARREC records the passes in chunks)
//   - EVERY buffer of a sampled pass is armed: the parent (part A), its P3 chunk recorders (etr_vkn_fsprog_chunk_begin: armed when the parent
//     is; their own pools, reset at their begin) and the parent's tail after the split (etr_vkn_fsprog_rec_switch: the same pools, the new
//     buffer). The parent's next begin of the slot reads its own results and those of its chunks (the GPU ran them before the tail).
//   - The share of draws seen: every draw of an armed recording is counted on arrival (etr_vkn_fsprog_draw, draw_body) and in its span (a
//     bind; a merged run counts its n); the census and the gate line say "draws seen X of Y" - below 90 % the gates are not reliable.
//   - Spans also break at a change of the draw's size class (indices: < 256, < 1K, >= 1K, indirect): pixels by draw size, and the fit
//     shares among the big draws (DM_VK_NATIVE_VISBUF=4 writes the id only for draws >= DM_VK_NATIVE_VISBUF_MINIDX indices). An open
//     series of the record draws (5.16) is drawn first (etr_vkn_draw_runs_close), so its draws land in their own span.
//   - Two rules for "fit": strict (Fable, above) and WITH MOTION VECTORS (etr_vkn_fsprog_fit_mv): the fragment stage may write location 1
//     when the vertex stage does not deform (no buffer read indexed by a value from a vertex attribute - bones, ocean waves: bit 34 of the
//     scan - or from gl_VertexIndex - a geometry cache, GPU-skinned positions: bit 35). The game's motion vector = the current clip position (vertex output 3) minus the previous one (output 4,
//     the previous model / view-projection matrices); for a rigid program the previous position is an affine function of the local
//     position, so the resolve evaluates it ONCE per pixel at the interpolated local position (prevMVP x pos: ~16 FMA + 7 constant vectors),
//     not three times per vertex; the vertex limit is ETR_FSPROG_VS_MAX_MV (the motion-vector permutation adds ~1200 raw SPIR-V instructions,
//     median of 527 pack pairs, ~600 after our chain). A deforming program (skin: +2500 raw, bones x 2 per vertex) stays on the old path.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_FSPROG_CTX = 28, ETR_FSPROG_VS_MAX = 1400, ETR_FSPROG_PERIOD = 31, ETR_FSPROG_QMAX = 4096 };   // (QMAX: spans a recording; the pre-pass binds ~1-2 k pipelines)
enum { ETR_FSPROG_VS_MAX_MV = 2000 };   // [5.20 V0b] the vertex limit of a program with motion vectors (ETR_FSPROG_VS_MAX + its previous-position part)
enum { ETR_FSPROG_CLS_N = 4 };          // [5.20 V0b] draw size classes: 0 < 256 indices, 1 < 1K, 2 >= 1K, 3 indirect (count unknown)
static inline int etr_vkn_fsprog_cls(int count, int indirect) { return indirect ? 3 : count < 256 ? 0 : count < 1024 ? 1 : 2; }

// ---- the SPIR-V facts of a module (packed into 64 bits; the program build scans its vertex and fragment modules once) ----
//   bits 0..15  instructions inside functions (capped at 65535)      bits 16..23 image reads (sample / fetch / gather / read, capped 255)
//   bits 24..31 of them from a 3D image (capped 255)                  bit 32     kill / demote / terminate
//   bit 33      scanned (a valid module)                              bits 40..47 colour output locations 0..7 (etr_vkn_fsout_mask)
//   bit 34      [5.20 V0b] deforming: a Uniform / StorageBuffer / PushConstant access chain whose index comes (through arithmetic, locals,
//               phis) from a vertex attribute (an Input with a Location, not a BuiltIn) - skinning reads its bones so
//   bit 35      [5.20 V0b] the same from gl_VertexIndex: per-vertex data from a buffer (a geometry cache, GPU-skinned positions)
uint64_t etr_vkn_fsprog_scan(const uint32_t *w, size_t n);
static inline uint32_t etr_vkn_fsprog_instr(uint64_t f) { return (uint32_t)(f & 0xffff); }
static inline uint32_t etr_vkn_fsprog_img(uint64_t f) { return (uint32_t)(f >> 16 & 0xff); }
static inline uint32_t etr_vkn_fsprog_img3d(uint64_t f) { return (uint32_t)(f >> 24 & 0xff); }
static inline int etr_vkn_fsprog_kill(uint64_t f) { return (int)(f >> 32 & 1); }
static inline int etr_vkn_fsprog_scanned(uint64_t f) { return (int)(f >> 33 & 1); }
static inline uint32_t etr_vkn_fsprog_outs(uint64_t f) { return (uint32_t)(f >> 40 & 0xff); }
static inline int etr_vkn_fsprog_deform(uint64_t f) { return (int)(f >> 34 & 1); }
static inline int etr_vkn_fsprog_vindex(uint64_t f) { return (int)(f >> 35 & 1); }
// Fable's rule (work/visbuf-study/NOTES.md 2 / 4): 1 = fit for the visibility buffer. why (non-NULL) = the first reason it is not.
int etr_vkn_fsprog_fit(uint64_t vs, uint64_t fs, int has_fs, const char **why);
// [5.20 V0b] the rule with motion vectors: as above, but location 1 is allowed when the vertex stage does not deform (bits 34 and 35 clear;
// then its vertex limit is ETR_FSPROG_VS_MAX_MV); why: "deforming vertex" / "vertex by its index" / the reasons above
int etr_vkn_fsprog_fit_mv(uint64_t vs, uint64_t fs, int has_fs, const char **why);

// ---- the switch ----
void etr_vkn_fsprog_install(void);   // reads DM_VK_NATIVE_FSPROG / DM_VK_NATIVE_PROF once (the draw install); later calls do nothing
int etr_vkn_fsprog_on(void);         // the census runs (the program build scans its modules then)
void etr_vkn_fsprog_test_set(uint32_t period);   // host tests: the period after the install (0 = off), every table cleared
// 1 = some recording is armed now (the draw path notes its pipelines then): one relaxed load
extern _Atomic int etr_vkn_fsprog_live;
// per recorder: 1 = armed (its command buffer gets the spans); written by the recorder's own thread
extern _Atomic uint8_t etr_vkn_fsprog_arm[ETR_FSPROG_CTX];
static inline int etr_vkn_fsprog_armed(int ctx) { return ctx >= 0 && ctx < ETR_FSPROG_CTX && __atomic_load_n((const uint8_t *)&etr_vkn_fsprog_arm[ctx], __ATOMIC_RELAXED); }

// ---- the hooks ----
// The recording of context ctx began in cb on ring slot `slot` (after the profiler's begin: its detailed choice is made), frame = presents
// so far: the slot's last results are read, the recording is armed (or not), its pools reset (outside any pass).
void etr_vkn_fsprog_rec_begin(int ctx, VkCommandBuffer cb, uint32_t slot, uint64_t frame);
// [5.20 V0b] P3 chunk recorder ctx began in cb on its parent's ring slot (hle_etr_vkn_frame.c etr_vkn_rec_chunk_begin): armed when the parent is
void etr_vkn_fsprog_chunk_begin(int ctx, VkCommandBuffer cb, uint32_t slot, int parent);
// [5.20 V0b] the parent's recording goes on in buffer cb (the split's tail; its pass ended - no span open): its spans go there
void etr_vkn_fsprog_rec_switch(int ctx, VkCommandBuffer cb);
// [5.20 V0b] a draw of armed context ctx arrives (draw_body): counted, its size class goes with its coming bind
void etr_vkn_fsprog_draw(int ctx, int count, int indirect);
void etr_vkn_fsprog_more(int ctx, uint32_t n);   // [5.20 V0b] the bound pipeline draws n more draws with one command (a merged run)
// After the recording's pass layer closed (no pass open), before vkEndCommandBuffer: the spans of this recording wait for their results.
void etr_vkn_fsprog_rec_end(int ctx);
// The draw path took pipeline p for a draw of an armed context: the program it draws (once per pipeline; any thread).
void etr_vkn_fsprog_pipe(VkPipeline p, uint64_t vs_key, uint64_t fs_key, uint64_t vs_scan, uint64_t fs_scan, int has_fs);
// Pipeline p is bound in cb for the coming draw of ctx (hle_etr_vkn_state.c: every draw, bound now or before); the pass is open.
void etr_vkn_fsprog_bind(int ctx, VkCommandBuffer cb, VkPipeline p);
void etr_vkn_fsprog_pass_end(int ctx);   // right before vkCmdEndRenderPass of ctx (the visibility layer's pass end hook)
void etr_vkn_fsprog_yield(int ctx);      // the visibility layer begins an occlusion query of its own: the open span ends first
void etr_vkn_fsprog_census(void);        // the 10 s lines (hle_etr_vkn_draw.c's census)

// ---- host tests ----
typedef struct etr_fsprog_row {
    uint64_t vs, fs, vs_scan, fs_scan; int has_fs, fit, fit_mv;
    uint64_t spans, draws, samples, ia_prims, vs_inv, clip_inv, clip_prims, fs_inv;
    uint64_t samples_cls[ETR_FSPROG_CLS_N], draws_cls[ETR_FSPROG_CLS_N];   // [5.20 V0b] by draw size class
} etr_fsprog_row;
// The rows of pass (0 pre-pass, 1 OPAQUE) summed since the last census line / test_set, sorted by samples; returns the rows (<= cap).
uint32_t etr_vkn_fsprog_rows(int pass, etr_fsprog_row *out, uint32_t cap);
enum { ETR_FSPROG_S_ARMED, ETR_FSPROG_S_SPANS, ETR_FSPROG_S_NOROOM, ETR_FSPROG_S_READ, ETR_FSPROG_S_UNREADY, ETR_FSPROG_S_UNKNOWN_PIPE,
       ETR_FSPROG_S_OUTSIDE, ETR_FSPROG_S_OTHER_CB, ETR_FSPROG_S_YIELD, ETR_FSPROG_S_DETAIL_SKIP, ETR_FSPROG_S_NOSTATS,
       ETR_FSPROG_S_CHUNKS, ETR_FSPROG_S_SWITCH, ETR_FSPROG_S_CLS_CUT, ETR_FSPROG_S_N };   // [5.20 V0b] chunk recordings armed, tails, spans cut by size
uint64_t etr_vkn_fsprog_stat(int what);
// [5.20 V0b] pass (0 / 1): the draws of the recordings read since the last census line / test_set - arrived (draw_body) and in spans; frames
void etr_vkn_fsprog_seen(int pass, uint64_t *arrived, uint64_t *in_spans, uint64_t *frames);

#ifdef __cplusplus
}
#endif
