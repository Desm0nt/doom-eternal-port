// [ETERNAL route B 5.20 V0 1.12] DM_VK_NATIVE_FSPROG: the census of the visibility-buffer study (hle_etr_vkn_fsprog.h has what and why).
// This file: the SPIR-V facts, the switch, the pipeline -> program map, the armed recordings with their query spans, the results by program
// and the census lines (with the gate of V0).
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mprof.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn_fsprog.h"
#include "hle_etr_vkn_fsout.h"
#include "hle_etr_vkn_rec.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

int etr_vkn_ceil_pass(int ctx) __attribute__((weak));                       // hle_etr_vkn_ceil.c: 0 pre-pass, 1 OPAQUE (and their chunks), -1 other
int vkn_mprof_rec_detailed(uint32_t ctx) __attribute__((weak));             // vkn_mprof.c: the recording is the profiler's detailed one
int etr_vkn_vis_q_busy(int ctx) __attribute__((weak));                      // hle_etr_vkn_vis.c: a query of the visibility layer is active
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));

// ---------------------------------------------------------------- SPIR-V facts
enum { OP_FUNCTION = 54, OP_FUNCTION_END = 56, OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLED_IMAGE = 27, OP_LOAD = 61, OP_COPY_OBJECT = 83, OP_SAMPLED_IMAGE = 86,
       OP_IMAGE = 100, OP_KILL = 252, OP_TERMINATE = 4416, OP_DEMOTE = 5380, DIM_3D = 2 };
static int img_op(uint32_t op) { return (op >= 87 && op <= 98) || (op >= 305 && op <= 315 && op != 312 && op != 313); }   // sample / fetch / gather / read (+ sparse)
uint64_t etr_vkn_fsprog_scan(const uint32_t *w, size_t n) {
    if (!w || n < 5 || w[0] != 0x07230203u) return 0;
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return 0;
    uint32_t *ty = calloc(bound, sizeof *ty);       // result id -> its type id + 1 (the ops an image operand comes from)
    uint8_t *img3 = calloc(bound, 1);               // type id: 1 = a 3D image / a sampled image of one
    if (!ty || !img3) { free(ty); free(img3); return 0; }
    uint32_t instr = 0, img = 0, i3 = 0, kill = 0; int infn = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        const uint32_t *a = w + i + 1;
        if (op == OP_FUNCTION) infn = 1;
        else if (op == OP_FUNCTION_END) infn = 0;
        else if (infn) instr++;
        if (op == OP_TYPE_IMAGE && wc >= 4 && a[0] < bound) img3[a[0]] = a[2] == DIM_3D;
        else if (op == OP_TYPE_SAMPLED_IMAGE && wc >= 3 && a[0] < bound && a[1] < bound) img3[a[0]] = img3[a[1]];
        else if ((op == OP_LOAD || op == OP_COPY_OBJECT || op == OP_SAMPLED_IMAGE || op == OP_IMAGE) && wc >= 3 && a[1] < bound) ty[a[1]] = a[0] + 1;
        else if (img_op(op) && wc >= 4) {
            img++;
            const uint32_t s = a[2];   // the image / sampled image operand
            if (s < bound && ty[s] && ty[s] - 1 < bound && img3[ty[s] - 1]) i3++;
        } else if (op == OP_KILL || op == OP_TERMINATE || op == OP_DEMOTE) kill = 1;
        i += wc;
    }
    free(ty); free(img3);
    const uint64_t outs = etr_vkn_fsout_mask(w, n) & 0xff;
    return (uint64_t)(instr > 65535 ? 65535 : instr) | (uint64_t)(img > 255 ? 255 : img) << 16 | (uint64_t)(i3 > 255 ? 255 : i3) << 24 | (uint64_t)kill << 32 | 1ull << 33 | outs << 40;
}
int etr_vkn_fsprog_fit(uint64_t vs, uint64_t fs, int has_fs, const char **why) {
    const char *y = NULL;
    if (!has_fs) y = "no fragment stage";
    else if (!etr_vkn_fsprog_scanned(fs) || !etr_vkn_fsprog_scanned(vs)) y = "not scanned";
    else if (etr_vkn_fsprog_outs(fs) & 2) y = "motion vectors";
    else if (etr_vkn_fsprog_img(vs)) y = "vertex textures";
    else if (etr_vkn_fsprog_instr(vs) > ETR_FSPROG_VS_MAX) y = "long vertex";
    if (why) *why = y ? y : "fit";
    return !y;
}

// ---------------------------------------------------------------- switch, state
_Atomic int etr_vkn_fsprog_live;
_Atomic uint8_t etr_vkn_fsprog_arm[ETR_FSPROG_CTX];
#define ARMED(i) atomic_load_explicit(&etr_vkn_fsprog_arm[i], RLX)
#define ARM(i, v) atomic_store_explicit(&etr_vkn_fsprog_arm[i], (uint8_t)(v), RLX)
static uint32_t g_period; static int g_inst, g_explicit, g_nohook;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_st[ETR_FSPROG_S_N];
#define ST(k, v) atomic_fetch_add_explicit(&g_st[k], (v), RLX)

enum { NSTAT = 5, RING = 4, PIPES = 8192, ROWS = 1024 };
// the pipeline statistics asked (result order = bit order): IA primitives, VS invocations, clipping invocations, clipping primitives, FS invocations
static const VkQueryPipelineStatisticFlags k_stats = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
    VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;

typedef struct span { VkPipeline pipe; uint32_t draws; } span;
typedef struct slotq { VkQueryPool occ, st; uint32_t n, reset, need, over; int pending; span *s; } slotq;   // reset: queries reset for this recording; need: the most
                                                                                                          // asked by a recording of the slot; over: asked past reset
typedef struct fctx { VkCommandBuffer cb; uint32_t slot; int open; uint32_t cur; VkPipeline pipe; slotq q[RING]; } fctx;
static fctx g_c[ETR_FSPROG_CTX];
static int g_stats = -1, g_precise;   // the device has pipelineStatisticsQuery / occlusionQueryPrecise (decided at the first armed recording)
static uint64_t g_sampled[2], g_sampled_all;   // sampled recordings read in the window, by pass

// pipeline -> program (lock-free lookup, inserts under g_mu)
typedef struct pinfo { uint64_t vs, fs, vs_scan, fs_scan; int has_fs; } pinfo;
static _Atomic uintptr_t g_pk[PIPES]; static pinfo g_pv[PIPES];
static uint32_t ph(uintptr_t p) { return (uint32_t)(((uint64_t)p * 0x9e3779b97f4a7c15ull) >> 51) & (PIPES - 1); }
static const pinfo *pipe_find(VkPipeline p) {
    const uintptr_t k = (uintptr_t)p; if (!k) return NULL;
    for (uint32_t i = ph(k), n = 0; n < PIPES; n++, i = (i + 1) & (PIPES - 1)) {
        const uintptr_t v = atomic_load_explicit(&g_pk[i], memory_order_acquire);
        if (!v) return NULL;
        if (v == k) return &g_pv[i];
    }
    return NULL;
}
void etr_vkn_fsprog_pipe(VkPipeline p, uint64_t vs_key, uint64_t fs_key, uint64_t vs_scan, uint64_t fs_scan, int has_fs) {
    if (!p || !g_period || pipe_find(p)) return;
    pthread_mutex_lock(&g_mu);
    const uintptr_t k = (uintptr_t)p;
    for (uint32_t i = ph(k), n = 0; n < PIPES; n++, i = (i + 1) & (PIPES - 1)) {
        const uintptr_t v = atomic_load_explicit(&g_pk[i], RLX);
        if (v == k) break;
        if (!v) {
            g_pv[i] = (pinfo){vs_key, fs_key, vs_scan, fs_scan, has_fs != 0};
            atomic_store_explicit(&g_pk[i], k, memory_order_release);
            break;
        }
    }
    pthread_mutex_unlock(&g_mu);
}

// results by program, per pass (0 pre-pass, 1 OPAQUE), summed since the last census line (under g_mu)
typedef struct row { etr_fsprog_row r; int used; } row;
static row g_rows[2][ROWS]; static uint32_t g_nrows[2];
static row *row_of(int pass, const pinfo *pi) {
    const uint64_t vs = pi ? pi->vs : 0, fs = pi ? pi->fs : 0;
    for (uint32_t i = 0; i < g_nrows[pass]; i++) if (g_rows[pass][i].r.vs == vs && g_rows[pass][i].r.fs == fs) return &g_rows[pass][i];
    if (g_nrows[pass] >= ROWS) return &g_rows[pass][ROWS - 1];   // (full: the last row takes the rest)
    row *r = &g_rows[pass][g_nrows[pass]++]; memset(r, 0, sizeof *r); r->used = 1;
    r->r.vs = vs; r->r.fs = fs;
    if (pi) { r->r.vs_scan = pi->vs_scan; r->r.fs_scan = pi->fs_scan; r->r.has_fs = pi->has_fs; r->r.fit = etr_vkn_fsprog_fit(pi->vs_scan, pi->fs_scan, pi->has_fs, NULL); }
    return r;
}

static int pass_of(int ctx) { return etr_vkn_ceil_pass ? etr_vkn_ceil_pass(ctx) : ctx == 5 ? 0 : ctx == 7 ? 1 : -1; }

void etr_vkn_fsprog_install(void) {
    if (g_inst) return;
    g_inst = 1;
    const char *e = getenv("DM_VK_NATIVE_FSPROG"), *p = getenv("DM_VK_NATIVE_PROF");
    const int prof = p && *p ? atoi(p) : 0;
    g_explicit = e && *e;
    long v = g_explicit ? strtol(e, NULL, 0) : prof >= 1 ? ETR_FSPROG_PERIOD : 0;
    if (v < 0) v = 0;
    if (v > 100000) v = 100000;
    g_period = (uint32_t)v;
    if (g_period)
        LOG("[vkn] fsprog [5.20 V0]: DM_VK_NATIVE_FSPROG=%u%s: one frame in %u, the pre-pass and OPAQUE are measured by program (occlusion + pipeline statistics queries "
            "per pipeline stretch; never the profiler's detailed frame); the census every 10 s%s", g_period, g_explicit ? "" : " (default with DM_VK_NATIVE_PROF >= 1)", g_period,
            prof >= 1 ? "" : " - PARREC splits the passes without the profiler: only the engine contexts' own buffers are measured");
}
int etr_vkn_fsprog_on(void) { return g_period != 0; }
void etr_vkn_fsprog_test_set(uint32_t period) {
    g_inst = 1; g_period = period; g_stats = -1;
    pthread_mutex_lock(&g_mu);
    memset(g_rows, 0, sizeof g_rows); memset(g_nrows, 0, sizeof g_nrows); g_sampled[0] = g_sampled[1] = 0; g_sampled_all = 0;
    for (int k = 0; k < ETR_FSPROG_S_N; k++) atomic_store(&g_st[k], 0);
    pthread_mutex_unlock(&g_mu);
}
uint64_t etr_vkn_fsprog_stat(int what) { return what >= 0 && what < ETR_FSPROG_S_N ? atomic_load_explicit(&g_st[what], RLX) : 0; }

static void live_update(void) {
    int any = 0; for (int i = 0; i < ETR_FSPROG_CTX; i++) any |= ARMED(i);
    atomic_store_explicit(&etr_vkn_fsprog_live, any, RLX);
}
static VkQueryPool mkqp(VkQueryType t, VkQueryPipelineStatisticFlags fl) {
    const vkn_dev *d = vkn_device(); VkQueryPool p = VK_NULL_HANDLE;
    const VkQueryPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = t, .queryCount = ETR_FSPROG_QMAX, .pipelineStatistics = fl};
    return d && vkCreateQueryPool(d->dev, &ci, NULL, &p) == VK_SUCCESS ? p : VK_NULL_HANDLE;
}
// the slot's results of its last armed recording (the GPU finished it): summed by program, without waiting
static void harvest(int ctx, slotq *q) {
    const vkn_dev *d = vkn_device();
    const int pass = pass_of(ctx);
    if (!q->pending || !q->n || !d || pass < 0) { q->pending = 0; return; }
    const uint32_t n = q->n;
    uint64_t *o = calloc((size_t)n * 2, 8), *s = q->st ? calloc((size_t)n * (NSTAT + 1), 8) : NULL;
    if (!o || (q->st && !s)) { free(o); free(s); q->pending = 0; return; }
    const VkQueryResultFlags fl = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const VkResult r0 = vkGetQueryPoolResults(d->dev, q->occ, 0, n, (size_t)n * 16, o, 16, fl);
    const VkResult r1 = q->st ? vkGetQueryPoolResults(d->dev, q->st, 0, n, (size_t)n * (NSTAT + 1) * 8, s, (NSTAT + 1) * 8, fl) : VK_SUCCESS;
    pthread_mutex_lock(&g_mu);
    if ((r0 == VK_SUCCESS || r0 == VK_NOT_READY) && (r1 == VK_SUCCESS || r1 == VK_NOT_READY)) {
        g_sampled[pass]++;
        for (uint32_t k = 0; k < n; k++) {
            const int ok0 = o[2 * k + 1] != 0, ok1 = !s || s[(size_t)k * (NSTAT + 1) + NSTAT] != 0;
            if (!ok0 || !ok1) { ST(ETR_FSPROG_S_UNREADY, 1); continue; }
            const pinfo *pi = pipe_find(q->s[k].pipe);
            if (!pi) ST(ETR_FSPROG_S_UNKNOWN_PIPE, 1);
            row *rw = row_of(pass, pi);
            rw->r.spans++; rw->r.draws += q->s[k].draws; rw->r.samples += o[2 * k];
            if (s) { const uint64_t *v = s + (size_t)k * (NSTAT + 1); rw->r.ia_prims += v[0]; rw->r.vs_inv += v[1]; rw->r.clip_inv += v[2]; rw->r.clip_prims += v[3]; rw->r.fs_inv += v[4]; }
            ST(ETR_FSPROG_S_READ, 1);
        }
    } else ST(ETR_FSPROG_S_UNREADY, n);
    pthread_mutex_unlock(&g_mu);
    free(o); free(s);
    q->pending = 0;
}
void etr_vkn_fsprog_rec_begin(int ctx, VkCommandBuffer cb, uint32_t slot, uint64_t frame) {
    if (!g_period || ctx < 0 || ctx >= ETR_FSPROG_CTX) return;
    fctx *c = &g_c[ctx]; slotq *q = &c->q[slot % RING];
    if (ARMED(ctx)) { ARM(ctx, 0); live_update(); }   // (a recording that never ended: its spans are lost)
    c->open = 0; c->cb = VK_NULL_HANDLE;
    harvest(ctx, q);
    if (pass_of(ctx) < 0 || ctx >= 13 || !cb || !vkn_device() || g_nohook) return;   // (the engine contexts of the two passes only)
    if (frame % g_period != g_period - 1) return;
    if (vkn_mprof_rec_detailed && vkn_mprof_rec_detailed((uint32_t)ctx)) { ST(ETR_FSPROG_S_DETAIL_SKIP, 1); return; }
    if (g_stats < 0) { const vkn_dev *d = vkn_device(); g_precise = d->feat.occlusionQueryPrecise != 0; g_stats = d->feat.pipelineStatisticsQuery != 0; }
    if (!q->occ) q->occ = mkqp(VK_QUERY_TYPE_OCCLUSION, 0);
    if (g_stats && !q->st) q->st = mkqp(VK_QUERY_TYPE_PIPELINE_STATISTICS, k_stats);
    if (!q->s) q->s = calloc(ETR_FSPROG_QMAX, sizeof *q->s);
    if (!q->occ || !q->s) return;
    if (!q->st) ST(ETR_FSPROG_S_NOSTATS, 1);
    // as many queries reset as the slot asked last time + a quarter (a reset is a command per query on Turnip), half of the pool the first
    // time; a recording that runs out counts "no room" and the next one of the slot resets more
    uint32_t want = q->need ? q->need + q->need / 4 + 64 : ETR_FSPROG_QMAX / 2; if (want > ETR_FSPROG_QMAX) want = ETR_FSPROG_QMAX;
    vkCmdResetQueryPool(cb, q->occ, 0, want);
    if (q->st) vkCmdResetQueryPool(cb, q->st, 0, want);
    q->n = 0; q->over = 0; q->pending = 0; q->reset = want;
    c->cb = cb; c->slot = slot % RING; c->open = 0; c->pipe = VK_NULL_HANDLE;
    ARM(ctx, 1); atomic_store_explicit(&etr_vkn_fsprog_live, 1, RLX);
    ST(ETR_FSPROG_S_ARMED, 1);
}
static void span_end(fctx *c) {
    slotq *q = &c->q[c->slot];
    vkCmdEndQuery(c->cb, q->occ, c->cur);
    if (q->st) vkCmdEndQuery(c->cb, q->st, c->cur);
    c->open = 0;
}
void etr_vkn_fsprog_rec_end(int ctx) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx)) return;
    fctx *c = &g_c[ctx]; slotq *q = &c->q[c->slot];
    if (c->open) {   // (cannot happen while the visibility layer's pass end hook calls etr_vkn_fsprog_pass_end: the pass ended first)
        c->open = 0; q->n = c->cur;
        if (!g_nohook) LOG(RED "[vkn] fsprog [5.20]: a query span still open at the end of a recording of context %d (no pass end hook?) - the census stops", ctx);
        g_nohook = 1;
    }
    q->pending = q->n != 0;
    ARM(ctx, 0); c->cb = VK_NULL_HANDLE; live_update();
}
static int pass_open(int ctx) {
    etr_vkn_rec *r = etr_vkn_rec_of(ctx);
    vkn_rp_rec *rp = r ? etr_vkn_rec_rp(r) : NULL;
    return rp && vkn_rp_is_open(rp);
}
void etr_vkn_fsprog_bind(int ctx, VkCommandBuffer cb, VkPipeline p) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx)) return;
    fctx *c = &g_c[ctx]; slotq *q = &c->q[c->slot];
    if (cb != c->cb) { ST(ETR_FSPROG_S_OTHER_CB, 1); return; }
    if (c->open) {
        if (c->pipe == p) { q->s[c->cur].draws++; return; }
        span_end(c);
    }
    if (!p) return;
    if (!pass_open(ctx)) { ST(ETR_FSPROG_S_OUTSIDE, 1); return; }
    if (etr_vkn_vis_q_busy && etr_vkn_vis_q_busy(ctx)) { ST(ETR_FSPROG_S_YIELD, 1); return; }
    if (q->n >= q->reset) { ST(ETR_FSPROG_S_NOROOM, 1); q->over++; if (q->need < q->n + q->over) q->need = q->n + q->over; return; }
    const uint32_t k = q->n++;
    if (q->n > q->need) q->need = q->n;
    q->s[k].pipe = p; q->s[k].draws = 1;
    vkCmdBeginQuery(cb, q->occ, k, g_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    if (q->st) vkCmdBeginQuery(cb, q->st, k, 0);
    c->open = 1; c->cur = k; c->pipe = p;
    ST(ETR_FSPROG_S_SPANS, 1);
}
void etr_vkn_fsprog_pass_end(int ctx) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx) || !g_c[ctx].open) return;
    span_end(&g_c[ctx]);
}
void etr_vkn_fsprog_yield(int ctx) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx) || !g_c[ctx].open) return;
    span_end(&g_c[ctx]); ST(ETR_FSPROG_S_YIELD, 1);
}

// ---------------------------------------------------------------- census
static int cmp_rows(const void *a, const void *b) {
    const etr_fsprog_row *x = a, *y = b;
    return x->samples < y->samples ? 1 : x->samples > y->samples ? -1 : x->fs < y->fs ? -1 : x->fs > y->fs;
}
static uint32_t rows_copy(int pass, etr_fsprog_row *out, uint32_t cap) {   // under g_mu
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_nrows[pass] && n < cap; i++) out[n++] = g_rows[pass][i].r;
    qsort(out, n, sizeof *out, cmp_rows);
    return n;
}
uint32_t etr_vkn_fsprog_rows(int pass, etr_fsprog_row *out, uint32_t cap) {
    if (pass < 0 || pass > 1 || !out) return 0;
    pthread_mutex_lock(&g_mu); const uint32_t n = rows_copy(pass, out, cap); pthread_mutex_unlock(&g_mu);
    return n;
}
static double dv(uint64_t a, uint64_t b) { return b ? (double)a / (double)b : 0.0; }
void etr_vkn_fsprog_census(void) {
    if (!g_period) return;
    static etr_fsprog_row r[2][ROWS];
    uint32_t n[2]; uint64_t fr[2];
    pthread_mutex_lock(&g_mu);
    for (int p = 0; p < 2; p++) { n[p] = rows_copy(p, r[p], ROWS); fr[p] = g_sampled[p]; g_nrows[p] = 0; g_sampled[p] = 0; }
    pthread_mutex_unlock(&g_mu);
    static uint64_t last[ETR_FSPROG_S_N]; uint64_t d[ETR_FSPROG_S_N];
    for (int k = 0; k < ETR_FSPROG_S_N; k++) { const uint64_t v = atomic_load_explicit(&g_st[k], RLX); d[k] = v - last[k]; last[k] = v; }
    if (!fr[0] && !fr[1] && !d[ETR_FSPROG_S_ARMED]) return;
    static const char *const kp[2] = {"pre-pass", "OPAQUE"};
    for (int p = 1; p >= 0; p--) {
        uint64_t t[8] = {0}; uint32_t nfit = 0;   // samples, fs inv, ia prims, clip prims, spans, draws, vs inv
        for (uint32_t i = 0; i < n[p]; i++) { t[0] += r[p][i].samples; t[1] += r[p][i].fs_inv; t[2] += r[p][i].ia_prims; t[3] += r[p][i].clip_prims; t[4] += r[p][i].spans; t[5] += r[p][i].draws; t[6] += r[p][i].vs_inv; nfit += (uint32_t)r[p][i].fit; }
        const double f = fr[p] ? (double)fr[p] : 1.0;
        // how many programs (by visible pixels) cover 60 % / 80 %, and how many of those are fit; the share of the 4 biggest fit ones
        uint32_t c60 = 0, c80 = 0, f60 = 0, f80 = 0, k4 = 0; uint64_t acc = 0, fit4 = 0;
        for (uint32_t i = 0; i < n[p]; i++) {
            if (acc * 10 < t[0] * 6) { c60++; f60 += (uint32_t)r[p][i].fit; }
            if (acc * 10 < t[0] * 8) { c80++; f80 += (uint32_t)r[p][i].fit; }
            acc += r[p][i].samples;
            if (r[p][i].fit && k4 < 4) { fit4 += r[p][i].samples; k4++; }
        }
        const double share4 = t[0] ? 100.0 * (double)fit4 / (double)t[0] : 0.0, extra = dv(t[1], t[0]);
        LOG("[vkn] fsprog [5.20]/10s %s (DM_VK_NATIVE_FSPROG=%u): sampled recordings %llu; a sampled frame: visible px %.0f, fs invocations %.0f = %.2f a visible px, "
            "triangles in %.0f, out of clipping %.0f (%.1f px a triangle), vs invocations %.0f, spans %.1f, draws %.1f; programs %u (fit %u): 60 %% of the px by %u (fit %u), 80 %% by %u (fit %u); "
            "the 4 biggest fit programs draw %.1f %%%s",
            kp[p], g_period, (unsigned long long)fr[p], (double)t[0] / f, (double)t[1] / f, extra, (double)t[2] / f, (double)t[3] / f, dv(t[0], t[3]), (double)t[6] / f, (double)t[4] / f,
            (double)t[5] / f, n[p], nfit, c60, f60, c80, f80, share4, d[ETR_FSPROG_S_NOSTATS] ? " (no pipeline statistics on this device: invocations / triangles are 0)" : "");
        const uint32_t top = p ? 12 : 4;
        for (uint32_t i = 0; i < n[p] && i < top; i++) {
            const etr_fsprog_row *x = &r[p][i]; const char *why; etr_vkn_fsprog_fit(x->vs_scan, x->fs_scan, x->has_fs, &why);
            LOG("[vkn] fsprog %s %2u. fs %016llx vs %016llx: %5.1f %% px, %.2f inv a px, %.1f px a tri, draws %.1f, tri %.0f, spans %.1f | %s | vs instr %u img %u (3D %u) | fs %s instr %u img %u outs %#x kill %d",
                kp[p], i + 1, (unsigned long long)x->fs, (unsigned long long)x->vs, t[0] ? 100.0 * (double)x->samples / (double)t[0] : 0.0, dv(x->fs_inv, x->samples),
                dv(x->samples, x->clip_prims), (double)x->draws / f, (double)x->clip_prims / f, (double)x->spans / f, why,
                etr_vkn_fsprog_instr(x->vs_scan), etr_vkn_fsprog_img(x->vs_scan), etr_vkn_fsprog_img3d(x->vs_scan), x->has_fs ? "own" : "none",
                etr_vkn_fsprog_instr(x->fs_scan), etr_vkn_fsprog_img(x->fs_scan), etr_vkn_fsprog_outs(x->fs_scan), etr_vkn_fsprog_kill(x->fs_scan));
        }
        if (p == 1 && fr[1])
            LOG("%s[vkn] fsprog gate V0 [5.20]: (1) the 4 biggest fit programs draw %.1f %% of OPAQUE's visible px (need >= 60): %s; (2) extra px %.2f fs invocations a visible px (need >= 1.4): %s; "
                "(3) the id write: DEPTH_OCCLUSION ms of a DM_VK_NATIVE_VISBUF=3 run minus the base (need <= 0.8; tools/visbuf_gate.py)",
                share4 >= 60.0 && extra >= 1.4 ? "" : RED, share4, share4 >= 60.0 ? "passed" : "FAILED", extra, extra >= 1.4 ? "passed" : "FAILED");
    }
    LOG("%s[vkn] fsprog [5.20] (last 10 s): recordings armed %llu (profiler's detailed ones skipped %llu), spans %llu, read %llu, not ready %llu, no room %llu, pipeline unknown %llu, "
        "binds outside a pass %llu, in another buffer %llu, yielded to the visibility layer %llu",
        d[ETR_FSPROG_S_NOROOM] || d[ETR_FSPROG_S_UNKNOWN_PIPE] ? RED : "", (unsigned long long)d[ETR_FSPROG_S_ARMED], (unsigned long long)d[ETR_FSPROG_S_DETAIL_SKIP],
        (unsigned long long)d[ETR_FSPROG_S_SPANS], (unsigned long long)d[ETR_FSPROG_S_READ], (unsigned long long)d[ETR_FSPROG_S_UNREADY], (unsigned long long)d[ETR_FSPROG_S_NOROOM],
        (unsigned long long)d[ETR_FSPROG_S_UNKNOWN_PIPE], (unsigned long long)d[ETR_FSPROG_S_OUTSIDE], (unsigned long long)d[ETR_FSPROG_S_OTHER_CB], (unsigned long long)d[ETR_FSPROG_S_YIELD]);
    (void)g_sampled_all;
}
