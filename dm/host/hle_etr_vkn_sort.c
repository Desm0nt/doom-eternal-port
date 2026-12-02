// [ETERNAL route B] Packages 3.6 / 3.8 and the pass census: see hle_etr_vkn_sort.h (the rules, the switches). One list per context: a
// context records on one thread at a time (the engine's job order), so a list needs no lock; the census thread reads relaxed atomics.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pso.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/vkn/vkn_mprof.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_sort.h"
#include "hle_etr_vkn_ctx.h"   // [P3]
#pragma weak etr_ctx_name   // (hle_etr_vkn_parrec.c; this module's own test links it alone)
#include "hle_etr_vkn_merge.h"   // [3.6б-2] a sorted list's packets go through the merge's runs (equal pipelines are neighbours now)

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = ETR_CTX_REC, CAP_MAX = 1 << 14,   /* [P3] the 13 + the chunk recorders */ NPIPE = 128, NHIST = 6 };
// hle_etr_vkn_draw.c: records one packet through its bound-state caches (first = the first of a replay: all dynamic state; first_index = the
// index buffer at offset 0 and firstIndex = offset / size); bit 0 of the result = a pipeline bind, bit 1 = an index bind. _end: after a replay.
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) __attribute__((weak));
void etr_vkn_draw_emit_end(int ctx) __attribute__((weak));
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
int etr_vkn_vis_sort_off(int ctx) __attribute__((weak));   // hle_etr_vkn_vis.c: the A/B class "б unsorted"
void etr_vkn_merge_flush(int ctx) __attribute__((weak));   // [3.6б 27.11] hle_etr_vkn_merge.c: a held run came before the list (recorded first)
int etr_vkn_merge_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x) __attribute__((weak));   // [3.6б-2]
int etr_vkn_merge_mode(void) __attribute__((weak));
static const char *const k_ctx[ETR_CTX_GAME] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};

static int g_inst, g_mode, g_merge = 1, g_census;
int etr_vkn_sort_mode(void) { return g_inst ? g_mode : 0; }
int etr_vkn_sort_merge(void) { return g_inst ? g_merge : 0; }
int etr_vkn_sort_census_on(void) { return g_inst && g_census; }

// ---------------------------------------------------------------- the class of a draw (pure)
int etr_vkn_sort_class(uint64_t word, uint32_t nrt, int writer, int fs_storage, int mode) {
    if (mode <= 0 || fs_storage) return ETR_SORT_C_KEEP;
    vkn_pso_nvn n; vkn_pso_decode(word, &n);
    // [5.16 30.11] the phone's OPAQUE (rtdump f36-r8 / f37e-r28: 98 % of its draws, words 0x0004400000006040 / 0x0000400000006040) tests
    // depth EQUAL without a depth write AND writes stencil: test ALWAYS, REPLACE on depth pass, KEEP on stencil / depth fail - every such
    // draw was "not EQUAL", PRE2 held nothing (s55-02: 1296 predicted hidden, 0 held). Under an EQUAL depth test only the surface whose
    // depth the pre-pass left passes at a sample, so a stencil write on depth pass alone commutes as the colour does (two draws passing at
    // one sample = exactly the same depth: the tie the owner's rule of 29.11 accepts); a write on stencil fail / depth fail does not
    // (it happens where another surface wins), nor a test reading a value an earlier draw may have written there - unless that is a tie too.
    const int st_eq = !n.stencil_test || (n.szfail == 1 && (n.sfail == 1 || n.stencil_func == 8));   // (NVN ops: 1 KEEP; compare 8 ALWAYS)
    if (n.stencil_test && !(mode >= 3 && n.depth_test && !n.depth_write && n.depth_func == 3 && st_eq)) return ETR_SORT_C_KEEP;
    const int colour = nrt > 0 && (n.write[0] | n.write[1] | n.write[2] | n.write[3]);
    if (n.depth_test && n.depth_write) {   // NVN compare = Vulkan + 1: 2 LESS, 4 LEQUAL, 5 GREATER, 7 GEQUAL
        const int c = n.depth_func == 2 || n.depth_func == 4 ? ETR_SORT_C_MIN : n.depth_func == 5 || n.depth_func == 7 ? ETR_SORT_C_MAX : ETR_SORT_C_KEEP;
        if (!c) return ETR_SORT_C_KEEP;
        if (!colour && !writer) return c;
        return mode >= 3 && !(colour && n.blend_en) ? c : ETR_SORT_C_KEEP;   // (ties: the first drawn wins the colour / the flag)
    }
    if (mode >= 3 && n.depth_test && !n.depth_write && n.depth_func == 3 && !n.blend_en && !writer && st_eq) return ETR_SORT_C_EQUAL;
    return ETR_SORT_C_KEEP;
}

// ---------------------------------------------------------------- statistics
enum { S_TAKEN, S_LISTS, S_REPLAYED, S_BINDS_BASE, S_BINDS_SORTED, S_IB_BASE, S_IB_SORTED, S_MOVED, S_RUNS, S_RUN_DRAWS, S_CLASS_FLUSH,
       S_CB_FLUSH, S_FULL_FLUSH, S_CHECKS, S_CHECK_BAD, S_FIRSTIDX, S_OFFSET_KEPT, S_NOMEM, S_MAXLIST, S_AB_OFF, S_TO_MERGE, S_N };
static const char *const k_sname[S_N] = {"taken", "lists", "replayed", "binds_base", "binds_sorted", "ib_base", "ib_sorted", "moved", "runs", "run_draws",
                                        "class_flush", "cb_flush", "full_flush", "checks", "check_bad", "firstidx", "offset_kept", "nomem", "maxlist", "ab_off", "to_merge"};
static _Atomic uint64_t g_s[S_N];
#define SADD(k, v) atomic_fetch_add_explicit(&g_s[k], (uint64_t)(v), RLX)
uint64_t etr_vkn_sort_stat(const char *n) { for (int k = 0; k < S_N; k++) if (!strcmp(n, k_sname[k])) return atomic_load(&g_s[k]); return 0; }

// ---------------------------------------------------------------- the lists
typedef struct {
    VkCommandBuffer cb; int cls;
    etr_vkn_pkt *p; uint32_t n, cap;
    uint32_t *order;
    etr_vkn_mx *x; uint8_t *hx; uint32_t xcap;   // [3.6б-2] a packet's merge facts (hx[i] = 1: x[i] is filled; the replay hands it to the merge)
} slist;
static slist g_l[CTX_N];
int etr_vkn_sort_held(int ctx) { return ctx >= 0 && ctx < CTX_N ? (int)g_l[ctx].n : 0; }

// The pipelines in the order they first appear, each one's packets in arrival order: a stable counting sort over a small open-addressing
// table of pipelines, O(n + pipelines) whatever the interleaving (an insertion sort is quadratic on 4000 alternating draws).
void etr_vkn_sort_order(const etr_vkn_pkt *p, uint32_t n, int mode, uint32_t *order) {
    for (uint32_t i = 0; i < n; i++) order[i] = i;
    if ((mode != 1 && mode != 3) || n < 2) return;
    uint32_t hs = 16; while (hs < 2 * n) hs <<= 1;
    VkPipeline *hk = calloc(hs, sizeof *hk); uint32_t *hv = malloc(sizeof *hv * hs), *bid = malloc(sizeof *bid * n), *cnt = calloc(n + 1, sizeof *cnt);
    if (hk && hv && bid && cnt) {
        uint32_t nb = 0;
        for (uint32_t i = 0; i < n; i++) {
            const VkPipeline key = p[i].pipe ? p[i].pipe : (VkPipeline)(uintptr_t)1;   // (a null pipeline is a key too)
            uint32_t h = (uint32_t)(((uintptr_t)key >> 4) * 0x9e3779b1u) & (hs - 1);
            while (hk[h] && hk[h] != key) h = (h + 1) & (hs - 1);
            if (!hk[h]) { hk[h] = key; hv[h] = nb++; }
            bid[i] = hv[h]; cnt[bid[i] + 1]++;
        }
        for (uint32_t b = 1; b <= nb; b++) cnt[b] += cnt[b - 1];   // cnt[b] = the first place of bucket b
        for (uint32_t i = 0; i < n; i++) order[cnt[bid[i]]++] = i;
    }
    free(hk); free(hv); free(bid); free(cnt);
}
int etr_vkn_sort_check(const etr_vkn_pkt *p, uint32_t n, const uint32_t *order) {
    if (!n) return 0;
    uint8_t *seen = calloc(n, 1); if (!seen) return 1;
    int bad = 0;
    for (uint32_t i = 0; i < n && !bad; i++) { if (order[i] >= n || seen[order[i]]) bad = 1; else seen[order[i]] = 1; }
    free(seen);
    if (bad) return 1;
    for (uint32_t i = 1; i < n; i++) if (p[order[i]].cls != p[order[0]].cls) return 2;
    for (uint32_t i = 0; i < n; i++) if (order[i] != i && p[order[i]].cls == ETR_SORT_C_KEEP) return 3;
    return 0;
}
int etr_vkn_sort_same_but_range(const etr_vkn_pkt *a, const etr_vkn_pkt *b) {
    if (a->pipe != b->pipe || a->pl != b->pl || a->wpl != b->wpl || a->set != b->set || a->si != b->si || a->ndyn != b->ndyn || a->wset != b->wset || a->wdyn != b->wdyn) return 0;
    if (a->hs[0] != b->hs[0] || a->hs[1] != b->hs[1] || a->ib != b->ib || a->itype != b->itype || a->indirect || b->indirect || a->nvb != b->nvb) return 0;
    if (memcmp(a->dyn, b->dyn, sizeof *a->dyn * a->ndyn) || memcmp(a->vb, b->vb, sizeof *a->vb * a->nvb) || memcmp(a->vbo, b->vbo, sizeof *a->vbo * a->nvb)) return 0;
    if (a->has_pc != b->has_pc || (a->has_pc && memcmp(a->pc, b->pc, sizeof a->pc))) return 0;
    return !memcmp(&a->dv, &b->dv, sizeof a->dv);
}
static uint32_t isz(uint32_t itype) { return itype == VK_INDEX_TYPE_UINT32 ? 4 : 2; }

// The replay into l->cb, one packet at a time through the draw path's emitter (hle_etr_vkn_draw.c etr_vkn_draw_emit: the same bound-state
// caches as its own draws, so nothing is bound twice around a list); the base order's pipeline / index binds are counted next to it.
static void replay(int ctx, slist *l) {
    const uint32_t n = l->n; if (!n) return;
    if (etr_vkn_merge_flush) etr_vkn_merge_flush(ctx);   // [3.6б 27.11] the merge's held run was recorded before every packet of the list
    const VkCommandBuffer cb = l->cb;
    const int mode = g_mode, sorted = mode == 1 || mode == 3, first_index = g_merge == 1;
    uint32_t *ord = l->order;
    etr_vkn_sort_order(l->p, n, mode, ord);
    if (mode == 2) {   // journal against the base: the sorted order is built and checked; the base order is replayed
        uint32_t *s = malloc(sizeof *s * n);
        if (s) { etr_vkn_sort_order(l->p, n, 1, s); SADD(S_CHECKS, 1); if (etr_vkn_sort_check(l->p, n, s)) SADD(S_CHECK_BAD, 1); for (uint32_t i = 0; i < n; i++) if (s[i] != i) SADD(S_MOVED, 1); free(s); }
    } else if (sorted) {
        SADD(S_CHECKS, 1); if (etr_vkn_sort_check(l->p, n, ord)) SADD(S_CHECK_BAD, 1);
        for (uint32_t i = 0; i < n; i++) if (ord[i] != i) SADD(S_MOVED, 1);
    }
    uint64_t bb = 0, ib0 = 0;   // the base order's binds (what fast30 records)
    for (uint32_t i = 0; i < n; i++) {
        if (!i || l->p[i].pipe != l->p[i - 1].pipe) bb++;
        if (!i || l->p[i].ib != l->p[i - 1].ib || l->p[i].ibo != l->p[i - 1].ibo || l->p[i].itype != l->p[i - 1].itype) ib0++;
    }
    uint64_t pb = 0, ibb = 0, runs = 0, run_draws = 0, fi = 0, kept = 0, tm = 0; uint32_t run = 0;
    // [3.6б-2] sorted (mode 1 / 3) and the merge on: a packet with merge facts joins the merge's runs in the sorted order (exact: the list's
    // draws commute, a run keeps the order it gets); one it does not take is recorded here after the held run (the merge's flush first)
    const int to_merge = sorted && l->x && etr_vkn_merge_take && etr_vkn_merge_mode && etr_vkn_merge_mode() == 1;
    int first = 1;
    for (uint32_t k = 0; k < n; k++) {
        const etr_vkn_pkt *p = &l->p[ord[k]];
        if (k && etr_vkn_sort_same_but_range(&l->p[ord[k - 1]], p)) run++;
        else { if (run) { runs++; run_draws += run + 1; } run = 0; }
        if (to_merge && ord[k] < l->xcap && l->hx[ord[k]]) {
            if (etr_vkn_merge_take(ctx, cb, p, &l->x[ord[k]])) { tm++; first = 1; continue; }
        }
        if (to_merge && etr_vkn_merge_flush) etr_vkn_merge_flush(ctx);
        const uint32_t sz = isz(p->itype);
        const int fidx = first_index && !p->indirect && p->ibo % sz == 0 && p->ibo / sz <= 0xffffffffull;
        const int r = etr_vkn_draw_emit ? etr_vkn_draw_emit(ctx, cb, p, first, fidx) : 0;
        first = 0;
        pb += r & 1; ibb += (r >> 1) & 1;
        if (fidx) fi++; else if (first_index) kept++;
    }
    if (run) { runs++; run_draws += run + 1; }
    if (to_merge && etr_vkn_merge_flush) etr_vkn_merge_flush(ctx);
    if (l->hx) memset(l->hx, 0, l->xcap);
    SADD(S_TO_MERGE, tm);
    if (etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ctx);
    SADD(S_LISTS, 1); SADD(S_REPLAYED, n); SADD(S_BINDS_BASE, bb); SADD(S_BINDS_SORTED, pb); SADD(S_IB_BASE, ib0); SADD(S_IB_SORTED, ibb);
    SADD(S_RUNS, runs); SADD(S_RUN_DRAWS, run_draws); SADD(S_FIRSTIDX, fi); SADD(S_OFFSET_KEPT, kept);
    for (uint64_t m = atomic_load(&g_s[S_MAXLIST]); n > m && !atomic_compare_exchange_weak(&g_s[S_MAXLIST], &m, n);) {}
    l->n = 0;
}
void etr_vkn_draw_runs_close(int ctx, int why) __attribute__((weak));   // [5.16 30.11] hle_etr_vkn_draw.c: the open series of the record draws came first
void etr_vkn_sort_flush(int ctx) {
    if (ctx < 0 || ctx >= CTX_N) return;
    if (etr_vkn_draw_runs_close) etr_vkn_draw_runs_close(ctx, 7 /* ETR_RN_W_OUT */);   // [5.16] (the callers record next)
    if (!g_l[ctx].n) { if (etr_vkn_merge_flush) etr_vkn_merge_flush(ctx); return; }   // [3.6б 27.11] (the run first, then the list: replay)
    replay(ctx, &g_l[ctx]);
}
void etr_vkn_sort_flush_held(int ctx) { if (ctx >= 0 && ctx < CTX_N && g_l[ctx].n) { if (etr_vkn_draw_runs_close) etr_vkn_draw_runs_close(ctx, 7); replay(ctx, &g_l[ctx]); } }   // [3.6б 27.11] ([5.16] the series first)
void etr_vkn_light1_flush(int ctx) __attribute__((weak));   // [4.4 29.11] hle_etr_vkn_light1.c: a held light first (it came before any held draw)
void etr_vkn_pre2_flush(int ctx, int why) __attribute__((weak));   // [5.4 30.11] hle_etr_vkn_pre2.c: the held "в" series (after the sort: it records the sort first anyway)
static void flush_hook(uint32_t ctx) { if (etr_vkn_draw_runs_close) etr_vkn_draw_runs_close((int)ctx, 7); if (etr_vkn_light1_flush) etr_vkn_light1_flush((int)ctx); etr_vkn_sort_flush((int)ctx); if (etr_vkn_pre2_flush) etr_vkn_pre2_flush((int)ctx, 0 /* ETR_PRE2_W_PASS */); }
int etr_vkn_sort_hooked(void) { return g_inst; }   // [4.4] the pass layer's flush hook is this file's
int etr_vkn_sort_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p) { return etr_vkn_sort_take_mx(ctx, cb, p, NULL); }
int etr_vkn_sort_take_mx(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x) {
    if (!g_inst || !g_mode || ctx < 0 || ctx >= CTX_N || !cb || !p || p->cls == ETR_SORT_C_KEEP) return 0;
    if (etr_vkn_vis_sort_off && etr_vkn_vis_sort_off(ctx)) { SADD(S_AB_OFF, 1); return 0; }   // (DM_VK_NATIVE_VIS_AB class "б unsorted")
    slist *l = &g_l[ctx];
    if (l->n && l->cb != cb) { SADD(S_CB_FLUSH, 1); l->n = 0; }   // (a list of an ended recording: its pass ended through the hook, so this is
                                                                  //  a recording that never ended - nothing can be replayed into it)
    if (l->n && l->cls != p->cls) { SADD(S_CLASS_FLUSH, 1); replay(ctx, l); }
    if (l->n >= l->cap) {
        if (l->cap >= CAP_MAX) { SADD(S_FULL_FLUSH, 1); replay(ctx, l); }
        else {
            const uint32_t nc = l->cap ? l->cap * 2 : 1024;
            etr_vkn_pkt *np = realloc(l->p, sizeof *np * nc); uint32_t *no = np ? realloc(l->order, sizeof *no * nc) : NULL;
            if (np) l->p = np;
            if (!np || !no) { SADD(S_NOMEM, 1); if (l->n) replay(ctx, l); return 0; }
            l->order = no; l->cap = nc;
        }
    }
    if (!l->n) { l->cb = cb; l->cls = p->cls; }
    if (x && l->xcap < l->cap) {   // [3.6б-2] (no memory: the packet replays as before)
        etr_vkn_mx *nx = realloc(l->x, sizeof *nx * l->cap); uint8_t *nh = nx ? realloc(l->hx, l->cap) : NULL;
        if (nx) l->x = nx;
        if (nh) { memset(nh + l->xcap, 0, l->cap - l->xcap); l->hx = nh; l->xcap = l->cap; }
    }
    if (l->hx && l->n < l->xcap) { l->hx[l->n] = x != NULL; if (x) etr_vkn_mx_copy(&l->x[l->n], x, p->ndyn); }   // [5.15з] (the used parts)
    etr_vkn_pkt_copy(&l->p[l->n], p); l->p[l->n].seq = l->n; l->n++;
    SADD(S_TAKEN, 1);
    return 1;
}

// ---------------------------------------------------------------- the pass census
enum { N_DRAWS, N_INDICES, N_INDIRECT, N_PLAIN, N_WRITER, N_OWNFS, N_H0, N_H5 = N_H0 + NHIST - 1, N_CH_PIPE, N_CH_SET, N_CH_DYN, N_CH_VB, N_CH_IB, N_CH_IBO,
       N_SAME_RANGE, N_SAME_DYN, N_C_MIN, N_C_MAX, N_C_EQ, N_TAKEN, N_RECS, N_DISTINCT, N_N };
typedef struct {
    _Atomic uint64_t v[N_N];
    VkCommandBuffer cb; etr_vkn_pkt last; int have;   // the last draw of the recording (the context's thread only)
    VkPipeline seen[NPIPE]; uint32_t nseen;           // distinct pipelines of the recording (= binds if it were sorted by pipeline)
} ccen;
static ccen g_cc[CTX_N];
#define CADD(c, k, x) atomic_fetch_add_explicit(&(c)->v[k], (uint64_t)(x), RLX)
static void cen_close(ccen *c) { if (c->cb && c->nseen) { CADD(c, N_RECS, 1); CADD(c, N_DISTINCT, c->nseen); } c->nseen = 0; c->have = 0; }
void etr_vkn_sort_note(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int taken) {
    if (!g_census || ctx < 0 || ctx >= CTX_N || !p) return;
    ccen *c = &g_cc[ctx];
    if (c->cb != cb) { cen_close(c); c->cb = cb; }
    CADD(c, N_DRAWS, 1);
    if (p->indirect) CADD(c, N_INDIRECT, 1);
    else {
        CADD(c, N_INDICES, p->count);
        const uint32_t n = p->count; const int h = n < 64 ? 0 : n < 256 ? 1 : n < 1024 ? 2 : n < 4096 ? 3 : n < 16384 ? 4 : 5;
        CADD(c, N_H0 + h, 1);
    }
    CADD(c, p->kind == ETR_SORT_K_WRITER ? N_WRITER : p->kind == ETR_SORT_K_OWNFS ? N_OWNFS : N_PLAIN, 1);
    if (p->cls == ETR_SORT_C_MIN) CADD(c, N_C_MIN, 1); else if (p->cls == ETR_SORT_C_MAX) CADD(c, N_C_MAX, 1); else if (p->cls == ETR_SORT_C_EQUAL) CADD(c, N_C_EQ, 1);
    if (taken) CADD(c, N_TAKEN, 1);
    const etr_vkn_pkt *q = &c->last;
    if (c->have) {
        if (q->pipe != p->pipe) CADD(c, N_CH_PIPE, 1);
        if (q->set != p->set) CADD(c, N_CH_SET, 1);
        if (q->ndyn != p->ndyn || memcmp(q->dyn, p->dyn, sizeof *p->dyn * p->ndyn)) CADD(c, N_CH_DYN, 1);
        if (q->nvb != p->nvb || memcmp(q->vb, p->vb, sizeof *p->vb * p->nvb) || memcmp(q->vbo, p->vbo, sizeof *p->vbo * p->nvb)) CADD(c, N_CH_VB, 1);
        if (q->ib != p->ib) CADD(c, N_CH_IB, 1);
        if (q->ibo != p->ibo) CADD(c, N_CH_IBO, 1);
        if (etr_vkn_sort_same_but_range(q, p)) CADD(c, N_SAME_RANGE, 1);
        else {   // equal but the per-draw data (dynamic offsets, the bracket's stamp, the push constants): what a merge by draw index needs
            etr_vkn_pkt a = *q; a.ndyn = p->ndyn; memcpy(a.dyn, p->dyn, sizeof *p->dyn * p->ndyn); a.wdyn = p->wdyn; a.has_pc = p->has_pc; memcpy(a.pc, p->pc, sizeof a.pc);
            if (etr_vkn_sort_same_but_range(&a, p)) CADD(c, N_SAME_DYN, 1);
        }
    }
    uint32_t k = 0; for (; k < c->nseen; k++) if (c->seen[k] == p->pipe) break;
    if (k == c->nseen && c->nseen < NPIPE) c->seen[c->nseen++] = p->pipe;
    c->last = *p; c->have = 1;
}

// ---------------------------------------------------------------- install / census
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_sort_install(void) {
    if (g_inst || etr_vkn_mode() != VKN_NATIVE) return;
    g_mode = env_int("DM_VK_NATIVE_SORT", 1); if (g_mode < 0 || g_mode > 3) g_mode = 1;
    g_merge = env_int("DM_VK_NATIVE_PREMERGE", 1); if (g_merge < 0 || g_merge > 2) g_merge = 1;
    g_census = env_int("DM_VK_NATIVE_PCEN", 0) || vkn_mprof_level() >= 3;
    vkn_rp_set_flush_hook(flush_hook);
    g_inst = 1;
    static const char *const k_m[4] = {"off (draws recorded at once, as fast30)", "exact draws sorted by pipeline", "journal against the base (base order replayed, the sort checked)",
                                       "exact + draws exact except at equal depths (\"в\" writer, EQUAL shading)"};
    LOG("[vkn] sort (packages 3.6 / 3.8): DM_VK_NATIVE_SORT=%d = %s; DM_VK_NATIVE_PREMERGE=%d = %s; pass census %s", g_mode, k_m[g_mode], g_merge,
        g_merge == 1 ? "index offsets as firstIndex (one index bind a buffer)" : g_merge == 2 ? "counted only" : "off", g_census ? "on (every 10 s)" : "off (DM_VK_NATIVE_PCEN=1 / PROF=3)");
}
void etr_vkn_sort_census(void) {
    if (!g_inst) return;
    static uint64_t last[S_N], plast[CTX_N][N_N], pf;
    uint64_t v[S_N], d[S_N], sum = 0;
    for (int k = 0; k < S_N; k++) { v[k] = atomic_load(&g_s[k]); d[k] = v[k] - last[k]; if (k != S_MAXLIST) sum += d[k]; last[k] = v[k]; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    const double fr = df ? (double)df : 1.0;
    if (sum)
        LOG("%s[vkn] sort/10s [3.6 / 3.8] (SORT=%d, PREMERGE=%d): draws taken %.1f a frame in %.1f lists (longest since start %llu); pipeline binds %.1f a frame against %.1f in their own order; "
            "index binds %.1f against %.1f (firstIndex draws %.1f, offsets kept %.1f); draws moved %.1f; runs equal but the index range %.1f (%.1f draws: an indirect multi-draw could merge them); "
            "lists cut by a class change %llu, by a full list %llu, lost with an unended recording %llu, no memory %llu; journal checks %llu, FAILED %llu; left in place by the A/B class \"б unsorted\" %.1f a frame; "
            "[3.6б-2] handed to the merge's runs %.1f a frame",
            d[S_CHECK_BAD] || d[S_CB_FLUSH] ? RED : "", g_mode, g_merge, (double)d[S_TAKEN] / fr, (double)d[S_LISTS] / fr, (unsigned long long)v[S_MAXLIST],
            (double)d[S_BINDS_SORTED] / fr, (double)d[S_BINDS_BASE] / fr, (double)d[S_IB_SORTED] / fr, (double)d[S_IB_BASE] / fr, (double)d[S_FIRSTIDX] / fr,
            (double)d[S_OFFSET_KEPT] / fr, (double)d[S_MOVED] / fr, (double)d[S_RUNS] / fr, (double)d[S_RUN_DRAWS] / fr, (unsigned long long)d[S_CLASS_FLUSH],
            (unsigned long long)d[S_FULL_FLUSH], (unsigned long long)d[S_CB_FLUSH], (unsigned long long)d[S_NOMEM], (unsigned long long)d[S_CHECKS], (unsigned long long)d[S_CHECK_BAD], (double)d[S_AB_OFF] / fr, (double)d[S_TO_MERGE] / fr);
    if (!g_census) return;
    for (int i = 0; i < CTX_N; i++) {
        ccen *c = &g_cc[i]; uint64_t x[N_N];
        for (int k = 0; k < N_N; k++) { const uint64_t a = atomic_load(&c->v[k]); x[k] = a - plast[i][k]; plast[i][k] = a; }
        if (x[N_DRAWS] < 50) continue;
        const double D = (double)x[N_DRAWS];
        LOG("[vkn] pass content/10s [3.6] %s: draws %.1f a frame (\"в\" writer %.1f, own fragment stage %.1f, none %.1f; indirect %.1f), indices %.3f M a frame (%.0f a direct draw); "
            "sizes <64 / <256 / <1K / <4K / <16K / more: %.0f / %.0f / %.0f / %.0f / %.0f / %.0f %%; changes from the previous draw: pipeline %.1f %%, set %.1f %%, dynamic offsets %.1f %%, "
            "vertex buffers %.1f %%, index buffer %.1f %% (its offset %.1f %%); equal but the index range %.1f %%, equal but the dynamic offsets and the range %.1f %%; "
            "order-free (sort classes min / max / equal) %.1f / %.1f / %.1f %%, taken by the sort %.1f %%; distinct pipelines a recording %.1f (= binds if sorted)",
            i < ETR_CTX_GAME ? k_ctx[i] : etr_ctx_name ? etr_ctx_name(i) : "chunk", D / fr, (double)x[N_WRITER] / fr, (double)x[N_OWNFS] / fr, (double)x[N_PLAIN] / fr, (double)x[N_INDIRECT] / fr, (double)x[N_INDICES] / fr / 1e6,
            x[N_DRAWS] > x[N_INDIRECT] ? (double)x[N_INDICES] / (double)(x[N_DRAWS] - x[N_INDIRECT]) : 0.0,
            100.0 * (double)x[N_H0] / D, 100.0 * (double)x[N_H0 + 1] / D, 100.0 * (double)x[N_H0 + 2] / D, 100.0 * (double)x[N_H0 + 3] / D, 100.0 * (double)x[N_H0 + 4] / D, 100.0 * (double)x[N_H5] / D,
            100.0 * (double)x[N_CH_PIPE] / D, 100.0 * (double)x[N_CH_SET] / D, 100.0 * (double)x[N_CH_DYN] / D, 100.0 * (double)x[N_CH_VB] / D, 100.0 * (double)x[N_CH_IB] / D,
            100.0 * (double)x[N_CH_IBO] / D, 100.0 * (double)x[N_SAME_RANGE] / D, 100.0 * (double)x[N_SAME_DYN] / D, 100.0 * (double)x[N_C_MIN] / D, 100.0 * (double)x[N_C_MAX] / D,
            100.0 * (double)x[N_C_EQ] / D, 100.0 * (double)x[N_TAKEN] / D, x[N_RECS] ? (double)x[N_DISTINCT] / (double)x[N_RECS] : 0.0);
    }
}
void etr_vkn_sort_test_reset(int mode, int merge, int census) {
    for (int i = 0; i < CTX_N; i++) {
        g_l[i].n = 0; g_l[i].cb = VK_NULL_HANDLE;
        for (int k = 0; k < N_N; k++) atomic_store(&g_cc[i].v[k], 0);
        g_cc[i].cb = VK_NULL_HANDLE; g_cc[i].have = 0; g_cc[i].nseen = 0;
    }
    for (int k = 0; k < S_N; k++) atomic_store(&g_s[k], 0);
    g_mode = mode; g_merge = merge; g_census = census; g_inst = 1;
    vkn_rp_set_flush_hook(flush_hook);
}
uint64_t etr_vkn_sort_cen(int ctx, const char *name) {   // host tests: the census counters of a context
    static const char *const k_n[N_N] = {"draws", "indices", "indirect", "plain", "writer", "ownfs", "h0", "h1", "h2", "h3", "h4", "h5", "ch_pipe", "ch_set", "ch_dyn", "ch_vb",
                                         "ch_ib", "ch_ibo", "same_range", "same_dyn", "c_min", "c_max", "c_eq", "taken", "recs", "distinct"};
    if (ctx < 0 || ctx >= CTX_N) return 0;
    if (!strcmp(name, "close")) { cen_close(&g_cc[ctx]); g_cc[ctx].cb = VK_NULL_HANDLE; return 0; }
    for (int k = 0; k < N_N; k++) if (!strcmp(k_n[k], name)) return atomic_load(&g_cc[ctx].v[k]);
    return 0;
}
#endif
