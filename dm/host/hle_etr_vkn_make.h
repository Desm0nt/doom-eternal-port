// [ETERNAL route B] Package 3.1: resource creation without the old HLE (hle_etr_vkn_make.c; docs/NATIVE_PLAN_2026-11-25.md stage 3).
#ifndef DM_HLE_ETR_VKN_MAKE_H
#define DM_HLE_ETR_VKN_MAKE_H
#include <stdint.h>

// Groups of DM_VK_NATIVE_CREATE_MASK (all on by default; a bit off = that group stays on today's HLE functions, for a bisect).
enum {
    ETR_MK_BUILD = 1,    // texture / view / sampler / memory pool / buffer / event builders
    ETR_MK_TEX = 2,      // textures (+ getters, WriteTexels, FlushTexels), texture pools, GetTextureHandle, RegisterFastClearColor
    ETR_MK_SAMP = 4,     // samplers, sampler pools
    ETR_MK_PROG = 8,     // programs
    ETR_MK_POOL = 16,    // memory pools (Initialize / Finalize / Map / GetBufferAddress / GetSize / GetFlags / FlushMappedRange)
    ETR_MK_BUF = 32,     // buffers, events
    ETR_MK_SPARSE = 64,  // virtual pools without the translator's part (hle_nvn.c dm_nvn_sparse_notr; needs ETR_MK_POOL)
    ETR_MK_ALL = 127
};
// hle_etr_vkn.c etr_vkn_after_load at DM_VK_NATIVE=1 (before the game resolves NVN names): reads DM_VK_NATIVE_CREATE (1 default; 0 = the
// HLE as before) and DM_VK_NATIVE_CREATE_MASK, registers our functions. Returns the groups taken (0 = none).
int etr_vkn_make_install(void);
int etr_vkn_make_mask(void);   // the groups taken (0 before install / at CREATE=0)
// The 10 s census (DM_VK_NATIVE=1): "created N of N" per entry against the thunks' own call counts, what still runs on the HLE.
void etr_vkn_make_census(void);
// host tests: the counters (calls answered by our function) of an entry by name, -1 = not one of ours
int64_t etr_vkn_make_calls(const char *name);
#endif
