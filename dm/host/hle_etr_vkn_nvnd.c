// [ETERNAL route B 7.3 3.12] NVN directly: route B's own NVN loader, the census of what route B still calls in the HLE NVN code, the
// per-entry census. What and why: hle_etr_vkn_nvnd.h. Callers: hle_etr_vkn.c (boot, install, census), gfx/nvn/hle_nvn.c nvn_lookup (the
// loader), the doors' call sites (hle_etr_vkn_frame.c, _pace.c, _make.c, _pool.c, _nonvn.c, _tex.c, _stack.c: ETR_NU).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_nvnd.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// ---------------------------------------------------------------- the doors into the rest of the host (weak: host tests link without them)
void *etr_vkn_own_resolve(const char *name, void ***cell) __attribute__((weak));        // hle_etr_vkn.c (7.3)
int etr_vkn_entry_count(void) __attribute__((weak));                                     // hle_etr_vkn.c (3.4)
int etr_vkn_entry_info(int k, const char **name, int *hle, int *native) __attribute__((weak));
int etr_vkn_direct_calls(void) __attribute__((weak));                                    // hle_etr_vkn_direct.c (1.1)
void *etr_vkn_direct_entry(unsigned i, const char *name, void **impl) __attribute__((weak));
int etr_vkn_nonvn_mask(void) __attribute__((weak));                                      // hle_etr_vkn_nonvn.c (3.4)
uint64_t etr_vkn_nonvn_cmd_tokens(void) __attribute__((weak));                           // hle_etr_vkn_nonvn.c (7.3)
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));                             // hle_etr_vkn_frame.c
void *dm_nvn_lookup_hle(const char *name) __attribute__((weak));                         // gfx/nvn/hle_nvn.c (7.3): the HLE's own answer
uint64_t nvn_thunk_calls(const char **top, uint64_t *top_n) __attribute__((weak));       // gfx/nvn/hle_nvn.c: every call through a thunk
typedef struct { _Atomic uint64_t cnt; void *fn; } nd_slot;                              // gfx/nvn/hle_nvn.c nvn_slot_t
extern nd_slot nvn_slot[] __attribute__((weak));
extern _Atomic uint64_t nvn_prof_ticks[] __attribute__((weak));                          // DM_NVN_PROF: ns a slot (Android: mach time = ns)
extern const char *nvn_names[] __attribute__((weak));
enum { NFUNC = 523 };   // gfx/nvn/nvn_count.h NVN_NFUNC

static int g_on, g_mask, g_cen, g_ld;   // written by boot / install (before any guest thread / before the game's loader runs)
static const char *g_ld_why = "not installed";
static int env_mask(const char *n, int dflt, int max) {
    const char *e = getenv(n); if (!e || !*e) return dflt;
    char *end = NULL; const long v = strtol(e, &end, 0);
    if (*end || v < 0 || v > max) { LOG(RED "[vkn] %s=%s: not 0..%d: using %d", n, e, max, dflt); return dflt; }
    return (int)v;
}
int etr_vkn_nvnd_boot(int mode) {
    static int done; if (done) return g_mask; done = 1;
    if (mode != 1) return 0;
    g_mask = env_mask("DM_VK_NATIVE_NVNDIRECT", ETR_ND_ALL, ETR_ND_ALL);
    g_cen = env_mask("DM_VK_NATIVE_NVNCEN", 0, 1);
#ifdef DM_NO_HLE_NVN
    if (g_cen) { LOG(RED "[vkn] NVN (7.3): DM_VK_NATIVE_NVNCEN=1 times the entries through the HLE's thunks, not in this build (7.3б): off"); g_cen = 0; }
#endif
    if (g_cen && !getenv("DM_NVN_PROF")) setenv("DM_NVN_PROF", "1", 1);   // (before the direct boot reads it and before the HLE's slots are made)
    g_on = 1;
    LOG("[vkn] NVN (7.3): DM_VK_NATIVE_NVNDIRECT=%d (route B's loader %s, command memory %s), DM_VK_NATIVE_NVNCEN=%d%s", g_mask,
        g_mask & ETR_ND_LOADER ? "wanted" : "off", g_mask & ETR_ND_CMDMEM ? "left alone (no records, our handles)" : "BEGIN / END records as before",
        g_cen, g_cen ? " (the per-entry census: DM_NVN_PROF=1, the entries through the HLE's timing thunks, route B's loader off)" : "");
    return g_mask;
}
int etr_vkn_nvnd_mask(void) { return g_on ? (g_mask & ~ETR_ND_LOADER) | (g_ld ? ETR_ND_LOADER : 0) : 0; }

// ---------------------------------------------------------------- counters
typedef struct { _Atomic uint64_t n; char pad[56]; } nd_ctr;
static nd_ctr g_door[ETR_NU_N], g_door_ns[ETR_NU_N];
static _Atomic uint64_t c_asked, c_ours, c_getproc, c_to_hle, c_stubs, c_unknown, c_stub_calls;
// the load: the thunks' counts / times at the first present (NVNCEN)
static uint64_t g_load_cnt[NFUNC], g_load_ns[NFUNC]; static _Atomic int g_load_taken;
static void load_snapshot(void) {
    if (!g_cen || !&nvn_slot || atomic_exchange(&g_load_taken, 1)) return;
    for (int i = 0; i < NFUNC; i++) { g_load_cnt[i] = atomic_load_explicit(&nvn_slot[i].cnt, RLX); g_load_ns[i] = &nvn_prof_ticks ? atomic_load_explicit(&nvn_prof_ticks[i], RLX) : 0; }
}
void etr_vkn_nu_hit(int k) {
    if (k < 0 || k >= ETR_NU_N) return;
    if (!atomic_fetch_add_explicit(&g_door[k].n, 1, RLX) && k == ETR_NU_FRAME_MARK) load_snapshot();
}
int etr_vkn_nu_timing(void) { return g_cen; }
void etr_vkn_nu_time(int k, uint64_t ns) { if (k >= 0 && k < ETR_NU_N) atomic_fetch_add_explicit(&g_door_ns[k].n, ns, RLX); }
void etr_vkn_nvnd_stats_get(etr_vkn_nvnd_stats *s) {
    s->asked = atomic_load(&c_asked); s->ours = atomic_load(&c_ours); s->getproc = atomic_load(&c_getproc); s->to_hle = atomic_load(&c_to_hle);
    s->stubs = atomic_load(&c_stubs); s->unknown = atomic_load(&c_unknown); s->stub_calls = atomic_load(&c_stub_calls);
    for (int k = 0; k < ETR_NU_N; k++) { s->door[k] = atomic_load(&g_door[k].n); s->door_ns[k] = atomic_load(&g_door_ns[k].n); }
    s->tokens = etr_vkn_nonvn_cmd_tokens ? etr_vkn_nonvn_cmd_tokens() : 0;
}

// ---------------------------------------------------------------- our red stubs for the names main never calls (no HLE linked)
enum { NSTUB = 600 };
static const char *g_sname[NSTUB];
static _Atomic uint64_t g_scalls[NSTUB];
static int g_nstub; static pthread_mutex_t g_stub_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t stub_hit(int i) {
    atomic_fetch_add_explicit(&c_stub_calls, 1, RLX);
    const uint64_t n = atomic_fetch_add_explicit(&g_scalls[i], 1, RLX);
    if (n < 2 || !(n & (n - 1))) LOG(RED "[vkn] NVN (7.3): %s called (%llu): an entry main was never seen calling (no HLE linked): route B's stub returns 0", g_sname[i] ? g_sname[i] : "?", (unsigned long long)n + 1);
    return 0;
}
#define S_(a, b, c) static uint64_t nd_s##a##b##c(void) { return stub_hit((a) * 100 + (b) * 10 + (c)); }
#define S_C(a, b) S_(a, b, 0) S_(a, b, 1) S_(a, b, 2) S_(a, b, 3) S_(a, b, 4) S_(a, b, 5) S_(a, b, 6) S_(a, b, 7) S_(a, b, 8) S_(a, b, 9)
#define S_B(a) S_C(a, 0) S_C(a, 1) S_C(a, 2) S_C(a, 3) S_C(a, 4) S_C(a, 5) S_C(a, 6) S_C(a, 7) S_C(a, 8) S_C(a, 9)
S_B(0) S_B(1) S_B(2) S_B(3) S_B(4) S_B(5)
#define T_(a, b, c) (void *)nd_s##a##b##c,
#define T_C(a, b) T_(a, b, 0) T_(a, b, 1) T_(a, b, 2) T_(a, b, 3) T_(a, b, 4) T_(a, b, 5) T_(a, b, 6) T_(a, b, 7) T_(a, b, 8) T_(a, b, 9)
#define T_B(a) T_C(a, 0) T_C(a, 1) T_C(a, 2) T_C(a, 3) T_C(a, 4) T_C(a, 5) T_C(a, 6) T_C(a, 7) T_C(a, 8) T_C(a, 9)
static void *const k_stub[NSTUB] = {T_B(0) T_B(1) T_B(2) T_B(3) T_B(4) T_B(5)};
static void *stub_for(const char *name) {
    int i = -1, fresh = 0;
    pthread_mutex_lock(&g_stub_mu);
    for (int k = 0; k < g_nstub; k++) if (!strcmp(g_sname[k], name)) { i = k; break; }
    if (i < 0 && g_nstub < NSTUB) { i = g_nstub++; g_sname[i] = strdup(name); fresh = 1; if (!g_sname[i]) { g_nstub--; i = -1; } }
    pthread_mutex_unlock(&g_stub_mu);
    if (i < 0) { if (!atomic_fetch_add(&c_unknown, 1)) LOG(RED "[vkn] NVN (7.3): more than %d names without a function: %s gets NULL", NSTUB, name); return NULL; }
    if (fresh) atomic_fetch_add(&c_stubs, 1);
    return k_stub[i];
}

// ---------------------------------------------------------------- the loader
static void *ld_getproc(const void *dev, const char *name) { (void)dev; return etr_vkn_nvnd_lookup(name); }   // nvnDeviceGetProcAddress
void etr_vkn_nvnd_install(void) {
    static int done; if (done || !g_on) return; done = 1;
    const char *why = NULL;
    if (!(g_mask & ETR_ND_LOADER)) why = "DM_VK_NATIVE_NVNDIRECT bit 1 clear";
    else if (g_cen) why = "DM_VK_NATIVE_NVNCEN=1 (the entries through the HLE's timing thunks)";
    else if (getenv("DM_NVN_COUNT") || getenv("DM_NVN_PROF") || getenv("DM_NVN_TRACE")) why = "DM_NVN_COUNT / _PROF / _TRACE (the HLE's thunks count / time / trace)";
    else if (!etr_vkn_direct_calls || !etr_vkn_direct_calls()) why = "DM_VK_NATIVE_DIRECT is not 1 (the entries need the big-stack wrapper)";
    else if (!etr_vkn_nonvn_mask || !(etr_vkn_nonvn_mask() & 2)) why = "DM_VK_NATIVE_NONVN bit 2 clear (the natives' fallbacks are the HLE's functions)";
    else if (!etr_vkn_own_resolve) why = "no entry table (hle_etr_vkn.c)";
#ifdef DM_NO_HLE_NVN
    if (why) { LOG(RED "[vkn] NVN (7.3): the HLE NVN is not in this build: route B's loader answers anyway (%s)", why); why = NULL; }
#endif
    g_ld = !why; g_ld_why = why ? why : "";
    LOG("[vkn] NVN (7.3): the game's NVN loader answered by %s%s%s", g_ld ? "route B (GetProcAddress ours, the 180 entries our functions, the rest " : "the HLE (",
        g_ld ? (dm_nvn_lookup_hle ? "the HLE's thunks: names main never calls)" : "our red stubs: names main never calls)") : why, g_ld ? "" : ")");
}
void *etr_vkn_nvnd_lookup(const char *name) {
    if (!g_ld) return NULL;
    atomic_fetch_add_explicit(&c_asked, 1, RLX);
    if (!name) { if (!atomic_fetch_add(&c_unknown, 1)) LOG(RED "[vkn] NVN (7.3): the loader was asked for a NULL name"); return NULL; }
    if (!strcmp(name, "nvnDeviceGetProcAddress")) { atomic_fetch_add_explicit(&c_getproc, 1, RLX); return (void *)ld_getproc; }
    void **cell = NULL; void *f = etr_vkn_own_resolve ? etr_vkn_own_resolve(name, &cell) : NULL;
    if (f) {
        if (etr_vkn_direct_entry && cell) { void *d = etr_vkn_direct_entry(~0u, name, cell); if (d) f = d; }   // (1.1's bookkeeping: the cell must not change later)
        atomic_fetch_add_explicit(&c_ours, 1, RLX); return f;
    }
    if (dm_nvn_lookup_hle) { void *r = dm_nvn_lookup_hle(name); if (r) { atomic_fetch_add_explicit(&c_to_hle, 1, RLX); return r; } }
    return stub_for(name);
}

// ---------------------------------------------------------------- census
typedef struct { uint64_t v; int i; } nd_top;
static int top_cmp(const void *a, const void *b) { const uint64_t x = ((const nd_top *)a)->v, y = ((const nd_top *)b)->v; return x < y ? 1 : x > y ? -1 : 0; }
// the per-entry lines (NVNCEN): `cnt` / `ns` over `frames` (0 = the load: totals, not a frame)
static void entry_line(const char *what, const uint64_t *cnt, const uint64_t *ns, uint64_t frames) {
    enum { TOPN = 14 };
    nd_top tc[NFUNC], tt[NFUNC]; int n = 0; uint64_t all = 0, all_ns = 0;
    for (int i = 0; i < NFUNC; i++) { if (!cnt[i]) continue; tc[n] = (nd_top){cnt[i], i}; tt[n] = (nd_top){ns[i], i}; n++; all += cnt[i]; all_ns += ns[i]; }
    qsort(tc, (size_t)n, sizeof *tc, top_cmp); qsort(tt, (size_t)n, sizeof *tt, top_cmp);
    const double d = frames ? (double)frames : 1.0;
    char a[1500], b[1500]; int oa = 0, ob = 0; a[0] = b[0] = 0;
    for (int k = 0; k < n && k < TOPN; k++) {
        const int i = tc[k].i, j = tt[k].i;
        if (oa < (int)sizeof a - 90) oa += snprintf(a + oa, sizeof a - (size_t)oa, "%s%s %.1f (%.1f us)", k ? ", " : "", nvn_names[i] + 3, cnt[i] / d, ns[i] / d / 1e3);
        if (tt[k].v && ob < (int)sizeof b - 90) ob += snprintf(b + ob, sizeof b - (size_t)ob, "%s%s %.1f us (%.1f)", k ? ", " : "", nvn_names[j] + 3, ns[j] / d / 1e3, cnt[j] / d);
    }
    LOG("[vkn] NVN census (7.3, DM_VK_NATIVE_NVNCEN=1) %s: %.1f calls of %d entries, %.1f us (our functions inside the HLE's timing thunk: the thunk's counter and two clock reads a call included); "
        "top by calls: %s; top by time: %s", what, all / d, n, all_ns / d / 1e3, a, b);
}
void etr_vkn_nvnd_census(void) {
    if (!g_on) return;
    static etr_vkn_nvnd_stats p; static uint64_t pf, pthunk, last_sig; static int load_done;
    static uint64_t pc[NFUNC], pn[NFUNC];
    etr_vkn_nvnd_stats s; etr_vkn_nvnd_stats_get(&s);
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f - pf;
    const char *top = NULL; uint64_t top_n = 0; const uint64_t thunk = nvn_thunk_calls ? nvn_thunk_calls(&top, &top_n) : 0;
    uint64_t sig = f * 3 + thunk * 5 + s.asked * 7 + s.stub_calls * 11 + s.tokens * 13;
    for (int k = 0; k < ETR_NU_N; k++) sig += s.door[k] * (uint64_t)(17 + 2 * k);
    if (sig == last_sig) return;
    last_sig = sig;
    const double d = df ? (double)df : 1.0;
#define PF(k) ((s.door[k] - p.door[k]) / d)
    char tm[200] = "";
    if (g_cen) snprintf(tm, sizeof tm, " (%.1f us a frame: mark %.1f, feed %.1f, CPU feed %.1f)",
                        (s.door_ns[ETR_NU_FRAME_MARK] - p.door_ns[ETR_NU_FRAME_MARK] + s.door_ns[ETR_NU_PRESENT_FEED] - p.door_ns[ETR_NU_PRESENT_FEED] + s.door_ns[ETR_NU_CPU_FEED] - p.door_ns[ETR_NU_CPU_FEED]) / d / 1e3,
                        (s.door_ns[ETR_NU_FRAME_MARK] - p.door_ns[ETR_NU_FRAME_MARK]) / d / 1e3, (s.door_ns[ETR_NU_PRESENT_FEED] - p.door_ns[ETR_NU_PRESENT_FEED]) / d / 1e3,
                        (s.door_ns[ETR_NU_CPU_FEED] - p.door_ns[ETR_NU_CPU_FEED]) / d / 1e3);
    const int red = s.stub_calls != p.stub_calls || s.unknown;
    LOG("%s[vkn] NVN (7.3): DM_VK_NATIVE_NVNDIRECT=%d: the game's loader %s%s%s (names asked %llu: our functions %llu, GetProcAddress %llu, to the HLE's thunks %llu, our stubs %llu, "
        "unknown %llu; stub calls %llu); calls through the HLE's thunks %llu since start, %.2f a frame over the last %llu frames%s%s; "
        "route B in the HLE NVN code a frame (present service, not NVN entries): frame mark %.2f, present feed %.2f, CPU feed %.2f, pace now / wait / period %.2f / %.2f / %.2f%s; "
        "since start (load, streaming): sparse pools %llu, host ranges %llu, MapVirtual %llu, dma-buf %llu, page users %llu, serials %llu, big-stack switches %llu; "
        "command memory: %s (recordings named by our number %llu)",
        red ? RED : "", g_mask, g_ld ? "answered by route B" : "answered by the HLE", g_ld ? "" : ": ", g_ld ? "" : g_ld_why,
        (unsigned long long)s.asked, (unsigned long long)s.ours, (unsigned long long)s.getproc, (unsigned long long)s.to_hle, (unsigned long long)s.stubs,
        (unsigned long long)s.unknown, (unsigned long long)s.stub_calls, (unsigned long long)thunk, (thunk - pthunk) / d, (unsigned long long)df,
        top ? ", most: " : "", top ? top + 3 : "",
        PF(ETR_NU_FRAME_MARK), PF(ETR_NU_PRESENT_FEED), PF(ETR_NU_CPU_FEED), PF(ETR_NU_PACE_NOW), PF(ETR_NU_PACE_WAIT), PF(ETR_NU_PACE_PERIOD), tm,
        (unsigned long long)s.door[ETR_NU_SPARSE_POOL], (unsigned long long)s.door[ETR_NU_VPOOL_HOST], (unsigned long long)s.door[ETR_NU_MAPV],
        (unsigned long long)s.door[ETR_NU_PHYS_DMABUF], (unsigned long long)s.door[ETR_NU_PHYS_USERS], (unsigned long long)s.door[ETR_NU_SERIAL],
        (unsigned long long)s.door[ETR_NU_BIGSTACK], etr_vkn_nvnd_mask() & ETR_ND_CMDMEM ? "left alone" : "BEGIN / END records", (unsigned long long)s.tokens);
#undef PF
    if (g_cen && &nvn_slot && &nvn_names && &nvn_prof_ticks) {
        if (!load_done && atomic_load(&g_load_taken)) {   // the load: start -> the first present
            load_done = 1; entry_line("load (start -> the first frame, totals)", g_load_cnt, g_load_ns, 0);
            memcpy(pc, g_load_cnt, sizeof pc); memcpy(pn, g_load_ns, sizeof pn); pf = 1;
        }
        if (load_done && f > pf) {
            uint64_t c[NFUNC], t[NFUNC];
            for (int i = 0; i < NFUNC; i++) {
                const uint64_t ci = atomic_load_explicit(&nvn_slot[i].cnt, RLX), ti = atomic_load_explicit(&nvn_prof_ticks[i], RLX);
                c[i] = ci - pc[i]; t[i] = ti - pn[i]; pc[i] = ci; pn[i] = ti;
            }
            char w[80]; snprintf(w, sizeof w, "a frame over %llu frames", (unsigned long long)(f - pf));
            entry_line(w, c, t, f - pf);
        }
    }
    p = s; pf = f; pthunk = thunk;
}

#ifdef DM_NO_HLE_NVN
// [7.4] the HLE NVN (gfx/nvn/hle_nvn.c) is not in the build: route B owns the import (its loader runs whatever the switches say: install)
HLE_FORCE("nvnBootstrapLoader", "NVN: route B's own loader (7.3), no HLE NVN in this build", void *, etr_vkn_nvnd_bootstrap, const char *name) {
    void *r = etr_vkn_nvnd_lookup(name);
    if (!r) LOG(RED "[vkn] NVN (7.3): nvnBootstrapLoader(%s): no answer", name ? name : "(null)");
    return r;
}
#endif
#endif
