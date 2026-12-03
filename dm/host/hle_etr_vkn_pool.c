// [ETERNAL route B] Memory pools, the game side (plan 3.5, package 1.3; docs/native/ETR-MAP-1.md 4). main = main.raw of update v983040.
// Switch DM_VK_NATIVE_POOL (read only when DM_VK_NATIVE != 0; default 1 there): 0 off, 1 on, 2 on + verify (below).
//
// The pool creator 0x338cefc(size x0, align w1, type w2) -> pool number (u16 in w0) [бин]: pops a number off the free list
// (head G_78e4508, 16-byte entries at [G_78e4510]: word 0 = next free), allocates the storage itself (G_80cf5c0->vtbl+0x28, tag 0xbb,
// 4 KB pages; none for type 7, +0x400 for type 4), fills an NVN builder (SetDefaults / SetDevice [G_76af1c8] / SetFlags (table
// 0x7964540[type]) / SetStorage), allocates the 0x100-byte NVNmemoryPool from the same allocator, nvnMemoryPoolInitialize, and stores
// the object at G_78e4518 + id * 8. Calling it and replacing the storage would allocate the storage twice (Р7), so the hook REPLACES
// the function for the types route B takes (DM_VK_NATIVE_POOL_TYPES; default 0xf = types 0-3, 0x7 at DM_VK_NATIVE=2, see below):
//   the same free-list pop, storage = the mapping of our Vulkan memory (dm/gfx/vkn/vkn_pool.c: one VkDeviceMemory + one VkBuffer a
//   pool, the memory type by the use the pool type's NVN flags give (use_of_flags): type 0 (0x12) readback, 1 (0x24) signalled,
//   2 (0x22) and 3 (0xa2) stream), the same builder calls through the game's own NVN slots, the same object allocation and registry
//   store. Every other type, and a pool our memory refuses (no type, allocation limit, mapping above 2^40, ...), goes to the original
//   (a trampoline over the relocated prologue).
//   [pool fix 25.11] Type 3 (CPU_UNCACHED | GPU_CACHED | COMPRESSIBLE) is where the engine keeps textures and render targets
//   (idNVNMemoryAllocator "GPU_C_CPU_UC_COMPRESSIBLE": 118 of the 252 pools of the f19 run, ETR-MAP-1 4.2 named only the queue and
//   ZCull buffers), CPU-written like type 2. 1.3 gave it GPU-only "device" memory (write-combined, not host-cached on Turnip: type 0
//   flags 0x7), the only pool memory of =2 that was not what the old path's zero-copy imports its chunks as (host-visible, coherent,
//   cached: type 1 0xf, PERF-E12). The f19 run (=2 + POOL=2: the 3D scene as scattered squares) read textures from it at 24.6 ms a
//   frame (3.2 at POOL=0).
// The storage is freed by 0x33957b0 (two sites, after nvnMemoryPoolMap + nvnMemoryPoolFinalize + the object's free): both storage
// frees are re-pointed at a hook that releases OUR memory (deferred: vkn_pool_release) and passes everything else to the engine's
// allocator - the engine must never free a pointer it did not allocate.
// Alongside wrappers (hle_etr_vkn.c etr_vkn_alongside, the HLE entry runs first):
//   nvnMemoryPoolInitialize   a pool not made by our hook is wrapped (vkn_pool_wrap: lookups, page-map target); a virtual one
//                             (flags 0x200: 0x3396974 calls Initialize itself) gets our page map (vkn_vpool);
//   nvnMemoryPoolFinalize     wrapped -> released; virtual -> its page map goes; ours -> marked (the storage free follows);
//   nvnMemoryPoolMapVirtual   every request {physical pool, poff, voff, size} into the page map (the Switch GPU MMU);
//   nvnMemoryPoolFlushMappedRange  vkFlushMappedMemoryRanges on a non-coherent type (installed only when a used type is not
//                             coherent, or with verify: the engine signals only types 1 and 5, ETR-MAP-1 4.3).
// Coexistence with the old path at DM_VK_NATIVE=2 (it still draws): the HLE's nvnMemoryPoolInitialize sees our storage pointer as any
// storage; the translator's zero-copy (xbg_game.cpp zc::map_pool) asks vkn_pool_borrow first and binds OUR memory in place (a VkBuffer
// over our VkDeviceMemory per 64 MB chunk, no AHardwareBuffer import, no copy, no MAP_FIXED over the range); its copy path, the dirty
// tracker (mprotect of pool pages: self-tested) and the HLE read the same pointer. Physical / virtual pools (types 6 / 7) stay the
// HLE's (memfd / AHB aliases): our page map only follows their mappings at this stage.
// [pool fix 25.11] What =2 shares with the old path (it draws there, so its memory must stay what it was built and tested on):
//   - a use whose memory type is not host-visible + coherent + cached (the old zero-copy's memory) keeps the engine's memory for its
//     pool types (logged at boot; every use on Mali / PowerVR, none on Adreno); DM_VK_NATIVE_POOL_SHARE=1 shares it anyway (A/B);
//   - type 3 (textures, render targets) keeps the engine's memory by default (DM_VK_NATIVE_POOL_TYPES 0x7 at =2): texture storage
//     belongs to package 1.5 and stage 2; DM_VK_NATIVE_POOL_TYPES=0xf shares it with the corrected memory type (A/B);
//   - nothing left to take: the creator and the storage frees are not patched (the alongside wrappers and the page map still run).
// Verify (DM_VK_NATIVE_POOL=2): per pool of ours the HLE's GetBufferAddress / Map / GetSize / GetFlags against our pointer, size and
// the type's flags; the translator's zero-copy chunk at the pool (xbg_zc_probe): our memory = adopted, none = its copy path, another
// memory = a MISMATCH (something mapped over our pool); the storage free comes after Finalize and at the pool's start; per
// MapVirtual request our page map against the request and the HLE's virtual host range against the physical pages (first 64 bytes of
// up to 4 pages, right after the mapping; unmapped pages read zero). Every mismatch is a red line (the first 16) and counted.
// [pool fix 2, 26.11] DM_VK_NATIVE_POOL_PLACE (default 1; 0 = the old placement): a pool we take is mapped at the address the engine's own
// allocator gives it. The hook first takes the storage from G_80cf5c0->vtbl+0x28 exactly as 0x338cefc does (size and alignment rounded to
// 4 KB, tag 0xbb, w3 = w5 = 0), then maps our VkDeviceMemory over those pages (VK_EXT_map_memory_placed, MAP_FIXED, as the old path's
// zero-copy maps its AHardwareBuffer over guest storage); the storage free takes our mapping away (private zero pages back, race-free) and
// hands the address to the engine's free. Why: at =2 + POOL=2 with type 2 taken the 3D scene was scattered squares (f20) although the
// creator is replaced exactly (0x338cefc disassembled: free-list pop, storage, builder, 0x100 object, Initialize, registry - nothing else;
// every engine user of the pools goes through the registry + nvnMemoryPoolMap / GetBufferAddress) and the HLE / translator treat our chunks
// like their own (same flags, sizes, offsets, zero-copy adoption, verify clean). What still differed is WHERE the pools live: the engine's
// storage is in the guest alias region (0x11c..-0x12.. in f20), vkMapMemory put ours at 0x7a..-0x7e.., and the old path holds heuristics on
// the raw values (ubo_storage's "ubo-size" took word+2 = the low half of the next pointer: 0x00cd2000 passed as a 13 MB size with our
// addresses, never with the alias region's 0xc..-0xf.. low halves). With the engine's own addresses a run is what POOL=0 sees, address for
// address. The device must enable the extension (android/vulkan_present.cpp, dm_vk_map_placed) and vkn_pool_init must find a placed mapping
// exactly the allocation's pages long; else, and for a pool the placement refuses, the old placement (logged).
// [pool fix 2] At the first census (the game running, fault hooks in place) a dirty-tracker self-test runs once on our pool memory and on
// anonymous memory: protect, then a direct write, a read-then-write, a libc memcpy, a first touch after the protect, an untouched block;
// one line says which writes the tracker saw (the old path re-uploads textures only for pages it saw written).
// [pool fix 2, bisect 26.11] fast21 (placed, self-test 63 / 63) still drew the squares, pixel-identical. Two switches, default off:
//   DM_VK_NATIVE_POOL_LEND=0      the old path does not adopt our memory: vkn_pool_borrow answers 0, so its zero-copy imports an AHardwareBuffer,
//                                 copies the pool's bytes and maps it over the range (MAP_FIXED, as for the engine's pools); our VkDeviceMemory
//                                 stays orphaned under it (=2: nobody of ours draws from it); the storage free takes the range back as before
//                                 (placed: reserve + private pages; else the memory is freed later, the address was ours). Verify: the chunk
//                                 there is "foreign" by design (counted, no red line).
//   DM_VK_NATIVE_POOL_HOOKONLY=1  the whole replacement path (free-list pop, builder through the game's slots, Initialize under t_creating,
//                                 registry, record) on the engine allocator's storage (as 0x338cefc takes it): no Vulkan memory, nothing to
//                                 borrow; the old path maps it as an engine pool, the storage free goes to the engine.
// [pool fix 2, cause 26.11] fast23: DM_VK_NATIVE_POOL_EXPORT=1 drew the menu clean (adopted 95, placed), the default squares: the old path cannot use
// KGSL's own GPU memory (Turnip IOCTL_KGSL_GPUMEM_ALLOC_ID, IOCOHERENT | WRITEBACK or WRITECOMBINE) as its zero-copy memory, while the same pools
// allocated exportable as a dma-buf (Turnip: a dma-heap buffer, IOCTL_KGSL_GPUOBJ_IMPORT, the kind of memory its own AHardwareBuffer imports are)
// work. DM_VK_NATIVE_POOL_EXPORT is therefore on by default where the device has VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf
// (android/vulkan_present.cpp, dm_vk_pool_export); 0 = KGSL's own memory (A/B). If the pool memory init refuses exportable memory, it runs again
// without it (red line).
// Other switches: DM_VK_NATIVE_POOL_CACHED (0 / 1: stream pools write-combined / cached, default by family, DM_GFX_SIM_GPU counts),
// DM_VK_NATIVE_POOL_SELFTEST (3 default: 2 + the second-buffer test of KB ADR-09 below; 2 CPU + GPU copy / fill at boot; 1 CPU only; 0 none),
// DM_VK_NATIVE_POOL_TYPES (mask of pool types taken),
// DM_VK_NATIVE_POOL_SHARE (=2 only: 0 default as above, 1 share every taken use whatever its memory).
// [2.13 26.11] Engine memory a draw can bind (С4/1: 2.88 M draws dropped for "index buffer in no pool", the copies of the stream uploads all
// dropped). The engine keeps streamed geometry in VIRTUAL pools (type 7: buffers of usage 3, the usage -> type table 0x500a7b0 = [2, 2, 1, 7];
// the 4 virtual pools of the menu: 352 + 20 + 44 + 384 MB of address range). Their pages are PHYSICAL pools (flags 0x10c, 8 MB each) that the
// sparse heap 0x3396974 makes itself - SetStorage on its own committed range + nvnMemoryPoolInitialize, NOT through 0x338cefc (that is why
// "engine-own 67" exceeded "original path 15": 52 of them) - and maps with MapVirtual. A draw names the virtual pool's address (the HLE's host
// range, hle_nvn.c vpool_init), which no pool of ours covered. Now (DM_VK_NATIVE_POOL_VIRT, default 1 at =1):
//   - a virtual pool registers its host range [GetBufferAddress, +size) next to its page map (vkn_vpool);
//   - a physical pool the HLE put on ONE AHardwareBuffer chunk (DM_GFX_ZC_VIRTUAL: the dma-buf the HLE aliases into the virtual ranges) is
//     imported - the same pages, our VkBuffer over them (vkn_pool_import_fd); a physical pool on a memfd (zero-copy off / refused) stays wrapped;
//   - etr_vkn_pool_resolve_any: our pools, then a virtual range through the page map -> the physical pool's buffer when the range is one piece
//     of one imported pool; etr_vkn_pool_piece gives the contiguous part (copies and fills go piece by piece); the reason when it cannot
//     (no pool, engine-own pool without a buffer, unmapped virtual page, split over two pieces, physical pool without a buffer);
//   - etr_vkn_pool_known: CPU-readable engine memory (a wrapped pool or a virtual range), for the draws' copy fallback (indices / vertices /
//     uniform blocks copied into the ring at record time, counted).
// [2.11 26.11] Pool memory by GPU family and the second-buffer self-test (plan row 2.11). The default memory kind is the same rule on every
// family: exportable dma-buf memory where the device enabled VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf (dm_vk_pool_export),
// else the driver's own memory; the boot self-test decides per device. DM_VK_NATIVE_POOL_SELFTEST=3 (default) adds to the CPU / copy test
// what the squares needed: the CPU writes through the pool mapping and the GPU reads through a SECOND VkBuffer over the same memory (a copy,
// a uniform block, a storage buffer; 4 rounds with CPU rewrites; dm/gfx/vkn/vkn_pool_st.c). A type that fails is dropped (the next candidate
// of its use is tested: "other memory type"); when any type failed and the device offers the other memory kind, the whole init runs again
// with it (export <-> the driver's own) and the kind with more pool uses on (then fewer failed types) is kept - red lines say which.
// DM_VK_NATIVE_POOL_FALLBACK=0, or DM_VK_NATIVE_POOL_EXPORT set explicitly (an A/B): no kind switch (the types are still dropped). One line
// "pools: self-test" says the result.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pool.h"
#include "../gfx/vkn/vkn_policy.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_pool.h"
#include "hle_etr_vkn_nvnd.h"   // [7.3 3.12] ETR_NU: the census of route B's calls into the HLE NVN code
#include "hle_etr_vkn_ghost.h"   // [fast33] the ghost's storage watch (weak)
int etr_vkn_ghost_pool(int ev, const void *lo, uint64_t size) __attribute__((weak));
#include "hle_etr_vkn_stack.h"
#include "../gfx/vkn/vkn_tcnt.h"   // [3.14] per-thread counters

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum {
    A_CREATE = 0x338cefc, A_FREE1 = 0x3395a40, A_FREE2 = 0x3395ca0,
    G_FREE_HEAD = 0x78e4508, G_FREE_ENT = 0x78e4510, G_REG = 0x78e4518, G_ALLOC = 0x80cf5c0, G_DEVICE = 0x76af1c8,
    S_SETDEFAULTS = 0x76af4f0, S_SETDEVICE = 0x76af4e8, S_SETFLAGS = 0x76af500, S_SETSTORAGE = 0x76af4f8, S_INIT = 0x76af528,
    S_MAP = 0x76af540, S_ADDR = 0x76af1c0, S_SIZE = 0x76af560, S_FLAGS = 0x76af568,
    G_FLAGS_GUARD = 0x7964538, G_FLAGS = 0x7964540, R_FLAGS_LO = 0x500fe40, R_FLAGS_HI = 0x500b820,
    NVN_POOL_VIRTUAL = 0x200, NVN_POOL_PHYSICAL = 0x100, IDS = 1 << 16, RECS = 1 << 13
};
// the words the hook sites must hold (this build), and what goes there
static const uint32_t k_create_orig[4] = {0xd10203ff, 0xa9047bfd, 0x910103fd, 0xa9055ff8};   // sub sp,#0x80; stp x29,x30,[sp,#0x40]; add x29,sp,#0x40; stp x24,x23,[sp,#0x50]
static const uint32_t k_free1_orig[7] = {0xd00269c8, 0xf942e100, 0xf9400008, 0xf9402508, 0xf9400be1, 0x52800202, 0xd63f0100};   // adrp x8; ldr x0,[x8,#0x5c0]; ldr x8,[x0]; ldr x8,[x8,#0x48]; ldr x1,[sp,#0x10]; mov w2,#0x10; blr x8
static const uint32_t k_free2_orig[8] = {0xf942e300, 0xaa1503e1, 0x52800202, 0xf9400008, 0xf9402508, 0x92407e74, 0xd360be73, 0xd63f0100};   // ldr x0,[x24,#0x5c0]; mov x1,x21; mov w2,#0x10; ldr x8,[x0]; ldr x8,[x8,#0x48]; and x20,x19,#0xffffffff; ubfx x19,x19,#32,#16; blr x8
// [pool fix 25.11] the use of a pool type, from its NVN flags (the table 0x7964540: 0x12 0x24 0x22 0xa2 0x62 0x14 0x10c 0x221)
enum { F_CPU_NO_ACCESS = 0x1, F_CPU_CACHED = 0x4, F_GPU_UNCACHED = 0x10, F_SHADER_CODE = 0x40, F_COMPRESSIBLE = 0x80 };
int etr_vkn_pool_use_of_flags(uint32_t f) {
    if (f & (NVN_POOL_VIRTUAL | NVN_POOL_PHYSICAL | F_SHADER_CODE)) return -1;   // page map / shader code: the engine's (types 4, 6, 7)
    if (f & F_CPU_NO_ACCESS) return VKN_PU_DEVICE;                                // GPU-only data
    if (f & F_CPU_CACHED) return VKN_PU_SIGNALLED;                                // 0x24, 0x14: the engine flushes what it writes
    if (f & F_GPU_UNCACHED) return VKN_PU_READBACK;                               // 0x12: reports, events, time queries
    return VKN_PU_STREAM;                                                         // 0x22, 0xa2: the CPU writes, no signal (textures too)
}

static uint8_t *g_base; static int g_level, g_installed; static uint32_t g_types = 0xf;
static int g_place;   // [pool fix 2] DM_VK_NATIVE_POOL_PLACE and the device / vkn_pool allow it
static int g_lend = 1, g_hookonly;   // [pool fix 2, bisect] DM_VK_NATIVE_POOL_LEND, DM_VK_NATIVE_POOL_HOOKONLY
static int g_use[8] = {-1, -1, -1, -1, -1, -1, -1, -1};   // use of each pool type (install)
static uint32_t g_use_off, g_taken;                        // uses kept on the engine's memory at =2; the types the hook takes
static uint32_t (*g_orig)(uint64_t, uint32_t, int32_t);
int etr_vkn_pool_level(void) { return g_level; }
void etr_vkn_pool_set_original(uint32_t (*orig)(uint64_t, uint32_t, int32_t)) { g_orig = orig; }

// ---- the game's NVN slots and allocator ----
#define SLOT(a) (*(void *const *)(g_base + (a)))
typedef void (*fn_b)(void *); typedef void (*fn_bp)(void *, void *); typedef void (*fn_bi)(void *, int); typedef void (*fn_bps)(void *, void *, size_t);
typedef uint8_t (*fn_init)(void *, const void *); typedef void *(*fn_map)(const void *); typedef uint64_t (*fn_u64)(const void *); typedef int (*fn_flags)(const void *);
typedef void (*fn_fini)(void *); typedef uint8_t (*fn_mapv)(void *, int, const void *); typedef void (*fn_flush)(const void *, ptrdiff_t, size_t);
typedef void *(*fn_alloc)(void *self, uint64_t size, uint32_t tag, uint32_t zero, uint32_t align, int32_t w5);
typedef void (*fn_free)(void *self, void *p, uint32_t w2);
static void *eng_alloc(uint64_t size, uint32_t align, int32_t w5) {
    void *a = *(void **)(g_base + G_ALLOC); return ((fn_alloc)(*(void ***)a)[0x28 / 8])(a, size, 0xbb, 0, align, w5);
}
static void eng_free(void *p) { void *a = *(void **)(g_base + G_ALLOC); ((fn_free)(*(void ***)a)[0x48 / 8])(a, p, 0x10); }
// [pool fix 2] the storage as 0x338cefc takes it (0x338cf64..0x338cf88: size and alignment rounded to 4 KB, tag 0xbb, w3 = 0, w5 = 0)
static void *eng_take(void *ctx, uint64_t bytes, uint64_t align) { (void)ctx; return eng_alloc(bytes, (uint32_t)align, 0); }
static void eng_give(void *ctx, void *at) { (void)ctx; eng_free(at); }
// [pool fix 2] our pool goes; a placed one's address (taken from the engine's allocator) goes back there after the mapping is gone
static void release_ours(vkn_pool *vp) { void *at = vp && vp->placed == 1 ? vp->cpu : NULL; vkn_pool_release(vp); if (at) eng_free(at); }
static uint32_t type_flags(int32_t type) {   // the table 0x7964540 (static init guard at 0x7964538), else its initialisers in .rodata
    uint32_t t[8];
    if (__atomic_load_n(g_base + G_FLAGS_GUARD, __ATOMIC_ACQUIRE) & 1) memcpy(t, g_base + G_FLAGS, sizeof t);
    else { memcpy(t, g_base + R_FLAGS_LO, 16); memcpy(t + 4, g_base + R_FLAGS_HI, 16); }
    return t[type & 7];
}

// ---- records: NVNmemoryPool object -> ours / wrapped / virtual (open addressing, backward-shift deletion, one mutex) ----
typedef struct prec { const void *obj; vkn_pool *vp; vkn_vpool *vv; uint32_t id, flags; int8_t type; uint8_t ours, finalized; } prec;
static prec g_rec[RECS]; static uint32_t g_nrec; static const void *g_id_obj[IDS];
static pthread_mutex_t g_rec_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t rh(const void *o) { return (uint32_t)(((uint64_t)(uintptr_t)o >> 4) * 0x9e3779b97f4a7c15ull >> 51); }   // 13 bits
static int rec_find(const void *o) { for (uint32_t i = rh(o), k = 0; k < RECS; k++, i = (i + 1) & (RECS - 1)) { if (!g_rec[i].obj) return -1; if (g_rec[i].obj == o) return (int)i; } return -1; }
static prec *rec_put(const void *o) {   // under g_rec_mu; NULL = full
    const int f = rec_find(o); if (f >= 0) return &g_rec[f];
    if (g_nrec >= RECS * 3 / 4) return NULL;
    uint32_t i = rh(o); while (g_rec[i].obj) i = (i + 1) & (RECS - 1);
    memset(&g_rec[i], 0, sizeof g_rec[i]); g_rec[i].obj = o; g_rec[i].type = -1; g_rec[i].id = ~0u; g_nrec++;
    return &g_rec[i];
}
static void rec_del(const void *o) {   // under g_rec_mu
    int i = rec_find(o); if (i < 0) return;
    if (g_rec[i].id < IDS && g_id_obj[g_rec[i].id] == o) g_id_obj[g_rec[i].id] = NULL;
    g_rec[i].obj = NULL; g_nrec--;
    for (uint32_t j = ((uint32_t)i + 1) & (RECS - 1); g_rec[j].obj; j = (j + 1) & (RECS - 1)) {   // backward shift
        const uint32_t h = rh(g_rec[j].obj);
        if (((j - h) & (RECS - 1)) >= ((j - (uint32_t)i) & (RECS - 1))) { g_rec[i] = g_rec[j]; g_rec[j].obj = NULL; i = (int)j; }
    }
}
static int rec_get(const void *o, prec *out) { pthread_mutex_lock(&g_rec_mu); const int i = rec_find(o); if (i >= 0) *out = g_rec[i]; pthread_mutex_unlock(&g_rec_mu); return i >= 0; }
vkn_pool *etr_vkn_pool_of(const void *o) { prec r; return o && rec_get(o, &r) ? r.vp : NULL; }
vkn_vpool *etr_vkn_vpool_of(const void *o) { prec r; return o && rec_get(o, &r) ? r.vv : NULL; }
int etr_vkn_pool_type_of(const void *o) { prec r; if (!o || !rec_get(o, &r)) return -1; return r.type >= 0 ? r.type : (r.flags & NVN_POOL_VIRTUAL) ? 8 : -1; }   // [1.5]
vkn_pool *etr_vkn_pool_by_id(uint32_t id) {
    if (id >= IDS) return NULL;
    pthread_mutex_lock(&g_rec_mu); const void *o = g_id_obj[id]; const int i = o ? rec_find(o) : -1; vkn_pool *p = i >= 0 ? g_rec[i].vp : NULL; pthread_mutex_unlock(&g_rec_mu);
    return p;
}

// ---- counters ----
static _Atomic uint64_t c_ours, c_orig, c_refused, c_storage_frees, c_engine_frees, c_unknown_phys, c_vmap_refused, c_vmap_reqs, c_flush_ours;
static _Atomic uint64_t c_vchecks, c_vmis, c_adopted, c_copypath, c_by_type[8];
static _Atomic uint64_t c_placed, c_place_refused, c_place_size;
static _Atomic uint64_t c_hookonly, c_not_lent;   // [pool fix 2, bisect] pools made on the engine's storage by the hook / verify: our pool under a foreign chunk (LEND=0)   // [pool fix 2] pools at the engine's address / placement refused (old placement) / room != size
static void vmis(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void vmis(const char *fmt, ...) {
    const uint64_t n = atomic_fetch_add(&c_vmis, 1);
    if (n >= 16) return;
    char b[512]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    LOG(RED "[vkn] pool verify MISMATCH: %s", b);
}
int xbg_zc_probe(const void *p, size_t n, VkDeviceMemory *mem) __attribute__((weak));
extern int dm_vk_cond_render __attribute__((weak));   // [2.6] android/vulkan_present.cpp: VK_EXT_conditional_rendering enabled
extern int dm_vk_bda_vkn __attribute__((weak));   // [3.15б] android/vulkan_present.cpp: bufferDeviceAddress enabled for route B's compute cull
extern int dm_vk_bda __attribute__((weak)), dm_vk_desc_buf __attribute__((weak)), dm_vk_map_placed __attribute__((weak)), dm_vk_pool_export __attribute__((weak));   // [bisect] dm_vk_pool_export: dma-buf export extensions on the device for DM_VK_NATIVE_POOL_EXPORT   // [pool fix 2] dm_vk_map_placed: VK_EXT_map_memory_placed on the device   // android/vulkan_present.cpp: bufferDeviceAddress enabled on the device   // xbg_game.cpp: 1 = a zero-copy chunk holds p (its memory), 0 none, -1 off

// ---- the creator ----
static __thread const void *t_creating;
static uint32_t original(uint64_t size, uint32_t align, int32_t type) {   // the engine's own path; its pool gets its number in the records
    atomic_fetch_add(&c_orig, 1);
    const uint32_t r = g_orig ? g_orig(size, align, type) : 0xffff;
    if (r < 0xffff && type >= 0 && type < 8) {
        void *o = *(void **)(g_base + G_REG + (uint64_t)r * 8);
        pthread_mutex_lock(&g_rec_mu); prec *p = o ? rec_put(o) : NULL; if (p) { p->id = r; p->type = (int8_t)type; g_id_obj[r] = o; } pthread_mutex_unlock(&g_rec_mu);
    }
    return r;
}
void *etr_vkn_direct_hook(void *hook) __attribute__((weak));   // [1.1b 27.11] hle_etr_vkn_direct.c
uint32_t etr_vkn_pool_create_hook(uint64_t size, uint32_t align, int32_t type) {
    ETR_VKN_CALLER_SCOPE();   // [1.1b 27.11] the game's call site when it calls us directly (DM_VK_NATIVE_DIRECT=1)
    const int use = type >= 0 && type < 8 && (g_taken >> type & 1) ? g_use[type] : -1;   // g_taken: the mask, the use, the =2 rule (install)
    int32_t *head = (int32_t *)(g_base + G_FREE_HEAD);
    const int32_t id = *head;
    if (use < 0 || vkn_pool_use_type(use) < 0 || id < 0 || id >= IDS) return original(size, align, type);   // not ours, or the original's own odd paths (an empty list = its fatal)
    uint8_t *ent = *(uint8_t **)(g_base + G_FREE_ENT) + (uint64_t)id * 16;
    const int32_t next = *(int32_t *)ent; const uint16_t low = *(uint16_t *)ent;
    *head = next; *(uint16_t *)ent = 0;   // as 0x338cf3c..0x338cf44
    const uint64_t sz = (size + 0xfff) & ~0xfffull;
    const char *why = NULL;
    if (g_hookonly) {   // [pool fix 2, bisect] DM_VK_NATIVE_POOL_HOOKONLY=1: our path, the engine allocator's storage (0x338cf64..0x338cf88), then the object
        void *st = eng_alloc(sz, (align + 0xfffu) & ~0xfffu, 0), *ob = st ? eng_alloc(0x100, 0x10, -1) : NULL;
        if (!st || !ob) { if (st) eng_free(st); *(uint16_t *)ent = low; *(int32_t *)ent = next; *head = id; return original(size, align, type); }
        uint8_t hb[128] __attribute__((aligned(16)));
        const uint32_t hf = type_flags(type);
        ((fn_b)SLOT(S_SETDEFAULTS))(hb);
        ((fn_bp)SLOT(S_SETDEVICE))(hb, *(void **)(g_base + G_DEVICE));
        ((fn_bi)SLOT(S_SETFLAGS))(hb, (int)hf);
        ((fn_bps)SLOT(S_SETSTORAGE))(hb, st, (size_t)sz);
        t_creating = ob;
        const uint8_t hok = ((fn_init)SLOT(S_INIT))(ob, hb);
        t_creating = NULL;
        if (!hok) { eng_free(ob); eng_free(st); *(uint16_t *)ent = low; *(int32_t *)ent = next; *head = id; return original(size, align, type); }
        *(void **)(g_base + G_REG + (uint64_t)(id & 0xffff) * 8) = ob;
        pthread_mutex_lock(&g_rec_mu);
        prec *hr = rec_put(ob);
        if (hr) { hr->vp = NULL; hr->id = (uint32_t)id; hr->type = (int8_t)type; hr->ours = 0; hr->flags = hf; g_id_obj[id] = ob; }   // (ours 0: Finalize drops the record)
        pthread_mutex_unlock(&g_rec_mu);
        const uint64_t hn = atomic_fetch_add(&c_hookonly, 1);
        if (hn < 16) LOG("[vkn] pool #%d type %d %.2f MB align %#x: DM_VK_NATIVE_POOL_HOOKONLY=1: our creator path on the engine's storage %p, caller main+%#llx", id, type,
                         sz / 1048576.0, align, st, (unsigned long long)(etr_vkn_caller() - (uint64_t)(uintptr_t)g_base));
        return (uint32_t)id;
    }
    vkn_pool *vp = NULL;
    if (g_place) {   // [pool fix 2] at the engine's own storage address
        const char *pw = NULL;
        vp = vkn_pool_create_placed(sz, (align + 0xfffu) & ~0xfffu, use, (uint64_t)id, eng_take, eng_give, NULL, &pw);
        if (vp) { atomic_fetch_add(&c_placed, 1); if (vp->room != sz) atomic_fetch_add(&c_place_size, 1); }
        else if (atomic_fetch_add(&c_place_refused, 1) < 8) LOG(RED "[vkn] pool type %d (%.2f MB): placement at the engine's address refused (%s): our memory mapped anywhere (the old placement)", type, sz / 1048576.0, pw);
    }
    if (!vp) vp = vkn_pool_create(sz, (align + 0xfffu) & ~0xfffu, use, (uint64_t)id, &why);
    void *obj = NULL;
    if (vp) obj = eng_alloc(0x100, 0x10, -1);
    if (!vp || !obj) {
        if (vp) release_ours(vp);
        *(uint16_t *)ent = low; *(int32_t *)ent = next; *head = id;   // the number back on the list, as it was
        const uint64_t n = atomic_fetch_add(&c_refused, 1);
        if (n < 8) LOG(RED "[vkn] pool type %d (%.1f MB): %s: the engine's own memory (original path)", type, sz / 1048576.0, vp ? "no pool object" : why);
        return original(size, align, type);
    }
    uint8_t b[128] __attribute__((aligned(16)));   // the game's builder is 0x40 bytes (sp..sp+0x40 in 0x338cefc)
    const uint32_t flags = type_flags(type);
    ((fn_b)SLOT(S_SETDEFAULTS))(b);
    ((fn_bp)SLOT(S_SETDEVICE))(b, *(void **)(g_base + G_DEVICE));
    ((fn_bi)SLOT(S_SETFLAGS))(b, (int)flags);
    ((fn_bps)SLOT(S_SETSTORAGE))(b, vp->cpu, (size_t)sz);
    t_creating = obj;
    const uint8_t ok = ((fn_init)SLOT(S_INIT))(obj, b);
    t_creating = NULL;
    if (!ok) {   // the original stops the game here (0x338d0dc); give it the same chance: undo and let it run
        LOG(RED "[vkn] pool type %d (%.1f MB): nvnMemoryPoolInitialize refused our storage %p: original path", type, sz / 1048576.0, (void *)vp->cpu);
        eng_free(obj); release_ours(vp);
        *(uint16_t *)ent = low; *(int32_t *)ent = next; *head = id;
        return original(size, align, type);
    }
    *(void **)(g_base + G_REG + (uint64_t)(id & 0xffff) * 8) = obj;
    pthread_mutex_lock(&g_rec_mu);
    prec *r = rec_put(obj);
    if (r) { r->vp = vp; r->id = (uint32_t)id; r->type = (int8_t)type; r->ours = 1; r->flags = flags; g_id_obj[id] = obj; }
    pthread_mutex_unlock(&g_rec_mu);
    if (etr_vkn_ghost_pool && vp) etr_vkn_ghost_pool(ETR_GW_POOL_INIT, vp->cpu, vp->size);   // [fast33]
    if (!r) LOG(RED "[vkn] pool record table full: pool #%d is ours but not findable by object (its storage free still is)", id);
    const uint64_t n = atomic_fetch_add(&c_ours, 1); atomic_fetch_add(&c_by_type[type], 1);
    if (n < 16) LOG("[vkn] pool #%d type %d (%s) %.2f MB align %#x: our memory %p (Vulkan type %u, %s, %s), caller main+%#llx", id, type, vkn_pool_use_name(use),
                    sz / 1048576.0, align, (void *)vp->cpu, vp->mtype, vp->coherent ? "coherent" : "flushed", vp->placed == 1 ? "at the engine's address" : "mapped anywhere",
                    (unsigned long long)(etr_vkn_caller() - (uint64_t)(uintptr_t)g_base));
    if (g_level >= 2) {   // verify: the HLE's view of the pool, the translator's zero-copy chunk
        atomic_fetch_add(&c_vchecks, 1);
        const uint64_t a = ((fn_u64)SLOT(S_ADDR))(obj), sz2 = ((fn_u64)SLOT(S_SIZE))(obj); void *m = ((fn_map)SLOT(S_MAP))(obj); const int f = ((fn_flags)SLOT(S_FLAGS))(obj);
        if (a != (uint64_t)(uintptr_t)vp->cpu || m != (void *)vp->cpu || sz2 != sz || (uint32_t)f != flags)
            vmis("pool #%d: HLE address %#llx map %p size %#llx flags %#x, ours %p size %#llx flags %#x", id, (unsigned long long)a, m, (unsigned long long)sz2, f, (void *)vp->cpu, (unsigned long long)sz, flags);
        VkDeviceMemory zm = VK_NULL_HANDLE; const int z = xbg_zc_probe ? xbg_zc_probe(vp->cpu, 1, &zm) : -1;
        if (z == 1 && zm == vp->mem) atomic_fetch_add(&c_adopted, 1);
        else if (z == 1 && !g_lend) atomic_fetch_add(&c_not_lent, 1);   // [bisect] DM_VK_NATIVE_POOL_LEND=0: the old path's own chunk there, by design
        else if (z == 1) vmis("pool #%d at %p: the translator's zero-copy chunk there is memory %#llx, not ours %#llx (mapped over our pool)", id, (void *)vp->cpu, (unsigned long long)(uintptr_t)zm, (unsigned long long)(uintptr_t)vp->mem);
        else atomic_fetch_add(&c_copypath, 1);
    }
    return (uint32_t)id;
}
void etr_vkn_pool_storage_free_hook(void *x0_unused, void *storage) {
    ETR_VKN_CALLER_SCOPE();   // [1.1b 27.11]
    (void)x0_unused;
    vkn_pool *p = storage && vkn_pool_count() ? vkn_pool_find(storage, 1) : NULL;
    if (!p || p->wrapped) { atomic_fetch_add(&c_engine_frees, 1); eng_free(storage); return; }
    atomic_fetch_add(&c_storage_frees, 1);
    if (p->cpu != (uint8_t *)storage) {   // never hand our memory to the engine's allocator
        LOG(RED "[vkn] pool storage free of %p: inside our pool %p+%#llx, not its start: kept (leaked), not passed to the engine", storage, (void *)p->cpu, (unsigned long long)p->size);
        return;
    }
    pthread_mutex_lock(&g_rec_mu);
    const void *o = p->tag < IDS ? g_id_obj[p->tag] : NULL; const int i = o ? rec_find(o) : -1;
    const int fin = i >= 0 && g_rec[i].vp == p ? g_rec[i].finalized : -1;
    if (i >= 0 && g_rec[i].vp == p) rec_del(o);
    pthread_mutex_unlock(&g_rec_mu);
    if (g_level >= 2) { atomic_fetch_add(&c_vchecks, 1); if (fin != 1) vmis("pool #%llu storage %p freed %s", (unsigned long long)p->tag, storage, fin < 0 ? "without a record" : "before nvnMemoryPoolFinalize"); }
    release_ours(p);   // [pool fix 2] placed: our mapping goes, then the engine's allocator gets its storage back (it gave it)
}

// ---- [2.13] virtual ranges, physical imports, the resolver ----
int nvn_phys_pool_dmabuf(const void *pool, const void *mem, uint64_t size) __attribute__((weak));   // gfx/nvn/nvn_sparse.c (7.3б)
static int g_virt = 1;   // DM_VK_NATIVE_POOL_VIRT (install: 1 at =1 with the dma-buf extensions, else 0)
enum { VR_N = 64, VG_N = 64 };
static struct { _Atomic uint64_t base; uint64_t len; vkn_vpool *_Atomic vv; _Atomic uint32_t *_Atomic stamp; uint64_t stamp_n; } g_vr[VR_N];   // [3.4] stamp: below
// [3.4] "MapVirtual over pages a recording not yet submitted read" (expected 0): a draw / copy that resolves through a virtual range stamps its
// 64 KB granules with (submits queued so far + 1) (vkn_mtf_queued); a MapVirtual whose pages carry a stamp above the submits queued now
// remaps pages a recorded, not yet submitted command buffer bound (the Switch GPU would read the NEW mapping there, ours the old one).
// Per granule, so a remap of a neighbouring page in the same 64 KB counts too (an upper bound). DM_VK_NATIVE_POOL_MAPCHECK=1: on
// ([5.15ж 1.12] default 0: a diagnostic; it took the submit queue's mutex per pool lookup through a virtual range, ~31 k a frame).
uint64_t vkn_mtf_queued(void) __attribute__((weak));
static int g_mapchk = 0;   // [5.15ж] DM_VK_NATIVE_POOL_MAPCHECK (0; 1 = the check)
static int g_lkrun = 1;   // [3.14б 27.11] DM_VK_NATIVE_LKRUN: a lookup-cache miss on a virtual page takes the whole run from the pool's run table (0 = the 1 MB walk)
static _Atomic uint64_t c_map_inflight, c_map_inflight_pages;
static void vr_stamp(int i, uint64_t voff, uint64_t n) {
    _Atomic uint32_t *s = atomic_load_explicit(&g_vr[i].stamp, memory_order_acquire);
    if (!s || !vkn_mtf_queued || !n) return;
    const uint32_t v = (uint32_t)vkn_mtf_queued() + 1; const uint64_t g1 = (voff + n - 1) >> 16;
    for (uint64_t g = voff >> 16; g <= g1 && g < g_vr[i].stamp_n; g++) if (atomic_load_explicit(&s[g], memory_order_relaxed) != v) atomic_store_explicit(&s[g], v, memory_order_relaxed);
}
// MapVirtual of [voff, voff+n) of the virtual pool vv: granules a not-yet-submitted recording read
static uint64_t vr_inflight(const vkn_vpool *vv, uint64_t voff, uint64_t n) {
    if (!g_mapchk || !vkn_mtf_queued || !n) return 0;
    for (int i = 0; i < VR_N; i++) if (atomic_load_explicit(&g_vr[i].vv, memory_order_acquire) == vv) {
        _Atomic uint32_t *s = atomic_load_explicit(&g_vr[i].stamp, memory_order_acquire); if (!s) return 0;
        const uint32_t q = (uint32_t)vkn_mtf_queued(); uint64_t hit = 0; const uint64_t g1 = (voff + n - 1) >> 16;
        for (uint64_t g = voff >> 16; g <= g1 && g < g_vr[i].stamp_n; g++) { const uint32_t v = atomic_load_explicit(&s[g], memory_order_relaxed); if (v && (int32_t)(v - q) > 0) hit++; }
        return hit;
    }
    return 0;
}
static _Atomic uint32_t g_nvr_live, g_nvr_made;
static _Atomic uint64_t c_imp, c_imp_fail, c_imp_nofd, c_imp_own;   // [3.4] c_imp_own: physical pools on route B's own memory (no import)
// [3.14 26.11] the resolver's counters per thread (were relaxed read-modify-writes of one array, per lookup, from three recording threads), and
// the per-context lookup caches' hits / misses / flushes (etr_vkn_lk)
enum { TC_LK_HIT = ETR_RES_KINDS, TC_LK_MISS, TC_LK_FLUSH, TC_LK_SPLIT, TC_LK_VCMP, TC_LK_VMIS };
static int g_lk_verify;   // DM_VK_NATIVE_DRAWFAST=2 (etr_vkn_lk_set_verify): every cached answer compared with the uncached one
static vkn_tc_reg g_tc = VKN_TC_REG_INIT; static __thread uint64_t *t_tc;
// [5.15е 1.12] RTLS at a function's top: its counters reach the thread's block through one TLSDESC call (a dlopen'ed library pays one call
// to bionic's resolver per __thread access the compiler does not merge - lk_get + the piece's kind were two a lookup)
#define RTLS uint64_t **const TCP __attribute__((unused)) = &t_tc
#define RES(k, v) vkn_tc_add(&g_tc, TCP, (k), (uint64_t)(v))
// [5.15з 2.12] a function of the lookup cache counts into the cache's own block (etr_vkn_lk.tc; the thread's only without a cache): no TLSDESC
// call on a cached answer (8.5 lookups a draw, Fable review 8)
#define LTLS(c) uint64_t **const TCP __attribute__((unused)) = (c) ? &(c)->tc : &t_tc
static void vr_add(uint64_t base, uint64_t len, vkn_vpool *vv) {
    if (!base || !len) return;
    for (int i = 0; i < VR_N; i++) {
        vkn_vpool *z = NULL;
        if (atomic_compare_exchange_strong(&g_vr[i].vv, &z, vv)) {
            g_vr[i].len = len;
            const uint64_t gn = (len + 0xffff) >> 16;   // [3.4] the granule stamps: kept with the slot (a bigger range: a new array, the old one left to readers)
            if (g_mapchk && gn > g_vr[i].stamp_n) { _Atomic uint32_t *s = (_Atomic uint32_t *)calloc((size_t)gn, sizeof *s); if (s) { atomic_store_explicit(&g_vr[i].stamp, NULL, memory_order_release); g_vr[i].stamp_n = gn; atomic_store_explicit(&g_vr[i].stamp, s, memory_order_release); } }
            else if (g_vr[i].stamp) { _Atomic uint32_t *s = atomic_load(&g_vr[i].stamp); for (uint64_t g = 0; g < g_vr[i].stamp_n; g++) atomic_store_explicit(&s[g], 0, memory_order_relaxed); }
            atomic_store_explicit(&g_vr[i].base, base, memory_order_release); atomic_fetch_add(&g_nvr_live, 1); atomic_fetch_add(&g_nvr_made, 1); vkn_pool_map_bump(); return; }   // [3.14] (the lookup caches)
    }
    LOG(RED "[vkn] pools: more than %d virtual pools: the range %#llx+%#llx is not resolvable for draws", VR_N, (unsigned long long)base, (unsigned long long)len);
}
static void vr_del(vkn_vpool *vv) {
    for (int i = 0; i < VR_N; i++) if (atomic_load_explicit(&g_vr[i].vv, memory_order_acquire) == vv) {
        atomic_store_explicit(&g_vr[i].base, 0, memory_order_release); atomic_store_explicit(&g_vr[i].vv, NULL, memory_order_release); atomic_fetch_sub(&g_nvr_live, 1); vkn_pool_map_bump(); return; }
}
// [3.14б 27.11] host tests / the lookup micro-benchmark: a virtual range without the HLE's pool objects (len 0: removed); turns the virtual
// lookups on as DM_VK_NATIVE_POOL_VIRT=1 does
void etr_vkn_pool_test_vrange(uint64_t base, uint64_t len, vkn_vpool *vv);
void etr_vkn_pool_test_vrange(uint64_t base, uint64_t len, vkn_vpool *vv) {
    if (len) { const char *lr = getenv("DM_VK_NATIVE_LKRUN"); g_lkrun = !(lr && !strcmp(lr, "0")); g_virt = 1; vr_add(base, len, vv); } else vr_del(vv);   // (the switch as install reads it)
}
static struct { vkn_vpool *vv; uint64_t ns; } g_vg[VG_N]; static pthread_mutex_t g_vg_mu = PTHREAD_MUTEX_INITIALIZER;
static void vgrave_collect(int force) {
    const uint64_t now = vkn_now_ns();
    pthread_mutex_lock(&g_vg_mu);
    for (int i = 0; i < VG_N; i++) if (g_vg[i].vv && (force || now - g_vg[i].ns > 2000000000ull)) { vkn_vpool_destroy(g_vg[i].vv); g_vg[i].vv = NULL; }
    pthread_mutex_unlock(&g_vg_mu);
}
static void vgrave_put(vkn_vpool *vv) {   // a draw may still resolve through it: destroyed by the census 2 s later (a full grave: the oldest goes now)
    pthread_mutex_lock(&g_vg_mu);
    int k = -1, old = 0;
    for (int i = 0; i < VG_N; i++) { if (!g_vg[i].vv) { k = i; break; } if (g_vg[i].ns < g_vg[old].ns) old = i; }
    if (k < 0) { vkn_vpool_destroy(g_vg[old].vv); k = old; }
    g_vg[k].vv = vv; g_vg[k].ns = vkn_now_ns();
    pthread_mutex_unlock(&g_vg_mu);
}
extern int dm_vk_dmabuf __attribute__((weak));   // android/vulkan_present.cpp: the dma-buf extensions enabled for the old path's DM_GFX_ZC_EXPORT
vkn_pool *etr_vkn_nonvn_phys_take(const void *pool, const void *cpu, uint64_t size) __attribute__((weak));   // [3.4] hle_etr_vkn_nonvn.c
static vkn_pool *phys_import(const void *pool, void *cpu, uint64_t size) {
    { vkn_pool *own = etr_vkn_nonvn_phys_take ? etr_vkn_nonvn_phys_take(pool, cpu, size) : NULL; if (own) { atomic_fetch_add(&c_imp_own, 1); return own; } }   // [3.4] our memory: no import
    if (!((&dm_vk_pool_export && dm_vk_pool_export) || (&dm_vk_dmabuf && dm_vk_dmabuf))) { atomic_fetch_add(&c_imp_nofd, 1); return NULL; }   // (no import without the extensions)
    const int fd = nvn_phys_pool_dmabuf ? (ETR_NU_E(ETR_NU_PHYS_DMABUF), nvn_phys_pool_dmabuf(pool, cpu, size)) : -1;
    if (fd < 0) { atomic_fetch_add(&c_imp_nofd, 1); return NULL; }
    const char *why = NULL;
    vkn_pool *p = vkn_pool_import_fd(cpu, size, fd, ~0ull, &why);
    if (!p) { if (atomic_fetch_add(&c_imp_fail, 1) < 4) LOG(RED "[vkn] pools: physical pool %p+%#llx: its dma-buf not imported (%s): draws from its virtual pages are copied or dropped", cpu, (unsigned long long)size, why); return NULL; }
    if (atomic_fetch_add(&c_imp, 1) < 4) LOG("[vkn] pools: physical pool %p+%#llx (pages of virtual pools): its dma-buf imported, our buffer over the same pages (Vulkan type %u)", cpu, (unsigned long long)size, p->mtype);
    return p;
}
// the virtual range holding a: its page map and the offset; NULL = none
static vkn_vpool *vr_of_i(uint64_t a, uint64_t *voff, uint64_t *room, int *slot);
static vkn_vpool *vr_of(uint64_t a, uint64_t *voff, uint64_t *room) { int s; return vr_of_i(a, voff, room, &s); }
static vkn_vpool *vr_of_i(uint64_t a, uint64_t *voff, uint64_t *room, int *slot) {
    for (int i = 0; i < VR_N; i++) {
        const uint64_t b = atomic_load_explicit(&g_vr[i].base, memory_order_acquire);
        if (!b || a < b || a - b >= g_vr[i].len) continue;
        vkn_vpool *vv = atomic_load_explicit(&g_vr[i].vv, memory_order_acquire);
        if (!vv) continue;
        *voff = a - b; *room = g_vr[i].len - (a - b); *slot = i;
        return vv;
    }
    return NULL;
}
int etr_vkn_pool_piece(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len) {
    RTLS;   // [5.15е]
    const uint64_t a = (uint64_t)(uintptr_t)cpu;
    if (!a || !n) { RES(ETR_RES_K_NONE, 1); return ETR_RES_NONE; }
    const vkn_pool *p = vkn_pool_find(cpu, 1);
    if (p && !p->wrapped) {
        const uint64_t at = a - (uint64_t)(uintptr_t)p->cpu, l = p->size - at < n ? p->size - at : n;
        *buf = p->buf; *off = p->buf_off + at; *len = l;
        RES(ETR_RES_K_OURS, 1); return ETR_RES_OURS;
    }
    if (p) { RES(ETR_RES_K_WRAPPED, 1); return ETR_RES_WRAPPED; }
    uint64_t voff = 0, room = 0; int vslot = -1; vkn_vpool *vv = g_virt ? vr_of_i(a, &voff, &room, &vslot) : NULL;
    if (!vv) { RES(ETR_RES_K_NONE, 1); return ETR_RES_NONE; }
    if (n > room) n = room;
    vkn_pool *ph = NULL; uint64_t poff = 0, contig = 0;
    if (vkn_vpool_resolve(vv, voff, n, &ph, &poff, &contig) != 1 || !ph) { RES(ETR_RES_K_VUNMAPPED, 1); return ETR_RES_VUNMAPPED; }
    if (ph->wrapped || !ph->buf) { RES(ETR_RES_K_VPHYS, 1); return ETR_RES_VPHYS; }
    *buf = ph->buf; *off = ph->buf_off + poff; *len = contig < n ? contig : n;
    if (g_mapchk) vr_stamp(vslot, voff, *len);   // [3.4]
    RES(ETR_RES_K_VIRT, 1); return ETR_RES_VIRT;
}
// [3.3 29.11] see hle_etr_vkn_pool.h
int etr_vkn_pool_virt_written(const void *vcpu, uint64_t vn, const void *pcpu, uint64_t pn, uint64_t *off, uint64_t *len) {
    const uint64_t a = (uint64_t)(uintptr_t)vcpu; uint64_t voff = 0, room = 0;
    vkn_vpool *vv = a && vn && pcpu && pn ? vr_of(a, &voff, &room) : NULL;
    if (!vv) return -1;
    if (vn > room) vn = room;
    uint64_t lo = 0, hi = 0;
    const int r = vkn_vpool_phys_span(vv, voff, vn, (const uint8_t *)pcpu, pn, &lo, &hi);
    if (r < 0) return -1;
    if (!r) return 0;
    *off = lo - voff; *len = hi - lo;
    return 1;
}
int etr_vkn_pool_resolve_any(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off) {
    RTLS;   // [5.15е]
    uint64_t len = 0;
    const int r = etr_vkn_pool_piece(cpu, n, buf, off, &len);
    if (r < 0) return r;
    if (len < n) { RES(r == ETR_RES_VIRT ? ETR_RES_K_VIRT : ETR_RES_K_OURS, (uint64_t)-1); RES(ETR_RES_K_VSPLIT, 1); return ETR_RES_VSPLIT; }
    return r;
}
int etr_vkn_pool_known(const void *cpu, uint64_t n) {
    const uint64_t a = (uint64_t)(uintptr_t)cpu; uint64_t voff, room;
    if (!a || !n) return 0;
    const vkn_pool *p = vkn_pool_find(cpu, n);
    if (p) return 1;
    return vr_of(a, &voff, &room) && n <= room;
}
// ---- [3.14 26.11] the per-context lookup cache (hle_etr_vkn_pool.h etr_vkn_lk) ----
// An entry is a run of engine memory that resolves one way: a whole pool (ours / imported with its buffer, or engine-own without one) or a run
// of virtual pages onto one physical piece (vkn_vpool_run: up to 1 MB either side of the address that filled it). It answers only what the
// slow lookup would answer the same way; anything else (no pool, an unmapped page, a piece the entry cannot see the end of) goes to the slow
// lookup, uncached. Valid while vkn_pool_map_gen() is the generation it was made under (every map change bumps it: the cache empties).
enum { LK_WALK = 1u << 20 };
static etr_vkn_lk_ent *lk_find(etr_vkn_lk *c, uint64_t a) {
    LTLS(c);   // [5.15з]
    const uint64_t g = vkn_pool_map_gen();
    if (c->gen != g) { if (c->n) RES(TC_LK_FLUSH, 1); c->gen = g; c->n = 0; c->next = 0; c->last = 0; return NULL; }
    if (c->last < c->n) { etr_vkn_lk_ent *e = &c->e[c->last]; if (a - e->lo < e->hi - e->lo) return e; }   // [5.15з] the last answer first
    for (uint32_t i = 0; i < c->n; i++) { etr_vkn_lk_ent *e = &c->e[i]; if (a - e->lo < e->hi - e->lo) { c->last = i; return e; } }
    return NULL;
}
static etr_vkn_lk_ent *lk_fill(etr_vkn_lk *c, uint64_t a) {   // (after lk_find: c->gen is the generation read before this lookup)
    etr_vkn_lk_ent t; memset(&t, 0, sizeof t);
    const vkn_pool *p = vkn_pool_find((const void *)(uintptr_t)a, 1);
    if (p) {
        t.lo = (uint64_t)(uintptr_t)p->cpu; t.hi = t.lo + p->size; t.vend = t.hi; t.pool = 1; t.hi_exact = 1;
        if (p->wrapped || !p->buf) t.kind = ETR_RES_WRAPPED; else { t.kind = ETR_RES_OURS; t.buf = p->buf; t.boff = p->buf_off; }
    } else {
        uint64_t voff = 0, room = 0; int vslot = -1; vkn_vpool *vv = g_virt ? vr_of_i(a, &voff, &room, &vslot) : NULL;
        if (!vv) return NULL;
        t.vslot = (int16_t)vslot; t.vbase = a - voff;   // [3.4] (the map check's granule stamps on a cached answer)
        vkn_pool *ph = NULL; uint64_t poff = 0, lo = 0, hi = 0; int exact = 1;
        int rr = __atomic_load_n(&g_lkrun, __ATOMIC_RELAXED) ? vkn_vpool_run_full(vv, voff, &ph, &poff, &lo, &hi) : -2;   // [3.14б] the whole run, exact ends
        if (rr == -2) rr = vkn_vpool_run(vv, voff, LK_WALK, LK_WALK, &ph, &poff, &lo, &hi, &exact);   // (no table now / switch off: the walk)
        if (rr != 1 || !ph || ph->wrapped || !ph->buf) return NULL;
        const uint64_t base = a - voff;
        t.lo = base + lo; t.hi = base + hi; t.vend = a + room; t.kind = ETR_RES_VIRT; t.buf = ph->buf; t.boff = ph->buf_off + poff - (a - t.lo); t.hi_exact = (int8_t)exact;
    }
    if (t.hi <= t.lo) return NULL;
    const uint32_t k = c->n < ETR_LK_N ? c->n++ : c->next++ % ETR_LK_N;
    etr_vkn_lk_ent *e = &c->e[k];
    *e = t; c->last = k;
    return e;
}
static etr_vkn_lk_ent *lk_get(etr_vkn_lk *c, uint64_t a, uint64_t **const TCP) {   // ([5.15е] the caller's RTLS)
    etr_vkn_lk_ent *e = lk_find(c, a);
    if (e) { RES(TC_LK_HIT, 1); return e; }
    RES(TC_LK_MISS, 1);
    return lk_fill(c, a);
}
void etr_vkn_lk_reset(etr_vkn_lk *c) { if (c) { c->gen = 0; c->n = 0; c->next = 0; c->last = 0; } }
void etr_vkn_lk_set_verify(int on) { __atomic_store_n(&g_lk_verify, on, __ATOMIC_RELAXED); }
static _Atomic uint32_t g_lk_told;
static int lk_mis(const char *what, uint64_t a, uint64_t n, int got, int want) {
    RTLS;   // [5.15е]
    RES(TC_LK_VMIS, 1);
    if (atomic_fetch_add(&g_lk_told, 1) < 4) LOG(RED "[vkn] lookup cache [3.14] verify: %s of %#llx+%#llx: the cache says %d, the lookup %d (counted)", what, (unsigned long long)a, (unsigned long long)n, got, want);
    return want;
}
static int lk_piece_c(etr_vkn_lk *c, const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len);
int etr_vkn_lk_piece(etr_vkn_lk *c, const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len) {
    LTLS(c);   // [5.15з]
    const int r = lk_piece_c(c, cpu, n, buf, off, len);
    if (!c || !__atomic_load_n(&g_lk_verify, __ATOMIC_RELAXED)) return r;
    VkBuffer b2 = VK_NULL_HANDLE; uint64_t o2 = 0, l2 = 0;
    const int r2 = etr_vkn_pool_piece(cpu, n, &b2, &o2, &l2);
    RES(TC_LK_VCMP, 1);
    if (r != r2 || (r2 >= 0 && (*buf != b2 || *off != o2 || *len != l2))) { *buf = b2; *off = o2; *len = l2; return lk_mis("piece", (uint64_t)(uintptr_t)cpu, n, r, r2); }
    return r;
}
static int lk_piece_c(etr_vkn_lk *c, const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len) {
    LTLS(c);   // [5.15з]
    const uint64_t a = (uint64_t)(uintptr_t)cpu;
    etr_vkn_lk_ent *e = c && a && n ? lk_get(c, a, TCP) : NULL;
    if (!e) return etr_vkn_pool_piece(cpu, n, buf, off, len);
    if (e->kind == ETR_RES_WRAPPED) { RES(ETR_RES_K_WRAPPED, 1); return ETR_RES_WRAPPED; }
    const uint64_t avail = e->hi - a;
    if (e->kind == ETR_RES_OURS) { *buf = e->buf; *off = e->boff + (a - e->lo); *len = avail < n ? avail : n; RES(ETR_RES_K_OURS, 1); return ETR_RES_OURS; }
    const uint64_t want = n > e->vend - a ? e->vend - a : n;   // (etr_vkn_pool_piece: n cut to the virtual range)
    if (avail < want && !e->hi_exact) { RES(TC_LK_SPLIT, 1); return etr_vkn_pool_piece(cpu, n, buf, off, len); }   // (the run may go on past what the entry saw)
    *buf = e->buf; *off = e->boff + (a - e->lo); *len = avail < want ? avail : want;
    if (g_mapchk && e->vslot >= 0) vr_stamp(e->vslot, a - e->vbase, *len);   // [3.4] as etr_vkn_pool_piece
    RES(ETR_RES_K_VIRT, 1); return ETR_RES_VIRT;
}
int etr_vkn_lk_resolve(etr_vkn_lk *c, const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off) {
    LTLS(c);   // [5.15з]
    if (!c) return etr_vkn_pool_resolve_any(cpu, n, buf, off);
    uint64_t len = 0;
    const int r = etr_vkn_lk_piece(c, cpu, n, buf, off, &len);
    if (r < 0) return r;
    if (len < n) { RES(r == ETR_RES_VIRT ? ETR_RES_K_VIRT : ETR_RES_K_OURS, (uint64_t)-1); RES(ETR_RES_K_VSPLIT, 1); return ETR_RES_VSPLIT; }
    return r;
}
static int lk_known_c(etr_vkn_lk *c, const void *cpu, uint64_t n) {
    LTLS(c);   // [5.15з]
    const uint64_t a = (uint64_t)(uintptr_t)cpu;
    etr_vkn_lk_ent *e = c && a && n ? lk_get(c, a, TCP) : NULL;
    if (!e) return etr_vkn_pool_known(cpu, n);
    if (e->pool) return n <= e->hi - a;   // (pools do not overlap: a pool holding a but not n bytes = no pool holds them, and a is no virtual address)
    return n <= e->vend - a;
}
int etr_vkn_lk_known(etr_vkn_lk *c, const void *cpu, uint64_t n) {
    LTLS(c);   // [5.15з]
    const int r = lk_known_c(c, cpu, n);
    if (!c || !__atomic_load_n(&g_lk_verify, __ATOMIC_RELAXED)) return r;
    const int r2 = etr_vkn_pool_known(cpu, n);
    RES(TC_LK_VCMP, 1);
    return r != r2 ? lk_mis("known", (uint64_t)(uintptr_t)cpu, n, r, r2) : r;
}
static int lk_pool_c(etr_vkn_lk *c, const void *cpu, uint64_t n, uint64_t *lo, uint64_t *hi, int *wrapped);
int etr_vkn_lk_pool(etr_vkn_lk *c, const void *cpu, uint64_t n, uint64_t *lo, uint64_t *hi, int *wrapped) {
    LTLS(c);   // [5.15з]
    const int r = lk_pool_c(c, cpu, n, lo, hi, wrapped);
    if (!c || !__atomic_load_n(&g_lk_verify, __ATOMIC_RELAXED)) return r;
    const vkn_pool *p = vkn_pool_find(cpu, n);
    RES(TC_LK_VCMP, 1);
    const uint64_t l2 = p ? (uint64_t)(uintptr_t)p->cpu : 0, h2 = p ? l2 + p->size : 0; const int w2 = p ? p->wrapped || !p->buf : 0;
    if (r != (p != NULL) || (p && (*lo != l2 || *hi != h2 || *wrapped != w2))) { if (p) { *lo = l2; *hi = h2; *wrapped = w2; } return lk_mis("pool", (uint64_t)(uintptr_t)cpu, n, r, p != NULL); }
    return r;
}
static int lk_pool_c(etr_vkn_lk *c, const void *cpu, uint64_t n, uint64_t *lo, uint64_t *hi, int *wrapped) {
    LTLS(c);   // [5.15з]
    const uint64_t a = (uint64_t)(uintptr_t)cpu;
    etr_vkn_lk_ent *e = c && a && n ? lk_get(c, a, TCP) : NULL;
    if (!e) {
        const vkn_pool *p = vkn_pool_find(cpu, n);
        if (!p) return 0;
        *lo = (uint64_t)(uintptr_t)p->cpu; *hi = *lo + p->size; *wrapped = p->wrapped || !p->buf;
        return 1;
    }
    if (!e->pool || n > e->hi - a) return 0;
    *lo = e->lo; *hi = e->hi; *wrapped = e->kind == ETR_RES_WRAPPED;
    return 1;
}
void etr_vkn_lk_stats(uint64_t *hits, uint64_t *misses, uint64_t *flushes, uint64_t *splits, uint64_t *vcmp, uint64_t *vmis) {
    *hits = vkn_tc_sum(&g_tc, TC_LK_HIT); *misses = vkn_tc_sum(&g_tc, TC_LK_MISS); *flushes = vkn_tc_sum(&g_tc, TC_LK_FLUSH); *splits = vkn_tc_sum(&g_tc, TC_LK_SPLIT);
    *vcmp = vkn_tc_sum(&g_tc, TC_LK_VCMP); *vmis = vkn_tc_sum(&g_tc, TC_LK_VMIS);
}
int etr_vkn_pool_describe(const void *cpu, char *b, size_t bn) {
    const uint64_t a = (uint64_t)(uintptr_t)cpu; uint64_t voff = 0, room = 0;
    const vkn_pool *p = a ? vkn_pool_find(cpu, 1) : NULL;
    if (p) return snprintf(b, bn, "%s pool %p+%#llx (offset %#llx%s)", p->wrapped ? "engine-own" : p->imported ? "imported physical" : "our", (void *)p->cpu, (unsigned long long)p->size,
                           (unsigned long long)(a - (uint64_t)(uintptr_t)p->cpu), p->wrapped && p->tag != ~0ull ? "" : "");
    vkn_vpool *vv = a ? vr_of(a, &voff, &room) : NULL;
    if (vv) {
        vkn_pool *ph = NULL; uint64_t poff = 0, contig = 0; const int st = vkn_vpool_resolve(vv, voff, 1, &ph, &poff, &contig);
        return snprintf(b, bn, "virtual pool %p (%#llx bytes) at offset %#llx: %s%s", (void *)(uintptr_t)vkn_vpool_tag(vv), (unsigned long long)vkn_vpool_size(vv), (unsigned long long)voff,
                        st != 1 ? "page unmapped" : ph && ph->wrapped ? "its physical pool has no buffer (memfd)" : "mapped", "");
    }
    return snprintf(b, bn, "no pool (%#llx)", (unsigned long long)a);
}

// ---- alongside wrappers ----
static fn_init g_old_init; static fn_fini g_old_fini; static fn_mapv g_old_mapv; static fn_flush g_old_flush;
static uint8_t w_init(void *pool, const void *b) {
    const uint8_t ok = g_old_init(pool, b);
    if (!ok || t_creating == pool) return ok;   // ours: the hook records it
    const int flags = ((fn_flags)SLOT(S_FLAGS))(pool); const uint64_t size = ((fn_u64)SLOT(S_SIZE))(pool);
    vkn_pool *vp = NULL; vkn_vpool *vv = NULL;
    if (flags & NVN_POOL_VIRTUAL) {
        vv = vkn_vpool_create(size, (uint64_t)(uintptr_t)pool);
        if (vv && g_virt) vr_add((uint64_t)((fn_u64)SLOT(S_ADDR))(pool), size, vv);   // [2.13] its host range (the address a draw names)
    } else {
        void *cpu = ((fn_map)SLOT(S_MAP))(pool);
        if (cpu && size && (flags & NVN_POOL_PHYSICAL) && g_virt) vp = phys_import(pool, cpu, size);   // [2.13] its dma-buf, when the HLE has one
        if (cpu && size && !vp) vp = vkn_pool_wrap(cpu, size, ~0ull);
    }
    pthread_mutex_lock(&g_rec_mu);
    prec *r = rec_put(pool);
    if (r) { r->vp = vp; r->vv = vv; r->flags = (uint32_t)flags; r->ours = 0; }
    pthread_mutex_unlock(&g_rec_mu);
    if (etr_vkn_ghost_pool && vp) etr_vkn_ghost_pool(ETR_GW_POOL_INIT, vp->cpu, vp->size);   // [fast33]
    if (!r) { if (vp) vkn_pool_release(vp); if (vv) vkn_vpool_destroy(vv); }
    return ok;
}
static void w_fini(void *pool) {
    prec r; int have;
    pthread_mutex_lock(&g_rec_mu);
    const int i = rec_find(pool); have = i >= 0; if (have) { r = g_rec[i]; if (r.ours) g_rec[i].finalized = 1; else rec_del(pool); }
    pthread_mutex_unlock(&g_rec_mu);
    if (have && r.vp && etr_vkn_ghost_pool) etr_vkn_ghost_pool(ETR_GW_POOL_FINI, r.vp->cpu, r.vp->size);   // [fast33] (before the release)
    g_old_fini(pool);
    if (have && !r.ours) { if (r.vp) vkn_pool_release(r.vp); if (r.vv) { vr_del(r.vv); vgrave_put(r.vv); } }   // [2.13] the page map goes after a grace (draws resolve through it)
}
typedef struct { void *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, pad; } etr_map_req;   // NVNmappingRequest (0x28)
_Static_assert(sizeof(etr_map_req) == 0x28, "NVNmappingRequest");
static uint8_t w_mapv(void *pool, int n, const void *rqv) {
    const uint8_t ok = g_old_mapv(pool, n, rqv);
    prec v; if (!ok || !rec_get(pool, &v) || !v.vv) return ok;
    const etr_map_req *rq = (const etr_map_req *)rqv;
    const uint8_t *vhost = g_level >= 2 ? (const uint8_t *)(uintptr_t)((fn_u64)SLOT(S_ADDR))(pool) : NULL;
    for (int k = 0; k < n; k++) {
        atomic_fetch_add(&c_vmap_reqs, 1);
        if (g_mapchk && rq[k].voff >= 0 && rq[k].size) { const uint64_t h = vr_inflight(v.vv, (uint64_t)rq[k].voff, rq[k].size);   // [3.4]
            if (h) { const uint64_t c = atomic_fetch_add(&c_map_inflight, 1); atomic_fetch_add(&c_map_inflight_pages, h);
                     if (c < 4) LOG(RED "[vkn] MapVirtual: virtual pool %p voff %#llx+%#llx remaps %llu granule(s) of 64 KB that a recording not yet submitted read", pool,
                                    (unsigned long long)rq[k].voff, (unsigned long long)rq[k].size, (unsigned long long)h); } }
        vkn_pool *pp = NULL; prec ph;
        if (rq[k].phys) { if (rec_get(rq[k].phys, &ph)) pp = ph.vp;
            if (!pp) { if (atomic_fetch_add(&c_unknown_phys, 1) < 4) LOG(RED "[vkn] MapVirtual: physical pool %p has no record: those pages stay unmapped in our page map", rq[k].phys); continue; } }
        if (rq[k].voff < 0 || rq[k].poff < 0 || vkn_vpool_map(v.vv, (uint64_t)rq[k].voff, pp, (uint64_t)rq[k].poff, rq[k].size)) {
            if (atomic_fetch_add(&c_vmap_refused, 1) < 4) LOG(RED "[vkn] MapVirtual request voff %#llx poff %#llx size %#llx refused by our page map (alignment / bounds)",
                                                             (unsigned long long)rq[k].voff, (unsigned long long)rq[k].poff, (unsigned long long)rq[k].size);
            continue;
        }
        if (g_level < 2 || !rq[k].size) continue;
        atomic_fetch_add(&c_vchecks, 1);
        vkn_pool *rp = NULL; uint64_t ro = 0, rc = 0;
        const int st = vkn_vpool_resolve(v.vv, (uint64_t)rq[k].voff, rq[k].size, &rp, &ro, &rc);
        if (pp ? st != 1 || rp != pp || ro != (uint64_t)rq[k].poff || rc != rq[k].size : st != 0 || rc != rq[k].size)
            vmis("page map voff %#llx size %#llx: resolves to %d / pool %p+%#llx / %#llx bytes, request pool %p+%#llx", (unsigned long long)rq[k].voff, (unsigned long long)rq[k].size,
                 st, (void *)rp, (unsigned long long)ro, (unsigned long long)rc, (void *)pp, (unsigned long long)rq[k].poff);
        for (uint64_t pg = 0; vhost && pg < rq[k].size && pg < 4 * 4096ull; pg += 4096) {   // the HLE's host view of the pages
            const uint8_t *vh = vhost + rq[k].voff + pg;
            static const uint8_t zero[64];
            if (pp ? memcmp(vh, pp->cpu + rq[k].poff + pg, 64) : memcmp(vh, zero, 64))
                vmis("virtual pool %p page voff %#llx: the HLE's host range differs from %s", pool, (unsigned long long)(rq[k].voff + pg), pp ? "its physical page" : "zeros (unmapped)");
        }
    }
    return ok;
}
static void w_flush(const void *pool, ptrdiff_t off, size_t n) {
    g_old_flush(pool, off, n);
    prec r; if (off >= 0 && rec_get(pool, &r) && r.ours && r.vp) { atomic_fetch_add(&c_flush_ours, 1); vkn_pool_flush(r.vp, (uint64_t)off, n); }
}

// ---- [pool fix 2] the dirty-tracker self-test (once, from the first census: the game runs, the fault hooks are in place) ----
void nvn_dirty_add_range(const void *mem, size_t size) __attribute__((weak));
void nvn_dirty_remove_range(const void *mem) __attribute__((weak));
void nvn_dirty_protect(const void *addr, size_t len) __attribute__((weak));
uint64_t nvn_dirty_now(void) __attribute__((weak));
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp) __attribute__((weak));
int nvn_dirty_disabled(void) __attribute__((weak));
// r: 96 pages (6 blocks of DM_DIRTY_BLOCK's default 16). Blocks 0-2 written before the protect (populated), 3-5 never touched before it.
// Bits of the result: 1 direct write (page 1), 2 read-then-write (page 20), 4 libc memcpy (pages 40-47), 8 first touch read-then-write
// after the protect (page 61), 16 first-touch write (page 85), 32 the untouched block (64-79) stayed clean. 63 = all as expected.
static int dirty_probe(uint8_t *r) {
    enum { PG = 4096, N = 96 * PG };
    nvn_dirty_add_range(r, N);
    memset(r, 1, 48 * PG);
    const uint64_t stamp = nvn_dirty_now();
    nvn_dirty_protect(r, N);
    volatile uint8_t *v = (volatile uint8_t *)r;
    v[1 * PG + 8] = 2;
    { volatile uint8_t x = v[20 * PG]; (void)x; } v[20 * PG + 8] = 3;
    static uint8_t src[8 * PG]; memset(src, 4, sizeof src); memcpy(r + 40 * PG, src, sizeof src);
    { volatile uint8_t x = v[61 * PG]; (void)x; } v[61 * PG + 8] = 5;
    v[85 * PG + 8] = 6;
    const int res = (nvn_dirty_since(r + 1 * PG, PG, stamp) ? 1 : 0) | (nvn_dirty_since(r + 20 * PG, PG, stamp) ? 2 : 0) | (nvn_dirty_since(r + 40 * PG, 8 * PG, stamp) ? 4 : 0) |
                    (nvn_dirty_since(r + 61 * PG, PG, stamp) ? 8 : 0) | (nvn_dirty_since(r + 85 * PG, PG, stamp) ? 16 : 0) | (!nvn_dirty_since(r + 64 * PG, 16 * PG, stamp) ? 32 : 0);
    nvn_dirty_remove_range(r);
    return res;
}
extern int dm_nvn_dirty_off __attribute__((weak));   // [3.4] gfx/nvn/nvn_dirty.c (DM_VK_NATIVE_NONVN bit 16: page watching never starts)
static void dirty_selftest(void) {
    static int done; if (done++) return;
    if (&dm_nvn_dirty_off && dm_nvn_dirty_off) return;
    if (!nvn_dirty_add_range || !nvn_dirty_remove_range || !nvn_dirty_protect || !nvn_dirty_now || !nvn_dirty_since || (nvn_dirty_disabled && nvn_dirty_disabled())) return;
    const size_t N = 96 * 4096; const char *why = NULL; int ours = -1, anon = -1;
    vkn_pool *vp = vkn_pool_create(N, 4096, VKN_PU_STREAM, ~0ull, &why);   // tag: no engine number (never in the registry)
    if (vp) { ours = dirty_probe(vp->cpu); vkn_pool_release(vp); }
    void *a = mmap(NULL, N, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (a != MAP_FAILED) { anon = dirty_probe(a); munmap(a, N); }
    LOG("%s[vkn] pools: dirty-tracker self-test (bits: 1 write, 2 read+write, 4 memcpy, 8 first touch read+write, 16 first touch write, 32 untouched clean; 63 = all seen): "
        "our pool memory %d%s, anonymous %d", ours == 63 && anon == 63 ? "" : RED, ours, vp ? "" : " (no test pool)", anon);
}

// ---- install ----
static int patch(uint64_t off, const uint32_t *want, const uint32_t *repl, unsigned n, uint64_t text_end) {   // the words checked by the caller
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(g_base + off) & ~(pg - 1), hi = ((uintptr_t)(g_base + off + 4 * n) + pg - 1) & ~(pg - 1);
    (void)want; (void)text_end;
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] pool hook: mprotect RW errno %d at main+%#llx", errno, (unsigned long long)off); return -1; }
    memcpy(g_base + off, repl, 4 * n);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] pool hook: cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(g_base + off), (char *)(g_base + off + 4 * n));
    return 0;
}
static int env_int(const char *name, int dflt) { const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : dflt; }
// [2.11] the init's result as one number: pool uses with a memory type first, then fewer types dropped by the self-test
static int pool_score(int inited) {
    if (inited) return -1;
    int uses = 0; for (int u = 0; u < VKN_PU_N; u++) uses += vkn_pool_use_type(u) >= 0;
    return uses * 64 - __builtin_popcount(vkn_pool_failed_types());
}
static void pool_selftest_line(const vkn_pool_cfg *c, const char *how) {
    uint32_t runs = 0, own = 0; vkn_pool_alias_counts(&runs, &own);
    const uint32_t f = vkn_pool_failed_types();
    char uses[160]; int o = 0; uses[0] = 0;
    for (int u = 0; u < VKN_PU_N && o < (int)sizeof uses - 32; u++) o += snprintf(uses + o, sizeof uses - (size_t)o, "%s%s %d", u ? ", " : "", vkn_pool_use_name(u), vkn_pool_use_type(u));
    LOG("%s[vkn] pools: self-test (DM_VK_NATIVE_POOL_SELFTEST=%d%s): family %s, memory %s%s; types dropped %#x; second-buffer tests %u (own buffer only %u); types by use: %s",
        f ? RED : "", c->selftest, c->selftest >= 3 ? ": CPU writes, the GPU reads through a second VkBuffer over the same memory, KB ADR-09" : c->selftest >= 2 ? ": CPU + GPU copy / fill" : "",
        vkn_policy_family_name(c->family), vkn_pool_export_on() ? "exportable (dma-buf)" : "the driver's own", how, f, runs, own, uses);
}
static void pool_kind_ladder(vkn_pool_cfg *cfg, int *inited) {
    const int has_export = &dm_vk_pool_export && dm_vk_pool_export > 0;
    if (cfg->selftest < 3 || (!*inited && !vkn_pool_failed_types())) { pool_selftest_line(cfg, ""); return; }
    const char *xe = getenv("DM_VK_NATIVE_POOL_EXPORT"); const int explicit_kind = xe && *xe;   // an A/B of the kind is the owner's: not switched
    if (!has_export || explicit_kind || env_int("DM_VK_NATIVE_POOL_FALLBACK", 1) <= 0) {
        pool_selftest_line(cfg, !has_export ? " (no other memory kind on this device: no dma-buf export)" : explicit_kind ? " (DM_VK_NATIVE_POOL_EXPORT set: kind kept)" :
                                " (DM_VK_NATIVE_POOL_FALLBACK=0: kind kept)"); return; }
    const int was = cfg->export_dmabuf, s0 = pool_score(*inited);
    pool_selftest_line(cfg, " - trying the other memory kind");
    LOG(RED "[vkn] pools: the self-test dropped types %#x with %s memory: the init runs again with %s memory (KB ADR-09: the old path drew squares on KGSL's own memory)",
        vkn_pool_failed_types(), was ? "exportable" : "the driver's own", was ? "the driver's own" : "exportable (dma-buf)");
    cfg->export_dmabuf = !was; int r = vkn_pool_init(cfg); const int s1 = pool_score(r);
    if (s1 > s0) { *inited = r; pool_selftest_line(cfg, " - chosen: better than the default kind"); return; }
    cfg->export_dmabuf = was; *inited = vkn_pool_init(cfg);
    pool_selftest_line(cfg, " - kept: the other kind was no better");
}
void etr_vkn_pool_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    if (g_installed++) return;
    const char *e = getenv("DM_VK_NATIVE_POOL");
    g_level = !e || !*e ? 1 : !strcmp(e, "0") ? 0 : !strcmp(e, "1") ? 1 : !strcmp(e, "2") ? 2 : -1;
    if (g_level < 0) { LOG(RED "[vkn] DM_VK_NATIVE_POOL=%s: not 0 / 1 / 2: pools off", e); g_level = 0; return; }
    if (!g_level) { LOG("[vkn] DM_VK_NATIVE_POOL=0: route B pools off (the engine's memory and today's zero-copy as at DM_VK_NATIVE=0)"); return; }
    g_base = base;
    const uint64_t need = G_ALLOC + 8;
    if (!base || size < need || text_end < A_FREE2 + 32) { LOG(RED "[vkn] pools: main image too small (%#llx bytes): not this build, pools off", (unsigned long long)size); g_level = 0; return; }
    if (memcmp(base + A_CREATE, k_create_orig, sizeof k_create_orig) || memcmp(base + A_FREE1, k_free1_orig, sizeof k_free1_orig) || memcmp(base + A_FREE2, k_free2_orig, sizeof k_free2_orig)) {
        const uint32_t *w = (const uint32_t *)(base + A_CREATE);
        LOG(RED "[vkn] pools: main+%#x = %08x %08x %08x %08x (or a storage-free site differs): not the expected build, nothing patched, pools off", A_CREATE, w[0], w[1], w[2], w[3]);
        g_level = 0; return;
    }
    const vkn_dev *d = vkn_device();
    if (!d) { LOG(RED "[vkn] pools: no Vulkan device yet: pools off"); g_level = 0; return; }
    vkn_pool_cfg cfg = {.family = etr_vkn_pol_info && etr_vkn_pol_info()->resolved ? etr_vkn_pol_info()->family   /* [4.1] the driver class's family */
                                  : vkn_policy_family_from(d->props.vendorID, d->props.deviceName, getenv("DM_GFX_SIM_GPU")), .cached = env_int("DM_VK_NATIVE_POOL_CACHED", -1),
                        .selftest = env_int("DM_VK_NATIVE_POOL_SELFTEST", 3), .addr_bits = 40, .max_allocs = 0,   // [2.11] 3: + the second-buffer test
                        .device_address = (&dm_vk_bda && dm_vk_bda > 0) || (&dm_vk_desc_buf && dm_vk_desc_buf > 0) || (&dm_vk_bda_vkn && dm_vk_bda_vkn > 0),   // [3.15б] the compute cull
                        .placed = (&dm_vk_map_placed && dm_vk_map_placed > 0) && env_int("DM_VK_NATIVE_POOL_PLACE", 1) > 0,
                        .export_dmabuf = (&dm_vk_pool_export && dm_vk_pool_export > 0) && env_int("DM_VK_NATIVE_POOL_EXPORT", 1) > 0,
                        .cond_render = &dm_vk_cond_render && dm_vk_cond_render > 0};   // [2.6]
    if (cfg.cached > 1) cfg.cached = 1;
    int inited = vkn_pool_init(&cfg);
    if (inited && cfg.export_dmabuf) {   // [pool fix 2] exportable memory refused by every type: the old memory, said in red
        LOG(RED "[vkn] pools: no memory type takes exportable (dma-buf) pool memory: KGSL's / the driver's own memory instead (the old path drew squares on it on Turnip, f20-f23)");
        cfg.export_dmabuf = 0; inited = vkn_pool_init(&cfg);
    }
    pool_kind_ladder(&cfg, &inited);   // [2.11] a failed self-test: the other memory kind (export <-> the driver's own)
    if (inited) { LOG(RED "[vkn] pools: no usable memory type: pools off"); g_level = 0; return; }
    g_place = vkn_pool_placed_on();   // [pool fix 2]
    { const int lend = env_int("DM_VK_NATIVE_POOL_LEND", 1); g_lend = lend == 1; vkn_pool_set_lend(lend < 0 ? 0 : lend > 2 ? 2 : lend); }   // [pool fix 2, bisect]
    LOG("%s[vkn] pools: DM_VK_NATIVE_POOL_EXPORT=%d: %s", cfg.export_dmabuf || env_int("DM_VK_NATIVE_POOL_EXPORT", 1) <= 0 ? "" : RED, env_int("DM_VK_NATIVE_POOL_EXPORT", 1),
        cfg.export_dmabuf ? "pool memory allocated exportable as a dma-buf (on KGSL a dma-heap buffer imported, the kind of memory an AHB import is)" :
        env_int("DM_VK_NATIVE_POOL_EXPORT", 1) <= 0 ? "off: the driver's own memory (the squares of f20-f23 on Turnip)" : "not available on this device: the driver's own memory");
    g_hookonly = env_int("DM_VK_NATIVE_POOL_HOOKONLY", 0) > 0;
    if (!g_lend || g_hookonly) LOG("[vkn] pools: BISECT %s%s", !g_lend ? (env_int("DM_VK_NATIVE_POOL_LEND", 1) == 2 ? "DM_VK_NATIVE_POOL_LEND=2: our pools kept off the old path's zero-copy (it copies them on the CPU; the GPU never reads our memory) " :
                                   "DM_VK_NATIVE_POOL_LEND=0: the old path does not adopt our memory (its own AHB chunks over our pools) ") : "",
                                   g_hookonly ? "DM_VK_NATIVE_POOL_HOOKONLY=1: our creator path on the engine allocator's storage (no Vulkan memory)" : "");
    LOG("[vkn] pools: DM_VK_NATIVE_POOL_PLACE=%d: %s", env_int("DM_VK_NATIVE_POOL_PLACE", 1),
        g_place ? "pools we take go at the address the engine's allocator gives them (the old path sees a POOL=0 run's addresses)" :
        !(&dm_vk_map_placed && dm_vk_map_placed > 0) ? "the device has no VK_EXT_map_memory_placed: our memory mapped anywhere (the old placement)" :
        env_int("DM_VK_NATIVE_POOL_PLACE", 1) <= 0 ? "off: our memory mapped anywhere (the old placement)" : "placed mappings refused by the probe (see above): the old placement");
    // [pool fix 25.11] the types the hook takes: the mask (0x7 at =2: type 3 = textures and render targets stays the engine's), the use by
    // NVN flags, and at =2 only uses whose memory is what the old path's zero-copy has (it draws there): host-visible, coherent, cached
    const int along = etr_vkn_mode() == VKN_ALONGSIDE, share_all = along && env_int("DM_VK_NATIVE_POOL_SHARE", 0) > 0;
    g_types = (uint32_t)env_int("DM_VK_NATIVE_POOL_TYPES", along ? 0x7 : 0xf) & 0xf;
    const VkMemoryPropertyFlags zc_mem = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    char map[192]; int mo = 0;
    for (int ty = 0; ty < 8; ty++) {
        const uint32_t f = type_flags(ty); g_use[ty] = etr_vkn_pool_use_of_flags(f);
        if (ty < 4 && mo >= 0 && mo < (int)sizeof map) mo += snprintf(map + mo, sizeof map - (size_t)mo, "%s%d (%#x%s) %s", ty ? ", " : "", ty, f, f & F_COMPRESSIBLE ? " compressible" : "",
                                                                     g_use[ty] < 0 ? "engine's" : vkn_pool_use_name(g_use[ty]));
    }
    for (int u = 0; along && u < VKN_PU_N; u++) {
        const int t = vkn_pool_use_type(u); uint32_t tys = 0;
        for (int ty = 0; ty < 8; ty++) if (g_use[ty] == u && (g_types >> ty & 1)) tys |= 1u << ty;
        if (t < 0 || !tys || (d->mem.memoryTypes[t].propertyFlags & zc_mem) == zc_mem) continue;
        if (share_all) { LOG("[vkn] pools: %s pools (types %#x) shared with the old path although our memory type %d (flags %#x) is not its zero-copy memory (host-visible, coherent, cached): DM_VK_NATIVE_POOL_SHARE=1",
                             vkn_pool_use_name(u), tys, t, (unsigned)d->mem.memoryTypes[t].propertyFlags); continue; }
        g_use_off |= 1u << u;
        LOG("[vkn] pools: %s pools (types %#x) keep the engine's memory at DM_VK_NATIVE=2: our memory type %d (flags %#x) is not the old path's zero-copy memory (host-visible, coherent, cached); DM_VK_NATIVE_POOL_SHARE=1 shares them",
            vkn_pool_use_name(u), tys, t, (unsigned)d->mem.memoryTypes[t].propertyFlags);
    }
    g_taken = 0;
    for (int ty = 0; ty < 8; ty++) if ((g_types >> ty & 1) && g_use[ty] >= 0 && !(g_use_off >> g_use[ty] & 1) && vkn_pool_use_type(g_use[ty]) >= 0) g_taken |= 1u << ty;
    LOG("[vkn] pools: types by their NVN flags: %s; taken %#x of mask %#x%s", map, g_taken, g_types,
        along && !(g_types & 8) && g_use[3] >= 0 ? "; type 3 (textures, render targets) keeps the engine's memory at DM_VK_NATIVE=2 (DM_VK_NATIVE_POOL_TYPES=0xf takes it)" : "");
    void *s_create = NULL, *s_free = NULL;
    if (g_taken) {
        if (etr_vkn_direct_hook) { s_create = etr_vkn_direct_hook((void *)etr_vkn_pool_create_hook); s_free = etr_vkn_direct_hook((void *)etr_vkn_pool_storage_free_hook); }   // [1.1b] the hooks themselves at DIRECT=1
        else { s_create = etr_vkn_stack_stub((void *)etr_vkn_pool_create_hook); s_free = etr_vkn_stack_stub((void *)etr_vkn_pool_storage_free_hook); }
        if (!s_create || !s_free) { LOG(RED "[vkn] pools: no host-stack stubs: pools off"); g_level = 0; return; }
        // the original: its 4 prologue words (position independent) + a jump to main+0x338cf0c
        uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (t == MAP_FAILED) { LOG(RED "[vkn] pools: no page for the trampoline: pools off"); g_level = 0; return; }
        const uint64_t cont = (uint64_t)(uintptr_t)(base + A_CREATE + 16);
        memcpy(t, k_create_orig, 16); t[4] = 0x58000050; t[5] = 0xd61f0200; t[6] = (uint32_t)cont; t[7] = (uint32_t)(cont >> 32);   // ldr x16, #8; br x16; .quad
        if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { LOG(RED "[vkn] pools: trampoline mprotect errno %d: pools off", errno); g_level = 0; return; }
        __builtin___clear_cache((char *)t, (char *)(t + 8));
#if defined(__aarch64__) && defined(__ELF__)
        if (!g_orig) g_orig = (uint32_t (*)(uint64_t, uint32_t, int32_t))(void *)t;
#endif
    }
    {   // [2.13] DM_VK_NATIVE_POOL_VIRT: virtual ranges + physical imports for our draws (=1 only; the import needs the dma-buf extensions)
        const char *e = getenv("DM_VK_NATIVE_POOL_VIRT");
        g_virt = e && *e ? atoi(e) != 0 : etr_vkn_mode() == VKN_NATIVE;   // (default: on at =1 only; =2 only when asked - the host tests)
        const char *mc = getenv("DM_VK_NATIVE_POOL_MAPCHECK"); g_mapchk = mc && *mc && strcmp(mc, "0");   // [3.4] ([5.15ж] default 0)
        const char *lr = getenv("DM_VK_NATIVE_LKRUN"); g_lkrun = !(lr && !strcmp(lr, "0"));   // [3.14б]
        if (g_virt && !(&dm_vk_pool_export && dm_vk_pool_export)) LOG("[vkn] pools: DM_VK_NATIVE_POOL_VIRT=1 without the dma-buf extensions: virtual ranges resolve, physical pools stay without a buffer (draws copy or drop)");
    }
    // the alongside wrappers (resolved later by the game's NVN loader)
    int bad = etr_vkn_alongside("nvnMemoryPoolInitialize", (void *)w_init, (void **)&g_old_init) | etr_vkn_alongside("nvnMemoryPoolFinalize", (void *)w_fini, (void **)&g_old_fini) |
              etr_vkn_alongside("nvnMemoryPoolMapVirtual", (void *)w_mapv, (void **)&g_old_mapv);
    int flush_wrap = g_level >= 2;
    for (int ty = 0; ty < 8; ty++) if ((g_taken >> ty & 1) && !vkn_pool_use_coherent(g_use[ty])) flush_wrap = 1;
    if (flush_wrap) bad |= etr_vkn_alongside("nvnMemoryPoolFlushMappedRange", (void *)w_flush, (void **)&g_old_flush);
    if (bad) { LOG(RED "[vkn] pools: an NVN entry wrapper could not be registered: pools off"); g_level = 0; return; }
    if (!g_taken) {   // nothing to replace: the engine allocates every pool; the wrappers keep the records and the page map
        LOG("[vkn] pools: DM_VK_NATIVE_POOL=%d%s: no pool type taken: the creator and the storage frees stay unpatched (the engine's memory for every pool); page map and census only",
            g_level, g_level >= 2 ? " (verify)" : "");
        return;
    }
    // the sites: the creator's entry, the two storage frees
    const uint64_t sc = (uint64_t)(uintptr_t)s_create, sf = (uint64_t)(uintptr_t)s_free;
    const uint32_t create_w[4] = {0x58000050, 0xd61f0200, (uint32_t)sc, (uint32_t)(sc >> 32)};   // ldr x16, #8; br x16; .quad stub
    const uint32_t free1_w[7] = {0xf9400be1, 0x58000070, 0xd63f0200, 0x14000004, (uint32_t)sf, (uint32_t)(sf >> 32), 0xd503201f};   // ldr x1,[sp,#0x10]; ldr x16,#12; blr x16; b +16; .quad; nop
    const uint32_t free2_w[8] = {0xaa1503e1, 0x92407e74, 0xd360be73, 0x58000070, 0xd63f0200, 0x14000003, (uint32_t)sf, (uint32_t)(sf >> 32)};   // mov x1,x21; and; ubfx; ldr x16,#12; blr x16; b +12; .quad
    if (patch(A_FREE1, k_free1_orig, free1_w, 7, text_end) || patch(A_FREE2, k_free2_orig, free2_w, 8, text_end) || patch(A_CREATE, k_create_orig, create_w, 4, text_end)) {
        LOG(RED "[vkn] pools: patching failed half way: STOPPING (the game would free our memory with its allocator)"); die("[vkn] pool hook install failed");
    }
    LOG("[vkn] pools: DM_VK_NATIVE_POOL=%d%s: types %#x in Vulkan memory (hook main+%#x, storage frees main+%#x / main+%#x), FlushMappedRange %s; the old path binds our memory in place",
        g_level, g_level >= 2 ? " (verify)" : "", g_taken, A_CREATE, A_FREE1, A_FREE2, flush_wrap ? "wrapped" : "not needed (coherent)");
}

// ---- the census ----
void etr_vkn_pool_census(void) {
    if (!g_level) return;
    dirty_selftest();   // [pool fix 2] once
    vkn_pool_collect(0);
    vkn_pool_stats s; vkn_pool_stats_get(&s);
    static uint64_t last;
    vgrave_collect(0);   // [2.13]
    uint64_t rsum = 0; for (int k = 0; k < ETR_RES_KINDS; k++) rsum += vkn_tc_sum(&g_tc, k) * (uint64_t)(k + 3);
    const uint64_t key = rsum + atomic_load(&c_imp) * 7919 + atomic_load(&c_imp_fail) * 104729 + s.created * 31 + s.freed * 7 + s.wrapped * 3 + s.vpages_mapped + s.vpages_unmapped + atomic_load(&c_vmis) * 1000003 + s.borrows + atomic_load(&c_refused) + s.unplaced * 131 +
                         atomic_load(&c_hookonly) * 17 + atomic_load(&c_not_lent) * 19;
    if (key == last) return;
    last = key;
    LOG("[vkn] pools: ours %llu live (%.0f MB: readback %llu, signalled %llu, stream %llu, device %llu; made %llu, refused %llu, freed %llu, pending %llu; allocations %llu), "
        "engine-own %llu (%.0f MB, original path %llu), translator borrows %llu live (adopted %llu, copy path %llu), storage frees ours %llu / engine %llu, "
        "virtual %llu (pages live %llu, mapped %llu, unmapped %llu, requests %llu, refused %llu, unknown physical %llu), flushes %llu of %llu signals; verify %llu checks, %llu mismatches; types taken %#x; "
        "at the engine's address %llu (live %llu, given back %llu, refused %llu, room != size %llu); bisect: hook-only %llu, not lent %llu",
        (unsigned long long)(s.live[0] + s.live[1] + s.live[2] + s.live[3]), (s.bytes[0] + s.bytes[1] + s.bytes[2] + s.bytes[3]) / 1048576.0,
        (unsigned long long)s.live[0], (unsigned long long)s.live[1], (unsigned long long)s.live[2], (unsigned long long)s.live[3], (unsigned long long)s.created,
        (unsigned long long)s.refused, (unsigned long long)s.freed, (unsigned long long)s.pending, (unsigned long long)s.allocs, (unsigned long long)s.wrapped, s.wrapped_bytes / 1048576.0,
        (unsigned long long)atomic_load(&c_orig), (unsigned long long)s.borrowed_live, (unsigned long long)atomic_load(&c_adopted), (unsigned long long)atomic_load(&c_copypath),
        (unsigned long long)atomic_load(&c_storage_frees), (unsigned long long)atomic_load(&c_engine_frees), (unsigned long long)s.vpools, (unsigned long long)s.vpages_live,
        (unsigned long long)s.vpages_mapped, (unsigned long long)s.vpages_unmapped, (unsigned long long)atomic_load(&c_vmap_reqs), (unsigned long long)s.vmap_refused,
        (unsigned long long)atomic_load(&c_unknown_phys), (unsigned long long)s.flushes, (unsigned long long)atomic_load(&c_flush_ours), (unsigned long long)atomic_load(&c_vchecks),
        (unsigned long long)atomic_load(&c_vmis), g_taken, (unsigned long long)atomic_load(&c_placed), (unsigned long long)s.placed_live, (unsigned long long)s.unplaced,
        (unsigned long long)atomic_load(&c_place_refused), (unsigned long long)atomic_load(&c_place_size), (unsigned long long)atomic_load(&c_hookonly), (unsigned long long)atomic_load(&c_not_lent));
    uint64_t rr[ETR_RES_KINDS]; for (int k = 0; k < ETR_RES_KINDS; k++) rr[k] = vkn_tc_sum(&g_tc, k);
    LOG("%s[vkn] pools [2.13]: engine memory for draws (DM_VK_NATIVE_POOL_VIRT=%d): virtual ranges %u (of %u made), physical pools imported %llu live %llu (%.0f MB; refused %llu, "
        "no dma-buf - memfd or several chunks - %llu); lookups since start: ours %llu, through a virtual pool %llu; not bindable: no pool %llu, engine-own pool %llu, "
        "unmapped virtual page %llu, over two physical pieces %llu, physical pool without a buffer %llu; [3.4] physical pools on route B's own memory %llu, runs joined over "
        "neighbouring arena slices %llu, MapVirtual over pages a recording not yet submitted read %llu (64 KB granules %llu; expected 0)",
        rr[ETR_RES_K_WRAPPED] + rr[ETR_RES_K_VUNMAPPED] + rr[ETR_RES_K_VSPLIT] + rr[ETR_RES_K_VPHYS] ? RED : "", g_virt, (unsigned)atomic_load(&g_nvr_live), (unsigned)atomic_load(&g_nvr_made),
        (unsigned long long)atomic_load(&c_imp), (unsigned long long)s.imported, s.imported_bytes / 1048576.0, (unsigned long long)atomic_load(&c_imp_fail),
        (unsigned long long)atomic_load(&c_imp_nofd), (unsigned long long)rr[ETR_RES_K_OURS], (unsigned long long)rr[ETR_RES_K_VIRT], (unsigned long long)rr[ETR_RES_K_NONE],
        (unsigned long long)rr[ETR_RES_K_WRAPPED], (unsigned long long)rr[ETR_RES_K_VUNMAPPED], (unsigned long long)rr[ETR_RES_K_VSPLIT], (unsigned long long)rr[ETR_RES_K_VPHYS],
        (unsigned long long)atomic_load(&c_imp_own), (unsigned long long)s.vresolve_joined, (unsigned long long)atomic_load(&c_map_inflight), (unsigned long long)atomic_load(&c_map_inflight_pages));
}
#endif
