// [ETERNAL route B, roadmap 5.7 2.12] TAA and the last pass for the phone: the driver side. The switch and why: hle_etr_vkn_taalite.h;
// the modules: hle_etr_vkn_taalite_spv.h. Threads: programs register from the build workers (a mutex), draws ask from the recording
// threads (the table is append-only, an entry is published by its last store), the census reads atomics.
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_pso.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/vkn/vkn_sync.h"
#include "../gfx/vkn/vkn_drvw.h"
#include "hle_etr_vkn_taalite.h"
#include "hle_etr_vkn_taalite_spv.h"
#include "hle_etr_vkn_post_spv.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
// neighbours (weak: the host test links this file with the core and gives its own)
void etr_vkn_comp_new_recording(int ctx) __attribute__((weak));
void *etr_vkn_tex_heap_any(void) __attribute__((weak));
void *etr_vkn_samp_heap_any(void) __attribute__((weak));
VkPipelineCache etr_vkn_warm_cache(void) __attribute__((weak));

#include "hle_etr_vkn_taalite_cmp.inc"

enum { NE = 32, NSCR = 8, NFMT = 2 };
static const VkFormat k_fmt[ETR_TL_N][NFMT] = {{VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_UNDEFINED},              // TAA: the R11G11B10F history
                                               {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT}};           // the last pass: the window texture
enum { K_IFACE, K_MASK, K_N };   // why the translated module stays (=1 / =2)
static const char *const k_kwhy[K_N] = {"the bundle's bindings do not fit ours", "masked off (DM_VK_NATIVE_TAALITE_MASK)"};
enum { V_DRAW, V_STATE, V_TARGETS, V_FORMAT, V_VIEWPORT, V_SET, V_SCRATCH, V_N };   // why a draw of =2 is not compared
static const char *const k_vwhy[V_N] = {"not one direct 3-vertex triangle covering the view", "blending / a channel masked", "not one colour target without depth",
                                        "no pipeline for the target's format", "viewport / scissor not the whole target", "the bindings did not resolve", "no scratch image / view / result block"};
typedef struct tent {
    _Atomic(const void *) prog; int kind;
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; uint32_t img_binding, set_index; int heaps;
    VkPipeline pipe[NFMT];
} tent;
static tent g_e[NE]; static _Atomic uint32_t g_ne;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_mode = -1, g_mask = 3;
static _Atomic uint64_t c_swap[ETR_TL_N], c_alt[ETR_TL_N], c_keep[ETR_TL_N][K_N], c_vprog[ETR_TL_N], c_vprog_no[ETR_TL_N], c_vdisp[ETR_TL_N], c_vskip[V_N], c_vlost, c_vfail;
static _Atomic uint64_t c_iface_why[ETR_TL_N];   // the last refusal's reason (ETR_TL_W_*)
// =2 results by kind
static _Atomic uint64_t r_cmp[ETR_TL_N], r_texels[ETR_TL_N], r_bits[ETR_TL_N], r_sum16[ETR_TL_N], r_over1[ETR_TL_N], r_over4[ETR_TL_N], r_nf[ETR_TL_N];
static _Atomic uint32_t r_max1024[ETR_TL_N];

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void read_env(void) {
    const char *e = getenv("DM_VK_NATIVE_TAALITE"); g_mode = e && *e ? atoi(e) : 1; if (g_mode < 0 || g_mode > 2) g_mode = 1;
    e = getenv("DM_VK_NATIVE_TAALITE_MASK"); g_mask = e && *e ? (int)strtol(e, NULL, 0) & 3 : 3;
}
#define INIT() pthread_once(&g_once, read_env)
int etr_vkn_taalite_mode(void) { INIT(); return g_mode; }

// ---------------------------------------------------------------- the program's build
int etr_vkn_taalite_swap(uint64_t fs_key, const void *binds, uint32_t nbind, uint32_t **words, size_t *nw, uint32_t **alt, size_t *nalt, int regen) {
    INIT();
    if (alt) *alt = NULL;
    if (nalt) *nalt = 0;
    const int k = etr_vkn_taalite_kind(fs_key);
    if (g_mode <= 0 || k < 0 || !words || !nw) return 0;
    if (!(g_mask >> k & 1)) { if (!regen) atomic_fetch_add_explicit(&c_keep[k][K_MASK], 1, RLX); return 0; }
    const int why = etr_vkn_taalite_iface(k, binds, nbind, NULL, 0);
    if (why) {
        if (!regen) { atomic_fetch_add_explicit(&c_keep[k][K_IFACE], 1, RLX); atomic_store_explicit(&c_iface_why[k], (uint64_t)why, RLX); }
        if (!regen) { static _Atomic int told; if (atomic_fetch_add(&told, 1) < 4) { char w[200]; etr_vkn_taalite_iface(k, binds, nbind, w, sizeof w);
            LOG(RED "[vkn] taalite [5.7]: %016llx (%s): the bundle's bindings do not fit our module (%s: %s) - the translated module stays", (unsigned long long)fs_key, etr_vkn_taalite_name(k), etr_vkn_taalite_why(why), w); } }
        return 0;
    }
    size_t n = 0; const uint32_t *ours = etr_vkn_taalite_words(k, &n);
    uint32_t *copy = ours ? malloc(n * 4) : NULL;
    if (!copy) return 0;
    memcpy(copy, ours, n * 4);
    if (g_mode == 1) {
        free(*words); *words = copy; *nw = n;
        if (!regen) atomic_fetch_add_explicit(&c_swap[k], 1, RLX);
        return 1;
    }
    if (!alt || !nalt) { free(copy); return 0; }
    *alt = copy; *nalt = n;
    if (!regen) atomic_fetch_add_explicit(&c_alt[k], 1, RLX);
    return 2;
}
static uint32_t storage_fmt_ok(VkFormat f) {   // under g_mu: the device writes it as a storage image
    const vkn_dev *d = vkn_device(); if (!d || f == VK_FORMAT_UNDEFINED) return 0;
    int ext = 0; const uint32_t sf = etr_vkn_post_image_format((uint32_t)f, &ext, NULL);
    return sf && (!ext || d->feat.shaderStorageImageExtendedFormats) &&
           vkn_fmt_image_ok(f, VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT, 0) ? sf : 0;
}
int etr_vkn_taalite_program(const etr_vkn_post_prog *p) {
    INIT();
    const int k = p ? etr_vkn_taalite_kind(p->fs_key) : -1;
    if (g_mode != 2 || k < 0 || !p->prog || !p->fs || !p->nfs) return 0;
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    pthread_mutex_lock(&g_mu);
    const uint32_t n = atomic_load_explicit(&g_ne, RLX);
    for (uint32_t i = 0; i < n; i++)   // built again: the entry stands
        if (atomic_load_explicit(&g_e[i].prog, RLX) == p->prog) { if (g_e[i].kind == k) { pthread_mutex_unlock(&g_mu); return 1; } atomic_store_explicit(&g_e[i].prog, NULL, memory_order_release); }
    int rc = 0;
    if (n < NE && p->nlb < 127 && !p->other_stages && !p->fs_push) {
        tent *e = &g_e[n]; memset(e, 0, sizeof *e); e->kind = k; e->heaps = p->heaps; e->set_index = p->heaps ? 2 : 0;
        VkDescriptorSetLayoutBinding lb[128]; uint32_t nlb = 0, top = 0;
        for (uint32_t i = 0; i < p->nlb; i++) { lb[nlb] = p->lb[i]; lb[nlb].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; lb[nlb].pImmutableSamplers = NULL; if (lb[nlb].binding >= top) top = lb[nlb].binding + 1; nlb++; }
        e->img_binding = top;
        lb[nlb++] = (VkDescriptorSetLayoutBinding){.binding = top, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
        const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nlb, .pBindings = lb};
        int ok = !vkCreateDescriptorSetLayout(d->dev, &li, NULL, &e->dsl);
        const VkDescriptorSetLayout sets[3] = {p->heaps ? p->hl[0] : e->dsl, p->heaps ? p->hl[1] : VK_NULL_HANDLE, e->dsl};
        const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = p->heaps ? 3u : 1u, .pSetLayouts = sets};
        ok = ok && !vkCreatePipelineLayout(d->dev, &pi, NULL, &e->pl);
        int made = 0;
        for (int f = 0; ok && f < NFMT; f++) {
            const uint32_t sf = storage_fmt_ok(k_fmt[k][f]); if (!sf) continue;
            uint32_t *cw = NULL; etr_vkn_post_fs a;
            const size_t cn = etr_vkn_post_fs2cs(p->fs, p->nfs, e->set_index, e->img_binding, sf, &cw, &a);
            if (!cn || !cw) { free(cw); continue; }
            const VkShaderModule m = vkn_module_create(cw, cn); free(cw);
            if (!m) continue;
            VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = e->pl};
            ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"};
            if (vkn_drvw_ccp(d->dev, etr_vkn_warm_cache ? etr_vkn_warm_cache() : VK_NULL_HANDLE, 1, &ci, NULL, &e->pipe[f]) || !e->pipe[f]) e->pipe[f] = VK_NULL_HANDLE; else made++;
            vkn_module_destroy(m);
        }
        if (!ok || !made) {
            if (e->pl) vkDestroyPipelineLayout(d->dev, e->pl, NULL);
            if (e->dsl) vkDestroyDescriptorSetLayout(d->dev, e->dsl, NULL);
            memset(e, 0, sizeof *e);
        } else { atomic_store_explicit(&e->prog, p->prog, memory_order_release); atomic_store_explicit(&g_ne, n + 1, memory_order_release); rc = 1; }
    }
    pthread_mutex_unlock(&g_mu);
    atomic_fetch_add_explicit(rc ? &c_vprog[k] : &c_vprog_no[k], 1, RLX);
    return rc;
}
static tent *find(const void *prog) {
    const uint32_t n = atomic_load_explicit(&g_ne, memory_order_acquire);
    for (uint32_t i = 0; i < n; i++) if (atomic_load_explicit(&g_e[i].prog, memory_order_acquire) == prog) return &g_e[i];
    return NULL;
}

// ---------------------------------------------------------------- =2: the comparison
typedef struct tjob { vkn_block res; VkDescriptorSet set; int kind; vkn_img *target; VkImageView a, b; uint32_t w, h, channels; } tjob;
static VkPipeline g_cmp_pipe; static VkPipelineLayout g_cmp_pl; static VkDescriptorSetLayout g_cmp_dsl; static VkDescriptorPool g_cmp_pool; static int g_cmp_state; static uint32_t g_cmp_used;
static struct { vkn_img *im; VkFormat f; uint32_t w, h; } g_scr[NSCR]; static int g_nscr;
static __thread tjob *t_job;
enum { CMP_SETS = 128 };
static int cmp_make(void) {   // under g_mu
    if (g_cmp_state) return g_cmp_state == 1;
    const vkn_dev *d = vkn_device(); g_cmp_state = 2; if (!d) return 0;
    const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_taalite_cmp, .pCode = k_taalite_cmp};
    const VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                                {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb};
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkn_drvw_csm(d->dev, &mi, NULL, &m) || vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g_cmp_dsl)) return 0;
    const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_cmp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(d->dev, &pi, NULL, &g_cmp_pl)) return 0;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g_cmp_pl};
    ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"};
    if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_cmp_pipe) || !g_cmp_pipe) return 0;
    g_cmp_state = 1; return 1;
}
static void cmp_pool_destroy(void *p) { const vkn_dev *d = vkn_device(); if (d) vkDestroyDescriptorPool(d->dev, (VkDescriptorPool)(uintptr_t)p, NULL); }
static VkDescriptorSet cmp_set(void) {   // under g_mu; a full pool is destroyed three frames later (no vkFreeDescriptorSets in the device's table)
    const vkn_dev *d = vkn_device(); if (!d) return VK_NULL_HANDLE;
    for (int tries = 0; tries < 2; tries++) {
        if (g_cmp_pool && g_cmp_used < CMP_SETS) {
            const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_cmp_pool, .descriptorSetCount = 1, .pSetLayouts = &g_cmp_dsl};
            VkDescriptorSet s = VK_NULL_HANDLE;
            if (!vkAllocateDescriptorSets(d->dev, &ai, &s) && s) { g_cmp_used++; return s; }
        }
        if (g_cmp_pool) vkn_retire(cmp_pool_destroy, (void *)(uintptr_t)g_cmp_pool);
        g_cmp_pool = VK_NULL_HANDLE; g_cmp_used = 0;
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * CMP_SETS}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, CMP_SETS}};
        const VkDescriptorPoolCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = CMP_SETS, .poolSizeCount = 2, .pPoolSizes = ps};
        if (vkCreateDescriptorPool(d->dev, &dci, NULL, &g_cmp_pool)) { g_cmp_pool = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    }
    return VK_NULL_HANDLE;
}
static vkn_img *scratch(VkFormat f, uint32_t w, uint32_t h) {   // under g_mu
    for (int i = 0; i < g_nscr; i++) if (g_scr[i].f == f && g_scr[i].w == w && g_scr[i].h == h) return g_scr[i].im;
    if (g_nscr >= NSCR) return NULL;
    const vkn_img_desc d = {.type = VK_IMAGE_TYPE_2D, .format = f, .w = w, .h = h, .d = 1, .layers = 1, .levels = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    const char *why = NULL; vkn_img *im = vkn_img_create(&d, 0x54414c49ull, &why);
    if (!im || !vkn_img_bind(im)) return NULL;
    g_scr[g_nscr].im = im; g_scr[g_nscr].f = f; g_scr[g_nscr].w = w; g_scr[g_nscr].h = h; g_nscr++;
    return im;
}
static void job_free(tjob *j) { if (j->res.buf) vkn_block_free(&j->res); free(j); }
static const uint32_t *g_test_res;
void etr_vkn_taalite_test_result(const uint32_t *r) { g_test_res = r; }
static _Atomic int g_vf_logged;
static void job_read(void *p) {   // three frames later: the GPU is done with the recording
    tjob *j = p; const volatile uint32_t *r = g_test_res ? g_test_res : (const volatile uint32_t *)j->res.cpu; const int k = j->kind;
    atomic_fetch_add_explicit(&r_cmp[k], 1, RLX); atomic_fetch_add_explicit(&r_texels[k], r[0], RLX); atomic_fetch_add_explicit(&r_bits[k], r[1], RLX);
    atomic_fetch_add_explicit(&r_sum16[k], r[3], RLX); atomic_fetch_add_explicit(&r_over1[k], r[4], RLX); atomic_fetch_add_explicit(&r_over4[k], r[5], RLX);
    atomic_fetch_add_explicit(&r_nf[k], r[6], RLX);
    uint32_t old = atomic_load_explicit(&r_max1024[k], RLX); while (r[2] > old && !atomic_compare_exchange_weak_explicit(&r_max1024[k], &old, r[2], RLX, RLX)) {}
    if ((r[5] || r[6]) && atomic_fetch_add_explicit(&g_vf_logged, 1, RLX) < 8)
        LOG(RED "[vkn] taalite verify [5.7] (DM_VK_NATIVE_TAALITE=2): %s into %ux%u: ours differs from the translated module by more than 4 display steps in %u texels "
            "(largest %.2f steps, over 1 step %u, NaN / infinity on one side %u) - frames side by side decide (the owner)", etr_vkn_taalite_name(k), j->w, j->h, r[5], (double)r[2] / 1024.0, r[4], r[6]);
    job_free(j);
}
static void job_drop(void *p) { job_free(p); }
static int skip(int why) { atomic_fetch_add_explicit(&c_vskip[why], 1, RLX); return 0; }
static void before_write(VkCommandBuffer cb) {   // what earlier passes wrote is there to read, earlier reads of the scratch are done
    const vkn_dep dep = {VKN_S2_VERTEX_SHADER | VKN_S2_FRAGMENT_SHADER | VKN_S2_COLOR_OUTPUT | VKN_S2_COMPUTE | VKN_S2_TRANSFER, VKN_S2_COMPUTE,
                         VKN_A2_COLOR_WRITE | VKN_A2_SHADER_WRITE | VKN_A2_TRANSFER_WRITE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, 0};
    vkn_cmd_dep(cb, &dep);
}
static void after_write(VkCommandBuffer cb) { const vkn_dep dep = {VKN_S2_COMPUTE, VKN_S2_ALL_COMMANDS, VKN_A2_SHADER_WRITE, VKN_A2_MEMORY_READ | VKN_A2_MEMORY_WRITE, 0}; vkn_cmd_dep(cb, &dep); }
int etr_vkn_taalite_try(const etr_vkn_post_draw *d) {
    INIT();
    if (g_mode != 2 || !d || !d->rp || !d->cb) return 0;
    tent *e = find(d->prog); if (!e) return 0;
    if (t_job) { vkn_retire(job_drop, t_job); t_job = NULL; atomic_fetch_add_explicit(&c_vlost, 1, RLX); }   // (a verify whose draw never came back)
    if (!d->tri_list || d->indirect || d->count != 3) return skip(V_DRAW);
    vkn_pso_nvn sn; vkn_pso_decode(d->state_word, &sn);
    if (!d->tri_ok || !etr_vkn_post_tri_covers(d->tri, sn.cull, sn.front)) return skip(V_DRAW);
    uint32_t nc = 0; vkn_rp_att col[VKN_RP_COLORS], dep; int has_d = 0;
    if (vkn_rp_cur(d->rp, &nc, col, &dep, &has_d) || nc < 1 || !col[0].img || has_d) return skip(V_TARGETS);
    for (uint32_t i = 1; i < nc && i < VKN_RP_COLORS; i++) if (col[i].img) return skip(V_TARGETS);
    vkn_img *im = col[0].img; const uint32_t lv = col[0].level;
    if ((col[0].fmt && col[0].fmt != im->d.format) || im->d.samples != VK_SAMPLE_COUNT_1_BIT || im->d.type != VK_IMAGE_TYPE_2D || lv >= im->d.levels || col[0].layer >= im->d.layers) return skip(V_TARGETS);
    int fi = -1; for (int f = 0; f < NFMT; f++) if (k_fmt[e->kind][f] == im->d.format && e->pipe[f]) fi = f;
    if (fi < 0) return skip(V_FORMAT);
    if (sn.blend_en || sn.poly_mode != 2) return skip(V_STATE);
    uint32_t channels = 0; etr_vkn_post_image_format((uint32_t)im->d.format, NULL, &channels);
    for (uint32_t c = 0; c < channels && c < 4; c++) if (!sn.write[c]) return skip(V_STATE);
    const uint32_t w = im->d.w >> lv ? im->d.w >> lv : 1, h = im->d.h >> lv ? im->d.h >> lv : 1;
    if ((d->ever & 1) && d->vp[2] > 0 && d->vp[3] != 0 && (d->vp[0] != 0 || d->vp[1] != 0 || d->vp[2] != (float)w || d->vp[3] != (float)h)) return skip(V_VIEWPORT);
    if ((d->ever & 2) && (d->sc[0] > 0 || d->sc[1] > 0 || d->sc[2] < 0 || d->sc[3] < 0 || (int64_t)d->sc[0] + d->sc[2] < (int64_t)w || (int64_t)d->sc[1] + d->sc[3] < (int64_t)h)) return skip(V_VIEWPORT);
    pthread_mutex_lock(&g_mu); const int ok = cmp_make(); vkn_img *wim = ok ? scratch(im->d.format, w, h) : NULL; pthread_mutex_unlock(&g_mu);
    if (!wim || vkn_rp_use(wim) || vkn_rp_use(im)) return skip(V_SCRATCH);
    const vkn_view_desc vd = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = wim->d.format, .base_level = 0, .levels = 1, .base_layer = 0, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    const vkn_view_desc va = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = im->d.format, .base_level = lv, .levels = 1, .base_layer = col[0].layer, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    const VkImageView view = vkn_img_view(wim, &vd), tview = vkn_img_view(im, &va);
    if (!view || !tview) return skip(V_SCRATCH);
    VkDescriptorSet set = VK_NULL_HANDLE; uint32_t ndyn = 0, dyn[ETR_POST_DYN];
    if (!d->set || d->set(d->u, e->dsl, &set, &ndyn, dyn) || !set || ndyn > ETR_POST_DYN) return skip(V_SET);
    tjob *job = calloc(1, sizeof *job);
    if (!job || vkn_block_alloc(VKN_ARENA_STAGING, 64, 256, &job->res)) { free(job); atomic_fetch_add_explicit(&c_vfail, 1, RLX); return skip(V_SCRATCH); }
    memset(job->res.cpu, 0, 32);
    job->kind = e->kind; job->target = im; job->a = tview; job->b = view; job->w = w; job->h = h; job->channels = channels;
    const vkn_dev *dev = vkn_device();
    const VkDescriptorImageInfo ii = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet ws = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = e->img_binding, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii};
    vkUpdateDescriptorSets(dev->dev, 1, &ws, 0, NULL);
    vkn_rp_outside(d->rp);   // (the scratch dispatch must not sit inside whatever pass is open)
    before_write(d->cb);
    vkCmdBindPipeline(d->cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipe[fi]);
    if (e->heaps) {
        const VkDescriptorSet hs[2] = {vkn_heap_set((const vkn_heap *)etr_vkn_tex_heap_any()), vkn_heap_set((const vkn_heap *)etr_vkn_samp_heap_any())};
        vkCmdBindDescriptorSets(d->cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 0, 2, hs, 0, NULL);
    }
    vkCmdBindDescriptorSets(d->cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, e->set_index, 1, &set, ndyn, dyn);
    vkCmdDispatch(d->cb, (w + ETR_POST_LOCAL - 1) / ETR_POST_LOCAL, (h + ETR_POST_LOCAL - 1) / ETR_POST_LOCAL, 1);
    after_write(d->cb);
    if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(d->ctx);
    vkn_img_stamp_by(wim, d->ctx, VKN_WK_STORAGE_DISPATCH);
    atomic_fetch_add_explicit(&c_vdisp[e->kind], 1, RLX);
    t_job = job; return 2;
}
void etr_vkn_taalite_after(int ctx, vkn_rp_rec *rp, VkCommandBuffer cb) {
    tjob *j = t_job; if (!j) return;
    t_job = NULL;
    const vkn_dev *d = vkn_device();
    if (!d || !rp || !cb || g_cmp_state != 1) { vkn_retire(job_drop, j); atomic_fetch_add_explicit(&c_vlost, 1, RLX); return; }
    vkn_rp_outside(rp);   // the recorded draw's pass ends: its texels are in the target
    pthread_mutex_lock(&g_mu); j->set = cmp_set(); pthread_mutex_unlock(&g_mu);
    if (!j->set) { vkn_retire(job_drop, j); atomic_fetch_add_explicit(&c_vfail, 1, RLX); return; }
    const VkSampler smp = vkn_sampler_default();
    const VkDescriptorImageInfo ia = {smp, j->a, vkn_rp_rest(j->target)}, ib = {smp, j->b, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo br = {j->res.buf, j->res.off, 32};
    const VkWriteDescriptorSet w[3] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = j->set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ia},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = j->set, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ib},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = j->set, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &br}};
    vkUpdateDescriptorSets(d->dev, 3, w, 0, NULL);
    const uint32_t pc[2] = {j->kind == ETR_TL_TAA ? 0u : 1u, j->channels};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_cmp_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_cmp_pl, 0, 1, &j->set, 0, NULL);
    vkCmdPushConstants(cb, g_cmp_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
    vkCmdDispatch(cb, (j->w + 7) / 8, (j->h + 7) / 8, 1);
    if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(ctx);
    vkn_retire(job_read, j);
}

// ---------------------------------------------------------------- the census, the switches
uint64_t etr_vkn_taalite_stat(const char *n) {
    static const struct { const char *n; _Atomic uint64_t *p; } t[] = {
        {"swap_taa", &c_swap[0]}, {"swap_up", &c_swap[1]}, {"alt_taa", &c_alt[0]}, {"alt_up", &c_alt[1]}, {"keep_iface_taa", &c_keep[0][K_IFACE]}, {"keep_iface_up", &c_keep[1][K_IFACE]},
        {"keep_mask_taa", &c_keep[0][K_MASK]}, {"keep_mask_up", &c_keep[1][K_MASK]}, {"vprog_taa", &c_vprog[0]}, {"vprog_up", &c_vprog[1]}, {"vprog_no_taa", &c_vprog_no[0]}, {"vprog_no_up", &c_vprog_no[1]},
        {"vdisp_taa", &c_vdisp[0]}, {"vdisp_up", &c_vdisp[1]}, {"vlost", &c_vlost}, {"vfail", &c_vfail},
        {"skip_draw", &c_vskip[V_DRAW]}, {"skip_state", &c_vskip[V_STATE]}, {"skip_targets", &c_vskip[V_TARGETS]}, {"skip_format", &c_vskip[V_FORMAT]}, {"skip_viewport", &c_vskip[V_VIEWPORT]},
        {"skip_set", &c_vskip[V_SET]}, {"skip_scratch", &c_vskip[V_SCRATCH]},
        {"cmp_taa", &r_cmp[0]}, {"cmp_up", &r_cmp[1]}, {"texels_taa", &r_texels[0]}, {"texels_up", &r_texels[1]}, {"over4_taa", &r_over4[0]}, {"over4_up", &r_over4[1]},
        {"over1_taa", &r_over1[0]}, {"over1_up", &r_over1[1]}, {"nf_taa", &r_nf[0]}, {"nf_up", &r_nf[1]}, {"sum16_taa", &r_sum16[0]}, {"sum16_up", &r_sum16[1]}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(n, t[i].n)) return atomic_load_explicit(t[i].p, RLX);
    if (!strcmp(n, "max1024_taa")) return atomic_load_explicit(&r_max1024[0], RLX);
    if (!strcmp(n, "max1024_up")) return atomic_load_explicit(&r_max1024[1], RLX);
    return 0;
}
void etr_vkn_taalite_census(void) {
    INIT();
    if (g_mode <= 0) return;
    char b[1800]; int k = 0;
#define A(...) do { const int w_ = snprintf(b + k, sizeof b - (size_t)k, __VA_ARGS__); if (w_ > 0) k += w_; if (k > (int)sizeof b - 1) k = (int)sizeof b - 1; } while (0)
    A("[vkn] taalite [5.7 2.12] (DM_VK_NATIVE_TAALITE=%d, passes %#x):", g_mode, g_mask);
    int red = 0;
    for (int q = 0; q < ETR_TL_N; q++) {
        A(" %s %016llx: %s %llu", etr_vkn_taalite_name(q), (unsigned long long)etr_vkn_taalite_key(q), g_mode == 1 ? "programs with ours" : "verify forms",
          (unsigned long long)atomic_load_explicit(g_mode == 1 ? &c_swap[q] : &c_alt[q], RLX));
        for (int w = 0; w < K_N; w++) { const uint64_t v = atomic_load_explicit(&c_keep[q][w], RLX); if (v) A(", translated kept: %s %llu", k_kwhy[w], (unsigned long long)v); }
        const uint64_t iw = atomic_load_explicit(&c_iface_why[q], RLX); if (iw) A(" (last: %s)", etr_vkn_taalite_why((int)iw));
        if (g_mode == 2) {
            const uint64_t tx = atomic_load_explicit(&r_texels[q], RLX), o4 = atomic_load_explicit(&r_over4[q], RLX), nf = atomic_load_explicit(&r_nf[q], RLX);
            A("; verify: programs %llu (not %llu), dispatches %llu, compared %llu (texels %llu): display steps largest %.2f, mean %.4f, texels over 1 step %llu (%.3f %%), over 4 %llu, NaN / inf one side %llu, bits differ %llu",
              (unsigned long long)atomic_load_explicit(&c_vprog[q], RLX), (unsigned long long)atomic_load_explicit(&c_vprog_no[q], RLX), (unsigned long long)atomic_load_explicit(&c_vdisp[q], RLX),
              (unsigned long long)atomic_load_explicit(&r_cmp[q], RLX), (unsigned long long)tx, (double)atomic_load_explicit(&r_max1024[q], RLX) / 1024.0,
              tx ? (double)atomic_load_explicit(&r_sum16[q], RLX) / 16.0 / (double)tx : 0.0, (unsigned long long)atomic_load_explicit(&r_over1[q], RLX),
              tx ? 100.0 * (double)atomic_load_explicit(&r_over1[q], RLX) / (double)tx : 0.0, (unsigned long long)o4, (unsigned long long)nf, (unsigned long long)atomic_load_explicit(&r_bits[q], RLX));
            if (o4 || nf) red = 1;
        }
        A(";");
    }
    if (g_mode == 2) {
        A(" not compared:");
        for (int w = 0; w < V_N; w++) { const uint64_t v = atomic_load_explicit(&c_vskip[w], RLX); if (v) A(" %s %llu,", k_vwhy[w], (unsigned long long)v); }
        A(" lost %llu, failed %llu", (unsigned long long)atomic_load_explicit(&c_vlost, RLX), (unsigned long long)atomic_load_explicit(&c_vfail, RLX));
    }
#undef A
    LOG("%s%s", red ? RED : "", b);
}
void etr_vkn_taalite_install(void) {
    INIT();
    LOG("[vkn] taalite [5.7 2.12]: DM_VK_NATIVE_TAALITE=%d (1 = our fragment stages of the TAA resolve %016llx and the last pass %016llx; 0 = the translated ones; "
        "2 = the translated draw + ours as a dispatch into a scratch image, the difference in display steps measured on the GPU), DM_VK_NATIVE_TAALITE_MASK %#x",
        g_mode, (unsigned long long)etr_vkn_taalite_key(ETR_TL_TAA), (unsigned long long)etr_vkn_taalite_key(ETR_TL_UP), g_mask);
}
void etr_vkn_taalite_test_reset(void) {
    pthread_mutex_lock(&g_mu);
    atomic_store(&g_ne, 0); memset(g_e, 0, sizeof g_e);
    pthread_mutex_unlock(&g_mu);
    INIT(); read_env();
}
