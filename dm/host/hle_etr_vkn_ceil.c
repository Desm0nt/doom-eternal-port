// [ETERNAL route B 5.1 29.11] DM_VK_NATIVE_CEIL: the ceilings of the pre-pass and OPAQUE (hle_etr_vkn_ceil.h has the bits and the rules).
// This file holds the switch, the per-context answers the draw path asks (hle_etr_vkn_draw.c: the key bits, the zero records, the stub
// module; hle_etr_vkn_state.c: the recorded scissor; vkn_pso.c: cull FRONT_AND_BACK from the key), the counters and the census line.
// Mask 0 (the default): every answer is "no", nothing is recorded or built for it.
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_pso.h"
#include "hle_etr_vkn_ceil.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

#include "hle_etr_vkn_ceil_fs.inc"

static uint32_t g_mask; static int g_inst; static uint64_t g_light = 0x4d47d50a08522a1cull;
static _Atomic uint64_t g_n[ETR_CEIL_N];
static VkShaderModule g_fs[9]; static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

void etr_vkn_ceil_install(void) {
    if (g_inst) return;
    g_inst = 1;
    const char *e = getenv("DM_VK_NATIVE_CEIL");
    g_mask = e && *e ? (uint32_t)strtoul(e, NULL, 0) & ETR_CEIL_ALL : 0;
    const char *l = getenv("DM_VK_NATIVE_CEIL_LIGHT");
    if (l && *l) g_light = strtoull(l, NULL, 16);
    if (!g_mask) return;
    LOG(RED "[vkn] ceil [5.1]: DM_VK_NATIVE_CEIL=%#x - DIAGNOSTICS, the picture is broken on purpose: pre-pass%s%s%s; OPAQUE%s%s%s%s; light fs %016llx%s",
        g_mask, g_mask & ETR_CEIL_PRE_CULL ? " cull both" : "", g_mask & ETR_CEIL_PRE_SC1 ? " scissor 1x1" : "", g_mask & ETR_CEIL_PRE_ZERO ? " instanceCount 0" : "",
        g_mask & ETR_CEIL_OPQ_CULL ? " cull both" : "", g_mask & ETR_CEIL_OPQ_SC1 ? " scissor 1x1" : "", g_mask & ETR_CEIL_OPQ_ZERO ? " instanceCount 0" : "",
        g_mask & ETR_CEIL_OPQ_FS ? " fragment = constant" : "", (unsigned long long)g_light, g_mask & ETR_CEIL_LIGHT_FS ? " = constant" : " as is");
}
uint32_t etr_vkn_ceil_mask(void) { return g_mask; }
void etr_vkn_ceil_test_set(uint32_t mask, uint64_t light_key) { g_inst = 1; g_mask = mask & ETR_CEIL_ALL; g_light = light_key; }
static uint32_t bits_of(int ctx) {   // the bits of this context, as the pre-pass nibble (cull 1, scissor 2, zero 4)
    if (ctx == ETR_CEIL_CTX_PRE) return g_mask & 0x7;
    if (ctx == ETR_CEIL_CTX_OPQ) return g_mask >> 4 & 0x7;
    return 0;
}
uint8_t etr_vkn_ceil_key(int ctx, uint64_t fs_key, int has_fs) {
    if (!g_mask) return 0;
    uint8_t k = 0;
    if (bits_of(ctx) & 1) k |= VKN_PSO_CEIL_CULL;
    if (has_fs && (((g_mask & ETR_CEIL_OPQ_FS) && ctx == ETR_CEIL_CTX_OPQ) || ((g_mask & ETR_CEIL_LIGHT_FS) && fs_key == g_light))) k |= VKN_PSO_CEIL_FS;
    return k;
}
int etr_vkn_ceil_scissor(int ctx, VkRect2D *r) {
    if (!g_mask || !(bits_of(ctx) & 2) || !r) return 0;
    if (r->extent.width > 1) r->extent.width = 1;
    if (r->extent.height > 1) r->extent.height = 1;
    atomic_fetch_add_explicit(&g_n[ETR_CEIL_N_SC1], 1, RLX);
    return 1;
}
int etr_vkn_ceil_zero(int ctx) { return g_mask && (bits_of(ctx) & 4); }
const uint32_t *etr_vkn_ceil_fs_words(uint32_t nrt, size_t *n) {
    if (nrt > 8) nrt = 8;
    if (n) *n = k_ceil_fs_n[nrt];
    return k_ceil_fs[nrt];
}
VkShaderModule etr_vkn_ceil_fs(uint32_t nrt) {
    if (nrt > 8) nrt = 8;
    pthread_mutex_lock(&g_mu);
    if (!g_fs[nrt]) g_fs[nrt] = vkn_module_create(k_ceil_fs[nrt], k_ceil_fs_n[nrt]);
    const VkShaderModule m = g_fs[nrt];
    pthread_mutex_unlock(&g_mu);
    if (!m) atomic_fetch_add_explicit(&g_n[ETR_CEIL_N_FS_NONE], 1, RLX);
    return m;
}
void etr_vkn_ceil_note(int what, uint32_t n) { if (what >= 0 && what < ETR_CEIL_N) atomic_fetch_add_explicit(&g_n[what], n, RLX); }
uint64_t etr_vkn_ceil_stat(int what) { return what >= 0 && what < ETR_CEIL_N ? atomic_load_explicit(&g_n[what], RLX) : 0; }
void etr_vkn_ceil_census(void) {
    if (!g_mask) return;
    uint64_t v[ETR_CEIL_N]; for (int k = 0; k < ETR_CEIL_N; k++) v[k] = atomic_load_explicit(&g_n[k], RLX);
    LOG("%s[vkn] ceil [5.1] (DM_VK_NATIVE_CEIL=%#x, since start): draws with cull both %llu, scissors made 1x1 %llu, draws with instanceCount 0 %llu (no ring room %llu), "
        "draws with the constant fragment %llu (module not made %llu), merged runs left as they are %llu",
        v[ETR_CEIL_N_ZERO_NOROOM] || v[ETR_CEIL_N_FS_NONE] ? RED : "", g_mask, (unsigned long long)v[ETR_CEIL_N_CULL], (unsigned long long)v[ETR_CEIL_N_SC1],
        (unsigned long long)v[ETR_CEIL_N_ZERO], (unsigned long long)v[ETR_CEIL_N_ZERO_NOROOM], (unsigned long long)v[ETR_CEIL_N_FS], (unsigned long long)v[ETR_CEIL_N_FS_NONE],
        (unsigned long long)v[ETR_CEIL_N_RUN]);
}
