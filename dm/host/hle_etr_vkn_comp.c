// [ETERNAL route B] Package 2.5 (docs/NATIVE_PLAN_2026-11-25.md 3.4 / 3.9, docs/native/ETR-MAP-3.md 5): compute programs of our own
// driver. The game's 29 compute functions (149 DispatchCompute(Indirect) sites; ETR-MAP-3 5) bind a compute program, its uniform blocks
// and dispatch; this file turns a program into a Vulkan compute pipeline and a dispatch into pipeline + descriptor set + vkCmdDispatch.
//
// Programs. nvnProgramSetShaders (an alongside wrapper: the HLE keeps its program object) names each stage by the key of its control
// section (xbg_shader_control_key, the translator's bundle names); a one-stage program is queued to a worker that reads the bundle's
// 32-byte header and, for a compute bundle (stage 5), the whole bundle: bindings, c1, SPIR-V. The worker then makes OUR objects:
//   - the SPIR-V: the bindless pool arrays (sources 12 texture pool / 13 sampler pool, 20 of the 206 compute bundles of the pack) move
//     to set 1 / 2 binding 0, the sets of our heaps (vkn_heap: the texture pool's and the sampler pool's); then the rewrites the pack's
//     compute modules need on this device (hle_etr_vkn_spv.cpp: the 32-lane-warp rewrite when subgroups are wider, DM_GFX_WARP32);
//   - set 0: one binding per bundle binding of the other sources, the blocks the game binds by address DYNAMIC (uniform blocks of
//     source 2 and the storage buffers of sources 2 / 11) up to the device's dynamic limits;
//   - pipeline layout (set 0 [+ the two heap sets]), compute pipeline.
// A dispatch before its program is built waits for the worker (mode 1; counted with the time), mode 2 only counts.
//
// Bindings at a dispatch (what the translator's descriptor build does for these sources, xbg_game.cpp bindless:: / descriptors_build):
//   1  SUPPORT       a static block (xbg_support_defaults' layout; size from etr_vkn_ops_support_size)
//   2  UNIFORM       uniform slot `slot` of stage 5 -> our pool buffer + dynamic offset; unbound -> a 64 KB zero block
//   4  C1            the bundle's c1 bytes, a static block per program
//   5  DRIVER0       4 KB: the SSBO table of stage 5 at 0x310, its UBO table at 0x210 (fill_driver's layout), per dispatch
//   9  TEXTURE_UBO   handle from uniform words (type 0..3 of flags bits 20..22, ubo_handle) -> the texture pool entry's view + the
//                    sampler pool entry (combined image sampler, layout GENERAL); none -> the placeholder
//   10 IMAGE_UBO     the same, storage image (layout GENERAL); a texture without STORAGE usage -> the placeholder
//   11 STORAGE_UBO   address at words slot / slot+1, size: the lighting-list ABI, else the u32 at slot+2 when it fits the pool, else the
//                    rest of the pool capped at DM_GFX_UBO_SSBO_CAP (256 KB) - ubo_storage's rules -> our pool buffer + dynamic offset
//   12 / 13          the heap sets (bound once per command buffer)
// An address that Vulkan cannot bind where it lies (offset not a multiple of minStorage / minUniformBufferOffsetAlignment - the
// translator makes its own copy there too) gets a SHADOW: copy into an aligned block before the dispatch, back after it.
// Sets are cached per context by their contents (no vkResetDescriptorPool / vkFreeDescriptorSets in our entry points): a full cache or
// pool list starts a new generation, the old pools go through vkn_retire.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "../gfx/vkn/vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL: modules / compute pipelines under the creation lock (hle_etr_vkn_drv.c; weak)
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_smod.h"   // [1.3 27.11] DM_VK_NATIVE_SPV_KEEP (weak)
#include "../gfx/vkn/vkn_pool.h"
#include "../gfx/vkn/vkn_sync.h"
#include "../gfx/vkn/vkn_mprof.h"   // [2.8]
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_rec_ops.h"
#include "hle_etr_vkn_shlib.h"   // [3.2]
#include "hle_etr_vkn_view.h"    // [С4/1 fast28] storage views by the SPIR-V declaration, shapes
#include "hle_etr_vkn_fault.h"   // [С4/1 fast28] crumbs, the zero sink, GPU-written marks
#include "hle_etr_vkn_pool.h"    // [3.14] etr_vkn_lk (the lookup cache of a context)
#include "hle_etr_vkn_ghost.h"   // [fast33] the ghost's storage watch (weak)
#include "hle_etr_vkn_clu.h"     // [5.6 2.12] our cluster binning instead of the game's (weak)
int etr_vkn_ghost_mem(int ev, int ctx, uint64_t addr, uint64_t n) __attribute__((weak));
int etr_vkn_ghost_img(vkn_img *im, int ctx, int kind) __attribute__((weak));

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
int xbg_shader_control_key(const void *control_0x880, char out_hex17[17]);   // gfx/vulkan/engine/xbg_shader_key.c (pure)
const char *dm_vk_shader_directory(void) __attribute__((weak));               // android/vulkan_present.cpp
int etr_vkn_spv_fit_array(uint32_t **w, size_t *n, uint32_t binding, uint32_t cap) __attribute__((weak));   // [2.13] hle_etr_vkn_draw.c
int etr_vkn_pool_resolve_any(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off) __attribute__((weak));   // [2.13] hle_etr_vkn_pool.c
// [3.14 26.11] the dispatch's address lookups through its context's cache (hle_etr_vkn_pool.h etr_vkn_lk; weak: the package's own test links
// without the pools -> uncached); DM_VK_NATIVE_DRAWFAST=0 (read at install): uncached as before. t_lk: the cache of the dispatch being resolved.
int etr_vkn_lk_resolve(etr_vkn_lk *c, const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off) __attribute__((weak));
int etr_vkn_lk_pool(etr_vkn_lk *c, const void *cpu, uint64_t n, uint64_t *lo, uint64_t *hi, int *wrapped) __attribute__((weak));
static __thread etr_vkn_lk *t_lk; static int g_cfast = 1;
static int pool_of(const void *p, uint64_t n, uint64_t *lo, uint64_t *hi, int *wrapped) {   // = vkn_pool_find(p, n): its range, no buffer
    if (t_lk && etr_vkn_lk_pool) return etr_vkn_lk_pool(t_lk, p, n, lo, hi, wrapped);
    const vkn_pool *q = vkn_pool_find(p, n);
    if (!q) return 0;
    *lo = (uint64_t)(uintptr_t)q->cpu; *hi = *lo + q->size; *wrapped = q->wrapped;
    return 1;
}
// [С4/1 fast28] hle_etr_vkn_view.c / _fault.c (weak: the package's own test links without them -> the fast28 behaviour)
int etr_vkn_view_bind(uint32_t id, const etr_vkn_need *n, VkImageView *v, VkImageUsageFlags *u, uint64_t *gen, vkn_img **img, int *is_null) __attribute__((weak));
VkImageView etr_vkn_view_null(const etr_vkn_need *n) __attribute__((weak));
int etr_vkn_view_spv_formats(const uint32_t *w, size_t n, uint32_t *bind, uint8_t *fmt, int cap) __attribute__((weak));
int etr_vkn_view_level(void) __attribute__((weak));
int etr_vkn_zero_sink(void) __attribute__((weak));
void etr_vkn_fault_note(int what, uint64_t n) __attribute__((weak));
void etr_vkn_fault_mark_written(vkn_img *im) __attribute__((weak));
int etr_vkn_stale_sampled(const vkn_img *im, uint32_t id, int ctx, int compute) __attribute__((weak));   // [pic29] hle_etr_vkn_stale.c
static __thread int t_comp_ctx = -1;   // [pic29] the context whose dispatch resolve() runs
// [wide ballot 26.11] hle_etr_vkn_spv.cpp (weak: the package's own test links without it)
size_t etr_vkn_spv_compute_twin(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, uint32_t **out) __attribute__((weak));
int etr_vkn_spv_wide_mode(void) __attribute__((weak));
// [3.13 26.11] hle_etr_vkn_spv.cpp: which twin (1 wide ballot, 2 warp32 by list A, 3 our patches DM_VK_NATIVE_SH), the twin of that kind,
// the census of our patches (weak as above)
int etr_vkn_spv_twin_kind(uint32_t applied) __attribute__((weak));
int etr_vkn_spv_verify_any(void) __attribute__((weak));
size_t etr_vkn_spv_compute_twin_kind(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, int kind, uint32_t **out) __attribute__((weak));
int etr_vkn_spv_sh_report(char *b, size_t n) __attribute__((weak));
void etr_vkn_fault_dispatch(int ctx, uint64_t rid, uint64_t key, int indirect, uint32_t x, uint32_t y, uint32_t z) __attribute__((weak));

enum { S_SUPPORT = 1, S_UNIFORM = 2, S_STORAGE = 3, S_C1 = 4, S_DRIVER0 = 5, S_DRIVER2 = 6, S_TEXTURE = 7, S_IMAGE = 8, S_TEX_UBO = 9, S_IMG_UBO = 10,
       S_SSBO_UBO = 11, S_TEX_POOL = 12, S_SAMP_POOL = 13, S_IMG_POOL = 14 };
typedef struct { uint32_t binding, type, count, bytes, source, slot, sampler_slot, flags; } xbind;   // xbg_game.h xbg_shader_binding
typedef struct { uint32_t magic, version, stage, binding_count, input_count, c1_bytes, spirv_bytes, reserved; } xhdr;   // xbg_shader_header
enum { NB = 64, SUPPORT_BYTES = 1392 };
enum { ST_QUEUED, ST_READY, ST_FAILED, ST_NOTCS, ST_PARKED };   // [2.13] ST_PARKED: built before the bindless heaps, built again at its first dispatch after
enum { W_NONE, W_MISSING, W_BADHDR, W_SOURCE, W_COUNT, W_POOLS, W_SPV, W_MODULE, W_LAYOUT, W_PIPE, W_NODEV, W_NOHEAP, W_TRANSIENT, W_N };   // [5.5f.6] W_TRANSIENT: the bundle could not be read now (parked, read again)
static const char *const k_why[W_N] = {"-", "no bundle", "bad bundle", "unsupported binding source", "binding array", "bindless pools absent / too small",
                                       "SPIR-V", "module refused", "set / pipeline layout refused", "pipeline refused", "no device", "bindless heaps not made yet (parked)",
                                       "bundle not readable now (parked, read again)"};
typedef struct etr_comp {
    uint64_t key; _Atomic int state; uint8_t why, pools, nb, ndyn_u, ndyn_s, fitted; uint32_t bad_source;   // [2.13] fitted: a pool array got the heap's length
    _Atomic uint64_t retry_ns; uint8_t tries;   // [5.5f.6] parked after a temporary read failure: built again at a dispatch after retry_ns (0 = parked for the heaps)
    xbind b[NB]; VkDescriptorType vt[NB]; uint8_t dyn[NB];
    uint8_t ifmt[NB];   // [С4/1 fast28] the SPIR-V ImageFormat a storage image binding declares (0 Unknown)
    VkShaderModule mod; VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe;
    vkn_block c1; uint32_t c1_bytes; uint8_t *c1_src;
    _Atomic uint64_t dispatches;
    VkShaderModule mod2; VkPipeline pipe2; _Atomic uint64_t wv_n;   // [wide ballot 26.11] DM_VK_NATIVE_WIDEBALLOT=2: the lone-lane twin, verified dispatches
    uint8_t twin;   // [3.13] the twin's kind (etr_vkn_spv_twin_kind: 1 wide ballot, 2 warp32 by list A, 3 DM_VK_NATIVE_SH; [5.6] 4 our module of hle_etr_vkn_clu.c)
    uint8_t own;    // [5.6 2.12] our module replaced the game's words (DM_VK_NATIVE_CLUSTER=1)
} etr_comp;

// ---------------------------------------------------------------- tables (lock-free reads)
enum { ENT_BITS = 12, ENT_N = 1 << ENT_BITS, PM_BITS = 14, PM_N = 1 << PM_BITS, Q_N = 4096 };
static etr_comp *_Atomic g_ent[ENT_N]; static uint32_t g_nent;
static _Atomic uintptr_t g_pm_k[PM_N]; static etr_comp *_Atomic g_pm_v[PM_N]; static _Atomic uint64_t c_pm_full;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER, g_done_cv = PTHREAD_COND_INITIALIZER;
static etr_comp *g_q[Q_N]; static uint32_t g_qh, g_qt; static int g_busy, g_on, g_mode;
static _Atomic uint64_t c_progs, c_queued, c_qlost, c_notcs, c_ready, c_failed[W_N], c_wait, c_wait_ns, c_built_ns, c_pool_moved, c_spv_rw;
enum { CS_RW_N = 10 };   // [pic29] modules by rewrite bit (etr_vkn_spv_compute_key's applied); [wide ballot 26.11] bit 3 wide, bit 9 workgroup = warp
static _Atomic uint64_t c_cs_rw[CS_RW_N];
uint64_t etr_vkn_comp_rw_stat(int bit) { return bit >= 0 && bit < CS_RW_N ? atomic_load(&c_cs_rw[bit]) : atomic_load(&c_spv_rw); }
static _Atomic uint64_t c_mod_drop;   // [1.3 27.11] modules destroyed once their pipelines were made (DM_VK_NATIVE_SPV_KEEP=0)
static _Atomic uint64_t c_wv_twins, c_wv_twin_fail;   // [wide ballot 26.11] twins built / refused (DM_VK_NATIVE_WIDEBALLOT=2)
static _Atomic uint64_t c_fit, c_fit_progs, c_parked, c_unparked;   // [2.13] pool arrays fitted to the heap (and programs) / parked for the heaps, built again
static int g_poolfit = 1;   // [2.13] DM_VK_NATIVE_POOLFIT
static _Atomic uint64_t c_disp, c_disp_ind, c_disp_fail[ETR_CD_N], c_set_new, c_set_hit, c_set_gen, c_shadow, c_ph_tex, c_ph_img, c_ph_samp, c_zero_ubo, c_zero_ssbo,
                        c_ssbo_how[4], c_drv0, c_verify, c_verify_fail[ETR_CD_N], c_ubo_cut, c_pipe_bind, c_set_bind;
static char g_bad_logged[8][17]; static int g_nbad_logged;

static uint32_t eh(uint64_t k) { return (uint32_t)((k * 0x9e3779b97f4a7c15ull) >> (64 - ENT_BITS)); }
static uint32_t ph(uintptr_t p) { return (uint32_t)(((uint64_t)p >> 4) * 0x9e3779b97f4a7c15ull >> (64 - PM_BITS)); }
static etr_comp *ent_find(uint64_t key) {
    for (uint32_t i = eh(key), n = 0; n < ENT_N; n++, i = (i + 1) & (ENT_N - 1)) {
        etr_comp *e = atomic_load_explicit(&g_ent[i], memory_order_acquire);
        if (!e) return NULL;
        if (e->key == key) return e;
    }
    return NULL;
}
static etr_comp *ent_get(uint64_t key, int *made) {   // under g_mu
    *made = 0;
    for (uint32_t i = eh(key), n = 0; n < ENT_N; n++, i = (i + 1) & (ENT_N - 1)) {
        etr_comp *e = atomic_load_explicit(&g_ent[i], RLX);
        if (e && e->key == key) return e;
        if (!e) {
            if (g_nent >= ENT_N * 3 / 4) return NULL;
            e = calloc(1, sizeof *e); if (!e) return NULL;
            e->key = key; atomic_store_explicit(&e->state, ST_QUEUED, RLX);
            atomic_store_explicit(&g_ent[i], e, memory_order_release); g_nent++; *made = 1;
            return e;
        }
    }
    return NULL;
}
static void pm_put(const void *prog, etr_comp *e) {
    const uintptr_t k = (uintptr_t)prog;
    for (uint32_t i = ph(k), n = 0; n < PM_N; n++, i = (i + 1) & (PM_N - 1)) {
        uintptr_t v = atomic_load_explicit(&g_pm_k[i], memory_order_acquire);
        if (v == k) { atomic_store_explicit(&g_pm_v[i], e, memory_order_release); return; }
        if (!v) {
            if (atomic_compare_exchange_strong(&g_pm_k[i], &v, k)) { atomic_store_explicit(&g_pm_v[i], e, memory_order_release); return; }
            if (v == k) { atomic_store_explicit(&g_pm_v[i], e, memory_order_release); return; }
        }
    }
    atomic_fetch_add_explicit(&c_pm_full, 1, RLX);
}
const etr_comp *etr_vkn_comp_of(const void *prog) {
    const uintptr_t k = (uintptr_t)prog;
    if (!k) return NULL;
    for (uint32_t i = ph(k), n = 0; n < PM_N; n++, i = (i + 1) & (PM_N - 1)) {
        const uintptr_t v = atomic_load_explicit(&g_pm_k[i], memory_order_acquire);
        if (!v) return NULL;
        if (v == k) return atomic_load_explicit(&g_pm_v[i], memory_order_acquire);
    }
    return NULL;
}

// ---------------------------------------------------------------- device facts
static VkDeviceSize g_ubo_align = 256, g_ssbo_align = 256, g_ubo_range = 65536, g_ssbo_range = 1u << 27;
static uint32_t g_dyn_ubo = 8, g_dyn_ssbo = 4, g_subgroup;
static uint32_t g_ps_ubo, g_ps_ssbo; static _Atomic uint64_t c_lim_over; static _Atomic int g_lim_told;   // [ubo 29.11] per-stage buffer counts (0 = not reported)
static uint64_t g_ssbo_cap = 256 * 1024;
static int g_ssbo_widen = 1;   // [fast40] DM_VK_NATIVE_SSBO_WIDEN: 1 = zero-copy S_SSBO_UBO uses pool rest (up to maxStorageBufferRange), ignoring word+2
static uint32_t lim_min(uint32_t a, uint32_t b) { return !a ? b : !b ? a : a < b ? a : b; }   // (0 = not reported)
static void dev_facts(void) {
    const vkn_dev *d = vkn_device(); if (!d) return;
    const VkPhysicalDeviceLimits *l = &d->props.limits;
    g_ubo_align = l->minUniformBufferOffsetAlignment ? l->minUniformBufferOffsetAlignment : 256;
    g_ssbo_align = l->minStorageBufferOffsetAlignment ? l->minStorageBufferOffsetAlignment : 256;
    g_ubo_range = l->maxUniformBufferRange ? l->maxUniformBufferRange : 65536; if (g_ubo_range > 65536) g_ubo_range = 65536;
    g_ssbo_range = l->maxStorageBufferRange ? l->maxStorageBufferRange : (1u << 27);
    g_dyn_ubo = l->maxDescriptorSetUniformBuffersDynamic; g_dyn_ssbo = l->maxDescriptorSetStorageBuffersDynamic;
    if (!g_dyn_ubo) g_dyn_ubo = 8;     // (not reported: the spec's minimums)
    if (!g_dyn_ssbo) g_dyn_ssbo = 4;
    g_ps_ubo = lim_min(l->maxPerStageDescriptorUniformBuffers, l->maxDescriptorSetUniformBuffers);   // [ubo 29.11] one stage, one set of buffers
    g_ps_ssbo = lim_min(l->maxPerStageDescriptorStorageBuffers, l->maxDescriptorSetStorageBuffers);
    if (!g_subgroup) {
        VkPhysicalDeviceSubgroupProperties sg; memset(&sg, 0, sizeof sg); sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 p2; memset(&p2, 0, sizeof p2); p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &sg;
        vkGetPhysicalDeviceProperties2(d->phys, &p2);
        g_subgroup = sg.subgroupSize ? sg.subgroupSize : 32;
    }
}

// ---------------------------------------------------------------- shared blocks: zero buffers, support, placeholders
static vkn_block g_zero; static int g_zero_ok;
static vkn_block g_support; static float g_sup_w = 1280, g_sup_h = 720, g_sup_made_w, g_sup_made_h; static pthread_mutex_t g_blk_mu = PTHREAD_MUTEX_INITIALIZER;
static vkn_img *g_ph_img; static VkImageView g_ph_view; static int g_ph_state;   // 0 not yet, 1 ready, 2 refused
void etr_vkn_ops_support_size(float w, float h) { pthread_mutex_lock(&g_blk_mu); if (w > 0 && h > 0) { g_sup_w = w; g_sup_h = h; } pthread_mutex_unlock(&g_blk_mu); }
static void support_fill(uint8_t *b, float w, float h) {   // xbg_vulkan.cpp xbg_support_defaults
    memset(b, 0, SUPPORT_BYTES); const float inv[4] = {1 / w, 1 / h, 0, 0}, size[4] = {w, h, 0, 0}, one = 1;
    memcpy(b + 144, inv, 16); memcpy(b + 160, size, 16); for (unsigned i = 0; i < 73; i++) memcpy(b + 192 + 16 * i, &one, 4);
}
static int blocks_ready(void) {
    pthread_mutex_lock(&g_blk_mu);
    if (!g_zero_ok && !vkn_block_alloc(VKN_ARENA_STATIC, 65536, 256, &g_zero)) { memset(g_zero.cpu, 0, 65536); g_zero_ok = 1; }
    if (g_sup_made_w != g_sup_w || g_sup_made_h != g_sup_h) {
        vkn_block nb;
        if (!vkn_block_alloc(VKN_ARENA_STATIC, 1536, 256, &nb)) {
            support_fill(nb.cpu, g_sup_w, g_sup_h);
            if (g_support.size) vkn_retire_block(&g_support);
            g_support = nb; g_sup_made_w = g_sup_w; g_sup_made_h = g_sup_h;
        }
    }
    const int ok = g_zero_ok && g_support.size;
    pthread_mutex_unlock(&g_blk_mu);
    return ok;
}
static void placeholder_make(void);
static pthread_once_t g_ph_once = PTHREAD_ONCE_INIT;
static void placeholder(void) { if (vkn_device()) pthread_once(&g_ph_once, placeholder_make); }   // [2.3] once, from any thread (the draw worker too)
// [2.3 26.11] the placeholder view for the draws of package 2.3 (hle_etr_vkn_draw.c): made at the first call. VK_NULL_HANDLE = refused.
VkImageView etr_vkn_comp_placeholder(void);
VkImageView etr_vkn_comp_placeholder(void) { placeholder(); return __atomic_load_n(&g_ph_state, __ATOMIC_ACQUIRE) == 1 ? g_ph_view : VK_NULL_HANDLE; }
static void placeholder_make(void) {   // a 1x1 RGBA8 image, sampled + storage, cleared and moved to GENERAL once (one-shot submit)
    if (g_ph_state) return;
    const vkn_img_desc d = {.type = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .w = 1, .h = 1, .d = 1, .layers = 1, .levels = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    const char *why = NULL; vkn_img *im = vkn_img_create(&d, 0x5052, &why);
    if (!im || !vkn_img_bind(im)) { g_ph_state = 2; LOG(RED "[vkn] comp: no placeholder image (%s): texture / image bindings without a resource drop their dispatch", why ? why : "no memory"); return; }
    const vkn_view_desc v = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .levels = 1, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    const VkImageView view = vkn_img_view(im, &v);
    VkCommandBuffer cb = view ? vkn_once_begin() : VK_NULL_HANDLE;
    if (!cb) { g_ph_state = 2; LOG(RED "[vkn] comp: placeholder view / one-shot command buffer refused"); return; }
    const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im->img, .subresourceRange = r};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    const VkClearColorValue zero = {{0, 0, 0, 0}};
    vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &r);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT; b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    if (vkn_once_end(cb)) { g_ph_state = 2; LOG(RED "[vkn] comp: placeholder clear submit failed"); return; }
    g_ph_img = im; g_ph_view = view; __atomic_store_n(&g_ph_state, 1, __ATOMIC_RELEASE);
}

// ---------------------------------------------------------------- SPIR-V: the pool arrays to the heap sets
// OpDecorate (71) target Binding (33) / DescriptorSet (34) value. Moves every variable of set 0 whose binding is a pool-array binding of
// the bundle to (set, binding 0). Returns the number of variables moved, -1 = malformed words.
static int spv_move(uint32_t *w, size_t n, const uint32_t *from, const uint32_t *to_set, int npool) {
    if (n < 5 || w[0] != 0x07230203u) return -1;
    const uint32_t bound = w[3]; if (bound > (1u << 22)) return -1;
    int32_t *pool_of = malloc(sizeof *pool_of * bound); uint8_t *set0 = calloc(bound, 1);
    if (!pool_of || !set0) { free(pool_of); free(set0); return -1; }
    for (uint32_t i = 0; i < bound; i++) pool_of[i] = -1;
    for (size_t i = 5; i < n;) {   // pass 1: which ids sit at a pool binding, which are in set 0
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { free(pool_of); free(set0); return -1; }
        if (op == 71 && wc == 4 && w[i + 1] < bound) {
            if (w[i + 2] == 33) for (int k = 0; k < npool; k++) if (w[i + 3] == from[k]) pool_of[w[i + 1]] = k;
            if (w[i + 2] == 34 && w[i + 3] == 0) set0[w[i + 1]] = 1;
        }
        i += wc;
    }
    int moved = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {   // pass 2
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op != 71 || wc != 4 || w[i + 1] >= bound) continue;
        const int k = pool_of[w[i + 1]]; if (k < 0 || !set0[w[i + 1]]) continue;
        if (w[i + 2] == 33) { w[i + 3] = 0; moved++; }
        else if (w[i + 2] == 34) w[i + 3] = to_set[k];
    }
    free(pool_of); free(set0);
    return moved;
}

// ---------------------------------------------------------------- the build (worker thread)
static int is_dyn_ubo(const xbind *b) { return b->source == S_UNIFORM && b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; }
static int is_dyn_ssbo(const xbind *b) { return (b->source == S_UNIFORM || b->source == S_SSBO_UBO) && b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; }
static int fail(etr_comp *e, int why) { e->why = (uint8_t)why; atomic_fetch_add_explicit(&c_failed[why], 1, RLX); return -1; }
VkPipelineCache etr_vkn_warm_cache(void) __attribute__((weak));   // [3.3 26.11] hle_etr_vkn_warm.c: the driver cache kept in its file (NULL = none)
static int build(etr_comp *e, uint8_t *bytes, size_t len) {
    const vkn_dev *d = vkn_device();
    if (!d) return fail(e, W_NODEV);
    dev_facts();
    xhdr h; memcpy(&h, bytes, sizeof h);
    const uint64_t off = sizeof h + (uint64_t)h.binding_count * 32 + (uint64_t)h.input_count * 4 + h.c1_bytes;
    if (h.magic != 0x31534758 || h.version != 1 || h.binding_count > NB || h.c1_bytes > 65536 || h.spirv_bytes % 4 || h.spirv_bytes < 20 || off + h.spirv_bytes != len) return fail(e, W_BADHDR);
    e->nb = (uint8_t)h.binding_count;
    memcpy(e->b, bytes + sizeof h, (size_t)h.binding_count * 32);
    for (int i = 1; i < e->nb; i++) {   // binding order: the dynamic offsets of a bind go in the order of their binding numbers
        const xbind t = e->b[i]; int j = i - 1;
        while (j >= 0 && e->b[j].binding > t.binding) { e->b[j + 1] = e->b[j]; j--; }
        e->b[j + 1] = t;
    }
    for (int i = 1; i < e->nb; i++) if (e->b[i].binding == e->b[i - 1].binding) return fail(e, W_BADHDR);
    uint32_t from[2], to[2], fit_b[NB], fit_c[NB]; int npool = 0, need_tex = 0, need_samp = 0, nfit = 0;
    for (int i = 0; i < e->nb; i++) {
        const xbind *b = &e->b[i];
        switch (b->source) {
            case S_SUPPORT: case S_UNIFORM: case S_C1: case S_DRIVER0: case S_TEX_UBO: case S_IMG_UBO: case S_SSBO_UBO: break;
            case S_TEX_POOL: if (npool < 2) { from[npool] = b->binding; to[npool++] = 1; need_tex = 1; } break;
            case S_SAMP_POOL: if (npool < 2) { from[npool] = b->binding; to[npool++] = 2; need_samp = 1; } break;
            default: e->bad_source = b->source; return fail(e, W_SOURCE);
        }
        if (b->count != 1 && b->source != S_TEX_POOL && b->source != S_SAMP_POOL) return fail(e, W_COUNT);
    }
    vkn_heap *th = NULL, *sh = NULL;
    if (npool) {
        th = etr_vkn_tex_heap_any ? (vkn_heap *)etr_vkn_tex_heap_any() : NULL; sh = etr_vkn_samp_heap_any ? (vkn_heap *)etr_vkn_samp_heap_any() : NULL;
        if (!th || !sh) return fail(e, W_NOHEAP);   // [2.13] parked (work), built again once the heaps exist
        for (int i = 0; i < e->nb; i++)
            if ((e->b[i].source == S_TEX_POOL && e->b[i].count > vkn_heap_cap(th)) || (e->b[i].source == S_SAMP_POOL && e->b[i].count > vkn_heap_cap(sh))) {
                if (!g_poolfit) return fail(e, W_POOLS);
                fit_b[nfit] = e->b[i].binding; fit_c[nfit] = vkn_heap_cap(e->b[i].source == S_TEX_POOL ? th : sh); nfit++;   // [2.13] (npool <= 2)
            }
        e->pools = 1;
    }
    (void)need_tex; (void)need_samp;
    // c1
    e->c1_bytes = h.c1_bytes;
    if (h.c1_bytes) {
        const uint64_t at = sizeof h + (uint64_t)h.binding_count * 32 + (uint64_t)h.input_count * 4;
        const uint32_t room = (h.c1_bytes + 255) & ~255u;
        if (vkn_block_alloc(VKN_ARENA_STATIC, room, 256, &e->c1)) return fail(e, W_MODULE);
        memset(e->c1.cpu, 0, room); memcpy(e->c1.cpu, bytes + at, h.c1_bytes);
    }
    // SPIR-V
    size_t nw = h.spirv_bytes / 4;
    uint32_t *w = malloc(h.spirv_bytes); if (!w) return fail(e, W_SPV);
    memcpy(w, bytes + off, h.spirv_bytes);
    // [5.6 2.12] our own module of this bundle (hle_etr_vkn_clu.c): =1 its words replace the game's here (the same bindings: the steps
    // below fit / move its pool arrays as the game's), =2 it becomes the twin of the verify (after the chain)
    size_t own_n = 0; const uint32_t *own = etr_vkn_clu_words ? etr_vkn_clu_words(e->key, &own_n) : NULL;
    const int own_mode = own && own_n && etr_vkn_clu_mode ? etr_vkn_clu_mode() : 0;
    if (own_mode == ETR_CLU_ON) {
        uint32_t *o = malloc(own_n * 4);
        if (!o) { free(w); return fail(e, W_SPV); }
        memcpy(o, own, own_n * 4); free(w); w = o; nw = own_n; e->own = 1;
    }
    if (etr_vkn_view_spv_formats) {   // [С4/1 fast28] the declared formats of the storage images (set 0, as the bundle has them)
        uint32_t fb[NB]; uint8_t ff[NB]; const int nf = etr_vkn_view_spv_formats(w, nw, fb, ff, NB);
        for (int i = 0; i < e->nb; i++) for (int k = 0; k < nf; k++) if (e->b[i].source == S_IMG_UBO && fb[k] == e->b[i].binding) e->ifmt[i] = ff[k];
    }
    for (int q = 0; q < nfit; q++) {   // [2.13] the pool arrays the pack declares longer than our heap (65536 / 4096), before the set move
        const int f = etr_vkn_spv_fit_array ? etr_vkn_spv_fit_array(&w, &nw, fit_b[q], fit_c[q]) : -1;
        if (f < 0) { free(w); return fail(e, W_POOLS); }
        if (f) atomic_fetch_add_explicit(&c_fit, 1, RLX);
    }
    if (nfit) e->fitted = 1;
    if (npool) {
        const int m = spv_move(w, nw, from, to, npool);
        if (m < 0) { free(w); return fail(e, W_SPV); }
        atomic_fetch_add_explicit(&c_pool_moved, (uint64_t)m, RLX);
    }
    if (e->own) {   // [5.6] ours: no warp code, none of the game's rewrites / key patches apply
    } else if (etr_vkn_spv_compute_key) {   // [pic29 26.11] the old path's compute chain (lone-lane on 128-lane subgroups was missing: tile / light lists)
        const int verify_wide = etr_vkn_spv_verify_any ? etr_vkn_spv_verify_any() : etr_vkn_spv_wide_mode && etr_vkn_spv_compute_twin && etr_vkn_spv_wide_mode() == 2;   // [wide ballot 26.11] [3.13] any twin
        uint32_t *orig = verify_wide ? malloc(nw * 4) : NULL; if (orig) memcpy(orig, w, nw * 4);
        uint32_t *o = NULL, a = 0; const size_t k = etr_vkn_spv_compute_key(w, nw, g_subgroup, e->key, &a, &o);
        if (k && o) { free(w); w = o; nw = k; atomic_fetch_add_explicit(&c_spv_rw, 1, RLX); }
        for (int b = 0; b < CS_RW_N; b++) if (a & (1u << b)) atomic_fetch_add_explicit(&c_cs_rw[b], 1, RLX);
        const int kind = !orig ? 0 : etr_vkn_spv_twin_kind ? etr_vkn_spv_twin_kind(a) : (a & 8) ? 1 : 0;   // [3.13] wide / list A / our patches
        if (kind) {   // [wide ballot 26.11] the twin for the GPU comparison (pipeline below, same layout): the module without the change it verifies
            uint32_t *t = NULL;
            const size_t tk = etr_vkn_spv_compute_twin_kind ? etr_vkn_spv_compute_twin_kind(orig, h.spirv_bytes / 4, g_subgroup, e->key, kind, &t)
                                                            : etr_vkn_spv_compute_twin(orig, h.spirv_bytes / 4, g_subgroup, e->key, &t);
            if (tk && t) { e->mod2 = vkn_module_create(t, tk); free(t); }
            if (!e->mod2) atomic_fetch_add_explicit(&c_wv_twin_fail, 1, RLX); else e->twin = (uint8_t)kind;
        }
        free(orig);
    } else if (etr_vkn_spv_compute) {
        uint32_t *o = NULL; const size_t k = etr_vkn_spv_compute(w, nw, g_subgroup, &o);
        if (k && o) { free(w); w = o; nw = k; atomic_fetch_add_explicit(&c_spv_rw, 1, RLX); }
    }
    e->mod = vkn_module_create(w, nw); free(w);
    if (!e->mod) { if (e->own && etr_vkn_clu_note) etr_vkn_clu_note(ETR_CLU_N_FAIL, e->key); return fail(e, W_MODULE); }
    if (e->own && etr_vkn_clu_note) etr_vkn_clu_note(ETR_CLU_N_BUILT, e->key);
    if (own_mode == ETR_CLU_VERIFY) {   // [5.6 2.12] =2: our module, through the same fit / move, is the twin (kind 4; any other twin gives way)
        size_t tn = own_n; uint32_t *t = malloc(own_n * 4); int ok = t != NULL;
        if (ok) memcpy(t, own, own_n * 4);
        for (int q = 0; q < nfit && ok; q++) if (!etr_vkn_spv_fit_array || etr_vkn_spv_fit_array(&t, &tn, fit_b[q], fit_c[q]) < 0) ok = 0;
        if (ok && npool && spv_move(t, tn, from, to, npool) < 0) ok = 0;
        const VkShaderModule m = ok ? vkn_module_create(t, tn) : VK_NULL_HANDLE;
        free(t);
        if (m) { if (e->mod2) vkn_module_destroy(e->mod2); e->mod2 = m; e->twin = 4; }
        if (etr_vkn_clu_note) etr_vkn_clu_note(m ? ETR_CLU_N_TWIN : ETR_CLU_N_FAIL, e->key);
    }
    // set 0
    VkDescriptorSetLayoutBinding lb[NB]; uint32_t nlb = 0, du = 0, ds = 0;
    for (int i = 0; i < e->nb; i++) {
        const xbind *b = &e->b[i];
        if (b->source == S_TEX_POOL || b->source == S_SAMP_POOL) continue;
        VkDescriptorType t = (VkDescriptorType)b->type;
        if (is_dyn_ubo(b) && du < g_dyn_ubo) { t = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; e->dyn[i] = 1; du++; }
        else if (is_dyn_ssbo(b) && ds < g_dyn_ssbo) { t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; e->dyn[i] = 1; ds++; }
        e->vt[i] = t;
        lb[nlb++] = (VkDescriptorSetLayoutBinding){.binding = b->binding, .descriptorType = t, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    }
    e->ndyn_u = (uint8_t)du; e->ndyn_s = (uint8_t)ds;
    {   // [ubo 29.11] the stage's uniform / storage buffer counts against the device (Mali / PowerVR may report fewer than Adreno): counted, red
        uint32_t nu = 0, ns = 0;
        for (uint32_t k = 0; k < nlb; k++) { const VkDescriptorType t = lb[k].descriptorType;
            if (t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) nu++;
            else if (t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) ns++; }
        if ((g_ps_ubo && nu > g_ps_ubo) || (g_ps_ssbo && ns > g_ps_ssbo)) {
            atomic_fetch_add_explicit(&c_lim_over, 1, RLX);
            if (atomic_fetch_add(&g_lim_told, 1) < 4) LOG(RED "[vkn] comp [ubo 29.11]: bundle %016llx passes the device's buffer counts (uniform %u, storage %u; device %u / %u)", (unsigned long long)e->key, nu, ns, g_ps_ubo, g_ps_ssbo);
        }
    }
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nlb, .pBindings = lb};
    if (vkCreateDescriptorSetLayout(d->dev, &li, NULL, &e->dsl)) return fail(e, W_LAYOUT);
    VkDescriptorSetLayout sets[3] = {e->dsl, th ? vkn_heap_layout(th) : VK_NULL_HANDLE, sh ? vkn_heap_layout(sh) : VK_NULL_HANDLE};
    VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = npool ? 3 : 1, .pSetLayouts = sets};
    if (vkCreatePipelineLayout(d->dev, &pi, NULL, &e->pl)) return fail(e, W_LAYOUT);
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = e->pl};
    ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = e->mod, .pName = "main"};
    if (vkn_drvw_ccp(d->dev, etr_vkn_warm_cache ? etr_vkn_warm_cache() : VK_NULL_HANDLE, 1, &ci, NULL, &e->pipe) || !e->pipe) return fail(e, W_PIPE);   // [3.3 26.11]
    if (e->mod2) {   // [wide ballot 26.11] the twin: its failure only costs the comparison
        ci.stage.module = e->mod2;
        if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &e->pipe2) || !e->pipe2) { e->pipe2 = VK_NULL_HANDLE; atomic_fetch_add_explicit(&c_wv_twin_fail, 1, RLX); }
        else atomic_fetch_add_explicit(&c_wv_twins, 1, RLX);
    }
    if (vkn_smod_keep && vkn_smod_keep() != 1) {   // [1.3 27.11] its pipelines are made: the module (the SPIR-V a driver keeps in it) goes
        vkn_module_destroy(e->mod); e->mod = VK_NULL_HANDLE;
        if (e->mod2) { vkn_module_destroy(e->mod2); e->mod2 = VK_NULL_HANDLE; }
        atomic_fetch_add_explicit(&c_mod_drop, 1, RLX);
    }
    for (int i = 0; i < e->nb; i++) if (e->b[i].source == S_TEX_UBO || e->b[i].source == S_IMG_UBO) { placeholder(); break; }
    return 0;
}
static void work(etr_comp *e) {
    const uint64_t t0 = vkn_now_ns();
    int st = ST_FAILED; size_t blen = 0; int bwhy = ETR_SHL_MISSING;
    uint8_t *bb = etr_vkn_shlib_bundle_why(e->key, &blen, &bwhy);   // [3.2] the shader library (hle_etr_vkn_shlib.c; off: the file as before)
    if (!bb && bwhy == ETR_SHL_TRANSIENT) {   // [5.5f.6 / review 18] EIO / ENOMEM / EINTR ...: parked, read again at a dispatch 0.2 s later (doubling up to 12.8 s); was failed for the run
        fail(e, W_TRANSIENT); st = ST_PARKED;
        atomic_store_explicit(&e->retry_ns, vkn_now_ns() + (200000000ull << (e->tries < 6 ? e->tries++ : 6)), RLX);
    }
    else if (!bb && !blen) fail(e, W_MISSING);
    else {
        xhdr h; memset(&h, 0, sizeof h);
        if (bb && blen >= sizeof h) memcpy(&h, bb, sizeof h);
        if (!bb || blen < sizeof h || h.magic != 0x31534758) { free(bb); fail(e, W_BADHDR); }
        else if (h.stage != 5) { free(bb); st = ST_NOTCS; atomic_fetch_add_explicit(&c_notcs, 1, RLX); }
        else {
            const long len = (long)blen;
            uint8_t *b = bb;
            if (b && !build(e, b, (size_t)len)) st = ST_READY;
            else if (!b) fail(e, W_BADHDR);
            else if (e->why == W_NOHEAP) {   // [2.13] what build filled goes, the next build starts from nothing
                atomic_store_explicit(&e->retry_ns, 0, RLX);   // [5.5f.6] (parked for the heaps)
                if (e->c1.cpu) vkn_block_free(&e->c1);
                memset(&e->c1, 0, sizeof e->c1); e->c1_bytes = 0; e->nb = 0; e->pools = e->ndyn_u = e->ndyn_s = e->fitted = 0; memset(e->dyn, 0, sizeof e->dyn);
                st = ST_PARKED; atomic_fetch_add_explicit(&c_parked, 1, RLX);
            }
            free(b);
        }
    }
    if (st == ST_READY) { atomic_fetch_add_explicit(&c_ready, 1, RLX); if (e->fitted) atomic_fetch_add_explicit(&c_fit_progs, 1, RLX); }
    else if (st == ST_FAILED && g_nbad_logged < 8) {
        pthread_mutex_lock(&g_mu);
        if (g_nbad_logged < 8) { snprintf(g_bad_logged[g_nbad_logged++], 17, "%016llx", (unsigned long long)e->key);
            char src[16] = ""; if (e->why == W_SOURCE) snprintf(src, sizeof src, " %u", e->bad_source);   // [2.13] (was "%s%s%u": "too small0")
            LOG(RED "[vkn] comp: compute bundle %016llx not usable: %s%s (its dispatches are dropped)", (unsigned long long)e->key, k_why[e->why], src); }
        pthread_mutex_unlock(&g_mu);
    }
    atomic_fetch_add_explicit(&c_built_ns, vkn_now_ns() - t0, RLX);
    atomic_store_explicit(&e->state, st, memory_order_release);
}
static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (g_qt == g_qh) { g_busy = 0; pthread_cond_broadcast(&g_done_cv); pthread_cond_wait(&g_cv, &g_mu); }
        etr_comp *e = g_q[g_qt++ % Q_N]; g_busy = 1;
        pthread_mutex_unlock(&g_mu);
        work(e);
        pthread_mutex_lock(&g_mu); pthread_cond_broadcast(&g_done_cv); pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}
void etr_vkn_comp_drain(void) {
    pthread_mutex_lock(&g_mu);
    while (g_qt != g_qh || g_busy) pthread_cond_wait(&g_done_cv, &g_mu);
    pthread_mutex_unlock(&g_mu);
}
// mode 1: a dispatch whose program is still being built waits for it (counted)
static int heaps_exist(void) { return etr_vkn_tex_heap_any && etr_vkn_samp_heap_any && etr_vkn_tex_heap_any() && etr_vkn_samp_heap_any(); }
static int wait_ready(const etr_comp *cc) {
    etr_comp *c = (etr_comp *)(uintptr_t)cc;
    int s = atomic_load_explicit(&c->state, memory_order_acquire);
    if (s == ST_PARKED && g_mode == VKN_NATIVE) {   // [2.13] the heaps came after its build: queued again (one caller wins)
        const uint64_t ra = atomic_load_explicit(&c->retry_ns, RLX);   // [5.5f.6] a temporary read failure: not before its time
        if (ra ? vkn_now_ns() < ra : !heaps_exist()) return ST_QUEUED;
        int want = ST_PARKED;
        if (atomic_compare_exchange_strong_explicit(&c->state, &want, ST_QUEUED, memory_order_acq_rel, memory_order_acquire)) {
            pthread_mutex_lock(&g_mu);
            if (g_qh - g_qt < Q_N) { g_q[g_qh++ % Q_N] = c; atomic_fetch_add_explicit(&c_unparked, 1, RLX); pthread_cond_signal(&g_cv); }
            else { atomic_store_explicit(&c->state, ST_FAILED, RLX); atomic_fetch_add_explicit(&c_qlost, 1, RLX); }
            pthread_mutex_unlock(&g_mu);
        }
        s = atomic_load_explicit(&c->state, memory_order_acquire);
    }
    if (s != ST_QUEUED || g_mode != VKN_NATIVE) return s == ST_PARKED ? ST_QUEUED : s;
    const uint64_t t0 = vkn_now_ns(); atomic_fetch_add_explicit(&c_wait, 1, RLX);
    pthread_mutex_lock(&g_mu);
    while ((s = atomic_load_explicit(&c->state, memory_order_acquire)) == ST_QUEUED) {
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += 2;
        if (pthread_cond_timedwait(&g_done_cv, &g_mu, &ts)) break;
    }
    pthread_mutex_unlock(&g_mu);
    atomic_fetch_add_explicit(&c_wait_ns, vkn_now_ns() - t0, RLX);
    return s;
}

// ---------------------------------------------------------------- nvnProgramSetShaders
typedef uint8_t (*fn_pset)(void *, int, const NVNshaderData *);
static fn_pset o_pset;
static uint8_t w_pset(void *p, int n, const NVNshaderData *sd) {
    const uint8_t ok = o_pset ? o_pset(p, n, sd) : 0;
    if (!ok || !sd || n != 1 || !sd[0].control) { if (ok && p) pm_put(p, NULL); return ok; }   // (graphics: two stages and more; a VS-only program is filtered by its bundle header)
    atomic_fetch_add_explicit(&c_progs, 1, RLX);
    char hex[17]; if (xbg_shader_control_key(sd[0].control, hex)) { pm_put(p, NULL); return ok; }
    const uint64_t key = strtoull(hex, NULL, 16);
    etr_comp *e = ent_find(key);
    if (!e) {
        int made = 0;
        pthread_mutex_lock(&g_mu);
        e = ent_get(key, &made);
        if (made) { if (g_qh - g_qt < Q_N) { g_q[g_qh++ % Q_N] = e; atomic_fetch_add_explicit(&c_queued, 1, RLX); pthread_cond_signal(&g_cv); }
                    else { atomic_store_explicit(&e->state, ST_FAILED, RLX); atomic_fetch_add_explicit(&c_qlost, 1, RLX); } }
        pthread_mutex_unlock(&g_mu);
    }
    pm_put(p, e);
    return ok;
}

// ---------------------------------------------------------------- the per-context dispatch state
typedef struct { uint64_t k1, k2; VkDescriptorSet set; } scache;
enum { SC_BITS = 12, SC_N = 1 << SC_BITS, DP_MAX = 48, DP_SETS = 256 };
// [С4/1 26.11] crash27: "the same recording" = the same VkCommandBuffer AND the same recording serial (rid). The engine's ring of 2 gives a
// context the same VkCommandBuffer every other recording; after an odd number of recordings without a dispatch (the menus) the cache
// keyed by cb alone still said "pipeline P / set S bound" in a buffer that had been reset: no vkCmdBindPipeline, vkCmdDispatch with no
// compute pipeline -> Turnip tu_dispatch reads shader->variant of a NULL shader (SIGSEGV addr 0x28). pipe_cb / pipe_rid: where our
// pipeline was really bound - the guard rebinds everything when the cache claims a pipeline this recording never got.
typedef struct {
    VkCommandBuffer cb; uint64_t rid; VkPipeline pipe; VkPipelineLayout pl; VkDescriptorSet set; uint32_t dyn[NB], ndyn; int heaps;
    VkCommandBuffer pipe_cb; uint64_t pipe_rid;
    scache *sc; uint32_t nsc; VkDescriptorPool dp[DP_MAX]; uint32_t ndp;
    etr_vkn_lk lk;   // [3.14] (one writer: the context's recording thread)
} cctx;
static cctx g_cc[ETR_OPS_CTX];
static _Atomic uint64_t c_rec_reuse, c_stale, c_nopipe;   // [С4/1] reused buffer seen by the serial; guard: stale cache rebound; no pipeline: dropped
void etr_vkn_comp_new_recording(int ctx) {
    if (ctx < 0 || ctx >= ETR_OPS_CTX) return;
    cctx *c = &g_cc[ctx]; c->cb = VK_NULL_HANDLE; c->rid = 0; c->pipe = VK_NULL_HANDLE; c->pl = VK_NULL_HANDLE; c->set = VK_NULL_HANDLE; c->ndyn = 0; c->heaps = 0;
}
static void pool_destroy(void *p) { const vkn_dev *d = vkn_device(); if (d) vkDestroyDescriptorPool(d->dev, (VkDescriptorPool)(uintptr_t)p, NULL); }
static void new_generation(cctx *c) {
    for (uint32_t i = 0; i < c->ndp; i++) vkn_retire(pool_destroy, (void *)(uintptr_t)c->dp[i]);
    c->ndp = 0; if (c->sc) memset(c->sc, 0, sizeof *c->sc * SC_N); c->nsc = 0;
    c->set = VK_NULL_HANDLE;
    atomic_fetch_add_explicit(&c_set_gen, 1, RLX);
}
static VkDescriptorPool pool_new(void) {
    const vkn_dev *d = vkn_device(); if (!d) return VK_NULL_HANDLE;
    const VkDescriptorPoolSize ps[6] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, DP_SETS * 4}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, DP_SETS * 6},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, DP_SETS * 8}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, DP_SETS * 8},
                                        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, DP_SETS * 24}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, DP_SETS * 6}};
    const VkDescriptorPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = DP_SETS, .poolSizeCount = 6, .pPoolSizes = ps};
    VkDescriptorPool p = VK_NULL_HANDLE;
    return vkCreateDescriptorPool(d->dev, &ci, NULL, &p) ? VK_NULL_HANDLE : p;
}
static VkDescriptorSet set_alloc(cctx *c, VkDescriptorSetLayout l) {
    const vkn_dev *d = vkn_device(); if (!d) return VK_NULL_HANDLE;
    for (int tries = 0; tries < 2; tries++) {
        if (c->ndp) {
            VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = c->dp[c->ndp - 1], .descriptorSetCount = 1, .pSetLayouts = &l};
            VkDescriptorSet s = VK_NULL_HANDLE;
            if (!vkAllocateDescriptorSets(d->dev, &ai, &s) && s) return s;
        }
        if (c->ndp >= DP_MAX) new_generation(c);
        const VkDescriptorPool p = pool_new(); if (!p) return VK_NULL_HANDLE;
        c->dp[c->ndp++] = p;
    }
    return VK_NULL_HANDLE;
}

// ---------------------------------------------------------------- binding resolution
typedef struct { VkDescriptorType t; VkBuffer buf; uint64_t off, range; VkImageView view; VkSampler samp; VkImageLayout layout; uint32_t dyn; int dynamic; uint64_t gen;
                 vkn_img *im; } rdesc;   // [3.13] im: the game's image of a storage image binding (the verify's scratch twin copies it)
typedef struct { VkBuffer src; uint64_t soff, n; vkn_block blk; int writes; } shadow;
typedef struct { rdesc d[NB]; uint32_t nd; shadow sh[NB]; uint32_t nsh; vkn_block drv0; int has_drv0; int reason; vkn_block sink; int has_sink; } resolved;   // [С4/1 fast28] sink
static int ubo_word(const etr_vkn_ops_ctx *st, uint32_t bank_word, uint32_t *out) {   // xbg_game.cpp bindless::ubo_word (stage 5)
    const uint32_t bank = bank_word >> 16, word = bank_word & 0xffff;
    if (bank < 3 || bank - 3 >= ETR_OPS_SLOTS) return 0;
    const etr_vkn_range *r = &st->ub[5][bank - 3];
    if (!r->addr || (uint64_t)word * 4 + 4 > r->size) return 0;
    const void *p = (const void *)(uintptr_t)(r->addr + (uint64_t)word * 4);
    uint64_t plo, phi; int pw;
    if (!pool_of(p, 4, &plo, &phi, &pw)) return 0;   // the word only: a block may be bound with more than its pool holds
    memcpy(out, p, 4);
    return 1;
}
static uint64_t lighting_bytes(const etr_vkn_ops_ctx *st, const xbind *b, uint64_t a, uint64_t pool_end) {   // bindless::lighting_list_bytes
    uint32_t peer = b->slot ^ 2u, coarse = 0;
    switch (b->slot) {
        case 0x502a8: case 0x502aa: case 0x502e4: case 0x502e6: break;
        case 0x5029e: peer = 0x502a0; coarse = 1024; break; case 0x502a0: peer = 0x5029e; coarse = 1024; break;
        case 0x50244: peer = 0x50246; coarse = 2048; break; case 0x50246: peer = 0x50244; coarse = 2048; break;
        case 0x50316: peer = 0x50318; coarse = 2048; break; case 0x50318: peer = 0x50316; coarse = 2048; break;
        default: return 0;
    }
    uint32_t lo = 0, hi = 0;
    if (!ubo_word(st, peer, &lo) || !ubo_word(st, peer + 1, &hi) || ((uint64_t)hi << 32 | lo) != a) return 0;
    uint64_t bytes = 0;
    if (coarse) { uint32_t cells = 0; if (!ubo_word(st, 0x5039f, &cells)) return 0; bytes = (uint64_t)cells * 7u * coarse * 4u; }
    else { uint32_t s = 0, dd = 0; if (!ubo_word(st, 0x5039a, &s) || !ubo_word(st, 0x5039e, &dd)) return 0; bytes = ((uint64_t)s + dd) * 64u * 4u; }
    return bytes && bytes <= g_ssbo_range && a < pool_end && bytes <= pool_end - a ? bytes : 0;
}
// a buffer range of game memory -> descriptor (dynamic: offset in d->dyn); unaligned -> a shadow. 0 = ok
void etr_vkn_shc_gpu_wrote(uint64_t addr, uint64_t n) __attribute__((weak));   // [4.6 27.11] hle_etr_vkn_shcache.c: game memory the GPU writes
void etr_vkn_shc_gpu_wrote_k(uint64_t addr, uint64_t n, int kind) __attribute__((weak));   // [Р10 3.12] + who (1 = a dispatch's storage binding)
static int buf_desc(resolved *rs, rdesc *d, uint64_t addr, uint64_t n, int storage, int writes, int dynamic, int verify) {
    VkBuffer b = VK_NULL_HANDLE; uint64_t off = 0;
    if (storage && writes && !verify && etr_vkn_shc_gpu_wrote) { if (etr_vkn_shc_gpu_wrote_k) etr_vkn_shc_gpu_wrote_k(addr, n, 1 /* ETR_SHC_W_DISPATCH */); else etr_vkn_shc_gpu_wrote(addr, n); }   // [4.6] (every storage binding of a dispatch may be written)
    if (storage && !verify && etr_vkn_ghost_mem) etr_vkn_ghost_mem(ETR_GW_SSBO_DISP, t_comp_ctx, addr, n);   // [fast33]
    if (t_lk && etr_vkn_lk_resolve) { if (etr_vkn_lk_resolve(t_lk, (const void *)(uintptr_t)addr, n, &b, &off) < 0) return -1; }   // [3.14] cached
    else if (etr_vkn_pool_resolve_any) { if (etr_vkn_pool_resolve_any((const void *)(uintptr_t)addr, n, &b, &off) < 0) return -1; }   // [2.13] + virtual pools
    else { vkn_pool *p = vkn_pool_find((const void *)(uintptr_t)addr, n); if (!p || p->wrapped || vkn_pool_resolve((const void *)(uintptr_t)addr, n, &b, &off)) return -1; }
    const uint64_t al = storage ? g_ssbo_align : g_ubo_align;
    d->buf = b; d->range = n; d->dynamic = dynamic;
    if (off % al) {   // Vulkan cannot bind it where it lies: an aligned copy around the dispatch
        if (verify) { atomic_fetch_add_explicit(&c_shadow, 1, RLX); d->off = 0; return 0; }
        if (rs->nsh >= NB) return -1;
        shadow *s = &rs->sh[rs->nsh];
        if (vkn_block_alloc(VKN_ARENA_RING, (n + 15) & ~15ull, (uint32_t)(al > 256 ? al : 256), &s->blk)) return -1;
        s->src = b; s->soff = off; s->n = n; s->writes = storage && writes; rs->nsh++;
        b = s->blk.buf; off = s->blk.off; d->buf = b;
        atomic_fetch_add_explicit(&c_shadow, 1, RLX);
    }
    if (dynamic) { d->off = 0; d->dyn = (uint32_t)off; if (off > 0xffffffffull) return -1; }
    else d->off = off;
    return 0;
}
static void blk_desc(rdesc *d, const vkn_block *k, uint64_t range) { d->buf = k->buf; d->off = k->off; d->range = range; d->dynamic = 0; }
// [С4/1 fast28] a storage block without a resource: a zeroed 256-byte block of this dispatch (DM_VK_NATIVE_ZEROSINK), never the shared zero
// block (zero uniform blocks read it; a writer scribbled on it); verify mode / switch off / no memory: the shared one, as fast28
static void zero_storage(resolved *rs, rdesc *d, int verify) {
    if (!verify && etr_vkn_zero_sink && etr_vkn_zero_sink()) {
        if (!rs->has_sink && !vkn_block_alloc(VKN_ARENA_RING, 256, 256, &rs->sink)) { memset(rs->sink.cpu, 0, 256); rs->has_sink = 1; }
        if (rs->has_sink) { blk_desc(d, &rs->sink, 256); if (etr_vkn_fault_note) etr_vkn_fault_note(ETR_FN_SINK_COMP, 1); return; }
    }
    blk_desc(d, &g_zero, 256);
}
static int resolve(const etr_comp *e, const etr_vkn_ops_ctx *st, resolved *rs, int verify) {
    memset(rs, 0, offsetof(resolved, sh)); rs->nsh = 0; rs->has_drv0 = 0; rs->has_sink = 0;
    if (!blocks_ready()) return ETR_CD_SET;
    VkSampler defs = VK_NULL_HANDLE;
    for (int i = 0; i < e->nb; i++) {
        const xbind *b = &e->b[i];
        if (b->source == S_TEX_POOL || b->source == S_SAMP_POOL) continue;
        rdesc *d = &rs->d[rs->nd++]; d->t = e->vt[i]; d->im = NULL;   // [3.13]
        switch (b->source) {
        case S_SUPPORT: pthread_mutex_lock(&g_blk_mu); blk_desc(d, &g_support, SUPPORT_BYTES); pthread_mutex_unlock(&g_blk_mu); break;
        case S_C1: if (e->c1.size) blk_desc(d, &e->c1, e->c1.size < g_ubo_range ? e->c1.size : g_ubo_range); else blk_desc(d, &g_zero, 256); break;
        case S_DRIVER0: {
            atomic_fetch_add_explicit(&c_drv0, 1, RLX);
            if (verify) { blk_desc(d, &g_zero, 4096); break; }
            if (rs->has_drv0 || vkn_block_alloc(VKN_ARENA_RING, 4096, 256, &rs->drv0)) return ETR_CD_SET;
            rs->has_drv0 = 1; uint8_t *p = rs->drv0.cpu; memset(p, 0, 4096);
            for (unsigned r = 0; r < 16; r++) {   // fill_driver bank 0, stage 5: storage table 0x310, uniform table 0x210
                const uint32_t sn = (uint32_t)st->sb[5][r].size, un = (uint32_t)st->ub[5][r].size;
                memcpy(p + 0x310 + 16 * r, &st->sb[5][r].addr, 8); memcpy(p + 0x310 + 16 * r + 8, &sn, 4);
                memcpy(p + 0x210 + 16 * r, &st->ub[5][r].addr, 8); memcpy(p + 0x218 + 16 * r, &un, 4);
            }
            blk_desc(d, &rs->drv0, 4096); break;
        }
        case S_UNIFORM: {
            if (b->slot >= ETR_OPS_SLOTS) return ETR_CD_UBO;
            const etr_vkn_range r = st->ub[5][b->slot];
            const int storage = b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            if (!r.addr || !r.size) {
                atomic_fetch_add_explicit(&c_zero_ubo, 1, RLX);
                if (storage) zero_storage(rs, d, verify);   // [С4/1 fast28]
                else { uint64_t zn = b->bytes && b->bytes < 65536 ? (b->bytes + 15) & ~15u : 65536; if (zn > g_ubo_range) zn = g_ubo_range; blk_desc(d, &g_zero, zn); }   // [ubo 29.11] <= maxUniformBufferRange
                if (e->dyn[i]) { d->dynamic = 1; d->dyn = (uint32_t)d->off; d->off = 0; }
                break;
            }
            uint64_t n = r.size;
            if (!storage) { const uint64_t cap = b->bytes ? b->bytes : 65536; if (n > cap) n = cap; n = (n + 15) & ~15ull; if (n > g_ubo_range) { n = g_ubo_range; atomic_fetch_add_explicit(&c_ubo_cut, 1, RLX); } }
            uint64_t plo = 0, phi = 0; int pw = 0;
            if (pool_of((const void *)(uintptr_t)r.addr, 1, &plo, &phi, &pw) && r.addr + n > phi) n = phi - r.addr;   // (rounding past the pool end)
            if (buf_desc(rs, d, r.addr, n, storage, 1, e->dyn[i], verify)) return ETR_CD_UBO;
            break;
        }
        case S_SSBO_UBO: {   // bindless::ubo_storage
            uint32_t lo = 0, hi = 0, sz = 0;
            uint64_t a = 0;
            if (ubo_word(st, b->slot, &lo) && ubo_word(st, b->slot + 1, &hi)) a = lo | (uint64_t)hi << 32;
            uint64_t plo = 0, pend = 0; int pw = 1;
            if (!a || !pool_of((const void *)(uintptr_t)a, 1, &plo, &pend, &pw) || pw) {   // no address / in no pool of ours: a zero buffer, as the translator's
                atomic_fetch_add_explicit(&c_ssbo_how[0], 1, RLX);
                zero_storage(rs, d, verify); if (e->dyn[i]) { d->dynamic = 1; d->dyn = (uint32_t)d->off; d->off = 0; }   // [С4/1 fast28]
                atomic_fetch_add_explicit(&c_zero_ssbo, 1, RLX);
                break;
            }
            const int has = ubo_word(st, b->slot + 2, &sz);
            uint64_t n = lighting_bytes(st, b, a, pend);
            if (n) atomic_fetch_add_explicit(&c_ssbo_how[1], 1, RLX);
            else if (g_ssbo_widen && ((a - plo) % g_ssbo_align) == 0) { n = pend - a; if (n > g_ssbo_range) n = g_ssbo_range; atomic_fetch_add_explicit(&c_ssbo_how[3], 1, RLX); }
            else if (has && sz && sz <= g_ssbo_range && a + sz <= pend) { n = sz; atomic_fetch_add_explicit(&c_ssbo_how[2], 1, RLX); }
            else { n = pend - a; if (n > g_ssbo_range) n = g_ssbo_range; if (n > g_ssbo_cap) n = g_ssbo_cap; atomic_fetch_add_explicit(&c_ssbo_how[3], 1, RLX); }
            if (buf_desc(rs, d, a, n, 1, 1, e->dyn[i], verify)) return ETR_CD_SSBO;
            break;
        }
        case S_TEX_UBO: case S_IMG_UBO: {   // bindless::ubo_handle_peek
            const unsigned type = (b->flags >> 20) & 7; uint32_t t = 0, s = 0; int ok = ubo_word(st, b->slot, &t);
            switch (type) { case 0: break; case 1: ok = ok && ubo_word(st, b->sampler_slot, &s); t |= s; break; case 2: ok = ok && ubo_word(st, b->sampler_slot, &s); t |= s << 20; break;
                            case 3: t |= b->sampler_slot << 20; break; default: ok = 0; }
            if (!ok) t = 0;
            const int img = b->source == S_IMG_UBO;
            VkImageView v = VK_NULL_HANDLE; VkImageUsageFlags u = 0; uint64_t gen = 0; vkn_img *im = NULL; int is_null = 0;
            etr_vkn_need nd; etr_vkn_need_of(b->flags, img, e->ifmt[i], &nd);   // [С4/1 fast28] the view this binding needs (hle_etr_vkn_view.h)
            if (ok && etr_vkn_view_bind) { if (!etr_vkn_view_bind(t & 0xfffff, &nd, &v, &u, &gen, &im, &is_null)) v = VK_NULL_HANDLE; }
            else if (ok && etr_vkn_tex_id_view && !etr_vkn_tex_id_view(t & 0xfffff, &v, &u, &gen, &im)) v = VK_NULL_HANDLE;
            if (v && img && !(u & VK_IMAGE_USAGE_STORAGE_BIT)) v = VK_NULL_HANDLE;
            if (v && im && !verify && vkn_rp_use(im)) v = VK_NULL_HANDLE;   // [2.4] into its resting layout in the frame prologue (no memory: the placeholder)
            if (!v) {
                atomic_fetch_add_explicit(img ? &c_ph_img : &c_ph_tex, 1, RLX); v = g_ph_view; gen = 0;
                if (etr_vkn_view_null && etr_vkn_view_level && etr_vkn_view_level() && nd.has_dim) { const VkImageView nv = etr_vkn_view_null(&nd); if (nv) { v = nv; is_null = 1; } }   // [С4/1 fast28] of the shader's shape
                if (!v && !verify) return ETR_CD_SET;
            }
            if (img && im && !verify && etr_vkn_fault_mark_written) etr_vkn_fault_mark_written(im);   // [С4/1 fast28] its storage no longer holds its texels
            if (img && im && !verify) { vkn_img_stamp_by(im, t_comp_ctx, VKN_WK_STORAGE_DISPATCH);   // [pic29] written now
                if ((__atomic_load_n(&im->alias, __ATOMIC_RELAXED) & ETR_GW_BIT) && etr_vkn_ghost_img) etr_vkn_ghost_img(im, t_comp_ctx, VKN_WK_STORAGE_DISPATCH); }   // [fast33]
            else if (im && !verify && etr_vkn_stale_sampled) etr_vkn_stale_sampled(im, t & 0xfffff, t_comp_ctx, 1);   // [pic29] sampled long after its last write?
            d->view = v; d->gen = gen; d->im = img && !is_null && v != g_ph_view ? im : NULL;   // [3.13]
            // the layout rule of our images (plan 3.8): an image that can be a storage image stays in GENERAL, the others are sampled read-only
            d->layout = v == g_ph_view || is_null || img || (u & VK_IMAGE_USAGE_STORAGE_BIT) ? VK_IMAGE_LAYOUT_GENERAL : im ? vkn_rp_rest(im) : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (!img) {
                const int dref = (b->flags >> 14) & 1;
                VkSampler smp = ok ? (etr_vkn_samp_id_use ? etr_vkn_samp_id_use(t >> 20, dref) : etr_vkn_samp_id ? etr_vkn_samp_id(t >> 20) : VK_NULL_HANDLE) : VK_NULL_HANDLE;
                if (!smp) { if (!defs) defs = vkn_sampler_default(); smp = defs; atomic_fetch_add_explicit(&c_ph_samp, 1, RLX); }
                d->samp = smp;
            }
            break;
        }
        default: return ETR_CD_FAILED;
        }
    }
    return ETR_CD_OK;
}
static void key_of(const etr_comp *e, const resolved *rs, uint64_t *k1, uint64_t *k2) {
    uint64_t a = 1469598103934665603ull ^ (uint64_t)(uintptr_t)e, b = 0x9e3779b97f4a7c15ull + (uint64_t)(uintptr_t)e->dsl;
    for (uint32_t i = 0; i < rs->nd; i++) {
        const rdesc *d = &rs->d[i];
        const uint64_t v[6] = {(uint64_t)d->t ^ (uint64_t)d->layout << 32, (uint64_t)(uintptr_t)d->buf, d->off, d->range, (uint64_t)(uintptr_t)d->view ^ (uint64_t)(uintptr_t)d->samp << 1, d->gen};
        for (int j = 0; j < 6; j++) { a = (a ^ v[j]) * 1099511628211ull; b = (b ^ (v[j] + 0x632be59bd9b4e019ull)) * 0xff51afd7ed558ccdull; b ^= b >> 29; }
    }
    *k1 = a | 1; *k2 = b;
}
static void set_write(const etr_comp *e, const resolved *rs, VkDescriptorSet s) {   // [wide ballot 26.11] (was inside set_for)
    VkWriteDescriptorSet w[NB]; VkDescriptorBufferInfo bi[NB]; VkDescriptorImageInfo ii[NB]; uint32_t nw = 0;
    for (uint32_t j = 0, bj = 0; j < rs->nd; j++) {
        while (bj < e->nb && (e->b[bj].source == S_TEX_POOL || e->b[bj].source == S_SAMP_POOL)) bj++;
        const rdesc *d = &rs->d[j]; const xbind *b = &e->b[bj++];
        VkWriteDescriptorSet *x = &w[nw]; memset(x, 0, sizeof *x);
        x->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; x->dstSet = s; x->dstBinding = b->binding; x->descriptorCount = 1; x->descriptorType = d->t;
        if (d->view) { ii[nw] = (VkDescriptorImageInfo){d->samp, d->view, d->layout}; x->pImageInfo = &ii[nw]; }
        else { bi[nw] = (VkDescriptorBufferInfo){d->buf, d->off, d->range}; x->pBufferInfo = &bi[nw]; }
        nw++;
    }
    vkUpdateDescriptorSets(vkn_device()->dev, nw, w, 0, NULL);
}
static VkDescriptorSet set_for(cctx *c, const etr_comp *e, const resolved *rs) {
    if (!c->sc) { c->sc = calloc(SC_N, sizeof *c->sc); if (!c->sc) return VK_NULL_HANDLE; }
    uint64_t k1, k2; key_of(e, rs, &k1, &k2);
    uint32_t i = (uint32_t)(k1 >> (64 - SC_BITS)), n = 0;
    for (; n < SC_N && c->sc[i].k1; n++, i = (i + 1) & (SC_N - 1)) if (c->sc[i].k1 == k1 && c->sc[i].k2 == k2) { atomic_fetch_add_explicit(&c_set_hit, 1, RLX); return c->sc[i].set; }
    if (c->nsc >= SC_N * 3 / 4) { new_generation(c); i = (uint32_t)(k1 >> (64 - SC_BITS)); }
    const VkDescriptorSet s = set_alloc(c, e->dsl); if (!s) return VK_NULL_HANDLE;
    set_write(e, rs, s);
    for (; c->sc[i].k1; i = (i + 1) & (SC_N - 1)) {}
    c->sc[i] = (scache){k1, k2, s}; c->nsc++;
    atomic_fetch_add_explicit(&c_set_new, 1, RLX);
    return s;
}

// ---------------------------------------------------------------- [wide ballot 26.11] DM_VK_NATIVE_WIDEBALLOT=2: the wide module against its twin
// A module the chain made wide (hle_etr_vkn_spv.cpp bit 8) also gets its lone-lane twin (today's exact form, same layout). On the first 8
// dispatches of the module and then on every DM_VK_NATIVE_WIDEBALLOT_EVERY-th (64), before the real dispatch: every storage buffer the
// dispatch binds is copied (after a full barrier), the twin runs with those copies in its set; then the wide module runs on the real buffers
// (the game goes on with the wide result), they are copied out, and a small compare shader (hle_etr_vkn_comp_wcmp.comp) sums two mixes and the
// xor of every word of both versions, order-free: the lists may legally hold their entries in another order, the multiset of words must be
// the same. Three frames later (vkn_retire) the CPU reads the sums: equal / DIFFER (red line naming the bundle, the buffer and its size).
// Not compared (counted): more than 8 storage buffers or one over 4 MB, two overlapping ranges of one buffer (copies would break the
// aliasing), an unaligned binding (a shadow), no ring memory. [3.13] Storage images are compared now (below).
static const uint32_t k_wcmp_spv[] = {
#include "hle_etr_vkn_comp_wcmp.inc"
};
// [3.13 26.11] The same machinery for every twin kind (e->twin: 1 wide ballot vs lone-lane, 2 warp32 by list A vs lone-lane, 3 our patches
// DM_VK_NATIVE_SH vs the unpatched chain) and now with STORAGE IMAGES too: the twin gets a scratch image of the same shape (vkn_img_create
// with the bound image's description, the same view over it), the bound range is copied into it before the twin; after the real dispatch
// both ranges are copied into ring blocks and compared by the same shader, positionally (an image has no order-free reading). Buffers stay
// compared as multisets (lists); a DIFFER of a buffer whose word positions moved but whose multiset is equal is counted as "moved", not as
// different. Not compared (counted): a depth / compressed / unknown-size image, an image range over 4 MB, more than 4 images.
enum { WV_MAXB = 8, WV_MAXI = 4, WV_N = WV_MAXB + WV_MAXI, WV_MAXW = 1u << 20 };
typedef struct {
    uint64_t key; uint32_t n; uint8_t kind;
    uint32_t words[WV_N]; uint8_t is_img[WV_N]; vkn_block cp[WV_N], real[WV_N], res;
    VkBuffer src[WV_N]; uint64_t soff[WV_N];
    vkn_img *im[WV_N], *scr[WV_N]; vkn_view_desc vd[WV_N]; uint32_t texel[WV_N];   // images: the bound one, its scratch twin, the bound view
} wv_job;
static pthread_once_t g_wv_once = PTHREAD_ONCE_INIT;
static VkShaderModule g_wv_mod; static VkDescriptorSetLayout g_wv_dsl; static VkPipelineLayout g_wv_pl; static VkPipeline g_wv_pipe;
static int g_wv_every = 64;
static _Atomic uint64_t c_wv_disp, c_wv_eq, c_wv_ne, c_wv_pos, c_wv_skip[7];   // skips: 0 image, 1 too many / big, 2 aliased, 3 shadow, 4 memory, 5 no compare pipeline, 6 image shape
static _Atomic uint64_t c_wv_k_disp[5], c_wv_k_eq[5], c_wv_k_ne[5], c_wv_img;   // [3.13] by twin kind; images compared ([5.6] kind 4)
static const char *const k_wv_skip[7] = {"storage image", "too many / too big", "aliased ranges", "shadow", "ring memory", "no compare pipeline", "image format / size"};
static const char *const k_wv_kind[5] = {"-", "wide ballot (DM_VK_NATIVE_WIDEBALLOT=2): the wide module vs its lone-lane twin",
                                         "warp32 list A (DM_VK_NATIVE_WARP32_LIST=2): warp32 vs today's lone-lane",
                                         "our patches (DM_VK_NATIVE_SH=2): patched vs unpatched",
                                         "our cluster module (DM_VK_NATIVE_CLUSTER=2): the game's vs ours"};
static void wv_make(void) {
    const vkn_dev *d = vkn_device(); if (!d) return;
    const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_wcmp_spv, .pCode = k_wcmp_spv};
    VkDescriptorSetLayoutBinding lb[3]; for (uint32_t i = 0; i < 3; i++) lb[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb};
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    if (vkn_drvw_csm(d->dev, &mi, NULL, &g_wv_mod) || vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g_wv_dsl)) return;
    const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_wv_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(d->dev, &pi, NULL, &g_wv_pl)) return;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g_wv_pl};
    ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = g_wv_mod, .pName = "main"};
    if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_wv_pipe)) g_wv_pipe = VK_NULL_HANDLE;
}
static void wv_free(wv_job *j) {
    for (uint32_t i = 0; i < j->n; i++) { if (j->cp[i].buf) vkn_block_free(&j->cp[i]); if (j->real[i].buf) vkn_block_free(&j->real[i]); if (j->scr[i]) vkn_img_release(j->scr[i]); }
    if (j->res.buf) vkn_block_free(&j->res);
    free(j);
}
// [3.13] bytes of a texel of the colour formats a storage image can have (0 = not compared)
static uint32_t wv_texel(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16_SFLOAT: return 2;
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return 4;
    case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_SFLOAT: return 8;
    case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    default: return 0;
    }
}
static uint32_t wv_mip(uint32_t v, uint32_t l) { v >>= l; return v ? v : 1; }
static uint64_t wv_img_bytes(const vkn_img *im, const vkn_view_desc *v, uint32_t texel) {   // the bound levels x layers, tightly packed
    uint64_t n = 0;
    for (uint32_t l = v->base_level; l < v->base_level + v->levels; l++)
        n += (uint64_t)wv_mip(im->d.w, l) * wv_mip(im->d.h, l) * (im->d.type == VK_IMAGE_TYPE_3D ? wv_mip(im->d.d, l) : 1) * v->layers * texel;
    return n;
}
// the bound range of image entry i, image <-> image (copy = 1) or image -> block (copy = 0)
static void wv_img_copy(VkCommandBuffer cb, const wv_job *j, uint32_t i, VkImage from, VkImage to, const vkn_block *blk) {
    const vkn_img *im = j->im[i]; const vkn_view_desc *v = &j->vd[i]; uint64_t at = blk ? blk->off : 0;
    for (uint32_t l = v->base_level; l < v->base_level + v->levels; l++) {
        const VkExtent3D ex = {wv_mip(im->d.w, l), wv_mip(im->d.h, l), im->d.type == VK_IMAGE_TYPE_3D ? wv_mip(im->d.d, l) : 1};
        const VkImageSubresourceLayers sl = {VK_IMAGE_ASPECT_COLOR_BIT, l, v->base_layer, v->layers};
        if (!blk) { const VkImageCopy r = {sl, {0, 0, 0}, sl, {0, 0, 0}, ex}; vkCmdCopyImage(cb, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &r); }
        else { const VkBufferImageCopy r = {at, 0, 0, sl, {0, 0, 0}, ex}; vkCmdCopyImageToBuffer(cb, from, VK_IMAGE_LAYOUT_GENERAL, blk->buf, 1, &r); at += (uint64_t)ex.width * ex.height * ex.depth * v->layers * j->texel[i]; }
    }
}
static _Atomic uint32_t g_wv_logged;
static void wv_read(void *p) {   // three frames later: the GPU is done with the recording
    wv_job *j = p; const volatile uint32_t *r = (const volatile uint32_t *)j->res.cpu; int bad = -1; uint64_t pos = 0;
    for (uint32_t i = 0; i < j->n; i++) {
        const volatile uint32_t *q = r + i * 8;
        pos += q[6];
        const int ne = j->is_img[i] || j->kind == 4 ? q[6] != 0 : (q[0] != q[1] || q[2] != q[3] || q[4] != q[5]);   // images by position, buffers as multisets ([5.6] bits: by position)
        if (ne && bad < 0) bad = (int)i;
    }
    atomic_fetch_add_explicit(&c_wv_pos, pos, RLX);
    const int k = j->kind < 5 ? j->kind : 0;
    if (k == 4 && etr_vkn_clu_note) { etr_vkn_clu_note(ETR_CLU_N_CMP, j->key); etr_vkn_clu_note(bad < 0 ? ETR_CLU_N_EQ : ETR_CLU_N_NE, j->key); }
    if (bad < 0) { atomic_fetch_add_explicit(&c_wv_eq, 1, RLX); atomic_fetch_add_explicit(&c_wv_k_eq[k], 1, RLX); }
    else {
        atomic_fetch_add_explicit(&c_wv_ne, 1, RLX); atomic_fetch_add_explicit(&c_wv_k_ne[k], 1, RLX);
        if (atomic_fetch_add_explicit(&g_wv_logged, 1, RLX) < 16)
            LOG(RED "[vkn] verify %s: bundle %016llx: %s %d of %u (%u words) holds OTHER words after the real module than after its twin (multiset sums %08x / %08x, "
                "%08x / %08x, xor %08x / %08x; %u positions differ)%s", k_wv_kind[k], (unsigned long long)j->key, j->is_img[bad] ? "storage image" : "storage buffer", bad, j->n,
                j->words[bad], r[bad * 8 + 0], r[bad * 8 + 1], r[bad * 8 + 2], r[bad * 8 + 3], r[bad * 8 + 4], r[bad * 8 + 5], r[bad * 8 + 6],
                k == 1 ? " - the wide rewrite is not exact for it: DM_VK_NATIVE_WIDEBALLOT=0 to run without it"
                : k == 2 ? " - lone-lane and warp32 differ here: lone-lane is not exact for it (warp32 is, PC 20 / 20): this module wants the list on"
                : k == 4 ? " - our cluster module and the game's set other bits: DM_VK_NATIVE_CLUSTER_SKIP=<this key> keeps the game's; tell the 5.6 owner"
                : " - our patch changed the result: DM_VK_NATIVE_SH_SKIP=<this key> and tell the 3.13 owner");
    }
    wv_free(j);
}
static int wv_due(etr_comp *e) {
    const uint64_t n = atomic_fetch_add_explicit(&e->wv_n, 1, RLX);
    return n < 8 || (g_wv_every > 0 && n % (uint64_t)g_wv_every == 0);
}
static wv_job *wv_twin(VkCommandBuffer cb, cctx *c, etr_comp *e, const resolved *rs, VkDescriptorSet set, const uint32_t *dyn, uint32_t nd,
                       uint32_t x, uint32_t y, uint32_t z, VkBuffer ibuf, uint64_t ioff) {
    if (!wv_due(e)) return NULL;
    pthread_once(&g_wv_once, wv_make);
    int skip = -1; uint32_t sb[WV_N], nsb = 0, si[WV_N], nsi = 0;
    if (!g_wv_pipe) skip = 5;
    else if (rs->nsh) skip = 3;
    for (uint32_t i = 0; i < rs->nd && skip < 0; i++) {
        const rdesc *d = &rs->d[i];
        if (d->t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
            if (!d->im) continue;   // the placeholder / a null image of the shader's shape: nothing of the game's to compare
            if (nsi >= WV_MAXI) { skip = 1; break; }
            si[nsi++] = i;
        } else if (d->t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || d->t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) {
            if (nsb >= WV_MAXB || d->range / 4 > WV_MAXW || d->range < 4) { skip = 1; break; }
            sb[nsb++] = i;
        }
    }
    for (uint32_t a = 0; a < nsb && skip < 0; a++) for (uint32_t b = a + 1; b < nsb && skip < 0; b++) {
        const rdesc *p = &rs->d[sb[a]], *q = &rs->d[sb[b]];
        const uint64_t po = p->dynamic ? p->dyn : p->off, qo = q->dynamic ? q->dyn : q->off;
        if (p->buf == q->buf && po < qo + q->range && qo < po + p->range) skip = 2;
    }
    for (uint32_t a = 0; a < nsi && skip < 0; a++) for (uint32_t b = a + 1; b < nsi && skip < 0; b++) if (rs->d[si[a]].im == rs->d[si[b]].im) skip = 2;
    wv_job *j = skip < 0 ? calloc(1, sizeof *j) : NULL;
    if (skip < 0 && !j) skip = 4;
    if (j) {
        j->key = e->key; j->kind = e->twin;
        if (vkn_block_alloc(VKN_ARENA_RING, WV_N * 8 * 4, 256, &j->res)) skip = 4;
        else memset(j->res.cpu, 0, WV_N * 8 * 4);
        for (uint32_t i = 0; i < nsb && skip < 0; i++) {
            const rdesc *d = &rs->d[sb[i]]; const uint64_t n = (d->range + 15) & ~15ull;
            j->words[i] = (uint32_t)(d->range / 4); j->src[i] = d->buf; j->soff[i] = d->dynamic ? d->dyn : d->off;
            if (vkn_block_alloc(VKN_ARENA_RING, n, (uint32_t)(g_ssbo_align > 256 ? g_ssbo_align : 256), &j->cp[i]) ||
                vkn_block_alloc(VKN_ARENA_RING, n, (uint32_t)(g_ssbo_align > 256 ? g_ssbo_align : 256), &j->real[i])) { j->n = i + 1; skip = 4; break; }
            j->n = i + 1;
        }
        for (uint32_t q = 0; q < nsi && skip < 0; q++) {   // [3.13] images: the bound view, a scratch image of the same shape, blocks for both results
            const rdesc *d = &rs->d[si[q]]; const uint32_t i = j->n;
            vkn_img *im = d->im; vkn_view_desc vd;
            const uint32_t tb = wv_texel(im->d.format);
            if (!vkn_img_view_desc(im, d->view, &vd) || !tb || wv_texel(vd.format ? vd.format : im->d.format) != tb || vkn_fmt_is_depth(im->d.format) || im->d.samples > 1) { skip = 6; break; }
            if (!vd.levels) vd.levels = 1;
            if (!vd.layers) vd.layers = 1;
            const uint64_t bytes = wv_img_bytes(im, &vd, tb);
            if (!bytes || bytes / 4 > WV_MAXW || bytes % 4) { skip = bytes % 4 ? 6 : 1; break; }
            vkn_img_desc dd = im->d; dd.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
            const char *why = NULL; vkn_img *sc = vkn_img_create(&dd, 0x5733ull, &why);
            j->n = i + 1; j->is_img[i] = 1; j->im[i] = im; j->scr[i] = sc; j->vd[i] = vd; j->texel[i] = tb; j->words[i] = (uint32_t)(bytes / 4);
            if (!sc || vkn_img_bind(sc) != 1) { skip = 4; break; }
            if (vkn_block_alloc(VKN_ARENA_RING, (bytes + 15) & ~15ull, 256, &j->cp[i]) || vkn_block_alloc(VKN_ARENA_RING, (bytes + 15) & ~15ull, 256, &j->real[i])) { skip = 4; break; }
        }
        if (skip >= 0) { wv_free(j); j = NULL; }
    }
    if (skip >= 0) { atomic_fetch_add_explicit(&c_wv_skip[skip], 1, RLX); return NULL; }
    VkDescriptorSet s2 = set_alloc(c, e->dsl);
    VkImageView sv[WV_N] = {0};
    for (uint32_t i = 0; i < j->n; i++) if (j->is_img[i] && !(sv[i] = vkn_img_view(j->scr[i], &j->vd[i]))) s2 = VK_NULL_HANDLE;
    if (!s2) { atomic_fetch_add_explicit(&c_wv_skip[4], 1, RLX); wv_free(j); return NULL; }
    // the scratch images into GENERAL (they are new: UNDEFINED), then the copies (after everything before: the game's barrier names the
    // compute stage, not ours)
    {
        VkImageMemoryBarrier ib[WV_N]; uint32_t ni = 0;
        for (uint32_t i = 0; i < j->n; i++) if (j->is_img[i]) {
            VkImageMemoryBarrier *b = &ib[ni++]; memset(b, 0, sizeof *b);
            b->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER; b->dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b->oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b->newLayout = VK_IMAGE_LAYOUT_GENERAL; b->srcQueueFamilyIndex = b->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b->image = j->scr[i]->img;
            b->subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, j->scr[i]->d.levels ? j->scr[i]->d.levels : 1, 0, j->scr[i]->d.layers ? j->scr[i]->d.layers : 1};
        }
        if (ni) vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, ni, ib);
    }
    const vkn_dep in = {VKN_S2_ALL_COMMANDS, VKN_S2_TRANSFER, VKN_A2_MEMORY_WRITE, VKN_A2_TRANSFER_READ | VKN_A2_TRANSFER_WRITE, 0}; vkn_cmd_dep(cb, &in);
    for (uint32_t i = 0; i < j->n; i++) {
        if (j->is_img[i]) wv_img_copy(cb, j, i, j->im[i]->img, j->scr[i]->img, NULL);
        else { const VkBufferCopy bc = {j->soff[i], j->cp[i].off, (uint64_t)j->words[i] * 4}; vkCmdCopyBuffer(cb, j->src[i], j->cp[i].buf, 1, &bc); }
    }
    const vkn_dep to_cs = {VKN_S2_TRANSFER, VKN_S2_COMPUTE, VKN_A2_TRANSFER_WRITE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, 0}; vkn_cmd_dep(cb, &to_cs);
    static __thread resolved r2;
    memcpy(&r2, rs, sizeof r2);
    for (uint32_t i = 0, b = 0, q = 0; i < j->n; i++) {
        if (j->is_img[i]) { r2.d[si[q++]].view = sv[i]; continue; }
        rdesc *d = &r2.d[sb[b++]]; d->buf = j->cp[i].buf; if (d->dynamic) { d->off = 0; d->dyn = (uint32_t)j->cp[i].off; } else d->off = j->cp[i].off;
    }
    set_write(e, &r2, s2);
    uint32_t dyn2[NB], nd2 = 0; for (uint32_t i = 0; i < r2.nd; i++) if (r2.d[i].dynamic) dyn2[nd2++] = r2.d[i].dyn;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipe2);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 0, 1, &s2, nd2, dyn2);
    if (ibuf) vkCmdDispatchIndirect(cb, ibuf, ioff); else vkCmdDispatch(cb, x, y, z);
    const vkn_dep cs_cs = {VKN_S2_COMPUTE, VKN_S2_COMPUTE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, 0}; vkn_cmd_dep(cb, &cs_cs);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipe);   // back to what the dispatch had bound (the heaps sets stay: same layout)
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 0, 1, &set, nd, dyn);
    (void)c;
    return j;
}
// [5.6 2.12] The twin of kind 4 (our module of hle_etr_vkn_clu.c against the game's): only the bindings our module writes are copied (the
// inputs are read where they lie, by both), and not one block a binding: the bound ranges (each capped at WV_OUT_CAP) are joined by buffer
// where they overlap or lie close (WV_OUT_GAP), so two bindings over one memory stay one memory for the twin as for the real dispatch.
// The twin runs on the copies before the real dispatch; wv_compare then compares each joined range word by word (wv_read: by position).
enum { WV_OUT_N = 8, WV_OUT_GAP = 65536 };
static const uint64_t WV_OUT_CAP = 4u << 20, WV_OUT_MAXW = 65535u * 64u;   // bytes a binding; words a joined range (the compare's groups)
static _Atomic uint64_t c_wv_out_skip;
static wv_job *wv_twin_out(VkCommandBuffer cb, cctx *c, etr_comp *e, const resolved *rs, VkDescriptorSet set, const uint32_t *dyn, uint32_t nd,
                           uint32_t x, uint32_t y, uint32_t z, VkBuffer ibuf, uint64_t ioff) {
    if (!wv_due(e)) return NULL;
    pthread_once(&g_wv_once, wv_make);
    uint32_t ob[WV_OUT_N]; const int no = etr_vkn_clu_outputs ? etr_vkn_clu_outputs(e->key, ob, WV_OUT_N) : 0;
    int skip = !g_wv_pipe ? 5 : rs->nsh ? 3 : no <= 0 ? 1 : -1;
    int di[WV_OUT_N], grp[WV_OUT_N]; uint64_t at[WV_OUT_N], len[WV_OUT_N];
    struct { VkBuffer b; uint64_t lo, hi; } sp[WV_OUT_N]; int ns = 0;
    for (int k = 0; k < no && skip < 0; k++) {   // the descriptor of each output (rs->d follows e->b without the pool arrays)
        di[k] = -1;
        for (int i = 0, jd = 0; i < e->nb; i++) {
            if (e->b[i].source == S_TEX_POOL || e->b[i].source == S_SAMP_POOL) continue;
            if (e->b[i].binding == ob[k]) di[k] = jd;
            jd++;
        }
        if (di[k] < 0) { skip = 1; break; }
        const rdesc *d = &rs->d[di[k]];
        if ((d->t != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && d->t != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) || d->range < 4) { skip = 1; break; }
        at[k] = d->dynamic ? d->dyn : d->off; len[k] = (d->range < WV_OUT_CAP ? d->range : WV_OUT_CAP) & ~3ull;
        int s = 0;
        for (; s < ns; s++) if (sp[s].b == d->buf && at[k] <= sp[s].hi + WV_OUT_GAP && sp[s].lo <= at[k] + len[k] + WV_OUT_GAP) break;
        if (s == ns) { sp[ns].b = d->buf; sp[ns].lo = at[k]; sp[ns].hi = at[k] + len[k]; ns++; }
        else { if (at[k] < sp[s].lo) sp[s].lo = at[k]; if (at[k] + len[k] > sp[s].hi) sp[s].hi = at[k] + len[k]; }
    }
    for (int again = 1; again && skip < 0;) {   // ranges a later binding joined may now touch each other
        again = 0;
        for (int a = 0; a < ns && !again; a++) for (int b = a + 1; b < ns && !again; b++)
            if (sp[a].b == sp[b].b && sp[b].lo <= sp[a].hi + WV_OUT_GAP && sp[a].lo <= sp[b].hi + WV_OUT_GAP) {
                if (sp[b].lo < sp[a].lo) sp[a].lo = sp[b].lo;
                if (sp[b].hi > sp[a].hi) sp[a].hi = sp[b].hi;
                sp[b] = sp[--ns]; again = 1;
            }
    }
    for (int k = 0; k < no && skip < 0; k++) {
        const rdesc *d = &rs->d[di[k]]; grp[k] = -1;
        for (int s = 0; s < ns; s++) if (sp[s].b == d->buf && at[k] >= sp[s].lo && at[k] + len[k] <= sp[s].hi) grp[k] = s;
        if (grp[k] < 0) skip = 1;
    }
    for (int s = 0; s < ns && skip < 0; s++) if ((sp[s].hi - sp[s].lo) / 4 > WV_OUT_MAXW) skip = 1;
    wv_job *j = skip < 0 ? calloc(1, sizeof *j) : NULL;
    if (skip < 0 && !j) skip = 4;
    if (j) {
        j->key = e->key; j->kind = 4;
        if (vkn_block_alloc(VKN_ARENA_RING, WV_N * 8 * 4, 256, &j->res)) skip = 4;
        else memset(j->res.cpu, 0, WV_N * 8 * 4);
        for (int s = 0; s < ns && skip < 0; s++) {
            const uint64_t n = sp[s].hi - sp[s].lo, al = g_ssbo_align > 256 ? g_ssbo_align : 256;
            j->words[s] = (uint32_t)(n / 4); j->src[s] = sp[s].b; j->soff[s] = sp[s].lo; j->n = (uint32_t)s + 1;
            if (vkn_block_alloc(VKN_ARENA_RING, (n + 15) & ~15ull, (uint32_t)al, &j->cp[s]) || vkn_block_alloc(VKN_ARENA_RING, (n + 15) & ~15ull, (uint32_t)al, &j->real[s])) skip = 4;
        }
        if (skip >= 0) { wv_free(j); j = NULL; }
    }
    if (skip >= 0) {
        atomic_fetch_add_explicit(&c_wv_skip[skip], 1, RLX); atomic_fetch_add_explicit(&c_wv_out_skip, 1, RLX);
        if (etr_vkn_clu_note) etr_vkn_clu_note(ETR_CLU_N_SKIP, e->key);
        return NULL;
    }
    const VkDescriptorSet s2 = set_alloc(c, e->dsl);
    if (!s2) { atomic_fetch_add_explicit(&c_wv_skip[4], 1, RLX); if (etr_vkn_clu_note) etr_vkn_clu_note(ETR_CLU_N_SKIP, e->key); wv_free(j); return NULL; }
    const vkn_dep in = {VKN_S2_ALL_COMMANDS, VKN_S2_TRANSFER, VKN_A2_MEMORY_WRITE, VKN_A2_TRANSFER_READ | VKN_A2_TRANSFER_WRITE, 0}; vkn_cmd_dep(cb, &in);
    for (uint32_t s = 0; s < j->n; s++) { const VkBufferCopy bc = {j->soff[s], j->cp[s].off, (uint64_t)j->words[s] * 4}; vkCmdCopyBuffer(cb, j->src[s], j->cp[s].buf, 1, &bc); }
    const vkn_dep to_cs = {VKN_S2_TRANSFER, VKN_S2_COMPUTE, VKN_A2_TRANSFER_WRITE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, 0}; vkn_cmd_dep(cb, &to_cs);
    static __thread resolved r2;
    memcpy(&r2, rs, sizeof r2);
    for (int k = 0; k < no; k++) {   // each output into its joined copy, at its place in the joined range, as long as the copy holds it
        rdesc *d = &r2.d[di[k]]; const int s = grp[k]; const uint64_t o = j->cp[s].off + (at[k] - sp[s].lo);
        d->buf = j->cp[s].buf; d->range = len[k];
        if (d->dynamic) { d->off = 0; d->dyn = (uint32_t)o; } else d->off = o;
    }
    set_write(e, &r2, s2);
    uint32_t dyn2[NB], nd2 = 0; for (uint32_t i = 0; i < r2.nd; i++) if (r2.d[i].dynamic) dyn2[nd2++] = r2.d[i].dyn;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipe2);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 0, 1, &s2, nd2, dyn2);
    if (ibuf) vkCmdDispatchIndirect(cb, ibuf, ioff); else vkCmdDispatch(cb, x, y, z);
    const vkn_dep cs_cs = {VKN_S2_COMPUTE, VKN_S2_COMPUTE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, 0}; vkn_cmd_dep(cb, &cs_cs);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipe);   // back to what the dispatch had bound (the heaps sets stay: same layout)
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 0, 1, &set, nd, dyn);
    return j;
}
static void *g_wv_last;   // host tests: the result block of the last comparison (etr_vkn_comp_wv_last)
void *etr_vkn_comp_wv_last(void);
void *etr_vkn_comp_wv_last(void) { return g_wv_last; }
static void wv_compare(VkCommandBuffer cb, cctx *c, wv_job *j) {
    const vkn_dep out = {VKN_S2_COMPUTE, VKN_S2_TRANSFER, VKN_A2_SHADER_WRITE, VKN_A2_TRANSFER_READ, 0}; vkn_cmd_dep(cb, &out);
    for (uint32_t i = 0; i < j->n; i++) {
        if (j->is_img[i]) { wv_img_copy(cb, j, i, j->im[i]->img, VK_NULL_HANDLE, &j->real[i]); wv_img_copy(cb, j, i, j->scr[i]->img, VK_NULL_HANDLE, &j->cp[i]); atomic_fetch_add_explicit(&c_wv_img, 1, RLX); }
        else { const VkBufferCopy bc = {j->soff[i], j->real[i].off, (uint64_t)j->words[i] * 4}; vkCmdCopyBuffer(cb, j->src[i], j->real[i].buf, 1, &bc); }
    }
    const vkn_dep to_cs = {VKN_S2_TRANSFER, VKN_S2_COMPUTE, VKN_A2_TRANSFER_WRITE, VKN_A2_SHADER_READ, 0}; vkn_cmd_dep(cb, &to_cs);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_wv_pipe);
    for (uint32_t i = 0; i < j->n; i++) {
        const VkDescriptorSet s = set_alloc(c, g_wv_dsl); if (!s) continue;
        const VkDescriptorBufferInfo bi[3] = {{j->real[i].buf, j->real[i].off, (uint64_t)j->words[i] * 4}, {j->cp[i].buf, j->cp[i].off, (uint64_t)j->words[i] * 4}, {j->res.buf, j->res.off, WV_N * 8 * 4}};
        VkWriteDescriptorSet w[3]; memset(w, 0, sizeof w);
        for (uint32_t k = 0; k < 3; k++) { w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[k].dstSet = s; w[k].dstBinding = k; w[k].descriptorCount = 1; w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[k].pBufferInfo = &bi[k]; }
        vkUpdateDescriptorSets(vkn_device()->dev, 3, w, 0, NULL);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_wv_pl, 0, 1, &s, 0, NULL);
        const uint32_t pc[2] = {j->words[i], i}; vkCmdPushConstants(cb, g_wv_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
        vkCmdDispatch(cb, (j->words[i] + 63) / 64, 1, 1);
    }
    const vkn_dep h = vkn_dep_host(); vkn_cmd_dep(cb, &h);
    c->pipe = VK_NULL_HANDLE; c->pl = VK_NULL_HANDLE; c->set = VK_NULL_HANDLE; c->ndyn = 0; c->heaps = 0;   // another layout was bound: everything again
    atomic_fetch_add_explicit(&c_wv_disp, 1, RLX); atomic_fetch_add_explicit(&c_wv_k_disp[j->kind < 5 ? j->kind : 0], 1, RLX);
    g_wv_last = j->res.cpu;
    vkn_retire(wv_read, j);
}

// ---------------------------------------------------------------- dispatch
static void shadow_dep(VkCommandBuffer cb, int after) {   // transfer -> compute (in), compute -> transfer (out)
    const vkn_dep d = after ? (vkn_dep){VKN_S2_COMPUTE, VKN_S2_TRANSFER, VKN_A2_SHADER_WRITE, VKN_A2_TRANSFER_READ, 0}
                            : (vkn_dep){VKN_S2_TRANSFER | VKN_S2_COMPUTE, VKN_S2_TRANSFER | VKN_S2_COMPUTE, VKN_A2_TRANSFER_WRITE | VKN_A2_SHADER_WRITE,
                                        VKN_A2_TRANSFER_READ | VKN_A2_TRANSFER_WRITE | VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE | VKN_A2_UNIFORM_READ, 0};
    vkn_cmd_dep(cb, &d);
}
int etr_vkn_comp_dispatch(VkCommandBuffer cb, int ctx, const etr_vkn_ops_ctx *st, const etr_comp *e, uint32_t x, uint32_t y, uint32_t z, VkBuffer ibuf, uint64_t ioff) {
    int r = ETR_CD_OK;
    if (!e) r = ETR_CD_NOPROG;
    else { const int s = wait_ready(e); r = s == ST_READY ? ETR_CD_OK : s == ST_QUEUED ? ETR_CD_PENDING : ETR_CD_FAILED; }
    if (r || !cb || ctx < 0 || ctx >= ETR_OPS_CTX) { atomic_fetch_add_explicit(&c_disp_fail[r ? r : ETR_CD_SET], 1, RLX); return r ? r : ETR_CD_SET; }
    cctx *c = &g_cc[ctx];
    const uint64_t rid = st ? st->rid : 0;
    if (c->cb != cb || (etr_vkn_ops_rec_keyed() && c->rid != rid)) {   // [С4/1 26.11] a new recording, also on the same VkCommandBuffer
        if (c->cb == cb) atomic_fetch_add_explicit(&c_rec_reuse, 1, RLX);
        etr_vkn_comp_new_recording(ctx); c->cb = cb; c->rid = rid;
    }
    if (!e->pipe || !e->pl) {   // [С4/1] never a dispatch without a pipeline of ours (the driver dereferences the bound shader)
        if (!atomic_fetch_add_explicit(&c_nopipe, 1, RLX)) LOG(RED "[vkn] comp: a dispatch of bundle %016llx without a pipeline / layout: dropped (counted in the comp dispatches line)", (unsigned long long)e->key);
        atomic_fetch_add_explicit(&c_disp_fail[ETR_CD_SET], 1, RLX); return ETR_CD_SET;
    }
    if (c->pipe && (c->pipe_cb != cb || c->pipe_rid != rid)) {   // [С4/1] the guard: the cache names a pipeline this recording never bound
        if (!atomic_fetch_add_explicit(&c_stale, 1, RLX))
            LOG(RED "[vkn] comp: context %d: the cache said pipeline bound, but not in this recording (command buffer reused by the ring, DM_VK_NATIVE_RECID=%d): "
                "pipeline / sets bound again (crash27 guard; counted in the comp dispatches line)", ctx, etr_vkn_ops_rec_keyed());
        etr_vkn_comp_new_recording(ctx); c->cb = cb; c->rid = rid;
    }
    static __thread resolved rs;
    t_comp_ctx = ctx;   // [pic29]
    t_lk = g_cfast ? &c->lk : NULL;   // [3.14]
    r = resolve(e, st, &rs, 0);
    t_lk = NULL;
    const VkDescriptorSet set = r ? VK_NULL_HANDLE : set_for(c, e, &rs);
    if (!r && !set) r = ETR_CD_SET;
    if (r) {
        for (uint32_t i = 0; i < rs.nsh; i++) vkn_block_free(&rs.sh[i].blk);
        if (rs.has_drv0) vkn_block_free(&rs.drv0);
        if (rs.has_sink) vkn_block_free(&rs.sink);   // [С4/1 fast28]
        atomic_fetch_add_explicit(&c_disp_fail[r], 1, RLX); return r;
    }
    if (rs.nsh) {   // shadows in
        for (uint32_t i = 0; i < rs.nsh; i++) { const VkBufferCopy bc = {rs.sh[i].soff, rs.sh[i].blk.off, rs.sh[i].n}; vkCmdCopyBuffer(cb, rs.sh[i].src, rs.sh[i].blk.buf, 1, &bc); }
        shadow_dep(cb, 0);
    }
    if (c->pipe != e->pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipe); c->pipe = e->pipe; c->pipe_cb = cb; c->pipe_rid = rid; atomic_fetch_add_explicit(&c_pipe_bind, 1, RLX); }
    uint32_t dyn[NB], nd = 0;
    for (uint32_t i = 0; i < rs.nd; i++) if (rs.d[i].dynamic) dyn[nd++] = rs.d[i].dyn;   // (binding order = the set layout's dynamic order: bindings ascend in the bundles)
    if (c->set != set || c->pl != e->pl || c->ndyn != nd || memcmp(c->dyn, dyn, sizeof *dyn * nd)) {
        if (c->pl != e->pl) c->heaps = 0;   // [2.3 26.11] set 0 bound with another layout disturbs sets 1 / 2 (Vulkan's compatibility rule): the heaps again
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 0, 1, &set, nd, dyn);
        c->set = set; c->pl = e->pl; c->ndyn = nd; memcpy(c->dyn, dyn, sizeof *dyn * nd); atomic_fetch_add_explicit(&c_set_bind, 1, RLX);
    }
    if (e->pools && !c->heaps) {
        vkn_heap *th = (vkn_heap *)etr_vkn_tex_heap_any(), *sh = (vkn_heap *)etr_vkn_samp_heap_any();
        const VkDescriptorSet hs[2] = {vkn_heap_set(th), vkn_heap_set(sh)};
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 1, 2, hs, 0, NULL); c->heaps = 1;
    }
    wv_job *wj = !e->pipe2 ? NULL : e->twin == 4 ? wv_twin_out(cb, c, (etr_comp *)e, &rs, set, dyn, nd, x, y, z, ibuf, ioff)   // [5.6] our cluster module
                                                  : wv_twin(cb, c, (etr_comp *)e, &rs, set, dyn, nd, x, y, z, ibuf, ioff);    // [wide ballot 26.11] =2: the twin first, on copies
    if (e->own && etr_vkn_clu_note) etr_vkn_clu_note(ETR_CLU_N_DISP, e->key);   // [5.6]
    vkn_mprof_dispatch((uint32_t)ctx, cb, e->key);   // [2.8] compute groups of the profiler
    if (ibuf) { vkCmdDispatchIndirect(cb, ibuf, ioff); atomic_fetch_add_explicit(&c_disp_ind, 1, RLX); }
    else vkCmdDispatch(cb, x, y, z);
    if (wj) wv_compare(cb, c, wj);
    if (etr_vkn_fault_dispatch) etr_vkn_fault_dispatch(ctx, rid, e->key, ibuf != VK_NULL_HANDLE, x, y, z);   // [С4/1 fast28] the crumbs of a fault report
    atomic_fetch_add_explicit(&c_disp, 1, RLX); atomic_fetch_add_explicit((_Atomic uint64_t *)&e->dispatches, 1, RLX);
    if (rs.nsh) {   // shadows out (the written ones back), then free them after the frame
        int any = 0; for (uint32_t i = 0; i < rs.nsh; i++) any |= rs.sh[i].writes;
        if (any) {
            shadow_dep(cb, 1);
            for (uint32_t i = 0; i < rs.nsh; i++) if (rs.sh[i].writes) { const VkBufferCopy bc = {rs.sh[i].blk.off, rs.sh[i].soff, rs.sh[i].n}; vkCmdCopyBuffer(cb, rs.sh[i].blk.buf, rs.sh[i].src, 1, &bc); }
            const vkn_dep d = {VKN_S2_TRANSFER, VKN_S2_ALL_COMMANDS, VKN_A2_TRANSFER_WRITE, VKN_A2_MEMORY_READ | VKN_A2_MEMORY_WRITE, 0}; vkn_cmd_dep(cb, &d);
        }
        for (uint32_t i = 0; i < rs.nsh; i++) vkn_retire_block(&rs.sh[i].blk);
        c->set = VK_NULL_HANDLE;   // (a set naming a shadow block is not reused: the block goes)
    }
    if (rs.has_drv0) { vkn_retire_block(&rs.drv0); c->set = VK_NULL_HANDLE; }
    if (rs.has_sink) { vkn_retire_block(&rs.sink); c->set = VK_NULL_HANDLE; }   // [С4/1 fast28] (a set naming it is not reused)
    return ETR_CD_OK;
}
int etr_vkn_comp_verify(int ctx, const etr_vkn_ops_ctx *st, const etr_comp *e) {
    (void)ctx;
    atomic_fetch_add_explicit(&c_verify, 1, RLX);
    int r = ETR_CD_OK;
    if (!e) r = ETR_CD_NOPROG;
    else { const int s = atomic_load_explicit(&e->state, memory_order_acquire); r = s == ST_READY ? ETR_CD_OK : s == ST_QUEUED || s == ST_PARKED ? ETR_CD_PENDING : ETR_CD_FAILED; }
    if (!r) { static __thread resolved rs; r = resolve(e, st, &rs, 1); }
    if (r) atomic_fetch_add_explicit(&c_verify_fail[r], 1, RLX);
    return r;
}

// ---------------------------------------------------------------- [3.9] GPU-written pool memory: the boot self-test
static const uint32_t k_st_spv[] = {   // st.comp: layout(local_size_x = 64); buffer B { uint d[]; }; push { uint pattern, words; }; d[i] = i ^ pattern
#include "hle_etr_vkn_comp_st.inc"
};
static int selftest_use(int use, VkPipeline pipe, VkPipelineLayout pl, VkDescriptorSetLayout dsl, const char **why) {
    const vkn_dev *d = vkn_device();
    enum { WORDS = 16384 };
    vkn_pool *p = vkn_pool_create(WORDS * 4, 4096, use, 0x5354, why);
    if (!p) return -2;
    int bad = 0;
    const VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    const VkDescriptorPoolCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    VkDescriptorPool dp = VK_NULL_HANDLE; VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(d->dev, &dci, NULL, &dp)) { *why = "descriptor pool"; vkn_pool_release(p); return -2; }
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dsl};
    if (vkAllocateDescriptorSets(d->dev, &ai, &set)) { *why = "descriptor set"; vkDestroyDescriptorPool(d->dev, dp, NULL); vkn_pool_release(p); return -2; }
    const VkDescriptorBufferInfo bi = {p->buf, p->buf_off, WORDS * 4};
    const VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
    vkUpdateDescriptorSets(d->dev, 1, &w, 0, NULL);
    for (uint32_t round = 0; round < 2 && !bad; round++) {
        const uint32_t pc[2] = {0x5a5a0000u + round * 0x1111u, WORDS};
        memset(p->cpu, 0xcd, WORDS * 4); vkn_pool_flush(p, 0, WORDS * 4);   // the CPU's stale lines, as the game leaves them
        VkCommandBuffer cb = vkn_once_begin();
        if (!cb) { *why = "one-shot command buffer"; bad = -2; break; }
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
        vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
        vkCmdDispatch(cb, WORDS / 64, 1, 1);
        const vkn_dep h = vkn_dep_host(); vkn_cmd_dep(cb, &h);
        if (vkn_once_end(cb)) { *why = "submit"; bad = -2; break; }
        if (!p->coherent) { const VkMappedMemoryRange mr = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = p->mem, .offset = 0, .size = VK_WHOLE_SIZE}; vkInvalidateMappedMemoryRanges(d->dev, 1, &mr); }
        const volatile uint32_t *v = (const volatile uint32_t *)p->cpu;
        for (uint32_t i = 0; i < WORDS; i++) if (v[i] != (i ^ pc[0])) { bad = 1; *why = round ? "second round stale (GPU cache or CPU lines)" : "the CPU does not see the compute shader's writes"; break; }
    }
    vkDestroyDescriptorPool(d->dev, dp, NULL);
    vkn_pool_release(p);
    return bad;
}
int etr_vkn_comp_selftest(void) {
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_st_spv, .pCode = k_st_spv};
    VkShaderModule m = VK_NULL_HANDLE; VkDescriptorSetLayout dsl = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE; VkPipeline pipe = VK_NULL_HANDLE;
    const VkDescriptorSetLayoutBinding lb = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &lb};
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    int failed = 0, tested = 0; char b[600]; int o = 0;
    if (vkn_drvw_csm(d->dev, &mi, NULL, &m) || vkCreateDescriptorSetLayout(d->dev, &li, NULL, &dsl)) { LOG(RED "[vkn] comp self-test: module / set layout refused"); failed = 1; goto out; }
    { const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
      if (vkCreatePipelineLayout(d->dev, &pi, NULL, &pl)) { LOG(RED "[vkn] comp self-test: pipeline layout refused"); failed = 1; goto out; } }
    { VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl};
      ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"};
      if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipe) || !pipe) { LOG(RED "[vkn] comp self-test: pipeline refused"); failed = 1; goto out; } }
    for (int use = 0; use < VKN_PU_N; use++) {
        if (vkn_pool_use_type(use) < 0) continue;
        const char *why = "-"; const int r = selftest_use(use, pipe, pl, dsl, &why);
        if (r == -2) { o += snprintf(b + o, sizeof b - (size_t)o, "%s%s: not run (%s)", o ? "; " : "", vkn_pool_use_name(use), why); continue; }
        tested++; failed += r != 0;
        o += snprintf(b + o, sizeof b - (size_t)o, "%s%s (type %d%s): %s", o ? "; " : "", vkn_pool_use_name(use), vkn_pool_use_type(use), vkn_pool_use_coherent(use) ? ", coherent" : ", flushed",
                      r ? why : "ok");
    }
    LOG("%s[vkn] comp self-test (plan 3.9: a compute shader writes pool memory, host barrier, the CPU reads, 2 rounds): %d of %d uses %s; %s",
        failed ? RED : "", tested - failed, tested, failed ? "PASSED, the rest FAILED - the GPU-written data of those pools reaches the CPU stale" : "passed", o ? b : "no pool use on");
out:
    if (pipe) vkDestroyPipeline(d->dev, pipe, NULL);
    if (pl) vkDestroyPipelineLayout(d->dev, pl, NULL);
    if (dsl) vkDestroyDescriptorSetLayout(d->dev, dsl, NULL);
    if (m) vkDestroyShaderModule(d->dev, m, NULL);
    return failed;
}

// ---------------------------------------------------------------- census / install
void etr_vkn_comp_census(void) {
    if (!g_on) return;
    static uint64_t last;
    const uint64_t k = atomic_load(&c_progs) + atomic_load(&c_ready) * 3 + atomic_load(&c_disp) * 5 + atomic_load(&c_verify) * 7;
    if (k == last) return;
    last = k;
    uint64_t fl = 0; for (int i = 1; i < W_N; i++) if (i != W_NOHEAP && i != W_TRANSIENT) fl += atomic_load(&c_failed[i]);   // [2.13] (parked programs are not failed)
    LOG("[vkn] comp programs: one-stage programs %llu, bundles queued %llu (lost %llu): compute ready %llu, not compute %llu, failed %llu (missing %llu, bad %llu, source %llu, "
        "pools %llu, SPIR-V %llu, module %llu, layout %llu, pipeline %llu, no device %llu); [2.13] pool arrays fitted to the heap %llu in %llu programs (DM_VK_NATIVE_POOLFIT=%d), "
        "parked before the heaps %llu (built again %llu), [5.5f.6] parked after a temporary read failure %llu; pool arrays moved %llu, warp rewrites %llu; build %.0f ms; waits at a dispatch %llu (%.1f ms); "
        "program map full %llu; subgroup %u, dynamic limits %u / %u; [ubo 29.11] buffer limits per stage %u / %u, bundles over them %llu; [1.3] modules dropped after their pipelines %llu",
        (unsigned long long)atomic_load(&c_progs), (unsigned long long)atomic_load(&c_queued), (unsigned long long)atomic_load(&c_qlost), (unsigned long long)atomic_load(&c_ready),
        (unsigned long long)atomic_load(&c_notcs), (unsigned long long)fl, (unsigned long long)atomic_load(&c_failed[W_MISSING]), (unsigned long long)atomic_load(&c_failed[W_BADHDR]),
        (unsigned long long)atomic_load(&c_failed[W_SOURCE]) + atomic_load(&c_failed[W_COUNT]), (unsigned long long)atomic_load(&c_failed[W_POOLS]), (unsigned long long)atomic_load(&c_failed[W_SPV]),
        (unsigned long long)atomic_load(&c_failed[W_MODULE]), (unsigned long long)atomic_load(&c_failed[W_LAYOUT]), (unsigned long long)atomic_load(&c_failed[W_PIPE]),
        (unsigned long long)atomic_load(&c_failed[W_NODEV]), (unsigned long long)atomic_load(&c_fit), (unsigned long long)atomic_load(&c_fit_progs), g_poolfit,
        (unsigned long long)atomic_load(&c_parked), (unsigned long long)atomic_load(&c_unparked), (unsigned long long)atomic_load(&c_failed[W_TRANSIENT]), (unsigned long long)atomic_load(&c_pool_moved), (unsigned long long)atomic_load(&c_spv_rw), atomic_load(&c_built_ns) / 1e6,
        (unsigned long long)atomic_load(&c_wait), atomic_load(&c_wait_ns) / 1e6, (unsigned long long)atomic_load(&c_pm_full), g_subgroup, g_dyn_ubo, g_dyn_ssbo,
        g_ps_ubo, g_ps_ssbo, (unsigned long long)atomic_load(&c_lim_over), (unsigned long long)atomic_load(&c_mod_drop));
    {   // [pic29 26.11] the old path's compute chain on our modules: lone-lane > 0 expected on a 64 / 128-lane subgroup (fast29: 0 = raw warp idioms)
        const int cs = etr_vkn_spv_cs_mode ? etr_vkn_spv_cs_mode() : -1;
        const uint64_t lone = atomic_load(&c_cs_rw[0]), w32 = atomic_load(&c_cs_rw[1]), opt = atomic_load(&c_cs_rw[2]);
        LOG("%s[vkn] comp rewrites [pic29] (DM_VK_NATIVE_CSREWRITE=%d): modules rewritten %llu of %llu; lone-lane %llu, warp32 %llu, warp32 by DM_GFX_LIGHTING_WARP32 / "
            "DM_GFX_WARP32_KEYS %llu; NaN min/max %llu, ldc fold %llu, forward temps %llu, ldc canon %llu, f2i %llu; subgroup %u",
            cs == 1 && g_subgroup > 32 && !lone && !w32 && !opt && atomic_load(&c_ready) ? RED : "", cs, (unsigned long long)atomic_load(&c_spv_rw), (unsigned long long)atomic_load(&c_ready),
            (unsigned long long)lone, (unsigned long long)w32, (unsigned long long)opt, (unsigned long long)atomic_load(&c_cs_rw[4]), (unsigned long long)atomic_load(&c_cs_rw[5]),
            (unsigned long long)atomic_load(&c_cs_rw[6]), (unsigned long long)atomic_load(&c_cs_rw[7]), (unsigned long long)atomic_load(&c_cs_rw[8]), g_subgroup);
    }
    {   // [wide ballot 26.11] the warp-aggregated append on the full subgroup; =2: the comparison with the lone-lane twin
        const int wm = etr_vkn_spv_wide_mode ? etr_vkn_spv_wide_mode() : -1; char sk[200]; int o = 0; sk[0] = 0;
        for (int i = 0; i < 7; i++) { const uint64_t v = atomic_load(&c_wv_skip[i]); if (v) o += snprintf(sk + o, sizeof sk - (size_t)o, "%s%s %llu", o ? ", " : "", k_wv_skip[i], (unsigned long long)v); if (o >= (int)sizeof sk) break; }
        const uint64_t ne = atomic_load(&c_wv_ne);
        LOG("%s[vkn] wide ballot [26.11] (DM_VK_NATIVE_WIDEBALLOT=%d): modules wide %llu, workgroup = warp kept raw %llu (DM_VK_NATIVE_WGWARP), lone-lane %llu; "
            "verify: twins %llu (failed %llu), dispatches compared %llu: equal %llu, DIFFER %llu (word positions moved %llu); not compared: %s",
            ne || (wm == 2 && atomic_load(&c_wv_twin_fail)) ? RED : "", wm, (unsigned long long)atomic_load(&c_cs_rw[3]), (unsigned long long)atomic_load(&c_cs_rw[9]),
            (unsigned long long)atomic_load(&c_cs_rw[0]), (unsigned long long)atomic_load(&c_wv_twins), (unsigned long long)atomic_load(&c_wv_twin_fail),
            (unsigned long long)atomic_load(&c_wv_disp), (unsigned long long)atomic_load(&c_wv_eq), (unsigned long long)ne, (unsigned long long)atomic_load(&c_wv_pos), o ? sk : "-");
    }
    {   // [3.13 26.11] our exact patches and the warp32 list; the comparison by twin kind (images included)
        char sh[600]; sh[0] = 0; if (etr_vkn_spv_sh_report) etr_vkn_spv_sh_report(sh, sizeof sh);
        const uint64_t ne3 = atomic_load(&c_wv_k_ne[3]), ne1 = atomic_load(&c_wv_k_ne[1]);
        LOG("%s[vkn] sh [3.13 26.11]: %s; verify by twin: wide ballot %llu compared (equal %llu, DIFFER %llu), warp32 list A %llu (equal %llu, lone-lane differs %llu), "
            "our patches %llu (equal %llu, DIFFER %llu); storage images compared %llu", ne3 || ne1 ? RED : "", sh[0] ? sh : "-",
            (unsigned long long)atomic_load(&c_wv_k_disp[1]), (unsigned long long)atomic_load(&c_wv_k_eq[1]), (unsigned long long)ne1,
            (unsigned long long)atomic_load(&c_wv_k_disp[2]), (unsigned long long)atomic_load(&c_wv_k_eq[2]), (unsigned long long)atomic_load(&c_wv_k_ne[2]),
            (unsigned long long)atomic_load(&c_wv_k_disp[3]), (unsigned long long)atomic_load(&c_wv_k_eq[3]), (unsigned long long)ne3, (unsigned long long)atomic_load(&c_wv_img));
    }
    if (etr_vkn_clu_census) etr_vkn_clu_census();   // [5.6 2.12]
    uint64_t df = 0, vf = 0; for (int i = 1; i < ETR_CD_N; i++) { df += atomic_load(&c_disp_fail[i]); vf += atomic_load(&c_verify_fail[i]); }
    LOG("%s[vkn] comp dispatches: recorded %llu (indirect %llu), dropped %llu (no program %llu, pending %llu, failed program %llu, UBO %llu, SSBO %llu, set %llu); verified (mode 2) %llu, would drop %llu "
        "(no program %llu, pending %llu, failed %llu, UBO %llu, SSBO %llu, set %llu); sets new %llu / reused %llu, generations %llu, set binds %llu, pipeline binds %llu; shadows %llu; "
        "placeholders: texture %llu, image %llu, sampler %llu; zero UBO %llu, zero SSBO %llu; SSBO from UBO: none %llu, lighting ABI %llu, word+2 %llu, pool rest %llu; driver0 blocks %llu; UBO cut to the limit %llu; "
        "[С4/1] new recordings on a reused command buffer %llu (DM_VK_NATIVE_RECID=%d), guard: stale pipeline rebound %llu, no pipeline dropped %llu",
        df || vf || atomic_load(&c_stale) || atomic_load(&c_nopipe) ? RED : "", (unsigned long long)atomic_load(&c_disp), (unsigned long long)atomic_load(&c_disp_ind), (unsigned long long)df,
        (unsigned long long)atomic_load(&c_disp_fail[ETR_CD_NOPROG]), (unsigned long long)atomic_load(&c_disp_fail[ETR_CD_PENDING]), (unsigned long long)atomic_load(&c_disp_fail[ETR_CD_FAILED]),
        (unsigned long long)atomic_load(&c_disp_fail[ETR_CD_UBO]), (unsigned long long)atomic_load(&c_disp_fail[ETR_CD_SSBO]), (unsigned long long)atomic_load(&c_disp_fail[ETR_CD_SET]),
        (unsigned long long)atomic_load(&c_verify), (unsigned long long)vf, (unsigned long long)atomic_load(&c_verify_fail[ETR_CD_NOPROG]),
        (unsigned long long)atomic_load(&c_verify_fail[ETR_CD_PENDING]), (unsigned long long)atomic_load(&c_verify_fail[ETR_CD_FAILED]), (unsigned long long)atomic_load(&c_verify_fail[ETR_CD_UBO]),
        (unsigned long long)atomic_load(&c_verify_fail[ETR_CD_SSBO]), (unsigned long long)atomic_load(&c_verify_fail[ETR_CD_SET]), (unsigned long long)atomic_load(&c_set_new),
        (unsigned long long)atomic_load(&c_set_hit), (unsigned long long)atomic_load(&c_set_gen), (unsigned long long)atomic_load(&c_set_bind), (unsigned long long)atomic_load(&c_pipe_bind),
        (unsigned long long)atomic_load(&c_shadow), (unsigned long long)atomic_load(&c_ph_tex), (unsigned long long)atomic_load(&c_ph_img), (unsigned long long)atomic_load(&c_ph_samp),
        (unsigned long long)atomic_load(&c_zero_ubo), (unsigned long long)atomic_load(&c_zero_ssbo), (unsigned long long)atomic_load(&c_ssbo_how[0]), (unsigned long long)atomic_load(&c_ssbo_how[1]),
        (unsigned long long)atomic_load(&c_ssbo_how[2]), (unsigned long long)atomic_load(&c_ssbo_how[3]), (unsigned long long)atomic_load(&c_drv0), (unsigned long long)atomic_load(&c_ubo_cut),
        (unsigned long long)atomic_load(&c_rec_reuse), etr_vkn_ops_rec_keyed(), (unsigned long long)atomic_load(&c_stale), (unsigned long long)atomic_load(&c_nopipe));
}
// host tests: a counter by name (0 = unknown name)
uint64_t etr_vkn_comp_stat(const char *n);
uint64_t etr_vkn_comp_stat(const char *n) {
    static const struct { const char *n; _Atomic uint64_t *c; } t[] = {
        {"progs", &c_progs}, {"queued", &c_queued}, {"ready", &c_ready}, {"notcs", &c_notcs}, {"moved", &c_pool_moved}, {"wait", &c_wait}, {"disp", &c_disp}, {"disp_ind", &c_disp_ind},
        {"set_new", &c_set_new}, {"set_hit", &c_set_hit}, {"set_gen", &c_set_gen}, {"shadow", &c_shadow}, {"ph_tex", &c_ph_tex}, {"ph_img", &c_ph_img}, {"ph_samp", &c_ph_samp},
        {"zero_ubo", &c_zero_ubo}, {"zero_ssbo", &c_zero_ssbo}, {"ssbo_none", &c_ssbo_how[0]}, {"ssbo_light", &c_ssbo_how[1]}, {"ssbo_size", &c_ssbo_how[2]}, {"ssbo_rest", &c_ssbo_how[3]},
        {"drv0", &c_drv0}, {"verify", &c_verify}, {"pipe_bind", &c_pipe_bind}, {"set_bind", &c_set_bind},
        {"fail_noprog", &c_disp_fail[ETR_CD_NOPROG]}, {"fail_failed", &c_disp_fail[ETR_CD_FAILED]}, {"fail_ubo", &c_disp_fail[ETR_CD_UBO]}, {"fail_ssbo", &c_disp_fail[ETR_CD_SSBO]},
        {"fail_set", &c_disp_fail[ETR_CD_SET]}, {"vfail_noprog", &c_verify_fail[ETR_CD_NOPROG]}, {"vfail_failed", &c_verify_fail[ETR_CD_FAILED]},
        {"bad_source", &c_failed[W_SOURCE]}, {"bad_pools", &c_failed[W_POOLS]}, {"bad_missing", &c_failed[W_MISSING]},
        {"fit", &c_fit}, {"fit_progs", &c_fit_progs}, {"parked", &c_parked}, {"unparked", &c_unparked},   // [2.13]
        {"rec_reuse", &c_rec_reuse}, {"stale", &c_stale}, {"nopipe", &c_nopipe},   // [С4/1 26.11]
        {"wide", &c_cs_rw[3]}, {"wgwarp", &c_cs_rw[9]}, {"lone", &c_cs_rw[0]}, {"wv_twins", &c_wv_twins}, {"wv_twin_fail", &c_wv_twin_fail}, {"wv_disp", &c_wv_disp},   // [wide ballot 26.11]
        {"wv_eq", &c_wv_eq}, {"wv_ne", &c_wv_ne}, {"wv_skip_img", &c_wv_skip[0]}, {"wv_skip_big", &c_wv_skip[1]}, {"wv_skip_alias", &c_wv_skip[2]}, {"wv_skip_shadow", &c_wv_skip[3]},
        {"wv_skip_shape", &c_wv_skip[6]}, {"wv_img", &c_wv_img}, {"wv_k2_disp", &c_wv_k_disp[2]}, {"wv_k2_ne", &c_wv_k_ne[2]}, {"wv_k3_disp", &c_wv_k_disp[3]}, {"wv_k3_ne", &c_wv_k_ne[3]},   // [3.13]
        {"wv_k4_disp", &c_wv_k_disp[4]}, {"wv_k4_eq", &c_wv_k_eq[4]}, {"wv_k4_ne", &c_wv_k_ne[4]}, {"wv_out_skip", &c_wv_out_skip}};   // [5.6]
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, n)) return atomic_load(t[i].c);
    return 0;
}
int etr_vkn_comp_install(int mode) {
    if (g_on) return 0;
    g_mode = mode;
    { const char *f = getenv("DM_VK_NATIVE_POOLFIT"); g_poolfit = !(f && *f && atoi(f) == 0); }   // [2.13]
    { const char *f = getenv("DM_VK_NATIVE_DRAWFAST"); g_cfast = !(f && *f && atoi(f) == 0); }   // [3.14] the lookup cache of the dispatches
    { const char *f = getenv("DM_VK_NATIVE_WIDEBALLOT_EVERY"); if (f && *f) g_wv_every = atoi(f); }   // [wide ballot 26.11]
    const char *e = getenv("DM_GFX_UBO_SSBO_CAP"); if (e && *e) { const uint64_t v = strtoull(e, NULL, 0); if (v) g_ssbo_cap = v; }
    { const char *f = getenv("DM_VK_NATIVE_SSBO_WIDEN"); g_ssbo_widen = !(f && *f && atoi(f) == 0); }   // [fast40]
    if (etr_vkn_alongside("nvnProgramSetShaders", (void *)w_pset, (void **)&o_pset)) { LOG(RED "[vkn] comp: the nvnProgramSetShaders wrapper could not be registered: no compute programs"); return -1; }
    pthread_t t;
    if (pthread_create(&t, NULL, worker, NULL)) { LOG(RED "[vkn] comp: no worker thread"); return -1; }
    pthread_detach(t);
    g_on = 1;
    return 0;
}
#endif
