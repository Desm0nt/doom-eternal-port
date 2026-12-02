// [ETERNAL route B 4.1 27.11] Host test of the family policy: vkn_policy.h's class rule and table (pure), and hle_etr_vkn_policy.c on the
// mock device through vkn_core.c's first fill (the hook): each class decides its own column, the
// DM_GFX_SIM_GPU models hide what the class lacks from the backend's view of the device (mode 1 only), the model reports its
// class's driverID, mode 0 changes nothing, a reader before the device is noted. Each device case in its own child (the device is filled once).
// Links: this file, dm/host/hle_etr_vkn_policy.c, dm/gfx/vkn/vkn_core.c (etr_vkn_test.sh).
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../../gfx/vkn/vkn.h"
#include "../hle_etr_vkn_policy.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// ---- the front end / the rest of the host, as this test needs them
static int g_mode_t = 1; static uint32_t g_drv, g_sg = 64;
int etr_vkn_mode(void) { return g_mode_t; }
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *o) {
    vkGetPhysicalDeviceProperties(p, &o->properties);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)o->pNext; s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) ((VkPhysicalDeviceDriverProperties *)s)->driverID = (VkDriverId)g_drv;
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) ((VkPhysicalDeviceSubgroupProperties *)s)->subgroupSize = g_sg;
    }
}

// ================================================================ pure: vkn_policy.h
static void test_pure(void) {
    const uint32_t v12 = VK_API_VERSION_1_2, v13 = VK_API_VERSION_1_3, v11 = VK_API_VERSION_1_1;
    const char *why = NULL;
    CHECK_EQ(vkn_policy_class_of(0x5143, v13, 18, &why), VKN_CLS_TURNIP); CHECK(why && strstr(why, "Turnip"));
    CHECK_EQ(vkn_policy_class_of(0x5143, v13, 8, NULL), VKN_CLS_QCOM);
    CHECK_EQ(vkn_policy_class_of(0x13B5, v13, 9, NULL), VKN_CLS_MALI);
    CHECK_EQ(vkn_policy_class_of(0x13B5, v13, 20, NULL), VKN_CLS_MALI);
    CHECK_EQ(vkn_policy_class_of(0x1010, v13, 7, NULL), VKN_CLS_POWERVR);
    CHECK_EQ(vkn_policy_class_of(0x1010, v13, 25, NULL), VKN_CLS_POWERVR);
    CHECK_EQ(vkn_policy_class_of(0x144D, v13, 21, NULL), VKN_CLS_XCLIPSE);
    CHECK_EQ(vkn_policy_class_of(0x144D, v13, 3, NULL), VKN_CLS_XCLIPSE);     // RADV-Xclipse (KB XCL)
    CHECK_EQ(vkn_policy_class_of(0x1002, v13, 3, NULL), VKN_CLS_UNKNOWN);     // RADV elsewhere
    // LDPlayer: vendor 0x5143 "Adreno (TM) 750", api 1.3, the host's driverID -> unknown (the old vendor / name rule said Adreno)
    CHECK_EQ(vkn_policy_class_of(0x5143, v13, 4, &why), VKN_CLS_UNKNOWN); CHECK(why && strstr(why, "LDPlayer"));
    CHECK_EQ(vkn_policy_family_from(0x5143, "Adreno (TM) 750", NULL), VKN_FAM_ADRENO);
    CHECK_EQ(vkn_policy_class_family(VKN_CLS_UNKNOWN, 0x5143), VKN_FAM_OTHER);
    CHECK_EQ(vkn_policy_class_family(VKN_CLS_UNKNOWN, 0x19E5), VKN_FAM_MALEOON);
    // Vulkan 1.1 drivers (no driverID): the vendor's own; driverID 0 on 1.2+: unknown
    CHECK_EQ(vkn_policy_class_of(0x5143, v11, 0, NULL), VKN_CLS_QCOM);
    CHECK_EQ(vkn_policy_class_of(0x13B5, v11, 0, NULL), VKN_CLS_MALI);
    CHECK_EQ(vkn_policy_class_of(0x1010, v11, 0, NULL), VKN_CLS_POWERVR);
    CHECK_EQ(vkn_policy_class_of(0x144D, v11, 0, NULL), VKN_CLS_XCLIPSE);
    CHECK_EQ(vkn_policy_class_of(0x10DE, v11, 0, NULL), VKN_CLS_UNKNOWN);
    CHECK_EQ(vkn_policy_class_of(0x5143, v12, 0, NULL), VKN_CLS_UNKNOWN);
    // DM_GFX_SIM_GPU tokens
    CHECK_EQ(vkn_policy_sim_class(NULL), -1); CHECK_EQ(vkn_policy_sim_class(""), -1); CHECK_EQ(vkn_policy_sim_class("nobc"), -1);
    CHECK_EQ(vkn_policy_sim_class("mali"), VKN_CLS_MALI); CHECK_EQ(vkn_policy_sim_class("family-mali,nobc"), VKN_CLS_MALI);
    CHECK_EQ(vkn_policy_sim_class("powervr"), VKN_CLS_POWERVR); CHECK_EQ(vkn_policy_sim_class("pvr"), VKN_CLS_POWERVR);
    CHECK_EQ(vkn_policy_sim_class("xclipse"), VKN_CLS_XCLIPSE); CHECK_EQ(vkn_policy_sim_class("stock"), VKN_CLS_QCOM);
    CHECK_EQ(vkn_policy_sim_class("qcom"), VKN_CLS_QCOM); CHECK_EQ(vkn_policy_sim_class("turnip"), VKN_CLS_TURNIP);
    CHECK_EQ(vkn_policy_sim_class("stock+mali"), VKN_CLS_MALI);   // the family precedence first
    CHECK_EQ(vkn_policy_sim_class("malix"), -1);
    // what the backend acts on
    int fam = -1; uint32_t drv = 99;
    CHECK_EQ(vkn_policy_effective(0x5143, v13, 18, "stock", &fam, &drv), VKN_CLS_QCOM); CHECK_EQ(fam, VKN_FAM_ADRENO); CHECK_EQ(drv, 8);
    CHECK_EQ(vkn_policy_effective(0x5143, v13, 18, "mali", &fam, &drv), VKN_CLS_MALI); CHECK_EQ(fam, VKN_FAM_MALI); CHECK_EQ(drv, 9);
    CHECK_EQ(vkn_policy_effective(0x5143, v13, 18, "powervr", &fam, &drv), VKN_CLS_POWERVR); CHECK_EQ(fam, VKN_FAM_POWERVR); CHECK_EQ(drv, 7);
    CHECK_EQ(vkn_policy_effective(0x5143, v13, 18, "xclipse", &fam, &drv), VKN_CLS_XCLIPSE); CHECK_EQ(fam, VKN_FAM_XCLIPSE); CHECK_EQ(drv, 21);
    CHECK_EQ(vkn_policy_effective(0x5143, v13, 18, NULL, &fam, &drv), VKN_CLS_TURNIP); CHECK_EQ(fam, VKN_FAM_ADRENO); CHECK_EQ(drv, 18);
    CHECK_EQ(vkn_policy_effective(0x5143, v13, 4, NULL, &fam, &drv), VKN_CLS_UNKNOWN); CHECK_EQ(fam, VKN_FAM_OTHER); CHECK_EQ(drv, 4);
    // the generation inside a class (the name is read only there)
    CHECK_EQ(vkn_policy_adreno_model("Adreno (TM) 750"), 750); CHECK_EQ(vkn_policy_adreno_model("Turnip Adreno (TM) 618"), 618);
    CHECK_EQ(vkn_policy_adreno_model("Adreno X1-85"), 0); CHECK_EQ(vkn_policy_adreno_model("Mali-G720"), 0);
    CHECK_EQ(vkn_policy_mali_gen("Mali-G720-Immortalis MC12"), 5); CHECK_EQ(vkn_policy_mali_gen("Mali-G925-Immortalis MC12"), 5);
    CHECK_EQ(vkn_policy_mali_gen("Mali-G78 MP14"), 4); CHECK_EQ(vkn_policy_mali_gen("Mali-G57 MC2"), 4); CHECK_EQ(vkn_policy_mali_gen("Mali-G715"), 4);
    CHECK_EQ(vkn_policy_mali_gen("Adreno (TM) 750"), 0);
    // the translator rewrites' fault (the real device): stock / Turnip / an Adreno name on an unknown driver, 740-799 only
    CHECK_EQ(vkn_policy_rewrite_fault(VKN_CLS_QCOM, 0x5143, "Adreno (TM) 740"), 1); CHECK_EQ(vkn_policy_rewrite_fault(VKN_CLS_QCOM, 0x5143, "Adreno (TM) 730"), 0);
    CHECK_EQ(vkn_policy_rewrite_fault(VKN_CLS_QCOM, 0x5143, "Adreno (TM) 830"), 0); CHECK_EQ(vkn_policy_rewrite_fault(VKN_CLS_TURNIP, 0x5143, "Adreno (TM) 750"), 1);
    CHECK_EQ(vkn_policy_rewrite_fault(VKN_CLS_UNKNOWN, 0x5143, "Adreno (TM) 750"), 1); CHECK_EQ(vkn_policy_rewrite_fault(VKN_CLS_MALI, 0x13B5, "Mali-G720"), 0);
    CHECK_EQ(vkn_policy_rewrite_fault(VKN_CLS_UNKNOWN, 0x10DE, "Adreno (TM) 750"), 0);
    // the table: every row named, its defaults per class (columns: unknown, turnip, stock, mali, powervr, xclipse)
    for (int i = 0; i < VKN_RB_N; i++) { const vkn_rb_row *r = vkn_policy_rb_row(i); CHECK(r && r->name && !strncmp(r->name, "DM_", 3) && r->why && *r->why); }
    CHECK(vkn_policy_rb_row(VKN_RB_N) == NULL); CHECK(vkn_policy_rb_row(-1) == NULL);
    static const int vis[VKN_CLS_N] = {0, 3, 0, 3, 0, 1}, cpuq[VKN_CLS_N] = {1, 1, 0, 1, 0, 1};   // [2.2 27.11] Mali "в" (the counter)
    for (int c = 0; c < VKN_CLS_N; c++) {
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_VIS, c), vis[c]); CHECK_EQ(vkn_policy_rb_def(VKN_RB_VIS_CPUQ, c), cpuq[c]);
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_PLAN, c), 1); CHECK_EQ(vkn_policy_rb_def(VKN_RB_TRICULL, c), 1); CHECK_EQ(vkn_policy_rb_def(VKN_RB_WIDEBALLOT, c), 3);   /* [4.2 28.11] */
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_SH, c), 1); CHECK_EQ(vkn_policy_rb_def(VKN_RB_WARP32_LIST, c), 0); CHECK_EQ(vkn_policy_rb_def(VKN_RB_POOL_EXPORT, c), 1);
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_NONVN_KIND, c), 0); CHECK_EQ(vkn_policy_rb_def(VKN_RB_WARM_JOBS, c), 2); CHECK_EQ(vkn_policy_rb_def(VKN_RB_PC16, c), 1);
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_DRAWFAST, c), 1); CHECK_EQ(vkn_policy_rb_def(VKN_RB_GPU_FLOOR, c), -1); CHECK_EQ(vkn_policy_rb_def(VKN_RB_SHCACHE, c), 0);   // [4.6] off since 2.12 (s65, Р10)
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_SHADOWAREA, c), 1);   // [4.1 29.11]
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_VSLITE, c), 1);       // [5.4b 30.11] exact on every class
        CHECK_EQ(vkn_policy_rb_def(VKN_RB_ONCHIP, c), 1);       // [5.3а 30.11] exact on every class (needs the device's STORE_OP_NONE)
    }
    CHECK_EQ(vkn_policy_rb_same(VKN_RB_ONCHIP), 1);
    CHECK_EQ(vkn_policy_rb_same(VKN_RB_VIS), 0); CHECK_EQ(vkn_policy_rb_same(VKN_RB_VIS_CPUQ), 0); CHECK_EQ(vkn_policy_rb_same(VKN_RB_PLAN), 1);
    // the models: what each class lacks
    CHECK_EQ(vkn_policy_model_hides(VKN_CLS_TURNIP), 0); CHECK_EQ(vkn_policy_model_hides(VKN_CLS_QCOM), 0); CHECK_EQ(vkn_policy_model_hides(VKN_CLS_UNKNOWN), 0);
    CHECK_EQ(vkn_policy_model_hides(VKN_CLS_MALI), VKN_MODEL_NOBC | VKN_MODEL_NOCOND | VKN_MODEL_NOFILLMODE);
    CHECK(vkn_policy_model_hides(VKN_CLS_POWERVR) & VKN_MODEL_NOTS); CHECK(vkn_policy_model_hides(VKN_CLS_POWERVR) & VKN_MODEL_NOANISO);
    CHECK_EQ(vkn_policy_model_hides(VKN_CLS_XCLIPSE), VKN_MODEL_NOBC);
    CHECK_EQ(vkn_policy_model_subgroup(VKN_CLS_MALI), 16); CHECK_EQ(vkn_policy_model_subgroup(VKN_CLS_TURNIP), 0);
    // [7.1/7.2 3.12] the gather-extended row (exact, 1 everywhere) and the a6xx model (the owner's Adreno 618: gpuinfo 52624 / 53705)
    for (int c = 0; c < VKN_CLS_N; c++) CHECK_EQ(vkn_policy_rb_def(VKN_RB_GATHEREXT, c), 1);
    CHECK(!strcmp(vkn_policy_rb_row(VKN_RB_GATHEREXT)->name, "DM_VK_NATIVE_GATHEREXT"));
    CHECK_EQ(vkn_policy_sim_a6xx("a6xx"), 1); CHECK_EQ(vkn_policy_sim_a6xx("stock,a618"), 1); CHECK_EQ(vkn_policy_sim_a6xx("adreno6xx"), 1);
    CHECK_EQ(vkn_policy_sim_a6xx("mali"), 0); CHECK_EQ(vkn_policy_sim_a6xx("a6"), 0); CHECK_EQ(vkn_policy_sim_a6xx(NULL), 0);
    CHECK_EQ(vkn_policy_sim_class("a6xx"), -1); CHECK_EQ(vkn_policy_sim_class("stock,a6xx"), VKN_CLS_QCOM);   // (a6xx alone: the device's class)
    { const vkn_a6xx_limits t = vkn_policy_a6xx_limits(VKN_CLS_TURNIP), q = vkn_policy_a6xx_limits(VKN_CLS_QCOM);
      CHECK_EQ(t.sets, 4); CHECK_EQ(t.dyn_ubo, 16); CHECK_EQ(t.dyn_ssbo, 8); CHECK_EQ(t.push, 256); CHECK_EQ(t.shared, 32768);
      CHECK_EQ(q.sets, 4); CHECK_EQ(q.dyn_ubo, 32); CHECK_EQ(q.dyn_ssbo, 16); CHECK_EQ(q.push, 128); CHECK_EQ(q.shared, 32768); }
    CHECK_EQ(vkn_policy_a6xx_hides(VKN_CLS_QCOM), VKN_MODEL_NOCOND | VKN_MODEL_NOBC); CHECK_EQ(vkn_policy_a6xx_hides(VKN_CLS_TURNIP), 0);
    CHECK_EQ(VKN_RB_SETS_MAX, 4);
}

// ================================================================ the runtime on the mock device (one child per case)
static const vkn_dev *dev(uint32_t api, uint32_t driver, const char *sim) {
    mk_api_version = api; g_drv = driver; mk_feat_vis = 1;
    if (sim) setenv("DM_GFX_SIM_GPU", sim, 1); else unsetenv("DM_GFX_SIM_GPU");
    return vkn_device();
}
static void c_turnip(void) {
    unsetenv("DM_VK_NATIVE_TRICULL"); g_sg = 128;
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, NULL); CHECK(d != NULL);
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->resolved, 1); CHECK_EQ(p->cls, VKN_CLS_TURNIP); CHECK_EQ(p->real_cls, VKN_CLS_TURNIP); CHECK_EQ(p->sim_cls, -1);
    CHECK_EQ(p->family, VKN_FAM_ADRENO); CHECK_EQ(p->driver, 18); CHECK_EQ(p->hides, 0); CHECK_EQ(p->sg, 128); CHECK_EQ(p->sg_real, 128);
    CHECK_EQ(d->feat.fillModeNonSolid, VK_TRUE); CHECK_EQ(d->feat.samplerAnisotropy, VK_TRUE); CHECK_EQ(d->feat.occlusionQueryPrecise, VK_TRUE);
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS), 3); CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS_CPUQ), 1);
    CHECK_EQ(etr_vkn_pol_int(VKN_RB_TRICULL, "DM_VK_NATIVE_TRICULL", 7), 1);   // the table's, not the reader's fallback
    setenv("DM_VK_NATIVE_TRICULL", "0", 1); CHECK_EQ(etr_vkn_pol_int(VKN_RB_TRICULL, "DM_VK_NATIVE_TRICULL", 1), 0);
    setenv("DM_VK_NATIVE_TRICULL", "0x2", 1); CHECK_EQ(etr_vkn_pol_env(VKN_RB_TRICULL), 2);   // strtol base 0, as the readers' env_int
    CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOCOND), 0); CHECK_EQ(etr_vkn_pol_subgroup(), 128);
    etr_vkn_pol_note(VKN_RB_VIS, 3, 0); etr_vkn_pol_census(); etr_vkn_pol_census();   // (the second: nothing new, no line)
}
static void c_sim_mali(void) {
    g_sg = 128;
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "mali");
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_MALI); CHECK_EQ(p->real_cls, VKN_CLS_TURNIP); CHECK_EQ(p->sim_cls, VKN_CLS_MALI); CHECK_EQ(p->family, VKN_FAM_MALI);
    CHECK_EQ(p->driver, 9); CHECK_EQ(p->driver_real, 18); CHECK(strstr(p->why, "SIM") != NULL);
    CHECK_EQ(p->hides, VKN_MODEL_NOBC | VKN_MODEL_NOCOND | VKN_MODEL_NOFILLMODE);
    CHECK_EQ(d->feat.fillModeNonSolid, VK_FALSE); CHECK_EQ(d->feat.textureCompressionBC, VK_FALSE);
    CHECK_EQ(d->feat.samplerAnisotropy, VK_TRUE); CHECK_EQ(d->feat.occlusionQueryPrecise, VK_TRUE);   // what Mali has stays
    CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOCOND), 1); CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOTS), 0);
    CHECK_EQ(etr_vkn_pol_subgroup(), 16); CHECK_EQ(p->sg_real, 128);   // decisions see 16 (warp32 list off), the rewrites keep the device's width
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS), 3); CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS_CPUQ), 1);   // [2.2 27.11] "в" through the counter
    etr_vkn_pol_census();
}
static void c_sim_powervr(void) {
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "powervr");
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_POWERVR); CHECK_EQ(p->driver, 7);
    CHECK_EQ(d->feat.samplerAnisotropy, VK_FALSE); CHECK_EQ(d->feat.occlusionQueryPrecise, VK_FALSE); CHECK_EQ(d->feat.fillModeNonSolid, VK_FALSE);
    CHECK_EQ(d->feat.depthBiasClamp, VK_TRUE);
    CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOTS), 1); CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOCOND), 1); CHECK_EQ(etr_vkn_pol_subgroup(), 128);
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS_CPUQ), 0);
    etr_vkn_pol_census();
}
static void c_sim_ubdyn8(void) {   // [ubo 29.11] the ubdyn8 token: the layouts see 8 dynamic uniform buffers; "mali" alone keeps the device's
    mk_dyn_limit = 16;
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "mali,ubdyn8");
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_MALI); CHECK_EQ(p->hides, VKN_MODEL_NOBC | VKN_MODEL_NOCOND | VKN_MODEL_NOFILLMODE | VKN_MODEL_UBDYN8);
    CHECK_EQ(d->props.limits.maxDescriptorSetUniformBuffersDynamic, 8);
    etr_vkn_pol_census();
}
static void c_sim_mali16(void) { mk_dyn_limit = 16; const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "mali"); CHECK_EQ(d->props.limits.maxDescriptorSetUniformBuffersDynamic, 16); CHECK_EQ(etr_vkn_pol_info()->hides & VKN_MODEL_UBDYN8, 0); }
static void c_sim_stock(void) {
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "stock"); (void)d;
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_QCOM); CHECK_EQ(p->driver, 8); CHECK_EQ(p->hides, 0); CHECK_EQ(etr_vkn_pol_subgroup(), 64);
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS), 0); CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS_CPUQ), 0);
    etr_vkn_pol_census();
}
static void c_sim_a6xx(void) {   // [7.1 3.12] Turnip with the A618's limits: the class stays (turnip), limits only lowered
    mk_dyn_limit = 32;
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "a6xx");
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_TURNIP); CHECK_EQ(p->sim_cls, -1); CHECK_EQ(p->hides, VKN_MODEL_A6XX);
    const VkPhysicalDeviceLimits *L = &d->props.limits;
    CHECK(L->maxBoundDescriptorSets <= 4); CHECK_EQ(L->maxDescriptorSetUniformBuffersDynamic, 16); CHECK(L->maxDescriptorSetStorageBuffersDynamic <= 8);
    CHECK(L->maxPushConstantsSize <= 256); CHECK(L->maxComputeSharedMemorySize <= 32768);
    CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOCOND), 0);
    etr_vkn_pol_census();
}
static void c_sim_stock_a6xx(void) {   // [7.1 3.12] stock A618 (512.502): + no conditional rendering, no BC, push 128
    mk_dyn_limit = 64;
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "stock,a6xx");
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_QCOM); CHECK_EQ(p->hides, VKN_MODEL_A6XX | VKN_MODEL_NOCOND | VKN_MODEL_NOBC);
    CHECK_EQ(d->props.limits.maxDescriptorSetUniformBuffersDynamic, 32); CHECK(d->props.limits.maxPushConstantsSize <= 128);
    CHECK_EQ(d->feat.textureCompressionBC, VK_FALSE); CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOCOND), 1); CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOBC), 1);
    etr_vkn_pol_census();
}
static void c_sim_xclipse(void) {
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "xclipse");
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_XCLIPSE); CHECK_EQ(p->driver, 21); CHECK_EQ(p->hides, VKN_MODEL_NOBC); CHECK_EQ(d->feat.fillModeNonSolid, VK_TRUE);
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS), 1);
}
static void c_ldplayer(void) {   // the mock is vendor 0x5143 (an Adreno), the driverID the host's (NVIDIA 4)
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 4, NULL); (void)d;
    const etr_vkn_pol *p = etr_vkn_pol_info();
    CHECK_EQ(p->cls, VKN_CLS_UNKNOWN); CHECK_EQ(p->family, VKN_FAM_OTHER); CHECK_EQ(p->driver, 4);
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS), 0); CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS_CPUQ), 1);
    etr_vkn_pol_census();
}
static void c_api11(void) {   // a Vulkan 1.1 driver of vendor 0x5143: Qualcomm's own
    dev(VK_API_VERSION_1_1, 0, NULL);
    CHECK_EQ(etr_vkn_pol_info()->cls, VKN_CLS_QCOM); CHECK_EQ(etr_vkn_pol_info()->driver, 0); CHECK_EQ(etr_vkn_pol_info()->sg_real, 64);
}
static void c_mode2(void) {   // alongside: decided, the model's choices visible, the device's view untouched
    g_mode_t = 2;
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "mali");
    CHECK_EQ(etr_vkn_pol_info()->resolved, 1); CHECK_EQ(etr_vkn_pol_info()->cls, VKN_CLS_MALI); CHECK_EQ(etr_vkn_pol_info()->hides, 0);
    CHECK_EQ(d->feat.fillModeNonSolid, VK_TRUE); CHECK_EQ(etr_vkn_pol_lacks(VKN_MODEL_NOCOND), 0);
}
static void c_mode0(void) {   // the old path: nothing decided, nothing hidden
    g_mode_t = 0;
    const vkn_dev *d = dev(VK_API_VERSION_1_3, 18, "mali");
    CHECK_EQ(etr_vkn_pol_info()->resolved, 0); CHECK_EQ(d->feat.fillModeNonSolid, VK_TRUE);
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_PLAN), 1); CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS), 0);
    etr_vkn_pol_census();   // (not resolved: no line)
}
static void c_early(void) {   // a reader before the device: the common default, or the "unknown" column noted
    unsetenv("DM_VK_NATIVE_VIS");
    mk_dev_on = 0; CHECK(vkn_device() == NULL); CHECK_EQ(etr_vkn_pol_info()->resolved, 0);
    CHECK_EQ(etr_vkn_pol_env(VKN_RB_PLAN), 1); CHECK_EQ(etr_vkn_pol_env(VKN_RB_VIS), 0);
    mk_dev_on = 1; dev(VK_API_VERSION_1_3, 18, NULL);
    CHECK_EQ(etr_vkn_pol_def(VKN_RB_VIS), 3);
    etr_vkn_pol_census();   // (red: VIS decided before the device as 0, the class says 3)
}
static void *t_reader(void *a) {
    (void)a;
    for (int i = 0; i < 2000; i++) { (void)etr_vkn_pol_def(i % VKN_RB_N); (void)etr_vkn_pol_info()->cls; (void)etr_vkn_pol_lacks(VKN_MODEL_NOBC); if (!(i % 100)) (void)vkn_device(); }
    return NULL;
}
static void c_threads(void) {   // TSan: the fill (hook) against readers on other threads
    mk_api_version = VK_API_VERSION_1_3; g_drv = 18; setenv("DM_GFX_SIM_GPU", "mali", 1);
    pthread_t t[4]; for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, t_reader, NULL);
    (void)vkn_device();
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK_EQ(etr_vkn_pol_info()->cls, VKN_CLS_MALI);
}

static int run_child(void (*fn)(void), const char *name) {
    fflush(stdout); fflush(stderr);
    const pid_t p = fork();
    if (!p) { g_checks = g_fails = 0; fn(); printf("%s: %d checks, %d failed\n", name, g_checks, g_fails); fflush(stdout); _exit(g_fails ? 1 : 0); }
    int st = 0; waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1;
}
int main(void) {
    test_pure();
    int bad = 0;
    bad += run_child(c_turnip, "turnip"); bad += run_child(c_sim_mali, "model mali"); bad += run_child(c_sim_powervr, "model powervr");
    bad += run_child(c_sim_stock, "model stock"); bad += run_child(c_sim_ubdyn8, "model mali,ubdyn8"); bad += run_child(c_sim_mali16, "model mali, 16 dynamic"); bad += run_child(c_sim_xclipse, "model xclipse"); bad += run_child(c_ldplayer, "emulator driver"); bad += run_child(c_sim_a6xx, "model a6xx"); bad += run_child(c_sim_stock_a6xx, "model stock,a6xx");
    bad += run_child(c_api11, "Vulkan 1.1 driver"); bad += run_child(c_mode2, "mode 2"); bad += run_child(c_mode0, "mode 0");
    bad += run_child(c_early, "reader before the device"); bad += run_child(c_threads, "threads");
    printf("etr_vkn_policy_test: pure %d checks, %d failed; children failed %d -> %s\n", g_checks, g_fails, bad, g_fails || bad ? "FAILED" : "ok");
    return g_fails || bad ? 1 : 0;
}
