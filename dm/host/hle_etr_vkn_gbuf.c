// [ETERNAL route B 5.3b 30.11] DM_VK_NATIVE_GBUF: the G-buffer census of OPAQUE against the tile budget (hle_etr_vkn_gbuf.h has what the
// targets hold and why the budget is 256 on every Mali but G71). The draws call etr_vkn_gbuf_note (hle_etr_vkn_draw.c draw_body, next to
// the 5.3 fsout census: the same fragment output mask), the draw census prints.
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn_mprof.h"
#include "../gfx/vkn/vkn_policy.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_policy.h"
#include "hle_etr_vkn_gbuf.h"

#define RLX memory_order_relaxed

uint64_t etr_vkn_frame_presents(void) __attribute__((weak));   // hle_etr_vkn_frame.c (frames between two lines)

enum { CTX_OPAQUE = 7, VEL_LOC = 1 };
static int g_on = 1, g_inst;
static _Atomic uint64_t c_draws, c_vel, c_nofs, c_ind, c_idx, c_vel_idx, c_mask_gbuf, c_mask_novel, c_mask_other;
static _Atomic uint32_t g_bits;   // the widest OPAQUE pass seen (colour bits a pixel)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static VkFormat g_fmt[VKN_RP_COLORS]; static uint32_t g_nfmt; static VkFormat g_dfmt; static uint32_t g_w, g_h;   // its formats (under g_mu)
static int g_test_fam = -1; static char g_test_name[64];
static uint64_t pd, pv, pn, pi_, px, pvx, pf, pm1, pm2, pm3;   // the census's previous window (etr_vkn_gbuf_test_set clears it)

void etr_vkn_gbuf_install(void) {
    if (g_inst) return;
    g_inst = 1;
    const char *e = getenv("DM_VK_NATIVE_GBUF");
    const int v = e && *e ? atoi(e) : 0;   // [Р20 release 3.12] diagnostic census off by default (owner: off before the release); =1 on
    g_on = v != 0;
    LOG("[vkn] gbuf [5.3b]: DM_VK_NATIVE_GBUF=%d (%s)", v,
        g_on ? "the OPAQUE G-buffer census: colour bits a pixel against the tile budget of this GPU, the motion vector writers (location 1); "
               "packing not built (docs/STAGE5_3B_HANDOFF.md)"
             : "off");
}
int etr_vkn_gbuf_on(void) { return g_on; }

uint32_t etr_vkn_gbuf_pass_bits(const vkn_rp_info *pi) {
    if (!pi) return 0;
    uint32_t b = 0;
    for (uint32_t k = 0; k < pi->ncolor && k < VKN_RP_COLORS; k++) if (pi->color[k] != VK_FORMAT_UNDEFINED) b += vkn_mprof_fmt_bytes(pi->color[k]) * 8;
    return b;
}

uint32_t etr_vkn_gbuf_budget(int family, const char *name, int *exact) {
    int ex = 0; uint32_t b = 0;
    if (family == VKN_FAM_MALI) {
        // Arm GPU table (2024), "Tile bits/pixel": G71 128, every other Mali-G (Bifrost G31 / G51 / G52 / G72 / G76, Valhall, 5th gen) 256;
        // Midgard (T-series) 128 (Arm's forum: keep to 128 there).
        const int g = vkn_policy_name_model(name, "Mali-G");
        if (g) { b = g == 71 ? 128 : 256; ex = 1; }
        else if (name && strstr(name, "Mali-T")) { b = 128; ex = 1; }
        else b = 256;   // a Mali we cannot read (the DM_GFX_SIM_GPU model on another GPU): the class of every current Mali
    } else if (family == VKN_FAM_POWERVR) b = 128;   // IMG: 128 on low-end, 256 on high-end; the low end assumed
    if (exact) *exact = ex;
    return b;
}

void etr_vkn_gbuf_test_set(int on, int family, const char *name) {
    g_inst = 1; g_on = on != 0;
    atomic_store(&c_draws, 0); atomic_store(&c_vel, 0); atomic_store(&c_nofs, 0); atomic_store(&c_ind, 0); atomic_store(&c_idx, 0); atomic_store(&c_vel_idx, 0);
    atomic_store(&c_mask_gbuf, 0); atomic_store(&c_mask_novel, 0); atomic_store(&c_mask_other, 0); atomic_store(&g_bits, 0);
    pthread_mutex_lock(&g_mu); g_nfmt = 0; g_dfmt = VK_FORMAT_UNDEFINED; g_w = g_h = 0; pthread_mutex_unlock(&g_mu);
    pd = pv = pn = pi_ = px = pvx = pf = pm1 = pm2 = pm3 = 0;
    g_test_fam = family; snprintf(g_test_name, sizeof g_test_name, "%s", name ? name : "");
}

void etr_vkn_gbuf_note(int ctx, const vkn_rp_info *pi, uint32_t out_mask, int indirect, uint32_t count) {
    if (!g_on || !pi) return;
    // a chunk recorder of P3 (hle_etr_vkn_ctx.h: 13 + split * 4 + chunk; split 1 = the shading pass) counts as OPAQUE
    const int c = ctx >= ETR_CTX_CHUNK0 && ctx < ETR_CTX_REC ? ((ctx - ETR_CTX_CHUNK0) / ETR_PR_KMAX ? CTX_OPAQUE : -1) : ctx;
    if (c != CTX_OPAQUE) return;
    atomic_fetch_add_explicit(&c_draws, 1, RLX);
    if (indirect) atomic_fetch_add_explicit(&c_ind, 1, RLX);
    else atomic_fetch_add_explicit(&c_idx, count, RLX);
    if (!out_mask) atomic_fetch_add_explicit(&c_nofs, 1, RLX);
    else {
        if (out_mask >> VEL_LOC & 1) {
            atomic_fetch_add_explicit(&c_vel, 1, RLX);
            if (!indirect) atomic_fetch_add_explicit(&c_vel_idx, count, RLX);
        }
        atomic_fetch_add_explicit(out_mask == 0x1f ? &c_mask_gbuf : out_mask == 0x1d ? &c_mask_novel : &c_mask_other, 1, RLX);
    }
    const uint32_t b = etr_vkn_gbuf_pass_bits(pi);
    uint32_t cur = atomic_load_explicit(&g_bits, RLX);
    if (b <= cur) return;
    pthread_mutex_lock(&g_mu);   // a wider pass than any before: rare (once per shape)
    cur = atomic_load_explicit(&g_bits, RLX);
    if (b > cur) {
        g_nfmt = pi->ncolor < VKN_RP_COLORS ? pi->ncolor : VKN_RP_COLORS;
        memcpy(g_fmt, pi->color, sizeof g_fmt); g_dfmt = pi->depth; g_w = pi->w; g_h = pi->h;
        atomic_store_explicit(&g_bits, b, RLX);
    }
    pthread_mutex_unlock(&g_mu);
}

uint64_t etr_vkn_gbuf_stat(const char *n) {
    static const struct { const char *n; _Atomic uint64_t *c; } t[] = {{"draws", &c_draws}, {"vel", &c_vel}, {"nofs", &c_nofs}, {"ind", &c_ind}, {"idx", &c_idx},
                                                                       {"vel_idx", &c_vel_idx}, {"m1f", &c_mask_gbuf}, {"m1d", &c_mask_novel}, {"mother", &c_mask_other}};
    if (!strcmp(n, "bits")) return atomic_load(&g_bits);
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, n)) return atomic_load(t[i].c);
    return 0;
}

void etr_vkn_gbuf_census(void) {
    if (!g_on) return;
    const uint64_t d = atomic_load(&c_draws);
    if (d == pd) return;
    const uint64_t v = atomic_load(&c_vel), n = atomic_load(&c_nofs), ind = atomic_load(&c_ind), ix = atomic_load(&c_idx), vx = atomic_load(&c_vel_idx);
    const uint64_t m1 = atomic_load(&c_mask_gbuf), m2 = atomic_load(&c_mask_novel), m3 = atomic_load(&c_mask_other);
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0;
    const uint64_t dd = d - pd, dv = v - pv;
    // the widest pass and its formats
    char fm[160]; int o = 0; char nb[16]; uint32_t w, h, bits; VkFormat dfmt;
    pthread_mutex_lock(&g_mu);
    for (uint32_t k = 0; k < g_nfmt && o < (int)sizeof fm - 20; k++)
        o += snprintf(fm + o, sizeof fm - (size_t)o, "%s%s", k ? "+" : "", g_fmt[k] == VK_FORMAT_UNDEFINED ? "-" : vkn_mprof_fmt_name(g_fmt[k], nb));
    if (!o) snprintf(fm, sizeof fm, "?");
    w = g_w; h = g_h; dfmt = g_dfmt; bits = atomic_load(&g_bits);
    pthread_mutex_unlock(&g_mu);
    char dn[16]; snprintf(dn, sizeof dn, "%s", dfmt != VK_FORMAT_UNDEFINED ? vkn_mprof_fmt_name(dfmt, nb) : "none");
    // the budget of this GPU (the policy's class: a DM_GFX_SIM_GPU model counts as that class)
    int fam = g_test_fam; const char *name = g_test_name;
    if (fam < 0) {
        const etr_vkn_pol *p = etr_vkn_pol_info ? etr_vkn_pol_info() : NULL;
        fam = p && p->resolved ? p->family : VKN_FAM_OTHER; name = p && p->resolved ? p->name : "";
    }
    int exact = 0; const uint32_t bud = etr_vkn_gbuf_budget(fam, name, &exact);
    char bv[320];
    if (!bud) snprintf(bv, sizeof bv, "tile budget of %s (%s): none fixed (the driver sizes its bins)", vkn_policy_family_name(fam), name && *name ? name : "?");
    else snprintf(bv, sizeof bv, "tile budget of %s (%s): %u bit/px%s -> %s", vkn_policy_family_name(fam), name && *name ? name : "?", bud,
                  exact ? "" : fam == VKN_FAM_POWERVR ? " (assumed: 128 low-end / 256 high-end PowerVR)" : " (assumed: every Mali but G71 / Midgard)",
                  bits <= bud ? "fits at full tile size" : "OVER: the tile shrinks (more tiles, more per-tile work)");
    LOG("[vkn] gbuf [5.3b] (+%llu frames): OPAQUE widest pass %s = %u colour bit/px (+%s) %ux%u; %s; draws %llu (%.1f a frame), writing the "
        "motion vector target (location 1: moving objects) %llu (%.1f %%), no fragment stage %llu; outputs 0x1f %llu, 0x1d %llu, other %llu; "
        "indirect %llu, direct indices %llu (of the vector writers %llu); since start: draws %llu, vector writers %llu",
        (unsigned long long)df, fm, bits, dn, w, h, bv, (unsigned long long)dd, df ? (double)dd / (double)df : 0.0, (unsigned long long)dv,
        dd ? 100.0 * (double)dv / (double)dd : 0.0, (unsigned long long)(n - pn), (unsigned long long)(m1 - pm1), (unsigned long long)(m2 - pm2),
        (unsigned long long)(m3 - pm3), (unsigned long long)(ind - pi_), (unsigned long long)(ix - px), (unsigned long long)(vx - pvx), (unsigned long long)d,
        (unsigned long long)v);
    pd = d; pv = v; pn = n; pi_ = ind; px = ix; pvx = vx; pf = f; pm1 = m1; pm2 = m2; pm3 = m3;
}
