// [ETERNAL route B] Package 4.6 (docs/NATIVE_PLAN_2026-11-25.md stage 4 row 4.6, block «[4.6 27.11]»): the shadow cache of our path -
// an EXACT reuse of shadow-atlas pages whose draws did not change. hle_etr_vkn_shcache.c; the draw side is in hle_etr_vkn_draw.c (shc_try).
//
// What the engine does itself (С11 frame lists, work/re-native/shaders, ETR-PC-FRAME.md 2.3): it already keeps a static shadow cache with
// its own staleness (r_shadowCacheHalfPrecision 1 on NX, r_shadowParallelSkipDynamicModelsFromSlice 2, r_shadowRestrictGeomCachesToSun 1):
// a page with no dynamic caster is not touched at all; a page with dynamic casters is restored from the cache every frame
// (`rendertexcopy2ddepth` 5e82cd7bcdfa1eee - a full-page fragment-depth copy: the 4-draw pass) and its dynamic casters are drawn on top
// (the 12-draw pass); when a light changes, its static page is drawn again (the 120-draw frames). What is left for us: a page whose restore +
// dynamic draws are the same as last frame (the casters stood still), and the full-atlas load / store of the passes on tile GPUs.
//
// The rule (exact): the draws of CLUSTER_SETUP_SHADOWS into a depth-only single-level atlas are HELD (nothing recorded, no pass begun) while
// only atlas draws, barriers and state follow; the first anything-else (a draw elsewhere, compute, copy, clear, a target change, the end of
// the recording) decides. Per page (the draw's scissor rectangle): kept = the page's draws are the same, in the same order, as in the
// previous recording's sequence of the same number, every one of them could be checked, and nothing but our own emissions of other pages
// wrote the atlas since. A kept page records nothing (its depth stays: the atlas is LOAD / STORE and the pass plan's area leaves it out);
// the other pages' draws are recorded at that point, in their order. Why it is exact: a depth draw with depth write does per sample
// new = op(old, d) with op one of overwrite / min / max / keep (every compare op), so a page's draw list is a lattice polynomial of one
// variable, F(F(x)) = F(x): drawing the same list again over what it left changes nothing. "The same" = a 64-bit content hash of every
// input the GPU reads: the pipeline, the dynamic state, the push constants, the bytes of every uniform / storage block, vertex stream and
// index range (game memory), every sampled image's write counter (vkn_img.wseq) and view; not checkable -> the page is drawn: indirect
// draws (GPU counts), visibility work, a fragment stage with storage, the bindless heaps, the driver's raw address tables, ranges the GPU
// wrote in the last frames (etr_vkn_shc_gpu_wrote: compute storage, fills, copies, fragment storage), ranges over the byte budget.
// Moving held draws past a barrier is exact: between hold and emission only barriers / state go by (nothing reads or writes the atlas or
// the draws' inputs there). Known gap (counted, red line): a GPU writer recorded by another context on another thread AFTER the decision
// (first time in 3 frames) - checked at the next recording, the page is drawn again from then on; =2 measures it.
//
// Switch DM_VK_NATIVE_SHCACHE: 1 (default at DM_VK_NATIVE=1) = keep; 2 = verify: everything is drawn (the picture = 0), the would-be-kept
// page of one decision in DM_VK_NATIVE_SHCACHE_VN (32) is copied before and after its draws and compared byte for byte when the GPU is
// done (red line on a mismatch); 0 = off (byte for byte the path before 4.6). DM_VK_NATIVE_SHCACHE_KB (4096): bytes hashed per recording
// (over it: drawn). The far cascade every other frame (the plan's DOS2 model) is NOT done: on NX the far parallel slices have no dynamic
// models (r_shadowParallelSkipDynamicModelsFromSlice 2), so the engine never redraws them - there is nothing to halve.
#ifndef DM_HLE_ETR_VKN_SHCACHE_H
#define DM_HLE_ETR_VKN_SHCACHE_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_heap.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_sort.h"   // etr_vkn_pkt

enum { ETR_SHC_CTX = 4 };   // CLUSTER_SETUP_SHADOWS
enum { ETR_SHC_OFF = 0, ETR_SHC_ON = 1, ETR_SHC_VERIFY = 2 };
enum { ETR_SHC_NR = 24, ETR_SHC_NT = 8 };   // input ranges / sampled images a draw remembers for the late check
// why a draw cannot be checked (the census names them)
enum { ETR_SHC_B_OK, ETR_SHC_B_INDIRECT, ETR_SHC_B_VIS, ETR_SHC_B_FSSTORE, ETR_SHC_B_GS, ETR_SHC_B_HEAP, ETR_SHC_B_TABLE, ETR_SHC_B_GPUW,
       ETR_SHC_B_BUSY, ETR_SHC_B_BUDGET, ETR_SHC_B_ATLAS, ETR_SHC_B_PIPE, ETR_SHC_B_NORES,
       ETR_SHC_B_COPYSRC,   // [shad 3.12] the engine's page restore (rendertexcopy2ddepth) whose source offset was not found
       ETR_SHC_B_N };
// [Р10 3.12] what a draw reads from a range of game memory (the census names who wrote a "gpu-written" one), and who wrote a range
enum { ETR_SHC_R_OTHER, ETR_SHC_R_UNIFORM, ETR_SHC_R_STORAGE, ETR_SHC_R_VERTEX, ETR_SHC_R_INDEX, ETR_SHC_R_N };
enum { ETR_SHC_W_OTHER, ETR_SHC_W_DISPATCH, ETR_SHC_W_FILL, ETR_SHC_W_COPY, ETR_SHC_W_FSSTORE, ETR_SHC_W_CULL, ETR_SHC_W_N };

int etr_vkn_shc_mode(void);
void etr_vkn_shc_install(void);   // hle_etr_vkn.c at DM_VK_NATIVE=1: the switches, one log line

// ---- the draw path (hle_etr_vkn_draw.c) ----
// The atlas a draw of ctx would go into: ctx is CLUSTER_SETUP_SHADOWS, the current set is depth only (no colour), one level, one layer,
// at least 1024x1024. NULL = not the cache's draw. No side effects.
vkn_img *etr_vkn_shc_atlas(int ctx, etr_vkn_rec *r);
typedef struct etr_vkn_shc_h {
    uint64_t a, b, bytes; uint8_t bad;                      // the hash lanes, game bytes hashed, why not checkable (ETR_SHC_B_*)
    // [Р10 3.12] fin: etr_vkn_shc_h_end done (the ranges checked against the registry FIRST, hashed only when all are clean - no bytes are
    // hashed for a draw that is not checkable anyway); samp / sr: the draw samples the atlas inside sr (a depth copy of a known region);
    // wr: the texels the draw can write (scissor and, for triangles, the viewport + 1; has_wr 0 = the page rectangle); la / lb / lbad: =2
    // only - the lanes with the GPU-written ranges hashed too (their bytes as the CPU sees them now: a frame or two old) - "would the page
    // be kept if GPU-written ranges were trusted"; gw_*: the first GPU-written range (what read it, who wrote it, how big the written range;
    // [shad 3.12] gw_rsize: how big the range the draw reads there)
    uint8_t fin, samp, has_wr, lbad, gw_read, gw_wmask, rk[ETR_SHC_NR];
    VkRect2D sr, wr; uint64_t la, lb, gw_wsize, gw_rsize, vfoot, vfull;
    uint32_t nr, nt; uint64_t lo[ETR_SHC_NR], hi[ETR_SHC_NR]; vkn_img *tex[ETR_SHC_NT]; uint32_t tseq[ETR_SHC_NT];   // the late check's inputs
} etr_vkn_shc_h;
void etr_vkn_shc_h_begin(etr_vkn_shc_h *h);
void etr_vkn_shc_h_u64(etr_vkn_shc_h *h, uint64_t v);
void etr_vkn_shc_h_bytes(etr_vkn_shc_h *h, const void *p, uint64_t n);   // plain bytes (packet state)
void etr_vkn_shc_h_mem(etr_vkn_shc_h *h, const void *p, uint64_t n);     // game memory the GPU reads: its bytes + the GPU-write check
void etr_vkn_shc_h_mem_k(etr_vkn_shc_h *h, const void *p, uint64_t n, int kind);   // [Р10 3.12] the same, kind = ETR_SHC_R_*
void etr_vkn_shc_h_tex(etr_vkn_shc_h *h, vkn_img *im);                    // a sampled image: identity + write counter
void etr_vkn_shc_h_bad(etr_vkn_shc_h *h, int why);
// [Р10 3.12] the draw samples the atlas: sr = the texels it reads (its write rectangle moved by the copy's offset), NULL = not known
// (not checkable: ETR_SHC_B_ATLAS); wr = the texels it can write. h_end: the registry check of every range, then their bytes (once).
// etr_vkn_shc_hold ends h itself when the caller did not. vtx: the bytes of the vertex streams the draw reads (index range) / bound.
void etr_vkn_shc_h_samples(etr_vkn_shc_h *h, const VkRect2D *sr);
void etr_vkn_shc_h_wrect(etr_vkn_shc_h *h, const VkRect2D *wr);
void etr_vkn_shc_h_vtx(etr_vkn_shc_h *h, uint64_t foot, uint64_t full);
void etr_vkn_shc_h_end(etr_vkn_shc_h *h);
int etr_vkn_shc_sample_mode(void);   // DM_VK_NATIVE_SHCACHE_SAMPLE (1: depth copies of the atlas held as page items; 0: written outside)
// Hold a draw of ctx (recorded into cb of r, into atlas, touching rect): 1 = held (the caller records nothing); 0 = record it now (the
// cache flushed what it held first and counts the draw as a write outside it).
int etr_vkn_shc_hold(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, vkn_img *atlas, const etr_vkn_pkt *p, const etr_vkn_shc_h *h, const VkRect2D *rect);
int etr_vkn_shc_held(int ctx);
void etr_vkn_shc_dirty(int ctx, int why);   // ctx is about to write the atlas outside the cache (a draw it cannot hold: why = ETR_SHC_B_*)

// ---- the recorder's events (hle_etr_vkn_pass.c, _frame.c, _vis.c) ----
enum { ETR_SHC_EV_DRAW, ETR_SHC_EV_OUTSIDE, ETR_SHC_EV_BARRIER, ETR_SHC_EV_TARGETS, ETR_SHC_EV_CLEAR, ETR_SHC_EV_CLOSE, ETR_SHC_EV_VIS, ETR_SHC_EV_N };
// Something else is about to be recorded into ctx: what is held is decided and recorded (a barrier keeps it held; a clear also counts
// as a write outside the cache). Cheap when nothing is held.
void etr_vkn_shc_event(int ctx, int ev);
void etr_vkn_shc_targets(int ctx, uint32_t ncolor_bound, const vkn_img *depth);   // before the targets change (same atlas: kept held)
void etr_vkn_shc_clear(int ctx, etr_vkn_rec *r, int depth);   // a clear of the current targets (depth: its depth aspect too): decided; a write
                                                              // outside the cache when it can reach the atlas
// [Р10 2.12] NVN ClearDepthStencil of ctx (the aspects as NVN gave them). The engine clears each shadow page (its scissor) before drawing
// it: every clear was "a write outside the cache", every reference lost (`dirty` = the sequences), kept 0. A depth-only clear of the
// atlas inside it (not the whole atlas) is now HELD as an item of its page: a clear is a constant op, so [clear, draws] is still
// F(F(x)) = F(x) - a page whose clear and draws equal the last recording's is kept (neither recorded). 1 = held (the caller records
// nothing; the decision records it with vkn_rp_clear_ds_rect); 0 = the caller records it (etr_vkn_shc_clear done: decided, counted).
// DM_VK_NATIVE_SHCACHE_CLEAR=0: never held (as before).
int etr_vkn_shc_clear_ds(int ctx, etr_vkn_rec *r, int depth_on, float depth, int stencil_on);
void etr_vkn_shc_rec_begin(int ctx, uint32_t slot);   // a recording of ctx began on ring slot `slot` (the GPU finished its last one)

// ---- GPU writers of game memory (hle_etr_vkn_comp.c storage bindings, _rec_ops.c fills / copies, _draw.c fragment storage) ----
void etr_vkn_shc_gpu_wrote(uint64_t addr, uint64_t n);
void etr_vkn_shc_gpu_wrote_k(uint64_t addr, uint64_t n, int kind);   // [Р10 3.12] kind = ETR_SHC_W_* (the census names the writers)
void etr_vkn_shc_frame_end(uint64_t frame);   // every present (hle_etr_vkn_pass.c etr_vkn_pass_frame_end)
void etr_vkn_shc_census(void);                // every 10 s

// ---- host-test doors ----
uint64_t etr_vkn_shc_stat(const char *name);
void etr_vkn_shc_test_reset(int mode, uint32_t budget_kb);
uint64_t etr_vkn_shc_xxh64(const void *p, uint64_t n, uint64_t seed);   // XXH64 (pure)
#endif
