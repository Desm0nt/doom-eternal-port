// [ETERNAL route B 4.3 27.11] Host test of route B's driver corrections (dm/host/hle_etr_vkn_drv.c) on the mock device with the 4.1 policy
// (hle_etr_vkn_policy.c) and vkn_core.c, one child per case:
//   pure     the four rows of the 4.1 table per class; the colour-output fact of SPIR-V (fragment without outputs, Location output, only
//            FragDepth, SampleMask, a vertex module, junk; the "в" flag writers of vkn_vis: no colour);
//   turnip   driverID 18: every correction off; the creation lock not taken; the colour mask as the key says; bias x1; clears forget nothing;
//   mali     DM_GFX_SIM_GPU=mali: NOOUT on (a writer / a module without colour / no fragment stage -> masks 0, a colour module kept, an
//            unknown module kept + counted), lock off, rebind off (driverID 9), bias x1; DM_GFX_DEPTH_BIAS_X2=1 from the environment -> x2;
//   powervr  DM_GFX_SIM_GPU=powervr: the lock serialises 4 threads (TSan: a plain counter inside), every vkn_drvw_csm / _ccp counted;
//            rebind on (driverID 7): the draw path's forget hook called with the context;
//   stock    the mock's own Qualcomm on Vulkan 1.1 (no driverID: class stock): rebind on, NOOUT off;
//   env      DM_GFX_NOOUT_MASK=0 on the mali model, DM_GFX_PIPE_SERIAL=1 on turnip: the environment wins (source "env");
//   mode 2   decided and logged, nothing applied.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_drvw.h"
#include "../hle_etr_vkn_policy.h"
#include "../hle_etr_vkn_drv.h"
#include "../../gfx/vkn/vkn_vis_flag_frag.inc"
#include "../../gfx/vkn/vkn_vis_flag_chk_frag.inc"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

static int g_mode_t = 1; static uint32_t g_drv;
int etr_vkn_mode(void) { return g_mode_t; }
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *o) {
    vkGetPhysicalDeviceProperties(p, &o->properties);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)o->pNext; s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) ((VkPhysicalDeviceDriverProperties *)s)->driverID = (VkDriverId)g_drv;
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) ((VkPhysicalDeviceSubgroupProperties *)s)->subgroupSize = 64;
    }
}
static int g_forget_n, g_forget_ctx = -1;
void etr_vkn_draw_forget_binds(int ctx) { g_forget_n++; g_forget_ctx = ctx; }

// ---- SPIR-V samples: header + OpEntryPoint (model, id 1, "main") + variables / decorations ----
static size_t spv(uint32_t *w, uint32_t model, int out_loc, int out_builtin) {
    size_t n = 0;
    w[n++] = 0x07230203u; w[n++] = 0x00010300u; w[n++] = 0; w[n++] = 16; w[n++] = 0;
    w[n++] = 5u << 16 | 15; w[n++] = model; w[n++] = 1; w[n++] = 0x6e69616du; w[n++] = 0;   // OpEntryPoint model %1 "main"
    if (out_loc >= 0) { w[n++] = 4u << 16 | 71; w[n++] = 5; w[n++] = 30; w[n++] = (uint32_t)out_loc; }   // OpDecorate %5 Location n
    if (out_builtin >= 0) { w[n++] = 4u << 16 | 71; w[n++] = 6; w[n++] = 11; w[n++] = (uint32_t)out_builtin; }   // OpDecorate %6 BuiltIn b
    w[n++] = 4u << 16 | 59; w[n++] = 3; w[n++] = 7; w[n++] = 1;   // OpVariable %3 %7 Input (not an output)
    if (out_loc >= 0) { w[n++] = 4u << 16 | 59; w[n++] = 3; w[n++] = 5; w[n++] = 3; }   // OpVariable %3 %5 Output
    if (out_builtin >= 0) { w[n++] = 4u << 16 | 59; w[n++] = 3; w[n++] = 6; w[n++] = 3; }
    return n;
}
static void test_pure(void) {
    const int ids[4] = {VKN_RB_NOOUT_MASK, VKN_RB_PIPE_SERIAL, VKN_RB_CLEAR_REBIND, VKN_RB_DEPTH_BIAS_X2};
    const int8_t want[4][VKN_CLS_N] = {{1, 0, 0, 1, 1, 1}, {0, 0, 0, 0, 1, 0}, {-1, 0, 1, 0, -1, 0}, {-1, 0, 0, -1, 0, -1}};
    for (int r = 0; r < 4; r++) for (int c = 0; c < VKN_CLS_N; c++) CHECK_EQ(vkn_policy_rb_def(ids[r], c), want[r][c]);
    CHECK(!strcmp(vkn_policy_rb_row(VKN_RB_NOOUT_MASK)->name, "DM_GFX_NOOUT_MASK")); CHECK(!strcmp(vkn_policy_rb_row(VKN_RB_DEPTH_BIAS_X2)->name, "DM_GFX_DEPTH_BIAS_X2"));
    uint32_t w[64]; size_t n;
    n = spv(w, 4, -1, -1); CHECK_EQ(etr_vkn_drv_spv_noout(w, n), 1);    // fragment, no outputs
    n = spv(w, 4, 0, -1); CHECK_EQ(etr_vkn_drv_spv_noout(w, n), 0);     // a colour output
    n = spv(w, 4, -1, 22); CHECK_EQ(etr_vkn_drv_spv_noout(w, n), 1);    // only FragDepth
    n = spv(w, 4, -1, 20); CHECK_EQ(etr_vkn_drv_spv_noout(w, n), 0);    // SampleMask (kept, as DOS2)
    n = spv(w, 0, 0, -1); CHECK_EQ(etr_vkn_drv_spv_noout(w, n), -1);    // a vertex module
    w[0] = 0x12345678; CHECK_EQ(etr_vkn_drv_spv_noout(w, n), -1); CHECK_EQ(etr_vkn_drv_spv_noout(NULL, 0), -1);
    n = spv(w, 4, -1, -1); w[n++] = 9u << 16 | 59; CHECK_EQ(etr_vkn_drv_spv_noout(w, n), -1);   // an instruction past the end
    CHECK_EQ(etr_vkn_drv_spv_noout(k_vis_flag_spv, sizeof k_vis_flag_spv / 4), 1);   // the "в" flag writers: storage only
    CHECK_EQ(etr_vkn_drv_spv_noout(k_vis_flag_chk_spv, sizeof k_vis_flag_chk_spv / 4), 1);
}

// ---- the runtime ----
static const vkn_dev *dev(uint32_t api, uint32_t driver, const char *sim) {
    mk_api_version = api; g_drv = driver;
    if (sim) setenv("DM_GFX_SIM_GPU", sim, 1); else unsetenv("DM_GFX_SIM_GPU");
    return vkn_device();
}
static VkPipelineColorBlendAttachmentState g_att[3];
static int masked(VkShaderModule fs) {
    for (int i = 0; i < 3; i++) g_att[i].colorWriteMask = 0xf;
    const int r = vkn_drv_pso_noout ? vkn_drv_pso_noout(fs, 3, g_att) : 0;
    for (int i = 0; i < 3; i++) if (g_att[i].colorWriteMask != (r ? 0u : 0xfu)) return -1;
    return r;
}
static VkShaderModule fake(uint64_t h, int model, int loc) { uint32_t w[64]; const size_t n = spv(w, (uint32_t)model, loc, -1); vkn_drv_module_note((VkShaderModule)(uintptr_t)h, w, n); return (VkShaderModule)(uintptr_t)h; }
static void c_turnip(void) {
    CHECK(dev(VK_API_VERSION_1_3, 18, NULL) != NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK(c->resolved); CHECK_EQ(c->noout, 0); CHECK_EQ(c->serial, 0); CHECK_EQ(c->rebind, 0); CHECK_EQ(c->bias_x2, 0);
    CHECK_EQ(masked(fake(0x100, 4, -1)), 0); CHECK_EQ(masked(VK_NULL_HANDLE), 0);
    const int lk = vkn_drvw_lock(); CHECK_EQ(lk, 0); vkn_drvw_unlock(lk);
    CHECK(vkn_drvw_bias() == 1.0f); vkn_drvw_cleared(2); CHECK_EQ(g_forget_n, 0);
    vkn_drv_stats s; vkn_drv_stats_get(&s); CHECK_EQ(s.locked, 0);
    // [5.5f.10 / review 30] noout decided off: the module above was not parsed (no facts: with noout switched on now it is "unknown", kept)
    CHECK_EQ(s.facts_skipped, 1);
    { vkn_drv_cfg on = *c; on.noout = 1; vkn_drv_test_set(&on); CHECK_EQ(masked((VkShaderModule)(uintptr_t)0x100), 0); vkn_drv_stats_get(&s); CHECK_EQ(s.noout_unknown, 1);
      CHECK_EQ(masked(fake(0x101, 4, -1)), 1); vkn_drv_stats_get(&s); CHECK_EQ(s.facts_skipped, 1); }   // (noout on: parsed as before)
}
static void c_mali(void) {
    CHECK(dev(VK_API_VERSION_1_3, 18, "mali") != NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK_EQ(c->family, VKN_FAM_MALI); CHECK_EQ(c->driver_id, 9); CHECK_EQ(c->noout, 1); CHECK_EQ(c->serial, 0); CHECK_EQ(c->rebind, 0); CHECK_EQ(c->bias_x2, 0);
    vkn_drv_module_note((VkShaderModule)(uintptr_t)0x200, k_vis_flag_spv, sizeof k_vis_flag_spv / 4);
    CHECK_EQ(masked((VkShaderModule)(uintptr_t)0x200), 1);   // the "в" writer
    CHECK_EQ(masked(fake(0x201, 4, -1)), 1); CHECK_EQ(masked(VK_NULL_HANDLE), 1);   // no colour output; no fragment stage
    CHECK_EQ(masked(fake(0x202, 4, 1)), 0);   // writes colour
    CHECK_EQ(masked((VkShaderModule)(uintptr_t)0x999), 0);   // never noted: kept
    vkn_drv_module_forget((VkShaderModule)(uintptr_t)0x201); CHECK_EQ(masked((VkShaderModule)(uintptr_t)0x201), 0);
    for (int i = 0; i < 3; i++) { g_att[i].colorWriteMask = 0; }
    CHECK_EQ(vkn_drv_pso_noout((VkShaderModule)(uintptr_t)0x200, 3, g_att), 0);   // nothing written anyway
    for (uint64_t h = 0x1000; h < 0x1000 + 20000; h++) (void)fake(h, (int)(h & 1) * 4, (h & 2) ? 0 : -1);   // the table grows
    CHECK_EQ(masked((VkShaderModule)(uintptr_t)0x1001), 1); CHECK_EQ(masked((VkShaderModule)(uintptr_t)0x1003), 0); CHECK_EQ(masked((VkShaderModule)(uintptr_t)0x1000), 0);
    vkn_drv_stats s; vkn_drv_stats_get(&s); CHECK_EQ(s.noout_masked, 3); CHECK_EQ(s.noout_nofs, 1); CHECK_EQ(s.noout_kept, 2); CHECK_EQ(s.noout_unknown, 3);
    CHECK(vkn_drvw_bias() == 1.0f); vkn_drvw_cleared(1); CHECK_EQ(g_forget_n, 0);
    etr_vkn_drv_census();
}
static void c_mali_env(void) {
    setenv("DM_GFX_DEPTH_BIAS_X2", "1", 1); setenv("DM_GFX_NOOUT_MASK", "0", 1);
    CHECK(dev(VK_API_VERSION_1_3, 18, "mali") != NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK_EQ(c->bias_x2, 1); CHECK_EQ(c->noout, 0); CHECK(c->from_env & VKN_DRV_E_BIAS); CHECK(c->from_env & VKN_DRV_E_NOOUT);
    CHECK(vkn_drvw_bias() == 2.0f); CHECK_EQ(masked(fake(0x300, 4, -1)), 0);
    etr_vkn_pol_census();
}
static long g_plain; static const vkn_dev *g_d;
static void *locker(void *a) {
    (void)a;
    for (int i = 0; i < 300; i++) {
        const int lk = vkn_drvw_lock(); g_plain++; vkn_drvw_unlock(lk);   // (TSan: a race unless the lock is taken)
        VkShaderModule m = VK_NULL_HANDLE; const VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_vis_flag_spv, .pCode = k_vis_flag_spv};
        if (vkn_drvw_csm(g_d->dev, &ci, NULL, &m) == VK_SUCCESS) vkDestroyShaderModule(g_d->dev, m, NULL);
    }
    return NULL;
}
static void c_powervr(void) {
    CHECK((g_d = dev(VK_API_VERSION_1_3, 18, "powervr")) != NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK_EQ(c->family, VKN_FAM_POWERVR); CHECK_EQ(c->serial, 1); CHECK_EQ(c->rebind, 1); CHECK_EQ(c->noout, 1); CHECK_EQ(c->bias_x2, 0);
    pthread_t t[4]; for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, locker, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK_EQ(g_plain, 1200);
    vkn_drv_stats s; vkn_drv_stats_get(&s); CHECK_EQ(s.locked, 2400);
    vkn_drvw_cleared(7); vkn_drvw_cleared(7); CHECK_EQ(g_forget_n, 2); CHECK_EQ(g_forget_ctx, 7);
    vkn_drv_stats_get(&s); CHECK_EQ(s.rebinds, 2);
    etr_vkn_drv_census();
}
static void c_stock(void) {
    CHECK(dev(VK_API_VERSION_1_1, 0, NULL) != NULL);   // the mock's Qualcomm, Vulkan 1.1: class stock
    const vkn_drv_cfg *c = vkn_drv(); CHECK_EQ(c->driver_id, 0); CHECK_EQ(c->rebind, 1);   // (no driverID, class stock by the vendor: the table says 1 - the DOS2 rule over driverID 0 said 0)
    CHECK_EQ(c->noout, 0);
}
static void c_stock_model(void) {
    CHECK(dev(VK_API_VERSION_1_3, 18, "stock") != NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK_EQ(c->driver_id, 8); CHECK_EQ(c->rebind, 1); CHECK_EQ(c->noout, 0); CHECK_EQ(c->serial, 0);
    vkn_drvw_cleared(3); CHECK_EQ(g_forget_n, 1); CHECK_EQ(g_forget_ctx, 3);
}
static void c_env_serial(void) {
    setenv("DM_GFX_PIPE_SERIAL", "1", 1);
    CHECK(dev(VK_API_VERSION_1_3, 18, NULL) != NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK_EQ(c->serial, 1); CHECK(c->from_env & VKN_DRV_E_SERIAL);
    const int lk = vkn_drvw_lock(); CHECK_EQ(lk, 1); vkn_drvw_unlock(lk);
}
static void c_mode2(void) {
    g_mode_t = 2;
    CHECK(dev(VK_API_VERSION_1_3, 18, "powervr") != NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK(c->resolved); CHECK_EQ(c->serial, 0); CHECK_EQ(c->noout, 0); CHECK_EQ(c->rebind, 0);
    const int lk = vkn_drvw_lock(); CHECK_EQ(lk, 0); vkn_drvw_unlock(lk);
}
static void c_before(void) {   // before the device: nothing changes, nothing latched
    mk_dev_on = 0; CHECK(vkn_device() == NULL);
    const vkn_drv_cfg *c = vkn_drv(); CHECK_EQ(c->resolved, 0); CHECK_EQ(c->serial, 0);
    mk_dev_on = 1; CHECK(dev(VK_API_VERSION_1_3, 18, "powervr") != NULL); CHECK_EQ(vkn_drv()->serial, 1);
}

static int run_child(void (*fn)(void), const char *name) {
    fflush(stdout);
    const pid_t pid = fork();
    if (!pid) { g_checks = g_fails = 0; fn(); printf("  %s: %d checks, %d failed\n", name, g_checks, g_fails); fflush(stdout); _exit(g_fails ? 1 : 0); }
    int st = 0; waitpid(pid, &st, 0);
    const int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (!ok) printf("FAIL child %s (status %d)\n", name, st);
    return ok ? 0 : 1;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_pure();
    int bad = 0;
    bad += run_child(c_turnip, "turnip"); bad += run_child(c_mali, "model mali"); bad += run_child(c_mali_env, "mali + env"); bad += run_child(c_powervr, "model powervr");
    bad += run_child(c_stock, "Vulkan 1.1 Qualcomm"); bad += run_child(c_stock_model, "model stock"); bad += run_child(c_env_serial, "env serial");
    bad += run_child(c_mode2, "mode 2"); bad += run_child(c_before, "before the device");
    printf("etr_vkn_drv_test: pure %d checks, %d failed; children failed %d -> %s\n", g_checks, g_fails, bad, g_fails || bad ? "FAILED" : "ok");
    return g_fails || bad ? 1 : 0;
}
