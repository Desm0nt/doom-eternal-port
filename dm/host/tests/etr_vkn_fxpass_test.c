// [ETERNAL route B, step 5.8, 2.12] Host test of hle_etr_vkn_fxpass.c alone (the pass layer is stubbed here: its stats are what the test
// sets): the switch at install (1 default, 2, 0, junk -> 1), the census of the ending draws from 4 threads at once (every count exact, the
// same key in other contexts / categories apart), the full table (lost counted, nothing overwritten), the 10 s line (top keys by the last
// 10 s, the context with the most ends and its reasons). Plain, ASan, TSan (etr_vkn_test.sh).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle_etr_vkn_fxpass.h"
#include "../../gfx/vkn/vkn_rpass.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; \
    if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

// ---- the pass layer, stubbed ----
static int s_mode = 1; static vkn_rp_stats s_st;
void vkn_rp_fxpass_set(int mode) { s_mode = mode < 0 || mode > 2 ? 1 : mode; }
int vkn_rp_fxpass(void) { return s_mode; }
int vkn_rp_depth_general(void) { return 1; }
void vkn_rp_stats_get(vkn_rp_stats *s) { *s = s_st; }
const char *const vkn_rp_why_name[VKN_RP_WHY_N] = {"set change", "end of recording", "barrier", "dispatch", "copy / fill", "query / condition",
                                                   "wait", "other outside call", "area grow", "clear-only", "store rule"};

static const char *const k_ctx[13] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES", "OPAQUE",
                                      "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
enum { NT = 4, PER = 5000 };
static void *worker(void *p) {
    const int t = (int)(intptr_t)p;
    for (int i = 0; i < PER; i++) {
        etr_vkn_fx_key(0xa15fdbdb5a6a644aull, 10, VKN_RP_FX_Z_S);                 // every thread: the same key
        etr_vkn_fx_key(0x1000 + (uint64_t)t, 10, i & 1 ? VKN_RP_FX_RO_S : VKN_RP_FX_Z_Z);   // a key of its own, two categories
    }
    return NULL;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    // the switch
    unsetenv("DM_VK_NATIVE_FXPASS"); CHECK_EQ(etr_vkn_fx_install(), 1);
    setenv("DM_VK_NATIVE_FXPASS", "2", 1); CHECK_EQ(etr_vkn_fx_install(), 2);
    setenv("DM_VK_NATIVE_FXPASS", "0", 1); CHECK_EQ(etr_vkn_fx_install(), 0);
    setenv("DM_VK_NATIVE_FXPASS", "7", 1); CHECK_EQ(etr_vkn_fx_install(), 1);
    unsetenv("DM_VK_NATIVE_FXPASS"); CHECK_EQ(etr_vkn_fx_install(), 1);
    // the census of the ending draws, 4 threads
    etr_vkn_fx_census(0, k_ctx, 13);   // (the first call takes the base)
    pthread_t th[NT];
    for (int t = 0; t < NT; t++) CHECK_EQ(pthread_create(&th[t], NULL, worker, (void *)(intptr_t)t), 0);
    for (int t = 0; t < NT; t++) pthread_join(th[t], NULL);
    CHECK_EQ(etr_vkn_fx_key_count(0xa15fdbdb5a6a644aull, 10, VKN_RP_FX_Z_S), NT * PER);
    CHECK_EQ(etr_vkn_fx_key_count(0xa15fdbdb5a6a644aull, 10, VKN_RP_FX_Z_Z), 0);   // another category: apart
    CHECK_EQ(etr_vkn_fx_key_count(0xa15fdbdb5a6a644aull, 9, VKN_RP_FX_Z_S), 0);    // another context: apart
    for (int t = 0; t < NT; t++) { CHECK_EQ(etr_vkn_fx_key_count(0x1000 + (uint64_t)t, 10, VKN_RP_FX_RO_S), PER / 2); CHECK_EQ(etr_vkn_fx_key_count(0x1000 + (uint64_t)t, 10, VKN_RP_FX_Z_Z), PER / 2); }
    CHECK_EQ(etr_vkn_fx_keys_lost(), 0);
    etr_vkn_fx_key(1, 10, -1); etr_vkn_fx_key(1, 10, VKN_RP_FX_N); CHECK_EQ(etr_vkn_fx_key_count(1, 10, 0), 0);   // (no category: nothing)
    // the 10 s line: 100 frames, EMISSIVE_BLEND's ends
    s_st.begins = 2400; s_st.ends = 2400;
    s_st.fx_why[VKN_RP_WHY_BARRIER][10] = 1500; s_st.fx_why[VKN_RP_WHY_SET][10] = 100; s_st.fx_why[VKN_RP_WHY_SET][7] = 400;
    s_st.fx_end[VKN_RP_FX_Z_S][10] = 1000; s_st.fx_end[VKN_RP_FX_RO_S][10] = 400; s_st.fx_end[VKN_RP_FX_COL][7] = 30;
    s_st.fx_kept_fb = 0; s_st.fx_rw[1] = 1000;
    etr_vkn_fx_census(100, k_ctx, 13);
    // the full table: lost counted, the keys in it keep counting
    for (uint64_t k = 0; k < 300; k++) etr_vkn_fx_key(0x900000 + k, 5, VKN_RP_FX_COL);
    CHECK(etr_vkn_fx_keys_lost() > 0);
    CHECK_EQ(etr_vkn_fx_key_count(0xa15fdbdb5a6a644aull, 10, VKN_RP_FX_Z_S), NT * PER);
    etr_vkn_fx_key(0xa15fdbdb5a6a644aull, 10, VKN_RP_FX_Z_S); CHECK_EQ(etr_vkn_fx_key_count(0xa15fdbdb5a6a644aull, 10, VKN_RP_FX_Z_S), NT * PER + 1);
    s_st.ends += 10; etr_vkn_fx_census(110, k_ctx, 13);
    if (g_fails) { printf("etr_vkn_fxpass_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_fxpass_test: %d checks passed\n", g_checks);
    return 0;
}
