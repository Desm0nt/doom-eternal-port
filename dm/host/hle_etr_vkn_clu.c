// [ETERNAL route B, roadmap 5.6 2.12] Our cluster binning instead of the game's: the table of our modules and the switch
// (hle_etr_vkn_clu.h: what, why, how it is checked). The module itself: hle_etr_vkn_clu_bin.comp (generated words: _clu_bin.inc).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_clu.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

static const uint32_t k_bin[] = {
#include "hle_etr_vkn_clu_bin.inc"
};
// the bundle it replaces and the set-0 bindings it writes: s10 decal bits, s12 light bits, s14 visible lights, s15 box bits
enum { KEY_BIN = 0 };
static const struct { uint64_t key; const uint32_t *w; size_t n; uint32_t out[4]; } k_mods[] = {
    {0x5ffdc1511671ad21ull, k_bin, sizeof k_bin / 4, {71, 83, 95, 101}},
};
enum { NMODS = sizeof k_mods / sizeof *k_mods, NSKIP = 8 };

static int g_mode = -1; static uint64_t g_skip[NSKIP]; static int g_nskip; static uint64_t g_alias;
static _Atomic uint64_t c_n[ETR_CLU_N_COUNT];
static _Atomic uint64_t g_last_ne_key;

static void read_env(void) {
    const char *e = getenv("DM_VK_NATIVE_CLUSTER");
    g_mode = e && *e ? atoi(e) : ETR_CLU_ON;
    if (g_mode < ETR_CLU_OFF || g_mode > ETR_CLU_VERIFY) g_mode = ETR_CLU_ON;
    g_nskip = 0;
    e = getenv("DM_VK_NATIVE_CLUSTER_SKIP");
    for (const char *p = e; p && *p && g_nskip < NSKIP;) {
        char *end = NULL; const uint64_t k = strtoull(p, &end, 16);
        if (end == p) break;
        g_skip[g_nskip++] = k; p = *end == ',' ? end + 1 : end;
    }
}
int etr_vkn_clu_mode(void) { if (g_mode < 0) read_env(); return g_mode; }
static int find(uint64_t key) {
    if (etr_vkn_clu_mode() == ETR_CLU_OFF) return -1;
    for (int i = 0; i < g_nskip; i++) if (g_skip[i] == key) return -1;
    if (g_alias && key == g_alias) return KEY_BIN;
    for (int i = 0; i < NMODS; i++) if (k_mods[i].key == key) return i;
    return -1;
}
const uint32_t *etr_vkn_clu_words(uint64_t key, size_t *n) {
    const int i = find(key);
    if (i < 0) { if (n) *n = 0; return NULL; }
    if (n) *n = k_mods[i].n;
    return k_mods[i].w;
}
int etr_vkn_clu_outputs(uint64_t key, uint32_t *b, int cap) {
    const int i = find(key);
    if (i < 0) return 0;
    int n = 0; for (int k = 0; k < 4 && n < cap; k++) if (k_mods[i].out[k]) b[n++] = k_mods[i].out[k];
    return n;
}
void etr_vkn_clu_note(int what, uint64_t key) {
    if (what < 0 || what >= ETR_CLU_N_COUNT) return;
    atomic_fetch_add_explicit(&c_n[what], 1, RLX);
    if (what == ETR_CLU_N_NE) atomic_store_explicit(&g_last_ne_key, key, RLX);
}
uint64_t etr_vkn_clu_stat(int what) { return what >= 0 && what < ETR_CLU_N_COUNT ? atomic_load(&c_n[what]) : 0; }
void etr_vkn_clu_test_reset(uint64_t alias_key) {
    g_mode = -1; g_alias = alias_key; read_env();
    for (int i = 0; i < ETR_CLU_N_COUNT; i++) atomic_store(&c_n[i], 0);
    atomic_store(&g_last_ne_key, 0);
}
void etr_vkn_clu_census(void) {
    static uint64_t last;
    uint64_t v[ETR_CLU_N_COUNT], k = 0;
    for (int i = 0; i < ETR_CLU_N_COUNT; i++) { v[i] = atomic_load(&c_n[i]); k = k * 31 + v[i]; }
    if (!k || k == last) return;
    last = k;
    char sk[8 * 18 + 2]; int o = 0; sk[0] = 0;
    for (int i = 0; i < g_nskip; i++) o += snprintf(sk + o, sizeof sk - (size_t)o, "%s%016llx", i ? "," : "", (unsigned long long)g_skip[i]);
    const int red = v[ETR_CLU_N_NE] || v[ETR_CLU_N_FAIL];
    char ne[96] = "";
    if (v[ETR_CLU_N_NE]) snprintf(ne, sizeof ne, " (the last: bundle %016llx; DM_VK_NATIVE_CLUSTER_SKIP=<key> keeps the game's)", (unsigned long long)atomic_load(&g_last_ne_key));
    LOG("%s[vkn] cluster [5.6] (DM_VK_NATIVE_CLUSTER=%d, skip %s): our modules built %llu (failed %llu), as the verify twin %llu; dispatches of ours %llu; "
        "verify: compared %llu: equal %llu, DIFFER %llu%s, not compared %llu",
        red ? RED : "", g_mode, o ? sk : "-", (unsigned long long)v[ETR_CLU_N_BUILT], (unsigned long long)v[ETR_CLU_N_FAIL], (unsigned long long)v[ETR_CLU_N_TWIN],
        (unsigned long long)v[ETR_CLU_N_DISP], (unsigned long long)v[ETR_CLU_N_CMP], (unsigned long long)v[ETR_CLU_N_EQ], (unsigned long long)v[ETR_CLU_N_NE], ne,
        (unsigned long long)v[ETR_CLU_N_SKIP]);
}
#endif
