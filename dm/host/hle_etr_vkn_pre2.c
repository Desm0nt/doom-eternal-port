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
int etr_vkn_hiz_take(int ctx, const etr_vkn_pkt *p, etr_vkn_hzd *hz) __attribute__((weak));   // [5.4г 1.12] hle_etr_vkn_hiz.c: a phase-2 draw
int etr_vkn_hiz_holding(int ctx) __attribute__((weak));
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
#pragma weak etr_ctx_name

static int g_inst, g_mode, g_n = 2, g_key, g_min, g_vb = 1, g_t_noset;   // [5.4в] g_min DM_VK_NATIVE_PRE2_MIN, g_vb DM_VK_NATIVE_PRE2_VB
static int g_fbmark = 1;   // [5.15з 2.12] DM_VK_NATIVE_PRE2_FBMARK (etr_vkn_pre2_feedback)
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
       S_LOST, S_NS, S_FLUSHES, S_HZ_DEFER, S_HZ_CULL, S_HZ_PLAIN, S_HZ_LOST, S_NOMEM, S_N };   // [5.4г] phase 2: kept, recorded through the test / without it, lost
// [5.5f.7] S_NOMEM: flushes that had no working memory (the draws one at a time, no series)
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
static const char *const k_sname[S_N] = {"seen", "pred", "noteq", "noprog", "alone", "taken", "fl_pass", "fl_keep", "fl_vis", "fl_full", "fl_cb", "fl_hiz", "held", "runs", "run_draws",
                                         "single", "alone_run", "checks", "bad", "lost", "ns", "flushes", "hz_defer", "hz_cull", "hz_plain", "hz_lost", "nomem"};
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
    // [5.15з 2.12] read once by the header's mark (vkn_vis.h VKN_VIS_C_READ: a recording of this slot that is not armed leaves the region as it
    // is), not by a store into every entry's tag (1400 lines dirtied a shading chunk); DM_VK_NATIVE_PRE2_FBMARK=0: the old way
    if (g_fbmark && w[VKN_VIS_C_READ] == VKN_VIS_C_READ_MARK) return;
    const uint32_t n = w[3] < cap ? w[3] : cap;
    uint64_t f[F_N] = {0};
    for (uint32_t i = 0; i < n; i++) {
        uint32_t *e = w + VKN_VIS_C_HDR + 4ull * i;
        const uint32_t cw = e[0], tag = e[3];
        if (!cw || !tag) continue;
        if (!g_fbmark) e[3] = 0;   // (read once: a recording of this slot that is not armed leaves the region as it is)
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
    if (g_fbmark) w[VKN_VIS_C_READ] = VKN_VIS_C_READ_MARK;
    for (int k = 0; k < F_N; k++) if (f[k]) atomic_fetch_add_explicit(&g_f[k], f[k], RLX);
}

// ---------------------------------------------------------------- the held lists
// [5.15з 2.12] key: the draw's group (etr_vkn_pre2_group2), taken at the take while the draw path's packet is hot - the flush's order reads
// 8 bytes a draw, not its cold ~2 KB; p / x hold only their used parts (etr_vkn_pkt_copy / etr_vkn_mx_copy) and go to the series by reference
typedef struct { etr_vkn_pkt p; etr_vkn_mx x; etr_vkn_hzd hz; uint8_t ph; uint64_t key; } hdraw;   // [5.4г] ph 2: a phase-2 draw (hz its box)
// [5.15з] scr: the flush's working arrays (pointers, order, the sort's table), kept between flushes (scr_busy: a nested flush mallocs its own)
typedef struct { VkCommandBuffer cb; hdraw *d; uint32_t n, cap; uint8_t *scr; size_t scap; int scr_busy; int cls; } __attribute__((aligned(64))) hlist;
static hlist g_l[CTX_N];
// [5.4г 1.12] the phase-2 draws kept for the loop's boundary: pointers into the held list's arrays, which a deferring flush RETAINS (the
// list gets another array: nothing is copied); the arrays come back to the free list once the phase-2 draws are recorded
enum { P2_RET = 16 };
typedef struct { VkCommandBuffer cb; hdraw **ptr; uint32_t n, cap; int cls; hdraw *ret[P2_RET], *freel[P2_RET]; uint32_t nret, nfree; } __attribute__((aligned(64))) p2list;
static p2list g_p2[CTX_N];
int etr_vkn_pre2_held(int ctx) { return ctx >= 0 && ctx < CTX_N ? (int)g_l[ctx].n : 0; }
int etr_vkn_pre2_held_class(int ctx) { return ctx >= 0 && ctx < CTX_N && g_l[ctx].n ? g_l[ctx].cls : ETR_SORT_C_KEEP; }

static inline uint64_t mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h; }
uint64_t etr_vkn_pre2_group(const etr_vkn_pkt *p, const etr_vkn_mx *x) {
    uint64_t h = 0x84222325cbf29ce4ull;
    h = mix(h, (uint64_t)(uintptr_t)p->pipe); h = mix(h, (uint64_t)(uintptr_t)x->mpipe); h = mix(h, (uint64_t)(uintptr_t)x->wset);
    h = mix(h, (uint64_t)(uintptr_t)p->pl); h = mix(h, (uint64_t)(uintptr_t)p->wpl); h = mix(h, p->si); h = mix(h, p->ndyn);
    h = mix(h, (uint64_t)(uintptr_t)p->hs[0]); h = mix(h, (uint64_t)(uintptr_t)p->hs[1]); h = mix(h, (uint64_t)(uintptr_t)x->cset);
    h = mix(h, (uint64_t)(uintptr_t)p->ib); h = mix(h, p->itype); h = mix(h, x->used); h = mix(h, (uint64_t)(uintptr_t)x->mp);
    if (!x->mp || !x->mp->pull)   // ([5.15д] a pulled program binds no stream: its record carries their addresses)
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
    if (vb && !(x->mp && x->mp->pull)) {   // ([5.15д] a pulled program: any streams join a series)
        uint64_t m = UINT64_MAX;
        for (uint32_t s = 0; s < ETR_SORT_NVB && s < p->nvb; s++) if ((x->used >> s & 1) && x->stride[s]) { const uint64_t f = p->vbo[s] / x->stride[s]; if (f < m) m = f; }
        if (m == UINT64_MAX) m = 0;
        for (uint32_t s = 0; s < ETR_SORT_NVB; s++) if (x->used >> s & 1) h = mix(h, s < p->nvb ? (uint64_t)p->vbo[s] - (x->stride[s] ? m * x->stride[s] : 0) : 0);
    }
    return h ? h : 1;
}
// a stable counting sort by group (the groups in the order of their first draws) - O(n) over an open-addressing table
// [5.15з 2.12] the core over the draws' keys (key(i)); w: its working memory, order_words(n) 8-byte words (NULL: allocated here)
static uint32_t order_hs(uint32_t n) { uint32_t hs = 16; while (hs < 2 * n) hs <<= 1; return hs; }
static size_t order_words(uint32_t n) { const uint32_t hs = order_hs(n); return (size_t)hs + (hs + 2ull * n + 2) / 2 + 1; }   // hk[hs], hv[hs] + bid[n] + cnt[n + 1] (u32)
static void order_core(hdraw *const *v, const uint64_t *keys, uint32_t n, uint32_t *order, uint64_t *w) {
    for (uint32_t i = 0; i < n; i++) order[i] = i;
    if (n < 3) return;
    const uint32_t hs = order_hs(n);
    uint64_t *own = w ? NULL : malloc(sizeof *own * order_words(n)); if (!w) w = own;
    if (!w) return;
    uint64_t *hk = w; uint32_t *hv = (uint32_t *)(hk + hs), *bid = hv + hs, *cnt = bid + n;
    memset(hk, 0, sizeof *hk * hs); memset(cnt, 0, sizeof *cnt * (n + 1));
    uint32_t nb = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t key = v ? v[i]->key : keys[i];
        uint32_t h = (uint32_t)(key >> 40) & (hs - 1);
        while (hk[h] && hk[h] != key) h = (h + 1) & (hs - 1);
        if (!hk[h]) { hk[h] = key; hv[h] = nb++; }
        bid[i] = hv[h]; cnt[bid[i] + 1]++;
    }
    for (uint32_t b = 1; b <= nb; b++) cnt[b] += cnt[b - 1];
    for (uint32_t i = 0; i < n; i++) order[cnt[bid[i]]++] = i;
    free(own);
}
void etr_vkn_pre2_order(const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, uint32_t *order) { etr_vkn_pre2_order2(p, x, n, order, 0, 0); }
void etr_vkn_pre2_order2(const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, uint32_t *order, int min, int vb) {
    uint64_t *keys = n >= 3 ? malloc(sizeof *keys * n) : NULL;
    if (!keys) { for (uint32_t i = 0; i < n; i++) order[i] = i; return; }
    for (uint32_t i = 0; i < n; i++) keys[i] = min || vb ? etr_vkn_pre2_group2(p[i], x[i], min, vb) : etr_vkn_pre2_group(p[i], x[i]);
    order_core(NULL, keys, n, order, NULL);
    free(keys);
}
// [5.15з 2.12] the list's working memory for a flush of n draws (words 8-byte words): kept between flushes; a nested flush of the same context
// (never seen, but the series records through the draw path) gets its own (*own: free it)
static uint64_t *scr_get(hlist *l, size_t words, void **own) {
    *own = NULL;
    const size_t need = words * 8;
    if (!l->scr_busy) {
        if (l->scap < need) { size_t c = l->scap ? l->scap : 65536; while (c < need) c *= 2; uint8_t *m = realloc(l->scr, c); if (m) { l->scr = m; l->scap = c; } }
        if (l->scap >= need) { l->scr_busy = 1; return (uint64_t *)(void *)l->scr; }
    }
    *own = malloc(need);
    return (uint64_t *)*own;
}
static void scr_put(hlist *l, void *own) { if (own) free(own); else l->scr_busy = 0; }
static uint64_t p2_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
// record n held draws (v: pointers, any order) grouped into series; cull: phase-2 draws through the boundary's region (their boxes)
// [5.15з 2.12] the order from the keys taken at the take (mk / g_vb as then); the arrays in the list's working memory, the draws by reference
// [5.5f.7 2.12] (review 10) w: emit_words(n) words of working memory; NULL (none to be had): the draws one at a time in the order given, no
// test - nothing allocated on that way (etr_vkn_merge_series of one draw: a run of one when its full set is deferred, else its own record)
static size_t emit_words(uint32_t n) { return 3ull * n + ((size_t)n + 1) / 2 + order_words(n); }
static void emit_w(int ctx, VkCommandBuffer cb, hdraw *const *v, uint32_t n, int verify, int cull, etr_vkn_series_st *st, uint64_t *w) {
    if (!w) {
        for (uint32_t i = 0; i < n; i++) { const etr_vkn_pkt *pp = &v[i]->p; const etr_vkn_mx *xp = &v[i]->x; etr_vkn_merge_series(ctx, cb, &pp, &xp, 1, verify, st); }
        return;
    }
    const etr_vkn_pkt **op = (const etr_vkn_pkt **)(void *)w; const etr_vkn_mx **ox = (const etr_vkn_mx **)(void *)(w + n);
    const etr_vkn_hzd **oh = (const etr_vkn_hzd **)(void *)(w + 2ull * n); uint32_t *ord = (uint32_t *)(void *)(w + 3ull * n);
    order_core(v, NULL, n, ord, w + 3ull * n + ((size_t)n + 1) / 2);
    for (uint32_t i = 0; i < n; i++) { const hdraw *d = v[ord[i]]; op[i] = &d->p; ox[i] = &d->x; oh[i] = &d->hz; }
    etr_vkn_merge_series2(ctx, cb, op, ox, n, verify, st, cull ? oh : NULL);
}
static void emit(int ctx, VkCommandBuffer cb, hdraw *const *v, uint32_t n, int verify, int cull, etr_vkn_series_st *st) {
    hlist *l = &g_l[ctx]; void *own = NULL;
    uint64_t *w = scr_get(l, emit_words(n), &own);
    emit_w(ctx, cb, v, n, verify, cull, st, w);
    if (w) scr_put(l, own);
}
static void count(int ctx, int mk, int why, uint32_t n, const etr_vkn_series_st *st, uint64_t t0) {
    if (why >= 0 && why < ETR_PRE2_W_N) cinc2(ctx, mk, S_FL + why, 1);
    cinc2(ctx, mk, S_FLUSHES, 1); cinc2(ctx, mk, S_HELD, n); cinc2(ctx, mk, S_RUNS, st->runs); cinc2(ctx, mk, S_RUN_DRAWS, st->run_draws); cinc2(ctx, mk, S_SINGLE, st->single);
    for (int k = 1; k < 24; k++) if (st->why[k]) atomic_fetch_add_explicit(&g_why[mk][k], st->why[k], RLX);
    cinc2(ctx, mk, S_ALONE, st->alone); cinc2(ctx, mk, S_CHECKS, st->checks); cinc2(ctx, mk, S_BAD, st->bad); cinc2(ctx, mk, S_NS, p2_ns() - t0);
    if (st->bad && atomic_load_explicit(&g_c[ctx].s[mk][S_BAD], RLX) <= st->bad)
        LOG(RED "[vkn] pre2 [5.4%s] verify: a run's records differ from what its draws bind (context %d; the draws were recorded one by one)", mk ? "в, MIN" : "", ctx);
}
static void p2_release(p2list *q) {   // the retained arrays back to the free list
    for (uint32_t k = 0; k < q->nret; k++) { if (q->nfree < P2_RET) q->freel[q->nfree++] = q->ret[k]; else free(q->ret[k]); }
    q->nret = 0; q->n = 0;
}
// keep the phase-2 draws of the list's array (k of its n): the array is retained, the list gets another one. 0 = kept; -1 = not (no room /
// memory: the caller records them with the list)
static int p2_keep(hlist *l, p2list *q, uint32_t n, uint32_t k) {
    if (q->nret >= P2_RET) return -1;
    if (q->n + k > q->cap) {
        uint32_t c = q->cap ? q->cap : 1024; while (c < q->n + k) c *= 2;
        hdraw **np = realloc(q->ptr, sizeof *np * c); if (!np) return -1;
        q->ptr = np; q->cap = c;
    }
    hdraw *nd = q->nfree ? q->freel[--q->nfree] : malloc(sizeof *nd * ETR_PRE2_CAP);
    if (!nd) return -1;
    for (uint32_t i = 0; i < n; i++) if (l->d[i].ph == 2) q->ptr[q->n++] = &l->d[i];
    q->ret[q->nret++] = l->d; l->d = nd;
    q->cb = l->cb; q->cls = l->cls;
    return 0;
}
void etr_vkn_pre2_flush(int ctx, int why) {
    if (ctx < 0 || ctx >= CTX_N) return;
    hlist *l = &g_l[ctx]; p2list *q = &g_p2[ctx];
    const uint32_t n = l->n;
    const int hold = etr_vkn_hiz_holding && etr_vkn_hiz_holding(ctx);   // [5.4г] (the boundary's own pass end keeps the phase-2 list)
    const int with_q = q->n && !hold && why != ETR_PRE2_W_FULL && why != ETR_PRE2_W_HIZ;
    if (!n && !with_q) return;
    const uint64_t t0 = p2_ns();
    const int mk = n ? l->cls != ETR_SORT_C_EQUAL : 1, verify = mk ? g_min == 2 : g_mode == 2;   // [5.4в] the MIN list: its census, its own switch
    const VkCommandBuffer cb = n ? l->cb : q->cb;
    l->n = 0;   // (first: the sort's flush below never comes back here, but a nested pass end might)
    if (etr_vkn_sort_flush) etr_vkn_sort_flush(ctx);          // whatever the sort / the merge hold arrived before the draw that flushes us
    if (etr_vkn_vis_cond_close) etr_vkn_vis_cond_close(ctx);  // (a block of a later draw that could not take a record must not cover these)
    // [5.4г] phase 2: kept (FULL / HIZ: only draws of the same class and buffer follow until the loop's end), or recorded with the list
    uint32_t k2 = 0;
    if (mk && n && (why == ETR_PRE2_W_FULL || why == ETR_PRE2_W_HIZ) && (!q->n || (q->cb == l->cb && q->cls == l->cls))) for (uint32_t i = 0; i < n; i++) k2 += l->d[i].ph == 2;
    hdraw *const arr = l->d;   // (the array the entries live in: retained when kept)
    const int defer = k2 && !p2_keep(l, q, n, k2);
    // [5.5f.7 2.12] (review 10) the pointers and emit's arrays in one piece of the list's working memory (kept between flushes: no malloc a
    // flush); none to be had: the draws one at a time from where they live (the phase-2 list's first, then the list's) - none lost
    const uint32_t nmax = n + (with_q ? q->n : 0);
    void *own = NULL;
    uint64_t *const w = scr_get(l, (size_t)nmax + 1 + emit_words(nmax), &own);
    hdraw *one[1], **v = w ? (hdraw **)(void *)w : one;
    uint32_t nv = 0, nq = 0;
    etr_vkn_series_st st; memset(&st, 0, sizeof st);
    if (with_q) {
        if (q->cb == cb) {
            for (uint32_t i = 0; i < q->n; i++) { if (w) v[nv++] = q->ptr[i]; else { one[0] = q->ptr[i]; emit_w(ctx, cb, one, 1, verify, 0, &st, NULL); nv++; } }
            nq = q->n;
        } else { cinc2(ctx, 1, S_HZ_LOST, q->n); LOG(RED "[vkn] pre2 hiz [5.4г]: context %d: %u phase-2 draws of another command buffer dropped", ctx, q->n); }
    }
    for (uint32_t i = 0; i < n; i++) {
        if (defer && arr[i].ph == 2) continue;
        if (w) v[nv++] = &arr[i]; else { one[0] = &arr[i]; emit_w(ctx, cb, one, 1, verify, 0, &st, NULL); nv++; }
    }
    if (defer) cinc2(ctx, 1, S_HZ_DEFER, k2);
    if (!w) cinc2(ctx, mk, S_NOMEM, 1);
    if (w && nv) emit_w(ctx, cb, v, nv, verify, 0, &st, w + nmax + 1);
    if (w) scr_put(l, own);
    if (nq) cinc2(ctx, 1, S_HZ_PLAIN, nq);
    if (with_q) p2_release(q);
    count(ctx, mk, why, nv, &st, t0);
}
uint32_t etr_vkn_pre2_hz_pending(int ctx, VkCommandBuffer *cb, int *cls, etr_vkn_dynv *dv) {
    if (ctx < 0 || ctx >= CTX_N) return 0;
    const p2list *q = &g_p2[ctx];
    if (!q->n) return 0;
    if (cb) *cb = q->cb;
    if (cls) *cls = q->cls;
    if (dv) *dv = q->ptr[0]->p.dv;
    return q->n;
}
void etr_vkn_pre2_hz_emit(int ctx, int cull) {
    if (ctx < 0 || ctx >= CTX_N) return;
    p2list *q = &g_p2[ctx];
    const uint32_t n = q->n; if (!n) return;
    if (cull < 0) { cinc2(ctx, 1, S_HZ_LOST, n); p2_release(q); return; }   // (dropped: no pass to record them into)
    const uint64_t t0 = p2_ns();
    etr_vkn_series_st st; memset(&st, 0, sizeof st);
    emit(ctx, q->cb, q->ptr, n, g_min == 2, cull, &st);
    cinc2(ctx, 1, cull ? S_HZ_CULL : S_HZ_PLAIN, n);
    p2_release(q);
    count(ctx, 1, ETR_PRE2_W_HIZ, n, &st, t0);
}
static int take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x, int cls) {
    const int mk = cls != ETR_SORT_C_EQUAL;
    hlist *l = &g_l[ctx];
    if (l->n && l->cb != cb) { cinc2(ctx, l->cls != ETR_SORT_C_EQUAL, S_LOST, l->n); l->n = 0; }   // (a recording that never ended: its pass ended through the hook otherwise)
    if (l->n && l->cls != cls) etr_vkn_pre2_flush(ctx, ETR_PRE2_W_KEEP);   // [5.4в] (one class a list; the draw path flushes first anyway)
    if (!l->cap) {
        l->d = malloc(sizeof *l->d * ETR_PRE2_CAP);
        if (!l->d) return 0;
        l->cap = ETR_PRE2_CAP;
    }
    if (l->n >= l->cap) etr_vkn_pre2_flush(ctx, ETR_PRE2_W_FULL);
    hdraw *d = &l->d[l->n++];
    etr_vkn_pkt_copy(&d->p, p); etr_vkn_mx_copy(&d->x, x, p->ndyn);   // [5.15з 2.12] the used parts only
    d->key = etr_vkn_pre2_group2(p, x, mk, g_vb);                        // [5.15з] (the flush's order: as etr_vkn_pre2_order2 with min = mk, vb = g_vb)
    if (mk && g_t_noset) d->p.set = VK_NULL_HANDLE;   // [5.4г] host tests: the phone's held MIN draw (5.15б: its full set deferred, never made)
    d->ph = 0;   // [5.4г 1.12] a phase-2 draw of the two-phase pre-pass: its box
    if (mk && etr_vkn_hiz_take && etr_vkn_hiz_take(ctx, &d->p, &d->hz)) d->ph = 2;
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
    g_fbmark = env_int("DM_VK_NATIVE_PRE2_FBMARK", 1) != 0;   // [5.15з 2.12]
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
        "series), drawn alone but hidden %.1f, visible %.1f; slot of the surface as last time %.1f %%; [=2] runs checked %llu, MISMATCHES %llu; lost %llu; flushes without memory (one at a time) %llu",
        d[S_BAD] || d[S_LOST] || d[S_NOMEM] ? RED : "", g_mode, g_n, g_key, (double)d[S_SEEN] / fr, (double)d[S_SEEN + ETR_PRE2_K_PRED] / fr, (double)d[S_HELD] / fr,
        (double)d[S_SEEN + ETR_PRE2_K_NOTEQ] / fr, (double)d[S_SEEN + ETR_PRE2_K_NOPROG] / fr, (double)d[S_SEEN + ETR_PRE2_K_ALONE] / fr,
        cmds / fr, (double)d[S_HELD] / fr, d[S_HELD] ? 100.0 * ((double)d[S_HELD] - cmds) / (double)d[S_HELD] : 0.0, (double)d[S_RUNS] / fr, (double)d[S_RUN_DRAWS] / fr,
        (double)d[S_SINGLE] / fr, why, (double)d[S_FLUSHES] / fr, (double)d[S_FL + ETR_PRE2_W_PASS] / fr, (double)d[S_FL + ETR_PRE2_W_KEEP] / fr, (double)d[S_FL + ETR_PRE2_W_VIS] / fr,
        (double)d[S_FL + ETR_PRE2_W_FULL] / fr, d[S_HELD] ? (double)d[S_NS] / 1000.0 / (double)d[S_HELD] : 0.0,
        (double)fd[F_HELD_HID] / fr, (double)fd[F_HELD_VIS] / fr, hv ? 100.0 * (double)fd[F_HELD_VIS] / (double)hv : 0.0, (double)fd[F_FREE_HID] / fr, (double)fd[F_FREE_VIS] / fr,
        sl ? 100.0 * (double)fd[F_SLOT_SAME] / (double)sl : 0.0, (unsigned long long)d[S_CHECKS], (unsigned long long)d[S_BAD], (unsigned long long)d[S_LOST], (unsigned long long)d[S_NOMEM]);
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
        "does not commute %.1f, a visibility entry %.1f, full %.1f), CPU of the recording %.2f us a held draw; [=2] runs checked %llu, MISMATCHES %llu; lost %llu; flushes without memory (one at a time) %llu; NOT DRAWN (no full set, the run failed) %llu since start",
        d[S_BAD] || d[S_LOST] || d[S_NOMEM] ? RED : "", g_min, g_vb, (double)d[S_SEEN] / fr, (double)d[S_HELD] / fr, (double)d[S_SEEN + ETR_PRE2_K_NOPROG] / fr,
        (double)d[S_SEEN + ETR_PRE2_K_ALONE] / fr, cmds / fr, (double)d[S_HELD] / fr, d[S_HELD] ? 100.0 * ((double)d[S_HELD] - cmds) / (double)d[S_HELD] : 0.0,
        (double)d[S_RUNS] / fr, (double)d[S_RUN_DRAWS] / fr, (double)d[S_SINGLE] / fr, why, (double)d[S_FLUSHES] / fr, (double)d[S_FL + ETR_PRE2_W_PASS] / fr,
        (double)d[S_FL + ETR_PRE2_W_KEEP] / fr, (double)d[S_FL + ETR_PRE2_W_VIS] / fr, (double)d[S_FL + ETR_PRE2_W_FULL] / fr,
        d[S_HELD] ? (double)d[S_NS] / 1000.0 / (double)d[S_HELD] : 0.0, (unsigned long long)d[S_CHECKS], (unsigned long long)d[S_BAD], (unsigned long long)d[S_LOST],
        (unsigned long long)d[S_NOMEM], (unsigned long long)etr_vkn_merge_stat("noset"));
    if (d[S_HZ_DEFER] || d[S_HZ_CULL] || d[S_HZ_PLAIN] || d[S_HZ_LOST])   // [5.4г 1.12]
        LOG("%s[vkn] pre2 min/10s [5.4г] phase 2: kept for the loop's end %.1f a frame, recorded through the box test %.1f, without it %.1f (fewer than the minimum / no view / "
            "a flush that does not wait: pass end %.1f, a draw that does not commute %.1f, a visibility entry %.1f), boundaries' lists %.1f a frame, LOST %llu",
            d[S_HZ_LOST] ? RED : "", (double)d[S_HZ_DEFER] / fr, (double)d[S_HZ_CULL] / fr, (double)d[S_HZ_PLAIN] / fr, (double)d[S_FL + ETR_PRE2_W_PASS] / fr,
            (double)d[S_FL + ETR_PRE2_W_KEEP] / fr, (double)d[S_FL + ETR_PRE2_W_VIS] / fr, (double)d[S_FL + ETR_PRE2_W_HIZ] / fr, (unsigned long long)d[S_HZ_LOST]);
}
void etr_vkn_pre2_test_min(int min_mode, int vb) { g_min = min_mode; g_vb = vb; }
void etr_vkn_pre2_test_noset(int on) { g_t_noset = on; }   // [5.4г 1.12]
void etr_vkn_pre2_test_reset(int mode, int n_hidden, int key_slot) {
    for (int c = 0; c < CTX_N; c++) {
        hlist *l = &g_l[c]; p2list *q = &g_p2[c];
        p2_release(q);
        // [5.5f.7 2.12] every list's memory back to "never allocated" (the out-of-memory test makes a frame allocate again)
        free(l->d); free(l->scr); l->d = NULL; l->scr = NULL; l->n = l->cap = 0; l->scap = 0; l->scr_busy = 0;
        for (uint32_t k = 0; k < q->nfree; k++) free(q->freel[k]);
        free(q->ptr); q->ptr = NULL; q->cap = 0; q->nfree = 0;
        for (int m = 0; m < 2; m++) for (int k = 0; k < S_N; k++) atomic_store(&g_c[c].s[m][k], 0);
    }
    for (int k = 0; k < F_N; k++) atomic_store(&g_f[k], 0);
    for (int m = 0; m < 2; m++) for (int k = 0; k < 24; k++) atomic_store(&g_why[m][k], 0);
    for (int i = 0; i < TN; i++) atomic_store(&g_t[i], 0);
    g_mode = mode; g_n = n_hidden; g_key = key_slot; g_inst = 1;
    vkn_vis_c_host(mode != 0);
}
#endif
