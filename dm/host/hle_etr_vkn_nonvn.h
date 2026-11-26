// [ETERNAL route B] Package 3.4: the path without NVN (hle_etr_vkn_nonvn.c; docs/NATIVE_PLAN_2026-11-25.md stage 3, row 3.4).
#ifndef DM_HLE_ETR_VKN_NONVN_H
#define DM_HLE_ETR_VKN_NONVN_H
#include <stdint.h>
#include "../gfx/vkn/vkn_pool.h"

// Steps of DM_VK_NATIVE_NONVN (a bit mask; all on by default at DM_VK_NATIVE=1; a bit off = that step as before 3.4, for a bisect).
enum {
    ETR_NV_PHYS = 1,      // physical pools of the virtual heaps on OUR exportable memory (dma-buf), not on the translator's AHardwareBuffer chunks
    ETR_NV_ENTRIES = 2,   // the 58 entries still answered by the HLE (state objects, device, queue / window / sync, command memory, pool / tile
                          // setters, MapVirtual) by our functions; the fallbacks of our natives ("a call outside the 26 buffers") by our
                          // counted replacements instead of the HLE functions
    ETR_NV_NOINIT = 4,    // the translator is not initialised (gfx/vulkan/nvn_vk.c: no xbg_game_initialize, its doors count)
    ETR_NV_NOTHREAD = 8,  // the nvn-translate thread is never started (gfx/nvn/hle_nvn.c x_start: a job runs in place and is counted)
    ETR_NV_NODIRTY = 16,  // page watching (gfx/nvn/nvn_dirty.c) never starts (requests refused and counted)
    ETR_NV_ALL = 31
};
// hle_etr_vkn.c etr_vkn_boot at DM_VK_NATIVE=1, before the device and every other reader: reads DM_VK_NATIVE_NONVN, sets the flags of
// nvn_vk.c / hle_nvn.c / nvn_dirty.c. Returns the mask (0 = all off).
int etr_vkn_nonvn_boot(void);
int etr_vkn_nonvn_mask(void);
// hle_etr_vkn.c etr_vkn_after_load at DM_VK_NATIVE=1 (before the game resolves NVN names; after the pools' install: the shared-pool test
// needs vkn_pool_init): registers our functions (ETR_NV_ENTRIES), the physical-pool hooks of hle_nvn.c (ETR_NV_PHYS, after its boot test).
int etr_vkn_nonvn_install(void);
// The 10 s census: "[vkn] no-NVN path (3.4): ... HLE NVN calls since start N, translator thread not started" (red names of what is left).
void etr_vkn_nonvn_census(void);
// hle_etr_vkn_pool.c (2.13 phys_import): the shared pool made for this physical pool (ownership passes to the caller: it releases it);
// NULL = none (not ours, other storage, taken already).
vkn_pool *etr_vkn_nonvn_phys_take(const void *pool, const void *cpu, uint64_t size);
// hle_etr_vkn.c etr_vkn_old (ETR_NV_ENTRIES): the function a native falls back to for entry k (index of hle_etr_vkn_entries.h) instead of
// the HLE's; NULL = keep the HLE's. Counted per entry (BeginRecording / EndRecording: our command-memory bookkeeping, not a fallback).
void *etr_vkn_nonvn_old(int k, const char *name);
// host tests: our function of an entry (NULL = none), the fallback count of an entry
void *etr_vkn_nonvn_fn(const char *name);
uint64_t etr_vkn_nonvn_fallbacks(const char *name);
#endif
