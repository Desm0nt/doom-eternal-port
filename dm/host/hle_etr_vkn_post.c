// [ETERNAL route B, roadmap 4.3 28.11] The reduction chains as compute: the driver side. The rule, its conditions and the switch are in
// hle_etr_vkn_post.h; the SPIR-V side is hle_etr_vkn_post_spv.c. Threads: programs register from the build workers (a mutex), draws ask
// from the recording threads (the table is append-only, an entry is published by its last store), the census reads atomics.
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
#include "../gfx/vkn/vkn_mprof.h"
#include "../gfx/vkn/vkn_drvw.h"
#include "hle_etr_vkn_post.h"
#include "hle_etr_vkn_post_spv.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
// neighbours (weak: the host test links this file with the core and gives its own)
void etr_vkn_comp_new_recording(int ctx) __attribute__((weak));     // hle_etr_vkn_comp.c: its cache of the compute binds of a context
void *etr_vkn_tex_heap_any(void) __attribute__((weak));
void *etr_vkn_samp_heap_any(void) __attribute__((weak));
VkPipelineCache etr_vkn_warm_cache(void) __attribute__((weak));     // hle_etr_vkn_warm.c: the pipeline cache of the warm-up

static const uint32_t k_cmp_spv[] = {
#include "hle_etr_vkn_post_cmp.inc"
};
enum { NE = 64, NFMT = 3, NKEYS = 32, NSCR = 16 };
static const VkFormat k_fmt[NFMT] = {VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R32_SFLOAT};
// the chain shaders of the heavy spot (work/AUDIT-1127.md 1.2, f36-r6a `gpu by pass`): the second depth pyramid, bloom down, its blur,
// the 320x180 step, the exposure chain (128 .. 2) and its last step
static const uint64_t k_keys[] = {0x58910fff89bcc20dull, 0xda789995ff7ce10dull, 0x42bfe33339211583ull, 0x63632ebbe6990917ull, 0xa36eeb0592c1e850ull,
                                  0x5d45bcba05a50c60ull, 0x01a9480a8d782b1dull};
enum { R_DRAW, R_TRI, R_STATE, R_TARGETS, R_USAGE, R_FORMAT, R_VIEWPORT, R_SCISSOR, R_OPEN, R_SET, R_VIEW, R_N };
static const char *const k_reason[R_N] = {"not a 3-vertex triangle list", "the triangle does not cover the viewport (or its vertices are not readable)", "blending / a channel masked / line mode",
    "not one colour target without depth", "the target has no STORAGE usage", "no compute pipeline for the target's format", "the viewport is not the whole level",
    "the scissor is not the whole level", "its pass is already open", "the bindings did not resolve", "no view of the target"};
enum { P_VS, P_CLASS, P_STAGES, P_PUSH, P_BUILD, P_FULL, P_N };
static const char *const k_pno[P_N] = {"the vertex stage is not a pure copy of its input", "the fragment module is not in the class", "tessellation / geometry stages", "push constants in the fragment stage",
    "layout / module / pipeline refused", "the table is full"};

typedef struct pent {
    _Atomic(const void *) prog; uint64_t fs_key, vs_key;
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; uint32_t img_binding, set_index; int heaps;
    VkPipeline pipe[NFMT];
    _Atomic uint64_t disp, keep[R_N], vf_cmp, vf_ne, vf_texels; _Atomic uint32_t vf_max;
} pent;
static pent g_e[NE]; static _Atomic uint32_t g_ne;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_mode = -1, g_all, g_maxw = 960, g_maxh = 540, g_fmt_ok[NFMT], g_facts;
static uint64_t g_keys[NKEYS]; static int g_nkeys;
static _Atomic uint64_t c_seen, c_cand, c_pno[P_N], c_pipes, c_disp, c_keep[R_N], c_storage_rt, c_storage_grp_off, c_vf_cmp, c_vf_eq, c_vf_ne, c_vf_lost, c_vf_fail;
static _Atomic uint64_t c_pno_key[P_N];   // the last fragment key refused for each reason (the census names it)

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void read_env(void);
#define INIT() pthread_once(&g_once, read_env)   // (programs are built and targets created before the installs run: the switches are read at the first question)
int etr_vkn_post_mode(void) { INIT(); return g_mode > 0 ? g_mode : 0; }
static void facts(void) {   // which of the three formats the device writes as a storage image
    if (g_facts) return;
    const vkn_dev *d = vkn_device(); if (!d) return;
    pthread_mutex_lock(&g_mu);
    if (!g_facts) {
        for (int i = 0; i < NFMT; i++) {
            int ext = 0; const uint32_t sf = etr_vkn_post_image_format((uint32_t)k_fmt[i], &ext, NULL);
            g_fmt_ok[i] = sf && (!ext || d->feat.shaderStorageImageExtendedFormats) &&
                          vkn_fmt_image_ok(k_fmt[i], VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0);
        }
        g_facts = 1;
    }
    pthread_mutex_unlock(&g_mu);
}
static int fmt_index(VkFormat f) { for (int i = 0; i < NFMT; i++) if (k_fmt[i] == f) return i; return -1; }
int etr_vkn_post_want_storage(uint32_t vk_format, uint32_t w, uint32_t h, uint32_t samples, int plain_2d, int group) {
    INIT();
    if (g_mode <= 0 || !plain_2d || samples > 1 || !w || !h || w > (uint32_t)g_maxw || h > (uint32_t)g_maxh) return 0;
    const int i = fmt_index((VkFormat)vk_format); if (i < 0) return 0;
    facts(); if (!g_fmt_ok[i]) return 0;
    if (group == 0) { atomic_fetch_add_explicit(&c_storage_grp_off, 1, RLX); return 0; }   // (the first row of its RTALIAS group has none)
    atomic_fetch_add_explicit(&c_storage_rt, 1, RLX);
    return 1;
}
int etr_vkn_post_key_wanted(uint64_t k) {
    INIT();
    if (g_mode <= 0 || !k) return 0;
    if (g_all) return 1;
    for (int i = 0; i < g_nkeys; i++) if (g_keys[i] == k) return 1;
    return 0;
}

// ---------------------------------------------------------------- programs
static void pno(int why, uint64_t key) { atomic_fetch_add_explicit(&c_pno[why], 1, RLX); atomic_store_explicit(&c_pno_key[why], key, RLX); }
int etr_vkn_post_program(const etr_vkn_post_prog *p) {
    if (g_mode <= 0 || !p || !p->prog || !p->fs || !p->vs || !etr_vkn_post_key_wanted(p->fs_key)) return 0;
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    facts();
    atomic_fetch_add_explicit(&c_seen, 1, RLX);
    pthread_mutex_lock(&g_mu);
    const uint32_t n = atomic_load_explicit(&g_ne, RLX);
    for (uint32_t i = 0; i < n; i++)   // built again (its SPIR-V was dropped and wanted back): the entry stands; another program at this address: the old entry dies
        if (atomic_load_explicit(&g_e[i].prog, RLX) == p->prog) {
            if (g_e[i].fs_key == p->fs_key && g_e[i].vs_key == p->vs_key) { pthread_mutex_unlock(&g_mu); return 1; }
            atomic_store_explicit(&g_e[i].prog, NULL, memory_order_release);
        }
    int rc = 0; uint32_t loc = 0; etr_vkn_post_fs fs;
    if (p->other_stages) pno(P_STAGES, p->fs_key);
    else if (p->fs_push) pno(P_PUSH, p->fs_key);
    else if (!etr_vkn_post_vs_passthrough(p->vs, p->nvs, &loc) || loc != 0 || !(p->vs_inputs & 1)) pno(P_VS, p->fs_key);   // (location 0: the attribute the draw path reads the triangle from)
    else if (etr_vkn_post_fs_class(p->fs, p->nfs, &fs)) pno(P_CLASS, p->fs_key);
    else if (n >= NE) pno(P_FULL, p->fs_key);
    else {
        pent *e = &g_e[n]; memset(e, 0, sizeof *e);
        e->fs_key = p->fs_key; e->vs_key = p->vs_key; e->heaps = p->heaps; e->set_index = p->heaps ? 2 : 0;
        VkDescriptorSetLayoutBinding lb[128]; uint32_t nlb = 0, top = 0; int ok = p->nlb < 127;
        for (uint32_t i = 0; ok && i < p->nlb; i++) { lb[nlb] = p->lb[i]; lb[nlb].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; lb[nlb].pImmutableSamplers = NULL; if (lb[nlb].binding >= top) top = lb[nlb].binding + 1; nlb++; }
        e->img_binding = top;
        lb[nlb++] = (VkDescriptorSetLayoutBinding){.binding = top, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
        const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nlb, .pBindings = lb};
        ok = ok && !vkCreateDescriptorSetLayout(d->dev, &li, NULL, &e->dsl);
        const VkDescriptorSetLayout sets[3] = {p->heaps ? p->hl[0] : e->dsl, p->heaps ? p->hl[1] : VK_NULL_HANDLE, e->dsl};
        const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = p->heaps ? 3u : 1u, .pSetLayouts = sets};
        ok = ok && !vkCreatePipelineLayout(d->dev, &pi, NULL, &e->pl);
        int made = 0;
        for (int f = 0; ok && f < NFMT; f++) {
            if (!g_fmt_ok[f]) continue;
            uint32_t *cw = NULL; etr_vkn_post_fs a;
            const size_t cn = etr_vkn_post_fs2cs(p->fs, p->nfs, e->set_index, e->img_binding, etr_vkn_post_image_format((uint32_t)k_fmt[f], NULL, NULL), &cw, &a);
            if (!cn || !cw) continue;
            const VkShaderModule m = vkn_module_create(cw, cn); free(cw);
            if (!m) continue;
            VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = e->pl};
            ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"};
            if (vkn_drvw_ccp(d->dev, etr_vkn_warm_cache ? etr_vkn_warm_cache() : VK_NULL_HANDLE, 1, &ci, NULL, &e->pipe[f]) || !e->pipe[f]) e->pipe[f] = VK_NULL_HANDLE;
            else { made++; atomic_fetch_add_explicit(&c_pipes, 1, RLX); }
            vkn_module_destroy(m);
        }
        if (!ok || !made) {
            pno(P_BUILD, p->fs_key);
            if (e->pl) vkDestroyPipelineLayout(d->dev, e->pl, NULL);
            if (e->dsl) vkDestroyDescriptorSetLayout(d->dev, e->dsl, NULL);
            memset(e, 0, sizeof *e);
        } else {
            atomic_store_explicit(&e->prog, p->prog, memory_order_release); atomic_store_explicit(&g_ne, n + 1, memory_order_release);
            atomic_fetch_add_explicit(&c_cand, 1, RLX); rc = 1;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return rc;
}
static pent *find(const void *prog) {
    const uint32_t n = atomic_load_explicit(&g_ne, memory_order_acquire);
    for (uint32_t i = 0; i < n; i++) if (atomic_load_explicit(&g_e[i].prog, memory_order_acquire) == prog) return &g_e[i];
    return NULL;
}

// ---------------------------------------------------------------- =2: the comparison
typedef struct pjob { vkn_block res; VkDescriptorSet set; pent *e; vkn_img *target; VkImageView a, b; uint32_t w, h, channels; int armed; } pjob;
static VkPipeline g_cmp_pipe; static VkPipelineLayout g_cmp_pl; static VkDescriptorSetLayout g_cmp_dsl; static VkDescriptorPool g_cmp_pool; static int g_cmp_state;
static struct { vkn_img *im; VkFormat f; uint32_t w, h; } g_scr[NSCR]; static int g_nscr;
static __thread pjob *t_job;
static _Atomic int g_vf_logged;
static int cmp_make(void) {   // under g_mu
    if (g_cmp_state) return g_cmp_state == 1;
    const vkn_dev *d = vkn_device(); g_cmp_state = 2; if (!d) return 0;
    const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_cmp_spv, .pCode = k_cmp_spv};
    const VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                                {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb};
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkn_drvw_csm(d->dev, &mi, NULL, &m) || vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g_cmp_dsl)) return 0;
    const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_cmp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(d->dev, &pi, NULL, &g_cmp_pl)) return 0;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g_cmp_pl};
    ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"};
    if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_cmp_pipe) || !g_cmp_pipe) return 0;
    g_cmp_state = 1; return 1;
}
// a set of the comparison (under g_mu). The sets are never freed one by one (the device's entry table has no vkFreeDescriptorSets): a
// pool of CMP_SETS, then the next one; the full pool is destroyed three frames later, when no recording names its sets.
enum { CMP_SETS = 256 };
static uint32_t g_cmp_used;
static void cmp_pool_destroy(void *p) { const vkn_dev *d = vkn_device(); if (d) vkDestroyDescriptorPool(d->dev, (VkDescriptorPool)(uintptr_t)p, NULL); }
static VkDescriptorSet cmp_set(void) {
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
    const char *why = NULL; vkn_img *im = vkn_img_create(&d, 0x504f5354ull, &why);
    if (!im || !vkn_img_bind(im)) return NULL;
    g_scr[g_nscr].im = im; g_scr[g_nscr].f = f; g_scr[g_nscr].w = w; g_scr[g_nscr].h = h; g_nscr++;
    return im;
}
static void job_free(pjob *j) {
    if (j->res.buf) vkn_block_free(&j->res);
    free(j);
}
static const uint32_t *g_test_res;   // host tests: the words a comparison is read as (the mock runs no shader)
void etr_vkn_post_test_result(const uint32_t *r) { g_test_res = r; }
static void job_read(void *p) {   // three frames later: the GPU is done with the recording
    pjob *j = p; const volatile uint32_t *r = g_test_res ? g_test_res : (const volatile uint32_t *)j->res.cpu;
    const uint32_t ne = r[0], n = r[5], nan = r[6]; uint32_t mx = 0; for (int c = 1; c <= 4; c++) if (r[c] > mx) mx = r[c];
    atomic_fetch_add_explicit(&c_vf_cmp, 1, RLX); atomic_fetch_add_explicit(&j->e->vf_cmp, 1, RLX);
    if (!ne && n == j->w * j->h) atomic_fetch_add_explicit(&c_vf_eq, 1, RLX);
    else {
        atomic_fetch_add_explicit(&c_vf_ne, 1, RLX); atomic_fetch_add_explicit(&j->e->vf_ne, 1, RLX); atomic_fetch_add_explicit(&j->e->vf_texels, ne, RLX);
        uint32_t old = atomic_load_explicit(&j->e->vf_max, RLX); while (mx > old && !atomic_compare_exchange_weak_explicit(&j->e->vf_max, &old, mx, RLX, RLX)) {}
        if (atomic_fetch_add_explicit(&g_vf_logged, 1, RLX) < 24) {
            float fm[4]; for (int c = 0; c < 4; c++) { const uint32_t b = r[1 + c]; memcpy(&fm[c], &b, 4); }
            LOG(RED "[vkn] post verify [4.3] (DM_VK_NATIVE_POST=2): fragment %016llx into %ux%u: the dispatch's picture differs from the pass's in %u of %u texels (%u compared; largest |a - b| by channel "
                "%g %g %g %g; texels with a NaN / infinity on one side %u) - this key must stay a pass: DM_VK_NATIVE_POST_KEYS without it, and tell the 4.3 owner",
                (unsigned long long)j->e->fs_key, j->w, j->h, ne, j->w * j->h, n, (double)fm[0], (double)fm[1], (double)fm[2], (double)fm[3], nan);
        }
    }
    job_free(j);
}
static void job_drop(void *p) { job_free(p); }

// ---------------------------------------------------------------- the draw
static int keep(pent *e, int why) { atomic_fetch_add_explicit(&c_keep[why], 1, RLX); atomic_fetch_add_explicit(&e->keep[why], 1, RLX); return 0; }
static void before_write(VkCommandBuffer cb) {   // what earlier passes / copies / dispatches wrote is there to read, earlier reads of the target are done
    const vkn_dep dep = {VKN_S2_VERTEX_SHADER | VKN_S2_FRAGMENT_SHADER | VKN_S2_COLOR_OUTPUT | VKN_S2_COMPUTE | VKN_S2_TRANSFER, VKN_S2_COMPUTE,
                         VKN_A2_COLOR_WRITE | VKN_A2_SHADER_WRITE | VKN_A2_TRANSFER_WRITE, VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE, 0};
    vkn_cmd_dep(cb, &dep);
}
static void after_write(VkCommandBuffer cb) {   // the dispatch's texels are there for whatever comes next
    const vkn_dep dep = {VKN_S2_COMPUTE, VKN_S2_ALL_COMMANDS, VKN_A2_SHADER_WRITE, VKN_A2_MEMORY_READ | VKN_A2_MEMORY_WRITE, 0}; vkn_cmd_dep(cb, &dep);
}
int etr_vkn_post_try(const etr_vkn_post_draw *d) {
    INIT();
    if (g_mode <= 0 || !d || !d->rp || !d->cb) return 0;
    pent *e = find(d->prog); if (!e) return 0;
    if (t_job) { vkn_retire(job_drop, t_job); t_job = NULL; atomic_fetch_add_explicit(&c_vf_lost, 1, RLX); }   // (a verify whose draw never came back)
    if (!d->tri_list || d->indirect || d->count != 3) return keep(e, R_DRAW);
    vkn_pso_nvn sn; vkn_pso_decode(d->state_word, &sn);
    if (!d->tri_ok || !etr_vkn_post_tri_covers(d->tri, sn.cull, sn.front)) return keep(e, R_TRI);
    uint32_t nc = 0; vkn_rp_att col[VKN_RP_COLORS], dep; int has_d = 0;
    if (vkn_rp_cur(d->rp, &nc, col, &dep, &has_d) || nc < 1 || !col[0].img || has_d) return keep(e, R_TARGETS);
    for (uint32_t i = 1; i < nc && i < VKN_RP_COLORS; i++) if (col[i].img) return keep(e, R_TARGETS);
    vkn_img *im = col[0].img; const uint32_t lv = col[0].level;
    if ((col[0].fmt && col[0].fmt != im->d.format) || im->d.samples != VK_SAMPLE_COUNT_1_BIT || im->d.type != VK_IMAGE_TYPE_2D || lv >= im->d.levels || col[0].layer >= im->d.layers) return keep(e, R_TARGETS);
    const int fi = fmt_index(im->d.format); uint32_t channels = 0; etr_vkn_post_image_format((uint32_t)im->d.format, NULL, &channels);
    if (fi < 0 || !e->pipe[fi]) return keep(e, R_FORMAT);
    if (!(im->d.usage & VK_IMAGE_USAGE_STORAGE_BIT)) return keep(e, R_USAGE);
    if (sn.blend_en || sn.poly_mode != 2) return keep(e, R_STATE);
    for (uint32_t c = 0; c < channels && c < 4; c++) if (!sn.write[c]) return keep(e, R_STATE);
    const uint32_t w = im->d.w >> lv ? im->d.w >> lv : 1, h = im->d.h >> lv ? im->d.h >> lv : 1;
    if ((d->ever & 1) && d->vp[2] > 0 && d->vp[3] != 0) { if (d->vp[0] != 0 || d->vp[1] != 0 || d->vp[2] != (float)w || d->vp[3] != (float)h) return keep(e, R_VIEWPORT); }   // (never set: the draw path gives the whole target)
    if ((d->ever & 2) && (d->sc[0] > 0 || d->sc[1] > 0 || d->sc[2] < 0 || d->sc[3] < 0 || (int64_t)d->sc[0] + d->sc[2] < (int64_t)w || (int64_t)d->sc[1] + d->sc[3] < (int64_t)h)) return keep(e, R_SCISSOR);
    if (g_mode == 1 && vkn_rp_is_open(d->rp)) return keep(e, R_OPEN);
    // the image the dispatch writes: the target's level, or (=2) a scratch image of its shape
    vkn_img *wim = im; uint32_t wlv = lv, wly = col[0].layer; pjob *job = NULL;
    if (g_mode == 2) {
        pthread_mutex_lock(&g_mu); const int ok = cmp_make(); wim = ok ? scratch(im->d.format, w, h) : NULL; pthread_mutex_unlock(&g_mu);
        if (!wim || vkn_rp_use(wim)) { atomic_fetch_add_explicit(&c_vf_fail, 1, RLX); return 0; }
        wlv = 0; wly = 0;
    }
    if (vkn_rp_use(im)) return keep(e, R_VIEW);
    const vkn_view_desc vd = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = wim->d.format, .base_level = wlv, .levels = 1, .base_layer = wly, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    const VkImageView view = vkn_img_view(wim, &vd);
    if (!view) return keep(e, R_VIEW);
    VkDescriptorSet set = VK_NULL_HANDLE; uint32_t ndyn = 0, dyn[ETR_POST_DYN];
    if (!d->set || d->set(d->u, e->dsl, &set, &ndyn, dyn) || !set || ndyn > ETR_POST_DYN) return keep(e, R_SET);
    const vkn_dev *dev = vkn_device();
    const VkDescriptorImageInfo ii = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet ws = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = e->img_binding, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii};
    vkUpdateDescriptorSets(dev->dev, 1, &ws, 0, NULL);
    if (g_mode == 2) {
        job = calloc(1, sizeof *job);
        const vkn_view_desc va = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = im->d.format, .base_level = lv, .levels = 1, .base_layer = col[0].layer, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
        if (job) { job->e = e; job->target = im; job->a = vkn_img_view(im, &va); job->b = view; job->w = w; job->h = h; job->channels = channels; }
        if (!job || !job->a || vkn_block_alloc(VKN_ARENA_STAGING, 64, 256, &job->res)   /* (256: any device's storage buffer offset alignment) */) { free(job); atomic_fetch_add_explicit(&c_vf_fail, 1, RLX); return 0; }
        memset(job->res.cpu, 0, 32);
        vkn_rp_outside(d->rp);   // (the scratch dispatch must not sit inside whatever pass is open)
    } else if (vkn_rp_replace_begin(d->rp, 0)) return keep(e, R_TARGETS);
    before_write(d->cb);   // (a pass's end orders its attachment writes before compute reads, not a read of the target before this write)
    vkCmdBindPipeline(d->cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipe[fi]);
    if (e->heaps) {
        const VkDescriptorSet hs[2] = {vkn_heap_set((const vkn_heap *)etr_vkn_tex_heap_any()), vkn_heap_set((const vkn_heap *)etr_vkn_samp_heap_any())};
        vkCmdBindDescriptorSets(d->cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, 0, 2, hs, 0, NULL);
    }
    vkCmdBindDescriptorSets(d->cb, VK_PIPELINE_BIND_POINT_COMPUTE, e->pl, e->set_index, 1, &set, ndyn, dyn);
    if (g_mode == 1) vkn_mprof_dispatch((uint32_t)d->ctx, d->cb, e->fs_key);
    vkCmdDispatch(d->cb, (w + ETR_POST_LOCAL - 1) / ETR_POST_LOCAL, (h + ETR_POST_LOCAL - 1) / ETR_POST_LOCAL, 1);
    after_write(d->cb);
    if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(d->ctx);   // (its cache of this context's compute binds no longer holds)
    if (g_mode == 2) { vkn_img_stamp_by(wim, d->ctx, VKN_WK_STORAGE_DISPATCH); job->armed = 1; t_job = job; return 2; }
    vkn_rp_replace_end(d->rp, 0);
    atomic_fetch_add_explicit(&c_disp, 1, RLX); atomic_fetch_add_explicit(&e->disp, 1, RLX);
    return 1;
}
void etr_vkn_post_after(int ctx, vkn_rp_rec *rp, VkCommandBuffer cb) {
    pjob *j = t_job; if (!j) return;
    t_job = NULL;
    const vkn_dev *d = vkn_device();
    if (!d || !rp || !cb || g_cmp_state != 1) { vkn_retire(job_drop, j); atomic_fetch_add_explicit(&c_vf_lost, 1, RLX); return; }
    vkn_rp_outside(rp);   // the recorded draw's pass ends: its texels are in the target
    pthread_mutex_lock(&g_mu); j->set = cmp_set(); pthread_mutex_unlock(&g_mu);
    if (!j->set) { vkn_retire(job_drop, j); atomic_fetch_add_explicit(&c_vf_fail, 1, RLX); return; }
    const VkSampler smp = vkn_sampler_default();
    const VkDescriptorImageInfo ia = {smp, j->a, vkn_rp_rest(j->target)}, ib = {smp, j->b, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo br = {j->res.buf, j->res.off, 32};
    const VkWriteDescriptorSet w[3] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = j->set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ia},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = j->set, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ib},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = j->set, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &br}};
    vkUpdateDescriptorSets(d->dev, 3, w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_cmp_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_cmp_pl, 0, 1, &j->set, 0, NULL);
    vkCmdPushConstants(cb, g_cmp_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &j->channels);
    vkCmdDispatch(cb, (j->w + 7) / 8, (j->h + 7) / 8, 1);
    if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(ctx);
    vkn_retire(job_read, j);
}

// ---------------------------------------------------------------- the census, the switches
uint64_t etr_vkn_post_stat(const char *n) {
    static const struct { const char *n; _Atomic uint64_t *p; } t[] = {{"seen", &c_seen}, {"candidates", &c_cand}, {"pipes", &c_pipes}, {"dispatches", &c_disp}, {"storage_rt", &c_storage_rt}, {"storage_grp_off", &c_storage_grp_off},
        {"vf_cmp", &c_vf_cmp}, {"vf_eq", &c_vf_eq}, {"vf_ne", &c_vf_ne}, {"vf_lost", &c_vf_lost}, {"vf_fail", &c_vf_fail},
        {"p_vs", &c_pno[P_VS]}, {"p_class", &c_pno[P_CLASS]}, {"p_stages", &c_pno[P_STAGES]}, {"p_push", &c_pno[P_PUSH]}, {"p_build", &c_pno[P_BUILD]},
        {"k_draw", &c_keep[R_DRAW]}, {"k_tri", &c_keep[R_TRI]}, {"k_state", &c_keep[R_STATE]}, {"k_targets", &c_keep[R_TARGETS]}, {"k_usage", &c_keep[R_USAGE]}, {"k_format", &c_keep[R_FORMAT]},
        {"k_viewport", &c_keep[R_VIEWPORT]}, {"k_scissor", &c_keep[R_SCISSOR]}, {"k_open", &c_keep[R_OPEN]}, {"k_set", &c_keep[R_SET]}, {"k_view", &c_keep[R_VIEW]}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(n, t[i].n)) return atomic_load_explicit(t[i].p, RLX);
    return 0;
}
void etr_vkn_post_census(void) {
    INIT();
    if (g_mode <= 0) return;
    static uint64_t p_disp, p_keep; static uint32_t p_frame;
    const uint64_t disp = atomic_load_explicit(&c_disp, RLX); uint64_t kept = 0; for (int i = 0; i < R_N; i++) kept += atomic_load_explicit(&c_keep[i], RLX);
    const uint32_t fr = vkn_img_frame(); const double nf = fr > p_frame ? (double)(fr - p_frame) : 1.0;
    char b[2400]; int k = 0;
#define A(...) do { const int w_ = snprintf(b + k, sizeof b - (size_t)k, __VA_ARGS__); if (w_ > 0) k += w_; if (k > (int)sizeof b - 1) k = (int)sizeof b - 1; } while (0)
    A("[vkn] post [4.3 28.11] (DM_VK_NATIVE_POST=%d, keys %s): one-draw full-target passes as a compute dispatch: %.1f a frame (since start %llu); kept as passes %.1f a frame", g_mode,
      g_all ? "all" : "the chain list", (double)(disp - p_disp) / nf, (unsigned long long)disp, (double)(kept - p_keep) / nf);
    for (int i = 0; i < R_N; i++) { const uint64_t v = atomic_load_explicit(&c_keep[i], RLX); if (v) A("%s %s %llu", i ? ";" : " -", k_reason[i], (unsigned long long)v); }
    A("; programs: wanted by key %llu, taken %llu (compute pipelines %llu)", (unsigned long long)atomic_load_explicit(&c_seen, RLX), (unsigned long long)atomic_load_explicit(&c_cand, RLX),
      (unsigned long long)atomic_load_explicit(&c_pipes, RLX));
    for (int i = 0; i < P_N; i++) { const uint64_t v = atomic_load_explicit(&c_pno[i], RLX); if (v) A(", refused: %s %llu (last %016llx)", k_pno[i], (unsigned long long)v, (unsigned long long)atomic_load_explicit(&c_pno_key[i], RLX)); }
    A("; targets given the STORAGE usage %llu, kept without it as their RTALIAS group's first row %llu (formats writable: R11G11B10F %d, R16F %d, R32F %d)", (unsigned long long)atomic_load_explicit(&c_storage_rt, RLX),
      (unsigned long long)atomic_load_explicit(&c_storage_grp_off, RLX), g_fmt_ok[0], g_fmt_ok[1], g_fmt_ok[2]);
    const uint32_t n = atomic_load_explicit(&g_ne, memory_order_acquire);
    A("; by fragment key:");
    for (uint32_t i = 0; i < n && k < (int)sizeof b - 200; i++) {
        pent *e = &g_e[i]; if (!atomic_load_explicit(&e->prog, RLX)) continue;
        uint64_t kp = 0; for (int q = 0; q < R_N; q++) kp += atomic_load_explicit(&e->keep[q], RLX);
        A(" %016llx %llu / kept %llu", (unsigned long long)e->fs_key, (unsigned long long)atomic_load_explicit(&e->disp, RLX), (unsigned long long)kp);
        if (g_mode == 2) { uint32_t mb = atomic_load_explicit(&e->vf_max, RLX); float mf; memcpy(&mf, &mb, 4);
            A(" (verify %llu, differ %llu, texels %llu, largest %g)", (unsigned long long)atomic_load_explicit(&e->vf_cmp, RLX), (unsigned long long)atomic_load_explicit(&e->vf_ne, RLX),
              (unsigned long long)atomic_load_explicit(&e->vf_texels, RLX), (double)mf); }
    }
    const uint64_t vne = atomic_load_explicit(&c_vf_ne, RLX);
    if (g_mode == 2) A("; verify: passes compared %llu, equal %llu, DIFFER %llu; not compared: no scratch / set %llu, the draw did not come back %llu", (unsigned long long)atomic_load_explicit(&c_vf_cmp, RLX),
                       (unsigned long long)atomic_load_explicit(&c_vf_eq, RLX), (unsigned long long)vne, (unsigned long long)atomic_load_explicit(&c_vf_fail, RLX), (unsigned long long)atomic_load_explicit(&c_vf_lost, RLX));
#undef A
    LOG("%s%s", g_mode == 2 && vne ? RED : "", b);
    p_disp = disp; p_keep = kept; p_frame = fr;
}
static void read_env(void) {
    const char *e = getenv("DM_VK_NATIVE_POST"); g_mode = e && *e ? atoi(e) : 1; if (g_mode < 0 || g_mode > 2) g_mode = 1;
    e = getenv("DM_VK_NATIVE_POST_MAXW"); if (e && *e) g_maxw = atoi(e);
    e = getenv("DM_VK_NATIVE_POST_MAXH"); if (e && *e) g_maxh = atoi(e);
    g_all = 0; g_nkeys = 0;
    e = getenv("DM_VK_NATIVE_POST_KEYS");
    if (e && !strcmp(e, "all")) g_all = 1;
    else if (e && *e) { for (const char *p = e; *p && g_nkeys < NKEYS;) { char *end; const uint64_t v = strtoull(p, &end, 16); if (end == p) { p++; continue; } if (v) g_keys[g_nkeys++] = v; p = end; } }
    else { for (size_t i = 0; i < sizeof k_keys / 8; i++) g_keys[g_nkeys++] = k_keys[i]; }
}
void etr_vkn_post_install(void) {
    INIT();
    LOG("[vkn] post [4.3 28.11]: DM_VK_NATIVE_POST=%d (1 = one-draw full-target passes of the reduction chains as compute dispatches of the player's own fragment shader; 2 = the passes as recorded + "
        "the dispatch into a scratch image, compared on the GPU; 0 = off), DM_VK_NATIVE_POST_KEYS %s (%d keys), targets up to %dx%d get the STORAGE usage", g_mode, g_all ? "all" : "list", g_nkeys, g_maxw, g_maxh);
}
void etr_vkn_post_test_reset(void) {
    pthread_mutex_lock(&g_mu);
    atomic_store(&g_ne, 0); memset(g_e, 0, sizeof g_e); g_facts = 0;
    pthread_mutex_unlock(&g_mu);
    INIT(); read_env();
}
