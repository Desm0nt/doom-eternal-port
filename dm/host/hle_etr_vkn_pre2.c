// [ETERNAL route B] Roadmap 5.4, first half: the shading draws of surfaces hidden for a while recorded as series - see hle_etr_vkn_pre2.h
// (what is held, why exact, the order rules, the switches). One list per context: a context records on one thread at a time (the engine's
// job order; P3's chunks are contexts of their own), so a list needs no lock. The predictor table is shared (every context, the feedback
// of every recording): relaxed 64-bit words, a lost update only makes a prediction worse, never a picture.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_vis.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_pre2.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = ETR_CTX_REC, TN = 1 << ETR_PRE2_TBITS };
void etr_vkn_sort_flush(int ctx) __attribute__((weak));            // hle_etr_vkn_sort.c: what the sort / the merge hold came first
void etr_vkn_vis_cond_close(int ctx) __attribute__((weak));        // hle_etr_vkn_vis.c: no block over the held draws
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
#pragma weak etr_ctx_name

static int g_inst, g_mode, g_n = 2, g_key, g_min, g_vb = 1, g_t_noset;   // [5.4в] g_min DM_VK_NATIVE_PRE2_MIN, g_vb DM_VK_NATIVE_PRE2_VB
int etr_vkn_pre2_mode(void) { return g_inst ? g_mode : 0; }
int etr_vkn_pre2_min_mode(void) { return g_inst ? g_min : 0; }

// ---------------------------------------------------------------- the predictor
// entry: [63:32] the tag with bit 0 set (0 = empty), [7:0] verdicts "hidden" in a row (saturating), [23:8] the slot of the last verdict + 1
static _Atomic uint64_t g_t[TN];
static uint32_t t_index(uint32_t tag) { return (uint32_t)(((tag | 1u) * 0x9e3779b1u) >> (32 - ETR_PRE2_TBITS)); }
uint32_t etr_vkn_pre2_sig(const void *prog, uint64_t ib, uint32_t count, uint32_t slot) {
    uint64_t h = (uint64_t)(uintptr_t)prog * 0x9e3779b97f4a7c15ull;
    h ^= ib + 0x632be59bd9b4e019ull + (h << 6) + (h >> 2);
    h ^= (uint64_t)count * 0xff51afd7ed558ccdull;
    if (g_key) h ^= (uint64_t)(slot + 1) * 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 29;
    uint32_t t = (uint32_t)h & ~1u;
    return t ? t : 2u;
}
int etr_vkn_pre2_want(uint32_t tag) {
    if (!g_n) return 1;
    const uint64_t e = atomic_load_explicit(&g_t[t_index(tag)], RLX);
    return (uint32_t)(e >> 32) == (tag | 1u) && (uint32_t)(e & 0xff) >= (uint32_t)g_n;
}

// ---------------------------------------------------------------- statistics
enum { S_SEEN = ETR_PRE2_K_SEEN, S_KN = ETR_PRE2_K_N, S_FL = S_KN, S_HELD = S_FL + ETR_PRE2_W_N, S_RUNS, S_RUN_DRAWS, S_SINGLE, S_ALONE, S_CHECKS, S_BAD,
       S_LOST, S_NS, S_FLUSHES, S_N };
// [5.4в] [0] the EQUAL lists (5.4), [1] the MIN / MAX lists (the pre-pass)
typedef struct { _Atomic uint64_t s[2][S_N]; } __attribute__((aligned(64))) cstat;
static cstat g_c[CTX_N];
static inline void cinc2(int c, int m, int k, uint64_t v) { atomic_store_explicit(&g_c[c].s[m][k], atomic_load_explicit(&g_c[c].s[m][k], RLX) + v, RLX); }   // (one writer a context)
static inline void cinc(int c, int k, uint64_t v) { cinc2(c, 0, k, v); }
static uint64_t tot2(int m, int k) { uint64_t v = 0; for (int c = 0; c < CTX_N; c++) v += atomic_load_explicit(&g_c[c].s[m][k], RLX); return v; }
static uint64_t tot(int k) { return tot2(0, k); }
// the feedback's verdicts (several recordings may begin at once: atomics, one add per recording)
enum { F_HELD_HID, F_HELD_VIS, F_FREE_HID, F_FREE_VIS, F_SLOT_SAME, F_SLOT_DIFF, F_RECS, F_N };
static _Atomic uint64_t g_f[F_N];
static _Atomic uint64_t g_why[2][24];   // why a run ended (ETR_MRG_R_*: what keeps the series short); [5.4в] [1] the MIN lists
static const char *const k_fname[F_N] = {"held_hidden", "held_visible", "free_hidden", "free_visible", "slot_same", "slot_diff", "fb_recs"};
static const char *const k_sname[S_N] = {"seen", "pred", "noteq", "noprog", "alone", "taken", "fl_pass", "fl_keep", "fl_vis", "fl_full", "fl_cb", "held", "runs", "run_draws",
                                         "single", "alone_run", "checks", "bad", "lost", "ns", "flushes"};
_Static_assert(sizeof k_sname / sizeof *k_sname == S_N, "names");
uint64_t etr_vkn_pre2_stat(const char *n) {
    if (!strncmp(n, "min:", 4)) { for (int k = 0; k < S_N; k++) if (!strcmp(n + 4, k_sname[k])) return tot2(1, k); return 0; }   // [5.4в]
    for (int k = 0; k < S_N; k++) if (!strcmp(n, k_sname[k])) return tot(k);
    for (int k = 0; k < F_N; k++) if (!strcmp(n, k_fname[k])) return atomic_load(&g_f[k]);
    return 0;
}
void etr_vkn_pre2_note(int ctx, int what) { if (ctx >= 0 && ctx < CTX_N && what >= 0 && what < ETR_PRE2_K_N) cinc(ctx, S_SEEN + what, 1); }
void etr_vkn_pre2_note_min(int ctx, int what) { if (ctx >= 0 && ctx < CTX_N && what >= 0 && what < ETR_PRE2_K_N) cinc2(ctx, 1, S_SEEN + what, 1); }

void etr_vkn_pre2_feedback(int vctx, uint32_t *w, uint32_t cap, int fold_mode) {
    (void)vctx;
    if (!g_inst || !g_mode || !w || !cap) return;
    const uint32_t n = w[3] < cap ? w[3] : cap;
    uint64_t f[F_N] = {0};
    for (uint32_t i = 0; i < n; i++) {
        uint32_t *e = w + VKN_VIS_C_HDR + 4ull * i;
        const uint32_t cw = e[0], tag = e[3];
        if (!cw || !tag) continue;
        e[3] = 0;   // (read once: a recording of this slot that is not armed leaves the region as it is)
        const uint32_t *rc = w + VKN_VIS_C_HDR + 4ull * cap + 5ull * i;
        const int hidden = fold_mode == 2 ? w[VKN_VIS_C_HDR + 9ull * cap + i] == 0 : rc[1] == 0;
        const uint32_t slot = (cw & 0x7fffffffu) - 1u;
        f[(tag & 1) ? (hidden ? F_HELD_HID : F_HELD_VIS) : (hidden ? F_FREE_HID : F_FREE_VIS)]++;
        _Atomic uint64_t *te = &g_t[t_index(tag)];
        const uint64_t old = atomic_load_explicit(te, RLX);
        uint32_t streak = 0;
        if ((uint32_t)(old >> 32) == (tag | 1u)) {
            streak = (uint32_t)(old & 0xff);
            const uint32_t ls = (uint32_t)(old >> 8) & 0xffff;
            if (ls) f[ls == (slot & 0xffff) + 1 ? F_SLOT_SAME : F_SLOT_DIFF]++;
        }
        streak = hidden ? (streak < 255 ? streak + 1 : 255) : 0;
        atomic_store_explicit(te, (uint64_t)(tag | 1u) << 32 | (uint64_t)(((slot & 0xffff) + 1) & 0xffff) << 8 | streak, RLX);
        f[F_RECS]++;
    }
    for (int k = 0; k < F_N; k++) if (f[k]) atomic_fetch_add_explicit(&g_f[k], f[k], RLX);
}

// ---------------------------------------------------------------- the held lists
typedef struct { etr_vkn_pkt p; etr_vkn_mx x; } hdraw;
typedef struct { VkCommandBuffer cb; hdraw *d; uint32_t n, cap; const etr_vkn_pkt **pp; const etr_vkn_mx **xp; uint32_t *ord; int cls; } __attribute__((aligned(64))) hlist;
static hlist g_l[CTX_N];
int etr_vkn_pre2_held(int ctx) { return ctx >= 0 && ctx < CTX_N ? (int)g_l[ctx].n : 0; }
int etr_vkn_pre2_held_class(int ctx) { return ctx >= 0 && ctx < CTX_N && g_l[ctx].n ? g_l[ctx].cls : ETR_SORT_C_KEEP; }

static inline uint64_t mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h; }
uint64_t etr_vkn_pre2_group(const etr_vkn_pkt *p, const etr_vkn_mx *x) {
    uint64_t h = 0x84222325cbf29ce4ull;
    h = mix(h, (uint64_t)(uintptr_t)p->pipe); h = mix(h, (uint64_t)(uintptr_t)x->mpipe); h = mix(h, (uint64_t)(uintptr_t)x->wset);
    h = mix(h, (uint64_t)(uintptr_t)p->pl); h = mix(h, (uint64_t)(uintptr_t)p->wpl); h = mix(h, p->si); h = mix(h, p->ndyn);
    h = mix(h, (uint64_t)(uintptr_t)p->hs[0]); h = mix(h, (uint64_t)(uintptr_t)p->hs[1]); h = mix(h, (uint64_t)(uintptr_t)x->cset);
    h = mix(h, (uint64_t)(uintptr_t)p->ib); h = mix(h, p->itype); h = mix(h, x->used); h = mix(h, (uint64_t)(uintptr_t)x->mp);
    for (uint32_t s = 0; s < ETR_SORT_NVB; s++) if (x->used >> s & 1) { h = mix(h, s < p->nvb ? (uint64_t)(uintptr_t)p->vb[s] : 0); h = mix(h, x->stride[s]); }
    for (uint32_t q = 0; q < p->ndyn && q < ETR_SORT_NDYN; q++) if (!x->mp || x->mp->dword[q] < 0) h = mix(h, p->dyn[q] | (uint64_t)q << 32);   // (a delta block may differ)
    const uint8_t *dv = (const uint8_t *)&p->dv;
    for (size_t k = 0; k + 8 <= sizeof p->dv; k += 8) { uint64_t v; memcpy(&v, dv + k, 8); h = mix(h, v); }
    return h ? h : 1;
}
// [5.4в 1.12] + the writer's dynamic offset (min: a MIN list - etr_vkn_merge_pair does not compare it, the run binds its first draw's) and the
// streams' base class (vb): m = the smallest vbo / stride of the used strided streams, each stream's vbo - m x stride (an unstrided one: its
// vbo). Equal classes -> the streams' offsets differ by one k x stride: etr_vkn_merge_pair's single vertexOffset holds.
uint64_t etr_vkn_pre2_group2(const etr_vkn_pkt *p, const etr_vkn_mx *x, int min, int vb) {
    uint64_t h = etr_vkn_pre2_group(p, x);
    if (min) h = mix(h, 0x5a17ull << 32 | p->wdyn);
    if (vb) {
        uint64_t m = UINT64_MAX;
        for (uint32_t s = 0; s < ETR_SORT_NVB && s < p->nvb; s++) if ((x->used >> s & 1) && x->stride[s]) { const uint64_t f = p->vbo[s] / x->stride[s]; if (f < m) m = f; }
        if (m == UINT64_MAX) m = 0;
        for (uint32_t s = 0; s < ETR_SORT_NVB; s++) if (x->used >> s & 1) h = mix(h, s < p->nvb ? (uint64_t)p->vbo[s] - (x->stride[s] ? m * x->stride[s] : 0) : 0);
    }
    return h ? h : 1;
}
// a stable counting sort by group (the groups in the order of their first draws) - O(n) over an open-addressing table
void etr_vkn_pre2_order(const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, uint32_t *order) { etr_vkn_pre2_order2(p, x, n, order, 0, 0); }
void etr_vkn_pre2_order2(const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, uint32_t *order, int min, int vb) {
    for (uint32_t i = 0; i < n; i++) order[i] = i;
    if (n < 3) return;
    uint32_t hs = 16; while (hs < 2 * n) hs <<= 1;
    uint64_t *hk = calloc(hs, sizeof *hk); uint32_t *hv = malloc(sizeof *hv * hs), *bid = malloc(sizeof *bid * n), *cnt = calloc(n + 1, sizeof *cnt);
    if (hk && hv && bid && cnt) {
        uint32_t nb = 0;
        for (uint32_t i = 0; i < n; i++) {
            const uint64_t key = min || vb ? etr_vkn_pre2_group2(p[i], x[i], min, vb) : etr_vkn_pre2_group(p[i], x[i]);
            uint32_t h = (uint32_t)(key >> 40) & (hs - 1);
            while (hk[h] && hk[h] != key) h = (h + 1) & (hs - 1);
            if (!hk[h]) { hk[h] = key; hv[h] = nb++; }
            bid[i] = hv[h]; cnt[bid[i] + 1]++;
        }
        for (uint32_t b = 1; b <= nb; b++) cnt[b] += cnt[b - 1];
        for (uint32_t i = 0; i < n; i++) order[cnt[bid[i]]++] = i;
    }
    free(hk); free(hv); free(bid); free(cnt);
}
static uint64_t p2_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void etr_vkn_pre2_flush(int ctx, int why) {
    if (ctx < 0 || ctx >= CTX_N) return;
    hlist *l = &g_l[ctx];
    const uint32_t n = l->n; if (!n) return;
    const uint64_t t0 = p2_ns();
    const int mk = l->cls != ETR_SORT_C_EQUAL, verify = mk ? g_min == 2 : g_mode == 2;   // [5.4в] the MIN list: its census, its own switch
    l->n = 0;   // (first: the sort's flush below never comes back here, but a nested pass end might)
    if (etr_vkn_sort_flush) etr_vkn_sort_flush(ctx);          // whatever the sort / the merge hold arrived before the draw that flushes us
    if (etr_vkn_vis_cond_close) etr_vkn_vis_cond_close(ctx);  // (a block of a later draw that could not take a record must not cover these)
    for (uint32_t i = 0; i < n; i++) { l->pp[i] = &l->d[i].p; l->xp[i] = &l->d[i].x; }
    etr_vkn_pre2_order2(l->pp, l->xp, n, l->ord, mk, g_vb);
    const etr_vkn_pkt **op = (const etr_vkn_pkt **)malloc(sizeof *op * n); const etr_vkn_mx **ox = (const etr_vkn_mx **)malloc(sizeof *ox * n);
    etr_vkn_series_st st; memset(&st, 0, sizeof st);
    if (op && ox) {
        for (uint32_t i = 0; i < n; i++) { op[i] = l->pp[l->ord[i]]; ox[i] = l->xp[l->ord[i]]; }
        etr_vkn_merge_series(ctx, l->cb, op, ox, n, verify, &st);
    } else etr_vkn_merge_series(ctx, l->cb, l->pp, l->xp, n, verify, &st);   // (no memory: arrival order)
    free(op); free(ox);
    if (why >= 0 && why < ETR_PRE2_W_N) cinc2(ctx, mk, S_FL + why, 1);
    cinc2(ctx, mk, S_FLUSHES, 1); cinc2(ctx, mk, S_HELD, n); cinc2(ctx, mk, S_RUNS, st.runs); cinc2(ctx, mk, S_RUN_DRAWS, st.run_draws); cinc2(ctx, mk, S_SINGLE, st.single);
    for (int k = 1; k < 24; k++) if (st.why[k]) atomic_fetch_add_explicit(&g_why[mk][k], st.why[k], RLX);
    cinc2(ctx, mk, S_ALONE, st.alone); cinc2(ctx, mk, S_CHECKS, st.checks); cinc2(ctx, mk, S_BAD, st.bad); cinc2(ctx, mk, S_NS, p2_ns() - t0);
    if (st.bad && atomic_load_explicit(&g_c[ctx].s[mk][S_BAD], RLX) <= st.bad)
        LOG(RED "[vkn] pre2 [5.4%s] verify: a run's records differ from what its draws bind (context %d; the draws were recorded one by one)", mk ? "в, MIN" : "", ctx);
}
static int take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, int cls) {
    const int mk = cls != ETR_SORT_C_EQUAL;
    hlist *l = &g_l[ctx];
    if (l->n && l->cb != cb) { cinc2(ctx, l->cls != ETR_SORT_C_EQUAL, S_LOST, l->n); l->n = 0; }   // (a recording that never ended: its pass ended through the hook otherwise)
    if (l->n && l->cls != cls) etr_vkn_pre2_flush(ctx, ETR_PRE2_W_KEEP);   // [5.4в] (one class a list; the draw path flushes first anyway)
    if (!l->cap) {
        l->d = malloc(sizeof *l->d * ETR_PRE2_CAP); l->pp = malloc(sizeof *l->pp * ETR_PRE2_CAP); l->xp = malloc(sizeof *l->xp * ETR_PRE2_CAP); l->ord = malloc(sizeof *l->ord * ETR_PRE2_CAP);
        if (!l->d || !l->pp || !l->xp || !l->ord) { free(l->d); free(l->pp); free(l->xp); free(l->ord); l->d = NULL; l->pp = NULL; l->xp = NULL; l->ord = NULL; return 0; }
        l->cap = ETR_PRE2_CAP;
    }
    if (l->n >= l->cap) etr_vkn_pre2_flush(ctx, ETR_PRE2_W_FULL);
    hdraw *d = &l->d[l->n++];
    d->p = *p; d->x = *x;
    if (mk && g_t_noset) d->p.set = VK_NULL_HANDLE;   // [5.4г] host tests: the phone's held MIN draw (5.15б: its full set deferred, never made)
    if (!mk) d->x.tag = x->tag | 1u;   // (bit 0: held - the feedback tells hits from misses; a MIN draw has no "в" condition: no tag)
    l->cb = cb; l->cls = cls;
    cinc2(ctx, mk, S_SEEN + ETR_PRE2_K_TAKEN, 1);
    return 1;
}
int etr_vkn_pre2_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x) {
    if (!g_inst || !g_mode || ctx < 0 || ctx >= CTX_N || !cb || !p || !x) return 0;
    return take(ctx, cb, p, x, ETR_SORT_C_EQUAL);
}
int etr_vkn_pre2_take_min(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, int cls) {
    if (!g_inst || !g_min || ctx < 0 || ctx >= CTX_N || !cb || !p || !x || (cls != ETR_SORT_C_MIN && cls != ETR_SORT_C_MAX)) return 0;
    return take(ctx, cb, p, x, cls);
}

// ---------------------------------------------------------------- install / census
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_pre2_install(void) {
    if (g_inst || etr_vkn_mode() != VKN_NATIVE) return;
    g_mode = env_int("DM_VK_NATIVE_PRE2", 1); if (g_mode < 0 || g_mode > 2) g_mode = 1;
    g_n = env_int("DM_VK_NATIVE_PRE2_N", 2); if (g_n < 0) g_n = 0; if (g_n > 255) g_n = 255;
    g_key = env_int("DM_VK_NATIVE_PRE2_KEY", 0) != 0;
    g_min = env_int("DM_VK_NATIVE_PRE2_MIN", 1); if (g_min < 0 || g_min > 2) g_min = 1;   // [5.4в]
    g_vb = env_int("DM_VK_NATIVE_PRE2_VB", 1) != 0;
    g_inst = 1;
    if (g_mode) vkn_vis_c_host(1);
    static const char *const k_m[3] = {"off (every draw its own command, as before 5.4)", "series: shading draws hidden for a while held and recorded as indirect multi-draws",
                                       "verify (held and grouped, run records checked, drawn one by one)"};
    LOG("[vkn] pre2 (5.4): DM_VK_NATIVE_PRE2=%d = %s; hidden %d verdicts in a row (DM_VK_NATIVE_PRE2_N, 0 = every eligible draw), slot in the signature %d "
        "(DM_VK_NATIVE_PRE2_KEY); census every 10 s", g_mode, k_m[g_mode], g_n, g_key);
    static const char *const k_mm[3] = {"off (the pre-pass through its records as before 5.4в)", "the pre-pass's MIN / MAX draws held and recorded as series",
                                        "verify (held and grouped, run records checked, drawn one by one with full sets)"};
    LOG("[vkn] pre2 min (5.4в): DM_VK_NATIVE_PRE2_MIN=%d = %s; DM_VK_NATIVE_PRE2_VB=%d (%s)", g_min, k_mm[g_min], g_vb,
        g_vb ? "held draws grouped by their streams' base class too" : "grouped as before 5.4в");
}
static void census_min(void);
void etr_vkn_pre2_census(void) {
    if (!g_inst) return;
    census_min();
    if (!g_mode) return;
    static uint64_t last[S_N], flast[F_N], wlast[24], pf;
    uint64_t d[S_N], fd[F_N], ft[F_N];
    for (int k = 0; k < S_N; k++) { const uint64_t v = tot(k); d[k] = v - last[k]; last[k] = v; }
    for (int k = 0; k < F_N; k++) { ft[k] = atomic_load(&g_f[k]); fd[k] = ft[k] - flast[k]; flast[k] = ft[k]; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    if (!d[S_SEEN] && !d[S_HELD] && !fd[F_RECS]) return;
    const double fr = df ? (double)df : 1.0;
    const double cmds = (double)(d[S_HELD] - d[S_RUN_DRAWS] + d[S_RUNS]);
    char why[600]; int wa = 0; why[0] = '-'; why[1] = 0;
    for (int k = 1; k < 24 && k < ETR_MRG_R_N && wa < (int)sizeof why - 80; k++) {
        const uint64_t v = atomic_load(&g_why[0][k]), dv = v - wlast[k]; wlast[k] = v;
        if (dv) wa += snprintf(why + wa, sizeof why - (size_t)wa, "%s%s %.1f", wa ? ", " : "", etr_vkn_merge_rwhy(k), (double)dv / fr);
    }
    const uint64_t hv = fd[F_HELD_HID] + fd[F_HELD_VIS], sl = fd[F_SLOT_SAME] + fd[F_SLOT_DIFF];
    LOG("%s[vkn] pre2/10s [5.4] (PRE2=%d, N=%d, KEY=%d): \"в\" draws through the counter %.1f a frame, predicted hidden %.1f, HELD %.1f (not held: not EQUAL %.1f, no merged program %.1f, "
        "not runnable %.1f) -> draw commands %.1f instead of %.1f (-%.1f %%: runs %.1f of %.1f draws, single %.1f); why a series ended (a frame): %s; lists recorded a frame %.1f (pass end %.1f, a draw that does not "
        "commute %.1f, a visibility entry %.1f, full %.1f), CPU of the recording %.2f us a held draw; GPU verdicts: held and hidden %.1f, held but VISIBLE %.1f (%.1f %%, drawn by its "
        "series), drawn alone but hidden %.1f, visible %.1f; slot of the surface as last time %.1f %%; [=2] runs checked %llu, MISMATCHES %llu; lost %llu",
        d[S_BAD] || d[S_LOST] ? RED : "", g_mode, g_n, g_key, (double)d[S_SEEN] / fr, (double)d[S_SEEN + ETR_PRE2_K_PRED] / fr, (double)d[S_HELD] / fr,
        (double)d[S_SEEN + ETR_PRE2_K_NOTEQ] / fr, (double)d[S_SEEN + ETR_PRE2_K_NOPROG] / fr, (double)d[S_SEEN + ETR_PRE2_K_ALONE] / fr,
        cmds / fr, (double)d[S_HELD] / fr, d[S_HELD] ? 100.0 * ((double)d[S_HELD] - cmds) / (double)d[S_HELD] : 0.0, (double)d[S_RUNS] / fr, (double)d[S_RUN_DRAWS] / fr,
        (double)d[S_SINGLE] / fr, why, (double)d[S_FLUSHES] / fr, (double)d[S_FL + ETR_PRE2_W_PASS] / fr, (double)d[S_FL + ETR_PRE2_W_KEEP] / fr, (double)d[S_FL + ETR_PRE2_W_VIS] / fr,
        (double)d[S_FL + ETR_PRE2_W_FULL] / fr, d[S_HELD] ? (double)d[S_NS] / 1000.0 / (double)d[S_HELD] : 0.0,
        (double)fd[F_HELD_HID] / fr, (double)fd[F_HELD_VIS] / fr, hv ? 100.0 * (double)fd[F_HELD_VIS] / (double)hv : 0.0, (double)fd[F_FREE_HID] / fr, (double)fd[F_FREE_VIS] / fr,
        sl ? 100.0 * (double)fd[F_SLOT_SAME] / (double)sl : 0.0, (unsigned long long)d[S_CHECKS], (unsigned long long)d[S_BAD], (unsigned long long)d[S_LOST]);
}
// [5.4в 1.12] the MIN lists (the pre-pass)
static void census_min(void) {
    if (!g_min) return;
    static uint64_t last[S_N], wlast[24], pf;
    uint64_t d[S_N];
    for (int k = 0; k < S_N; k++) { const uint64_t v = tot2(1, k); d[k] = v - last[k]; last[k] = v; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    char why[600]; int wa = 0; why[0] = '-'; why[1] = 0;
    for (int k = 1; k < 24 && k < ETR_MRG_R_N; k++) {
        const uint64_t v = atomic_load(&g_why[1][k]), dv = v - wlast[k]; wlast[k] = v;
        if (dv && wa < (int)sizeof why - 80) wa += snprintf(why + wa, sizeof why - (size_t)wa, "%s%s %.1f", wa ? ", " : "", etr_vkn_merge_rwhy(k), (double)dv / (df ? (double)df : 1.0));
    }
    if (!d[S_SEEN] && !d[S_HELD]) return;
    const double fr = df ? (double)df : 1.0, cmds = (double)(d[S_HELD] - d[S_RUN_DRAWS] + d[S_RUNS]);
    LOG("%s[vkn] pre2 min/10s [5.4в] (PRE2_MIN=%d, VB=%d): MIN / MAX record draws offered %.1f a frame, HELD %.1f (not held: no merged program %.1f, not runnable %.1f) -> draw "
        "commands %.1f instead of %.1f (-%.1f %%: runs %.1f of %.1f draws, single %.1f); why a series ended (a frame): %s; lists recorded a frame %.1f (pass end %.1f, a draw that "
        "does not commute %.1f, a visibility entry %.1f, full %.1f), CPU of the recording %.2f us a held draw; [=2] runs checked %llu, MISMATCHES %llu; lost %llu; NOT DRAWN (no full set, the run failed) %llu since start",
        d[S_BAD] || d[S_LOST] ? RED : "", g_min, g_vb, (double)d[S_SEEN] / fr, (double)d[S_HELD] / fr, (double)d[S_SEEN + ETR_PRE2_K_NOPROG] / fr,
        (double)d[S_SEEN + ETR_PRE2_K_ALONE] / fr, cmds / fr, (double)d[S_HELD] / fr, d[S_HELD] ? 100.0 * ((double)d[S_HELD] - cmds) / (double)d[S_HELD] : 0.0,
        (double)d[S_RUNS] / fr, (double)d[S_RUN_DRAWS] / fr, (double)d[S_SINGLE] / fr, why, (double)d[S_FLUSHES] / fr, (double)d[S_FL + ETR_PRE2_W_PASS] / fr,
        (double)d[S_FL + ETR_PRE2_W_KEEP] / fr, (double)d[S_FL + ETR_PRE2_W_VIS] / fr, (double)d[S_FL + ETR_PRE2_W_FULL] / fr,
        d[S_HELD] ? (double)d[S_NS] / 1000.0 / (double)d[S_HELD] : 0.0, (unsigned long long)d[S_CHECKS], (unsigned long long)d[S_BAD], (unsigned long long)d[S_LOST],
        (unsigned long long)etr_vkn_merge_stat("noset"));
}
void etr_vkn_pre2_test_min(int min_mode, int vb) { g_min = min_mode; g_vb = vb; }
void etr_vkn_pre2_test_noset(int on) { g_t_noset = on; }   // [5.4г 1.12]
void etr_vkn_pre2_test_reset(int mode, int n_hidden, int key_slot) {
    for (int c = 0; c < CTX_N; c++) { g_l[c].n = 0; for (int m = 0; m < 2; m++) for (int k = 0; k < S_N; k++) atomic_store(&g_c[c].s[m][k], 0); }
    for (int k = 0; k < F_N; k++) atomic_store(&g_f[k], 0);
    for (int m = 0; m < 2; m++) for (int k = 0; k < 24; k++) atomic_store(&g_why[m][k], 0);
    for (int i = 0; i < TN; i++) atomic_store(&g_t[i], 0);
    g_mode = mode; g_n = n_hidden; g_key = key_slot; g_inst = 1;
    vkn_vis_c_host(mode != 0);
}
#endif
