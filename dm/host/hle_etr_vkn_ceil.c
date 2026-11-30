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
#include "hle_etr_vkn_ctx.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

#include "hle_etr_vkn_ceil_fs.inc"

static uint32_t g_mask; static int g_inst; static uint64_t g_light = 0x4d47d50a08522a1cull;
static _Atomic uint64_t g_n[ETR_CEIL_N];
// [5.1b 30.11] the coverage: draws of each pass at the ceiling point (on the engine context / on PARREC's chunk recorders), of them changed
// by a bit of the mask; the light key's draws and of them stubbed (any context)
enum { CV_PARENT, CV_CHUNK, CV_CHANGED, CV_N };
static _Atomic uint64_t g_cov[2][CV_N], g_light_n[2];
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));   // hle_etr_vkn_frame.c (the census: draws a frame)
static VkShaderModule g_fs[9]; static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

void etr_vkn_ceil_install(void) {
    if (g_inst) return;
    g_inst = 1;
    const char *e = getenv("DM_VK_NATIVE_CEIL");
    g_mask = e && *e ? (uint32_t)strtoul(e, NULL, 0) & ETR_CEIL_ALL : 0;
    const char *l = getenv("DM_VK_NATIVE_CEIL_LIGHT");
    if (l && *l) g_light = strtoull(l, NULL, 16);
    if (!g_mask) return;
    LOG(RED "[vkn] ceil [5.1]: DM_VK_NATIVE_CEIL=%#x - DIAGNOSTICS, the picture is broken on purpose: pre-pass%s%s%s; OPAQUE%s%s%s%s; light fs %016llx%s; both passes%s%s",
        g_mask, g_mask & ETR_CEIL_PRE_CULL ? " cull both" : "", g_mask & ETR_CEIL_PRE_SC1 ? " scissor 1x1" : "", g_mask & ETR_CEIL_PRE_ZERO ? " instanceCount 0" : "",
        g_mask & ETR_CEIL_OPQ_CULL ? " cull both" : "", g_mask & ETR_CEIL_OPQ_SC1 ? " scissor 1x1" : "", g_mask & ETR_CEIL_OPQ_ZERO ? " instanceCount 0" : "",
        g_mask & ETR_CEIL_OPQ_FS ? " fragment = constant" : "", (unsigned long long)g_light, g_mask & ETR_CEIL_LIGHT_FS ? " = constant" : " as is",
        g_mask & ETR_CEIL_KEEPSET ? " [5.11] the program set kept when only its offsets change" : "",
        g_mask & ETR_CEIL_BARE ? ((g_mask & (ETR_CEIL_PRE_ZERO | ETR_CEIL_OPQ_ZERO)) ? " [5.11] zero draws bind nothing" : " [5.11] 0x400 without a zero bit (0x04 / 0x40): nothing") : "");
}
uint32_t etr_vkn_ceil_mask(void) { return g_mask; }
void etr_vkn_ceil_test_set(uint32_t mask, uint64_t light_key) { g_inst = 1; g_mask = mask & ETR_CEIL_ALL; g_light = light_key; }
// [5.1b 30.11] the pass of a recorder index: the engine context AND the chunk recorders of PARREC (P3, hle_etr_vkn_ctx.h: 13..16 = the
// pre-pass chunks, 17..20 = the shading chunks; the tails 21 / 22 for completeness - they record on the parent's recorder). 5.1 matched only
// 5 / 7: on the phone the lists of both passes are split (parrec: ~2745 of ~2768 surfaces a frame on the chunks), so ~30..130 draws a
// frame got the bits.
int etr_vkn_ceil_pass(int ctx) {
    if (ctx == ETR_CEIL_CTX_PRE || (ctx >= ETR_CTX_CHUNK0 && ctx < ETR_CTX_CHUNK0 + ETR_PR_KMAX) || ctx == ETR_CTX_TAIL0) return 0;
    if (ctx == ETR_CEIL_CTX_OPQ || (ctx >= ETR_CTX_CHUNK0 + ETR_PR_KMAX && ctx < ETR_CTX_REC) || ctx == ETR_CTX_TAIL0 + 1) return 1;
    return -1;
}
static uint32_t bits_of(int ctx) {   // the bits of this context, as the pre-pass nibble (cull 1, scissor 2, zero 4)
    const int p = etr_vkn_ceil_pass(ctx);
    return p == 0 ? g_mask & 0x7 : p == 1 ? g_mask >> 4 & 0x7 : 0;
}
uint8_t etr_vkn_ceil_key(int ctx, uint64_t fs_key, int has_fs) {
    if (!g_mask) return 0;
    uint8_t k = 0;
    if (bits_of(ctx) & 1) k |= VKN_PSO_CEIL_CULL;
    if (has_fs && (((g_mask & ETR_CEIL_OPQ_FS) && etr_vkn_ceil_pass(ctx) == 1) || ((g_mask & ETR_CEIL_LIGHT_FS) && fs_key == g_light))) k |= VKN_PSO_CEIL_FS;
    return k;
}
void etr_vkn_ceil_draw(int ctx, uint8_t key, uint64_t fs_key) {
    if (!g_mask) return;
    if ((g_mask & ETR_CEIL_LIGHT_FS) && fs_key == g_light) {
        atomic_fetch_add_explicit(&g_light_n[0], 1, RLX);
        if (key & VKN_PSO_CEIL_FS) atomic_fetch_add_explicit(&g_light_n[1], 1, RLX);
    }
    const int p = etr_vkn_ceil_pass(ctx);
    if (p < 0) return;
    atomic_fetch_add_explicit(&g_cov[p][ctx == ETR_CEIL_CTX_PRE || ctx == ETR_CEIL_CTX_OPQ ? CV_PARENT : CV_CHUNK], 1, RLX);
    // changed: a pipeline bit of its pass (cull both; in OPAQUE the stub too - only a program with its own fragment stage gets it), or the
    // context's scissor / zero bit (every scissor of the context is recorded 1x1, every draw of it recorded from a zero record)
    if ((key & (p == 0 ? VKN_PSO_CEIL_CULL : VKN_PSO_CEIL_CULL | VKN_PSO_CEIL_FS)) || (bits_of(ctx) & 6)) atomic_fetch_add_explicit(&g_cov[p][CV_CHANGED], 1, RLX);
}
void etr_vkn_ceil_cov(int pass, uint64_t out[3]) {
    for (int k = 0; k < CV_N; k++) out[k] = pass == 0 || pass == 1 ? atomic_load_explicit(&g_cov[pass][k], RLX) : 0;
}
int etr_vkn_ceil_scissor(int ctx, VkRect2D *r) {
    if (!g_mask || !(bits_of(ctx) & 2) || !r) return 0;
    if (r->extent.width > 1) r->extent.width = 1;
    if (r->extent.height > 1) r->extent.height = 1;
    atomic_fetch_add_explicit(&g_n[ETR_CEIL_N_SC1], 1, RLX);
    return 1;
}
int etr_vkn_ceil_zero(int ctx) { return g_mask && (bits_of(ctx) & 4); }
int etr_vkn_ceil_keepset(int ctx) { return (g_mask & ETR_CEIL_KEEPSET) && etr_vkn_ceil_pass(ctx) >= 0; }   // [5.11 30.11]
int etr_vkn_ceil_bare(int ctx) { return (g_mask & ETR_CEIL_BARE) && (bits_of(ctx) & 4); }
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
    // [5.1b 30.11] the coverage since the last line: the draws of each pass a frame (engine context + chunks), of them changed by a bit;
    // red when a pass with a geometry bit (cull / scissor / zero) in the mask has a draw left unchanged
    static uint64_t pf, pc[2][CV_N], pl[2];
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    char cv[480]; int o = 0, short_ = 0;
    static const char *const kn[2] = {"pre-pass", "OPAQUE"};
    for (int p = 0; p < 2; p++) {
        uint64_t c[CV_N];
        for (int k = 0; k < CV_N; k++) { const uint64_t t = atomic_load_explicit(&g_cov[p][k], RLX); c[k] = t - pc[p][k]; pc[p][k] = t; }
        const uint64_t all = c[CV_PARENT] + c[CV_CHUNK];
        const int has = p == 0 ? (g_mask & 0x7) != 0 : (g_mask & 0x70) != 0;   // (0x80 alone: a vertex-only program keeps its pipeline - not short)
        if (has && c[CV_CHANGED] < all) short_ = 1;
        const double d = df ? (double)df : 1.0;
        o += snprintf(cv + o, sizeof cv - (size_t)o, "%s%s %.1f draws a %s (context %.1f, chunks %.1f), changed %.1f (%.1f %%)", p ? "; " : "", kn[p], (double)all / d,
                      df ? "frame" : "line", (double)c[CV_PARENT] / d, (double)c[CV_CHUNK] / d, (double)c[CV_CHANGED] / d, all ? 100.0 * (double)c[CV_CHANGED] / (double)all : 0.0);
    }
    uint64_t l[2]; for (int k = 0; k < 2; k++) { const uint64_t t = atomic_load_explicit(&g_light_n[k], RLX); l[k] = t - pl[k]; pl[k] = t; }
    if (g_mask & ETR_CEIL_LIGHT_FS) o += snprintf(cv + o, sizeof cv - (size_t)o, "; light-key draws %llu, stubbed %llu", (unsigned long long)l[0], (unsigned long long)l[1]);
    LOG("%s[vkn] ceil [5.1] (DM_VK_NATIVE_CEIL=%#x, since start): draws with cull both %llu, scissors made 1x1 %llu, draws with instanceCount 0 %llu (no ring room %llu), "
        "draws with the constant fragment %llu (module not made %llu), merged runs left as they are %llu; [5.11] set binds left out %llu, draws with no bind %llu; coverage [5.1b] (last %llu frames): %s",
        v[ETR_CEIL_N_ZERO_NOROOM] || v[ETR_CEIL_N_FS_NONE] || short_ ? RED : "", g_mask, (unsigned long long)v[ETR_CEIL_N_CULL], (unsigned long long)v[ETR_CEIL_N_SC1],
        (unsigned long long)v[ETR_CEIL_N_ZERO], (unsigned long long)v[ETR_CEIL_N_ZERO_NOROOM], (unsigned long long)v[ETR_CEIL_N_FS], (unsigned long long)v[ETR_CEIL_N_FS_NONE],
        (unsigned long long)v[ETR_CEIL_N_RUN], (unsigned long long)v[ETR_CEIL_N_KEEPSET], (unsigned long long)v[ETR_CEIL_N_BARE], (unsigned long long)df, cv);
}
