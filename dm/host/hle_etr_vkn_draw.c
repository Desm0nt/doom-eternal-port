// [ETERNAL route B] Package 2.3 (docs/NATIVE_PLAN_2026-11-25.md 3.3, stage 2 table row 2.3; PC model docs/native/ETR-PC-FRAME.md 6): the
// draws of our own driver, DM_VK_NATIVE=1 only. main = main.raw of update v983040.
//
// Where the draws are caught. The five engine draw wrappers (W_Draw_A 0x328abd4, W_Draw_B 0x328b0d0, W_Draw_C 0x328b4c0, W_DrawInd
// 0x328b898, W_DrawInd2 0x328bb84; the census: 100 % of the draws) and their helpers (W_BindUBOs 0x328ae24, W_BindVB 0x328a46c, W_VB2
// 0x328a014, W_UBOtab 0x328bd4c) stay the engine's own code: every NVN call they make (BindProgram, BindUniformBuffer(s),
// BindVertexBuffers, UpdateUniformBuffer, DrawElements, DrawElementsIndirect) reaches a NATIVE entry of route B (hle_etr_vkn.c: the
// function in the entry's implementation slot, on the host stack) that writes Vulkan at once into the context's open command buffer.
// [2.3 26.11] Why the entries and not C twins of the nine wrappers (the plan's first idea): the wrappers' only GPU effects are these
// calls (ETR-MAP-2 1, 5: verdict table), the twins would be 9 more disassembly copies (W_UBOtab alone makes 45 GetBufferAddress calls)
// that cannot be checked before a phone run, and the price of the entry route is ~5 host-stack calls per draw instead of one. The state
// of a draw still comes from the engine's cache, as the plan says (package 2.2: etr_vkn_state_draw reads the word, the targets and the
// vertex layout from ctx+0x110..), and W_UBOtab's compute slots 1..8 reach package 2.5 by its own BindUniformBuffers (wave-1 tail (a):
// nothing to hand over). Hooking the wrappers stays the stage-3 option behind a DM_VK_NATIVE_COST bit once the per-draw CPU is measured.
//
// One draw (DrawElements / DrawElementsIndirect):
//   1. the program: the graphics program of the context (the last graphics BindProgram or W_VtxLayout's, etr_vkn_state_program) -> our
//      program object, built on a worker when the game set its shaders (below); not built yet -> the draw waits (counted, at most 2 s);
//   2. the bindings of every stage from package 2.5's per-context table (etr_vkn_ops_state: uniform / storage blocks, texture handles),
//      resolved as the translator resolves them (xbg_game.cpp descriptors): blocks by address = pool buffer + offset, DYNAMIC offsets
//      for the blocks the game binds by address (the plan keeps this difference from the PC's per-surface sets), textures by the handles
//      in uniform words (sources 9 / 10) and by BindTexture (7), storage buffers by slot (3) and by uniform words (11, the 2.5 rules),
//      the support block per viewport size (1), c1 (4), the driver block (5); the set is cached per context by content;
//   3. the 16-byte block per draw (UpdateUniformBuffer into vertex block 8): NVN orders it with the GPU, so the bytes go into a ring of
//      the context (a copy of the block with the update applied) and every binding of that address reads the copy (plan 3.3 p.4,
//      stage 2; stage 3 makes it a push constant); [3.7 26.11] DM_VK_NATIVE_PC16=1 (default): the programs' block 8 is rewritten to
//      push constants at load (hle_etr_vkn_pc16.c: row 0 from them, other rows from the block = the game's memory itself), the draw
//      pushes 32 bytes (VS 0..15, FS 16..31) and the update keeps its 16 bytes without a copy - a copy is made only for a reader the
//      rewrite left (lazily, at its draw); every graphics layout carries the same range; =2 draws the ring and compares; 0 = the ring;
//   4. the pass (etr_vkn_rec_inside_pass, package 2.4), the pipeline (etr_vkn_state_draw, package 2.2: key from the engine's cache, our
//      modules and layout), the heap sets once per command buffer, the program set, vertex buffers = pool buffer + offset (binding 15:
//      zeros for the inputs the layout lacks), the index buffer;
//   5. visibility (package 2.6, etr_vkn_vis_draw_begin / _end), vkCmdDrawIndexed(Indirect).
// [хвосты 26.11] Scheme "в" (DM_VK_NATIVE_VIS=2 / 3, plan 4.5): before the pipeline, etr_vkn_vis_writer_get asks whether this draw is a
// counted pre-pass draw; if so and the program has no fragment stage of its own, the draw takes the VARIANT pipeline (key variant 1,
// package 2.2): its own vertex stages + 2.6's flag fragment module, the layout = the program's sets + the writer's set at the next number
// (set 3 with the heaps, 1 without), the writer's set bound there with its one dynamic offset; then etr_vkn_vis_writer_done(r, 1). A
// program with its own fragment stage (alpha test) or a variant that cannot be built: writer_done(r, 0) = "unknown" = visible.
// Byte indices (NVN_INDEX_TYPE_UNSIGNED_BYTE, direct draws): widened to 16 bits on the CPU into the context's ring at record time, as the
// old path does (xbg_game.cpp "idx8"; Vulkan 1.1 has no 8-bit index type, VK_KHR_index_type_uint8 is not everywhere); the restart index
// becomes 0xffff. An indirect draw of byte indices is still dropped (its count is the GPU's; counted).
// The draw-part probes of package 2.8 (vkn_mprof_draw_begin / _mark / _end, 1 of 64 draws at DM_VK_NATIVE_PROF=3) sit in draw(); the
// 16 bytes of UpdateUniformBuffer are timed for the draw that follows (vkn_mprof_pre_*). The pass a draw opens is named by the draw's
// fragment key (etr_vkn_draw_pass_key -> hle_etr_vkn_prof.c).
// Anything that cannot be written (no program, failed program, no pipeline, no pass, an address in no pool, no set) DROPS the draw,
// counted by reason, a red line the first time each reason occurs; never a crash.
//
// Programs (nvnProgramSetShaders, an alongside wrapper; the third one after packages 1.5 / 2.5): a worker reads every stage's bundle
// (<packs>/<key>.xgs), and makes OUR objects: the stage modules with our set layout (the translator's stage bindings are disjoint:
// binding = n * 6 + stage, so all stages share one set) - set 0 / 1 = the texture / sampler heaps (vkn_heap, bound once per command
// buffer: lower set numbers than the per-draw set, so binding the program set never disturbs them), set 2 = the program's bindings;
// the bindless pool arrays (sources 12 / 13) move to the heap sets, binding 0 - and the graphics part of the translator's load chain
// (hle_etr_vkn_spv.cpp etr_vkn_spv_graphics: lone-lane, early tests, quad derivatives, NaN min / max, constant folds), the set layout
// (dynamic uniform / storage buffers up to the device's limits, the per-draw blocks first), the pipeline layout. [хвосты 26.11] The 3D
// pool array (9 fragment shaders) goes to the SAME texture heap binding as the 2D one (set 0, binding 0): element i is pool entry i in both,
// a 3D texture's heap entry holds its 3D view (hle_etr_vkn_tex.c view_of), and Vulkan allows two shader arrays of different image
// dimensions on one SAMPLED_IMAGE binding (aliasing; each access must meet a descriptor of its own dimension - the engine indexes the 3D
// array with 3D ids only). DM_VK_NATIVE_POOL3D=0: those programs fail as before (counted, red).
//
// The other entries this package answers (wave-1 tail (c): package 2.2's setters reach the game through them):
//   SetScissor, SetViewport, SetDepthRange, SetStencilValueMask / Mask / Ref, SetPolygonOffsetClamp, SetLineWidth -> etr_vkn_state_*
//   (dynamic state, emitted at the next draw; the scissor also to the clears, etr_vkn_rec_scissor); SetPrimitiveRestart -> the pipeline
//   key; SetDepthBounds -> nothing (counted: no depth-bounds feature on the stock Adreno / Mali); Bind{Blend,ChannelMask,Color,
//   DepthStencil,Polygon}State and BindVertex{Attrib,Stream}State -> nothing: the pipeline key reads the engine's word and vertex
//   layout from its cache (2.2), every proc-table site of these is followed by RB_GL_State (ETR-MAP-2 3.1).
// A command buffer that is not one of the 13 contexts' (no recorder) goes to today's HLE function, as package 2.1's entries do.
//
// Switches (read once at install): DM_VK_NATIVE_DRAW (1; 0 = this package off: the entries stay on the HLE, nothing is drawn),
// DM_VK_NATIVE_COST (0x3f, hle_etr_vkn_draw.h: the "do not bind again" tricks; 0 = everything bound at every draw), [хвосты 26.11]
// DM_VK_NATIVE_POOL3D (1; 0 = programs with a 3D pool array fail, as at 2.3).
// [3.14 26.11] The draw's CPU cost (plan row 3.14; С5: 7.2 us a draw, of it the program set 3.7 us and the index buffer 1.3 us; the old fast
// path "the same inputs" never hit because the engine binds its blocks again before every draw and every bind moved the table's generation).
// DM_VK_NATIVE_DRAWFAST (1 default; 0 = as before 3.14; 2 = verify):
//   - the program set by CONTENT: per context a memo of each program's last resolved bindings (16 programs a context): every binding's inputs
//     are read cheaply (the bound address and size, the texture handle and sampler from the uniform words, the storage range from the words,
//     the viewport size) and compared with the memo; an equal binding takes the memo's descriptor (the image side effects - stamps, the stale
//     check - and its counters repeated), a changed one is resolved alone; when no descriptor of the set changed (dynamic offsets aside) the
//     memo's set is bound without hashing / looking it up. Validity: buffer bindings hold while the pool map generation (vkn_pool_map_gen) is
//     the memo's, texture bindings while the texture epoch (etr_vkn_tex_epoch: Initialize / Finalize / registration) is, everything while it
//     is the same recording and set generation; ring copies, driver blocks, overlays and placeholders are never reused;
//   - every address lookup of a draw through the context's cache of the last pool runs (etr_vkn_lk, hle_etr_vkn_pool.c): no shared atomics,
//     no snapshot search for an address in a run looked up before; the support block of the viewport size cached per context (no lock);
//   - the per-draw counters per context (one writer; folded into the totals by the census and etr_vkn_draw_stat);
//   - the texture id -> view answers per thread without the record lock (hle_etr_vkn_tex.c), the pools' readers per thread (vkn_pool.c);
//   =2: both ways every draw - the memo's descriptors / set / dynamic offsets against a full resolve (the full one is drawn), every cached
//   lookup against the uncached one; mismatches counted, the first four logged red. =0: memo, lookup cache, per-context support cache, texture
//   view cache and per-thread pool readers off (the counters stay per context).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_pool.h"
#include "../gfx/vkn/vkn_pso.h"
#include "../gfx/vkn/vkn_smod.h"   // [1.3 27.11] the shader-module store: a program's modules as tokens, made again from the pack (weak)
#include "../gfx/vkn/vkn_mprof.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_rec_ops.h"
#include "hle_etr_vkn_state.h"
#include "hle_etr_vkn_draw.h"
#include "hle_etr_vkn_shlib.h"   // [3.2]
#include "hle_etr_vkn_vis.h"
#include "../gfx/vkn/vkn_vis.h"   // [3.6б-2] vkn_vis_pred_buffer (the predicate set of merged conditional draws)
#include "hle_etr_vkn_pool.h"    // [2.13] engine memory for draws (virtual pools, imported physical pools)
#include "hle_etr_vkn_view.h"    // [С4/1 fast28] storage views by the SPIR-V declaration, shapes
#include "hle_etr_vkn_fault.h"   // [С4/1 fast28] crumbs, the zero sink, GPU-written marks
#include "hle_etr_vkn_stack.h"   // [2.13] etr_vkn_caller (the first red line of a drop names the game's call site)
#include "hle_etr_vkn_sort.h"    // [3.6 / 3.8 26.11] the sort of order-free draws, the pass census
#include "hle_etr_vkn_light1.h"  // [4.4 29.11] the light and the fog application in one pass
#include "hle_etr_vkn_ceil.h"    // [5.1 29.11] DM_VK_NATIVE_CEIL: the ceilings of the pre-pass and OPAQUE (diagnostics)
#include "hle_etr_vkn_fsout.h"   // [5.3 30.11] DM_VK_NATIVE_FSOUT: draws writing colour targets the pass lacks (r_deferred on a loaded level)
#include "hle_etr_vkn_gbuf.h"    // [5.3b 30.11] DM_VK_NATIVE_GBUF: the OPAQUE G-buffer census against the tile budget
#include "hle_etr_vkn_pc16.h"    // [3.7] the 16 bytes per draw as push constants (the SPIR-V rewrite)
#include "hle_etr_vkn_tricull.h" // [3.15 26.11] the pre-pass without the culling geometry stage
#include "hle_etr_vkn_gsdead.h"  // [2.5 28.11] the culling GS's compacted index buffer not kept when nobody uses it
#include "hle_etr_vkn_ncull.h"   // [3.15б 27.11] our compute cull for the shading pass (the records the dropped stage wrote)
#include "hle_etr_vkn_prebig.h"   // [2.6 count 27.11] the census of "pre-pass only for big occluders" (DM_VK_NATIVE_PREBIG_COUNT=1)
#include "hle_etr_vkn_warm.h"    // [3.3] the warm-up: a program is ready, the doors its replay builds through (end of this file)
#include "hle_etr_vkn_shcache.h" // [4.6 27.11] the shadow cache (weak: a link without it never holds a draw)
#include "hle_etr_vkn_post.h"    // [4.3 28.11] the reduction chains as compute (weak: a link without it draws every pass)
#include "hle_etr_vkn_taalite.h" // [5.7 2.12] DM_VK_NATIVE_TAALITE: our fragment stages of the TAA resolve and the last pass (weak: a link without it keeps the translated ones)
#include "hle_etr_vkn_merge.h"   // [3.6б 27.11] runs merged into indirect multi-draws (weak: a link without it never holds a draw)
#include "hle_etr_vkn_vb1.h"     // [1.4 27.11] a vertex stream bound once per buffer, vertexOffset for the draw
#include "hle_etr_vkn_vslite.h"  // [5.4б 30.11] light vertex modules (weak: a link without it keeps every module whole)
#pragma weak etr_vkn_vslite_mode
#pragma weak etr_vkn_vslite_rewrite
#pragma weak etr_vkn_vslite_fs_inputs
#pragma weak etr_vkn_vslite_same_position
#pragma weak etr_vkn_vslite_note_prog
#pragma weak etr_vkn_vslite_note_draw
#pragma weak etr_vkn_vslite_note_reuse
#pragma weak etr_vkn_vslite_reuse_every
#pragma weak etr_vkn_vslite_census
#include "hle_etr_vkn_pre2.h"    // [5.4 30.11] the shading draws of surfaces hidden for a while held and recorded as series (weak: a link without it holds nothing)
#pragma weak etr_vkn_pre2_mode
#pragma weak etr_vkn_pre2_sig
#pragma weak etr_vkn_pre2_want
#pragma weak etr_vkn_pre2_held
#pragma weak etr_vkn_pre2_note
#pragma weak etr_vkn_pre2_take
#pragma weak etr_vkn_pre2_flush
#pragma weak etr_vkn_pre2_min_mode
#pragma weak etr_vkn_pre2_held_class
#pragma weak etr_vkn_pre2_take_min
#pragma weak etr_vkn_pre2_note_min
int etr_vkn_hiz_run(int ctx, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n) __attribute__((weak));   // [5.4г 1.12] hle_etr_vkn_hiz.c
static int pre2_on(void) { return etr_vkn_pre2_mode && etr_vkn_pre2_mode() && etr_vkn_merge_dev_ok(); }   // [5.4 30.11] (the series are multi-draws)
static int pre2min_on(void) { return etr_vkn_pre2_min_mode && etr_vkn_pre2_min_mode() && etr_vkn_merge_dev_ok(); }   // [5.4в 1.12] DM_VK_NATIVE_PRE2_MIN
#include "hle_etr_vkn_rec1.h"    // [5.15 30.11] own-loop draws through the merged pipeline with their record (weak: a link without it draws the old path)
#include "hle_etr_vkn_fsprog.h"  // [5.20 V0 1.12] DM_VK_NATIVE_FSPROG: the census by program (the pipelines of armed recordings, the SPIR-V facts)
#include "hle_etr_vkn_visbuf.h"  // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: the id target of the pre-pass
#include "hle_etr_vkn_vbr.h"     // [5.20 V1 2.12] DM_VK_NATIVE_VISBUF=1 / 2: the resolve (weak: a link without it covers nothing)
#pragma weak etr_vkn_vbr_install
#pragma weak etr_vkn_vbr_mode
#pragma weak etr_vkn_vbr_program
#pragma weak etr_vkn_vbr_take
#pragma weak etr_vkn_vbr_census
#pragma weak etr_vkn_rec1_mode
#pragma weak etr_vkn_rec1_install
#pragma weak etr_vkn_rec1_census
#pragma weak etr_vkn_rec1_note
#pragma weak etr_vkn_rec1_note_old
#pragma weak etr_vkn_rec1_note_bind
#pragma weak etr_vkn_rec1_note_bad
#pragma weak etr_vkn_rec1_keep
#pragma weak etr_vkn_rec1_check
#pragma weak etr_vkn_rec1_keep2
#pragma weak etr_vkn_rec1_base
#pragma weak etr_vkn_rec1_back
#pragma weak etr_vkn_rec1_win
#pragma weak etr_vkn_rec1_ask
#pragma weak etr_vkn_rec1_note_q
#pragma weak etr_vkn_rec1_note_set
#pragma weak etr_vkn_runs_mode
#pragma weak etr_vkn_runs_note
#pragma weak etr_vkn_runs_note_end
#pragma weak etr_vkn_runs_census
int etr_vkn_sort_hooked(void) __attribute__((weak));   // hle_etr_vkn_sort.c: its flush hook (the pass end / a clear) closes the series
// [5.16 30.11] DM_VK_NATIVE_RUNS in effect: only with the sort's flush hook in the pass layer (a series must be drawn before the pass ends)
static int runs_mode(void) { return etr_vkn_runs_mode && etr_vkn_runs_note && etr_vkn_runs_note_end && etr_vkn_sort_hooked && etr_vkn_sort_hooked() ? etr_vkn_runs_mode() : 0; }
static int rec1_mode(void) { return etr_vkn_rec1_mode && etr_vkn_rec1_keep && etr_vkn_rec1_keep2 && etr_vkn_rec1_base && etr_vkn_rec1_mode() ? etr_vkn_rec1_mode() : 0; }
static int rec1_on(void) { return rec1_mode() && etr_vkn_merge_dev_ok(); }
static int r1_ask(void) { return etr_vkn_rec1_ask ? etr_vkn_rec1_ask() : 1; }   // [5.15в 30.11] DM_VK_NATIVE_REC1_ASK
// [5.15в 30.11] DM_VK_NATIVE_REC1_BDA: the merged modules read the delta blocks through their device addresses (hle_etr_vkn_rec1.h) -
// with the switch, route B's bufferDeviceAddress (android/vulkan_present.cpp dm_vk_bda_vkn: the pools' buffers carry SHADER_DEVICE_ADDRESS)
// and vkGetBufferDeviceAddress. Decided once (the programs built before and after must agree).
extern int dm_vk_bda_vkn __attribute__((weak));
#pragma weak etr_vkn_rec1_bda
#pragma weak etr_vkn_rec1_chunk_grow
#pragma weak etr_vkn_rec1_s0
static PFN_vkGetBufferDeviceAddress g_r1_gbda; static int g_r1_bda = -1;
static int r1_bda(void) {
    int v = __atomic_load_n(&g_r1_bda, __ATOMIC_ACQUIRE);
    if (v >= 0) return v;
    const vkn_dev *d = vkn_device();
    if (!d) return 0;   // (not yet: asked again)
    PFN_vkGetBufferDeviceAddress f = NULL;
    if (etr_vkn_rec1_bda && etr_vkn_rec1_bda() && &dm_vk_bda_vkn && dm_vk_bda_vkn > 0) {
        f = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddress");
        if (!f) f = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddressKHR");
    }
    g_r1_gbda = f; v = f ? 1 : 0;
    __atomic_store_n(&g_r1_bda, v, __ATOMIC_RELEASE);
    return v;
}
// a buffer's device address (pool buffers: a few, long-lived - a small cache a thread, valid for one pool map generation); 0 = none
typedef struct { VkBuffer b; uint64_t a, gen; } r1_bda_ent;   // [5.15е 1.12] the cache lives in the context (dctx), not in a thread-local
static uint64_t r1_dev_of(r1_bda_ent *cache, VkBuffer b) {
    if (!b || !g_r1_gbda) return 0;
    const uint32_t h = (uint32_t)(((uint64_t)(uintptr_t)b >> 4) * 0x9e3779b97f4a7c15ull >> 59);
    const uint64_t gen = vkn_pool_map_gen();
    if (cache[h].b == b && cache[h].gen == gen) return cache[h].a;
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    const VkBufferDeviceAddressInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b};
    const uint64_t a = (uint64_t)g_r1_gbda(d->dev, &bi);
    cache[h].b = b; cache[h].a = a; cache[h].gen = gen;
    return a;
}
static int mrg_want(void) { return etr_vkn_merge_mode() || pre2_on() || rec1_on(); }   // [5.15] the merged modules / the window's room are needed
#include "hle_etr_vkn_vtx.h"     // [5.15д 1.12] vertex pulling in the merged VS (weak: a link without it never pulls)
#pragma weak etr_vkn_vtx_mode
#pragma weak etr_vkn_vtx_pass
#pragma weak etr_vkn_vtx_install
#pragma weak etr_vkn_vtx_layout
#pragma weak etr_vkn_vtx_words
#pragma weak etr_vkn_vtx_slot_addr
#pragma weak etr_vkn_vtx_check_fmt
#pragma weak etr_vkn_vtx_note_prog
#pragma weak etr_vkn_vtx_note_draw
#pragma weak etr_vkn_vtx_note_check
#pragma weak etr_vkn_vtx_census
// DM_VK_NATIVE_REC1_VTX in effect (0: the module is not linked)
static int vtx_mode(void) { return etr_vkn_vtx_mode && etr_vkn_vtx_layout && etr_vkn_vtx_words && etr_vkn_vtx_slot_addr ? etr_vkn_vtx_mode() : 0; }
#pragma weak etr_vkn_shc_mode
#pragma weak etr_vkn_shc_atlas
#pragma weak etr_vkn_shc_hold
#pragma weak etr_vkn_shc_dirty
#pragma weak etr_vkn_shc_gpu_wrote
#pragma weak etr_vkn_shc_h_begin
#pragma weak etr_vkn_shc_h_u64
#pragma weak etr_vkn_shc_h_bytes
#pragma weak etr_vkn_shc_h_mem
#pragma weak etr_vkn_shc_h_tex
#pragma weak etr_vkn_shc_h_bad
#pragma weak etr_vkn_shc_h_mem_k     // [Р10 3.12]
#pragma weak etr_vkn_shc_h_end
#pragma weak etr_vkn_shc_h_samples
#pragma weak etr_vkn_shc_h_wrect
#pragma weak etr_vkn_shc_h_vtx
#pragma weak etr_vkn_shc_gpu_wrote_k
#pragma weak etr_vkn_shc_sample_mode
int etr_vkn_vis_writer_would(etr_vkn_rec *r) __attribute__((weak));   // [4.6] hle_etr_vkn_vis.c
int etr_vkn_lpre_po_on(void) __attribute__((weak));        // [5.14 30.11] hle_etr_vkn_loop_pre.c: a checked loop call draws on this thread
void etr_vkn_lpre_po_class(int cls) __attribute__((weak)); //   (each draw's etr_vkn_sort_class)
#include "hle_etr_vkn_ghost.h"   // [fast33] the ghost's storage watch (weak)
#include "hle_etr_vkn_rtdump.h"  // [ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT (weak: a link without it dumps nothing)
#include "hle_etr_vkn_fxpass.h"  // [5.8 2.12] DM_VK_NATIVE_FXPASS: the census of the draws that end a pass (weak)
#pragma weak etr_vkn_fx_key
#pragma weak etr_vkn_rtdump_on
#pragma weak etr_vkn_rtdump_draw_want
#pragma weak etr_vkn_rtdump_listed
#pragma weak etr_vkn_rtdump_draw_line
#pragma weak etr_vkn_rtdump_snapshot
int etr_vkn_ghost_mem(int ev, int ctx, uint64_t addr, uint64_t n) __attribute__((weak));
int etr_vkn_ghost_img(vkn_img *im, int ctx, int kind) __attribute__((weak));
void etr_vkn_ghost_install(int want) __attribute__((weak));
void etr_vkn_ghost_watch_id(uint32_t id, const char *why) __attribute__((weak));

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
int xbg_shader_control_key(const void *control_0x880, char out_hex17[17]);   // gfx/vulkan/engine/xbg_shader_key.c (pure)
const char *dm_vk_shader_directory(void) __attribute__((weak));               // android/vulkan_present.cpp
size_t etr_vkn_spv_graphics(const uint32_t *w, size_t n, uint32_t stage, uint32_t *applied, uint32_t **out) __attribute__((weak));   // hle_etr_vkn_spv.cpp
size_t etr_vkn_spv_graphics_key(const uint32_t *w, size_t n, uint32_t stage, uint64_t key, uint32_t spv_bytes, uint32_t *applied, uint32_t **out) __attribute__((weak));   // [4.8] + the key, bundle size
int etr_vkn_spv_mp_report(char *b, size_t n) __attribute__((weak));   // [4.8]
int etr_vkn_spv_report(char *b, size_t n) __attribute__((weak));
VkImageView etr_vkn_comp_placeholder(void);   // hle_etr_vkn_comp.c: the 1x1 image (GENERAL) for bindings without a resource
// [С4/1 fast28] hle_etr_vkn_view.c / _fault.c (weak: a link without them keeps the fast28 behaviour)
int etr_vkn_view_bind(uint32_t id, const etr_vkn_need *n, VkImageView *v, VkImageUsageFlags *u, uint64_t *gen, vkn_img **img, int *is_null) __attribute__((weak));
VkImageView etr_vkn_view_null(const etr_vkn_need *n) __attribute__((weak));
int etr_vkn_view_spv_formats(const uint32_t *w, size_t n, uint32_t *bind, uint8_t *fmt, int cap) __attribute__((weak));
int etr_vkn_view_level(void) __attribute__((weak));
void etr_vkn_need_of(uint32_t flags, int storage, uint32_t declared, etr_vkn_need *n) __attribute__((weak));
int etr_vkn_zero_sink(void) __attribute__((weak));
void etr_vkn_fault_note(int what, uint64_t n) __attribute__((weak));
void etr_vkn_fault_mark_written(vkn_img *im) __attribute__((weak));
int etr_vkn_stale_sampled(const vkn_img *im, uint32_t id, int ctx, int compute) __attribute__((weak));   // [pic29] hle_etr_vkn_stale.c
void etr_vkn_stale_draw_key(uint64_t key) __attribute__((weak));   // [С4/1 fast30]
// [5.15е] int t_draw_ctx = -1; -> t_D (dtls)   // [pic29] the context whose draw resolve() runs
void etr_vkn_fault_draw(int ctx, uint64_t rid, uint64_t key, int indirect, uint32_t count) __attribute__((weak));
// ---- package 2.6's interface (dm/host/hle_etr_vkn_vis.h; work/wave2-brief.md). Weak no-ops for a link without it. ----
__attribute__((weak)) int etr_vkn_vis_draw_begin(etr_vkn_rec *r) { (void)r; return 0; }
__attribute__((weak)) void etr_vkn_vis_draw_end(etr_vkn_rec *r) { (void)r; }
__attribute__((weak)) int etr_vkn_vis_writer_get(etr_vkn_rec *r, uint32_t set_index, etr_vkn_vis_writer *w) { (void)r; (void)set_index; (void)w; return 0; }
__attribute__((weak)) void etr_vkn_vis_writer_done(etr_vkn_rec *r, int written) { (void)r; (void)written; }
__attribute__((weak)) void etr_vkn_vis_draw_size(etr_vkn_rec *r, int count, int indirect) { (void)r; (void)count; (void)indirect; }   // [3.5 26.11]
__attribute__((weak)) int etr_vkn_vis_draw_plain(etr_vkn_rec *r) { (void)r; return 1; }   // [3.8 26.11] (no visibility layer: nothing recorded)
// [3.6 / 3.8 26.11] hle_etr_vkn_sort.c (weak no-ops for a link without it: nothing is ever taken)
__attribute__((weak)) int etr_vkn_sort_mode(void) { return 0; }
__attribute__((weak)) int etr_vkn_sort_census_on(void) { return 0; }
__attribute__((weak)) int etr_vkn_sort_class(uint64_t w, uint32_t nrt, int wr, int fs, int m) { (void)w; (void)nrt; (void)wr; (void)fs; (void)m; return 0; }
__attribute__((weak)) int etr_vkn_sort_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p) { (void)ctx; (void)cb; (void)p; return 0; }
__attribute__((weak)) void etr_vkn_sort_flush(int ctx) { (void)ctx; }
__attribute__((weak)) void etr_vkn_sort_note(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int taken) { (void)ctx; (void)cb; (void)p; (void)taken; }
__attribute__((weak)) void etr_vkn_sort_flush_held(int ctx) { (void)ctx; }
__attribute__((weak)) int etr_vkn_sort_held(int ctx) { (void)ctx; return 0; }   // [5.16 30.11]
// [4.4 29.11] hle_etr_vkn_light1.c (weak no-ops for a link without it: nothing is ever taken)
__attribute__((weak)) int etr_vkn_light1_mode(void) { return 0; }
__attribute__((weak)) int etr_vkn_light1_pre(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, const etr_vkn_l1_draw *d) { (void)ctx; (void)r; (void)cb; (void)d; return 0; }
__attribute__((weak)) int etr_vkn_light1_take(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, const etr_vkn_pkt *q, const vkn_pso_key *pk, const etr_vkn_state_bind *b, const vkn_rp_info *pi) {
    (void)ctx; (void)r; (void)cb; (void)q; (void)pk; (void)b; (void)pi; return 0;
}
__attribute__((weak)) void etr_vkn_light1_flush(int ctx) { (void)ctx; }
__attribute__((weak)) int etr_vkn_merge_mode(void) { return 0; }   // [3.6б 27.11] hle_etr_vkn_merge.c / hle_etr_vkn_mrg_spv.c
__attribute__((weak)) int etr_vkn_merge_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x) { (void)ctx; (void)cb; (void)p; (void)x; return 0; }
__attribute__((weak)) VkPipeline etr_vkn_merge_pipeline(const vkn_pso_key *b, const vkn_pso_src *s) { (void)b; (void)s; return VK_NULL_HANDLE; }
__attribute__((weak)) VkShaderModule etr_vkn_merge_flag_module(int k, uint32_t s, uint32_t l) { (void)k; (void)s; (void)l; return VK_NULL_HANDLE; }
__attribute__((weak)) uint32_t etr_vkn_merge_max_locs(void) { return 16; }
__attribute__((weak)) void etr_vkn_merge_note_prog(int why) { (void)why; }
__attribute__((weak)) void etr_vkn_merge_note_skip(int ctx, int why) { (void)ctx; (void)why; }   // [3.6б-2]
int etr_vkn_vis_ctx_cond(int ctx, int *slot) __attribute__((weak));   // [3.6б-2] hle_etr_vkn_vis.c: the condition in force on the context
__attribute__((weak)) int etr_vkn_vis_draw_cond(etr_vkn_rec *r, uint32_t *cw) { (void)r; (void)cw; return 0; }   // [3.6б-2] (no visibility layer: never)
__attribute__((weak)) void etr_vkn_vis_draw_cond_taken(etr_vkn_rec *r) { (void)r; }
// [2.2 27.11] the counter (hle_etr_vkn_vis.h; no visibility layer: never)
__attribute__((weak)) int etr_vkn_vis_draw_fold(etr_vkn_rec *r, uint32_t *cw) { (void)r; (void)cw; return 0; }
__attribute__((weak)) void etr_vkn_vis_draw_fold_taken(etr_vkn_rec *r) { (void)r; }
__attribute__((weak)) int etr_vkn_vis_fold_take(int ctx, uint32_t n, VkBuffer *b, VkDeviceSize *o, uint32_t **w, uint32_t *f) { (void)ctx; (void)n; (void)b; (void)o; (void)w; (void)f; return -1; }
__attribute__((weak)) void etr_vkn_vis_fold_cond(int ctx, uint32_t rec, uint32_t cw, uint64_t src) { (void)ctx; (void)rec; (void)cw; (void)src; }
__attribute__((weak)) uint64_t etr_vkn_vis_fold_src(VkBuffer b, VkDeviceSize off) { (void)b; (void)off; return 0; }
__attribute__((weak)) int etr_vkn_vis_fold_run(int ctx, VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n) { (void)ctx; (void)cb; (void)b; (void)o; (void)n; return -1; }   // [5.4б]
__attribute__((weak)) int etr_vkn_vis_fold_mode(int ctx) { (void)ctx; return 0; }
__attribute__((weak)) int etr_vkn_vis_fold_armed(int ctx) { (void)ctx; return 0; }
__attribute__((weak)) void etr_vkn_vis_fold_note(int kind, uint32_t n) { (void)kind; (void)n; }
__attribute__((weak)) int etr_vkn_merge_tex_on(void) { return 0; }
int etr_vkn_sort_take_mx(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const struct etr_vkn_mx *x) __attribute__((weak));   // [3.6б-2] hle_etr_vkn_sort.c
__attribute__((weak)) int etr_vkn_merge_cond_on(void) { return 0; }
__attribute__((weak)) void etr_vkn_merge_note_feat(int ntex, int cond, int fell) { (void)ntex; (void)cond; (void)fell; }
int etr_vkn_merge_plan_prog2(const etr_vkn_mdyn *d, uint32_t nd, uint16_t vs_inputs, const etr_mrg_scan_t *vs, const etr_mrg_scan_t *fs, uint32_t max_locs,
                             const etr_vkn_mplan_in *in, etr_vkn_mprog *mp, etr_mrg_plan *pvs, etr_mrg_plan *pfs) __attribute__((weak));
__attribute__((weak)) void etr_vkn_merge_set_foot(etr_vkn_mprog *mp, const etr_mrg_plan *pv, const etr_mrg_res *rv, const etr_mrg_plan *pf, const etr_mrg_res *rf) { (void)mp; (void)pv; (void)rv; (void)pf; (void)rf; }
int etr_vkn_merge_plan_prog(const etr_vkn_mdyn *d, uint32_t nd, uint16_t vs_inputs, const etr_mrg_scan_t *vs, const etr_mrg_scan_t *fs, uint32_t max_locs,
                            etr_vkn_mprog *mp, etr_mrg_plan *pvs, etr_mrg_plan *pfs) __attribute__((weak));
int etr_vkn_mrg_scan(const uint32_t *w, size_t n, etr_mrg_scan_t *s) __attribute__((weak));
int etr_vkn_mrg_rewrite(uint32_t **w, size_t *n, const etr_mrg_plan *p, etr_mrg_res *res) __attribute__((weak));
// [3.15 26.11] hle_etr_vkn_tricull.c (weak: a link without it keeps every stage, as fast32)
__attribute__((weak)) int etr_vkn_tricull_program(const uint32_t *const words[5], const size_t nw[5], uint64_t gs_key) { (void)words; (void)nw; (void)gs_key; return 0; }
__attribute__((weak)) int etr_vkn_tricull_use_gs(int ctx, uint64_t serial) { (void)ctx; (void)serial; return 0; }
__attribute__((weak)) void etr_vkn_tricull_note_draw(int ctx, int dropped, uint32_t count, int indirect) { (void)ctx; (void)dropped; (void)count; (void)indirect; }
__attribute__((weak)) void etr_vkn_tricull_census(void) {}
__attribute__((weak)) int etr_vkn_tricull_mode(void) { return 0; }
__attribute__((weak)) void etr_vkn_tricull_note_bindings(int n) { (void)n; }
// [2.5 28.11] hle_etr_vkn_gsdead.c (weak: a link without it - and every host test - never shrinks the buffer, nothing to sink)
__attribute__((weak)) int etr_vkn_gsdead_applied(void) { return 0; }
__attribute__((weak)) int etr_vkn_gsdead_sink(const uint32_t *w, size_t n, uint32_t binding, uint32_t **out, size_t *on, const char **why) { (void)w; (void)n; (void)binding; *out = NULL; *on = 0; if (why) *why = "no gsdead"; return -1; }
__attribute__((weak)) void etr_vkn_gsdead_note_kept(int rc) { (void)rc; }
// [3.15б 27.11] hle_etr_vkn_ncull.c (weak: a link without it notes nothing; the stage then stays - tricull asks the writer)
__attribute__((weak)) void etr_vkn_ncull_note(int ctx, VkCommandBuffer cb, uint64_t serial, const etr_vkn_ncull_in *in) { (void)ctx; (void)cb; (void)serial; (void)in; }
__attribute__((weak)) int etr_vkn_ncull_pending(int ctx) { (void)ctx; return 0; }
__attribute__((weak)) int etr_vkn_ncull_small(int ctx, uint32_t count) { (void)ctx; (void)count; return 0; }   // [cullperf 29.11]
__attribute__((weak)) void etr_vkn_ncull_flush(int ctx, VkCommandBuffer cb, int why) { (void)ctx; (void)cb; (void)why; }
__attribute__((weak)) void etr_vkn_ncull_census(void) {}
__attribute__((weak)) int etr_vkn_ncull_draw_ib(uint64_t ib, uint64_t ind, VkBuffer *buf, uint64_t *off) { (void)ib; (void)ind; (void)buf; (void)off; return 0; }   // [3.15б fix]
__attribute__((weak)) void etr_vkn_ncull_ind_read(uint64_t ib, uint32_t isz, uint64_t ind) { (void)ib; (void)isz; (void)ind; }
__attribute__((weak)) void etr_vkn_ncull_shade_probe(int ctx, VkCommandBuffer cb, uint64_t serial, uint64_t ind, uint64_t ib, VkBuffer ibuf, uint64_t ioff) { (void)ctx; (void)cb; (void)serial; (void)ind; (void)ib; (void)ibuf; (void)ioff; }   // [cull6 28.11]   // [cull3 28.11] the record ledger
__attribute__((weak)) void etr_vkn_ncull_gs_fed(const etr_vkn_ncull_in *in) { (void)in; }
__attribute__((weak)) int etr_vkn_ncull_vs_kind(uint64_t vs_key) { (void)vs_key; return 0; }
__attribute__((weak)) int etr_vkn_ncull_noting(void) { return 0; }   // [5.15ж 1.12] 1 = etr_vkn_ncull_note / _gs_fed take packets (else nc_fill is skipped)
__attribute__((weak)) int etr_vkn_ncull_vs_rows(int kind, const uint16_t (**rows)[2]) { (void)kind; if (rows) *rows = NULL; return 0; }
__attribute__((weak)) int etr_vkn_ncull_word_slot(const uint32_t *slots, int n) { for (int i = 0; i < n; i++) if (!slots[i]) return 0; return 1; }
// [2.6 count 27.11] hle_etr_vkn_prebig.c (weak: a link without it counts nothing)
__attribute__((weak)) void etr_vkn_prebig_install(void) {}
__attribute__((weak)) int etr_vkn_prebig_on(void) { return 0; }
__attribute__((weak)) int etr_vkn_prebig_role(int ctx) { (void)ctx; return 0; }
__attribute__((weak)) int etr_vkn_prebig_sample(int ctx) { (void)ctx; return 0; }
__attribute__((weak)) void etr_vkn_prebig_note(const etr_vkn_prebig_draw *d, const etr_vkn_ncull_in *in) { (void)d; (void)in; }
__attribute__((weak)) void etr_vkn_prebig_census(void) {}

enum { CTX_N = ETR_CTX_REC, CTX_GLOBALS = 0x788ab20, C_NSTREAM = 0x378 };   // [P3] CTX_N: the 13 + the chunk recorders (hle_etr_vkn_ctx.h)
enum { S_SUPPORT = 1, S_UNIFORM = 2, S_STORAGE = 3, S_C1 = 4, S_DRIVER0 = 5, S_DRIVER2 = 6, S_TEXTURE = 7, S_IMAGE = 8, S_TEX_UBO = 9, S_IMG_UBO = 10,
       S_SSBO_UBO = 11, S_TEX_POOL = 12, S_SAMP_POOL = 13, S_IMG_POOL = 14 };
static const uint8_t k_ns[5] = {0, 3, 4, 2, 1};   // translator stage (VS, TCS, TES, GS, FS) -> NVN stage (xbg_game.cpp nvn_stage)
static const VkShaderStageFlagBits k_vkst[5] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                                                VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
typedef struct { uint32_t binding, type, count, bytes, source, slot, sampler_slot, flags; } xbind;   // xbg_game.h xbg_shader_binding
typedef struct { uint32_t magic, version, stage, binding_count, input_count, c1_bytes, spirv_bytes, reserved; } xhdr;   // xbg_shader_header

static int g_on, g_cost = 0x3f, g_pool3d = 1, g_poolfit = 1;   // [2.13] g_poolfit: DM_VK_NATIVE_POOLFIT
static int g_fast = 1;   // [3.14] DM_VK_NATIVE_DRAWFAST
// [5.12 30.11] DM_VK_NATIVE_IB1: 1 (default) a direct draw binds its index buffer from offset 0 and draws with firstIndex = its offset / the
// index size (the binds go once a buffer, not once a draw: the engine moves the offset at 91 % of the draws, the buffer at 3..27 %; the VIS_FOLD
// record carries the same firstIndex); an offset that is not a multiple of the index size, and the indirect draws (the engine's record holds
// a firstIndex relative to its own offset), bind as before. 2 = verify: drawn as 0, the binds =1 would make counted against a shadow of its
// bound state, every direct draw's first index checked (offset = firstIndex x size). 0 = the buffer bound at the draw's offset (as before).
static int g_ib1 = 1;
int etr_vkn_drawfast(void) { return g_fast; }
int etr_vkn_draw_ib1(void);
int etr_vkn_draw_ib1(void) { return g_ib1; }   // [5.12 30.11] (defined below)
uint64_t etr_vkn_tex_epoch(void) __attribute__((weak));                                      // [3.14] hle_etr_vkn_tex.c
uint64_t etr_vkn_tex_id_gen(uint32_t id) __attribute__((weak)); uint64_t etr_vkn_tex_rec_gen(void) __attribute__((weak));   // [3.14б]
// [3.14б 27.11] DM_VK_NATIVE_MEMO_TEXID (1): a memo's texture binding holds while ITS id's registration and the texture records stay (С11: the
// whole epoch moved with every registration of any id - ~65 a frame - and every draw resolved its textures again); 0 = the epoch (3.14)
static int g_memo_texid = 1;
void etr_vkn_tex_idc_on(int on) __attribute__((weak));
void etr_vkn_tex_idc_stats(uint64_t *hit, uint64_t *miss, uint64_t *lock_waits) __attribute__((weak));
static int g_pc16 = 1, g_pc_ok = 1;   // [3.7] DM_VK_NATIVE_PC16 (1 push constants, 2 verify, 0 ring); g_pc_ok: maxPushConstantsSize >= 32
static const uint8_t *g_base;
int etr_vkn_draw_cost(void) { return g_cost; }

// ---------------------------------------------------------------- counters
enum { DR_NOREC, DR_NOPROG, DR_PENDING, DR_FAILED, DR_COUNT, DR_ITYPE, DR_INDEX, DR_INDIRECT, DR_SET, DR_PASS, DR_PIPE, DR_VIS, DR_N };
static const char *const k_dr[DR_N] = {"no recorder", "no program", "program pending", "program failed", "empty", "byte indices", "index buffer in no pool",
                                       "indirect buffer in no pool", "descriptor set", "no pass", "no pipeline", "not visible"};
static _Atomic uint64_t c_draw, c_draw_ind, c_drop[DR_N], c_drop_told[DR_N], c_vb, c_vb_fail, c_ubu, c_ubu_big, c_ubu_fail, c_ubu_ovl_full, c_ovl_hits,
    c_set_new, c_set_hit, c_set_gen, c_set_bind, c_set_fast, c_heap_bind, c_vb_bind, c_vb_zero, c_ib_bind, c_ph_tex, c_ph_samp, c_zero_ubo, c_zero_ssbo, c_unaligned,
    c_ssbo_how[4], c_drv0, c_ubo_cut, c_wait, c_wait_ns, c_restart_index, c_depth_bounds, c_state_obj, c_vtx_state, c_dyn_calls, c_vp_default, c_sc_clamped,
    c_ring_chunks, c_ring_fail, c_old_calls;
static _Atomic uint64_t c_idx8, c_idx8_n, c_w_var, c_w_own, c_w_fail, c_pool3d;   // [хвосты 26.11]
static _Atomic uint64_t c_w_sbind, c_w_skept, c_w_pc;   // [5.13 30.11] the writer's set bound / kept bound, writer draws whose stamp went by push constants
static _Atomic uint64_t c_progs, c_queued, c_qlost, c_ready, c_notgfx, c_gfailed, c_gwhy[16], c_spv_rw, c_build_ns, c_pm_full;
static _Atomic uint64_t c_fit, c_fit_progs, c_parked, c_unparked;
static _Atomic uint64_t c_rec_reuse;   // [С4/1 26.11] a new recording on the command buffer of the state's recording (reset by the serial)
// [3.7] programs: stages rewritten (VS / FS; block kept for dynamic rows), chains moved, selects, refusals by reason, stages that would be
// rewritten (=2), no device room; draws: by push constant / with a ring reader of block 8, pushes; updates kept without a copy (+ the
// bytes today's ring would have copied), copies made later for a reader of the block, push bytes from zeros / outside the pools; =2 compares
static _Atomic uint64_t c_pc_vs, c_pc_fs, c_pc_vs_left, c_pc_fs_left, c_pc_moved, c_pc_sel, c_pc_why[ETR_PC16_W_N], c_pc_would, c_pc_nodev,
    c_pc_draws, c_pc_ring_draws, c_pc_push, c_pc_lazy, c_pc_lazy_b, c_pc_mat, c_pc_mat_b, c_pc_zero, c_pc_none, c_pc_cmp, c_pc_mis;
void etr_vkn_state_new_recording(int ctx_index) __attribute__((weak));   // hle_etr_vkn_state.c (2.2's bound pipeline / dynamic state)
static _Atomic uint64_t c_ib_virt, c_ib_copy, c_ib_copy_b, c_vb_virt, c_vb_copy, c_vb_copy_b, c_vb_cut, c_ubo_virt, c_ubo_copy, c_ind_virt, c_drop_res[8];
// [3.14 26.11] the counters a draw bumps (see the header): per context, folded into these totals by kfold (etr_vkn_draw_stat, the census)
static _Atomic uint64_t c_draw_fold;   // [2.2 27.11] draws from a record of the visibility counter
static _Atomic uint64_t c_mrg_lone, c_mp_memo, c_mw_hit, c_mw_new, c_mrg_cmds, c_mrg_draws, c_mt_ok, c_mt_bad, c_mc_bind;   // [3.6б-2] bindless draws: the heaps hold / not; predicate set binds   // [3.6б 27.11] window sets found / made; merged commands and their draws
static _Atomic uint64_t c_vb1_pvid, c_vb1_pok, c_vb1_pout;   // [1.4 27.11] programs whose VS reads VertexIndex / BaseVertex (never folded) / does not
// [1.4 27.11] draws folded (one vertexOffset), their streams, binds of those streams; streams not declared by the pipeline (not bound);
// draws not folded: indirect, the VS reads VertexIndex, no common vertexOffset; streams bound exactly in a folded draw (instance rate /
// stride 0); merged runs folded / not; =2 plans checked, mismatches
// [5.12 30.11] direct draws bound from the index buffer's start with firstIndex / kept at their offset (not a multiple of the index size, or
// past 2^32 indices); =2: binds =1 would make, draws checked, mismatches (the first index's byte not the same)
static _Atomic uint64_t c_ib1_fi, c_ib1_old, c_ib1_would, c_ib1_cmp, c_ib1_mis;
static _Atomic uint64_t c_r1t_hit, c_r1t_miss, c_r1t_keep, c_r1t_vcmp, c_r1t_vmis, c_r1h_hit, c_r1h_chk, c_r1h_vmis;   // [5.15г] REC1_S0: texture cache hits / resolves / kept by the program's memo; =2 compared / mismatches; heap answers cached / checked; =2 mismatches
static _Atomic uint64_t c_bda_prog, c_bda_fell;   // [5.15c 30.11] programs merged with their blocks through addresses / through the window although asked
static _Atomic uint64_t c_vb1_draw, c_vb1_str, c_vb1_bind, c_vb1_undecl, c_vb1_ind, c_vb1_vid, c_vb1_nofit, c_vb1_exact, c_vb1_run, c_vb1_run_no, c_vb1_vcmp, c_vb1_vmis;
static _Atomic uint64_t c_mm_set, c_mm_hit, c_mm_res, c_mm_vol, c_mm_new, c_mm_look, c_mm_fresh, c_v_cmp, c_v_mis, c_v_bind, c_sup_miss, c_fb_col, c_fb_dep, c_fb_draws, c_uw_mem, c_uw_ov, c_uw_ov_diff;   // (+ [fast32] the UBO word reads)
static _Atomic uint64_t c_s0_rb, c_s0_rbno, c_s0_way, c_s0_seed, c_s0_cold, c_s0_keep, c_s0_vcmp, c_s0_vmis;   // [5.15e] (hle_etr_vkn_set0.inc: SET0FAST; six of them per-context counters - HOTC)
#define HOTC(X) X(c_draw) X(c_draw_ind) X(c_vb) X(c_vb_fail) X(c_ubu) X(c_ubu_big) X(c_ubu_fail) X(c_ubu_ovl_full) X(c_ovl_hits) X(c_set_new) X(c_set_hit) X(c_set_bind) X(c_set_fast) X(c_heap_bind) X(c_vb_bind) X(c_vb_zero) X(c_ib_bind) X(c_ph_tex) X(c_ph_samp) X(c_zero_ubo) X(c_zero_ssbo) X(c_unaligned) X(c_drv0) X(c_ubo_cut) X(c_vp_default) X(c_sc_clamped) X(c_ring_chunks) X(c_ring_fail) X(c_ib_virt) X(c_ib_copy) X(c_ib_copy_b) X(c_vb_virt) X(c_vb_copy) X(c_vb_copy_b) X(c_vb_cut) X(c_ubo_virt) X(c_ubo_copy) X(c_ind_virt) X(c_pc_draws) X(c_pc_ring_draws) X(c_pc_push) X(c_pc_lazy) X(c_pc_lazy_b) X(c_pc_mat) X(c_pc_mat_b) X(c_pc_zero) X(c_pc_none) X(c_w_var) X(c_w_own) X(c_w_fail) X(c_idx8) X(c_idx8_n) X(c_mm_set) X(c_mm_hit) X(c_mm_res) X(c_mm_vol) X(c_mm_new) X(c_mm_look) X(c_mm_fresh) X(c_v_cmp) X(c_v_mis) X(c_v_bind) X(c_sup_miss) X(c_fb_col) X(c_fb_dep) X(c_fb_draws) X(c_uw_mem) X(c_uw_ov) X(c_uw_ov_diff) X(c_ssbo_how0) X(c_ssbo_how1) X(c_ssbo_how2) X(c_ssbo_how3) X(c_mrg_lone) X(c_mp_memo) X(c_mw_hit) X(c_mw_new) X(c_mrg_cmds) X(c_mrg_draws) X(c_mt_ok) X(c_mt_bad) X(c_mc_bind) X(c_draw_fold) \
    X(c_vb1_draw) X(c_vb1_str) X(c_vb1_bind) X(c_vb1_undecl) X(c_vb1_ind) X(c_vb1_vid) X(c_vb1_nofit) X(c_vb1_exact) X(c_vb1_run) X(c_vb1_run_no) X(c_vb1_vcmp) X(c_vb1_vmis) \
    X(c_ib1_fi) X(c_ib1_old) X(c_ib1_would) X(c_ib1_cmp) X(c_ib1_mis) \
    X(c_w_sbind) X(c_w_skept) X(c_w_pc) \
    X(c_r1t_hit) X(c_r1t_miss) X(c_r1t_keep) X(c_r1t_vcmp) X(c_r1t_vmis) X(c_r1h_hit) X(c_r1h_chk) X(c_r1h_vmis) \
    X(c_dyn_calls) X(c_state_obj) X(c_vtx_state) X(c_depth_bounds) X(c_restart_index) \
    X(c_s0_way) X(c_s0_seed) X(c_s0_cold) X(c_s0_rb) X(c_s0_rbno) X(c_s0_keep)
// ([5.15е 1.12] the last eleven: bumped by every state call / SET0FAST draw of the three recording threads - one shared atomic line was ~1 % of the CPU)
#define KID(n) K_##n,
enum { HOTC(KID) K_N };
#define c_ssbo_how0 c_ssbo_how[0]
#define c_ssbo_how1 c_ssbo_how[1]
#define c_ssbo_how2 c_ssbo_how[2]
#define c_ssbo_how3 c_ssbo_how[3]
#define KPTR(n) &n,
static _Atomic uint64_t *const k_tot[K_N] = { HOTC(KPTR) };   // [2.13] buffers through a virtual pool / copied; drops by lookup result   // [2.13] pool arrays fitted to the heap / programs with one; programs parked for the heaps / built again

// ---------------------------------------------------------------- device facts
static VkDeviceSize g_ubo_align = 256, g_ssbo_align = 256, g_ubo_range = 65536, g_ssbo_range = 1u << 27;
static uint32_t g_dyn_ubo = 8, g_dyn_ssbo = 4;
// [ubo 29.11] the device's per-stage / per-set buffer counts (0 = not reported: not checked); programs whose layout passes one: counted, red
static uint32_t g_ps_ubo, g_ps_ssbo, g_set_ubo, g_set_ssbo; static _Atomic uint64_t c_lim_over; static _Atomic int g_lim_told;
static uint64_t g_ssbo_cap = 256 * 1024;
static int g_ssbo_widen = 1;   // [fast40] DM_VK_NATIVE_SSBO_WIDEN: 1 = zero-copy S_SSBO_UBO uses pool rest (up to maxStorageBufferRange), ignoring word+2 (matches xbg_game DM_GFX_BDA_WIDEN)
static int g_ncrow_tail = 1;   // [fast41] DM_VK_NATIVE_NCROW_TAIL: 1 = nc_row checks the 16-byte row [a, a+16) when r->addr+r->size runs past pool end (matches resolve_bind clamping)
static _Atomic uint64_t c_nc_tail, c_nc_miss;
static pthread_once_t g_facts_once = PTHREAD_ONCE_INIT;
static void dev_facts_once(void) {
    const vkn_dev *d = vkn_device(); if (!d) return;
    const VkPhysicalDeviceLimits *l = &d->props.limits;
    g_ubo_align = l->minUniformBufferOffsetAlignment ? l->minUniformBufferOffsetAlignment : 256;
    g_ssbo_align = l->minStorageBufferOffsetAlignment ? l->minStorageBufferOffsetAlignment : 256;
    g_ubo_range = l->maxUniformBufferRange ? l->maxUniformBufferRange : 65536; if (g_ubo_range > 65536) g_ubo_range = 65536;
    g_ssbo_range = l->maxStorageBufferRange ? l->maxStorageBufferRange : (1u << 27);
    g_dyn_ubo = l->maxDescriptorSetUniformBuffersDynamic ? l->maxDescriptorSetUniformBuffersDynamic : 8;
    g_dyn_ssbo = l->maxDescriptorSetStorageBuffersDynamic ? l->maxDescriptorSetStorageBuffersDynamic : 4;
    g_ps_ubo = l->maxPerStageDescriptorUniformBuffers; g_ps_ssbo = l->maxPerStageDescriptorStorageBuffers;   // [ubo 29.11]
    g_set_ubo = l->maxDescriptorSetUniformBuffers; g_set_ssbo = l->maxDescriptorSetStorageBuffers;
    g_pc_ok = l->maxPushConstantsSize >= ETR_PC16_BYTES;   // [3.7] (128 is the spec's minimum: always, but checked)
}
static void dev_facts(void) { if (vkn_device()) pthread_once(&g_facts_once, dev_facts_once); }

// ---------------------------------------------------------------- shared blocks: zeros, support blocks by viewport size
static vkn_block g_zero; static int g_zero_ok; static pthread_mutex_t g_blk_mu = PTHREAD_MUTEX_INITIALIZER;
enum { SUPPORT_BYTES = 1392, SUP_N = 32 };
static struct { float w, h; vkn_block b; } g_sup[SUP_N]; static int g_nsup;
static int zero_ready(void) {
    if (__atomic_load_n(&g_zero_ok, __ATOMIC_ACQUIRE)) return 1;
    pthread_mutex_lock(&g_blk_mu);
    if (!g_zero_ok && !vkn_block_alloc(VKN_ARENA_STATIC, 65536, 256, &g_zero)) { memset(g_zero.cpu, 0, 65536); __atomic_store_n(&g_zero_ok, 1, __ATOMIC_RELEASE); }
    pthread_mutex_unlock(&g_blk_mu);
    return g_zero_ok;
}
static int support_get(float w, float h, vkn_block *out);   // [3.14] (below: the block copied under the lock)
static const vkn_block *support_of(float w, float h) {   // xbg_game.cpp support_block: one static block per viewport size
    if (!(w > 0) || !(h > 0)) { w = 1280; h = 720; }
    pthread_mutex_lock(&g_blk_mu);
    const vkn_block *r = NULL;
    for (int i = 0; i < g_nsup; i++) if (g_sup[i].w == w && g_sup[i].h == h) { r = &g_sup[i].b; break; }
    if (!r) {
        const int i = g_nsup < SUP_N ? g_nsup++ : (int)(((uint32_t)w * 31u + (uint32_t)h) % SUP_N);   // (a full table: replace one; its block lives on)
        vkn_block nb;
        if (!vkn_block_alloc(VKN_ARENA_STATIC, 1536, 256, &nb)) {
            uint8_t *b = nb.cpu; memset(b, 0, 1536); const float inv[4] = {1 / w, 1 / h, 0, 0}, size[4] = {w, h, 0, 0}, one = 1;
            memcpy(b + 144, inv, 16); memcpy(b + 160, size, 16); for (unsigned k = 0; k < 73; k++) memcpy(b + 192 + 16 * k, &one, 4);
            g_sup[i].w = w; g_sup[i].h = h; g_sup[i].b = nb; r = &g_sup[i].b;
        }
    }
    pthread_mutex_unlock(&g_blk_mu);
    return r;
}
static int support_get(float w, float h, vkn_block *out) {
    const vkn_block *r = support_of(w, h);   // (its entry's block is replaced only when the table is full: copied at once)
    if (!r) return -1;
    pthread_mutex_lock(&g_blk_mu); *out = *r; pthread_mutex_unlock(&g_blk_mu);
    return 0;
}

// ---------------------------------------------------------------- programs
enum { NBG = 96 };
enum { GP_QUEUED, GP_READY, GP_FAILED, GP_NOTGFX, GP_PARKED };   // [2.13] GP_PARKED: built before the bindless heaps existed, built again at its first draw after
enum { GW_NONE, GW_MISSING, GW_BADHDR, GW_SOURCE, GW_COUNT, GW_POOL3D, GW_POOLS, GW_SPV, GW_MODULE, GW_LAYOUT, GW_NODEV, GW_NOKEYS, GW_TOOMANY, GW_NOHEAP, GW_TRANSIENT, GW_N };   // [5.5f.6] GW_TRANSIENT: a bundle could not be read now (parked, read again)
static const char *const k_gwhy[GW_N] = {"-", "no bundle", "bad bundle", "unsupported binding source", "binding array", "3D pool array (no 3D heap yet)",
                                         "bindless heaps absent / too small", "SPIR-V", "module refused", "set / pipeline layout refused", "no device",
                                         "program without stage keys", "too many bindings", "bindless heaps not made yet (parked)",
                                         "bundle not readable now (parked, read again)"};
typedef struct gprog {
    const void *prog; uint64_t key[6]; uint8_t nkeys;
    _Atomic int state; uint8_t why; uint32_t bad_source; uint64_t bad_key;
    _Atomic uint64_t retry_ns; uint8_t tries;   // [5.5f.6] parked after a temporary read failure: built again at a draw after retry_ns (0 = parked for the heaps)
    uint16_t nb; uint8_t heaps, ndyn, stages;
    xbind b[NBG]; uint8_t bst[NBG]; VkDescriptorType vt[NBG]; uint8_t dyn[NBG];
    uint8_t ifmt[NBG];   // [С4/1 fast28] the SPIR-V ImageFormat a storage image binding declares (0 Unknown), in binding order
    VkShaderModule mod[5]; uint16_t vs_inputs; uint32_t applied;
    VkDescriptorSetLayout dsl; VkPipelineLayout pl;
    uint64_t skey[5]; VkDescriptorSetLayout hl[2]; uint8_t pool3d, fitted, pools;   // [Р10 2.12] pools: a stage reads the bindless heaps by index (heaps = only that the layout has them)   // [2.13] fitted: a pool array got the heap's length   // [хвосты 26.11] the bundle key of each stage; the heap layouts of pl; a 3D pool
    _Atomic uintptr_t pl_w;                                          // [хвосты 26.11] the "в" writer variant's layout (made at its first draw)
    uint8_t pc_st, pc_left, pc_would, ring16;                        // [3.7] stages (bit = translator stage) whose block 8 is push constants / whose
    uint8_t pcb[NBG], pc_why[5]; uint32_t pc_moved, pc_sel;          //  block stays for dynamic rows / that would be (=2); a ring reader of block 8 left;
                                                                     //  pcb: a block-8 binding the push constants carry row 0 of (no overlay copy);
                                                                     //  pc_why: a stage's refusal (ETR_PC16_W_N: no device room); chains moved, selects
    vkn_block c1[5];
    _Atomic uint64_t draws;
    VkShaderModule gs_mod;   // [3.15 26.11] the geometry stage left out of the pipelines (mod[3] NULL; kept for the A/B of DM_VK_NATIVE_TRICULL=2)
    uint8_t nc_vsk;          // [5.15ж 1.12] etr_vkn_ncull_vs_kind of skey[0], once a program (was snprintf + strcmp per pre-pass draw)
    uint8_t nc_wslot;        // [3.15б 27.11] the uniform slot of the dropped culling GS that holds its word (etr_vkn_ncull_word_slot: 1 plain, 0 Hi-Z probe family)
    uint32_t spv_words;                                              // [3.3 26.11] the SPIR-V words of its modules (the warm-up builds small ones first)
    etr_vkn_mprog mrg;                                               // [3.6б 27.11] its merge facts (hle_etr_vkn_merge.h; ok 0 = never merged)
    VkPipelineLayout pl_c;                                           // [3.6б-2] mrg.cond_word >= 0: the merged pipelines' layout (pl + the predicate set)
    uint8_t tlv;                                                     // [5.7 2.12] a candidate of DM_VK_NATIVE_TAALITE=2 (its draws: ours as a dispatch into a scratch image, compared)
    uint8_t post;                                                    // [4.3 28.11] a candidate of hle_etr_vkn_post.c (its one-draw full-target passes may go as a dispatch)
    uint32_t fs_outs;                                                // [5.3 30.11] the fragment module's colour output locations (etr_vkn_fsout_mask)
    uint8_t vb_vid, vb_out;                                          // [1.4 27.11] a later stage can see its VertexIndex / BaseVertex (or unknown): never folded;
                                                                     //  vb_out: the VS puts it into outputs only (the culling GS back: not folded)
    uint8_t vsl;                                                     // [5.4б 30.11] mod[0] is the light vertex module: 1 no fragment stage, 2 with one
    uint64_t pf[2];                                                  // [5.20 V0 1.12] DM_VK_NATIVE_FSPROG: the SPIR-V facts of its vertex / fragment module
    void *vbr;                                                       // [5.20 V1 2.12] its resolve module / pipelines (hle_etr_vkn_vbr.c; NULL = none)
} gprog;
// [5.20 V0 1.12] DM_VK_NATIVE_FSPROG: the program a pipeline of an armed recording draws (one relaxed load while nothing is armed)
static inline void fp_note(VkPipeline p, const gprog *g) {
    if (p && g && atomic_load_explicit(&etr_vkn_fsprog_live, memory_order_relaxed)) etr_vkn_fsprog_pipe(p, g->skey[0], g->skey[4], g->pf[0], g->pf[1], g->mod[4] != VK_NULL_HANDLE);
}
enum { PM_BITS = 14, PM_N = 1 << PM_BITS, Q_N = 4096 };
static _Atomic uintptr_t g_pm_k[PM_N]; static gprog *_Atomic g_pm_v[PM_N];
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER, g_done_cv = PTHREAD_COND_INITIALIZER;
static gprog *g_q[Q_N]; static uint32_t g_qh, g_qt; static int g_busy;
static uint32_t ph(uintptr_t p) { return (uint32_t)(((uint64_t)p >> 4) * 0x9e3779b97f4a7c15ull >> (64 - PM_BITS)); }
static void pm_put(const void *prog, gprog *e) {
    const uintptr_t k = (uintptr_t)prog;
    for (uint32_t i = ph(k), n = 0; n < PM_N; n++, i = (i + 1) & (PM_N - 1)) {
        uintptr_t v = atomic_load_explicit(&g_pm_k[i], memory_order_acquire);
        if (v == k) { atomic_store_explicit(&g_pm_v[i], e, memory_order_release); return; }
        if (!v) {
            if (atomic_compare_exchange_strong(&g_pm_k[i], &v, k) || v == k) { atomic_store_explicit(&g_pm_v[i], e, memory_order_release); return; }
        }
    }
    atomic_fetch_add_explicit(&c_pm_full, 1, RLX);
}
static gprog *gprog_of(const void *prog) {
    const uintptr_t k = (uintptr_t)prog;
    if (!k) return NULL;
    for (uint32_t i = ph(k), n = 0; n < PM_N; n++, i = (i + 1) & (PM_N - 1)) {
        const uintptr_t v = atomic_load_explicit(&g_pm_k[i], memory_order_acquire);
        if (!v) return NULL;
        if (v == k) return atomic_load_explicit(&g_pm_v[i], memory_order_acquire);
    }
    return NULL;
}
// [1.3 27.11] 1 on the worker while it makes a program's modules again for the module store (gregen below): gbuild runs on a scratch
// copy of the program and leaves out what only the first build makes or counts (the c1 blocks, the census counters, the culling-stage
// verdict: t_regen_gs is the first build's)
static __thread int t_regen, t_gworker, t_regen_gs;
static int gfail(gprog *g, int why) { g->why = (uint8_t)why; atomic_fetch_add_explicit(&c_gwhy[why], 1, RLX); return -1; }

// The descriptor-set decorations of a module (see hle_etr_vkn_draw.h).
int etr_vkn_draw_spv_sets(uint32_t *w, size_t n, const uint32_t *pool_bind, const uint32_t *pool_set, int npool, uint32_t other) {
    if (n < 5 || w[0] != 0x07230203u) return -1;
    const uint32_t bound = w[3]; if (bound > (1u << 22)) return -1;
    int8_t *pool_of = malloc(bound); uint8_t *set0 = calloc(bound, 1);
    if (!pool_of || !set0) { free(pool_of); free(set0); return -1; }
    memset(pool_of, -1, bound);
    for (size_t i = 5; i < n;) {   // pass 1: which ids sit at a pool binding, which are in set 0
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { free(pool_of); free(set0); return -1; }
        if (op == 71 && wc == 4 && w[i + 1] < bound) {
            if (w[i + 2] == 33) for (int k = 0; k < npool; k++) if (w[i + 3] == pool_bind[k]) pool_of[w[i + 1]] = (int8_t)k;
            if (w[i + 2] == 34 && w[i + 3] == 0) set0[w[i + 1]] = 1;
        }
        i += wc;
    }
    int changed = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {   // pass 2
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op != 71 || wc != 4 || w[i + 1] >= bound || !set0[w[i + 1]]) continue;
        const int k = pool_of[w[i + 1]];
        if (w[i + 2] == 34) { const uint32_t s = k >= 0 ? pool_set[k] : other; if (w[i + 3] != s) { w[i + 3] = s; changed++; } }
        else if (w[i + 2] == 33 && k >= 0 && w[i + 3] != 0) { w[i + 3] = 0; changed++; }
    }
    free(pool_of); free(set0);
    return changed;
}
// [2.13 26.11] A pool array the bundle declares longer than our heap (the packs are built with every pool array 65536 long, the engine's
// sampler pool has 4096 entries: 1191 graphics + 20 compute bundles, С4/1) gets the heap's length: the variable of set 0 / `binding` gets a
// new array type (same element, length `cap`) and a pointer to it, three new instructions right after its old pointer type; nothing else
// changes (OpAccessChain results point to the element). The engine never indexes past its pool: an NVN sampler id has 12 bits (4096), a
// texture id indexes the texture pool the engine sized. 1 = rewritten (*w / *n replaced), 0 = nothing to do (length <= cap, a runtime
// array, no such variable), -1 = the chain cannot be rewritten (spec constant length, malformed): the caller fails the program as before.
int etr_vkn_spv_fit_array(uint32_t **wp, size_t *np, uint32_t binding, uint32_t cap) {
    uint32_t *w = *wp; const size_t n = *np;
    if (n < 5 || w[0] != 0x07230203u || !cap) return -1;
    const uint32_t bound = w[3];
    for (size_t i = 5; i < n;) { const uint32_t wc = w[i] >> 16; if (!wc || i + wc > n) return -1; i += wc; }   // well formed: every loop below may step
    uint32_t var = 0;
    for (size_t i = 5; i < n && !var; i += w[i] >> 16) {   // the variable: Binding = binding and DescriptorSet 0 (both decorations on one id)
        if ((w[i] & 0xffff) != 71 || (w[i] >> 16) != 4 || w[i + 2] != 33 || w[i + 3] != binding) continue;
        const uint32_t id = w[i + 1];
        for (size_t j = 5; j < n; j += w[j] >> 16) if ((w[j] & 0xffff) == 71 && (w[j] >> 16) == 4 && w[j + 1] == id && w[j + 2] == 34 && w[j + 3] == 0) { var = id; break; }
    }
    if (!var) return 0;
    size_t at_var = 0, at_ptr = 0; uint32_t ptr = 0, arr = 0, elem = 0, len = 0, sc = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == 59 && (w[i] >> 16) >= 4 && w[i + 2] == var) { at_var = i; ptr = w[i + 1]; break; }
    if (!at_var) return 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == 32 && (w[i] >> 16) == 4 && w[i + 1] == ptr) { at_ptr = i; sc = w[i + 2]; arr = w[i + 3]; break; }
    if (!at_ptr || at_ptr > at_var) return -1;
    int is_arr = 0; size_t at_len = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff;
        if (op == 29 && w[i + 1] == arr) return 0;   // OpTypeRuntimeArray: no length to fit
        if (op == 28 && (w[i] >> 16) == 4 && w[i + 1] == arr) { is_arr = 1; elem = w[i + 2]; len = w[i + 3]; }
    }
    if (!is_arr) return 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == 43 && w[i + 2] == len) { at_len = i; break; }
    if (!at_len || (w[at_len] >> 16) < 4 || (w[at_len] >> 16) > 5) return -1;   // a spec constant / no constant: not rewritable
    const uint32_t lwc = w[at_len] >> 16;
    const uint64_t have = lwc == 5 ? ((uint64_t)w[at_len + 4] << 32 | w[at_len + 3]) : w[at_len + 3];
    if (have <= cap) return 0;
    if (bound > 0x3fffff - 3) return -1;
    const size_t add = lwc + 4 + 4, k = at_ptr + 4;
    uint32_t *o = malloc((n + add) * 4);
    if (!o) return -1;
    memcpy(o, w, k * 4);
    size_t m = k;
    o[m++] = lwc << 16 | 43; o[m++] = w[at_len + 1]; o[m++] = bound; o[m++] = cap; if (lwc == 5) o[m++] = 0;   // OpConstant %len_type %bound cap
    o[m++] = 4u << 16 | 28; o[m++] = bound + 1; o[m++] = elem; o[m++] = bound;                                    // OpTypeArray %bound+1 %elem %bound
    o[m++] = 4u << 16 | 32; o[m++] = bound + 2; o[m++] = sc; o[m++] = bound + 1;                                  // OpTypePointer %bound+2 sc %bound+1
    memcpy(o + m, w + k, (n - k) * 4);
    o[3] = bound + 3;
    o[at_var + add + 1] = bound + 2;   // (the variable lies after the old pointer: shifted by `add`)
    free(w); *wp = o; *np = n + add;
    return 1;
}
static uint8_t *read_bundle(uint64_t key, size_t *len, int *why) { return etr_vkn_shlib_bundle_why(key, len, why); }   // [3.2] the shader library (hle_etr_vkn_shlib.c); [5.5f.6] why
static int is_dyn_ubo_src(uint32_t s) { return s == S_UNIFORM || s == S_DRIVER0; }
static int is_dyn_ssbo_src(uint32_t s) { return s == S_UNIFORM || s == S_STORAGE || s == S_SSBO_UBO; }
static int dyn_prio(const gprog *g, int i) {   // 0 first: the blocks the draws rebind (VS / FS slots 0, 1, 2, 8: the draw record, joints, 16 bytes)
    const xbind *b = &g->b[i];
    if (b->source == S_UNIFORM && (g->bst[i] == 0 || g->bst[i] == 4) && (b->slot <= 2 || b->slot == 8)) return 0;
    return b->source == S_UNIFORM || b->source == S_STORAGE || b->source == S_SSBO_UBO ? 1 : 2;
}
// [3.7] the push-constant range of every graphics layout at =1 (programs without a rewritten stage too: binding a pipeline whose layout's
// ranges differ would disturb the heap sets bound once per command buffer - Vulkan's layout compatibility includes the ranges)
static const VkPushConstantRange k_pc_range = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, ETR_PC16_BYTES};
static int pc16_on(void) { return g_pc16 == 1 && g_pc_ok; }
// [3.7] the block-8 binding of stage st (translator numbering) among the program's bindings; -1 = the stage does not read block 8
static int b8_of(const gprog *g, int st) {
    for (int i = 0; i < g->nb; i++) if (g->bst[i] == st && g->b[i].source == S_UNIFORM && g->b[i].slot == 8 && g->b[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) return i;
    return -1;
}
// [3.7] the stage's module after the graphics chain: block 8 -> push constants (VS bytes 0..15, FS 16..31; hle_etr_vkn_pc16.c). =2: the
// rewrite runs on a copy and is thrown away (counted: the draws stay on the ring and compare). A refusal keeps the block (the ring).
static void pc16_stage(gprog *g, int st, uint32_t **w, size_t *n) {
    const int i = g_pc16 ? b8_of(g, st) : -1;
    if (i < 0) return;
    if (st != 0 && st != 4) { g->pc_why[st] = ETR_PC16_W_STAGE; return; }
    if (!g_pc_ok) { g->pc_why[st] = ETR_PC16_W_N; return; }   // (no device room: counted apart)
    etr_vkn_pc16_res r;
    uint32_t *cp = NULL; size_t cn = *n;
    if (g_pc16 == 2 && !(cp = malloc(*n * 4))) return;
    if (cp) memcpy(cp, *w, *n * 4);
    const int rc = etr_vkn_pc16_rewrite(cp ? &cp : w, cp ? &cn : n, g->b[i].binding, st ? ETR_PC16_FS_OFF : ETR_PC16_VS_OFF, &r);
    free(cp);
    if (rc < 0) { g->pc_why[st] = (uint8_t)r.why; return; }
    if (!rc) return;
    if (g_pc16 == 2) { g->pc_would |= (uint8_t)(1u << st); return; }
    g->pc_st |= (uint8_t)(1u << st); if (r.ubo_left) g->pc_left |= (uint8_t)(1u << st);
    g->pc_moved += r.moved; g->pc_sel += r.selects;
}
// [3.7] a ready program's rewrite in the census (once a program: a parked build is not counted twice)
static void pc16_account(const gprog *g) {
    for (int st = 0; st < 5; st++) {
        if (g->pc_st >> st & 1) { atomic_fetch_add_explicit(st ? &c_pc_fs : &c_pc_vs, 1, RLX); if (g->pc_left >> st & 1) atomic_fetch_add_explicit(st ? &c_pc_fs_left : &c_pc_vs_left, 1, RLX); }
        if (g->pc_would >> st & 1) atomic_fetch_add_explicit(&c_pc_would, 1, RLX);
        if (g->pc_why[st] == ETR_PC16_W_N) atomic_fetch_add_explicit(&c_pc_nodev, 1, RLX);
        else if (g->pc_why[st]) {
            const uint64_t k = atomic_fetch_add_explicit(&c_pc_why[g->pc_why[st]], 1, RLX);
            if (k < 2) LOG(RED "[vkn] pc16: block 8 of stage %d (bundle %016llx) stays a uniform block: %s (its draws copy the 16 bytes into the ring; counted)", st, (unsigned long long)g->skey[st], etr_vkn_pc16_why(g->pc_why[st]));
        }
    }
    atomic_fetch_add_explicit(&c_pc_moved, g->pc_moved, RLX); atomic_fetch_add_explicit(&c_pc_sel, g->pc_sel, RLX);
}
// [3.7] the bindings after the rewrites: a block 8 no stage reads any more leaves the set layout (before the sort)
static void pc16_drop_bindings(gprog *g) {
    int o = 0;
    for (int i = 0; i < g->nb; i++) {
        const int st = g->bst[i];
        if (g->b[i].source == S_UNIFORM && g->b[i].slot == 8 && (g->pc_st >> st & 1) && !(g->pc_left >> st & 1)) continue;
        g->b[o] = g->b[i]; g->bst[o] = g->bst[i]; o++;
    }
    g->nb = (uint16_t)o;
}
// [3.7] (after the sort) the kept blocks of rewritten stages read the game's memory itself; any other block-8 reader is a ring reader
static void pc16_mark_bindings(gprog *g) {
    memset(g->pcb, 0, sizeof g->pcb); g->ring16 = 0;
    for (int i = 0; i < g->nb; i++) {
        if (g->b[i].source != S_UNIFORM || g->b[i].slot != 8) continue;
        if (g->pc_st >> g->bst[i] & 1) g->pcb[i] = 1; else g->ring16 = 1;
    }
}
// [3.6б 27.11] the merged modules of a ready program (hle_etr_vkn_merge.h): the plan of its record, the rewrites of the final VS / FS words
// (after the set layout: which blocks are dynamic), the modules. A program the plan or a rewrite refuses is never merged (counted). Frees vw / fw.
// [3.6б-2] the predicate set of the merged conditional draws: binding 0 = the "в" predicates (storage, vertex stage); the layout at once, the
// set when the predicate buffer exists (made at the first use of scheme "в")
static pthread_mutex_t g_cmu = PTHREAD_MUTEX_INITIALIZER; static VkDescriptorSetLayout g_cdsl; static VkDescriptorPool g_cpool; static _Atomic uintptr_t g_cset;
static VkDescriptorSetLayout cond_dsl(void) {
    pthread_mutex_lock(&g_cmu);
    const vkn_dev *d = vkn_device();
    if (!g_cdsl && d) {
        const VkDescriptorSetLayoutBinding b = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_VERTEX_BIT};
        const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
        if (vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g_cdsl)) g_cdsl = VK_NULL_HANDLE;
    }
    const VkDescriptorSetLayout l = g_cdsl;
    pthread_mutex_unlock(&g_cmu);
    return l;
}
// (no predicate buffer - scheme "а" / "б", or not made yet: a set over the zero block; a draw then never carries a condition, the VS reads
// word 0 of it and draws)
static _Atomic uintptr_t g_cset0;
static VkDescriptorSet cond_set(void) {
    const uintptr_t have = atomic_load_explicit(&g_cset, memory_order_acquire);
    if (have) return (VkDescriptorSet)have;
    const VkBuffer pb = vkn_vis_pred_buffer(); const VkDescriptorSetLayout l = cond_dsl(); const vkn_dev *d = vkn_device();
    if (!l || !d) return VK_NULL_HANDLE;
    if (!pb) { const uintptr_t z = atomic_load_explicit(&g_cset0, memory_order_acquire); if (z) return (VkDescriptorSet)z; if (!__atomic_load_n(&g_zero_ok, __ATOMIC_ACQUIRE)) return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g_cmu);
    _Atomic uintptr_t *slot = pb ? &g_cset : &g_cset0;
    VkDescriptorSet s = (VkDescriptorSet)atomic_load(slot);
    if (!s) {
        const VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
        const VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2, .poolSizeCount = 1, .pPoolSizes = &ps};
        if (!g_cpool && vkCreateDescriptorPool(d->dev, &pi, NULL, &g_cpool)) g_cpool = VK_NULL_HANDLE;
        const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_cpool, .descriptorSetCount = 1, .pSetLayouts = &l};
        if (g_cpool && !vkAllocateDescriptorSets(d->dev, &ai, &s) && s) {
            const VkDescriptorBufferInfo bi = {pb ? pb : g_zero.buf, pb ? 0 : g_zero.off, pb ? VK_WHOLE_SIZE : 256};
            const VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 0, .descriptorCount = 1,
                                            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
            vkUpdateDescriptorSets(d->dev, 1, &w, 0, NULL);
            atomic_store_explicit(slot, (uintptr_t)s, memory_order_release);
        } else s = VK_NULL_HANDLE;
    }
    pthread_mutex_unlock(&g_cmu);
    return s;
}
static uint32_t *wdup(const uint32_t *w, size_t n) { if (!w) return NULL; uint32_t *p = malloc(n * 4); if (p) memcpy(p, w, n * 4); return p; }
static void mrg_build(gprog *g, uint32_t *vw, size_t vn, uint32_t *fw, size_t fn) {
    memset(&g->mrg, 0, sizeof g->mrg);
    int why = ETR_MRG_P_OFF, frc = 0;
    etr_vkn_mdyn md[ETR_SORT_NDYN]; uint32_t nd = 0; const uint32_t si = g->heaps ? 2 : 0;
    etr_mrg_scan_t sv, sf; etr_vkn_mprog mp; etr_mrg_plan pv, pf; etr_mrg_res r;
    if (!vw || !etr_vkn_merge_plan_prog || !etr_vkn_mrg_scan || !etr_vkn_mrg_rewrite) goto out;
    if (g->mod[1] || g->mod[2] || g->mod[3]) { why = ETR_MRG_P_STAGES; goto out; }
    if (g->mod[4] && !fw) { why = ETR_MRG_P_SPV; goto out; }
    for (int i = 0; i < g->nb && nd < ETR_SORT_NDYN; i++) {
        if (!g->dyn[i]) continue;
        const xbind *b = &g->b[i];
        const int delta = g->vt[i] == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC && b->source == S_UNIFORM && (g->bst[i] == 0 || g->bst[i] == 4) && (b->slot <= 2 || b->slot == 8);
        md[nd++] = (etr_vkn_mdyn){si, b->binding, g->bst[i], (uint8_t)delta};
    }
    if (etr_vkn_mrg_scan(vw, vn, &sv) || (fw && etr_vkn_mrg_scan(fw, fn, &sf))) { why = ETR_MRG_P_SPV; goto out; }
    // [3.6б-2] what the record may carry besides deltas: the sampled textures (from the heaps by their handles) and the "в" condition
    // (a program with its own fragment stage: never a writer, so set + 1 is free). Tried with both, without the textures, with neither.
    etr_vkn_mtex tx[ETR_MRG_TEXN]; uint32_t ntx = 0;
    vkn_heap *th = etr_vkn_tex_heap_any ? etr_vkn_tex_heap_any() : NULL, *sh = etr_vkn_samp_heap_any ? etr_vkn_samp_heap_any() : NULL;
    if (g->heaps && th && sh && etr_vkn_merge_tex_on())
        for (int i = 0; i < g->nb; i++) {
            const xbind *b = &g->b[i];
            if ((b->source != S_TEX_UBO && b->source != S_TEXTURE) || g->vt[i] != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || !(g->bst[i] == 0 || (g->bst[i] == 4 && fw))) continue;
            if (ntx == ETR_MRG_TEXN) { ntx = 0; break; }   // (more than the record holds: none)
            tx[ntx++] = (etr_vkn_mtex){si, b->binding, g->bst[i], (uint8_t)i};
        }
    const int cond = g->mod[4] && fw && etr_vkn_merge_cond_on() && cond_dsl();
    etr_mrg_res rf; memset(&rf, 0, sizeof rf);
    uint32_t *vw0 = vw, *fw0 = fw; const size_t vn0 = vn, fn0 = fn; vw = fw = NULL;
    const int wbda = r1_bda();   // [5.15в] each plan with the blocks through their addresses first, then through the window
    // [5.15д 1.12] DM_VK_NATIVE_REC1_VTX=1: the plans with vertex pulling first (with the blocks through their addresses; the pass's programs of
    // DM_VK_NATIVE_REC1_VTX_PASS), then without - as before 5.15д
    const int vm = vtx_mode() == 1 && wbda, vwant = vm && etr_vkn_vtx_pass && (etr_vkn_vtx_pass() >> (g->mod[4] ? 1 : 0) & 1);
    const uint32_t vin = (uint32_t)__builtin_popcount(sv.in_locs), vslots = vin > ETR_VTX_SLOTS ? ETR_VTX_SLOTS : vin;
    int pwhy = vtx_mode() != 1 ? -1 : !wbda ? ETR_VTX_P_NOBDA : !vwant ? ETR_VTX_P_PASS : ETR_VTX_P_OTHER;   // (=2: never pulled, not counted)
    for (int pl = vwant; pl >= 0; pl--) {
    for (int t2 = 0; t2 < 6; t2++) {
        const int t = t2 >> 1, bd = !(t2 & 1);
        if (bd && !wbda) continue;
        if (pl && !bd) continue;   // [5.15д]
        const int ut = t == 0 && ntx, uc = t < 2 && cond;
        if (t > 0 && !(t == 1 ? ntx && cond : ntx || cond)) continue;   // (the same plan again)
        free(vw); free(fw); vw = wdup(vw0, vn0); fw = wdup(fw0, fn0); vn = vn0; fn = fn0;
        if (!vw || (fw0 && !fw)) { why = ETR_MRG_P_SPV; break; }
        const etr_vkn_mplan_in in = {ut ? tx : NULL, ut ? ntx : 0, uc, si + 1, 0, 1, vkn_heap_cap(th), vkn_heap_cap(sh), bd, pl, vslots};
        why = etr_vkn_merge_plan_prog2 ? etr_vkn_merge_plan_prog2(md, nd, g->vs_inputs, &sv, fw ? &sf : NULL, etr_vkn_merge_max_locs(), &in, &mp, &pv, &pf)
                                       : etr_vkn_merge_plan_prog(md, nd, g->vs_inputs, &sv, fw ? &sf : NULL, etr_vkn_merge_max_locs(), &mp, &pv, &pf);
        if (why) { if (pl) pwhy = why == ETR_MRG_P_WORDS || why == ETR_MRG_P_NOROOM_IN || why == ETR_MRG_P_NOROOM_OUT ? ETR_VTX_P_WORDS : ETR_VTX_P_OTHER; continue; }
        if (etr_vkn_mrg_rewrite(&vw, &vn, &pv, &r) != 1) { why = ETR_MRG_P_SPV; if (pl) pwhy = ETR_VTX_P_SPV; continue; }
        if (fw && (frc = etr_vkn_mrg_rewrite(&fw, &fn, &pf, &rf)) < 0) { why = ETR_MRG_P_SPV; if (pl) pwhy = ETR_VTX_P_SPV; continue; }
        if (!t_regen) etr_vkn_merge_note_feat(ut ? (int)ntx : 0, uc, t);   // [1.3 27.11]
        break;
    }
    if (!why) { if (pl) pwhy = ETR_VTX_P_OK; break; }
    }
    if (pwhy >= 0 && !t_regen && etr_vkn_vtx_note_prog) etr_vkn_vtx_note_prog(pwhy);   // [5.15д]
    free(vw0); free(fw0);
    if (!why && wbda && !t_regen) atomic_fetch_add_explicit(mp.bda ? &c_bda_prog : &c_bda_fell, 1, RLX);   // [5.15c]
    if (why) goto out;
    etr_vkn_merge_set_foot(&mp, &pv, &r, fw ? &pf : NULL, fw ? &rf : NULL);   // [3.6б-2] the rows each delta block is read at
    for (uint32_t t = 0; t < mp.ntex && t < ETR_MRG_TEXN; t++) {   // [3.6б-2] a texture no stage reads: not checked against the heaps
        int used = 0;
        for (uint32_t k = 0; k < pv.ntex; k++) if (pv.tex[k].q == t && (r.tex_used >> k & 1)) used = 1;
        for (uint32_t k = 0; fw && k < pf.ntex; k++) if (pf.tex[k].q == t && (rf.tex_used >> k & 1)) used = 1;
        if (!used) mp.tunused |= (uint16_t)(1u << t);
    }
    if (mp.cond_word >= 0) {   // [3.6б-2] the layout of the merged pipelines: the program's sets + the predicate set (the same push range)
        const vkn_dev *dv = vkn_device();
        VkDescriptorSetLayout sets[4]; uint32_t ns = 0;
        if (g->heaps) { sets[ns++] = g->hl[0]; sets[ns++] = g->hl[1]; }
        sets[ns++] = g->dsl; sets[ns++] = cond_dsl();
        VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = ns, .pSetLayouts = sets};
        if (pc16_on()) { pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &k_pc_range; }
        if (!dv || vkCreatePipelineLayout(dv->dev, &pi, NULL, &g->pl_c) || !g->pl_c) { g->pl_c = VK_NULL_HANDLE; why = ETR_MRG_P_MODULE; goto out; }
    }
    mp.vs = vkn_module_create(vw, vn);
    mp.fs = fw ? (frc == 1 ? vkn_module_create(fw, fn) : g->mod[4]) : VK_NULL_HANDLE;
    if (!mp.vs || (fw && !mp.fs)) { if (mp.vs) vkn_module_destroy(mp.vs); why = ETR_MRG_P_MODULE; goto out; }
    for (int i = 0, q = 0; i < g->nb && q < ETR_SORT_NDYN; i++) if (g->dyn[i]) {   // [5.15б 30.11] the census's names of the dynamic offsets
        const xbind *b = &g->b[i];
        mp.dcode[q++] = (uint16_t)((g->bst[i] == 4 ? 1u : 0u) << 12 | (b->source & 15u) << 8 | (b->slot < 255 ? b->slot : 255));
    }
    mp.ok = 1; mp.why = 0; g->mrg = mp; why = ETR_MRG_P_OK;
    if (!g->vbr && etr_vkn_vbr_program && fw) {   // [5.20 V1 2.12] DM_VK_NATIVE_VISBUF=1 / 2: the resolve module from the merged words (its programs only)
        const etr_vbr_prog_in vin = {g, g->skey[4], si, g->heaps, {g->hl[0], g->hl[1]}, g->dsl, &g->mrg, &pv, &pf, vw, fw, vn, fn};
        g->vbr = etr_vkn_vbr_program(&vin);
    }
out:
    if (why) g->mrg.why = (uint8_t)why;
    if (mrg_want() && !t_regen) etr_vkn_merge_note_prog(why);   // [5.15 30.11] mrg_want   // [1.3 27.11] (a regen is not counted again)
    free(vw); free(fw);
}
static int gbuild(gprog *g) {
    const vkn_dev *d = vkn_device();
    if (!d) return gfail(g, GW_NODEV);
    dev_facts();
    if (!g->nkeys) return gfail(g, GW_NOKEYS);
    uint32_t *words[5] = {0}; size_t nw[5] = {0}; uint32_t sbytes[5] = {0}; uint32_t pbind[5][3], pset[5][3], fitb[5][3], fitc[5][3]; int npool[5] = {0}, nfit[5] = {0}; int rc = 0;
    uint32_t rfb[NBG]; uint8_t rff[NBG]; int nrf = 0;   // [С4/1 fast28] declared storage formats of every stage (bindings are disjoint across stages)
    uint32_t *tl_alt = NULL; size_t tl_nalt = 0;   // [5.7 2.12] DM_VK_NATIVE_TAALITE=2: our fragment module beside the translated one (the verify form)
    for (int k = 0; k < g->nkeys && !rc; k++) {
        size_t len = 0; int bwhy = ETR_SHL_MISSING; uint8_t *bytes = read_bundle(g->key[k], &len, &bwhy);
        if (!bytes) { g->bad_key = g->key[k]; rc = gfail(g, bwhy == ETR_SHL_TRANSIENT ? GW_TRANSIENT : len ? GW_BADHDR : GW_MISSING); break; }   // [3.2] the library refuses a bad header itself (len > 0); [5.5f.6] a temporary failure: parked
        xhdr h; memcpy(&h, bytes, sizeof h);
        const uint64_t off = sizeof h + (uint64_t)h.binding_count * 32 + (uint64_t)h.input_count * 4 + h.c1_bytes;
        if (h.magic != 0x31534758 || h.version != 1 || h.binding_count > 256 || h.input_count > 16 || h.c1_bytes > 65536 || h.spirv_bytes % 4 || h.spirv_bytes < 20 ||
            off + h.spirv_bytes != len) { free(bytes); g->bad_key = g->key[k]; rc = gfail(g, GW_BADHDR); break; }
        if (h.stage == 5) { free(bytes); rc = g->nkeys == 1 ? 1 : (g->bad_key = g->key[k], gfail(g, GW_BADHDR)); break; }   // a compute program (package 2.5's)
        const uint32_t st = h.stage;
        if (st > 4 || (g->stages >> st & 1)) { free(bytes); g->bad_key = g->key[k]; rc = gfail(g, GW_BADHDR); break; }
        g->stages |= (uint8_t)(1u << st); g->skey[st] = g->key[k];
        for (uint32_t i = 0; i < h.binding_count && !rc; i++) {
            xbind b; memcpy(&b, bytes + sizeof h + 32ull * i, 32);
            if (b.source == S_TEX_POOL || b.source == S_SAMP_POOL) {
                const unsigned dim = (b.flags >> 8) & 7, scalar = (b.flags >> 16) & 3;
                if (b.source == S_TEX_POOL && (b.type != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || !(b.flags >> 31) || (b.flags & (3u << 12)) || scalar)) { g->bad_source = b.source; rc = gfail(g, GW_SOURCE); break; }
                if (b.source == S_TEX_POOL && dim == 2 && !g_pool3d) { g->bad_key = g->key[k]; rc = gfail(g, GW_POOL3D); break; }
                if (b.source == S_TEX_POOL && dim != 1 && dim != 2) { g->bad_source = b.source; rc = gfail(g, GW_SOURCE); break; }
                if (b.source == S_SAMP_POOL && b.type != VK_DESCRIPTOR_TYPE_SAMPLER) { g->bad_source = b.source; rc = gfail(g, GW_SOURCE); break; }
                if (npool[st] >= 3) { g->bad_source = b.source; rc = gfail(g, GW_SOURCE); break; }
                if (b.source == S_TEX_POOL && dim == 2) g->pool3d = 1;   // [хвосты 26.11] aliased onto the 2D heap binding (the header)
                vkn_heap *hp = b.source == S_TEX_POOL ? (etr_vkn_tex_heap_any ? etr_vkn_tex_heap_any() : NULL) : (etr_vkn_samp_heap_any ? etr_vkn_samp_heap_any() : NULL);
                if (!hp) { rc = gfail(g, GW_NOHEAP); break; }   // [2.13] built before the pool's Initialize: parked (gwork), built again later
                if (b.count > vkn_heap_cap(hp)) {   // [2.13] the pack's 65536 against our heap (the sampler pool: 4096): the array gets the heap's length
                    if (!g_poolfit) { g->bad_key = g->key[k]; rc = gfail(g, GW_POOLS); break; }
                    fitb[st][nfit[st]] = b.binding; fitc[st][nfit[st]] = vkn_heap_cap(hp); nfit[st]++;
                }
                pbind[st][npool[st]] = b.binding; pset[st][npool[st]] = b.source == S_TEX_POOL ? 0 : 1; npool[st]++;
                continue;
            }
            switch (b.source) {
                case S_SUPPORT: case S_UNIFORM: case S_STORAGE: case S_C1: case S_DRIVER0: case S_TEXTURE: case S_TEX_UBO: case S_IMG_UBO: case S_SSBO_UBO: break;
                default: g->bad_source = b.source; rc = gfail(g, GW_SOURCE); continue;
            }
            if (b.count != 1) { rc = gfail(g, GW_COUNT); break; }
            if (g->nb >= NBG) { rc = gfail(g, GW_TOOMANY); break; }
            g->b[g->nb] = b; g->bst[g->nb] = (uint8_t)st; g->nb++;
        }
        if (!rc && st == 0)
            for (uint32_t q = 0; q < h.input_count; q++) { uint32_t loc; memcpy(&loc, bytes + sizeof h + 32ull * h.binding_count + 4ull * q, 4); if (loc < 16) g->vs_inputs |= (uint16_t)(1u << loc); }
        if (!rc && h.c1_bytes && !t_regen) {   // [1.3 27.11] (a regen: the program has its blocks)
            const uint32_t room = (h.c1_bytes + 255) & ~255u;
            if (vkn_block_alloc(VKN_ARENA_STATIC, room, 256, &g->c1[st])) rc = gfail(g, GW_MODULE);
            else { memset(g->c1[st].cpu, 0, room); memcpy(g->c1[st].cpu, bytes + sizeof h + 32ull * h.binding_count + 4ull * h.input_count, h.c1_bytes); }
        }
        if (!rc) { nw[st] = h.spirv_bytes / 4; sbytes[st] = h.spirv_bytes; words[st] = malloc(h.spirv_bytes); if (words[st]) memcpy(words[st], bytes + off, h.spirv_bytes); else rc = gfail(g, GW_SPV); }
        if (!rc && st == 4 && etr_vkn_taalite_swap) {   // [5.7 2.12] DM_VK_NATIVE_TAALITE: =1 our module in place of the bundle's (its binding table fits), =2 beside it
            free(tl_alt); tl_alt = NULL; tl_nalt = 0;
            etr_vkn_taalite_swap(g->skey[4], bytes + sizeof h, h.binding_count, &words[4], &nw[4], &tl_alt, &tl_nalt, t_regen);
        }
        if (!rc && etr_vkn_view_spv_formats && nrf < NBG) nrf += etr_vkn_view_spv_formats(words[st], nw[st], rfb + nrf, rff + nrf, NBG - nrf);   // [С4/1 fast28] (set 0, before the set rewrite)
        for (int q = 0; !rc && q < nfit[st]; q++) {   // [2.13] before the set rewrite: the decorations are still the bundle's (set 0, its binding)
            const int f = etr_vkn_spv_fit_array(&words[st], &nw[st], fitb[st][q], fitc[st][q]);
            if (f < 0) { g->bad_key = g->key[k]; rc = gfail(g, GW_POOLS); }
            else if (f && !t_regen) atomic_fetch_add_explicit(&c_fit, 1, RLX);
        }
        if (!rc && nfit[st]) g->fitted = 1;
        free(bytes);
    }
    if (!rc && !(g->stages & 1)) rc = gfail(g, GW_BADHDR);   // a graphics program has a vertex stage
    vkn_heap *th = etr_vkn_tex_heap_any ? etr_vkn_tex_heap_any() : NULL, *sh = etr_vkn_samp_heap_any ? etr_vkn_samp_heap_any() : NULL;
    g->heaps = th && sh;
    g->pools = 0; for (int st = 0; st < 5; st++) if (npool[st]) g->pools = 1;   // [Р10 2.12]
    for (int st = 0; st < 5 && !rc; st++) {
        if (!words[st]) continue;
        if (npool[st] && !g->heaps) { rc = gfail(g, GW_NOHEAP); break; }   // [2.13] (one heap made, the other not yet: parked as well)
        if (etr_vkn_draw_spv_sets(words[st], nw[st], pbind[st], pset[st], npool[st], g->heaps ? 2 : 0) < 0) { rc = gfail(g, GW_SPV); break; }
        if (etr_vkn_spv_graphics) {
            uint32_t *o = NULL, a = 0;   // [4.8] the key and the bundle's SPIR-V size: the allow list of DM_VK_NATIVE_MEDIUMP=1
            const size_t k = etr_vkn_spv_graphics_key ? etr_vkn_spv_graphics_key(words[st], nw[st], (uint32_t)st, g->skey[st], sbytes[st], &a, &o)
                                                      : etr_vkn_spv_graphics(words[st], nw[st], (uint32_t)st, &a, &o);
            if (k && o) { free(words[st]); words[st] = o; nw[st] = k; g->applied |= a; if (!t_regen) atomic_fetch_add_explicit(&c_spv_rw, 1, RLX); }
        }
        pc16_stage(g, st, &words[st], &nw[st]);   // [3.7] block 8 -> push constants (after the chain: its final form)
        if (st == 4 && tl_alt) {   // [5.7 2.12] =2: our module through the same set rewrite and chain (it has no block 8); a failure: no verify
            uint32_t *o = NULL, a = 0;
            if (etr_vkn_draw_spv_sets(tl_alt, tl_nalt, pbind[4], pset[4], npool[4], g->heaps ? 2 : 0) < 0) { free(tl_alt); tl_alt = NULL; }
            else if (etr_vkn_spv_graphics_key) { const size_t k = etr_vkn_spv_graphics_key(tl_alt, tl_nalt, 4, g->skey[4], sbytes[4], &a, &o); if (k && o) { free(tl_alt); tl_alt = o; tl_nalt = k; } }
        }
        if (st == 4 && (etr_vkn_fsout_on() || etr_vkn_gbuf_on() || vkn_rp_wstore())) g->fs_outs = etr_vkn_fsout_mask(words[4], nw[4]);   // [5.3 30.11] DM_VK_NATIVE_FSOUT; [5.3b] DM_VK_NATIVE_GBUF; [5.3а] DM_VK_NATIVE_ONCHIP
        if ((st == 0 || st == 4) && etr_vkn_fsprog_on()) g->pf[st ? 1 : 0] = etr_vkn_fsprog_scan(words[st], nw[st]);   // [5.20 V0 1.12] (the module as it is made)
        g->mod[st] = vkn_module_create(words[st], nw[st]); g->spv_words += (uint32_t)nw[st];   // [3.3]
        if (!g->mod[st]) { rc = gfail(g, GW_MODULE); break; }
    }
    if (!rc && g->mod[3]) {   // [3.15 26.11] a pass-through culling geometry stage whose records nobody reads: out of the pipelines
        const uint32_t *cw[5]; for (int st = 0; st < 5; st++) cw[st] = words[st];
        {   // [3.15б 27.11] its word's uniform slot, before its bindings leave the layout (the compute cull reads the word at each draw)
            uint32_t us[NBG]; int nu = 0;
            for (int k = 0; k < g->nb && nu < NBG; k++) if (g->bst[k] == 3 && g->b[k].source == S_UNIFORM) us[nu++] = g->b[k].slot;
            g->nc_wslot = (uint8_t)etr_vkn_ncull_word_slot(us, nu);
            { const int vk = etr_vkn_ncull_vs_kind(g->skey[0]); g->nc_vsk = (uint8_t)(vk > 0 && vk < 256 ? vk : 0); }   // [5.15ж]
        }
        if (t_regen ? t_regen_gs : etr_vkn_tricull_program(cw, nw, g->skey[3]) == ETR_TC_DROP) {   // [1.3 27.11] (a regen: the first verdict)
            g->gs_mod = g->mod[3]; g->mod[3] = VK_NULL_HANDLE;
            // at =1 the stage never comes back: its bindings (the records s0, the compacted indices s1, its blocks) leave the set layout too -
            // nothing to resolve for them at each pre-pass draw; =2 keeps them for its frames with the stage
            if (etr_vkn_tricull_mode() == 1) {
                int o = 0; for (int k = 0; k < g->nb; k++) if (g->bst[k] != 3) { g->b[o] = g->b[k]; g->bst[o] = g->bst[k]; o++; }
                if (!t_regen) etr_vkn_tricull_note_bindings(g->nb - o);
                g->nb = (uint16_t)o;
            }
        }
    }
    if (!rc && g->mod[3] && etr_vkn_gsdead_applied()) {   // [2.5 28.11] a geometry stage that stays while s1 is 64 KB: its accesses to s1 removed (nobody reads s1)
        int bi = -1; for (int k = 0; k < g->nb; k++) if (g->bst[k] == 3 && g->b[k].source == S_STORAGE && g->b[k].slot == 1) { bi = k; break; }
        uint32_t *so = NULL; size_t sn = 0; const char *why = "";
        const int sr = bi < 0 ? 0 : etr_vkn_gsdead_sink(words[3], nw[3], g->b[bi].binding, &so, &sn, &why);
        if (sr > 0) {
            VkShaderModule m = vkn_module_create(so, sn);
            if (!m) rc = gfail(g, GW_MODULE);
            else { vkn_module_destroy(g->mod[3]); g->mod[3] = m; g->spv_words += (uint32_t)sn; g->spv_words -= (uint32_t)nw[3]; free(words[3]); words[3] = so; nw[3] = sn; so = NULL; }
        } else if (sr < 0) {
            static _Atomic int told; if (atomic_fetch_add(&told, 1) < 4)
                LOG(RED "[vkn] gsdead [2.5]: the geometry stage %016llx stays and its accesses to the compacted index buffer (binding %u) cannot be removed: %s - it writes past the 64 KB buffer",
                    (unsigned long long)g->skey[3], bi >= 0 ? g->b[bi].binding : 0u, why);
        }
        free(so);
        if (!t_regen) etr_vkn_gsdead_note_kept(sr);
    }
    {   // [1.4 27.11] the final VS: can anything see VertexIndex / BaseVertex (a vertexOffset changes both)? Not read / read but dead: no;
        // only into output locations: only when a later stage reads one (a geometry / tessellation stage: yes; the fragment stage: its
        // input locations); else (or unknown): yes. The pack's pre-pass VS put it only into outputs the dropped culling GS read (3.15).
        g->vb_vid = 1; g->vb_out = 0;
        uint64_t vl = 0; const int vi = !rc && words[0] ? etr_vkn_vb1_vs_vindex(words[0], nw[0], &vl) : ETR_VB1_VI_ANY;
        if (vi == ETR_VB1_VI_NONE || vi == ETR_VB1_VI_DEAD) g->vb_vid = 0;
        else if (vi == ETR_VB1_VI_OUT && !g->mod[1] && !g->mod[2] && !g->mod[3]) {
            g->vb_out = 1;   // (a draw with the dropped geometry stage back - DM_VK_NATIVE_TRICULL=2 - does not fold)
            if (!g->mod[4]) g->vb_vid = 0;
            else if (words[4] && etr_vkn_mrg_scan) {
                etr_mrg_scan_t fsc; memset(&fsc, 0, sizeof fsc);
                if (!etr_vkn_mrg_scan(words[4], nw[4], &fsc) && fsc.ok && fsc.in_end <= 32 && !(fsc.in_locs & vl)) g->vb_vid = 0;
            }
        }
        if (!rc) atomic_fetch_add_explicit(g->vb_vid ? &c_vb1_pvid : vi == ETR_VB1_VI_OUT ? &c_vb1_pout : &c_vb1_pok, 1, RLX);
    }
    // [5.4б 30.11] DM_VK_NATIVE_VSLITE (hle_etr_vkn_vslite.h): the vertex module without the outputs no later stage reads - every one but the
    // built-ins when the pipelines have no fragment stage (the pre-pass; the "в" writer's fragment stage reads none), else those the fragment
    // stage's inputs do not cover. Not with a tessellation / geometry stage, nor when DM_VK_NATIVE_TRICULL=2 brings the dropped one back
    // (it reads them). mod[0] becomes the light module; the merged VS (3.6б) and the compute form (4.3) keep the words they had.
    g->vsl = 0;
    if (!rc && words[0] && g->mod[0] && !g->mod[1] && !g->mod[2] && !g->mod[3] && !(g->gs_mod && etr_vkn_tricull_mode() != 1) &&
        etr_vkn_vslite_mode && etr_vkn_vslite_mode() && etr_vkn_vslite_rewrite) {
        uint64_t keep = 0;
        if (g->mod[4] && (!words[4] || !etr_vkn_vslite_fs_inputs || etr_vkn_vslite_fs_inputs(words[4], nw[4], &keep))) {
            if (!t_regen && etr_vkn_vslite_note_prog) etr_vkn_vslite_note_prog(1, ETR_VSL_E_FSIN, NULL, -1);
        } else {
            uint32_t *lw = NULL; size_t ln = 0; etr_vkn_vslite_res vr;
            int vrc = etr_vkn_vslite_rewrite(words[0], nw[0], keep, &lw, &ln, &vr), same = -1;
            if (vrc == ETR_VSL_DONE && etr_vkn_vslite_mode() == 2 && etr_vkn_vslite_same_position) same = etr_vkn_vslite_same_position(words[0], nw[0], lw, ln);
            if (vrc == ETR_VSL_DONE && same != 0) {
                const VkShaderModule lm = vkn_module_create(lw, ln);
                if (lm) { vkn_module_destroy(g->mod[0]); g->mod[0] = lm; g->spv_words += (uint32_t)ln; g->spv_words -= (uint32_t)nw[0]; g->vsl = g->mod[4] ? 2 : 1; }
                else vrc = ETR_VSL_E_BAD;   // (the full module stays)
            }
            free(lw);
            if (!t_regen && etr_vkn_vslite_note_prog) etr_vkn_vslite_note_prog(g->mod[4] != VK_NULL_HANDLE, vrc, &vr, same);
        }
    }
    uint32_t *pw[2] = {NULL, NULL}; size_t pn[2] = {nw[4], nw[0]};   // [4.3 28.11] the final FS / VS words of a program hle_etr_vkn_post.c wants by its fragment key
    if (!rc && words[0] && words[4] && etr_vkn_post_key_wanted && etr_vkn_post_key_wanted(g->skey[4])) {
        pw[0] = malloc(nw[4] * 4); pw[1] = malloc(nw[0] * 4);
        if (pw[0] && pw[1]) { memcpy(pw[0], words[4], nw[4] * 4); memcpy(pw[1], words[0], nw[0] * 4); } else { free(pw[0]); free(pw[1]); pw[0] = pw[1] = NULL; }
    }
    uint32_t *mw[2] = {NULL, NULL}; size_t mn[2] = {nw[0], nw[4]};   // [3.6б 27.11] the final VS / FS words, for the merged modules (after the set layout)
    if (!rc && mrg_want() && etr_vkn_mrg_rewrite) {   // [5.15 30.11] mrg_want; [5.4 30.11] (5.4's series need the merged modules too)
    mw[0] = words[0]; mw[1] = words[4]; words[0] = words[4] = NULL; }
    for (int st = 0; st < 5; st++) free(words[st]);
#define GB_RET(x) do { free(mw[0]); free(mw[1]); free(pw[0]); free(pw[1]); free(tl_alt); return (x); } while (0)
    if (rc) GB_RET(rc);
    pc16_drop_bindings(g);   // [3.7]
    // the bindings in binding order (the dynamic offsets of a bind follow it)
    for (int i = 1; i < g->nb; i++) {
        const xbind t = g->b[i]; const uint8_t ts = g->bst[i]; int j = i - 1;
        while (j >= 0 && g->b[j].binding > t.binding) { g->b[j + 1] = g->b[j]; g->bst[j + 1] = g->bst[j]; j--; }
        g->b[j + 1] = t; g->bst[j + 1] = ts;
    }
    for (int i = 1; i < g->nb; i++) if (g->b[i].binding == g->b[i - 1].binding) GB_RET(gfail(g, GW_BADHDR));
    pc16_mark_bindings(g);   // [3.7]
    for (int i = 0; i < g->nb; i++) { g->ifmt[i] = 0; for (int k = 0; k < nrf; k++) if (g->b[i].source == S_IMG_UBO && rfb[k] == g->b[i].binding) g->ifmt[i] = rff[k]; }   // [С4/1 fast28]
    // dynamic descriptors up to the device's limits, the per-draw blocks first
    uint32_t du = 0, ds = 0;
    for (int pr = 0; pr < 3; pr++)
        for (int i = 0; i < g->nb; i++) {
            const xbind *b = &g->b[i];
            if (g->dyn[i] || dyn_prio(g, i) != pr) continue;
            if (b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && is_dyn_ubo_src(b->source) && du < g_dyn_ubo) { g->dyn[i] = 1; du++; }
            else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && is_dyn_ssbo_src(b->source) && ds < g_dyn_ssbo) { g->dyn[i] = 1; ds++; }
        }
    g->ndyn = (uint8_t)(du + ds);
    VkDescriptorSetLayoutBinding lb[NBG];
    for (int i = 0; i < g->nb; i++) {
        VkDescriptorType t = (VkDescriptorType)g->b[i].type;
        if (g->dyn[i]) t = t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
        g->vt[i] = t;
        lb[i] = (VkDescriptorSetLayoutBinding){.binding = g->b[i].binding, .descriptorType = t, .descriptorCount = 1, .stageFlags = k_vkst[g->bst[i]]};
    }
    {   // [ubo 29.11] per-stage / per-set uniform and storage buffer counts against the device (Mali / PowerVR may report fewer than Adreno)
        uint32_t su[5] = {0}, ss[5] = {0}, tu = 0, ts = 0; int over = 0;
        for (int i = 0; i < g->nb; i++) {
            const VkDescriptorType t = g->vt[i]; const int s = g->bst[i] < 5 ? g->bst[i] : 4;
            if (t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) { su[s]++; tu++; }
            else if (t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) { ss[s]++; ts++; }
        }
        for (int s = 0; s < 5; s++) over |= (g_ps_ubo && su[s] > g_ps_ubo) || (g_ps_ssbo && ss[s] > g_ps_ssbo);
        over |= (g_set_ubo && tu > g_set_ubo) || (g_set_ssbo && ts > g_set_ssbo);
        if (over && !t_regen) {
            atomic_fetch_add_explicit(&c_lim_over, 1, RLX);
            if (atomic_fetch_add(&g_lim_told, 1) < 4) LOG(RED "[vkn] draw [ubo 29.11]: program %016llx passes the device's buffer counts (uniform VS %u FS %u, per set %u; storage per set %u; device per stage %u / %u, per set %u / %u)",
                (unsigned long long)(g->skey[4] ? g->skey[4] : g->skey[0]), su[0], su[4], tu, ts, g_ps_ubo, g_ps_ssbo, g_set_ubo, g_set_ssbo);
        }
    }
    const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = g->nb, .pBindings = lb};
    if (vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g->dsl)) GB_RET(gfail(g, GW_LAYOUT));
    if (g->heaps) { g->hl[0] = vkn_heap_layout(th); g->hl[1] = vkn_heap_layout(sh); }
    VkDescriptorSetLayout sets[3] = {g->heaps ? g->hl[0] : g->dsl, g->heaps ? g->hl[1] : VK_NULL_HANDLE, g->dsl};
    VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = g->heaps ? 3 : 1, .pSetLayouts = sets};
    if (pc16_on()) { pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &k_pc_range; }   // [3.7] every graphics layout the same range (compatible)
    if (vkCreatePipelineLayout(d->dev, &pi, NULL, &g->pl)) GB_RET(gfail(g, GW_LAYOUT));
    g->post = 0;
    if (pw[0] && etr_vkn_post_program) {   // [4.3 28.11] its compute form on the same bindings (the pipelines are built here, on the build thread)
        const etr_vkn_post_prog pp = {.prog = g, .fs_key = g->skey[4], .vs_key = g->skey[0], .fs = pw[0], .vs = pw[1], .nfs = pn[0], .nvs = pn[1], .lb = lb, .nlb = g->nb, .heaps = g->heaps,
                                      .hl = {g->hl[0], g->hl[1]}, .other_stages = g->mod[1] || g->mod[2] || g->mod[3] || g->gs_mod, .fs_push = (g->pc_st >> 4) & 1, .vs_inputs = g->vs_inputs};
        g->post = (uint8_t)(etr_vkn_post_program(&pp) == 1);
    }
    g->tlv = 0;
    if (tl_alt && etr_vkn_taalite_program) {   // [5.7 2.12] DM_VK_NATIVE_TAALITE=2: our module's compute form on the program's bindings
        const etr_vkn_post_prog tp = {.prog = g, .fs_key = g->skey[4], .vs_key = g->skey[0], .fs = tl_alt, .vs = NULL, .nfs = tl_nalt, .nvs = 0, .lb = lb, .nlb = g->nb, .heaps = g->heaps,
                                      .hl = {g->hl[0], g->hl[1]}, .other_stages = g->mod[1] || g->mod[2] || g->mod[3] || g->gs_mod, .fs_push = (g->pc_st >> 4) & 1, .vs_inputs = g->vs_inputs};
        g->tlv = (uint8_t)(etr_vkn_taalite_program(&tp) == 1);
    }
    free(tl_alt); tl_alt = NULL;
    free(pw[0]); free(pw[1]);
    mrg_build(g, mw[0], mn[0], mw[1], mn[1]);   // [3.6б 27.11] (frees the words)
    return 0;
#undef GB_RET
}
// [2.13] what a build left in a program it gave up on for want of the heaps (gbuild stops in the bundle loop or before the modules: only
// the c1 blocks, the bindings and the stage facts are filled), so the next build starts from nothing
static void greset(gprog *g) {
    if (g->mrg.vs) vkn_module_destroy(g->mrg.vs);   // [3.6б 27.11] (before the stages: fs may be the program's own module)
    if (g->mrg.fs && g->mrg.fs != g->mod[4]) vkn_module_destroy(g->mrg.fs);
    memset(&g->mrg, 0, sizeof g->mrg);
    for (int st = 0; st < 5; st++) { if (g->c1[st].cpu) vkn_block_free(&g->c1[st]); memset(&g->c1[st], 0, sizeof g->c1[st]); if (g->mod[st]) { vkn_module_destroy(g->mod[st]); g->mod[st] = VK_NULL_HANDLE; } }
    if (g->gs_mod) { vkn_module_destroy(g->gs_mod); g->gs_mod = VK_NULL_HANDLE; }   // [3.15]
    g->vsl = 0;   // [5.4б]
    g->nb = 0; g->heaps = g->ndyn = g->stages = g->pool3d = g->fitted = g->pools = 0; g->vs_inputs = 0; g->applied = 0; g->why = 0; g->bad_source = 0; g->bad_key = 0;
    g->pc_st = g->pc_left = g->pc_would = g->ring16 = 0; memset(g->pc_why, 0, sizeof g->pc_why); g->pc_moved = g->pc_sel = 0;   // [3.7]
    memset(g->dyn, 0, sizeof g->dyn); memset(g->skey, 0, sizeof g->skey);
    g->spv_words = 0;   // [3.3]
}
// [1.3 27.11] DM_VK_NATIVE_SPV_KEEP=0 (default): a ready program's modules (its stages, the dropped culling stage, the merged VS / FS)
// become tokens of the module store (vkn_smod.h). The store holds the real modules in its budget (DM_VK_NATIVE_SPV_MB, least recently
// used out) and, when a pipeline build needs a dropped one, asks gregen: the worker builds the program again on a scratch copy (the
// same bundles from the pack, the same chain) and hands each module to its token; the store checks the words' hash against the first
// build. Everything else keeps using g->mod[] / gs_mod / mrg as before (a token is the module's identity). =1: nothing of this.
enum { GSLOTS = 8 };
static void gslots(gprog *g, VkShaderModule *sl[GSLOTS]) {
    for (int i = 0; i < 5; i++) sl[i] = &g->mod[i];
    sl[5] = &g->gs_mod; sl[6] = &g->mrg.vs; sl[7] = &g->mrg.fs;
}
static _Atomic uint64_t c_rg_n, c_rg_fail, c_rg_odd;
static int gregen(void *ctx);
static void gadopt(gprog *g) {
    if (!vkn_smod_adopt || !vkn_smod_keep || vkn_smod_keep() == 1) return;
    VkShaderModule *sl[GSLOTS], from[GSLOTS], to[GSLOTS]; int n = 0;
    gslots(g, sl);
    for (int i = 0; i < GSLOTS; i++) {
        const VkShaderModule m = *sl[i]; if (!m) continue;
        int k = 0; while (k < n && from[k] != m) k++;   // (the merged FS may be the program's own FS module: one token)
        if (k == n) { from[n] = m; to[n] = vkn_smod_adopt(m, gregen, g); n++; }
        if (to[k]) *sl[i] = to[k];
    }
}
static int gregen_now(gprog *g) {   // the worker thread
    const vkn_dev *d = vkn_device();
    gprog *s = calloc(1, sizeof *s);
    if (!s || !d) { free(s); return -1; }
    s->prog = g->prog; memcpy(s->key, g->key, sizeof s->key); s->nkeys = g->nkeys;
    t_regen = 1; t_regen_gs = g->gs_mod != VK_NULL_HANDLE; const int r = gbuild(s); t_regen = 0;
    int rc = r ? -2 : 0;
    VkShaderModule *ls[GSLOTS], *ss[GSLOTS], given[GSLOTS], tok[GSLOTS], handed[GSLOTS]; int ng = 0, nh = 0;
    gslots(g, ls); gslots(s, ss);
    // slot by slot: a slot both builds have goes to its token; one the regen lacks stays without its module (counted: "another shape";
    // a build that needs it fails, the others go on - e.g. a switch changed since the first build)
    for (int i = 0; i < GSLOTS && !r; i++) {
        const VkShaderModule t = *ls[i], m = *ss[i];
        if (!t && !m) continue;
        if (!t || !m) { if (t) rc = -3; continue; }
        int k = 0; while (k < ng && tok[k] != t) k++;
        if (k < ng) { if (given[k] != m) rc = -3; continue; }              // (one token twice: the same module twice - the merged FS)
        int dup = 0; for (int q = 0; q < ng; q++) dup |= given[q] == m;    // (one module for two tokens)
        if (dup) { rc = -3; continue; }
        tok[ng] = t; given[ng] = m; ng++;
        if (vkn_smod_is_token && vkn_smod_is_token(t)) { (void)vkn_smod_refill(t, m); handed[nh++] = m; }   // (refill takes m in every case)
    }
    if (rc == -3) atomic_fetch_add_explicit(&c_rg_odd, 1, RLX);
    for (int i = 0; i < GSLOTS; i++) for (int q = 0; q < nh; q++) if (*ss[i] == handed[q]) *ss[i] = VK_NULL_HANDLE;   // the tokens' now
    if (s->mrg.fs && s->mrg.fs == s->mod[4]) s->mrg.fs = VK_NULL_HANDLE;   // (the rest goes with the scratch: greset)
    greset(s);
    if (s->pl_c) vkDestroyPipelineLayout(d->dev, s->pl_c, NULL);   // [3.6б-2] the merged pipelines' layout (the predicate set: shared, not the scratch's)
    if (s->pl) vkDestroyPipelineLayout(d->dev, s->pl, NULL);
    if (s->dsl) vkDestroyDescriptorSetLayout(d->dev, s->dsl, NULL);
    free(s);
    atomic_fetch_add_explicit(r ? &c_rg_fail : &c_rg_n, 1, RLX);
    return r ? rc : 0;   // (another shape: what matched is handed; the store fails only a build that needs a missing one)
}
typedef struct rgq { gprog *g; int done, rc; struct rgq *next; } rgq;
static rgq *g_rgq;   // under g_mu: regens asked of the worker (before its queue)
static int gregen(void *ctx) {   // a pipeline builder's thread (a draw, the warm-up)
    gprog *g = (gprog *)ctx;
    if (t_gworker) return gregen_now(g);
    rgq q = {g, 0, 0, NULL};
    pthread_mutex_lock(&g_mu);
    q.next = g_rgq; g_rgq = &q; pthread_cond_broadcast(&g_cv);
    while (!q.done) pthread_cond_wait(&g_done_cv, &g_mu);
    pthread_mutex_unlock(&g_mu);
    return q.rc;
}
static int heaps_exist(void) { return etr_vkn_tex_heap_any && etr_vkn_samp_heap_any && etr_vkn_tex_heap_any() && etr_vkn_samp_heap_any(); }
void etr_vkn_warm_prog_ready(const void *gprog) __attribute__((weak));   // [3.3 26.11] hle_etr_vkn_warm.c (a link without it: no warm-up)
static void gwork(gprog *g) {
    const uint64_t t0 = vkn_now_ns();
    const int r = gbuild(g);
    if (r < 0 && (g->why == GW_NOHEAP || g->why == GW_TRANSIENT)) {   // [2.13] parked: gwait queues it again once both heaps exist (the program is not failed for good)
        // [5.5f.6 / review 18] a bundle the storage could not give now (EIO / ENOMEM / EINTR ...): parked the same way, built again at a draw
        // 0.2 s later (doubling up to 12.8 s while it keeps failing) - was failed for the run (its draws dropped until a restart)
        const int tr = g->why == GW_TRANSIENT;
        greset(g); if (!tr) atomic_fetch_add_explicit(&c_parked, 1, RLX);
        atomic_store_explicit(&g->retry_ns, tr ? vkn_now_ns() + (200000000ull << (g->tries < 6 ? g->tries++ : 6)) : 0, RLX);
        atomic_fetch_add_explicit(&c_build_ns, vkn_now_ns() - t0, RLX);
        atomic_store_explicit(&g->state, GP_PARKED, memory_order_release);
        return;
    }
    const int st = r > 0 ? GP_NOTGFX : r < 0 ? GP_FAILED : GP_READY;
    if (st == GP_READY) { atomic_fetch_add_explicit(&c_ready, 1, RLX); if (g->pool3d) atomic_fetch_add_explicit(&c_pool3d, 1, RLX); if (g->fitted) atomic_fetch_add_explicit(&c_fit_progs, 1, RLX); pc16_account(g); }
    else if (st == GP_NOTGFX) atomic_fetch_add_explicit(&c_notgfx, 1, RLX);
    else {
        const uint64_t n = atomic_fetch_add_explicit(&c_gfailed, 1, RLX);
        if (n < 8) {
            char src[24] = ""; if (g->why == GW_SOURCE) snprintf(src, sizeof src, " %u", g->bad_source);
            LOG(RED "[vkn] draw: graphics program %p not usable: %s%s (bundle %016llx; its draws are dropped)", g->prog, k_gwhy[g->why], src, (unsigned long long)g->bad_key);
        }
    }
    atomic_fetch_add_explicit(&c_build_ns, vkn_now_ns() - t0, RLX);
    if (st == GP_READY) gadopt(g);   // [1.3 27.11] (before the warm-up and the draws see its modules)
    if (st == GP_READY && etr_vkn_warm_prog_ready) etr_vkn_warm_prog_ready(g);   // [3.3 26.11] before the publish: no draw builds a pipeline of it earlier
    atomic_store_explicit(&g->state, st, memory_order_release);
}
static void *gworker(void *arg) {
    (void)arg;
    t_gworker = 1;   // [1.3 27.11]
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (g_qt == g_qh && !g_rgq) { g_busy = 0; pthread_cond_broadcast(&g_done_cv); pthread_cond_wait(&g_cv, &g_mu); }
        if (g_rgq) {   // [1.3 27.11] a regen first: a pipeline build waits for it
            rgq *q = g_rgq; g_rgq = q->next;
            pthread_mutex_unlock(&g_mu);
            const int rc = gregen_now(q->g);
            pthread_mutex_lock(&g_mu); q->rc = rc; q->done = 1; pthread_cond_broadcast(&g_done_cv); pthread_mutex_unlock(&g_mu);
            continue;
        }
        gprog *g = g_q[g_qt++ % Q_N]; g_busy = 1;
        pthread_mutex_unlock(&g_mu);
        gwork(g);
        pthread_mutex_lock(&g_mu); pthread_cond_broadcast(&g_done_cv); pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}
void etr_vkn_draw_drain(void) {
    pthread_mutex_lock(&g_mu);
    while (g_qt != g_qh || g_busy) pthread_cond_wait(&g_done_cv, &g_mu);
    pthread_mutex_unlock(&g_mu);
}
static int gwait(const gprog *gc) {   // a draw before its program is built waits for it (counted)
    gprog *g = (gprog *)(uintptr_t)gc;
    int s = atomic_load_explicit(&g->state, memory_order_acquire);
    if (s == GP_PARKED) {   // [2.13] the heaps came after its build: queued again (one caller wins), then waited for like any queued program
        const uint64_t ra = atomic_load_explicit(&g->retry_ns, RLX);   // [5.5f.6] a temporary read failure: not before its time
        if (ra ? vkn_now_ns() < ra : !heaps_exist()) return GP_QUEUED;   // (still none: the draw is dropped as "program pending")
        int want = GP_PARKED;
        if (atomic_compare_exchange_strong_explicit(&g->state, &want, GP_QUEUED, memory_order_acq_rel, memory_order_acquire)) {
            pthread_mutex_lock(&g_mu);
            if (g_qh - g_qt < Q_N) { g_q[g_qh++ % Q_N] = g; atomic_fetch_add_explicit(&c_unparked, 1, RLX); pthread_cond_signal(&g_cv); }
            else { atomic_store_explicit(&g->state, GP_FAILED, RLX); atomic_fetch_add_explicit(&c_qlost, 1, RLX); }
            pthread_mutex_unlock(&g_mu);
        }
        s = atomic_load_explicit(&g->state, memory_order_acquire);
    }
    if (s != GP_QUEUED) return s;
    const uint64_t t0 = vkn_now_ns(); atomic_fetch_add_explicit(&c_wait, 1, RLX);
    pthread_mutex_lock(&g_mu);
    while ((s = atomic_load_explicit(&g->state, memory_order_acquire)) == GP_QUEUED) {
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 2;
        if (pthread_cond_timedwait(&g_done_cv, &g_mu, &ts)) break;
    }
    pthread_mutex_unlock(&g_mu);
    atomic_fetch_add_explicit(&c_wait_ns, vkn_now_ns() - t0, RLX);
    return s;
}
typedef uint8_t (*fn_pset)(void *, int, const NVNshaderData *);
static fn_pset o_pset;
static uint8_t w_pset(void *p, int n, const NVNshaderData *sd) {
    const uint8_t ok = o_pset ? o_pset(p, n, sd) : 0;
    if (!ok || !p || !sd || n <= 0) return ok;
    atomic_fetch_add_explicit(&c_progs, 1, RLX);
    gprog *g = calloc(1, sizeof *g);
    if (!g) { pm_put(p, NULL); return ok; }
    g->prog = p; atomic_store_explicit(&g->state, GP_QUEUED, RLX);
    for (int i = 0; i < n && i < 6; i++) {
        char hex[17];
        if (sd[i].control && !xbg_shader_control_key(sd[i].control, hex)) g->key[g->nkeys++] = strtoull(hex, NULL, 16);
    }
    pthread_mutex_lock(&g_mu);
    if (g_qh - g_qt < Q_N) { g_q[g_qh++ % Q_N] = g; atomic_fetch_add_explicit(&c_queued, 1, RLX); pthread_cond_signal(&g_cv); }
    else { atomic_store_explicit(&g->state, GP_FAILED, RLX); atomic_fetch_add_explicit(&c_qlost, 1, RLX); }
    pthread_mutex_unlock(&g_mu);
    pm_put(p, g);   // (a program set again: the new object replaces the old one, which stays alive - a pipeline may still name its layout)
    return ok;
}

// ---------------------------------------------------------------- per context
enum { OV_N = 16, RING_BYTES = 1u << 20, SC_BITS = 12, SC_N = 1 << SC_BITS, DP_MAX = 64, DP_SETS = 256, NDYN = 48, NVB = 16 };
typedef struct { uint64_t k1, k2; VkDescriptorSet set; } scache;
// [3.7] pc_only: every update of addr in this recording was (offset 0, 16 bytes) = pc; at =1 the copy (cpu, buf, off) is made only when
// a reader of the block needs it (cpu NULL = not made; the next such update drops it), the push constants read pc
typedef struct { uint64_t addr, size; VkBuffer buf; uint64_t off; uint8_t *cpu; uint8_t pc[16]; uint8_t pc_only; } ovl;
typedef struct { VkDescriptorType t; VkBuffer buf; uint64_t off, range; VkImageView view; VkSampler samp; VkImageLayout layout; uint32_t dyn; uint8_t dynamic; uint64_t gen;
                 const uint8_t *src; uint32_t room; uint32_t th; uint32_t back; } rdesc;   // [5.15б 30.11] back: bytes from its pool's start to a dynamic block (with room: the pool around it; 0 = unknown)   // [3.6б-2] th: a sampled texture's NVN handle (the bindless record word)   // [3.6б] room: bytes from a dynamic block's offset to its buffer's end as far as known (0 = unknown)   // [3.7] src: the CPU bytes a buffer descriptor names (=2 compares)
// [3.14] what resolving one binding did besides its descriptor: vol = never reuse it (a ring copy, a driver block, an overlay, a placeholder);
// k = counters to bump again when the memo gives it (K id + 1); tex 1 = a storage image written (stamp), 2 = a sampled image (stale check);
// sink = the zeroed storage block of the recording
typedef struct { uint8_t vol, sink, tex, k[3], asp; uint32_t t; vkn_img *im; } rinfo;   // [5.8] asp: the aspects a sampled depth target's view samples (0 = not looked up)
typedef struct { uint64_t a, b, c; } bin;   // a binding's inputs
// [5.15е] struct { int armed, pool, pw, rr; uint64_t lo, hi; } t_s0; -> t_D (dtls)   // [dl 28.11] SET0FAST: what resolve_one / buf_desc saw (the rebase's facts)
typedef struct memo {
    const struct gprog *g; VkDescriptorSetLayout dsl; uint64_t rec, mgen, tgen, sgen, used; VkDescriptorSet set; uint32_t cap; int ok;
    // [5.15б 30.11] the memo's WINDOW set (REC1's rule): valid while wok and no binding changed what the window set holds (s0_run clears
    // wok), for the set generation wsg and the windowed blocks / window sizes it was made for
    VkDescriptorSet wset; uint64_t wsg, wmask, wsig; int wok;
    uint64_t mkey, sink_rec;   // [dl 28.11] SET0FAST (hle_etr_vkn_set0.inc): the material key of the memo; the recording its sink descriptors belong to
    bin *in; rdesc *d; rinfo *ri;
} memo;
typedef struct dctx {
    VkCommandBuffer cb;                                 // the recording this state belongs to
    uint64_t rid;                                       // [С4/1 26.11] + its serial (the ring of 2 gives cb back every other recording)
    etr_vkn_range vb[NVB]; uint8_t restart; uint32_t rindex;   // BindVertexBuffers, SetPrimitiveRestart (on, the engine's index)
    const struct gprog *opening;                        // [хвосты 26.11] the program of the draw whose etr_vkn_rec_inside_pass runs (pass names)
    ovl ov[OV_N]; uint32_t nov, ov_next; uint64_t ov_gen;   // UpdateUniformBuffer copies of this recording
    vkn_block ring; uint64_t ring_used;                 // per-draw bytes (16-byte blocks, driver blocks, copies)
    // bound in cb
    VkPipelineLayout set_pl; VkDescriptorSet set; uint32_t ndyn, dyn[NDYN]; int heaps;
    VkPipelineLayout wb_pl, wb_spl; VkDescriptorSet wb_set; uint32_t wb_dyn; int wb_ok;   // [5.13 30.11] the "в" writer's set at si + 1 (wb_bind)
    VkBuffer vbb[NVB]; uint64_t vbo[NVB]; uint32_t vbm; int null_vb; VkBuffer ibb; uint64_t ibo; int ibt;
    uint32_t ly_vtx, ly_decl, ly_fold; uint16_t ly_st[NVB];   // [1.4 27.11] the last vertex layout: declared streams, foldable ones, strides
    VkBuffer sh_vbb[NVB]; uint64_t sh_vbo[NVB]; uint32_t sh_vbm;   // [1.4 27.11] DM_VK_NATIVE_VB1=2: what =1 would have bound in cb
    VkBuffer sh_ibb; uint64_t sh_ibo; int sh_ibt;   // [5.12 30.11] DM_VK_NATIVE_IB1=2: the index buffer =1 would have bound in cb
    VkCommandBuffer z_cb; VkRenderPass z_rp;        // [5.11 30.11] DM_VK_NATIVE_CEIL 0x400: the pass whose zero draws bound all once (in cb)
    // the fast path: the last draw's inputs
    const gprog *f_g; uint64_t f_gen, f_ovg; float f_w, f_h; int f_ok; VkDescriptorSet f_set; uint32_t f_ndyn, f_dyn[NDYN];
    // driver blocks (source 5) of this recording, by NVN stage
    vkn_block drv[5]; uint64_t drv_gen[5];
    // [С4/1 fast28] the zeroed block of this recording for storage blocks without a resource (DM_VK_NATIVE_ZEROSINK)
    VkBuffer sink_buf; uint64_t sink_off; int sink_ok;
    // the set cache
    scache *sc; uint32_t nsc; VkDescriptorPool dp[DP_MAX]; uint32_t ndp;
    // [3.14] the memo of the program sets (by content), the recording / set generations it checks, the lookup cache, the support block
    memo mm[16]; uint64_t mm_rec, mm_tick, sgen;
    etr_vkn_lk lk;
    float sup_w, sup_h; vkn_block sup_b; int sup_ok;
    struct memo *last_m;                  // [3.14] the memo of this draw's program set (the feedback census reads its images); NULL = none
    uint64_t mg_now, w_gen;   // [3.14] the map generation of this draw; the generation of the word windows below
    uint64_t w_lo[4], w_hi[4]; uint32_t w_n, w_next;   // [3.14б 27.11] the pool ranges the last uniform words were read from (ubo_word; С11: one window thrashed between
                                                       // the blocks of the two stages in different pools - ~9 lookups a draw)
    struct { VkDescriptorSet set, wset; uint64_t sgen, mask, wsig; } wc[64];   // [3.6б 27.11] the window sets of this context's sets (by set, generation, windowed blocks);
                                                                             // [5.15б 30.11] wsig: REC1's window sizes (0: the merge's rule)
    // [mrg3 27.11] the merged pipelines of this context's draws by the draw's key (the merge's lookup asked the shared table, built its
    // source, took the writer module's lock every draw): found once, then a compare of the key; mpc_gen: vkn_pso_gen at the fill
    struct { vkn_pso_key k; VkPipeline p; uint32_t gen; } mpc[64];
    // [mrg3 27.11] programs whose draws end alone (hle_etr_vkn_merge.h "lone programs"): by the program's merge facts, direct-mapped
    struct { const void *mp; uint16_t alone, skip, back; } lon[128];
    uint32_t mx_n;   // [mrg3 27.11] draws given merge facts (the census hash of their sets: 64 of every 512)
    // [5.15 30.11] DM_VK_NATIVE_REC1 (hle_etr_vkn_rec1.h): the anchor - the draw whose window set is bound at si with its dynamic offsets (at
    // =2 the shadow of what =1 would have bound) - and its recording; the record chunk (ring bytes for ETR_R1_CHUNK records of r1_stride,
    // bound at ETR_MRG_REC_BINDING; at =2 only its place is counted) and its recording (r1_rok); draws seen (1 of 64 timed)
    etr_vkn_pkt r1a; etr_vkn_mx r1ax; int r1_ok; VkCommandBuffer r1_cb; uint64_t r1_rid;
    VkBuffer r1_rb; uint64_t r1_ro; uint8_t *r1_rc; uint32_t r1_stride, r1_j, r1_cap; VkCommandBuffer r1_rcb; uint64_t r1_rrid; int r1_rok;
    uint32_t r1_tn;
    // [5.15б 30.11] the window base: the slack below the anchor's blocks (adaptive: binds for "below" / "past" of windowed blocks since the
    // last step), the anchor's descriptor signatures (1 anchor of 4: the census of what made a window set differ), its descriptors (the
    // first logged pairs only)
    uint32_t r1_back, r1_an; uint16_t r1_nb, r1_na; uint8_t r1_bk_init, r1_sig_ok; uint32_t r1_signd; struct r1sig *r1_sig; rdesc *r1_ad; const struct gprog *r1_sg;
    // [5.16 30.11] DM_VK_NATIVE_RUNS (hle_etr_vkn_rec1.h): the open series - rn_n commands at rn_buf + rn_off (stride 20: the counter's records
    // when rn_fold, else the command area of the record chunk, rn_cpu its first command's words), its recording and merged pipeline (at =2
    // the shadow of =1's series: nothing deferred); r1_cc / r1_co: the command area of the current record chunk (CPU / offset in r1_rb)
    struct r1tc *r1tc; struct r1hc *r1hc;   // [5.15г] DM_VK_NATIVE_REC1_S0: the texture cache, the heap answers (made on first use)
    uint32_t rn_n; int rn_fold, rn_bk, rn_wr; VkCommandBuffer rn_cb; uint64_t rn_rid; VkBuffer rn_buf; uint64_t rn_off; const uint32_t *rn_cpu; VkPipeline rn_pipe;
    uint8_t *r1_cc; uint64_t r1_co;
    // [5.15е 1.12] were thread-locals (a context records on one thread at a time; the leaves that read them have c - no TLSDESC call)
    struct { int armed, pool, pw, rr; uint64_t lo, hi; } s0t;   // t_s0 [dl 28.11] SET0FAST: what resolve_one / buf_desc saw (the rebase's facts)
    int uw_quiet;                                               // t_uw_quiet: the word reads are not counted (the dump, a binding bin_of counted)
    r1_bda_ent bda_cache[32];                                   // r1_dev_of: device addresses of pool buffers (one map generation)
    struct vlay *vly;                                           // [5.15д] the layout plans of (program, vertex layout) (made on first use, VLY_N)
    int draw_ctx;                                               // t_draw_ctx [pic29]: the context whose draw resolve() runs (set before every resolve)
    uint64_t k[K_N] __attribute__((aligned(64)));   // the per-draw counters of this context (one writer)
} dctx;
static dctx g_dc[CTX_N];
#define KA(cx, name, v) kadd((cx), K_##name, (uint64_t)(v))
static inline void kadd(dctx *c, int k, uint64_t v) { __atomic_store_n(&c->k[k], __atomic_load_n(&c->k[k], __ATOMIC_RELAXED) + v, __ATOMIC_RELAXED); }
static uint64_t g_kf[CTX_N][K_N]; static pthread_mutex_t g_kf_mu = PTHREAD_MUTEX_INITIALIZER;
static void kfold(void) {   // the contexts' counters into the totals (what moved since the last fold)
    pthread_mutex_lock(&g_kf_mu);
    for (int i = 0; i < CTX_N; i++)
        for (int k = 0; k < K_N; k++) { const uint64_t v = __atomic_load_n(&g_dc[i].k[k], __ATOMIC_RELAXED); if (v != g_kf[i][k]) { atomic_fetch_add_explicit(k_tot[k], v - g_kf[i][k], RLX); g_kf[i][k] = v; } }
    pthread_mutex_unlock(&g_kf_mu);
}
#define LK(cx) (g_fast ? &(cx)->lk : (etr_vkn_lk *)NULL)
static const uint8_t *ctx_ptr(int i) { if (i >= ETR_CTX_GAME) return etr_ctx_engine(i); return g_base ? (const uint8_t *)(uintptr_t)__atomic_load_n((const uint64_t *)(g_base + CTX_GLOBALS + 8 * i), __ATOMIC_ACQUIRE) : NULL; }
static void dc_new_recording(dctx *c, VkCommandBuffer cb) {
    c->cb = cb; memset(c->vb, 0, sizeof c->vb); c->restart = 0; c->rindex = 0; c->opening = NULL; c->nov = 0; c->ov_next = 0; c->ov_gen++;
    c->set_pl = VK_NULL_HANDLE; c->set = VK_NULL_HANDLE; c->ndyn = 0; c->heaps = 0; c->vbm = 0; c->sh_vbm = 0; c->null_vb = 0; c->ibb = VK_NULL_HANDLE; c->f_ok = 0;
    c->sh_ibb = VK_NULL_HANDLE; c->z_cb = VK_NULL_HANDLE;   // [5.12] [5.11]
    memset(c->drv_gen, 0, sizeof c->drv_gen);
    c->sink_ok = 0;   // [С4/1 fast28]
    c->wb_ok = 0;     // [5.13 30.11]
    c->r1_ok = 0; c->r1_rok = 0;   // [5.15 30.11] (the anchor and the record chunk belong to the old recording)
    if (c->rn_n && runs_mode()) etr_vkn_runs_note((int)(c - g_dc), ETR_RN_S_LOST, c->rn_n);   // [5.16] (a series of a recording whose pass never ended: none expected)
    c->rn_n = 0;
    c->mm_rec++;      // [3.14] the memo's ring-backed descriptors (sink, copies) belong to the old recording
}
// [P3] recorder `to` goes on where `from` stands, in buffer cb / recording serial rid: the engine's bindings of this recording (vertex buffers,
// primitive restart, UpdateUniformBuffer copies) are kept / copied, everything bound in a command buffer starts again
void etr_vkn_draw_fork(int from, int to, void *cbv, uint64_t rid) {
    const VkCommandBuffer cb = (VkCommandBuffer)cbv;
    if (from < 0 || from >= CTX_N || to < 0 || to >= CTX_N) return;
    dctx *s = &g_dc[from], *d = &g_dc[to];
    etr_vkn_range vb[NVB]; memcpy(vb, s->vb, sizeof vb);
    const uint8_t restart = s->restart; const uint32_t rindex = s->rindex, nov = s->nov, ovn = s->ov_next;
    if (from != to) memcpy(d->ov, s->ov, sizeof d->ov);
    ovl keep[OV_N]; if (from == to) memcpy(keep, s->ov, sizeof keep);
    dc_new_recording(d, cb);
    memcpy(d->vb, vb, sizeof vb); d->restart = restart; d->rindex = rindex;
    if (from == to) memcpy(d->ov, keep, sizeof keep);
    d->nov = nov; d->ov_next = ovn;
    d->rid = rid;
}
// the recorder, its context index and our state of the current recording; NULL = not a context buffer (the HLE's)
static dctx *dc_of(void *nvn_cb, etr_vkn_rec **rp, int *ip, VkCommandBuffer *cbp) {
    etr_vkn_rec *r = etr_vkn_rec_cur(nvn_cb); if (!r) return NULL;
    const int i = etr_vkn_rec_ctx_index(r); if (i < 0 || i >= CTX_N) return NULL;
    const VkCommandBuffer cb = etr_vkn_rec_cb(r); if (!cb) return NULL;
    dctx *c = &g_dc[i];
    const uint64_t rid = etr_vkn_ops_rec_serial(r);
    if (c->cb != cb || (c->rid != rid && etr_vkn_ops_rec_keyed())) {   // [С4/1 26.11] crash27: a new recording, also on the same VkCommandBuffer
        if (c->cb == cb) atomic_fetch_add_explicit(&c_rec_reuse, 1, RLX);
        dc_new_recording(c, cb); c->rid = rid;
        if (etr_vkn_state_new_recording) etr_vkn_state_new_recording(i);   // 2.2's bound pipeline / dynamic state of the old recording
    }
    if (rp) *rp = r;
    if (ip) *ip = i;
    if (cbp) *cbp = cb;
    return c;
}
// per-draw bytes from the context's ring: 1 MB chunks, a full chunk retired (freed 3 frames later: whatever the GPU still reads lives)
static int ring_alloc(dctx *c, uint64_t n, uint64_t align, VkBuffer *buf, uint64_t *off, uint8_t **cpu) {
    if (!align) align = 16;
    uint64_t at = (c->ring_used + align - 1) & ~(align - 1);
    if (!c->ring.size || at + n > c->ring.size) {
        if (n > RING_BYTES / 4) { KA(c, c_ring_fail, 1); return -1; }
        if (c->ring.size) vkn_retire_block(&c->ring);
        memset(&c->ring, 0, sizeof c->ring);
        if (vkn_block_alloc(VKN_ARENA_RING, RING_BYTES, 256, &c->ring)) { memset(&c->ring, 0, sizeof c->ring); KA(c, c_ring_fail, 1); return -1; }
        KA(c, c_ring_chunks, 1);
        c->ring_used = 0; at = 0;
    }
    *buf = c->ring.buf; *off = c->ring.off + at; *cpu = (uint8_t *)c->ring.cpu + at;
    c->ring_used = at + n;
    return 0;
}

// ---------------------------------------------------------------- descriptors of a draw
typedef struct { rdesc d[NBG]; uint32_t nd; int reason; } resolved;
typedef struct r1sig { uint64_t buf, off, range, img; uint32_t t; uint8_t kind; } r1sig;
// [5.15е 1.12] This file's thread-local variables in one block: in a dlopen'ed library every __thread variable is reached through its
// own TLSDESC call (bionic's tlsdesc_resolver_dynamic, ~3 % of the CPU on the phone); one block = one call a function (DTLS at its top).
typedef struct dtls {
    vkn_img **shc_ims;            // t_shc_ims [4.6]
    int r1_defer, mx_r1, rn_wr, r1_took;   // t_r1_defer [5.15б], t_mx_r1 [5.15], t_rn_wr [5.4в], t_r1_took
    etr_vkn_dynv emit_dv; VkCommandBuffer emit_cb;   // t_emit_dv / t_emit_cb
    const resolved *last_rs;      // t_last_rs [3.6б]
    bin s0_ins[NBG]; uint8_t s0_cls[NBG];   // hle_etr_vkn_set0.inc s0 memo branch
    resolved sf_rs;
    resolved sf_rv;
    resolved r1_rw;
    r1sig r1_cur[NBG];
    etr_vkn_pkt r1_an;
    etr_vkn_pkt pk1;
    uint32_t reuse_n;
    resolved post_rs;
    resolved body_rs;
    etr_vkn_pkt p2pkt;
    etr_vkn_mx p2mx;
    etr_vkn_pkt body_pkt;
    etr_vkn_mx r1x;
    etr_vkn_mx smx;
    etr_vkn_mx mx;
    etr_vkn_pkt pn;
    vkn_pso_src mx_src;           // [5.15д] mx_fill's merged source (with the specialization words)
    uint32_t vtx_spec[ETR_VTX_SPEC_N];   // [5.15д] vtx_fill's =2 plan
} dtls;
static __thread dtls t_D;
#define DTLS dtls *const D __attribute__((unused)) = &t_D
#define t_draw_ctx (c->draw_ctx)
#define t_s0 (c->s0t)             // ([5.15е] in dctx: c)
#define t_uw_quiet (c->uw_quiet)
#define t_shc_ims (D->shc_ims)
#define t_r1_defer (D->r1_defer)
#define t_mx_r1 (D->mx_r1)
#define t_rn_wr (D->rn_wr)
#define t_r1_took (D->r1_took)
#define t_emit_dv (D->emit_dv)
#define t_emit_cb (D->emit_cb)
#define t_last_rs (D->last_rs)
// [fast32 26.11] UpdateUniformBuffer runs in GPU order on NVN and route B never writes its bytes into the game's memory (they live in the
// context's overlays: the 16-byte push block / a ring copy). A CPU read of a UBO word at record time (a bindless texture handle, an SSBO
// address in a UBO) must see an update recorded earlier in this recording, as the old path's ubo_word does (xbg_game.cpp: zcst::overlay_read
// "a GPU-ordered UpdateUniformBuffer of the word has not run yet: its staged bytes"). DM_VK_NATIVE_UBOWORD: 1 (default) overlays first,
// 0 = the game's memory only (fast32). [3.14] the context is passed in (was a thread-local); the memory word's check goes through the
// window "pool of the last word" / the context's lookup cache; the read counters are per context.
static int g_uboword = 1;
static _Atomic uint64_t c_ov_inner; static _Atomic int g_ov_inner_told; /* [5.15е] t_uw_quiet -> t_D */   // (the dump reads without counting)
static int ov_word(const dctx *c, uint64_t a, uint32_t *out) {   // the newest update of this recording covering the 4 bytes at a: 1 = found
    if (!c) return 0;
    for (uint32_t k = 0; k < c->nov; k++) {
        const ovl *o = &c->ov[k];
        if (a < o->addr) continue;
        if (o->cpu && a + 4 <= o->addr + o->size) { memcpy(out, o->cpu + (a - o->addr), 4); return 1; }
        if (!o->cpu && o->pc_only && a + 4 <= o->addr + 16) { memcpy(out, o->pc + (a - o->addr), 4); return 1; }
    }
    return 0;
}
static int ubo_word_ex(dctx *c, const etr_vkn_ops_ctx *st, int ns, uint32_t bank_word, uint32_t *out, int *from_ov, uint32_t *mem_word) {
    const uint32_t bank = bank_word >> 16, word = bank_word & 0xffff;
    if (from_ov) *from_ov = 0;
    if (bank < 3 || bank - 3 >= ETR_OPS_SLOTS || !st) return 0;
    const etr_vkn_range *r = &st->ub[ns][bank - 3];
    if (!r->addr || (uint64_t)word * 4 + 4 > r->size) return 0;
    const uint64_t a = r->addr + (uint64_t)word * 4;
    const void *p = (const void *)(uintptr_t)a;
    int mem;
    int win = 0;
    if (g_fast && c->w_gen && c->w_gen == c->mg_now)   // [3.14] (the pools of the last words; [3.14б] four of them)
        for (uint32_t k = 0; k < c->w_n; k++) if (a - c->w_lo[k] < c->w_hi[k] - c->w_lo[k] && c->w_hi[k] - a >= 4) { win = 1; break; }
    if (win) mem = 1;
    else {
        uint64_t lo, hi; int wr;
        mem = etr_vkn_lk_pool(LK(c), p, 4, &lo, &hi, &wr);   // [3.14] (= vkn_pool_find(p, 4))
        if (mem && g_fast) {
            if (c->w_gen != c->mg_now) { c->w_n = 0; c->w_next = 0; c->w_gen = c->mg_now; }
            const uint32_t k = c->w_n < 4 ? c->w_n++ : c->w_next++ % 4;
            c->w_lo[k] = lo; c->w_hi[k] = hi;
        }
    }
    uint32_t m = 0; if (mem) memcpy(&m, p, 4);
    if (mem_word) *mem_word = m;
    if (g_uboword && ov_word(c, a, out)) {
        if (from_ov) *from_ov = 1;
        if (!t_uw_quiet) { KA(c, c_uw_ov, 1); if (mem && m != *out) KA(c, c_uw_ov_diff, 1); }
        return 1;
    }
    if (!mem) return 0;
    *out = m; if (!t_uw_quiet) KA(c, c_uw_mem, 1);
    return 1;
}
static int ubo_word(dctx *c, const etr_vkn_ops_ctx *st, int ns, uint32_t bank_word, uint32_t *out) { return ubo_word_ex(c, st, ns, bank_word, out, NULL, NULL); }   // xbg_game.cpp ubo_word
static uint64_t lighting_bytes(dctx *c, const etr_vkn_ops_ctx *st, int ns, const xbind *b, uint64_t a, uint64_t pool_end) {   // bindless::lighting_list_bytes
    uint32_t peer = b->slot ^ 2u, coarse = 0;
    switch (b->slot) {
        case 0x502a8: case 0x502aa: case 0x502e4: case 0x502e6: break;
        case 0x5029e: peer = 0x502a0; coarse = 1024; break; case 0x502a0: peer = 0x5029e; coarse = 1024; break;
        case 0x50244: peer = 0x50246; coarse = 2048; break; case 0x50246: peer = 0x50244; coarse = 2048; break;
        case 0x50316: peer = 0x50318; coarse = 2048; break; case 0x50318: peer = 0x50316; coarse = 2048; break;
        default: return 0;
    }
    uint32_t lo = 0, hi = 0;
    if (!ubo_word(c, st, ns, peer, &lo) || !ubo_word(c, st, ns, peer + 1, &hi) || ((uint64_t)hi << 32 | lo) != a) return 0;
    uint64_t bytes = 0;
    if (coarse) { uint32_t cells = 0; if (!ubo_word(c, st, ns, 0x5039f, &cells)) return 0; bytes = (uint64_t)cells * 7u * coarse * 4u; }
    else { uint32_t s = 0, dd = 0; if (!ubo_word(c, st, ns, 0x5039a, &s) || !ubo_word(c, st, ns, 0x5039e, &dd)) return 0; bytes = ((uint64_t)s + dd) * 64u * 4u; }
    return bytes && bytes <= g_ssbo_range && a < pool_end && bytes <= pool_end - a ? bytes : 0;
}
static void blk_desc(rdesc *d, VkBuffer b, uint64_t off, uint64_t range, int dynamic) {
    d->buf = b; d->range = range; d->dynamic = (uint8_t)dynamic;
    if (dynamic) { d->off = 0; d->dyn = (uint32_t)off; } else { d->off = off; d->dyn = 0; }
}
static void zero_desc(rdesc *d, uint64_t range, int dynamic) { blk_desc(d, g_zero.buf, g_zero.off, range, dynamic); }
static void rk(rinfo *ri, int k) { for (int j = 0; j < 3; j++) if (!ri->k[j]) { ri->k[j] = (uint8_t)(k + 1); return; } }   // [3.14] a counter to repeat on reuse
// [С4/1 fast28] a storage block without a resource: the recording's zeroed 256 bytes (DM_VK_NATIVE_ZEROSINK), never the shared zero block that
// zero uniform blocks and the zero vertex stream read (a writer scribbled on it: the old path gives a writer its own buffer, ubo_storage)
static void sink_desc(dctx *c, rdesc *d, int dynamic, rinfo *ri) {
    if (etr_vkn_zero_sink && etr_vkn_zero_sink()) {
        if (!c->sink_ok) { uint8_t *cpu; if (!ring_alloc(c, 256, g_ssbo_align > 256 ? g_ssbo_align : 256, &c->sink_buf, &c->sink_off, &cpu)) { memset(cpu, 0, 256); c->sink_ok = 1; } }
        if (c->sink_ok && (!dynamic || c->sink_off <= 0xffffffffull)) { blk_desc(d, c->sink_buf, c->sink_off, 256, dynamic); if (etr_vkn_fault_note) etr_vkn_fault_note(ETR_FN_SINK_DRAW, 1); ri->sink = 1; return; }
    }
    zero_desc(d, 256, dynamic);
}
// a range of game memory -> descriptor; an overlay (a 16-byte block of this recording) wins; an address Vulkan cannot bind where it
// lies (offset not a multiple of the alignment) gets a copy of its bytes now (counted: a GPU write to it in this frame would be missed)
// [3.7] the copy of a block kept as 16 bytes only (=1): the game's bytes now + the 16 bytes at offset 0, as update_ubo would have made it
static int ov_materialize(dctx *c, ovl *o) {
    VkBuffer rb; uint64_t ro; uint8_t *cpu;
    if (ring_alloc(c, o->size, g_ubo_align > 256 ? g_ubo_align : 256, &rb, &ro, &cpu)) return -1;
    uint64_t plo = 0, phi = 0; int pw = 0;
    const int inpool = etr_vkn_lk_pool(LK(c), (const void *)(uintptr_t)o->addr, 1, &plo, &phi, &pw);   // [3.14] (= vkn_pool_find)
    const uint64_t have = inpool ? phi - o->addr : 0, keep = have < o->size ? have : o->size;
    if (keep) memcpy(cpu, (const void *)(uintptr_t)o->addr, keep);
    if (keep < o->size) memset(cpu + keep, 0, o->size - keep);
    memcpy(cpu, o->pc, 16);
    o->buf = rb; o->off = ro; o->cpu = cpu;
    KA(c, c_pc_mat, 1); KA(c, c_pc_mat_b, o->size);
    return 0;
}
// skip_pc [3.7]: the push constants carry row 0 of this binding - a block whose only updates were (0, 16) binds the game's memory itself
static int ov_desc(dctx *c, rdesc *d, ovl *o, uint64_t n, int dynamic) {
    if (!o->cpu && ov_materialize(c, o)) return -1;   // [3.7]
    KA(c, c_ovl_hits, 1); blk_desc(d, o->buf, o->off, n < o->size ? n : o->size, dynamic); d->src = o->cpu;
    return 0;
}
static int buf_desc(dctx *c, rdesc *d, uint64_t addr, uint64_t n, int storage, int dynamic, int skip_pc, rinfo *ri) {
    ovl *skipped = NULL;
    if (storage && etr_vkn_ghost_mem) etr_vkn_ghost_mem(ETR_GW_SSBO_DRAW, t_draw_ctx, addr, n);   // [fast33]
    if (!storage) for (uint32_t k = 0; k < c->nov; k++)
        if (c->ov[k].addr == addr) {
            if (skip_pc && c->ov[k].pc_only) { skipped = &c->ov[k]; break; }
            rk(ri, K_c_ovl_hits); return ov_desc(c, d, &c->ov[k], n, dynamic);   // [3.14] (reused while the recording's overlays stay: bin_of keys it by ov_gen)
        }
    VkBuffer b = VK_NULL_HANDLE; uint64_t off = 0;
    const int rr = etr_vkn_lk_resolve(LK(c), (const void *)(uintptr_t)addr, n, &b, &off);   // [2.13] our pools, virtual pools through their physical pages; [3.14] cached
    if (t_s0.armed) t_s0.rr = rr;   // [dl 28.11]
    if (rr == ETR_RES_VIRT) { KA(c, c_ubo_virt, 1); rk(ri, K_c_ubo_virt); }
    if (rr < 0 && skipped) { ri->vol = 1; return ov_desc(c, d, skipped, n, dynamic); }   // [3.7] memory without a buffer: today's 4 KB copy, not one of n bytes
    if (rr < 0) {   // [2.13] a uniform block in engine memory without a buffer: its bytes into the ring now (a storage block may be GPU-written: not copied)
        uint8_t *cpu; VkBuffer rb; uint64_t ro;
        ri->vol = 1;
        if (storage || n > 65536 || !etr_vkn_lk_known(LK(c), (const void *)(uintptr_t)addr, n) || ring_alloc(c, (n + 15) & ~15ull, g_ubo_align > 256 ? g_ubo_align : 256, &rb, &ro, &cpu)) return -1;
        memcpy(cpu, (const void *)(uintptr_t)addr, n); KA(c, c_ubo_copy, 1);
        if (dynamic && ro > 0xffffffffull) return -1;
        blk_desc(d, rb, ro, n, dynamic); d->src = cpu;
        return 0;
    }
    const uint64_t al = storage ? g_ssbo_align : g_ubo_align;
    const uint8_t *src = (const uint8_t *)(uintptr_t)addr;
    if (off % al) {
        uint8_t *cpu; VkBuffer rb; uint64_t ro;
        ri->vol = 1;
        if (ring_alloc(c, (n + 15) & ~15ull, al > 256 ? al : 256, &rb, &ro, &cpu)) return -1;
        memcpy(cpu, (const void *)(uintptr_t)addr, n);
        b = rb; off = ro; src = cpu; KA(c, c_unaligned, 1);
    }
    if (dynamic && off > 0xffffffffull) return -1;
    blk_desc(d, b, off, n, dynamic); d->src = src;
    if (dynamic && !storage && rr != ETR_RES_VIRT && src == (const uint8_t *)(uintptr_t)addr && mrg_want()) {   // [5.15 30.11] mrg_want   // [3.6б 27.11] the room of a pool block (the merge's window)
        uint64_t plo = 0, phi = 0; int pw = 0;
        if (etr_vkn_lk_pool(LK(c), (const void *)(uintptr_t)addr, 1, &plo, &phi, &pw) && !pw && phi > addr) { d->room = (uint32_t)(phi - addr > (1u << 20) ? 1u << 20 : phi - addr); d->back = (uint32_t)(addr - plo > (1u << 20) ? 1u << 20 : addr - plo); }   // [5.15б] back
    }
    return 0;
}
// [3.14] the inputs of the two word-driven sources, shared by resolve_one and the memo's input reader (no side effects)
static int ssbo_range(dctx *c, const etr_vkn_ops_ctx *st, int ns, const xbind *b, uint64_t *ap, uint64_t *np) {   // 0 = no resource (zeros), 1..3 = how (c_ssbo_how)
    uint32_t lo = 0, hi = 0, sz = 0; uint64_t a = 0;
    if (ubo_word(c, st, ns, b->slot, &lo) && ubo_word(c, st, ns, b->slot + 1, &hi)) a = lo | (uint64_t)hi << 32;
    uint64_t plo = 0, pend = 0; int pw = 1;
    *ap = a; *np = 0;
    if (!a || !etr_vkn_lk_pool(LK(c), (const void *)(uintptr_t)a, 1, &plo, &pend, &pw) || pw) return 0;   // (= vkn_pool_find(a, 1), not wrapped)
    const int has = ubo_word(c, st, ns, b->slot + 2, &sz);
    uint64_t n = lighting_bytes(c, st, ns, b, a, pend);
    if (n) { *np = n; return 1; }
    if (g_ssbo_widen && ((a - plo) % g_ssbo_align) == 0) {
        n = pend - a; if (n > g_ssbo_range) n = g_ssbo_range;
        *np = n; return 3;
    }
    if (has && sz && sz <= g_ssbo_range && a + sz <= pend) { *np = sz; return 2; }
    n = pend - a; if (n > g_ssbo_range) n = g_ssbo_range; if (n > g_ssbo_cap) n = g_ssbo_cap;
    *np = n; return 3;
}
static uint32_t tex_handle(dctx *c, const etr_vkn_ops_ctx *st, int ns, const xbind *b, int *okp) {   // the handle a texture binding names (bindless::ubo_handle_peek)
    uint32_t t = 0, s = 0; int ok = 1;
    if (b->source == S_TEXTURE) { const uint64_t h = st && b->slot < ETR_OPS_TEX ? st->tex[ns][b->slot] : 0; t = (uint32_t)h; ok = h != 0; }
    else {
        const unsigned type = (b->flags >> 20) & 7; ok = ubo_word(c, st, ns, b->slot, &t);
        switch (type) { case 0: break; case 1: ok = ok && ubo_word(c, st, ns, b->sampler_slot, &s); t |= s; break; case 2: ok = ok && ubo_word(c, st, ns, b->sampler_slot, &s); t |= s << 20; break;
                        case 3: t |= b->sampler_slot << 20; break; default: ok = 0; }
    }
    if (!ok) t = 0;
    *okp = ok;
    return t;
}
// One binding of the program's set (the descriptor d; ri: what else it did). 0 = ok, -1 = the draw cannot be bound.
static int resolve_one(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, float vw, float vh, int i, rdesc *d, rinfo *ri, VkSampler *defs) {
    const xbind *b = &g->b[i]; const int ns = k_ns[g->bst[i]], dyn = g->dyn[i];
    memset(d, 0, sizeof *d); memset(ri, 0, sizeof *ri); d->t = g->vt[i];
    switch (b->source) {
    case S_SUPPORT: {
        if (!g_fast || !c->sup_ok || c->sup_w != vw || c->sup_h != vh) {   // [3.14] the block of this size, per context (no lock while it stays)
            if (support_get(vw, vh, &c->sup_b)) { c->sup_ok = 0; return -1; }
            c->sup_w = vw; c->sup_h = vh; c->sup_ok = 1; KA(c, c_sup_miss, 1);
        }
        blk_desc(d, c->sup_b.buf, c->sup_b.off, SUPPORT_BYTES, 0); break;
    }
    case S_C1: {
        const vkn_block *k = &g->c1[g->bst[i]];
        if (k->size) blk_desc(d, k->buf, k->off, k->size < g_ubo_range ? k->size : g_ubo_range, 0); else zero_desc(d, 256, 0);
        break;
    }
    case S_DRIVER0: {   // fill_driver bank 0: the stage's storage table (VS 0x110, FS 0x510; compute is package 2.5's)
        KA(c, c_drv0, 1); ri->vol = 1;
        const unsigned base = ns == 0 ? 0x110 : ns == 1 ? 0x510 : 0;
        if (!base) { zero_desc(d, 4096, dyn); break; }
        const uint64_t gen = st ? st->gen : 0;
        if (!c->drv[ns].size || c->drv_gen[ns] != gen + 1) {
            VkBuffer rb; uint64_t ro; uint8_t *p;
            if (ring_alloc(c, 4096, 256, &rb, &ro, &p)) return -1;
            memset(p, 0, 4096);
            for (unsigned r = 0; st && r < 16; r++) { const uint32_t sn = (uint32_t)st->sb[ns][r].size; memcpy(p + base + 16 * r, &st->sb[ns][r].addr, 8); memcpy(p + base + 16 * r + 8, &sn, 4); }
            c->drv[ns] = (vkn_block){.buf = rb, .off = ro, .size = 4096, .cpu = p}; c->drv_gen[ns] = gen + 1;
        }
        blk_desc(d, c->drv[ns].buf, c->drv[ns].off, 4096, dyn);
        break;
    }
    case S_UNIFORM: case S_STORAGE: {
        if (b->slot >= ETR_OPS_SLOTS) return -1;
        const etr_vkn_range r = st ? (b->source == S_UNIFORM ? st->ub[ns][b->slot] : st->sb[ns][b->slot]) : (etr_vkn_range){0, 0};
        const int storage = b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (!r.addr || !r.size) {
            if (storage) { KA(c, c_zero_ssbo, 1); rk(ri, K_c_zero_ssbo); } else { KA(c, c_zero_ubo, 1); rk(ri, K_c_zero_ubo); }
            if (storage) sink_desc(c, d, dyn, ri);   // [С4/1 fast28]
            else { uint64_t zn = b->bytes && b->bytes < 65536 ? (b->bytes + 15) & ~15u : 65536; if (zn > g_ubo_range) zn = g_ubo_range; zero_desc(d, zn, dyn); }   // [ubo 29.11] <= maxUniformBufferRange
            break;
        }
        uint64_t n = r.size;
        if (!storage) { const uint64_t cap = b->bytes ? b->bytes : 65536; if (n > cap) n = cap; n = (n + 15) & ~15ull; if (n > g_ubo_range) { n = g_ubo_range; KA(c, c_ubo_cut, 1); rk(ri, K_c_ubo_cut); } }
        else if (n > g_ssbo_range) n = g_ssbo_range;
        const int skip = g->pcb[i];   // [3.7] row 0 comes from the push constants: the game's memory for the other rows
        int over = 0; for (uint32_t k = 0; !storage && k < c->nov; k++) over |= c->ov[k].addr == r.addr && !(skip && c->ov[k].pc_only);
        for (uint32_t k = 0; !storage && k < c->nov; k++)   // [fast32] an update INSIDE the bound block (not at its start): the GPU reads the game's memory, which never gets it
            if (c->ov[k].addr > r.addr && c->ov[k].addr < r.addr + n) {
                atomic_fetch_add_explicit(&c_ov_inner, 1, RLX); ri->vol = 1;
                if (atomic_fetch_add(&g_ov_inner_told, 1) < 4) LOG(RED "[vkn] ubo [fast32]: an UpdateUniformBuffer at +%#llx inside the bound block %#llx+%#llx (stage %d slot %u, key %016llx): its bytes are not in what the GPU reads",
                    (unsigned long long)(c->ov[k].addr - r.addr), (unsigned long long)r.addr, (unsigned long long)n, ns, b->slot, (unsigned long long)(g->skey[4] ? g->skey[4] : g->skey[0]));
            }
        if (!over) {
            uint64_t plo = 0, phi = 0; int pw = 0;
            const int pf = etr_vkn_lk_pool(LK(c), (const void *)(uintptr_t)r.addr, 1, &plo, &phi, &pw);
            if (pf && r.addr + n > phi) n = phi - r.addr;   // (rounding past the pool end)
            if (t_s0.armed) { t_s0.pool = pf; t_s0.lo = plo; t_s0.hi = phi; t_s0.pw = pw; }   // [dl 28.11]
        }
        if (buf_desc(c, d, r.addr, n, storage, dyn, skip, ri)) return -1;
        break;
    }
    case S_SSBO_UBO: {   // bindless::ubo_storage (package 2.5's rules, for the stage's own blocks)
        uint64_t a = 0, n = 0;
        const int how = ssbo_range(c, st, ns, b, &a, &n);
        if (!how) { KA(c, c_ssbo_how0, 1); KA(c, c_zero_ssbo, 1); rk(ri, K_c_ssbo_how0); rk(ri, K_c_zero_ssbo); sink_desc(c, d, dyn, ri); break; }   // [С4/1 fast28]
        if (how == 1) { KA(c, c_ssbo_how1, 1); rk(ri, K_c_ssbo_how1); } else if (how == 2) { KA(c, c_ssbo_how2, 1); rk(ri, K_c_ssbo_how2); } else { KA(c, c_ssbo_how3, 1); rk(ri, K_c_ssbo_how3); }
        if (buf_desc(c, d, a, n, 1, dyn, 0, ri)) return -1;
        break;
    }
    case S_TEX_UBO: case S_IMG_UBO: case S_TEXTURE: {
        int ok = 1; const uint32_t t = tex_handle(c, st, ns, b, &ok);
        const int img = b->source == S_IMG_UBO;
        VkImageView v = VK_NULL_HANDLE; VkImageUsageFlags u = 0; uint64_t gen = 0; vkn_img *im = NULL; int is_null = 0;
        etr_vkn_need nd; memset(&nd, 0, sizeof nd); if (etr_vkn_need_of) etr_vkn_need_of(b->flags, img, g->ifmt[i], &nd);   // [С4/1 fast28] the view this binding needs
        if (ok && etr_vkn_view_bind && etr_vkn_need_of) { if (!etr_vkn_view_bind(t & 0xfffff, &nd, &v, &u, &gen, &im, &is_null)) v = VK_NULL_HANDLE; }
        else if (ok && etr_vkn_tex_id_view && !etr_vkn_tex_id_view(t & 0xfffff, &v, &u, &gen, &im)) v = VK_NULL_HANDLE;
        if (v && img && !(u & VK_IMAGE_USAGE_STORAGE_BIT)) v = VK_NULL_HANDLE;
        if (v && im && vkn_rp_use(im)) v = VK_NULL_HANDLE;   // into its resting layout in the frame prologue (no memory: the placeholder)
        VkImageView ph = VK_NULL_HANDLE;
        if (!v) {
            KA(c, c_ph_tex, 1); gen = 0; ri->vol = 1;   // [3.14] (a placeholder is asked again: the image may get its memory)
            if (etr_vkn_view_null && etr_vkn_view_level && etr_vkn_view_level() && nd.has_dim) { v = etr_vkn_view_null(&nd); is_null = v != VK_NULL_HANDLE; }   // [С4/1 fast28] of the shader's shape
            if (!v) { ph = etr_vkn_comp_placeholder(); v = ph; }
            if (!v) return -1;
        }
        if (img && im && etr_vkn_fault_mark_written) etr_vkn_fault_mark_written(im);   // [С4/1 fast28] its storage no longer holds its texels
        if (img && im) { vkn_img_stamp_by(im, t_draw_ctx, VKN_WK_STORAGE_DRAW); ri->tex = 1;   // [pic29] written now (as far as we know)
            if ((__atomic_load_n(&im->alias, __ATOMIC_RELAXED) & ETR_GW_BIT) && etr_vkn_ghost_img) etr_vkn_ghost_img(im, t_draw_ctx, VKN_WK_STORAGE_DRAW); }   // [fast33]
        else if (im && etr_vkn_stale_sampled) { etr_vkn_stale_sampled(im, t & 0xfffff, t_draw_ctx, 0); ri->tex = 2; }   // [pic29] sampled long after its last write?
        ri->im = im; ri->t = t & 0xfffff;
        d->view = v; d->gen = gen; d->th = ok ? t : 0;
        d->layout = v == ph || is_null || img || (u & VK_IMAGE_USAGE_STORAGE_BIT) ? VK_IMAGE_LAYOUT_GENERAL : im ? vkn_rp_rest(im) : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (!img) {
            const int dref = (b->flags >> 14) & 1;
            VkSampler smp = ok ? (etr_vkn_samp_id_use ? etr_vkn_samp_id_use(t >> 20, dref) : etr_vkn_samp_id ? etr_vkn_samp_id(t >> 20) : VK_NULL_HANDLE) : VK_NULL_HANDLE;
            if (!smp) { if (!*defs) *defs = vkn_sampler_default(); smp = *defs; KA(c, c_ph_samp, 1); rk(ri, K_c_ph_samp); }
            d->samp = smp;
        }
        break;
    }
    default: return -1;
    }
    return 0;
}
// [5.15е] vkn_img **t_shc_ims; -> t_D (dtls)   // [4.6 27.11] resolve: the image of every binding (the shadow cache's signature reads their write counters)
static int resolve(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, float vw, float vh, resolved *rs) {
    DTLS;   // [5.15е]
    rs->nd = 0;
    VkSampler defs = VK_NULL_HANDLE; rinfo ri;
    for (int i = 0; i < g->nb; i++) { if (resolve_one(c, g, st, vw, vh, i, &rs->d[rs->nd], &ri, &defs)) return -1; if (t_shc_ims) t_shc_ims[rs->nd] = ri.im; rs->nd++; }
    return 0;
}
// [3.14] the inputs of binding i (read without side effects): what its descriptor depends on besides the epochs. Class: 0 = the program and
// the viewport only, 1 = engine memory (the pool map generation), 2 = a texture (the texture epoch), 3 = resolved at every draw.
static int bin_of(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, float vw, float vh, int i, bin *in) {
    const xbind *b = &g->b[i]; const int ns = k_ns[g->bst[i]];
    in->a = in->b = in->c = 0;
    switch (b->source) {
    case S_SUPPORT: { uint32_t w, h; memcpy(&w, &vw, 4); memcpy(&h, &vh, 4); in->a = (uint64_t)w << 32 | h; return 0; }
    case S_C1: return 0;
    case S_UNIFORM: case S_STORAGE: {
        if (b->slot >= ETR_OPS_SLOTS) return 3;
        const etr_vkn_range r = st ? (b->source == S_UNIFORM ? st->ub[ns][b->slot] : st->sb[ns][b->slot]) : (etr_vkn_range){0, 0};
        in->a = r.addr; in->b = r.size;
        if (b->type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && r.addr)
            for (uint32_t k = 0; k < c->nov; k++) {
                if (c->ov[k].addr == r.addr && !(g->pcb[i] && c->ov[k].pc_only)) in->c = c->ov_gen + 1;   // (an overlay copy: valid while ov_gen stays)
                else if (c->ov[k].addr > r.addr && c->ov[k].addr < r.addr + r.size) return 3;   // ([fast32] an update inside the block: its census runs every draw)
            }
        return 1;
    }
    case S_SSBO_UBO: { uint64_t a = 0, n = 0; const int how = ssbo_range(c, st, ns, b, &a, &n); in->a = a; in->b = n << 2 | (uint64_t)how; return 1; }
    case S_TEX_UBO: case S_IMG_UBO: case S_TEXTURE: {
        int ok = 1; const uint32_t t = tex_handle(c, st, ns, b, &ok);
        in->a = (uint64_t)t | (uint64_t)ok << 32;
        if (b->source != S_IMG_UBO && ok) {
            const int dref = (b->flags >> 14) & 1;
            if (etr_vkn_samp_id_peek) in->b = (uint64_t)(uintptr_t)etr_vkn_samp_id_peek(t >> 20, dref);   // (a sampler registered again at the id)
            else if (etr_vkn_samp_id) in->b = (uint64_t)(uintptr_t)etr_vkn_samp_id(t >> 20);
        }
        if (g_memo_texid && ok) in->c = etr_vkn_tex_id_gen(t & 0xfffff);   // [3.14б] (this id registered again)
        return 2;
    }
    default: return 3;
    }
}
static int desc_same(const rdesc *a, const rdesc *b) {   // the set's content (dynamic offsets and CPU bytes aside)
    return a->t == b->t && a->buf == b->buf && a->off == b->off && a->range == b->range && a->view == b->view && a->samp == b->samp && a->layout == b->layout &&
           a->gen == b->gen && a->dynamic == b->dynamic;
}
static void replay(dctx *c, const rinfo *ri) {   // a reused binding: its counters and image side effects as resolve_one would have done them
    DTLS;   // [5.15е]
    for (int j = 0; j < 3 && ri->k[j]; j++) kadd(c, ri->k[j] - 1, 1);
    if (ri->sink && etr_vkn_fault_note) etr_vkn_fault_note(ETR_FN_SINK_DRAW, 1);
    if (ri->tex == 1 && ri->im) { if (etr_vkn_fault_mark_written) etr_vkn_fault_mark_written(ri->im); vkn_img_stamp_by(ri->im, t_draw_ctx, VKN_WK_STORAGE_DRAW);
        if ((__atomic_load_n(&ri->im->alias, __ATOMIC_RELAXED) & ETR_GW_BIT) && etr_vkn_ghost_img) etr_vkn_ghost_img(ri->im, t_draw_ctx, VKN_WK_STORAGE_DRAW); }   // [fast33] (memo replay)
    else if (ri->tex == 2 && ri->im && etr_vkn_stale_sampled) etr_vkn_stale_sampled(ri->im, ri->t, t_draw_ctx, 0);
}
static memo *memo_get(dctx *c, const gprog *g) {
    memo *m = NULL, *old = &c->mm[0];
    for (int k = 0; k < 16; k++) { if (c->mm[k].g == g && c->mm[k].dsl == g->dsl) { m = &c->mm[k]; break; } if (c->mm[k].used < old->used) old = &c->mm[k]; }
    if (!m) {
        m = old;
        if (m->cap < g->nb) {
            const uint32_t cap = g->nb < 16 ? 16 : g->nb;
            bin *in = realloc(m->in, sizeof *in * cap); if (in) m->in = in;
            rdesc *d = in ? realloc(m->d, sizeof *d * cap) : NULL; if (d) m->d = d;
            rinfo *ri = d ? realloc(m->ri, sizeof *ri * cap) : NULL; if (ri) m->ri = ri;
            if (!in || !d || !ri) { m->g = NULL; m->ok = 0; return NULL; }
            m->cap = cap;
        }
        m->g = g; m->dsl = g->dsl; m->ok = 0; m->set = VK_NULL_HANDLE;
        KA(c, c_mm_new, 1);
    }
    m->used = ++c->mm_tick;
    return m;
}
static VkDescriptorSet set_for(dctx *c, const gprog *g, const resolved *rs);
// [5.15б] REC1's window of a delta block (its pool around it): the window bytes, 0 = not windowed
static uint64_t r1_wq(const rdesc *d) {
    const uint64_t W = g_ubo_range < ETR_MRG_WIN ? g_ubo_range : ETR_MRG_WIN, span = (uint64_t)d->back + d->room, wq = (span < W ? span : W) & ~15ull;
    return d->room && wq >= 256 && d->range <= wq ? wq : 0;
}
// [5.15б] binding k (dynamic offset qk, -1: not dynamic) holds the same in a window set as before (bl: the bindless textures - placeholders)
static int r1_wsame(const gprog *g, int qk, uint32_t k, uint64_t bl, const rdesc *a, const rdesc *b) {
    if (k < 64 && (bl >> k & 1)) return 1;
    if (g->mrg.ok && g->mrg.bda && qk >= 0 && qk < ETR_SORT_NDYN && g->mrg.dword[qk] >= 0 && a->t == b->t && a->dynamic == b->dynamic) return 1;   // [5.15в] (a fixed buffer there)
    if (a->t != b->t || a->buf != b->buf || a->off != b->off || a->view != b->view || a->samp != b->samp || a->layout != b->layout || a->gen != b->gen || a->dynamic != b->dynamic) return 0;
    if (a->range == b->range) return 1;
    if (qk < 0 || qk >= 64 || a->t != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || g->mrg.dword[qk] < 0) return 0;
    const uint64_t wa = r1_wq(a); return wa && wa == r1_wq(b);
}
static uint64_t r1_blmask(const gprog *g) { uint64_t bl = 0; if (g->mrg.ok && g->mrg.ntex) for (uint32_t t = 0; t < g->mrg.ntex && t < ETR_MRG_TEXN; t++) if (g->mrg.tb[t] < 64) bl |= 1ull << g->mrg.tb[t]; return bl; }
// [5.15е] int t_r1_defer; -> t_D (dtls)   // [5.15б 30.11] draw_body: this draw will likely go through the record - s0_run need not make its full set (deferred)
// [5.15г 30.11] DM_VK_NATIVE_REC1_S0 (hle_etr_vkn_rec1.h). A record draw reads its bindless textures from the heaps by handle: its window set
// never holds them (r1_wsame). So the memo of such a draw is keyed WITHOUT them (one memo a program and window content, hot in the cache
// across a series, instead of one per material, cold), and each texture binding whose handle differs from the memo's is answered by the
// texture cache: (program, binding, the binding's inputs = handle / sampler / the id's registration) -> what resolve_one gave, valid for
// the texture records' generation it was made under - the same validity the memo by material gives a texture (okt + inputs). The heap
// check of mx_fill is asked once per (handle, view, sampler, layout) and heap generation (vkn_heap_gen), not per draw.
enum { R1TC_N = 2048, R1HC_N = 1024 };
typedef struct r1tc { const struct gprog *g; VkDescriptorSetLayout dsl; uint32_t k; bin in; uint64_t tg; rdesc d; rinfo ri; } r1tc;
typedef struct r1hc { uint32_t th; VkImageLayout layout; uint64_t view, samp, hg; const void *th_h, *sh_h; } r1hc;
static int r1s0_mode(void) { return etr_vkn_rec1_s0 ? etr_vkn_rec1_s0() : 0; }
static r1tc *r1tc_slot(dctx *c, const struct gprog *g, int k, const bin *in) {
    if (!c->r1tc && !(c->r1tc = calloc(R1TC_N, sizeof *c->r1tc))) return NULL;
    uint64_t h = ((uint64_t)(uintptr_t)g >> 4) * 0x9e3779b97f4a7c15ull ^ (uint64_t)k * 0xff51afd7ed558ccdull ^ (in->a & 0xffffffffull) * 0xc4ceb9fe1a85ec53ull;
    return &c->r1tc[(h >> 40) & (R1TC_N - 1)];
}
#include "hle_etr_vkn_set0.inc"   // [dl 28.11] DM_VK_NATIVE_SET0FAST
// ---- the set cache (per context, by content; no vkResetDescriptorPool: a full cache or pool list starts a new generation) ----
static void pool_destroy(void *p) { const vkn_dev *d = vkn_device(); if (d) vkDestroyDescriptorPool(d->dev, (VkDescriptorPool)(uintptr_t)p, NULL); }
static void new_generation(dctx *c) {
    for (uint32_t i = 0; i < c->ndp; i++) vkn_retire(pool_destroy, (void *)(uintptr_t)c->dp[i]);
    c->ndp = 0; if (c->sc) memset(c->sc, 0, sizeof *c->sc * SC_N); c->nsc = 0;
    c->set = VK_NULL_HANDLE; c->f_ok = 0; c->sgen++;   // [3.14] (the memo's sets went with their pools)
    atomic_fetch_add_explicit(&c_set_gen, 1, RLX);
}
static VkDescriptorPool pool_new(void) {
    const vkn_dev *d = vkn_device(); if (!d) return VK_NULL_HANDLE;
    const VkDescriptorPoolSize ps[7] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, DP_SETS * 6}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, DP_SETS * 12},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, DP_SETS * 6}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, DP_SETS * 6},
                                        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, DP_SETS * 16}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, DP_SETS * 2},
                                        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, DP_SETS * 2}};
    const VkDescriptorPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = DP_SETS, .poolSizeCount = 7, .pPoolSizes = ps};
    VkDescriptorPool p = VK_NULL_HANDLE;
    return vkCreateDescriptorPool(d->dev, &ci, NULL, &p) ? VK_NULL_HANDLE : p;
}
static VkDescriptorSet set_alloc(dctx *c, VkDescriptorSetLayout l) {
    const vkn_dev *d = vkn_device(); if (!d) return VK_NULL_HANDLE;
    for (int tries = 0; tries < 2; tries++) {
        if (c->ndp) {
            VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = c->dp[c->ndp - 1], .descriptorSetCount = 1, .pSetLayouts = &l};
            VkDescriptorSet s = VK_NULL_HANDLE;
            if (!vkAllocateDescriptorSets(d->dev, &ai, &s) && s) return s;
        }
        if (c->ndp >= DP_MAX) new_generation(c);
        const VkDescriptorPool p = pool_new(); if (!p) return VK_NULL_HANDLE;
        c->dp[c->ndp++] = p;
    }
    return VK_NULL_HANDLE;
}
static void key_of(const gprog *g, const resolved *rs, uint64_t *k1, uint64_t *k2) {
    uint64_t a = 1469598103934665603ull ^ (uint64_t)(uintptr_t)g, b = 0x9e3779b97f4a7c15ull + (uint64_t)(uintptr_t)g->dsl;
    for (uint32_t i = 0; i < rs->nd; i++) {
        const rdesc *d = &rs->d[i];
        const uint64_t v[6] = {(uint64_t)d->t ^ (uint64_t)d->layout << 32, (uint64_t)(uintptr_t)d->buf, d->off, d->range, (uint64_t)(uintptr_t)d->view ^ (uint64_t)(uintptr_t)d->samp << 1, d->gen};
        for (int j = 0; j < 6; j++) { a = (a ^ v[j]) * 1099511628211ull; b = (b ^ (v[j] + 0x632be59bd9b4e019ull)) * 0xff51afd7ed558ccdull; b ^= b >> 29; }
    }
    *k1 = a | 1; *k2 = b;
}
static VkDescriptorSet set_write(VkDescriptorSet s, const gprog *g, const resolved *rs) {
    VkWriteDescriptorSet w[NBG]; VkDescriptorBufferInfo bi[NBG]; VkDescriptorImageInfo ii[NBG];
    for (uint32_t j = 0; j < rs->nd; j++) {
        const rdesc *d = &rs->d[j];
        VkWriteDescriptorSet *x = &w[j]; memset(x, 0, sizeof *x);
        x->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; x->dstSet = s; x->dstBinding = g->b[j].binding; x->descriptorCount = 1; x->descriptorType = d->t;
        if (d->view) { ii[j] = (VkDescriptorImageInfo){d->samp, d->view, d->layout}; x->pImageInfo = &ii[j]; }
        else { bi[j] = (VkDescriptorBufferInfo){d->buf, d->off, d->range}; x->pBufferInfo = &bi[j]; }
    }
    vkUpdateDescriptorSets(vkn_device()->dev, rs->nd, w, 0, NULL);
    return s;
}
static VkDescriptorSet set_for(dctx *c, const gprog *g, const resolved *rs) {
    if (!(g_cost & ETR_COST_SETCACHE)) {   // (a bisect: a new set for every resolved draw, freed with its pool generation)
        const VkDescriptorSet s = set_alloc(c, g->dsl); if (!s) return VK_NULL_HANDLE;
        KA(c, c_set_new, 1);
        return set_write(s, g, rs);
    }
    if (!c->sc) { c->sc = calloc(SC_N, sizeof *c->sc); if (!c->sc) return VK_NULL_HANDLE; }
    uint64_t k1, k2; key_of(g, rs, &k1, &k2);
    uint32_t i = (uint32_t)(k1 >> (64 - SC_BITS)), n = 0;
    for (; n < SC_N && c->sc[i].k1; n++, i = (i + 1) & (SC_N - 1)) if (c->sc[i].k1 == k1 && c->sc[i].k2 == k2) { KA(c, c_set_hit, 1); return c->sc[i].set; }
    if (c->nsc >= SC_N * 3 / 4) { new_generation(c); i = (uint32_t)(k1 >> (64 - SC_BITS)); }
    const VkDescriptorSet s = set_alloc(c, g->dsl); if (!s) return VK_NULL_HANDLE;
    set_write(s, g, rs);
    for (; c->sc[i].k1; i = (i + 1) & (SC_N - 1)) {}
    c->sc[i] = (scache){k1, k2, s}; c->nsc++;
    KA(c, c_set_new, 1);
    return s;
}

// ---------------------------------------------------------------- the draw
static void drop(int why) {
    atomic_fetch_add_explicit(&c_drop[why], 1, RLX);
    if (!atomic_fetch_add_explicit(&c_drop_told[why], 1, RLX)) LOG(RED "[vkn] draw: a draw was dropped (%s) - the first of its kind; counted in the draw census", k_dr[why]);
}
// [2.13] a buffer the draw cannot bind: counted by the lookup's reason; the first 4 of each drop reason name the memory and the game's call site
static void drop_buf(int why, uint64_t addr, uint64_t n, int res) {
    atomic_fetch_add_explicit(&c_drop[why], 1, RLX);
    if (res < 0 && -res < 8) atomic_fetch_add_explicit(&c_drop_res[-res], 1, RLX);
    if (atomic_fetch_add_explicit(&c_drop_told[why], 1, RLX) < 4) {
        char d[200]; etr_vkn_pool_describe((const void *)(uintptr_t)addr, d, sizeof d);
        static const char *const rn[8] = {"-", "no pool", "engine-own pool without a buffer", "unmapped virtual page", "over two physical pieces", "physical pool without a buffer", "misaligned", "?"};
        LOG(RED "[vkn] draw: a draw was dropped (%s): %#llx+%#llx: %s (lookup: %s), game call site main+%#llx; counted in the draw census", k_dr[why], (unsigned long long)addr,
            (unsigned long long)n, d, res < 0 && -res < 8 ? rn[-res] : "misaligned", (unsigned long long)(etr_vkn_caller() - (uint64_t)(uintptr_t)g_base));
    }
}
// [2.13] engine bytes into the context's ring (indices / vertices of memory without a buffer); 0 = copied
static int ring_copy(dctx *c, uint64_t addr, uint64_t n, uint64_t align, VkBuffer *buf, uint64_t *off) {
    uint8_t *cpu;
    if (!addr || !n || n > RING_BYTES / 4 || !etr_vkn_lk_known(LK(c), (const void *)(uintptr_t)addr, n) || ring_alloc(c, (n + 15) & ~15ull, align, buf, off, &cpu)) return -1;
    memcpy(cpu, (const void *)(uintptr_t)addr, n);
    return 0;
}
typedef void (*fn_draw)(NVNcommandBuffer *, NVNdrawPrimitive, NVNindexType, int, NVNbufferAddress);
typedef void (*fn_drawi)(NVNcommandBuffer *, NVNdrawPrimitive, NVNindexType, NVNbufferAddress, NVNbufferAddress);
static int is_strip(int prim) { return prim == NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP || prim == NVN_DRAW_PRIMITIVE_LINE_STRIP; }
// [хвосты 26.11] byte indices -> 16 bits in the ring (the bytes the engine wrote before recording, as the old path reads them)
static int widen8(dctx *c, uint64_t ib, int count, int prim, VkBuffer *buf, uint64_t *off) {
    const uint8_t *s = (const uint8_t *)(uintptr_t)ib;
    uint64_t plo, phi; int pw;
    if (!ib || !etr_vkn_lk_pool(LK(c), s, (uint64_t)count, &plo, &phi, &pw)) return -1;   // [3.14] (= vkn_pool_find)
    uint8_t *cpu;
    if (ring_alloc(c, ((uint64_t)count * 2 + 15) & ~15ull, 16, buf, off, &cpu)) return -1;
    uint16_t *d = (uint16_t *)(void *)cpu;
    const int rs = c->restart && is_strip(prim); const uint8_t ri = (uint8_t)c->rindex;   // (the restart index's low byte -> Vulkan's 0xffff)
    for (int k = 0; k < count; k++) d[k] = rs && s[k] == ri ? 0xffffu : s[k];
    KA(c, c_idx8, 1); KA(c, c_idx8_n, (uint64_t)count);
    return 0;
}
// [хвосты 26.11] the "в" writer variant's layout: the program's sets + the writer's set (made once a program, the first caller wins)
static VkPipelineLayout writer_layout(gprog *g, VkDescriptorSetLayout wdsl) {
    uintptr_t have = atomic_load_explicit(&g->pl_w, memory_order_acquire);
    if (have) return (VkPipelineLayout)have;
    const vkn_dev *d = vkn_device(); if (!d || !wdsl) return VK_NULL_HANDLE;
    VkDescriptorSetLayout sets[4]; uint32_t n = 0;
    if (g->heaps) { sets[n++] = g->hl[0]; sets[n++] = g->hl[1]; }
    sets[n++] = g->dsl; sets[n++] = wdsl;
    VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = n, .pSetLayouts = sets};
    if (pc16_on()) { pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &k_pc_range; }   // [3.7] (the same ranges as g->pl: the sets 0..si stay valid)
    VkPipelineLayout p = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(d->dev, &pi, NULL, &p) || !p) return VK_NULL_HANDLE;
    if (!atomic_compare_exchange_strong_explicit(&g->pl_w, &have, (uintptr_t)p, memory_order_acq_rel, memory_order_acquire)) { vkDestroyPipelineLayout(d->dev, p, NULL); p = (VkPipelineLayout)have; }
    return p;
}
// [5.13 30.11] the "в" writer's set at si + 1. DM_VK_NATIVE_VIS_WPC=1: one set with offset 0 for every bracket (the stamp is pushed), so it
// is bound again only when the layout it was bound with is not this draw's writer layout, the set / offset differ, or a bind since may
// have disturbed it (Vulkan: binding a lower set with a layout not compatible for that set disturbs the higher ones - the program set
// with another layout, the heap sets, anything else bound at si + 1: those sites clear wb_ok). At WPC=0 / 2 the offset is the bracket's.
static void wb_bind(dctx *c, VkCommandBuffer cb, VkPipelineLayout wpl, uint32_t si, VkDescriptorSet set, uint32_t dyn) {
    if ((g_cost & ETR_COST_SET) && c->wb_ok && c->wb_pl == wpl && c->wb_set == set && c->wb_dyn == dyn && c->wb_spl == c->set_pl) { KA(c, c_w_skept, 1); return; }
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, wpl, si + 1, 1, &set, 1, &dyn);
    c->wb_ok = 1; c->wb_pl = wpl; c->wb_set = set; c->wb_dyn = dyn; c->wb_spl = c->set_pl;
    KA(c, c_w_sbind, 1);
}
// [5.15 30.11] the predicate set of a merged conditional draw (3.6б-2) at si + 1 through the same cache (no dynamic offset: wb_dyn ~0)
static void cs_bind(dctx *c, VkCommandBuffer cb, VkPipelineLayout cpl, uint32_t si, VkDescriptorSet set) {
    if ((g_cost & ETR_COST_SET) && c->wb_ok && c->wb_pl == cpl && c->wb_set == set && c->wb_dyn == 0xffffffffu && c->wb_spl == c->set_pl) return;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, cpl, si + 1, 1, &set, 0, NULL);
    c->wb_ok = 1; c->wb_pl = cpl; c->wb_set = set; c->wb_dyn = 0xffffffffu; c->wb_spl = c->set_pl;
    KA(c, c_mc_bind, 1);
}
// ---------------------------------------------------------------- [1.4 27.11] vertex streams (hle_etr_vkn_vb1.h)
// The pipeline's vertex layout (the key's vtx): the streams it declares (an enabled attribute reads them - vkn_pso.c makes a binding of
// those only; a format it cannot translate still counts here: a superset), those read per vertex with a stride, the strides. pk NULL:
// every stream declared, none folded (the exact binding).
static void vb_lay(dctx *c, const vkn_pso_key *pk, uint32_t *decl, uint32_t *fold, uint16_t *st) {
    if (!pk) { *decl = (1u << NVB) - 1; *fold = 0; memset(st, 0, sizeof *st * NVB); return; }
    if (c->ly_vtx != pk->vtx + 1) {
        uint32_t d = 0, f = 0; uint16_t t[NVB]; memset(t, 0, sizeof t);
        const vkn_pso_vtx *v = vkn_pso_vtx_get(pk->vtx);
        for (uint32_t a = 0; v && a < v->nattr && a < VKN_PSO_LOCS; a++) if (v->a[a].fmt && v->a[a].stream < v->nstream && v->a[a].stream < NVB) d |= 1u << v->a[a].stream;
        for (uint32_t q = 0; v && q < NVB; q++) if ((d >> q & 1) && v->s[q].stride && v->s[q].stride <= 0xffff && !v->s[q].divisor) { f |= 1u << q; t[q] = (uint16_t)v->s[q].stride; }
        c->ly_vtx = pk->vtx + 1; c->ly_decl = d; c->ly_fold = f; memcpy(c->ly_st, t, sizeof t);
    }
    *decl = c->ly_decl; *fold = c->ly_fold; memcpy(st, c->ly_st, sizeof *st * NVB);
}
// The binds of a draw's streams 0..nvb-1 (but skip) at VB1 mode m: bmask = the streams bound (all at 0 / 2, the declared ones at 1),
// fm = the folded ones at base[] with vertexOffset v (+ kmin..kmax: a run's own offsets). m 0: nothing folds (the path before 1.4).
// m 2: planned against the shadow of what =1 would have bound, checked, counted; drawn exactly. count 0: a plan only (nothing counted,
// the shadow untouched).
typedef struct { uint32_t bmask, fm; int32_t v; uint64_t base[NVB]; } vbplan;
static void vb_make(dctx *c, int m, uint32_t nvb, const VkBuffer *vb, const uint64_t *vo, uint32_t decl, uint32_t fold, const uint16_t *st,
                    int64_t kmin, int64_t kmax, uint32_t skip, int count, vbplan *pl) {
    if (nvb > NVB) nvb = NVB;
    const uint32_t all = ((1u << nvb) - 1) & ~skip;
    pl->bmask = all; pl->fm = 0; pl->v = 0;
    if (!m) return;
    const uint32_t dm = all & decl;
    if (m == 1) { pl->bmask = dm; if (count && (all & ~decl)) KA(c, c_vb1_undecl, __builtin_popcount(all & ~decl)); }
    uint32_t fm = fold & dm;
    if (!fm) return;
    const int sh = m == 2;
    const int r = etr_vkn_vb1_plan(fm, vb, vo, st, !(g_cost & ETR_COST_VB) ? 0 : sh ? c->sh_vbm : c->vbm, sh ? c->sh_vbb : c->vbb, sh ? c->sh_vbo : c->vbo, kmin, kmax, pl->base, &pl->v);
    if (r < 0) { if (count) KA(c, c_vb1_nofit, 1); pl->v = 0; fm = 0; }
    else if (count) {
        KA(c, c_vb1_draw, 1); KA(c, c_vb1_str, __builtin_popcount(fm)); KA(c, c_vb1_bind, __builtin_popcount((uint32_t)r));
        if (dm & ~fm) KA(c, c_vb1_exact, __builtin_popcount(dm & ~fm));
    }
    if (sh) {   // =2: the addresses checked; the shadow as =1 binds; drawn exactly
        if (count) {
            if (fm) { KA(c, c_vb1_vcmp, 1); if (etr_vkn_vb1_check(fm, vo, st, pl->base, pl->v)) KA(c, c_vb1_vmis, 1); }
            for (uint32_t q = 0; q < nvb; q++) if (dm >> q & 1) { c->sh_vbb[q] = vb[q]; c->sh_vbo[q] = fm >> q & 1 ? pl->base[q] : vo[q]; c->sh_vbm |= 1u << q; }
        }
        pl->v = 0; fm = 0;
    }
    pl->fm = fm;
}
static void vb_apply(dctx *c, VkCommandBuffer cb, uint32_t nvb, const VkBuffer *vb, const uint64_t *vo, const vbplan *pl) {
    if (nvb > NVB) nvb = NVB;
    for (uint32_t q = 0; q < nvb; q++) {
        if (!(pl->bmask >> q & 1)) continue;
        const VkDeviceSize o = pl->fm >> q & 1 ? pl->base[q] : vo[q];
        if (!(g_cost & ETR_COST_VB) || !(c->vbm >> q & 1) || c->vbb[q] != vb[q] || c->vbo[q] != o) {
            vkCmdBindVertexBuffers(cb, q, 1, &vb[q], &o); c->vbb[q] = vb[q]; c->vbo[q] = o; c->vbm |= 1u << q;
            KA(c, c_vb_bind, 1);
        }
    }
}
// a packet's streams (vb1 0: the path before 1.4); single: one draw (a VS reading VertexIndex keeps the exact binding), else a merged run
static void vb_pkt(dctx *c, const etr_vkn_pkt *p, int single, int64_t kmin, int64_t kmax, uint32_t skip, int count, vbplan *pl) {
    const int m = p->vb1 ? etr_vkn_vb1_mode() : 0;
    uint32_t fold = p->vfold;
    if (single && (p->indirect || p->vvid)) { if (m && count && (p->vfold & p->vdecl)) { if (p->indirect) KA(c, c_vb1_ind, 1); else KA(c, c_vb1_vid, 1); } fold = 0; }
    vb_make(c, m, p->nvb, p->vb, p->vbo, p->vdecl, fold, p->vst, kmin, kmax, skip, count, pl);
}
// [3.8 26.11] the sort's replay (hle_etr_vkn_sort.c): one held draw recorded through the same bound-state caches as draw_body's own binds
// (the pipeline through 2.2's cache, the dynamic state of the packet - all of it for the first packet of a replay -, the heap sets, the
// program's set, the writer's set, the streams, the index buffer: at offset 0 with firstIndex when first_index). Bit 0 of the result: a
// pipeline bind; bit 1: an index bind.
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index);
void etr_vkn_draw_emit_end(int ctx);
// [5.12 30.11] DM_VK_NATIVE_IB1 (g_ib1 above): how a draw binds its index buffer b at offset off (index size isz, type it): *bo the offset to
// bind, *fi the draw's firstIndex. direct 0 (an indirect draw: the engine's record counts from off) keeps off. At =2 the draw binds as =0 and
// the shadow of =1's bound state (c->sh_ib*) counts the binds =1 would make; its first index is checked against off.
static void ib1_plan(dctx *c, VkBuffer b, uint64_t off, uint64_t isz, int it, int direct, uint64_t *bo, uint32_t *fi) {
    *bo = off; *fi = 0;
    if (!g_ib1) return;
    const int ok = direct && isz && off % isz == 0 && off / isz <= UINT32_MAX;
    if (direct && !ok) KA(c, c_ib1_old, 1);
    if (g_ib1 == 1) { if (ok) { *bo = 0; *fi = (uint32_t)(off / isz); KA(c, c_ib1_fi, 1); } return; }
    const uint64_t wo = ok ? 0 : off;   // =2: what =1 would bind
    if (ok) { const uint32_t f = (uint32_t)(off / isz); KA(c, c_ib1_cmp, 1); if (wo + (uint64_t)f * isz != off) KA(c, c_ib1_mis, 1); KA(c, c_ib1_fi, 1); }
    if (!(g_cost & ETR_COST_IB) || c->sh_ibb != b || c->sh_ibo != wo || c->sh_ibt != it) { c->sh_ibb = b; c->sh_ibo = wo; c->sh_ibt = it; KA(c, c_ib1_would, 1); }
}
// [5.1 29.11] DM_VK_NATIVE_CEIL's "instanceCount 0" (hle_etr_vkn_ceil.h): n draws recorded as one vkCmdDrawIndexedIndirect of n records of the
// context's ring {count, 0, 0, 0, 0} - the shape of a hidden "в" draw. 1 = recorded (the caller draws nothing else); 0 = no room (counted).
static int ceil_zero(dctx *c, VkCommandBuffer cb, uint32_t n, uint32_t count) {
    VkBuffer b; uint64_t o; uint8_t *p;
    if (!n || ring_alloc(c, 20ull * n, 16, &b, &o, &p)) { etr_vkn_ceil_note(ETR_CEIL_N_ZERO_NOROOM, 1); return 0; }
    uint32_t *w = (uint32_t *)(void *)p;
    for (uint32_t k = 0; k < n; k++) { w[5 * k] = count; w[5 * k + 1] = 0; w[5 * k + 2] = 0; w[5 * k + 3] = 0; w[5 * k + 4] = 0; }
    vkCmdDrawIndexedIndirect(cb, b, o, n, 20);
    etr_vkn_ceil_note(ETR_CEIL_N_ZERO, n);
    return 1;
}
// [5.15е] etr_vkn_dynv t_emit_dv; VkCommandBuffer t_emit_cb; -> t_D (dtls)
static int emit_core(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index, VkBuffer rb, VkDeviceSize ro, uint32_t *rw);
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) { return emit_core(ctx, cb, p, first, first_index, VK_NULL_HANDLE, 0, NULL); }
// [2.2 27.11] the same draw from a record of the visibility counter (hle_etr_vkn_merge.c: a single draw of a run under a "в" condition);
// the binds as etr_vkn_draw_emit with first_index 0; the record rw gets the command it would be ({count, 1, 0, [1.4] vertexOffset, 0})
int etr_vkn_draw_emit_rec(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, VkBuffer rb, VkDeviceSize ro, uint32_t *rw);
int etr_vkn_draw_emit_rec(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, VkBuffer rb, VkDeviceSize ro, uint32_t *rw) { return emit_core(ctx, cb, p, first, 0, rb, ro, rw); }
static int emit_core(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index, VkBuffer rb, VkDeviceSize ro, uint32_t *rw) {
    DTLS;   // [5.15е]
    if (ctx < 0 || ctx >= CTX_N || !cb || !p) return 0;
    dctx *c = &g_dc[ctx]; int out = 0;
    if (c->cb != cb) return 0;   // (another recording: nothing of it can be bound here)
    if (etr_vkn_state_bind_pipe(ctx, cb, p->pipe)) out |= 1;
    if (first) etr_vkn_state_dyn_first(ctx, cb, &p->dv); else etr_vkn_state_dyn_emit(cb, &p->dv, &t_emit_dv);
    t_emit_dv = p->dv; t_emit_cb = cb;
    if (p->hs[0] && (!c->heaps || !(g_cost & ETR_COST_HEAP))) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, 0, 2, p->hs, 0, NULL); c->heaps = 1; c->wb_ok = 0;   // [5.13]
        KA(c, c_heap_bind, 1);
    }
    if (!p->hs[0]) c->heaps = 0;
    if (!(g_cost & ETR_COST_SET) || c->set != p->set || c->set_pl != p->pl || c->ndyn != p->ndyn || memcmp(c->dyn, p->dyn, sizeof *p->dyn * p->ndyn)) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, p->si, 1, &p->set, p->ndyn, p->dyn);
        if (c->set_pl != p->pl) c->wb_ok = 0;   // [5.13] (another layout at si disturbs si + 1)
        c->set = p->set; c->set_pl = p->pl; c->ndyn = p->ndyn; memcpy(c->dyn, p->dyn, sizeof *p->dyn * p->ndyn);
        KA(c, c_set_bind, 1);
    }
    if (p->wpl && p->wset) wb_bind(c, cb, p->wpl, p->si, p->wset, p->wdyn);   // [5.13 30.11] (kept when it stays valid)
    if (p->has_pc) vkCmdPushConstants(cb, p->wpl ? p->wpl : p->pl, k_pc_range.stageFlags, 0, ETR_PC16_BYTES, p->pc);   // [3.7] its own bytes
    vbplan vp; vb_pkt(c, p, 1, 0, 0, 0, 1, &vp); vb_apply(c, cb, p->nvb, p->vb, p->vbo, &vp);   // [1.4 27.11]
    if (!c->null_vb || !(g_cost & ETR_COST_VB)) { vkCmdBindVertexBuffers(cb, VKN_PSO_NULL_BINDING, 1, &p->nullb, &p->nullo); c->null_vb = 1; }
    const uint64_t sz = p->itype == VK_INDEX_TYPE_UINT32 ? 4 : 2;
    uint64_t io = 0; uint32_t fi = 0;   // [5.12 30.11] the caller's first_index (the sort's replay), else DM_VK_NATIVE_IB1 for a direct packet
    if (first_index) fi = (uint32_t)(p->ibo / sz);
    else ib1_plan(c, p->ib, p->ibo, sz, (int)p->itype, !p->indirect, &io, &fi);
    if (!(g_cost & ETR_COST_IB) || c->ibb != p->ib || c->ibo != io || c->ibt != (int)p->itype) {
        vkCmdBindIndexBuffer(cb, p->ib, io, (VkIndexType)p->itype); c->ibb = p->ib; c->ibo = io; c->ibt = (int)p->itype; out |= 2;
        KA(c, c_ib_bind, 1);
    }
    if (rb && rw) { rw[0] = p->count; rw[1] = 1; rw[2] = fi; rw[3] = (uint32_t)vp.v; rw[4] = 0; }   // [2.2 27.11] the command this draw would be ([5.12] its firstIndex)
    if (etr_vkn_ceil_zero(ctx) && ceil_zero(c, cb, 1, p->indirect ? 0 : p->count)) { if (rb) KA(c, c_draw_fold, 1); }   // [5.1] DM_VK_NATIVE_CEIL
    else if (rb) {   // [2.2 27.11] from a record of the visibility counter ([1.4] its vertexOffset)
        vkCmdDrawIndexedIndirect(cb, rb, ro, 1, 20); KA(c, c_draw_fold, 1);
    } else if (p->indirect) vkCmdDrawIndexedIndirect(cb, p->ab, p->abo, 1, 20);
    else vkCmdDrawIndexed(cb, p->count, 1, fi, vp.v, 0);
    return out;
}
// [2.2 27.11] a "в"-conditional draw of draw_body from a record of the visibility counter: the command it would be (direct: {count, 1, 0,
// 0, 0} - the index buffer is bound at the draw's offset; indirect: a copy of the engine's record by device address at the apply), its
// condition in the entry. 0 = *rb / *ro hold the record; -1 = draw as before (not armed - that arms the next recording -, full, no address)
static int fold_rec(int i, uint32_t cw, int ind, int count, uint32_t fi, int32_t vo, VkBuffer abuf, uint64_t aoff, VkBuffer *rb, VkDeviceSize *ro, uint32_t tag) {   // ([5.12] fi: firstIndex)
    DTLS;   // [5.15е]
    uint64_t src = 0;
    if (ind && !(src = etr_vkn_vis_fold_src(abuf, aoff))) return -1;
    uint32_t *w, k;
    if (etr_vkn_vis_fold_take(i, 1, rb, ro, &w, &k)) return -1;
    if (ind) { w[0] = 0; w[1] = 1; w[2] = 0; w[3] = 0; w[4] = 0; }   // (replaced by the copy before any draw reads it)
    else { w[0] = (uint32_t)count; w[1] = 1; w[2] = fi; w[3] = (uint32_t)vo; w[4] = 0; }   // ([1.4 27.11] vo: the folded stream's vertexOffset; [5.12] fi)
    etr_vkn_vis_fold_cond(i, k, cw, src);
    if (tag) etr_vkn_vis_fold_tag(i, k, tag);   // [5.4 30.11] the predictor learns from this record's verdict
    etr_vkn_vis_fold_note(ind ? ETR_VIS_F_IND : ETR_VIS_F_ONE, 1);
    return 0;
}
void etr_vkn_draw_emit_end(int ctx) { DTLS; if (t_emit_cb) etr_vkn_state_dyn_left(ctx, t_emit_cb, &t_emit_dv); t_emit_cb = VK_NULL_HANDLE; }
// [3.6б 27.11] a merged run (hle_etr_vkn_merge.c): the merged pipeline, the first draw's dynamic state, heaps and writer set, the WINDOW set
// at the first draw's dynamic offsets, the first draw's streams, the records at ETR_MRG_REC_BINDING, the index buffer at 0, one
// vkCmdDrawIndexedIndirect over the n commands (stride 20) - through the same bound-state caches as etr_vkn_draw_emit. 0 = recorded.
int etr_vkn_draw_ring(int ctx, uint64_t bytes, VkBuffer *buf, VkDeviceSize *off, void **cpu) {
    if (ctx < 0 || ctx >= CTX_N || !bytes) return -1;
    uint8_t *p; uint64_t o;
    if (ring_alloc(&g_dc[ctx], (bytes + 15) & ~15ull, 16, buf, &o, &p)) return -1;
    *off = o; *cpu = p;
    return 0;
}
// [1.4 27.11] the vertexOffset V0 a run of first draw p would be drawn with (its draws' own k in kmin..kmax): its commands and records carry
// V0 + k (hle_etr_vkn_merge.c flush_run); 0 = folded (*v0 set), -1 = not folded (*v0 = 0: the streams at the first draw's offsets)
int etr_vkn_draw_run_v0(int ctx, const etr_vkn_pkt *p, int32_t kmin, int32_t kmax, int32_t *v0) {
    DTLS;   // [5.15е]
    *v0 = 0;
    if (ctx < 0 || ctx >= CTX_N || !p) return -1;
    vbplan vp; vb_pkt(&g_dc[ctx], p, 0, kmin, kmax, 1u << ETR_MRG_REC_BINDING, 0, &vp);
    if (!vp.fm) return -1;
    *v0 = vp.v;
    return 0;
}
static int emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff,
                    int vb1, int32_t kmin, int32_t kmax, int32_t v0) {
    DTLS;   // [5.15е]
    // [5.4г 1.12] n = 1 too: a held pre-pass draw without its full program set (5.15б) goes as a run of one (flush_run sends no other single
    // here); fast62 refused it (n < 2) and one_by_one skipped it - ~47 pre-pass draws a frame never drawn ("NOT DRAWN" of pre2 min)
    if (ctx < 0 || ctx >= CTX_N || !cb || !p || !x || !x->mpipe || !x->wset || n < 1) return -1;
    dctx *c = &g_dc[ctx];
    if (c->cb != cb) return -1;
    vbplan vp;   // [1.4 27.11] (vb1 0: the path before 1.4 - every stream at the first draw's offset)
    if (x->mp && x->mp->pull) memset(&vp, 0, sizeof vp);   // [5.15д] (a pulled program: no stream; its commands carry vertexOffset 0)
    else if (vb1) {
        vb_pkt(c, p, 0, kmin, kmax, 1u << ETR_MRG_REC_BINDING, 1, &vp);
        if ((vp.fm ? (int64_t)vp.v : -1) != (int64_t)v0) return -1;   // (the records were made for another V0)
        if (vp.fm) KA(c, c_vb1_run, 1); else KA(c, c_vb1_run_no, 1);
    } else vb_make(c, 0, p->nvb, p->vb, p->vbo, 0, 0, p->vst, 0, 0, 1u << ETR_MRG_REC_BINDING, 0, &vp);
    etr_vkn_state_bind_pipe(ctx, cb, x->mpipe);
    if (n > 1 && etr_vkn_fsprog_armed(ctx)) etr_vkn_fsprog_more(ctx, n - 1);   // [5.20 V0b 2.12] (the bind counted one draw of the run)
    etr_vkn_state_dyn_first(ctx, cb, &p->dv);
    t_emit_dv = p->dv; t_emit_cb = cb;
    if (p->hs[0] && (!c->heaps || !(g_cost & ETR_COST_HEAP))) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, 0, 2, p->hs, 0, NULL); c->heaps = 1;
        KA(c, c_heap_bind, 1);
    }
    c->wb_ok = 0;   // [5.13 30.11] (a run binds its own sets at si / si + 1)
    if (!p->hs[0]) c->heaps = 0;
    uint32_t rdyn[ETR_SORT_NDYN]; const uint32_t *dy = p->dyn;   // [5.15в] a block read through its address: the window set's zero block at 0
    if (x->mp && x->mp->bda && p->ndyn <= ETR_SORT_NDYN) { memcpy(rdyn, p->dyn, sizeof *rdyn * p->ndyn); for (uint32_t q = 0; q < p->ndyn; q++) if (x->mp->dword[q] >= 0) rdyn[q] = 0; dy = rdyn; }
    if (!(g_cost & ETR_COST_SET) || c->set != x->wset || c->set_pl != p->pl || c->ndyn != p->ndyn || memcmp(c->dyn, dy, sizeof *dy * p->ndyn)) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, p->si, 1, &x->wset, p->ndyn, dy);
        c->set = x->wset; c->set_pl = p->pl; c->ndyn = p->ndyn; memcpy(c->dyn, dy, sizeof *dy * p->ndyn);
        KA(c, c_set_bind, 1);
    }
    if (p->wpl && p->wset) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->wpl, p->si + 1, 1, &p->wset, 1, &p->wdyn);
    if (x->cset && x->cpl) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, x->cpl, p->si + 1, 1, &x->cset, 0, NULL); KA(c, c_mc_bind, 1); }   // [3.6б-2]
    if (p->has_pc) vkCmdPushConstants(cb, p->wpl ? p->wpl : p->pl, k_pc_range.stageFlags, 0, ETR_PC16_BYTES, p->pc);   // (the merged modules read the records; the
                                                                                                                       //  first draw's bytes keep the layout's range defined)
    vb_apply(c, cb, p->nvb, p->vb, p->vbo, &vp);   // [1.4 27.11]
    if (!c->null_vb || !(g_cost & ETR_COST_VB)) { vkCmdBindVertexBuffers(cb, VKN_PSO_NULL_BINDING, 1, &p->nullb, &p->nullo); c->null_vb = 1; }
    vkCmdBindVertexBuffers(cb, ETR_MRG_REC_BINDING, 1, &rbuf, &roff);   // the records (a stream of the engine there: never merged)
    c->vbb[ETR_MRG_REC_BINDING] = rbuf; c->vbo[ETR_MRG_REC_BINDING] = roff; c->vbm |= 1u << ETR_MRG_REC_BINDING;
    if (!(g_cost & ETR_COST_IB) || c->ibb != p->ib || c->ibo != 0 || c->ibt != (int)p->itype) {
        vkCmdBindIndexBuffer(cb, p->ib, 0, (VkIndexType)p->itype); c->ibb = p->ib; c->ibo = 0; c->ibt = (int)p->itype;
        KA(c, c_ib_bind, 1);
    }
    if (etr_vkn_ceil_key(ctx, 0, 1) & VKN_PSO_CEIL_FS) etr_vkn_ceil_note(ETR_CEIL_N_RUN, 1);   // [5.1] (a run keeps its merged fragment module)
    // [5.1] DM_VK_NATIVE_CEIL; [5.4г] a phase-2 run of the two-phase pre-pass (its commands are the box test's: hle_etr_vkn_hiz.c); [5.4б] RUNS_CNT
    if (!(etr_vkn_ceil_zero(ctx) && ceil_zero(c, cb, n, 0)) && (!etr_vkn_hiz_run || etr_vkn_hiz_run(ctx, cb, cbuf, coff, n)) && etr_vkn_vis_fold_run(ctx, cb, cbuf, coff, n))
        vkCmdDrawIndexedIndirect(cb, cbuf, coff, n, 20);
    KA(c, c_mrg_cmds, 1); KA(c, c_mrg_draws, n);
    return 0;
}
int etr_vkn_draw_emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff) {
    return emit_run(ctx, cb, p, x, n, cbuf, coff, rbuf, roff, 0, 0, 0, 0);
}
// [1.4 27.11] the same with the streams folded at V0 (etr_vkn_draw_run_v0's: -1 = not folded); the commands carry V0 + k
int etr_vkn_draw_emit_run2(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff,
                           int32_t kmin, int32_t kmax, int32_t v0) {
    return emit_run(ctx, cb, p, x, n, cbuf, coff, rbuf, roff, 1, kmin, kmax, v0);
}
_Static_assert((int)ETR_SORT_NVB == (int)NVB && (int)ETR_SORT_NDYN == (int)NDYN && (int)ETR_SORT_NULL_BINDING == (int)VKN_PSO_NULL_BINDING && (int)ETR_SORT_PC == (int)ETR_PC16_BYTES,
               "the sort's packet holds what a draw binds");
// [3.8 26.11] the program's fragment stage has storage bindings (it may write memory: its draws keep their place)
static int fs_storage(const gprog *g) {
    for (int k = 0; k < g->nb; k++) if (g->bst[k] == 4 && (g->b[k].source == S_STORAGE || g->b[k].source == S_IMAGE)) return 1;
    return 0;
}
// a vertex stream's buffer: our pools, virtual pools, a copy of the bound range (<= 256 KB), else zeros (counted) - [3.8 26.11] out of the
// bind loop of draw_body, so that a draw the sort takes resolves its streams the same way
static int vb_get(dctx *c, const etr_vkn_range *v, VkBuffer *vbp, uint64_t *vop) {   // ([5.15д] 1 = in our pools: a buffer with a device address)
    VkBuffer vb = g_zero.buf; uint64_t vo = g_zero.off;
    const uint64_t vn = v->size ? v->size : 1;   // [2.13] our pools, virtual pools, a copy of the bound range (<= 256 KB), else zeros
    const int rv = v->addr ? etr_vkn_lk_resolve(LK(c), (const void *)(uintptr_t)v->addr, vn, &vb, &vo) : ETR_RES_NONE;   // [3.14] cached
    if (rv == ETR_RES_VIRT) KA(c, c_vb_virt, 1);
    if (rv == ETR_RES_VSPLIT && vn > (64u << 10)) {   // a big bound range over two physical pieces: its first piece when it holds 64 KB (the draw reads from the start; counted)
        uint64_t vl = 0;
        if (etr_vkn_lk_piece(LK(c), (const void *)(uintptr_t)v->addr, vn, &vb, &vo, &vl) >= 0 && vl >= (64u << 10)) { KA(c, c_vb_cut, 1); *vbp = vb; *vop = vo; return 0; }   // ([5.15д] its first piece only: not pulled)
    }
    if (rv < 0) {
        if (v->addr && !ring_copy(c, v->addr, vn, 16, &vb, &vo)) { KA(c, c_vb_copy, 1); KA(c, c_vb_copy_b, vn); }
        else { vb = g_zero.buf; vo = g_zero.off; KA(c, c_vb_zero, 1); }
    }
    *vbp = vb; *vop = vo;
    return rv == ETR_RES_OURS || rv == ETR_RES_VIRT;
}
// [1.4 27.11] a packet's streams 0..ns-1 and its vertex layout (etr_vkn_pkt.vb1..vst); at VB1=1 a stream the pipeline does not declare is
// neither resolved nor bound (VK_NULL_HANDLE, 0 in the packet)
static void vb_fill(dctx *c, const gprog *g, int gsback, const vkn_pso_key *pk, etr_vkn_pkt *q, int32_t ns) {
    const int m = etr_vkn_vb1_mode();
    uint32_t decl = (1u << NVB) - 1, fold = 0; uint16_t st[NVB]; memset(st, 0, sizeof st);
    if (m) vb_lay(c, pk, &decl, &fold, st);
    q->vb1 = m != 0; q->vvid = g->vb_vid || (gsback && g->vb_out); q->vdecl = (uint16_t)decl; q->vfold = (uint16_t)fold; memcpy(q->vst, st, sizeof q->vst);
    q->nvb = (uint32_t)ns; q->vpool = 0;
    for (int s = 0; s < ns; s++) {
        if (m == 1 && !(decl >> s & 1)) { q->vb[s] = VK_NULL_HANDLE; q->vbo[s] = 0; }
        else if (vb_get(c, &c->vb[s], &q->vb[s], &q->vbo[s])) q->vpool |= (uint16_t)(1u << s);   // [5.15д]
    }
}
// [3.7] the 16 bytes block 8 of NVN stage ns shows the shader now: the recording's last (0, 16) update of the address its slot 8 binds
// (or row 0 of the copy of another form), else the game's memory there, else zeros (nothing bound: what zero_desc gives)
static void pc_bytes(dctx *c, const etr_vkn_ops_ctx *st, int ns, uint8_t out[16]) {
    memset(out, 0, 16);
    const etr_vkn_range r = st ? st->ub[ns][8] : (etr_vkn_range){0, 0};
    if (!r.addr || !r.size) { KA(c, c_pc_zero, 1); return; }
    for (uint32_t k = 0; k < c->nov; k++)
        if (c->ov[k].addr == r.addr) {
            if (c->ov[k].pc_only) memcpy(out, c->ov[k].pc, 16);
            else if (c->ov[k].cpu) memcpy(out, c->ov[k].cpu, c->ov[k].size < 16 ? c->ov[k].size : 16);
            return;
        }
    const void *p = (const void *)(uintptr_t)r.addr;
    if (etr_vkn_lk_known(LK(c), p, 16)) memcpy(out, p, 16);   // [3.14] (known includes every pool)
    else KA(c, c_pc_none, 1);
}
// [3.7] =2: the bytes the ring path's descriptor of each would-be stage names against what the push constants would carry
static void pc_verify(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, const resolved *rs) {
    for (int k = 0; k < g->nb && (uint32_t)k < rs->nd; k++) {
        const int s = g->bst[k];
        if (!(g->pc_would >> s & 1) || g->b[k].source != S_UNIFORM || g->b[k].slot != 8) continue;
        uint8_t want[16]; pc_bytes(c, st, k_ns[s], want);
        const uint8_t *have = rs->d[k].src;
        atomic_fetch_add_explicit(&c_pc_cmp, 1, RLX);
        if (have && !memcmp(have, want, 16)) continue;
        const uint64_t m = atomic_fetch_add_explicit(&c_pc_mis, 1, RLX);
        if (m < 4) {
            uint32_t a[4] = {0}, b[4]; memcpy(b, want, 16); if (have) memcpy(a, have, 16);
            LOG(RED "[vkn] pc16 verify: stage %d of bundle %016llx: the ring path reads %08x %08x %08x %08x%s, the push constants would carry %08x %08x %08x %08x",
                s, (unsigned long long)g->skey[s], a[0], a[1], a[2], a[3], have ? "" : " (no CPU bytes)", b[0], b[1], b[2], b[3]);
        }
    }
}
// [3.14 26.11] The program set by content (the header): the memo of g in this context; every binding's inputs against the memo's, a changed
// or never-reusable one resolved alone; the memo's set when no descriptor changed. =2: the full resolve of today too, compared, and drawn.
static _Atomic uint32_t g_v_told;
// [5.15е] const resolved *t_last_rs; -> t_D (dtls)   // [3.6б 27.11] the descriptors of the draw's set (its window set is made from them)
static int draw_set_fast(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, int i, float vw, float vh, VkDescriptorSet *setp, uint32_t *ndynp, uint32_t *dyn) {
    DTLS;   // [5.15е]
#define rs (D->sf_rs)
    /* [5.15е] -> t_D */
    t_last_rs = NULL;
    t_draw_ctx = i;   // [pic29]
    if (etr_vkn_stale_draw_key) etr_vkn_stale_draw_key(g->skey[4] ? g->skey[4] : g->skey[0]);   // [С4/1 fast30]
    memo *m = g_set0 ? NULL : memo_get(c, g);
    c->last_m = m;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t ndyn = 0;
    if (g_set0) {   // [dl 28.11] hle_etr_vkn_set0.inc
        const int r0 = s0_run(c, g, st, i, vw, vh, &rs, &m, &set);
        c->last_m = r0 ? NULL : m;
        if (r0) return -1;
    } else if (!m) {   // (no memory for a memo: today's way)
        if (resolve(c, g, st, vw, vh, &rs) || !(set = set_for(c, g, &rs))) return -1;
    } else {
        const uint64_t mg = vkn_pool_map_gen(), tg = g_memo_texid ? etr_vkn_tex_rec_gen() : etr_vkn_tex_epoch ? etr_vkn_tex_epoch() : 0;   // [3.14б] (records only: the id's own count is an input)
        c->mg_now = mg;   // (ubo_word's one-range window holds for this generation)
        const int fresh = !m->ok || m->rec != c->mm_rec;
        const int okb = !fresh && m->mgen == mg, okt = !fresh && m->tgen == tg;
        int changed = fresh || !m->set || m->sgen != c->sgen || !(g_cost & ETR_COST_SETCACHE), nres = 0;
        if (fresh) KA(c, c_mm_fresh, 1);
        VkSampler defs = VK_NULL_HANDLE;
        for (int k = 0; k < g->nb; k++) {
            bin in; const int cls = bin_of(c, g, st, vw, vh, k, &in);
            const int can = cls == 0 ? !fresh : cls == 1 ? okb : cls == 2 ? okt : 0;
            if (can && !m->ri[k].vol && m->in[k].a == in.a && m->in[k].b == in.b && m->in[k].c == in.c) { rs.d[k] = m->d[k]; replay(c, &m->ri[k]); continue; }
            rdesc nd; rinfo ri;
            t_uw_quiet = 1;   // ([fast32] the word reads of this binding were counted by bin_of)
            const int bad = resolve_one(c, g, st, vw, vh, k, &nd, &ri, &defs);
            t_uw_quiet = 0;
            if (bad) { m->ok = 0; c->last_m = NULL; return -1; }
            if (!changed && !desc_same(&nd, &m->d[k])) changed = 1;
            rs.d[k] = nd; m->d[k] = nd; m->in[k] = in; m->ri[k] = ri; nres++;
            if (ri.vol) KA(c, c_mm_vol, 1);
        }
        rs.nd = g->nb;
        m->ok = 1; m->rec = c->mm_rec; m->mgen = mg; m->tgen = tg;
        KA(c, c_mm_hit, (uint64_t)(g->nb - nres)); KA(c, c_mm_res, (uint64_t)nres);
        if (!changed) { set = m->set; KA(c, c_mm_set, 1); if (!nres) KA(c, c_set_fast, 1); }
        else {
            KA(c, c_mm_look, 1);
            if (!(set = set_for(c, g, &rs))) { m->ok = 0; return -1; }
            m->set = set; m->sgen = c->sgen;
        }
    }
    for (uint32_t k = 0; k < rs.nd && ndyn < NDYN; k++) if (rs.d[k].dynamic) dyn[ndyn++] = rs.d[k].dyn;
    t_last_rs = &rs;
    if (g_fast == 2 && m) {   // verify: today's full resolve of the same draw (drawn), compared binding by binding
#define rv (D->sf_rv)
        /* [5.15е] -> t_D */
        VkDescriptorSet set2;
        if (resolve(c, g, st, vw, vh, &rv) || !(set2 = set_for(c, g, &rv))) return -1;
        int bad = -1, vols = 0; uint32_t n2 = 0, dyn2[NDYN];
        for (uint32_t k = 0; k < rv.nd && n2 < NDYN; k++) if (rv.d[k].dynamic) dyn2[n2++] = rv.d[k].dyn;
        for (int k = 0; k < g->nb; k++) {
            if (m->ri[k].vol) { vols++; continue; }   // (a ring copy is a new copy each time: not comparable)
            if (!desc_same(&rs.d[k], &rv.d[k]) || (rs.d[k].dynamic && rs.d[k].dyn != rv.d[k].dyn)) { if (bad < 0) bad = k; }
        }
        if (bad < 0 && !vols && (set2 != set || n2 != ndyn)) bad = g->nb;
        KA(c, c_v_cmp, 1);
        if (bad >= 0) {
            KA(c, c_v_mis, 1);
            if (atomic_fetch_add(&g_v_told, 1) < 4) {
                const int k = bad < g->nb ? bad : 0;
                LOG(RED "[vkn] drawfast [3.14] verify: program %p (bundle %016llx) binding %u (source %u)%s: the memo gives buf %#llx+%#llx (%#llx) view %#llx, the full resolve buf %#llx+%#llx (%#llx) view %#llx",
                    (const void *)g, (unsigned long long)(g->skey[4] ? g->skey[4] : g->skey[0]), g->b[k].binding, g->b[k].source, bad == g->nb ? " (the set / offsets)" : "",
                    (unsigned long long)(uintptr_t)rs.d[k].buf, (unsigned long long)rs.d[k].off, (unsigned long long)rs.d[k].dyn, (unsigned long long)(uintptr_t)rs.d[k].view,
                    (unsigned long long)(uintptr_t)rv.d[k].buf, (unsigned long long)rv.d[k].off, (unsigned long long)rv.d[k].dyn, (unsigned long long)(uintptr_t)rv.d[k].view);
            }
        }
        set = set2; ndyn = n2; memcpy(dyn, dyn2, sizeof *dyn * n2);
        if (g->pc_would) pc_verify(c, g, st, &rv);   // [3.7] =2
    } else if (g->pc_would) pc_verify(c, g, st, &rs);   // [3.7] =2
    *setp = set; *ndynp = ndyn;
    return 0;
}
#undef rv
#undef rs
// [ghost2 27.11] DM_VK_NATIVE_FBBREAK (vkn_rpass.c vkn_rp_feedback): before the draw, every image its program reads that is a target of
// the current set - the pass ends first when it already wrote that target (the old path's prepare_read). Needs the draw's memo (the
// DRAWFAST path, the default); a draw without one is counted (c_fb_nomemo).
static _Atomic uint64_t g_fb_nomemo;
// [5.8 2.12] DM_VK_NATIVE_FXPASS: a sampled depth target says the aspect its view samples (vkn_rp_feedback_asp; the view's description, looked up
// once per binding of the memo: ri->asp), and a draw that ended the pass is counted by its key (hle_etr_vkn_fxpass.c)
static void fb_break(dctx *c, etr_vkn_rec *r, const gprog *g, memo *m, int ctx) {
    vkn_rp_rec *rp = etr_vkn_rec_rp(r); if (!rp) return;
    (void)c;
    for (int k = 0; k < g->nb; k++) {
        rinfo *ri = &m->ri[k]; vkn_img *im = ri->im;
        if (!im || !ri->tex) continue;
        int asp = 0;
        if (vkn_rp_fxpass() && vkn_fmt_is_depth(im->d.format) && vkn_rp_is_target(rp, im) == 2) {   // (a depth image first: no target walk for the rest)
            if (!ri->asp) { vkn_view_desc vd; ri->asp = m->d[k].view && vkn_img_view_desc(im, m->d[k].view, &vd) ? (uint8_t)(((vd.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? 1 : 0) | ((vd.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? 2 : 0)) : 0;
                            if (!ri->asp) ri->asp = 3; }
            asp = ri->asp;
        }
        if (vkn_rp_feedback_asp(rp, im, asp)) { if (etr_vkn_fx_key) etr_vkn_fx_key(g->skey[4] ? g->skey[4] : g->skey[0], ctx, vkn_rp_last_fx(rp)); break; }
    }
}
// [3.14 26.11] The census of feedback loops (plan, the peanuts comparison: B-05 "draw and read your own attachment"; route B had no count of
// it): a draw whose program reads, as a texture or storage image, a target of the pass it draws into. Counted by kind; the first four named.
// Nothing changes for the draw (Vulkan calls it undefined unless the read and the write never touch the same texels).
static _Atomic uint32_t g_fb_told;
static void fb_census(dctx *c, etr_vkn_rec *r, const gprog *g, const memo *m, int ctx) {
    const vkn_rp_rec *rp = etr_vkn_rec_rp(r); int any = 0;
    if (!rp) return;
    for (int k = 0; k < g->nb; k++) {
        const vkn_img *im = m->ri[k].im;
        const int t = im && m->ri[k].tex ? vkn_rp_is_target(rp, im) : 0;
        if (!t) continue;
        any = 1; if (t == 1) KA(c, c_fb_col, 1); else KA(c, c_fb_dep, 1);
        if (atomic_fetch_add(&g_fb_told, 1) < 4)
            LOG("[vkn] drawfast [3.14] feedback: a draw of context %d (bundle %016llx) reads texture id %u (%s) - the %s target of the pass it draws into (counted)", ctx,
                (unsigned long long)(g->skey[4] ? g->skey[4] : g->skey[0]), m->ri[k].t, m->ri[k].tex == 1 ? "storage" : "sampled", t == 1 ? "colour" : "depth");
    }
    if (any) KA(c, c_fb_draws, 1);
}
// [fast32 26.11] DM_VK_NATIVE_DRAWDUMP: the draws of the listed programs (fragment, else vertex bundle keys, comma separated; default at =1
// the two of the fast32 ghost: viewcolornormal efbce3f544bfe505 in MAIN and the END_FRAME composite drawviewcolorupsample 075e875d58d544ba;
// 0 = off) are written out in full, the first 3 of each key every 10 s: context, target, viewport / scissor, the state word (blend),
// count, every texture binding (handle from the game's memory and from this recording's updates, id, our image), the first 24 words of
// UBO slot 0 of both stages (game memory; a*b = an update of this recording holds b), block 8 (16 bytes), the first indices and the start of
// vertex stream 0. One run of each path at the same place shows which input differs (the old path: DM_GFX_DRAWDUMP, xbg_game.cpp).
enum { DD_KEYS = 8 };
static uint64_t g_dd_key[DD_KEYS]; static int g_dd_n; static _Atomic uint64_t g_dd_next[DD_KEYS]; static _Atomic int g_dd_left[DD_KEYS];
static int dd_slot(const gprog *g) {
    const uint64_t k = g->skey[4] ? g->skey[4] : g->skey[0];
    for (int j = 0; j < g_dd_n; j++) if (g_dd_key[j] == k) return j;
    return -1;
}
static int dd_take(int j) {   // a dump allowed now (3 per window of 10 s)
    const uint64_t now = vkn_now_ns(); uint64_t nx = atomic_load_explicit(&g_dd_next[j], RLX);
    if (now >= nx && atomic_compare_exchange_strong(&g_dd_next[j], &nx, now + 10000000000ull)) atomic_store(&g_dd_left[j], 3);
    return atomic_fetch_sub(&g_dd_left[j], 1) > 0;
}
static void draw_dump(dctx *c, etr_vkn_rec *r, int i, const gprog *g, const etr_vkn_ops_ctx *st, const vkn_rp_info *pi, int count, uint64_t ib, uint64_t ind, int isz) {
    DTLS;   // [5.15е]
    static const char *const kc[ETR_CTX_GAME] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES", "OPAQUE",
                                          "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
    char b[4608]; int k = 0;
#define DA(...) do { const int w_ = snprintf(b + k, sizeof b - (size_t)k, __VA_ARGS__); if (w_ > 0) k += w_; if (k > (int)sizeof b - 1) k = (int)sizeof b - 1; } while (0)
    float vp[4]; int32_t sc[4]; const int ever = etr_vkn_state_dyn_get(i, vp, sc);
    const vkn_pso_key *pk = etr_vkn_state_key(i);
    const vkn_img *t0 = vkn_rp_target0(etr_vkn_rec_rp(r));
    DA("[vkn] drawdump [fast32] fs %016llx vs %016llx ctx %s: target #%llx %ux%u fmt %d (pass %ux%u, %u colour); viewport %.1f %.1f %.1f %.1f, scissor %d %d %d %d (set %d); "
       "state word %016llx (of the previous draw of this context) nrt %u; %s %d (index size %d)", (unsigned long long)g->skey[4], (unsigned long long)g->skey[0], i >= 0 && i < ETR_CTX_GAME ? kc[i] : "?",
       (unsigned long long)(t0 ? t0->tag : 0), t0 ? t0->d.w : 0, t0 ? t0->d.h : 0, t0 ? (int)t0->d.format : 0, pi ? pi->w : 0, pi ? pi->h : 0, pi ? pi->ncolor : 0,
       (double)vp[0], (double)vp[1], (double)vp[2], (double)vp[3], sc[0], sc[1], sc[2], sc[3], ever, (unsigned long long)(pk ? pk->word : 0), pk ? (unsigned)pk->nrt : 0, ind ? "indirect" : "count", count, isz);
    for (int q = 0; q < g->nb; q++) {   // the textures
        const xbind *x = &g->b[q]; const int ns = k_ns[g->bst[q]];
        if (x->source != S_TEX_UBO && x->source != S_IMG_UBO && x->source != S_TEXTURE) continue;
        uint32_t t = 0, m = 0; int fo = 0, ok;
        if (x->source == S_TEXTURE) { t = st && x->slot < ETR_OPS_TEX ? (uint32_t)st->tex[ns][x->slot] : 0; m = t; ok = t != 0; }
        else { t_uw_quiet = 1; ok = ubo_word_ex(c, st, ns, x->slot, &t, &fo, &m); t_uw_quiet = 0; }
        VkImageView v = VK_NULL_HANDLE; VkImageUsageFlags u = 0; uint64_t gen = 0; vkn_img *im = NULL;
        if (ok && etr_vkn_tex_id_view) etr_vkn_tex_id_view(t & 0xfffff, &v, &u, &gen, &im);
        DA("; tex binding %u (stage %d, source %u, bank word %#x): handle %#x%s (game memory %#x) -> id %u image #%llx %ux%u fmt %d", x->binding, ns, x->source, x->slot, t,
           fo ? " FROM AN UPDATE" : "", m, t & 0xfffff, (unsigned long long)(im ? im->tag : 0), im ? im->d.w : 0, im ? im->d.h : 0, im ? (int)im->d.format : 0);
        if (im) {   // [fast33] its last writer, and the ghost watch takes its storage
            const uint32_t lw = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED);
            if (lw) DA(" (last written %u frames ago, ctx %d kind %u)", vkn_img_frame() + 1 - lw, (int)__atomic_load_n(&im->wctx, __ATOMIC_RELAXED) - 1, (unsigned)__atomic_load_n(&im->wkind, __ATOMIC_RELAXED));
            else DA(" (never written)");
            if (ok && etr_vkn_ghost_watch_id) etr_vkn_ghost_watch_id(t & 0xfffff, i >= 0 && i < ETR_CTX_GAME ? kc[i] : "?");
        }
    }
    for (int ns = 0; ns < 2 && st; ns++) {   // UBO slots 0..2 of VS / FS (slot 0 = c3, 1 = c4, 2 = c5)
        for (int s = 0; s < 3; s++) {
            const etr_vkn_range ur = st->ub[ns][s];
            if (s > 0 && (!ur.addr || !ur.size)) continue;
            const uint32_t nw = s == 0 ? 24u : 16u;
            DA("; %s slot %d %#llx+%#llx:", ns ? "FS" : "VS", s, (unsigned long long)ur.addr, (unsigned long long)ur.size);
            for (uint32_t w = 0; w < nw && ur.addr && (uint64_t)w * 4 + 4 <= ur.size; w++) {
                const uint64_t a = ur.addr + 4ull * w; uint32_t mv = 0, ov = 0; const int mem = vkn_pool_find((const void *)(uintptr_t)a, 4) != NULL;
                if (mem) memcpy(&mv, (const void *)(uintptr_t)a, 4);
                const int has = ov_word(c, a, &ov);
                if (has && (!mem || ov != mv)) DA(" %08x*%08x", mv, ov); else DA(" %08x", mv);
            }
        }
        uint8_t pcb[16]; pc_bytes(c, st, ns, pcb);
        DA("; %s block 8:", ns ? "FS" : "VS"); for (int w = 0; w < 4; w++) { uint32_t x; memcpy(&x, pcb + 4 * w, 4); DA(" %08x", x); }
    }
    if (!ind && ib && count > 0 && isz > 0) {   // the first indices, the start of stream 0
        DA("; indices");
        for (int q = 0; q < count && q < 6; q++) {
            const uint64_t a = ib + (uint64_t)q * (uint64_t)isz; uint32_t v = 0;
            if (vkn_pool_find((const void *)(uintptr_t)a, (uint64_t)isz) || etr_vkn_pool_known((const void *)(uintptr_t)a, (uint64_t)isz)) memcpy(&v, (const void *)(uintptr_t)a, (size_t)isz);
            DA(" %u", v);
        }
    }
    if (c->vb[0].addr && c->vb[0].size >= 64 && (vkn_pool_find((const void *)(uintptr_t)c->vb[0].addr, 64) || etr_vkn_pool_known((const void *)(uintptr_t)c->vb[0].addr, 64))) {
        float f[16]; memcpy(f, (const void *)(uintptr_t)c->vb[0].addr, 64);
        DA("; stream 0 %#llx+%#llx starts", (unsigned long long)c->vb[0].addr, (unsigned long long)c->vb[0].size);
        for (int q = 0; q < 16; q++) DA(" %g", (double)f[q]);
    }
#undef DA
    LOG("%s", b);
}
// [ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT (hle_etr_vkn_rtdump.c): a draw into a set holding a listed image, one short line: program keys,
// context, the set's images, viewport, scissor, the state word, count, every texture binding -> id -> our image (last writer, age)
static void rt_line(dctx *c, etr_vkn_rec *r, int i, const gprog *g, const etr_vkn_ops_ctx *st, int count, uint64_t ind) {
    DTLS;   // [5.15е]
    static const char *const kc[ETR_CTX_GAME] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES", "OPAQUE",
                                          "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
    char b[2400]; int k = 0;
#define RA(...) do { const int w_ = snprintf(b + k, sizeof b - (size_t)k, __VA_ARGS__); if (w_ > 0) k += w_; if (k > (int)sizeof b - 1) k = (int)sizeof b - 1; } while (0)
    float vp[4]; int32_t sc[4]; const int ever = etr_vkn_state_dyn_get(i, vp, sc);
    const vkn_pso_key *pk = etr_vkn_state_key(i);
    vkn_img *ts[VKN_RP_COLORS + 1]; const uint32_t nt = vkn_rp_set_imgs(etr_vkn_rec_rp(r), ts, VKN_RP_COLORS + 1);
    RA("[vkn] rtdump [ghost 27.11] draw ctx %s fs %016llx vs %016llx: set", i >= 0 && i < ETR_CTX_GAME ? kc[i] : "?", (unsigned long long)g->skey[4], (unsigned long long)g->skey[0]);
    for (uint32_t q = 0; q < nt; q++) RA(" #%llx%s", (unsigned long long)ts[q]->tag, etr_vkn_rtdump_listed(ts[q]) ? "*" : "");
    RA("; viewport %.1f %.1f %.1f %.1f, scissor %d %d %d %d (set %d); state word %016llx nrt %u; %s %d", (double)vp[0], (double)vp[1], (double)vp[2], (double)vp[3], sc[0], sc[1], sc[2], sc[3], ever,
       (unsigned long long)(pk ? pk->word : 0), pk ? (unsigned)pk->nrt : 0, ind ? "indirect" : "count", count);
    for (int q = 0; q < g->nb; q++) {
        const xbind *x = &g->b[q]; const int ns = k_ns[g->bst[q]];
        if (x->source != S_TEX_UBO && x->source != S_IMG_UBO && x->source != S_TEXTURE) continue;
        uint32_t t = 0, m = 0; int fo = 0, ok;
        if (x->source == S_TEXTURE) { t = st && x->slot < ETR_OPS_TEX ? (uint32_t)st->tex[ns][x->slot] : 0; m = t; ok = t != 0; }
        else { t_uw_quiet = 1; ok = ubo_word_ex(c, st, ns, x->slot, &t, &fo, &m); t_uw_quiet = 0; }
        VkImageView v = VK_NULL_HANDLE; VkImageUsageFlags u = 0; uint64_t gen = 0; vkn_img *im = NULL;
        if (ok && etr_vkn_tex_id_view) etr_vkn_tex_id_view(t & 0xfffff, &v, &u, &gen, &im);
        RA("; tex %u: id %u -> ", x->binding, t & 0xfffff);
        if (!im) { RA("%s", ok ? "NO IMAGE (placeholder)" : "unreadable"); continue; }
        RA("#%llx %ux%u f%d", (unsigned long long)im->tag, im->d.w, im->d.h, (int)im->d.format);
        const uint32_t lw = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED);
        if (lw) RA(" (written %u frames ago, ctx %d kind %u)", vkn_img_frame() + 1 - lw, (int)__atomic_load_n(&im->wctx, __ATOMIC_RELAXED) - 1, (unsigned)__atomic_load_n(&im->wkind, __ATOMIC_RELAXED));
        else RA(" (never written)");
    }
#undef RA
    etr_vkn_rtdump_draw_line(b);
}
// [3.5b 26.11] the draw being written on each context (hle_etr_vkn_vis.c names a VIS=2 violation by it): set right before
// etr_vkn_vis_draw_begin, read on the same thread
static struct { uint64_t key; int kind, ind; uint32_t count; } g_cur[CTX_N];
void etr_vkn_draw_cur(int ctx, uint64_t *key, int *kind, uint32_t *count, int *indirect);
void etr_vkn_draw_cur(int ctx, uint64_t *key, int *kind, uint32_t *count, int *indirect) {
    if (ctx < 0 || ctx >= CTX_N) return;
    *key = g_cur[ctx].key; *kind = g_cur[ctx].kind; *count = g_cur[ctx].count; *indirect = g_cur[ctx].ind;
}
// [3.6б 27.11] what the merge needs of a draw beyond its packet (hle_etr_vkn_merge.h etr_vkn_mx): the program's facts, the streams the
// pipeline reads (strides, an instance-rate stream), the window set, the stamp, the merged pipeline (asked of the merge's worker: a miss
// builds it there and this draw goes alone). The window set: the draw's set with its delta blocks (the program's merge words) at the
// window's range where the block's room holds it (dynamic offset + window inside the buffer), else as they are (such a block keeps its
// offset within a run); by content (set_for), remembered by set, set generation and the windowed blocks. rows / win: every dynamic
// block's range and window range, in rows.
// [5.15б 30.11] REC1's rule (r1, hle_etr_vkn_rec1.h "the window"): a delta block is windowed when its POOL around it holds a window (back +
// room >= the window, the window = min(64 KB, that span)) - not only when the room after the draw's own block does: rec1_draw binds the
// window at a base below the block (inside the pool), so a block near its pool's end (its range cut there) shares the window set of its
// neighbours; po / pr (r1): the block's pool start / end as buffer offsets (the base's bounds).
static VkDescriptorSet window_set(dctx *c, const gprog *g, VkDescriptorSet set, uint16_t *rows, uint16_t *win, int r1, uint32_t *po, uint32_t *pr) {
    DTLS;   // [5.15е]
    const resolved *rs = t_last_rs;
    memo *mm = r1 && g_set0 && c->last_m && c->last_m->g == g ? c->last_m : NULL;   // [5.15б] REC1's window set by the memo (the full set may be deferred)
    if (!rs || rs->nd != g->nb || (!set && !mm)) return VK_NULL_HANDLE;
    const uint64_t W = g_ubo_range < ETR_MRG_WIN ? g_ubo_range : ETR_MRG_WIN;
    uint64_t mask = 0, wsig = 0; uint32_t q = 0, wb[NDYN];
    const int bd = g->mrg.ok && g->mrg.bda; uint64_t bmask = 0;   // [5.15в] the blocks read through their addresses
    for (uint32_t k = 0; k < rs->nd && q < NDYN; k++) {
        const rdesc *d = &rs->d[k]; if (!d->dynamic) continue;
        const int ubo = d->t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        rows[q] = ubo ? (uint16_t)(d->range / 16 > 0xffff ? 0xffff : d->range / 16) : 0;
        uint64_t wq = W; int wi;
        if (bd && ubo && q < ETR_SORT_NDYN && g->mrg.dword[q] >= 0) { win[q] = rows[q]; wb[q] = 0; bmask |= 1ull << q; q++; continue; }   // [5.15в]
        if (r1) {   // [5.15б] the pool around the block
            const uint64_t span = (uint64_t)d->back + d->room;
            wq = (span < W ? span : W) & ~15ull;
            wi = ubo && g->mrg.dword[q] >= 0 && d->room && wq >= 256 && d->range <= wq && q < 64;
            if (wi) { po[q] = d->dyn - d->back; pr[q] = d->dyn + d->room; if (wq != W) wsig = (wsig ^ (wq | (uint64_t)q << 32)) * 0x100000001b3ull + 1; }
        } else wi = ubo && g->mrg.dword[q] >= 0 && d->room >= W && d->range <= W && q < 64;
        win[q] = wi ? (uint16_t)(wq / 16) : rows[q];
        wb[q] = (uint32_t)wq;
        if (wi) mask |= 1ull << q;
        q++;
    }
    const int canon = g->mrg.ok && g->mrg.ntex;   // [3.6б-2] the bindless textures: a placeholder in the window set (the merged stages read the heaps)
    if (canon) mask |= 1ull << 63;
    if (bmask) mask |= 1ull << 62;   // [5.15в]
    if (r1) wsig |= 1ull << 63;
    if (mm && mm->wok && mm->wset && mm->wsg == c->sgen && mm->wmask == mask && mm->wsig == wsig) { KA(c, c_mw_hit, 1); return mm->wset; }   // [5.15б]
    if (!set && !mm) return VK_NULL_HANDLE;
    const uint32_t h = (uint32_t)((((uint64_t)(uintptr_t)set >> 4) ^ mask * 0x9e3779b97f4a7c15ull ^ wsig) & 63);
    if (!mm && c->wc[h].wset && c->wc[h].set == set && c->wc[h].sgen == c->sgen && c->wc[h].mask == mask && c->wc[h].wsig == wsig) { KA(c, c_mw_hit, 1); return c->wc[h].wset; }
    VkDescriptorSet ws = set;
    if (mask || !set) {
#define rw (D->r1_rw)
        /* [5.15е] -> t_D */ rw.nd = rs->nd; rw.reason = rs->reason; memcpy(rw.d, rs->d, sizeof *rw.d * rs->nd);   // [5.15б] (the used entries only)
        q = 0; for (uint32_t k = 0; k < rw.nd; k++) if (rw.d[k].dynamic) {
            if (q < 62 && (bmask >> q & 1)) { rdesc *z = &rw.d[k]; z->buf = g_zero.buf; z->off = g_zero.off; z->range = 256; z->dyn = 0; z->src = NULL; z->room = z->back = 0; }   // [5.15в]
            else if (mask >> q & 1) rw.d[k].range = wb[q];
            q++;
        }
        if (canon) {
            const VkImageView ph = etr_vkn_comp_placeholder(); const VkSampler ds = vkn_sampler_default();
            if (!ph || !ds) return VK_NULL_HANDLE;
            for (uint32_t t = 0; t < g->mrg.ntex && t < ETR_MRG_TEXN; t++) {
                rdesc *d = &rw.d[g->mrg.tb[t] < rw.nd ? g->mrg.tb[t] : 0]; if (g->mrg.tb[t] >= rw.nd) return VK_NULL_HANDLE;
                d->view = ph; d->samp = ds; d->layout = VK_IMAGE_LAYOUT_GENERAL; d->gen = 0; d->th = 0;
            }
        }
        if (!(ws = set_for(c, g, &rw))) return VK_NULL_HANDLE;
        KA(c, c_mw_new, 1);
    }
    if (mm) { const uint64_t sg = c->sgen; mm->wset = ws; mm->wsg = sg; mm->wmask = mask; mm->wsig = wsig; mm->wok = 1; return ws; }   // [5.15б] (set_for may have started a generation: sg after it)
    c->wc[h].set = set; c->wc[h].wset = ws; c->wc[h].sgen = c->sgen; c->wc[h].mask = mask; c->wc[h].wsig = wsig;
    return ws;
}
#undef rw
// [5.15е] int t_mx_r1; -> t_D (dtls)   // [5.15 30.11] mx_fill for a REC1 draw: no census hash of its sets (the merge's "why a run ended" only)
// [5.15б 30.11] the full program set of a draw whose set s0_run deferred (t_r1_defer), when it goes the old path after all: by content as
// s0_run would have made it (the memo keeps it); VK_NULL_HANDLE = no set
static VkDescriptorSet r1_full_set(dctx *c, int i, const gprog *g) {
    DTLS;   // [5.15е]
    const resolved *rs = t_last_rs;
    if (!rs || rs->nd != g->nb) return VK_NULL_HANDLE;
    KA(c, c_mm_look, 1);
    const VkDescriptorSet s = set_for(c, g, rs);
    if (s && c->last_m && c->last_m->g == g) { c->last_m->set = s; c->last_m->sgen = c->sgen; }
    if (etr_vkn_rec1_note) etr_vkn_rec1_note(i, ETR_R1_S_ENSURE, 1);
    return s;
}
// ---------------------------------------------------------------- [5.15д 1.12] vertex pulling (hle_etr_vkn_vtx.h)
// The layout plans of (program, vertex layout) of a context (64 a context, direct-mapped; chk: =2 checked the plan's formats / slots)
typedef struct vlay { const void *g; uint32_t vtx, ns; uint8_t chk; etr_vtx_lay lay; } vlay;
enum { VLY_N = 64 };
static vlay *vly_get(dctx *c, const gprog *g, uint32_t vtx, uint32_t ns) {
    if (!c->vly && !(c->vly = calloc(VLY_N, sizeof *c->vly))) return NULL;
    vlay *e = &c->vly[(uint32_t)(((uintptr_t)g >> 4) ^ vtx * 0x9e3779b1u) & (VLY_N - 1)];
    if (e->g != g || e->vtx != vtx + 1 || e->ns != ns) { e->g = g; e->vtx = vtx + 1; e->ns = ns; e->chk = 0; etr_vkn_vtx_layout(vkn_pso_vtx_get(vtx), g->mrg.vlocs, ns, &e->lay, NULL); }
    return e;
}
// the stream slots of a draw of program g (mx x): =1 (a pulled program) - its addresses, x->vbad why it cannot pull; =2 (the merged modules as
// before) - the plan =1 would make, decoded back against the bound streams and (once a program / layout) the format plan against the reference
static void vtx_fill(etr_vkn_mx *x, dctx *c, const gprog *g, const vkn_pso_key *pk, const etr_vkn_pkt *q) {
    const etr_vkn_mprog *mp = &g->mrg; const int ctx = (int)(c - g_dc), m2 = !mp->pull;
    const uint32_t nl = (uint32_t)__builtin_popcount(mp->vlocs), ns = m2 ? (nl > ETR_VTX_SLOTS ? ETR_VTX_SLOTS : nl) : mp->pull_n;
    vlay *e = vly_get(c, g, pk->vtx, ns);
    int why = e ? e->lay.why : ETR_VTX_L_FMT;
    x->vn = 0;
    if (!why) {
        for (uint32_t k = 0; k < e->lay.nslot && !why; k++) {
            const uint32_t s = e->lay.sstream[k];
            const uint64_t dev = s < q->nvb && q->vb[s] && (q->vpool >> s & 1) ? r1_dev_of(c->bda_cache, q->vb[s]) : 0, a = dev + q->vbo[s];
            if (!dev) why = ETR_VTX_D_NOADDR;
            else if ((e->lay.alst >> s & 1) && (a & 3)) why = ETR_VTX_D_ALIGN;
            else { x->vaddr[k] = a; x->vdev[k] = dev; x->vstr[k] = (uint8_t)s; }
        }
        if (!why) { uint32_t wd[ETR_VTX_SLOTS + 1]; x->vn = e->lay.nslot; if (etr_vkn_vtx_words(x->vaddr, x->vn, wd)) why = ETR_VTX_D_FAR; }
    }
    if (!m2) { x->vbad = (uint8_t)why; if (etr_vkn_vtx_note_draw) etr_vkn_vtx_note_draw(ctx, why, e ? &e->lay : NULL, q->count); return; }
    if (why) return;   // (=2: what =1 could not pull is not checked)
    int bad_a = 0, bad_f = 0;
    uint32_t wd[ETR_VTX_SLOTS + 1] = {0}; (void)etr_vkn_vtx_words(x->vaddr, x->vn, wd);
    for (uint32_t k = 0; k < x->vn; k++) if (etr_vkn_vtx_slot_addr(wd, x->vn, k) != x->vdev[k] + q->vbo[x->vstr[k]]) bad_a = 1;
    if (!e->chk && etr_vkn_vtx_check_fmt) {   // the format plan of this (program, layout): against the reference conversion; each location's slot = its stream
        DTLS; uint32_t *spec = D->vtx_spec; etr_vtx_lay l2; const vkn_pso_vtx *v = vkn_pso_vtx_get(pk->vtx);
        etr_vkn_vtx_layout(v, mp->vlocs, ns, &l2, spec);
        bad_f = etr_vkn_vtx_check_fmt(v, l2.locs, spec, 16, 2) != 0;
        for (uint32_t l = 0; l < ETR_VTX_LOCS; l++) if ((l2.locs >> l & 1) && (!v || l2.sstream[spec[ETR_VTX_SPEC_PER * l + ETR_VTX_J_SLOT] & 3] != v->a[l].stream)) bad_f = 1;
        e->chk = (uint8_t)(1 + bad_f);
    } else bad_f = e->chk == 2;
    if (etr_vkn_vtx_note_check) etr_vkn_vtx_note_check(ctx, bad_a, bad_f);
}
// [5.15з 2.12] only the head, the entries of q->ndyn dynamic offsets and the tail are cleared (etr_vkn_mx_clear), not ~1.2 KB
static void mx_fill(etr_vkn_mx *x, dctx *c, const gprog *g, const vkn_pso_key *pk, const etr_vkn_state_bind *bnd, const vkn_rp_info *pi, VkDescriptorSet set,
                    int wv, const etr_vkn_vis_writer *w, uint32_t si, const etr_vkn_pkt *q) {
    DTLS;   // [5.15е]
    etr_vkn_mx_clear(x, q ? q->ndyn : ETR_SORT_NDYN);
    x->mp = &g->mrg;
    const vkn_pso_vtx *v = vkn_pso_vtx_get(pk->vtx);
    for (uint32_t a = 0; v && a < v->nattr && a < VKN_PSO_LOCS; a++) if (v->a[a].fmt && v->a[a].stream < v->nstream && v->a[a].stream < ETR_SORT_NVB) x->used |= 1u << v->a[a].stream;
    for (uint32_t s = 0; v && s < ETR_SORT_NVB; s++) if (x->used >> s & 1) { x->stride[s] = v->s[s].stride; if (v->s[s].divisor) x->inst = 1; }
    if (x->used >> ETR_MRG_REC_BINDING & 1) x->inst = 1;   // (the record binding is taken: as an instance-rate stream, never merged)
    x->wset = window_set(c, g, set, x->rows, x->win, t_mx_r1 && etr_vkn_rec1_win && etr_vkn_rec1_win(), x->po, x->pr);   // [5.15б] REC1's rule (DM_VK_NATIVE_REC1_WIN)
    if (g->mrg.ok && g->mrg.bda && t_last_rs) {   // [5.15в] the delta blocks' device addresses (a block of our pools only: not a ring copy, 16-byte aligned, < 2^48)
        const resolved *rs = t_last_rs; uint32_t q = 0;
        for (uint32_t k = 0; k < rs->nd && q < ETR_SORT_NDYN; k++) {
            const rdesc *d = &rs->d[k]; if (!d->dynamic) continue;
            if (g->mrg.dword[q] >= 0 && d->room && d->t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
                const uint64_t b = r1_dev_of(c->bda_cache, d->buf), a = b ? b + d->off + d->dyn : 0;
                x->addr[q] = a && !(a & 15) && !(a >> 48) ? a : 0;
            }
            q++;
        }
    }
    x->stamp = wv ? w->stamp : 0;
    const etr_vkn_mprog *mp = &g->mrg; uint64_t tmask = 0;
    if (mp->ok && mp->ntex && t_last_rs) {   // [3.6б-2] the bindless textures: the heaps must hold what the draw binds (view, layout, sampler)
        vkn_heap *th = etr_vkn_tex_heap_any ? etr_vkn_tex_heap_any() : NULL, *sh = etr_vkn_samp_heap_any ? etr_vkn_samp_heap_any() : NULL;
        // [5.15г] REC1_S0: the heap's answer for (handle, view, sampler, layout) kept while no heap entry changed (the count read first)
        const int hm = r1s0_mode(); const uint64_t hg = hm ? vkn_heap_gen() : 0;
        if (hm && !c->r1hc) c->r1hc = calloc(R1HC_N, sizeof *c->r1hc);
        for (uint32_t t = 0; t < mp->ntex && t < ETR_MRG_TEXN; t++) {
            const uint32_t k = mp->tb[t]; if (mp->tunused >> t & 1) { if (k < 64) tmask |= 1ull << k; continue; } if (k >= t_last_rs->nd) { x->tbad = 1; continue; }
            const rdesc *d = &t_last_rs->d[k]; uint64_t hv = 0, hs = 0; VkImageLayout hl = VK_IMAGE_LAYOUT_UNDEFINED;
            x->th[t] = d->th; if (k < 64) tmask |= 1ull << k;
            r1hc *he = hm && c->r1hc && d->th ? &c->r1hc[(d->th * 0x9e3779b1u) >> 22 & (R1HC_N - 1)] : NULL;
            const int known = he && he->th == d->th && he->hg == hg && he->view == (uint64_t)(uintptr_t)d->view && he->samp == (uint64_t)(uintptr_t)d->samp &&
                              he->layout == d->layout && he->th_h == (const void *)th && he->sh_h == (const void *)sh;
            if (known && hm == 1) { KA(c, c_r1h_hit, 1); continue; }
            const int bad = !d->th || !d->view || vkn_heap_entry(th, d->th & 0xfffff, &hv, &hl) || hv != (uint64_t)(uintptr_t)d->view || hl != d->layout ||
                            vkn_heap_entry(sh, d->th >> 20, &hs, NULL) || hs != (uint64_t)(uintptr_t)d->samp;
            if (bad) x->tbad = 1;
            if (!he) continue;
            KA(c, c_r1h_chk, 1);
            if (known && bad) KA(c, c_r1h_vmis, 1);   // (=2: the kept answer said ok)
            if (!bad) { he->th = d->th; he->hg = hg; he->view = (uint64_t)(uintptr_t)d->view; he->samp = (uint64_t)(uintptr_t)d->samp; he->layout = d->layout; he->th_h = th; he->sh_h = sh; }
            else he->th = 0;
        }
        if (x->tbad) KA(c, c_mt_bad, 1); else KA(c, c_mt_ok, 1);
    }
    if (mp->ok && mp->cond_word >= 0) { x->cset = cond_set(); x->cpl = g->pl_c; }
    if (mp->ok && q && (mp->pull || vtx_mode() == 2)) vtx_fill(x, c, g, pk, q);   // [5.15д]
    // [3.6б-2] the census: what made two sets differ (a hash of each kind of descriptor; a windowed block's range left out). [mrg3 27.11]
    // 64 draws of every 512 a context (the census line's finer "set" reasons are of those: both draws of a pair hashed, else x->shno)
    const int shs = !t_mx_r1 && !((c->mx_n++ >> 6) & 7); x->shno = !shs;
    if (t_last_rs && shs) {
        const resolved *rs = t_last_rs; uint32_t q = 0;
        for (int k = 0; k < ETR_MRG_SC_N; k++) x->sh[k] = 0x9e3779b97f4a7c15ull * (uint64_t)(k + 1);
        for (uint32_t k = 0; k < rs->nd; k++) {
            const rdesc *d = &rs->d[k]; const VkDescriptorType t = d->t;
            if (k < 64 && (tmask >> k & 1)) continue;   // (a bindless texture: not in the window set)
            const int sc = t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t == VK_DESCRIPTOR_TYPE_SAMPLER ? ETR_MRG_SC_TEX
                         : t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ? ETR_MRG_SC_UBO
                         : t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ? ETR_MRG_SC_SSBO : ETR_MRG_SC_OTHER;
            const int windowed = d->dynamic && q < ETR_SORT_NDYN && x->win[q] > x->rows[q];
            if (d->dynamic) q++;
            const uint64_t v[5] = {(uint64_t)(uintptr_t)d->buf ^ (uint64_t)k << 56, d->off, windowed ? 0 : d->range, (uint64_t)(uintptr_t)d->view ^ (uint64_t)d->layout << 48, (uint64_t)(uintptr_t)d->samp};
            for (int j = 0; j < 5; j++) x->sh[sc] = (x->sh[sc] ^ v[j]) * 0x100000001b3ull + (uint64_t)j;
        }
    }
    if (!x->wset || x->inst || !pi) return;
    if (mp->ok && mp->pull && x->vbad) return;   // [5.15д] (the draw goes the old path: no pipeline for a layout that cannot be pulled)
    // [5.15д] a pulled program's merged pipelines: the key + ETR_MRG_VARIANT_PULL (its source: no stream, the layout's formats specialized)
    vkn_pso_key pkv; if (mp->ok && mp->pull) { pkv = *pk; pkv.variant |= ETR_MRG_VARIANT_PULL; pk = &pkv; }
    // [mrg3 27.11] the memo: the merged key is the draw's key + ETR_MRG_VARIANT (the program, the writer's kind and the formats are in the
    // key: the same key always asks the same source), a pipeline once made is never replaced - the memo returns what the table would
    const uint32_t mh = (uint32_t)((pk->word ^ pk->prog * 0x9e3779b97f4a7c15ull ^ (uint64_t)pk->vtx << 40 ^ (uint64_t)pk->variant << 32 ^ pk->pass) >> 58);
    const uint32_t pg = vkn_pso_gen();
    if (c->mpc[mh].p && c->mpc[mh].gen == pg && !memcmp(&c->mpc[mh].k, pk, sizeof *pk)) { x->mpipe = c->mpc[mh].p; KA(c, c_mp_memo, 1); fp_note(x->mpipe, g); return; }
#define ms (D->mx_src)   // ([5.15д] 700 bytes with the specialization words: in the thread's block, not on the stack of every draw)
    memset(&ms, 0, sizeof ms);
    memcpy(ms.mod, bnd->mod, sizeof ms.mod); ms.mod[0] = g->mrg.vs;
    if (wv && (pk->variant & ETR_VISBUF_VARIANT) && !(pk->variant & ETR_VISBUF_NOID)) ms.mod[4] = etr_vkn_visbuf_mwriter(w->variant ? w->variant - 1 : 0, si + 1, g->mrg.fwd_loc);   // [5.20 V0 1.12] the id writer ([5.20 V0b] not a small draw's)
    else if (wv) ms.mod[4] = etr_vkn_merge_flag_module(w->variant ? w->variant - 1 : 0, si + 1, g->mrg.fwd_loc);
    else if (g->mod[4]) ms.mod[4] = g->mrg.fs;
    if (!ms.mod[0] || ((wv || g->mod[4]) && !ms.mod[4])) return;
    ms.layout = x->cpl ? x->cpl : bnd->layout; ms.pass = pi->rp; ms.vs_inputs = g->vs_inputs;
    ms.rec_n = g->mrg.nvec; memcpy(ms.rec_loc, g->mrg.loc, sizeof ms.rec_loc); ms.rec_stride = (uint16_t)(16u * g->mrg.nvec);
    if (g->mrg.pull) {   // [5.15д] no stream, no null binding; the layout's formats as the vertex stage's specialization
        etr_vtx_lay lay; ms.pull = 1; ms.vs_inputs = 0; ms.spec_n = ETR_VTX_SPEC_N; ms.spec_id = ETR_VTX_SPEC_BASE;
        if (etr_vkn_vtx_layout(vkn_pso_vtx_get(pk->vtx), g->mrg.vlocs, g->mrg.pull_n, &lay, ms.spec)) return;
    }
    x->mpipe = etr_vkn_merge_pipeline(pk, &ms);
#undef ms
    if (x->mpipe) { c->mpc[mh].k = *pk; c->mpc[mh].p = x->mpipe; c->mpc[mh].gen = pg; fp_note(x->mpipe, g); }
}
// [mrg3 27.11] lone programs (hle_etr_vkn_merge.h): a program of this context whose last ETR_MRG_LONE_N runs were all of one draw skips the
// merge for its next `back` draws (32, doubling while it stays alone, up to 256; a run of 2+ sets it back to 32) - such a draw is recorded
// at once by the path of MERGE=0 (nothing held, nothing copied, nothing emitted twice), then it is offered again
static int lone_skip(dctx *c, const etr_vkn_mprog *mp) {
    const uint32_t h = (uint32_t)(((uintptr_t)mp >> 5) ^ ((uintptr_t)mp >> 13)) & 127;
    if (c->lon[h].mp != mp || !c->lon[h].skip) return 0;
    c->lon[h].skip--;
    return 1;
}
void etr_vkn_draw_mfate(int ctx, const etr_vkn_mprog *mp, uint32_t n) {   // hle_etr_vkn_merge.c flush_run: a run of n of program mp ended
    if (ctx < 0 || ctx >= CTX_N || !mp) return;
    dctx *c = &g_dc[ctx]; const uint32_t h = (uint32_t)(((uintptr_t)mp >> 5) ^ ((uintptr_t)mp >> 13)) & 127;
    if (c->lon[h].mp != mp) { c->lon[h].mp = mp; c->lon[h].alone = 0; c->lon[h].skip = 0; c->lon[h].back = 32; }
    if (n >= 2) { c->lon[h].alone = 0; c->lon[h].back = 32; return; }
    if (++c->lon[h].alone < ETR_MRG_LONE_N) return;
    c->lon[h].alone = 0; c->lon[h].skip = c->lon[h].back; KA(c, c_mrg_lone, 1);
    if (c->lon[h].back < 256) c->lon[h].back = (uint16_t)(c->lon[h].back * 2);
}
// ---------------------------------------------------------------- [5.15 30.11] DM_VK_NATIVE_REC1 (hle_etr_vkn_rec1.h)
// Draw p of an own-loop pass (x: its merge facts; cplain: its only visibility work is a "в" condition, x->fold: the counter carries it)
// through its merged pipeline with its record: 1 = recorded (the visibility entry made before the command: the caller does the rest of
// the bookkeeping), 2 = the visibility entry skipped it (counted, nothing else to do), 0 = the old path draws it (the reason counted). =2: the record made against the shadow anchor / chunk and decoded back
// against what p binds, 0 (the old path draws).
static void r1_anchor(dctx *c, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x) {   // ([5.15з] the used parts: etr_vkn_pkt_copy / etr_vkn_mx_copy)
    etr_vkn_pkt_copy(&c->r1a, p); etr_vkn_mx_copy(&c->r1ax, x, p->ndyn); c->r1_ok = 1; c->r1_cb = cb; c->r1_rid = c->rid;
}
static _Atomic uint32_t g_r1_told;
// [5.15б 30.11] a binding as the window set holds it (hle_etr_vkn_rec1.h "the window"): its kind, buffer, offset, range (a windowed block:
// its window), image; the census compares an anchor's with a draw whose window set differs
// [5.15е] (r1sig is defined before dtls)
static uint32_t r1_sigs(const gprog *g, const etr_vkn_mx *x, const resolved *rs, r1sig *o) {
    uint64_t bl = 0; if (g->mrg.ok && g->mrg.ntex) for (uint32_t t = 0; t < g->mrg.ntex && t < ETR_MRG_TEXN; t++) if (g->mrg.tb[t] < 64) bl |= 1ull << g->mrg.tb[t];
    uint32_t q = 0;
    for (uint32_t k = 0; k < rs->nd && k < NBG; k++) {
        const rdesc *d = &rs->d[k]; r1sig *s = &o[k]; const VkDescriptorType t = d->t;
        const int dy = d->dynamic, qq = dy && q < ETR_SORT_NDYN ? (int)q : -1, win = qq >= 0 && x->pr[qq], delta = qq >= 0 && g->mrg.dword[qq] >= 0;
        s->kind = (uint8_t)(k < 64 && (bl >> k & 1) ? ETR_R1_K_TEXB
                  : t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || t == VK_DESCRIPTOR_TYPE_SAMPLER ? ETR_R1_K_TEX
                  : t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ? (delta ? (win ? ETR_R1_K_UDELTA_W : ETR_R1_K_UDELTA) : ETR_R1_K_UDYN)
                  : t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? ETR_R1_K_UBO : t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ? ETR_R1_K_SDYN
                  : t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? ETR_R1_K_SSBO : ETR_R1_K_OTHER);
        const int tb = s->kind == ETR_R1_K_TEXB;
        s->t = (uint32_t)t; s->buf = tb ? 0 : (uint64_t)(uintptr_t)d->buf; s->off = d->off;
        s->range = win ? 16ull * x->win[qq] : tb ? 0 : d->range;
        s->img = tb ? 0 : (uint64_t)(uintptr_t)d->view ^ (uint64_t)(uintptr_t)d->samp << 1 ^ (uint64_t)d->layout << 56 ^ d->gen << 40;
        if (dy) q++;
    }
    return rs->nd < NBG ? rs->nd : NBG;
}
static _Atomic uint32_t g_r1_set_told;
static void r1_set_cmp(dctx *c, int i, const gprog *g, const etr_vkn_pkt *p, const etr_vkn_mx *x) {   // a bind for ETR_R1_SET against a sampled anchor
    DTLS;   // [5.15е]
    const resolved *rs = t_last_rs;
    if (!c->r1_sig_ok || !rs || !c->r1_sig || c->r1_sg != g) return;
#define cur (D->r1_cur)
    /* [5.15е] -> t_D */
    const uint32_t n = r1_sigs(g, x, rs, cur);
    int kind = ETR_R1_K_SAME, field = ETR_R1_F_OTHER, kk = -1;
    if (c->r1a.ndyn != p->ndyn || n != c->r1_signd) kind = ETR_R1_K_NDYN;
    else for (uint32_t k = 0; k < n; k++) {
        const r1sig *a = &c->r1_sig[k], *b = &cur[k];
        const int f = a->t != b->t ? ETR_R1_F_OTHER : a->buf != b->buf ? ETR_R1_F_BUF : a->off != b->off ? ETR_R1_F_OFF : a->range != b->range ? ETR_R1_F_RANGE : a->img != b->img ? ETR_R1_F_IMG : -1;
        if (f >= 0) { kind = b->kind; field = f; kk = (int)k; break; }
    }
    etr_vkn_rec1_note(i, ETR_R1_S_SETCMP, 1); etr_vkn_rec1_note_set(i, kind, field);
    if (kk >= 0 && c->r1_ad && atomic_fetch_add_explicit(&g_r1_set_told, 1, RLX) < 6) {
        const rdesc *a = &c->r1_ad[kk], *b = &rs->d[kk]; const xbind *xb = &g->b[kk];
        LOG("[vkn] rec1 window [5.15б]: program %016llx context %d: its window set differs from the anchor's at binding %u (stage %u source %u slot %#x, type %d, kind %d, field %d): "
            "the anchor's buf %#llx off %#llx range %#llx dyn %#x room %u back %u view %#llx; this draw's buf %#llx off %#llx range %#llx dyn %#x room %u back %u view %#llx",
            (unsigned long long)(g->skey[4] ? g->skey[4] : g->skey[0]), i, xb->binding, g->bst[kk], xb->source, xb->slot, (int)b->t, kind, field,
            (unsigned long long)(uintptr_t)a->buf, (unsigned long long)a->off, (unsigned long long)a->range, a->dyn, a->room, a->back, (unsigned long long)(uintptr_t)a->view,
            (unsigned long long)(uintptr_t)b->buf, (unsigned long long)b->off, (unsigned long long)b->range, b->dyn, b->room, b->back, (unsigned long long)(uintptr_t)b->view);
    }
}
#undef cur
// [5.15б] the new anchor of draw p: each windowed delta block (REC1's rule: x->pr) at its window base (etr_vkn_rec1_base: up to the context's
// slack below the block, inside the pool); *an = p with those offsets. -1 = no base (the old path draws it, counted)
static int r1_based(dctx *c, int i, const gprog *g, const etr_vkn_pkt *p, const etr_vkn_mx *x, etr_vkn_pkt *an) {
    DTLS;   // [5.15е]
    if (!c->r1_bk_init) { const int b = etr_vkn_rec1_back ? etr_vkn_rec1_back() : -1; c->r1_back = b >= 0 ? (uint32_t)b : 8192; c->r1_bk_init = 1; c->r1_nb = c->r1_na = 0; }
    const etr_vkn_mprog *mp = x->mp; int below = 0;
    etr_vkn_pkt_copy(an, p);   // [5.15з]
    for (uint32_t q = 0; q < p->ndyn && q < ETR_SORT_NDYN; q++) {
        if (mp->bda && mp->dword[q] >= 0) { an->dyn[q] = 0; continue; }   // [5.15в] (the window set's zero block)
        if (mp->dword[q] < 0 || !x->pr[q]) continue;
        const uint32_t need = mp->foot[q] < x->rows[q] ? mp->foot[q] : x->rows[q];
        const uint32_t b = etr_vkn_rec1_base(p->dyn[q], x->po[q], x->pr[q], x->win[q], need, c->r1_back, (uint32_t)g_ubo_align);
        if (b == UINT32_MAX) { etr_vkn_rec1_note_old(i, ETR_R1_O_BASE); return -1; }
        an->dyn[q] = b; if (b < p->dyn[q]) below = 1;
    }
    if (below) etr_vkn_rec1_note(i, ETR_R1_S_BASED, 1);
    etr_vkn_rec1_note(i, ETR_R1_S_BACKSUM, c->r1_back / 1024);
    // the anchor's signatures for the census (1 anchor of 4), its descriptors while pairs are still logged
    const resolved *rs = t_last_rs;
    c->r1_sig_ok = 0;
    if (rs && !(c->r1_an++ & 3)) {
        if (!c->r1_sig) c->r1_sig = calloc(NBG, sizeof *c->r1_sig);
        if (!c->r1_ad && atomic_load_explicit(&g_r1_set_told, RLX) < 6) c->r1_ad = calloc(NBG, sizeof *c->r1_ad);
        if (c->r1_sig) { c->r1_signd = r1_sigs(g, x, rs, c->r1_sig); c->r1_sg = g; c->r1_sig_ok = 1; if (c->r1_ad) memcpy(c->r1_ad, rs->d, sizeof *rs->d * c->r1_signd); }
    }
    return 0;
}
// [5.15б] the bind's census (why, the dynamic offset that decided it) and the adaptive slack: a windowed block below / past the window
static void r1_bind_note(dctx *c, int i, const gprog *g, const etr_vkn_pkt *p, const etr_vkn_mx *x, int bw, int bq) {
    if (bw == ETR_R1_SET) r1_set_cmp(c, i, g, p, x);
    if (bq < 0 || bq >= ETR_SORT_NDYN || !x->mp) return;
    etr_vkn_rec1_note_q(i, bw, x->mp->dcode[bq]);
    if ((bw != ETR_R1_BELOW && bw != ETR_R1_ABOVE) || !c->r1ax.pr[bq] || (etr_vkn_rec1_back && etr_vkn_rec1_back() >= 0)) return;
    if (x->mp->foot[bq] >= c->r1ax.win[bq]) return;   // (a block read at any row of a full window: no slack moves it)
    if (bw == ETR_R1_BELOW) c->r1_nb++; else c->r1_na++;
    if (c->r1_nb + c->r1_na < 64) return;
    if (c->r1_nb > 2u * c->r1_na) c->r1_back = c->r1_back ? (c->r1_back * 2 > 32768 ? 32768 : c->r1_back * 2) : 4096;
    else if (c->r1_na > 2u * c->r1_nb) c->r1_back = c->r1_back > 4096 ? c->r1_back / 2 : 0;
    c->r1_nb = c->r1_na = 0;
}
// ---------------------------------------------------------------- [5.16 30.11] DM_VK_NATIVE_RUNS: the series of the record draws
// Draw the open series of context i (=1: one vkCmdDrawIndexedIndirect over its n commands - one direct draw from the words of a single ring
// command; =2: the shadow only - its draws were recorded at once); why: ETR_RN_W_*
static void rn_close(dctx *c, int i, int why) {
    const uint32_t n = c->rn_n; if (!n) return;
    c->rn_n = 0;
    const int m = runs_mode();
    if (!m) return;
    if (c->rn_cb != c->cb || c->rn_rid != c->rid) { etr_vkn_runs_note(i, ETR_RN_S_LOST, n); return; }
    etr_vkn_runs_note_end(i, why); etr_vkn_runs_note(i, ETR_RN_S_CMDS, 1);
    if (why == ETR_RN_W_BIND) etr_vkn_runs_note_bind(i, c->rn_bk);   // [5.15г]
    if (c->rn_wr) {   // [5.4в 1.12] the writers' series (the pre-pass): the census splits them out
        etr_vkn_runs_note(i, ETR_RN_S_WDRAWS, n); etr_vkn_runs_note(i, ETR_RN_S_WCMDS, 1);
        if (why == ETR_RN_W_BIND && (c->rn_bk == ETR_RN_B_VBUF || c->rn_bk == ETR_RN_B_VOFF)) etr_vkn_runs_note(i, ETR_RN_S_WSTREAM, 1);
    }
    if (n >= 2) { etr_vkn_runs_note(i, ETR_RN_S_SERIES, 1); etr_vkn_runs_note(i, ETR_RN_S_SDRAWS, n); etr_vkn_runs_note(i, ETR_RN_S_LONGEST, n); if (c->rn_fold) etr_vkn_runs_note(i, ETR_RN_S_FOLD, n); }
    if (m != 1) return;
    if (n == 1 && !c->rn_fold) { const uint32_t *w = c->rn_cpu; vkCmdDrawIndexed(c->rn_cb, w[0], w[1], w[2], (int32_t)w[3], w[4]); }
    else if (!(c->rn_fold && n >= 2 && !etr_vkn_vis_fold_run(i, c->rn_cb, c->rn_buf, c->rn_off, n)))   // [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT: only the visible ones
        vkCmdDrawIndexedIndirect(c->rn_cb, c->rn_buf, c->rn_off, n, 20);
}
void etr_vkn_draw_runs_close(int ctx, int why) { if (ctx >= 0 && ctx < CTX_N && g_dc[ctx].rn_n) rn_close(&g_dc[ctx], ctx, why); }
// [5.15е] int t_rn_wr; -> t_D (dtls)   // [5.4в] rec1_draw's draw is a "в" writer
static void rn_add(dctx *c, int i, VkCommandBuffer cb, int fold, VkBuffer buf, uint64_t off, const uint32_t *cpu, VkPipeline pipe) {
    DTLS;   // [5.15е]
    if (!c->rn_n) { c->rn_wr = t_rn_wr; c->rn_fold = fold; c->rn_cb = cb; c->rn_rid = c->rid; c->rn_buf = buf; c->rn_off = off; c->rn_cpu = cpu; c->rn_pipe = pipe; }
    c->rn_n++;
    etr_vkn_runs_note(i, ETR_RN_S_DRAWS, 1);
}
// would vb_apply bind a stream now (the plan pl against what cb holds); [5.15г] 1 = a stream in another buffer (or none bound), 2 = the same
// buffer at another base
static int vb_would(const dctx *c, uint32_t nvb, const VkBuffer *vb, const uint64_t *vo, const vbplan *pl) {
    if (nvb > NVB) nvb = NVB;
    int r = 0;
    for (uint32_t q = 0; q < nvb; q++) {
        if (!(pl->bmask >> q & 1)) continue;
        const VkDeviceSize o = pl->fm >> q & 1 ? pl->base[q] : vo[q];
        if (!(g_cost & ETR_COST_VB) || !(c->vbm >> q & 1) || c->vbb[q] != vb[q]) return 1;
        if (c->vbo[q] != o) r = 2;
    }
    return r;
}
// May record draw p (window rule bw, new chunk nch, its command at fb + fo in the counter's records when fold, else at place r1_j of the
// chunk's command area) join the open series - nothing at all recorded for it before its command? -1 = yes, else why not (ETR_RN_W_*)
static int rn_join(dctx *c, int i, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, int bw, int nch, int vq, int fold, VkBuffer fb, uint64_t fo, const vbplan *vp) {
    if (c->rn_cb != cb || c->rn_rid != c->rid) return ETR_RN_W_OUT;
    if (vq || etr_vkn_vis_cond_opened(i)) return ETR_RN_W_VIS;
    if (bw) return ETR_RN_W_WIN;
    if (nch) return ETR_RN_W_CHUNK;
    if (c->rn_pipe != x->mpipe || etr_vkn_state_would_record(i, cb, x->mpipe)) return ETR_RN_W_PIPE;
    // (BIND: c->rn_bk says which bind - [5.15г] the census)
    if (p->hs[0] && (!c->heaps || !(g_cost & ETR_COST_HEAP))) { c->rn_bk = ETR_RN_B_HEAP; return ETR_RN_W_BIND; }
    if (p->wpl && p->wset && !((g_cost & ETR_COST_SET) && c->wb_ok && c->wb_pl == p->wpl && c->wb_set == p->wset && c->wb_dyn == p->wdyn && c->wb_spl == c->set_pl)) { c->rn_bk = ETR_RN_B_WSET; return ETR_RN_W_BIND; }
    if (x->cset && x->cpl && !((g_cost & ETR_COST_SET) && c->wb_ok && c->wb_pl == x->cpl && c->wb_set == x->cset && c->wb_dyn == 0xffffffffu && c->wb_spl == c->set_pl)) { c->rn_bk = ETR_RN_B_CSET; return ETR_RN_W_BIND; }
    const int vw = vb_would(c, p->nvb, p->vb, p->vbo, vp);
    if (vw || !c->null_vb || !(g_cost & ETR_COST_VB)) { c->rn_bk = vw == 2 ? ETR_RN_B_VOFF : ETR_RN_B_VBUF; return ETR_RN_W_BIND; }
    if (!(c->vbm >> ETR_MRG_REC_BINDING & 1) || c->vbb[ETR_MRG_REC_BINDING] != c->r1_rb || c->vbo[ETR_MRG_REC_BINDING] != c->r1_ro) { c->rn_bk = ETR_RN_B_REC; return ETR_RN_W_BIND; }
    if (!(g_cost & ETR_COST_IB) || c->ibb != p->ib || c->ibo != 0 || c->ibt != (int)p->itype) { c->rn_bk = ETR_RN_B_IB; return ETR_RN_W_BIND; }
    if (fold != c->rn_fold) return ETR_RN_W_BUF;
    if (fold ? fb != c->rn_buf || fo != c->rn_off + 20ull * c->rn_n : c->r1_rb != c->rn_buf || !c->r1_cc || c->r1_co + 20ull * c->r1_j != c->rn_off + 20ull * c->rn_n) return ETR_RN_W_BUF;
    return -1;
}
static uint64_t rn_binds(const dctx *c) {   // =2: the binds counted so far (a joined draw must add none)
    return c->k[K_c_set_bind] + c->k[K_c_vb_bind] + c->k[K_c_ib_bind] + c->k[K_c_heap_bind] + c->k[K_c_w_sbind] + c->k[K_c_mc_bind];
}
static _Atomic uint32_t g_rn_told;
static int rec1_draw(dctx *c, int i, VkCommandBuffer cb, etr_vkn_rec *r, const gprog *g, const etr_vkn_pkt *p, const etr_vkn_mx *x, int cplain, int vq) {   // vq: other visibility work
    DTLS;   // [5.15е]
    const int m = rec1_mode();
    const int why = etr_vkn_merge_alone(p, x);
    if (why) { etr_vkn_rec1_note_old(i, ETR_R1_O_ALONE + why); return 0; }
    t_rn_wr = p->wpl != VK_NULL_HANDLE;   // [5.4в]
    const etr_vkn_mprog *mp = x->mp; const uint32_t stride = 16u * mp->nvec;
    // the anchor: kept while its window set is what is bound at si with its offsets (=1: the bound-state cache says so) and p keeps it
    int bw, bq = -1;
    if (!c->r1_ok || c->r1_cb != cb || c->r1_rid != c->rid) bw = ETR_R1_FIRST;
    else if (m == 1 && (c->set != c->r1ax.wset || c->set_pl != c->r1a.pl || c->ndyn != c->r1a.ndyn || memcmp(c->dyn, c->r1a.dyn, sizeof *c->dyn * c->r1a.ndyn))) bw = ETR_R1_GONE;
    else bw = etr_vkn_rec1_keep2(&c->r1a, &c->r1ax, p, x, &bq);
#define an (D->r1_an)
    /* [5.15е] -> t_D */   // [5.15б] the new anchor: p at its window bases
    if (bw) { r1_bind_note(c, i, g, p, x, bw, bq); if (r1_based(c, i, g, p, x, &an)) return 0; }
    const int nch = !c->r1_rok || c->r1_rcb != cb || c->r1_rrid != c->rid || c->r1_stride != stride || c->r1_j >= (c->r1_cap ? c->r1_cap : ETR_R1_CHUNK);
    // [5.15г 30.11] DM_VK_NATIVE_REC1_CHUNK: a chunk that filled up (same recording, same record size) is followed by one twice as big (a
    // series ends at a new chunk: its record binding moves)
    const uint32_t ncap = !nch ? c->r1_cap : c->r1_rok && c->r1_rcb == cb && c->r1_rrid == c->rid && c->r1_stride == stride && etr_vkn_rec1_chunk_grow && etr_vkn_rec1_chunk_grow()
                          ? (c->r1_cap * 2 > ETR_R1_CHUNK_MAX ? ETR_R1_CHUNK_MAX : c->r1_cap * 2) : ETR_R1_CHUNK;
    if (m == 2) {   // verify: the shadow of =1 (its anchor, its chunk), the record decoded back; the old path draws
        if (bw) { r1_anchor(c, cb, &an, x); etr_vkn_rec1_note(i, ETR_R1_S_SHBINDS, 1); etr_vkn_rec1_note_bind(i, bw); }
        if (nch) { c->r1_rok = 1; c->r1_rcb = cb; c->r1_rrid = c->rid; c->r1_stride = stride; c->r1_j = 0; c->r1_cap = ncap; etr_vkn_rec1_note(i, ETR_R1_S_CHUNKS, 1); }
        vbplan vp; if (mp->pull) memset(&vp, 0, sizeof vp); else vb_pkt(c, p, 0, 0, 0, 1u << ETR_MRG_REC_BINDING, 0, &vp);   // (a plan: nothing counted, nothing bound; [5.15д] pulled: none)
        uint64_t vbase[ETR_SORT_NVB];
        for (uint32_t s = 0; s < ETR_SORT_NVB; s++) vbase[s] = s < p->nvb ? (vp.fm >> s & 1 ? vp.base[s] : p->vbo[s]) : 0;
        uint32_t rec[4 * ETR_MRG_VECS], cmd[5];
        etr_vkn_merge_record(&c->r1a, p, x, vp.fm ? vp.v : 0, c->r1_j, rec, cmd);
        const int f = etr_vkn_rec1_check(&c->r1a, &c->r1ax, p, x, rec, cmd, c->r1_j, vbase);
        etr_vkn_rec1_note(i, ETR_R1_S_CHECKS, 1);
        if (f) {
            etr_vkn_rec1_note(i, ETR_R1_S_BAD, 1); etr_vkn_rec1_note_bad(i, f);
            if (atomic_fetch_add_explicit(&g_r1_told, 1, RLX) < 4)
                LOG(RED "[vkn] rec1 verify [5.15] (DM_VK_NATIVE_REC1=2): draw of %u indices on context %d: its record differs from what it binds at field %d (1 count, 3 firstIndex, "
                    "5 streams, 6 / 7 push constants, 8 stamp, 9 delta, 10 other offset, 11 vertexOffset, 12 condition, 13 texture); counted", p->count, i, f);
        }
        c->r1_j++; etr_vkn_rec1_note(i, ETR_R1_S_DRAWS, 1);
        return 0;
    }
    // =1: the counter's record first (nothing bound yet: none left -> a condition word in the record, else the old path)
    const int rm = runs_mode();   // [5.16 30.11] DM_VK_NATIVE_RUNS
    VkBuffer frb = VK_NULL_HANDLE; VkDeviceSize fro = 0; uint32_t *fw = NULL, fk = 0, fcw = x->cw;
    if (x->cw && x->fold && etr_vkn_vis_fold_take(i, 1, &frb, &fro, &fw, &fk)) {
        fw = NULL;
        if (mp->cond_word < 0) { etr_vkn_rec1_note_old(i, ETR_R1_O_FOLD); return 0; }
    }
    // a draw with other visibility work under a "в" condition the counter could carry: its record as the old path's fold_rec takes it (a
    // recording not armed refuses it - that arms the next one - and the draw goes under its conditional block, as the old path's)
    if (vq && etr_vkn_vis_draw_fold(r, &fcw) == 1 && etr_vkn_vis_fold_take(i, 1, &frb, &fro, &fw, &fk)) fw = NULL;
    if (nch) {   // ([5.16] + the chunk's command area: ETR_R1_CHUNK commands of 20 bytes after the records)
        VkBuffer rb; uint64_t ro; uint8_t *rc;
        const uint64_t rbytes = (uint64_t)stride * ncap;
        if (ring_alloc(c, rbytes + (rm ? 20ull * ncap : 0), 16, &rb, &ro, &rc)) { etr_vkn_rec1_note_old(i, ETR_R1_O_RING); return 0; }   // (a counter record taken stays unnamed)
        c->r1_rb = rb; c->r1_ro = ro; c->r1_rc = rc; c->r1_stride = stride; c->r1_j = 0; c->r1_cap = ncap; c->r1_rcb = cb; c->r1_rrid = c->rid; c->r1_rok = 1;
        c->r1_cc = rm ? rc + rbytes : NULL; c->r1_co = ro + rbytes;
        etr_vkn_rec1_note(i, ETR_R1_S_CHUNKS, 1);
    }
    // [1.4] the streams' plan (a VS reading VertexIndex subtracts the record word) - before anything is bound: [5.16] the series decides by it
    // [5.15д] a pulled program: no stream at all (its record carries their addresses), vertexOffset 0
    vbplan vp; if (mp->pull) memset(&vp, 0, sizeof vp); else vb_pkt(c, p, 0, 0, 0, 1u << ETR_MRG_REC_BINDING, 1, &vp);
    // [5.16 30.11] the open series: this draw joins it only when nothing at all would be recorded for it before its command; else it is drawn now
    int join = rm && c->rn_n ? rn_join(c, i, cb, p, x, bw, nch, vq, fw != NULL, frb, fro, &vp) : -2;
    if (join >= 0) { rn_close(c, i, join); join = -2; }
    const uint64_t kb0 = rm == 2 && join == -1 ? rn_binds(c) : 0;
    int rec_more = 0;   // (=2: a pipeline bind / a dynamic-state flush of a joined draw)
    rec_more |= etr_vkn_state_bind_pipe(i, cb, x->mpipe);   // the merged pipeline, the context's dynamic state (as a non-dry etr_vkn_state_draw)
    if (rm == 2 && join == -1 && etr_vkn_state_would_record(i, cb, x->mpipe)) rec_more = 1;
    etr_vkn_state_flush(i, cb);
    if (p->hs[0] && (!c->heaps || !(g_cost & ETR_COST_HEAP))) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, 0, 2, p->hs, 0, NULL); c->heaps = 1; c->wb_ok = 0;
        KA(c, c_heap_bind, 1);
    }
    if (!p->hs[0]) c->heaps = 0;
    if (bw) {   // the window set at this draw's offsets (a windowed block at its base): the new anchor
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, p->si, 1, &x->wset, an.ndyn, an.dyn);
        if (c->set_pl != p->pl) c->wb_ok = 0;   // (another layout at si disturbs si + 1)
        c->set = x->wset; c->set_pl = p->pl; c->ndyn = an.ndyn; memcpy(c->dyn, an.dyn, sizeof *an.dyn * an.ndyn);
        KA(c, c_set_bind, 1);
        r1_anchor(c, cb, &an, x);
        etr_vkn_rec1_note(i, ETR_R1_S_BINDS, 1); etr_vkn_rec1_note_bind(i, bw);
        if (p->has_pc) vkCmdPushConstants(cb, p->wpl ? p->wpl : p->pl, k_pc_range.stageFlags, 0, ETR_PC16_BYTES, p->pc);   // (the merged modules read the record;
                                                                                                                       //  the layout's range stays defined)
    }
    if (p->wpl && p->wset) wb_bind(c, cb, p->wpl, p->si, p->wset, p->wdyn);   // the writer's set (kept while it stays valid)
    if (x->cset && x->cpl) cs_bind(c, cb, x->cpl, p->si, x->cset);           // the predicate set of a merged conditional draw
    vb_apply(c, cb, p->nvb, p->vb, p->vbo, &vp);
    if (!c->null_vb || !(g_cost & ETR_COST_VB)) { vkCmdBindVertexBuffers(cb, VKN_PSO_NULL_BINDING, 1, &p->nullb, &p->nullo); c->null_vb = 1; }
    if (!(c->vbm >> ETR_MRG_REC_BINDING & 1) || c->vbb[ETR_MRG_REC_BINDING] != c->r1_rb || c->vbo[ETR_MRG_REC_BINDING] != c->r1_ro) {
        const VkDeviceSize ro = c->r1_ro;
        vkCmdBindVertexBuffers(cb, ETR_MRG_REC_BINDING, 1, &c->r1_rb, &ro);
        c->vbb[ETR_MRG_REC_BINDING] = c->r1_rb; c->vbo[ETR_MRG_REC_BINDING] = c->r1_ro; c->vbm |= 1u << ETR_MRG_REC_BINDING;
        KA(c, c_vb_bind, 1);
    }
    if (!(g_cost & ETR_COST_IB) || c->ibb != p->ib || c->ibo != 0 || c->ibt != (int)p->itype) {
        vkCmdBindIndexBuffer(cb, p->ib, 0, (VkIndexType)p->itype); c->ibb = p->ib; c->ibo = 0; c->ibt = (int)p->itype;
        KA(c, c_ib_bind, 1);
    }
    if (rm == 2 && join == -1) {   // [5.16] =2: a draw =1 would have joined bound nothing (else its series would have read another state)
        etr_vkn_runs_note(i, ETR_RN_S_JOINS, 1);
        if (rec_more || rn_binds(c) != kb0) {
            etr_vkn_runs_note(i, ETR_RN_S_BAD, 1);
            if (atomic_fetch_add_explicit(&g_rn_told, 1, RLX) < 4)
                LOG(RED "[vkn] runs verify [5.16] (DM_VK_NATIVE_RUNS=2): draw of %u indices on context %d would have joined a series of %u but binds (pipeline / dynamic state %d, other binds %llu); counted",
                    p->count, i, c->rn_n, rec_more, (unsigned long long)(rn_binds(c) - kb0));
        }
    }
    const int32_t vo = vp.fm ? vp.v : 0;
    uint32_t *rec = (uint32_t *)(void *)(c->r1_rc + (size_t)c->r1_j * stride), cmd[5];
    etr_vkn_merge_record(&c->r1a, p, x, vo, c->r1_j, rec, cmd);
    // the visibility entry before the command (an open conditional block of an earlier draw ends: this one is not under it)
    if (fw) etr_vkn_vis_draw_fold_taken(r);
    else if (cplain) etr_vkn_vis_draw_cond_taken(r);
    else if (etr_vkn_vis_draw_begin(r)) { atomic_fetch_add_explicit(&c_drop[DR_VIS], 1, RLX); c->r1_j++; return 2; }   // (plain: never skips; 2 = dropped as the old path does)
    if (rm && vq) rn_close(c, i, ETR_RN_W_VIS);   // [5.16] (closed by rn_join already; a draw with other visibility work is drawn alone)
    if (fw) {   // [2.2] the command in the counter's record: the apply sets its instanceCount (mode 1: the merged VS no longer reads the predicate)
        memcpy(fw, cmd, sizeof cmd);
        etr_vkn_vis_fold_cond(i, fk, fcw, 0);
        if (x->tag) etr_vkn_vis_fold_tag(i, fk, x->tag);
        etr_vkn_vis_fold_note(ETR_VIS_F_ONE, 1);
        if (mp->cond_word >= 0 && etr_vkn_vis_fold_mode(i) == 1) rec[mp->cond_word] = 0;
        if (rm == 1 && !vq) rn_add(c, i, cb, 1, frb, fro, fw, x->mpipe);   // [5.16] drawn with its series
        else {
            vkCmdDrawIndexedIndirect(cb, frb, fro, 1, 20);
            if (rm == 2 && !vq) rn_add(c, i, cb, 1, frb, fro, fw, x->mpipe);   // (=2: the shadow of =1's series)
            else if (rm) { etr_vkn_runs_note(i, ETR_RN_S_DRAWS, 1); etr_vkn_runs_note(i, ETR_RN_S_CMDS, 1); }
        }
        KA(c, c_draw_fold, 1);
        etr_vkn_rec1_note(i, ETR_R1_S_FOLD, 1);
    } else if (rm && c->r1_cc) {   // [5.16] the command in the chunk's command area (=1: drawn with its series; =2: drawn now from those words)
        uint32_t *cw = (uint32_t *)(void *)(c->r1_cc + 20ull * c->r1_j);
        memcpy(cw, cmd, sizeof cmd);
        if (rm == 1 && !vq) rn_add(c, i, cb, 0, c->r1_rb, c->r1_co + 20ull * c->r1_j, cw, x->mpipe);
        else {
            vkCmdDrawIndexed(cb, cw[0], cw[1], cw[2], (int32_t)cw[3], cw[4]);
            if (rm == 2 && !vq) rn_add(c, i, cb, 0, c->r1_rb, c->r1_co + 20ull * c->r1_j, cw, x->mpipe);
            else { etr_vkn_runs_note(i, ETR_RN_S_DRAWS, 1); etr_vkn_runs_note(i, ETR_RN_S_CMDS, 1); }
        }
    } else vkCmdDrawIndexed(cb, p->count, 1, cmd[2], vo, c->r1_j);
    c->r1_j++; etr_vkn_rec1_note(i, ETR_R1_S_DRAWS, 1);
    return 1;
}
#undef an
// [5.15 30.11] the draw path's CPU of the own-loop draws, 1 of 64 a context timed (the census: record against old path)
// [5.15е] int t_r1_took; -> t_D (dtls)
static inline uint64_t r1_t0(dctx *c, int i) {
    DTLS;   // [5.15е]
    if (!etr_vkn_rec1_note || etr_vkn_ceil_pass(i) < 0 || (c->r1_tn++ & 63)) return 0;
    t_r1_took = 0;
    return vkn_now_ns();
}
static inline void r1_t1(int i, uint64_t t0) {
    DTLS;   // [5.15е]
    if (!t0) return;
    const uint64_t dt = vkn_now_ns() - t0;
    etr_vkn_rec1_note(i, t_r1_took ? ETR_R1_S_T_R1N : ETR_R1_S_T_OLDN, 1); etr_vkn_rec1_note(i, t_r1_took ? ETR_R1_S_T_R1NS : ETR_R1_S_T_OLDNS, dt);
}
static void cur_set(int i, const gprog *g, int wv, int count, uint64_t ind) {
    g_cur[i].key = g->skey[4] ? g->skey[4] : g->skey[0]; g_cur[i].kind = wv ? 1 : g->mod[4] ? 2 : 0; g_cur[i].count = ind ? 0 : (uint32_t)count; g_cur[i].ind = ind != 0;
}
// ---------------------------------------------------------------- [4.6 27.11] the shadow cache (hle_etr_vkn_shcache.h: the rule, why exact)
static int g_shc;   // DM_VK_NATIVE_SHCACHE in effect (read at install)
// a draw with its own fragment stage writing storage: those ranges are GPU-written game memory (the cache never trusts them)
static void shc_fs_writes(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st) {
    for (int k = 0; k < g->nb; k++) {
        const xbind *b = &g->b[k];
        if (g->bst[k] != 4 || b->type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) continue;
        const int ns = k_ns[4]; uint64_t a = 0, n = 0;
        if (b->source == S_STORAGE && st && b->slot < ETR_OPS_SLOTS) { a = st->sb[ns][b->slot].addr; n = st->sb[ns][b->slot].size; }
        else if (b->source == S_SSBO_UBO) (void)ssbo_range(c, st, ns, b, &a, &n);
        if (a && n) { if (etr_vkn_shc_gpu_wrote_k) etr_vkn_shc_gpu_wrote_k(a, n, ETR_SHC_W_FSSTORE); else etr_vkn_shc_gpu_wrote(a, n); }   // [Р10 3.12] (the writer named)
    }
}
// [Р10 3.12] game memory a draw reads, by what reads it (the census names who wrote a GPU-written one)
static void shc_mem(etr_vkn_shc_h *h, const void *p, uint64_t n, int kind) { if (etr_vkn_shc_h_mem_k) etr_vkn_shc_h_mem_k(h, p, n, kind); else etr_vkn_shc_h_mem(h, p, n); }
// the signature of a draw: every input the GPU reads (contents, not where our copies of them lie). [Р10 3.12] sr: the atlas texels an atlas
// copy reads (NULL: a draw sampling the atlas is not checkable); i: the context (its vertex layout)
static void shc_sig(dctx *c, int i, const gprog *g, const resolved *rs, vkn_img *const *ims, const vkn_img *atlas, const etr_vkn_pkt *q, int prim, int itype, int count,
                    uint64_t ib, uint64_t isz, int ns, const VkRect2D *sr, etr_vkn_shc_h *h) {
    etr_vkn_shc_h_begin(h);
    etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)g); etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)q->pipe);
    etr_vkn_shc_h_u64(h, (uint64_t)(uint32_t)prim << 32 | (uint32_t)itype); etr_vkn_shc_h_u64(h, (uint64_t)(uint32_t)count);
    etr_vkn_shc_h_bytes(h, &q->dv, sizeof q->dv);
    if (q->has_pc) etr_vkn_shc_h_bytes(h, q->pc, sizeof q->pc);
    // [Р10 2.12] a program that READS the heaps by index (a pool array in a stage): which image and its content are not in the signature.
    // Was g->heaps - true for every program once the heaps exist (the layout has them) - so every shadow draw was "heaps", kept 0.
    if (g->pools) etr_vkn_shc_h_bad(h, ETR_SHC_B_HEAP);
    for (uint32_t k = 0; k < rs->nd && (int)k < g->nb; k++) {
        const xbind *b = &g->b[k]; const rdesc *d = &rs->d[k];
        etr_vkn_shc_h_u64(h, (uint64_t)b->source << 32 | (uint32_t)d->t);
        switch (b->source) {
        case S_SUPPORT: case S_C1: etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)d->buf); etr_vkn_shc_h_u64(h, d->off); etr_vkn_shc_h_u64(h, d->range); break;   // (our constant blocks)
        case S_UNIFORM: case S_STORAGE: case S_SSBO_UBO:
            if (d->src) shc_mem(h, d->src, d->range, b->source == S_UNIFORM ? ETR_SHC_R_UNIFORM : ETR_SHC_R_STORAGE); else etr_vkn_shc_h_u64(h, 0x2e40);   // (no resource: zeros / the sink)
            break;
        case S_TEXTURE: case S_TEX_UBO:
            if (ims && ims[k] == atlas) {   // [Р10 3.12] an atlas copy with a known source: the view, not the atlas' write counter (the cache follows the atlas itself)
                if (!sr || !etr_vkn_shc_h_samples) { etr_vkn_shc_h_bad(h, ETR_SHC_B_ATLAS); break; }
                etr_vkn_shc_h_samples(h, sr);
                etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)d->view); etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)d->samp); etr_vkn_shc_h_u64(h, (uint64_t)d->layout); etr_vkn_shc_h_u64(h, d->gen);
                break;
            }
            etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)d->view); etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)d->samp); etr_vkn_shc_h_u64(h, (uint64_t)d->layout); etr_vkn_shc_h_u64(h, d->gen);
            etr_vkn_shc_h_tex(h, ims ? ims[k] : NULL);
            break;
        default: etr_vkn_shc_h_bad(h, ETR_SHC_B_TABLE);   // driver tables, storage images, pools: read through what the signature cannot see
        }
    }
    // [Р10 3.12] the vertex streams: only the bytes the indices reach - every attribute's place in a vertex over the index range [ilo, ihi]
    // (a per-instance stream: its first element; a stream no attribute reads: nothing). The whole bound range was taken before: a shared
    // vertex buffer is big (the byte budget) and a GPU write anywhere in it made the draw unchecked
    const uint64_t esz = itype == NVN_INDEX_TYPE_UNSIGNED_BYTE ? 1 : isz;
    uint32_t ilo = 0xffffffffu, ihi = 0; int iok = 0;
    const vkn_pso_key *pk = etr_vkn_state_key(i);
    const vkn_pso_vtx *v = pk && pk->vtx ? vkn_pso_vtx_get(pk->vtx) : NULL;
    if (!h->bad && v && ib && count > 0 && (esz == 1 || esz == 2 || esz == 4)) {
        const int rso = c->restart && is_strip(prim);   // (Vulkan's restart value is never fetched)
        const uint32_t rv = esz == 1 ? 0xffu : esz == 2 ? 0xffffu : 0xffffffffu;
        if (esz == 1) { const uint8_t *p = (const uint8_t *)(uintptr_t)ib; for (int k = 0; k < count; k++) { const uint32_t x = p[k]; if (rso && x == rv) continue; if (x < ilo) ilo = x; if (x > ihi) ihi = x; } }
        else if (esz == 2) { const uint16_t *p = (const uint16_t *)(uintptr_t)ib; for (int k = 0; k < count; k++) { const uint32_t x = p[k]; if (rso && x == rv) continue; if (x < ilo) ilo = x; if (x > ihi) ihi = x; } }
        else { const uint32_t *p = (const uint32_t *)(uintptr_t)ib; for (int k = 0; k < count; k++) { const uint32_t x = p[k]; if (rso && x == rv) continue; if (x < ilo) ilo = x; if (x > ihi) ihi = x; } }
        iok = 1;
    }
    for (int s = 0; s < ns; s++) {
        if (!c->vb[s].addr) { etr_vkn_shc_h_u64(h, 0x0b00 + (uint64_t)s); continue; }
        const uint64_t full = c->vb[s].size ? c->vb[s].size : 1;
        uint64_t off = 0, len = full;
        if (iok) {
            uint64_t amax = 0; int used = 0;
            for (uint32_t a = 0; a < v->nattr && a < VKN_PSO_LOCS; a++)
                if (v->a[a].fmt && v->a[a].stream == (uint32_t)s) { used = 1; if ((uint64_t)v->a[a].offset + 16 > amax) amax = (uint64_t)v->a[a].offset + 16; }   // (16: the widest vertex format)
            if (!used || s >= v->nstream) { etr_vkn_shc_h_u64(h, 0x0b80 + (uint64_t)s); continue; }   // (no attribute reads it: nothing of it reaches the GPU's results)
            const uint64_t st = v->s[s].stride, el = amax > st ? amax : st;
            uint64_t lo = 0, hi = el;
            if (!v->s[s].divisor && st) {
                if (ilo > ihi) { etr_vkn_shc_h_u64(h, 0x0bc0 + (uint64_t)s); continue; }   // (only restart values: no vertex fetched)
                lo = (uint64_t)ilo * st; hi = (uint64_t)ihi * st + el;
            }
            if (hi > full) hi = full;
            if (lo >= hi) { etr_vkn_shc_h_u64(h, 0x0be0 + (uint64_t)s); continue; }   // (past the bound range: the robust zeros)
            off = lo; len = hi - lo;
        }
        etr_vkn_shc_h_u64(h, off);
        shc_mem(h, (const void *)(uintptr_t)(c->vb[s].addr + off), len, ETR_SHC_R_VERTEX);
        if (etr_vkn_shc_h_vtx) etr_vkn_shc_h_vtx(h, len, full);
    }
    shc_mem(h, (const void *)(uintptr_t)ib, (uint64_t)count * esz, ETR_SHC_R_INDEX);
    if (etr_vkn_shc_h_end) etr_vkn_shc_h_end(h);   // [Р10 3.12] the registry check of every range first, then their bytes
}
// [Р10 3.12] the engine's page restore `rendertexcopy2ddepth` (fragment bundle 5e82cd7bcdfa1eee; work/shaders-fix/base65k): gl_FragDepth =
// texelFetch(atlas, ivec2(trunc(c3[0].xy)) + ivec2(gl_FragCoord.xy), 0) - the support block's scale words are 1 on our path (support_of) - so
// it reads its write rectangle moved by c3[0].xy. 1 = *sr set (clamped to the atlas); 0 = not this program / the offset not readable.
static const uint64_t k_shc_rtcopy = 0x5e82cd7bcdfa1eeeull;
static int shc_copy_src(const gprog *g, const resolved *rs, const VkRect2D *wr, uint32_t W, uint32_t H, VkRect2D *sr) {
    if (!rs || g->skey[4] != k_shc_rtcopy) return 0;
    const uint8_t *c3 = NULL;
    for (uint32_t k = 0; k < rs->nd && (int)k < g->nb; k++) if (g->b[k].source == S_UNIFORM && g->bst[k] == 4 && g->b[k].slot == 3 && rs->d[k].range >= 8) { c3 = rs->d[k].src; break; }
    if (!c3) return 0;
    float f[2]; memcpy(f, c3, sizeof f);
    if (!(f[0] > -65536.0f && f[0] < 65536.0f && f[1] > -65536.0f && f[1] < 65536.0f)) return 0;
    const int64_t dx = (int64_t)f[0], dy = (int64_t)f[1];   // (trunc, as the shader)
    int64_t x0 = wr->offset.x + dx, y0 = wr->offset.y + dy, x1 = x0 + wr->extent.width, y1 = y0 + wr->extent.height;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    *sr = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    return 1;
}
// A draw of CLUSTER_SETUP_SHADOWS into the atlas: 1 = held by the cache (nothing recorded now); 0 = the caller records it (the cache counted
// it as a write outside itself when it cannot hold it)
static int shc_try(dctx *c, etr_vkn_rec *r, int i, VkCommandBuffer cb, const uint8_t *ctx, const gprog *g, const etr_vkn_ops_ctx *st, const resolved *rs,
                   vkn_img *const *ims, vkn_img *atlas, int prim, int itype, int count, uint64_t ib, uint64_t isz, uint64_t ind, VkBuffer ibuf, uint64_t ioff,
                   VkDescriptorSet set, uint32_t ndyn, const uint32_t *dyn, int ever, const float vp[4], const int32_t sc[4]) {
    DTLS;   // [5.15е]
    const int why = !rs ? ETR_SHC_B_NORES : ind ? ETR_SHC_B_INDIRECT
                  : !etr_vkn_vis_draw_plain(r) || (etr_vkn_vis_writer_would && etr_vkn_vis_writer_would(r)) ? ETR_SHC_B_VIS
                  : g->mod[4] && fs_storage(g) ? ETR_SHC_B_FSSTORE : g->gs_mod ? ETR_SHC_B_GS : ETR_SHC_B_OK;
    int samples_atlas = 0; for (uint32_t k = 0; rs && k < rs->nd; k++) samples_atlas |= ims[k] == atlas;
    // (a draw sampling the atlas must not move past a barrier with the atlas draws before it: never held) [Р10 3.12] except the engine's page
    // restore with its source known (shc_copy_src): the cache keeps it in order with every held write of that source (hle_etr_vkn_shcache.c)
    const int copy = samples_atlas && etr_vkn_shc_sample_mode && etr_vkn_shc_sample_mode() && g->skey[4] == k_shc_rtcopy;
    if (why || (samples_atlas && !copy)) { etr_vkn_shc_dirty(i, why ? why : ETR_SHC_B_ATLAS); return 0; }
    // the defaults the draw path would set once the pass is open (the pass is the atlas' level 0: its size)
    const uint32_t W = atlas->d.w, H = atlas->d.h;
    if (!(ever & 1) || !(vp[2] > 0) || vp[3] == 0) { etr_vkn_state_viewport(i, 0, 0, (float)W, (float)H); KA(c, c_vp_default, 1); }
    if (!(ever & 2)) { etr_vkn_state_scissor(i, 0, 0, (int)W, (int)H); KA(c, c_vp_default, 1); }
    else if (sc[2] < 0 || sc[3] < 0 || sc[0] < 0 || sc[1] < 0 || (uint32_t)sc[0] + (uint32_t)sc[2] > W || (uint32_t)sc[1] + (uint32_t)sc[3] > H) {
        int32_t x = sc[0] < 0 ? 0 : sc[0], y = sc[1] < 0 ? 0 : sc[1];
        if ((uint32_t)x > W) x = (int32_t)W;
        if ((uint32_t)y > H) y = (int32_t)H;
        int32_t w = sc[2] < 0 ? 0 : sc[2], h = sc[3] < 0 ? 0 : sc[3];
        if ((uint32_t)(x + w) > W) w = (int32_t)W - x;
        if ((uint32_t)(y + h) > H) h = (int32_t)H - y;
        etr_vkn_state_scissor(i, x, y, w, h); KA(c, c_sc_clamped, 1);
    }
    vkn_rp_info inf; memset(&inf, 0, sizeof inf);
    inf.ncolor = 0; inf.depth = atlas->d.format; inf.samples = VK_SAMPLE_COUNT_1_BIT; inf.w = W; inf.h = H;
    const VkRenderPass rp = vkn_rp_compatible(&inf);
    etr_vkn_state_bind bnd = {.layout = g->pl, .pass = rp, .subpass = 0, .pass_compat = 0, .restart = (uint8_t)(c->restart && is_strip(prim)),
                              .mod = g->mod, .vs_inputs = g->vs_inputs, .prog_id = (uint64_t)(uintptr_t)g, .dry = 1};
    const VkPipeline pipe = rp ? etr_vkn_state_draw(ctx, i, cb, prim, &bnd) : VK_NULL_HANDLE;
    if (!pipe) { etr_vkn_shc_dirty(i, ETR_SHC_B_PIPE); return 0; }
#define pkt (D->pk1)
    /* [5.15е] -> t_D */
    etr_vkn_pkt *q = &pkt;
    memset(q, 0, offsetof(etr_vkn_pkt, dyn));
    const uint32_t si = g->heaps ? 2 : 0;
    q->pipe = pipe; q->pl = g->pl; q->wpl = VK_NULL_HANDLE; q->set = set; q->si = si; q->ndyn = ndyn; memcpy(q->dyn, dyn, sizeof *dyn * ndyn);
    if (g->heaps) { q->hs[0] = vkn_heap_set(etr_vkn_tex_heap_any()); q->hs[1] = vkn_heap_set(etr_vkn_samp_heap_any()); }
    q->wset = VK_NULL_HANDLE; q->wdyn = 0;
    int32_t ns = *(const int32_t *)(ctx + C_NSTREAM); if (ns < 0) ns = 0; if (ns > NVB - 1) ns = NVB - 1;
    vb_fill(c, g, 0, etr_vkn_state_key(i), q, ns);   // [1.4 27.11]
    q->nullb = g_zero.buf; q->nullo = g_zero.off;
    q->ib = ibuf; q->ibo = ioff; q->itype = isz == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    q->count = (uint32_t)count; q->indirect = 0; q->ab = VK_NULL_HANDLE; q->abo = 0;
    q->cls = 0; q->kind = g->mod[4] ? ETR_SORT_K_OWNFS : ETR_SORT_K_PLAIN;
    etr_vkn_state_dyn_values(i, &q->dv);
    q->has_pc = g->pc_st != 0;
    if (q->has_pc) {
        if (g->pc_st & 1) pc_bytes(c, st, 0, q->pc + ETR_PC16_VS_OFF); else memset(q->pc + ETR_PC16_VS_OFF, 0, 16);
        if (g->pc_st & 16) pc_bytes(c, st, 1, q->pc + ETR_PC16_FS_OFF); else memset(q->pc + ETR_PC16_FS_OFF, 0, 16);
    }
    // the page: the scissor it is drawn with, inside the atlas
    int64_t x0 = q->dv.sc.offset.x, y0 = q->dv.sc.offset.y, x1 = x0 + q->dv.sc.extent.width, y1 = y0 + q->dv.sc.extent.height;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    const VkRect2D rect = {{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    // [Р10 3.12] the texels it can write: the scissor and, for triangles, the viewport + 1 (as the pass plan's PLAN_VP: a triangle is clipped to it)
    VkRect2D wr = rect;
    if (prim >= NVN_DRAW_PRIMITIVE_TRIANGLES && prim != NVN_DRAW_PRIMITIVE_LINES_ADJACENCY && prim != NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY && prim != NVN_DRAW_PRIMITIVE_PATCHES &&
        q->dv.vp.width > 0 && q->dv.vp.width < 65536.0f && q->dv.vp.height != 0 && q->dv.vp.height > -65536.0f && q->dv.vp.height < 65536.0f &&
        q->dv.vp.x > -65536.0f && q->dv.vp.x < 65536.0f && q->dv.vp.y > -65536.0f && q->dv.vp.y < 65536.0f) {
        const float ya = q->dv.vp.y, yb = q->dv.vp.y + q->dv.vp.height;
        int64_t vx0 = (int64_t)__builtin_floorf(q->dv.vp.x) - 1, vx1 = (int64_t)__builtin_ceilf(q->dv.vp.x + q->dv.vp.width) + 1;
        int64_t vy0 = (int64_t)__builtin_floorf(ya < yb ? ya : yb) - 1, vy1 = (int64_t)__builtin_ceilf(ya < yb ? yb : ya) + 1;
        if (vx0 < x0) vx0 = x0;
        if (vy0 < y0) vy0 = y0;
        if (vx1 > x1) vx1 = x1;
        if (vy1 > y1) vy1 = y1;
        if (vx1 < vx0) vx1 = vx0;
        if (vy1 < vy0) vy1 = vy0;
        wr = (VkRect2D){{(int32_t)vx0, (int32_t)vy0}, {(uint32_t)(vx1 - vx0), (uint32_t)(vy1 - vy0)}};
    }
    VkRect2D sr; const int have_sr = copy && shc_copy_src(g, rs, &wr, W, H, &sr);
    if (copy && !have_sr) {   // (the offset not readable: as before) [shad 3.12] its own reason + the program's bindings once (s70: no copy was ever held)
        static _Atomic int said;
        if (!atomic_exchange_explicit(&said, 1, RLX)) {
            char t[640]; int o = 0; t[0] = 0;
            for (uint32_t k = 0; rs && k < rs->nd && (int)k < g->nb && o < (int)sizeof t - 64; k++) {
                o += snprintf(t + o, sizeof t - (size_t)o, "%s#%u src %u stage %u slot %u type %d range %llu", k ? "; " : "", k, (unsigned)g->b[k].source, (unsigned)g->bst[k],
                              (unsigned)g->b[k].slot, (int)g->b[k].type, (unsigned long long)rs->d[k].range);
                if (rs->d[k].src && rs->d[k].range >= 8) { float f[2]; memcpy(f, rs->d[k].src, sizeof f); o += snprintf(t + o, sizeof t - (size_t)o, " (%.1f, %.1f)", f[0], f[1]); }
            }
            LOG("[vkn] shadow cache [shad 3.12]: the page restore %016llx - its source offset (c3[0].xy: uniform, fragment stage, slot 3) not found; bindings: %s",
                (unsigned long long)g->skey[4], o ? t : "-");
        }
        etr_vkn_shc_dirty(i, ETR_SHC_B_COPYSRC); return 0;
    }
    etr_vkn_shc_h h; shc_sig(c, i, g, rs, ims, atlas, q, prim, itype, count, ib, isz, ns, have_sr ? &sr : NULL, &h);
    if (etr_vkn_shc_h_wrect) etr_vkn_shc_h_wrect(&h, &wr);
    if (!etr_vkn_shc_hold(i, r, cb, atlas, q, &h, &rect)) return 0;
    // held: what the draw path does for a draw it hands over (as the sort's taken draws)
    if (q->has_pc) { KA(c, c_pc_push, 1); KA(c, c_pc_draws, 1); }
    if (g->ring16) KA(c, c_pc_ring_draws, 1);
    cur_set(i, g, 0, count, 0);
    if (etr_vkn_vis_draw_begin(r)) atomic_fetch_add_explicit(&c_drop[DR_VIS], 1, RLX);   // (plain: never skips, nothing recorded)
    if (etr_vkn_fault_draw) etr_vkn_fault_draw(i, c->rid, g->skey[4] ? g->skey[4] : g->skey[0], 0, (uint32_t)count);
    etr_vkn_vis_draw_end(r);
    KA(c, c_draw, 1);
    return 1;
}
#undef pkt
// [3.15б 27.11] A pre-pass draw whose culling geometry stage left the pipeline, recorded now: what the dropped stage would have appended
// is handed to the compute cull (hle_etr_vkn_ncull.c) - the GS word as its uniform slot shows it now (overlays first: the 16 bytes of
// this draw), the GS's storage slots 0 / 1 (records, compacted lists), the index list, the position attribute (location 0) of the
// engine's vertex layout, and the uniform rows the decompiled vertex shader reads (the same newest-update-first reading as ubo_word,
// whole rows: an update covering a row is taken word by word).
static void nc_row(dctx *c, const etr_vkn_ops_ctx *st, const gprog *g, uint32_t sl, uint32_t row, float out[4], uint64_t *known) {
    memset(out, 0, 16);
    if (sl == 255) { const vkn_block *b = &g->c1[0]; if (b->cpu && (uint64_t)row * 16 + 16 <= b->size) memcpy(out, (const uint8_t *)b->cpu + (size_t)row * 16, 16); return; }
    if (sl >= ETR_OPS_SLOTS || !st) return;
    const etr_vkn_range *r = &st->ub[0][sl];
    if (!r->addr || (uint64_t)row * 16 + 16 > r->size) return;
    const uint64_t a = r->addr + (uint64_t)row * 16;
    int ov = 0; for (uint32_t k = 0; k < c->nov && !ov; k++) ov = a + 16 > c->ov[k].addr && a < c->ov[k].addr + (c->ov[k].cpu ? c->ov[k].size : 16);
    int row_ok = (*known >> sl & 1) != 0;
    if (!row_ok) {
        if (etr_vkn_lk_known(LK(c), (const void *)(uintptr_t)r->addr, r->size)) { *known |= 1ull << sl; row_ok = 1; }
        else if (g_ncrow_tail && etr_vkn_lk_known(LK(c), (const void *)(uintptr_t)a, 16)) { row_ok = 1; atomic_fetch_add_explicit(&c_nc_tail, 1, RLX); }
        else if (!ov) { atomic_fetch_add_explicit(&c_nc_miss, 1, RLX); return; }
    }
    if (!ov) { memcpy(out, (const void *)(uintptr_t)a, 16); return; }
    for (int j = 0; j < 4; j++) {
        uint32_t w = 0;
        if (!ov_word(c, a + 4u * (uint32_t)j, &w) && row_ok) memcpy(&w, (const void *)(uintptr_t)(a + 4u * (uint32_t)j), 4);
        memcpy(&out[j], &w, 4);
    }
}
static int nc_fill(dctx *c, int i, const gprog *g, const etr_vkn_ops_ctx *st, uint64_t ib, uint32_t isz, int count, const float vp[4], const vkn_rp_info *pi, int prim,
                   etr_vkn_ncull_in *inp, float *rows) {
    DTLS;   // [5.15е]
    etr_vkn_ncull_in in; memset(&in, 0, sizeof in);
    if (!st) return -1;
    in.not_list = prim != NVN_DRAW_PRIMITIVE_TRIANGLES;   // [3.15б fix 27.11]
    in.prim = (uint32_t)prim; in.restart = c->restart; in.rindex = c->rindex;      // [cull3 28.11] a strip / fan is assembled into a list there
    in.vs_key = g->skey[0]; in.vs_kind1 = (uint32_t)g->nc_vsk + 1u;   // [5.15ж]
    t_uw_quiet = 1;
    const int got = ubo_word(c, st, 2, (uint32_t)(3 + g->nc_wslot) << 16 | 1u, &in.word);   // (NVN stage 2 = geometry; word 1 = .y of row 0)
    t_uw_quiet = 0;
    if (!got) in.word = 0;
    in.s0 = (etr_vkn_ncull_range){st->sb[2][0].addr, st->sb[2][0].size}; in.s1 = (etr_vkn_ncull_range){st->sb[2][1].addr, st->sb[2][1].size};
    in.ib = ib; in.isz = isz; in.count = (uint32_t)count;
    const vkn_pso_key *pk = etr_vkn_state_key(i);
    const vkn_pso_vtx *vx = pk && pk->vtx ? vkn_pso_vtx_get(pk->vtx) : NULL;
    if (vx && vx->nattr >= 1 && vx->a[0].fmt && vx->a[0].stream < vx->nstream && vx->a[0].stream < NVB) {
        const uint32_t sn = vx->a[0].stream;
        in.nvn_fmt = vx->a[0].fmt; in.attr_offset = vx->a[0].offset; in.stride = vx->s[sn].stride; in.divisor = vx->s[sn].divisor;
        in.vb = (etr_vkn_ncull_range){c->vb[sn].addr, c->vb[sn].size};
    }
    const uint16_t (*tab)[2] = NULL;   // (rows: the caller's 64 x 4 floats)
    const int nr = etr_vkn_ncull_vs_rows(g->nc_vsk, &tab);   // [5.15ж] (the kind: once a program)
    if (nr > 0 && nr <= 64 && tab) {
        uint64_t known = 0;
        for (int k = 0; k < nr; k++) nc_row(c, st, g, tab[k][0], tab[k][1], rows + 4 * k, &known);
        in.rows = rows; in.nrows = (uint32_t)nr;
    }
    if (pi) { in.screen_w = pi->w; in.screen_h = pi->h; }
    memcpy(in.vp, vp, sizeof in.vp);
    *inp = in;
    return 0;
}
static void nc_note(dctx *c, etr_vkn_rec *r, int i, VkCommandBuffer cb, const gprog *g, const etr_vkn_ops_ctx *st, uint64_t ib, uint32_t isz, int count, const float vp[4], const vkn_rp_info *pi, int prim) {
    etr_vkn_ncull_in in; float rows[64 * 4];
    if (!etr_vkn_ncull_noting()) return;   // [5.15ж 1.12] no writer (CULL=0): the packet would be thrown away
    if (count > 0 && etr_vkn_ncull_small(i, (uint32_t)count)) return;   // [cullperf 29.11] below DM_VK_NATIVE_CULL_MIN: no packet; the shading draws the surface's list directly
    if (!nc_fill(c, i, g, st, ib, isz, count, vp, pi, prim, &in, rows)) etr_vkn_ncull_note(i, cb, etr_vkn_rec_serial(r), &in);
}
// [cull3 28.11] a pre-pass draw whose culling GS is in its pipeline (kept by 3.15's verdict, or a DM_VK_NATIVE_TRICULL=2 frame): the GS
// writes its record itself - the ledger is told (its word and storage slots as nc_fill reads them; nothing else)
static void nc_gs(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st) {
    DTLS;   // [5.15е]
    if (!etr_vkn_ncull_noting() || !st || !st->sb[2][0].addr || !st->sb[2][1].addr) return;   // [5.15ж] (no writer: gs_fed drops it)
    etr_vkn_ncull_in in; memset(&in, 0, sizeof in);
    t_uw_quiet = 1;
    const int got = ubo_word(c, st, 2, (uint32_t)(3 + g->nc_wslot) << 16 | 1u, &in.word);
    t_uw_quiet = 0;
    if (!got || !in.word) return;
    in.s0 = (etr_vkn_ncull_range){st->sb[2][0].addr, st->sb[2][0].size}; in.s1 = (etr_vkn_ncull_range){st->sb[2][1].addr, st->sb[2][1].size};
    etr_vkn_ncull_gs_fed(&in);
}
// [2.6 count 27.11] DM_VK_NATIVE_PREBIG_COUNT=1 (hle_etr_vkn_prebig.h, off by default): every draw of the pre-pass and of OPAQUE told after
// its pipeline is chosen; a sampled pre-pass draw of a program without its culling GS also gets the compute cull's inputs (its screen size)
static int g_pb;
static void pb_hook(dctx *c, int i, const gprog *g, const etr_vkn_ops_ctx *st, uint64_t ib, uint32_t isz, int count, uint64_t ind, const float vp[4], int ever,
                    const vkn_rp_info *pi, int wv, uint32_t stamp, int gsback, int prim) {
    DTLS;   // [5.15е]
    const int role = etr_vkn_prebig_role(i);
    if (!role) return;
    etr_vkn_prebig_draw d; memset(&d, 0, sizeof d);
    const vkn_pso_key *pk = etr_vkn_state_key(i);
    d.ctx = i; d.count = ind ? 0 : (uint32_t)count; d.indirect = ind != 0; d.kind = (uint8_t)(wv ? 1 : g->mod[4] ? 2 : 0); d.ib = ib;
    d.word = pk ? pk->word : 0; d.nrt = pk ? pk->nrt : 0; d.has_depth = pk && pk->depth_fmt; d.stamp = wv ? stamp : 0; d.w = pi->w; d.h = pi->h;
    if (ever & 1) memcpy(d.vp, vp, sizeof d.vp); else { d.vp[2] = (float)pi->w; d.vp[3] = (float)pi->h; }
    d.sampled = (uint8_t)(role == 1 && !ind && etr_vkn_prebig_sample(i));
    if (role == 2 && ind) d.rec = ind;   // (DM_VK_NATIVE_CULL: the shading draw reads the record the pre-pass draw's GS word names)
    else if (role == 1 && g->gs_mod && st && st->sb[2][0].addr) {
        uint32_t wd = 0; t_uw_quiet = 1;
        const int got = ubo_word(c, st, 2, (uint32_t)(3 + g->nc_wslot) << 16 | 1u, &wd);
        t_uw_quiet = 0;
        if (got && wd && (uint64_t)(wd & 16383u) * 20 + 20 <= st->sb[2][0].size) d.rec = st->sb[2][0].addr + (uint64_t)(wd & 16383u) * 20;
    }
    etr_vkn_ncull_in in; float rows[64 * 4];
    const int have = d.sampled && g->gs_mod && !gsback && !nc_fill(c, i, g, st, ib, isz, count, d.vp, pi, prim, &in, rows);
    etr_vkn_prebig_note(&d, have ? &in : NULL);
}
// [0.6 27.11] DM_VK_NATIVE_PROF=3, detailed recordings only (vkn_mprof_read_on): what this draw reads, for the "read by pass" lines - its
// indices (count x size), the vertex range of each stream (min .. max index of its indices x stride, cut to the bound range; an instanced
// stream: one element), the images of its texture bindings (bindless reads through the heap set are not seen here). Reads the game's index
// memory (as ring_copy does); at most 1 M indices scanned.
static void mp_read(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, int i, uint64_t ib, uint64_t esz, int count, uint64_t ind) {
    DTLS;   // [5.15е]
    uint64_t ibytes = 0, vbytes = 0;
    if (!ind && ib && count > 0) {
        ibytes = (uint64_t)count * esz;
        uint32_t lo = 0xffffffffu, hi = 0; const uint32_t n = count < (1 << 20) ? (uint32_t)count : (1u << 20);
        if (esz == 1) { const uint8_t *p = (const uint8_t *)(uintptr_t)ib; for (uint32_t k = 0; k < n; k++) { if (p[k] < lo) lo = p[k]; if (p[k] > hi) hi = p[k]; } }
        else if (esz == 2) { const uint16_t *p = (const uint16_t *)(uintptr_t)ib; for (uint32_t k = 0; k < n; k++) { if (p[k] < lo) lo = p[k]; if (p[k] > hi) hi = p[k]; } }
        else { const uint32_t *p = (const uint32_t *)(uintptr_t)ib; for (uint32_t k = 0; k < n; k++) { if (p[k] < lo) lo = p[k]; if (p[k] > hi) hi = p[k]; } }
        const vkn_pso_key *pk = etr_vkn_state_key(i);
        const vkn_pso_vtx *v = pk && pk->vtx ? vkn_pso_vtx_get(pk->vtx) : NULL;
        uint32_t used = 0;
        for (uint32_t a = 0; v && a < v->nattr && a < VKN_PSO_LOCS; a++) if (v->a[a].fmt && v->a[a].stream < v->nstream && v->a[a].stream < NVB) used |= 1u << v->a[a].stream;
        for (uint32_t s = 0; v && lo <= hi && s < NVB; s++) if (used >> s & 1) {
            uint64_t b = v->s[s].divisor ? v->s[s].stride : ((uint64_t)hi - lo + 1) * v->s[s].stride;
            if (c->vb[s].size && b > c->vb[s].size) b = c->vb[s].size;
            vbytes += b;
        }
        // [5.4б 30.11] the index reuse of the pre-pass / shading draws (distinct vertices, FIFO cache misses, the position stream's stride);
        // [fast55 30.11] only at DM_VK_NATIVE_VSLITE_REUSE=N (1 of N draws; default 0 = off): over every draw it cost 90-250 ms of each
        // detailed frame on the phone (the hitches every 2 s of the fast55 runs 02 / 04 / 05)
#define t_reuse_n (D->reuse_n)
        /* [5.15е] -> t_D */
        const int rev = etr_vkn_vslite_reuse_every ? etr_vkn_vslite_reuse_every() : 0;
        if (rev > 0 && (rev == 1 || ++t_reuse_n % (uint32_t)rev == 0) && etr_vkn_vslite_note_reuse && etr_vkn_vslite_mode && etr_vkn_vslite_mode()) {
            const uint32_t st0 = v && v->nattr && v->a[0].fmt && v->a[0].stream < VKN_PSO_STREAMS ? v->s[v->a[0].stream].stride : 0;
            etr_vkn_vslite_note_reuse(etr_vkn_ceil_pass(i), (const void *)(uintptr_t)ib, (uint32_t)esz, (uint32_t)count, st0, g && g->vsl);
        }
    }
    vkn_img *ims[64]; uint32_t ni = 0;
    for (uint32_t k = 0; g && st && k < g->nb && ni < 64; k++) {
        const xbind *b = &g->b[k];
        if (b->source != S_TEX_UBO && b->source != S_TEXTURE && b->source != S_IMG_UBO) continue;
        int ok = 1; const uint32_t t = tex_handle(c, st, k_ns[g->bst[k]], b, &ok);
        VkImageView vw = VK_NULL_HANDLE; VkImageUsageFlags u = 0; uint64_t gen = 0; vkn_img *im = NULL;
        if (ok && t && etr_vkn_tex_id_view && etr_vkn_tex_id_view(t & 0xfffff, &vw, &u, &gen, &im) && im) ims[ni++] = im;
    }
    vkn_mprof_read_note((uint32_t)i, ibytes, vbytes, ind != 0, ims, ni);
}
#undef t_reuse_n
// ---------------------------------------------------------------- [4.3 28.11] the reduction chains as compute (hle_etr_vkn_post.h)
// What hle_etr_vkn_post.c needs from a draw of a candidate program: its bindings in a set of another layout (the same bindings for the
// compute stage + the target), and the three vertices as the copying vertex stage hands them on (attribute 0 of the engine's stream).
static int g_post;   // DM_VK_NATIVE_POST in effect (read at install)
static int g_tl;     // [5.7 2.12] DM_VK_NATIVE_TAALITE in effect (read at install)
typedef struct { dctx *c; const gprog *g; const etr_vkn_ops_ctx *st; float vw, vh; int ctx; } post_u;
static int post_set(void *u, VkDescriptorSetLayout l, VkDescriptorSet *set, uint32_t *ndyn, uint32_t *dyn) {
    DTLS;   // [5.15е]
#define rs (D->post_rs)
    post_u *p = u; /* [5.15е] -> t_D */
    p->c->draw_ctx = p->ctx;   // (t_draw_ctx)
    if (resolve(p->c, p->g, p->st, p->vw, p->vh, &rs)) return -1;
    const VkDescriptorSet s = set_alloc(p->c, l); if (!s) return -1;
    set_write(s, p->g, &rs);
    uint32_t n = 0; for (uint32_t k = 0; k < rs.nd && n < ETR_POST_DYN; k++) if (rs.d[k].dynamic) dyn[n++] = rs.d[k].dyn;
    *ndyn = n; *set = s;
    return 0;
}
#undef rs
static int post_tri(dctx *c, const uint8_t *ctx, uint64_t ib, uint64_t isz, float out[3][4]) {
    if (!ib || (isz != 2 && isz != 4) || !etr_vkn_lk_known(LK(c), (const void *)(uintptr_t)ib, 3 * isz)) return 0;
    int32_t na, ns; memcpy(&na, ctx + 0x328, 4); memcpy(&ns, ctx + 0x378, 4);   // (the state word's neighbours, as hle_etr_vkn_state.c's raw_read)
    va_st a; memcpy(&a, ctx + 0x2e8, 4);
    if (na < 1 || ns < 1 || (int32_t)a.stream >= ns || a.stream >= NVB) return 0;
    vs_st s; memcpy(&s, ctx + 0x330 + 8 * a.stream, 8);
    const VkFormat f = vkn_pso_vk_vertex_format(a.fmt);
    const uint32_t nc = f == VK_FORMAT_R32G32B32A32_SFLOAT ? 4 : f == VK_FORMAT_R32G32B32_SFLOAT ? 3 : f == VK_FORMAT_R32G32_SFLOAT ? 2 : 0;
    const etr_vkn_range v = c->vb[a.stream];
    if (!nc || !s.stride || s.divisor || !v.addr) return 0;
    for (int k = 0; k < 3; k++) {
        uint32_t ix = 0; memcpy(&ix, (const void *)(uintptr_t)(ib + (uint64_t)k * isz), (size_t)isz);
        const uint64_t off = (uint64_t)ix * s.stride + a.offset;
        if (off + nc * 4 > v.size || !etr_vkn_lk_known(LK(c), (const void *)(uintptr_t)(v.addr + off), nc * 4)) return 0;
        out[k][0] = out[k][1] = out[k][2] = 0; out[k][3] = 1.0f;   // (a missing component: 0, w 1 - the vertex fetch rule)
        memcpy(out[k], (const void *)(uintptr_t)(v.addr + off), nc * 4);
    }
    return 1;
}
static void draw_body(dctx *c, etr_vkn_rec *r, int i, VkCommandBuffer cb, int prim, int itype, int count, uint64_t ib, uint64_t ind) {
    DTLS;   // [5.15е]
    const uint8_t *ctx = ctx_ptr(i);
    if (!ctx) { drop(DR_NOREC); return; }
    if (!ind && count <= 0) { drop(DR_COUNT); return; }
    if (etr_vkn_fsprog_armed(i)) etr_vkn_fsprog_draw(i, count, ind != 0);   // [5.20 V0b 2.12] DM_VK_NATIVE_FSPROG: the draws seen, its size class (one relaxed load)
    const int byte = itype == NVN_INDEX_TYPE_UNSIGNED_BYTE;
    if (byte ? ind != 0 : itype != NVN_INDEX_TYPE_UNSIGNED_SHORT && itype != NVN_INDEX_TYPE_UNSIGNED_INT) { drop(DR_ITYPE); return; }   // (indirect + bytes: the GPU's count)
    const uint64_t isz = itype == NVN_INDEX_TYPE_UNSIGNED_INT ? 4 : 2;
    // 1. the program
    const gprog *g = gprog_of(etr_vkn_state_program(i));
    if (!g) { drop(DR_NOPROG); return; }
    const int gs = gwait(g);
    if (gs != GP_READY) { drop(gs == GP_QUEUED ? DR_PENDING : DR_FAILED); return; }
    if (!zero_ready()) { drop(DR_SET); return; }
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_STATE);
    vkn_img *const sha = g_shc && i == ETR_SHC_CTX ? etr_vkn_shc_atlas(i, r) : NULL;   // [4.6 27.11] a draw of the shadow cache (its inputs by the full resolve)
    vkn_img *shims[NBG]; const resolved *shrs = NULL;
    // 2. buffers
    VkBuffer ibuf, abuf = VK_NULL_HANDLE; uint64_t ioff, aoff = 0;
    if (ind) etr_vkn_ncull_ind_read(ib, (uint32_t)isz, ind);   // [cull3 28.11] the record ledger: every indirect draw (what it reads)
    if (byte) { if (widen8(c, ib, count, prim, &ibuf, &ioff)) { drop(DR_INDEX); return; } }
    else if (ind && isz == 2 && etr_vkn_ncull_draw_ib(ib, ind, &ibuf, &ioff) == 1) {}   // [3.15б fix 27.11] the list of a record our cull writes: its own piece of s1
    else {   // [2.13] our pools, then virtual pools (their imported physical pages), then a copy of the indices (direct draws: the count is known)
        const uint64_t ibn = ind ? isz : (uint64_t)count * isz;
        const uint64_t want = ind ? (1u << 20) : ibn;   // (indirect: the GPU's count - a virtual piece must hold 1 MB from the start, else not risked)
        uint64_t ilen = 0; int rr = etr_vkn_lk_piece(LK(c), (const void *)(uintptr_t)ib, want, &ibuf, &ioff, &ilen);   // [3.14] cached
        if (rr >= 0 && (ilen < ibn || (ind && rr == ETR_RES_VIRT && ilen < want))) rr = ETR_RES_VSPLIT;
        if (rr >= 0 && ioff % isz) rr = -6;
        if (rr == ETR_RES_VIRT) KA(c, c_ib_virt, 1);
        if (rr < 0) {
            if (ind || ring_copy(c, ib, ibn, isz < 16 ? 16 : isz, &ibuf, &ioff)) { drop_buf(DR_INDEX, ib, ibn, rr); return; }
            KA(c, c_ib_copy, 1); KA(c, c_ib_copy_b, ibn);
        }
    }
    if (ind) etr_vkn_ncull_shade_probe(i, cb, etr_vkn_rec_serial(r), ind, isz == 2 ? ib : 0, ibuf, ioff);   // [cull6] the GPU copy of the record after the pass; [cull7] + the s1 window at the binding
    if (ind) {   // (GPU-written arguments are never copied)
        const int ra = etr_vkn_lk_resolve(LK(c), (const void *)(uintptr_t)ind, 20, &abuf, &aoff);
        if (ra < 0 || (aoff & 3)) { drop_buf(DR_INDIRECT, ind, 20, ra < 0 ? ra : -6); return; }
        if (ra == ETR_RES_VIRT) KA(c, c_ind_virt, 1);
    }
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_VBIB);
    // 3. the descriptors (no command recorded yet)
    const etr_vkn_ops_ctx *st0 = etr_vkn_ops_state(i);
    const etr_vkn_ops_ctx *st = st0 && st0->cb == cb && (st0->rid == c->rid || !etr_vkn_ops_rec_keyed()) ? st0 : NULL;   // (a table of an earlier recording is not this one's: nothing bound yet; [С4/1] by the serial too)
    if (vkn_mprof_read_on((uint32_t)i)) mp_read(c, g, st, i, ib, byte ? 1 : isz, count, ind);   // [0.6 27.11] PROF=3 detailed frames: what it reads
    float vp[4]; int32_t sc[4]; const int ever = etr_vkn_state_dyn_get(i, vp, sc);
    VkDescriptorSet set = VK_NULL_HANDLE; uint32_t ndyn = 0, dyn[NDYN];
    const uint64_t gen = st ? st->gen : 0;
    c->last_m = NULL; t_last_rs = NULL;
    // [5.15б 30.11] a draw that will likely go through the record (REC1=1, the pool's window, SET0FAST's memo, an own-loop pass, a merged
    // program, direct, no CEIL / MERGE): its full program set is not made unless it goes the old path after all (R1_SET below, counted)
    int set_def = 0;
    t_r1_defer = !sha && g_fast == 1 && g_set0 == 1 && (g_cost & ETR_COST_FAST) && (g_cost & ETR_COST_SETCACHE) && !ind && g->mrg.ok && !g->post && !g->tlv && etr_vkn_ceil_pass(i) >= 0 &&
                 rec1_on() && rec1_mode() == 1 && etr_vkn_rec1_win && etr_vkn_rec1_win() && !etr_vkn_merge_mode() && !etr_vkn_ceil_mask();
    if (!sha && g_fast && (g_cost & ETR_COST_FAST)) {   // [3.14] the set by content (memo), =2 checked against today's full resolve
        const int rf = draw_set_fast(c, g, st, i, vp[2], vp[3], &set, &ndyn, dyn);
        set_def = !rf && t_r1_defer && !set; t_r1_defer = 0;
        if (rf) { drop(DR_SET); return; }
    } else if (!sha && (g_cost & ETR_COST_FAST) && c->f_ok && c->f_g == g && c->f_gen == gen && c->f_ovg == c->ov_gen && c->f_w == vp[2] && c->f_h == vp[3] && c->f_set) {
        set = c->f_set; ndyn = c->f_ndyn; memcpy(dyn, c->f_dyn, sizeof *dyn * ndyn); KA(c, c_set_fast, 1);
    } else {
#define rs (D->body_rs)
        /* [5.15е] -> t_D */
        t_draw_ctx = i;   // [pic29]
        if (etr_vkn_stale_draw_key) etr_vkn_stale_draw_key(g->skey[4] ? g->skey[4] : g->skey[0]);   // [С4/1 fast30] the stale census names the draw
        if (sha) { memset(shims, 0, sizeof shims); t_shc_ims = shims; }
        const int rf = resolve(c, g, st, vp[2], vp[3], &rs);
        t_shc_ims = NULL;
        if (rf || !(set = set_for(c, g, &rs))) { c->f_ok = 0; drop(DR_SET); return; }
        if (sha) shrs = &rs;
        t_last_rs = &rs;   // [3.6б]
        if (g->pc_would) pc_verify(c, g, st, &rs);   // [3.7] =2
        for (uint32_t k = 0; k < rs.nd && ndyn < NDYN; k++) if (rs.d[k].dynamic) dyn[ndyn++] = rs.d[k].dyn;
        c->f_g = g; c->f_gen = gen; c->f_ovg = c->ov_gen; c->f_w = vp[2]; c->f_h = vp[3]; c->f_ok = 1; c->f_set = set; c->f_ndyn = ndyn; memcpy(c->f_dyn, dyn, sizeof *dyn * ndyn);
    }
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_SETS);
    if (g_shc && g->mod[4] && fs_storage(g)) shc_fs_writes(c, g, st);   // [4.6] the GPU-written ranges the shadow cache must not trust
    if (sha && shc_try(c, r, i, cb, ctx, g, st, shrs, shims, sha, prim, itype, count, ib, isz, ind, ibuf, ioff, set, ndyn, dyn, ever, vp, sc)) return;   // [4.6] held
    t_r1_defer = 0;
#define R1_SET() do { if (set_def) { set_def = 0; if (!(set = r1_full_set(c, i, g))) { drop(DR_SET); return; } } } while (0)   // [5.15б] the deferred full set, now
    if (g->post && g_post && !ind && etr_vkn_post_try) {   // [4.3 28.11] a one-draw full-target pass of the reduction chains: one dispatch, no pass
        R1_SET();
        etr_vkn_post_draw pd; post_u pu = {c, g, st, vp[2], vp[3], i};
        memset(&pd, 0, sizeof pd);
        pd.ctx = i; pd.rp = etr_vkn_rec_rp(r); pd.cb = cb; pd.prog = g; pd.tri_list = prim == NVN_DRAW_PRIMITIVE_TRIANGLES; pd.count = count;
        memcpy(pd.vp, vp, sizeof pd.vp); memcpy(pd.sc, sc, sizeof pd.sc); pd.ever = ever; memcpy(&pd.state_word, ctx + 0x128, 8);
        pd.tri_ok = pd.tri_list && count == 3 && !byte && post_tri(c, ctx, ib, isz, pd.tri);
        pd.set = post_set; pd.u = &pu;
        if (etr_vkn_post_try(&pd) == 1) return;   // (2 = verify: drawn as recorded, compared after the draw - the callers of this function)
    }
    if (g->tlv && g_tl == 2 && !ind && etr_vkn_taalite_try) {   // [5.7 2.12] DM_VK_NATIVE_TAALITE=2: ours as a dispatch into a scratch image, compared after the draw
        R1_SET();
        etr_vkn_post_draw pd; post_u pu = {c, g, st, vp[2], vp[3], i};
        memset(&pd, 0, sizeof pd);
        pd.ctx = i; pd.rp = etr_vkn_rec_rp(r); pd.cb = cb; pd.prog = g; pd.tri_list = prim == NVN_DRAW_PRIMITIVE_TRIANGLES; pd.count = count;
        memcpy(pd.vp, vp, sizeof pd.vp); memcpy(pd.sc, sc, sizeof pd.sc); pd.ever = ever; memcpy(&pd.state_word, ctx + 0x128, 8);
        pd.tri_ok = pd.tri_list && count == 3 && !byte && post_tri(c, ctx, ib, isz, pd.tri);
        pd.set = post_set; pd.u = &pu;
        etr_vkn_taalite_try(&pd);   // (the draw goes on as recorded; the callers of this function compare after it)
    }
    int l1 = 0;   // [4.4 29.11] DM_VK_NATIVE_LIGHT1 (hle_etr_vkn_light1.h): the light / the fog application taken as packets; anything else: a held light first
    if (etr_vkn_light1_mode()) {
        etr_vkn_l1_draw ld; memset(&ld, 0, sizeof ld);
        ld.fs_key = g->skey[4]; memcpy(&ld.word, ctx + 0x128, 8); ld.count = count; ld.indirect = ind != 0; ld.fs_storage = g->mod[4] && fs_storage(g);
        const vkn_rp_rec *lrp = etr_vkn_rec_rp(r);
        if (g_fast && c->last_m && c->last_m->g == g && c->last_m->ok) { for (int k = 0; k < g->nb; k++) { const vkn_img *im = c->last_m->ri[k].im; if (im && c->last_m->ri[k].tex && vkn_rp_is_target(lrp, im) == 1) ld.reads_colour = 1; } }
        else ld.reads_colour = -1;
        l1 = etr_vkn_light1_pre(i, r, cb, &ld);
    }
    // 4. the pass, the pipeline (and the dynamic state), the binds
    if (ind && etr_vkn_ncull_pending(i)) {   // [3.15б 27.11] the consumer of the records: the context's pending pre-pass packets are culled first
        etr_vkn_rec_outside_pass(r);         // (a pass end dispatches them through vkn_rpass's after-end hook)
        etr_vkn_ncull_flush(i, cb, ETR_NC_W_INDIRECT);
    }
    if (i == 12 && etr_vkn_rtdump_on && etr_vkn_rtdump_on()) etr_vkn_rtdump_snapshot(r, i);   // [ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT: the pictures (outside a pass), once a dumped frame
    if (vkn_rp_fbbreak()) {   // [ghost2 27.11] DM_VK_NATIVE_FBBREAK: a read of a target its pass already wrote ends the pass first
        if (g_fast && c->last_m && c->last_m->g == g && c->last_m->ok) fb_break(c, r, g, c->last_m, i); else atomic_fetch_add_explicit(&g_fb_nomemo, 1, RLX);
    }
    c->opening = g;   // (a lazy begin names the pass by this draw's fragment key: etr_vkn_draw_pass_key)
    // [4.2 27.11] what this draw can touch (the pass plan's render area is proven by it, vkn_rpass.h): its scissor (the scissor the
    // draw is emitted with: inside the target, so inside the area too); DM_VK_NATIVE_PLAN_VP=1 also cuts it by the viewport for triangle
    // topologies (a triangle is clipped to the viewport; points / lines / patches can reach past it), +1 texel - then the emitted scissor
    // may exceed the render area (no Vulkan rule forbids it; the mock's validator flags it): off by default; neither set = the whole target
    VkRect2D drect; const VkRect2D *dr = NULL;
    if (vkn_rp_plan() && ((ever & 2) || ((ever & 1) && etr_vkn_pass_plan_vp()))) {
        int64_t x0 = 0, y0 = 0, x1 = 1 << 16, y1 = 1 << 16; int have = 0;
        if (ever & 2) { x0 = sc[0]; y0 = sc[1]; x1 = (int64_t)sc[0] + (sc[2] > 0 ? sc[2] : 0); y1 = (int64_t)sc[1] + (sc[3] > 0 ? sc[3] : 0); have = 1; }
        if ((ever & 1) && etr_vkn_pass_plan_vp() && vp[2] > 0 && vp[3] > 0 && vp[2] < 65536.0f && vp[3] < 65536.0f && vp[0] > -65536.0f && vp[1] > -65536.0f && vp[0] < 65536.0f && vp[1] < 65536.0f &&
            prim >= NVN_DRAW_PRIMITIVE_TRIANGLES && prim != NVN_DRAW_PRIMITIVE_LINES_ADJACENCY && prim != NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY && prim != NVN_DRAW_PRIMITIVE_PATCHES) {
            const int64_t vx0 = (int64_t)__builtin_floorf(vp[0]) - 1, vy0 = (int64_t)__builtin_floorf(vp[1]) - 1;
            const int64_t vx1 = (int64_t)__builtin_ceilf(vp[0] + vp[2]) + 1, vy1 = (int64_t)__builtin_ceilf(vp[1] + vp[3]) + 1;
            if (!have) { x0 = vx0; y0 = vy0; x1 = vx1; y1 = vy1; have = 1; }
            else { if (vx0 > x0) x0 = vx0; if (vy0 > y0) y0 = vy0; if (vx1 < x1) x1 = vx1; if (vy1 < y1) y1 = vy1; }
        }
        if (have) {
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > 1 << 16) x1 = 1 << 16;
            if (y1 > 1 << 16) y1 = 1 << 16;
            if (x1 < x0) x1 = x0;
            if (y1 < y0) y1 = y0;
            drect.offset.x = (int32_t)x0; drect.offset.y = (int32_t)y0; drect.extent.width = (uint32_t)(x1 - x0); drect.extent.height = (uint32_t)(y1 - y0); dr = &drect;
        }
    }
    // [ghost2 27.11] the depth / stencil this draw writes (the state word at ctx+0x128, as hle_etr_vkn_state.c reads it; its pipeline is built
    // from it); [5.17 30.11] said to the pass layer BEFORE the draw opens / joins the pass (DM_VK_NATIVE_RODEPTH: a writer after an in-place
    // read of the depth ends the pass first; a pass whose draws all said "neither" keeps in-place depth reads without an end)
    // (RODEPTH on: a stencil test writes only when an op is not KEEP - NVN op 1, vkn_pso_vk_stencil_op - exact; =0: any stencil test, as before)
    const int vb3 = etr_vkn_visbuf_set(etr_vkn_rec_rp(r));   // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: a draw of a pre-pass set with the id target
    int dsw, dwz, dws; { uint64_t sw; memcpy(&sw, ctx + 0x128, 8); vkn_pso_nvn sn; vkn_pso_decode(sw, &sn);
               dwz = sn.depth_test && sn.depth_write; dws = sn.stencil_test && (!vkn_rp_rodepth() || sn.sfail != 1 || sn.szfail != 1 || sn.szpass != 1);   // [5.8] by aspect
               dsw = dwz || dws;
               // [5.3а 30.11] DM_VK_NATIVE_ONCHIP: the colour slots it writes (the store rule, vkn_rpass.h): none with every channel masked (the
               // pipeline's colour mask is built from this word: vkn_pso); else the fragment module's output locations (a slot without an output is
               // not written); 0 from the scan (none found / not scanned) and no fragment stage (Vulkan leaves such colour writes undefined) = every slot
               // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: in a set with the id target (slot 0) the draw says slot 0 (its writer writes it; the store stays)
               if (vkn_rp_wstore()) vkn_rp_draw_cw(etr_vkn_rec_rp(r), vb3 ? 1u : !(sn.write[0] | sn.write[1] | sn.write[2] | sn.write[3]) ? 0u : g->mod[4] && g->fs_outs ? g->fs_outs : 0xffu); }
    if (vkn_rp_draw_dsa(etr_vkn_rec_rp(r), dwz, dws) && etr_vkn_fx_key) etr_vkn_fx_key(g->skey[4] ? g->skey[4] : g->skey[0], i, vkn_rp_last_fx(etr_vkn_rec_rp(r)));   // [5.17]; [5.8] the aspects, the ending draw counted
    const int no_pass = etr_vkn_rec_inside_pass_rect(r, dr);
    c->opening = NULL;
    if (no_pass) { drop(DR_PASS); return; }
    if (vkn_rp_atlas_open(etr_vkn_rec_rp(r)) && (ever & 1) && vp[2] > 0 && vp[3] > 0 && prim >= NVN_DRAW_PRIMITIVE_TRIANGLES) {   // [4.1 29.11] the census: would the viewport cut this draw?
        const double sw = (ever & 2) ? (sc[2] > 0 ? sc[2] : 0) : 65536.0, sh = (ever & 2) ? (sc[3] > 0 ? sc[3] : 0) : 65536.0;
        vkn_rp_note_vp(etr_vkn_rec_rp(r), ((double)vp[2] + 2) * ((double)vp[3] + 2) * 4 <= sw * sh * 3);
    }
    const vkn_rp_info *pi = etr_vkn_rec_pass(r);
    if (!pi) { drop(DR_PASS); return; }
    if (dsw) vkn_rp_note_ds_write(etr_vkn_rec_rp(r), dwz, dws);   // [ghost2 27.11] the pass wrote its depth (dsw: above, before the pass); [5.8] by aspect
    if (g_fast && c->last_m && c->last_m->g == g && c->last_m->ok) fb_census(c, r, g, c->last_m, i);   // [3.14]
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_PASS);
    if (!(ever & 1) || !(vp[2] > 0) || vp[3] == 0) { etr_vkn_state_viewport(i, 0, 0, (float)pi->w, (float)pi->h); KA(c, c_vp_default, 1); }
    if (!(ever & 2)) { etr_vkn_state_scissor(i, 0, 0, (int)pi->w, (int)pi->h); KA(c, c_vp_default, 1); }   // never set in this context: the whole target
    else if (sc[2] < 0 || sc[3] < 0 || sc[0] < 0 || sc[1] < 0 || (uint32_t)sc[0] + (uint32_t)sc[2] > pi->w || (uint32_t)sc[1] + (uint32_t)sc[3] > pi->h) {   // (inside the render area)
        int32_t x = sc[0] < 0 ? 0 : sc[0], y = sc[1] < 0 ? 0 : sc[1];
        if ((uint32_t)x > pi->w) x = (int32_t)pi->w;
        if ((uint32_t)y > pi->h) y = (int32_t)pi->h;
        int32_t w = sc[2] < 0 ? 0 : sc[2], h = sc[3] < 0 ? 0 : sc[3];
        if ((uint32_t)(x + w) > pi->w) w = (int32_t)pi->w - x;
        if ((uint32_t)(y + h) > pi->h) h = (int32_t)pi->h - y;
        etr_vkn_state_scissor(i, x, y, w, h); KA(c, c_sc_clamped, 1);
    }
    if (g_dd_n) { const int dj = dd_slot(g); if (dj >= 0 && dd_take(dj)) draw_dump(c, r, i, g, st, pi, count, ib, ind, (int)isz); }   // [fast32] DM_VK_NATIVE_DRAWDUMP
    if (etr_vkn_rtdump_on && etr_vkn_rtdump_on() && etr_vkn_rtdump_draw_want(r)) rt_line(c, r, i, g, st, count, ind);   // [ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT
    if (g->mod[4] && g->fs_outs) { uint32_t fnrt; memcpy(&fnrt, ctx + 0x140, 4); etr_vkn_fsout_note(i, g->skey[4], g->fs_outs, fnrt); }   // [5.3 30.11] DM_VK_NATIVE_FSOUT
    if (etr_vkn_gbuf_on()) etr_vkn_gbuf_note(i, pi, g->mod[4] ? g->fs_outs : 0, ind != 0, ind ? 0 : (uint32_t)count);   // [5.3b 30.11] DM_VK_NATIVE_GBUF
    // "в" (package 2.6, plan 4.5): a counted pre-pass draw writes its bracket's flag through the variant pipeline (the header)
    const uint32_t si = g->heaps ? 2 : 0;
    etr_vkn_vis_writer w; VkPipelineLayout wpl = VK_NULL_HANDLE; int wv = 0;
    memset(&w, 0, sizeof w);
    etr_vkn_vis_draw_size(r, count, ind != 0);   // [3.5 26.11] DM_VK_NATIVE_VIS_WMIN
    if (etr_vkn_vis_writer_get(r, si + 1, &w)) {
        if (g->mod[4]) { KA(c, c_w_own, 1); etr_vkn_vis_writer_done(r, 0); }   // its own fragment stage (alpha test): unknown = visible
        else if (!(wpl = writer_layout((gprog *)g, w.dsl))) { KA(c, c_w_fail, 1); etr_vkn_vis_writer_done(r, 0); }
        else wv = 1;
    }
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_VIS);
    // [5.14 30.11] a draw of a checked pre-pass loop call (hle_etr_vkn_loop_pre.c, DM_VK_NATIVE_PREORDER): its class says whether its result
    // depends on its place (the loop draws a call by program only while every draw is one depth class without stencil / colour)
    if (etr_vkn_lpre_po_on && etr_vkn_lpre_po_on()) {
        uint64_t pw; memcpy(&pw, ctx + 0x128, 8); uint32_t pn; memcpy(&pn, ctx + 0x140, 4);
        etr_vkn_lpre_po_class(etr_vkn_sort_class(pw, pn, wv, g->mod[4] && fs_storage(g), 3));
    }
    etr_vkn_state_bind bnd = {.layout = g->pl, .pass = pi->rp, .subpass = 0, .pass_compat = 0, .restart = (uint8_t)(c->restart && is_strip(prim)),
                              .mod = g->mod, .vs_inputs = g->vs_inputs, .prog_id = (uint64_t)(uintptr_t)g};
    // [3.15 26.11] a program whose geometry stage left the pipelines: DM_VK_NATIVE_TRICULL=2 draws the recordings of every other frame with it
    // again (its own pipeline key: variant bit ETR_TC_VARIANT_GS), counted either way
    VkShaderModule gmod[5]; const int gsback = g->gs_mod && etr_vkn_tricull_use_gs(i, etr_vkn_rec_serial(r));
    if (gsback) { memcpy(gmod, g->mod, sizeof gmod); gmod[3] = g->gs_mod; bnd.mod = gmod; bnd.variant = ETR_TC_VARIANT_GS; }
    if (g->gs_mod || g->mod[3]) etr_vkn_tricull_note_draw(i, g->gs_mod && !gsback, ind ? 0 : (uint32_t)count, ind != 0);
    if (etr_vkn_vslite_note_draw && etr_vkn_vslite_mode && etr_vkn_vslite_mode()) etr_vkn_vslite_note_draw(etr_vkn_ceil_pass(i), g->vsl != 0, wv, ind ? 0 : (uint32_t)count, ind != 0);   // [5.4б]
    VkShaderModule wmod[5];
    if (wv) { memcpy(wmod, bnd.mod, sizeof wmod); wmod[4] = w.fs; bnd.layout = wpl; bnd.mod = wmod; bnd.variant = (uint8_t)((w.variant ? w.variant : 1) | (gsback ? ETR_TC_VARIANT_GS : 0)); }   // [3.5 26.11] 1 + the writer's kind
    if (vb3) {   // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: the key of the id set (hle_etr_vkn_state.c key_of); the writer writes the id
        bnd.variant |= ETR_VISBUF_VARIANT; etr_vkn_visbuf_note(ETR_VB_N_DRAWS, 1);
        // [5.20 V0b 2.12] =4: only a big draw's writer writes it (=5: none) - a small one keeps the plain writer, its key masks the slot
        if (wv && etr_vkn_visbuf_wants_id(count, ind != 0)) { const VkShaderModule im = etr_vkn_visbuf_writer(si + 1, w.variant ? w.variant - 1 : 0); if (im) wmod[4] = im; etr_vkn_visbuf_note(ETR_VB_N_WRITER, 1); }
        else if (wv) bnd.variant |= ETR_VISBUF_NOID;
        else etr_vkn_visbuf_note(g->mod[4] ? ETR_VB_N_OWNFS : ETR_VB_N_NOFS, 1);
    }
    // [5.1 29.11] DM_VK_NATIVE_CEIL (hle_etr_vkn_ceil.h): the ceiling bits of this draw's pipeline (cull both; the constant fragment module in place
    // of the program's own - not for a writer variant, whose fragment stage is the flag)
    VkShaderModule cmod[5];
    if (etr_vkn_ceil_mask()) {
        bnd.ceil = etr_vkn_ceil_key(i, g->skey[4], g->mod[4] != VK_NULL_HANDLE && !wv);
        if (bnd.ceil & VKN_PSO_CEIL_FS) {
            uint32_t nrt; memcpy(&nrt, ctx + 0x140, 4);
            const VkShaderModule stub = etr_vkn_ceil_fs(nrt > 8 ? 8 : nrt);
            if (stub) { memcpy(cmod, bnd.mod, sizeof cmod); cmod[4] = stub; bnd.mod = cmod; etr_vkn_ceil_note(ETR_CEIL_N_FS, 1); }
            else bnd.ceil = (uint8_t)(bnd.ceil & ~VKN_PSO_CEIL_FS);
        }
        if (bnd.ceil & VKN_PSO_CEIL_CULL) etr_vkn_ceil_note(ETR_CEIL_N_CULL, 1);
        etr_vkn_ceil_draw(i, bnd.ceil, g->skey[4]);   // [5.1b 30.11] the coverage (the pass of i: the engine context or a PARREC chunk)
    }
    // [3.8 26.11] an order-free draw (hle_etr_vkn_sort.h) with nothing for the visibility layer to record goes into the context's list,
    // with everything it binds by value - [3.7] its 32 bytes of push constants too (read now: a later update must not reach it), pushed by
    // etr_vkn_draw_emit with the layout the draw path would push them with (the writer's for a variant: the same range, layouts compatible).
    // [5.4 30.11] DM_VK_NATIVE_PRE2 (hle_etr_vkn_pre2.h): a "в" draw through the counter (VIS_FOLD=1, armed, no other visibility work) is
    // tagged with its surface's signature (the predictor learns from the GPU's verdicts at the slot's next begin); one hidden for a while,
    // of the EQUAL class with merged modules, is held and recorded later as part of a series. A draw that does not commute with the held
    // ones (not EQUAL, or other visibility work) has them recorded first. The GPU still decides per draw (the apply of 2.2): exact.
    uint32_t p2tag = 0, p2cw = 0; int p2 = 0;
    if (pre2_on()) {
        uint64_t sw2; memcpy(&sw2, ctx + 0x128, 8); uint32_t nrt2; memcpy(&nrt2, ctx + 0x140, 4);
        const int p2eq = etr_vkn_sort_class(sw2, nrt2, wv, g->mod[4] && fs_storage(g), 3) == ETR_SORT_C_EQUAL;
        const int fc = !wv && etr_vkn_vis_fold_mode(i) == 1 && etr_vkn_vis_fold_armed(i) && etr_vkn_vis_draw_cond(r, &p2cw);
        if (fc && !ind) {
            p2tag = etr_vkn_pre2_sig(g, ib, (uint32_t)count, (p2cw & 0x7fffffffu) - 1u);
            etr_vkn_pre2_note(i, ETR_PRE2_K_SEEN);
            if (!gsback && !etr_vkn_ceil_mask() && etr_vkn_pre2_want(p2tag)) {
                etr_vkn_pre2_note(i, ETR_PRE2_K_PRED);
                if (!p2eq) etr_vkn_pre2_note(i, ETR_PRE2_K_NOTEQ); else if (!g->mrg.ok) etr_vkn_pre2_note(i, ETR_PRE2_K_NOPROG); else p2 = 1;
            }
        }
        if (etr_vkn_pre2_held(i) && (!etr_vkn_pre2_held_class || etr_vkn_pre2_held_class(i) == ETR_SORT_C_EQUAL) && !(p2eq && (fc || etr_vkn_vis_draw_plain(r))))
            etr_vkn_pre2_flush(i, ETR_PRE2_W_KEEP);
    }
    // [5.4в 1.12] a held MIN / MAX list (the pre-pass, DM_VK_NATIVE_PRE2_MIN) stays only across a draw of its class with no other visibility
    // work (any path: they commute); anything else has it recorded first
    if (etr_vkn_pre2_held && etr_vkn_pre2_held_class && etr_vkn_pre2_held(i)) {
        const int hc = etr_vkn_pre2_held_class(i);
        if (hc == ETR_SORT_C_MIN || hc == ETR_SORT_C_MAX) {
            uint64_t sw3; memcpy(&sw3, ctx + 0x128, 8); uint32_t nrt3; memcpy(&nrt3, ctx + 0x140, 4);
            if (etr_vkn_sort_class(sw3, nrt3, wv, g->mod[4] && fs_storage(g), 3) != hc || !etr_vkn_vis_draw_plain(r)) etr_vkn_pre2_flush(i, ETR_PRE2_W_KEEP);
        }
    }
    if (p2) {
        R1_SET();
        bnd.dry = 1; const VkPipeline dp = etr_vkn_state_draw(ctx, i, cb, prim, &bnd); bnd.dry = 0;
        fp_note(dp, g);   // [5.20 V0 1.12]
        const vkn_pso_key *pk = dp ? etr_vkn_state_key(i) : NULL;
        int taken = 0;
        if (pk && etr_vkn_sort_class(pk->word, pk->nrt, 0, g->mod[4] && fs_storage(g), 3) == ETR_SORT_C_EQUAL) {
#define p2pkt (D->p2pkt)
#define p2mx (D->p2mx)
            /* [5.15е] -> t_D */
            etr_vkn_pkt *q = &p2pkt;
            memset(q, 0, offsetof(etr_vkn_pkt, dyn));
            q->pipe = dp; q->pl = g->pl; q->wpl = VK_NULL_HANDLE; q->set = set; q->si = si; q->ndyn = ndyn; memcpy(q->dyn, dyn, sizeof *dyn * ndyn);
            if (g->heaps) { q->hs[0] = vkn_heap_set(etr_vkn_tex_heap_any()); q->hs[1] = vkn_heap_set(etr_vkn_samp_heap_any()); }
            q->wset = VK_NULL_HANDLE; q->wdyn = 0;
            int32_t ns = *(const int32_t *)(ctx + C_NSTREAM); if (ns < 0) ns = 0; if (ns > NVB - 1) ns = NVB - 1;
            vb_fill(c, g, gsback, pk, q, ns);
            q->nullb = g_zero.buf; q->nullo = g_zero.off;
            q->ib = ibuf; q->ibo = ioff; q->itype = isz == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
            q->count = (uint32_t)count; q->indirect = 0; q->ab = VK_NULL_HANDLE; q->abo = 0;
            q->cls = ETR_SORT_C_EQUAL; q->kind = g->mod[4] ? ETR_SORT_K_OWNFS : ETR_SORT_K_PLAIN;
            etr_vkn_state_dyn_values(i, &q->dv);
            q->has_pc = g->pc_st != 0;
            if (q->has_pc) {
                if (g->pc_st & 1) pc_bytes(c, st, 0, q->pc + ETR_PC16_VS_OFF); else memset(q->pc + ETR_PC16_VS_OFF, 0, 16);
                if (g->pc_st & 16) pc_bytes(c, st, 1, q->pc + ETR_PC16_FS_OFF); else memset(q->pc + ETR_PC16_FS_OFF, 0, 16);
            }
            mx_fill(&p2mx, c, g, pk, &bnd, pi, set, 0, &w, si, q);
            p2mx.cw = p2cw; p2mx.fold = 1; p2mx.tag = p2tag;
            if (etr_vkn_merge_alone(q, &p2mx)) etr_vkn_pre2_note(i, ETR_PRE2_K_ALONE);
            else taken = etr_vkn_pre2_take(i, cb, q, &p2mx);
        } else etr_vkn_pre2_note(i, ETR_PRE2_K_NOTEQ);
        if (taken) {
            if (g->pc_st) { KA(c, c_pc_push, 1); KA(c, c_pc_draws, 1); }
            if (g->ring16) KA(c, c_pc_ring_draws, 1);
            cur_set(i, g, 0, count, 0);
            etr_vkn_vis_draw_cond_taken(r);   // (counted as a conditional draw; an open block of an earlier draw ends: the series comes after it)
            if (etr_vkn_fault_draw) etr_vkn_fault_draw(i, c->rid, g->skey[4] ? g->skey[4] : g->skey[0], 0, (uint32_t)count);
            if (g->gs_mod && !gsback) nc_note(c, r, i, cb, g, st, ib, byte ? 1u : (uint32_t)isz, count, vp, pi, prim);
            else if (g->mod[3] || gsback) nc_gs(c, g, st);
            if (g_pb) pb_hook(c, i, g, st, ib, byte ? 1u : (uint32_t)isz, count, 0, vp, ever, pi, 0, 0, gsback, prim);
            vkn_mprof_mark((uint32_t)i, VKN_MP_D_CMD);
            etr_vkn_vis_draw_end(r);
            KA(c, c_draw, 1);
            return;
        }
    }
    const int sm = etr_vkn_sort_mode(), scen = etr_vkn_sort_census_on();
    // [3.6б 27.11] a draw of a merged program (hle_etr_vkn_merge.h) goes the same way into the merge's run - KEEP-class draws too, in
    // arrival order (the sort's held packets go first: they came before it)
    const int mmode = etr_vkn_merge_mode(), lone = mmode == 1 && g->mrg.ok && lone_skip(c, &g->mrg), mm = !ind && !gsback && g->mrg.ok && mmode && !lone;
    // [5.15 30.11] DM_VK_NATIVE_REC1 (hle_etr_vkn_rec1.h): a draw of an own-loop pass (the pre-pass, OPAQUE: their contexts and PARREC chunks)
    // goes through its merged pipeline with its record, recorded at once (rec1_draw); the old path for what it cannot take (counted)
    const int r1p = etr_vkn_ceil_pass(i) >= 0 && rec1_on();
    int r1c = 0;
    if (r1p) {
        const int o = ind ? ETR_R1_O_IND : gsback ? ETR_R1_O_GS : !g->mrg.ok ? ETR_R1_O_PROG : l1 ? ETR_R1_O_L1 : mmode ? ETR_R1_O_MERGE : etr_vkn_ceil_mask() ? ETR_R1_O_CEIL : -1;
        if (o >= 0) etr_vkn_rec1_note_old(i, o); else r1c = 1;
    }
    const int plain = (sm || mm || l1 || r1c) && etr_vkn_vis_draw_plain(r);   // [4.4] l1
    uint32_t cw = 0;   // [3.6б-2] a draw whose only visibility work is a "в" condition: the merge carries the condition in the record
    // [2.2 27.11] with the visibility counter armed (1, not verify) a run's commands carry the condition (instanceCount): the program needs no condition word
    const int fold1 = !plain && (mm || r1c) && etr_vkn_vis_fold_mode(i) == 1 && etr_vkn_vis_fold_armed(i);
    const int cplain = !plain && (mm || r1c) && (g->mrg.cond_word >= 0 || fold1) && etr_vkn_vis_draw_cond(r, &cw);
    // [5.15в 30.11] a "в" draw the counter would carry, in a recording that is not armed: it asks (the take is refused - "no record, not
    // armed" - and that arms the context's next recording, as the old path's fold_rec does). Without it a context whose "в" draws all go
    // through the record (5.15) was never armed again after a quiet stretch (fast56: "from a counter record 0.0", the hidden drawn by the
    // merged VS's condition - vertex work - instead of instanceCount 0); fast55 was re-armed only by old-path draws whose merged pipeline
    // was still being built. DM_VK_NATIVE_REC1_ASK=1 (default), 0 = as before.
    if (cplain && !fold1 && r1_ask() && etr_vkn_vis_fold_mode(i) == 1) { VkBuffer ab; VkDeviceSize ao; uint32_t *aw, af; (void)etr_vkn_vis_fold_take(i, 1, &ab, &ao, &aw, &af); }
    // [5.15] a draw with other visibility work (a query bracket, a conditional block): recorded at once too - rec1_draw makes its visibility
    // entry (etr_vkn_vis_draw_begin) right before its command, as the old path does (nothing is held: the order is the old path's)
    const int r1q = r1c && !plain && !cplain;
    if (mmode && !(mm && (plain || cplain))) {   // [3.6б-2] the census: why this draw is never offered to a run
        int cs = -1;
        etr_vkn_merge_note_skip(i, !g->mrg.ok ? ETR_MRG_K_PROG : lone ? ETR_MRG_K_LONE : ind ? ETR_MRG_K_IND : gsback ? ETR_MRG_K_GS : etr_vkn_vis_ctx_cond && etr_vkn_vis_ctx_cond(i, &cs) == 2 ? ETR_MRG_K_COND : ETR_MRG_K_VIS);
    }
    if (plain || cplain || r1q) {   // [5.15] r1q
        bnd.dry = 1; const VkPipeline dp = etr_vkn_state_draw(ctx, i, cb, prim, &bnd); bnd.dry = 0;
        fp_note(dp, g);   // [5.20 V0 1.12]
        const vkn_pso_key *pk = dp ? etr_vkn_state_key(i) : NULL;
        const int scls = sm && pk && !cplain && !r1q ? etr_vkn_sort_class(pk->word, pk->nrt, wv, g->mod[4] && fs_storage(g), sm) : ETR_SORT_C_KEEP;
        if (r1c && !pk) etr_vkn_rec1_note_old(i, ETR_R1_O_NOPKT);   // [5.15]
        if (pk && (scls != ETR_SORT_C_KEEP || mm || l1 || r1c)) {   // [4.4] l1; [5.15] r1c
#define pkt (D->body_pkt)
            /* [5.15е] -> t_D */
            etr_vkn_pkt *q = &pkt;
            memset(q, 0, offsetof(etr_vkn_pkt, dyn));
            q->pipe = dp; q->pl = g->pl; q->wpl = wv ? wpl : VK_NULL_HANDLE; q->set = set; q->si = si; q->ndyn = ndyn; memcpy(q->dyn, dyn, sizeof *dyn * ndyn);
            if (g->heaps) { q->hs[0] = vkn_heap_set(etr_vkn_tex_heap_any()); q->hs[1] = vkn_heap_set(etr_vkn_samp_heap_any()); }
            q->wset = wv ? w.set : VK_NULL_HANDLE; q->wdyn = wv ? w.dyn : 0;
            int32_t ns = *(const int32_t *)(ctx + C_NSTREAM); if (ns < 0) ns = 0; if (ns > NVB - 1) ns = NVB - 1;
            vb_fill(c, g, gsback, pk, q, ns);   // [1.4 27.11]
            q->nullb = g_zero.buf; q->nullo = g_zero.off;
            q->ib = ibuf; q->ibo = ioff; q->itype = isz == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
            q->count = ind ? 0 : (uint32_t)count; q->indirect = ind != 0; q->ab = abuf; q->abo = aoff;
            q->cls = (uint8_t)scls; q->kind = wv ? ETR_SORT_K_WRITER : g->mod[4] ? ETR_SORT_K_OWNFS : ETR_SORT_K_PLAIN;
            etr_vkn_state_dyn_values(i, &q->dv);
            q->has_pc = g->pc_st != 0 || (wv && w.pc);   // [5.13 30.11] (a writer's stamp is pushed)
            if (q->has_pc) {
                if (g->pc_st & 1) pc_bytes(c, st, 0, q->pc + ETR_PC16_VS_OFF); else memset(q->pc + ETR_PC16_VS_OFF, 0, 16);
                if (g->pc_st & 16) pc_bytes(c, st, 1, q->pc + ETR_PC16_FS_OFF); else memset(q->pc + ETR_PC16_FS_OFF, 0, 16);
                if (wv && w.pc) memcpy(q->pc + ETR_PC16_FS_OFF, &w.stamp, 4);
            }
            int taken = 0, r1done = 0;
            if (r1c) {   // [5.15 30.11] recorded at once (what the sort holds came before it: first); =2 checks it, the old path draws
                // [5.4в 1.12] DM_VK_NATIVE_PRE2_MIN: a MIN / MAX draw with no visibility work beyond a writer is held in the PRE2 list and recorded
                // later grouped into series (hle_etr_vkn_pre2.h); its full program set stays unmade (=2 makes it: drawn one by one)
                int mcls = plain && pre2min_on() ? etr_vkn_sort_class(pk->word, pk->nrt, wv, g->mod[4] && fs_storage(g), 3) : ETR_SORT_C_KEEP;
                if (mcls != ETR_SORT_C_MIN && mcls != ETR_SORT_C_MAX) { mcls = ETR_SORT_C_KEEP; if (etr_vkn_sort_held(i) || etr_vkn_merge_held(i)) etr_vkn_sort_flush(i); }   // [5.16] (nothing held: the open series stays open)
#define r1x (D->r1x)
                /* [5.15е] -> t_D */
                t_mx_r1 = 1; mx_fill(&r1x, c, g, pk, &bnd, pi, set, wv, &w, si, q); t_mx_r1 = 0;
                r1x.cw = cw; r1x.fold = (uint8_t)(cplain && fold1); r1x.tag = cplain && fold1 ? p2tag : 0;
                // [5.20 V1 2.12] DM_VK_NATIVE_VISBUF=1: a draw of a resolve program in an OPAQUE chunk under a plain "в" condition goes into the
                // frame's table instead (hle_etr_vkn_vbr.h) - nothing recorded for it; =2: counted and recorded as before
                if (g->vbr && cplain && !ind && !byte && mcls == ETR_SORT_C_KEEP && etr_vkn_vbr_take &&
                    etr_vkn_vbr_take(i, g->vbr, q, &r1x, pk->vtx, pi, ib, (uint32_t)isz, (uint32_t)count, cw) && etr_vkn_vbr_mode() == 1) {
                    cur_set(i, g, 0, count, 0);
                    etr_vkn_vis_draw_cond_taken(r);
                    vkn_mprof_mark((uint32_t)i, VKN_MP_D_CMD);
                    etr_vkn_vis_draw_end(r);
                    KA(c, c_draw, 1);
                    return;
                }
                int t1 = 0;
                if (mcls != ETR_SORT_C_KEEP) {
                    etr_vkn_pre2_note_min(i, ETR_PRE2_K_SEEN);
                    if (etr_vkn_merge_alone(q, &r1x)) etr_vkn_pre2_note_min(i, ETR_PRE2_K_ALONE);
                    else {
                        if (etr_vkn_pre2_min_mode() == 2 && set_def) { R1_SET(); q->set = set; }
                        if (etr_vkn_pre2_take_min(i, cb, q, &r1x, mcls)) t1 = 3;
                    }
                }
                if (!t1) {
                    if (mcls != ETR_SORT_C_KEEP && (etr_vkn_sort_held(i) || etr_vkn_merge_held(i))) etr_vkn_sort_flush(i);
                    t1 = rec1_draw(c, i, cb, r, g, q, &r1x, cplain, r1q);
                }
                if (t1 == 2) return;
                if (t1 == 3) taken = 1;   // [5.4в] (held: its visibility entry below, as a draw the sort holds)
                else if (t1) { taken = r1done = 1; t_r1_took = 1; }
            }
            if (!taken && set_def) { R1_SET(); q->set = set; }   // [5.15б] (the old path's ways below hold the full set)
            if (taken) {}
            else if (l1) { etr_vkn_sort_flush(i); taken = etr_vkn_light1_take(i, r, cb, q, pk, &bnd, pi); }   // [4.4] (what the sort / the merge hold came before it: first)
            else if (scls != ETR_SORT_C_KEEP) {   // [3.6б-2] with its merge facts: the sorted replay hands it to the merge's runs
#define smx (D->smx)
                /* [5.15е] -> t_D */
                if (mm && etr_vkn_sort_take_mx) { mx_fill(&smx, c, g, pk, &bnd, pi, set, wv, &w, si, q); taken = etr_vkn_sort_take_mx(i, cb, q, &smx); }
                else { taken = etr_vkn_sort_take(i, cb, q); if (taken && mm) etr_vkn_merge_note_skip(i, ETR_MRG_K_SORT); }
            }
            else if (mm) {
                etr_vkn_sort_flush_held(i);
#define mx (D->mx)
                /* [5.15е] -> t_D */
                mx_fill(&mx, c, g, pk, &bnd, pi, set, wv, &w, si, q);
                mx.cw = cw; mx.fold = (uint8_t)(cplain && fold1);   // [2.2 27.11]
                mx.tag = cplain && fold1 ? p2tag : 0;   // [5.4 30.11] (the merge's run tags its records too)
                taken = etr_vkn_merge_take(i, cb, q, &mx);
            }
            if (taken) {
                if (q->has_pc) { if (!r1done) KA(c, c_pc_push, 1); KA(c, c_pc_draws, 1); }   // [5.15] (a record draw pushes nothing)
                if (g->ring16) KA(c, c_pc_ring_draws, 1);
                if (wv) { etr_vkn_vis_writer_done(r, 1); KA(c, c_w_var, 1); }
                cur_set(i, g, wv, count, ind);
                if (r1done) {}   // [5.15] (rec1_draw made the entry before its command)
                else if (cplain) etr_vkn_vis_draw_cond_taken(r);   // [3.6б-2] (an open block of an earlier draw ends now: the run comes after it)
                else if (etr_vkn_vis_draw_begin(r)) atomic_fetch_add_explicit(&c_drop[DR_VIS], 1, RLX);   // (plain: never skips, nothing recorded)
                if (ind) KA(c, c_draw_ind, 1);
                if (etr_vkn_fault_draw) etr_vkn_fault_draw(i, c->rid, g->skey[4] ? g->skey[4] : g->skey[0], ind != 0, (uint32_t)count);
                if (g->gs_mod && !gsback && !ind) nc_note(c, r, i, cb, g, st, ib, byte ? 1u : (uint32_t)isz, count, vp, pi, prim);   // [3.15б]
                else if ((g->mod[3] || gsback) && !ind) nc_gs(c, g, st);   // [cull3 28.11]
                if (g_pb) pb_hook(c, i, g, st, ib, byte ? 1u : (uint32_t)isz, count, ind, vp, ever, pi, wv, w.stamp, gsback, prim);   // [2.6 count]
                vkn_mprof_mark((uint32_t)i, VKN_MP_D_CMD);
                etr_vkn_vis_draw_end(r);
                if (scen) etr_vkn_sort_note(i, cb, q, !r1done);
                KA(c, c_draw, 1);
                return;
            }
        }
    }
    if (c->rn_n) rn_close(c, i, ETR_RN_W_OLD);   // [5.16 30.11] the open series of the record draws came before this one
    R1_SET();   // [5.15б]
#undef R1_SET
    if (l1) etr_vkn_light1_flush(i);   // [4.4] a held light before a fog draw recorded here (pre checked that it can join the light's pass)
    etr_vkn_sort_flush(i);   // [3.8 26.11] the held draws keep their place before this one
    // [5.11 30.11] DM_VK_NATIVE_CEIL 0x400 (diagnostics, with the pass's zero bit): once a zero draw of this VkRenderPass bound everything in this
    // recording, the next ones bind nothing (what stays bound is compatible: the same render pass; nothing is read by instanceCount 0)
    const int bare = etr_vkn_ceil_bare(i) && c->z_cb == cb && c->z_rp == pi->rp;
    VkPipeline bound_pipe = VK_NULL_HANDLE;
    uint8_t pcd[ETR_PC16_BYTES];   // ([3.8 26.11] kept for the pass census)
    int32_t ns = *(const int32_t *)(ctx + C_NSTREAM); if (ns < 0) ns = 0; if (ns > NVB - 1) ns = NVB - 1;
    vbplan vpl; memset(&vpl, 0, sizeof vpl);
    const int it = isz == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    uint64_t ibind = ioff; uint32_t fidx = 0;   // [5.12 30.11] DM_VK_NATIVE_IB1: the offset bound, the draw's firstIndex
    if (bare) {
        etr_vkn_ceil_note(ETR_CEIL_N_BARE, 1);
        if (wv) { etr_vkn_vis_writer_done(r, 1); KA(c, c_w_var, 1); }
    } else {
    if (!(bound_pipe = etr_vkn_state_draw(ctx, i, cb, prim, &bnd))) {
        if (!wv) { drop(DR_PIPE); return; }
        wv = 0; KA(c, c_w_fail, 1); etr_vkn_vis_writer_done(r, 0);   // the variant cannot be built: the draw's own pipeline
        bnd.layout = g->pl; bnd.mod = g->mod; bnd.variant = vb3 ? ETR_VISBUF_VARIANT : 0;   // [5.20 V0] (the id set's key stays: the pass has the slot)
        if (!(bound_pipe = etr_vkn_state_draw(ctx, i, cb, prim, &bnd))) { drop(DR_PIPE); return; }
    }
    fp_note(bound_pipe, g);   // [5.20 V0 1.12]
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_STATE);
    if (g->heaps && (!c->heaps || !(g_cost & ETR_COST_HEAP))) {
        vkn_heap *th = etr_vkn_tex_heap_any(), *sh = etr_vkn_samp_heap_any();
        const VkDescriptorSet hs[2] = {vkn_heap_set(th), vkn_heap_set(sh)};
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pl, 0, 2, hs, 0, NULL); c->heaps = 1; c->wb_ok = 0;   // [5.13]
        KA(c, c_heap_bind, 1);
    }
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_HEAP);
    if (!g->heaps) c->heaps = 0;   // (a one-set layout's set 0 disturbs the heaps)
    // [5.11 30.11] DM_VK_NATIVE_CEIL 0x200 (diagnostics): the same set and layout bound already - its new dynamic offsets are left out
    const int kset = c->set == set && c->set_pl == g->pl && c->ndyn == ndyn && (g_cost & ETR_COST_SET) && etr_vkn_ceil_keepset(i);
    if (kset && memcmp(c->dyn, dyn, sizeof *dyn * ndyn)) etr_vkn_ceil_note(ETR_CEIL_N_KEEPSET, 1);
    else if (!(g_cost & ETR_COST_SET) || c->set != set || c->set_pl != g->pl || c->ndyn != ndyn || memcmp(c->dyn, dyn, sizeof *dyn * ndyn)) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pl, si, 1, &set, ndyn, dyn);
        if (c->set_pl != g->pl) c->wb_ok = 0;   // [5.13] (another layout at si disturbs si + 1)
        c->set = set; c->set_pl = g->pl; c->ndyn = ndyn; memcpy(c->dyn, dyn, sizeof *dyn * ndyn);
        KA(c, c_set_bind, 1);
    }
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_SETS);
    if (wv) {   // the writer's set after the program's (sets 0..si bound with g->pl stay valid: pl_w has the same layouts up to si)
        wb_bind(c, cb, wpl, si, w.set, w.dyn);   // [5.13 30.11] (kept bound across brackets at DM_VK_NATIVE_VIS_WPC=1)
        etr_vkn_vis_writer_done(r, 1); KA(c, c_w_var, 1);
        vkn_mprof_mark((uint32_t)i, VKN_MP_D_VIS);
    }
    // [3.7] the 16 bytes: one push of both stages' blocks every draw (after the pipeline: a compute push between draws cannot leave stale values)
    const int wpc = wv && w.pc;   // [5.13 30.11] the writer's stamp at byte ETR_PC16_FS_OFF (a writer program has no fragment stage: the half is free)
    if (g->pc_st || wpc) {
        if (g->pc_st & 1) pc_bytes(c, st, 0, pcd + ETR_PC16_VS_OFF); else memset(pcd + ETR_PC16_VS_OFF, 0, 16);
        if (g->pc_st & 16) pc_bytes(c, st, 1, pcd + ETR_PC16_FS_OFF); else memset(pcd + ETR_PC16_FS_OFF, 0, 16);
        if (wpc) { memcpy(pcd + ETR_PC16_FS_OFF, &w.stamp, 4); KA(c, c_w_pc, 1); }
        vkCmdPushConstants(cb, bnd.layout, k_pc_range.stageFlags, 0, ETR_PC16_BYTES, pcd);
        KA(c, c_pc_push, 1); if (g->pc_st) KA(c, c_pc_draws, 1);
    }
    if (g->ring16) KA(c, c_pc_ring_draws, 1);
    // vertex streams: every stream of the engine's layout (the pipeline's bindings 0..n-1), binding 15 = zeros
    // [1.4 27.11] the streams the pipeline declares, one binding per buffer, the mesh's place as vertexOffset (hle_etr_vkn_vb1.h)
    const int vm = etr_vkn_vb1_mode();
    uint32_t vdecl = (1u << NVB) - 1, vfold = 0; uint16_t vst[NVB]; memset(vst, 0, sizeof vst);
    if (vm) {
        vb_lay(c, etr_vkn_state_key(i), &vdecl, &vfold, vst);
        if ((vfold & vdecl & ((1u << ns) - 1)) && (ind || g->vb_vid || (gsback && g->vb_out))) { if (ind) KA(c, c_vb1_ind, 1); else KA(c, c_vb1_vid, 1); vfold = 0; }
    }
    VkBuffer dvb[NVB]; uint64_t dvo[NVB];
    for (int s = 0; s < ns; s++) {
        if (vm == 1 && !(vdecl >> s & 1)) { dvb[s] = VK_NULL_HANDLE; dvo[s] = 0; }
        else vb_get(c, &c->vb[s], &dvb[s], &dvo[s]);   // [3.8 26.11] (the resolution moved into vb_get)
    }
    vb_make(c, vm, (uint32_t)ns, dvb, dvo, vdecl, vfold, vst, 0, 0, 0, 1, &vpl); vb_apply(c, cb, (uint32_t)ns, dvb, dvo, &vpl);
    if (!c->null_vb || !(g_cost & ETR_COST_VB)) { const VkDeviceSize zo = g_zero.off; vkCmdBindVertexBuffers(cb, VKN_PSO_NULL_BINDING, 1, &g_zero.buf, &zo); c->null_vb = 1; }
    ib1_plan(c, ibuf, ioff, isz, it, !ind, &ibind, &fidx);   // [5.12 30.11]
    if (!(g_cost & ETR_COST_IB) || c->ibb != ibuf || c->ibo != ibind || c->ibt != it) {
        vkCmdBindIndexBuffer(cb, ibuf, ibind, (VkIndexType)it); c->ibb = ibuf; c->ibo = ibind; c->ibt = it;
        KA(c, c_ib_bind, 1);
    }
    if (etr_vkn_ceil_bare(i)) { c->z_cb = cb; c->z_rp = pi->rp; }   // [5.11] (everything is bound for this pass now)
    }   // (bare)
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_VBIB);
    // 5. visibility, the draw
    cur_set(i, g, wv, count, ind);   // [3.5b 26.11]
    // [2.2 27.11] a "в" condition through the counter: drawn indirectly from its record (1: no conditional block; 2 verify: the block stays)
    uint32_t fcw = 0; VkBuffer frb = VK_NULL_HANDLE; VkDeviceSize fro = 0;
    const int fm = etr_vkn_vis_draw_fold(r, &fcw), folded = fm && !fold_rec(i, fcw, ind != 0, count, fidx, vpl.v, abuf, aoff, &frb, &fro, ind ? 0 : p2tag);
    if (folded && fm == 1) etr_vkn_vis_draw_fold_taken(r);
    else if (etr_vkn_vis_draw_begin(r)) { atomic_fetch_add_explicit(&c_drop[DR_VIS], 1, RLX); return; }
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_VIS);
    if (etr_vkn_ceil_zero(i) && ceil_zero(c, cb, 1, ind ? 0 : (uint32_t)count)) { if (folded) KA(c, c_draw_fold, 1); if (ind) KA(c, c_draw_ind, 1); }   // [5.1] DM_VK_NATIVE_CEIL
    else if (folded) { vkCmdDrawIndexedIndirect(cb, frb, fro, 1, 20); KA(c, c_draw_fold, 1); if (ind) KA(c, c_draw_ind, 1); }   // [2.2 27.11]
    else if (ind) { vkCmdDrawIndexedIndirect(cb, abuf, aoff, 1, 20); KA(c, c_draw_ind, 1); }
    else vkCmdDrawIndexed(cb, (uint32_t)count, 1, fidx, vpl.v, 0);   // [1.4 27.11] vertexOffset: 0 unless folded; [5.12] firstIndex: 0 unless IB1
    if (etr_vkn_fault_draw) etr_vkn_fault_draw(i, c->rid, g->skey[4] ? g->skey[4] : g->skey[0], ind != 0, (uint32_t)count);   // [С4/1 fast28] the crumbs of a fault report
    if (g->gs_mod && !gsback && !ind) nc_note(c, r, i, cb, g, st, ib, byte ? 1u : (uint32_t)isz, count, vp, pi, prim);   // [3.15б 27.11] what the dropped culling stage would append
    else if ((g->mod[3] || gsback) && !ind) nc_gs(c, g, st);   // [cull3 28.11] the GS in the pipeline writes its record: the ledger is told
    if (g_pb) pb_hook(c, i, g, st, ib, byte ? 1u : (uint32_t)isz, count, ind, vp, ever, pi, wv, w.stamp, gsback, prim);   // [2.6 count 27.11]
    vkn_mprof_mark((uint32_t)i, VKN_MP_D_CMD);
    etr_vkn_vis_draw_end(r);
    if (scen && !bare) {   // [3.6 26.11] the pass census: what this draw bound (the bound-state cache holds it now)
#define pn (D->pn)
        /* [5.15е] -> t_D */
        etr_vkn_pkt *q = &pn; memset(q, 0, offsetof(etr_vkn_pkt, dyn));
        const vkn_pso_key *pk = etr_vkn_state_key(i);
        q->pipe = bound_pipe; q->pl = g->pl; q->wpl = wv ? wpl : VK_NULL_HANDLE; q->set = set; q->si = si; q->ndyn = ndyn; memcpy(q->dyn, dyn, sizeof *dyn * ndyn);
        q->wset = wv ? w.set : VK_NULL_HANDLE; q->wdyn = wv ? w.dyn : 0;
        q->nvb = (uint32_t)ns; memcpy(q->vb, c->vbb, sizeof *q->vb * (size_t)ns); memcpy(q->vbo, c->vbo, sizeof *q->vbo * (size_t)ns);
        q->vb1 = 0; q->vvid = 0; q->vdecl = q->vfold = 0; memset(q->vst, 0, sizeof q->vst);   // [1.4] (what is bound now)
        q->ib = ibuf; q->ibo = ioff; q->itype = (uint32_t)it; q->count = ind ? 0 : (uint32_t)count; q->indirect = ind != 0;
        q->kind = wv ? ETR_SORT_K_WRITER : g->mod[4] ? ETR_SORT_K_OWNFS : ETR_SORT_K_PLAIN;
        q->cls = pk ? (uint8_t)etr_vkn_sort_class(pk->word, pk->nrt, wv, g->mod[4] && fs_storage(g), 1) : 0;   // (mode 1: the exact class, whatever SORT is)
        etr_vkn_state_dyn_values(i, &q->dv);
        q->has_pc = g->pc_st != 0; if (q->has_pc) memcpy(q->pc, pcd, sizeof q->pc);
        etr_vkn_sort_note(i, cb, q, 0);
    }
    KA(c, c_draw, 1); 
}
#undef pn
#undef mx
#undef smx
#undef r1x
#undef pkt
#undef p2pkt
#undef p2mx
#undef rs
static void draw(NVNcommandBuffer *nc, int prim, int itype, int count, uint64_t ib, uint64_t ind) {
    etr_vkn_rec *r; int i; VkCommandBuffer cb;
    dctx *c = dc_of(nc, &r, &i, &cb);
    if (!c) {   // a command buffer of no context: today's HLE function
        atomic_fetch_add_explicit(&c_old_calls, 1, RLX);
        if (ind) { fn_drawi o = (fn_drawi)etr_vkn_old("nvnCommandBufferDrawElementsIndirect"); if (o) o(nc, (NVNdrawPrimitive)prim, (NVNindexType)itype, ib, ind); }
        else { fn_draw o = (fn_draw)etr_vkn_old("nvnCommandBufferDrawElements"); if (o) o(nc, (NVNdrawPrimitive)prim, (NVNindexType)itype, count, ib); }
        return;
    }
    vkn_mprof_draw_begin((uint32_t)i);   // [хвосты 26.11] package 2.8's draw parts (1 of 64 at DM_VK_NATIVE_PROF=3; a decrement otherwise)
    const uint64_t t0 = r1_t0(c, i);   // [5.15 30.11]
    draw_body(c, r, i, cb, prim, itype, count, ib, ind);
    r1_t1(i, t0);
    if (g_post == 2 && etr_vkn_post_after) etr_vkn_post_after(i, etr_vkn_rec_rp(r), cb);   // [4.3 28.11] =2: the pass against the dispatch's scratch image
    if (g_tl == 2 && etr_vkn_taalite_after) etr_vkn_taalite_after(i, etr_vkn_rec_rp(r), cb);   // [5.7 2.12] =2: the pass against our module's scratch image
    vkn_mprof_draw_end((uint32_t)i);
}
// [хвосты 26.11] the pass a draw of ctx is opening: its program's fragment key (VKN_MP_KEY_NOFS: vertex only); 0 = no draw is opening one
uint64_t etr_vkn_draw_pass_key(int ctx) {
    if (ctx < 0 || ctx >= CTX_N) return 0;
    const gprog *g = g_dc[ctx].opening;
    if (!g) return 0;
    return g->stages >> 4 & 1 ? (g->skey[4] ? g->skey[4] : VKN_MP_KEY_NOFS) : VKN_MP_KEY_NOFS;
}
static void n_draw_elements(NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, int n, NVNbufferAddress ib) { draw(c, (int)pr, (int)it, n, ib, 0); }
static void n_draw_elements_ind(NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, NVNbufferAddress ib, NVNbufferAddress ind) {
    if (!ind) { atomic_fetch_add_explicit(&c_drop[DR_INDIRECT], 1, RLX); return; }
    draw(c, (int)pr, (int)it, 0, ib, ind);
}

// ---------------------------------------------------------------- the other entries
#define OLD(T, name) ((T)etr_vkn_old(name))
#define NOREC(T, name, ...) do { atomic_fetch_add_explicit(&c_old_calls, 1, RLX); T o_ = OLD(T, name); if (o_) o_(__VA_ARGS__); } while (0)
typedef void (*fn_vbs)(NVNcommandBuffer *, int, int, const NVNbufferRange *);
static void n_bind_vbufs(NVNcommandBuffer *nc, int first, int n, const NVNbufferRange *rg) {
    dctx *c = dc_of(nc, NULL, NULL, NULL);
    if (!c) { NOREC(fn_vbs, "nvnCommandBufferBindVertexBuffers", nc, first, n, rg); return; }
    KA(c, c_vb, 1);
    if (first < 0 || n < 0 || first + n > NVB || (n && !rg)) { KA(c, c_vb_fail, 1); return; }
    for (int k = 0; k < n; k++) c->vb[first + k] = (etr_vkn_range){rg[k].address, rg[k].size};
}
typedef void (*fn_ubu)(NVNcommandBuffer *, NVNbufferAddress, size_t, ptrdiff_t, size_t, const void *);
// The block at buf (bufsz bytes as bound) with [off, off + n) replaced, in GPU order: a copy in the ring that every later binding of
// buf in this recording reads (the copy starts from the previous copy of buf, or from the game's bytes).
static void update_ubo(dctx *c, NVNbufferAddress buf, size_t bufsz, ptrdiff_t off, size_t n, const void *data);
static void n_update_ubo(NVNcommandBuffer *nc, NVNbufferAddress buf, size_t bufsz, ptrdiff_t off, size_t n, const void *data) {
    int i = -1; dctx *c = dc_of(nc, NULL, &i, NULL);
    if (!c) { NOREC(fn_ubu, "nvnCommandBufferUpdateUniformBuffer", nc, buf, bufsz, off, n, data); return; }
    const uint64_t t0 = vkn_mprof_pre_begin((uint32_t)i);   // [хвосты 26.11] the 16 bytes of the coming draw (when that draw is sampled)
    if (etr_vkn_ghost_mem && off >= 0) etr_vkn_ghost_mem(ETR_GW_UBO, i, buf + (uint64_t)off, n);   // [fast33] (the old path writes these bytes into game memory and drops the images over them)
    update_ubo(c, buf, bufsz, off, n, data);
    vkn_mprof_pre_end((uint32_t)i, VKN_MP_D_UBO16, t0);
}
static void update_ubo(dctx *c, NVNbufferAddress buf, size_t bufsz, ptrdiff_t off, size_t n, const void *data) {
    KA(c, c_ubu, 1);
    if (!buf || off < 0 || (uint64_t)off + n > bufsz || (n && !data)) { KA(c, c_ubu_fail, 1); return; }
    uint64_t size = bufsz;
    if (size > 4096) { size = (uint64_t)off + n > 4096 ? ((uint64_t)off + n + 255) & ~255ull : 4096; KA(c, c_ubu_big, 1); }   // (the copy covers what the update touches)
    size = (size + 15) & ~15ull;
    uint32_t k = 0; while (k < c->nov && c->ov[k].addr != buf) k++;
    const int is16 = off == 0 && n == 16;   // [3.7] the engine's only form (the 8 call sites: offset 0, 16 bytes)
    if (g_pc16 == 1 && is16 && (k == c->nov || c->ov[k].pc_only)) {   // [3.7] =1: the 16 bytes kept; a copy only when a reader of the block needs it
        if (k == c->nov) {
            if (c->nov < OV_N) k = c->nov++;
            else { k = c->ov_next++ % OV_N; KA(c, c_ubu_ovl_full, 1); }
            c->ov[k] = (ovl){.addr = buf, .size = size, .pc_only = 1};
            c->ov_gen++;   // (a set resolved before read the game's bytes of buf)
        } else if (c->ov[k].cpu) { c->ov[k].cpu = NULL; c->ov_gen++; }   // (the copy made for a reader is stale now)
        memcpy(c->ov[k].pc, data, 16);
        KA(c, c_pc_lazy, 1); KA(c, c_pc_lazy_b, size);
        return;
    }
    if (k < c->nov && !c->ov[k].cpu && ov_materialize(c, &c->ov[k])) { KA(c, c_ubu_fail, 1); return; }   // [3.7] (another form after (0, 16) ones)
    const uint8_t *src = NULL; uint64_t have = 0; int fresh = 0;
    const int was16 = k < c->nov ? c->ov[k].pc_only : 1;   // [3.7] =2: the push value is followed on the eager path too
    if (k < c->nov) { src = c->ov[k].cpu; have = c->ov[k].size; }
    else {
        fresh = c->nov < OV_N;
        if (c->nov < OV_N) k = c->nov++;
        else { k = c->ov_next++ % OV_N; KA(c, c_ubu_ovl_full, 1); }
        uint64_t plo = 0, phi = 0; int pw = 0;
        if (etr_vkn_lk_pool(LK(c), (const void *)(uintptr_t)buf, 1, &plo, &phi, &pw)) { src = (const uint8_t *)(uintptr_t)buf; have = phi - buf; }   // [3.14] (= vkn_pool_find)
    }
    VkBuffer rb; uint64_t ro; uint8_t *cpu;
    if (ring_alloc(c, size, g_ubo_align > 256 ? g_ubo_align : 256, &rb, &ro, &cpu)) { KA(c, c_ubu_fail, 1); if (fresh) c->nov--; return; }
    const uint64_t keep = have < size ? have : size;
    if (src && keep) memcpy(cpu, src, keep);
    if (keep < size) memset(cpu + keep, 0, size - keep);
    memcpy(cpu + off, data, n);
    c->ov[k] = (ovl){.addr = buf, .size = size, .buf = rb, .off = ro, .cpu = cpu};
    if (g_pc16 == 2 && is16 && was16) { memcpy(c->ov[k].pc, data, 16); c->ov[k].pc_only = 1; }   // [3.7] =2: what the push constants would carry
    c->ov_gen++;
}
// ---- package 2.2's setters (dynamic state) ----
typedef void (*fn_4i)(NVNcommandBuffer *, int, int, int, int); typedef void (*fn_2f)(NVNcommandBuffer *, float, float); typedef void (*fn_fi)(NVNcommandBuffer *, NVNface, int);
typedef void (*fn_3f)(NVNcommandBuffer *, float, float, float); typedef void (*fn_1f)(NVNcommandBuffer *, float); typedef void (*fn_ui2)(NVNcommandBuffer *, uint32_t, int);
typedef void (*fn_ub2f)(NVNcommandBuffer *, uint32_t, float, float); typedef void (*fn_ptr)(NVNcommandBuffer *, const void *); typedef void (*fn_ip)(NVNcommandBuffer *, int, const void *);
static int ctx_of_cb(NVNcommandBuffer *nc, etr_vkn_rec **rp) {
    etr_vkn_rec *r = etr_vkn_rec_cur(nc); if (!r) return -1;
    if (rp) *rp = r;
    const int i = etr_vkn_rec_ctx_index(r);
    if (i >= 0 && i < CTX_N) KA(&g_dc[i], c_dyn_calls, 1);   // [5.15е]
    return i;
}
static inline int rec_count(NVNcommandBuffer *nc, int k) {   // [5.15е] a recorded state call: counted in its context (1), else 0
    etr_vkn_rec *r = etr_vkn_rec_cur(nc); if (!r) return 0;
    const int i = etr_vkn_rec_ctx_index(r);
    if (i >= 0 && i < CTX_N) kadd(&g_dc[i], k, 1);
    return 1;
}
static void n_scissor(NVNcommandBuffer *c, int x, int y, int w, int h) {
    etr_vkn_rec *r = NULL; const int i = ctx_of_cb(c, &r);
    if (i < 0) { NOREC(fn_4i, "nvnCommandBufferSetScissor", c, x, y, w, h); return; }
    etr_vkn_state_scissor(i, x, y, w, h); etr_vkn_rec_scissor(r, x, y, w, h);
}
static void n_viewport(NVNcommandBuffer *c, int x, int y, int w, int h) {
    const int i = ctx_of_cb(c, NULL);
    if (i < 0) { NOREC(fn_4i, "nvnCommandBufferSetViewport", c, x, y, w, h); return; }
    etr_vkn_state_viewport(i, (float)x, (float)y, (float)w, (float)h);
}
static void n_depth_range(NVNcommandBuffer *c, float n, float f) {
    const int i = ctx_of_cb(c, NULL);
    if (i < 0) { NOREC(fn_2f, "nvnCommandBufferSetDepthRange", c, n, f); return; }
    etr_vkn_state_depth_range(i, n, f);
}
static void n_stencil_vmask(NVNcommandBuffer *c, NVNface f, int m) { const int i = ctx_of_cb(c, NULL); if (i < 0) { NOREC(fn_fi, "nvnCommandBufferSetStencilValueMask", c, f, m); return; } etr_vkn_state_stencil(i, 0, (int)f, (uint32_t)m); }
static void n_stencil_mask(NVNcommandBuffer *c, NVNface f, int m) { const int i = ctx_of_cb(c, NULL); if (i < 0) { NOREC(fn_fi, "nvnCommandBufferSetStencilMask", c, f, m); return; } etr_vkn_state_stencil(i, 1, (int)f, (uint32_t)m); }
static void n_stencil_ref(NVNcommandBuffer *c, NVNface f, int v) { const int i = ctx_of_cb(c, NULL); if (i < 0) { NOREC(fn_fi, "nvnCommandBufferSetStencilRef", c, f, v); return; } etr_vkn_state_stencil(i, 2, (int)f, (uint32_t)v); }
static void n_poly_offset(NVNcommandBuffer *c, float factor, float units, float clamp) {
    const int i = ctx_of_cb(c, NULL);
    if (i < 0) { NOREC(fn_3f, "nvnCommandBufferSetPolygonOffsetClamp", c, factor, units, clamp); return; }
    const vkn_dev *d = vkn_device();
    if (clamp != 0.0f && !(d && d->feat.depthBiasClamp)) clamp = 0.0f;   // (depthBiasClamp is not on every device)
    etr_vkn_state_depth_bias(i, factor, units, clamp);
}
static void n_line_width(NVNcommandBuffer *c, float w) {
    const int i = ctx_of_cb(c, NULL);
    if (i < 0) { NOREC(fn_1f, "nvnCommandBufferSetLineWidth", c, w); return; }
    etr_vkn_state_line_width(i, 1.0f);   // (wideLines is not on every device; the engine sets 1)
}
static void n_prim_restart(NVNcommandBuffer *nc, uint32_t en, int index) {
    dctx *c = dc_of(nc, NULL, NULL, NULL);
    if (!c) { NOREC(fn_ui2, "nvnCommandBufferSetPrimitiveRestart", nc, en, index); return; }
    c->restart = (uint8_t)((en & 0xff) != 0); c->rindex = (uint32_t)index;
    if (c->restart && (uint32_t)index != 0xffffu && (uint32_t)index != 0xffffffffu) KA(c, c_restart_index, 1);   // Vulkan's index is fixed
}
static void n_depth_bounds(NVNcommandBuffer *c, uint32_t en, float lo, float hi) {
    const int i = ctx_of_cb(c, NULL);
    if (i < 0) { NOREC(fn_ub2f, "nvnCommandBufferSetDepthBounds", c, en, lo, hi); return; }
    if ((en & 0xff) && i < CTX_N) KA(&g_dc[i], c_depth_bounds, 1);
}
// state objects and vertex layout: the pipeline key reads the engine's cache (package 2.2)
static void n_state_obj(NVNcommandBuffer *c, const void *s) { (void)s; if (rec_count(c, K_c_state_obj)) return; atomic_fetch_add_explicit(&c_old_calls, 1, RLX); }
static void n_vtx_state(NVNcommandBuffer *c, int n, const void *s) { (void)n; (void)s; if (rec_count(c, K_c_vtx_state)) return; atomic_fetch_add_explicit(&c_old_calls, 1, RLX); }
// (the HLE functions of the state binds of a buffer outside the contexts: called through their own names)
#define STATE_OBJ_FN(fn, name) static void fn(NVNcommandBuffer *c, const void *s) { if (rec_count(c, K_c_state_obj)) return; NOREC(fn_ptr, name, c, s); }
STATE_OBJ_FN(n_bind_blend, "nvnCommandBufferBindBlendState")
STATE_OBJ_FN(n_bind_chmask, "nvnCommandBufferBindChannelMaskState")
STATE_OBJ_FN(n_bind_color, "nvnCommandBufferBindColorState")
STATE_OBJ_FN(n_bind_ds, "nvnCommandBufferBindDepthStencilState")
STATE_OBJ_FN(n_bind_poly, "nvnCommandBufferBindPolygonState")
#define VTX_STATE_FN(fn, name) static void fn(NVNcommandBuffer *c, int n, const void *s) { if (rec_count(c, K_c_vtx_state)) return; NOREC(fn_ip, name, c, n, s); }
VTX_STATE_FN(n_bind_vattr, "nvnCommandBufferBindVertexAttribState")
VTX_STATE_FN(n_bind_vstream, "nvnCommandBufferBindVertexStreamState")
// [2.1 27.11] the one call per draw of hle_etr_vkn_wrap.c (hle_etr_vkn_draw.h): n_update_ubo + n_bind_vbufs + draw() with one dc_of
static void wdraw_body(dctx *c, etr_vkn_rec *r, int i, VkCommandBuffer cb, const etr_vkn_wdraw *d);
void etr_vkn_draw_wrapped(void *nvn_cb, const etr_vkn_wdraw *d) {
    NVNcommandBuffer *nc = (NVNcommandBuffer *)nvn_cb;
    etr_vkn_rec *r; int i; VkCommandBuffer cb;
    dctx *c = dc_of(nc, &r, &i, &cb);
    if (!c) {   // a command buffer of no context: the three entries (each takes today's HLE function)
        if (d->has_ubo) n_update_ubo(nc, d->ubo_buf, d->ubo_size, d->ubo_off, d->ubo_n, d->ubo_data);
        if (d->has_vb) n_bind_vbufs(nc, 0, d->nvb, (const NVNbufferRange *)d->vb);
        if (d->ind) n_draw_elements_ind(nc, (NVNdrawPrimitive)d->prim, (NVNindexType)d->itype, d->ib, d->ind_addr);
        else n_draw_elements(nc, (NVNdrawPrimitive)d->prim, (NVNindexType)d->itype, d->count, d->ib);
        return;
    }
    wdraw_body(c, r, i, cb, d);
}
// [dl 28.11] DM_VK_NATIVE_DIRECTDRAW (hle_etr_vkn_draw.h): the lookup once a wrapper call, the draws without it
int etr_vkn_draw_direct_open(void *nvn_cb, etr_vkn_ddraw *h) {
    etr_vkn_rec *r; int i; VkCommandBuffer cb;
    dctx *c = dc_of(nvn_cb, &r, &i, &cb);
    if (!c) return 0;
    h->c = c; h->r = r; h->i = i; h->cb = (void *)cb; h->nc = nvn_cb;
    return 1;
}
int etr_vkn_draw_direct_same(void *nvn_cb, const etr_vkn_ddraw *h) {
    etr_vkn_rec *r; int i; VkCommandBuffer cb;
    dctx *c = dc_of(nvn_cb, &r, &i, &cb);
    return c && (void *)c == h->c && (void *)r == h->r && i == h->i && (void *)cb == h->cb && nvn_cb == h->nc;
}
void etr_vkn_draw_direct(const etr_vkn_ddraw *h, const etr_vkn_wdraw *d) { wdraw_body((dctx *)h->c, (etr_vkn_rec *)h->r, h->i, (VkCommandBuffer)h->cb, d); }
static void wdraw_body(dctx *c, etr_vkn_rec *r, int i, VkCommandBuffer cb, const etr_vkn_wdraw *d) {
    if (d->has_ubo) {   // n_update_ubo
        const uint64_t t0 = vkn_mprof_pre_begin((uint32_t)i);
        if (etr_vkn_ghost_mem && d->ubo_off >= 0) etr_vkn_ghost_mem(ETR_GW_UBO, i, d->ubo_buf + (uint64_t)d->ubo_off, d->ubo_n);
        update_ubo(c, d->ubo_buf, d->ubo_size, d->ubo_off, d->ubo_n, d->ubo_data);
        vkn_mprof_pre_end((uint32_t)i, VKN_MP_D_UBO16, t0);
    }
    if (d->has_vb) {   // n_bind_vbufs(nc, 0, nvb, vb)
        const NVNbufferRange *rg = (const NVNbufferRange *)d->vb; const int n = d->nvb;
        KA(c, c_vb, 1);
        if (n < 0 || n > NVB || (n && !rg)) KA(c, c_vb_fail, 1);
        else for (int k = 0; k < n; k++) c->vb[k] = (etr_vkn_range){rg[k].address, rg[k].size};
    }
    if (d->ind && !d->ind_addr) { atomic_fetch_add_explicit(&c_drop[DR_INDIRECT], 1, RLX); return; }   // n_draw_elements_ind
    vkn_mprof_draw_begin((uint32_t)i);   // draw()
    const uint64_t t0 = r1_t0(c, i);   // [5.15 30.11]
    draw_body(c, r, i, cb, d->prim, d->itype, d->ind ? 0 : d->count, d->ib, d->ind ? d->ind_addr : 0);
    r1_t1(i, t0);
    if (g_post == 2 && etr_vkn_post_after) etr_vkn_post_after(i, etr_vkn_rec_rp(r), cb);   // [4.3 28.11]
    if (g_tl == 2 && etr_vkn_taalite_after) etr_vkn_taalite_after(i, etr_vkn_rec_rp(r), cb);   // [5.7 2.12]
    vkn_mprof_draw_end((uint32_t)i);
}
static const struct { const char *name; void *fn; } k_nat[] = {
    {"nvnCommandBufferDrawElements", (void *)n_draw_elements}, {"nvnCommandBufferDrawElementsIndirect", (void *)n_draw_elements_ind},
    {"nvnCommandBufferBindVertexBuffers", (void *)n_bind_vbufs}, {"nvnCommandBufferUpdateUniformBuffer", (void *)n_update_ubo},
    {"nvnCommandBufferSetScissor", (void *)n_scissor}, {"nvnCommandBufferSetViewport", (void *)n_viewport}, {"nvnCommandBufferSetDepthRange", (void *)n_depth_range},
    {"nvnCommandBufferSetStencilValueMask", (void *)n_stencil_vmask}, {"nvnCommandBufferSetStencilMask", (void *)n_stencil_mask},
    {"nvnCommandBufferSetStencilRef", (void *)n_stencil_ref}, {"nvnCommandBufferSetPolygonOffsetClamp", (void *)n_poly_offset},
    {"nvnCommandBufferSetLineWidth", (void *)n_line_width}, {"nvnCommandBufferSetPrimitiveRestart", (void *)n_prim_restart},
    {"nvnCommandBufferSetDepthBounds", (void *)n_depth_bounds},
    {"nvnCommandBufferBindBlendState", (void *)n_bind_blend}, {"nvnCommandBufferBindChannelMaskState", (void *)n_bind_chmask},
    {"nvnCommandBufferBindColorState", (void *)n_bind_color}, {"nvnCommandBufferBindDepthStencilState", (void *)n_bind_ds},
    {"nvnCommandBufferBindPolygonState", (void *)n_bind_poly}, {"nvnCommandBufferBindVertexAttribState", (void *)n_bind_vattr},
    {"nvnCommandBufferBindVertexStreamState", (void *)n_bind_vstream},
};
enum { NNAT = sizeof k_nat / sizeof k_nat[0] };
void *etr_vkn_draw_native_fn(const char *name) { for (int k = 0; k < NNAT; k++) if (!strcmp(k_nat[k].name, name)) return k_nat[k].fn; return NULL; }
static void unused_fns(void) { (void)n_state_obj; (void)n_vtx_state; }

// ---------------------------------------------------------------- census / install
uint64_t etr_vkn_draw_stat(const char *n) {
    kfold();   // [3.14]
    static const struct { const char *n; _Atomic uint64_t *c; } t[] = {
        {"uw_mem", &c_uw_mem}, {"uw_ov", &c_uw_ov}, {"uw_ov_diff", &c_uw_ov_diff}, {"ov_inner", &c_ov_inner},   // [fast32]
        {"bda_prog", &c_bda_prog}, {"bda_fell", &c_bda_fell},   // [5.15c]
        {"ib1_fi", &c_ib1_fi}, {"ib1_old", &c_ib1_old}, {"ib1_would", &c_ib1_would}, {"ib1_cmp", &c_ib1_cmp}, {"ib1_mis", &c_ib1_mis},   // [5.12 30.11]
        {"s0_rb", &c_s0_rb}, {"s0_rbno", &c_s0_rbno}, {"s0_way", &c_s0_way}, {"s0_seed", &c_s0_seed}, {"s0_cold", &c_s0_cold}, {"s0_keep", &c_s0_keep}, {"s0_vcmp", &c_s0_vcmp}, {"s0_vmis", &c_s0_vmis},   // [dl 28.11]
        {"draws", &c_draw}, {"draws_ind", &c_draw_ind}, {"vb", &c_vb}, {"ubu", &c_ubu}, {"ubu_fail", &c_ubu_fail}, {"ubu_big", &c_ubu_big}, {"ovl_hits", &c_ovl_hits},
        {"mrg_lone", &c_mrg_lone}, {"mp_memo", &c_mp_memo}, {"mw_hit", &c_mw_hit}, {"mw_new", &c_mw_new}, {"mrg_cmds", &c_mrg_cmds}, {"mrg_draws", &c_mrg_draws}, {"mt_ok", &c_mt_ok}, {"mt_bad", &c_mt_bad}, {"r1t_hit", &c_r1t_hit}, {"r1t_miss", &c_r1t_miss}, {"r1t_keep", &c_r1t_keep}, {"r1t_vcmp", &c_r1t_vcmp}, {"r1t_vmis", &c_r1t_vmis}, {"r1h_hit", &c_r1h_hit}, {"r1h_chk", &c_r1h_chk}, {"r1h_vmis", &c_r1h_vmis}, {"mc_bind", &c_mc_bind}, {"draw_fold", &c_draw_fold},   // [3.6б]
        {"set_new", &c_set_new}, {"set_hit", &c_set_hit}, {"set_bind", &c_set_bind}, {"set_fast", &c_set_fast}, {"heap_bind", &c_heap_bind}, {"vb_bind", &c_vb_bind},
        {"vb_zero", &c_vb_zero}, {"ib_bind", &c_ib_bind}, {"ph_tex", &c_ph_tex}, {"ph_samp", &c_ph_samp}, {"zero_ubo", &c_zero_ubo}, {"zero_ssbo", &c_zero_ssbo},
        {"unaligned", &c_unaligned}, {"drv0", &c_drv0}, {"wait", &c_wait}, {"depth_bounds", &c_depth_bounds}, {"state_obj", &c_state_obj}, {"vtx_state", &c_vtx_state},
        {"dyn_calls", &c_dyn_calls}, {"vp_default", &c_vp_default}, {"sc_clamped", &c_sc_clamped}, {"old_calls", &c_old_calls}, {"progs", &c_progs}, {"ready", &c_ready},
        {"notgfx", &c_notgfx}, {"gfailed", &c_gfailed}, {"spv_rw", &c_spv_rw}, {"ring_chunks", &c_ring_chunks}, {"restart_index", &c_restart_index},
        {"rg_n", &c_rg_n}, {"rg_fail", &c_rg_fail}, {"rg_odd", &c_rg_odd},   // [1.3 27.11]
        {"drop_noprog", &c_drop[DR_NOPROG]}, {"drop_failed", &c_drop[DR_FAILED]}, {"drop_pending", &c_drop[DR_PENDING]}, {"drop_index", &c_drop[DR_INDEX]},
        {"drop_indirect", &c_drop[DR_INDIRECT]}, {"drop_set", &c_drop[DR_SET]}, {"drop_pass", &c_drop[DR_PASS]}, {"drop_pipe", &c_drop[DR_PIPE]}, {"drop_vis", &c_drop[DR_VIS]},
        {"drop_itype", &c_drop[DR_ITYPE]}, {"drop_count", &c_drop[DR_COUNT]}, {"gw_pool3d", &c_gwhy[GW_POOL3D]}, {"gw_missing", &c_gwhy[GW_MISSING]}, {"gw_source", &c_gwhy[GW_SOURCE]},
        {"ib_virt", &c_ib_virt}, {"ib_copy", &c_ib_copy}, {"vb_virt", &c_vb_virt}, {"vb_copy", &c_vb_copy}, {"ubo_virt", &c_ubo_virt}, {"ubo_copy", &c_ubo_copy}, {"ind_virt", &c_ind_virt},
        {"drop_res_none", &c_drop_res[1]}, {"drop_res_wrapped", &c_drop_res[2]}, {"drop_res_split", &c_drop_res[4]}, {"drop_res_vphys", &c_drop_res[5]},
        {"fit", &c_fit}, {"fit_progs", &c_fit_progs}, {"parked", &c_parked}, {"unparked", &c_unparked}, {"gw_pools", &c_gwhy[GW_POOLS]}, {"gw_noheap", &c_gwhy[GW_NOHEAP]}, {"gw_transient", &c_gwhy[GW_TRANSIENT]},   // [2.13]
        {"idx8", &c_idx8}, {"idx8_n", &c_idx8_n}, {"w_var", &c_w_var}, {"w_own", &c_w_own}, {"w_fail", &c_w_fail}, {"w_sbind", &c_w_sbind}, {"w_skept", &c_w_skept}, {"w_pc", &c_w_pc}, {"pool3d", &c_pool3d},   // [хвосты 26.11]
        {"rec_reuse", &c_rec_reuse},   // [С4/1 26.11]
        {"pc_vs", &c_pc_vs}, {"pc_fs", &c_pc_fs}, {"pc_vs_left", &c_pc_vs_left}, {"pc_fs_left", &c_pc_fs_left}, {"pc_moved", &c_pc_moved}, {"pc_sel", &c_pc_sel},   // [3.7]
        {"pc_would", &c_pc_would}, {"pc_nodev", &c_pc_nodev}, {"pc_draws", &c_pc_draws}, {"pc_ring_draws", &c_pc_ring_draws}, {"pc_push", &c_pc_push},
        {"pc_lazy", &c_pc_lazy}, {"pc_lazy_b", &c_pc_lazy_b}, {"pc_mat", &c_pc_mat}, {"pc_mat_b", &c_pc_mat_b}, {"pc_zero", &c_pc_zero}, {"pc_none", &c_pc_none},
        {"pc_cmp", &c_pc_cmp}, {"pc_mis", &c_pc_mis}, {"pc_refused_stage", &c_pc_why[ETR_PC16_W_STAGE]},
        {"mm_set", &c_mm_set}, {"mm_hit", &c_mm_hit}, {"mm_res", &c_mm_res}, {"mm_vol", &c_mm_vol}, {"mm_new", &c_mm_new}, {"mm_look", &c_mm_look},   // [3.14]
        {"mm_fresh", &c_mm_fresh}, {"v_cmp", &c_v_cmp}, {"v_mis", &c_v_mis}, {"sup_miss", &c_sup_miss}, {"fb_draws", &c_fb_draws}, {"fb_col", &c_fb_col}, {"fb_dep", &c_fb_dep},
        {"vb1_draw", &c_vb1_draw}, {"vb1_str", &c_vb1_str}, {"vb1_bind", &c_vb1_bind}, {"vb1_undecl", &c_vb1_undecl}, {"vb1_ind", &c_vb1_ind}, {"vb1_vid", &c_vb1_vid},   // [1.4]
        {"vb1_nofit", &c_vb1_nofit}, {"vb1_exact", &c_vb1_exact}, {"vb1_run", &c_vb1_run}, {"vb1_run_no", &c_vb1_run_no}, {"vb1_vcmp", &c_vb1_vcmp}, {"vb1_vmis", &c_vb1_vmis},
        {"vb1_pvid", &c_vb1_pvid}, {"vb1_pok", &c_vb1_pok}, {"vb1_pout", &c_vb1_pout}};
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, n)) return atomic_load(t[i].c);
    return 0;
}
void etr_vkn_draw_census(void) {
    etr_vkn_tricull_census();   // [3.15 26.11]
    etr_vkn_ncull_census();     // [3.15б 27.11]
    etr_vkn_prebig_census();    // [2.6 count 27.11] (DM_VK_NATIVE_PREBIG_COUNT=1 only)
    etr_vkn_ceil_census();      // [5.1 29.11] (DM_VK_NATIVE_CEIL != 0 only)
    etr_vkn_fsprog_census();    // [5.20 V0 1.12] (DM_VK_NATIVE_FSPROG != 0 only: default with the profiler)
    etr_vkn_visbuf_census();    // [5.20 V0 1.12] (DM_VK_NATIVE_VISBUF=3 only)
    if (etr_vkn_vbr_census) etr_vkn_vbr_census();   // [5.20 V1 2.12]
    etr_vkn_fsout_census();     // [5.3 30.11] (only when some draw was counted)
    etr_vkn_gbuf_census();      // [5.3b 30.11] (while OPAQUE draws)
    if (etr_vkn_vslite_census) etr_vkn_vslite_census();   // [5.4б 30.11]
    if (etr_vkn_rec1_census) etr_vkn_rec1_census();       // [5.15 30.11]
    if (etr_vkn_runs_census) etr_vkn_runs_census();       // [5.16 30.11]
    if (etr_vkn_vtx_census) etr_vkn_vtx_census();         // [5.15д 1.12]
    if (!g_on) return;
    kfold();   // [3.14]
    static uint64_t last_d, last_k, last_drop;
    uint64_t dropped = 0; for (int k = 0; k < DR_N; k++) if (k != DR_VIS) dropped += atomic_load(&c_drop[k]);
    const uint64_t d = atomic_load(&c_draw), k = atomic_load(&c_progs) + atomic_load(&c_ready) * 3 + atomic_load(&c_gfailed) * 5;
    if (d == last_d && k == last_k && dropped == last_drop) return;
    LOG("%s[vkn] ubo words [fast32] (DM_VK_NATIVE_UBOWORD=%d): read at record time from the game's memory %llu, from this recording's UpdateUniformBuffer %llu (differing from memory %llu); updates inside a bound block (not at its start) %llu; nc_row pool-tail %llu miss %llu (DM_VK_NATIVE_NCROW_TAIL=%d)",
        atomic_load(&c_ov_inner) ? RED : "", g_uboword, (unsigned long long)atomic_load(&c_uw_mem), (unsigned long long)atomic_load(&c_uw_ov), (unsigned long long)atomic_load(&c_uw_ov_diff), (unsigned long long)atomic_load(&c_ov_inner),
        (unsigned long long)atomic_load(&c_nc_tail), (unsigned long long)atomic_load(&c_nc_miss), g_ncrow_tail);
    char b[700]; int o = 0;
    for (int r = 0; r < DR_N; r++) { const uint64_t v = atomic_load(&c_drop[r]); if (v) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu", o ? ", " : "", k_dr[r], (unsigned long long)v); }
    LOG("%s[vkn] draw/10s: %llu draws recorded since start (+%llu; indirect %llu), dropped %llu (%s); sets: new %llu, reused %llu, fast %llu, binds %llu, generations %llu; "
        "heap binds %llu; vertex buffer binds %llu (zeros %llu), index binds %llu; 16-byte blocks %llu (copies read %llu, big %llu, failed %llu, table full %llu); "
        "placeholders: texture %llu, sampler %llu; zero UBO %llu, zero SSBO %llu; unaligned copies %llu; SSBO from UBO: none %llu, lighting %llu, word+2 %llu, pool rest %llu; "
        "driver blocks %llu; UBO cut %llu; ring chunks %llu (failed %llu); waits for a program %llu (%.1f ms); viewport defaulted %llu, scissor clamped %llu; "
        "state-object binds %llu, vertex-state binds %llu, setters %llu, depth bounds on %llu, restart index other %llu; calls of buffers outside the contexts %llu",
        dropped != last_drop ? RED : "", (unsigned long long)d, (unsigned long long)(d - last_d), (unsigned long long)atomic_load(&c_draw_ind), (unsigned long long)dropped, o ? b : "none",
        (unsigned long long)atomic_load(&c_set_new), (unsigned long long)atomic_load(&c_set_hit), (unsigned long long)atomic_load(&c_set_fast), (unsigned long long)atomic_load(&c_set_bind),
        (unsigned long long)atomic_load(&c_set_gen), (unsigned long long)atomic_load(&c_heap_bind), (unsigned long long)atomic_load(&c_vb_bind), (unsigned long long)atomic_load(&c_vb_zero),
        (unsigned long long)atomic_load(&c_ib_bind), (unsigned long long)atomic_load(&c_ubu), (unsigned long long)atomic_load(&c_ovl_hits), (unsigned long long)atomic_load(&c_ubu_big),
        (unsigned long long)atomic_load(&c_ubu_fail), (unsigned long long)atomic_load(&c_ubu_ovl_full), (unsigned long long)atomic_load(&c_ph_tex), (unsigned long long)atomic_load(&c_ph_samp),
        (unsigned long long)atomic_load(&c_zero_ubo), (unsigned long long)atomic_load(&c_zero_ssbo), (unsigned long long)atomic_load(&c_unaligned), (unsigned long long)atomic_load(&c_ssbo_how[0]),
        (unsigned long long)atomic_load(&c_ssbo_how[1]), (unsigned long long)atomic_load(&c_ssbo_how[2]), (unsigned long long)atomic_load(&c_ssbo_how[3]), (unsigned long long)atomic_load(&c_drv0),
        (unsigned long long)atomic_load(&c_ubo_cut), (unsigned long long)atomic_load(&c_ring_chunks), (unsigned long long)atomic_load(&c_ring_fail), (unsigned long long)atomic_load(&c_wait),
        atomic_load(&c_wait_ns) / 1e6, (unsigned long long)atomic_load(&c_vp_default), (unsigned long long)atomic_load(&c_sc_clamped), (unsigned long long)atomic_load(&c_state_obj),
        (unsigned long long)atomic_load(&c_vtx_state), (unsigned long long)atomic_load(&c_dyn_calls), (unsigned long long)atomic_load(&c_depth_bounds), (unsigned long long)atomic_load(&c_restart_index),
        (unsigned long long)atomic_load(&c_old_calls));
    {   // [5.12 30.11] the index binds
        const uint64_t ib = atomic_load(&c_ib_bind), fi = atomic_load(&c_ib1_fi), mis = atomic_load(&c_ib1_mis);
        LOG("%s[vkn] ib1 [5.12] (DM_VK_NATIVE_IB1=%d, since start): index binds %llu (%.2f a draw); direct draws %s firstIndex %llu, kept at their offset (not a multiple of the "
            "index size / past 2^32 indices) %llu%s",
            mis ? RED : "", g_ib1, (unsigned long long)ib, d ? (double)ib / (double)d : 0.0, g_ib1 == 2 ? "that =1 would draw with" : "drawn with", (unsigned long long)fi,
            (unsigned long long)atomic_load(&c_ib1_old), "");
        if (g_ib1 == 2) LOG("%s[vkn] ib1 [5.12] verify: binds =1 would make %llu (%.2f a draw) against %llu made; first indices checked %llu, mismatches %llu",
                            mis ? RED : "", (unsigned long long)atomic_load(&c_ib1_would), d ? (double)atomic_load(&c_ib1_would) / (double)d : 0.0, (unsigned long long)ib,
                            (unsigned long long)atomic_load(&c_ib1_cmp), (unsigned long long)mis);
    }
    LOG("[vkn] draw buffers [2.13]: through a virtual pool: index %llu, vertex %llu, indirect %llu, uniform %llu; copied into the ring: index %llu (%.1f MB), vertex %llu (%.1f MB), "
        "uniform %llu; vertex ranges cut to their first physical piece %llu, vertex streams of zeros %llu; dropped by lookup: no pool %llu, engine-own pool %llu, unmapped virtual page %llu, over two physical pieces %llu, physical pool without a buffer %llu, misaligned %llu",
        (unsigned long long)atomic_load(&c_ib_virt), (unsigned long long)atomic_load(&c_vb_virt), (unsigned long long)atomic_load(&c_ind_virt), (unsigned long long)atomic_load(&c_ubo_virt),
        (unsigned long long)atomic_load(&c_ib_copy), atomic_load(&c_ib_copy_b) / 1048576.0, (unsigned long long)atomic_load(&c_vb_copy), atomic_load(&c_vb_copy_b) / 1048576.0,
        (unsigned long long)atomic_load(&c_ubo_copy), (unsigned long long)atomic_load(&c_vb_cut), (unsigned long long)atomic_load(&c_vb_zero), (unsigned long long)atomic_load(&c_drop_res[1]), (unsigned long long)atomic_load(&c_drop_res[2]), (unsigned long long)atomic_load(&c_drop_res[3]),
        (unsigned long long)atomic_load(&c_drop_res[4]), (unsigned long long)atomic_load(&c_drop_res[5]), (unsigned long long)atomic_load(&c_drop_res[6]));
    LOG("[vkn] draw extras: byte-index draws widened %llu (%llu indices); \"в\" writer: variant draws %llu, own fragment stage (unknown) %llu, variant failed %llu; [5.13] writer set bound %llu / kept %llu, stamps pushed %llu; "
        "programs with a 3D pool array on the texture heap %llu (DM_VK_NATIVE_POOL3D=%d); [С4/1] new recordings on a reused command buffer %llu (DM_VK_NATIVE_RECID=%d)",
        (unsigned long long)atomic_load(&c_idx8), (unsigned long long)atomic_load(&c_idx8_n),
        (unsigned long long)atomic_load(&c_w_var), (unsigned long long)atomic_load(&c_w_own), (unsigned long long)atomic_load(&c_w_fail),
        (unsigned long long)atomic_load(&c_w_sbind), (unsigned long long)atomic_load(&c_w_skept), (unsigned long long)atomic_load(&c_w_pc), (unsigned long long)atomic_load(&c_pool3d), g_pool3d,
        (unsigned long long)atomic_load(&c_rec_reuse), etr_vkn_ops_rec_keyed());
    {   // [3.7] the next phone run reads this line: draws by push constant against the ring, the bytes the ring did not copy
        char wy[300]; int q = 0; uint64_t refused = 0; wy[0] = 0;
        for (int w = 1; w < ETR_PC16_W_N; w++) { const uint64_t v = atomic_load(&c_pc_why[w]); refused += v; if (v) q += snprintf(wy + q, sizeof wy - (size_t)q, "%s%s %llu", q ? ", " : "", etr_vkn_pc16_why(w), (unsigned long long)v); }
        const uint64_t lb = atomic_load(&c_pc_lazy_b), mb = atomic_load(&c_pc_mat_b);
        LOG("%s[vkn] pc16 [3.7] DM_VK_NATIVE_PC16=%d: block-8 stages rewritten VS %llu (block kept for dynamic rows %llu), FS %llu (%llu); chains moved %llu, selects %llu; "
            "stages refused %llu (%s), no device room %llu; draws by push constant %llu (pushes %llu, %llu B), draws with a ring reader of block 8 %llu; "
            "16-byte updates kept without a copy %llu (%.1f MB the ring did not copy), copies made later for a reader %llu (%.1f MB); push bytes of nothing bound %llu, "
            "outside the pools %llu; [=2] stages that would be rewritten %llu, compared %llu, mismatches %llu",
            refused || atomic_load(&c_pc_mis) ? RED : "", g_pc16, (unsigned long long)atomic_load(&c_pc_vs), (unsigned long long)atomic_load(&c_pc_vs_left),
            (unsigned long long)atomic_load(&c_pc_fs), (unsigned long long)atomic_load(&c_pc_fs_left), (unsigned long long)atomic_load(&c_pc_moved), (unsigned long long)atomic_load(&c_pc_sel),
            (unsigned long long)refused, q ? wy : "none", (unsigned long long)atomic_load(&c_pc_nodev), (unsigned long long)atomic_load(&c_pc_draws),
            (unsigned long long)atomic_load(&c_pc_push), (unsigned long long)atomic_load(&c_pc_push) * ETR_PC16_BYTES, (unsigned long long)atomic_load(&c_pc_ring_draws),
            (unsigned long long)atomic_load(&c_pc_lazy), (lb > mb ? lb - mb : 0) / 1048576.0, (unsigned long long)atomic_load(&c_pc_mat), mb / 1048576.0,
            (unsigned long long)atomic_load(&c_pc_zero), (unsigned long long)atomic_load(&c_pc_none), (unsigned long long)atomic_load(&c_pc_would),
            (unsigned long long)atomic_load(&c_pc_cmp), (unsigned long long)atomic_load(&c_pc_mis));
    }
    {   // [3.14 26.11] the draw's CPU: the memo, the lookups, the texture views (the next phone run reads this line with PROF=3's draw parts)
        uint64_t lh = 0, lm = 0, lf = 0, ls = 0, lc = 0, lv = 0, th = 0, tm = 0, tw = 0;
        etr_vkn_lk_stats(&lh, &lm, &lf, &ls, &lc, &lv);
        if (etr_vkn_tex_idc_stats) etr_vkn_tex_idc_stats(&th, &tm, &tw);
        const double nd = d ? (double)d : 1.0;
        const uint64_t mh = atomic_load(&c_mm_hit), mr = atomic_load(&c_mm_res), vm = atomic_load(&c_v_mis);
        vkn_pool_stats vps; vkn_pool_stats_get(&vps);   // [3.14б]
        if (g_set0) { char s0b[1200]; s0_census(s0b, sizeof s0b); LOG("%s%s", atomic_load(&c_s0_vmis) || atomic_load(&c_r1t_vmis) || atomic_load(&c_r1h_vmis) ? RED : "", s0b); }   // [dl 28.11]
        LOG("%s[vkn] drawfast [3.14] DM_VK_NATIVE_DRAWFAST=%d: draws %llu; program sets from the memo %llu (nothing resolved %llu), looked up %llu, memos made %llu (fresh %llu); "
            "bindings reused %llu, resolved %llu (never reusable %llu) = %.1f / %.1f a draw; lookups through the context caches: hits %llu, misses %llu (%.2f a draw), emptied %llu, "
            "runs past the cache %llu; texture views: from the thread cache %llu, under the lock %llu (lock waits %llu); support blocks looked up %llu; "
            "[=2] sets compared %llu, mismatches %llu, lookups compared %llu, mismatches %llu; feedback loops (a draw reads a target of its own pass): draws %llu, "
            "colour %llu, depth %llu; [3.14б] virtual run tables: answers %llu, walks while one was built %llu, built %llu; texture bindings kept by %s",
            vm || lv ? RED : "", g_fast, (unsigned long long)d, (unsigned long long)atomic_load(&c_mm_set), (unsigned long long)atomic_load(&c_set_fast),
            (unsigned long long)atomic_load(&c_mm_look), (unsigned long long)atomic_load(&c_mm_new), (unsigned long long)atomic_load(&c_mm_fresh), (unsigned long long)mh,
            (unsigned long long)mr, (unsigned long long)atomic_load(&c_mm_vol), mh / nd, mr / nd, (unsigned long long)lh, (unsigned long long)lm, (lh + lm) / nd,
            (unsigned long long)lf, (unsigned long long)ls, (unsigned long long)th, (unsigned long long)tm, (unsigned long long)tw, (unsigned long long)atomic_load(&c_sup_miss),
            (unsigned long long)atomic_load(&c_v_cmp), (unsigned long long)vm, (unsigned long long)lc, (unsigned long long)lv, (unsigned long long)atomic_load(&c_fb_draws),
            (unsigned long long)atomic_load(&c_fb_col), (unsigned long long)atomic_load(&c_fb_dep), (unsigned long long)vps.vtab_answers, (unsigned long long)vps.vtab_busy,
            (unsigned long long)vps.vtab_builds, g_memo_texid ? "their id (DM_VK_NATIVE_MEMO_TEXID=1)" : "the texture epoch (DM_VK_NATIVE_MEMO_TEXID=0)");
    }
    {   // [1.4 27.11] the vertex streams: what the next phone run reads (with PROF=3's "draw by part: vb/ib")
        const uint64_t fd = atomic_load(&c_vb1_draw), fs = atomic_load(&c_vb1_str), fb = atomic_load(&c_vb1_bind), vm = atomic_load(&c_vb1_vmis);
        static uint64_t l_d, l_b, l_fd;
        const uint64_t vbb = atomic_load(&c_vb_bind), dd = d - l_d;
        LOG("%s[vkn] vb1/10s [1.4] DM_VK_NATIVE_VB1=%d: stream binds %.2f a draw (+%llu draws); folded draws +%llu (%llu since start; streams %llu, their binds %llu = %.1f %%%s); "
            "not folded: indirect %llu, a stage sees VertexIndex %llu (programs %llu of %llu; %llu more read it into outputs no stage reads), no common vertexOffset %llu; streams bound exactly in folded draws %llu; "
            "undeclared streams not bound %llu; merged runs folded %llu, not %llu; [=2] plans checked %llu, mismatches %llu",
            vm ? RED : "", etr_vkn_vb1_mode(), dd ? (double)(vbb - l_b) / (double)dd : 0.0, (unsigned long long)dd, (unsigned long long)(fd - l_fd), (unsigned long long)fd,
            (unsigned long long)fs, (unsigned long long)fb, fs ? 100.0 * (double)fb / (double)fs : 0.0, etr_vkn_vb1_mode() == 2 ? " as =1 would bind" : "",
            (unsigned long long)atomic_load(&c_vb1_ind), (unsigned long long)atomic_load(&c_vb1_vid), (unsigned long long)atomic_load(&c_vb1_pvid),
            (unsigned long long)(atomic_load(&c_vb1_pvid) + atomic_load(&c_vb1_pok) + atomic_load(&c_vb1_pout)), (unsigned long long)atomic_load(&c_vb1_pout), (unsigned long long)atomic_load(&c_vb1_nofit), (unsigned long long)atomic_load(&c_vb1_exact),
            (unsigned long long)atomic_load(&c_vb1_undecl), (unsigned long long)atomic_load(&c_vb1_run), (unsigned long long)atomic_load(&c_vb1_run_no),
            (unsigned long long)atomic_load(&c_vb1_vcmp), (unsigned long long)vm);
        l_d = d; l_b = vbb; l_fd = fd;
    }
    char sp[400] = "the SPIR-V door absent";
    if (etr_vkn_spv_report) etr_vkn_spv_report(sp, sizeof sp);
    uint64_t fl = 0; for (int w = 1; w < GW_N; w++) if (w != GW_NOHEAP && w != GW_TRANSIENT) fl += atomic_load(&c_gwhy[w]);   // [2.13] (parked programs are not failed)
    LOG("[vkn] draw programs: set %llu, queued %llu (lost %llu): graphics ready %llu, compute (not ours) %llu, failed %llu (missing %llu, bad %llu, source %llu, array %llu, 3D pool %llu, "
        "heaps %llu, SPIR-V %llu, module %llu, layout %llu, no keys %llu, too many %llu); [2.13] pool arrays fitted to the heap %llu in %llu programs (DM_VK_NATIVE_POOLFIT=%d), "
        "parked before the heaps %llu (built again %llu), [5.5f.6] parked after a temporary read failure %llu; rewritten modules %llu; build %.0f ms; program map full %llu; dynamic limits %u / %u; [ubo 29.11] buffer limits: uniform align %llu range %llu, storage align %llu range %llu, per stage %u / %u, per set %u / %u, programs over them %llu; rewrites: %s",
        (unsigned long long)atomic_load(&c_progs), (unsigned long long)atomic_load(&c_queued), (unsigned long long)atomic_load(&c_qlost), (unsigned long long)atomic_load(&c_ready),
        (unsigned long long)atomic_load(&c_notgfx), (unsigned long long)fl, (unsigned long long)atomic_load(&c_gwhy[GW_MISSING]), (unsigned long long)atomic_load(&c_gwhy[GW_BADHDR]),
        (unsigned long long)atomic_load(&c_gwhy[GW_SOURCE]), (unsigned long long)atomic_load(&c_gwhy[GW_COUNT]), (unsigned long long)atomic_load(&c_gwhy[GW_POOL3D]),
        (unsigned long long)atomic_load(&c_gwhy[GW_POOLS]), (unsigned long long)atomic_load(&c_gwhy[GW_SPV]), (unsigned long long)atomic_load(&c_gwhy[GW_MODULE]),
        (unsigned long long)atomic_load(&c_gwhy[GW_LAYOUT]), (unsigned long long)atomic_load(&c_gwhy[GW_NOKEYS]), (unsigned long long)atomic_load(&c_gwhy[GW_TOOMANY]),
        (unsigned long long)atomic_load(&c_fit), (unsigned long long)atomic_load(&c_fit_progs), g_poolfit, (unsigned long long)atomic_load(&c_parked), (unsigned long long)atomic_load(&c_unparked),
        (unsigned long long)atomic_load(&c_gwhy[GW_TRANSIENT]), (unsigned long long)atomic_load(&c_spv_rw), atomic_load(&c_build_ns) / 1e6, (unsigned long long)atomic_load(&c_pm_full), g_dyn_ubo, g_dyn_ssbo,
        (unsigned long long)g_ubo_align, (unsigned long long)g_ubo_range, (unsigned long long)g_ssbo_align, (unsigned long long)g_ssbo_range, g_ps_ubo, g_ps_ssbo, g_set_ubo, g_set_ssbo,
        (unsigned long long)atomic_load(&c_lim_over), sp);
    if (etr_vkn_spv_mp_report) { char mp[900]; etr_vkn_spv_mp_report(mp, sizeof mp); LOG("[vkn] mediump/10s [4.8]: %s", mp); }   // [4.8 29.11]
    last_d = d; last_k = k; last_drop = dropped;
}
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_draw_install(const void *main_base, uint64_t main_size) {
    (void)main_size; (void)unused_fns;
    if (g_on || etr_vkn_mode() != VKN_NATIVE) return;
    g_base = main_base;
    if (env_int("DM_VK_NATIVE_DRAW", 1) == 0) { LOG(RED "[vkn] draw: DM_VK_NATIVE_DRAW=0: package 2.3 off - nothing is drawn (the draw entries stay on the HLE)"); return; }
    g_cost = env_int("DM_VK_NATIVE_COST", 0x3f) & 0x3f;
    g_pool3d = env_int("DM_VK_NATIVE_POOL3D", 1) != 0;   // [хвосты 26.11]
    g_poolfit = env_int("DM_VK_NATIVE_POOLFIT", 1) != 0;  // [2.13]
    g_pc16 = etr_vkn_pol_int(VKN_RB_PC16, "DM_VK_NATIVE_PC16", 1);   /* [4.1] */ if (g_pc16 < 0 || g_pc16 > 2) g_pc16 = 1;   // [3.7]
    g_fast = etr_vkn_pol_int(VKN_RB_DRAWFAST, "DM_VK_NATIVE_DRAWFAST", 1);   /* [4.1] */ if (g_fast < 0 || g_fast > 2) g_fast = 1;   // [3.14]
    g_shc = etr_vkn_shc_atlas && etr_vkn_pol_int(VKN_RB_SHCACHE, "DM_VK_NATIVE_SHCACHE", 0) > 0;   // [4.6 27.11] [4.1] (hle_etr_vkn_shcache.c installs after this file; it answers nothing before)
    g_post = etr_vkn_post_mode && etr_vkn_post_try ? etr_vkn_post_mode() : 0;   // [4.3 28.11] DM_VK_NATIVE_POST (hle_etr_vkn_post.c reads it)
    g_tl = etr_vkn_taalite_mode && etr_vkn_taalite_try ? etr_vkn_taalite_mode() : 0;   // [5.7 2.12] DM_VK_NATIVE_TAALITE (hle_etr_vkn_taalite.c reads it)
    g_memo_texid = env_int("DM_VK_NATIVE_MEMO_TEXID", 1) != 0 && etr_vkn_tex_id_gen && etr_vkn_tex_rec_gen;   // [3.14б]
    g_set0 = g_fast ? env_int("DM_VK_NATIVE_SET0FAST", 1) : 0; if (g_set0 < 0 || g_set0 > 2) g_set0 = 1;   // [dl 28.11] (the memo's: DRAWFAST)
    LOG("[vkn] set0 [dl]: DM_VK_NATIVE_SET0FAST=%d (%s)", g_set0, g_set0 ? "dynamic blocks rebased in their pool, a memo per material of a program, memos kept over a new recording" : "the memo of 3.14 as it was");
    if (etr_vkn_tex_idc_on) etr_vkn_tex_idc_on(g_fast != 0);
    vkn_pool_set_rd_local(g_fast != 0); etr_vkn_lk_set_verify(g_fast == 2);
    g_uboword = env_int("DM_VK_NATIVE_UBOWORD", 1) != 0;   // [fast32]
    g_ib1 = env_int("DM_VK_NATIVE_IB1", 1); if (g_ib1 < 0 || g_ib1 > 2) g_ib1 = 1;   // [5.12 30.11]
    if (etr_vkn_rec1_install) etr_vkn_rec1_install();   // [5.15 30.11] DM_VK_NATIVE_REC1 (hle_etr_vkn_rec1.c)
    if (etr_vkn_vtx_install) etr_vkn_vtx_install();     // [5.15д 1.12] DM_VK_NATIVE_REC1_VTX (hle_etr_vkn_vtx.c)
    LOG("[vkn] ib1 [5.12]: DM_VK_NATIVE_IB1=%d (%s)", g_ib1, g_ib1 == 1 ? "direct draws: the index buffer bound from its start, firstIndex = the draw's offset / the index size"
        : g_ib1 == 2 ? "verify: bound at the draw's offset as 0, the binds =1 would make counted" : "the index buffer bound at each draw's offset (as before)");
    etr_vkn_prebig_install(); g_pb = etr_vkn_prebig_on();   // [2.6 count 27.11] DM_VK_NATIVE_PREBIG_COUNT (off by default)
    etr_vkn_vb1_install();   // [1.4 27.11] DM_VK_NATIVE_VB1
    etr_vkn_ceil_install();  // [5.1 29.11] DM_VK_NATIVE_CEIL (0 = off)
    etr_vkn_fsout_install(); // [5.3 30.11] DM_VK_NATIVE_FSOUT (1 = count)
    etr_vkn_fsprog_install(); // [5.20 V0 1.12] DM_VK_NATIVE_FSPROG (default on with DM_VK_NATIVE_PROF >= 1)
    etr_vkn_visbuf_install(); // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF (3 = the id target's price; 0 default)
    if (etr_vkn_vbr_install) etr_vkn_vbr_install();   // [5.20 V1 2.12] (1 / 2)
    etr_vkn_gbuf_install();  // [5.3b 30.11] DM_VK_NATIVE_GBUF (1 = count)
    { const char *e = getenv("DM_VK_NATIVE_DRAWDUMP"); const char *lst = e && *e ? e : "0";   // [fast32] the ghost's programs were efbce3f544bfe505,075e875d58d544ba; [Р20 release 3.12] default off (empty list), a key list turns it on
      g_dd_n = 0;
      if (strcmp(lst, "0")) for (const char *q = lst; *q && g_dd_n < DD_KEYS;) { char *end; const unsigned long long v = strtoull(q, &end, 16); if (end == q) break; g_dd_key[g_dd_n++] = v; q = *end ? end + 1 : end; }
      if (etr_vkn_ghost_install) etr_vkn_ghost_install(g_dd_n > 0);   // [fast33] DM_VK_NATIVE_GHOSTWATCH (default: on while DRAWDUMP lists keys)
      LOG("[vkn] draw [fast32]: DM_VK_NATIVE_UBOWORD=%d (UBO words read at record time see this recording's UpdateUniformBuffer bytes first); DM_VK_NATIVE_DRAWDUMP: %d program key(s), 3 draws each every 10 s", g_uboword, g_dd_n); }
    { const char *e = getenv("DM_GFX_UBO_SSBO_CAP"); if (e && *e) { const uint64_t v = strtoull(e, NULL, 0); if (v) g_ssbo_cap = v; } }
    g_ssbo_widen = env_int("DM_VK_NATIVE_SSBO_WIDEN", 1) != 0;   // [fast40]
    g_ncrow_tail = env_int("DM_VK_NATIVE_NCROW_TAIL", 1) != 0;   // [fast41]
    int bad = 0;
    for (int k = 0; k < NNAT; k++) bad |= etr_vkn_native(k_nat[k].name, k_nat[k].fn) != 0;
    if (etr_vkn_alongside("nvnProgramSetShaders", (void *)w_pset, (void **)&o_pset)) { LOG(RED "[vkn] draw: the nvnProgramSetShaders wrapper could not be registered: no graphics programs (every draw dropped)"); bad = 1; }
    pthread_t t;
    if (pthread_create(&t, NULL, gworker, NULL)) { LOG(RED "[vkn] draw: no worker thread"); bad = 1; } else pthread_detach(t);
    g_on = 1;
    LOG("%s[vkn] draw (package 2.3): %d native entries (DrawElements / DrawElementsIndirect, BindVertexBuffers, UpdateUniformBuffer, the dynamic-state setters, the state binds); "
        "graphics programs from the packs (our set layout: heaps at sets 0 / 1, the program at set 2); DM_VK_NATIVE_COST=%#x, DM_VK_NATIVE_POOL3D=%d, DM_VK_NATIVE_POOLFIT=%d, "
        "DM_VK_NATIVE_PC16=%d, DM_VK_NATIVE_DRAWFAST=%d", bad ? RED : "", NNAT, g_cost, g_pool3d, g_poolfit, g_pc16, g_fast);
}
// [3.3 26.11] the warm-up's doors (hle_etr_vkn_warm.h): a program etr_vkn_warm_prog_ready named (its gbuild is complete; the replay
// builds with the same modules / layouts a draw of it hands to etr_vkn_state_draw), and its "в" writer layout (writer_layout above)
int etr_vkn_draw_prog_parts(const void *gp, etr_vkn_draw_parts *o) {
    const gprog *g = (const gprog *)gp;
    memset(o, 0, sizeof *o);
    if (!g || !g->pl || !g->mod[0]) return -1;
    memcpy(o->skey, g->skey, sizeof o->skey); o->stages = g->stages; o->heaps = g->heaps; o->vs_inputs = g->vs_inputs;
    memcpy(o->mod, g->mod, sizeof o->mod); o->layout = g->pl; o->spv_words = g->spv_words;
    return 0;
}
// [4.3 27.11] DM_GFX_CLEAR_REBIND (hle_etr_vkn_drv.c, after an in-pass vkCmdClearAttachments of context ctx's recording; its recording
// thread): what this recording bound is forgotten - sets, streams, the null stream, the index buffer here, the pipeline and the dynamic
// state in hle_etr_vkn_state.c - so the next draw binds all of it again (stock Qualcomm / AMD / Imagination drivers clobber them)
void etr_vkn_state_forget_bound(int i) __attribute__((weak));
void etr_vkn_draw_forget_binds(int ctx) {
    if (ctx < 0 || ctx >= CTX_N) return;
    dctx *c = &g_dc[ctx];
    c->set_pl = VK_NULL_HANDLE; c->set = VK_NULL_HANDLE; c->ndyn = 0; c->heaps = 0; c->vbm = 0; c->sh_vbm = 0; c->null_vb = 0; c->ibb = VK_NULL_HANDLE;
    c->sh_ibb = VK_NULL_HANDLE; c->z_cb = VK_NULL_HANDLE;   // [5.12] [5.11]
    c->wb_ok = 0;   // [5.13 30.11]
    if (etr_vkn_state_forget_bound) etr_vkn_state_forget_bound(ctx);
}
VkPipelineLayout etr_vkn_draw_writer_layout(const void *gp, VkDescriptorSetLayout wdsl) { return gp ? writer_layout((gprog *)(uintptr_t)gp, wdsl) : VK_NULL_HANDLE; }
// [5.15 30.11] (hle_etr_vkn_warm.h) the merged pipeline's source of a ready program, as mx_fill makes it
int etr_vkn_draw_merged_src(const void *gp, uint8_t wvar, vkn_pso_src *src) {
    const gprog *g = gp; if (!g || !src || !g->mrg.ok || !g->mrg.vs) return -1;
    const uint32_t si = g->heaps ? 2 : 0;
    src->mod[0] = g->mrg.vs;
    if (wvar) src->mod[4] = etr_vkn_merge_flag_module((wvar & 0x0f) - 1, si + 1, g->mrg.fwd_loc);
    else if (g->mod[4]) src->mod[4] = g->mrg.fs;
    if ((wvar || g->mod[4]) && !src->mod[4]) return -1;
    if (g->mrg.cond_word >= 0) { if (!g->pl_c) return -1; src->layout = g->pl_c; }
    src->vs_inputs = g->vs_inputs;
    src->rec_n = g->mrg.nvec; memcpy(src->rec_loc, g->mrg.loc, sizeof src->rec_loc); src->rec_stride = (uint16_t)(16u * g->mrg.nvec);
    return g->mrg.pull ? -1 : 0;   // ([5.15д] a pulled program's pipelines: etr_vkn_draw_merged_src2 with the key's layout)
}
// [5.15д 1.12] the same for a key of variant `variant` (ETR_MRG_VARIANT_PULL: a pulled program's - its layout vtx specialized) - a key of the
// other kind than the program has now (the list made at another DM_VK_NATIVE_REC1_VTX): -1
int etr_vkn_draw_merged_src2(const void *gp, uint8_t variant, uint32_t vtx, vkn_pso_src *src) {
    const gprog *g = gp; if (!g || !src || !g->mrg.ok) return -1;
    const int pv = (variant & ETR_MRG_VARIANT_PULL) != 0;
    if (pv != (g->mrg.pull != 0)) return -1;
    if (!pv) return etr_vkn_draw_merged_src(gp, (uint8_t)(variant & 0x1f), src);
    const uint32_t si = g->heaps ? 2 : 0; const uint8_t wvar = (uint8_t)(variant & 0x1f);
    src->mod[0] = g->mrg.vs;
    if (wvar) src->mod[4] = etr_vkn_merge_flag_module((wvar & 0x0f) - 1, si + 1, g->mrg.fwd_loc);
    else if (g->mod[4]) src->mod[4] = g->mrg.fs;
    if ((wvar || g->mod[4]) && !src->mod[4]) return -1;
    if (g->mrg.cond_word >= 0) { if (!g->pl_c) return -1; src->layout = g->pl_c; }
    src->vs_inputs = 0;
    src->rec_n = g->mrg.nvec; memcpy(src->rec_loc, g->mrg.loc, sizeof src->rec_loc); src->rec_stride = (uint16_t)(16u * g->mrg.nvec);
    etr_vtx_lay lay; src->pull = 1; src->spec_n = ETR_VTX_SPEC_N; src->spec_id = ETR_VTX_SPEC_BASE;
    if (!etr_vkn_vtx_layout || etr_vkn_vtx_layout(vkn_pso_vtx_get(vtx), g->mrg.vlocs, g->mrg.pull_n, &lay, src->spec)) return -1;
    return 0;
}
// [5.13 30.11] hle_etr_vkn_vis.c: every graphics program layout carries the VS | FS push range 0..31 (package 3.7), so the "в" writer can
// take its stamp from bytes 16..19 (DM_VK_NATIVE_VIS_WPC)
int etr_vkn_draw_pc16_layouts(void) { pthread_once(&g_facts_once, dev_facts_once); return pc16_on(); }
#endif
