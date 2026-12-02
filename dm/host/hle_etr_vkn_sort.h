// [ETERNAL route B] Packages 3.6 (pre-pass merge) and 3.8 (fewer pipeline changes) - docs/NATIVE_PLAN_2026-11-25.md stage 3 rows 3.6 / 3.8,
// 4.5 "и"; and the census of what a pass draws (the С5 question "why 23.5 ms": draws, indices, kinds, state changes, what could merge).
// hle_etr_vkn_sort.c. The draw path of package 2.3 (hle_etr_vkn_draw.c) hands a draw over as a packet - everything it would bind, by
// value - when the draw's result does not depend on its place among its neighbours; the packets of one pass are replayed sorted by
// pipeline (stable), right before anything else is recorded into the pass (the flush hook of vkn_rpass, a draw that was not taken, a
// visibility entry). Nothing changes outside DM_VK_NATIVE=1.
//
// Which draws may move (etr_vkn_sort_class; the pipeline key's word decoded by vkn_pso_decode):
//   exact (mode 1): depth test and write on, compare LESS / LEQUAL (class "min") or GREATER / GEQUAL ("max"), stencil test off, no colour
//          written, no "в" writer and no fragment-stage storage (a draw's only effect is depth = min / max over its samples: commutative;
//          depth bias and discard are per sample, so they do not care either). One list holds one class (a "min" draw after "max" draws
//          flushes first). The visibility layer must have nothing to do for the draw (no query, no conditional block; hle_etr_vkn_vis.c
//          etr_vkn_vis_draw_plain).
//   mode 3 adds the draws that are exact except where two draws have exactly the same depth at a sample (the first one drawn wins there):
//          "в" writer draws (the flag of a surface hidden behind another may differ; a visible surface keeps its flag), and colour draws
//          with an EQUAL test, no depth write, no blending (shading over the pre-pass depth) - [5.16 30.11] with a stencil test too when it
//          writes on depth pass only (stencil-fail and depth-fail ops KEEP, or a compare ALWAYS for the stencil fail): the phone's OPAQUE.
// Replay (vkn_rpass flush hook / etr_vkn_sort_flush): packets by pipeline (in the order the pipelines first appear), each pipeline's in
// arrival order; binds only what changed (pipeline, dynamic
// state, the heap sets once, the program's set + dynamic offsets, the writer's set, vertex / index buffers). DM_VK_NATIVE_PREMERGE=1: the
// index buffer is bound at offset 0 and each direct draw gets firstIndex = its offset / index size (the same indices: one index bind for a
// run of draws over one buffer instead of one per draw); runs of draws whose state is equal except the index range are counted (what an
// indirect multi-draw would merge - 0 while every draw carries its own dynamic offset of the 16-byte block; package 3.7 changes that).
//
// Switches (read at install): DM_VK_NATIVE_SORT 1 (default at DM_VK_NATIVE=1): exact draws sorted; 2 = journal against the base: the
// packets are replayed in their own order, the sorted order is built next to it and checked (a permutation, one class a list, every
// moved packet of an allowed class), counted; 3 = 1 + the "except exact ties" draws; 0 = off (draws recorded at once, as fast30).
// DM_VK_NATIVE_PREMERGE 1 (default): firstIndex replay; 2 = counted only (offsets bound as the base does); 0 = off.
// DM_VK_NATIVE_PCEN 1: the pass census every 10 s (also on with DM_VK_NATIVE_PROF >= 3); default 0 (diagnostic).
#ifndef DM_HLE_ETR_VKN_SORT_H
#define DM_HLE_ETR_VKN_SORT_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_state.h"

enum { ETR_SORT_NVB = 16, ETR_SORT_NDYN = 48, ETR_SORT_NULL_BINDING = 15, ETR_SORT_PC = 32 };   // ETR_SORT_PC: package 3.7's bytes a draw
enum { ETR_SORT_C_KEEP = 0, ETR_SORT_C_MIN = 1, ETR_SORT_C_MAX = 2, ETR_SORT_C_EQUAL = 3 };
enum { ETR_SORT_K_PLAIN = 0, ETR_SORT_K_WRITER = 1, ETR_SORT_K_OWNFS = 2 };   // the census' draw kinds: no fragment stage / "в" writer / its own

typedef struct etr_vkn_pkt {
    VkPipeline pipe;
    VkPipelineLayout pl, wpl;                       // the program's layout (heaps + its set), the writer variant's (VK_NULL_HANDLE = no writer)
    VkDescriptorSet hs[2];                          // the heap sets (hs[0] NULL: a one-set layout, set 0 = the program's)
    VkDescriptorSet set; uint32_t si, ndyn, dyn[ETR_SORT_NDYN];
    VkDescriptorSet wset; uint32_t wdyn;            // the writer's set at si + 1 and its one dynamic offset
    uint32_t nvb; VkBuffer vb[ETR_SORT_NVB]; VkDeviceSize vbo[ETR_SORT_NVB];
    VkBuffer nullb; VkDeviceSize nullo;             // binding ETR_SORT_NULL_BINDING (zeros)
    VkBuffer ib; VkDeviceSize ibo; uint32_t itype;  // VkIndexType
    uint32_t count; uint8_t indirect, cls, kind, pad; VkBuffer ab; VkDeviceSize abo;
    etr_vkn_dynv dv;
    uint8_t has_pc, pc[ETR_SORT_PC];                // [3.7] the draw's push constants (VS block 8 at 0, FS block 8 at 16), pushed before the draw
    uint32_t seq;                                   // arrival in its list
    // [1.4 27.11] the pipeline's vertex layout (hle_etr_vkn_vb1.h). vb1 0: every stream 0..nvb-1 bound at its exact offset (as before 1.4;
    // a packet made outside the draw path). Else vdecl: the streams the pipeline declares (no other is bound), vfold: those read per vertex
    // with a stride (vst), vvid: the VS reads VertexIndex / BaseVertex (one draw keeps its exact binding; a merged run folds anyway - its VS
    // subtracts the record word)
    uint8_t vb1, vvid; uint16_t vdecl, vfold, vst[ETR_SORT_NVB];
    uint16_t vpool;                                 // [5.15д 1.12] stream s resolved in our pools (a buffer with a device address: it can be pulled)
} etr_vkn_pkt;
// [5.15з 2.12] a packet's copy without its unused entries: dyn past ndyn and the streams past nvb are never read (the draw path leaves them
// stale too); the rest - every field after the streams included - is copied whole
static inline void etr_vkn_pkt_copy(etr_vkn_pkt *d, const etr_vkn_pkt *s) {
    const uint32_t nd = s->ndyn < ETR_SORT_NDYN ? s->ndyn : ETR_SORT_NDYN, nv = s->nvb < ETR_SORT_NVB ? s->nvb : ETR_SORT_NVB;
    memcpy(d, s, offsetof(etr_vkn_pkt, dyn));
    memcpy(d->dyn, s->dyn, sizeof *s->dyn * nd);
    memcpy(&d->wset, &s->wset, offsetof(etr_vkn_pkt, vb) - offsetof(etr_vkn_pkt, wset));
    memcpy(d->vb, s->vb, sizeof *s->vb * nv); memcpy(d->vbo, s->vbo, sizeof *s->vbo * nv);
    memcpy(&d->nullb, &s->nullb, sizeof *s - offsetof(etr_vkn_pkt, nullb));
}

// ---- the draw path (hle_etr_vkn_draw.c) ----
int etr_vkn_sort_mode(void);       // DM_VK_NATIVE_SORT in effect (0 = never hand over a draw)
int etr_vkn_sort_merge(void);      // DM_VK_NATIVE_PREMERGE in effect
int etr_vkn_sort_census_on(void);  // the pass census wants every draw (etr_vkn_sort_note)
// The class of a draw (ETR_SORT_C_*; KEEP = record it now): the normalised pipeline key word (vkn_pso_key.word), its colour targets, a
// "в" writer, a fragment stage of its own that has storage bindings, the mode. Pure.
int etr_vkn_sort_class(uint64_t word, uint32_t nrt, int writer, int fs_storage, int mode);
// Hand over a draw of context ctx recorded into cb inside the open pass: 1 = taken (the caller records nothing), 0 = not (the caller
// flushes and records it). A list of another class or command buffer is replayed first.
int etr_vkn_sort_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p);
// Replay what ctx holds (nothing held: one branch). Called by the vkn_rpass flush hook, by the draw path before a draw it records itself,
// by the visibility entries. After a replay the draw path's and 2.2's bound state of ctx are forgotten (etr_vkn_draw_forget / state_forget).
void etr_vkn_sort_flush(int ctx);
// [3.6б-2] etr_vkn_sort_take + the draw's merge facts (hle_etr_vkn_merge.h; x NULL = as etr_vkn_sort_take): at DM_VK_NATIVE_MERGE=1 the
// sorted replay hands such packets to the merge's runs - the sort makes equal pipelines neighbours, the merge turns them into one command.
struct etr_vkn_mx;
int etr_vkn_sort_take_mx(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const struct etr_vkn_mx *x);
// [3.6б 27.11] etr_vkn_sort_flush also records the merge's held run (hle_etr_vkn_merge.c) - first: a run always came before the list.
// _held: only when the list holds packets (before the merge takes a draw: the packets came before it; the run is recorded first again).
void etr_vkn_sort_flush_held(int ctx);
int etr_vkn_sort_held(int ctx);   // packets held (tests)
// The census of every recorded draw (taken or not): p = what it binds (the draw path fills what it knows), taken = handed over.
void etr_vkn_sort_note(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int taken);

// ---- install / census ----
void etr_vkn_sort_install(void);   // hle_etr_vkn.c, mode 1: the switches, the flush hook
void etr_vkn_sort_census(void);    // every 10 s

// ---- host-test doors ----
// The replay order of n packets (mode 1 / 3: by pipeline in the order of their first packets, stable; else arrival): order[i] = index. Pure.
void etr_vkn_sort_order(const etr_vkn_pkt *p, uint32_t n, int mode, uint32_t *order);
// Mode-2 checks of an order: 0 = a permutation of 0..n-1 with one class; else the first failed rule (1 not a permutation, 2 mixed classes,
// 3 a KEEP packet moved).
int etr_vkn_sort_check(const etr_vkn_pkt *p, uint32_t n, const uint32_t *order);
// Two packets equal but the index range (what an indirect multi-draw could merge; push constants included). Pure.
int etr_vkn_sort_same_but_range(const etr_vkn_pkt *a, const etr_vkn_pkt *b);
uint64_t etr_vkn_sort_stat(const char *name);
void etr_vkn_sort_test_reset(int mode, int merge, int census);
uint64_t etr_vkn_sort_cen(int ctx, const char *name);   // the census counters of a context ("close": end its recording)
#endif
