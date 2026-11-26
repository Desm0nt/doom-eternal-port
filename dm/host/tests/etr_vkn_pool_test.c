// [ETERNAL route B] Host test of dm/host/hle_etr_vkn_pool.c (package 1.3), x86 Linux (WSL gcc), on a fake main image and the mock Vulkan
// (dm/gfx/vkn/tests/vkn_mock_vk.h). The fake main holds what the hook touches at the game's addresses: the three hook sites with this
// build's words, the free list (G_78e4508 / [G_78e4510]), the registry (G_78e4518), the allocator object (G_80cf5c0: vtbl+0x28 alloc,
// +0x48 free), the device (G_76af1c8), the pool-type flag table's initialisers, and the game's NVN slots - thunks that call through an
// implementation pointer per entry as the HLE's thunks do (the "HLE" here: a fake pool object, virtual pools with a host range,
// MapVirtual copying the physical bytes). The original 0x338cefc is a C copy of it (etr_vkn_pool_set_original).
//   on       DM_VK_NATIVE=2, DM_VK_NATIVE_POOL unset: sites patched (window words), wrappers installed at resolution; types 0-3 ours
//            (storage = our pool, registry, free list, flags, (buffer, offset)); 4 / 5 / 6 the original + wrapped; 7 virtual -> our page
//            map following MapVirtual; the storage-free hook frees ours itself (never the engine's allocator) and passes the engine's
//            storage on; a refused allocation goes back to the original with the same pool number; 300 pools made and destroyed;
//   verify   DM_VK_NATIVE_POOL=2: no mismatch on an honest HLE; an HLE whose MapVirtual does not copy, a storage freed before Finalize -> red;
//   mask     DM_VK_NATIVE_POOL_TYPES=0x3: type 2 goes to the original;
//   [pool fix 25.11] uses: the use of every type by its NVN flags (type 3 0xa2 = stream); tex: =2 + POOL_TYPES=0xf, type 3 ours in
//            the old zero-copy's kind of memory (host-visible, coherent, cached); wc: =2 on a set without such a type (Mali class):
//            nothing taken, nothing patched, the wrappers in; wc_share: the same with DM_VK_NATIVE_POOL_SHARE=1: taken (A/B).
//            (on = =2 default: types 0-2 ours, type 3 the original.)
//   off      DM_VK_NATIVE_POOL=0 / junk: nothing patched or wrapped; another build's words: nothing patched.
// Build + run: dm/host/tests/etr_vkn_test.sh (with etr_vkn_test.c).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include "../hle.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_pool.h"
#include "../../gfx/vkn/vkn_pool.h"

module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) if ((const uint8_t *)p >= g_mod[i].base && (const uint8_t *)p < g_mod[i].base + g_mod[i].size) return &g_mod[i];
    return NULL;
}
void *nvn_bigstack_top(uintptr_t sp) { (void)sp; return NULL; }

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

enum {
    IMG = 0x80d0000, TEXT_END = 0x356ead0, A_CREATE = 0x338cefc, A_FREE1 = 0x3395a40, A_FREE2 = 0x3395ca0,
    G_FREE_HEAD = 0x78e4508, G_FREE_ENT = 0x78e4510, G_REG = 0x78e4518, G_ALLOC = 0x80cf5c0, G_DEVICE = 0x76af1c8,
    S_SETDEFAULTS = 0x76af4f0, S_SETDEVICE = 0x76af4e8, S_SETFLAGS = 0x76af500, S_SETSTORAGE = 0x76af4f8, S_INIT = 0x76af528,
    S_FINALIZE = 0x76af538, S_MAP = 0x76af540, S_ADDR = 0x76af1c0, S_SIZE = 0x76af560, S_FLAGS = 0x76af568, S_MAPV = 0x76af558, S_FLUSH = 0x76af548,
    G_FLAGS_GUARD = 0x7964538, R_FLAGS_LO = 0x500fe40, R_FLAGS_HI = 0x500b820, IDS = 4096
};
static const uint32_t k_create_orig[4] = {0xd10203ff, 0xa9047bfd, 0x910103fd, 0xa9055ff8};
static const uint32_t k_free1_orig[7] = {0xd00269c8, 0xf942e100, 0xf9400008, 0xf9402508, 0xf9400be1, 0x52800202, 0xd63f0100};
static const uint32_t k_free2_orig[8] = {0xf942e300, 0xaa1503e1, 0x52800202, 0xf9400008, 0xf9402508, 0x92407e74, 0xd360be73, 0xd63f0100};
static const uint32_t k_flags[8] = {0x12, 0x24, 0x22, 0xa2, 0x62, 0x14, 0x10c, 0x221};
static uint8_t *B;
#define AT(T, a) (*(T *)(B + (a)))

// ---- the engine's allocator: aligned blocks, every free checked against what it handed out ----
enum { MAXBLK = 1 << 14 };
static void *g_blk[MAXBLK]; static int g_nblk, g_foreign_frees, g_engine_frees;
// [pool fix 2] run_placed: the storage (tag 0xbb, w5 0) comes from a low bump arena (below 2^40, as the guest alias region), like the game's
static uint8_t *g_low; static uint64_t g_low_used; static int g_low_on; enum { LOW_BYTES = 64 << 20 };
static void *fake_alloc(void *self, uint64_t size, uint32_t tag, uint32_t z, uint32_t align, int32_t w5) {
    (void)self; (void)tag; (void)z; (void)w5;
    void *p;
    if (g_low_on && w5 == 0 && tag == 0xbb) {
        const uint64_t al = align < 4096 ? 4096 : align, at = (g_low_used + al - 1) & ~(al - 1), n = (size + 4095) & ~4095ull;
        p = at + n <= LOW_BYTES ? g_low + at : NULL; if (p) { g_low_used = at + n; memset(p, 0x5a, (size_t)n); }   // the engine's pages: not zero
        if (p) for (int i = 0; i < MAXBLK; i++) if (!g_blk[i]) { g_blk[i] = p; g_nblk++; break; }
        return p;
    }
    p = aligned_alloc(align < 16 ? 16 : align, (size + 4095) & ~4095ull);
    if (p) { memset(p, 0, (size + 4095) & ~4095ull); for (int i = 0; i < MAXBLK; i++) if (!g_blk[i]) { g_blk[i] = p; g_nblk++; break; } }
    return p;
}
static void fake_free(void *self, void *p, uint32_t w2) {
    (void)self; (void)w2;
    if (!p) return;
    for (int i = 0; i < MAXBLK; i++) if (g_blk[i] == p) { g_blk[i] = NULL; g_nblk--; g_engine_frees++; if (!(g_low && (uint8_t *)p >= g_low && (uint8_t *)p < g_low + LOW_BYTES)) free(p); return; }
    g_foreign_frees++;   // the engine freeing a pointer it never allocated: the bug the hook prevents
}
static void *g_vtbl[16]; static void *g_alloc_obj[2];

// ---- the "HLE": a pool object, builder, thunks through implementation pointers ----
typedef struct { void *dev, *mem; uint64_t size; int flags; } fbuilder;
typedef struct { uint32_t magic; int flags; uint8_t *mem; uint64_t size; uint8_t *vhost; } fpool;
static int g_hle_lie;
static void hle_defaults(void *b) { memset(b, 0, sizeof(fbuilder)); }
static void hle_device(void *b, void *d) { ((fbuilder *)b)->dev = d; }
static void hle_flags(void *b, int f) { ((fbuilder *)b)->flags = f; }
static void hle_storage(void *b, void *m, size_t n) { ((fbuilder *)b)->mem = m; ((fbuilder *)b)->size = n; }
static uint8_t hle_init(void *p, const void *bv) {
    const fbuilder *b = bv; fpool *o = p; o->magic = 0x4c4f4f50; o->flags = b->flags; o->mem = b->mem; o->size = b->size; o->vhost = NULL;
    if (b->flags & 0x200) { o->vhost = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); o->mem = o->vhost; }
    return 1;
}
static void hle_fini(void *p) { fpool *o = p; if (o->vhost) munmap(o->vhost, o->size); o->magic = 0; o->vhost = NULL; }
static void *hle_map(const void *p) { return ((const fpool *)p)->mem; }
static uint64_t hle_addr(const void *p) { return (uint64_t)(uintptr_t)((const fpool *)p)->mem; }
static uint64_t hle_size(const void *p) { return ((const fpool *)p)->size; }
static int hle_getflags(const void *p) { return ((const fpool *)p)->flags; }
typedef struct { void *phys; int64_t poff, voff; uint64_t size; int32_t sc, pad; } freq;
static uint8_t hle_mapv(void *p, int n, const void *rq) {
    fpool *o = p; const freq *r = rq;
    for (int k = 0; k < n && !g_hle_lie; k++) { if (r[k].phys) memcpy(o->vhost + r[k].voff, ((fpool *)r[k].phys)->mem + r[k].poff, r[k].size); else memset(o->vhost + r[k].voff, 0, r[k].size); }
    return 1;
}
static void hle_flush(const void *p, ptrdiff_t off, size_t n) { (void)p; (void)off; (void)n; }
// the implementation pointers the resolution hands to route B (as nvn_impl_slot does), and the game's slots (thunks)
static void *i_init = (void *)hle_init, *i_fini = (void *)hle_fini, *i_mapv = (void *)hle_mapv, *i_flush = (void *)hle_flush;
static uint8_t t_init(void *p, const void *b) { return ((uint8_t (*)(void *, const void *))i_init)(p, b); }
static void t_fini(void *p) { ((void (*)(void *))i_fini)(p); }
static uint8_t t_mapv(void *p, int n, const void *r) { return ((uint8_t (*)(void *, int, const void *))i_mapv)(p, n, r); }
static void t_flush(const void *p, ptrdiff_t o, size_t n) { ((void (*)(const void *, ptrdiff_t, size_t))i_flush)(p, o, n); }
static void resolve_all(void) {
    etr_vkn_nvn_resolved(10, "nvnMemoryPoolInitialize", &i_init, 1); etr_vkn_nvn_resolved(11, "nvnMemoryPoolFinalize", &i_fini, 1);
    etr_vkn_nvn_resolved(12, "nvnMemoryPoolMapVirtual", &i_mapv, 1); etr_vkn_nvn_resolved(13, "nvnMemoryPoolFlushMappedRange", &i_flush, 1);
}

// ---- the original 0x338cefc, in C ----
static uint32_t fake_orig(uint64_t size, uint32_t align, int32_t type) {
    const int32_t id = AT(int32_t, G_FREE_HEAD); if (id < 0) return 0xffff;
    uint8_t *ent = AT(uint8_t *, G_FREE_ENT) + (uint64_t)id * 16;
    AT(int32_t, G_FREE_HEAD) = *(int32_t *)ent; *(uint16_t *)ent = 0;
    if (type == 4) size += 0x400;
    const uint64_t sz = (size + 0xfff) & ~0xfffull;
    void *st = type == 7 ? NULL : fake_alloc(NULL, sz, 0xbb, 0, (align + 0xfff) & ~0xfffu, 0);
    uint8_t b[64]; hle_defaults(b); hle_device(b, AT(void *, G_DEVICE)); hle_flags(b, (int)k_flags[type]); hle_storage(b, st, sz);
    void *obj = fake_alloc(NULL, 0x100, 0xbb, 0, 0x10, -1);
    if (!t_init(obj, b)) abort();
    AT(void *, G_REG + (uint64_t)id * 8) = obj;
    return (uint32_t)id;
}
// what 0x33957b0 does to a pool (both sites): Map, Finalize, free the object, free the storage (through the patched site = the hook)
static void destroy(uint32_t id, int skip_fini) {
    void *obj = AT(void *, G_REG + (uint64_t)id * 8);
    void *st = (hle_getflags(obj) & 0x200) ? NULL : hle_map(obj);
    if (!skip_fini) t_fini(obj);
    fake_free(NULL, obj, 0x10);
    etr_vkn_pool_storage_free_hook(NULL, st);
    AT(void *, G_REG + (uint64_t)id * 8) = NULL;
    uint8_t *ent = AT(uint8_t *, G_FREE_ENT) + (uint64_t)id * 16;
    *(int32_t *)ent = AT(int32_t, G_FREE_HEAD); AT(int32_t, G_FREE_HEAD) = (int32_t)id;
}
static uint8_t *g_ents;
static void fake_main(int good_words) {
    B = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    module_t *m = &g_mod[g_nmod++]; memset(m, 0, sizeof *m); strcpy(m->name, "main"); m->base = B; m->size = IMG; m->text_end = TEXT_END;
    memcpy(B + A_CREATE, k_create_orig, sizeof k_create_orig); memcpy(B + A_FREE1, k_free1_orig, sizeof k_free1_orig); memcpy(B + A_FREE2, k_free2_orig, sizeof k_free2_orig);
    if (!good_words) AT(uint32_t, A_FREE2 + 8) = 0xd503201f;
    memcpy(B + R_FLAGS_LO, k_flags, 16); memcpy(B + R_FLAGS_HI, k_flags + 4, 16); AT(uint8_t, G_FLAGS_GUARD) = 0;
    g_ents = calloc(IDS, 16);
    for (int i = 0; i < IDS; i++) *(int32_t *)(g_ents + i * 16) = i + 1 < IDS ? i + 1 : -1;
    AT(int32_t, G_FREE_HEAD) = 0; AT(uint8_t *, G_FREE_ENT) = g_ents;
    g_vtbl[0x28 / 8] = (void *)fake_alloc; g_vtbl[0x48 / 8] = (void *)fake_free; g_alloc_obj[0] = g_vtbl; AT(void *, G_ALLOC) = g_alloc_obj;
    AT(void *, G_DEVICE) = (void *)0xdead0;
    AT(void *, S_SETDEFAULTS) = (void *)hle_defaults; AT(void *, S_SETDEVICE) = (void *)hle_device; AT(void *, S_SETFLAGS) = (void *)hle_flags;
    AT(void *, S_SETSTORAGE) = (void *)hle_storage; AT(void *, S_INIT) = (void *)t_init; AT(void *, S_FINALIZE) = (void *)t_fini; AT(void *, S_MAP) = (void *)hle_map;
    AT(void *, S_ADDR) = (void *)hle_addr; AT(void *, S_SIZE) = (void *)hle_size; AT(void *, S_FLAGS) = (void *)hle_getflags; AT(void *, S_MAPV) = (void *)t_mapv; AT(void *, S_FLUSH) = (void *)t_flush;
    mk_exec_xfer = 1;   // the boot self-test's GPU part
}
static void boot(void) { etr_vkn_boot(); etr_vkn_after_load(); etr_vkn_pool_set_original(fake_orig); resolve_all(); }
static void *obj_of(uint32_t id) { return AT(void *, G_REG + (uint64_t)id * 8); }

// ---- runs (one process each: the boot reads the switches once) ----
static void run_on(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 1);
    const uint64_t hk = (uint64_t)(uintptr_t)etr_vkn_pool_create_hook, hf = (uint64_t)(uintptr_t)etr_vkn_pool_storage_free_hook;   // (x86: the stub is the hook)
    const uint32_t *w = (const uint32_t *)(B + A_CREATE), *f1 = (const uint32_t *)(B + A_FREE1), *f2 = (const uint32_t *)(B + A_FREE2);
    CHECK(w[0] == 0x58000050 && w[1] == 0xd61f0200 && w[2] == (uint32_t)hk && w[3] == (uint32_t)(hk >> 32));
    CHECK(f1[0] == 0xf9400be1 && f1[1] == 0x58000070 && f1[2] == 0xd63f0200 && f1[3] == 0x14000004 && f1[4] == (uint32_t)hf && f1[5] == (uint32_t)(hf >> 32) && f1[6] == 0xd503201f);
    CHECK(f2[0] == 0xaa1503e1 && f2[1] == 0x92407e74 && f2[2] == 0xd360be73 && f2[3] == 0x58000070 && f2[4] == 0xd63f0200 && f2[5] == 0x14000003 && f2[6] == (uint32_t)hf);
    CHECK(i_init != (void *)hle_init && i_fini != (void *)hle_fini && i_mapv != (void *)hle_mapv);   // wrapped
    CHECK(i_flush == (void *)hle_flush);                                                              // every used type coherent: not wrapped
    // ours: type 2
    const uint32_t id = etr_vkn_pool_create_hook(0x100001, 0x1000, 2);
    CHECK(id == 0); CHECK(AT(int32_t, G_FREE_HEAD) == 1); CHECK(*(uint16_t *)g_ents == 0);
    fpool *o = obj_of(id); vkn_pool *vp = etr_vkn_pool_by_id(id);
    CHECK(o && vp && !vp->wrapped && vp->buf); CHECK(o->mem == vp->cpu && o->size == 0x101000 && o->flags == 0x22);
    CHECK(etr_vkn_pool_of(o) == vp); CHECK(vkn_pool_find(o->mem + 0x1000, 16) == vp);
    VkBuffer bb; uint64_t off; CHECK(!vkn_pool_resolve(o->mem + 0x2000, 64, &bb, &off) && bb == vp->buf && off == vp->buf_off + 0x2000);
    CHECK(g_nblk == 1);   // the engine allocated only the pool object, not the storage
    // the other GPU types ours too; 4 / 5 / 6 the original (wrapped); 7 virtual
    uint32_t t0 = etr_vkn_pool_create_hook(0x1000, 0, 0), t1 = etr_vkn_pool_create_hook(0x40000, 0, 1), t3 = etr_vkn_pool_create_hook(0x100000, 0, 3);
    CHECK(etr_vkn_pool_by_id(t0) && !etr_vkn_pool_by_id(t0)->wrapped && ((fpool *)obj_of(t1))->flags == 0x24);
    CHECK(etr_vkn_pool_by_id(t3) && etr_vkn_pool_by_id(t3)->wrapped && ((fpool *)obj_of(t3))->flags == 0xa2);   // [pool fix] =2: type 3 keeps the engine's memory
    uint32_t t4 = etr_vkn_pool_create_hook(0x5000, 0, 4), t5 = etr_vkn_pool_create_hook(0x2000, 0, 5), t6 = etr_vkn_pool_create_hook(0x40000, 0, 6), t6b = etr_vkn_pool_create_hook(0x40000, 0, 6);
    CHECK(etr_vkn_pool_by_id(t4) && etr_vkn_pool_by_id(t4)->wrapped && ((fpool *)obj_of(t4))->size == 0x6000);
    CHECK(etr_vkn_pool_by_id(t5)->wrapped && etr_vkn_pool_by_id(t6)->wrapped && etr_vkn_pool_by_id(t6)->cpu == ((fpool *)obj_of(t6))->mem);
    uint32_t t7 = etr_vkn_pool_create_hook(0x400000, 0x10000, 7);
    fpool *vo = obj_of(t7); vkn_vpool *vv = etr_vkn_vpool_of(vo);
    CHECK(vv && vkn_vpool_size(vv) == 0x400000);
    // MapVirtual through the game's slot: our page map follows
    fpool *ph = obj_of(t6), *ph2 = obj_of(t6b);
    memset(ph->mem, 0xab, 0x40000); memset(ph2->mem, 0xcd, 0x40000);
    freq rq[3] = {{ph, 0x10000, 0, 0x8000, 0, 0}, {ph2, 0, 0x8000, 0x1000, 0, 0}, {ph, 0x3f000, 0x200000, 0x1000, 0, 0}};
    CHECK(t_mapv(vo, 3, rq) == 1);
    vkn_pool *pp; uint64_t po, run;
    CHECK(vkn_vpool_resolve(vv, 0x1000, 0x9000, &pp, &po, &run) == 1 && pp == etr_vkn_pool_by_id(t6) && po == 0x11000 && run == 0x7000);
    CHECK(vkn_vpool_resolve(vv, 0x8000, 0x1000, &pp, &po, &run) == 1 && pp == etr_vkn_pool_by_id(t6b) && po == 0);
    CHECK(vkn_vpool_resolve(vv, 0x200000, 0x1000, &pp, &po, &run) == 1 && po == 0x3f000);
    freq un = {NULL, 0, 0x2000, 0x2000, 0, 0}; CHECK(t_mapv(vo, 1, &un) == 1);
    CHECK(vkn_vpool_resolve(vv, 0x2000, 0x2000, &pp, &po, &run) == 0 && run == 0x2000);
    freq bad = {ph, 0x100, 0x100000, 0x1000, 0, 0}; CHECK(t_mapv(vo, 1, &bad) == 1);   // misaligned: ours refuses, the HLE's answer stands
    // destroy ours: the storage never reaches the engine's allocator
    uint8_t *st = o->mem; const int ef0 = g_engine_frees;
    destroy(id, 0);
    CHECK(g_foreign_frees == 0); CHECK(g_engine_frees == ef0 + 1);   // only the object
    CHECK(etr_vkn_pool_by_id(id) == NULL && vkn_pool_find(st, 1) == NULL);
    CHECK(AT(int32_t, G_FREE_HEAD) == (int32_t)id);
    // destroy wrapped ones: their storage goes to the engine
    destroy(t4, 0); CHECK(g_foreign_frees == 0 && g_engine_frees == ef0 + 3);
    destroy(t7, 0); CHECK(etr_vkn_vpool_of(vo) == NULL);
    // a refused allocation: the number goes back, the original takes it
    const int32_t head0 = AT(int32_t, G_FREE_HEAD);
    mk_fail_alloc = 1;
    const uint32_t r = etr_vkn_pool_create_hook(0x3000, 0, 2);
    CHECK(r == (uint32_t)head0); CHECK(etr_vkn_pool_by_id(r) != NULL); CHECK(etr_vkn_pool_by_id(r) && etr_vkn_pool_by_id(r)->wrapped);
    if (r != (uint32_t)head0) printf("refused: got %u, head was %d\n", r, head0);
    destroy(r, 0);
    // 300 pools of ours made and destroyed: every Vulkan object goes, the free list is whole again
    vkn_pool_collect(1);   // (released pools wait out their grace: none left behind before counting)
    const uint64_t mem0 = mk_live(MK_MEMORY);
    uint32_t ids[300];
    for (int i = 0; i < 300; i++) { ids[i] = etr_vkn_pool_create_hook(0x1000u * (1 + (unsigned)(i % 7)), 0, i % 3); CHECK(etr_vkn_pool_by_id(ids[i]) && !etr_vkn_pool_by_id(ids[i])->wrapped); }
    CHECK(mk_live(MK_MEMORY) == mem0 + 300);
    for (int i = 299; i >= 0; i--) destroy(ids[i], 0);
    vkn_pool_collect(1);
    CHECK(mk_live(MK_MEMORY) == mem0); CHECK(g_foreign_frees == 0);
    destroy(t0, 0); destroy(t1, 0); destroy(t3, 0); destroy(t5, 0); destroy(t6, 0); destroy(t6b, 0);
    vkn_pool_collect(1);
    CHECK(vkn_pool_count() == 0); CHECK(mk_live(MK_MEMORY) == mem0 - 2);   // t0, t1 were ours (t3: the engine's at =2)
    etr_vkn_pool_census();
    CHECK(mk_errors == 0);
}
static void run_verify(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "2", 1); fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 2); CHECK(i_flush != (void *)hle_flush);   // verify wraps the flush (counts the signals)
    const uint32_t a = etr_vkn_pool_create_hook(0x2000, 0, 1);
    t_flush(obj_of(a), 0, 64);
    const uint32_t p6 = etr_vkn_pool_create_hook(0x10000, 0, 6), v7 = etr_vkn_pool_create_hook(0x100000, 0, 7);
    memset(((fpool *)obj_of(p6))->mem, 0x5a, 0x10000);
    freq rq = {obj_of(p6), 0, 0, 0x4000, 0, 0};
    t_mapv(obj_of(v7), 1, &rq);
    fprintf(stderr, "HONEST DONE\n");
    g_hle_lie = 1; freq rq2 = {obj_of(p6), 0x4000, 0x4000, 0x1000, 0, 0}; t_mapv(obj_of(v7), 1, &rq2);   // the HLE "forgot" the copy
    const uint32_t b = etr_vkn_pool_create_hook(0x2000, 0, 2);
    destroy(b, 1);   // storage freed without Finalize
    etr_vkn_pool_census();
}
static void run_mask(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL_TYPES", "0x3", 1); unsetenv("DM_VK_NATIVE_POOL"); fake_main(1); boot();
    const uint32_t a = etr_vkn_pool_create_hook(0x2000, 0, 2), b = etr_vkn_pool_create_hook(0x2000, 0, 1);
    CHECK(etr_vkn_pool_by_id(a)->wrapped && !etr_vkn_pool_by_id(b)->wrapped);
}
// [pool fix 25.11] f19 (DM_VK_NATIVE=2 + POOL=2: the 3D scene in squares): type 3 (0xa2, textures and render targets) had the GPU-only
// "device" use = write-combined memory (Turnip type 0 flags 0x7; here mock type 2, HV|HC|DL), the one pool memory of =2 that was not
// what the old path's zero-copy imports (host-visible + coherent + cached). The use now comes from the NVN flags, and at =2 a use whose
// memory is not that keeps the engine's memory (DM_VK_NATIVE_POOL_SHARE=1 overrides); type 3 is taken at =2 only with POOL_TYPES=0xf.
static const VkMemoryPropertyFlags k_zc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
static void run_uses(void) {   // pure: the use of every type of the game's table
    static const int want[8] = {VKN_PU_READBACK, VKN_PU_SIGNALLED, VKN_PU_STREAM, VKN_PU_STREAM, -1, VKN_PU_SIGNALLED, -1, -1};
    for (int t = 0; t < 8; t++) CHECK(etr_vkn_pool_use_of_flags(k_flags[t]) == want[t]);
    CHECK(etr_vkn_pool_use_of_flags(0x21) == VKN_PU_DEVICE);   // CPU_NO_ACCESS | GPU_CACHED: GPU-only data
}
static void run_tex(void) {   // =2 with DM_VK_NATIVE_POOL_TYPES=0xf: type 3 ours, in the memory the old zero-copy has
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL_TYPES", "0xf", 1); unsetenv("DM_VK_NATIVE_POOL"); fake_main(1); boot();
    const uint32_t a = etr_vkn_pool_create_hook(0x300000, 0x200, 3), b = etr_vkn_pool_create_hook(0x10000, 0, 2);
    vkn_pool *pa = etr_vkn_pool_by_id(a), *pb = etr_vkn_pool_by_id(b);
    CHECK(pa && !pa->wrapped && pa->use == VKN_PU_STREAM && ((fpool *)obj_of(a))->flags == 0xa2);
    CHECK(pa && pb && pa->mtype == pb->mtype);                   // the same memory as type 2
    CHECK(pa && (mk_mem_fl[pa->mtype] & k_zc) == k_zc);          // the old code: device use -> mock type 2 (no HOST_CACHED): fails here
    destroy(a, 0); destroy(b, 0); vkn_pool_collect(1);
    CHECK(mk_errors == 0);
}
static void mali_types(void) {   // a set without a cached + coherent type (Mali / PowerVR class): 0 DL, 1 HV|HC|DL (WC), 2 HV|CA (not coherent)
    mk_mem_n = 3; mk_mem_fl[0] = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    mk_mem_fl[1] = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    mk_mem_fl[2] = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    setenv("DM_GFX_SIM_GPU", "mali", 1);
}
// [pool fix 2] DM_VK_NATIVE_POOL_PLACE (default 1) on a device with VK_EXT_map_memory_placed (the mock's): a pool we take sits at the address the
// engine's allocator gave its storage; the storage free takes our mapping away and hands the address to the engine's free; =0 the old placement
int dm_vk_map_placed, dm_vk_pool_export;   // [pool fix 2] the device flags vulkan_present.cpp sets
static void run_placed(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); unsetenv("DM_VK_NATIVE_POOL_PLACE");
    dm_vk_map_placed = 1; mk_placed_ext = 1; dm_vk_pool_export = 1; unsetenv("DM_VK_NATIVE_POOL_EXPORT");   // export: default on
#ifdef MAP_32BIT
    g_low = mmap(NULL, LOW_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
#else
    g_low = mmap(NULL, LOW_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    CHECK(g_low != MAP_FAILED); if (g_low == MAP_FAILED) return;
    g_low_on = 1;
    fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 1);
    const int blk0 = g_nblk, ef0 = g_engine_frees;
    const uint32_t id = etr_vkn_pool_create_hook(0x100001, 0x1000, 2);
    fpool *o = obj_of(id); vkn_pool *vp = etr_vkn_pool_by_id(id);
    CHECK(o && vp && vp->placed == 1 && !vp->wrapped); if (!o || !vp) return;
    CHECK(o->mem == vp->cpu && o->size == 0x101000 && o->flags == 0x22);
    CHECK(vp->cpu >= g_low && vp->cpu < g_low + LOW_BYTES);   // the engine's storage address (its low arena)
    CHECK(g_nblk == blk0 + 2);                                                     // the engine allocated the storage AND the object, as 0x338cefc
    CHECK(o->mem[0] == 0 && o->mem[0x100fff] == 0);                                // our memory, not the engine's 0x5a pages
    CHECK(vp->cpu + 0x101000 == g_low + g_low_used);                                // the storage block ends where the pool does
    o->mem[1] = 3; CHECK(vkn_pool_find(o->mem + 0x1000, 16) == vp);
    VkDeviceMemory mem; uint64_t mo; uint32_t mt; CHECK(vkn_pool_borrow(o->mem + 0x2000, 64, &mem, &mo, &mt) == 1 && mo == 0x2000); vkn_pool_unborrow(mem);
    // a second one right after it
    const uint32_t id2 = etr_vkn_pool_create_hook(0x3000, 0, 2); vkn_pool *vp2 = etr_vkn_pool_by_id(id2);
    CHECK(vp2 && vp2->placed == 1 && vp2->cpu == vp->cpu + 0x101000);
    // destroy: Finalize, the object, then the storage free: our mapping goes (zero private pages back), the engine frees its own storage
    uint8_t *st = o->mem;
    destroy(id, 0);
    CHECK(g_foreign_frees == 0); CHECK(g_engine_frees == ef0 + 2);                // the object and the storage, both the engine's
    CHECK(etr_vkn_pool_by_id(id) == NULL && vkn_pool_find(st, 1) == NULL);
    CHECK(st[1] == 0); st[1] = 7; CHECK(st[1] == 7);                               // writable private pages, not ours any more
    CHECK(vp2->cpu[0] == 0);                                                       // the neighbour still ours
    destroy(id2, 0); CHECK(g_engine_frees == ef0 + 4);
    vkn_pool_collect(1);
    CHECK(st[1] == 7);                                                             // freeing our memory did not touch the engine's pages
    etr_vkn_pool_census();
    CHECK(mk_errors == 0);
}
// [2.11] the second-buffer self-test and the memory-kind ladder at install (DM_VK_NATIVE_POOL_SELFTEST default 3; mk_alias_stale = the KB ADR-09
// model): squares = stale through a second buffer on the driver's own memory only (export default: clean, no switch); exp_bad = stale on
// exportable cached memory only (the default drops type 1, the ladder takes the driver's own memory: no type dropped; red lines); explicit = DM_VK_NATIVE_POOL_EXPORT=0 set
// and squares: the kind is kept (an A/B), every host-visible type dropped, pools off.
static void run_squares(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); unsetenv("DM_VK_NATIVE_POOL_EXPORT"); unsetenv("DM_VK_NATIVE_POOL_SELFTEST");
    dm_vk_pool_export = 1; mk_alias_stale = 2;
    fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 1); CHECK(vkn_pool_export_on() == 1 && vkn_pool_failed_types() == 0); CHECK(mk_cs_runs >= 4);
    CHECK(mk_errors == 0);
}
static void run_exp_bad(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); unsetenv("DM_VK_NATIVE_POOL_EXPORT"); unsetenv("DM_VK_NATIVE_POOL_SELFTEST");
    dm_vk_pool_export = 1; mk_alias_stale = 4;
    fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 1); CHECK(vkn_pool_export_on() == 0 && vkn_pool_failed_types() == 0);
    const uint32_t id = etr_vkn_pool_create_hook(0x2000, 0, 2); CHECK(etr_vkn_pool_by_id(id) != NULL); destroy(id, 0);
    CHECK(mk_errors == 0);
}
static void run_explicit(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); setenv("DM_VK_NATIVE_POOL_EXPORT", "0", 1); unsetenv("DM_VK_NATIVE_POOL_SELFTEST");
    dm_vk_pool_export = 1; mk_alias_stale = 2;
    fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 0); CHECK(vkn_pool_export_on() == 0 && vkn_pool_failed_types() == 0x6);
    mk_errors = 0;   // (the device-local type cannot be mapped: the mock's own complaint about the self-test's probe)
}
static void run_placed_off(void) {   // DM_VK_NATIVE_POOL_PLACE=0: the old placement (our memory anywhere, the engine allocates only the object)
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); setenv("DM_VK_NATIVE_POOL_PLACE", "0", 1); setenv("DM_VK_NATIVE_POOL_EXPORT", "0", 1);
    dm_vk_map_placed = 1; mk_placed_ext = 1; dm_vk_pool_export = 1;
    fake_main(1); boot();
    const int blk0 = g_nblk;
    const uint32_t id = etr_vkn_pool_create_hook(0x2000, 0, 2); vkn_pool *vp = etr_vkn_pool_by_id(id);
    CHECK(vp && vp->placed == 0 && !vp->wrapped); CHECK(g_nblk == blk0 + 1);
    destroy(id, 0); CHECK(g_foreign_frees == 0);
    CHECK(mk_errors == 0);
}
// [pool fix 2, bisect] DM_VK_NATIVE_POOL_LEND=0: our pool made, nothing lent (borrow 0); DM_VK_NATIVE_POOL_HOOKONLY=1: our path on the engine's storage
static void run_nolend(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); unsetenv("DM_VK_NATIVE_POOL_PLACE"); setenv("DM_VK_NATIVE_POOL_LEND", "0", 1);
    dm_vk_map_placed = 0; mk_placed_ext = 0;
    fake_main(1); boot();
    const uint32_t id = etr_vkn_pool_create_hook(0x2000, 0, 2); vkn_pool *vp = etr_vkn_pool_by_id(id);
    CHECK(vp && !vp->wrapped); if (!vp) return;
    VkDeviceMemory mem; uint64_t mo; uint32_t mt; CHECK(vkn_pool_borrow(vp->cpu, 16, &mem, &mo, &mt) == 0);
    destroy(id, 0); CHECK(g_foreign_frees == 0); vkn_pool_collect(1);
    CHECK(mk_errors == 0);
}
static void run_hookonly(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); unsetenv("DM_VK_NATIVE_POOL_LEND"); setenv("DM_VK_NATIVE_POOL_HOOKONLY", "1", 1);
    dm_vk_map_placed = 0; mk_placed_ext = 0;
    fake_main(1); boot();
    const uint64_t mem0 = mk_live(MK_MEMORY); const int blk0 = g_nblk, ef0 = g_engine_frees;
    const int32_t head0 = AT(int32_t, G_FREE_HEAD);
    const uint32_t id = etr_vkn_pool_create_hook(0x3001, 0x1000, 2);
    CHECK(id == (uint32_t)head0); CHECK(*(uint16_t *)(g_ents + (uint64_t)id * 16) == 0);
    fpool *o = obj_of(id);
    CHECK(o && o->size == 0x4000 && o->flags == 0x22); CHECK(etr_vkn_pool_by_id(id) == NULL); CHECK(g_nblk == blk0 + 2); CHECK(mk_live(MK_MEMORY) == mem0);
    if (o) { o->mem[0] = 1; CHECK(vkn_pool_find(o->mem, 1) == NULL); }
    destroy(id, 0);
    CHECK(g_foreign_frees == 0); CHECK(g_engine_frees == ef0 + 2); CHECK(AT(int32_t, G_FREE_HEAD) == (int32_t)id);
    etr_vkn_pool_census();
    CHECK(mk_errors == 0);
}
static void run_wc(void) {   // =2 on such a set: nothing shared, nothing patched, the wrappers still in
    mali_types(); setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); unsetenv("DM_VK_NATIVE_POOL_SHARE");
    fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 1);
    CHECK(!memcmp(B + A_CREATE, k_create_orig, 16) && !memcmp(B + A_FREE1, k_free1_orig, 28) && !memcmp(B + A_FREE2, k_free2_orig, 32));
    CHECK(i_init != (void *)hle_init && i_mapv != (void *)hle_mapv);   // records and the page map still follow the engine's pools
    const uint32_t a = fake_orig(0x2000, 0, 2);                         // the engine's own creator (nothing patched)
    CHECK(etr_vkn_pool_by_id(a) == NULL && etr_vkn_pool_of(obj_of(a)) && etr_vkn_pool_of(obj_of(a))->wrapped);
    etr_vkn_pool_census();
    CHECK(mk_errors == 0);
}
static void run_wc_share(void) {   // the same with DM_VK_NATIVE_POOL_SHARE=1: shared anyway (the 1.3 behaviour, A/B)
    mali_types(); setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_TYPES"); setenv("DM_VK_NATIVE_POOL_SHARE", "1", 1);
    fake_main(1); boot();
    CHECK(!memcmp(B + A_CREATE, (const uint32_t[]){0x58000050, 0xd61f0200}, 8));
    const uint32_t a = etr_vkn_pool_create_hook(0x2000, 0, 2), b = etr_vkn_pool_create_hook(0x2000, 0, 0);
    CHECK(etr_vkn_pool_by_id(a) && !etr_vkn_pool_by_id(a)->wrapped && etr_vkn_pool_by_id(b) && !etr_vkn_pool_by_id(b)->wrapped);
    CHECK(etr_vkn_pool_by_id(a) && (mk_mem_fl[etr_vkn_pool_by_id(a)->mtype] & k_zc) != k_zc);
    destroy(a, 0); destroy(b, 0);
    CHECK(mk_errors == 0);
}
// ---- [2.13] engine memory for our draws: virtual ranges through the page map, physical pools on a dma-buf imported (С4/1: 2.88 M draws
// dropped for "index buffer in no pool", every CopyBufferToBuffer dropped) ----
static int g_dmabuf_on = 1, g_dmabuf_calls;
int nvn_phys_pool_dmabuf(const void *pool, const void *mem, uint64_t size) {   // hle_nvn.c: the HLE's AHardwareBuffer chunk of a physical pool
    (void)pool; (void)mem; (void)size; g_dmabuf_calls++;
    return g_dmabuf_on ? open("/dev/null", O_RDONLY) : -1;   // (the mock imports any fd)
}
static void run_virt(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); setenv("DM_VK_NATIVE_POOL_VIRT", "1", 1); dm_vk_pool_export = 1;
    fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 1);
    // two physical pools on a dma-buf (imported), one on a memfd (wrapped), a virtual pool over them, a type-4 engine pool
    const uint32_t p1 = etr_vkn_pool_create_hook(0x40000, 0, 6), p2 = etr_vkn_pool_create_hook(0x40000, 0, 6);
    g_dmabuf_on = 0; const uint32_t p3 = etr_vkn_pool_create_hook(0x40000, 0, 6); g_dmabuf_on = 1;
    const uint32_t t4 = etr_vkn_pool_create_hook(0x5000, 0, 4), t7 = etr_vkn_pool_create_hook(0x400000, 0x10000, 7);
    vkn_pool *i1 = etr_vkn_pool_by_id(p1), *i2 = etr_vkn_pool_by_id(p2), *w3 = etr_vkn_pool_by_id(p3);
    CHECK(i1 && !i1->wrapped && i1->imported && i1->buf); CHECK(i2 && i2->imported); CHECK(w3 && w3->wrapped && !w3->buf);
    CHECK(g_dmabuf_calls == 3);
    fpool *vo = obj_of(t7); CHECK(vo && vo->vhost);
    freq rq[3] = {{obj_of(p1), 0x10000, 0, 0x8000, 0, 0}, {obj_of(p2), 0, 0x8000, 0x8000, 0, 0}, {obj_of(p3), 0, 0x20000, 0x4000, 0, 0}};
    CHECK(t_mapv(vo, 3, rq) == 1);
    VkBuffer b = VK_NULL_HANDLE; uint64_t off = 0, len = 0;
    // inside the first physical piece: its buffer at its offset
    CHECK(etr_vkn_pool_resolve_any(vo->vhost + 0x1000, 0x100, &b, &off) == ETR_RES_VIRT && b == i1->buf && off == i1->buf_off + 0x11000);
    // over two pieces: not one buffer; piece by piece it is
    CHECK(etr_vkn_pool_resolve_any(vo->vhost + 0x7f00, 0x200, &b, &off) == ETR_RES_VSPLIT);
    CHECK(etr_vkn_pool_piece(vo->vhost + 0x7f00, 0x200, &b, &off, &len) == ETR_RES_VIRT && b == i1->buf && len == 0x100);
    CHECK(etr_vkn_pool_piece(vo->vhost + 0x8000, 0x100, &b, &off, &len) == ETR_RES_VIRT && b == i2->buf && off == i2->buf_off && len == 0x100);
    // an unmapped page, a page of the memfd pool, an engine-own pool, nowhere
    CHECK(etr_vkn_pool_resolve_any(vo->vhost + 0x100000, 16, &b, &off) == ETR_RES_VUNMAPPED);
    CHECK(etr_vkn_pool_resolve_any(vo->vhost + 0x20000, 16, &b, &off) == ETR_RES_VPHYS);
    fpool *o4 = obj_of(t4); CHECK(etr_vkn_pool_resolve_any(o4->mem + 16, 16, &b, &off) == ETR_RES_WRAPPED);
    uint8_t stray[64]; CHECK(etr_vkn_pool_resolve_any(stray, 16, &b, &off) == ETR_RES_NONE);
    // the physical pool's own address resolves too (its buffer); the CPU may read every one of these
    fpool *o1 = obj_of(p1); CHECK(etr_vkn_pool_resolve_any(o1->mem + 0x100, 64, &b, &off) == ETR_RES_OURS && b == i1->buf);
    CHECK(etr_vkn_pool_known(vo->vhost + 0x100000, 16) && etr_vkn_pool_known(o4->mem, 16) && !etr_vkn_pool_known(stray, 16));
    char d[200]; etr_vkn_pool_describe(vo->vhost + 0x20000, d, sizeof d); CHECK(strstr(d, "virtual pool") && strstr(d, "no buffer"));
    // the virtual pool goes: its range resolves no more (the page map itself after a grace)
    uint8_t *const vh = vo->vhost;
    destroy(t7, 0);
    CHECK(etr_vkn_pool_resolve_any(vh + 0x1000, 16, &b, &off) == ETR_RES_NONE);
    etr_vkn_pool_census();
    destroy(p1, 0); destroy(p2, 0); destroy(p3, 0); destroy(t4, 0);
    vkn_pool_collect(1);
    CHECK(vkn_pool_count() == 0);
    CHECK(mk_errors == 0);
}
static void run_virt_default2(void) {   // =2 without the switch: no virtual ranges, no imports (the old path draws there)
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); unsetenv("DM_VK_NATIVE_POOL_VIRT"); dm_vk_pool_export = 1;
    fake_main(1); boot();
    const uint32_t p1 = etr_vkn_pool_create_hook(0x40000, 0, 6), t7 = etr_vkn_pool_create_hook(0x400000, 0x10000, 7);
    CHECK(etr_vkn_pool_by_id(p1) && etr_vkn_pool_by_id(p1)->wrapped && g_dmabuf_calls == 0);
    fpool *vo = obj_of(t7); freq rq = {obj_of(p1), 0, 0, 0x8000, 0, 0}; CHECK(t_mapv(vo, 1, &rq) == 1);
    VkBuffer b; uint64_t off; CHECK(etr_vkn_pool_resolve_any(vo->vhost, 16, &b, &off) == ETR_RES_NONE);
    CHECK(mk_errors == 0);
}
static void run_off(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); fake_main(1); boot();
    CHECK(etr_vkn_pool_level() == 0); CHECK(!memcmp(B + A_CREATE, k_create_orig, 16) && !memcmp(B + A_FREE1, k_free1_orig, 28));
    CHECK(i_init == (void *)hle_init && i_fini == (void *)hle_fini && i_mapv == (void *)hle_mapv);
}
static void run_junk(void) { setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "yes", 1); fake_main(1); boot(); CHECK(etr_vkn_pool_level() == 0); CHECK(!memcmp(B + A_CREATE, k_create_orig, 16)); }
static void run_build(void) {
    setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_POOL"); fake_main(0); boot();
    CHECK(etr_vkn_pool_level() == 0); CHECK(!memcmp(B + A_CREATE, k_create_orig, 16) && !memcmp(B + A_FREE1, k_free1_orig, 28)); CHECK(i_init == (void *)hle_init);
}

static int child(void (*fn)(void), char *buf, size_t n) {
    int p[2]; if (pipe(p)) return -1;
    const pid_t pid = fork();
    if (!pid) { dup2(p[1], 2); close(p[0]); g_fails = 0; const int c0 = g_checks; fn(); fprintf(stderr, "\nCHECKS %d\n", g_checks - c0); fflush(stderr); fflush(stdout); _exit(g_fails); }
    close(p[1]); size_t got = 0; ssize_t k;
    while (got + 1 < n && (k = read(p[0], buf + got, n - 1 - got)) > 0) got += (size_t)k;
    buf[got] = 0; close(p[0]);
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
static int run(void (*fn)(void), const char *name, char *buf, size_t n) {   // a run's output is shown when it failed
    const int r = child(fn, buf, n);
    const char *c = strstr(buf, "\nCHECKS "); if (c) g_checks += atoi(c + 8);   // the run's own checks
    if (r) printf("---- %s exited %d; its log:\n%s\n----\n", name, r, buf);
    return r;
}
static int count(const char *s, const char *what) { int c = 0; for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) c++; return c; }
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 20];
    CHECK(run(run_virt, "run_virt", out, sizeof out) == 0);   // [2.13]
    CHECK(strstr(out, "physical pools imported 2 live 2") != NULL); CHECK(strstr(out, "its dma-buf imported, our buffer over the same pages") != NULL);
    CHECK(strstr(out, "unmapped virtual page 1, over two physical pieces 1, physical pool without a buffer 1") != NULL);
    CHECK(run(run_virt_default2, "run_virt_default2", out, sizeof out) == 0);
    CHECK(run(run_on, "run_on", out, sizeof out) == 0);
    CHECK(strstr(out, "[vkn] pools: DM_VK_NATIVE_POOL=1: types 0x7 in Vulkan memory") != NULL);
    CHECK(strstr(out, "2 (0x22) stream, 3 (0xa2 compressible) stream; taken 0x7 of mask 0x7; type 3 (textures, render targets) keeps the engine's memory") != NULL);
    CHECK(strstr(out, "keep the engine's memory at DM_VK_NATIVE=2: our memory type") == NULL);   // every use cached + coherent here
    CHECK(strstr(out, "pool memory for stream pools: type 1 flags 0xe (cached, coherent)") != NULL);
    CHECK(strstr(out, "[vkn] pool #0 type 2 (stream) 1.00 MB") != NULL);
    CHECK(strstr(out, "MISMATCH") == NULL);
    CHECK(count(out, "refused by our page map") == 1);
    CHECK(count(out, "allocation failed") == 1);   // the refused one, red, then the original
    CHECK(strstr(out, "[vkn] pools: ours 0 live") != NULL);
    CHECK(run(run_verify, "run_verify", out, sizeof out) == 0);
    const char *h = strstr(out, "HONEST DONE");
    CHECK(h != NULL); if (h) { char save = *h; *(char *)h = 0; CHECK(strstr(out, "MISMATCH") == NULL); *(char *)h = save; }
    CHECK(h && strstr(h, RED "[vkn] pool verify MISMATCH: virtual pool") != NULL);
    CHECK(h && strstr(h, "freed before nvnMemoryPoolFinalize") != NULL);
    CHECK(strstr(out, "verify 6 checks, 2 mismatches") != NULL || (strstr(out, "2 mismatches") != NULL));
    CHECK(strstr(out, "flushes 0 of 1 signals") != NULL);
    CHECK(run(run_mask, "run_mask", out, sizeof out) == 0); CHECK(strstr(out, "types 0x3 in Vulkan memory") != NULL);
    CHECK(run(run_uses, "run_uses", out, sizeof out) == 0);
    CHECK(run(run_tex, "run_tex", out, sizeof out) == 0); CHECK(strstr(out, "types 0xf in Vulkan memory") != NULL);
    CHECK(strstr(out, "type 3 (stream) 3.00 MB") != NULL);
    CHECK(run(run_wc, "run_wc", out, sizeof out) == 0);
    CHECK(count(out, "keep the engine's memory at DM_VK_NATIVE=2: our memory type") == 3);   // readback, signalled, stream
    CHECK(strstr(out, "no pool type taken: the creator and the storage frees stay unpatched") != NULL);
    CHECK(strstr(out, "types taken 0") != NULL);
    CHECK(run(run_wc_share, "run_wc_share", out, sizeof out) == 0);
    CHECK(count(out, "DM_VK_NATIVE_POOL_SHARE=1") >= 3 && strstr(out, "types 0x7 in Vulkan memory") != NULL);
    CHECK(run(run_placed, "run_placed", out, sizeof out) == 0);   // [pool fix 2]
    CHECK(strstr(out, "DM_VK_NATIVE_POOL_PLACE=1: pools we take go at the address the engine's allocator gives them") != NULL);
    CHECK(strstr(out, "placed mappings on") != NULL); CHECK(strstr(out, "at the engine's address") != NULL);
    CHECK(strstr(out, "at the engine's address 2 (live 0, given back 2, refused 0, room != size 0)") != NULL);
    CHECK(strstr(out, "DM_VK_NATIVE_POOL_EXPORT=1: pool memory allocated exportable as a dma-buf") != NULL);
    CHECK(run(run_placed_off, "run_placed_off", out, sizeof out) == 0); CHECK(strstr(out, "DM_VK_NATIVE_POOL_EXPORT=0: off: the driver's own memory") != NULL); CHECK(strstr(out, "DM_VK_NATIVE_POOL_PLACE=0: off: our memory mapped anywhere") != NULL);
    CHECK(strstr(out, "MISMATCH") == NULL);
    CHECK(run(run_squares, "run_squares", out, sizeof out) == 0);   // [2.11]
    CHECK(strstr(out, "[vkn] pools: self-test (DM_VK_NATIVE_POOL_SELFTEST=3: CPU writes, the GPU reads through a second VkBuffer over the same memory, KB ADR-09): family adreno, memory exportable (dma-buf); types dropped 0") != NULL);
    CHECK(strstr(out, RED "[vkn] pools: self-test") == NULL && strstr(out, "the init runs again") == NULL);
    CHECK(run(run_exp_bad, "run_exp_bad", out, sizeof out) == 0);
    CHECK(strstr(out, RED "[vkn] pools: the self-test dropped types 0x2 with exportable memory: the init runs again with the driver's own memory") != NULL && strstr(out, "dropped types 0x2 with exportable memory") != NULL);
    CHECK(strstr(out, "memory the driver's own - chosen: better than the default kind; types dropped 0") != NULL);
    CHECK(run(run_explicit, "run_explicit", out, sizeof out) == 0);
    CHECK(strstr(out, "(DM_VK_NATIVE_POOL_EXPORT set: kind kept); types dropped 0x6") != NULL && strstr(out, "no usable memory type: pools off") != NULL);
    CHECK(run(run_nolend, "run_nolend", out, sizeof out) == 0); CHECK(strstr(out, "BISECT DM_VK_NATIVE_POOL_LEND=0") != NULL);
    CHECK(run(run_hookonly, "run_hookonly", out, sizeof out) == 0); CHECK(strstr(out, "DM_VK_NATIVE_POOL_HOOKONLY=1: our creator path on the engine's storage") != NULL);
    CHECK(strstr(out, "bisect: hook-only 1, not lent 0") != NULL);
    CHECK(run(run_off, "run_off", out, sizeof out) == 0); CHECK(strstr(out, "DM_VK_NATIVE_POOL=0: route B pools off") != NULL);
    CHECK(run(run_junk, "run_junk", out, sizeof out) == 0); CHECK(strstr(out, RED "[vkn] DM_VK_NATIVE_POOL=yes") != NULL);
    CHECK(run(run_build, "run_build", out, sizeof out) == 0); CHECK(strstr(out, "not the expected build, nothing patched") != NULL);
    if (g_fails) { printf("etr_vkn_pool_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_pool_test: %d checks passed\n", g_checks);
    return 0;
}
