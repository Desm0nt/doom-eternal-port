// [ETERNAL route B] Package 3.4 (docs/NATIVE_PLAN_2026-11-25.md stage 3, row 3.4): the path without NVN. main = main.raw of update v983040.
// DM_VK_NATIVE=1 only; DM_VK_NATIVE=0 / 2 never get here (no flag of the shared files below is ever set there).
// Switch (read once, in route B's boot, before the presenter makes the device):
//   DM_VK_NATIVE_NONVN  a bit mask of the steps (hle_etr_vkn_nonvn.h ETR_NV_*), default 0x1f = all; 0 = everything as before 3.4
//     1 PHYS      the physical pools of the virtual heaps (8 MB pools the sparse heap 0x3396974 makes itself, the pages of virtual pools) go
//                 on OUR memory: Vulkan memory allocated exportable as a dma-buf (KB ADR-09: the kind of memory KGSL treats like an
//                 AHardwareBuffer import), mapped over the pool's storage with its bytes carried over (vkn_pool_create_shared) - the CPU
//                 keeps the engine's address, MapVirtual aliases the same dma-buf into the virtual window (gfx/nvn/nvn_sparse.c phys_share /
//                 vpool_map, as for the translator's chunks), and our VkBuffer over that memory is what draws from virtual pools bind
//                 (hle_etr_vkn_pool.c 2.13 takes it, no import). Until 3.4 these pools lay on the translator's AHardwareBuffer chunks
//                 (xbg_zcv_phys_map, DM_GFX_ZC_VIRTUAL). Needs the device's VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf
//                 (dm_vk_pool_export) and the boot test (vkn_pool_shared_selftest); without them, past the budget
//                 (DM_VK_NATIVE_NONVN_PHYS_MB, default DM_GFX_ZC_VIRTUAL_PHYS_MB or 1024; MemAvailable reserve DM_GFX_ZC_VIRTUAL_RESERVE_MB,
//                 1024) or when an allocation fails: the HLE's memfd (the virtual pages are copies there, draws copy them) - never the
//                 translator.
//     2 ENTRIES   the 58 entries main calls that the HLE still answered at =1 are ours: state objects (25 setters), device (5), queue /
//                 window / sync / EventSignal (16), command memory (6), texture / sampler pool, scratch memory and tiled-cache setters (5),
//                 MapVirtual (its host-memory code through the door nvn_sparse_mapv; no translator part since 3.1's dm_nvn_sparse_notr).
//                 Each writes the same bytes into the game's object as the HLE (gfx/nvn/nvn_obj.h layouts; the host test compares them on
//                 the real hle_nvn.c) and leaves out only what fed the translator (EventSignal's mtl_event_read, WindowInitialize's
//                 mtl_xv_window_tex, EndRecording's xbg_recxl_record, the SetTexturePool / SetSamplerPool records nobody translates).
//                 Command memory: our BeginRecording / EndRecording bookkeeping (the 8-byte BEGIN / END records in the game's command memory,
//                 the handle = the BEGIN record, the game's out-of-memory callback, host segments) - what route B's frame natives
//                 (hle_etr_vkn_frame.c n_begin / n_end) called the HLE for. The fallbacks of our natives (a call on a command buffer that is
//                 none of the 26 context buffers, a sync the HLE fenced) get our counted replacements instead of the HLE functions (the
//                 census names them red; at =1 nobody would execute such a buffer anyway once the translator is gone).
//     4 NOINIT    the translator is not initialised: gfx/vulkan/nvn_vk.c dm_vk_initialize does not call xbg_game_initialize (no translator
//                 threads, warm-up, texture streaming, controls, sparse probe, write-tracking / event-guard fault hooks, sampler setters);
//                 the device stays the presenter's (route B takes it through dm_vk_handles); the adapter's doors into the translator are
//                 counted no-ops (null backend) - dm_vk_xlat_calls.
//     8 NOTHREAD  the nvn-translate thread is never started (hle_nvn.c x_start): a job that still reaches its queue runs in place, counted.
//    16 NODIRTY   page watching (gfx/nvn/nvn_dirty.c) never starts: a range request is refused and counted; route B's dirty-tracker
//                 self-test (hle_etr_vkn_pool.c) is skipped.
// Census (10 s, a line when something moved): "[vkn] no-NVN path (3.4): ... HLE NVN calls since start N, translator thread not started"
// - the HLE calls are the counting thunks' counts (gfx/nvn/nvn_thunks.S: every call of the game passes one) of every entry whose slot is
// not a native function of route B (name lookups of the game's loader, nvnDeviceGetProcAddress, counted apart), each named red.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pool.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_nonvn.h"
#include "hle_etr_vkn_nvnd.h"   // [7.3 3.12] ETR_NU: the census of route B's calls into the HLE NVN code

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// ---------------------------------------------------------------- the doors into the shared files (weak: host tests run without them)
extern int dm_vk_nonvn_noinit __attribute__((weak));                                       // gfx/vulkan/nvn_vk.c
uint64_t dm_vk_xlat_calls(char *out, size_t n) __attribute__((weak));                      // gfx/vulkan/nvn_vk.c
int dm_vk_xlat_off(void) __attribute__((weak));                                            // gfx/vulkan/nvn_vk.c
extern int dm_vk_xlat_inited __attribute__((weak));                                        // [3.4б] gfx/vulkan/nvn_vk.c: xbg_game_initialize ran
extern int dm_nvn_x_nothread __attribute__((weak)), dm_nvn_x_started __attribute__((weak));   // gfx/nvn/hle_nvn.c x_start
extern _Atomic uint64_t dm_nvn_x_jobs_inline __attribute__((weak));
extern int dm_nvn_dirty_off __attribute__((weak)), dm_nvn_dirty_started __attribute__((weak));   // gfx/nvn/nvn_dirty.c
extern _Atomic uint64_t dm_nvn_dirty_refused __attribute__((weak));
extern int (*dm_nvn_phys_map_hook)(const void *, void *, size_t, int *, uint64_t *) __attribute__((weak));   // gfx/nvn/nvn_sparse.c phys_share (7.3б)
extern void (*dm_nvn_phys_unmap_hook)(const void *) __attribute__((weak));
extern int dm_nvn_window_origin __attribute__((weak)), dm_nvn_queue_origin __attribute__((weak)), dm_nvn_depth_mode __attribute__((weak));   // gfx/nvn/nvn_host.c (7.3б)
NVNboolean nvn_sparse_mapv(NVNmemoryPool *p, int n, const NVNmappingRequest *rq) __attribute__((weak));   // gfx/nvn/nvn_sparse.c (3.4; 7.3б)
extern int dm_vk_pool_export __attribute__((weak));                                        // android/vulkan_present.cpp: the dma-buf extensions
// hle_etr_vkn.c (3.4): the entry table
int etr_vkn_entry_info(int k, const char **name, int *hle, int *native);
int etr_vkn_entry_count(void);
void etr_vkn_set_old_hook(void *(*fn)(int k, const char *name));

static int g_mask = -1;   // -1 = boot did not run (not =1)
static int env_int(const char *name, int dflt) { const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : dflt; }
int etr_vkn_nonvn_mask(void) { return g_mask < 0 ? 0 : g_mask; }

int etr_vkn_nonvn_boot(void) {
    if (g_mask >= 0) return g_mask;
    const char *e = getenv("DM_VK_NATIVE_NONVN");
    char *end = NULL; long v = e && *e ? strtol(e, &end, 0) : ETR_NV_ALL;
    if (e && *e && (*end || v < 0 || v > ETR_NV_ALL)) { LOG(RED "[vkn] DM_VK_NATIVE_NONVN=%s: not a mask of 0..%#x: using %#x (all steps)", e, ETR_NV_ALL, ETR_NV_ALL); v = ETR_NV_ALL; }
    g_mask = (int)v;
    if ((g_mask & ETR_NV_NOINIT) && &dm_vk_nonvn_noinit) dm_vk_nonvn_noinit = 1;
    if ((g_mask & ETR_NV_NOINIT) && &dm_vk_xlat_inited && dm_vk_xlat_inited)   // [3.4б 27.11] (С11: the presenter's init ran before this boot)
        LOG(RED "[vkn] no-NVN path (3.4): DM_VK_NATIVE_NONVN bit 4 comes too late: the translator was initialised before route B's boot (xbg_game_initialize ran: the host thread's order)");
    if ((g_mask & ETR_NV_NOTHREAD) && &dm_nvn_x_nothread) dm_nvn_x_nothread = 1;
    if ((g_mask & ETR_NV_NODIRTY) && &dm_nvn_dirty_off) dm_nvn_dirty_off = 1;
    LOG("[vkn] no-NVN path (3.4): DM_VK_NATIVE_NONVN=%#x: physical pools on our memory %s, the HLE's remaining entries ours %s, translator initialised %s, "
        "translation thread %s, page watching %s", g_mask, g_mask & ETR_NV_PHYS ? "yes" : "no (the translator's chunks)", g_mask & ETR_NV_ENTRIES ? "yes" : "no",
        g_mask & ETR_NV_NOINIT ? "NO" : "yes", g_mask & ETR_NV_NOTHREAD ? "never started" : "as before (started on the first job)", g_mask & ETR_NV_NODIRTY ? "never started" : "as before");
    return g_mask;
}

// ---------------------------------------------------------------- physical pools on our memory (ETR_NV_PHYS)
enum { PH_N = 1024 };
static struct { const void *pool; vkn_pool *vp; int taken; } g_ph[PH_N];
static int g_nph; static pthread_mutex_t g_ph_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_phys_on;   // install: the hook is in and the boot test passed
static uint64_t g_phys_budget, g_phys_reserve;
static _Atomic uint64_t c_ph_made, c_ph_refused, c_ph_budget, c_ph_reserve, c_ph_full, c_ph_taken, c_ph_freed, c_ph_live_bytes, c_ph_peak_bytes;
static uint64_t mem_available(void) {
    FILE *f = fopen("/proc/meminfo", "r"); if (!f) return 0;
    char line[128]; unsigned long long kb = 0;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) break;
    fclose(f); return (uint64_t)kb << 10;
}
static int g_phys_kind;   // VKN_SHARED_EXPORT / _AHB: the kind whose boot test passed
static int phys_map(const void *owner, void *p, size_t n, int *fd_out, uint64_t *fd_off) {
    if (!g_phys_on || !owner || !p || !n || !fd_out || !fd_off) return 0;
    const uint64_t live = atomic_load(&c_ph_live_bytes), avail = mem_available();
    if (live + n > g_phys_budget || (avail && avail < n + g_phys_reserve)) {
        const uint64_t k = atomic_fetch_add(live + n > g_phys_budget ? &c_ph_budget : &c_ph_reserve, 1);
        if (k < 4 || !(k & (k - 1))) LOG(RED "[vkn] no-NVN path (3.4): physical pool %p+%#zx stays on the HLE's memfd (ours live %.0f MB, budget %.0f MB, MemAvailable %.0f MB, reserve %.0f MB): "
                                     "its virtual pages are copies", p, n, live / 1048576.0, g_phys_budget / 1048576.0, avail / 1048576.0, g_phys_reserve / 1048576.0);
        return 0;
    }
    pthread_mutex_lock(&g_ph_mu);
    const int full = g_nph >= PH_N;
    pthread_mutex_unlock(&g_ph_mu);
    if (full) { if (!atomic_fetch_add(&c_ph_full, 1)) LOG(RED "[vkn] no-NVN path (3.4): more than %d physical pools: the rest on the HLE's memfd", PH_N); return 0; }
    const char *why = NULL; int fd = -1; uint64_t off = 0;
    vkn_pool *vp = vkn_pool_create_shared(p, n, ~0ull, &fd, &off, &why);
    if (!vp) {
        if (fd >= 0) close(fd);   // (the pool table was full after the move: the storage keeps the dma-buf slice, not shared with the HLE)
        const uint64_t k = atomic_fetch_add(&c_ph_refused, 1);
        if (k < 4 || !(k & (k - 1))) LOG(RED "[vkn] no-NVN path (3.4): physical pool %p+%#zx not on our memory (%s): the HLE's memfd, its virtual pages are copies (%llu refused)", p, n, why, (unsigned long long)k + 1);
        return 0;
    }
    pthread_mutex_lock(&g_ph_mu);
    g_ph[g_nph].pool = owner; g_ph[g_nph].vp = vp; g_ph[g_nph].taken = 0; g_nph++;
    pthread_mutex_unlock(&g_ph_mu);
    const uint64_t lb = atomic_fetch_add(&c_ph_live_bytes, n) + n;
    for (uint64_t pk = atomic_load(&c_ph_peak_bytes); lb > pk && !atomic_compare_exchange_weak(&c_ph_peak_bytes, &pk, lb);) {}
    const uint64_t k = atomic_fetch_add(&c_ph_made, 1);
    if (k < 4) LOG("[vkn] no-NVN path (3.4): physical pool %p+%#zx on our %s memory (Vulkan type %u, arena offset %#llx): virtual pools alias it, draws bind our buffer", p, n,
                   g_phys_kind == VKN_SHARED_AHB ? "AHardwareBuffer" : "exportable", vp->mtype, (unsigned long long)off);
    *fd_out = fd; *fd_off = off;
    return 1;
}
static void phys_unmap(const void *owner) {
    vkn_pool *rel = NULL;
    pthread_mutex_lock(&g_ph_mu);
    for (int i = 0; i < g_nph; i++) if (g_ph[i].pool == owner) {
        atomic_fetch_sub(&c_ph_live_bytes, g_ph[i].vp->size);
        if (!g_ph[i].taken) rel = g_ph[i].vp;   // nobody of route B took it (DM_VK_NATIVE_POOL_VIRT=0): ours to release
        g_ph[i] = g_ph[--g_nph];
        break;
    }
    pthread_mutex_unlock(&g_ph_mu);
    if (rel) vkn_pool_release(rel);
    atomic_fetch_add(&c_ph_freed, 1);
}
vkn_pool *etr_vkn_nonvn_phys_take(const void *pool, const void *cpu, uint64_t size) {
    vkn_pool *r = NULL;
    pthread_mutex_lock(&g_ph_mu);
    for (int i = 0; i < g_nph; i++) if (g_ph[i].pool == pool) { if (!g_ph[i].taken && g_ph[i].vp->cpu == (const uint8_t *)cpu && g_ph[i].vp->size == size) { g_ph[i].taken = 1; r = g_ph[i].vp; } break; }
    pthread_mutex_unlock(&g_ph_mu);
    if (r) atomic_fetch_add(&c_ph_taken, 1);
    return r;
}

// ---------------------------------------------------------------- the entries (ETR_NV_ENTRIES): same bytes as gfx/nvn/hle_nvn.c
#define NV_ENTRIES(X) \
    X(nvnBlendStateSetDefaults, f_bl_defaults) X(nvnBlendStateSetBlendTarget, f_bl_target) X(nvnBlendStateSetBlendFunc, f_bl_func) X(nvnBlendStateSetBlendEquation, f_bl_eq) \
    X(nvnColorStateSetDefaults, f_co_defaults) X(nvnColorStateSetBlendEnable, f_co_blend) X(nvnChannelMaskStateSetDefaults, f_cm_defaults) \
    X(nvnChannelMaskStateSetChannelMask, f_cm_mask) X(nvnPolygonStateSetDefaults, f_po_defaults) X(nvnPolygonStateSetCullFace, f_po_cull) \
    X(nvnPolygonStateSetFrontFace, f_po_front) X(nvnPolygonStateSetPolygonMode, f_po_mode) X(nvnPolygonStateSetPolygonOffsetEnables, f_po_offset) \
    X(nvnDepthStencilStateSetDefaults, f_ds_defaults) X(nvnDepthStencilStateSetDepthTestEnable, f_ds_dt) X(nvnDepthStencilStateSetDepthWriteEnable, f_ds_dw) \
    X(nvnDepthStencilStateSetDepthFunc, f_ds_df) X(nvnDepthStencilStateSetStencilTestEnable, f_ds_st) X(nvnDepthStencilStateSetStencilFunc, f_ds_sf) \
    X(nvnDepthStencilStateSetStencilOp, f_ds_sop) X(nvnVertexAttribStateSetDefaults, f_va_defaults) X(nvnVertexAttribStateSetFormat, f_va_format) \
    X(nvnVertexAttribStateSetStreamIndex, f_va_stream) X(nvnVertexStreamStateSetStride, f_vs_stride) X(nvnVertexStreamStateGetStride, f_vs_getstride) \
    X(nvnDeviceBuilderSetDefaults, f_db_defaults) X(nvnDeviceBuilderSetFlags, f_db_flags) X(nvnDeviceInitialize, f_dev_init) \
    X(nvnDeviceSetWindowOriginMode, f_dev_origin) X(nvnDeviceSetDepthMode, f_dev_depth) \
    X(nvnQueueBuilderSetDefaults, f_qb_defaults) X(nvnQueueBuilderSetDevice, f_qb_dev) X(nvnQueueBuilderSetCommandMemorySize, f_qb_cmd) \
    X(nvnQueueBuilderSetComputeMemorySize, f_qb_comp) X(nvnQueueBuilderSetControlMemorySize, f_qb_ctl) X(nvnQueueBuilderSetCommandFlushThreshold, f_qb_flush) \
    X(nvnQueueInitialize, f_q_init) X(nvnSyncInitialize, f_sync_init) X(nvnEventSignal, f_ev_signal) \
    X(nvnWindowBuilderSetDefaults, f_wb_defaults) X(nvnWindowBuilderSetDevice, f_wb_dev) X(nvnWindowBuilderSetNativeWindow, f_wb_native) \
    X(nvnWindowBuilderSetTextures, f_wb_tex) X(nvnWindowInitialize, f_w_init) X(nvnWindowGetPresentInterval, f_w_getint) X(nvnWindowSetPresentInterval, f_w_setint) \
    X(nvnCommandBufferInitialize, f_cb_init) X(nvnCommandBufferAddCommandMemory, f_cb_addcmd) X(nvnCommandBufferAddControlMemory, f_cb_addctl) \
    X(nvnCommandBufferSetMemoryCallback, f_cb_setcb) X(nvnCommandBufferSetMemoryCallbackData, f_cb_setcbdata) X(nvnCommandBufferIsRecording, f_cb_isrec) \
    X(nvnCommandBufferSetTexturePool, f_cb_texpool) X(nvnCommandBufferSetSamplerPool, f_cb_samppool) X(nvnCommandBufferSetShaderScratchMemory, f_cb_scratch) \
    X(nvnCommandBufferSetTiledCacheAction, f_cb_tcaction) X(nvnCommandBufferSetTiledCacheTileSize, f_cb_tcsize) X(nvnMemoryPoolMapVirtual, f_mapv)
enum {
#define X(n, f) K_##n,
    NV_ENTRIES(X)
#undef X
    K_N
};
typedef struct { _Atomic uint64_t n; char pad[56]; } nv_ctr;
static nv_ctr g_ctr[K_N];
#define CNT(e) atomic_fetch_add_explicit(&g_ctr[K_##e].n, 1, RLX)
#define B(x) ((x) & 0xff)   // (hle_nvn.c: Switch callers pass booleans in the low 8 bits only)
#define ST(T, x) ((T *)(x))
static _Atomic uint64_t c_mapv_nodoor, c_rec_begin_twice, c_hostseg, c_cmd_nostore, c_wtex_n, c_cmd_nomem;

// state objects
static void f_bl_defaults(NVNblendState *s) { CNT(nvnBlendStateSetDefaults); *ST(blend_st, s) = (blend_st){0, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD}; }
static void f_bl_target(NVNblendState *s, int t) { CNT(nvnBlendStateSetBlendTarget); ST(blend_st, s)->target = t; }
static void f_bl_func(NVNblendState *s, NVNblendFunc sr, NVNblendFunc dr, NVNblendFunc sa, NVNblendFunc da) {
    CNT(nvnBlendStateSetBlendFunc); blend_st *o = ST(blend_st, s); o->src_rgb = sr; o->dst_rgb = dr; o->src_a = sa; o->dst_a = da;
}
static void f_bl_eq(NVNblendState *s, NVNblendEquation er, NVNblendEquation ea) { CNT(nvnBlendStateSetBlendEquation); ST(blend_st, s)->eq_rgb = er; ST(blend_st, s)->eq_a = ea; }
static void f_co_defaults(NVNcolorState *s) { CNT(nvnColorStateSetDefaults); *ST(color_st, s) = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; }
static void f_co_blend(NVNcolorState *s, int i, uint32_t en) {
    CNT(nvnColorStateSetBlendEnable); color_st *o = ST(color_st, s); if (i < 0 || i > 7) return;
    o->blend_en = B(en) ? (o->blend_en | 1u << i) : (o->blend_en & ~(1u << i));
}
static void f_cm_defaults(NVNchannelMaskState *s) { CNT(nvnChannelMaskStateSetDefaults); ST(chmask_st, s)->mask = 0xffffffffu; }
static void f_cm_mask(NVNchannelMaskState *s, int i, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    CNT(nvnChannelMaskStateSetChannelMask); if (i < 0 || i > 7) return;
    const uint32_t m = (B(r) ? 1 : 0) | (B(g) ? 2 : 0) | (B(b) ? 4 : 0) | (B(a) ? 8 : 0);
    chmask_st *o = ST(chmask_st, s); o->mask = (o->mask & ~(0xfu << (4 * i))) | m << (4 * i);
}
static void f_po_defaults(NVNpolygonState *s) { CNT(nvnPolygonStateSetDefaults); *ST(poly_st, s) = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0}; }
static void f_po_cull(NVNpolygonState *s, NVNface f) { CNT(nvnPolygonStateSetCullFace); ST(poly_st, s)->cull = f; }
static void f_po_front(NVNpolygonState *s, NVNfrontFace f) { CNT(nvnPolygonStateSetFrontFace); ST(poly_st, s)->front = f; }
static void f_po_mode(NVNpolygonState *s, NVNpolygonMode m) { CNT(nvnPolygonStateSetPolygonMode); ST(poly_st, s)->mode = m; }
static void f_po_offset(NVNpolygonState *s, int e) { CNT(nvnPolygonStateSetPolygonOffsetEnables); ST(poly_st, s)->offset_en = e; }
static void f_ds_defaults(NVNdepthStencilState *s) {
    CNT(nvnDepthStencilStateSetDefaults);
    *ST(ds_st, s) = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS,
                            NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP};
}
static void f_ds_dt(NVNdepthStencilState *s, uint32_t e) { CNT(nvnDepthStencilStateSetDepthTestEnable); ST(ds_st, s)->dt = B(e) != 0; }
static void f_ds_dw(NVNdepthStencilState *s, uint32_t e) { CNT(nvnDepthStencilStateSetDepthWriteEnable); ST(ds_st, s)->dw = B(e) != 0; }
static void f_ds_df(NVNdepthStencilState *s, NVNdepthFunc f) { CNT(nvnDepthStencilStateSetDepthFunc); ST(ds_st, s)->df = f; }
static void f_ds_st(NVNdepthStencilState *s, uint32_t e) { CNT(nvnDepthStencilStateSetStencilTestEnable); ST(ds_st, s)->st = B(e) != 0; }
static void f_ds_sf(NVNdepthStencilState *s, NVNface f, NVNstencilFunc fn) {
    CNT(nvnDepthStencilStateSetStencilFunc); ds_st *o = ST(ds_st, s); if (f & NVN_FACE_FRONT) o->sf_f = fn; if (f & NVN_FACE_BACK) o->sf_b = fn;
}
static void f_ds_sop(NVNdepthStencilState *s, NVNface f, NVNstencilOp fail, NVNstencilOp zfail, NVNstencilOp zpass) {
    CNT(nvnDepthStencilStateSetStencilOp); ds_st *o = ST(ds_st, s);
    if (f & NVN_FACE_FRONT) { o->fail_f = fail; o->zfail_f = zfail; o->zpass_f = zpass; }
    if (f & NVN_FACE_BACK) { o->fail_b = fail; o->zfail_b = zfail; o->zpass_b = zpass; }
}
static void f_va_defaults(NVNvertexAttribState *s) { CNT(nvnVertexAttribStateSetDefaults); *ST(va_st, s) = (va_st){0, 0, 0}; }
static void f_va_format(NVNvertexAttribState *s, NVNformat f, ptrdiff_t off) {
    CNT(nvnVertexAttribStateSetFormat);
    if (off < 0 || off >= (1 << 19)) LOG(RED "[vkn] no-NVN path (3.4): VertexAttribStateSetFormat offset %td is beyond the packed range", off);
    ST(va_st, s)->fmt = f; ST(va_st, s)->offset = (uint32_t)off;
}
static void f_va_stream(NVNvertexAttribState *s, int i) { CNT(nvnVertexAttribStateSetStreamIndex); ST(va_st, s)->stream = i; }
static void f_vs_stride(NVNvertexStreamState *s, ptrdiff_t st) { CNT(nvnVertexStreamStateSetStride); ST(vs_st, s)->stride = (uint32_t)st; }
static ptrdiff_t f_vs_getstride(const NVNvertexStreamState *s) { CNT(nvnVertexStreamStateGetStride); return (ptrdiff_t)((const vs_st *)s)->stride; }

// device
static void f_db_defaults(NVNdeviceBuilder *b) { CNT(nvnDeviceBuilderSetDefaults); memset(b, 0, sizeof(dev_builder_t)); }
static void f_db_flags(NVNdeviceBuilder *b, int f) { CNT(nvnDeviceBuilderSetFlags); ((dev_builder_t *)b)->flags = f; }
static NVNboolean f_dev_init(NVNdevice *d, const NVNdeviceBuilder *b) {
    CNT(nvnDeviceInitialize);
    dev_t_ *o = (dev_t_ *)d; memset(o, 0, sizeof *o);
    o->magic = MAGIC('D', 'E', 'V', 0); o->flags = ((const dev_builder_t *)b)->flags;
    LOG("[vkn] no-NVN path (3.4): DeviceInitialize %p flags %#x (ours; the Vulkan device is the presenter's, route B's since boot)", (void *)d, o->flags);
    return 1;
}
static void f_dev_origin(NVNdevice *d, NVNwindowOriginMode m) {
    CNT(nvnDeviceSetWindowOriginMode); ((dev_t_ *)d)->origin = m; if (&dm_nvn_window_origin) dm_nvn_window_origin = (int)m;
    LOG("[vkn] no-NVN path (3.4): window origin %s", m ? "UPPER_LEFT (as D3D / Vulkan)" : "LOWER_LEFT (GL)");
}
static void f_dev_depth(NVNdevice *d, NVNdepthMode m) {
    CNT(nvnDeviceSetDepthMode); ((dev_t_ *)d)->depth_mode = m; if (&dm_nvn_depth_mode) dm_nvn_depth_mode = (int)m;
    LOG("[vkn] no-NVN path (3.4): depth mode %s", m ? "NEAR_IS_ZERO (as D3D / Vulkan)" : "NEAR_IS_MINUS_W (GL)");
}

// queue, sync, event, window
#define QB(b) ((queue_builder_t *)(b))
static void f_qb_defaults(NVNqueueBuilder *b) {
    CNT(nvnQueueBuilderSetDefaults);
    NVNdevice *dev = QB(b)->dev; memset(b, 0, sizeof(queue_builder_t)); QB(b)->dev = dev;
    QB(b)->cmd_sz = 65536; QB(b)->comp_sz = 262144; QB(b)->ctl_sz = 16384; QB(b)->flush = 4096;
}
static void f_qb_dev(NVNqueueBuilder *b, NVNdevice *d) { CNT(nvnQueueBuilderSetDevice); QB(b)->dev = d; }
static void f_qb_cmd(NVNqueueBuilder *b, size_t n) { CNT(nvnQueueBuilderSetCommandMemorySize); QB(b)->cmd_sz = n; }
static void f_qb_comp(NVNqueueBuilder *b, size_t n) { CNT(nvnQueueBuilderSetComputeMemorySize); QB(b)->comp_sz = n; }
static void f_qb_ctl(NVNqueueBuilder *b, size_t n) { CNT(nvnQueueBuilderSetControlMemorySize); QB(b)->ctl_sz = n; }
static void f_qb_flush(NVNqueueBuilder *b, size_t n) { CNT(nvnQueueBuilderSetCommandFlushThreshold); QB(b)->flush = n; }
static NVNboolean f_q_init(NVNqueue *q, const NVNqueueBuilder *b) {
    CNT(nvnQueueInitialize);
    *(queue_t *)q = (queue_t){MAGIC('Q', 'U', 'E', 'U'), ((const queue_builder_t *)b)->dev, 0};
    // NVN latches the raster flip (window origin) at queue init (hle_nvn.c, nxnative g_queue_origin_ll)
    const dev_t_ *dv = (const dev_t_ *)((const queue_builder_t *)b)->dev;
    const int origin = dv ? (int)dv->origin : &dm_nvn_window_origin ? dm_nvn_window_origin : 0;
    if (&dm_nvn_queue_origin) dm_nvn_queue_origin = origin;
    LOG("[vkn] no-NVN path (3.4): QueueInitialize %p: window origin at queue init %s", (void *)q, origin ? "UPPER_LEFT" : "LOWER_LEFT");
    return 1;
}
static NVNboolean f_sync_init(NVNsync *s, NVNdevice *d) { CNT(nvnSyncInitialize); (void)d; *(sync_t *)s = (sync_t){MAGIC('S', 'Y', 'N', 'C'), 0, 0}; return 1; }
static void f_ev_signal(NVNevent *e, NVNeventSignalMode m, uint32_t v) {   // (the HLE first published the translator's deferred GPU signal: mtl_event_read)
    CNT(nvnEventSignal); const ev_t *o = (const ev_t *)e;
    if (m == NVN_EVENT_SIGNAL_MODE_ADD) *o->val += v; else *o->val = v;
}
#define WB(b) ((win_builder_t *)(b))
static void f_wb_defaults(NVNwindowBuilder *b) { CNT(nvnWindowBuilderSetDefaults); NVNdevice *dev = WB(b)->dev; memset(b, 0, sizeof(win_builder_t)); WB(b)->dev = dev; WB(b)->interval = 1; }
static void f_wb_dev(NVNwindowBuilder *b, NVNdevice *d) { CNT(nvnWindowBuilderSetDevice); WB(b)->dev = d; }
static void f_wb_native(NVNwindowBuilder *b, NVNnativeWindow w) { CNT(nvnWindowBuilderSetNativeWindow); WB(b)->native = w; }
static void f_wb_tex(NVNwindowBuilder *b, int n, NVNtexture *const *t) {
    CNT(nvnWindowBuilderSetTextures);
    if (n < 0 || n > 4) { LOG(RED "[vkn] no-NVN path (3.4): WindowBuilderSetTextures with %d textures", n); n = n < 0 ? 0 : 4; }
    WB(b)->ntex = n; for (int i = 0; i < n; i++) WB(b)->tex[i] = t[i];
}
static NVNboolean f_w_init(NVNwindow *w, const NVNwindowBuilder *b) {   // (the HLE also told the translator its window textures: mtl_xv_window_tex)
    CNT(nvnWindowInitialize);
    const win_builder_t *s = (const win_builder_t *)b; win_t *o = (win_t *)w;
    memset(o, 0, sizeof *o); o->magic = MAGIC('W', 'I', 'N', 'D'); o->native = s->native; o->ntex = s->ntex; o->interval = s->interval;
    memcpy(o->tex, s->tex, sizeof o->tex);
    const tex_t *t0 = o->ntex ? (const tex_t *)o->tex[0] : NULL;
    LOG("[vkn] no-NVN path (3.4): WindowInitialize: %d textures, interval %d, first %dx%d format %#x", o->ntex, o->interval, t0 ? (int)t0->d.width : 0, t0 ? (int)t0->d.height : 0, t0 ? t0->d.format : 0);
    return 1;
}
static int f_w_getint(const NVNwindow *w) { CNT(nvnWindowGetPresentInterval); return ((const win_t *)w)->interval; }
static void f_w_setint(NVNwindow *w, int v) {
    CNT(nvnWindowSetPresentInterval);
    if (((win_t *)w)->interval != v) LOG("[vkn] no-NVN path (3.4): the game sets the present interval %d -> %d", ((win_t *)w)->interval, v);
    ((win_t *)w)->interval = v;
}

// command memory: the HLE's bookkeeping (hle_nvn.c cmd_new_segment / cmd_alloc / BeginRecording / EndRecording), no other records
#define CB(c) ((cmd_t *)(c))
static int g_nocmd;   // [7.3] DM_VK_NATIVE_NVNDIRECT bit 2, set once at install (nvnd's boot ran in etr_vkn_boot, before any guest thread)
enum { OP_RES = 24, HOSTSEG_SZ = 1 << 20, HOSTSEG_MAX = 64 };
static void put_hdr(uint8_t *p, uint32_t op, uint32_t size) { op_hdr h = {op, size}; memcpy(p, &h, sizeof h); }
static uint8_t *align8(uint8_t *p) { return (uint8_t *)(((uintptr_t)p + 7) & ~(uintptr_t)7); }
static void cmd_new_segment(cmd_t *o, uint8_t *mem, size_t n) {
    uint8_t *start = align8(mem), *end = mem + n;
    if (o->recording && o->cur) { put_hdr(o->cur, OP_JUMP, 16); memcpy(o->cur + 8, &start, 8); }
    o->cur = start; o->end = end;
#ifdef DM_GAME_DOOM
    o->seg = start;
#endif
}
// the game's own command memory ran out and its callback found none (AddCommandMemory with no pool): a host segment, kept 1 s
static struct { uint8_t *mem; uint64_t ns; int busy; } g_hseg[HOSTSEG_MAX];
static pthread_mutex_t g_hseg_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t nv_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint8_t *hostseg_take(void) {
    const uint64_t now = nv_now_ns(); uint8_t *m = NULL;
    pthread_mutex_lock(&g_hseg_mu);
    for (int i = 0; i < HOSTSEG_MAX; i++) if (g_hseg[i].busy && now - g_hseg[i].ns > 1000000000ull) g_hseg[i].busy = 0;
    for (int i = 0; i < HOSTSEG_MAX && !m; i++) if (!g_hseg[i].busy) {
        if (!g_hseg[i].mem) g_hseg[i].mem = (uint8_t *)malloc(HOSTSEG_SZ);
        if (g_hseg[i].mem) { g_hseg[i].busy = 1; g_hseg[i].ns = now; m = g_hseg[i].mem; }
    }
    pthread_mutex_unlock(&g_hseg_mu);
    if (!m) die("[vkn] no-NVN path (3.4): command memory: the game's pool is empty and all %d host segments are in use (1 s)", HOSTSEG_MAX);
    const uint64_t k = atomic_fetch_add(&c_hostseg, 1);
    if (!k || !((k + 1) & 255)) LOG("[vkn] no-NVN path (3.4): the game's command memory pool is empty: a host segment (%llu so far)", (unsigned long long)k + 1);
    return m;
}
static uint8_t *cmd_alloc(cmd_t *o, uint32_t size) {
    size = (size + 7) & ~7u;
    for (int tries = 0; !o->cur || o->cur + size + OP_RES > o->end; tries++) {
        // (the HLE died here; we only keep 16 bytes a recording, so a host segment is a safe answer to a buffer with no memory / no callback)
        if (!o->cb || tries == 2) { if (!atomic_fetch_add(&c_cmd_nomem, 1)) LOG(RED "[vkn] no-NVN path (3.4): command buffer %p: no command memory and %s: a host segment", (void *)o, o->cb ? "the callback gave none" : "no callback");
                                    cmd_new_segment(o, hostseg_take(), HOSTSEG_SZ); break; }
        o->cb((NVNcommandBuffer *)o, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, size + OP_RES, o->cb_data);
    }
    uint8_t *p = o->cur; o->cur += size; put_hdr(p, 0, size); return p;
}
static NVNboolean f_cb_init(NVNcommandBuffer *c, NVNdevice *d) { CNT(nvnCommandBufferInitialize); memset(c, 0, sizeof(cmd_t)); CB(c)->magic = MAGIC('C', 'M', 'D', 'B'); CB(c)->dev = d; return 1; }
static void f_cb_addcmd(NVNcommandBuffer *c, const NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    CNT(nvnCommandBufferAddCommandMemory);
    const pool_t *pl = (const pool_t *)p;
    if (g_nocmd) { CB(c)->cur = pl && pl->mem ? pl->mem + off : NULL; CB(c)->end = CB(c)->cur ? CB(c)->cur + n : NULL; return; }   // [7.3] kept, never written (no host segment)
    if (!pl || n < 64) { cmd_new_segment(CB(c), hostseg_take(), HOSTSEG_SZ); return; }
    if (!pl->mem) { if (!atomic_fetch_add(&c_cmd_nostore, 1)) LOG(RED "[vkn] no-NVN path (3.4): AddCommandMemory: the pool has no CPU storage"); return; }
    cmd_new_segment(CB(c), pl->mem + off, n);
}
static void f_cb_addctl(NVNcommandBuffer *c, void *m, size_t n) { CNT(nvnCommandBufferAddControlMemory); (void)c; (void)m; (void)n; }
static void f_cb_setcb(NVNcommandBuffer *c, PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC cb) { CNT(nvnCommandBufferSetMemoryCallback); CB(c)->cb = cb; }
static void f_cb_setcbdata(NVNcommandBuffer *c, void *d) { CNT(nvnCommandBufferSetMemoryCallbackData); CB(c)->cb_data = d; }
static NVNboolean f_cb_isrec(const NVNcommandBuffer *c) { CNT(nvnCommandBufferIsRecording); return ((const cmd_t *)c)->recording != 0; }
// [7.3 3.12] DM_VK_NATIVE_NVNDIRECT bit 2 (hle_etr_vkn_nvnd.c, default on): nothing goes into the game's command memory. The engine reads a
// command buffer back only through IsRecording (ours: the `recording` word) and hands the handle of EndRecording to QueueSubmitCommands (ours:
// hle_etr_vkn_frame.c matches it against the handle it kept); no getter of the command memory (GetCommandMemoryUsed / Free ...) is among the
// 180 entries main calls. So the 16 bytes a recording (BEGIN / END records, a JUMP at a new segment) and the out-of-memory callback they
// fed are gone; the handle is a number of ours (high bit set: never an address), unique per recording. 0 = the records as before (3.4).

static _Atomic uint64_t g_tok, c_tok;
int etr_vkn_nvnd_mask(void) __attribute__((weak));   // hle_etr_vkn_nvnd.c
static void nv_begin(NVNcommandBuffer *c) {   // what route B's BeginRecording called the HLE for
    cmd_t *o = CB(c);
    if (o->recording && !atomic_fetch_add(&c_rec_begin_twice, 1)) LOG(RED "[vkn] no-NVN path (3.4): BeginRecording on a recording command buffer %p", (void *)c);
    o->recording = 1;
    if (g_nocmd) { o->begin = (uint8_t *)(uintptr_t)(0x8000000000000000ull | (atomic_fetch_add_explicit(&g_tok, 1, RLX) + 1)); atomic_fetch_add_explicit(&c_tok, 1, RLX); return; }   // [7.3]
    uint8_t *p = cmd_alloc(o, 8); put_hdr(p, OP_BEGIN, 8); o->begin = p;
}
static NVNcommandHandle nv_end(NVNcommandBuffer *c) {   // (the HLE also pre-translated the handle: xbg_recxl_record)
    cmd_t *o = CB(c);
    if (!g_nocmd) { uint8_t *p = cmd_alloc(o, 8); put_hdr(p, OP_END, 8); }   // [7.3] no record at bit 2
    o->recording = 0;
    return (NVNcommandHandle)o->begin;
}
uint64_t etr_vkn_nonvn_cmd_tokens(void);   // [7.3] the census (hle_etr_vkn_nvnd.c): recordings named by a number of ours
uint64_t etr_vkn_nonvn_cmd_tokens(void) { return atomic_load_explicit(&c_tok, RLX); }
// pool / tile setters: the HLE recorded the texture / sampler pool for the translator (route B binds its heap set at BeginRecording) and
// ignored the rest (Vulkan has no scratch memory to give; the tile policy is the pass module's)
static _Atomic uint64_t c_texpool, c_samppool;
static void f_cb_texpool(NVNcommandBuffer *c, const NVNtexturePool *p) { CNT(nvnCommandBufferSetTexturePool); (void)c; (void)p; atomic_fetch_add_explicit(&c_texpool, 1, RLX); }
static void f_cb_samppool(NVNcommandBuffer *c, const NVNsamplerPool *p) { CNT(nvnCommandBufferSetSamplerPool); (void)c; (void)p; atomic_fetch_add_explicit(&c_samppool, 1, RLX); }
static void f_cb_scratch(NVNcommandBuffer *c, const NVNmemoryPool *p, ptrdiff_t off, size_t n) { CNT(nvnCommandBufferSetShaderScratchMemory); (void)c; (void)p; (void)off; (void)n; }
static void f_cb_tcaction(NVNcommandBuffer *c, NVNtiledCacheAction a) { CNT(nvnCommandBufferSetTiledCacheAction); (void)c; (void)a; }
static void f_cb_tcsize(NVNcommandBuffer *c, int w, int h) { CNT(nvnCommandBufferSetTiledCacheTileSize); (void)c; (void)w; (void)h; }
static NVNboolean f_mapv(NVNmemoryPool *p, int n, const NVNmappingRequest *rq) {   // its host memory: the HLE's code through its door
    CNT(nvnMemoryPoolMapVirtual);
    if (!nvn_sparse_mapv) { if (!atomic_fetch_add(&c_mapv_nodoor, 1)) LOG(RED "[vkn] no-NVN path (3.4): MapVirtual: no host-memory door (nvn_sparse_mapv): not mapped"); return 0; }
    ETR_NU(ETR_NU_MAPV);   // [7.3]
    return nvn_sparse_mapv(p, n, rq);
}

static const struct { const char *name; void *fn; } k_nv[K_N] = {
#define X(n, f) {#n, (void *)f},
    NV_ENTRIES(X)
#undef X
};
void *etr_vkn_nonvn_fn(const char *name) {
    for (int k = 0; k < K_N; k++) if (!strcmp(k_nv[k].name, name)) return k_nv[k].fn;
    if (!strcmp(name, "nvnCommandBufferBeginRecording")) return (void *)nv_begin;   // (the bookkeeping inside route B's own natives)
    if (!strcmp(name, "nvnCommandBufferEndRecording")) return (void *)nv_end;
    return NULL;
}

// ---------------------------------------------------------------- the fallbacks of our natives (ETR_NV_ENTRIES)
enum { FB_MAX = 256 };
static _Atomic uint64_t g_fb[FB_MAX];
static const char *g_fb_name[FB_MAX];
static void fb_sink(void) {}   // a void entry's fallback: nothing (the HLE recorded it for a translator that no longer exists)
static NVNsyncWaitResult fb_wait(const NVNsync *s, uint64_t t) { (void)s; (void)t; return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }   // (a sync no recording of ours fenced)
void *etr_vkn_nonvn_old(int k, const char *name) {
    if (!(etr_vkn_nonvn_mask() & ETR_NV_ENTRIES) || !name) return NULL;
    if (!strcmp(name, "nvnCommandBufferBeginRecording")) return (void *)nv_begin;
    if (!strcmp(name, "nvnCommandBufferEndRecording")) return (void *)nv_end;
    if (k >= 0 && k < FB_MAX) {
        if (!g_fb_name[k]) g_fb_name[k] = name;
        if (!atomic_fetch_add_explicit(&g_fb[k], 1, RLX)) LOG(RED "[vkn] no-NVN path (3.4): %s fell back to the HLE (a command buffer / sync outside route B's recordings): our counted replacement, nothing recorded", name);
    }
    if (!strcmp(name, "nvnSyncWait")) return (void *)fb_wait;
    return (void *)fb_sink;   // every other fallback name of route B's natives returns void
}
uint64_t etr_vkn_nonvn_fallbacks(const char *name) { uint64_t s = 0; for (int k = 0; k < FB_MAX; k++) if (g_fb_name[k] && !strcmp(g_fb_name[k], name)) s += atomic_load(&g_fb[k]); return s; }

// ---------------------------------------------------------------- install
int etr_vkn_nonvn_install(void) {
    static int done; if (done) return etr_vkn_nonvn_mask(); done = 1;
    const int mask = etr_vkn_nonvn_boot();
    int n = 0, bad = 0;
    g_nocmd = (mask & ETR_NV_ENTRIES) && etr_vkn_nvnd_mask && (etr_vkn_nvnd_mask() & 2);   // [7.3] (before the game resolves names: no recording yet)
    if (mask & ETR_NV_ENTRIES) {
        for (int k = 0; k < K_N; k++) { if (etr_vkn_native(k_nv[k].name, k_nv[k].fn)) bad++; else n++; }
        etr_vkn_set_old_hook(etr_vkn_nonvn_old);
    }
    char phys[700] = "off (DM_VK_NATIVE_NONVN bit 1 clear: the translator's chunks as before)";
    if (mask & ETR_NV_PHYS) {
        const char *why = NULL;
        const uint64_t zc = (uint64_t)env_int("DM_GFX_ZC_VIRTUAL_PHYS_MB", 1024);
        g_phys_budget = (uint64_t)env_int("DM_VK_NATIVE_NONVN_PHYS_MB", (int)zc) << 20; g_phys_reserve = (uint64_t)env_int("DM_GFX_ZC_VIRTUAL_RESERVE_MB", 1024) << 20;
        // the kind: exportable Vulkan memory where the device has the dma-buf extensions and its boot test passes (KB ADR-09), else an
        // AHardwareBuffer (the old path's own kind, mandatory on Android Vulkan: stock Qualcomm / Mali without dma-buf export), else memfd.
        // DM_VK_NATIVE_NONVN_KIND: 0 auto (default), 1 export only, 2 AHardwareBuffer only.
        const int want = etr_vkn_pol_int(VKN_RB_NONVN_KIND, "DM_VK_NATIVE_NONVN_KIND", 0);   /* [4.1] */ char ewhy[160] = "", awhy[160] = "";
        const uint64_t arena = (uint64_t)env_int("DM_VK_NATIVE_NONVN_ARENA_MB", 128) << 20; const int join = env_int("DM_VK_NATIVE_NONVN_JOIN", 1) != 0;
        int kind = 0;
        if (!&dm_nvn_phys_map_hook || !&dm_nvn_phys_unmap_hook) snprintf(ewhy, sizeof ewhy, "no hook in gfx/nvn/nvn_sparse.c");
        else {
            if (want != 2) { if (!(&dm_vk_pool_export && dm_vk_pool_export > 0)) snprintf(ewhy, sizeof ewhy, "no VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf on the device");
                             else if (vkn_pool_shared_selftest(VKN_SHARED_EXPORT, &why)) snprintf(ewhy, sizeof ewhy, "boot test: %s", why); else kind = VKN_SHARED_EXPORT; }
            if (!kind && want != 1) { if (vkn_pool_shared_selftest(VKN_SHARED_AHB, &why)) snprintf(awhy, sizeof awhy, "boot test: %s", why); else kind = VKN_SHARED_AHB; }
        }
        if (!kind) snprintf(phys, sizeof phys, RED "OFF (export: %s; AHardwareBuffer: %s): on the HLE's memfd, draws from virtual pools copy", ewhy[0] ? ewhy : "not tried", awhy[0] ? awhy : "not tried");
        else {
            g_phys_kind = kind; vkn_pool_shared_config(kind, arena); vkn_vpool_set_join(join);
            g_phys_on = 1; dm_nvn_phys_map_hook = phys_map; dm_nvn_phys_unmap_hook = phys_unmap;
            snprintf(phys, sizeof phys, "on our %s memory%s%s%s (boot test passed: two neighbouring slices of one arena, carried bytes, a second mapping at the slice's offset, a second buffer, "
                     "GPU fill); arenas of %llu MB (DM_VK_NATIVE_NONVN_ARENA_MB), runs over neighbours joined %s; budget %llu MB, reserve %llu MB",
                     kind == VKN_SHARED_AHB ? "AHardwareBuffer" : "exportable (dma-buf)", ewhy[0] ? " (export refused: " : "", ewhy, ewhy[0] ? ")" : "",
                     (unsigned long long)(arena >> 20), join ? "yes" : "no", (unsigned long long)(g_phys_budget >> 20), (unsigned long long)(g_phys_reserve >> 20));
        }
    }
    LOG("%s[vkn] no-NVN path (3.4): DM_VK_NATIVE_NONVN=%#x: %d of the HLE's remaining entries answered by our functions%s, fallbacks %s; physical pools %s",
        bad ? RED : "", mask, n, bad ? " (some refused)" : "", mask & ETR_NV_ENTRIES ? "ours (counted)" : "the HLE's", phys);
    return mask;
}

// ---------------------------------------------------------------- census
typedef struct { _Atomic uint64_t cnt; void *fn; } nv_slot;   // gfx/nvn/hle_nvn.c nvn_slot_t (the counting thunks' table)
extern nv_slot nvn_slot[] __attribute__((weak));
extern const char *nvn_names[] __attribute__((weak));
enum { NFUNC = 523 };   // gfx/nvn/nvn_count.h NVN_NFUNC
void etr_vkn_nonvn_census(void) {
    if (g_mask < 0) return;
    static uint64_t last_sig; static int lines;
    // the slots whose implementation is ours (used entries with a native at =1)
    static uint8_t native[NFUNC]; static int native_n = -1;
    if (native_n < 0 || lines < 3) {
        native_n = 0; memset(native, 0, sizeof native);
        for (int k = 0, e = etr_vkn_entry_count(); k < e; k++) { const char *nm; int hle = -1, nat = 0; if (etr_vkn_entry_info(k, &nm, &hle, &nat) == 0 && nat && hle >= 0 && hle < NFUNC) { native[hle] = 1; native_n++; } }
    }
    uint64_t hle_calls = 0, lookups = 0, sig = 0; char hl[900]; int ho = 0, hn = 0; hl[0] = 0;
    if (&nvn_slot) for (int i = 0; i < NFUNC; i++) {
        const uint64_t c = atomic_load_explicit(&nvn_slot[i].cnt, RLX); if (!c || native[i]) continue;
        const char *nm = &nvn_names && nvn_names[i] ? nvn_names[i] : "?";
        if (!strcmp(nm, "nvnDeviceGetProcAddress") || !strcmp(nm, "nvnBootstrapLoader")) { lookups += c; continue; }
        hle_calls += c; sig += c * (uint64_t)(i + 1);
        if (ho < (int)sizeof hl - 80 && hn++ < 24) ho += snprintf(hl + ho, sizeof hl - (size_t)ho, "%s%s %llu", ho ? ", " : "", nm + 3, (unsigned long long)c);
    }
    uint64_t fb = 0; char fl[600]; int fo = 0; fl[0] = 0;
    for (int k = 0; k < FB_MAX; k++) { const uint64_t c = atomic_load(&g_fb[k]); if (!c) continue; fb += c; if (fo < (int)sizeof fl - 80) fo += snprintf(fl + fo, sizeof fl - (size_t)fo, "%s%s %llu", fo ? ", " : "", g_fb_name[k] ? g_fb_name[k] + 3 : "?", (unsigned long long)c); }
    char xl[600] = ""; const uint64_t xc = dm_vk_xlat_calls ? dm_vk_xlat_calls(xl, sizeof xl) : 0;
    const int noinit = dm_vk_xlat_off ? dm_vk_xlat_off() : 0, started = &dm_nvn_x_started ? dm_nvn_x_started : 0, dstart = &dm_nvn_dirty_started ? dm_nvn_dirty_started : 0;
    const uint64_t jobs = &dm_nvn_x_jobs_inline ? atomic_load(&dm_nvn_x_jobs_inline) : 0, drefused = &dm_nvn_dirty_refused ? atomic_load(&dm_nvn_dirty_refused) : 0;
    vkn_pool_stats ps; vkn_pool_stats_get(&ps);
    uint64_t ours = 0; for (int k = 0; k < K_N; k++) ours += atomic_load(&g_ctr[k].n);
    sig += fb * 7 + xc * 11 + jobs * 13 + drefused * 17 + (uint64_t)started * 19 + (uint64_t)dstart * 23 + ps.shared_made * 29 + ps.shared_refused * 31 + atomic_load(&c_ph_budget) * 37 +
           atomic_load(&c_ph_refused) * 41 + ps.shared * 43 + (uint64_t)native_n * 47 + (uint64_t)(&dm_vk_xlat_inited ? dm_vk_xlat_inited : 0) * 53;
    if (sig == last_sig && lines) return;
    last_sig = sig; lines++;
    const int inited = &dm_vk_xlat_inited ? dm_vk_xlat_inited : 0;   // [3.4б 27.11] the translator's own state (xbg_game_initialize ran), not only the adapter's flag
    const int red = hle_calls || fb || xc || started || jobs || dstart || inited || (noinit == 0 && (g_mask & ETR_NV_NOINIT));
    LOG("%s[vkn] no-NVN path (3.4, DM_VK_NATIVE_NONVN=%#x): HLE NVN calls since start %llu%s%s%s; fallbacks of our natives %llu%s%s%s; translator thread %s%s; translator %s "
        "(calls into its doors since start %llu%s%s%s); page watching %s (requests refused %llu); physical pools on our memory %llu live (%.0f MB, peak %.0f MB; made %llu, "
        "refused %llu, past the budget %llu, reserve %llu, taken by the draws' resolver %llu, finalized %llu); our entries %d native slots, %llu calls of the 58 (MapVirtual %llu, "
        "SetTexturePool %llu, host command segments %llu); loader name lookups %llu",
        red ? RED : "", g_mask, (unsigned long long)hle_calls, hn ? " (" : "", hl, hn ? ")" : "", (unsigned long long)fb, fo ? " (" : "", fl, fo ? ")" : "",
        started ? "STARTED" : "not started", jobs ? " (jobs run in place)" : "", inited ? "INITIALISED (xbg_game_initialize ran)" : noinit ? "not initialised" : "INITIALISED", (unsigned long long)xc, xc ? ": " : "", xl, "",
        dstart ? "STARTED" : "not started", (unsigned long long)drefused, (unsigned long long)ps.shared, ps.shared_bytes / 1048576.0, atomic_load(&c_ph_peak_bytes) / 1048576.0,
        (unsigned long long)ps.shared_made, (unsigned long long)ps.shared_refused, (unsigned long long)atomic_load(&c_ph_budget), (unsigned long long)atomic_load(&c_ph_reserve),
        (unsigned long long)atomic_load(&c_ph_taken), (unsigned long long)atomic_load(&c_ph_freed), native_n, (unsigned long long)ours,
        (unsigned long long)atomic_load(&g_ctr[K_nvnMemoryPoolMapVirtual].n), (unsigned long long)atomic_load(&c_texpool), (unsigned long long)atomic_load(&c_hostseg), (unsigned long long)lookups);
    (void)c_wtex_n;
}
#endif
