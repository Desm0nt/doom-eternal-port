// [ETERNAL route B, stage 4 step 4.8, 29.11] Reduced precision of the colour math (docs/NATIVE_ROADMAP_2026-11-27.md 4.8): the translator
// writes every fragment shader in fp32; this pass decorates RelaxedPrecision (mediump: Turnip / Mesa run such an operation in fp16 -
// spirv_to_nir mediump_16bit_alu, its operands converted down, the result up) on the float operations whose values reach ONLY colour
// outputs, with a proven bound of the error that the 16-bit math adds at every output. Pure C++ (no Vulkan, no state): hle_etr_vkn_spv.cpp
// calls it at load time after the graphics chain, the host test (dm/host/tests/etr_vkn_mp_test.cpp) on fixtures and on the whole pack.
//
// Why it is safe (the November lesson, KB SH-09: the "reduced" pack dropped NoContraction everywhere - the pre-pass and the shading VS
// fused differently, EQUAL depth failed, the Doomguy's pedestal and the walls lost pixels; D16's global fp16 gave a black scene):
//   - fragment stage only; nothing of the vertex pipeline, no NoContraction removed, no interface touched (no variable, no load / store,
//     no input / output gets a decoration: only results of arithmetic inside the entry function);
//   - "precise" = the whole backward cone (data dependencies, through the translator's register variables) of every value that reaches:
//     image coordinates / dref / lod / gradients / offsets (UV), access-chain indices (addresses), comparisons (every branch, select
//     condition and discard / kill condition is a comparison), float -> int conversions and bit casts (bit tricks), derivatives,
//     floor / ceil / trunc / round / fract / mod / sin / cos (discontinuous or argument-sensitive), PackHalf / pack, stores to buffers /
//     images, FragDepth / SampleMask, function-call arguments. A precise value is never 16-bit and none of its inputs is;
//   - range: every operand and the result of a 16-bit operation must have a PROVEN magnitude bound (interval analysis from constants,
//     clamps / saturate, dref samples [0,1], min / max with constants, sums and products of bounded values; see etr_vkn_mp_cfg.tex for
//     the texture assumption) below 32768: no overflow (fp16 max 65504) - HDR light / exposure / TAA accumulation values come from
//     constant buffers, varyings and sums of unknown sign, so they stay fp32 by construction;
//   - error: a first-order bound |v16 - v32| <= A + R |v| is carried through every operation (fp16 rounding u = 2^-11, round to nearest
//     even as Turnip / Mali; flush to zero below 2^-14 - Turnip a7xx - counted as an absolute error); every colour output must end with
//     A <= a_tol and R <= r_tol (default 2.5e-4 and 2^-8: about 1/255 after sRGB / tone mapping; R11G11B10F itself keeps 2^-7). An output
//     over it takes the marks off its whole backward cone; this repeats until every output passes;
//   - 16-bit islands smaller than cfg.min_island operations are left fp32 (each boundary costs a conversion).
// What the proof gives on this game (work/shaders-live65k, 1709 fragment modules, 771019 float results): 68.8 % are in the precise cone
// (bit packing through int shifts, comparisons, coordinates, conversions; 83.7 % with the other targets of a G-buffer), the rest start from constant buffers, varyings and textures of
// unknown range and sign - no output bound closes: the proof marks NOTHING. So the run-time default is the "wide" set (cfg.wide: every
// operation outside the precise cone, no range proof) limited to the modules the host interpreter judged invisible (owner 29.11: no 1:1
// needed - off only where a difference may become visible: NaN / inf, large errors, a trace change of the precise uses); the precise cone
// (positions are never touched, depth writers, UV, addresses, discard, packing) stays exact in every mode.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// what a texture sample gives the interval analysis (dref samples are always [0, 1])
enum { ETR_MP_TEX_UNKNOWN = 0,   // any magnitude, any sign: nothing computed from a sample is 16-bit before a clamp
       ETR_MP_TEX_HALF = 1,      // |v| <= 65504: every sampled format but the 32-bit float ones stores no more (UNORM / SNORM / BC / sRGB / R11G11B10F /
                                 // RGBA16F / BC6H); sign unknown. NOT true for R32F (depth copies, linear depth) - those values feed coordinates and
                                 // comparisons in this game, and any wider use is caught by the error bound only for precision, not range
       ETR_MP_TEX_UNIT = 2 };    // [0, 1] (UNORM-like): a measurement of the upper bound only (the host test's census), never a default

typedef struct etr_vkn_mp_cfg {
    int tex;            // ETR_MP_TEX_*
    int min_island;     // 16-bit operations a connected island needs (smaller ones stay fp32); default 4
    double a_tol, r_tol;   // the output error bound (absolute, relative); 0 = defaults 2.5e-4, 2^-8
    int ftz;            // 1 = count fp16 flush-to-zero (2^-14 absolute) at every rounding (default); 0 = denormals preserved
    // measurement only (the host census of what range knowledge would unlock; never set at run time): every other source (constant
    // buffers, varyings, buffers, int -> float) taken as |v| <= assume_mag (0 = unknown), >= 0 when assume_nonneg
    double assume_mag; int assume_nonneg;
    // wide = 1 (DM_VK_NATIVE_MEDIUMP=1 on the allow list, =4 everywhere): every decoratable operation outside the precise cone, NO range /
    // error proof (islands still apply). The host interpreter (etr_vkn_mp_test.cpp) runs each module fp32 against fp16 on generated inputs;
    // the modules without a visible risk form the allow list (hle_etr_vkn_mp_allow.inc); the picture is the phone A/B, frames side by side.
    int wide;
} etr_vkn_mp_cfg;

enum { ETR_MP_K_ADD, ETR_MP_K_MUL, ETR_MP_K_FMA, ETR_MP_K_DIV, ETR_MP_K_MINMAX, ETR_MP_K_ABSNEG, ETR_MP_K_EXPLOG, ETR_MP_K_SQRT, ETR_MP_K_DOT, ETR_MP_K_N };
// why a module is left whole (stats.skip)
enum { ETR_MP_OK = 0, ETR_MP_SKIP_BAD, ETR_MP_SKIP_STAGE, ETR_MP_SKIP_DEPTH, ETR_MP_SKIP_HAS_RP, ETR_MP_SKIP_F16, ETR_MP_SKIP_NOOUT, ETR_MP_SKIP_N };

typedef struct etr_vkn_mp_stats {
    uint32_t skip;                    // ETR_MP_SKIP_* (0 = analysed)
    uint32_t fops;                    // float arithmetic results in the entry function (the decoratable kinds)
    uint32_t precise;                 // ... in the backward cone of a precise use (coordinates, addresses, comparisons / discard, ...)
    uint32_t unbounded;               // ... not precise, but an operand or the result has no proven bound below 32768
    uint32_t cand;                    // candidates after range (before the error bound)
    uint32_t err_cut;                 // candidates taken off because an output's error bound was over the tolerance
    uint32_t island_cut;              // candidates taken off in islands smaller than min_island
    uint32_t marked;                  // decorated (or, in counting mode, would be)
    uint32_t islands;                 // connected 16-bit islands kept
    uint32_t conv;                    // their boundary edges (each one fp32 <-> fp16 conversion at most)
    uint32_t outputs, outputs_16;     // colour output stores / those that receive a value of a kept island (directly or through variables)
    uint32_t kind[ETR_MP_K_N];        // marked by kind
    double worst_a, worst_r;          // the largest error bound left at a colour output (kept marks)
} etr_vkn_mp_stats;

// Analyse a module (any stage; only fragment modules are changed). apply = 1: *out (malloc'ed, n words returned) holds the module with the
// decorations; apply = 0 (counting mode): only *st. 0 = nothing marked / not applied (*out NULL). Thread-safe (no globals).
size_t etr_vkn_mp_rewrite(const uint32_t *w, size_t n, const etr_vkn_mp_cfg *cfg, int apply, etr_vkn_mp_stats *st, uint32_t **out);
// The result ids the pass decorated (for the host interpreter): ids[] up to cap; returns the count. Same analysis as above.
size_t etr_vkn_mp_marked_ids(const uint32_t *w, size_t n, const etr_vkn_mp_cfg *cfg, uint32_t *ids, size_t cap);
void etr_vkn_mp_debug_dump(const uint32_t *w, size_t n, const etr_vkn_mp_cfg *cfg, void *file);   // host diagnostics (FILE *)
// host census: for each sink opcode (ExtInst: 0x10000 | number), the decoratable results its backward cone makes precise (first come first)
size_t etr_vkn_mp_debug_sinks(const uint32_t *w, size_t n, uint32_t *ops, uint32_t *counts, size_t cap);
const char *etr_vkn_mp_kind_name(int k);
const char *etr_vkn_mp_skip_name(int s);

#ifdef __cplusplus
}
#endif
