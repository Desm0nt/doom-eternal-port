// [ETERNAL route B, step 5.8, 2.12] DM_VK_NATIVE_FXPASS (hle_etr_vkn_fxpass.h; the rule: dm/gfx/vkn/vkn_rpass.h "[5.8 2.12]").
// The owner's fight (2.12, work/play1202-analysis): EMISSIVE_BLEND 13 -> 23.6 passes a frame, +133 MB of loads / stores of the tile model,
// 0.93 -> 2.10 ms. By the counters of that log the breaks are depth reads after a depth / stencil write of the pass (~10 a frame at the
// spot, ~16 in the fight: a draw that samples the depth AND writes depth or stencil ends up alone in its pass) and writers after in-place
// depth reads (~5 in the fight); colour reads of a written colour target are ~0.3 a frame. Which aspect those draws write and read was not
// in any log: this file counts it (by fragment key, context and category), and the pass layer keeps in the pass what touches only the
// other aspect (=1).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_fxpass.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_rpass.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define RLX memory_order_relaxed
enum { FXK_N = 128, TOP = 8 };
static const char *const k_cat[VKN_RP_FX_N] = {"colour read after a colour write", "depth read after a depth write", "depth read after only stencil writes",
                                               "stencil read after a write", "in-place depth read after a draw that did not say", "depth writer after in-place reads",
                                               "stencil-only writer after in-place reads", "writer that did not say after in-place reads"};
static const char *const k_cat_short[VKN_RP_FX_N] = {"col", "z<-z", "z<-s", "s", "inplace", "ro z", "ro s", "ro ?"};
// the census of the ending draws: id = key mixed with (ctx, cat); the slot is claimed by a CAS on id, then key / tag stored
static _Atomic uint64_t g_id[FXK_N], g_key[FXK_N], g_n[FXK_N], g_lost; static _Atomic uint32_t g_tag[FXK_N];
static uint64_t mix(uint64_t key, uint32_t tag) { uint64_t h = (key ^ ((uint64_t)tag + 1) * 0x9e3779b97f4a7c15ull) * 0xbf58476d1ce4e5b9ull; h ^= h >> 31; return h ? h : 1; }
void etr_vkn_fx_key(uint64_t key, int ctx, int cat) {
    if (cat < 0 || cat >= VKN_RP_FX_N) return;
    const uint32_t tag = (uint32_t)(ctx & 255) << 8 | (uint32_t)cat; const uint64_t id = mix(key, tag);
    for (uint32_t p = 0, s = (uint32_t)(id >> 57); p < FXK_N; p++, s = (s + 1) & (FXK_N - 1)) {
        uint64_t cur = atomic_load_explicit(&g_id[s], memory_order_acquire);
        if (!cur) {
            uint64_t z = 0;
            if (atomic_compare_exchange_strong(&g_id[s], &z, id)) { atomic_store_explicit(&g_key[s], key, RLX); atomic_store_explicit(&g_tag[s], tag, memory_order_release); cur = id; }
            else cur = z;
        }
        if (cur == id) { atomic_fetch_add_explicit(&g_n[s], 1, RLX); return; }
    }
    atomic_fetch_add_explicit(&g_lost, 1, RLX);
}
uint64_t etr_vkn_fx_key_count(uint64_t key, int ctx, int cat) {
    const uint64_t id = mix(key, (uint32_t)(ctx & 255) << 8 | (uint32_t)cat);
    for (uint32_t i = 0; i < FXK_N; i++) if (atomic_load(&g_id[i]) == id) return atomic_load(&g_n[i]);
    return 0;
}
uint64_t etr_vkn_fx_keys_lost(void) { return atomic_load(&g_lost); }

int etr_vkn_fx_install(void) {
    const char *e = getenv("DM_VK_NATIVE_FXPASS");
    vkn_rp_fxpass_set(e && *e ? atoi(e) : 1);
    const int m = vkn_rp_fxpass();
    LOG("[vkn] passes [5.8 2.12]: DM_VK_NATIVE_FXPASS=%d (%s)", m,
        m == 2 ? "count only: the 5.17 rules as they were; the census says what =1 would keep in the pass"
        : !m ? "off: depth and stencil writes are one bit, as 5.17"
        : !vkn_rp_depth_general() ? "set, but DEPTH_GENERAL=0: no effect (an in-place read needs the GENERAL depth layout)"
        : "depth and stencil are separate subresources: a depth read after only stencil writes of the pass, and a stencil-only writer after in-place "
          "depth reads, stay in the pass (exact: VUID 06538 / 06539 are per aspect); census of the pass ends every 10 s");
    return m;
}

// ---- the 10 s line ----
static vkn_rp_stats g_p; static uint64_t g_pf, g_pn[FXK_N]; static int g_have;
void etr_vkn_fx_census(uint64_t frames, const char *const *ctx_name, int nctx) {
    vkn_rp_stats s; vkn_rp_stats_get(&s);
    if (!g_have) { g_p = s; g_pf = frames; g_have = 1; for (int i = 0; i < FXK_N; i++) g_pn[i] = atomic_load_explicit(&g_n[i], RLX); return; }
    const uint64_t df = frames > g_pf ? frames - g_pf : 0;
    if (!df || s.ends == g_p.ends) { g_p = s; g_pf = frames; return; }
    const double n = (double)df, M = 1048576.0 * n;
    // the context with the most ends by a read / a writer (EMISSIVE_BLEND in a fight); every context's sum too
    double cat_all[VKN_RP_FX_N]; int top = -1; double topv = 0;
    for (int c = 0; c < VKN_RP_FX_N; c++) cat_all[c] = 0;
    for (int x = 0; x < VKN_RP_FX_CTX; x++) {
        double v = 0;
        for (int c = 0; c < VKN_RP_FX_N; c++) { const double d = (double)(s.fx_end[c][x] - g_p.fx_end[c][x]); v += d; cat_all[c] += d; }
        if (v > topv) { topv = v; top = x; }
    }
    char cats[900]; int k = 0;
    for (int c = 0; c < VKN_RP_FX_N && k < (int)sizeof cats - 80; c++)
        k += snprintf(cats + k, sizeof cats - (size_t)k, "%s%s %.2f", c ? ", " : "", k_cat[c], cat_all[c] / n);
    char tc[700]; int t = 0; tc[0] = 0;
    if (top >= 0) {
        const char *nm = top < nctx && ctx_name ? ctx_name[top] : "?";
        uint64_t b = 0; for (int w = 0; w < VKN_RP_WHY_N; w++) b += s.fx_why[w][top] - g_p.fx_why[w][top];
        t += snprintf(tc + t, sizeof tc - (size_t)t, "%s: passes ended %.2f a frame, by why:", nm, (double)b / n);
        for (int w = 0; w < VKN_RP_WHY_N && t < (int)sizeof tc - 40; w++) {
            const uint64_t d = s.fx_why[w][top] - g_p.fx_why[w][top];
            if (d) t += snprintf(tc + t, sizeof tc - (size_t)t, " %s %.2f", vkn_rp_why_name[w], (double)d / n);
        }
        t += snprintf(tc + t, sizeof tc - (size_t)t, "; by a read / a writer:");
        for (int c = 0; c < VKN_RP_FX_N && t < (int)sizeof tc - 30; c++) {
            const uint64_t d = s.fx_end[c][top] - g_p.fx_end[c][top];
            if (d) t += snprintf(tc + t, sizeof tc - (size_t)t, " %s %.2f", k_cat_short[c], (double)d / n);
        }
    }
    // the draws that ended passes most in these 10 s
    uint64_t dv[FXK_N]; int best[TOP]; uint64_t bv[TOP]; int nb = 0;
    for (int i = 0; i < FXK_N; i++) { const uint64_t now = atomic_load_explicit(&g_n[i], RLX); dv[i] = atomic_load_explicit(&g_id[i], RLX) ? now - g_pn[i] : 0; g_pn[i] = now; }
    for (; nb < TOP; nb++) {   // the TOP largest (selection)
        int m = -1; for (int i = 0; i < FXK_N; i++) if (dv[i] && (m < 0 || dv[i] > dv[m])) m = i;
        if (m < 0) break;
        best[nb] = m; bv[nb] = dv[m]; dv[m] = 0;
    }
    char keys[900]; int q = 0; keys[0] = 0;
    for (int j = 0; j < nb && q < (int)sizeof keys - 80; j++) {
        const uint32_t tag = atomic_load_explicit(&g_tag[best[j]], memory_order_acquire); const int cx = (int)(tag >> 8), ca = (int)(tag & 255);
        q += snprintf(keys + q, sizeof keys - (size_t)q, "%s%016llx %s %s %.2f", j ? ", " : "", (unsigned long long)atomic_load_explicit(&g_key[best[j]], RLX),
                      cx < nctx && ctx_name ? ctx_name[cx] : "?", ca < VKN_RP_FX_N ? k_cat_short[ca] : "?", (double)bv[j] / n);
    }
    LOG("[vkn] fxpass/10s [5.8 2.12]: DM_VK_NATIVE_FXPASS=%d, a frame: pass begins %.2f, ends %.2f; ends by a read / a writer (every context): %s; "
        "kept in the pass by the aspect rule: reads %.2f, writers %.2f (the reopens saved %.1f MB of the tile model); =2 would keep: reads %.2f, writers %.2f "
        "(%.1f MB); draws sampling their pass's depth that write depth %.2f, only stencil %.2f, not known apart %.2f; most ends in %s; ending draws (fragment key, "
        "context, category, a frame): %s%s", vkn_rp_fxpass(), (double)(s.begins - g_p.begins) / n, (double)(s.ends - g_p.ends) / n, cats,
        (double)(s.fx_kept_fb - g_p.fx_kept_fb) / n, (double)(s.fx_kept_ro - g_p.fx_kept_ro) / n, (double)(s.fx_kept_bytes - g_p.fx_kept_bytes) / M,
        (double)(s.fx_would_fb - g_p.fx_would_fb) / n, (double)(s.fx_would_ro - g_p.fx_would_ro) / n, (double)(s.fx_would_bytes - g_p.fx_would_bytes) / M,
        (double)(s.fx_rw[0] - g_p.fx_rw[0]) / n, (double)(s.fx_rw[1] - g_p.fx_rw[1]) / n, (double)(s.fx_rw[2] - g_p.fx_rw[2]) / n,
        top >= 0 ? tc : "-", nb ? keys : "-", atomic_load(&g_lost) ? " (table full: some lost)" : "");
    g_p = s; g_pf = frames;
}
#endif
