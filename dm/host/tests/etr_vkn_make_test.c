// [ETERNAL route B] Host test of dm/host/hle_etr_vkn_make.c (package 3.1, resource creation without the old HLE), x86 Linux (WSL gcc).
// The reference is the REAL HLE: gfx/nvn/hle_nvn.c is linked in (its functions found by name in its swnvn section); the translator and
// page watching it calls are stubs here that count (they must stay at 0 for our functions). For every creation entry our function and the
// HLE's run on two copies of the same guest object (both pre-filled with the same garbage) with the same arguments, and the objects must be
// equal BYTE FOR BYTE (the serial of textures / programs: both fresh and different, then equalised) and the return values the same:
//   install   DM_VK_NATIVE_CREATE unset: 69 natives registered, each one of the 180 used entries (hle_etr_vkn_entries.h); =0: none;
//             DM_VK_NATIVE_CREATE_MASK groups; the sparse flag of hle_nvn.c set;
//   builders  texture / view / sampler / memory pool / buffer / event builders, every setter, from garbage and from defaults, the getters
//             (storage size / alignment / class / ZCull) over 9 texture shapes (2D mips, 3D, cube array, array, ASTC, BC, linear, depth, MSAA);
//   objects   TextureInitialize in a normal pool / a virtual pool (in and beyond its host range) / no pool, re-initialised, Finalize; the
//             texture getters; views; WriteTexels (block-linear and linear, two layers) into two storages; texture / sampler pools and their
//             registration; samplers; programs (SetShaders 2 / 6 / 7 stages); pools: normal, physical (memfd), virtual (host range); buffers
//             (in a pool, outside it, in a virtual pool beyond its range); events (with / without storage); handles; fast clear;
//   translator  the stubs' counts: the HLE calls mtl_* / xbg_zc_* / nvn_dirty_* for the same calls, ours 0; the virtual pool with the sparse
//             flag set: no mtl_pool_add / xbg_zcv_vpool_map from the HLE's host-memory code either;
//   census    the "created N of N" line with a fake thunk table (all = ours; then a call around us -> red).
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../hle_etr_vkn_make.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#include "etr_vkn_make_stubs.inc"   // the stubs of what hle_nvn.c calls outside itself (g_tr: the translator's / page watching's counts)

// ---------------------------------------------------------------- route B's side: the natives registered, the entry table
typedef struct { const char *name; void *fn; } natv;
static natv g_nat[256]; static int g_nnat;
int etr_vkn_native(const char *name, void *fn) { if (g_nnat < 256) g_nat[g_nnat++] = (natv){name, fn}; return 0; }
static int g_hle_index_on;
int etr_vkn_entry_hle(const char *name);
int etr_vkn_entry_hle(const char *name) {   // the census asks: the HLE index of an entry (its thunk count)
    if (!g_hle_index_on) return -1;
    extern const char *nvn_names[];
    for (int i = 0; i < 523; i++) if (nvn_names[i] && !strcmp(nvn_names[i], name)) return i;
    return -1;
}
static void *ours(const char *name) { for (int i = 0; i < g_nnat; i++) if (!strcmp(g_nat[i].name, name)) return g_nat[i].fn; return NULL; }
typedef struct { const char *name; void *fn; } nvn_impl;
extern const nvn_impl __start_swnvn[], __stop_swnvn[];
static void *hle(const char *name) { for (const nvn_impl *p = __start_swnvn; p < __stop_swnvn; p++) if (!strcmp(p->name, name)) return p->fn; return NULL; }
static const char *const k_used[] = {
#define ETR_VKN_ENTRY(n, slot, s, p, w, r, x, g) #n,
#include "../hle_etr_vkn_entries.h"
#undef ETR_VKN_ENTRY
};
static int used(const char *n) { for (unsigned i = 0; i < sizeof k_used / sizeof *k_used; i++) if (!strcmp(k_used[i], n)) return 1; return 0; }

// ---------------------------------------------------------------- helpers: two copies of a guest object
enum { OBJ = 0x200 };
typedef struct { _Alignas(16) uint8_t a[OBJ], b[OBJ]; } pair;
static void fill(pair *p, uint8_t v) { memset(p->a, v, OBJ); memset(p->b, v, OBJ); }
static int same(const pair *p) { return !memcmp(p->a, p->b, OBJ); }
#define BOTH(T, name, P, ...) do { ((T)hle(name))(P.a, ##__VA_ARGS__); ((T)ours(name))(P.b, ##__VA_ARGS__); } while (0)
static int g_diff_named;
static void diffname(const char *what, const pair *p) {
    if (same(p) || g_diff_named++ > 12) return;
    for (int i = 0; i < OBJ; i++) if (p->a[i] != p->b[i]) { printf("  %s: first difference at byte %#x (HLE %02x, ours %02x)\n", what, i, p->a[i], p->b[i]); break; }
}

typedef void (*fv_p)(void *); typedef void (*fv_pp)(void *, void *); typedef void (*fv_pi)(void *, int); typedef void (*fv_pii)(void *, int, int);
typedef void (*fv_piii)(void *, int, int, int); typedef void (*fv_piiii)(void *, int, int, int, int); typedef void (*fv_ppl)(void *, void *, ptrdiff_t);
typedef void (*fv_pl)(void *, ptrdiff_t); typedef void (*fv_pff)(void *, float, float); typedef void (*fv_pf)(void *, float); typedef void (*fv_pcf)(void *, const float *);
typedef void (*fv_ppz)(void *, void *, size_t); typedef void (*fv_pplz)(void *, void *, ptrdiff_t, size_t); typedef void (*fv_ppi64)(void *, const void *, int64_t);
typedef size_t (*fz_p)(const void *); typedef int (*fi_p)(const void *); typedef uint8_t (*fb_pp)(void *, const void *); typedef uint8_t (*fb_ppli)(void *, const void *, ptrdiff_t, int);
typedef ptrdiff_t (*fl_pp)(const void *, const void *); typedef void *(*fp_p)(const void *); typedef uint64_t (*fu_p)(const void *);
typedef void (*fv_cpipp)(const void *, int, const void *, const void *); typedef void (*fv_cpip)(const void *, int, const void *);
typedef uint64_t (*fu_pii)(const void *, int, int); typedef uint8_t (*fb_pcfi)(void *, const float *, int); typedef uint8_t (*fb_pip)(void *, int, const NVNshaderData *);
typedef void (*fv_ppcp)(const void *, const void *, const NVNcopyRegion *, const void *); typedef void (*fv_ppc)(const void *, const void *, const NVNcopyRegion *);
typedef void (*fv_cpli)(const void *, ptrdiff_t, size_t);

// a texture builder with a shape, through one implementation (k 0 HLE, 1 ours)
typedef struct { int target, w, h, d, levels, format, flags, stride, samples, swz, stencil; } shape;
static void build(void *b, const shape *s, void *pool, ptrdiff_t off, int k) {
    void *(*F)(const char *) = k ? ours : hle;
    ((fv_pp)F("nvnTextureBuilderSetDevice"))(b, (void *)0x1234);
    ((fv_p)F("nvnTextureBuilderSetDefaults"))(b);
    ((fv_pi)F("nvnTextureBuilderSetFlags"))(b, s->flags);
    ((fv_pi)F("nvnTextureBuilderSetTarget"))(b, s->target);
    if (s->target == 2 || s->d > 1) ((fv_piii)F("nvnTextureBuilderSetSize3D"))(b, s->w, s->h, s->d); else ((fv_pii)F("nvnTextureBuilderSetSize2D"))(b, s->w, s->h);
    ((fv_pi)F("nvnTextureBuilderSetLevels"))(b, s->levels);
    ((fv_pi)F("nvnTextureBuilderSetFormat"))(b, s->format);
    if (s->swz) ((fv_piiii)F("nvnTextureBuilderSetSwizzle"))(b, 5, 4, 3, 2);
    if (s->stencil) ((fv_pi)F("nvnTextureBuilderSetDepthStencilMode"))(b, 1);
    if (s->stride) ((fv_pl)F("nvnTextureBuilderSetStride"))(b, s->stride);
    ((fv_ppl)F("nvnTextureBuilderSetStorage"))(b, pool, off);
}
static const shape k_shapes[] = {
    {1, 256, 128, 1, 9, 0x25, 0, 0, 0, 0, 0},            // 2D RGBA8 with mips
    {2, 64, 64, 32, 7, 0x25, 0, 0, 0, 0, 0},             // 3D
    {9, 128, 128, 12, 8, 0x29, 0, 0, 0, 1, 0},           // cube map array (2 cubes), RGBA16F, swizzled
    {4, 512, 512, 6, 10, 0x79, 0, 0, 0, 0, 0},           // 2D array ASTC 4x4
    {1, 1024, 1024, 1, 11, 0x44, 0, 0, 0, 0, 0},         // BC3
    {1, 1280, 720, 1, 1, 0x1, 0x10, 1280, 0, 0, 0},      // linear R8 (Bink plane)
    {1, 1280, 720, 1, 1, 0x34, 0x4, 0, 0, 0, 1},         // depth-stencil, sampled as stencil, compressible
    {7, 1280, 720, 1, 1, 0x25, 0x4, 0, 4, 0, 0},         // MSAA 4 (target 2D multisample)
    {1, 20, 20, 1, 1, 0x7b, 0, 0, 0, 0, 0},              // small ASTC 20x20 (block 5x5?)
};
enum { NSH = sizeof k_shapes / sizeof *k_shapes };

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    extern int dm_nvn_sparse_notr;
    // ---- the switches (a run of its own each: the install reads them once): "off" = DM_VK_NATIVE_CREATE=0, "mask" = textures + pools only
    if (argc > 1 && !strcmp(argv[1], "off")) {
        setenv("DM_VK_NATIVE_CREATE", "0", 1);
        CHECK(etr_vkn_make_install() == 0 && g_nnat == 0 && etr_vkn_make_mask() == 0 && dm_nvn_sparse_notr == 0);
        etr_vkn_make_census();   // (nothing: no line)
        printf("etr_vkn_make_test off: %d checks, %d failed\n", g_checks, g_fails); return g_fails != 0;
    }
    if (argc > 1 && !strcmp(argv[1], "mask")) {
        setenv("DM_VK_NATIVE_CREATE_MASK", "0x12", 1);   // textures + pools, no sparse bit: the HLE's sparse code keeps the translator's part
        CHECK(etr_vkn_make_install() == (ETR_MK_TEX | ETR_MK_POOL) && g_nnat == 12 + 7 && dm_nvn_sparse_notr == 0);
        CHECK(ours("nvnTextureInitialize") && ours("nvnMemoryPoolInitialize") && !ours("nvnSamplerInitialize") && !ours("nvnTextureBuilderSetDefaults"));
        setenv("DM_VK_NATIVE_CREATE_MASK", "0x40", 1);   // (read once: no effect now)
        CHECK(etr_vkn_make_install() == (ETR_MK_TEX | ETR_MK_POOL));
        printf("etr_vkn_make_test mask: %d checks, %d failed\n", g_checks, g_fails); return g_fails != 0;
    }
    // ---- install
    unsetenv("DM_VK_NATIVE_CREATE"); unsetenv("DM_VK_NATIVE_CREATE_MASK");
    CHECK(etr_vkn_make_mask() == 0);
    const int mask = etr_vkn_make_install();
    CHECK(mask == ETR_MK_ALL); CHECK(etr_vkn_make_mask() == ETR_MK_ALL);
    CHECK(g_nnat == 69);
    int all_used = 1, all_hle = 1; for (int i = 0; i < g_nnat; i++) { if (!used(g_nat[i].name)) { all_used = 0; printf("  not a used entry: %s\n", g_nat[i].name); } if (!hle(g_nat[i].name) && strcmp(g_nat[i].name, "nvnTextureFlushTexels")) { all_hle = 0; printf("  no HLE function: %s\n", g_nat[i].name); } }
    CHECK(all_used); CHECK(all_hle);
    CHECK(!hle("nvnTextureFlushTexels"));   // (the HLE has none: ours is the only implementation)
    CHECK(dm_nvn_sparse_notr == 1);
    CHECK(etr_vkn_make_install() == ETR_MK_ALL && g_nnat == 69);   // once
    printf("install: %d natives, all of them used entries; sparse flag %d\n", g_nnat, dm_nvn_sparse_notr);

    // ---- storage: a normal pool, a physical pool (memfd), a virtual pool (host range)
    const size_t PS = 64u << 20;
    uint8_t *store = mmap(NULL, PS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *store2 = mmap(NULL, PS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *phys_a = mmap(NULL, 1u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *phys_b = mmap(NULL, 1u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(store != MAP_FAILED && store2 != MAP_FAILED && phys_a != MAP_FAILED && phys_b != MAP_FAILED);
    memset(phys_a, 0x5a, 4096); memset(phys_b, 0x5a, 4096);

    // ---- memory pool builders + pools
    int t0 = tr_sum();
    pair pb, pool; fill(&pb, 0xa5); fill(&pool, 0xa5);
    BOTH(fv_pp, "nvnMemoryPoolBuilderSetDevice", pb, (void *)0x1234); BOTH(fv_p, "nvnMemoryPoolBuilderSetDefaults", pb);
    BOTH(fv_pp, "nvnMemoryPoolBuilderSetDevice", pb, (void *)0x1234); BOTH(fv_pi, "nvnMemoryPoolBuilderSetFlags", pb, 0x22); BOTH(fv_ppz, "nvnMemoryPoolBuilderSetStorage", pb, store, PS);
    CHECK(same(&pb)); diffname("pool builder", &pb);
    { uint8_t ra = ((fb_pp)hle("nvnMemoryPoolInitialize"))(pool.a, pb.a); const int tr_hle = tr_sum() - t0;
      const int t1 = tr_sum(); uint8_t rb = ((fb_pp)ours("nvnMemoryPoolInitialize"))(pool.b, pb.b);
      CHECK(ra == 1 && rb == 1); CHECK(same(&pool)); diffname("pool", &pool); CHECK(tr_hle == 3); CHECK(tr_sum() == t1);   // HLE: zc map, pool list, dirty; ours: none
      printf("pools: normal pool equal; the HLE called the translator / page watching %d times (xbg_zc_pool_map %d, mtl_pool_add %d, nvn_dirty_add_range %d), ours 0\n", tr_hle, g_tr[T_ZC_MAP], g_tr[T_POOL_ADD], g_tr[T_DIRTY_ADD]); }
    { const char *g[] = {"nvnMemoryPoolMap", "nvnMemoryPoolGetBufferAddress", "nvnMemoryPoolGetSize", "nvnMemoryPoolGetFlags"};
      for (int i = 0; i < 4; i++) { const uint64_t a = ((fu_p)hle(g[i]))(pool.a), b = ((fu_p)ours(g[i]))(pool.b), c = ((fu_p)ours(g[i]))(pool.a); CHECK(a == b && a == c); }
      CHECK(((fu_p)ours("nvnMemoryPoolGetBufferAddress"))(pool.b) == (uint64_t)(uintptr_t)store); CHECK(((fu_p)ours("nvnMemoryPoolGetFlags"))(pool.b) == 0x22);
      const int t1 = tr_sum(); ((fv_cpli)ours("nvnMemoryPoolFlushMappedRange"))(pool.b, 64, 128); CHECK(tr_sum() == t1); }
    // a pool without storage (not virtual): both red, both 1
    { pair p0, b0; fill(&p0, 0x11); fill(&b0, 0x22);
      BOTH(fv_p, "nvnMemoryPoolBuilderSetDefaults", b0); BOTH(fv_pi, "nvnMemoryPoolBuilderSetFlags", b0, 0x12);
      const uint8_t ra = ((fb_pp)hle("nvnMemoryPoolInitialize"))(p0.a, b0.a), rb = ((fb_pp)ours("nvnMemoryPoolInitialize"))(p0.b, b0.b);
      CHECK(ra == rb); CHECK(same(&p0)); }
    // physical pool: the HLE's memfd sharing for both (our function through the door)
    pair ph; fill(&ph, 0x33);
    { pair b1; fill(&b1, 0); BOTH(fv_p, "nvnMemoryPoolBuilderSetDefaults", b1); BOTH(fv_pi, "nvnMemoryPoolBuilderSetFlags", b1, 0x10c);
      ((fv_ppz)hle("nvnMemoryPoolBuilderSetStorage"))(b1.a, phys_a, 1u << 20); ((fv_ppz)ours("nvnMemoryPoolBuilderSetStorage"))(b1.b, phys_b, 1u << 20);
      const int t1 = tr_sum(); const uint8_t ra = ((fb_pp)hle("nvnMemoryPoolInitialize"))(ph.a, b1.a); const int trh = tr_sum() - t1;
      const int t2 = tr_sum(); const uint8_t rb = ((fb_pp)ours("nvnMemoryPoolInitialize"))(ph.b, b1.b); const int tro = tr_sum() - t2;
      CHECK(ra == 1 && rb == 1); CHECK(trh == 2 && tro == 0);   // HLE: mtl_pool_add + dirty
      pool_t *x = (pool_t *)ph.a, *y = (pool_t *)ph.b; CHECK(x->mem == phys_a && y->mem == phys_b && x->flags == y->flags && x->size == y->size && x->magic == y->magic && !x->vp && !y->vp);
      CHECK(phys_b[0] == 0x5a && phys_b[4095] == 0x5a);   // its bytes carried onto the shared pages
      printf("pools: physical pool equal (but its storage), on shared pages through the HLE's sparse code; HLE translator calls %d, ours %d\n", trh, tro); }
    // virtual pools: HLE with the flag off (as at =0), ours with it on: equal fields but the host range; no translator call from ours
    pair vp; fill(&vp, 0x44);
    { pair b2; fill(&b2, 0); BOTH(fv_p, "nvnMemoryPoolBuilderSetDefaults", b2); BOTH(fv_pi, "nvnMemoryPoolBuilderSetFlags", b2, 0x221); BOTH(fv_ppz, "nvnMemoryPoolBuilderSetStorage", b2, NULL, 256u << 20);
      dm_nvn_sparse_notr = 0; const int t1 = tr_sum(); const uint8_t ra = ((fb_pp)hle("nvnMemoryPoolInitialize"))(vp.a, b2.a); const int trh = tr_sum() - t1;
      dm_nvn_sparse_notr = 1; const int t2 = tr_sum(); const uint8_t rb = ((fb_pp)ours("nvnMemoryPoolInitialize"))(vp.b, b2.b); const int tro = tr_sum() - t2;
      pool_t *x = (pool_t *)vp.a, *y = (pool_t *)vp.b;
      CHECK(ra == 1 && rb == 1); CHECK(x->mem && y->mem && x->vp && y->vp && x->mem != y->mem); CHECK(x->magic == y->magic && x->flags == y->flags && x->size == y->size);
      CHECK(trh == 2 && g_tr[T_ZCV_VPOOL] == 1); CHECK(tro == 0);   // HLE: mtl_pool_add + xbg_zcv_vpool_map; ours (sparse flag): none
      CHECK(((fu_p)ours("nvnMemoryPoolGetBufferAddress"))(vp.b) == (uint64_t)(uintptr_t)y->mem);
      printf("pools: virtual pool: host range %p (ours) / %p (HLE), translator calls HLE %d (pool list, sparse buffer), ours %d\n", (void *)y->mem, (void *)x->mem, trh, tro); }

    // ---- texture builders + textures + getters, every shape
    int tex_ok = 0, get_ok = 0, view_ok = 0, nobj = 0;
    for (int si = 0; si < NSH; si++) {
        const shape *s = &k_shapes[si];
        for (int where = 0; where < 4; where++) {   // 0 normal pool, 1 virtual pool, 2 virtual beyond its host range, 3 no pool
            void *pp = where == 0 ? pool.b : where <= 2 ? vp.b : NULL;
            const ptrdiff_t off = where == 2 ? (ptrdiff_t)(300u << 20) : where == 1 ? 0x10000 : 0x4000;
            pair tb, tx; fill(&tb, (uint8_t)(0x10 + si)); fill(&tx, (uint8_t)(0x60 + si));
            build(tb.a, s, pp, off, 0); build(tb.b, s, pp, off, 1);
            CHECK(same(&tb)); diffname("texture builder", &tb);
            const char *bg[] = {"nvnTextureBuilderGetStorageSize", "nvnTextureBuilderGetStorageAlignment", "nvnTextureBuilderGetZCullStorageSize", "nvnTextureBuilderGetStorageClass"};
            for (int g = 0; g < 4; g++) { const size_t a = ((fz_p)hle(bg[g]))(tb.a), b = ((fz_p)ours(bg[g]))(tb.b); CHECK(g == 3 ? (int)a == (int)b : a == b); get_ok += g == 3 ? (int)a == (int)b : a == b; }
            const int t1 = tr_sum();
            const uint8_t ra = ((fb_pp)hle("nvnTextureInitialize"))(tx.a, tb.a); const int trh = tr_sum() - t1;
            const uint8_t rb = ((fb_pp)ours("nvnTextureInitialize"))(tx.b, tb.b); CHECK(tr_sum() == t1 + trh);
            tex_t *x = (tex_t *)tx.a, *y = (tex_t *)tx.b;
            CHECK(ra == 1 && rb == 1); CHECK(x->serial && y->serial && x->serial != y->serial); y->serial = x->serial;
            CHECK(same(&tx)); diffname("texture", &tx); tex_ok += same(&tx); nobj++;
            if (where == 2 || where == 3) { CHECK(!y->mem); }
            if (where == 1) { CHECK(y->mem == ((pool_t *)vp.b)->mem + off); }
            // getters on both objects, both implementations
            const char *tg[] = {"nvnTextureGetLevels", "nvnTextureGetFormat", "nvnTextureGetStorageSize"};
            for (int g = 0; g < 3; g++) { const int a = ((fi_p)hle(tg[g]))(tx.a), b = ((fi_p)ours(tg[g]))(tx.b); CHECK(a == b); get_ok += a == b; }
            // views: from garbage and from defaults, levels / layers / depth-stencil, then GetViewOffset
            for (int lv = 0; lv < s->levels; lv += 3) for (int ly = 0; ly < 3; ly++) {
                pair vw; fill(&vw, (uint8_t)(0xc0 + lv + ly));
                if (ly) BOTH(fv_p, "nvnTextureViewSetDefaults", vw);
                BOTH(fv_pii, "nvnTextureViewSetLevels", vw, lv, 1);
                if (ly != 1) BOTH(fv_pii, "nvnTextureViewSetLayers", vw, ly, 1);
                if (ly == 2) BOTH(fv_pi, "nvnTextureViewSetDepthStencilMode", vw, 1);
                CHECK(same(&vw)); view_ok += same(&vw);
                const ptrdiff_t oa = ((fl_pp)hle("nvnTextureGetViewOffset"))(tx.a, vw.a), ob = ((fl_pp)ours("nvnTextureGetViewOffset"))(tx.b, vw.b);
                CHECK(oa == ob); get_ok += oa == ob;
            }
            CHECK(((fl_pp)hle("nvnTextureGetViewOffset"))(tx.a, NULL) == ((fl_pp)ours("nvnTextureGetViewOffset"))(tx.b, NULL));
            // re-initialised without Finalize, then Finalize
            const uint8_t ra2 = ((fb_pp)hle("nvnTextureInitialize"))(tx.a, tb.a), rb2 = ((fb_pp)ours("nvnTextureInitialize"))(tx.b, tb.b);
            CHECK(ra2 == rb2); y->serial = x->serial; CHECK(same(&tx));
            const int t2 = tr_sum(); ((fv_p)hle("nvnTextureFinalize"))(tx.a); const int trf = tr_sum() - t2; ((fv_p)ours("nvnTextureFinalize"))(tx.b);
            CHECK(trf == 1 && tr_sum() == t2 + trf); CHECK(same(&tx));   // HLE: mtl_tex_release
        }
    }
    CHECK(tex_ok == nobj);
    printf("textures: %d of %d textures equal byte for byte over %d shapes x 4 placements (normal / virtual / beyond the virtual range / no pool); getters equal %d; views equal %d\n",
           tex_ok, nobj, NSH, get_ok, view_ok);

    // ---- WriteTexels: block-linear (2D array, 2 layers) and linear, into two storages
    { const shape s2[2] = {{4, 128, 64, 2, 3, 0x25, 0, 0, 0, 0, 0}, {1, 256, 32, 1, 1, 0x1, 0x10, 256, 0, 0, 0}};
      for (int k = 0; k < 2; k++) {
          pair tb, tx; fill(&tb, 0); fill(&tx, 0);
          build(tb.a, &s2[k], pool.b, 0x100000, 0); build(tb.b, &s2[k], pool.b, 0x100000, 1);
          // the same storage offset in two pools over different memory: pool B over store2
          pair pb2, pool2; fill(&pb2, 0); fill(&pool2, 0);
          BOTH(fv_p, "nvnMemoryPoolBuilderSetDefaults", pb2); BOTH(fv_pi, "nvnMemoryPoolBuilderSetFlags", pb2, 0x22); BOTH(fv_ppz, "nvnMemoryPoolBuilderSetStorage", pb2, store2, PS);
          ((fb_pp)ours("nvnMemoryPoolInitialize"))(pool2.b, pb2.b);
          ((fv_ppl)ours("nvnTextureBuilderSetStorage"))(tb.b, pool2.b, 0x100000);
          ((fb_pp)hle("nvnTextureInitialize"))(tx.a, tb.a); ((fb_pp)ours("nvnTextureInitialize"))(tx.b, tb.b);
          const tex_t *x = (const tex_t *)tx.a, *y = (const tex_t *)tx.b;
          memset(x->mem, 0, x->L.size); memset(y->mem, 0, y->L.size);
          uint8_t src[2][64 * 32 * 4]; for (unsigned i = 0; i < sizeof src; i++) ((uint8_t *)src)[i] = (uint8_t)(i * 7 + 3);
          pair vw; fill(&vw, 0); BOTH(fv_p, "nvnTextureViewSetDefaults", vw); BOTH(fv_pii, "nvnTextureViewSetLevels", vw, k ? 0 : 1, 1);
          NVNcopyRegion r = {5, 3, 0, k ? 64 : 40, k ? 20 : 17, k ? 1 : 2};
          const int p0 = g_prep;
          ((fv_ppcp)hle("nvnTextureWriteTexels"))(tx.a, vw.a, &r, src); const int prep_h = g_prep - p0;
          ((fv_ppcp)ours("nvnTextureWriteTexels"))(tx.b, vw.b, &r, src); const int prep_o = g_prep - p0 - prep_h;
          CHECK(!memcmp(x->mem, y->mem, x->L.size)); CHECK(prep_h == prep_o && prep_h > 0);
          size_t nz = 0; for (uint64_t i = 0; i < y->L.size; i++) nz += y->mem[i] != 0; CHECK(nz > 0);
          printf("WriteTexels %s: storage equal (%zu bytes written of %llu), page preparations %d / %d\n", k ? "linear" : "block-linear (2 layers, level 1)", nz, (unsigned long long)y->L.size, prep_h, prep_o);
          const int t1 = tr_sum(); ((fv_ppc)ours("nvnTextureFlushTexels"))(tx.b, vw.b, &r); CHECK(tr_sum() == t1);
      } }

    // ---- texture / sampler pools, registration, handles, fast clear
    { pair tp; fill(&tp, 0x77); const int t1 = tr_sum();
      const uint8_t ra = ((fb_ppli)hle("nvnTexturePoolInitialize"))(tp.a, pool.b, 0x2000, 65536); const int trh = tr_sum() - t1;
      const uint8_t rb = ((fb_ppli)ours("nvnTexturePoolInitialize"))(tp.b, pool.b, 0x2000, 65536);
      CHECK(ra == rb && ra == 1 && same(&tp) && trh == 1 && tr_sum() == t1 + trh);
      pair tx, tb; fill(&tx, 0); fill(&tb, 0); build(tb.b, &k_shapes[0], pool.b, 0, 1); ((fb_pp)ours("nvnTextureInitialize"))(tx.b, tb.b);
      const int t2 = tr_sum(); ((fv_cpipp)hle("nvnTexturePoolRegisterTexture"))(tp.a, 7, tx.b, NULL); const int trr = tr_sum() - t2;
      ((fv_cpipp)ours("nvnTexturePoolRegisterTexture"))(tp.b, 7, tx.b, NULL); CHECK(trr == 1 && tr_sum() == t2 + 1); CHECK(same(&tp));
      pair sp; fill(&sp, 0x78);
      const uint8_t sa = ((fb_ppli)hle("nvnSamplerPoolInitialize"))(sp.a, pool.b, 0x9000, 4096), sb = ((fb_ppli)ours("nvnSamplerPoolInitialize"))(sp.b, pool.b, 0x9000, 4096);
      CHECK(sa == sb && same(&sp));
      CHECK(((fu_pii)hle("nvnDeviceGetTextureHandle"))(NULL, 1234, 77) == ((fu_pii)ours("nvnDeviceGetTextureHandle"))(NULL, 1234, 77));
      CHECK(((fu_pii)ours("nvnDeviceGetTextureHandle"))(NULL, 0xfffff, 0xfff) == (0xfffffull | 0xfffull << 20));
      const float c[4] = {1, 0, 0, 1}; CHECK(((fb_pcfi)hle("nvnDeviceRegisterFastClearColor"))(NULL, c, 0x25) == ((fb_pcfi)ours("nvnDeviceRegisterFastClearColor"))(NULL, c, 0x25));
      // samplers: builder (every setter) + Initialize + register
      pair sbld, smp; fill(&sbld, 0x99); fill(&smp, 0x9a);
      BOTH(fv_pp, "nvnSamplerBuilderSetDevice", sbld, (void *)0x1234); BOTH(fv_p, "nvnSamplerBuilderSetDefaults", sbld); CHECK(same(&sbld));
      BOTH(fv_pii, "nvnSamplerBuilderSetMinMagFilter", sbld, 5, 1); BOTH(fv_piii, "nvnSamplerBuilderSetWrapMode", sbld, 1, 3, 5); BOTH(fv_pff, "nvnSamplerBuilderSetLodClamp", sbld, 0.5f, 7.25f);
      BOTH(fv_pf, "nvnSamplerBuilderSetLodBias", sbld, -0.75f); BOTH(fv_pii, "nvnSamplerBuilderSetCompare", sbld, 1, 4);
      { const float bc[4] = {0.25f, 0.5f, 0.75f, 1.0f}; BOTH(fv_pcf, "nvnSamplerBuilderSetBorderColor", sbld, bc); }
      BOTH(fv_pf, "nvnSamplerBuilderSetMaxAnisotropy", sbld, 8.0f); BOTH(fv_pi, "nvnSamplerBuilderSetReductionFilter", sbld, 2); CHECK(same(&sbld));
      BOTH(fv_pi, "nvnSamplerBuilderSetReductionFilter", sbld, 9); CHECK(same(&sbld));   // out of range -> 0 (both)
      const uint8_t ia = ((fb_pp)hle("nvnSamplerInitialize"))(smp.a, sbld.a), ib = ((fb_pp)ours("nvnSamplerInitialize"))(smp.b, sbld.b);
      CHECK(ia == ib && ia == 1 && same(&smp)); diffname("sampler", &smp);
      const int t3 = tr_sum(); ((fv_cpip)hle("nvnSamplerPoolRegisterSampler"))(sp.a, 3, smp.a); const int trs = tr_sum() - t3; ((fv_cpip)ours("nvnSamplerPoolRegisterSampler"))(sp.b, 3, smp.b);
      CHECK(trs == 1 && tr_sum() == t3 + 1);
      printf("pools of descriptors: texture / sampler pools equal; registration: the HLE fed the translator (mtl_reg_tex, mtl_reg_samp), ours not; samplers equal; handles equal\n"); }

    // ---- programs
    { pair pg; fill(&pg, 0xbb); NVNshaderData sd[7]; for (int i = 0; i < 7; i++) { sd[i].data = 0x1000u * (unsigned)(i + 1); sd[i].control = (const void *)(uintptr_t)(0x2000u * (unsigned)(i + 1)); }
      typedef uint8_t (*fb_pdev)(void *, void *);
      CHECK(((fb_pdev)hle("nvnProgramInitialize"))(pg.a, NULL) == ((fb_pdev)ours("nvnProgramInitialize"))(pg.b, NULL)); CHECK(same(&pg));
      const int ns[3] = {2, 6, 7};
      for (int k = 0; k < 3; k++) {
          const int t1 = tr_sum(); const uint8_t a = ((fb_pip)hle("nvnProgramSetShaders"))(pg.a, ns[k], sd); const int trh = tr_sum() - t1;
          const uint8_t b = ((fb_pip)ours("nvnProgramSetShaders"))(pg.b, ns[k], sd);
          CHECK(a == b); CHECK(tr_sum() == t1 + trh); CHECK(ns[k] == 7 ? trh == 0 : trh == 1);
          prog_t *x = (prog_t *)pg.a, *y = (prog_t *)pg.b; if (a) { CHECK(x->serial != y->serial); y->serial = x->serial; } CHECK(same(&pg)); diffname("program", &pg);
      }
      const int t2 = tr_sum(); ((fv_p)hle("nvnProgramFinalize"))(pg.a); const int trf = tr_sum() - t2; ((fv_p)ours("nvnProgramFinalize"))(pg.b); CHECK(trf == 1 && tr_sum() == t2 + 1); CHECK(same(&pg));
      printf("programs: equal after Initialize, SetShaders 2 / 6 / 7 (refused) stages, Finalize; the HLE released the translator's program 3 times, ours 0\n"); }

    // ---- buffers, events
    { pair bb, bu; fill(&bb, 0xcc); fill(&bu, 0xcd);
      BOTH(fv_pp, "nvnBufferBuilderSetDevice", bb, (void *)0x1234); BOTH(fv_p, "nvnBufferBuilderSetDefaults", bb); BOTH(fv_pplz, "nvnBufferBuilderSetStorage", bb, pool.b, 0x8000, 0x4000); CHECK(same(&bb));
      CHECK(((fb_pp)hle("nvnBufferInitialize"))(bu.a, bb.a) == ((fb_pp)ours("nvnBufferInitialize"))(bu.b, bb.b)); CHECK(same(&bu)); diffname("buffer", &bu);
      const char *g[] = {"nvnBufferMap", "nvnBufferGetAddress", "nvnBufferGetSize"};
      for (int i = 0; i < 3; i++) CHECK(((fu_p)hle(g[i]))(bu.a) == ((fu_p)ours(g[i]))(bu.b));
      CHECK(((fu_p)ours("nvnBufferGetAddress"))(bu.b) == (uint64_t)(uintptr_t)(store + 0x8000));
      BOTH(fv_pplz, "nvnBufferBuilderSetStorage", bb, pool.b, (ptrdiff_t)PS - 0x100, 0x4000); fill(&bu, 0xce);   // outside its pool: refused, the object untouched
      CHECK(((fb_pp)hle("nvnBufferInitialize"))(bu.a, bb.a) == 0 && ((fb_pp)ours("nvnBufferInitialize"))(bu.b, bb.b) == 0); CHECK(same(&bu));
      BOTH(fv_pplz, "nvnBufferBuilderSetStorage", bb, vp.b, 0x10000, 0x1000);   // in a virtual pool's host range
      CHECK(((fb_pp)hle("nvnBufferInitialize"))(bu.a, bb.a) == 1 && ((fb_pp)ours("nvnBufferInitialize"))(bu.b, bb.b) == 1); CHECK(same(&bu));
      pair eb, ev; fill(&eb, 0xdd); fill(&ev, 0xde);
      BOTH(fv_p, "nvnEventBuilderSetDefaults", eb); BOTH(fv_ppi64, "nvnEventBuilderSetStorage", eb, pool.b, 0x40); CHECK(same(&eb));
      const int t1 = tr_sum(); const uint8_t a = ((fb_pp)hle("nvnEventInitialize"))(ev.a, eb.a); const int trh = tr_sum() - t1; const uint8_t b = ((fb_pp)ours("nvnEventInitialize"))(ev.b, eb.b);
      CHECK(a == b && a == 1 && same(&ev) && trh == 1 && tr_sum() == t1 + 1);
      BOTH(fv_p, "nvnEventBuilderSetDefaults", eb); fill(&ev, 0xdf);
      CHECK(((fb_pp)hle("nvnEventInitialize"))(ev.a, eb.a) == 0 && ((fb_pp)ours("nvnEventInitialize"))(ev.b, eb.b) == 0 && same(&ev));
      printf("buffers / events: equal (in a pool, outside it: refused, in a virtual pool); EventInitialize: the HLE read the translator's deferred events, ours not\n"); }

    // ---- pool finalize: normal (HLE: zc unmap, dirty, pool list), virtual (sparse flag: no pool list), physical
    { const int t1 = tr_sum(); ((fv_p)hle("nvnMemoryPoolFinalize"))(pool.a); const int trh = tr_sum() - t1; ((fv_p)ours("nvnMemoryPoolFinalize"))(pool.b);
      CHECK(trh == 3 && tr_sum() == t1 + trh); CHECK(same(&pool));
      dm_nvn_sparse_notr = 0; const int t2 = tr_sum(); ((fv_p)hle("nvnMemoryPoolFinalize"))(vp.a); const int trv = tr_sum() - t2;
      dm_nvn_sparse_notr = 1; const int t3 = tr_sum(); ((fv_p)ours("nvnMemoryPoolFinalize"))(vp.b); CHECK(tr_sum() == t3);
      CHECK(trv == 2); CHECK(!((pool_t *)vp.b)->vp && !((pool_t *)vp.b)->mem && !((pool_t *)vp.b)->magic);
      const int t4 = tr_sum(); ((fv_p)ours("nvnMemoryPoolFinalize"))(ph.b); CHECK(tr_sum() == t4); CHECK(!((pool_t *)ph.b)->magic);
      printf("pools: finalize equal; translator calls of the HLE %d (normal) + %d (virtual), ours 0\n", trh, trv); }

    // ---- census: all calls ours (the fake thunk counts = ours), then a call that went around us
    { extern struct { _Atomic uint64_t cnt; void *fn; } nvn_slot[];
      g_hle_index_on = 1;
      for (int i = 0; i < g_nnat; i++) { const int h = etr_vkn_entry_hle(g_nat[i].name); if (h >= 0) nvn_slot[h].cnt = (uint64_t)etr_vkn_make_calls(g_nat[i].name); }
      etr_vkn_make_census();
      const int ti = etr_vkn_entry_hle("nvnTextureInitialize"); nvn_slot[ti].cnt += 100;   // grows past ours twice: red
      etr_vkn_make_census(); nvn_slot[ti].cnt += 100; etr_vkn_make_census();
      CHECK(etr_vkn_make_calls("nvnTextureInitialize") > 0); CHECK(etr_vkn_make_calls("nvnQueueFlush") == -1); }

    for (int i = 0; i < T_N; i++) if (g_tr[i]) printf("  the HLE's %s: %d calls\n", k_tn[i], g_tr[i]);
    printf("etr_vkn_make_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails != 0;
}
