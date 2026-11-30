// [ETERNAL route B 5.4б 30.11] Light vertex shaders: the outputs nobody reads leave the vertex module (docs/NATIVE_ROADMAP_2026-11-27.md,
// stage 5, row 5.4б).
//
// Why: the pre-pass programs of the pack (prezdraw$gscull family) had a culling geometry stage that 3.15 drops; their vertex stage still
// computes what that stage read - clip flags | VertexIndex << 16 (location 0) and the screen position (location 1). With no fragment stage
// Turnip compiles the vertex stage alone (tu_link_shaders with one shader: no varying elimination; the empty FS is made apart), so every
// pre-pass vertex runs those outputs: 2d648f24 after the chain = 52 instructions, 4 outputs (POS, PSIZ, VAR0, VAR1), against 23 for the
// same module's position-only binning variant (tu_stats, work/vslite). A program with its own fragment stage is linked by Turnip (dead
// varyings go), other drivers may not; the same rewrite is applied there by the fragment stage's input locations.
//
// How (exact): every Output variable decorated Location whose locations the next stage does not read becomes a Private variable (its
// decorations go, it leaves the entry point's interface below SPIR-V 1.4, its access chains get Private pointer types); the driver then
// drops the stores and everything only they used. Nothing on the way to gl_Position is touched: the position slice is the same words in
// both modules. Refused unless gl_Position is Invariant (the translator's modules: Mesa marks the whole chain exact through
// nir_propagate_invariant, so the lite module computes the bits the full one and the OPAQUE programs compute - the EQUAL depth test of
// the shading pass, KB SH-09) or every float operation of its slice carries NoContraction.
//
// DM_VK_NATIVE_VSLITE (policy table, read once): 1 (default) = vertex modules of programs without a tessellation / geometry stage in the
// pipelines lose the outputs their fragment stage (none: the pre-pass) does not read; 2 = 1 + at each build the position slices of the
// full and the lite module compared word for word (and counted); 0 = as before (nothing scanned). Not with DM_VK_NATIVE_TRICULL=2 (the
// geometry stage comes back in some recordings and reads those outputs).
// Census every 10 s: "[vkn] vslite [5.4б]" - programs lightened (no fragment stage / with one), refused and why, outputs and live SPIR-V
// operations before / after, draws a frame of each pass with the light module (and the "в" writer variant), and in PROF=3 detailed frames
// the index reuse of the pre-pass / shading direct draws (indices, distinct vertices, misses of a 16 / 32-entry FIFO vertex cache, the
// position stream's stride).
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_VSL_NONE = 0, ETR_VSL_DONE = 1,                                       // nothing to drop / rewritten
       ETR_VSL_E_BAD = -1, ETR_VSL_E_EXACT = -2, ETR_VSL_E_SHAPE = -3, ETR_VSL_E_STAGE = -4,   // malformed / position not exact / an
                                                                                 // output or pointer use not handled / not a vertex module
       ETR_VSL_E_FSIN = -5 };                                                    // (census) the fragment stage's inputs not known
typedef struct etr_vkn_vslite_res {
    uint32_t outs_before, outs_after;   // Output variables with a Location (what a later stage can read)
    uint32_t locs_before, locs_after;   // the locations they cover
    uint32_t ops_total;                 // operations in the functions (no labels, branches, merges, variables)
    uint32_t live_before, live_after;   // of them live: backward from the observable stores (every output / the kept ones)
    uint32_t pos_ops;                   // the position slice (stores to gl_Position's variable and everything they need)
    uint8_t exact;                      // 1 gl_Position Invariant, 2 NoContraction on every float op of the slice, 0 neither
    uint8_t version_14;                 // SPIR-V >= 1.4 (the Private variables stay in the interface)
} etr_vkn_vslite_res;

// The vertex module w (n words) without the outputs whose locations are not in keep (bit l = location l is read by the next stage);
// built-in outputs always stay. ETR_VSL_DONE: *out (malloc'ed, *on words) holds the light module; ETR_VSL_NONE: every output is kept
// (*out NULL); < 0: refused (*out NULL). res (optional) is filled in every case it can be.
int etr_vkn_vslite_rewrite(const uint32_t *w, size_t n, uint64_t keep, uint32_t **out, size_t *on, etr_vkn_vslite_res *res);
// The input locations a fragment module reads (bit l); 0 = ok, -1 = an Input that is neither built-in nor Location-decorated (a block
// with member locations) or malformed: the caller keeps every output.
int etr_vkn_vslite_fs_inputs(const uint32_t *w, size_t n, uint64_t *locs);
// 1 = the position slices of a and b are the same instructions word for word (the =2 check of a rewrite); 0 = they differ or no slice.
int etr_vkn_vslite_same_position(const uint32_t *a, size_t na, const uint32_t *b, size_t nb);

int etr_vkn_vslite_mode(void);   // DM_VK_NATIVE_VSLITE in force (read at the first call)
// The census (hle_etr_vkn_draw.c): one program built (kind 0 no fragment stage, 1 with one; rc of the rewrite; same = the =2 check:
// 1 equal, 0 differ, -1 not checked), one draw (pass 0 pre-pass, 1 shading, -1 other; lite = its VS is the light module; writer = the
// "в" variant), one direct draw of a PROF=3 detailed frame (its indices, element size 1 / 2 / 4, the position stream's stride / format).
void etr_vkn_vslite_note_prog(int kind, int rc, const etr_vkn_vslite_res *r, int same);
void etr_vkn_vslite_note_draw(int pass, int lite, int writer, uint32_t count, int indirect);
void etr_vkn_vslite_note_reuse(int pass, const void *ib, uint32_t esz, uint32_t count, uint32_t stride, int lite);
// [fast55 30.11] DM_VK_NATIVE_VSLITE_REUSE: the index-reuse census of note_reuse in PROF=3 detailed frames. 0 (default) = off: it walks
// every index of ~9 M a frame through a hash and two FIFO models (~20 ns an index on a PC, 90-250 ms of a detailed frame on the phone:
// the fast55 hitches every 2 s); N >= 1 = 1 of N direct draws of a detailed frame (1 = every draw, as 5.4б measured). Read at the first call.
int etr_vkn_vslite_reuse_every(void);
void etr_vkn_vslite_reuse_test_set(int every);   // tests: the value (-1 = read the environment again)
void etr_vkn_vslite_census(void);
uint64_t etr_vkn_vslite_stat(const char *name);   // tests: "progs", "progs_fs", "refused", "draws_lite", ... (see the file)
void etr_vkn_vslite_test_set(int mode);           // tests: the mode, counters cleared

#ifdef __cplusplus
}
#endif
