// [ETERNAL route B] Memory pools, the game side (hle_etr_vkn_pool.c; plan 3.5, package 1.3). The pools themselves: dm/gfx/vkn/vkn_pool.h.
#ifndef DM_HLE_ETR_VKN_POOL_H
#define DM_HLE_ETR_VKN_POOL_H
#include <stddef.h>
#include <stdint.h>
#include "../gfx/vkn/vkn_pool.h"

// DM_VK_NATIVE_POOL as decided at install: 0 off, 1 on, 2 on + verify. 0 before the install and whenever DM_VK_NATIVE is 0.
int etr_vkn_pool_level(void);
// hle_etr_vkn.c etr_vkn_after_load (mode != 0), once: reads the switches, the memory policy and its self-tests, the hook on the pool
// creator 0x338cefc, the two storage frees of 0x33957b0, the alongside wrappers of nvnMemoryPool{Initialize, Finalize, MapVirtual,
// FlushMappedRange}. Nothing is patched unless every site holds the expected words.
void etr_vkn_pool_install(uint8_t *main_base, uint64_t main_size, uint64_t text_end);
// hle_etr_vkn.c census thread (every 10 s): a line when the counts changed; due frees.
void etr_vkn_pool_census(void);

// For the packages after 1.3 (textures 1.5, draws 2.x): every live pool by the engine's 16-bit pool number or by its NVNmemoryPool
// object - ours (Vulkan memory: buf != 0) or wrapped (engine memory: types 4-7, refused ones; buf == 0) - and the page map of a
// virtual pool. NULL = none / not yet.
vkn_pool *etr_vkn_pool_by_id(uint32_t id);
vkn_pool *etr_vkn_pool_of(const void *nvn_pool);
vkn_vpool *etr_vkn_vpool_of(const void *nvn_pool);
// [1.5] The engine's pool type (0-7) of a pool by its NVNmemoryPool object; 8 = a virtual pool the creator did not number; -1 = unknown.
int etr_vkn_pool_type_of(const void *nvn_pool);

// The hooks themselves (also the host test's doors). create: what 0x338cefc(size, align, type) returns; storage_free: the engine's
// allocator free of a pool's storage (x1) at the two sites of 0x33957b0.
uint32_t etr_vkn_pool_create_hook(uint64_t size, uint32_t align, int32_t type);
void etr_vkn_pool_storage_free_hook(void *x0_unused, void *storage);
// Host tests: the original 0x338cefc (the trampoline on aarch64).
void etr_vkn_pool_set_original(uint32_t (*orig)(uint64_t size, uint32_t align, int32_t type));
// [pool fix 25.11] The use (VKN_PU_*) of a pool type with these NVN pool flags; -1 = the engine keeps it (virtual, physical, shader
// code). 0x12 readback, 0x24 / 0x14 signalled, 0x22 / 0xa2 stream (textures and render targets live in 0xa2), CPU_NO_ACCESS device.
int etr_vkn_pool_use_of_flags(uint32_t nvn_flags);
#endif
