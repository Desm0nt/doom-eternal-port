// [ETERNAL route B 4.3 27.11] Driver corrections of route B (hle_etr_vkn_drv.h: the table of corrections, switches, defaults, call sites).
#include "dm.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_policy.h"
#include "hle_etr_vkn_drv.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;    // the decision
static pthread_mutex_t g_own = PTHREAD_MUTEX_INITIALIZER;   // DM_GFX_PIPE_SERIAL: the creation lock
static vkn_drv_cfg g_cfg; static atomic_int g_ready; static int g_applied_mode;
static const vkn_drv_cfg k_none = {.resolved = 0, .family = VKN_FAM_OTHER, .ubo_dyn = 1};   // before the policy: nothing changes
static _Atomic uint64_t c_masked, c_nofs, c_kept, c_unknown, c_bias, c_rebinds, c_locked, c_facts[3], c_fskip;
static atomic_int g_told_rebind;

// one row of the 4.1 table: the environment wins, -1 = the old rule `rule` over the driverID / family in force; noted for the census
static uint8_t row(int id, const char *name, int rule, uint16_t bit, uint16_t *from) {
    const char *e = getenv(name); const int env = e && *e;
    int v = etr_vkn_pol_int(id, name, rule);
    if (!env && v < 0) v = rule;
    v = v != 0;
    if (env) *from |= bit;
    etr_vkn_pol_notev(id, v, env);
    return (uint8_t)v;
}
static void resolve(void) {
    const etr_vkn_pol *p = etr_vkn_pol_info ? etr_vkn_pol_info() : NULL;
    if (!p || !p->resolved) return;   // (the class is not known yet: ask again later)
    pthread_mutex_lock(&g_mu);
    if (!atomic_load(&g_ready)) {
        vkn_drv_cfg c; memset(&c, 0, sizeof c);
        c.resolved = 1; c.family = p->family; c.driver_id = p->driver; c.ubo_dyn = 1;
        uint16_t from = 0;
        c.noout = row(VKN_RB_NOOUT_MASK, "DM_GFX_NOOUT_MASK", vkn_policy_noout_mask_default(p->family), VKN_DRV_E_NOOUT, &from);
        c.serial = row(VKN_RB_PIPE_SERIAL, "DM_GFX_PIPE_SERIAL", vkn_policy_pipe_serial_default(p->family), VKN_DRV_E_SERIAL, &from);
        c.rebind = row(VKN_RB_CLEAR_REBIND, "DM_GFX_CLEAR_REBIND", vkn_policy_clear_rebind_default(p->driver), VKN_DRV_E_REBIND, &from);
        c.bias_x2 = row(VKN_RB_DEPTH_BIAS_X2, "DM_GFX_DEPTH_BIAS_X2", vkn_policy_depth_bias_x2_default(p->driver), VKN_DRV_E_BIAS, &from);
        c.from_env = from;
        g_applied_mode = p->mode;
        LOG("[vkn] driver corrections (4.3): class %s (family %s, driverID %u%s): DM_GFX_NOOUT_MASK=%d (%s), DM_GFX_PIPE_SERIAL=%d (%s), "
            "DM_GFX_CLEAR_REBIND=%d (%s), DM_GFX_DEPTH_BIAS_X2=%d (%s)%s; census line \"[vkn] driver corrections:\"",
            vkn_policy_class_name(p->cls), vkn_policy_family_name(p->family), p->driver, p->sim_cls >= 0 ? ", the model's" : "",
            c.noout, (from & VKN_DRV_E_NOOUT) ? "env" : "policy", c.serial, (from & VKN_DRV_E_SERIAL) ? "env" : "policy",
            c.rebind, (from & VKN_DRV_E_REBIND) ? "env" : "policy", c.bias_x2, (from & VKN_DRV_E_BIAS) ? "env" : "policy",
            p->mode == VKN_NATIVE ? "" : " - DM_VK_NATIVE is not 1: decided only, nothing applied");
        if (p->mode != VKN_NATIVE) { c.noout = c.serial = c.rebind = c.bias_x2 = 0; }
        g_cfg = c;
        atomic_store_explicit(&g_ready, 1, memory_order_release);
    }
    pthread_mutex_unlock(&g_mu);
}
const vkn_drv_cfg *vkn_drv(void) {
    if (atomic_load_explicit(&g_ready, memory_order_acquire)) return &g_cfg;
    resolve();
    return atomic_load_explicit(&g_ready, memory_order_acquire) ? &g_cfg : &k_none;
}

// ---------------------------------------------------------------- the creation lock
int vkn_drv_lock(void) {
    if (!vkn_drv()->serial) return 0;
    pthread_mutex_lock(&g_own);
    atomic_fetch_add_explicit(&c_locked, 1, RLX);
    return 1;
}
void vkn_drv_unlock(int took) { if (took) pthread_mutex_unlock(&g_own); }

// ---------------------------------------------------------------- depth bias, clears
float vkn_drv_bias_scale(void) { return vkn_drv()->bias_x2 ? 2.0f : 1.0f; }
void vkn_drv_bias_note(void) { atomic_fetch_add_explicit(&c_bias, 1, RLX); }
void etr_vkn_draw_forget_binds(int ctx) __attribute__((weak));
void vkn_drv_cleared_ctx(int ctx) {
    const vkn_drv_cfg *c = vkn_drv();
    if (!c->rebind) return;
    if (etr_vkn_draw_forget_binds) etr_vkn_draw_forget_binds(ctx);
    atomic_fetch_add_explicit(&c_rebinds, 1, RLX);
    if (!atomic_exchange(&g_told_rebind, 1)) LOG("[vkn] driver corrections: binds forgotten after vkCmdClearAttachments (driverID %u, DM_GFX_CLEAR_REBIND)", c->driver_id);
}
void vkn_drv_cleared(void) {}   // (DOS2's entry: route B passes the context, vkn_drv_cleared_ctx)

// ---------------------------------------------------------------- colour-output facts of modules
int etr_vkn_drv_spv_noout(const uint32_t *w, size_t n) {
    if (!w || n < 5 || w[0] != 0x07230203u) return -1;
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return -1;
    uint8_t *f = calloc(bound, 1);   // bit 0 Output variable, bit 1 BuiltIn FragDepth / FragStencilRef, bit 2 other BuiltIn
    if (!f) return -1;
    int frag = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t op = w[i] & 0xffffu, wc = w[i] >> 16;
        if (!wc || i + wc > n) { free(f); return -1; }
        if (op == 15 && wc >= 3 && w[i + 1] == 4) frag = 1;                          // OpEntryPoint Fragment
        else if (op == 59 && wc >= 4 && w[i + 3] == 3 && w[i + 2] < bound) f[w[i + 2]] |= 1;   // OpVariable ... Output
        else if (op == 71 && wc >= 4 && w[i + 2] == 11 && w[i + 1] < bound)             // OpDecorate id BuiltIn b
            f[w[i + 1]] |= (w[i + 3] == 22 || w[i + 3] == 5014) ? 2 : 4;                 // FragDepth / FragStencilRefEXT; anything else (SampleMask 20)
        i += wc;
    }
    int colour = 0;
    for (uint32_t id = 0; id < bound && !colour; id++) if ((f[id] & 1) && (f[id] & 6) != 2) colour = 1;   // an Output that is not only depth / stencil ref
    free(f);
    return frag ? !colour : -1;
}
// handle -> fact (1 no colour, 2 colour, 3 not a fragment module); open addressing, grown at 3/4; creation / build time only (a mutex)
static pthread_mutex_t g_fmu = PTHREAD_MUTEX_INITIALIZER;
static struct fent { uint64_t h; uint8_t v; } *g_ft; static uint32_t g_fcap, g_fn;
static uint32_t fslot(uint64_t h, uint32_t cap) { return (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1); }
static void fput_locked(uint64_t h, uint8_t v) {
    if ((g_fn + 1) * 4 > g_fcap * 3) {
        const uint32_t nc = g_fcap ? g_fcap * 2 : 4096; struct fent *t = calloc(nc, sizeof *t);
        if (!t) return;
        for (uint32_t i = 0; i < g_fcap; i++) if (g_ft[i].h) { uint32_t s = fslot(g_ft[i].h, nc); while (t[s].h) s = (s + 1) & (nc - 1); t[s] = g_ft[i]; }
        free(g_ft); g_ft = t; g_fcap = nc;
    }
    uint32_t s = fslot(h, g_fcap);
    while (g_ft[s].h && g_ft[s].h != h) s = (s + 1) & (g_fcap - 1);
    if (!g_ft[s].h) g_fn++;
    g_ft[s].h = h; g_ft[s].v = v;
}
static uint8_t fget(uint64_t h) {
    uint8_t v = 0;
    pthread_mutex_lock(&g_fmu);
    if (g_fcap) { uint32_t s = fslot(h, g_fcap); while (g_ft[s].h && g_ft[s].h != h) s = (s + 1) & (g_fcap - 1); if (g_ft[s].h == h) v = g_ft[s].v; }
    pthread_mutex_unlock(&g_fmu);
    return v;
}
void vkn_drv_module_note(VkShaderModule m, const uint32_t *words, size_t n) {
    if (!m) return;
    // [5.5f.10 / review 30] the facts serve DM_GFX_NOOUT_MASK alone: once the corrections are decided with it off (Adreno / Turnip, the
    // phone's profile), no parse of the module's SPIR-V (5380 parses + a calloc of its id bound each at the start); still parsed before
    // the decision (the class is not known yet) and with it on
    const vkn_drv_cfg *c = vkn_drv();
    if (c->resolved && !c->noout) { atomic_fetch_add_explicit(&c_fskip, 1, RLX); return; }
    const int r = etr_vkn_drv_spv_noout(words, n);
    const uint8_t v = r == 1 ? 1 : r == 0 ? 2 : 3;
    atomic_fetch_add_explicit(&c_facts[v - 1], 1, RLX);
    pthread_mutex_lock(&g_fmu); fput_locked((uint64_t)(uintptr_t)m, v); pthread_mutex_unlock(&g_fmu);
}
void vkn_drv_module_forget(VkShaderModule m) {   // (kept as "unknown": a reused handle is noted again at its creation)
    if (!m) return;
    pthread_mutex_lock(&g_fmu);
    if (g_fcap) { uint32_t s = fslot((uint64_t)(uintptr_t)m, g_fcap); while (g_ft[s].h && g_ft[s].h != (uint64_t)(uintptr_t)m) s = (s + 1) & (g_fcap - 1); if (g_ft[s].h) g_ft[s].v = 0; }
    pthread_mutex_unlock(&g_fmu);
}
int vkn_drv_pso_noout(VkShaderModule fs, uint32_t natt, VkPipelineColorBlendAttachmentState *att) {
    if (!natt || !att || !vkn_drv()->noout) return 0;
    VkColorComponentFlags any = 0;
    for (uint32_t i = 0; i < natt; i++) any |= att[i].colorWriteMask;
    if (!any) return 0;   // nothing written anyway
    const uint8_t v = fs ? fget((uint64_t)(uintptr_t)fs) : 1;
    if (v == 2) { atomic_fetch_add_explicit(&c_kept, 1, RLX); return 0; }
    if (v != 1) { atomic_fetch_add_explicit(&c_unknown, 1, RLX); return 0; }   // (no facts: the mask stays as the key says)
    for (uint32_t i = 0; i < natt; i++) att[i].colorWriteMask = 0;
    atomic_fetch_add_explicit(fs ? &c_masked : &c_nofs, 1, RLX);
    return 1;
}

// ---------------------------------------------------------------- census, tests
void vkn_drv_stats_get(vkn_drv_stats *s) {
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->noout_masked = atomic_load(&c_masked); s->noout_nofs = atomic_load(&c_nofs); s->noout_kept = atomic_load(&c_kept); s->noout_unknown = atomic_load(&c_unknown);
    s->bias_x2 = atomic_load(&c_bias); s->rebinds = atomic_load(&c_rebinds); s->locked = atomic_load(&c_locked); s->facts_skipped = atomic_load(&c_fskip);
}
void vkn_drv_census(void) { etr_vkn_drv_census(); }
void etr_vkn_drv_census(void) {
    if (!atomic_load_explicit(&g_ready, memory_order_acquire)) return;
    static uint64_t last; vkn_drv_stats s; vkn_drv_stats_get(&s);
    const uint64_t sum = s.noout_masked + s.noout_nofs + s.noout_kept + s.noout_unknown + s.bias_x2 + s.rebinds + s.locked + atomic_load(&c_facts[0]) + atomic_load(&c_facts[1]) + s.facts_skipped;
    if (sum == last) return;
    last = sum;
    const vkn_drv_cfg *c = &g_cfg;
    LOG("[vkn] driver corrections: family %s driverID %u | noout %d: pipelines masked %llu (no fragment stage %llu), kept (writes colour) %llu, "
        "no facts %llu; modules: fragment without colour %llu, with colour %llu, other %llu, not parsed (noout off) %llu | serial %d: creations locked %llu | rebind %d: "
        "clears %llu | bias x2 %d: bias sets %llu%s",
        vkn_policy_family_name(c->family), c->driver_id, c->noout, (unsigned long long)s.noout_masked, (unsigned long long)s.noout_nofs,
        (unsigned long long)s.noout_kept, (unsigned long long)s.noout_unknown, (unsigned long long)atomic_load(&c_facts[0]),
        (unsigned long long)atomic_load(&c_facts[1]), (unsigned long long)atomic_load(&c_facts[2]), (unsigned long long)s.facts_skipped, c->serial, (unsigned long long)s.locked,
        c->rebind, (unsigned long long)s.rebinds, c->bias_x2, (unsigned long long)s.bias_x2, g_applied_mode == VKN_NATIVE ? "" : " (not applied: DM_VK_NATIVE != 1)");
}
void vkn_drv_test_set(const vkn_drv_cfg *c) {
    pthread_mutex_lock(&g_mu);
    if (c) { g_cfg = *c; g_cfg.resolved = 1; g_applied_mode = VKN_NATIVE; atomic_store_explicit(&g_ready, 1, memory_order_release); }
    else atomic_store_explicit(&g_ready, 0, memory_order_release);
    pthread_mutex_unlock(&g_mu);
}
void etr_vkn_drv_test_reset(void) {
    vkn_drv_test_set(NULL);
    pthread_mutex_lock(&g_fmu); free(g_ft); g_ft = NULL; g_fcap = g_fn = 0; pthread_mutex_unlock(&g_fmu);
    atomic_store(&c_masked, 0); atomic_store(&c_nofs, 0); atomic_store(&c_kept, 0); atomic_store(&c_unknown, 0); atomic_store(&c_bias, 0);
    atomic_store(&c_rebinds, 0); atomic_store(&c_locked, 0); for (int i = 0; i < 3; i++) atomic_store(&c_facts[i], 0); atomic_store(&c_fskip, 0);
    atomic_store(&g_told_rebind, 0);
}
