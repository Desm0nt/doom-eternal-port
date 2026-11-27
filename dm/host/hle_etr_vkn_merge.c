// [ETERNAL route B] Package 3.6б: runs of draws merged into one indirect multi-draw - the rules and switches in hle_etr_vkn_merge.h.
// One run per context: a context records on one thread at a time (the engine's job order), so a run needs no lock; the census reads
// relaxed atomics. The merged pipelines are built on a worker of this file (a draw never waits for one).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_merge.h"
#include "hle_etr_vkn_ctx.h"   // [P3]

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = ETR_CTX_REC, QN = 256,   /* [P3] the 13 + the chunk recorders */ RQ_BITS = 12, RQ_N = 1 << RQ_BITS, FLAG_MODS = 64 };
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) __attribute__((weak));
void etr_vkn_draw_emit_end(int ctx) __attribute__((weak));
int etr_vkn_draw_emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *first, const etr_vkn_mx *fx, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff) __attribute__((weak));
int etr_vkn_draw_ring(int ctx, uint64_t bytes, VkBuffer *buf, VkDeviceSize *off, void **cpu) __attribute__((weak));
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
static const char *const k_ctx[ETR_CTX_GAME] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};

static int g_inst, g_req = 1, g_max = 256, g_sync;
static _Atomic int g_dev;   // 0 not checked yet (no device), 1 multi-draw usable, -1 not
static _Atomic uint32_t g_max_locs = 16;

static const char *const k_pwhy[ETR_MRG_P_N] = {"-", "off", "a geometry / tessellation stage", "the VS reads InstanceIndex / BaseInstance / DrawIndex / BaseVertex",
                                               "no free vertex input location", "no free flat location", "record too long", "SPIR-V refused", "module refused"};
const char *etr_vkn_merge_pwhy(int why) { return why >= 0 && why < ETR_MRG_P_N ? k_pwhy[why] : "?"; }
static const char *const k_rwhy[ETR_MRG_R_N] = {"-", "program not mergeable", "merged pipeline not built yet", "indirect", "instance-rate stream", "geometry / tessellation",
                                               "pipeline", "layout", "set", "writer set", "dynamic state", "index buffer", "index offset", "vertex buffers",
                                               "stream offsets (not one vertexOffset)", "VertexIndex", "dynamic offset (not a delta block)", "delta outside the window", "run full"};
const char *etr_vkn_merge_rwhy(int why) { return why >= 0 && why < ETR_MRG_R_N ? k_rwhy[why] : "?"; }

// ---------------------------------------------------------------- the device
static void dev_check(void) {
    if (atomic_load(&g_dev)) return;
    const vkn_dev *d = vkn_device(); if (!d) return;
    const VkPhysicalDeviceLimits *l = &d->props.limits;
    const int ok = d->feat.multiDrawIndirect && d->feat.drawIndirectFirstInstance && l->maxDrawIndirectCount >= 2 && l->maxVertexInputBindings > ETR_MRG_REC_BINDING;
    uint32_t c = l->maxVertexOutputComponents < l->maxFragmentInputComponents ? l->maxVertexOutputComponents : l->maxFragmentInputComponents;
    int z = 0;
    atomic_store(&g_max_locs, c / 4 > 32 ? 32 : c / 4);   // (every caller stores the same value)
    if (atomic_compare_exchange_strong(&g_dev, &z, ok ? 1 : -1) && !ok && g_req)
        LOG(RED "[vkn] merge (3.6б): the device lacks multiDrawIndirect %u / drawIndirectFirstInstance %u (maxDrawIndirectCount %u, bindings %u): DM_VK_NATIVE_MERGE off",
            d->feat.multiDrawIndirect, d->feat.drawIndirectFirstInstance, l->maxDrawIndirectCount, l->maxVertexInputBindings);
}
int etr_vkn_merge_mode(void) {
    if (!g_inst || !g_req) return 0;
    if (!atomic_load_explicit(&g_dev, RLX)) dev_check();
    return atomic_load_explicit(&g_dev, RLX) > 0 ? g_req : 0;
}
uint32_t etr_vkn_merge_max_locs(void) { dev_check(); return atomic_load(&g_max_locs); }
static _Atomic uint64_t g_pw[ETR_MRG_P_N];
void etr_vkn_merge_note_prog(int why) { if (why >= 0 && why < ETR_MRG_P_N) atomic_fetch_add_explicit(&g_pw[why], 1, RLX); }

// ---------------------------------------------------------------- the plan of a program (pure)
int etr_vkn_merge_plan_prog(const etr_vkn_mdyn *d, uint32_t nd, uint16_t vs_inputs, const etr_mrg_scan_t *vs, const etr_mrg_scan_t *fs, uint32_t max_locs,
                            etr_vkn_mprog *mp, etr_mrg_plan *pvs, etr_mrg_plan *pfs) {
    memset(mp, 0, sizeof *mp); memset(pvs, 0, sizeof *pvs); memset(pfs, 0, sizeof *pfs);
    for (int k = 0; k < ETR_SORT_NDYN; k++) mp->dword[k] = -1;
    mp->vid_word = -1;
    if (!vs || !vs->ok || (fs && !fs->ok)) return ETR_MRG_P_SPV;
    if (nd > ETR_SORT_NDYN) return ETR_MRG_P_WORDS;
    if (vs->builtins & (ETR_MRG_B_INSTANCE | ETR_MRG_B_BASEI | ETR_MRG_B_DRAW | ETR_MRG_B_BASEV)) return ETR_MRG_P_BUILTIN;
    uint32_t nfsd = 0, nvsd = 0;
    for (uint32_t k = 0; k < nd; k++) {
        if (!d[k].delta) continue;
        if (d[k].stage == 4 && fs) nfsd++; else if (d[k].stage == 0) nvsd++; else return ETR_MRG_P_STAGES;
    }
    const uint32_t nfv = (nfsd + 3) / 4, w0 = 8 + 4 * nfv, vidw = vs->builtins & ETR_MRG_B_VERTEX ? 1 : 0;
    const uint32_t words = w0 + vidw + nvsd; uint32_t nvec = (words + 3) / 4; if (nvec < 2) nvec = 2;
    if (nvec > ETR_MRG_VECS || nfsd > ETR_MRG_BLKS || nvsd > ETR_MRG_BLKS) return ETR_MRG_P_WORDS;
    const uint32_t nf = 1 + nfv;
    const uint32_t used = (uint32_t)vs_inputs | vs->in_locs;
    for (uint32_t v = 0, l = 0; v < nvec; v++) {
        while (l < 16 && (used >> l & 1)) l++;
        if (l >= 16) return ETR_MRG_P_NOROOM_IN;
        mp->loc[v] = (uint8_t)l++;
    }
    const uint32_t start = fs && fs->in_end > vs->out_end ? fs->in_end : vs->out_end;
    if (start + nf > max_locs || start + nf > 255) return ETR_MRG_P_NOROOM_OUT;
    uint32_t fi = 0, vi = 0;
    for (uint32_t k = 0; k < nd; k++) {
        if (!d[k].delta) continue;
        const int f = d[k].stage == 4;
        const uint32_t word = f ? 8 + fi++ : w0 + vidw + vi++;
        mp->dword[k] = (int8_t)word;
        etr_mrg_plan *pp = f ? pfs : pvs;
        pp->blk[pp->nblk++] = (etr_mrg_blk){d[k].set, d[k].binding, (uint8_t)(word / 4), (uint8_t)(word % 4)};
    }
    if (vidw) { mp->vid_word = (int8_t)w0; pvs->vid = 1; pvs->vid_vec = (uint8_t)(w0 / 4); pvs->vid_comp = (uint8_t)(w0 % 4); }
    pvs->stage = 0; pvs->pc_vec = 0; pvs->in_first = 0; pvs->in_n = nvec; pvs->fwd_n = nf;
    for (uint32_t v = 0; v < nvec; v++) pvs->in_loc[v] = mp->loc[v];
    for (uint32_t v = 0; v < nf; v++) pvs->fwd_loc[v] = start + v;
    if (fs) { pfs->stage = 4; pfs->pc_vec = 1; pfs->in_first = 1; pfs->in_n = nf; for (uint32_t v = 0; v < nf; v++) pfs->in_loc[v] = start + v; }
    mp->nvec = (uint8_t)nvec; mp->nf = (uint8_t)nf; mp->fwd_loc = (uint8_t)start;
    return ETR_MRG_P_OK;
}

// ---------------------------------------------------------------- the run rules (pure)
static uint64_t isz(uint32_t itype) { return itype == VK_INDEX_TYPE_UINT32 ? 4 : 2; }
int etr_vkn_merge_alone(const etr_vkn_pkt *p, const etr_vkn_mx *x) {
    if (!x || !x->mp || !x->mp->ok) return ETR_MRG_R_NOPROG;
    if (p->indirect || !p->count) return ETR_MRG_R_INDIRECT;
    if (x->inst) return ETR_MRG_R_INST;
    if (x->gs) return ETR_MRG_R_STAGES;
    if (!x->wset) return ETR_MRG_R_SET;
    if (p->ibo % isz(p->itype) || p->ibo / isz(p->itype) > 0xffffffffull) return ETR_MRG_R_FIRSTIDX;
    if (p->ndyn > ETR_SORT_NDYN || p->nvb > ETR_SORT_NVB) return ETR_MRG_R_LAYOUT;
    if (!x->mpipe) return ETR_MRG_R_NOPIPE;
    return ETR_MRG_R_OK;
}
int etr_vkn_merge_pair(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t *vo) {
    *vo = 0;
    int why = etr_vkn_merge_alone(b, bx); if (why) return why;
    if (a->pipe != b->pipe || ax->mpipe != bx->mpipe) return ETR_MRG_R_PIPE;
    if (a->pl != b->pl || a->wpl != b->wpl || a->si != b->si || a->hs[0] != b->hs[0] || a->hs[1] != b->hs[1] || ax->mp != bx->mp) return ETR_MRG_R_LAYOUT;
    if (ax->wset != bx->wset || a->ndyn != b->ndyn) return ETR_MRG_R_SET;
    if (a->wset != b->wset) return ETR_MRG_R_WSET;
    if (memcmp(&a->dv, &b->dv, sizeof a->dv)) return ETR_MRG_R_DYNSTATE;
    if (a->ib != b->ib || a->itype != b->itype) return ETR_MRG_R_IB;
    if (ax->used != bx->used || a->nullb != b->nullb || a->nullo != b->nullo) return ETR_MRG_R_VB;
    int have = 0; int64_t k = 0;
    for (uint32_t s = 0; s < ETR_SORT_NVB; s++) {
        if (!(bx->used >> s & 1)) continue;
        if (s >= a->nvb || s >= b->nvb || a->vb[s] != b->vb[s] || ax->stride[s] != bx->stride[s]) return ETR_MRG_R_VB;
        const int64_t dl = (int64_t)b->vbo[s] - (int64_t)a->vbo[s], st = bx->stride[s];
        if (!st) { if (dl) return ETR_MRG_R_VBOFF; continue; }
        if (dl % st) return ETR_MRG_R_VBOFF;
        if (!have) { k = dl / st; have = 1; } else if (dl / st != k) return ETR_MRG_R_VBOFF;
    }
    if (k < -2147483647ll || k > 2147483647ll) return ETR_MRG_R_VBOFF;
    const etr_vkn_mprog *mp = bx->mp;
    for (uint32_t q = 0; q < b->ndyn; q++) {
        if (mp->dword[q] < 0) { if (a->dyn[q] != b->dyn[q]) return ETR_MRG_R_DYN; continue; }
        const int64_t dd = (int64_t)b->dyn[q] - (int64_t)a->dyn[q];
        if (dd < 0 || dd % 16 || bx->win[q] != ax->win[q] || dd / 16 > 0xffff || dd / 16 + bx->rows[q] > ax->win[q]) return ETR_MRG_R_WIN;
    }
    *vo = (int32_t)k;
    return ETR_MRG_R_OK;
}
void etr_vkn_merge_record(const etr_vkn_pkt *a, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t vo, uint32_t j, uint32_t *rec, uint32_t cmd[5]) {
    const etr_vkn_mprog *mp = bx->mp;
    memset(rec, 0, 16u * mp->nvec);
    if (b->has_pc) memcpy(rec, b->pc, 32);
    if (b->wpl) rec[4] = bx->stamp;   // (a writer program has no fragment stage of its own: its FS bytes are zeros)
    for (uint32_t q = 0; q < b->ndyn; q++)
        if (mp->dword[q] >= 0) rec[mp->dword[q]] = (uint32_t)((b->dyn[q] - a->dyn[q]) / 16) | (uint32_t)bx->rows[q] << 16;
    if (mp->vid_word >= 0) rec[mp->vid_word] = (uint32_t)vo;
    cmd[0] = b->count; cmd[1] = 1; cmd[2] = (uint32_t)(b->ibo / isz(b->itype)); cmd[3] = (uint32_t)vo; cmd[4] = j;
}
int etr_vkn_merge_check(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec, const uint32_t cmd[5], uint32_t j) {
    const etr_vkn_mprog *mp = bx->mp;
    if (cmd[0] != b->count) return 1;
    if (cmd[1] != 1) return 2;
    if ((uint64_t)cmd[2] * isz(a->itype) != b->ibo) return 3;
    if (cmd[4] != j) return 4;
    const int32_t vo = (int32_t)cmd[3];
    for (uint32_t s = 0; s < ETR_SORT_NVB; s++) if (bx->used >> s & 1) { if (a->vb[s] != b->vb[s] || (int64_t)a->vbo[s] + (int64_t)vo * ax->stride[s] != (int64_t)b->vbo[s]) return 5; }
    if (b->has_pc && memcmp(rec, b->pc, 16)) return 6;
    if (b->has_pc && !b->wpl && memcmp(rec + 4, b->pc + 16, 16)) return 7;
    if (b->wpl && rec[4] != bx->stamp) return 8;
    for (uint32_t q = 0; q < b->ndyn; q++) {
        if (mp->dword[q] < 0) { if (a->dyn[q] != b->dyn[q]) return 10; continue; }
        const uint32_t dw = rec[mp->dword[q]], dr = dw & 0xffff, nr = dw >> 16;
        if ((uint64_t)a->dyn[q] + 16ull * dr != b->dyn[q] || nr != bx->rows[q] || dr + nr > ax->win[q]) return 9;
    }
    if (mp->vid_word >= 0 && (int32_t)rec[mp->vid_word] != vo) return 11;
    return 0;
}

// ---------------------------------------------------------------- statistics
enum { S_OFFERED, S_TAKEN, S_RUNS, S_RUN_DRAWS, S_SINGLE, S_LONGEST, S_CHECKS, S_CHECK_BAD, S_BREQ, S_BUILT, S_BFAIL, S_RQFULL, S_NORING, S_EMITFAIL, S_LOST, S_N };
static const char *const k_sname[S_N] = {"offered", "taken", "runs", "run_draws", "single", "longest", "checks", "check_bad", "breq", "built", "bfail", "rqfull", "noring", "emitfail", "lost"};
static _Atomic uint64_t g_s[S_N], g_cs[CTX_N][S_N], g_why[CTX_N][ETR_MRG_R_N];
#define SADD(k, v) atomic_fetch_add_explicit(&g_s[k], (uint64_t)(v), RLX)
#define CADD(c, k, v) atomic_fetch_add_explicit(&g_cs[c][k], (uint64_t)(v), RLX)
uint64_t etr_vkn_merge_stat(const char *n) {
    for (int k = 0; k < S_N; k++) if (!strcmp(n, k_sname[k])) return atomic_load(&g_s[k]);
    if (!strncmp(n, "why:", 4)) { const int w = atoi(n + 4); uint64_t s = 0; if (w >= 0 && w < ETR_MRG_R_N) for (int c = 0; c < CTX_N; c++) s += atomic_load(&g_why[c][w]); return s; }
    return 0;
}

// ---------------------------------------------------------------- the runs
typedef struct { etr_vkn_pkt p; etr_vkn_mx x; int32_t vo; } mdraw;
typedef struct { VkCommandBuffer cb; mdraw *d; uint32_t n, cap; } mrun;
static mrun g_r[CTX_N];
int etr_vkn_merge_held(int ctx) { return ctx >= 0 && ctx < CTX_N ? (int)g_r[ctx].n : 0; }
static void one_by_one(int ctx, mrun *r, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) if (etr_vkn_draw_emit) etr_vkn_draw_emit(ctx, r->cb, &r->d[k].p, k == 0, 0);
    if (etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ctx);
}
static void flush_run(int ctx, mrun *r) {
    const uint32_t n = r->n; if (!n) return;
    r->n = 0;
    if (n == 1) { one_by_one(ctx, r, 1); SADD(S_SINGLE, 1); CADD(ctx, S_SINGLE, 1); return; }
    const etr_vkn_mprog *mp = r->d[0].x.mp; const uint32_t rw = 4u * mp->nvec;
    SADD(S_RUNS, 1); SADD(S_RUN_DRAWS, n); CADD(ctx, S_RUNS, 1); CADD(ctx, S_RUN_DRAWS, n);
    for (uint64_t m = atomic_load(&g_s[S_LONGEST]); n > m && !atomic_compare_exchange_weak(&g_s[S_LONGEST], &m, n);) {}
    for (uint64_t m = atomic_load(&g_cs[ctx][S_LONGEST]); n > m && !atomic_compare_exchange_weak(&g_cs[ctx][S_LONGEST], &m, n);) {}
    if (g_req == 2) {   // verify: the records and commands made and decoded back, the draws recorded one by one
        uint32_t rec[4 * ETR_MRG_VECS], cmd[5]; int bad = 0;
        for (uint32_t j = 0; j < n; j++) {
            etr_vkn_merge_record(&r->d[0].p, &r->d[j].p, &r->d[j].x, r->d[j].vo, j, rec, cmd);
            if (etr_vkn_merge_check(&r->d[0].p, &r->d[0].x, &r->d[j].p, &r->d[j].x, rec, cmd, j)) bad = 1;
        }
        SADD(S_CHECKS, 1); CADD(ctx, S_CHECKS, 1); if (bad) { SADD(S_CHECK_BAD, 1); CADD(ctx, S_CHECK_BAD, 1); }
        one_by_one(ctx, r, n);
        return;
    }
    VkBuffer cbuf = VK_NULL_HANDLE, rbuf = VK_NULL_HANDLE; VkDeviceSize coff = 0, roff = 0; void *cc = NULL, *rc = NULL;
    if (!etr_vkn_draw_ring || !etr_vkn_draw_emit_run || etr_vkn_draw_ring(ctx, 20ull * n, &cbuf, &coff, &cc) || etr_vkn_draw_ring(ctx, 4ull * rw * n, &rbuf, &roff, &rc)) {
        SADD(S_NORING, 1); one_by_one(ctx, r, n); return;
    }
    uint32_t *cmd = cc, *rec = rc;
    for (uint32_t j = 0; j < n; j++) etr_vkn_merge_record(&r->d[0].p, &r->d[j].p, &r->d[j].x, r->d[j].vo, j, rec + (size_t)j * rw, cmd + 5 * (size_t)j);
    if (etr_vkn_draw_emit_run(ctx, r->cb, &r->d[0].p, &r->d[0].x, n, cbuf, coff, rbuf, roff)) { SADD(S_EMITFAIL, 1); one_by_one(ctx, r, n); return; }
    if (etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ctx);
}
void etr_vkn_merge_flush(int ctx) { if (ctx >= 0 && ctx < CTX_N && g_r[ctx].n) flush_run(ctx, &g_r[ctx]); }
int etr_vkn_merge_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x) {
    if (!etr_vkn_merge_mode() || ctx < 0 || ctx >= CTX_N || !cb || !p || !x) return 0;
    mrun *r = &g_r[ctx];
    SADD(S_OFFERED, 1); CADD(ctx, S_OFFERED, 1);
    if (r->n && r->cb != cb) { SADD(S_LOST, r->n); r->n = 0; }   // (a run of a recording that never ended: its pass ended through the hook)
    const int why = etr_vkn_merge_alone(p, x);
    if (why) { atomic_fetch_add_explicit(&g_why[ctx][why], 1, RLX); return 0; }
    if (r->n) {
        int32_t vo = 0; int w2 = etr_vkn_merge_pair(&r->d[0].p, &r->d[0].x, p, x, &vo);
        if (!w2 && r->n >= (uint32_t)g_max) w2 = ETR_MRG_R_FULL;
        if (!w2) { mdraw *m = &r->d[r->n++]; m->p = *p; m->x = *x; m->vo = vo; SADD(S_TAKEN, 1); CADD(ctx, S_TAKEN, 1); return 1; }
        atomic_fetch_add_explicit(&g_why[ctx][w2], 1, RLX);
        flush_run(ctx, r);
    }
    if (!r->cap) {
        const uint32_t cap = (uint32_t)g_max;
        mdraw *d = malloc(sizeof *d * cap); if (!d) return 0;
        r->d = d; r->cap = cap;
    }
    r->cb = cb; r->d[0].p = *p; r->d[0].x = *x; r->d[0].vo = 0; r->n = 1;
    SADD(S_TAKEN, 1); CADD(ctx, S_TAKEN, 1);
    return 1;
}

// ---------------------------------------------------------------- the merged pipelines (a worker builds them)
typedef struct { vkn_pso_key k; vkn_pso_src s; } breq;
static breq g_q[QN]; static uint32_t g_qh, g_qt; static int g_thr;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_rq[RQ_N]; static uint32_t g_nrq;
static void build_one(const breq *q) {
    int built = 0; uint64_t ns = 0;
    const VkPipeline p = vkn_pso_get(&q->k, &q->s, &built, &ns);
    if (p) SADD(S_BUILT, 1); else SADD(S_BFAIL, 1);
    if (!p && atomic_load(&g_s[S_BFAIL]) <= 2) LOG(RED "[vkn] merge (3.6б): a merged pipeline failed to build (its draws stay one by one; counted)");
}
static void *worker(void *u) {
    (void)u;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (g_qh == g_qt) pthread_cond_wait(&g_cv, &g_mu);
        const breq q = g_q[g_qh % QN]; g_qh++;
        pthread_mutex_unlock(&g_mu);
        build_one(&q);
    }
    return NULL;
}
VkPipeline etr_vkn_merge_pipeline(const vkn_pso_key *base, const vkn_pso_src *src) {
    if (!base) return VK_NULL_HANDLE;
    vkn_pso_key k = *base; k.variant |= ETR_MRG_VARIANT;
    VkPipeline p = vkn_pso_get(&k, NULL, NULL, NULL);
    if (p || !src) return p;
    const uint64_t h = vkn_pso_key_hash(&k);
    pthread_mutex_lock(&g_mu);
    uint32_t i = (uint32_t)(h >> (64 - RQ_BITS));
    int asked = 0; for (uint32_t n = 0; n < RQ_N && g_rq[i]; n++, i = (i + 1) & (RQ_N - 1)) if (g_rq[i] == h) { asked = 1; break; }
    if (!asked && (g_nrq >= RQ_N * 3 / 4 || g_qt - g_qh >= QN)) { pthread_mutex_unlock(&g_mu); SADD(S_RQFULL, 1); return VK_NULL_HANDLE; }
    if (asked) { pthread_mutex_unlock(&g_mu); return VK_NULL_HANDLE; }
    for (i = (uint32_t)(h >> (64 - RQ_BITS)); g_rq[i]; i = (i + 1) & (RQ_N - 1)) {}
    g_rq[i] = h; g_nrq++;
    SADD(S_BREQ, 1);
    if (g_sync) { pthread_mutex_unlock(&g_mu); breq q = {k, *src}; build_one(&q); return vkn_pso_get(&k, NULL, NULL, NULL); }
    g_q[g_qt % QN] = (breq){k, *src}; g_qt++;
    if (!g_thr) { pthread_t t; if (!pthread_create(&t, NULL, worker, NULL)) { pthread_detach(t); g_thr = 1; } }
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return VK_NULL_HANDLE;
}
static struct { int kind; uint32_t set, loc; VkShaderModule m; } g_fm[FLAG_MODS]; static int g_nfm;
VkShaderModule etr_vkn_merge_flag_module(int kind, uint32_t set, uint32_t loc) {
    VkShaderModule m = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nfm; i++) if (g_fm[i].kind == kind && g_fm[i].set == set && g_fm[i].loc == loc) m = g_fm[i].m;
    if (!m && g_nfm < FLAG_MODS) {
        uint32_t w[1024]; const size_t n = etr_vkn_mrg_flag_spv(kind, set, loc, w, 1024);
        if (n && (m = vkn_module_create(w, n))) { g_fm[g_nfm].kind = kind; g_fm[g_nfm].set = set; g_fm[g_nfm].loc = loc; g_fm[g_nfm].m = m; g_nfm++; }
    }
    pthread_mutex_unlock(&g_mu);
    return m;
}

// ---------------------------------------------------------------- install / census
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_merge_install(void) {
    if (g_inst || etr_vkn_mode() != VKN_NATIVE) return;
    g_req = env_int("DM_VK_NATIVE_MERGE", 1); if (g_req < 0 || g_req > 2) g_req = 1;
    g_max = env_int("DM_VK_NATIVE_MERGE_MAX", 256); if (g_max < 2) g_max = 2; if (g_max > 4096) g_max = 4096;
    g_inst = 1;
    static const char *const k_m[3] = {"off (one draw a command, as before 3.6б)", "runs merged into indirect multi-draws", "verify (runs formed and checked, drawn one by one)"};
    LOG("[vkn] merge (3.6б): DM_VK_NATIVE_MERGE=%d = %s; longest run %d (DM_VK_NATIVE_MERGE_MAX); census every 10 s", g_req, k_m[g_req], g_max);
}
void etr_vkn_merge_census(void) {
    if (!g_inst || !g_req) return;
    static uint64_t last[S_N], clast[CTX_N][S_N], wlast[CTX_N][ETR_MRG_R_N], pf;
    uint64_t d[S_N], sum = 0;
    for (int k = 0; k < S_N; k++) { const uint64_t v = atomic_load(&g_s[k]); d[k] = v - last[k]; if (k != S_LONGEST) sum += d[k]; last[k] = v; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    const double fr = df ? (double)df : 1.0;
    if (!sum) return;
    char pw[400]; int pa = 0; pw[0] = '-'; pw[1] = 0;
    for (int k = 0; k < ETR_MRG_P_N && pa < (int)sizeof pw - 80; k++) { const uint64_t v = atomic_load(&g_pw[k]); if (v) pa += snprintf(pw + pa, sizeof pw - (size_t)pa, "%s%s %llu", pa ? ", " : "", k ? k_pwhy[k] : "merged", (unsigned long long)v); }
    LOG("%s[vkn] merge/10s [3.6б] (MERGE=%d, device %s): draws held %.1f a frame; runs of 2+ %.1f a frame (%.1f draws, longest since start %llu), alone %.1f; pipelines asked %llu, built %llu, "
        "failed %llu, table full %llu; ring failures %llu, record failures %llu, lost with an unended recording %llu; [=2] runs checked %llu, MISMATCHES %llu; programs since start: %s",
        d[S_CHECK_BAD] || d[S_BFAIL] ? RED : "", g_req, atomic_load(&g_dev) > 0 ? "ok" : "lacks multi-draw", (double)d[S_TAKEN] / fr, (double)d[S_RUNS] / fr, (double)d[S_RUN_DRAWS] / fr,
        (unsigned long long)atomic_load(&g_s[S_LONGEST]), (double)d[S_SINGLE] / fr, (unsigned long long)d[S_BREQ], (unsigned long long)d[S_BUILT], (unsigned long long)d[S_BFAIL],
        (unsigned long long)d[S_RQFULL], (unsigned long long)d[S_NORING], (unsigned long long)d[S_EMITFAIL], (unsigned long long)d[S_LOST], (unsigned long long)d[S_CHECKS], (unsigned long long)d[S_CHECK_BAD], pw);
    for (int c = 0; c < CTX_N; c++) {
        uint64_t x[S_N], w[ETR_MRG_R_N], nw = 0;
        for (int k = 0; k < S_N; k++) { const uint64_t v = atomic_load(&g_cs[c][k]); x[k] = v - clast[c][k]; clast[c][k] = v; }
        for (int k = 0; k < ETR_MRG_R_N; k++) { const uint64_t v = atomic_load(&g_why[c][k]); w[k] = v - wlast[c][k]; wlast[c][k] = v; nw += w[k]; }
        if (x[S_OFFERED] < 50) continue;
        const double D = (double)x[S_OFFERED], cmds = (double)(x[S_OFFERED] - x[S_RUN_DRAWS] + x[S_RUNS]);
        char why[900]; int at = 0; why[0] = 0;
        for (int k = 1; k < ETR_MRG_R_N && at < (int)sizeof why - 80; k++) if (w[k]) at += snprintf(why + at, sizeof why - (size_t)at, "%s%s %.1f %%", at ? ", " : "", k_rwhy[k], 100.0 * (double)w[k] / D);
        LOG("[vkn] merge/10s [3.6б] %s: draws offered %.1f a frame, in runs of 2+ %.1f (%.1f runs, %.2f draws a run, longest %llu) -> draw commands %.1f instead of %.1f (-%.1f %%); "
            "why a draw ended a run / was not held: %s",
            c < ETR_CTX_GAME ? k_ctx[c] : etr_ctx_name(c), D / fr, (double)x[S_RUN_DRAWS] / fr, (double)x[S_RUNS] / fr, x[S_RUNS] ? (double)x[S_RUN_DRAWS] / (double)x[S_RUNS] : 0.0, (unsigned long long)atomic_load(&g_cs[c][S_LONGEST]),
            cmds / fr, D / fr, D > 0 ? 100.0 * (D - cmds) / D : 0.0, nw ? why : "-");
    }
}
void etr_vkn_merge_test_reset(int mode, int max_run) {
    for (int c = 0; c < CTX_N; c++) { g_r[c].n = 0; for (int k = 0; k < S_N; k++) atomic_store(&g_cs[c][k], 0); for (int k = 0; k < ETR_MRG_R_N; k++) atomic_store(&g_why[c][k], 0); }
    for (int k = 0; k < S_N; k++) atomic_store(&g_s[k], 0);
    g_req = mode; g_max = max_run > 1 ? max_run : 256; g_inst = 1; g_sync = 1; atomic_store(&g_dev, mode ? 1 : 0); atomic_store(&g_max_locs, 32);
    for (int c = 0; c < CTX_N; c++) if (g_r[c].cap < (uint32_t)g_max) { free(g_r[c].d); g_r[c].d = NULL; g_r[c].cap = 0; }
    memset(g_rq, 0, sizeof g_rq); g_nrq = 0;
}
#endif
