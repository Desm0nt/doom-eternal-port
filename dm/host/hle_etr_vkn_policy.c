// [ETERNAL route B 4.1 27.11] The family policy of route B at run time: the driver class, the DM_GFX_SIM_GPU model, the defaults of the
// route B switches from vkn_policy.h's table and the census line. Interface and rules: hle_etr_vkn_policy.h. Plan: §5, §8 row 4.1.
#include "dm.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_policy.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#pragma weak etr_vkn_mode
extern int dm_vk_pool_export __attribute__((weak));   // the front end's answer (android/vulkan_present.cpp)
extern int dm_vk_cond_render __attribute__((weak));

static etr_vkn_pol g_pol = {.sim_cls = -1, .why = "no device yet"};
static atomic_int g_ready;   // release after g_pol is filled
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
// The notes: value + source of every switch a reader put in force; early = decided before the device on a class-dependent default.
static atomic_int n_set[VKN_RB_N], n_val[VKN_RB_N], n_env[VKN_RB_N], n_early[VKN_RB_N];
static atomic_int g_gen;     // bumped by every note (the census prints again on change)

const etr_vkn_pol *etr_vkn_pol_info(void) {
    static const etr_vkn_pol none = {.sim_cls = -1, .why = "no device yet"};
    return atomic_load_explicit(&g_ready, memory_order_acquire) ? &g_pol : &none;
}
int etr_vkn_pol_def(int id) {
    if (!vkn_policy_rb_row(id)) return 0;
    if (atomic_load_explicit(&g_ready, memory_order_acquire)) return vkn_policy_rb_def(id, g_pol.cls);
    if (!vkn_policy_rb_same(id)) atomic_store(&n_early[id], 1);
    return vkn_policy_rb_def(id, VKN_CLS_UNKNOWN);
}
void etr_vkn_pol_note(int id, int value, int from_env) {
    if (!vkn_policy_rb_row(id)) return;
    atomic_store(&n_val[id], value); atomic_store(&n_env[id], from_env != 0); atomic_store(&n_set[id], 1); atomic_fetch_add(&g_gen, 1);
}
int etr_vkn_pol_env(int id) {
    const vkn_rb_row *r = vkn_policy_rb_row(id); if (!r) return 0;
    const char *e = getenv(r->name);
    const int env = e && *e, v = env ? (int)strtol(e, NULL, 0) : etr_vkn_pol_def(id);
    etr_vkn_pol_note(id, v, env);
    return v;
}
int etr_vkn_pol_lacks(uint32_t bit) { return atomic_load_explicit(&g_ready, memory_order_acquire) && (g_pol.hides & bit) != 0; }
uint32_t etr_vkn_pol_subgroup(void) { return atomic_load_explicit(&g_ready, memory_order_acquire) ? g_pol.sg : 0; }

static void hides_str(uint32_t h, char *b, size_t n) {
    static const char *const k[] = {"textureCompressionBC", "conditional rendering", "timestamps", "samplerAnisotropy", "shaderImageGatherExtended",
                                    "depthBounds", "occlusionQueryPrecise", "fillModeNonSolid", "maxTexelBufferElements 65536",
                                    "maxDescriptorSetUniformBuffersDynamic 8", "Adreno 6xx limits (a6xx)"};
    size_t o = 0; b[0] = 0;
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (h >> i & 1) o += (size_t)snprintf(b + o, o < n ? n - o : 0, "%s%s", o ? ", " : "", k[i]);
    if (!o) snprintf(b, n, "nothing");
}

// vkn_core.c: the first fill of the device (under its lock: no vkn_device() here). Decides once.
void vkn_dev_model_hook(struct vkn_dev *dv) {
    vkn_dev *d = (vkn_dev *)dv;
    const int mode = etr_vkn_mode ? etr_vkn_mode() : VKN_OFF;
    if (!d || mode == VKN_OFF || atomic_load(&g_ready)) return;
    pthread_mutex_lock(&g_mu);
    etr_vkn_pol p; memset(&p, 0, sizeof p);
    p.resolved = 1; p.mode = mode; p.vendor = d->props.vendorID; p.api = d->props.apiVersion; p.driver_version = d->props.driverVersion;
    snprintf(p.name, sizeof p.name, "%.63s", d->props.deviceName);
    if (p.api >= VK_API_VERSION_1_1 && d->phys) {   // driverID (1.2) and the subgroup width (1.1)
        VkPhysicalDeviceDriverProperties dp; memset(&dp, 0, sizeof dp); dp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceSubgroupProperties sg; memset(&sg, 0, sizeof sg); sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        if (p.api >= VK_API_VERSION_1_2) sg.pNext = &dp;
        VkPhysicalDeviceProperties2 p2; memset(&p2, 0, sizeof p2); p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &sg;
        vkGetPhysicalDeviceProperties2(d->phys, &p2);
        p.driver_real = (uint32_t)dp.driverID; p.sg_real = sg.subgroupSize;
    }
    const char *sim = getenv("DM_GFX_SIM_GPU");
    p.real_cls = vkn_policy_class_of(p.vendor, p.api, p.driver_real, &p.why);
    p.sim_cls = vkn_policy_sim_class(sim);
    p.cls = vkn_policy_effective(p.vendor, p.api, p.driver_real, sim, &p.family, &p.driver);
    if (p.sim_cls >= 0) p.why = "DM_GFX_SIM_GPU model";
    p.gen = p.real_cls == VKN_CLS_MALI ? vkn_policy_mali_gen(p.name) : vkn_policy_adreno_model(p.name);
    p.rewrite_fault = vkn_policy_rewrite_fault(p.real_cls, p.vendor, p.name);
    p.sg = p.sim_cls >= 0 && vkn_policy_model_subgroup(p.sim_cls) ? vkn_policy_model_subgroup(p.sim_cls) : p.sg_real;
    if (mode == VKN_NATIVE && p.sim_cls >= 0) {   // the model: the backend's view of the device loses what the class lacks
        p.hides = vkn_policy_model_hides(p.sim_cls);
        VkPhysicalDeviceFeatures *f = &d->feat;
        if (p.hides & VKN_MODEL_NOBC) f->textureCompressionBC = VK_FALSE;
        if (p.hides & VKN_MODEL_NOANISO) f->samplerAnisotropy = VK_FALSE;
        if (p.hides & VKN_MODEL_NOGATHER_EXT) f->shaderImageGatherExtended = VK_FALSE;
        if (p.hides & VKN_MODEL_NODEPTHBOUNDS) f->depthBounds = VK_FALSE;
        if (p.hides & VKN_MODEL_NOPRECISE) f->occlusionQueryPrecise = VK_FALSE;
        if (p.hides & VKN_MODEL_NOFILLMODE) f->fillModeNonSolid = VK_FALSE;
        if ((p.hides & VKN_MODEL_TEXEL64K) && d->props.limits.maxTexelBufferElements > 65536u) d->props.limits.maxTexelBufferElements = 65536u;
    }
    if (mode == VKN_NATIVE && vkn_policy_sim_ubdyn8(sim)) {   // [ubo 29.11] the D16 / DOS2 token (SIM_GPU=mali,ubdyn8): the layouts see 8 dynamic uniform buffers
        p.hides |= VKN_MODEL_UBDYN8;
        if (d->props.limits.maxDescriptorSetUniformBuffersDynamic > 8u) d->props.limits.maxDescriptorSetUniformBuffersDynamic = 8u;
    }
    char a6[160] = "";
    if (mode == VKN_NATIVE && vkn_policy_sim_a6xx(sim)) {   // [7.1 3.12] the owner's Adreno 618: its limits (lowered only) + what its stock driver lacks
        const vkn_a6xx_limits l = vkn_policy_a6xx_limits(p.cls);
        VkPhysicalDeviceLimits *L = &d->props.limits;
#define A6_MIN(f, v) do { if (L->f > (v)) L->f = (v); } while (0)
        A6_MIN(maxBoundDescriptorSets, l.sets); A6_MIN(maxDescriptorSetUniformBuffersDynamic, l.dyn_ubo); A6_MIN(maxDescriptorSetStorageBuffersDynamic, l.dyn_ssbo);
        A6_MIN(maxPushConstantsSize, l.push); A6_MIN(maxComputeSharedMemorySize, l.shared);
#undef A6_MIN
        const uint32_t h = vkn_policy_a6xx_hides(p.cls);
        p.hides |= VKN_MODEL_A6XX | h;
        if (h & VKN_MODEL_NOBC) d->feat.textureCompressionBC = VK_FALSE;
        snprintf(a6, sizeof a6, "; a6xx limits: sets %u, dynamic UBO %u / SSBO %u, push %u, shared %u", L->maxBoundDescriptorSets,
                 L->maxDescriptorSetUniformBuffersDynamic, L->maxDescriptorSetStorageBuffersDynamic, L->maxPushConstantsSize, L->maxComputeSharedMemorySize);
    }
    g_pol = p;
    atomic_store_explicit(&g_ready, 1, memory_order_release);
    pthread_mutex_unlock(&g_mu);
    char hb[256]; hides_str(p.hides, hb, sizeof hb);
    LOG("[vkn] policy (4.1): class %s (%s; real class %s, driverID %u, driver %u.%u.%u, \"%s\" vendor %#x, api %u.%u, model %d) family %s, "
        "the class's driverID %u; DM_GFX_SIM_GPU=%s%s; model hides: %s; subgroup %u (device %u); translator rewrites "
        "quad / warp32 %s by the real driver; census line \"[vkn] policy:\"",
        vkn_policy_class_name(p.cls), p.why, vkn_policy_class_name(p.real_cls), p.driver_real, p.driver_version >> 22, (p.driver_version >> 12) & 0x3ff,
        p.driver_version & 0xfff, p.name, p.vendor, p.api >> 22, (p.api >> 12) & 0x3ff, p.gen, vkn_policy_family_name(p.family), p.driver,
        sim && *sim ? sim : "-", p.sim_cls >= 0 && mode != VKN_NATIVE ? " (mode 2: decisions only, the device's view untouched)" : "", hb, p.sg, p.sg_real,
        p.rewrite_fault ? "off (stock 740-799 rule, KB ADR-04)" : "by DM_GFX_* / markers");
    if (*a6) LOG("[vkn] policy (7.1): DM_GFX_SIM_GPU a6xx model%s", a6);
    // [7.1 3.12] route B binds up to VKN_RB_SETS_MAX (4) descriptor sets - the Vulkan minimum of maxBoundDescriptorSets, so every device
    // fits; Adreno 6xx (both drivers) and Mali before r38 have exactly 4: never add a fifth set (vkn_policy.h)
}

void etr_vkn_pol_census(void) {
    static int last = -1;
    if (!atomic_load_explicit(&g_ready, memory_order_acquire)) return;
    const int gen = atomic_load(&g_gen); if (gen == last) return;
    last = gen;
    char b[2048]; size_t o = 0; int red = 0;
#define PUT(...) do { if (o < sizeof b) o += (size_t)snprintf(b + o, sizeof b - o, __VA_ARGS__); } while (0)
    for (int i = 0; i < VKN_RB_N; i++) {
        const vkn_rb_row *r = vkn_policy_rb_row(i); const int def = vkn_policy_rb_def(i, g_pol.cls);
        const char *nm = r->name + (strncmp(r->name, "DM_VK_NATIVE_", 13) ? 3 : 13);
        if (i == VKN_RB_POOL_EXPORT) {   // the front end decides it at device creation
            const char *e = getenv(r->name);
            PUT("%s%s=%d (%s; front end: %s)", o ? ", " : "", nm, e && *e ? atoi(e) : def, e && *e ? "env" : "policy",
                &dm_vk_pool_export ? (dm_vk_pool_export > 0 ? "exportable" : "not available / off") : "?");
            continue;
        }
        if (i == VKN_RB_GPU_FLOOR) { const char *e = getenv(r->name); PUT(", %s=%s (%s)", nm, e && *e ? e : "auto", e && *e ? "env" : "policy"); continue; }
        if (!atomic_load(&n_set[i])) { PUT(", %s=- (not read: module off or not yet)", nm); continue; }
        const int v = atomic_load(&n_val[i]), env = atomic_load(&n_env[i]), early = atomic_load(&n_early[i]) && !env && v != def;
        red |= early;
        PUT(", %s=%d (%s%s)", nm, v, env ? "env" : v == def ? "policy" : "policy, then the device's capabilities", early ? "; DECIDED BEFORE THE DEVICE" : "");
    }
    PUT("; by family elsewhere: DM_VK_NATIVE_POOL_CACHED (the pools' line), the vis line (scheme, queries)");
    if (g_pol.sim_cls >= 0)
        PUT("; model %s: conditional rendering %s, timestamps %s; NOT modelled: the rewrites' subgroup width (device %u), the front end's other "
            "extensions, geometryShader (programs the tricull census keeps as \"GS kept\" would not build on Mali)", vkn_policy_class_name(g_pol.sim_cls),
            (g_pol.hides & VKN_MODEL_NOCOND) ? "refused" : (&dm_vk_cond_render && dm_vk_cond_render > 0) ? "as the device" : "absent on the device",
            (g_pol.hides & VKN_MODEL_NOTS) ? "refused (value + time 0)" : "as the device", g_pol.sg_real);
#undef PUT
    LOG("%s[vkn] policy: class %s (%s) family %s, %s", red ? RED : "", vkn_policy_class_name(g_pol.cls), g_pol.why, vkn_policy_family_name(g_pol.family), b + 2 * (b[0] == ',' ));
}

void etr_vkn_pol_test_reset(void) {
    pthread_mutex_lock(&g_mu);
    memset(&g_pol, 0, sizeof g_pol); g_pol.sim_cls = -1; g_pol.why = "no device yet";
    atomic_store(&g_ready, 0);
    for (int i = 0; i < VKN_RB_N; i++) { atomic_store(&n_set[i], 0); atomic_store(&n_val[i], 0); atomic_store(&n_env[i], 0); atomic_store(&n_early[i], 0); }
    atomic_fetch_add(&g_gen, 1);
    pthread_mutex_unlock(&g_mu);
}
