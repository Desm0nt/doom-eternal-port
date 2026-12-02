// [ETERNAL route B 5.20 V1 2.12] The visibility buffer at run time: what and why in hle_etr_vkn_vbr.h. This file: the switch, the stamp map,
// the programs' resolve modules and pipelines (a worker of ours builds them), the frame's table and buckets, the covered draws, the resolve
// recording at the end of OPAQUE's split, the census.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_vbr.h"
#include "hle_etr_vkn_vbr_spv.h"
#include "hle_etr_vkn_visbuf.h"
#include "hle_etr_vkn_state.h"
#include "hle_etr_vkn_fsout.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
extern int dm_vk_bda_vkn __attribute__((weak));
int etr_vkn_pool_piece(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len) __attribute__((weak));
etr_vkn_rec *etr_vkn_rec_chunk_begin(etr_vkn_rec *p, int i) __attribute__((weak));
int etr_vkn_rec_chunk_end(etr_vkn_rec *r, etr_vkn_rec *p) __attribute__((weak));
int etr_vkn_draw_merged_src2(const void *gp, uint8_t variant, uint32_t vtx, vkn_pso_src *src) __attribute__((weak));
vkn_img *etr_vkn_visbuf_img(uint32_t w, uint32_t h) __attribute__((weak));

enum { NTAB = 6, ENTMAX = 4096, MAXB = 8, NPS = 4, TABW = ETR_VBR_HDR + ETR_VBR_SLOTN + ENTMAX * ETR_VBR_ENT_W };
static int g_mode, g_inst, g_reverse = 1, g_maxb = 4; static uint32_t g_minidx = 1024;
static uint64_t g_keys[16]; static int g_nkeys, g_allkeys;
static _Atomic uint64_t g_n[ETR_VBR_N_N];
static void note(int k, uint64_t n) { atomic_fetch_add_explicit(&g_n[k], n, RLX); }
uint64_t etr_vkn_vbr_stat(int k) { return k >= 0 && k < ETR_VBR_N_N ? atomic_load_explicit(&g_n[k], RLX) : 0; }
int etr_vkn_vbr_mode(void) { return g_mode; }

static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_vbr_install(void) {
    if (g_inst) return;
    g_inst = 1;
    const int v = env_int("DM_VK_NATIVE_VISBUF", 0);
    g_mode = v == 1 || v == 2 ? v : 0;
    g_reverse = env_int("DM_VK_NATIVE_VISBUF_REVERSE", 1) != 0;
    g_maxb = env_int("DM_VK_NATIVE_VISBUF_BUCKETS", 4); if (g_maxb < 1) g_maxb = 1; if (g_maxb > MAXB) g_maxb = MAXB;
    const int mi = env_int("DM_VK_NATIVE_VISBUF_MINIDX", 1024); g_minidx = mi < 0 ? 0u : (uint32_t)mi;
    // the programs (fragment keys): the s66 census's fit ones (66 % + 14 % + 6 % of OPAQUE's pixels) and the decal-less sibling of the first
    const char *pk = getenv("DM_VK_NATIVE_VISBUF_PROGS");
    char buf[512]; snprintf(buf, sizeof buf, "%s", pk && *pk ? pk : "665dc837d9491750,947bafc89c616bfd,9825b09815c92980,450ab6175098ff64");
    g_nkeys = 0; g_allkeys = !strcmp(buf, "all");
    for (char *t = strtok(buf, ", "); t && g_nkeys < 16; t = strtok(NULL, ", ")) if (strcmp(t, "all")) g_keys[g_nkeys++] = strtoull(t, NULL, 16);
    if (g_mode) LOG("[vkn] visbuf V1 [5.20]: DM_VK_NATIVE_VISBUF=%d (%s); programs %s; draws >= %u indices (DM_VK_NATIVE_VISBUF_MINIDX); %d buckets a frame at most; depth %s",
                    g_mode, g_mode == 1 ? "the covered OPAQUE draws are not recorded: the resolve shades them" : "VERIFY: the covered draws are recorded too, after the resolve (the image is the old path's)",
                    g_allkeys ? "all that fuse" : buf, g_minidx, g_maxb, g_reverse ? "reverse (GEQUAL)" : "forward (LEQUAL)");
}
void etr_vkn_vbr_test_set(int mode) { g_inst = 1; g_mode = mode; for (int k = 0; k < ETR_VBR_N_N; k++) atomic_store(&g_n[k], 0); }

// ---------------------------------------------------------------- buffers with a device address
static PFN_vkGetBufferDeviceAddress g_gbda;
static uint64_t bda_of(VkBuffer b) {
    const vkn_dev *d = vkn_device(); if (!d || !b) return 0;
    if (!g_gbda) { g_gbda = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddress");
                   if (!g_gbda) g_gbda = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddressKHR"); }
    if (!g_gbda) return 0;
    const VkBufferDeviceAddressInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b};
    return (uint64_t)g_gbda(d->dev, &bi);
}
static int buf_make(uint64_t size, VkBuffer *buf, uint32_t **cpu, uint64_t *dev) {
    const vkn_dev *d = vkn_device(); if (!d || !(&dm_vk_bda_vkn && dm_vk_bda_vkn > 0)) return -1;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(d->dev, &bi, NULL, buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d->dev, *buf, &mr);
    const int t = vkn_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateFlagsInfo fl = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl, mr.size, (uint32_t)t};
    VkDeviceMemory mem; void *p = NULL;
    if (t < 0 || vkAllocateMemory(d->dev, &ai, NULL, &mem) != VK_SUCCESS) { vkDestroyBuffer(d->dev, *buf, NULL); return -1; }
    if (vkBindBufferMemory(d->dev, *buf, mem, 0) != VK_SUCCESS || vkMapMemory(d->dev, mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) { vkDestroyBuffer(d->dev, *buf, NULL); vkFreeMemory(d->dev, mem, NULL); return -1; }
    *cpu = p; *dev = bda_of(*buf);
    return *dev ? 0 : -1;
}
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_bufs;   // 0 not yet, 1 made, -1 failed
static VkBuffer g_mapb, g_tabb[NTAB]; static uint32_t *g_map, *g_tab[NTAB]; static uint64_t g_mapd, g_tabd[NTAB];
static int bufs_ready(void) {
    int s = atomic_load_explicit(&g_bufs, memory_order_acquire);
    if (s) return s > 0;
    pthread_mutex_lock(&g_mu);
    if (!(s = atomic_load(&g_bufs))) {
        s = buf_make(4ull * ETR_VBR_MAPN, &g_mapb, &g_map, &g_mapd) ? -1 : 1;
        for (int k = 0; k < NTAB && s > 0; k++) if (buf_make(4ull * TABW, &g_tabb[k], &g_tab[k], &g_tabd[k])) s = -1;
        if (s > 0) memset(g_map, 0, 4ull * ETR_VBR_MAPN);
        else LOG(RED "[vkn] visbuf V1 [5.20]: the stamp map / tables could not be made (no bufferDeviceAddress / memory): V1 is off");
        atomic_store_explicit(&g_bufs, s, memory_order_release);
    }
    pthread_mutex_unlock(&g_mu);
    return s > 0;
}
void etr_vkn_vbr_bracket(uint32_t stamp, int slot, int one) {
    if (!g_mode || !bufs_ready()) return;
    g_map[stamp & (ETR_VBR_MAPN - 1)] = one && slot >= 0 && slot < ETR_VBR_SLOTN ? (uint32_t)slot + 1u : 0u;
    note(one ? ETR_VBR_N_MAP1 : ETR_VBR_N_MAPN, 1);
}

// ---------------------------------------------------------------- programs, our set, pipelines
typedef struct vbr_prog {
    const void *g; uint64_t key; uint32_t si; int heaps, cond_word; uint32_t nvec, outs;
    VkShaderModule fs; VkPipelineLayout pl;
    struct { _Atomic int st; uint32_t vtx; VkRenderPass rp; uint32_t nc; VkSampleCountFlagBits smp; VkPipeline pipe; } ps[NPS];   // st 0 free, 1 queued, 2 ready, -1 failed
    pthread_mutex_t mu;
} vbr_prog;
static VkDescriptorSetLayout g_dsl; static VkDescriptorPool g_dpool; static VkShaderModule g_vsm;
static struct { vkn_img *im; VkDescriptorSet set; } g_set[4]; static int g_nset;
static int base_ready(void) {   // our set layout, its pool, the vertex module (under g_mu)
    if (g_dsl && g_vsm) return 1;
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    if (!g_dsl) {
        const VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
        const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = b};
        if (vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g_dsl)) { g_dsl = VK_NULL_HANDLE; return 0; }
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4}};
        const VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4, .poolSizeCount = 2, .pPoolSizes = ps};
        if (vkCreateDescriptorPool(d->dev, &pi, NULL, &g_dpool)) { g_dpool = VK_NULL_HANDLE; return 0; }
    }
    if (!g_vsm) { const uint32_t *w; const size_t n = etr_vkn_vbr_vs(&w); g_vsm = vkn_module_create(w, n); }
    return g_dsl && g_vsm;
}
static VkDescriptorSet set_of(vkn_img *im) {   // our set over the id image (made once a size)
    for (int k = 0; k < g_nset; k++) if (g_set[k].im == im) return g_set[k].set;
    pthread_mutex_lock(&g_mu);
    VkDescriptorSet s = VK_NULL_HANDLE; const vkn_dev *d = vkn_device();
    for (int k = 0; k < g_nset; k++) if (g_set[k].im == im) s = g_set[k].set;
    if (!s && d && g_nset < 4 && base_ready() && bufs_ready() && !vkn_rp_use(im)) {
        const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dpool, .descriptorSetCount = 1, .pSetLayouts = &g_dsl};
        const VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R32_UINT,
                                          .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkImageView view = VK_NULL_HANDLE;
        if (!vkAllocateDescriptorSets(d->dev, &ai, &s) && !vkCreateImageView(d->dev, &vi, NULL, &view)) {
            const VkDescriptorBufferInfo bi = {g_mapb, 0, VK_WHOLE_SIZE};
            const VkDescriptorImageInfo ii = {VK_NULL_HANDLE, view, vkn_rp_rest(im)};
            const VkWriteDescriptorSet w[2] = {{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi},
                                               {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &ii}};
            vkUpdateDescriptorSets(d->dev, 2, w, 0, NULL);
            g_set[g_nset].im = im; g_set[g_nset].set = s; g_nset++;
        } else s = VK_NULL_HANDLE;
    }
    pthread_mutex_unlock(&g_mu);
    return s;
}
void *etr_vkn_vbr_program(const etr_vbr_prog_in *in) {
    if (!g_mode || !in || !in->mp || !in->fw || !in->vw) return NULL;
    int want = g_allkeys; for (int k = 0; k < g_nkeys; k++) if (g_keys[k] == in->fs_key) want = 1;
    if (!want) return NULL;
    const etr_vkn_mprog *mp = in->mp;
    if (!mp->ok || !mp->pull || !mp->bda || mp->nvec > ETR_VBR_RECV) { note(ETR_VBR_N_PROG_NO, 1); LOG("[vkn] visbuf V1 [5.20]: program %016llx: not pulled / not by address - no resolve", (unsigned long long)in->fs_key); return NULL; }
    etr_vbr_plan pl; memset(&pl, 0, sizeof pl);
    pl.nvec = mp->nvec; pl.set = in->si + 1; pl.reverse = g_reverse;
    for (uint32_t v = 0; v < ETR_VBR_RECV; v++) {
        pl.vs_loc[v] = v < mp->nvec ? mp->loc[v] : 0xff;
        pl.fs_loc[v] = in->pf && v >= in->pf->in_first && v < in->pf->in_first + in->pf->in_n ? (uint8_t)in->pf->in_loc[v - in->pf->in_first] : 0xff;
    }
    uint32_t *o = NULL; size_t on = 0; etr_vbr_res r;
    const int rc = etr_vkn_vbr_fuse(in->vw, in->vn, in->fw, in->fn, &pl, &o, &on, &r);
    if (rc) { note(ETR_VBR_N_PROG_NO, 1); LOG(RED "[vkn] visbuf V1 [5.20]: program %016llx refused: %s (opcode %u) - its draws keep the old path", (unsigned long long)in->fs_key, etr_vkn_vbr_why(rc), r.why_op); return NULL; }
    vbr_prog *p = calloc(1, sizeof *p);
    const vkn_dev *d = vkn_device();
    pthread_mutex_lock(&g_mu); const int br = base_ready(); pthread_mutex_unlock(&g_mu);
    if (p && d && br) {
        p->g = in->g; p->key = in->fs_key; p->si = in->si; p->heaps = in->heaps; p->nvec = mp->nvec; p->cond_word = mp->cond_word; p->outs = etr_vkn_fsout_mask(in->fw, in->fn);
        pthread_mutex_init(&p->mu, NULL);
        p->fs = vkn_module_create(o, on);
        VkDescriptorSetLayout sets[4]; uint32_t ns = 0;
        if (in->heaps) { sets[ns++] = in->hl[0]; sets[ns++] = in->hl[1]; }
        sets[ns++] = in->dsl; sets[ns++] = g_dsl;
        static const VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, ETR_VBR_PC_BYTES};
        const VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = ns, .pSetLayouts = sets, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (!p->fs || vkCreatePipelineLayout(d->dev, &li, NULL, &p->pl)) { if (p->fs) vkn_module_destroy(p->fs); free(p); p = NULL; }
    } else { free(p); p = NULL; }
    free(o);
    if (!p) { note(ETR_VBR_N_PROG_NO, 1); return NULL; }
    note(ETR_VBR_N_PROG_OK, 1);
    LOG("[vkn] visbuf V1 [5.20]: program %016llx fused: %u varyings, %u samples made explicit, %u derivatives, %u values / %u variables differentiated, %u dependent reads, %u words; outputs 0x%x",
        (unsigned long long)in->fs_key, r.varyings, r.samples, r.derivs, r.ad_values, r.ad_vars, r.tex_zero, r.words, p->outs);
    return p;
}
// the worker: pipelines in the order asked
static pthread_mutex_t g_qmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_qcv = PTHREAD_COND_INITIALIZER;
static struct { vbr_prog *p; int k; } g_q[64]; static int g_qh, g_qt, g_qth;
static void build(vbr_prog *p, int k) {
    const vkn_dev *d = vkn_device(); VkPipeline pipe = VK_NULL_HANDLE;
    vkn_pso_src src; memset(&src, 0, sizeof src);
    if (d && etr_vkn_draw_merged_src2 && !etr_vkn_draw_merged_src2(p->g, ETR_MRG_VARIANT_PULL, p->ps[k].vtx, &src)) {
        VkSpecializationMapEntry me[VKN_PSO_SPEC_MAX]; const uint32_t sn = src.spec_n <= VKN_PSO_SPEC_MAX ? src.spec_n : VKN_PSO_SPEC_MAX;
        for (uint32_t i = 0; i < sn; i++) { me[i].constantID = src.spec_id + i; me[i].offset = 4 * i; me[i].size = 4; }
        const VkSpecializationInfo si = {sn, me, 4ull * sn, src.spec};
        const VkPipelineShaderStageCreateInfo st[2] = {{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_vsm, .pName = "main"},
                                                       {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = p->fs, .pName = "main", .pSpecializationInfo = sn ? &si : NULL}};
        const VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        const VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        const VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                           .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f};
        const VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = p->ps[k].smp ? p->ps[k].smp : VK_SAMPLE_COUNT_1_BIT};
        const VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_FALSE,
                                                          .depthCompareOp = g_reverse ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL};
        VkPipelineColorBlendAttachmentState ba[8]; memset(ba, 0, sizeof ba);
        for (uint32_t i = 0; i < p->ps[k].nc && i < 8; i++) ba[i].colorWriteMask = (p->outs >> i & 1) ? 0xf : 0;
        const VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = p->ps[k].nc, .pAttachments = ba};
        const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dn = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy};
        const VkGraphicsPipelineCreateInfo gi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                                 .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dn,
                                                 .layout = p->pl, .renderPass = p->ps[k].rp, .subpass = 0};
        const uint64_t t0 = vkn_now_ns();
        if (vkCreateGraphicsPipelines(d->dev, VK_NULL_HANDLE, 1, &gi, NULL, &pipe) != VK_SUCCESS) pipe = VK_NULL_HANDLE;
        LOG("[vkn] visbuf V1 [5.20]: resolve pipeline of %016llx (vertex layout %u, %u targets) %s in %.1f ms", (unsigned long long)p->key, p->ps[k].vtx, p->ps[k].nc,
            pipe ? "built" : "FAILED", (double)(vkn_now_ns() - t0) / 1e6);
    }
    p->ps[k].pipe = pipe;
    note(pipe ? ETR_VBR_N_PIPE_OK : ETR_VBR_N_PIPE_NO, 1);
    atomic_store_explicit(&p->ps[k].st, pipe ? 2 : -1, memory_order_release);
}
static void *worker(void *a) {
    (void)a;
    for (;;) {
        pthread_mutex_lock(&g_qmu);
        while (g_qh == g_qt) pthread_cond_wait(&g_qcv, &g_qmu);
        vbr_prog *p = g_q[g_qh % 64].p; const int k = g_q[g_qh % 64].k; g_qh++;
        pthread_mutex_unlock(&g_qmu);
        build(p, k);
    }
    return NULL;
}
// the pipeline slot of (vertex layout, render pass); its state (2 = ready); a free slot is claimed and queued
static int pipe_slot(vbr_prog *p, uint32_t vtx, const vkn_rp_info *pi, int *ks) {
    for (int k = 0; k < NPS; k++) { const int st = atomic_load_explicit(&p->ps[k].st, memory_order_acquire); if (st && p->ps[k].vtx == vtx && p->ps[k].rp == pi->rp) { *ks = k; return st; } }
    pthread_mutex_lock(&p->mu);
    int k = -1, st = 0;
    for (int j = 0; j < NPS; j++) { const int s = atomic_load(&p->ps[j].st); if (s && p->ps[j].vtx == vtx && p->ps[j].rp == pi->rp) { k = j; st = s; break; } if (!s && k < 0) k = j; }
    if (k >= 0 && !st) {
        p->ps[k].vtx = vtx; p->ps[k].rp = pi->rp; p->ps[k].nc = pi->ncolor; p->ps[k].smp = pi->samples;
        pthread_mutex_lock(&g_qmu);
        if (g_qt - g_qh < 64) {
            g_q[g_qt % 64].p = p; g_q[g_qt % 64].k = k; g_qt++; st = 1; atomic_store(&p->ps[k].st, 1);
            if (!g_qth) { pthread_t th; if (!pthread_create(&th, NULL, worker, NULL)) { pthread_detach(th); g_qth = 1; } }
            pthread_cond_signal(&g_qcv);
        }
        pthread_mutex_unlock(&g_qmu);
    }
    pthread_mutex_unlock(&p->mu);
    *ks = k;
    return st;
}

// ---------------------------------------------------------------- the frame: table, buckets, covered draws
typedef struct { vbr_prog *p; int ps; VkDescriptorSet wset, hs[2]; uint32_t ndyn, dyn[ETR_SORT_NDYN]; float vp[4]; } vbr_bucket;
static struct {
    _Atomic int on; int w; uint32_t K, t; uint32_t *cpu; uint64_t dev; _Atomic uint32_t nent; uint32_t gen;
    int nb; vbr_bucket b[MAXB]; pthread_mutex_t mu;
} g_sp = {.mu = PTHREAD_MUTEX_INITIALIZER};
static _Atomic uint32_t g_claim[ETR_VBR_SLOTN];
static uint32_t g_tabn;
void etr_vkn_vbr_split_begin(int w, uint32_t K) {
    atomic_store(&g_sp.on, 0);
    if (!g_mode || w != 1 || K >= ETR_PR_KMAX || !bufs_ready()) { if (g_mode && w == 1) note(ETR_VBR_N_NOSPLIT, 1); return; }
    g_sp.w = w; g_sp.K = K; g_sp.t = g_tabn++ % NTAB; g_sp.cpu = g_tab[g_sp.t]; g_sp.dev = g_tabd[g_sp.t];
    memset(g_sp.cpu, 0, 4ull * (ETR_VBR_HDR + ETR_VBR_SLOTN));
    g_sp.cpu[0] = (uint32_t)g_mapd; g_sp.cpu[1] = (uint32_t)(g_mapd >> 32);
    atomic_store(&g_sp.nent, 0); g_sp.nb = 0; g_sp.gen++; if (!g_sp.gen) g_sp.gen = 1;
    atomic_store_explicit(&g_sp.on, 1, memory_order_release);
    note(ETR_VBR_N_SPLITS, 1);
}
static int same_bucket(const vbr_bucket *b, const vbr_bucket *k) {
    return b->p == k->p && b->ps == k->ps && b->wset == k->wset && b->hs[0] == k->hs[0] && b->hs[1] == k->hs[1] && b->ndyn == k->ndyn &&
           !memcmp(b->dyn, k->dyn, 4ull * k->ndyn) && !memcmp(b->vp, k->vp, sizeof k->vp);
}
static __thread int t_lastb = -1; static __thread uint32_t t_lastgen;
int etr_vkn_vbr_take(int ctx, void *vp_, const etr_vkn_pkt *q, const etr_vkn_mx *x, uint32_t vtx, const vkn_rp_info *pi, uint64_t ib, uint32_t isz,
                     uint32_t count, uint32_t cw) {
    vbr_prog *p = vp_;
    if (!g_mode || !p || !q || !x || !pi) return 0;
    note(ETR_VBR_N_SEEN, 1);
    if (!atomic_load_explicit(&g_sp.on, memory_order_acquire) || ctx < ETR_CTX_CHUNK0 + g_sp.w * ETR_PR_KMAX || ctx >= ETR_CTX_CHUNK0 + (g_sp.w + 1) * ETR_PR_KMAX) { note(ETR_VBR_N_NOSPLIT, 1); return 0; }
    if (!cw || (cw & 0x80000000u)) { note(ETR_VBR_N_COND, 1); return 0; }
    if (count < g_minidx || count < 3 || count / 3 > (1u << ETR_VBR_TRI_BITS) || (isz != 2 && isz != 4)) { note(ETR_VBR_N_SMALL, 1); return 0; }
    const etr_vkn_mprog *mp = x->mp;
    if (!mp || !mp->bda || !mp->pull || x->vbad || !x->vn || mp->nvec != p->nvec || q->ndyn > ETR_SORT_NDYN) { note(ETR_VBR_N_NOPROG, 1); return 0; }
    int ks; if (pipe_slot(p, vtx, pi, &ks) != 2) { note(ETR_VBR_N_NOPIPE, 1); return 0; }
    // the viewport as the draw path applies it (the old path's flip)
    float v[4]; int32_t sc[4]; const int ever = etr_vkn_state_dyn_get(ctx, v, sc);
    if (!(ever & 1) || !(v[2] > 0) || v[3] == 0) { v[0] = 0; v[1] = 0; v[2] = (float)pi->w; v[3] = (float)pi->h; }
    const VkViewport vv = vkn_rp_viewport(v[0], v[1], v[2], v[3], 0.0f, 1.0f);
    // the index buffer's device address
    VkBuffer b = VK_NULL_HANDLE; uint64_t off = 0, len = 0;
    if (!ib || !etr_vkn_pool_piece || etr_vkn_pool_piece((const void *)(uintptr_t)ib, (uint64_t)count * isz, &b, &off, &len) < 0 || len < (uint64_t)count * isz) { note(ETR_VBR_N_IB, 1); return 0; }
    const uint64_t ia = bda_of(b); if (!ia) { note(ETR_VBR_N_IB, 1); return 0; }
    const uint64_t ad = ia + off; if (ad % isz) { note(ETR_VBR_N_IB, 1); return 0; }
    // the bucket (the window set at the anchor's offsets: a block by address at 0)
    vbr_bucket k; memset(&k, 0, sizeof k);
    k.p = p; k.ps = ks; k.wset = x->wset; k.hs[0] = q->hs[0]; k.hs[1] = q->hs[1]; k.ndyn = q->ndyn;
    for (uint32_t i = 0; i < q->ndyn; i++) k.dyn[i] = mp->dword[i] >= 0 ? 0u : q->dyn[i];
    k.vp[0] = vv.x; k.vp[1] = vv.y; k.vp[2] = vv.width; k.vp[3] = vv.height;
    int bi = -1;
    if (t_lastgen == g_sp.gen && t_lastb >= 0 && t_lastb < g_sp.nb && same_bucket(&g_sp.b[t_lastb], &k)) bi = t_lastb;
    else {
        pthread_mutex_lock(&g_sp.mu);
        for (int j = 0; j < g_sp.nb; j++) if (same_bucket(&g_sp.b[j], &k)) { bi = j; break; }
        if (bi < 0 && g_sp.nb < g_maxb) { g_sp.b[g_sp.nb] = k; bi = g_sp.nb++; }
        pthread_mutex_unlock(&g_sp.mu);
        if (bi < 0) { note(ETR_VBR_N_BUCKET, 1); return 0; }
        t_lastb = bi; t_lastgen = g_sp.gen;
    }
    // the slot: one draw a slot
    const uint32_t slot = (cw & 0x7fffffffu) - 1u;
    if (slot >= ETR_VBR_SLOTN) { note(ETR_VBR_N_SLOT, 1); return 0; }
    uint32_t old = atomic_load_explicit(&g_claim[slot], RLX);
    if (old == g_sp.gen || !atomic_compare_exchange_strong_explicit(&g_claim[slot], &old, g_sp.gen, RLX, RLX)) { note(ETR_VBR_N_SLOT, 1); return 0; }
    const uint32_t m = atomic_fetch_add_explicit(&g_sp.nent, 1, RLX);
    if (m >= ENTMAX) { note(ETR_VBR_N_FULL, 1); return 0; }
    uint32_t *e = g_sp.cpu + ETR_VBR_HDR + ETR_VBR_SLOTN + (size_t)m * ETR_VBR_ENT_W, rec[4 * ETR_MRG_VECS], cmd[5];
    etr_vkn_merge_record(q, q, x, 0, 0, rec, cmd);
    if (mp->cond_word >= 0) rec[mp->cond_word] = 0;
    const uint64_t base = ad & ~3ull;
    const uint32_t hd[8] = {(uint32_t)bi, count, (uint32_t)((ad - base) / isz), isz == 4, (uint32_t)base, (uint32_t)(base >> 32), 0, 0};
    memcpy(e, hd, sizeof hd); memcpy(e + ETR_VBR_ENT_REC, rec, 16ull * p->nvec);
    g_sp.cpu[ETR_VBR_HDR + slot] = (uint32_t)bi << 16 | (m + 1);
    note(ETR_VBR_N_TAKEN, 1);
    return 1;
}
int etr_vkn_vbr_split_end(int w, etr_vkn_rec *par, uint32_t K) {
    if (!atomic_load(&g_sp.on) || w != g_sp.w) return -1;
    atomic_store(&g_sp.on, 0);
    const uint32_t ne = atomic_load(&g_sp.nent) < ENTMAX ? atomic_load(&g_sp.nent) : ENTMAX;
    if (!ne || K != g_sp.K) return -1;
    const int idx = ETR_CTX_CHUNK0 + w * ETR_PR_KMAX + (int)K;
#define LOSE(why) do { note(ETR_VBR_N_LOST, ne); static _Atomic int told; if (atomic_fetch_add(&told, 1) < 8) LOG(RED "[vkn] visbuf V1 [5.20]: the resolve of %u covered draws could not be recorded (%s): those surfaces are missing this frame", ne, why); } while (0)
    etr_vkn_rec *r = etr_vkn_rec_chunk_begin ? etr_vkn_rec_chunk_begin(par, idx) : NULL;
    if (!r) { LOSE("no recorder"); return -1; }
    const VkCommandBuffer cb = etr_vkn_rec_cb(r);
    if (etr_vkn_rec_inside_pass_rect(r, NULL)) { LOSE("no pass"); etr_vkn_rec_chunk_end(r, par); return -1; }
    const vkn_rp_info *pi = etr_vkn_rec_pass(r);
    vkn_img *im = pi && etr_vkn_visbuf_img ? etr_vkn_visbuf_img(pi->w, pi->h) : NULL;
    const VkDescriptorSet os = im ? set_of(im) : VK_NULL_HANDLE;
    if (!os) { LOSE("no id image of the target's size"); etr_vkn_rec_chunk_end(r, par); return -1; }
    const VkViewport fv = {0, 0, (float)pi->w, (float)pi->h, 0.0f, 1.0f}; const VkRect2D fs = {{0, 0}, {pi->w, pi->h}};
    vkCmdSetViewport(cb, 0, 1, &fv); vkCmdSetScissor(cb, 0, 1, &fs);
    for (int j = 0; j < g_sp.nb; j++) {
        const vbr_bucket *b = &g_sp.b[j]; const vbr_prog *p = b->p;
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->ps[b->ps].pipe);
        if (p->heaps) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, 0, 2, b->hs, 0, NULL);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, p->si, 1, &b->wset, b->ndyn, b->dyn);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pl, p->si + 1, 1, &os, 0, NULL);
        uint32_t pc[8] = {(uint32_t)g_sp.dev, (uint32_t)(g_sp.dev >> 32), (uint32_t)j, 0};
        memcpy(pc + 4, b->vp, 16);
        vkCmdPushConstants(cb, p->pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, ETR_VBR_PC_BYTES, pc);
        vkCmdDraw(cb, 3, 1, 0, 0);
    }
    etr_vkn_rec_chunk_end(r, par);
    note(ETR_VBR_N_RESOLVES, (uint64_t)g_sp.nb);
    return idx;
#undef LOSE
}

// ---------------------------------------------------------------- census
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
void etr_vkn_vbr_census(void) {
    if (!g_mode) return;
    static uint64_t last[ETR_VBR_N_N], pf; uint64_t d[ETR_VBR_N_N];
    for (int k = 0; k < ETR_VBR_N_N; k++) { const uint64_t v = atomic_load_explicit(&g_n[k], RLX); d[k] = v - last[k]; last[k] = v; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    const double fr = df ? (double)df : 1.0;
    LOG("%s[vkn] visbuf V1 [5.20]/10s (DM_VK_NATIVE_VISBUF=%d): OPAQUE chunk draws offered %.1f a frame, COVERED %.1f (%s), old path: not in a split %.1f, condition %.1f, small %.1f, "
        "program %.1f, pipeline not ready %.1f, index buffer %.1f, slot taken %.1f, buckets full %.1f, table full %.1f; splits %.2f a frame, resolve draws %.2f a frame, LOST %llu; "
        "stamp map: brackets of one draw %.1f a frame, others %.1f; programs fused %llu (refused %llu), pipelines built %llu (failed %llu)",
        d[ETR_VBR_N_LOST] || d[ETR_VBR_N_PIPE_NO] ? RED : "", g_mode, (double)d[ETR_VBR_N_SEEN] / fr, (double)d[ETR_VBR_N_TAKEN] / fr, g_mode == 1 ? "not recorded" : "recorded too: verify",
        (double)d[ETR_VBR_N_NOSPLIT] / fr, (double)d[ETR_VBR_N_COND] / fr, (double)d[ETR_VBR_N_SMALL] / fr, (double)d[ETR_VBR_N_NOPROG] / fr, (double)d[ETR_VBR_N_NOPIPE] / fr,
        (double)d[ETR_VBR_N_IB] / fr, (double)d[ETR_VBR_N_SLOT] / fr, (double)d[ETR_VBR_N_BUCKET] / fr, (double)d[ETR_VBR_N_FULL] / fr, (double)d[ETR_VBR_N_SPLITS] / fr,
        (double)d[ETR_VBR_N_RESOLVES] / fr, (unsigned long long)d[ETR_VBR_N_LOST], (double)d[ETR_VBR_N_MAP1] / fr, (double)d[ETR_VBR_N_MAPN] / fr,
        (unsigned long long)last[ETR_VBR_N_PROG_OK], (unsigned long long)last[ETR_VBR_N_PROG_NO], (unsigned long long)last[ETR_VBR_N_PIPE_OK], (unsigned long long)last[ETR_VBR_N_PIPE_NO]);
}
#endif
