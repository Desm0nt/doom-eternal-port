// [ETERNAL route B, roadmap 5.6 2.12] OUR cluster binning instead of the game's (docs/NATIVE_ROADMAP_2026-11-27.md step 5.6).
//
// The light / decal / box lists of the frame start in CLUSTER_SETUP_TILES; its heaviest dispatch is the combined bin of the Switch pack
// (`tilerasterbincompute`, bundle 5ffdc1511671ad21, r_combinedTileBinning 1): one indirect dispatch, z = 0 decals / 1 lights / 2 boxes,
// 7391 Turnip instructions, 66 loops, 16 registers - the translated Maxwell code (address checks on every load of the combined-type
// switch, warp-aggregated atomics of 5 shuffles, emulated integer division, per-thread scratch in shared memory). Our module
// (hle_etr_vkn_clu_bin.comp -> .inc) does the same work with the same bindings, the same group split and the module's own arithmetic
// operation by operation: 2433 instructions, 6 loops, 13 registers / 14 waves (decal path 716, light 1084, box 620; the translated paths
// alone 1883 / 2570 / 1091), Mali-G52 without stack spilling (the game's spills). Its output equals the game's word for word on 300
// synthetic frames on a PC GPU (dm/host/tests/etr_vkn_clu_gpu.c, RTX 3090: a seeded generator, a real camera in two frames of three).
//
// How it is used: hle_etr_vkn_comp.c build() asks etr_vkn_clu_words for every compute bundle;
//   DM_VK_NATIVE_CLUSTER=1 (default)  our words go through the same chain as the game's (pool arrays fitted and moved to the heap sets)
//                                     and the bundle's own layout - nothing else of the dispatch changes; the game's rewrites (lone-lane,
//                                     wide ballot, DM_VK_NATIVE_SH patches) are not applied to it (it has no warp code);
//                        0            the game's module as before;
//                        2            verify: the game's module is the real one; ours is its twin (kind 4 of the comp verify): before the real
//                                     dispatch it runs on COPIES of the four output buffers (decal bits, light bits, visible lights, box
//                                     bits; grouped by buffer, the union of the bound ranges up to 4 MB a binding), after it the real ranges
//                                     and the copies are compared on the GPU word by word (positions, not multisets); the first 8
//                                     dispatches and every DM_VK_NATIVE_WIDEBALLOT_EVERY-th after; a difference is a red line with the key.
// DM_VK_NATIVE_CLUSTER_SKIP=<hex key,...>: keep the game's module for these keys (the census names the keys in force).
// The PC draft of step 5.2 (DM_VK_NATIVE_PCDRAFT: PC shader text from the phone's disk) was never merged; nothing of it is needed here.
#ifndef DM_HLE_ETR_VKN_CLU_H
#define DM_HLE_ETR_VKN_CLU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_CLU_OFF = 0, ETR_CLU_ON = 1, ETR_CLU_VERIFY = 2 };
int etr_vkn_clu_mode(void) __attribute__((weak));   // the switch (read once)
// our words for a bundle key (NULL = none, or the switch is 0 / the key skipped); *n = words. The words are static: copy before editing.
const uint32_t *etr_vkn_clu_words(uint64_t key, size_t *n) __attribute__((weak));
// the set-0 bindings our module of `key` writes (the verify copies and compares them); returns the count (0 = none)
int etr_vkn_clu_outputs(uint64_t key, uint32_t *bindings, int cap) __attribute__((weak));
// hle_etr_vkn_comp.c: what happened (counted for the census)
enum { ETR_CLU_N_BUILT, ETR_CLU_N_TWIN, ETR_CLU_N_FAIL, ETR_CLU_N_DISP, ETR_CLU_N_CMP, ETR_CLU_N_EQ, ETR_CLU_N_NE, ETR_CLU_N_SKIP, ETR_CLU_N_COUNT };
void etr_vkn_clu_note(int what, uint64_t key) __attribute__((weak));
void etr_vkn_clu_census(void) __attribute__((weak));
uint64_t etr_vkn_clu_stat(int what) __attribute__((weak));
void etr_vkn_clu_test_reset(uint64_t alias_key) __attribute__((weak));   // host tests: read the switches again; alias_key (!= 0) = treat it as the bin's key

#ifdef __cplusplus
}
#endif
#endif
