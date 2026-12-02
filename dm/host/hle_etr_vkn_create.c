// [ETERNAL route B] Package 1.5, the other resources (docs/NATIVE_PLAN_2026-11-25.md 3.6 / 3.7, 2.6; docs/native/ETR-MAP-1.md 7 - 9):
// samplers and the sampler heap, shader modules from the packs, and the census of the GPU waits (Н2). Alongside the old path at
// DM_VK_NATIVE=2 (DM_VK_NATIVE_TEX=1, hle_etr_vkn_tex.c reads the switch); DM_VK_NATIVE=0 never gets here.
//   nvnSamplerInitialize          our VkSampler from the HLE's samp_par (vkn_heap deduplicates: Eternal makes many equal samplers);
//                                 NVN modes Vulkan lacks are mapped to the nearest and counted (mirror-clamp without the extension,
//                                 MIRROR_CLAMP_TO_BORDER, custom border colours, min / max reduction: stage 2);
//   nvnSamplerPoolInitialize      our sampler heap; nvnSamplerPoolRegisterSampler: its entry;
//   nvnProgramSetShaders          the key of every stage (xbg_shader_control_key: the same SHA-256 of the 0x880-byte control section
//                                 the translator names its bundles by) -> a worker thread reads <packs>/<key>.xgs (header checked as the
//                                 translator's make_shader does) and makes OUR VkShaderModule from the bundle's SPIR-V. No pipelines yet,
//                                 and none of the translator's load-time rewrites (its stage-set / bindless-set / point-size rewrites
//                                 target its own descriptor layout; stage 2 brings ours). DM_VK_NATIVE_MODULE_MB (default 64) caps the
//                                 SPIR-V route B keeps in modules; beyond it the bundles are only read and checked (counted);
//   nvnSyncWait                   Н2: who waits for the GPU and how long - per call site (main offset of the NVN call), calls, total /
//                                 longest ms, timeouts; a line every 10 s.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_smod.h"   // [1.3 27.11] DM_VK_NATIVE_SPV_KEEP, the live bytes of every module (weak)
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_tex.h"
#include "hle_etr_vkn_shlib.h"   // [3.2]

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
static int g_on; static uint8_t *g_base;
int xbg_shader_control_key(const void *control_0x880, char out_hex17[17]);   // gfx/vulkan/engine/xbg_shader_key.c (pure)
const char *dm_vk_shader_directory(void) __attribute__((weak));               // android/vulkan_present.cpp
extern int dm_vk_mirror_clamp __attribute__((weak));
extern int dm_vk_sampler_minmax __attribute__((weak));

// ---------------------------------------------------------------- samplers
static _Atomic int g_cmp_by_use = 1, g_samp_fix = 1;
void etr_vkn_create_cmp_by_use_set(int on) { atomic_store_explicit(&g_cmp_by_use, on ? 1 : 0, memory_order_release); }
int etr_vkn_create_cmp_by_use(void) { return atomic_load_explicit(&g_cmp_by_use, memory_order_acquire); }
void etr_vkn_create_samp_fix_set(int on) { atomic_store_explicit(&g_samp_fix, on ? 1 : 0, memory_order_release); }
int etr_vkn_create_samp_fix(void) { return atomic_load_explicit(&g_samp_fix, memory_order_acquire); }
static _Atomic uint64_t c_samp, c_samp_ref, c_samp_mirror, c_samp_border, c_samp_reduce, c_samp_reduce_on, c_samp_aniso, c_samp_cmp_strip, c_samp_cmp_force, c_sreg, c_sreg_out, c_sreg_nopool, c_sreg_unknown;
uint64_t etr_vkn_samp_cmp_stripped(void) { return atomic_load_explicit(&c_samp_cmp_strip, RLX); }   // ids whose compare sampler was used in a plain sample
uint64_t etr_vkn_samp_cmp_forced(void) { return atomic_load_explicit(&c_samp_cmp_force, RLX); }     // ids whose plain sampler was used in a Dref sample
enum { SO_BITS = 12, SO_N = 1 << SO_BITS };
typedef struct { const void *obj; VkSampler s, cmp; uint8_t kind; } sobj;   // kind: 1 = NVN compare sampler (s = compare off), 2 = plain (cmp = compare forced on)
static sobj g_so[SO_N]; static uint32_t g_nso; static pthread_mutex_t g_so_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t sh(const void *o) { return (uint32_t)(((uint64_t)(uintptr_t)o >> 4) * 0x9e3779b97f4a7c15ull >> (64 - SO_BITS)); }
static void so_put(const void *o, VkSampler s, VkSampler cmp, uint8_t kind) {   // (sampler objects are few and long-lived; a full table drops new ones: registration remakes them)
    pthread_mutex_lock(&g_so_mu);
    uint32_t i = sh(o), k = 0;
    for (; k < SO_N && g_so[i].obj && g_so[i].obj != o; k++) i = (i + 1) & (SO_N - 1);
    if (k < SO_N && (g_so[i].obj == o || g_nso < SO_N * 3 / 4)) { if (!g_so[i].obj) g_nso++; g_so[i].obj = o; g_so[i].s = s; g_so[i].cmp = cmp; g_so[i].kind = kind; }
    pthread_mutex_unlock(&g_so_mu);
}
static VkSampler so_get(const void *o, VkSampler *cmp, uint8_t *kind) {
    pthread_mutex_lock(&g_so_mu);
    VkSampler s = VK_NULL_HANDLE, c = VK_NULL_HANDLE; uint8_t kd = 0;
    for (uint32_t i = sh(o), k = 0; k < SO_N && g_so[i].obj; k++, i = (i + 1) & (SO_N - 1)) if (g_so[i].obj == o) { s = g_so[i].s; c = g_so[i].cmp; kd = g_so[i].kind; break; }
    pthread_mutex_unlock(&g_so_mu);
    if (cmp) *cmp = c;
    if (kind) *kind = kd;
    return s;
}
static VkSamplerAddressMode wrap(int w, int count) {
    switch (w) {
        case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case 2: case 3:
            if (&dm_vk_mirror_clamp && dm_vk_mirror_clamp > 0) return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
            if (count) atomic_fetch_add_explicit(&c_samp_mirror, 1, RLX);
            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 4:
            if (count) atomic_fetch_add_explicit(&c_samp_mirror, 1, RLX);
            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;   // CLAMP (GL clamp: half border) and CLAMP_TO_EDGE
    }
}
static VkSampler sampler_of(const samp_par *p, int cmp, int count) {   // cmp: -1 the sampler's own compare mode, 0 off, 1 on
    VkSamplerCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = p->magf == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    const int mf = p->minf;   // 0 N, 1 L, 2 N_MIP_N, 3 L_MIP_N, 4 N_MIP_L, 5 L_MIP_L
    ci.minFilter = mf == 1 || mf == 3 || mf == 5 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = mf >= 4 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wrap(p->ws, count); ci.addressModeV = wrap(p->wt, count); ci.addressModeW = wrap(p->wr, count);
    ci.mipLodBias = p->lod_bias;
    const int sfix = atomic_load_explicit(&g_samp_fix, RLX);
    if (sfix) {   // [ghostfix] match xbg_sampler.cpp:28-29 (no negative -1000 / -999.75 LOD clamp)
        ci.minLod = mf < 2 ? 0.0f : (p->lod_min < 0.0f ? 0.0f : p->lod_min);
        ci.maxLod = mf < 2 ? 0.25f : (p->lod_max < 0.0f ? 0.0f : p->lod_max);
    } else {
        ci.minLod = p->lod_min;
        ci.maxLod = mf < 2 ? (p->lod_min + 0.25f) : p->lod_max;   // no mipmaps: the GL rule
    }
    if (ci.maxLod < ci.minLod) ci.maxLod = ci.minLod;
    const vkn_dev *d = vkn_device();
    if (p->aniso > 1.0f && d && d->feat.samplerAnisotropy) {
        ci.anisotropyEnable = VK_TRUE; ci.maxAnisotropy = p->aniso < d->props.limits.maxSamplerAnisotropy ? p->aniso : d->props.limits.maxSamplerAnisotropy;
        if (count) atomic_fetch_add_explicit(&c_samp_aniso, 1, RLX);
    }
    if (cmp == 1 && p->cmp_mode != 1) {   // [ghostfix] a Dref sample through a plain sampler: compare on, NVN NEVER / unset -> LEQUAL (xbg_game.cpp compare_for_use)
        ci.compareEnable = VK_TRUE; ci.compareOp = p->cmp_func >= 2 && p->cmp_func <= 8 ? (VkCompareOp)(p->cmp_func - 1) : VK_COMPARE_OP_LESS_OR_EQUAL;
    } else if (p->cmp_mode == 1 && cmp != 0) { ci.compareEnable = VK_TRUE; ci.compareOp = p->cmp_func >= 1 && p->cmp_func <= 8 ? (VkCompareOp)(p->cmp_func - 1) : VK_COMPARE_OP_ALWAYS; }
    const float *b = p->border;   // the nearest standard border colour
    if (b[3] < 0.5f) ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    else ci.borderColor = b[0] + b[1] + b[2] > 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    const int std_b = (b[0] == b[1] && b[1] == b[2] && (b[0] == 0.0f || b[0] == 1.0f) && (b[3] == 0.0f || b[3] == 1.0f) && !(b[3] == 0.0f && b[0] == 1.0f));
    if (count && !std_b && (ci.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || ci.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || ci.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER))
        atomic_fetch_add_explicit(&c_samp_border, 1, RLX);
    VkSamplerReductionModeCreateInfo rci;
    if (p->reduction) {
        if (sfix && !ci.compareEnable && (p->reduction == 1 || p->reduction == 2) && &dm_vk_sampler_minmax && dm_vk_sampler_minmax > 0) {
            memset(&rci, 0, sizeof rci);
            rci.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO;
            rci.reductionMode = p->reduction == 1 ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_MAX;
            ci.pNext = &rci;
            if (count) atomic_fetch_add_explicit(&c_samp_reduce_on, 1, RLX);
        } else if (count) atomic_fetch_add_explicit(&c_samp_reduce, 1, RLX);
    }
    const VkSampler s = vkn_sampler_get(&ci);
    if (!s) atomic_fetch_add_explicit(&c_samp_ref, 1, RLX);
    return s;
}
// [ghostfix] DM_VK_NATIVE_COMPARE_BY_USE=1 (default): the compare follows the instruction, not the NVN sampler, as on the old path
// (xbg_game.cpp compare_for_use): two Vulkan samplers per NVN sampler - *plain (compare off: the bindless sampler heap, plain samples)
// and *cmp (compare on: Dref samples; a plain NVN sampler gets compare forced on). =0: one sampler with the NVN compare mode.
static void sampler_pair(const samp_par *p, VkSampler *out_plain, VkSampler *out_cmp, uint8_t *kind) {
    if (atomic_load_explicit(&g_cmp_by_use, RLX)) {
        const int c = p->cmp_mode == 1;
        *out_plain = sampler_of(p, 0, !c);
        *out_cmp = sampler_of(p, 1, c);
        *kind = c ? 1 : 2;
    } else {
        *out_plain = sampler_of(p, -1, 1);
        *out_cmp = VK_NULL_HANDLE; *kind = 0;
    }
}
typedef uint8_t (*fn_sinit)(void *, const void *); typedef uint8_t (*fn_spinit)(void *, const void *, ptrdiff_t, int); typedef void (*fn_sreg)(const void *, int, const void *);
static fn_sinit o_sinit; static fn_spinit o_spinit; static fn_sreg o_sreg;
static uint8_t w_sinit(void *s, const void *b) {
    const uint8_t ok = o_sinit ? o_sinit(s, b) : 0;
    if (!ok) return ok;
    atomic_fetch_add_explicit(&c_samp, 1, RLX);
    VkSampler plain = VK_NULL_HANDLE, cmp = VK_NULL_HANDLE; uint8_t kind = 0;
    sampler_pair(&((const samp_t *)s)->p, &plain, &cmp, &kind);
    so_put(s, plain, cmp, kind);
    return ok;
}
enum { SPOOLS = 4 };
static struct { const void *sp; vkn_heap *h; int32_t n; uint32_t hi; } g_sp[SPOOLS]; static pthread_mutex_t g_sp_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t w_spinit(void *sp, const void *mp, ptrdiff_t off, int n) {
    const uint8_t ok = o_spinit ? o_spinit(sp, mp, off, n) : 0;
    if (!ok || n <= 0) return ok;
    const char *why = NULL; vkn_heap *h = vkn_heap_create(VKN_HEAP_SAMP, (uint32_t)n, 65536, &why);
    pthread_mutex_lock(&g_sp_mu);
    int k = 0; while (k < SPOOLS && g_sp[k].sp && g_sp[k].sp != sp) k++;
    if (k < SPOOLS) { if (g_sp[k].sp == sp) vkn_heap_destroy(g_sp[k].h); g_sp[k].sp = sp; g_sp[k].h = h; g_sp[k].n = n; g_sp[k].hi = 0; }
    pthread_mutex_unlock(&g_sp_mu);
    if (k == SPOOLS) vkn_heap_destroy(h);
    LOG("%s[vkn] create: sampler pool %p of %d entries -> our heap of %u%s%s", h && k < SPOOLS ? "" : RED, sp, n, vkn_heap_cap(h), h ? "" : ": ", h ? "" : why);
    return ok;
}
// [2.5 25.11] per-id samplers of the FIRST sampler pool (hle_etr_vkn_comp.c source 9) and its heap (source 13)
enum { IDS_N = 4096 };
static _Atomic(VkSampler) g_ids[IDS_N], g_ids_cmp[IDS_N];
static _Atomic uint8_t g_ids_kind[IDS_N], g_ids_seen[IDS_N];   // [ghostfix] sobj kind of the id; census bits (1 stripped, 2 forced) once per registration
static void id_note(uint32_t id, uint8_t bit, _Atomic uint64_t *c) {   // (a load on the hot path; one RMW per id and registration)
    if (!(atomic_load_explicit(&g_ids_seen[id], RLX) & bit) && !(atomic_fetch_or_explicit(&g_ids_seen[id], bit, RLX) & bit)) atomic_fetch_add_explicit(c, 1, RLX);
}
// The sampler of id for a binding (dref = its Dref bit, flags bit 14): the compare variant for Dref samples, the plain one otherwise.
VkSampler etr_vkn_samp_id_peek(uint32_t id, int dref);
VkSampler etr_vkn_samp_id_peek(uint32_t id, int dref) {
    if (id >= IDS_N) return VK_NULL_HANDLE;
    if (dref && atomic_load_explicit(&g_cmp_by_use, RLX)) {
        const VkSampler c = atomic_load_explicit(&g_ids_cmp[id], memory_order_acquire);
        if (c) return c;
    }
    return atomic_load_explicit(&g_ids[id], memory_order_acquire);
}
VkSampler etr_vkn_samp_id_use(uint32_t id, int dref);   // = _peek + the census (stripped / forced ids)
VkSampler etr_vkn_samp_id_use(uint32_t id, int dref) {
    if (id >= IDS_N) return VK_NULL_HANDLE;
    if (atomic_load_explicit(&g_cmp_by_use, RLX)) {
        const VkSampler c = atomic_load_explicit(&g_ids_cmp[id], memory_order_acquire);
        if (c) {
            const uint8_t k = atomic_load_explicit(&g_ids_kind[id], RLX);
            if (dref) { if (k == 2) id_note(id, 2, &c_samp_cmp_force); return c; }
            if (k == 1) id_note(id, 1, &c_samp_cmp_strip);
        }
    }
    return atomic_load_explicit(&g_ids[id], memory_order_acquire);
}
VkSampler etr_vkn_samp_id(uint32_t id);
VkSampler etr_vkn_samp_id(uint32_t id) { return etr_vkn_samp_id_peek(id, 0); }
void *etr_vkn_samp_heap_any(void);
void *etr_vkn_samp_heap_any(void) { pthread_mutex_lock(&g_sp_mu); void *h = g_sp[0].h; pthread_mutex_unlock(&g_sp_mu); return h; }
static void w_sreg(const void *sp, int id, const void *s) {
    if (o_sreg) o_sreg(sp, id, s);
    atomic_fetch_add_explicit(&c_sreg, 1, RLX);
    VkSampler vcmp = VK_NULL_HANDLE; uint8_t kind = 0;
    VkSampler vs = s ? so_get(s, &vcmp, &kind) : VK_NULL_HANDLE;
    if (!vs && s) { atomic_fetch_add_explicit(&c_sreg_unknown, 1, RLX); sampler_pair(&((const samp_t *)s)->p, &vs, &vcmp, &kind); so_put(s, vs, vcmp, kind); }
    pthread_mutex_lock(&g_sp_mu);
    int k = 0; while (k < SPOOLS && g_sp[k].sp != sp) k++;
    if (k < SPOOLS) { if (id >= 0 && (uint32_t)id + 1 > g_sp[k].hi) g_sp[k].hi = (uint32_t)id + 1; if (id < 0 || vkn_heap_put_sampler(g_sp[k].h, (uint32_t)id, vs)) atomic_fetch_add_explicit(&c_sreg_out, 1, RLX); }
    if (k == 0 && id >= 0 && id < IDS_N) {
        atomic_store_explicit(&g_ids_kind[id], kind, RLX); atomic_store_explicit(&g_ids_seen[id], 0, RLX);
        atomic_store_explicit(&g_ids_cmp[id], vcmp, memory_order_release);
        atomic_store_explicit(&g_ids[id], vs, memory_order_release);   // [2.5]
    }
    else atomic_fetch_add_explicit(&c_sreg_nopool, 1, RLX);
    pthread_mutex_unlock(&g_sp_mu);
}

// ---------------------------------------------------------------- shader modules
static _Atomic uint64_t c_prog, c_stages, c_keys, c_key_bad, c_mod_missing, c_mod_badhdr, c_mod_over, c_mod_fail, c_mod_ok, c_mod_bytes_read, c_queue_lost, c_mod_ns;
static _Atomic uint64_t c_mod_heads, c_mod_retry, c_mod_gaveup;   // [5.5f.10] keys registered from the header only; [5.5f.6] temporary read failures tried again / given up
static _Atomic uint64_t c_mod_keyonly;   // [1.3 27.11] DM_VK_NATIVE_SPV_KEEP=0: the key's facts only, no module (the draws build from hle_etr_vkn_draw.c's)
enum { SK_BITS = 15, SK_N = 1 << SK_BITS, SQ_N = 4096 };
typedef struct { uint64_t key; VkShaderModule m; uint32_t words; uint8_t stage, state; uint16_t inputs; } skey;   // state 0 queued, 1 module, 2 read only (cap), 3 missing, 4 bad, 5 key only ([1.3] SPV_KEEP=0); inputs: [2.2] input locations (vertex stage)
static skey *g_sk; static uint32_t g_nsk; static pthread_mutex_t g_sk_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_sk_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_q[SQ_N]; static uint32_t g_qh, g_qt; static uint64_t g_mod_cap = 64ull << 20, g_mod_kept; static int g_missing_logged;
static uint32_t kh(uint64_t k) { return (uint32_t)((k * 0x9e3779b97f4a7c15ull) >> (64 - SK_BITS)); }
static skey *sk_find(uint64_t k, int add) {   // under g_sk_mu
    for (uint32_t i = kh(k), n = 0; n < SK_N; n++, i = (i + 1) & (SK_N - 1)) {
        if (g_sk[i].key == k) return &g_sk[i];
        if (!g_sk[i].key) { if (!add || g_nsk >= SK_N * 3 / 4) return NULL; g_sk[i].key = k; g_nsk++; return &g_sk[i]; }
    }
    return NULL;
}
typedef uint8_t (*fn_pset)(void *, int, const NVNshaderData *);
static fn_pset o_pset;
// [2.2] the stage keys of every NVNprogram (hle_etr_vkn_state.c: PIPECHECK compares them with the old path's shaders; at =1 the
// pipeline build takes the modules of these keys). Open addressing by the program address; a program set again is overwritten.
enum { PK_BITS = 14, PK_N = 1 << PK_BITS };
typedef struct { const void *prog; uint64_t key[6]; uint8_t n; } pkey;
static pkey *g_pk; static uint32_t g_npk; static _Atomic uint64_t c_pk_full;
static uint32_t ph(const void *p) { return (uint32_t)(((uint64_t)(uintptr_t)p >> 3) * 0x9e3779b97f4a7c15ull >> (64 - PK_BITS)); }
static pkey *pk_find(const void *p, int add) {   // under g_sk_mu
    for (uint32_t i = ph(p), n = 0; g_pk && n < PK_N; n++, i = (i + 1) & (PK_N - 1)) {
        if (g_pk[i].prog == p) return &g_pk[i];
        if (!g_pk[i].prog) { if (!add || g_npk >= PK_N * 3 / 4) return NULL; g_pk[i].prog = p; g_npk++; return &g_pk[i]; }
    }
    return NULL;
}
int etr_vkn_create_program_info(const void *prog, uint64_t keys[6], VkShaderModule mods[5], uint16_t *vs_inputs) {
    int n = -1, ready = 1;
    if (mods) memset(mods, 0, 5 * sizeof *mods);
    if (vs_inputs) *vs_inputs = 0;
    pthread_mutex_lock(&g_sk_mu);
    const pkey *e = g_pk ? pk_find(prog, 0) : NULL;
    if (e) {
        n = e->n;
        for (int i = 0; i < 6; i++) keys[i] = i < e->n ? e->key[i] : 0;
        for (int i = 0; i < e->n; i++) {
            const skey *k = sk_find(e->key[i] | 1, 0);
            if (!k || k->state != 1) { ready = 0; continue; }
            if (k->stage < 5 && mods) mods[k->stage] = k->m;
            if (k->stage == 0 && vs_inputs) *vs_inputs = k->inputs;
        }
    }
    pthread_mutex_unlock(&g_sk_mu);
    return n < 0 ? -1 : ready ? n : -2;   // -1 unknown program, -2 a module is not made (yet / missing / cap)
}
// [2.10] the key of one stage of a program (the stage the module table recorded: 0 vertex .. 4 fragment; the profiler names a pass by its
// fragment key, hle_etr_vkn_prof.c). 0 = unknown program / no such stage / its module not read yet.
uint64_t etr_vkn_create_stage_key(const void *prog, int stage);
uint64_t etr_vkn_create_stage_key(const void *prog, int stage) {
    uint64_t r = 0;
    pthread_mutex_lock(&g_sk_mu);
    const pkey *e = g_pk ? pk_find(prog, 0) : NULL;
    for (int i = 0; e && i < e->n && !r; i++) { const skey *k = sk_find(e->key[i] | 1, 0); if (k && k->stage == stage) r = e->key[i]; }
    pthread_mutex_unlock(&g_sk_mu);
    return r;
}
static uint8_t w_pset(void *p, int n, const NVNshaderData *sd) {
    const uint8_t ok = o_pset ? o_pset(p, n, sd) : 0;
    if (!ok || !sd || !g_sk) return ok;
    atomic_fetch_add_explicit(&c_prog, 1, RLX);
    pthread_mutex_lock(&g_sk_mu); { pkey *pe = pk_find(p, 1); if (pe) pe->n = 0; } pthread_mutex_unlock(&g_sk_mu);   // [2.2] set again: new keys
    for (int i = 0; i < n && i < 6; i++) {
        if (!sd[i].control) continue;
        atomic_fetch_add_explicit(&c_stages, 1, RLX);
        char hex[17]; if (xbg_shader_control_key(sd[i].control, hex)) { atomic_fetch_add_explicit(&c_key_bad, 1, RLX); continue; }
        const uint64_t k = strtoull(hex, NULL, 16) | 1;   // (|1: never 0, the empty slot; the file name is the hex itself)
        pthread_mutex_lock(&g_sk_mu);
        {   // [2.2] the program's keys (the key itself, without the |1)
            pkey *pe = pk_find(p, 1);
            if (pe) { if (pe->n < 6) pe->key[pe->n++] = strtoull(hex, NULL, 16); }
            else atomic_fetch_add_explicit(&c_pk_full, 1, RLX);
        }
        skey *e = sk_find(k, 1);
        if (e && !e->stage && !e->state && !e->m) {   // new: queue it
            e->stage = 0xff;
            if (g_qh - g_qt < SQ_N) { g_q[g_qh++ % SQ_N] = strtoull(hex, NULL, 16); atomic_fetch_add_explicit(&c_keys, 1, RLX); pthread_cond_signal(&g_sk_cv); }
            else atomic_fetch_add_explicit(&c_queue_lost, 1, RLX);
        }
        pthread_mutex_unlock(&g_sk_mu);
    }
    return ok;
}
typedef struct { uint32_t magic, version, stage, binding_count, input_count, c1_bytes, spirv_bytes, reserved; } etr_xgs_header;   // xbg_game.h xbg_shader_header
static void bundle_module(uint64_t key) {
    const char *dir = dm_vk_shader_directory ? dm_vk_shader_directory() : NULL;
    int state = 3; VkShaderModule m = VK_NULL_HANDLE; uint32_t words = 0, stage = 0; uint16_t inputs = 0;
    // [1.3 27.11] SPV_KEEP=0: no module here - at =1 every draw builds its pipeline from its program's own modules
    // (hle_etr_vkn_draw.c gbuild; this table's are only the fallback of a draw without them, which =1 never has)
    const int keyonly = vkn_smod_keep && vkn_smod_keep() != 1;
    if (dir && keyonly) {   // [5.5f.10 / review 11] only the header and the inputs are needed: no read of the SPIR-V (the library's header read)
        etr_shh hh; int w = etr_vkn_shlib_head(key, &hh);
        for (int t = 0; t < 5 && w == ETR_SHL_TRANSIENT; t++) { atomic_fetch_add_explicit(&c_mod_retry, 1, RLX); usleep(120000); w = etr_vkn_shlib_head(key, &hh); }
        if (w >= 0) {   // (-1: the library is off - the whole bundle below, as before)
            if (w == ETR_SHL_OK && hh.nwords >= 5) {
                state = 5; words = hh.nwords; stage = hh.stage; atomic_fetch_add_explicit(&c_mod_heads, 1, RLX);
                for (uint32_t q = 0; q < hh.ninput && q < 16; q++) if (hh.inputs[q] < 16) inputs |= (uint16_t)(1u << hh.inputs[q]);
            } else if (w == ETR_SHL_MISSING) state = 3;
            else { state = 4; atomic_fetch_add_explicit(w == ETR_SHL_TRANSIENT ? &c_mod_gaveup : &c_mod_badhdr, 1, RLX); }
            goto record;
        }
    }
    size_t blen = 0; int bwhy = ETR_SHL_MISSING;
    uint8_t *b = dir ? etr_vkn_shlib_bundle_why(key, &blen, &bwhy) : NULL;   // [3.2] the shader library (hle_etr_vkn_shlib.c; off: the file as before)
    for (int t = 0; dir && t < 5 && !b && bwhy == ETR_SHL_TRANSIENT; t++) { atomic_fetch_add_explicit(&c_mod_retry, 1, RLX); usleep(120000); b = etr_vkn_shlib_bundle_why(key, &blen, &bwhy); }   // [5.5f.6]
    if (dir && !b && bwhy == ETR_SHL_TRANSIENT) { state = 4; atomic_fetch_add_explicit(&c_mod_gaveup, 1, RLX); }
    else if (dir) {
        if (b || blen) {
            state = 4;
            const long len = (long)blen;
            if (b) {
                atomic_fetch_add_explicit(&c_mod_bytes_read, (uint64_t)len, RLX);
                etr_xgs_header h; memcpy(&h, b, sizeof h);
                const uint64_t off = sizeof h + (uint64_t)h.binding_count * 32 + (uint64_t)h.input_count * 4 + h.c1_bytes;
                if (h.magic == 0x31534758 && h.version == 1 && h.stage < 6 && h.binding_count <= 256 && h.input_count <= 16 && h.c1_bytes <= 65536 && h.spirv_bytes % 4 == 0 && h.spirv_bytes >= 20 &&
                    off + h.spirv_bytes == (uint64_t)len) {
                    words = h.spirv_bytes / 4; stage = h.stage;
                    for (uint32_t q = 0; q < h.input_count; q++) {   // [2.2] the input locations (u32 each, after the bindings)
                        uint32_t loc; memcpy(&loc, b + sizeof h + (uint64_t)h.binding_count * 32 + 4ull * q, 4); if (loc < 16) inputs |= (uint16_t)(1u << loc);
                    }
                    int room = 0;
                    if (!keyonly) { pthread_mutex_lock(&g_sk_mu); room = g_mod_kept + h.spirv_bytes <= g_mod_cap; if (room) g_mod_kept += h.spirv_bytes; pthread_mutex_unlock(&g_sk_mu); }
                    if (keyonly) state = 5;
                    else if (!room) state = 2;
                    else {
                        uint32_t *w = malloc(h.spirv_bytes);   // (aligned copy)
                        if (w) { memcpy(w, b + off, h.spirv_bytes); m = vkn_module_create(w, words); free(w); }
                        state = m ? 1 : 4;
                        if (!m) { pthread_mutex_lock(&g_sk_mu); g_mod_kept -= h.spirv_bytes; pthread_mutex_unlock(&g_sk_mu); atomic_fetch_add_explicit(&c_mod_fail, 1, RLX); }
                    }
                } else atomic_fetch_add_explicit(&c_mod_badhdr, 1, RLX);
            }
        }
    }
    free(b);
record:
    if (state == 1) atomic_fetch_add_explicit(&c_mod_ok, 1, RLX); else if (state == 5) atomic_fetch_add_explicit(&c_mod_keyonly, 1, RLX); else if (state == 2) atomic_fetch_add_explicit(&c_mod_over, 1, RLX);
    else if (state == 3) { atomic_fetch_add_explicit(&c_mod_missing, 1, RLX); if (g_missing_logged++ < 8) LOG("[vkn] create: no bundle %016llx.xgs%s (the translator skips its draws too)", (unsigned long long)key, dir ? "" : " (no pack directory)"); }
    pthread_mutex_lock(&g_sk_mu);
    skey *e = sk_find(key | 1, 0);
    if (e) { e->m = m; e->words = words; e->stage = (uint8_t)stage; e->state = (uint8_t)state; e->inputs = inputs; } else if (m) vkn_module_destroy(m);
    pthread_mutex_unlock(&g_sk_mu);
}
static void *module_thread(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_sk_mu);
        while (g_qt == g_qh) pthread_cond_wait(&g_sk_cv, &g_sk_mu);
        const uint64_t k = g_q[g_qt++ % SQ_N];
        pthread_mutex_unlock(&g_sk_mu);
        const uint64_t t0 = vkn_now_ns(); bundle_module(k); atomic_fetch_add_explicit(&c_mod_ns, vkn_now_ns() - t0, RLX);
    }
    return NULL;
}
// host tests: wait until the queue is empty
void etr_vkn_create_drain(void);
void etr_vkn_create_drain(void) { for (int i = 0; i < 2000; i++) { pthread_mutex_lock(&g_sk_mu); const int e = g_qt == g_qh; pthread_mutex_unlock(&g_sk_mu); if (e) { usleep(20000); return; } usleep(1000); } }

// ---------------------------------------------------------------- Н2: GPU waits by call site
typedef int (*fn_swait)(const void *, uint64_t);
static fn_swait o_swait;
enum { WS = 32 };
typedef struct { uint64_t ra, n, ns, max_ns, timeouts; } wsite;
static wsite g_ws[WS]; static uint32_t g_nws; static uint64_t g_ws_lost; static pthread_mutex_t g_ws_mu = PTHREAD_MUTEX_INITIALIZER;
static int w_swait(const void *s, uint64_t timeout) {
    const uint64_t t0 = vkn_now_ns();
    const int r = o_swait ? o_swait(s, timeout) : 3;   // (no HLE function: FAILED)
    const uint64_t dt = vkn_now_ns() - t0, ra = etr_vkn_nvn_ra();
    pthread_mutex_lock(&g_ws_mu);
    uint32_t k = 0; while (k < g_nws && g_ws[k].ra != ra) k++;
    if (k == g_nws) { if (g_nws < WS) { g_ws[k].ra = ra; g_nws++; } else { g_ws_lost++; k = WS; } }
    if (k < WS) { g_ws[k].n++; g_ws[k].ns += dt; if (dt > g_ws[k].max_ns) g_ws[k].max_ns = dt; if (r == 2 /* NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED */) g_ws[k].timeouts++; }
    pthread_mutex_unlock(&g_ws_mu);
    return r;
}

// ---------------------------------------------------------------- census / install
uint64_t etr_vkn_draw_stat(const char *name) __attribute__((weak));
void etr_vkn_create_census(void) {
    if (!g_on) return;
    static uint64_t last; vkn_heap_stats s; vkn_heap_stats_get(&s);
    vkn_smod_stats ms; memset(&ms, 0, sizeof ms); if (vkn_smod_stats_get) vkn_smod_stats_get(&ms); else ms.live_bytes = s.module_bytes;   // [1.3 27.11]
    {   // [1.3 27.11] the shader-module store: what is alive, the program modules it dropped and made again
        static uint64_t mlast; const uint64_t mk = ms.live * 3 + ms.live_bytes + ms.held * 5 + ms.regens * 7 + ms.dropped * 11 + ms.refills * 13 + ms.regen_fail * 17;
        if (vkn_smod_stats_get && mk != mlast) {
            mlast = mk;
            LOG("[vkn] spir-v (1.3): DM_VK_NATIVE_SPV_KEEP=%d, budget %.0f MB: live modules %llu, %.1f MB (peak %.1f MB; made %.1f MB); program tokens %llu, "
                "held %llu (%.1f MB), dropped %llu (%.1f MB); made again from the pack: regens %llu (%.1f ms, max %.2f ms, failed %llu, another shape %llu), "
                "modules %llu, hash differs %llu, checked (=2) %llu; registry full %llu",
                ms.keep, ms.budget / 1048576.0, (unsigned long long)ms.live, ms.live_bytes / 1048576.0, ms.peak_bytes / 1048576.0, s.module_bytes / 1048576.0,
                (unsigned long long)ms.tokens, (unsigned long long)ms.held, ms.held_bytes / 1048576.0, (unsigned long long)ms.dropped, ms.dropped_bytes / 1048576.0,
                (unsigned long long)ms.regens, ms.regen_ns / 1e6, ms.regen_max_ns / 1e6, (unsigned long long)ms.regen_fail,
                (unsigned long long)(etr_vkn_draw_stat ? etr_vkn_draw_stat("rg_odd") : 0), (unsigned long long)ms.refills, (unsigned long long)ms.mismatch,
                (unsigned long long)ms.verified, (unsigned long long)ms.untracked);
        }
    }
    const uint64_t key = atomic_load(&c_samp) * 7 + atomic_load(&c_sreg) * 3 + atomic_load(&c_prog) * 5 + atomic_load(&c_mod_ok) + atomic_load(&c_mod_missing) * 11 + atomic_load(&c_samp_cmp_strip) * 17 + atomic_load(&c_samp_cmp_force) * 19;
    uint64_t wn = 0; pthread_mutex_lock(&g_ws_mu); for (uint32_t k = 0; k < g_nws; k++) wn += g_ws[k].n; pthread_mutex_unlock(&g_ws_mu);
    if (key + wn * 13 == last) return;
    last = key + wn * 13;
    uint32_t hi = 0, cap = 0; pthread_mutex_lock(&g_sp_mu); for (int k = 0; k < SPOOLS; k++) if (g_sp[k].sp) { if (g_sp[k].hi > hi) hi = g_sp[k].hi; cap += vkn_heap_cap(g_sp[k].h); } pthread_mutex_unlock(&g_sp_mu);
    LOG("[vkn] samplers: made %llu (Vulkan samplers %llu, refused %llu; mirror-clamp substituted %llu, non-standard border %llu, min/max reduction %llu (ignored %llu), anisotropic %llu, compare-by-use stripped %llu, forced %llu); "
        "sampler heap %u entries, highest number %u, registrations %llu (unknown object %llu, out of the heap %llu, no pool %llu)",
        (unsigned long long)atomic_load(&c_samp), (unsigned long long)s.samplers, (unsigned long long)atomic_load(&c_samp_ref), (unsigned long long)atomic_load(&c_samp_mirror),
        (unsigned long long)atomic_load(&c_samp_border), (unsigned long long)atomic_load(&c_samp_reduce_on), (unsigned long long)atomic_load(&c_samp_reduce),
        (unsigned long long)atomic_load(&c_samp_aniso), (unsigned long long)atomic_load(&c_samp_cmp_strip), (unsigned long long)atomic_load(&c_samp_cmp_force), cap, hi,
        (unsigned long long)atomic_load(&c_sreg), (unsigned long long)atomic_load(&c_sreg_unknown), (unsigned long long)atomic_load(&c_sreg_out), (unsigned long long)atomic_load(&c_sreg_nopool));
    LOG("[vkn] modules: programs %llu (stages %llu, bad control %llu), shader keys %llu (queue lost %llu): modules %llu (live %llu, SPIR-V %.1f MB live; this table's cap %.0f MB), key only (SPV_KEEP=0) %llu, read only (cap) %llu, "
        "missing bundle %llu, bad bundle %llu, refused by the driver %llu; bundles read %.1f MB in %.0f ms; [5.5f.10] headers only %llu; [5.5f.6] temporary read failures tried again %llu, given up %llu",
        (unsigned long long)atomic_load(&c_prog), (unsigned long long)atomic_load(&c_stages), (unsigned long long)atomic_load(&c_key_bad), (unsigned long long)atomic_load(&c_keys),
        (unsigned long long)atomic_load(&c_queue_lost), (unsigned long long)atomic_load(&c_mod_ok), (unsigned long long)s.modules_live, ms.live_bytes / 1048576.0, g_mod_cap / 1048576.0,
        (unsigned long long)atomic_load(&c_mod_keyonly), (unsigned long long)atomic_load(&c_mod_over), (unsigned long long)atomic_load(&c_mod_missing), (unsigned long long)atomic_load(&c_mod_badhdr), (unsigned long long)atomic_load(&c_mod_fail),
        atomic_load(&c_mod_bytes_read) / 1048576.0, atomic_load(&c_mod_ns) / 1e6, (unsigned long long)atomic_load(&c_mod_heads),
        (unsigned long long)atomic_load(&c_mod_retry), (unsigned long long)atomic_load(&c_mod_gaveup));
    char b[1400]; int o = 0;
    pthread_mutex_lock(&g_ws_mu);
    for (uint32_t k = 0; k < g_nws && o < (int)sizeof b - 120; k++)
        o += snprintf(b + o, sizeof b - (size_t)o, "%smain+%#llx %llu calls %.1f ms (max %.2f ms, timeouts %llu)", k ? "; " : "", (unsigned long long)g_ws[k].ra, (unsigned long long)g_ws[k].n,
                      g_ws[k].ns / 1e6, g_ws[k].max_ns / 1e6, (unsigned long long)g_ws[k].timeouts);
    pthread_mutex_unlock(&g_ws_mu);
    if (o) LOG("[vkn] GPU waits (nvnSyncWait) by call site: %s%s", b, g_ws_lost ? " (more sites not listed)" : "");
}
static int env_int(const char *name, int dflt) { const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : dflt; }
void etr_vkn_create_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    (void)size; (void)text_end;
    if (g_on || !etr_vkn_tex_level()) return;   // (DM_VK_NATIVE_TEX=0 / no vkn_heap: nothing of this)
    g_base = base; (void)g_base;
    const int mb = env_int("DM_VK_NATIVE_MODULE_MB", 64); g_mod_cap = mb > 0 ? (uint64_t)mb << 20 : 0;
    etr_vkn_create_cmp_by_use_set(env_int("DM_VK_NATIVE_COMPARE_BY_USE", 1));
    etr_vkn_create_samp_fix_set(env_int("DM_VK_NATIVE_SAMP_FIX", 1));
    g_sk = calloc(SK_N, sizeof *g_sk); g_pk = calloc(PK_N, sizeof *g_pk);   // [2.2] g_pk: the programs' keys
    int bad = etr_vkn_alongside("nvnSamplerInitialize", (void *)w_sinit, (void **)&o_sinit) | etr_vkn_alongside("nvnSamplerPoolInitialize", (void *)w_spinit, (void **)&o_spinit) |
              etr_vkn_alongside("nvnSamplerPoolRegisterSampler", (void *)w_sreg, (void **)&o_sreg) | etr_vkn_alongside("nvnSyncWait", (void *)w_swait, (void **)&o_swait);
    if (g_sk) bad |= etr_vkn_alongside("nvnProgramSetShaders", (void *)w_pset, (void **)&o_pset);
    if (bad) LOG(RED "[vkn] create: an NVN entry wrapper could not be registered");
    if (g_sk) { pthread_t t; if (!pthread_create(&t, NULL, module_thread, NULL)) pthread_detach(t); }
    g_on = 1;
    LOG("[vkn] create: samplers + sampler heap (DM_VK_NATIVE_COMPARE_BY_USE=%d, DM_VK_NATIVE_SAMP_FIX=%d, minmax=%d), shader modules from the packs (DM_VK_NATIVE_MODULE_MB=%d), GPU-wait census",
        etr_vkn_create_cmp_by_use(), etr_vkn_create_samp_fix(), &dm_vk_sampler_minmax && dm_vk_sampler_minmax > 0 ? 1 : 0, mb);
}
#endif
