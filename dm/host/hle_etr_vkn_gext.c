// [ETERNAL route B, roadmap 7.1 / 7.2 3.12] DM_VK_NATIVE_GATHEREXT: the driver side (the switch, the device decision, counts, census).
// Interface and rules: hle_etr_vkn_gext.h; the rewrite: hle_etr_vkn_gext_spv.c.
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_policy.h"
#include "hle_etr_vkn_gext.h"
#include "hle_etr_vkn_gext_spv.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
#pragma weak etr_vkn_mode

static atomic_int g_state;   // 0 = not decided, 1 = decided off, 2 = decided on
static int g_mode = 1, g_feat = 1;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static atomic_ullong c_seen, c_lowered, c_gathers, c_plain, c_refused, c_why[ETR_GEXT_W_N];
static atomic_uint g_why_op;

static int decide(void) {
    const int s = atomic_load_explicit(&g_state, memory_order_acquire);
    if (s) return s == 2;
    const vkn_dev *d = vkn_device();
    if (!d) return 0;   // (no device: nothing is made; decided at the first module after it)
    pthread_mutex_lock(&g_mu);
    if (!atomic_load_explicit(&g_state, memory_order_relaxed)) {
        const int m = etr_vkn_pol_int(VKN_RB_GATHEREXT, "DM_VK_NATIVE_GATHEREXT", 1);
        g_mode = m >= 0 && m <= 2 ? m : 1;
        if (m != g_mode) LOG(RED "[vkn] DM_VK_NATIVE_GATHEREXT=%d: not 0 / 1 / 2: running 1", m);
        g_feat = d->feat.shaderImageGatherExtended != VK_FALSE;   // (the backend's view: a DM_GFX_SIM_GPU model's hides applied)
        const int on = (!etr_vkn_mode || etr_vkn_mode() == VKN_NATIVE) && (g_mode == 2 || (g_mode == 1 && !g_feat));
        etr_vkn_pol_notev(VKN_RB_GATHEREXT, g_mode, getenv("DM_VK_NATIVE_GATHEREXT") && *getenv("DM_VK_NATIVE_GATHEREXT"));
        LOG("[vkn] gather-extended (7.1/7.2): DM_VK_NATIVE_GATHEREXT=%d, the device %s shaderImageGatherExtended -> modules %s", g_mode,
            g_feat ? "has" : "LACKS", on ? "lowered (capability dropped, ConstOffsets gathers as four)" : "as they are");
        atomic_store_explicit(&g_state, on ? 2 : 1, memory_order_release);
    }
    pthread_mutex_unlock(&g_mu);
    return atomic_load_explicit(&g_state, memory_order_acquire) == 2;
}
int etr_vkn_gext_active(void) { return decide(); }

size_t vkn_module_rewrite(const uint32_t *w, size_t n, uint32_t **out) {
    *out = NULL;
    if (!decide()) return 0;
    atomic_fetch_add_explicit(&c_seen, 1, RLX);
    etr_vkn_gext_stats st; uint32_t *o = NULL;
    const size_t k = etr_vkn_gext_lower(w, n, &o, &st);
    if (st.why) {
        atomic_fetch_add_explicit(&c_refused, 1, RLX); atomic_fetch_add_explicit(&c_why[st.why], 1, RLX); atomic_store_explicit(&g_why_op, st.why_op, RLX);
        static atomic_int told; if (atomic_fetch_add(&told, 1) < 4) LOG(RED "[vkn] gather-extended: a module (%zu words) not lowered: %s (opcode %u) - made as it is", n, etr_vkn_gext_why(st.why), st.why_op);
        return 0;
    }
    if (!k) { atomic_fetch_add_explicit(&c_plain, 1, RLX); return 0; }
    atomic_fetch_add_explicit(&c_lowered, 1, RLX); atomic_fetch_add_explicit(&c_gathers, st.gathers, RLX);
    *out = o;
    return k;
}

void etr_vkn_gext_census(void) {
    static unsigned long long last = ~0ull;
    const int s = atomic_load_explicit(&g_state, memory_order_acquire);
    if (s != 2) return;
    const unsigned long long seen = atomic_load(&c_seen);
    if (seen == last) return;
    last = seen;
    const unsigned long long ref = atomic_load(&c_refused);
    LOG("%s[vkn] gather-extended (7.1/7.2): DM_VK_NATIVE_GATHEREXT=%d (device feature %d): modules %llu - lowered %llu (ConstOffsets gathers as four: %llu), "
        "without the capability already %llu, NOT lowered %llu (non-constant Offset %llu, offsets not constant %llu, sparse %llu, operands %llu, memory %llu; last opcode %u)",
        ref ? RED : "", g_mode, g_feat, seen, (unsigned long long)atomic_load(&c_lowered), (unsigned long long)atomic_load(&c_gathers), (unsigned long long)atomic_load(&c_plain), ref,
        (unsigned long long)atomic_load(&c_why[ETR_GEXT_W_OFFSET]), (unsigned long long)atomic_load(&c_why[ETR_GEXT_W_CONST]), (unsigned long long)atomic_load(&c_why[ETR_GEXT_W_SPARSE]),
        (unsigned long long)atomic_load(&c_why[ETR_GEXT_W_OPERANDS]), (unsigned long long)atomic_load(&c_why[ETR_GEXT_W_MEM]), atomic_load(&g_why_op));
}

uint64_t etr_vkn_gext_stat(const char *name) {
    if (!strcmp(name, "seen")) return atomic_load(&c_seen);
    if (!strcmp(name, "lowered")) return atomic_load(&c_lowered);
    if (!strcmp(name, "gathers")) return atomic_load(&c_gathers);
    if (!strcmp(name, "refused")) return atomic_load(&c_refused);
    if (!strcmp(name, "plain")) return atomic_load(&c_plain);
    if (!strcmp(name, "active")) return atomic_load(&g_state) == 2;
    return 0;
}
void etr_vkn_gext_test_reset(void) {
    pthread_mutex_lock(&g_mu);
    atomic_store(&g_state, 0); atomic_store(&c_seen, 0); atomic_store(&c_lowered, 0); atomic_store(&c_gathers, 0); atomic_store(&c_plain, 0); atomic_store(&c_refused, 0);
    for (int i = 0; i < ETR_GEXT_W_N; i++) atomic_store(&c_why[i], 0);
    pthread_mutex_unlock(&g_mu);
}
