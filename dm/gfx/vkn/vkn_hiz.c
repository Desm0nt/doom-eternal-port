// [ETERNAL route B 5.4г 1.12] vkn_hiz (vkn_hiz.h): the depth pyramid and the box test of the two-phase pre-pass. No game addresses, no NVN.
// The rules are in the header; the shader is vkn_hiz.comp (vkn_hiz_comp.inc).
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_hiz.h"
#include "vkn.h"
#include "vkn_mt.h"
#include "vkn_vis.h"
#include "vkn_drvw.h"
#include "vkn_mprof.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX __ATOMIC_RELAXED
#include "vkn_hiz_comp.inc"
#pragma weak vkn_mprof_on
#pragma weak vkn_mprof_dispatch_
// [Р14 2.12] the boundary's dispatches as one compute group of the profiler ("gpu by pass": cs=48495a0000000001 - the pyramid, the test
// and the drains around them; the host tests link no profiler)
static inline void prof_disp(const vkn_hiz_view *v, VkCommandBuffer cb) {
    if (v->pctx >= 0 && &vkn_mprof_on && vkn_mprof_on && vkn_mprof_dispatch_) vkn_mprof_dispatch_((uint32_t)v->pctx, cb, 0x48495a0000000001ull);
}
_Static_assert(VKN_VIS_RING == 32768, "vkn_hiz.comp's RING_MASK");

typedef struct { VkBuffer b; VkDeviceMemory m; void *cpu; uint64_t size; } hbuf;
typedef struct {   // the push constants of vkn_hiz.comp (128 bytes)
    float m[16], vp[4], dr[2];
    uint32_t step, flags, run0, cap, dw, dh, t0w, t0h, t1w, t1h;
} hpc;
_Static_assert(sizeof(hpc) == 128, "push constants");
static struct {
    pthread_mutex_t mu; int mode, ext, tried, ok;
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; VkShaderModule mod; VkSampler smp;
    hbuf pyr, st; PFN_vkCmdDrawIndexedIndirectCountKHR dic;
} g = {.mu = PTHREAD_MUTEX_INITIALIZER};
static vkn_hiz_stats g_s;
static vkn_hiz_view g_lastv;   // [Р14] host tests: the last boundary's view
#define SA(f, v) __atomic_add_fetch(&g_s.f, (v), RLX)

// [5.4д 2.12] no cache of what a set names: fast63 lost the phase-2 draws (GPU tested 6.7 a frame of 3189, HIDDEN 0, the pre-pass 4.8 ->
// 1.7 ms) because set_of skipped the buffer bindings when the slot's region handle was "the same" - a region grown at rec_begin is a NEW
// buffer, and Turnip hands out the freed VkBuffer's address again for it (the handle is a pointer to the driver's object): the set kept the
// OLD buffer's GPU address, the test read its freed memory (no runs) and wrote the counts there - every run of the new region drew
// vkCmdDrawIndexedIndirectCount with its count word 0 (never written). Every boundary now writes all five bindings (two a frame: nothing).
typedef struct {
    hbuf reg; uint32_t cap, want, used, nruns, nb, cur, run0[VKN_HIZ_NB], cmd0[VKN_HIZ_NB], cmd1[VKN_HIZ_NB]; uint8_t ver[VKN_HIZ_NB], cmp[VKN_HIZ_NB];
    VkDescriptorSet set[VKN_HIZ_NB];
} hslot;
struct vkn_hiz_rec { uint32_t ctx, slot; VkCommandBuffer cb; VkDescriptorPool dp; hslot s[VKN_MT_RING]; uint32_t nrec[VKN_MT_RING]; };
enum { CUR_NONE = 0xffffffffu, VER_NONE = 0xffffffffu };   // VER_NONE: a command's verdict word until the test writes it (the audit's "lost")
static uint32_t g_audit = 8;
void vkn_hiz_audit_set(uint32_t every) { g_audit = every; }

// [Р14 2.12] the matrix into the buffer's convention (vkn_hiz.h)
int vkn_hiz_view_fit(vkn_hiz_view *v, double *a, double *b) {
    if (a) *a = 0;
    if (b) *b = 0;
    if (!v) return VKN_HIZ_FIT_NO;
    const float *z = v->m + 8, *w = v->m + 12;
    for (int k = 0; k < 16; k++) if (!isfinite(v->m[k])) return VKN_HIZ_FIT_NO;
    const double q = (double)w[0] * w[0] + (double)w[1] * w[1] + (double)w[2] * w[2];
    if (!(q > 1.0e-12)) return VKN_HIZ_FIT_NO;   // (no w row: not a perspective view)
    const double A = ((double)z[0] * w[0] + (double)z[1] * w[1] + (double)z[2] * w[2]) / q;
    double r = 0; for (int k = 0; k < 3; k++) { const double e = (double)z[k] - A * w[k]; r += e * e; }
    if (r > 1.0e-8 * q) return VKN_HIZ_FIT_NO;   // (z not A x w: not a function of the depth alone)
    const double B = (double)z[3] - A * w[3];
    if (a) *a = A;
    if (b) *b = B;
    if (!(fabs(B) > 1.0e-12)) return VKN_HIZ_FIT_NO;
    const int mat_rev = B > 0, buf_rev = !v->flip;   // (d = A + B / w falls with the depth when B > 0; the MAX class: near large)
    if (mat_rev == buf_rev) return VKN_HIZ_FIT_SAME;
    if (!buf_rev) return VKN_HIZ_FIT_NO;   // (a reverse matrix, a LESS buffer: not met)
    const double rel = 2.0e-3 + 4.8e-7 * (fabs((double)z[3]) + fabs(A * w[3])) / fabs(B);
    v->m[8] = 0.0f; v->m[9] = 0.0f; v->m[10] = 0.0f; v->m[11] = (float)(-B * (1.0 + rel));
    return VKN_HIZ_FIT_REV;
}
void vkn_hiz_config(int mode, int cnt_ext) { g.mode = mode < 0 || mode > 2 ? 0 : mode; g.ext = cnt_ext != 0; }
int vkn_hiz_mode(void) { return g.mode; }
void vkn_hiz_stats_get(vkn_hiz_stats *s) {
    memcpy(s, &g_s, sizeof *s);
    if (g.ok && g.st.cpu) memcpy(s->gpu, g.st.cpu, sizeof s->gpu); else memset(s->gpu, 0, sizeof s->gpu);
}

// ---------------------------------------------------------------- objects
static int mkbuf(hbuf *o, uint64_t size, VkBufferUsageFlags usage, VkMemoryPropertyFlags prefer) {
    const vkn_dev *d = vkn_device(); if (!d) return -1;
    memset(o, 0, sizeof *o);
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(d->dev, &bi, NULL, &o->b)) return -1;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(d->dev, o->b, &r);
    const int t = vkn_mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, prefer);
    const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = (uint32_t)t};
    if (t < 0 || vkAllocateMemory(d->dev, &ai, NULL, &o->m) || vkBindBufferMemory(d->dev, o->b, o->m, 0) || vkMapMemory(d->dev, o->m, 0, VK_WHOLE_SIZE, 0, &o->cpu) || !o->cpu) {
        if (o->m) vkFreeMemory(d->dev, o->m, NULL);
        vkDestroyBuffer(d->dev, o->b, NULL); memset(o, 0, sizeof *o); return -1;
    }
    memset(o->cpu, 0, (size_t)size); o->size = size;
    return 0;
}
static void freebuf(hbuf *o) {
    const vkn_dev *d = vkn_device();
    if (d && o->b) { vkDestroyBuffer(d->dev, o->b, NULL); if (o->m) vkFreeMemory(d->dev, o->m, NULL); }
    memset(o, 0, sizeof *o);
}
static int ready_locked(void) {
    if (g.tried) return g.ok;
    g.tried = 1;
    const vkn_dev *d = vkn_device(); if (!d || !g.mode) return 0;
    const VkDescriptorSetLayoutBinding b[5] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                               {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                               {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    const VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = b};
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(hpc)};
    const VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                                     .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                     .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
    if (vkCreateDescriptorSetLayout(d->dev, &dci, NULL, &g.dsl) || vkCreateSampler(d->dev, &sci, NULL, &g.smp)) goto fail;
    { const VkPipelineLayoutCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
      if (vkCreatePipelineLayout(d->dev, &pci, NULL, &g.pl)) goto fail; }
    { const VkShaderModuleCreateInfo mci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_hiz_spv, .pCode = k_hiz_spv};
      const int lk = vkn_drvw_lock(); const VkResult r = vkCreateShaderModule(d->dev, &mci, NULL, &g.mod); vkn_drvw_unlock(lk);
      if (r) goto fail; }
    { VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g.pl};
      ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = g.mod, .pName = "main"};
      const int lk = vkn_drvw_lock(); const VkResult r = vkCreateComputePipelines(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g.pipe); vkn_drvw_unlock(lk);
      if (r) goto fail; }
    {   // the pyramid for the largest view: level 0 (8 px) + level 1 (64 px)
        const uint64_t t0 = (uint64_t)((VKN_HIZ_MAX_DIM + VKN_HIZ_T0 - 1) / VKN_HIZ_T0) * ((VKN_HIZ_MAX_DIM + VKN_HIZ_T0 - 1) / VKN_HIZ_T0), t1 = (uint64_t)((VKN_HIZ_MAX_DIM + VKN_HIZ_T1 - 1) / VKN_HIZ_T1) * ((VKN_HIZ_MAX_DIM + VKN_HIZ_T1 - 1) / VKN_HIZ_T1);
        if (mkbuf(&g.pyr, 4 * (t0 + t1), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) goto fail;
    }
    if (mkbuf(&g.st, 4 * VKN_HIZ_ST, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) goto fail;
    if (g.mode == VKN_HIZ_ON && g.ext && d->props.limits.maxDrawIndirectCount >= VKN_HIZ_RUN_MAX)
        g.dic = (PFN_vkCmdDrawIndexedIndirectCountKHR)vkGetDeviceProcAddr(d->dev, "vkCmdDrawIndexedIndirectCountKHR");
    g.ok = 1;
    vkn_logf("hiz [5.4г]: the pyramid / box test made (mode %d; runs drawn %s)", g.mode,
             g.mode == VKN_HIZ_VERIFY ? "whole (verify)" : g.dic ? "through vkCmdDrawIndexedIndirectCountKHR (compacted)" : "whole, hidden commands' instanceCount 0 (no draw_indirect_count)");
    return 1;
fail:
    vkn_logf(RED "hiz [5.4г]: the pyramid / box test could not be made: phase 2 is drawn without the test");
    return 0;
}
int vkn_hiz_ready(void) {
    if (__atomic_load_n(&g.tried, __ATOMIC_ACQUIRE)) return g.ok;
    pthread_mutex_lock(&g.mu); const int r = ready_locked(); __atomic_store_n(&g.tried, 1, __ATOMIC_RELEASE); pthread_mutex_unlock(&g.mu);
    return r;
}
void vkn_hiz_reset_all(void) {
    pthread_mutex_lock(&g.mu);
    g.tried = g.ok = 0; g.dsl = VK_NULL_HANDLE; g.pl = VK_NULL_HANDLE; g.pipe = VK_NULL_HANDLE; g.mod = VK_NULL_HANDLE; g.smp = VK_NULL_HANDLE; g.dic = NULL;
    memset(&g.pyr, 0, sizeof g.pyr); memset(&g.st, 0, sizeof g.st);
    pthread_mutex_unlock(&g.mu);
    memset(&g_s, 0, sizeof g_s);
}

// ---------------------------------------------------------------- recorders
vkn_hiz_rec *vkn_hiz_rec_new(uint32_t ctx) {
    vkn_hiz_rec *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->ctx = ctx;
    for (int s = 0; s < VKN_MT_RING; s++) h->s[s].cur = CUR_NONE;
    return h;
}
static void mem_dep(VkCommandBuffer cb, VkPipelineStageFlags ss, VkPipelineStageFlags ds, VkAccessFlags sa, VkAccessFlags da) {
    const VkMemoryBarrier m = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 1, &m, 0, NULL, 0, NULL);
}
// [5.4д 2.12] the audit of the slot's last recording (its GPU work is done: the ring rule; the host-read dependency at rec_end): every
// command of every run has a verdict (VER_NONE left = the test never reached it: LOST); a compacted run's count = its visible commands and
// its compacted commands = those, in order
static void audit(hslot *s) {
    const uint32_t *w = s->reg.cpu; const uint32_t C = s->cap;
    if (!w || !C || !s->nb || !s->nruns) return;
    uint64_t cmds = 0, vis = 0, hid = 0, lost = 0, cbad = 0, obad = 0;
    for (uint32_t b = 0; b < s->nb; b++) {
        const uint32_t r1 = b + 1 < s->nb ? s->run0[b + 1] : s->nruns;
        for (uint32_t r = s->run0[b]; r < r1 && r < C; r++) {
            const uint32_t rw = w[VKN_HIZ_HDR + r], first = rw & 0xfffffu, n = rw >> 20;
            if (first + n > s->used) { lost += n; cmds += n; continue; }
            uint32_t nv = 0;
            for (uint32_t k = 0; k < n; k++) {
                const uint32_t j = first + k, v = w[VKN_HIZ_HDR + 20ull * C + j];
                if (v == 1) {
                    if (s->cmp[b] && memcmp(w + VKN_HIZ_HDR + 14ull * C + 5ull * (first + nv), w + VKN_HIZ_HDR + 9ull * C + 5ull * j, 20)) obad++;
                    nv++;
                } else if (v == 0) hid++;
                else lost++;
            }
            cmds += n; vis += nv;
            if (s->cmp[b] && w[VKN_HIZ_HDR + 19ull * C + first] != nv) cbad++;
        }
    }
    SA(a_recs, 1); SA(a_cmds, cmds); SA(a_vis, vis); SA(a_hid, hid); SA(a_lost, lost); SA(a_cnt_bad, cbad); SA(a_out_bad, obad);
}
void vkn_hiz_rec_begin(vkn_hiz_rec *h, VkCommandBuffer cb, uint32_t slot) {
    if (!h) return;
    h->cb = cb; h->slot = slot < VKN_MT_RING ? slot : 0;
    hslot *s = &h->s[h->slot];
    if (g_audit && h->nrec[h->slot]++ % g_audit == 0) audit(s);   // (before the region is reused or grown)
    s->used = s->nruns = s->nb = 0; s->cur = CUR_NONE;
    if (s->want > s->cap || (s->cap && !s->reg.b)) {   // (the GPU finished this slot's last recording: its region may go)
        uint32_t c = s->want > s->cap ? s->want : s->cap;
        if (c > VKN_HIZ_MAX_CAP) c = VKN_HIZ_MAX_CAP;
        if (c != s->cap || !s->reg.b) {
            freebuf(&s->reg);
            if (!mkbuf(&s->reg, 4ull * vkn_hiz_words(c), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, 0)) { s->cap = c; SA(grown, 1); }
            else s->cap = 0;
        }
        s->want = 0;
    }
    if (s->reg.cpu) memset(s->reg.cpu, 0, 4ull * VKN_HIZ_HDR);
}
void vkn_hiz_rec_resume(vkn_hiz_rec *h, VkCommandBuffer cb) { if (h) h->cb = cb; }   // (the same recording goes on in cb: nothing reset)
void vkn_hiz_test_last_view(vkn_hiz_view *v) { if (v) *v = g_lastv; }
uint32_t *vkn_hiz_test_region(const vkn_hiz_rec *h, uint32_t slot, uint32_t *cap) {
    if (!h || slot >= VKN_MT_RING || !h->s[slot].reg.cpu) { if (cap) *cap = 0; return NULL; }
    if (cap) *cap = h->s[slot].cap;
    return h->s[slot].reg.cpu;
}
int vkn_hiz_open(const vkn_hiz_rec *h) { return h && h->s[h->slot].cur != CUR_NONE; }
void vkn_hiz_boundary_done(vkn_hiz_rec *h) {
    if (!h) return;
    hslot *s = &h->s[h->slot];
    if (s->cur == CUR_NONE) return;
    const uint32_t b = s->cur;
    uint32_t *w = s->reg.cpu;
    if (w) { w[8 * b] = s->nruns - s->run0[b]; w[8 * b + 1] = 1; w[8 * b + 2] = 1; w[8 * b + 3] = s->run0[b]; w[8 * b + 4] = s->nruns - s->run0[b]; }
    s->cmd1[b] = s->used; s->cur = CUR_NONE;
}
static VkDescriptorSet set_of(vkn_hiz_rec *h, hslot *s, uint32_t b, VkImageView depth, VkImageLayout lay) {
    const vkn_dev *d = vkn_device();
    if (!d) return VK_NULL_HANDLE;
    if (!h->dp) {
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VKN_MT_RING * VKN_HIZ_NB}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 * VKN_MT_RING * VKN_HIZ_NB}};
        const VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = VKN_MT_RING * VKN_HIZ_NB, .poolSizeCount = 2, .pPoolSizes = ps};
        if (vkCreateDescriptorPool(d->dev, &pci, NULL, &h->dp)) { h->dp = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    }
    if (!s->set[b]) {
        const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = h->dp, .descriptorSetCount = 1, .pSetLayouts = &g.dsl};
        if (vkAllocateDescriptorSets(d->dev, &ai, &s->set[b])) { s->set[b] = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    }
    // (the set of this slot and boundary was last read by this slot's previous recording, which the GPU finished.) [5.4д] all five bindings
    // every time: a grown region may carry its freed predecessor's handle (see hslot)
    VkBuffer fl = vkn_vis_flag_buffer(); const VkDeviceSize flr = fl ? VK_WHOLE_SIZE : 4 * VKN_HIZ_ST;
    if (!fl) fl = g.st.b;   // (no flags: the check never runs - a stand-in so the set is complete)
    const VkDescriptorImageInfo ii = {g.smp, depth, lay};
    const VkDescriptorBufferInfo bp = {g.pyr.b, 0, VK_WHOLE_SIZE}, br = {s->reg.b, 0, VK_WHOLE_SIZE}, bs = {g.st.b, 0, VK_WHOLE_SIZE}, bf = {fl, 0, flr};
    VkWriteDescriptorSet wr[5]; uint32_t n = 0;
    wr[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set[b], .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    wr[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set[b], .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bp};
    wr[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set[b], .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &br};
    wr[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set[b], .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bs};
    wr[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set[b], .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bf};
    vkUpdateDescriptorSets(d->dev, n, wr, 0, NULL);
    return s->set[b];
}
static void tiles(uint32_t w, uint32_t hgt, uint32_t *t0w, uint32_t *t0h, uint32_t *t1w, uint32_t *t1h) {
    *t0w = (w + VKN_HIZ_T0 - 1) / VKN_HIZ_T0; *t0h = (hgt + VKN_HIZ_T0 - 1) / VKN_HIZ_T0; *t1w = (*t0w + 7) / 8; *t1h = (*t0h + 7) / 8;
}
int vkn_hiz_boundary(vkn_hiz_rec *h, VkImageView depth, VkImageLayout lay, uint32_t w, uint32_t hgt, const vkn_hiz_view *v) {
    if (!h || !h->cb || !depth || !v || !w || !hgt || w > VKN_HIZ_MAX_DIM || hgt > VKN_HIZ_MAX_DIM || !vkn_hiz_ready()) { SA(refused, 1); return -1; }
    hslot *s = &h->s[h->slot];
    vkn_hiz_boundary_done(h);
    if (!s->reg.cpu && !s->used) {   // (the slot's first boundary: a new buffer, nothing of this recording names an old one)
        if (!mkbuf(&s->reg, 4ull * vkn_hiz_words(VKN_HIZ_MIN_CAP), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, 0)) { s->cap = VKN_HIZ_MIN_CAP; SA(grown, 1); }
        else s->cap = 0;
    }
    if (s->nb >= VKN_HIZ_NB || !s->reg.cpu || s->nruns >= s->cap) { SA(refused, 1); return -1; }
    const uint32_t b = s->nb;
    const VkDescriptorSet set = set_of(h, s, b, depth, lay);
    if (!set) { SA(refused, 1); return -1; }
    s->nb++; s->cur = b; s->run0[b] = s->nruns; s->cmd0[b] = s->cmd1[b] = s->used; s->ver[b] = v->verify != 0 || g.mode == VKN_HIZ_VERIFY;
    s->cmp[b] = !s->ver[b] && g.dic;   // [5.4д] (the audit: this boundary's runs are compacted)
    const VkCommandBuffer cb = h->cb;
    hpc p; memset(&p, 0, sizeof p);
    memcpy(p.m, v->m, sizeof p.m); memcpy(p.vp, v->vp, sizeof p.vp); memcpy(p.dr, v->dr, sizeof p.dr);
    p.flags = (v->flip ? 1u : 0u) | (s->ver[b] ? 2u : 0u) | (s->cmp[b] ? 4u : 0u);
    p.cap = s->cap; p.dw = w; p.dh = hgt; tiles(w, hgt, &p.t0w, &p.t0h, &p.t1w, &p.t1h);
    SA(pyr_tiles, (uint64_t)p.t0w * p.t0h);
    g_lastv = *v;
    prof_disp(v, cb);
    // every earlier write (the depth of phase 1, the flags, the last boundary's commands) -> the pyramid; the last test's reads of the pyramid
    mem_dep(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.pl, 0, 1, &set, 0, NULL);
    p.step = 0; vkCmdPushConstants(cb, g.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p); vkCmdDispatch(cb, p.t0w, p.t0h, 1);
    mem_dep(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    p.step = 1; vkCmdPushConstants(cb, g.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p); vkCmdDispatch(cb, p.t1w, p.t1h, 1);
    mem_dep(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    p.step = 2; p.run0 = s->run0[b]; vkCmdPushConstants(cb, g.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    vkCmdDispatchIndirect(cb, s->reg.b, 4ull * 8 * b);   // (its size: the boundary's runs, written by vkn_hiz_boundary_done before the submit)
    mem_dep(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    SA(boundaries, 1);
    return 0;
}
int vkn_hiz_take(vkn_hiz_rec *h, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) {
    if (!h || !n || n > VKN_HIZ_RUN_MAX) return -1;
    hslot *s = &h->s[h->slot];
    if (s->cur == CUR_NONE || !s->reg.cpu) return -1;
    if (s->used + n > s->cap || s->nruns + 1 > s->cap) {
        SA(noroom, 1);
        uint32_t c = s->cap ? s->cap : VKN_HIZ_MIN_CAP; while (c < s->used + n + VKN_HIZ_RUN_MAX && c < VKN_HIZ_MAX_CAP) c *= 2;
        if (c > s->want) s->want = c;
        return -1;
    }
    const uint32_t f = s->used, C = s->cap;
    uint32_t *w = s->reg.cpu;
    memset(w + VKN_HIZ_HDR + C + (size_t)VKN_HIZ_ENT * f, 0, 4ull * VKN_HIZ_ENT * n);
    memset(w + VKN_HIZ_HDR + 20ull * C + f, 0xff, 4ull * n);   // [5.4д] the verdicts: VER_NONE until the test writes them (the audit)
    *first = f; *buf = s->reg.b; *off = 4ull * (VKN_HIZ_HDR + 9ull * C + 5ull * f); *cmd = w + VKN_HIZ_HDR + 9ull * C + 5ull * f;
    s->used += n;
    return 0;
}
void vkn_hiz_box(vkn_hiz_rec *h, uint32_t rec, const float box[6], uint32_t stamp, uint32_t flags) {
    if (!h) return;
    hslot *s = &h->s[h->slot];
    if (!s->reg.cpu || rec >= s->used) return;
    uint32_t *e = (uint32_t *)s->reg.cpu + VKN_HIZ_HDR + s->cap + (size_t)VKN_HIZ_ENT * rec;
    if (box) memcpy(e, box, 24); else memset(e, 0, 24);
    e[6] = stamp; e[7] = (box ? flags & VKN_HIZ_F_BOX : 0) | (s->cur != CUR_NONE && s->ver[s->cur] ? VKN_HIZ_F_VERIFY : 0);
}
int vkn_hiz_draw_run(vkn_hiz_rec *h, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n) {
    if (!h || !cb || !n) return -1;
    hslot *s = &h->s[h->slot];
    if (s->cur == CUR_NONE || buf != s->reg.b || !s->reg.b) return -1;
    const uint64_t c0 = 4ull * (VKN_HIZ_HDR + 9ull * s->cap);
    if (off < c0 || (off - c0) % 20 || (off - c0) / 20 + n > s->used || s->nruns >= s->cap) return -1;
    const uint32_t first = (uint32_t)((off - c0) / 20), C = s->cap;
    ((uint32_t *)s->reg.cpu)[VKN_HIZ_HDR + s->nruns++] = first | n << 20;
    if (!s->ver[s->cur] && g.dic) g.dic(cb, s->reg.b, 4ull * (VKN_HIZ_HDR + 14ull * C + 5ull * first), s->reg.b, 4ull * (VKN_HIZ_HDR + 19ull * C + first), n, 20);
    else vkCmdDrawIndexedIndirect(cb, s->reg.b, off, n, 20);
    SA(runs, 1); SA(cmds, n);
    return 0;
}
int vkn_hiz_rec_end(vkn_hiz_rec *h) {
    if (!h || !h->cb) return 0;
    hslot *s = &h->s[h->slot];
    vkn_hiz_boundary_done(h);
    int rec = 0;
    if (s->nb && g.ok) {
        const VkCommandBuffer cb = h->cb;
        uint32_t nv = 0; for (uint32_t b = 0; b < s->nb; b++) nv += s->ver[b] && s->cmd1[b] > s->cmd0[b] && s->set[b];
        if (nv && vkn_vis_flag_buffer()) {   // the check: the flags the phase-2 draws wrote -> the compute
            mem_dep(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.pipe);
            for (uint32_t b = 0; b < s->nb; b++) {
                if (!s->ver[b] || s->cmd1[b] <= s->cmd0[b] || !s->set[b]) continue;
                hpc p; memset(&p, 0, sizeof p);
                p.step = 3; p.cap = s->cap; p.run0 = s->cmd0[b]; p.dw = s->cmd1[b] - s->cmd0[b];
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.pl, 0, 1, &s->set[b], 0, NULL);
                vkCmdPushConstants(cb, g.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
                vkCmdDispatch(cb, (p.dw + 63) / 64, 1, 1);
                SA(checks_rec, 1);
            }
            rec = 1;
        }
        // the counters to the host (the census reads them; plan 3.9: a host-domain dependency)
        mem_dep(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT);
    }
    h->cb = VK_NULL_HANDLE;
    return rec;
}

// ---------------------------------------------------------------- the C models (vkn_hiz.comp's arithmetic)
static inline float dval(float d, int flip) { return flip ? 1.0f - d : d; }
uint32_t vkn_hiz_model_pyr(const float *depth, uint32_t w, uint32_t hgt, int flip, float *pyr) {
    uint32_t t0w, t0h, t1w, t1h; tiles(w, hgt, &t0w, &t0h, &t1w, &t1h);
    for (uint32_t ty = 0; ty < t0h; ty++) for (uint32_t tx = 0; tx < t0w; tx++) {
        float m = 2.0f;
        for (uint32_t y = ty * VKN_HIZ_T0; y < (ty + 1) * VKN_HIZ_T0 && y < hgt; y++) for (uint32_t x = tx * VKN_HIZ_T0; x < (tx + 1) * VKN_HIZ_T0 && x < w; x++) {
            const float d = dval(depth[(size_t)y * w + x], flip); if (d < m) m = d;
        }
        pyr[ty * t0w + tx] = m > 1.0f ? 0.0f : m;
    }
    float *p1 = pyr + (size_t)t0w * t0h;
    for (uint32_t ty = 0; ty < t1h; ty++) for (uint32_t tx = 0; tx < t1w; tx++) {
        float m = 2.0f;
        for (uint32_t ay = ty * 8; ay < ty * 8 + 8 && ay < t0h; ay++) for (uint32_t ax = tx * 8; ax < tx * 8 + 8 && ax < t0w; ax++) if (pyr[ay * t0w + ax] < m) m = pyr[ay * t0w + ax];
        p1[ty * t1w + tx] = m > 1.0f ? 0.0f : m;
    }
    return t0w * t0h + t1w * t1h;
}
static inline float dot4(const float *r, const float *p) { return r[0] * p[0] + r[1] * p[1] + r[2] * p[2] + r[3] * p[3]; }
uint32_t vkn_hiz_model_test(const uint32_t *e, const float *pyr, uint32_t w, uint32_t hgt, const vkn_hiz_view *v, int *why) {
    if (why) *why = 1;
    if (!(e[7] & VKN_HIZ_F_BOX)) return 1;
    if (why) *why = 0;
    float b[6]; memcpy(b, e, 24);
    float x0 = 3.0e38f, y0 = 3.0e38f, x1 = -3.0e38f, y1 = -3.0e38f, dn = -3.0e38f;
    for (uint32_t k = 0; k < 8; k++) {
        const float p[4] = {k & 1 ? b[3] : b[0], k & 2 ? b[4] : b[1], k & 4 ? b[5] : b[2], 1.0f};
        const float c[4] = {dot4(v->m, p), dot4(v->m + 4, p), dot4(v->m + 8, p), dot4(v->m + 12, p)};
        if (!(c[3] > 1.0e-6f)) { if (why) *why = 2; return 1; }
        const float nx = c[0] / c[3], ny = c[1] / c[3], nz = c[2] / c[3];
        if (!(nz >= 0.0f && nz <= 1.0f)) { if (why) *why = 2; return 1; }
        const float sx = v->vp[0] + 0.5f * v->vp[2] * (nx + 1.0f), sy = v->vp[1] + 0.5f * v->vp[3] * (ny + 1.0f), z = v->dr[0] + (v->dr[1] - v->dr[0]) * nz;
        x0 = fminf(x0, sx); x1 = fmaxf(x1, sx); y0 = fminf(y0, sy); y1 = fmaxf(y1, sy);
        const float dz = dval(z, v->flip); if (dz > dn) dn = dz;
    }
    const float fw = (float)w, fh = (float)hgt;
    x0 = fminf(fmaxf(floorf(x0) - 1.0f, 0.0f), fw); y0 = fminf(fmaxf(floorf(y0) - 1.0f, 0.0f), fh);
    x1 = fminf(fmaxf(ceilf(x1) + 1.0f, 0.0f), fw); y1 = fminf(fmaxf(ceilf(y1) + 1.0f, 0.0f), fh);
    if (!(x1 > x0 && y1 > y0)) return 1;
    uint32_t t0w, t0h, t1w, t1h; tiles(w, hgt, &t0w, &t0h, &t1w, &t1h);
    const uint32_t ix0 = (uint32_t)x0, iy0 = (uint32_t)y0, ix1 = (uint32_t)x1 - 1, iy1 = (uint32_t)y1 - 1;
    float occ = 2.0f;
    uint32_t a0 = ix0 / VKN_HIZ_T0, b0 = iy0 / VKN_HIZ_T0, a1 = ix1 / VKN_HIZ_T0, b1 = iy1 / VKN_HIZ_T0;
    if ((a1 - a0 + 1) * (b1 - b0 + 1) <= VKN_HIZ_LOOP) {
        for (uint32_t yb = b0; yb <= b1; yb++) for (uint32_t xa = a0; xa <= a1; xa++) occ = fminf(occ, pyr[yb * t0w + xa]);
    } else {
        a0 = ix0 / VKN_HIZ_T1; b0 = iy0 / VKN_HIZ_T1; a1 = ix1 / VKN_HIZ_T1; b1 = iy1 / VKN_HIZ_T1;
        if ((a1 - a0 + 1) * (b1 - b0 + 1) > VKN_HIZ_LOOP) { if (why) *why = 3; return 1; }
        const float *p1 = pyr + (size_t)t0w * t0h;
        for (uint32_t yb = b0; yb <= b1; yb++) for (uint32_t xa = a0; xa <= a1; xa++) occ = fminf(occ, p1[yb * t1w + xa]);
    }
    const float eps = 1.0e-6f + 1.0e-5f * fabsf(dn);
    return dn < occ - eps ? 0u : 1u;
}
void vkn_hiz_model_boundary(uint32_t *wd, uint32_t cap, uint32_t b, const float *pyr, uint32_t w, uint32_t hgt, const vkn_hiz_view *v, int compact) {
    const uint32_t nr = wd[8 * b + 4], r0 = wd[8 * b + 3];
    const int verify = v->verify != 0;
    for (uint32_t r = r0; r < r0 + nr; r++) {
        const uint32_t rw = wd[VKN_HIZ_HDR + r], first = rw & 0xfffffu, n = rw >> 20;
        uint32_t base = 0;
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t j = first + k, vis = vkn_hiz_model_test(wd + VKN_HIZ_HDR + cap + VKN_HIZ_ENT * (size_t)j, pyr, w, hgt, v, NULL);
            wd[VKN_HIZ_HDR + 20 * cap + j] = vis;
            if (verify) continue;
            if (!compact) { if (!vis) wd[VKN_HIZ_HDR + 9 * cap + 5 * j + 1] = 0; continue; }
            if (vis) { memcpy(wd + VKN_HIZ_HDR + 14 * cap + 5 * (first + base), wd + VKN_HIZ_HDR + 9 * cap + 5 * j, 20); base++; }
        }
        if (!verify && compact) wd[VKN_HIZ_HDR + 19 * cap + first] = base;
    }
}
#endif
