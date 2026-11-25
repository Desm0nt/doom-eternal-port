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
// Other switches: DM_VK_NATIVE_POOL_CACHED (0 / 1: stream pools write-combined / cached, default by family, DM_GFX_SIM_GPU counts),
// DM_VK_NATIVE_POOL_SELFTEST (2 CPU + GPU at boot, default; 1 CPU only; 0 none), DM_VK_NATIVE_POOL_TYPES (mask of pool types taken),
// DM_VK_NATIVE_POOL_SHARE (=2 only: 0 default as above, 1 share every taken use whatever its memory).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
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
#include "hle_etr_vkn_stack.h"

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
static void vmis(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void vmis(const char *fmt, ...) {
    const uint64_t n = atomic_fetch_add(&c_vmis, 1);
    if (n >= 16) return;
    char b[512]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    LOG(RED "[vkn] pool verify MISMATCH: %s", b);
}
int xbg_zc_probe(const void *p, size_t n, VkDeviceMemory *mem) __attribute__((weak));
extern int dm_vk_bda __attribute__((weak)), dm_vk_desc_buf __attribute__((weak));   // android/vulkan_present.cpp: bufferDeviceAddress enabled on the device   // xbg_game.cpp: 1 = a zero-copy chunk holds p (its memory), 0 none, -1 off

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
uint32_t etr_vkn_pool_create_hook(uint64_t size, uint32_t align, int32_t type) {
    const int use = type >= 0 && type < 8 && (g_taken >> type & 1) ? g_use[type] : -1;   // g_taken: the mask, the use, the =2 rule (install)
    int32_t *head = (int32_t *)(g_base + G_FREE_HEAD);
    const int32_t id = *head;
    if (use < 0 || vkn_pool_use_type(use) < 0 || id < 0 || id >= IDS) return original(size, align, type);   // not ours, or the original's own odd paths (an empty list = its fatal)
    uint8_t *ent = *(uint8_t **)(g_base + G_FREE_ENT) + (uint64_t)id * 16;
    const int32_t next = *(int32_t *)ent; const uint16_t low = *(uint16_t *)ent;
    *head = next; *(uint16_t *)ent = 0;   // as 0x338cf3c..0x338cf44
    const uint64_t sz = (size + 0xfff) & ~0xfffull;
    const char *why = NULL;
    vkn_pool *vp = vkn_pool_create(sz, (align + 0xfffu) & ~0xfffu, use, (uint64_t)id, &why);
    void *obj = NULL;
    if (vp) obj = eng_alloc(0x100, 0x10, -1);
    if (!vp || !obj) {
        if (vp) vkn_pool_release(vp);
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
        eng_free(obj); vkn_pool_release(vp);
        *(uint16_t *)ent = low; *(int32_t *)ent = next; *head = id;
        return original(size, align, type);
    }
    *(void **)(g_base + G_REG + (uint64_t)(id & 0xffff) * 8) = obj;
    pthread_mutex_lock(&g_rec_mu);
    prec *r = rec_put(obj);
    if (r) { r->vp = vp; r->id = (uint32_t)id; r->type = (int8_t)type; r->ours = 1; r->flags = flags; g_id_obj[id] = obj; }
    pthread_mutex_unlock(&g_rec_mu);
    if (!r) LOG(RED "[vkn] pool record table full: pool #%d is ours but not findable by object (its storage free still is)", id);
    const uint64_t n = atomic_fetch_add(&c_ours, 1); atomic_fetch_add(&c_by_type[type], 1);
    if (n < 16) LOG("[vkn] pool #%d type %d (%s) %.2f MB align %#x: our memory %p (Vulkan type %u, %s), caller main+%#llx", id, type, vkn_pool_use_name(use),
                    sz / 1048576.0, align, (void *)vp->cpu, vp->mtype, vp->coherent ? "coherent" : "flushed", (unsigned long long)(etr_vkn_caller() - (uint64_t)(uintptr_t)g_base));
    if (g_level >= 2) {   // verify: the HLE's view of the pool, the translator's zero-copy chunk
        atomic_fetch_add(&c_vchecks, 1);
        const uint64_t a = ((fn_u64)SLOT(S_ADDR))(obj), sz2 = ((fn_u64)SLOT(S_SIZE))(obj); void *m = ((fn_map)SLOT(S_MAP))(obj); const int f = ((fn_flags)SLOT(S_FLAGS))(obj);
        if (a != (uint64_t)(uintptr_t)vp->cpu || m != (void *)vp->cpu || sz2 != sz || (uint32_t)f != flags)
            vmis("pool #%d: HLE address %#llx map %p size %#llx flags %#x, ours %p size %#llx flags %#x", id, (unsigned long long)a, m, (unsigned long long)sz2, f, (void *)vp->cpu, (unsigned long long)sz, flags);
        VkDeviceMemory zm = VK_NULL_HANDLE; const int z = xbg_zc_probe ? xbg_zc_probe(vp->cpu, 1, &zm) : -1;
        if (z == 1 && zm == vp->mem) atomic_fetch_add(&c_adopted, 1);
        else if (z == 1) vmis("pool #%d at %p: the translator's zero-copy chunk there is memory %#llx, not ours %#llx (mapped over our pool)", id, (void *)vp->cpu, (unsigned long long)(uintptr_t)zm, (unsigned long long)(uintptr_t)vp->mem);
        else atomic_fetch_add(&c_copypath, 1);
    }
    return (uint32_t)id;
}
void etr_vkn_pool_storage_free_hook(void *x0_unused, void *storage) {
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
    vkn_pool_release(p);
}

// ---- alongside wrappers ----
static fn_init g_old_init; static fn_fini g_old_fini; static fn_mapv g_old_mapv; static fn_flush g_old_flush;
static uint8_t w_init(void *pool, const void *b) {
    const uint8_t ok = g_old_init(pool, b);
    if (!ok || t_creating == pool) return ok;   // ours: the hook records it
    const int flags = ((fn_flags)SLOT(S_FLAGS))(pool); const uint64_t size = ((fn_u64)SLOT(S_SIZE))(pool);
    vkn_pool *vp = NULL; vkn_vpool *vv = NULL;
    if (flags & NVN_POOL_VIRTUAL) vv = vkn_vpool_create(size, (uint64_t)(uintptr_t)pool);
    else { void *cpu = ((fn_map)SLOT(S_MAP))(pool); if (cpu && size) vp = vkn_pool_wrap(cpu, size, ~0ull); }
    pthread_mutex_lock(&g_rec_mu);
    prec *r = rec_put(pool);
    if (r) { r->vp = vp; r->vv = vv; r->flags = (uint32_t)flags; r->ours = 0; }
    pthread_mutex_unlock(&g_rec_mu);
    if (!r) { if (vp) vkn_pool_release(vp); if (vv) vkn_vpool_destroy(vv); }
    return ok;
}
static void w_fini(void *pool) {
    prec r; int have;
    pthread_mutex_lock(&g_rec_mu);
    const int i = rec_find(pool); have = i >= 0; if (have) { r = g_rec[i]; if (r.ours) g_rec[i].finalized = 1; else rec_del(pool); }
    pthread_mutex_unlock(&g_rec_mu);
    g_old_fini(pool);
    if (have && !r.ours) { if (r.vp) vkn_pool_release(r.vp); if (r.vv) vkn_vpool_destroy(r.vv); }   // (mode 2: nobody resolves through them)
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
    vkn_pool_cfg cfg = {.family = vkn_policy_family_from(d->props.vendorID, d->props.deviceName, getenv("DM_GFX_SIM_GPU")), .cached = env_int("DM_VK_NATIVE_POOL_CACHED", -1),
                        .selftest = env_int("DM_VK_NATIVE_POOL_SELFTEST", 2), .addr_bits = 40, .max_allocs = 0,
                        .device_address = (&dm_vk_bda && dm_vk_bda > 0) || (&dm_vk_desc_buf && dm_vk_desc_buf > 0)};
    if (cfg.cached > 1) cfg.cached = 1;
    if (vkn_pool_init(&cfg)) { LOG(RED "[vkn] pools: no usable memory type: pools off"); g_level = 0; return; }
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
        s_create = etr_vkn_stack_stub((void *)etr_vkn_pool_create_hook); s_free = etr_vkn_stack_stub((void *)etr_vkn_pool_storage_free_hook);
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
    vkn_pool_collect(0);
    vkn_pool_stats s; vkn_pool_stats_get(&s);
    static uint64_t last;
    const uint64_t key = s.created * 31 + s.freed * 7 + s.wrapped * 3 + s.vpages_mapped + s.vpages_unmapped + atomic_load(&c_vmis) * 1000003 + s.borrows + atomic_load(&c_refused);
    if (key == last) return;
    last = key;
    LOG("[vkn] pools: ours %llu live (%.0f MB: readback %llu, signalled %llu, stream %llu, device %llu; made %llu, refused %llu, freed %llu, pending %llu; allocations %llu), "
        "engine-own %llu (%.0f MB, original path %llu), translator borrows %llu live (adopted %llu, copy path %llu), storage frees ours %llu / engine %llu, "
        "virtual %llu (pages live %llu, mapped %llu, unmapped %llu, requests %llu, refused %llu, unknown physical %llu), flushes %llu of %llu signals; verify %llu checks, %llu mismatches; types taken %#x",
        (unsigned long long)(s.live[0] + s.live[1] + s.live[2] + s.live[3]), (s.bytes[0] + s.bytes[1] + s.bytes[2] + s.bytes[3]) / 1048576.0,
        (unsigned long long)s.live[0], (unsigned long long)s.live[1], (unsigned long long)s.live[2], (unsigned long long)s.live[3], (unsigned long long)s.created,
        (unsigned long long)s.refused, (unsigned long long)s.freed, (unsigned long long)s.pending, (unsigned long long)s.allocs, (unsigned long long)s.wrapped, s.wrapped_bytes / 1048576.0,
        (unsigned long long)atomic_load(&c_orig), (unsigned long long)s.borrowed_live, (unsigned long long)atomic_load(&c_adopted), (unsigned long long)atomic_load(&c_copypath),
        (unsigned long long)atomic_load(&c_storage_frees), (unsigned long long)atomic_load(&c_engine_frees), (unsigned long long)s.vpools, (unsigned long long)s.vpages_live,
        (unsigned long long)s.vpages_mapped, (unsigned long long)s.vpages_unmapped, (unsigned long long)atomic_load(&c_vmap_reqs), (unsigned long long)s.vmap_refused,
        (unsigned long long)atomic_load(&c_unknown_phys), (unsigned long long)s.flushes, (unsigned long long)atomic_load(&c_flush_ours), (unsigned long long)atomic_load(&c_vchecks),
        (unsigned long long)atomic_load(&c_vmis), g_taken);
}
#endif
