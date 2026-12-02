// [ETERNAL route B] vkn_vis (vkn_vis.h): occlusion queries, timestamps, conditional rendering, the pre-pass flag - package 2.6. No game
// addresses, no NVN. The rules are in the header.
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_vis.h"
#include "vkn.h"
#include "vkn_mt.h"
#include "vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL lock, the writers' colour-output facts (route B: hle_etr_vkn_drv.c; weak)
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX __ATOMIC_RELAXED
#include "vkn_vis_ts_comp.inc"
#include "vkn_vis_fold_comp.inc"
#include "vkn_vis_flag_frag.inc"
#include "vkn_vis_flag_chk_frag.inc"   // [3.5 26.11] writer kinds CHECK / ONE
#include "vkn_vis_flag_one_frag.inc"
#include "vkn_vis_flag_pc_frag.inc"     // [5.13 30.11] the writers with the stamp in push constants (DM_VK_NATIVE_VIS_WPC)
#include "vkn_vis_flag_id_frag.inc"     // [5.20 V0 1.12] the writers with the id output (DM_VK_NATIVE_VISBUF=3: kind | VKN_VIS_W_ID)
#include "vkn_vis_cnt_comp.inc"       // [2.2 27.11] the counter apply (and its bufferDeviceAddress twin)
#include "vkn_vis_cnt_bda_comp.inc"
#pragma weak vkGetPhysicalDeviceProperties2   // [3.5 26.11] (Vulkan 1.1; a host test's mock may lack it)

enum { NREG = VKN_MT_CTX_MAX * VKN_MT_RING, WRITER_MODS = 48 };   // [5.20 V0] 48: the id writers too
static vkn_vis_stats g_st;
#define ST(f, v) __atomic_add_fetch(&g_st.f, (v), RLX)
void vkn_vis_stats_get(vkn_vis_stats *s) { memcpy(s, &g_st, sizeof *s); }

// ---------------------------------------------------------------- device, buffers
typedef struct { VkBuffer b; VkDeviceMemory m; void *cpu; uint64_t size; } vbuf;
static struct {
    pthread_mutex_t mu; int inited; vkn_vis_caps caps; uint32_t ts_k;
    PFN_vkCmdBeginConditionalRenderingEXT cbegin; PFN_vkCmdEndConditionalRenderingEXT cend;
    // compute: the timestamp conversion and the fold, one set each over whole buffers (push constants carry the offsets)
    int comp_tried, comp_ok; VkDescriptorPool dp; VkDescriptorSetLayout ts_dsl, fold_dsl, w_dsl; VkPipelineLayout ts_pl, fold_pl;
    VkPipeline ts_pipe, fold_pipe; VkDescriptorSet ts_set, fold_set, w_set; VkShaderModule ts_mod, fold_mod;
    vbuf raw, out, list, cnt, flag, pred, stats, stamp;
    int v_tried, v_ok, compare; _Atomic uint32_t stamp_next;
    struct { uint32_t set; int kind, pc; VkShaderModule m; } wmod[WRITER_MODS]; uint32_t nwmod;
    int wpc;   // [5.13 30.11] the writer's stamp: 0 the ring entry (binding 1, dynamic offset), 1 push constants, 2 push + checked against the ring
    // [2.2 27.11] the counter: mode / bda as configured, the apply pipeline (one set per region), the GPU counters
    int c_mode, c_bda, c_tried, c_ok; VkDescriptorPool c_dp; VkDescriptorSetLayout c_dsl; VkPipelineLayout c_pl; VkPipeline c_pipe; VkShaderModule c_mod;
    vbuf cst; PFN_vkGetBufferDeviceAddress c_gbda;
    int n_req, n_ext, n_mode; PFN_vkCmdDrawIndexedIndirectCountKHR n_dic;   // [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT as asked / in effect
    int c_cached, c_cached_told;   // [5.15е 1.12] DM_VK_NATIVE_VIS_CACHED: the counter's regions in HOST_CACHED memory (the CPU reads them back)
} g = {.mu = PTHREAD_MUTEX_INITIALIZER};
static int comp_ready_locked(void);

uint32_t vkn_vis_ts_k(float period_ns) {
    const double k = (double)period_ns * 0.6144 * 65536.0;
    return k < 1.0 ? 1u : k > 4294967295.0 ? 0xffffffffu : (uint32_t)(k + 0.5);
}
uint64_t vkn_vis_ts_convert(uint64_t raw, uint32_t k, uint32_t valid_bits) {
    if (valid_bits && valid_bits < 64) raw &= (1ull << valid_bits) - 1;
    const uint32_t lo = (uint32_t)raw, hi = (uint32_t)(raw >> 32);
    const uint64_t p0 = (uint64_t)lo * k, p1 = (uint64_t)hi * k;
    const uint32_t p0l = (uint32_t)p0, p0h = (uint32_t)(p0 >> 32), p1l = (uint32_t)p1, p1h = (uint32_t)(p1 >> 32);
    const uint64_t s = (uint64_t)p0h + p1l; const uint32_t w1 = (uint32_t)s, w2 = p1h + (uint32_t)(s >> 32);
    return (uint64_t)((p0l >> 16) | (w1 << 16)) | (uint64_t)((w1 >> 16) | (w2 << 16)) << 32;   // (the shader's 32-bit pieces)
}

int vkn_vis_init(int want_cond) {
    const vkn_dev *d = vkn_device();
    if (!d) return -1;
    pthread_mutex_lock(&g.mu);
    if (!g.inited) {
        vkn_vis_caps c; memset(&c, 0, sizeof c);
        uint32_t n = 0; vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &n, NULL);
        VkQueueFamilyProperties qf[16]; if (n > 16) n = 16;
        vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &n, qf);
        c.ts_bits = d->family < n ? qf[d->family].timestampValidBits : 0;
        c.ts_period = d->props.limits.timestampPeriod;
        if (c.ts_period <= 0.f) c.ts_bits = 0;
        c.precise = d->feat.occlusionQueryPrecise != 0;
        c.frag_stores = d->feat.fragmentStoresAndAtomics != 0;
        c.ssbo_align = (uint32_t)d->props.limits.minStorageBufferOffsetAlignment; if (c.ssbo_align < 16) c.ssbo_align = 16;
        c.ubo_align = (uint32_t)d->props.limits.minUniformBufferOffsetAlignment; if (c.ubo_align < 16) c.ubo_align = 16;
        if (d->props.apiVersion >= VK_MAKE_VERSION(1, 1, 0) && vkGetPhysicalDeviceProperties2) {   // [3.5 26.11] the ONE writer
            VkPhysicalDeviceSubgroupProperties sp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
            VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sp};
            vkGetPhysicalDeviceProperties2(d->phys, &p2);
            c.frag_ballot = (sp.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) && (sp.supportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT) &&
                            (sp.supportedOperations & VK_SUBGROUP_FEATURE_BASIC_BIT) && sp.subgroupSize >= 1;
        }
        if (want_cond) {
            g.cbegin = (PFN_vkCmdBeginConditionalRenderingEXT)vkGetDeviceProcAddr(d->dev, "vkCmdBeginConditionalRenderingEXT");
            g.cend = (PFN_vkCmdEndConditionalRenderingEXT)vkGetDeviceProcAddr(d->dev, "vkCmdEndConditionalRenderingEXT");
            c.cond = g.cbegin && g.cend;
        }
        g.caps = c; g.ts_k = vkn_vis_ts_k(c.ts_period); g.inited = 1;
        if (c.ts_bits) comp_ready_locked();
    }
    pthread_mutex_unlock(&g.mu);
    return 0;
}
const vkn_vis_caps *vkn_vis_caps_get(void) { return g.inited ? &g.caps : NULL; }

static int mkbuf_p(vbuf *o, uint64_t size, VkBufferUsageFlags usage, VkMemoryPropertyFlags prefer) {
    const vkn_dev *d = vkn_device(); if (!d) return -1;
    memset(o, 0, sizeof *o);
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(d->dev, &bi, NULL, &o->b)) return -1;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(d->dev, o->b, &r);
    const int t = vkn_mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, prefer);
    if (prefer & VK_MEMORY_PROPERTY_HOST_CACHED_BIT && t >= 0 && !__atomic_exchange_n(&g.c_cached_told, 1, __ATOMIC_RELAXED))
        vkn_logf("vis: [5.15е] the counter's regions in memory type %d (flags %#x; HOST_CACHED %s)", t, (unsigned)d->mem.memoryTypes[t].propertyFlags,
                 d->mem.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "yes" : "no - the device has no cached coherent type");
    const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = (uint32_t)t};
    if (t < 0 || vkAllocateMemory(d->dev, &ai, NULL, &o->m) || vkBindBufferMemory(d->dev, o->b, o->m, 0) || vkMapMemory(d->dev, o->m, 0, VK_WHOLE_SIZE, 0, &o->cpu) || !o->cpu) {
        if (o->m) vkFreeMemory(d->dev, o->m, NULL);
        vkDestroyBuffer(d->dev, o->b, NULL); memset(o, 0, sizeof *o); return -1;
    }
    memset(o->cpu, 0, (size_t)size); o->size = size;
    return 0;
}
static int mkbuf(vbuf *o, uint64_t size, VkBufferUsageFlags usage) { return mkbuf_p(o, size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT); }
static VkShaderModule mkmod(const uint32_t *w, size_t n) {
    const vkn_dev *d = vkn_device(); VkShaderModule m = VK_NULL_HANDLE;
    const VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n * 4, .pCode = w};
    if (!d) return VK_NULL_HANDLE;
    const int lk = vkn_drvw_lock(); const VkResult r = vkCreateShaderModule(d->dev, &ci, NULL, &m); vkn_drvw_unlock(lk);   // [4.3 27.11]
    if (r) return VK_NULL_HANDLE;
    vkn_drvw_note(m, w, n);   // [4.3 27.11] the flag writers have no colour output: their pipelines get mask 0 under DM_GFX_NOOUT_MASK
    return m;
}
static VkDescriptorSetLayout mkdsl(uint32_t n, const VkDescriptorType *t, VkShaderStageFlags st) {
    const vkn_dev *d = vkn_device(); VkDescriptorSetLayoutBinding b[8]; VkDescriptorSetLayout l = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < n; i++) b[i] = (VkDescriptorSetLayoutBinding){i, t[i], 1, st, NULL};
    const VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n, .pBindings = b};
    return d && !vkCreateDescriptorSetLayout(d->dev, &ci, NULL, &l) ? l : VK_NULL_HANDLE;
}
static VkPipelineLayout mkpl(VkDescriptorSetLayout dsl, uint32_t push) {
    const vkn_dev *d = vkn_device(); VkPipelineLayout l = VK_NULL_HANDLE;
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    const VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    return d && dsl && !vkCreatePipelineLayout(d->dev, &ci, NULL, &l) ? l : VK_NULL_HANDLE;
}
static VkPipeline mkcomp(VkShaderModule m, VkPipelineLayout pl) {
    const vkn_dev *d = vkn_device(); VkPipeline p = VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl};
    ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"};
    if (!d || !m || !pl) return VK_NULL_HANDLE;
    const int lk = vkn_drvw_lock(); const VkResult r = vkCreateComputePipelines(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &p); vkn_drvw_unlock(lk);   // [4.3 27.11]
    return r ? VK_NULL_HANDLE : p;
}
static VkDescriptorSet mkset(VkDescriptorSetLayout l) {
    const vkn_dev *d = vkn_device(); VkDescriptorSet s = VK_NULL_HANDLE;
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g.dp, .descriptorSetCount = 1, .pSetLayouts = &l};
    return d && l && g.dp && !vkAllocateDescriptorSets(d->dev, &ai, &s) ? s : VK_NULL_HANDLE;
}
static void wset(VkDescriptorSet s, uint32_t binding, VkDescriptorType t, const vbuf *b, uint64_t range) {
    const vkn_dev *d = vkn_device(); if (!d || !s) return;
    const VkDescriptorBufferInfo bi = {b->b, 0, range ? range : b->size};
    const VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = binding, .descriptorCount = 1, .descriptorType = t, .pBufferInfo = &bi};
    vkUpdateDescriptorSets(d->dev, 1, &w, 0, NULL);
}
enum { REG_TS = VKN_VIS_TS_MAX, REG_LIST = VKN_VIS_LIST_MAX };
// The compute passes (both schemes need the timestamp conversion; the fold only "в"): made once, under g.mu.
static int comp_ready_locked(void) {
    if (g.comp_tried) return g.comp_ok;
    g.comp_tried = 1;
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    const VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 2}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2}};
    const VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4, .poolSizeCount = 3, .pPoolSizes = ps};
    if (vkCreateDescriptorPool(d->dev, &pci, NULL, &g.dp)) { vkn_logf(RED "vis: descriptor pool refused: timestamps / the fold are off"); return 0; }
    const VkDescriptorType sb2[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    g.ts_dsl = mkdsl(2, sb2, VK_SHADER_STAGE_COMPUTE_BIT); g.ts_pl = mkpl(g.ts_dsl, 20);
    g.ts_mod = mkmod(k_vis_ts_spv, sizeof k_vis_ts_spv / 4); g.ts_pipe = mkcomp(g.ts_mod, g.ts_pl);
    if (!g.ts_pipe || mkbuf(&g.raw, (uint64_t)NREG * REG_TS * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
        mkbuf(&g.out, (uint64_t)NREG * REG_TS * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT) || !(g.ts_set = mkset(g.ts_dsl))) {
        vkn_logf(RED "vis: the timestamp conversion pass could not be made: ReportValue times stay 0"); return 0;
    }
    wset(g.ts_set, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.raw, 0); wset(g.ts_set, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.out, 0);
    g.comp_ok = 1;
    return 1;
}

// ---------------------------------------------------------------- scheme "в" globals
static int v_ready_locked(void) {
    if (g.v_tried) return g.v_ok;
    g.v_tried = 1;
    if (!comp_ready_locked() || (!g.caps.cond && !g.c_mode) || !g.caps.frag_stores) return 0;   // [2.2 27.11] the counter needs no conditional rendering
    const VkDescriptorType t5[5] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    const VkDescriptorType tw[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC};
    g.fold_dsl = mkdsl(5, t5, VK_SHADER_STAGE_COMPUTE_BIT); g.fold_pl = mkpl(g.fold_dsl, 16);
    g.fold_mod = mkmod(k_vis_fold_spv, sizeof k_vis_fold_spv / 4); g.fold_pipe = mkcomp(g.fold_mod, g.fold_pl);
    g.w_dsl = mkdsl(2, tw, VK_SHADER_STAGE_FRAGMENT_BIT);
    const VkBufferUsageFlags sb = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!g.fold_pipe || !g.w_dsl || mkbuf(&g.list, (uint64_t)NREG * REG_LIST * 16, sb) || mkbuf(&g.cnt, (uint64_t)NREG * REG_LIST * 4, sb) ||
        mkbuf(&g.flag, (uint64_t)(VKN_VIS_RING + VKN_VIS_FLAG_EXTRA) * 4, sb) || mkbuf(&g.pred, (uint64_t)VKN_VIS_SLOTS * 4, sb | (g.caps.cond ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0)) ||   /* [2.2] (no such usage without the extension) */
        mkbuf(&g.stats, 64, sb) || mkbuf(&g.stamp, (uint64_t)VKN_VIS_RING * g.caps.ubo_align, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
        !(g.fold_set = mkset(g.fold_dsl)) || !(g.w_set = mkset(g.w_dsl))) {
        vkn_logf(RED "vis: scheme \"в\" objects could not be made: \"в\" is off"); return 0;
    }
    for (uint32_t i = 0; i < VKN_VIS_SLOTS; i++) ((uint32_t *)g.pred.cpu)[i] = 1;   // never folded = visible
    wset(g.fold_set, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.list, 0); wset(g.fold_set, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.flag, 0);
    wset(g.fold_set, 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.pred, 0); wset(g.fold_set, 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.cnt, 0);
    wset(g.fold_set, 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.stats, 0);
    wset(g.w_set, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.flag, 0); wset(g.w_set, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, &g.stamp, 16);
    atomic_store(&g.stamp_next, 1);
    g.v_ok = 1;
    return 1;
}
static int c_ready_locked(void);
int vkn_vis_v_ready(void) {
    pthread_mutex_lock(&g.mu);
    const int r = g.inited ? v_ready_locked() : 0;
    if (r && g.c_mode) c_ready_locked();   // [2.2 27.11] the counter made with "в" (vkn_vis_c_mode says 0 when it could not be)
    pthread_mutex_unlock(&g.mu);
    return r ? 0 : -1;
}
VkBuffer vkn_vis_pred_buffer(void) { return g.v_ok ? g.pred.b : VK_NULL_HANDLE; }
VkBuffer vkn_vis_flag_buffer(void) { return g.v_ok ? g.flag.b : VK_NULL_HANDLE; }   // [5.4г 1.12] (vkn_hiz.c: its check reads the flags)
VkDescriptorSetLayout vkn_vis_v_dsl(void) { return g.v_ok ? g.w_dsl : VK_NULL_HANDLE; }
VkDescriptorSet vkn_vis_v_set(void) { return g.v_ok ? g.w_set : VK_NULL_HANDLE; }
void vkn_vis_v_set_compare(int on) { g.compare = on; }
uint32_t vkn_vis_v_stamp(uint32_t *ubo_dyn) {
    uint32_t s = atomic_fetch_add(&g.stamp_next, 1); if (!s) s = atomic_fetch_add(&g.stamp_next, 1);   // (never 0: flags start at 0)
    const uint32_t i = s & (VKN_VIS_RING - 1);
    if (g.v_ok) __atomic_store_n((uint32_t *)((uint8_t *)g.stamp.cpu + (uint64_t)i * g.caps.ubo_align), s, __ATOMIC_RELEASE);
    if (ubo_dyn) *ubo_dyn = i * g.caps.ubo_align;
    return s;
}
int vkn_vis_v_kind_ok(int kind) { return g.v_ok && kind >= 0 && kind < VKN_VIS_W_KINDS && (kind != VKN_VIS_W_ONE || g.caps.frag_ballot); }
// [5.13 30.11] (before any writer module is made: the modules are cached per mode too)
void vkn_vis_v_pc_config(int mode) { pthread_mutex_lock(&g.mu); g.wpc = mode >= 0 && mode <= 2 ? mode : 0; pthread_mutex_unlock(&g.mu); }
int vkn_vis_v_pc_mode(void) { return g.wpc; }
int vkn_vis_v_pc_check(uint32_t *bad, uint32_t *push, uint32_t *ring) {
    if (!g.v_ok || !g.flag.cpu) return -1;
    const volatile uint32_t *f = (const volatile uint32_t *)g.flag.cpu + VKN_VIS_RING;
    if (bad) *bad = f[0];
    if (push) *push = f[1];
    if (ring) *ring = f[2];
    return 0;
}
VkShaderModule vkn_vis_v_module_kind(uint32_t set_index, int kind) {
    const int id = (kind & VKN_VIS_W_ID) != 0, kd = kind & ~VKN_VIS_W_ID;   // [5.20 V0 1.12] the id writers (gl_PrimitiveID: geometryShader)
    if (!vkn_vis_v_kind_ok(kd)) return VK_NULL_HANDLE;
    if (id) { const vkn_dev *d = vkn_device(); if (!d || !d->feat.geometryShader) return VK_NULL_HANDLE; }
    static const struct { const uint32_t *w; uint32_t n; } k_src[2][3][VKN_VIS_W_KINDS] = {{
        {{k_vis_flag_spv, sizeof k_vis_flag_spv / 4}, {k_vis_flag_chk_spv, sizeof k_vis_flag_chk_spv / 4}, {k_vis_flag_one_spv, sizeof k_vis_flag_one_spv / 4}},
        {{k_vis_flag_pc0_spv, sizeof k_vis_flag_pc0_spv / 4}, {k_vis_flag_pc1_spv, sizeof k_vis_flag_pc1_spv / 4}, {k_vis_flag_pc2_spv, sizeof k_vis_flag_pc2_spv / 4}},
        {{k_vis_flag_pcv0_spv, sizeof k_vis_flag_pcv0_spv / 4}, {k_vis_flag_pcv1_spv, sizeof k_vis_flag_pcv1_spv / 4}, {k_vis_flag_pcv2_spv, sizeof k_vis_flag_pcv2_spv / 4}}}, {
        {{k_vis_flag_id_s0_k0, sizeof k_vis_flag_id_s0_k0 / 4}, {k_vis_flag_id_s0_k1, sizeof k_vis_flag_id_s0_k1 / 4}, {k_vis_flag_id_s0_k2, sizeof k_vis_flag_id_s0_k2 / 4}},
        {{k_vis_flag_id_s1_k0, sizeof k_vis_flag_id_s1_k0 / 4}, {k_vis_flag_id_s1_k1, sizeof k_vis_flag_id_s1_k1 / 4}, {k_vis_flag_id_s1_k2, sizeof k_vis_flag_id_s1_k2 / 4}},
        {{k_vis_flag_id_s2_k0, sizeof k_vis_flag_id_s2_k0 / 4}, {k_vis_flag_id_s2_k1, sizeof k_vis_flag_id_s2_k1 / 4}, {k_vis_flag_id_s2_k2, sizeof k_vis_flag_id_s2_k2 / 4}}}};
    enum { NWMAX = 768 };
    pthread_mutex_lock(&g.mu);
    VkShaderModule m = VK_NULL_HANDLE;
    const int pc = g.wpc;
    for (uint32_t i = 0; i < g.nwmod; i++) if (g.wmod[i].set == set_index && g.wmod[i].kind == kind && g.wmod[i].pc == pc) m = g.wmod[i].m;
    if (!m && g.nwmod < WRITER_MODS && k_src[id][pc][kd].n <= NWMAX) {
        const uint32_t nw = k_src[id][pc][kd].n;
        uint32_t w[NWMAX]; memcpy(w, k_src[id][pc][kd].w, nw * 4);
        for (uint32_t i = 5; i + 3 < nw;) {   // OpDecorate %v DescriptorSet n  ->  n = set_index
            const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc) break;
            if (op == 71 && wc == 4 && w[i + 2] == 34) w[i + 3] = set_index;
            i += wc;
        }
        m = mkmod(w, nw);
        if (m) { g.wmod[g.nwmod].set = set_index; g.wmod[g.nwmod].kind = kind; g.wmod[g.nwmod].pc = pc; g.wmod[g.nwmod].m = m; g.nwmod++; }
    }
    pthread_mutex_unlock(&g.mu);
    return m;
}
VkShaderModule vkn_vis_v_module(uint32_t set_index) { return vkn_vis_v_module_kind(set_index, VKN_VIS_W_STORE); }
int vkn_vis_v_cmp(vkn_vis_cmp *o) {
    if (!g.v_ok || !o) return -1;
    const volatile uint32_t *s = g.stats.cpu;
    o->both_vis = s[0]; o->both_hidden = s[1]; o->flag_only = s[2]; o->violations = s[3]; o->unknown = s[4];
    for (int i = 0; i < 8; i++) o->first_bad[i] = s[5 + i];
    return 0;
}
void vkn_vis_fold_model(const uint32_t *slot, const uint32_t *stamp, const uint32_t *known, const uint32_t *cnt, const uint32_t *measured, uint32_t n,
                        const uint32_t *flag, uint32_t ring_mask, uint32_t *pred, vkn_vis_cmp *st) {
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t s = slot[i] % VKN_VIS_SLOTS, vis = !known[i] ? 1u : flag[stamp[i] & ring_mask] == stamp[i] ? 1u : 0u;
        if (!measured || !(measured[i] & 2u)) pred[s] = vis;   // [3.5b 26.11] (bit 1: superseded by a later entry of the slot)
        if (!st || !cnt || (measured && !(measured[i] & 1u))) continue;
        const int c = cnt[i] != 0;
        if (!known[i]) st->unknown++;
        else if (c && vis) st->both_vis++;
        else if (!c && !vis) st->both_hidden++;
        else if (!c) st->flag_only++;
        else { if (st->violations < 8) st->first_bad[st->violations] = s; st->violations++; }
    }
}

// ---------------------------------------------------------------- the recorder
enum { P_DEAD, P_OCC, P_WORDS, P_TS };
typedef struct { uint8_t kind; int32_t q; VkBuffer buf; uint64_t off; uint32_t lo, hi; } vpend;
enum { TGT_BITS = 14, TGT_N = 1 << TGT_BITS };
struct vkn_vis_rec {
    uint32_t ctx, slot, reg; VkCommandBuffer cb;
    VkQueryPool occ[VKN_MT_RING][VKN_VIS_OCC_CHUNKS]; uint32_t nocc[VKN_MT_RING], occ_reset[VKN_MT_RING], occ_need[VKN_MT_RING];
    VkQueryPool ts[VKN_MT_RING]; uint32_t ts_reset[VKN_MT_RING], ts_need[VKN_MT_RING];
    uint32_t qn, tsn, ts_done;          // queries / timestamps begun this recording; timestamps already flushed
    int qa; int32_t qidx;               // active occlusion query
    int cond, cond_inpass; VkBuffer cbuf; uint64_t coff; uint32_t cflags;
    vpend *p; uint32_t np;
    uint32_t lused, ldone; int lcmp;    // "в" list entries of this recording (lused written, ldone folded); a compared entry this flush
    int32_t *lq;                        // the query of each list entry (-1 = none)
    uint32_t *tgt; uint32_t tgen;       // target -> pending index + 1 (generation in the high bits): a later result wins
    // [2.2 27.11] the counter: the region of each ring slot (its set, capacity in records); this recording's records, the most a recording
    // asked for, armed now, armed for the next begins (a take was asked lately), armed recordings in a row without a take
    vbuf creg[VKN_MT_RING]; VkDescriptorSet cset[VKN_MT_RING]; uint32_t ccap[VKN_MT_RING];
    uint32_t cn, cask, cneed, cepoch; int con, cwant, cidle;
    uint32_t cchk;                      // [5.15е 1.12] recordings since the last checked one (RUNS_CNT=1 checks 1 in VKN_VIS_C_CHK_EVERY)
};
vkn_vis_rec *vkn_vis_rec_new(uint32_t ctx) {
    vkn_vis_rec *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->ctx = ctx; v->p = calloc(VKN_VIS_PEND_MAX, sizeof *v->p); v->lq = calloc(REG_LIST, sizeof *v->lq); v->tgt = calloc(TGT_N, 8);
    if (!v->p || !v->lq || !v->tgt) { free(v->p); free(v->lq); free(v->tgt); free(v); return NULL; }
    return v;
}
VkCommandBuffer vkn_vis_rec_cb(const vkn_vis_rec *v) { return v ? v->cb : VK_NULL_HANDLE; }
static VkQueryPool mkqp(VkQueryType t, uint32_t n) {
    const vkn_dev *d = vkn_device(); VkQueryPool p = VK_NULL_HANDLE;
    const VkQueryPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = t, .queryCount = n};
    return d && !vkCreateQueryPool(d->dev, &ci, NULL, &p) ? p : VK_NULL_HANDLE;
}
static uint32_t round_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
void vkn_vis_rec_begin(vkn_vis_rec *v, VkCommandBuffer cb, uint32_t slot) {
    if (!v) return;
    const uint32_t s = slot % VKN_MT_RING;
    v->cb = cb; v->slot = s; v->reg = (v->ctx % VKN_MT_CTX_MAX) * VKN_MT_RING + s;
    v->qn = v->tsn = v->ts_done = 0; v->qa = 0; v->cond = 0; v->np = 0; v->lused = v->ldone = 0; v->lcmp = 0; v->tgen++;
    v->con = 0; v->cn = 0; v->cask = 0;   // [2.2 27.11] (armed again only by vkn_vis_c_begin)
    if (!(v->tgen & 0x3ffff)) { memset(v->tgt, 0, TGT_N * 8); v->tgen = 1; }
    if (!cb || !g.inited) return;
    // occlusion: as many queries reset as the slot needed last time (+ a margin), the chunks made on demand
    uint32_t want = v->occ_need[s] ? round_up(v->occ_need[s] + v->occ_need[s] / 4 + 32, 64) : 0;
    if (want > VKN_VIS_OCC_CHUNK * VKN_VIS_OCC_CHUNKS) want = VKN_VIS_OCC_CHUNK * VKN_VIS_OCC_CHUNKS;
    while (v->nocc[s] * VKN_VIS_OCC_CHUNK < want) {
        const VkQueryPool p = mkqp(VK_QUERY_TYPE_OCCLUSION, VKN_VIS_OCC_CHUNK);
        if (!p) { want = v->nocc[s] * VKN_VIS_OCC_CHUNK; break; }
        v->occ[s][v->nocc[s]++] = p; ST(q_grown, 1);
    }
    for (uint32_t i = 0, left = want; left; i++) { const uint32_t n = left < VKN_VIS_OCC_CHUNK ? left : VKN_VIS_OCC_CHUNK; vkCmdResetQueryPool(cb, v->occ[s][i], 0, n); left -= n; ST(resets, 1); }
    v->occ_reset[s] = want;
    // timestamps: one pool of VKN_VIS_TS_MAX per slot
    uint32_t tw = v->ts_need[s] ? round_up(v->ts_need[s] + 4, 8) : 0; if (tw > VKN_VIS_TS_MAX) tw = VKN_VIS_TS_MAX;
    if (tw && !v->ts[s] && g.caps.ts_bits) v->ts[s] = mkqp(VK_QUERY_TYPE_TIMESTAMP, VKN_VIS_TS_MAX);
    if (!v->ts[s]) tw = 0;
    if (tw) { vkCmdResetQueryPool(cb, v->ts[s], 0, tw); ST(resets, 1); }
    v->ts_reset[s] = tw;
}
int vkn_vis_q_active(const vkn_vis_rec *v) { return v && v->qa; }
int vkn_vis_q_begin(vkn_vis_rec *v) {
    if (!v || !v->cb || v->qa) return -1;
    const uint32_t s = v->slot;
    if (v->qn >= v->occ_reset[s]) {   // no reset query left: the slot grows at its next begin
        if (v->qn + 1 > v->occ_need[s]) v->occ_need[s] = v->qn + 1;
        v->qn++; ST(q_noroom, 1); return -1;
    }
    const uint32_t q = v->qn++;
    if (v->qn > v->occ_need[s]) v->occ_need[s] = v->qn;
    vkCmdBeginQuery(v->cb, v->occ[s][q / VKN_VIS_OCC_CHUNK], q % VKN_VIS_OCC_CHUNK, g.caps.precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    v->qa = 1; v->qidx = (int32_t)q; ST(q_begun, 1);
    return (int)q;
}
int vkn_vis_q_end(vkn_vis_rec *v) {
    if (!v || !v->qa) return -1;
    const uint32_t q = (uint32_t)v->qidx;
    vkCmdEndQuery(v->cb, v->occ[v->slot][q / VKN_VIS_OCC_CHUNK], q % VKN_VIS_OCC_CHUNK);
    v->qa = 0;
    return (int)q;
}
void vkn_vis_cond_end(vkn_vis_rec *v) {
    if (!v || !v->cond) return;
    if (g.cend) g.cend(v->cb);
    v->cond = 0;
}
void vkn_vis_pass_end(vkn_vis_rec *v) {
    if (!v || !v->cb) return;
    if (v->qa) { vkn_vis_q_end(v); ST(pass_end_q, 1); }
    if (v->cond && v->cond_inpass) { vkn_vis_cond_end(v); ST(pass_end_cond, 1); }
}
int vkn_vis_cond_open(const vkn_vis_rec *v) { return v && v->cond; }
int vkn_vis_cond_begin(vkn_vis_rec *v, VkBuffer buf, uint64_t off, int inverted, int in_pass) {
    if (!v || !v->cb) return -1;
    if (!g.caps.cond || !buf || (off & 3)) { ST(cond_noext, 1); return -1; }
    const uint32_t fl = inverted ? VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT : 0;
    if (v->cond && v->cbuf == buf && v->coff == off && v->cflags == fl && v->cond_inpass == !!in_pass) { ST(cond_kept, 1); return 0; }
    vkn_vis_cond_end(v);
    const VkConditionalRenderingBeginInfoEXT bi = {.sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT, .buffer = buf, .offset = off, .flags = fl};
    g.cbegin(v->cb, &bi);
    v->cond = 1; v->cond_inpass = !!in_pass; v->cbuf = buf; v->coff = off; v->cflags = fl; ST(cond_begins, 1);
    return 0;
}

// ---- pending results ----
static uint32_t tgt_hash(VkBuffer b, uint64_t off) { return (uint32_t)((((uint64_t)(uintptr_t)b * 0x9e3779b97f4a7c15ull) ^ (off >> 3) * 0xc2b2ae3d27d4eb4full) >> (64 - TGT_BITS)); }
static void tgt_note(vkn_vis_rec *v, uint32_t idx) {   // a later result for the same 8 bytes kills the earlier one (two writes of one flush are unordered)
    const vpend *e = &v->p[idx];
    for (uint32_t h = tgt_hash(e->buf, e->off), k = 0; k < 64; k++, h = (h + 1) & (TGT_N - 1)) {
        uint32_t *t = &v->tgt[h * 2];
        if (t[0] != v->tgen) { t[0] = v->tgen; t[1] = idx + 1; return; }
        vpend *o = &v->p[t[1] - 1];
        if (o->buf == e->buf && o->off == e->off) { o->kind = P_DEAD; t[1] = idx + 1; return; }
    }
}
static vpend *pend_add(vkn_vis_rec *v, int kind, VkBuffer buf, uint64_t off) {
    if (!v || !v->cb || !buf) return NULL;
    if (v->np >= VKN_VIS_PEND_MAX) { ST(pend_full, 1); return NULL; }   // (no flush here: we may be inside a pass)
    vpend *e = &v->p[v->np]; memset(e, 0, sizeof *e); e->kind = (uint8_t)kind; e->buf = buf; e->off = off; e->q = -1;
    tgt_note(v, v->np++);
    return e;
}
void vkn_vis_put_occ(vkn_vis_rec *v, int q, VkBuffer dst, uint64_t off) { vpend *e = q >= 0 ? pend_add(v, P_OCC, dst, off) : NULL; if (e) e->q = q; }
void vkn_vis_put_words(vkn_vis_rec *v, VkBuffer dst, uint64_t off, uint32_t lo, uint32_t hi) { vpend *e = pend_add(v, P_WORDS, dst, off); if (e) { e->lo = lo; e->hi = hi; } }
int vkn_vis_put_ts(vkn_vis_rec *v, VkBuffer dst, uint64_t off, uint64_t value) { return vkn_vis_put_ts_q(v, dst, off, value) >= 0 ? 0 : -1; }
int vkn_vis_put_ts_q(vkn_vis_rec *v, VkBuffer dst, uint64_t off, uint64_t value) {   // [1.2 27.11] (the body of vkn_vis_put_ts, the index returned)
    if (!v || !v->cb || !dst) return -1;
    const uint32_t s = v->slot;
    if (v->tsn >= v->ts_reset[s] || !g.comp_ok) {   // no reset timestamp left (or no conversion pass): grows at the next begin
        if (v->tsn + 1 > v->ts_need[s]) v->ts_need[s] = v->tsn + 1;
        v->tsn++; ST(ts_noroom, 1); return -1;
    }
    const uint32_t q = v->tsn++;
    if (v->tsn > v->ts_need[s]) v->ts_need[s] = v->tsn;
    vkCmdWriteTimestamp(v->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, v->ts[s], q);
    uint32_t *o = (uint32_t *)((uint8_t *)g.out.cpu + ((uint64_t)v->reg * REG_TS + q) * 16);
    o[0] = (uint32_t)value; o[1] = (uint32_t)(value >> 32); o[2] = o[3] = 0;
    vpend *e = pend_add(v, P_TS, dst, off); if (e) e->q = (int32_t)q;
    ST(ts, 1);
    return (int)q;
}
int vkn_vis_ts_result(const vkn_vis_rec *v, uint32_t slot, uint32_t q, uint64_t *nvn) {   // [1.2 27.11]
    if (!v || !nvn || !g.out.cpu || q >= REG_TS) return -1;
    const uint32_t reg = (v->ctx % VKN_MT_CTX_MAX) * VKN_MT_RING + slot % VKN_MT_RING;
    const volatile uint32_t *o = (const volatile uint32_t *)((const uint8_t *)g.out.cpu + ((uint64_t)reg * REG_TS + q) * 16);
    *nvn = (uint64_t)o[2] | (uint64_t)o[3] << 32;
    return 0;
}
uint64_t vkn_vis_ns_to_nvn(uint64_t ns) { return ns / 625 * 384 + ns % 625 * 384 / 625; }   // [1.2 27.11] (ns x 0.6144)
uint64_t vkn_vis_cpu_ticks(void) { return vkn_vis_ns_to_nvn(vkn_now_ns()); }
uint32_t vkn_vis_pending(const vkn_vis_rec *v) { return v ? v->np + (v->lused - v->ldone) : 0; }
int vkn_vis_pending_at(const vkn_vis_rec *v, VkBuffer dst, uint64_t off) {
    if (!v) return 0;
    for (uint32_t i = v->np; i-- > 0;) { const vpend *e = &v->p[i]; if (e->kind != P_DEAD && e->buf == dst && off < e->off + 8 && e->off < off + 8) return 1; }
    return 0;
}
int vkn_vis_v_list(vkn_vis_rec *v, uint32_t slot, uint32_t stamp, int known, int q) {
    if (!v || !v->cb || !g.v_ok) return -1;
    if (v->lused >= REG_LIST) { ST(list_full, 1); return -1; }
    const uint32_t i = v->lused++;
    uint32_t *e = (uint32_t *)((uint8_t *)g.list.cpu + ((uint64_t)v->reg * REG_LIST + i) * 16);
    e[0] = slot % VKN_VIS_SLOTS; e[1] = stamp; e[2] = known ? 1u : 0u; e[3] = q >= 0;
    v->lq[i] = q;
    return 0;
}
uint32_t vkn_vis_v_listed(const vkn_vis_rec *v) { return v ? v->lused : 0; }   // [3.5b 26.11]
int vkn_vis_v_supersede(vkn_vis_rec *v, uint32_t entry) {
    if (!v || !g.v_ok || entry < v->ldone || entry >= v->lused) return -1;   // (folded already: its fold ran before the later one's - the order holds)
    uint32_t *e = (uint32_t *)((uint8_t *)g.list.cpu + ((uint64_t)v->reg * REG_LIST + entry) * 16);
    e[3] |= 2u;
    return 0;
}

static void mem_dep(VkCommandBuffer cb, VkPipelineStageFlags ss, VkPipelineStageFlags ds, VkAccessFlags sa, VkAccessFlags da) {
    const VkMemoryBarrier m = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 1, &m, 0, NULL, 0, NULL);
    ST(flush_barriers, 1);
}
int vkn_vis_flush(vkn_vis_rec *v) {
    if (!v || !v->cb) return 0;
    const uint32_t tw = v->tsn < v->ts_reset[v->slot] ? v->tsn : v->ts_reset[v->slot], nts = tw > v->ts_done ? tw - v->ts_done : 0;
    const uint32_t nl = v->lused - v->ldone;
    int live = 0; for (uint32_t i = 0; i < v->np && !live; i++) live = v->p[i].kind != P_DEAD;
    if (!live && !nl) { v->np = 0; return 0; }
    const VkCommandBuffer cb = v->cb; const uint32_t s = v->slot;
    ST(flushes, 1);
    mem_dep(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    // 1. occlusion results and known words, in record order (runs of consecutive queries at a constant stride: one copy)
    for (uint32_t i = 0; i < v->np;) {
        vpend *e = &v->p[i];
        if (e->kind == P_OCC) {
            uint32_t n = 1; uint64_t stride = 8;
            const uint32_t chunk = (uint32_t)e->q / VKN_VIS_OCC_CHUNK;
            if (i + 1 < v->np && v->p[i + 1].kind == P_OCC && v->p[i + 1].buf == e->buf && v->p[i + 1].q == e->q + 1 && v->p[i + 1].off > e->off &&
                !((v->p[i + 1].off - e->off) & 7) && (uint32_t)(e->q + 1) / VKN_VIS_OCC_CHUNK == chunk) {
                stride = v->p[i + 1].off - e->off;
                while (i + n < v->np) {
                    const vpend *f = &v->p[i + n];
                    if (f->kind != P_OCC || f->buf != e->buf || f->q != e->q + (int32_t)n || f->off != e->off + stride * n || (uint32_t)f->q / VKN_VIS_OCC_CHUNK != chunk) break;
                    n++;
                }
            }
            vkCmdCopyQueryPoolResults(cb, v->occ[s][chunk], (uint32_t)e->q % VKN_VIS_OCC_CHUNK, n, e->buf, e->off, stride, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            ST(copies, n); ST(copy_runs, 1);
            i += n; continue;
        }
        if (e->kind == P_WORDS) {
            if (e->lo == e->hi) vkCmdFillBuffer(cb, e->buf, e->off, 8, e->lo);
            else { vkCmdFillBuffer(cb, e->buf, e->off, 4, e->lo); vkCmdFillBuffer(cb, e->buf, e->off + 4, 4, e->hi); }
            ST(fills, 1);
        }
        i++;
    }
    // 2. timestamps -> raw; "в" comparison counts -> cnt
    if (nts) vkCmdCopyQueryPoolResults(cb, v->ts[s], v->ts_done, nts, g.raw.b, ((uint64_t)v->reg * REG_TS + v->ts_done) * 8, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    int cmp = 0;
    for (uint32_t i = v->ldone; i < v->lused; i++) {
        if (v->lq[i] < 0) continue;
        uint32_t n = 1; const uint32_t chunk = (uint32_t)v->lq[i] / VKN_VIS_OCC_CHUNK;
        while (i + n < v->lused && v->lq[i + n] == v->lq[i] + (int32_t)n && (uint32_t)v->lq[i + n] / VKN_VIS_OCC_CHUNK == chunk) n++;
        vkCmdCopyQueryPoolResults(cb, v->occ[s][chunk], (uint32_t)v->lq[i] % VKN_VIS_OCC_CHUNK, n, g.cnt.b, ((uint64_t)v->reg * REG_LIST + i) * 4, 4, VK_QUERY_RESULT_WAIT_BIT);
        ST(copies, n); ST(copy_runs, 1); cmp = 1;
        i += n - 1;
    }
    int comp = 0;
    if (nts || nl) {
        mem_dep(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        if (nts) {
            const uint32_t pc[5] = {v->reg * REG_TS + v->ts_done, nts, g.ts_k, g.caps.ts_bits >= 32 ? 0xffffffffu : (1u << g.caps.ts_bits) - 1,
                                    g.caps.ts_bits >= 64 ? 0xffffffffu : g.caps.ts_bits > 32 ? (1u << (g.caps.ts_bits - 32)) - 1 : 0};
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.ts_pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.ts_pl, 0, 1, &g.ts_set, 0, NULL);
            vkCmdPushConstants(cb, g.ts_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vkCmdDispatch(cb, (nts + 63) / 64, 1, 1); ST(ts_dispatches, 1);
        }
        if (nl) {
            const uint32_t pc[4] = {v->reg * REG_LIST + v->ldone, nl, VKN_VIS_RING - 1, (uint32_t)(cmp && g.compare)};
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.fold_pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.fold_pl, 0, 1, &g.fold_set, 0, NULL);
            vkCmdPushConstants(cb, g.fold_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vkCmdDispatch(cb, (nl + 63) / 64, 1, 1); ST(folds, 1); ST(fold_entries, nl);
        }
        comp = 1;
    }
    // 3. converted timestamps -> their reports (16 bytes each)
    if (nts) {
        mem_dep(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        for (uint32_t i = 0; i < v->np; i++) {
            const vpend *e = &v->p[i];
            if (e->kind != P_TS || (uint32_t)e->q < v->ts_done || (uint32_t)e->q >= v->ts_done + nts) continue;
            const VkBufferCopy bc = {((uint64_t)v->reg * REG_TS + (uint32_t)e->q) * 16, e->off, 16};
            vkCmdCopyBuffer(cb, g.out.b, e->buf, 1, &bc);
        }
    }
    mem_dep(cb, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_HOST_READ_BIT);
    v->ts_done += nts; v->ldone = v->lused; v->np = 0; v->tgen++;
    return comp;
}
static void c_end(vkn_vis_rec *v);
void vkn_vis_rec_end(vkn_vis_rec *v) {
    if (!v || !v->cb) return;
    if (v->qa) vkn_vis_q_end(v);   // (the pass layer ended it already: a query never outlives its pass)
    vkn_vis_cond_end(v);
    c_end(v);   // [2.2 27.11] the apply's size (and the verify check) - before the flush (a fold after it: its barriers cover the check)
    vkn_vis_flush(v);
    v->cb = VK_NULL_HANDLE;
}

// ---------------------------------------------------------------- [2.2 27.11] the counter (vkn_vis.h; the shader vkn_vis_cnt.comp)
static uint32_t g_c_epoch;   // (host tests: a new mock device makes every region of the old one unknown)
void vkn_vis_c_config(int mode, int bda) {
    pthread_mutex_lock(&g.mu);
    g.c_mode = mode == VKN_VIS_C_ON || mode == VKN_VIS_C_VERIFY ? mode : VKN_VIS_C_OFF; g.c_bda = bda != 0;
    pthread_mutex_unlock(&g.mu);
}
int vkn_vis_c_mode(void) { return g.c_tried && !g.c_ok ? 0 : g.c_mode; }
int vkn_vis_c_bda(void) { return g.c_mode && g.c_ok && g.c_gbda; }
static int c_ready_locked(void) {   // under g.mu, after scheme "в" was made (pred)
    if (g.c_tried) return g.c_ok;
    g.c_tried = 1;
    const vkn_dev *d = vkn_device(); if (!d || !g.v_ok || !g.c_mode) return 0;
    const VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * NREG};
    const VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = NREG, .poolSizeCount = 1, .pPoolSizes = &ps};
    const VkDescriptorType t3[3] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    if (g.c_bda) {
        g.c_gbda = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddress");
        if (!g.c_gbda) g.c_gbda = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddressKHR");
    }
    const int bda = g.c_bda && g.c_gbda;
    if (vkCreateDescriptorPool(d->dev, &pci, NULL, &g.c_dp)) g.c_dp = VK_NULL_HANDLE;
    g.c_dsl = mkdsl(3, t3, VK_SHADER_STAGE_COMPUTE_BIT); g.c_pl = mkpl(g.c_dsl, 16);
    g.c_mod = bda ? mkmod(k_vis_cnt_bda_spv, sizeof k_vis_cnt_bda_spv / 4) : mkmod(k_vis_cnt_spv, sizeof k_vis_cnt_spv / 4);
    g.c_pipe = mkcomp(g.c_mod, g.c_pl);
    if (!g.c_dp || !g.c_pipe || mkbuf(&g.cst, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
        vkn_logf(RED "vis: the counter's apply pass (2.2) could not be made: the shading conditions stay as before"); ST(c_made_fail, 1); return 0;
    }
    if (!bda) g.c_gbda = NULL;
    // [5.4б 30.11] the compaction: the extension's entry point and room for a piece of 64 in one vkCmdDrawIndexedIndirectCount
    g.n_mode = 0; g.n_dic = NULL;
    if (g.n_req && g.n_ext && d->props.limits.maxDrawIndirectCount >= 64) g.n_dic = (PFN_vkCmdDrawIndexedIndirectCountKHR)vkGetDeviceProcAddr(d->dev, "vkCmdDrawIndexedIndirectCountKHR");
    if (g.n_dic) g.n_mode = g.n_req;
    else if (g.n_req) vkn_logf("vis: DM_VK_NATIVE_RUNS_CNT=%d inactive: the device has no vkCmdDrawIndexedIndirectCountKHR (extension enabled %d, maxDrawIndirectCount %u) - series drawn with all their records",
                               g.n_req, g.n_ext, d->props.limits.maxDrawIndirectCount);
    g.c_ok = 1; g_c_epoch++;
    return 1;
}
int vkn_vis_c_armed(const vkn_vis_rec *v) { return v && v->con; }
uint64_t vkn_vis_c_addr(VkBuffer b) {
    const vkn_dev *d = vkn_device();
    if (!b || !d || !g.c_ok || !g.c_gbda) return 0;
    const VkBufferDeviceAddressInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b};
    return (uint64_t)g.c_gbda(d->dev, &bi);
}
static uint64_t c_words(uint32_t cap) { return (uint64_t)VKN_VIS_C_HDR + (g.n_mode ? (uint64_t)VKN_VIS_C_CNT_WORDS : 10ull) * cap; }   // header, entries 4, records 5, shadows 1 ([5.4б] + run 1, compacted 5, count 1)
// the slot's region of at least `want` records (the GPU finished the slot's last recording: its old region and set may go)
static int c_region(vkn_vis_rec *v, uint32_t s, uint32_t want) {
    if (v->cepoch != g_c_epoch) { memset(v->creg, 0, sizeof v->creg); memset(v->cset, 0, sizeof v->cset); memset(v->ccap, 0, sizeof v->ccap); v->cepoch = g_c_epoch; }
    if (v->ccap[s] >= want && v->creg[s].b && v->cset[s]) return 0;
    const vkn_dev *d = vkn_device(); if (!d) return -1;
    if (v->creg[s].b) { vkDestroyBuffer(d->dev, v->creg[s].b, NULL); vkFreeMemory(d->dev, v->creg[s].m, NULL); memset(&v->creg[s], 0, sizeof v->creg[s]); }
    v->ccap[s] = 0;
    // [5.15е 1.12] cached: the CPU reads every region back (the pre-pass feedback, the RUNS_CNT check) - from the write-combined type Turnip
    // lists first each read was an uncached load (~2 + 1.5 ms a frame on the phone); a device without HOST_CACHED|COHERENT keeps the old type
    if (mkbuf_p(&v->creg[s], c_words(want) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                g.c_cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return -1;
    if (!v->cset[s]) {   // one set per (context, slot) for good: a grown region is written into it again (the slot's GPU work is done)
        pthread_mutex_lock(&g.mu);   // (the descriptor pool is shared by every context's recorder)
        const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g.c_dp, .descriptorSetCount = 1, .pSetLayouts = &g.c_dsl};
        const VkResult r = vkAllocateDescriptorSets(d->dev, &ai, &v->cset[s]);
        pthread_mutex_unlock(&g.mu);
        if (r || !v->cset[s]) { v->cset[s] = VK_NULL_HANDLE; return -1; }
    }
    wset(v->cset[s], 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &v->creg[s], 0); wset(v->cset[s], 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.pred, 0);
    wset(v->cset[s], 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &g.cst, 0);
    v->ccap[s] = want; ST(c_grown, 1);
    return 0;
}
static void c_dispatch(vkn_vis_rec *v, uint32_t step) {
    const uint32_t s = v->slot, pc[4] = {v->ccap[s], (uint32_t)g.c_mode | (g.n_mode ? 1u << 8 : 0u), step, VKN_VIS_SLOTS};   // ([5.4б] bit 8: the compaction)
    vkCmdBindPipeline(v->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.c_pipe);
    vkCmdBindDescriptorSets(v->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.c_pl, 0, 1, &v->cset[s], 0, NULL);
    vkCmdPushConstants(v->cb, g.c_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatchIndirect(v->cb, v->creg[s].b, 0);
}
int vkn_vis_c_begin(vkn_vis_rec *v) {
    if (!v) return 0;
    v->con = 0; v->cn = 0;
    if (!v->cb || !g.c_mode || !g.v_ok || !v->cwant) return 0;
    if (++v->cidle > VKN_VIS_C_KEEP) { v->cwant = 0; v->cidle = 0; ST(c_disarm, 1); return 0; }   // (nothing taken lately: the begin costs a dispatch + 2 barriers)
    pthread_mutex_lock(&g.mu); const int ok = c_ready_locked(); pthread_mutex_unlock(&g.mu);
    if (!ok) return 0;
    const uint32_t s = v->slot;
    uint32_t want = v->cneed + v->cneed / 4 + 64; want = (want + 255) & ~255u;
    if (want < VKN_VIS_C_MIN) want = VKN_VIS_C_MIN;
    if (want > VKN_VIS_C_MAX) want = VKN_VIS_C_MAX;
    if (v->ccap[s] > want) want = v->ccap[s];   // (never shrinks)
    if (g.n_mode && v->cepoch == g_c_epoch && v->creg[s].cpu && v->ccap[s] && ((uint32_t *)v->creg[s].cpu)[5] == 1) {   // [5.4б] the slot's last recording: its pieces checked
        uint32_t *o = v->creg[s].cpu; uint64_t q[4] = {0, 0, 0, 0};
        o[5] = 0; vkn_vis_c_cnt_check(o, q);
        ST(n_chk_pieces, q[0]); ST(n_chk_recs, q[1]); ST(n_chk_vis, q[2]); ST(n_chk_bad, q[3]);
    }
    if (c_region(v, s, want)) { ST(c_made_fail, 1); return 0; }
    uint32_t *w = v->creg[s].cpu;
    w[0] = 0; w[1] = 1; w[2] = 1; w[3] = 0; w[4] = v->ccap[s]; w[5] = 0;
    // the engine's records a source names were written by earlier compute / copies / culling GS (3.15б's cull kernel, the pre-pass context);
    // pred by the fold, whose own trailing barrier covers every later command; the CPU's words by the submit
    mem_dep(v->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    c_dispatch(v, 1);
    mem_dep(v->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    v->con = 1; ST(c_armed, 1); ST(c_disp, 1);
    return 1;
}
int vkn_vis_c_take(vkn_vis_rec *v, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) {
    if (!v || !v->cb || !g.c_mode || !n || n > VKN_VIS_C_MAX) return -1;
    // (atomics: the recording of a context may be cut into pieces recorded by several threads - src-parrec's chunks of OPAQUE; the
    // pieces join before the recording ends, which is when c_end reads cn)
    __atomic_store_n(&v->cwant, 1, RLX);
    const uint32_t ask = __atomic_add_fetch(&v->cask, n, RLX), want = ask < VKN_VIS_C_MAX ? ask : VKN_VIS_C_MAX;   // (asked, taken or not: the size the slot needs)
    for (uint32_t m = __atomic_load_n(&v->cneed, RLX); want > m && !__atomic_compare_exchange_n(&v->cneed, &m, want, 1, RLX, RLX);) {}
    if (!__atomic_load_n(&v->con, RLX)) { ST(c_noarm, 1); return -1; }
    const uint32_t s = v->slot, cap = v->ccap[s];
    uint32_t i = __atomic_load_n(&v->cn, RLX);
    do { if (i + n > cap) { ST(c_full, 1); return -1; } } while (!__atomic_compare_exchange_n(&v->cn, &i, i + n, 1, RLX, RLX));
    __atomic_store_n(&v->cidle, 0, RLX);
    uint32_t *w = v->creg[s].cpu;
    memset(w + VKN_VIS_C_HDR + 4ull * i, 0, 16ull * n);
    if (g.n_mode) memset(w + VKN_VIS_C_HDR + 10ull * cap + i, 0, 4ull * n);   // [5.4б] (no piece)
    *first = i; *buf = v->creg[s].b; *off = ((uint64_t)VKN_VIS_C_HDR + 4ull * cap + 5ull * i) * 4; *cmd = w + VKN_VIS_C_HDR + 4ull * cap + 5ull * i;
    ST(c_recs, n);
    return 0;
}
// [5.4 30.11] the predictor's tag of record rec (entry word 3: the apply never reads it; hle_etr_vkn_pre2.c reads it back with the verdict)
void vkn_vis_c_tag(vkn_vis_rec *v, uint32_t rec, uint32_t tag) {
    if (!v || !v->con || rec >= __atomic_load_n(&v->cn, RLX)) return;
    ((uint32_t *)v->creg[v->slot].cpu)[VKN_VIS_C_HDR + 4ull * rec + 3] = tag;
}
static int g_c_host;   // [5.4 30.11] the apply's verdicts are read by the CPU (a host barrier at the recording's end)
void vkn_vis_c_host(int on) { g_c_host = on != 0; }
uint32_t *vkn_vis_c_words(const vkn_vis_rec *v, uint32_t slot, uint32_t *cap) { return vkn_vis_test_cbuf(v, slot, cap); }
void vkn_vis_c_cond(vkn_vis_rec *v, uint32_t rec, uint32_t cw, uint64_t src) {
    if (!v || !v->con || rec >= __atomic_load_n(&v->cn, RLX)) return;
    uint32_t *e = (uint32_t *)v->creg[v->slot].cpu + VKN_VIS_C_HDR + 4ull * rec;
    if (!g.c_gbda) src = 0;
    e[0] = cw; e[1] = (uint32_t)src; e[2] = (uint32_t)(src >> 32); e[3] = 0;
}
static void c_end(vkn_vis_rec *v) {
    if (!v->con) return;
    uint32_t *w = v->creg[v->slot].cpu;
    w[0] = (v->cn + 63) / 64; w[1] = 1; w[2] = 1; w[3] = v->cn;   // (the GPU reads them after the submit)
    w[VKN_VIS_C_READ] = 0;   // [5.15з 2.12] (not read yet: the region's next reader takes these records)
    if (g.n_mode) w[5] = v->cn && (g.n_mode == 2 || v->cchk++ % VKN_VIS_C_CHK_EVERY == 0) ? 1 : 0;   // [5.4б] (checked at the slot's next begin; [5.15е] =1: 1 in 64)
    if (v->cn && ((g_c_host && g.c_mode == VKN_VIS_C_ON) || (g.n_mode && w[5])))   // [5.4 30.11] the apply's instanceCounts -> the host (read at the slot's next begin)
        mem_dep(v->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT);
    if (g.c_mode == VKN_VIS_C_VERIFY && v->cn) {   // the check: the shadows (the apply) and the copies against pred / the sources now
        mem_dep(v->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        c_dispatch(v, 3);
        mem_dep(v->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_HOST_READ_BIT);
        ST(c_checks, 1);
    }
    v->con = 0;
}
// ---------------------------------------------------------------- [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT (vkn_vis.h)
void vkn_vis_c_cnt_config(int mode, int ext) {
    pthread_mutex_lock(&g.mu);
    g.n_req = mode == 1 || mode == 2 ? mode : 0; g.n_ext = ext != 0;
    pthread_mutex_unlock(&g.mu);
}
void vkn_vis_c_cached_config(int on) { pthread_mutex_lock(&g.mu); g.c_cached = on != 0; pthread_mutex_unlock(&g.mu); }   // [5.15е 1.12]
int vkn_vis_c_cnt_mode(void) { return g.c_ok ? g.n_mode : 0; }
int vkn_vis_c_draw_run(vkn_vis_rec *v, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n) {
    if (!v || !v->con || !g.n_mode || !n) return -1;
    const uint32_t s = v->slot, cap = v->ccap[s];
    const uint64_t base = ((uint64_t)VKN_VIS_C_HDR + 4ull * cap) * 4;
    if (buf != v->creg[s].b || off < base || (off - base) % 20) { ST(n_other, 1); return -1; }
    const uint64_t f = (off - base) / 20;
    if (f + n > __atomic_load_n(&v->cn, RLX)) { ST(n_other, 1); return -1; }
    uint32_t *w = v->creg[s].cpu, *rw = w + VKN_VIS_C_HDR + 10ull * cap;
    ST(n_runs, 1); ST(n_recs, n);
    for (uint32_t a = (uint32_t)f, e; a < f + n; a = e) {   // pieces inside the 64-record groups of the apply
        e = (a / 64 + 1) * 64; if (e > f + n) e = (uint32_t)(f + n);
        const uint32_t len = e - a;
        for (uint32_t k = 0; k < len; k++) rw[a + k] = k | len << 8;
        if (g.n_mode == 1) g.n_dic(cb, buf, ((uint64_t)VKN_VIS_C_HDR + 11ull * cap + 5ull * a) * 4, buf, ((uint64_t)VKN_VIS_C_HDR + 16ull * cap + a) * 4, len, 20);
        ST(n_pieces, 1);
    }
    return g.n_mode == 1 ? 0 : -1;
}
void vkn_vis_c_cnt_model(uint32_t *w) {
    const uint32_t cap = w[4], n = w[3] < cap ? w[3] : cap;
    const uint32_t *rw = w + VKN_VIS_C_HDR + 10ull * cap, *rc = w + VKN_VIS_C_HDR + 4ull * cap;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = rw[i] & 0xff, len = rw[i] >> 8 & 0xff;
        if (!rw[i] || p || i / 64 != (i + len - 1) / 64 || i + len > n) continue;
        uint32_t q = 0;
        for (uint32_t k = 0; k < len; k++) if (rc[5ull * (i + k) + 1]) { memcpy(w + VKN_VIS_C_HDR + 11ull * cap + 5ull * (i + q), rc + 5ull * (i + k), 20); q++; }
        w[VKN_VIS_C_HDR + 16ull * cap + i] = q;
    }
}
void vkn_vis_c_cnt_check(const uint32_t *w, uint64_t st[4]) {
    const uint32_t cap = w[4], n = w[3] < cap ? w[3] : cap;
    const uint32_t *rw = w + VKN_VIS_C_HDR + 10ull * cap, *rc = w + VKN_VIS_C_HDR + 4ull * cap;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = rw[i] & 0xff, len = rw[i] >> 8 & 0xff;
        if (!rw[i] || p || !len || i + len > n) continue;
        uint32_t q = 0; int bad = 0;
        for (uint32_t k = 0; k < len; k++) if (rc[5ull * (i + k) + 1]) { if (memcmp(w + VKN_VIS_C_HDR + 11ull * cap + 5ull * (i + q), rc + 5ull * (i + k), 20)) bad = 1; q++; }
        if (w[VKN_VIS_C_HDR + 16ull * cap + i] != q) bad = 1;
        st[0]++; st[1] += len; st[2] += q; st[3] += (uint64_t)bad;
    }
}
void vkn_vis_c_model(uint32_t *w, const uint32_t *pred, int mode, int step, const uint32_t *(*src)(uint64_t addr), vkn_vis_cst *st) {
    const uint32_t cap = w[4], n = w[3] < cap ? w[3] : cap;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t *e = w + VKN_VIS_C_HDR + 4ull * i, *b = w + VKN_VIS_C_HDR + 4ull * cap + 5ull * i, *sh = w + VKN_VIS_C_HDR + 9ull * cap + i;
        const uint32_t cw = e[0]; const uint64_t a = (uint64_t)e[1] | (uint64_t)e[2] << 32;
        uint32_t pr = 1;
        if (cw) { const uint32_t sl = (cw & 0x7fffffffu) - 1u; int vv = sl < VKN_VIS_SLOTS ? pred[sl] != 0 : 1; if (cw >> 31) vv = !vv; pr = (uint32_t)vv; }
        const uint32_t *sw = a && src ? src(a) : NULL;
        if (step == 1) {
            if (sw) { memcpy(b, sw, 20); st->copied++; }
            if (cw) { const uint32_t ix = b[0]; if (mode == VKN_VIS_C_ON) { if (!pr) b[1] = 0; } else *sh = pr; if (pr) { st->vis++; st->vis_idx += ix; } else { st->hidden++; st->hid_idx += ix; } }   // [5.1] + indices
        } else if (step == 3) {
            st->checked++;
            if (cw && *sh != pr) st->mismatch++;
            if (sw && memcmp(sw, b, 20)) st->stale++;
        }
    }
}
int vkn_vis_c_gpu(vkn_vis_cst *o) {
    if (!o || !g.c_ok || !g.cst.cpu) return -1;
    const volatile uint32_t *s = g.cst.cpu;
    o->vis = s[0]; o->hidden = s[1]; o->checked = s[2]; o->mismatch = s[3]; o->stale = s[4]; o->copied = s[5];
    o->vis_idx = (uint64_t)s[6] | (uint64_t)s[7] << 32; o->hid_idx = (uint64_t)s[8] | (uint64_t)s[9] << 32;   // [5.1 29.11] (lo, hi: the shader carries)
    return 0;
}
uint32_t *vkn_vis_test_cbuf(const vkn_vis_rec *v, uint32_t slot, uint32_t *cap) {
    const uint32_t s = slot % VKN_MT_RING;
    if (!v || !v->creg[s].cpu) return NULL;
    if (cap) *cap = v->ccap[s];
    return v->creg[s].cpu;
}

void *vkn_vis_test_buf(const char *n) {
    const struct { const char *n; vbuf *b; } t[] = {{"raw", &g.raw}, {"out", &g.out}, {"list", &g.list}, {"cnt", &g.cnt}, {"flag", &g.flag}, {"pred", &g.pred}, {"stats", &g.stats}, {"stamp", &g.stamp},
                                                    {"cst", &g.cst}};   // [2.2 27.11]
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, n)) return t[i].b->cpu;
    return NULL;
}
void vkn_vis_reset_all(void) {
    pthread_mutex_lock(&g.mu);
    memset((char *)&g + sizeof g.mu, 0, sizeof g - sizeof g.mu);   // (mu is the first member)
    pthread_mutex_unlock(&g.mu);
    memset(&g_st, 0, sizeof g_st);
}
#endif
