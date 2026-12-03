// [ETERNAL route B] Package 3.1 (docs/NATIVE_PLAN_2026-11-25.md stage 3, row 3.1): resource CREATION without the old HLE. main = main.raw of
// update v983040. DM_VK_NATIVE=1 only; DM_VK_NATIVE=0 / 2 never get here.
// Switches (read once at install):
//   DM_VK_NATIVE_CREATE       1 (default) our functions answer the creation entries below; 0 = today's HLE functions (as before 3.1)
//   DM_VK_NATIVE_CREATE_MASK  the groups taken (hle_etr_vkn_make.h ETR_MK_*; default 0x7f = all) - a bisect, a group off stays on the HLE
//
// What it is. Until 3.1 the creation entries (builders, Initialize / Finalize, texture and sampler pools and their registration, memory
// pools, buffers, events) were answered by gfx/nvn/hle_nvn.c, and route B kept its records in ALONGSIDE wrappers around them (1.3 / 1.5 /
// 2.x: hle_etr_vkn_pool.c, _tex.c, _create.c). Those wrappers stay as they are and now wrap OUR functions (hle_etr_vkn.c puts a native
// function innermost: the HLE function is not called any more). Each function below writes exactly the bytes the HLE function writes into
// the game's NVN object (the engine copies these objects by value and reads them back only through the NVN getters, which are ours too;
// the other HLE entries still on the old path at =1 - window, queue, command memory - and route B's wrappers read the same layouts of
// gfx/nvn/nvn_obj.h), and leaves out only what fed the translator / page watching:
//   TextureInitialize / Finalize     the HLE's live-storage statistics, the snapshot table (snap_*: recorded commands for the translator),
//                                    mtl_tex_release (the translator's image);
//   TexturePoolInitialize            mtl_set_tex_pool_n;            TexturePoolRegisterTexture  mtl_reg_tex (our heap: hle_etr_vkn_tex.c);
//   SamplerPoolRegisterSampler       mtl_reg_samp (our heap: hle_etr_vkn_create.c);
//   ProgramFinalize / SetShaders     snapshots, mtl_prog_release, xbg_game_program_hint (the translator's ahead-of-time shaders);
//   MemoryPoolInitialize / Finalize  the translator's zero-copy import of the pool (xbg_zc_pool_map / _unmap: an AHardwareBuffer over the
//                                    range, under the translator's global mutex), its pool list (mtl_pool_add / _del), page watching
//                                    (nvn_dirty_add_range / _remove_range), the pool-flags registry (read only by the translator);
//   EventInitialize                  mtl_event_read (the translator's deferred SignalEvent);
//   TextureWriteTexels               x_drain (wait for the translator's queue) and the texel lock of page watching;
//   TextureFlushTexels               the HLE has none (its red stub was never called): a no-op, as on the host the CPU writes are coherent.
// Sparse pools keep the HLE's HOST memory code (gfx/nvn/nvn_sparse.c since 7.3б, nvn_sparse_pool: a virtual pool's host range reserved in the low 40 bits,
// a physical pool's pages moved onto shared memory so MapVirtual can alias them; MapVirtual itself stays the HLE's entry). With the
// ETR_MK_SPARSE group (default) the translator's part of the virtual pools is left out there too (dm_nvn_sparse_notr: no sparse buffer,
// no pool list, no MapVirtual ops for it). STILL THE TRANSLATOR at =1 (census line "still old path"): physical pools on its
// AHardwareBuffer chunks (xbg_zcv_phys_map, DM_GFX_ZC_VIRTUAL) - route B imports their dma-bufs for draws from virtual pools (2.13);
// moving them to our own exportable memory is stage 3.4.
// Census (10 s, a line when the numbers moved): "created N of N" per entry with calls = our count against the count of the entry's
// counting thunk (gfx/nvn/nvn_thunks.S: every call of the game passes it); a difference that stays is a call that went around us (red).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/tex/nvn_deswizzle.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_make.h"
#include "hle_etr_vkn_nvnd.h"   // [7.3 3.12] ETR_NU: the census of route B's calls into the HLE NVN code

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// ---------------------------------------------------------------- the doors into the rest of the host (weak: host tests run without them)
uint64_t nvn_new_serial(void) __attribute__((weak));                                  // gfx/nvn/nvn_host.c (7.3б): the serial every NVN object shares
int nvn_sparse_pool(void *pool, int op) __attribute__((weak));                        // gfx/nvn/nvn_sparse.c (3.1; 7.3б): sparse pools' host memory
uint8_t *nvn_vpool_host(const void *pool, int64_t off, uint64_t n) __attribute__((weak));   // gfx/nvn/nvn_sparse.c (3.1; 7.3б): a virtual pool's host range
int nvn_phys_pool_dmabuf(const void *pool, const void *mem, uint64_t size) __attribute__((weak));   // gfx/nvn/nvn_sparse.c (2.13; 7.3б)
void xbg_zc_pool_unmap(const void *owner, void *p, size_t n) __attribute__((weak));   // the translator (only without ETR_MK_SPARSE, see pinit)
extern int dm_nvn_sparse_notr __attribute__((weak));                                  // gfx/nvn/nvn_sparse.c (3.1; 7.3б)
int etr_vkn_nonvn_mask(void) __attribute__((weak));                                    // hle_etr_vkn_nonvn.c (3.4)
void dm_guest_write_prepare(void *addr, size_t len) __attribute__((weak));            // host/crash.c: write-protected guest pages, writable first
static uint64_t new_serial(void) {
    if (nvn_new_serial) { ETR_NU(ETR_NU_SERIAL); return nvn_new_serial(); }
    static _Atomic uint64_t n = 1ull << 40; return atomic_fetch_add(&n, 1) + 1;   // (host tests without hle_nvn.c)
}

// ---------------------------------------------------------------- the entries: name, group, function (X macro)
#define MK_ENTRIES(X) \
    X(nvnTextureBuilderSetDevice, ETR_MK_BUILD, f_tb_dev) X(nvnTextureBuilderSetDefaults, ETR_MK_BUILD, f_tb_defaults) X(nvnTextureBuilderSetFlags, ETR_MK_BUILD, f_tb_flags) \
    X(nvnTextureBuilderSetTarget, ETR_MK_BUILD, f_tb_target) X(nvnTextureBuilderSetSize2D, ETR_MK_BUILD, f_tb_size2d) X(nvnTextureBuilderSetSize3D, ETR_MK_BUILD, f_tb_size3d) \
    X(nvnTextureBuilderSetLevels, ETR_MK_BUILD, f_tb_levels) X(nvnTextureBuilderSetFormat, ETR_MK_BUILD, f_tb_format) X(nvnTextureBuilderSetSwizzle, ETR_MK_BUILD, f_tb_swizzle) \
    X(nvnTextureBuilderSetDepthStencilMode, ETR_MK_BUILD, f_tb_dsmode) X(nvnTextureBuilderGetStorageSize, ETR_MK_BUILD, f_tb_size) \
    X(nvnTextureBuilderGetStorageAlignment, ETR_MK_BUILD, f_tb_align) X(nvnTextureBuilderSetStorage, ETR_MK_BUILD, f_tb_storage) X(nvnTextureBuilderSetStride, ETR_MK_BUILD, f_tb_stride) \
    X(nvnTextureBuilderGetStorageClass, ETR_MK_BUILD, f_tb_class) X(nvnTextureBuilderGetZCullStorageSize, ETR_MK_BUILD, f_tb_zcull) \
    X(nvnTextureViewSetDefaults, ETR_MK_BUILD, f_tv_defaults) X(nvnTextureViewSetLevels, ETR_MK_BUILD, f_tv_levels) X(nvnTextureViewSetLayers, ETR_MK_BUILD, f_tv_layers) \
    X(nvnTextureViewSetDepthStencilMode, ETR_MK_BUILD, f_tv_dsmode) \
    X(nvnSamplerBuilderSetDevice, ETR_MK_BUILD, f_sb_dev) X(nvnSamplerBuilderSetDefaults, ETR_MK_BUILD, f_sb_defaults) X(nvnSamplerBuilderSetMinMagFilter, ETR_MK_BUILD, f_sb_minmag) \
    X(nvnSamplerBuilderSetWrapMode, ETR_MK_BUILD, f_sb_wrap) X(nvnSamplerBuilderSetLodClamp, ETR_MK_BUILD, f_sb_lodclamp) X(nvnSamplerBuilderSetLodBias, ETR_MK_BUILD, f_sb_lodbias) \
    X(nvnSamplerBuilderSetCompare, ETR_MK_BUILD, f_sb_compare) X(nvnSamplerBuilderSetBorderColor, ETR_MK_BUILD, f_sb_border) X(nvnSamplerBuilderSetMaxAnisotropy, ETR_MK_BUILD, f_sb_aniso) \
    X(nvnSamplerBuilderSetReductionFilter, ETR_MK_BUILD, f_sb_reduce) \
    X(nvnMemoryPoolBuilderSetDevice, ETR_MK_BUILD, f_pb_dev) X(nvnMemoryPoolBuilderSetDefaults, ETR_MK_BUILD, f_pb_defaults) X(nvnMemoryPoolBuilderSetStorage, ETR_MK_BUILD, f_pb_storage) \
    X(nvnMemoryPoolBuilderSetFlags, ETR_MK_BUILD, f_pb_flags) \
    X(nvnBufferBuilderSetDevice, ETR_MK_BUILD, f_bb_dev) X(nvnBufferBuilderSetDefaults, ETR_MK_BUILD, f_bb_defaults) X(nvnBufferBuilderSetStorage, ETR_MK_BUILD, f_bb_storage) \
    X(nvnEventBuilderSetDefaults, ETR_MK_BUILD, f_eb_defaults) X(nvnEventBuilderSetStorage, ETR_MK_BUILD, f_eb_storage) \
    X(nvnTextureInitialize, ETR_MK_TEX, f_tinit) X(nvnTextureFinalize, ETR_MK_TEX, f_tfini) X(nvnTextureGetViewOffset, ETR_MK_TEX, f_tviewoff) \
    X(nvnTextureGetLevels, ETR_MK_TEX, f_tlevels) X(nvnTextureGetFormat, ETR_MK_TEX, f_tformat) X(nvnTextureGetStorageSize, ETR_MK_TEX, f_tsize) \
    X(nvnTextureWriteTexels, ETR_MK_TEX, f_twrite) X(nvnTextureFlushTexels, ETR_MK_TEX, f_tflush) X(nvnTexturePoolInitialize, ETR_MK_TEX, f_tpinit) \
    X(nvnTexturePoolRegisterTexture, ETR_MK_TEX, f_tpreg) X(nvnDeviceGetTextureHandle, ETR_MK_TEX, f_thandle) X(nvnDeviceRegisterFastClearColor, ETR_MK_TEX, f_fastclear) \
    X(nvnSamplerInitialize, ETR_MK_SAMP, f_sinit) X(nvnSamplerPoolInitialize, ETR_MK_SAMP, f_spinit) X(nvnSamplerPoolRegisterSampler, ETR_MK_SAMP, f_spreg) \
    X(nvnProgramInitialize, ETR_MK_PROG, f_pinit_prog) X(nvnProgramFinalize, ETR_MK_PROG, f_pfini_prog) X(nvnProgramSetShaders, ETR_MK_PROG, f_pset) \
    X(nvnMemoryPoolInitialize, ETR_MK_POOL, f_pinit) X(nvnMemoryPoolFinalize, ETR_MK_POOL, f_pfini) X(nvnMemoryPoolMap, ETR_MK_POOL, f_pmap) \
    X(nvnMemoryPoolFlushMappedRange, ETR_MK_POOL, f_pflush) X(nvnMemoryPoolGetBufferAddress, ETR_MK_POOL, f_paddr) X(nvnMemoryPoolGetSize, ETR_MK_POOL, f_psize) \
    X(nvnMemoryPoolGetFlags, ETR_MK_POOL, f_pflags) \
    X(nvnBufferInitialize, ETR_MK_BUF, f_binit) X(nvnBufferMap, ETR_MK_BUF, f_bmap) X(nvnBufferGetAddress, ETR_MK_BUF, f_baddr) X(nvnBufferGetSize, ETR_MK_BUF, f_bsize) \
    X(nvnEventInitialize, ETR_MK_BUF, f_einit)
enum {
#define X(n, g, f) K_##n,
    MK_ENTRIES(X)
#undef X
    K_N
};
typedef struct { _Atomic uint64_t n; char pad[56]; } mk_ctr;   // one cache line each: the getters are hot (GetBufferAddress, Map)
static mk_ctr g_ctr[K_N];
#define CNT(e) atomic_fetch_add_explicit(&g_ctr[K_##e].n, 1, RLX)
static _Atomic uint64_t c_vinit, c_vinit_fail, c_pinit_phys, c_pinit_phys_ahb, c_vfini, c_phys_fini, c_tex_vbeyond, c_write_bad, c_pset_bad, c_buf_refused, c_ev_refused,
                        c_pool_nostore, c_size_unknown;
static int g_mask;
int etr_vkn_make_mask(void) { return g_mask; }

// ---------------------------------------------------------------- builders (hle_nvn.c: same fields, same order)
#define TB(b) ((tex_builder_t *)(b))
static void f_tb_defaults(NVNtextureBuilder *b) {
    CNT(nvnTextureBuilderSetDefaults);
    NVNdevice *dev = TB(b)->dev; memset(b, 0, sizeof(tex_builder_t)); TB(b)->dev = dev;
    TB(b)->d.target = NVN_TEXTURE_TARGET_2D; TB(b)->d.width = TB(b)->d.height = TB(b)->d.depth = TB(b)->d.levels = 1;
}
static void f_tb_dev(NVNtextureBuilder *b, NVNdevice *d) { CNT(nvnTextureBuilderSetDevice); TB(b)->dev = d; }
static void f_tb_flags(NVNtextureBuilder *b, int f) { CNT(nvnTextureBuilderSetFlags); TB(b)->d.flags = f; }
static void f_tb_target(NVNtextureBuilder *b, NVNtextureTarget t) { CNT(nvnTextureBuilderSetTarget); TB(b)->d.target = t; }
static void f_tb_size2d(NVNtextureBuilder *b, int w, int h) { CNT(nvnTextureBuilderSetSize2D); TB(b)->d.width = w; TB(b)->d.height = h; TB(b)->d.depth = 1; }
static void f_tb_size3d(NVNtextureBuilder *b, int w, int h, int dp) { CNT(nvnTextureBuilderSetSize3D); TB(b)->d.width = w; TB(b)->d.height = h; TB(b)->d.depth = dp; }
static void f_tb_levels(NVNtextureBuilder *b, int v) { CNT(nvnTextureBuilderSetLevels); TB(b)->d.levels = v; }
static void f_tb_format(NVNtextureBuilder *b, NVNformat f) { CNT(nvnTextureBuilderSetFormat); TB(b)->d.format = f; }
#define SWZ_IDENTITY (2u | 3u << 3 | 4u << 6 | 5u << 9)
static void f_tb_swizzle(NVNtextureBuilder *b, NVNtextureSwizzle r, NVNtextureSwizzle g, NVNtextureSwizzle bl, NVNtextureSwizzle a) {
    CNT(nvnTextureBuilderSetSwizzle);
#ifdef DM_GAME_DOOM
    tex_builder_t *o = TB(b); o->swz = (uint16_t)((r & 7) | (g & 7) << 3 | (bl & 7) << 6 | (a & 7) << 9); o->set_swz = o->swz != SWZ_IDENTITY;
#else
    (void)b; (void)r; (void)g; (void)bl; (void)a;
#endif
}
static void f_tb_dsmode(NVNtextureBuilder *b, NVNtextureDepthStencilMode m) {
    CNT(nvnTextureBuilderSetDepthStencilMode);
#ifdef DM_GAME_DOOM
    TB(b)->stencil = m == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL;
#else
    (void)b; (void)m;
#endif
}
static size_t f_tb_size(const NVNtextureBuilder *b) {
    CNT(nvnTextureBuilderGetStorageSize);
    nvn_texlayout L; nvn_tex_layout(&((const tex_builder_t *)b)->d, &L);
    if (!L.bpb && atomic_fetch_add(&c_size_unknown, 1) < 8) LOG(RED "[vkn] create (3.1): TextureBuilderGetStorageSize of an unknown format %#x", ((const tex_builder_t *)b)->d.format);
    return L.size;
}
static size_t f_tb_align(const NVNtextureBuilder *b) { CNT(nvnTextureBuilderGetStorageAlignment); nvn_texlayout L; nvn_tex_layout(&((const tex_builder_t *)b)->d, &L); return L.align; }
static void f_tb_storage(NVNtextureBuilder *b, NVNmemoryPool *p, ptrdiff_t off) { CNT(nvnTextureBuilderSetStorage); TB(b)->pool = (pool_t *)p; TB(b)->off = off; }
static void f_tb_stride(NVNtextureBuilder *b, ptrdiff_t s) { CNT(nvnTextureBuilderSetStride); TB(b)->d.stride = (uint32_t)s; }
static NVNstorageClass f_tb_class(const NVNtextureBuilder *b) { CNT(nvnTextureBuilderGetStorageClass); (void)b; return (NVNstorageClass)0; }
// the host has no ZCull; Eternal allocates its save storage from this size and aborts on 0 bytes (hle_nvn.c: 1 byte per 8x8 tile x4, 4 KiB)
static size_t f_tb_zcull(const NVNtextureBuilder *b) {
    CNT(nvnTextureBuilderGetZCullStorageSize);
    size_t w = (size_t)(TB(b)->d.width > 0 ? TB(b)->d.width : 1), h = (size_t)(TB(b)->d.height > 0 ? TB(b)->d.height : 1);
    return ((w + 7) / 8 * ((h + 7) / 8) * 4 + 0xFFF) & ~(size_t)0xFFF;
}
// The game's NVNtextureView is 16 bytes (hle_nvn.c view16_t): every setter unpacks it into view_t, edits and packs it back - the packed
// form is canonical after any setter (flags only of the known bits, the 2 pad bytes zero), so ours goes the same way round.
typedef struct { uint8_t flags, base_level, nlevels, target; uint16_t min_layer, nlayers, format; uint8_t swz[4], pad[2]; } mk_view16;
_Static_assert(sizeof(mk_view16) == 16, "packed NVNtextureView");
enum { V16_LEVELS = 1, V16_LAYERS = 2, V16_FORMAT = 4, V16_TARGET = 8, V16_SWIZZLE = 16, V16_DSMODE = 32, V16_STENCIL = 64 };
static view_t view_unpack(const void *g) {
    const mk_view16 *p = (const mk_view16 *)g; view_t w; memset(&w, 0, sizeof w);
    w.set_levels = !!(p->flags & V16_LEVELS); w.set_layers = !!(p->flags & V16_LAYERS); w.set_format = !!(p->flags & V16_FORMAT);
    w.set_target = !!(p->flags & V16_TARGET);
#ifdef DM_GAME_DOOM
    w.set_swizzle = !!(p->flags & V16_SWIZZLE); w.set_dsmode = !!(p->flags & V16_DSMODE); w.dsmode = !!(p->flags & V16_STENCIL); memcpy(w.swz, p->swz, 4);
#endif
    w.base_level = p->base_level; w.nlevels = p->nlevels; w.min_layer = p->min_layer; w.nlayers = p->nlayers; w.format = p->format; w.target = p->target;
    return w;
}
static void view_pack(void *g, const view_t *w) {
    mk_view16 p; memset(&p, 0, sizeof p);
    p.flags = (uint8_t)((w->set_levels ? V16_LEVELS : 0) | (w->set_layers ? V16_LAYERS : 0) | (w->set_format ? V16_FORMAT : 0) | (w->set_target ? V16_TARGET : 0)
#ifdef DM_GAME_DOOM
            | (w->set_swizzle ? V16_SWIZZLE : 0) | (w->set_dsmode ? V16_DSMODE : 0) | (w->dsmode ? V16_STENCIL : 0)
#endif
            );
    p.base_level = (uint8_t)w->base_level; p.nlevels = (uint8_t)w->nlevels; p.min_layer = (uint16_t)w->min_layer; p.nlayers = (uint16_t)w->nlayers;
    p.format = (uint16_t)w->format; p.target = (uint8_t)w->target;
#ifdef DM_GAME_DOOM
    memcpy(p.swz, w->swz, 4);
#endif
    memcpy(g, &p, sizeof p);
}
static void f_tv_defaults(NVNtextureView *v) { CNT(nvnTextureViewSetDefaults); memset(v, 0, sizeof(mk_view16)); }
static void f_tv_levels(NVNtextureView *v, int base, int n) { CNT(nvnTextureViewSetLevels); view_t w = view_unpack(v); w.set_levels = 1; w.base_level = base; w.nlevels = n; view_pack(v, &w); }
static void f_tv_layers(NVNtextureView *v, int min, int n) { CNT(nvnTextureViewSetLayers); view_t w = view_unpack(v); w.set_layers = 1; w.min_layer = min; w.nlayers = n; view_pack(v, &w); }
static void f_tv_dsmode(NVNtextureView *v, NVNtextureDepthStencilMode m) {
    CNT(nvnTextureViewSetDepthStencilMode); view_t w = view_unpack(v);
#ifdef DM_GAME_DOOM
    w.set_dsmode = 1; w.dsmode = m == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL;
#else
    (void)m;
#endif
    view_pack(v, &w);
}
#define SB(b) (&((samp_builder_t *)(b))->p)
static void f_sb_defaults(NVNsamplerBuilder *b) {
    CNT(nvnSamplerBuilderSetDefaults);
    NVNdevice *dev = ((samp_builder_t *)b)->dev; memset(b, 0, sizeof(samp_builder_t)); ((samp_builder_t *)b)->dev = dev;
    samp_par *o = SB(b);
    o->minf = NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR; o->magf = NVN_MAG_FILTER_LINEAR;   // the GL defaults
    o->ws = o->wt = o->wr = NVN_WRAP_MODE_REPEAT; o->cmp_func = NVN_COMPARE_FUNC_LESS;
    o->lod_min = -1000.f; o->lod_max = 1000.f; o->aniso = 1.f;
}
static void f_sb_dev(NVNsamplerBuilder *b, NVNdevice *d) { CNT(nvnSamplerBuilderSetDevice); ((samp_builder_t *)b)->dev = d; }
static void f_sb_minmag(NVNsamplerBuilder *b, NVNminFilter mi, NVNmagFilter ma) { CNT(nvnSamplerBuilderSetMinMagFilter); SB(b)->minf = (uint8_t)mi; SB(b)->magf = (uint8_t)ma; }
static void f_sb_wrap(NVNsamplerBuilder *b, NVNwrapMode s, NVNwrapMode t, NVNwrapMode r) { CNT(nvnSamplerBuilderSetWrapMode); SB(b)->ws = (uint8_t)s; SB(b)->wt = (uint8_t)t; SB(b)->wr = (uint8_t)r; }
static void f_sb_lodclamp(NVNsamplerBuilder *b, float lo, float hi) { CNT(nvnSamplerBuilderSetLodClamp); SB(b)->lod_min = lo; SB(b)->lod_max = hi; }
static void f_sb_lodbias(NVNsamplerBuilder *b, float v) { CNT(nvnSamplerBuilderSetLodBias); SB(b)->lod_bias = v; }
static void f_sb_compare(NVNsamplerBuilder *b, NVNcompareMode m, NVNcompareFunc f) { CNT(nvnSamplerBuilderSetCompare); SB(b)->cmp_mode = (uint8_t)m; SB(b)->cmp_func = (uint8_t)f; }
static void f_sb_border(NVNsamplerBuilder *b, const float *c) { CNT(nvnSamplerBuilderSetBorderColor); memcpy(SB(b)->border, c, 16); }
static void f_sb_aniso(NVNsamplerBuilder *b, float v) { CNT(nvnSamplerBuilderSetMaxAnisotropy); SB(b)->aniso = v; }
static void f_sb_reduce(NVNsamplerBuilder *b, NVNsamplerReduction r) { CNT(nvnSamplerBuilderSetReductionFilter); SB(b)->reduction = (uint8_t)(r <= NVN_SAMPLER_REDUCTION_MAX ? r : 0); }
static void f_pb_defaults(NVNmemoryPoolBuilder *b) { CNT(nvnMemoryPoolBuilderSetDefaults); memset(b, 0, sizeof(pool_builder_t)); }
static void f_pb_dev(NVNmemoryPoolBuilder *b, NVNdevice *d) { CNT(nvnMemoryPoolBuilderSetDevice); ((pool_builder_t *)b)->dev = d; }
static void f_pb_storage(NVNmemoryPoolBuilder *b, void *m, size_t n) { CNT(nvnMemoryPoolBuilderSetStorage); ((pool_builder_t *)b)->mem = m; ((pool_builder_t *)b)->size = n; }
static void f_pb_flags(NVNmemoryPoolBuilder *b, int f) { CNT(nvnMemoryPoolBuilderSetFlags); ((pool_builder_t *)b)->flags = (uint32_t)f; }
// buffers: hle_nvn.c's DM_GAME_ETERNAL records (32 bytes each, nxnative's NVN 55 size)
typedef struct { NVNdevice *dev; pool_t *pool; int64_t off; uint64_t size; } mk_buf_builder;
typedef struct { uint8_t *mem; pool_t *pool; int64_t off; uint64_t size; } mk_buf;
_Static_assert(sizeof(mk_buf_builder) == 32 && sizeof(mk_buf) == 32, "hle_nvn.c buf_builder_t / buf_t (DM_GAME_ETERNAL)");
static void f_bb_defaults(NVNbufferBuilder *b) { CNT(nvnBufferBuilderSetDefaults); NVNdevice *d = ((mk_buf_builder *)b)->dev; memset(b, 0, sizeof(mk_buf_builder)); ((mk_buf_builder *)b)->dev = d; }
static void f_bb_dev(NVNbufferBuilder *b, NVNdevice *d) { CNT(nvnBufferBuilderSetDevice); ((mk_buf_builder *)b)->dev = d; }
static void f_bb_storage(NVNbufferBuilder *b, NVNmemoryPool *p, ptrdiff_t off, size_t n) { CNT(nvnBufferBuilderSetStorage); mk_buf_builder *s = (mk_buf_builder *)b; s->pool = (pool_t *)p; s->off = off; s->size = n; }
static void f_eb_defaults(NVNeventBuilder *b) { CNT(nvnEventBuilderSetDefaults); memset(b, 0, sizeof(ev_builder_t)); }
static void f_eb_storage(NVNeventBuilder *b, const NVNmemoryPool *p, int64_t off) { CNT(nvnEventBuilderSetStorage); *(ev_builder_t *)b = (ev_builder_t){(const pool_t *)p, off}; }

// ---------------------------------------------------------------- textures
static uint8_t *vhost(const pool_t *p, int64_t off, uint64_t n) { if (!nvn_vpool_host) return NULL; ETR_NU(ETR_NU_VPOOL_HOST); return nvn_vpool_host(p, off, n); }
static NVNboolean f_tinit(NVNtexture *t, const NVNtextureBuilder *b) {
    CNT(nvnTextureInitialize);
    const tex_builder_t *s = (const tex_builder_t *)b; tex_t *o = (tex_t *)t;
    memset(o, 0, sizeof *o);
    o->magic = MAGIC('T', 'E', 'X', 0); o->d = s->d; o->pool = s->pool; o->off = s->off;
    o->has_layout = s->has_layout; memcpy(o->layout, s->layout, 8);
#ifdef DM_GAME_DOOM
    o->set_swz = s->set_swz; o->stencil = s->stencil; o->swz = s->swz;
#endif
    nvn_tex_layout(&o->d, &o->L);
    o->mem = s->pool && s->pool->mem ? s->pool->mem + s->off : NULL;
    if (s->pool && s->pool->vp) { o->mem = vhost(s->pool, s->off, o->L.size); if (!o->mem) atomic_fetch_add_explicit(&c_tex_vbeyond, 1, RLX); }   // NULL beyond the host range
    o->serial = new_serial();
    return 1;
}
static void f_tfini(NVNtexture *t) { CNT(nvnTextureFinalize); ((tex_t *)t)->magic = 0; }
static ptrdiff_t f_tviewoff(const NVNtexture *t, const NVNtextureView *v) {
    CNT(nvnTextureGetViewOffset);
    if (!v) return 0;
    const tex_t *o = (const tex_t *)t; const view_t w = view_unpack(v);
    uint64_t off = w.set_levels ? nvn_tex_level_offset(&o->d, (unsigned)w.base_level) : 0;
    if (w.set_layers) off += (uint64_t)w.min_layer * o->L.layer_size;
    return (ptrdiff_t)off;
}
static int f_tlevels(const NVNtexture *t) { CNT(nvnTextureGetLevels); return (int)((const tex_t *)t)->d.levels; }
static NVNformat f_tformat(const NVNtexture *t) { CNT(nvnTextureGetFormat); return (NVNformat)((const tex_t *)t)->d.format; }
static int f_tsize(const NVNtexture *t) { CNT(nvnTextureGetStorageSize); return (int)((const tex_t *)t)->L.size; }
static void prep(void *p, size_t n) { if (dm_guest_write_prepare) dm_guest_write_prepare(p, n); }
// CPU texel upload into the texture's own storage (hle_nvn.c write_texels, the same addressing): block-linear or pitch-linear
static void f_twrite(const NVNtexture *t, const NVNtextureView *vv, const NVNcopyRegion *r, const void *srcv) {
    CNT(nvnTextureWriteTexels);
    const tex_t *o = (const tex_t *)t; const uint8_t *src = (const uint8_t *)srcv;
    view_t vw; const view_t *v = vv ? (vw = view_unpack(vv), &vw) : NULL;
    int bw, bh; const int bpb = nvn_fmt_bpb(o->d.format, &bw, &bh);
    if (!bpb || !o->mem) { if (atomic_fetch_add(&c_write_bad, 1) < 8) LOG(RED "[vkn] create (3.1): TextureWriteTexels: format %d / storage unsupported", o->d.format); return; }
    const uint32_t bx0 = (uint32_t)r->xoffset / bw, by0 = (uint32_t)r->yoffset / bh;
    const uint32_t nbx = (uint32_t)(r->width + bw - 1) / bw, nby = (uint32_t)(r->height + bh - 1) / bh;
    const ptrdiff_t row = (ptrdiff_t)nbx * bpb, img = row * nby;
    const unsigned level = v && v->set_levels ? (unsigned)v->base_level : 0, layer0 = v && v->set_layers ? (unsigned)v->min_layer : 0;
    const int is3d = o->d.target == NVN_TEXTURE_TARGET_3D;
    const unsigned nz = (unsigned)(r->depth > 0 ? r->depth : 1);
    for (unsigned k = 0; k < nz; k++) {
        const unsigned layer = is3d ? layer0 : layer0 + (unsigned)r->zoffset + k, z = is3d ? (unsigned)r->zoffset + k : 0;
        const uint8_t *s = src + (ptrdiff_t)k * img;
        if (o->d.flags & NVN_TEXTURE_FLAGS_LINEAR) {
            uint8_t *base = o->mem + nvn_tex_level_offset(&o->d, level) + (uint64_t)layer * o->L.layer_size;
            for (uint32_t y = 0; y < nby; y++) {
                uint8_t *dst = base + (uint64_t)(by0 + y) * o->d.stride + (uint64_t)bx0 * bpb;
                prep(dst, (size_t)nbx * bpb); memcpy(dst, s + y * row, (size_t)nbx * bpb);
            }
            continue;
        }
        uint32_t row_bytes, rows, slices, ubpb; uint64_t base; unsigned tH, tD;
        if (nvn_deswizzle_geom(&o->d, level, layer, &row_bytes, &rows, &slices, &base, &tH, &tD, &ubpb)) {
            if (atomic_fetch_add(&c_write_bad, 1) < 8) LOG(RED "[vkn] create (3.1): TextureWriteTexels: layout unsupported");
            return;
        }
        uint8_t *lvl = o->mem + base;
        const uint64_t block = 512ull << (tH + tD); const uint32_t brows = 8u << tH;   // the GOB blocks the rectangle touches
        for (uint32_t y = by0 - by0 % brows; y < by0 + nby; y += brows) {
            const uint32_t yy = y < by0 ? by0 : y;
            const uint64_t lo = nvn_bl_offset(bx0 * bpb, yy, z, row_bytes, rows, tH, tD) & ~(block - 1);
            const uint64_t hi = (nvn_bl_offset((bx0 + nbx - 1) * bpb, yy, z, row_bytes, rows, tH, tD) | (block - 1)) + 1;
            prep(lvl + lo, (size_t)(hi - lo));
        }
        for (uint32_t y = 0; y < nby; y++)
            for (uint32_t x = 0; x < nbx; x++)
                memcpy(lvl + nvn_bl_offset((bx0 + x) * bpb, by0 + y, z, row_bytes, rows, tH, tD), s + y * row + (ptrdiff_t)x * bpb, (size_t)bpb);
    }
}
static void f_tflush(const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r) { CNT(nvnTextureFlushTexels); (void)t; (void)v; (void)r; }
static NVNboolean f_tpinit(NVNtexturePool *tp, const NVNmemoryPool *p, ptrdiff_t off, int n) { CNT(nvnTexturePoolInitialize); *(dpool_t *)tp = (dpool_t){(const pool_t *)p, off, n}; return 1; }
static void f_tpreg(const NVNtexturePool *tp, int id, const NVNtexture *t, const NVNtextureView *v) { CNT(nvnTexturePoolRegisterTexture); (void)tp; (void)id; (void)t; (void)v; }
static NVNtextureHandle f_thandle(const NVNdevice *d, int tex, int samp) { CNT(nvnDeviceGetTextureHandle); (void)d; return (NVNtextureHandle)((uint64_t)tex | (uint64_t)samp << 20); }
static NVNboolean f_fastclear(NVNdevice *d, const float *c, NVNformat f) { CNT(nvnDeviceRegisterFastClearColor); (void)d; (void)c; (void)f; return 1; }

// ---------------------------------------------------------------- samplers, programs
static NVNboolean f_sinit(NVNsampler *s, const NVNsamplerBuilder *b) { CNT(nvnSamplerInitialize); samp_t *o = (samp_t *)s; o->magic = MAGIC('S', 'M', 'P', 0); o->p = ((const samp_builder_t *)b)->p; return 1; }
static NVNboolean f_spinit(NVNsamplerPool *sp, const NVNmemoryPool *p, ptrdiff_t off, int n) { CNT(nvnSamplerPoolInitialize); *(dpool_t *)sp = (dpool_t){(const pool_t *)p, off, n}; return 1; }
static void f_spreg(const NVNsamplerPool *sp, int id, const NVNsampler *s) { CNT(nvnSamplerPoolRegisterSampler); (void)sp; (void)id; (void)s; }
static NVNboolean f_pinit_prog(NVNprogram *p, NVNdevice *d) { CNT(nvnProgramInitialize); (void)d; memset(p, 0, sizeof(prog_t)); ((prog_t *)p)->magic = MAGIC('P', 'R', 'O', 'G'); return 1; }
static void f_pfini_prog(NVNprogram *p) { CNT(nvnProgramFinalize); ((prog_t *)p)->magic = 0; }
static NVNboolean f_pset(NVNprogram *p, int n, const NVNshaderData *sd) {
    CNT(nvnProgramSetShaders);
    prog_t *o = (prog_t *)p;
    if (n < 0 || n > 6) { if (atomic_fetch_add(&c_pset_bad, 1) < 8) LOG(RED "[vkn] create (3.1): ProgramSetShaders with %d stages", n); return 0; }
    o->nstage = (uint32_t)n; memcpy(o->sd, sd, (size_t)n * sizeof *sd); o->serial = new_serial();
    return 1;
}

// ---------------------------------------------------------------- memory pools, buffers, events
static NVNboolean f_pinit(NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) {
    CNT(nvnMemoryPoolInitialize);
    const pool_builder_t *s = (const pool_builder_t *)b; pool_t *o = (pool_t *)p;
    o->magic = MAGIC('P', 'O', 'O', 'L'); o->flags = s->flags; o->mem = s->mem; o->size = s->size; o->vp = NULL;
    if (!o->mem && (o->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) {   // the host range (hle_nvn.c vpool_init)
        const int ok = nvn_sparse_pool ? (ETR_NU_E(ETR_NU_SPARSE_POOL), nvn_sparse_pool(o, 0)) : 0;
        atomic_fetch_add_explicit(ok > 0 ? &c_vinit : &c_vinit_fail, 1, RLX);
    } else if (o->mem && (o->flags & NVN_MEMORY_POOL_FLAGS_PHYSICAL)) {   // its pages on shared memory (hle_nvn.c phys_share)
        if (nvn_sparse_pool) { ETR_NU(ETR_NU_SPARSE_POOL); nvn_sparse_pool(o, 1); }
        atomic_fetch_add_explicit(&c_pinit_phys, 1, RLX);
        if (nvn_phys_pool_dmabuf && !(etr_vkn_nonvn_mask && (etr_vkn_nonvn_mask() & 1))) { ETR_NU(ETR_NU_PHYS_DMABUF); const int fd = nvn_phys_pool_dmabuf(o, o->mem, o->size); if (fd >= 0) { close(fd); atomic_fetch_add_explicit(&c_pinit_phys_ahb, 1, RLX); } }   // [3.4] (with NONVN bit 1 they are ours: the 3.4 census counts them)
    }
    if (!o->mem && !(o->flags & 0x200) && atomic_fetch_add(&c_pool_nostore, 1) < 8) LOG(RED "[vkn] create (3.1): MemoryPoolInitialize: not a virtual pool, no storage (flags %#x size %#llx)", o->flags, (unsigned long long)o->size);
    return 1;
}
static void f_pfini(NVNmemoryPool *p) {
    CNT(nvnMemoryPoolFinalize);
    pool_t *o = (pool_t *)p;
    if (o->vp) {
        // without ETR_MK_SPARSE the translator made a sparse buffer for it (hle_nvn.c vpool_init): its unmap drops that, as the HLE's Finalize
        if (!(g_mask & ETR_MK_SPARSE) && xbg_zc_pool_unmap && o->mem) xbg_zc_pool_unmap(p, o->mem, o->size);
        if (nvn_sparse_pool) { ETR_NU(ETR_NU_SPARSE_POOL); nvn_sparse_pool(o, 2); }
        atomic_fetch_add_explicit(&c_vfini, 1, RLX);
    } else if (o->mem && (o->flags & NVN_MEMORY_POOL_FLAGS_PHYSICAL)) { if (nvn_sparse_pool) { ETR_NU(ETR_NU_SPARSE_POOL); nvn_sparse_pool(o, 3); } atomic_fetch_add_explicit(&c_phys_fini, 1, RLX); }
    o->magic = 0;
}
static void *f_pmap(const NVNmemoryPool *p) { CNT(nvnMemoryPoolMap); return ((const pool_t *)p)->mem; }
static void f_pflush(const NVNmemoryPool *p, ptrdiff_t off, size_t n) { CNT(nvnMemoryPoolFlushMappedRange); (void)p; (void)off; (void)n; }   // (route B's wrapper flushes a non-coherent pool of ours)
static NVNbufferAddress f_paddr(const NVNmemoryPool *p) { CNT(nvnMemoryPoolGetBufferAddress); return (NVNbufferAddress)((const pool_t *)p)->mem; }
static size_t f_psize(const NVNmemoryPool *p) { CNT(nvnMemoryPoolGetSize); return (size_t)((const pool_t *)p)->size; }
static NVNmemoryPoolFlags f_pflags(const NVNmemoryPool *p) { CNT(nvnMemoryPoolGetFlags); return (NVNmemoryPoolFlags)((const pool_t *)p)->flags; }
static NVNboolean f_binit(NVNbuffer *buf, const NVNbufferBuilder *b) {
    CNT(nvnBufferInitialize);
    const mk_buf_builder *s = (const mk_buf_builder *)b; mk_buf *o = (mk_buf *)buf;
    if (!s->pool || !s->pool->mem || s->off < 0 || (uint64_t)s->off + s->size > s->pool->size) {
        if (atomic_fetch_add(&c_buf_refused, 1) < 8) LOG(RED "[vkn] create (3.1): BufferInitialize: storage outside its pool (pool=%p off=%#llx size=%#llx)", (void *)s->pool, (long long)s->off, (unsigned long long)s->size);
        return 0;
    }
    if (s->pool->vp && !vhost(s->pool, s->off, s->size)) {   // beyond the host range reserved for a virtual pool
        if (atomic_fetch_add(&c_buf_refused, 1) < 8) LOG(RED "[vkn] create (3.1): BufferInitialize: virtual pool %p has no host range at %#llx+%#llx", (void *)s->pool, (long long)s->off, (unsigned long long)s->size);
        return 0;
    }
    o->pool = s->pool; o->off = s->off; o->size = s->size; o->mem = s->pool->mem + s->off;
    return 1;
}
static void *f_bmap(const NVNbuffer *b) { CNT(nvnBufferMap); return ((const mk_buf *)b)->mem; }
static NVNbufferAddress f_baddr(const NVNbuffer *b) { CNT(nvnBufferGetAddress); return (NVNbufferAddress)((const mk_buf *)b)->mem; }
static size_t f_bsize(const NVNbuffer *b) { CNT(nvnBufferGetSize); return (size_t)((const mk_buf *)b)->size; }
static NVNboolean f_einit(NVNevent *e, const NVNeventBuilder *b) {
    CNT(nvnEventInitialize);
    const ev_builder_t *s = (const ev_builder_t *)b;
    if (!s->pool || !s->pool->mem) { if (atomic_fetch_add(&c_ev_refused, 1) < 8) LOG(RED "[vkn] create (3.1): EventInitialize without storage"); return 0; }
    *(ev_t *)e = (ev_t){MAGIC('E', 'V', 'N', 'T'), (volatile uint32_t *)(s->pool->mem + s->off)};
    return 1;
}

// ---------------------------------------------------------------- the table, install, census
static const struct { const char *name; int group; void *fn; } k_mk[K_N] = {
#define X(n, g, f) {#n, g, (void *)f},
    MK_ENTRIES(X)
#undef X
};
int64_t etr_vkn_make_calls(const char *name) {
    for (int k = 0; k < K_N; k++) if (!strcmp(k_mk[k].name, name)) return (int64_t)atomic_load(&g_ctr[k].n);
    return -1;
}
static int env_int(const char *name, int dflt) { const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : dflt; }
int etr_vkn_make_install(void) {
    static int done; if (done) return g_mask; done = 1;
    const int on = env_int("DM_VK_NATIVE_CREATE", 1);
    int mask = env_int("DM_VK_NATIVE_CREATE_MASK", ETR_MK_ALL) & ETR_MK_ALL;
    if (!(mask & ETR_MK_POOL)) mask &= ~ETR_MK_SPARSE;   // (the sparse part is a piece of our pool functions)
    if (!on || !mask) { LOG("[vkn] create (3.1): DM_VK_NATIVE_CREATE=%d%s: resource creation stays on today's HLE functions", on, on ? " with an empty DM_VK_NATIVE_CREATE_MASK" : ""); return 0; }
    int n = 0, bad = 0;
    for (int k = 0; k < K_N; k++) if (k_mk[k].group & mask) { if (etr_vkn_native(k_mk[k].name, k_mk[k].fn)) bad++; else n++; }
    if (mask & ETR_MK_SPARSE) { if (&dm_nvn_sparse_notr) dm_nvn_sparse_notr = 1; else mask &= ~ETR_MK_SPARSE; }
    g_mask = mask;
    LOG("%s[vkn] create (3.1): DM_VK_NATIVE_CREATE=1 mask %#x: our functions answer %d creation entries (builders %s, textures %s, samplers %s, programs %s, pools %s, buffers / events %s; "
        "virtual pools without the translator's sparse buffers %s)%s; still on the HLE: MapVirtual (its sparse host memory%s); still the translator: physical pools on its "
        "AHardwareBuffer chunks (xbg_zcv_phys_map: route B imports their dma-bufs, 2.13)", bad ? RED : "", mask, n, mask & ETR_MK_BUILD ? "ours" : "HLE", mask & ETR_MK_TEX ? "ours" : "HLE",
        mask & ETR_MK_SAMP ? "ours" : "HLE", mask & ETR_MK_PROG ? "ours" : "HLE", mask & ETR_MK_POOL ? "ours" : "HLE", mask & ETR_MK_BUF ? "ours" : "HLE", mask & ETR_MK_SPARSE ? "yes" : "no",
        bad ? " - some entries refused" : "", mask & ETR_MK_SPARSE ? ", no translator calls" : ", with the translator's sparse buffer ops");
    return mask;
}
typedef struct { _Atomic uint64_t cnt; void *fn; } mk_slot;   // gfx/nvn/hle_nvn.c nvn_slot_t (the counting thunks' table)
extern mk_slot nvn_slot[] __attribute__((weak));
int etr_vkn_entry_hle(const char *name);   // hle_etr_vkn.c: the HLE index of a resolved used entry, -1 = none
int etr_vkn_direct_calls(void) __attribute__((weak));   // [1.1 27.11] hle_etr_vkn_direct.c: the game calls our functions without the thunk
void etr_vkn_make_census(void) {
    if (!g_mask) return;
    static uint64_t last_sum, last_diff[K_N]; static int red_left = 8;
    uint64_t ours[K_N], thunk[K_N], sum = 0, all = 0, all_t = 0, groups[7][2] = {{0}};
    for (int k = 0; k < K_N; k++) {
        ours[k] = (k_mk[k].group & g_mask) ? atomic_load(&g_ctr[k].n) : 0;   // ours first, then the thunk: thunk >= ours always (it counts before calling)
        const int i = &nvn_slot ? etr_vkn_entry_hle(k_mk[k].name) : -1;
        // [1.1 27.11] at DM_VK_NATIVE_DIRECT=1 our entries are not counted by a thunk: the game's calls are ours
        const int direct = (k_mk[k].group & g_mask) && etr_vkn_direct_calls && etr_vkn_direct_calls();
        thunk[k] = i >= 0 && !direct ? atomic_load(&nvn_slot[i].cnt) : ours[k];
        sum += ours[k] * (uint64_t)(k + 1) + thunk[k];
    }
    if (sum == last_sum) return;
    last_sum = sum;
    char b[3000]; int o = 0, red = 0;
    for (int k = 0; k < K_N; k++) {
        if (!(k_mk[k].group & g_mask)) continue;
        all += ours[k]; all_t += thunk[k];
        int gi = 0; while (gi < 6 && !(k_mk[k].group & (1 << gi))) gi++;
        groups[gi][0] += ours[k]; groups[gi][1] += thunk[k];
        const uint64_t diff = thunk[k] > ours[k] ? thunk[k] - ours[k] : 0;
        const int stuck = diff > 64 && diff > last_diff[k];   // in-flight calls make a few; a difference that grows went around us
        last_diff[k] = diff;
        if (stuck) red = 1;
        if ((ours[k] || thunk[k]) && o < (int)sizeof b - 120)
            o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu/%llu%s", o ? ", " : "", k_mk[k].name + 3, (unsigned long long)ours[k], (unsigned long long)thunk[k], stuck ? " (AROUND US)" : "");
    }
    static const char *const gname[6] = {"builders", "textures", "samplers", "programs", "pools", "buffers/events"};
    char g[400]; int og = 0;
    for (int gi = 0; gi < 6; gi++) if (g_mask & (1 << gi)) og += snprintf(g + og, sizeof g - (size_t)og, "%s%s %llu of %llu", og ? ", " : "", gname[gi], (unsigned long long)groups[gi][0], (unsigned long long)groups[gi][1]);
    LOG("%s[vkn] create (3.1): created by our functions %llu of %llu calls (%s); virtual pools %llu (no host range %llu), finalized %llu; physical pools %llu (on the translator's "
        "AHardwareBuffer chunks %llu), finalized %llu; textures in a virtual pool beyond its host range %llu; refused: buffers %llu, events %llu, WriteTexels %llu, SetShaders %llu, "
        "pools without storage %llu; unknown formats %llu", red && red_left > 0 ? RED : "", (unsigned long long)all, (unsigned long long)all_t, g,
        (unsigned long long)atomic_load(&c_vinit), (unsigned long long)atomic_load(&c_vinit_fail), (unsigned long long)atomic_load(&c_vfini), (unsigned long long)atomic_load(&c_pinit_phys),
        (unsigned long long)atomic_load(&c_pinit_phys_ahb), (unsigned long long)atomic_load(&c_phys_fini), (unsigned long long)atomic_load(&c_tex_vbeyond), (unsigned long long)atomic_load(&c_buf_refused),
        (unsigned long long)atomic_load(&c_ev_refused), (unsigned long long)atomic_load(&c_write_bad), (unsigned long long)atomic_load(&c_pset_bad), (unsigned long long)atomic_load(&c_pool_nostore),
        (unsigned long long)atomic_load(&c_size_unknown));
    static int calls; const int every = calls++ % 6 == 0;   // the long line: the first census, once a minute, and whenever a call went around us
    if (every || red) LOG("[vkn] create (3.1) by entry (ours / the thunk's count): %s", b);
    if (red && red_left > 0) red_left--;
}
#endif
