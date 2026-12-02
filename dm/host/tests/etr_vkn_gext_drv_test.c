// [ETERNAL route B, roadmap 7.1 / 7.2 3.12] Host test of the driver side of DM_VK_NATIVE_GATHEREXT (dm/host/hle_etr_vkn_gext.c through the
// real vkn_module_create of dm/gfx/vkn/vkn_heap.c on the mock Vulkan):
//   decide   =1 on a device without shaderImageGatherExtended: every module made goes through the lowering (our TAA module: lowered, its
//            gather as four; a module without the capability: as it is); =1 with the feature: nothing runs; =0: nothing; =2 with the
//            feature: lowered anyway; a bad value runs 1
//   words    what vkn_module_rewrite hands the driver has no ImageGatherExtended
//   threads  four threads make modules while the decision is taken (TSan)
// Ends with "etr_vkn_gext_drv_test: N checks, 0 failed" (exit 0). Build + run: etr_vkn_gext_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../hle_etr_vkn_gext.h"
#include "../hle_etr_vkn_gext_spv.h"
#include "../hle_etr_vkn_taalite_spv.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; \
    if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
void vkn_dev_model_hook(vkn_dev *d) { d->feat.shaderImageGatherExtended = VK_FALSE; }   // the device of an old PowerVR driver

static const uint32_t *g_taa; static size_t g_ntaa;
static uint32_t *g_plain; static size_t g_nplain;   // our TAA module without the capability and its gather (a module that needs nothing)
static int has_cap25(const uint32_t *w, size_t n) {
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == 17 && w[i + 1] == 25) return 1; i += c; }
    return 0;
}
static void set_feat(int on) { ((vkn_dev *)(uintptr_t)vkn_device())->feat.shaderImageGatherExtended = on ? VK_TRUE : VK_FALSE; }
static void run(const char *env, int feat, int want_active) {
    if (env) setenv("DM_VK_NATIVE_GATHEREXT", env, 1); else unsetenv("DM_VK_NATIVE_GATHEREXT");
    set_feat(feat); etr_vkn_gext_test_reset();
    VkShaderModule a = vkn_module_create(g_taa, g_ntaa), b = vkn_module_create(g_plain, g_nplain);
    CHECK(a != VK_NULL_HANDLE); CHECK(b != VK_NULL_HANDLE);
    CHECK_EQ(etr_vkn_gext_active(), want_active); CHECK_EQ(etr_vkn_gext_stat("active"), want_active);
    CHECK_EQ(etr_vkn_gext_stat("seen"), want_active ? 2 : 0);
    CHECK_EQ(etr_vkn_gext_stat("lowered"), want_active ? 1 : 0); CHECK_EQ(etr_vkn_gext_stat("gathers"), want_active ? 1 : 0);
    CHECK_EQ(etr_vkn_gext_stat("plain"), want_active ? 1 : 0); CHECK_EQ(etr_vkn_gext_stat("refused"), 0);
    uint32_t *o = NULL; const size_t k = vkn_module_rewrite(g_taa, g_ntaa, &o);
    if (want_active) { CHECK(k > 0 && o != NULL); if (o) CHECK(!has_cap25(o, k)); } else { CHECK_EQ(k, 0); CHECK(o == NULL); }
    free(o);
    etr_vkn_gext_census();
    vkn_module_destroy(a); vkn_module_destroy(b);
}
static void *maker(void *u) {
    (void)u;
    intptr_t bad = 0;   // (counted here, checked by the joiner: the check counters are not shared between threads)
    for (int i = 0; i < 40; i++) { VkShaderModule m = vkn_module_create(i & 1 ? g_plain : g_taa, i & 1 ? g_nplain : g_ntaa); bad += m == VK_NULL_HANDLE; vkn_module_destroy(m); }
    return (void *)bad;
}
static void test_threads(void) {
    setenv("DM_VK_NATIVE_GATHEREXT", "1", 1); set_feat(0); etr_vkn_gext_test_reset();
    pthread_t t[4]; for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, maker, NULL);
    for (int i = 0; i < 4; i++) { void *bad = NULL; pthread_join(t[i], &bad); CHECK_EQ((intptr_t)bad, 0); }
    CHECK_EQ(etr_vkn_gext_stat("seen"), 160); CHECK_EQ(etr_vkn_gext_stat("lowered"), 80); CHECK_EQ(etr_vkn_gext_stat("plain"), 80);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1;
    const vkn_heap_cfg hc = {.mem_cap = 64ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    const vkn_dev *d = vkn_device(); CHECK(d != NULL); if (!d) return 1;
    CHECK_EQ(d->feat.shaderImageGatherExtended, VK_FALSE);
    g_taa = etr_vkn_taalite_words(ETR_TL_TAA, &g_ntaa); CHECK(g_taa != NULL && has_cap25(g_taa, g_ntaa));
    { etr_vkn_gext_stats st; g_nplain = etr_vkn_gext_lower(g_taa, g_ntaa, &g_plain, &st); CHECK(g_nplain > 0 && !has_cap25(g_plain, g_nplain)); }
    run(NULL, 0, 1);    // default 1, no feature: lowered
    run("1", 1, 0);     // the feature: nothing
    run("0", 0, 0);     // off
    run("2", 1, 1);     // everywhere
    run("7", 0, 1);     // a bad value runs 1
    test_threads();
    free(g_plain);
    CHECK_EQ(mk_errors, 0);
    printf("etr_vkn_gext_drv_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
