// [ETERNAL route B, package 3.13] Our exact patches over the player's own translated compute shaders (docs/NATIVE_PLAN_2026-11-25.md 7а,
// stage 3 row 3.13). Pure SPIR-V rewrites, applied at load time after the chain of hle_etr_vkn_spv.cpp; no shader text of the game or of
// the PC version is shipped - only these rules. Every rule keeps the module's output bit for bit (the reason is next to each rule in
// hle_etr_vkn_sh_spv.cpp) and changes nothing of its interface (bindings, locations, built-ins, entry point, execution modes):
//   XOR   the translator's SHFL.BFLY helper (Ryujinx ShuffleXor: lane ^ K inside the warp) as a plain OpGroupNonUniformShuffleXor(v, K):
//         Turnip (ir3, a7xx) gives a shuffle by a dynamically uniform delta ONE shfl instruction, but an OpGroupNonUniformShuffle by a computed
//         lane - what the translator and the exact warp32 rewrite write - becomes a waterfall loop (one round per distinct delta);
//   UNI   OpGroupNonUniformShuffle(v, L) with L the same on every lane of the block (derived only from ballots, constants and uniform
//         built-ins - the leader of the wide-ballot rewrite) -> OR-reduction of (lane == L ? v : 0): no loop either (Turnip's leader shuffle
//         is a waterfall over 64 / 128 distinct deltas). A lane not proven uniform from the text (the translator's registers are
//         function variables stored many times) is tested at run time: OpGroupNonUniformAllEqual(L) ? the OR : the shuffle as it was;
//   ATOM  an atomic OR / AND / XOR / ADD / MIN / MAX whose result is unused, on a buffer or shared word: when every active lane of the
//         subgroup hits the same word, one atomic of the subgroup's reduction (elected lane) instead of one per lane (lone-lane turned
//         Maxwell's warp-aggregated OR into per-lane atomics on the tile words of the light binning). The word ends with the same value.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_SH_XOR = 1, ETR_SH_UNI = 2, ETR_SH_ATOM = 4, ETR_SH_ALL = 7,
       // [4.2 28.11] with UNI: the uniform lane also proven over the function's control flow (dominating single store of the translator's
       // register, same loop round) - the wide ballot's leader, which the text proof left to the run-time test with the shuffle kept as its
       // slow path. Not a bit of DM_VK_NATIVE_SH_MASK: DM_VK_NATIVE_WIDEBALLOT=3 (default) / 2 sets it for the modules made wide.
       ETR_SH_UNI_FLOW = 8 };
typedef struct etr_vkn_sh_stats {
    uint32_t xor_fold, xor_skip;      // SHFL.BFLY helpers folded / shuffles of that shape left (no proof of K < 32, value not reachable)
    uint32_t uni_fold, uni_skip;      // uniform-lane shuffles folded / left (vector value, loop-header block, no lane built-in, no VOTE)
    uint32_t uni_dyn;                 // lane not proven uniform from the text: AllEqual(L) ? the OR : the shuffle as it was (run-time test)
    uint32_t atom_agg, atom_skip;     // atomics aggregated / skipped (result used, loop header block, other pointer or type)
    uint32_t shfl_left;               // OpGroupNonUniformShuffle left in the result (each a waterfall loop on Turnip)
    uint32_t uni_flow;                // [4.2 28.11] of uni_fold: proven by the control flow (ETR_SH_UNI_FLOW): no run-time test, no shuffle kept
} etr_vkn_sh_stats;

// The patches of `passes` (ETR_SH_*) that the device's subgroup operations allow (sg_ops: VkSubgroupFeatureFlags; XOR needs SHUFFLE,
// UNI ARITHMETIC, ATOM BASIC + VOTE + ARITHMETIC). 0 = nothing changed (*out NULL); n = *out (malloc'ed) holds n words. Thread-safe.
size_t etr_vkn_sh_rewrite(const uint32_t *w, size_t n, uint32_t passes, uint32_t sg_ops, etr_vkn_sh_stats *st, uint32_t **out);
// 1 = the two modules have the same interface (entry points, execution modes, decorations, module-scope variables); 0 = not (why).
int etr_vkn_sh_iface_same(const uint32_t *a, size_t na, const uint32_t *b, size_t nb, char *why, size_t wn);
// How many OpGroupNonUniformShuffle a module holds (census, the tu_stats notes of the plan).
uint32_t etr_vkn_sh_shuffles(const uint32_t *w, size_t n);

#ifdef __cplusplus
}
#endif
