// [ETERNAL route B] Package 3.15 (docs/NATIVE_PLAN_2026-11-25.md stage 3 row 3.15, 4.4 "[3.15 26.11]"): the pre-pass without the
// engine's triangle-culling geometry shader (hle_etr_vkn_tricull.c), DM_VK_NATIVE=1 only.
//
// What the image says (plan 4.4 "[3.15 26.11]", work/re-tricull): the compute module gputriangleculling is never dispatched by the Switch
// build - its program object (0x788dfe8) and binding names (gtcIndirectArgsRW ...) have no reader outside the static initialiser; the
// engine's GPU triangle culling on the Switch (r_initGPUTriangleCulling 1: 0x32f46bc allocates the 18 MB compacted index buffer and the
// ring of DrawElementsIndirect records) is the culling GEOMETRY shader of the pre-pass programs (rpf_gscull; docs/CSCULL_2026-11-06.md 1):
// it rasterizes every triangle unchanged and appends the visible ones to the records that RB_DrawModelSurfaces' six
// RB_DrawElementsIndirect_A sites draw. With the game patch fwd_direct (dm/host/loader.c) those six sites draw the full lists instead and
// nobody reads the records - yet package 2.3 builds every pre-pass pipeline with the geometry stage (all five modules), so each pre-pass
// draw pays the geometry stage, its atomics and 16-bit CAS stores on the phone for nothing (the old path dropped it: GSCULL_BYPASS 4).
//
// DM_VK_NATIVE_TRICULL (read at install):
//   1 (default): a program's geometry stage is left out of its pipelines when (a) the records are dead: all six sites of the loaded image
//      call RB_DrawElements_B (fwd_direct applied) and no other bl / b reaches RB_DrawElementsIndirect_A 0x328b898 in the text; (b) the
//      stage is PROVEN a pass-through by etr_vkn_tricull_gs_passthrough (below) on its final SPIR-V; (c) the vertex stage writes no clip /
//      cull distance; (d) the fragment stage (if any) reads only locations the vertex stage writes, with the same types, and no primitive
//      id / layer / viewport index. Exact by construction: the rasterizer gets the same triangles, in the same order, with the same
//      positions (the vertex stage's position is the same Invariant value the geometry stage copied) and the same varyings - depth, samples,
//      the "в" flags and the queries do not change. Otherwise the stage stays (counted by reason).
//   2: A/B inside one run: recordings alternate by frame between "GS dropped" (class 6) and "GS kept" (class 7, = fast32), tagged for the
//      profiler (DM_VK_NATIVE_PROF >= 1: "gpu by class/10s" gives DEPTH_OCCLUSION ms of each at one temperature); refused (red line, = 1)
//      when DM_VK_NATIVE_VIS_AB is set (one tag table). The pass-through proof and the pipelines of both kinds run as at 1.
//   0: as fast32 (every stage in the pipeline).
// Census every 10 s: "[vkn] tricull [3.15]".
#ifndef DM_HLE_ETR_VKN_TRICULL_H
#define DM_HLE_ETR_VKN_TRICULL_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

// Verdicts of a program (etr_vkn_tricull_program); also the census' reasons
enum {
    ETR_TC_NO_GS = 0,       // no geometry stage
    ETR_TC_DROP,            // the geometry stage leaves the pipeline
    ETR_TC_K_MODE,          // DM_VK_NATIVE_TRICULL=0
    ETR_TC_K_RECORDS,       // the records are read (fwd_direct not applied / another caller of RB_DrawElementsIndirect_A) and [3.15б] no compute cull writes them
    ETR_TC_K_SHAPE,         // not triangles in, a 3-vertex strip out, one invocation
    ETR_TC_K_EMIT,          // an emission that is not vertex 0, 1, 2 of the input, unchanged (or a path without one)
    ETR_TC_K_OUTPUT,        // an output the pass-through cannot carry (another builtin, a location without an input of the same type)
    ETR_TC_K_VS,            // the vertex stage writes clip / cull distances (the geometry stage did not forward them)
    ETR_TC_K_FS,            // the fragment stage reads what the vertex stage does not write as it is
    ETR_TC_K_SPV,           // malformed / unexpected SPIR-V
    ETR_TC_N
};

// ---- pure (host-tested) ----
// Proof that a geometry module only passes its input triangle through: entry Geometry, Triangles in, OutputTriangleStrip, OutputVertices
// 3, Invocations 1; every OpReturn of the entry ends a path that emitted exactly vertices 0, 1, 2 in order, each emission writing every
// output (Position + every Location output, whole or per component) from the same component of the same input (gl_in[v].Position, or
// the input of the same Location) of vertex v = its number - through loads, copies, bitcasts, function variables (within a block) and
// composite constructs; no stream emission; no output store or emission outside the entry. Side effects (storage writes, atomics,
// subgroup ops) are allowed: they are what the dropped stage did for the records. *locs = the Location outputs (bit per location < 32).
// Returns ETR_TC_DROP or a reason (ETR_TC_K_SHAPE / _EMIT / _OUTPUT / _SPV); why = a short text.
int etr_vkn_tricull_gs_passthrough(const uint32_t *w, size_t n, uint32_t *locs, const char **why);
// The vertex stage's Location outputs (bits), and whether it stores to ClipDistance / CullDistance (*clip = 1). 0 ok, -1 malformed.
int etr_vkn_tricull_vs_outputs(const uint32_t *w, size_t n, uint32_t *locs, int *clip);
// The fragment stage against the vertex stage: every Location input of fs has a Location output of vs with the same type; no input
// PrimitiveId / Layer / ViewportIndex. ETR_TC_DROP = fine, else ETR_TC_K_FS / ETR_TC_K_SPV.
int etr_vkn_tricull_fs_iface(const uint32_t *vs, size_t nvs, const uint32_t *fs, size_t nfs, const char **why);
// The records are dead in this image (fwd_direct): 1 dead, 0 read (the six sites unpatched, or another caller), -1 unknown (words of
// another build). base = main's load address, text_end = the end of its text.
int etr_vkn_tricull_records_dead(const uint8_t *base, uint64_t text_end, int *other_callers);

// ---- the draw path (hle_etr_vkn_draw.c) ----
enum { ETR_TC_VARIANT_GS = 0x10 };   // vkn_pso_key.variant bit of a mode-2 draw that takes its geometry stage back (another pipeline)
void etr_vkn_tricull_install(const void *main_base, uint64_t text_end);   // hle_etr_vkn.c after the draw install (=1): the switch, the records check
int etr_vkn_tricull_mode(void);                                            // the mode in effect (0 / 1 / 2)
// [3.15б 27.11] the records check of the loaded image (1 dead: fwd_direct; 0 read; -1 unknown). With the records read, a culling geometry
// stage still leaves the pipelines when our compute cull writes them (hle_etr_vkn_ncull.h etr_vkn_ncull_writer); else it stays.
int etr_vkn_tricull_records(void);
// A program's verdict from its stages' FINAL SPIR-V (after every rewrite; NULL / 0 = no stage), counted once per program; gs_key = the
// geometry bundle key (named in the first red line of each reason).
int etr_vkn_tricull_program(const uint32_t *const words[5], const size_t nw[5], uint64_t gs_key);
// Mode 2: this draw (context ctx, recording serial `serial`) draws with the geometry stage (1) or without (0); mode 1: 0; mode 0: 1.
int etr_vkn_tricull_use_gs(int ctx, uint64_t serial);
void etr_vkn_tricull_note_draw(int ctx, int dropped, uint32_t count, int indirect);   // a draw of a program with a geometry stage: counted
                                                                                     // ([5.15ж 1.12] on ctx's own counters: one recording thread a context)
void etr_vkn_tricull_note_bindings(int n);   // mode 1: n bindings of a dropped stage left out of its program's set layout
void etr_vkn_tricull_census(void);

// ---- host-test doors ----
uint64_t etr_vkn_tricull_stat(const char *name);
void etr_vkn_tricull_test_reset(int mode, int records_dead);
#endif
