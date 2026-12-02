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
// [2.13] Engine memory for our draws (hle_etr_vkn_pool.c header): [cpu, cpu+n) -> (buffer, offset). Results: ETR_RES_OURS / _VIRT (bindable),
// else the reason it is not (< 0). etr_vkn_pool_piece also gives the contiguous bytes at cpu (*len <= n: copies / fills go piece by piece);
// etr_vkn_pool_resolve_any wants all n in one piece (_VSPLIT when not). etr_vkn_pool_known: 1 = engine memory the CPU may read (a pool of any
// kind, a virtual range): the copy fallback of the draws. etr_vkn_pool_describe: one phrase for a red line. All lock-free, any thread.
enum { ETR_RES_OURS = 0, ETR_RES_VIRT = 1, ETR_RES_NONE = -1, ETR_RES_WRAPPED = -2, ETR_RES_VUNMAPPED = -3, ETR_RES_VSPLIT = -4, ETR_RES_VPHYS = -5 };
enum { ETR_RES_K_OURS, ETR_RES_K_VIRT, ETR_RES_K_NONE, ETR_RES_K_WRAPPED, ETR_RES_K_VUNMAPPED, ETR_RES_K_VSPLIT, ETR_RES_K_VPHYS, ETR_RES_KINDS };
int etr_vkn_pool_resolve_any(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off);
// [3.3 29.11] A CPU write named by a PHYSICAL pointer (the stream decoders behind TexFlushOnly write a virtual-pool texture's physical pages,
// [img+0x40]) seen from the virtual storage [vcpu, vcpu+vn) it backs: 1 = *off / *len = the part of that storage which shows the written
// bytes [pcpu, pcpu+pn) (byte exact, through our page map), 0 = none of them is mapped there, -1 = vcpu is not in a virtual range we know.
int etr_vkn_pool_virt_written(const void *vcpu, uint64_t vn, const void *pcpu, uint64_t pn, uint64_t *off, uint64_t *len);
int etr_vkn_pool_piece(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len);
int etr_vkn_pool_known(const void *cpu, uint64_t n);
int etr_vkn_pool_describe(const void *cpu, char *buf, size_t n);
// [3.14 26.11] The last runs of engine memory a context resolved: one cache per draw / compute context, used by its recording thread only
// (no lock, no atomic read-modify-write; С5: the uncached lookup was 1.3 us of a draw's index buffer alone). Each entry is a whole pool or a
// run of virtual pages onto one physical piece; the answers are those of the uncached functions above, which also take what the cache
// cannot answer (no pool, unmapped pages, a run whose end it did not see). The cache empties itself when vkn_pool_map_gen() moved (any pool
// made / released, page map changed, virtual range added / removed). c = NULL: the uncached function.
enum { ETR_LK_N = 8 };
typedef struct { uint64_t lo, hi, vend, boff, vbase; VkBuffer buf; int8_t kind, pool, hi_exact; int16_t vslot; } etr_vkn_lk_ent;   // kind ETR_RES_OURS / _WRAPPED / _VIRT; vslot / vbase: a virtual run's range (the map check stamps)
// [5.15з 2.12] last: the entry that answered last (asked first: a draw's lookups mostly fall in the run of the previous one); tc: the cache's own
// counter block (hle_etr_vkn_pool.c's registry: a cached answer counts without a TLS access - one writer, the context's recording thread)
typedef struct etr_vkn_lk { uint64_t gen; uint32_t n, next, last; uint64_t *tc; etr_vkn_lk_ent e[ETR_LK_N]; } etr_vkn_lk;
int etr_vkn_lk_piece(etr_vkn_lk *c, const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len);   // = etr_vkn_pool_piece
int etr_vkn_lk_resolve(etr_vkn_lk *c, const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off);              // = etr_vkn_pool_resolve_any
int etr_vkn_lk_known(etr_vkn_lk *c, const void *cpu, uint64_t n);                                              // = etr_vkn_pool_known
// = vkn_pool_find(cpu, n): 1 = a pool (ours, imported, engine-own) holds [cpu, cpu + n): its range and whether it lacks a buffer; 0 = none
int etr_vkn_lk_pool(etr_vkn_lk *c, const void *cpu, uint64_t n, uint64_t *lo, uint64_t *hi, int *wrapped);
void etr_vkn_lk_reset(etr_vkn_lk *c);
// since start, all caches; vcmp / vmis: =2 (etr_vkn_lk_set_verify) answers compared with the uncached lookup / that differed (the uncached one is used)
void etr_vkn_lk_stats(uint64_t *hits, uint64_t *misses, uint64_t *flushes, uint64_t *splits, uint64_t *vcmp, uint64_t *vmis);
void etr_vkn_lk_set_verify(int on);
#endif
