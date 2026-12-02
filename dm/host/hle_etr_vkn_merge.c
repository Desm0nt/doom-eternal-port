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
#include "hle_etr_vkn_vtx.h"   // [5.15д] the stream slots' record words (weak: a link without it never pulls)
#pragma weak etr_ctx_name   // (hle_etr_vkn_parrec.c; this module's own test links it alone)
#pragma weak etr_vkn_vtx_words
#pragma weak etr_vkn_vtx_slot_addr

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = ETR_CTX_REC, QN = 256,   /* [P3] the 13 + the chunk recorders */ RQ_BITS = 12, RQ_N = 1 << RQ_BITS, FLAG_MODS = 64 };
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) __attribute__((weak));
void etr_vkn_draw_emit_end(int ctx) __attribute__((weak));
int etr_vkn_draw_emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *first, const etr_vkn_mx *fx, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff) __attribute__((weak));
int etr_vkn_draw_ring(int ctx, uint64_t bytes, VkBuffer *buf, VkDeviceSize *off, void **cpu) __attribute__((weak));
// [2.2 27.11] the visibility counter (hle_etr_vkn_vis.h) and a single draw from one of its records (hle_etr_vkn_draw.c)
int etr_vkn_draw_emit_rec(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, VkBuffer rb, VkDeviceSize ro, uint32_t *rw) __attribute__((weak));
int etr_vkn_hiz_cmd_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) __attribute__((weak));   // [5.4г 1.12] hle_etr_vkn_hiz.c
void etr_vkn_hiz_cmd_box(int ctx, uint32_t rec, const etr_vkn_pkt *p, const etr_vkn_hzd *hz) __attribute__((weak));
int etr_vkn_vis_fold_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) __attribute__((weak));
void etr_vkn_vis_fold_cond(int ctx, uint32_t rec, uint32_t cw, uint64_t src) __attribute__((weak));
void etr_vkn_vis_fold_tag(int ctx, uint32_t rec, uint32_t tag) __attribute__((weak));   // [5.4 30.11] the predictor's tag of a record
int etr_vkn_vis_fold_mode(int ctx) __attribute__((weak));
void etr_vkn_vis_fold_note(int kind, uint32_t n) __attribute__((weak));
enum { MRG_F_ONE = 0, MRG_F_RUN = 2, MRG_F_RUNREC = 3, MRG_F_RUNNO = 4, MRG_F_BACK = 5 };   // (= hle_etr_vkn_vis.h ETR_VIS_F_*)
static void fold_note(int k, uint32_t n) { if (etr_vkn_vis_fold_note) etr_vkn_vis_fold_note(k, n); }
// [1.4 27.11] the streams of a run folded: one binding per buffer, the commands' vertexOffset = V0 + k (hle_etr_vkn_vb1.h; weak: without
// them the run binds the first draw's offsets and draws with k, as in 3.6б)
int etr_vkn_draw_run_v0(int ctx, const etr_vkn_pkt *p, int32_t kmin, int32_t kmax, int32_t *v0) __attribute__((weak));
int etr_vkn_draw_emit_run2(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *first, const etr_vkn_mx *fx, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf,
                           VkDeviceSize roff, int32_t kmin, int32_t kmax, int32_t v0) __attribute__((weak));
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
static const char *const k_ctx[ETR_CTX_GAME] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};

static int g_inst, g_req = 1, g_max = 256, g_sync, g_tex = 1, g_cond = 1;   // [3.6б-2] g_tex / g_cond: DM_VK_NATIVE_MERGE_TEX / _COND
static _Atomic int g_dev;   // 0 not checked yet (no device), 1 multi-draw usable, -1 not
static _Atomic uint32_t g_max_locs = 16;

static const char *const k_pwhy[ETR_MRG_P_N] = {"-", "off", "a geometry / tessellation stage", "the VS reads InstanceIndex / BaseInstance / DrawIndex / BaseVertex",
                                               "no free vertex input location", "no free flat location", "record too long", "SPIR-V refused", "module refused"};
const char *etr_vkn_merge_pwhy(int why) { return why >= 0 && why < ETR_MRG_P_N ? k_pwhy[why] : "?"; }
static const char *const k_rwhy[ETR_MRG_R_N] = {"-", "program not mergeable", "merged pipeline not built yet", "indirect", "instance-rate stream", "geometry / tessellation",
                                               "pipeline", "layout", "set", "writer set", "dynamic state", "index buffer", "index offset", "vertex buffers",
                                               "stream offsets (not one vertexOffset)", "VertexIndex", "dynamic offset (not a delta block)", "delta outside the window", "run full",
                                               "a texture not as the heap holds it", "a condition the program cannot carry", "a delta block without a device address",
                                               "vertex pulling: its layout / streams cannot be pulled"};   // [5.15д]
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
int etr_vkn_merge_dev_ok(void) { if (!atomic_load_explicit(&g_dev, RLX)) dev_check(); return atomic_load_explicit(&g_dev, RLX) > 0; }   // [5.4 30.11] multi-draw usable (whatever MERGE is)
void etr_vkn_merge_test_dev(int ok, uint32_t locs) { atomic_store(&g_dev, ok ? 1 : -1); atomic_store(&g_max_locs, locs); }
static _Atomic uint64_t g_pw[ETR_MRG_P_N];
void etr_vkn_merge_note_prog(int why) { if (why >= 0 && why < ETR_MRG_P_N) atomic_fetch_add_explicit(&g_pw[why], 1, RLX); }
int etr_vkn_merge_tex_on(void) { return g_tex; }
int etr_vkn_merge_cond_on(void) { return g_cond; }
static _Atomic uint64_t g_pf_tex, g_pf_texn, g_pf_cond, g_pf_fell1, g_pf_fell2;   // [3.6б-2] programs with bindless textures (and how many), with the condition, plans tried again
void etr_vkn_merge_note_feat(int ntex, int cond, int fell) {
    if (ntex) { atomic_fetch_add_explicit(&g_pf_tex, 1, RLX); atomic_fetch_add_explicit(&g_pf_texn, (uint64_t)ntex, RLX); }
    if (cond) atomic_fetch_add_explicit(&g_pf_cond, 1, RLX);
    if (fell == 1) atomic_fetch_add_explicit(&g_pf_fell1, 1, RLX); else if (fell == 2) atomic_fetch_add_explicit(&g_pf_fell2, 1, RLX);
}

// ---------------------------------------------------------------- the plan of a program (pure)
int etr_vkn_merge_plan_prog(const etr_vkn_mdyn *d, uint32_t nd, uint16_t vs_inputs, const etr_mrg_scan_t *vs, const etr_mrg_scan_t *fs, uint32_t max_locs,
                            etr_vkn_mprog *mp, etr_mrg_plan *pvs, etr_mrg_plan *pfs) {
    return etr_vkn_merge_plan_prog2(d, nd, vs_inputs, vs, fs, max_locs, NULL, mp, pvs, pfs);
}
int etr_vkn_merge_plan_prog2(const etr_vkn_mdyn *d, uint32_t nd, uint16_t vs_inputs, const etr_mrg_scan_t *vs, const etr_mrg_scan_t *fs, uint32_t max_locs,
                             const etr_vkn_mplan_in *in, etr_vkn_mprog *mp, etr_mrg_plan *pvs, etr_mrg_plan *pfs) {
    memset(mp, 0, sizeof *mp); memset(pvs, 0, sizeof *pvs); memset(pfs, 0, sizeof *pfs);
    for (int k = 0; k < ETR_SORT_NDYN; k++) { mp->dword[k] = -1; mp->foot[k] = ETR_MRG_FOOT_ANY; }
    for (int k = 0; k < ETR_MRG_TEXN; k++) mp->tword[k] = -1;
    mp->vid_word = -1; mp->cond_word = -1;
    const uint32_t ntex = in && in->tex ? in->ntex : 0, condw = in && in->cond ? 1 : 0, bw = in && in->bda ? 2 : 1;   // [5.15в] bw: words a delta block
    const int pull = in && in->pull;   // [5.15д] the VS pulls its inputs: no vertexOffset word, the slots after the VS textures, its locations free
    const uint32_t pn = pull ? (in->pull_n > ETR_MRG_PULL_SLOTS ? ETR_MRG_PULL_SLOTS : in->pull_n) : 0, pullw = pn ? pn + 1 : 0, vcap = pull ? ETR_MRG_VECS : ETR_MRG_VECS_OLD;
    if (ntex > ETR_MRG_TEXN) return ETR_MRG_P_WORDS;
    uint32_t nfst = 0, nvst = 0;
    for (uint32_t t = 0; t < ntex; t++) { if (in->tex[t].stage == 4 && fs) nfst++; else if (in->tex[t].stage == 0) nvst++; else return ETR_MRG_P_STAGES; }
    if (!vs || !vs->ok || (fs && !fs->ok)) return ETR_MRG_P_SPV;
    if (nd > ETR_SORT_NDYN) return ETR_MRG_P_WORDS;
    if (vs->builtins & (ETR_MRG_B_INSTANCE | ETR_MRG_B_BASEI | ETR_MRG_B_DRAW | ETR_MRG_B_BASEV)) return ETR_MRG_P_BUILTIN;
    uint32_t nfsd = 0, nvsd = 0;
    for (uint32_t k = 0; k < nd; k++) {
        if (!d[k].delta) continue;
        if (d[k].stage == 4 && fs) nfsd++; else if (d[k].stage == 0) nvsd++; else return ETR_MRG_P_STAGES;
    }
    const uint32_t nfv = (bw * nfsd + nfst + 3) / 4, w0 = 8 + 4 * nfv, vidw = !pull && (vs->builtins & ETR_MRG_B_VERTEX) ? 1 : 0;
    const uint32_t words = w0 + vidw + condw + bw * nvsd + nvst + pullw; uint32_t nvec = (words + 3) / 4; if (nvec < 2) nvec = 2;
    if (nvec > vcap || nfsd > ETR_MRG_BLKS || nvsd > ETR_MRG_BLKS || nfst > ETR_MRG_BLKS || nvst > ETR_MRG_BLKS) return ETR_MRG_P_WORDS;
    const uint32_t nf = 1 + nfv;
    const uint32_t used = pull ? 0u : (uint32_t)vs_inputs | vs->in_locs;   // ([5.15д] a pulled VS's inputs are Private: every location free)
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
        const uint32_t word = f ? 8 + fi : w0 + vidw + condw + vi;
        if (f) fi += bw; else vi += bw;
        mp->dword[k] = (int8_t)word;
        etr_mrg_plan *pp = f ? pfs : pvs;
        pp->blk[pp->nblk++] = (etr_mrg_blk){d[k].set, d[k].binding, (uint8_t)(word / 4), (uint8_t)(word % 4), (uint8_t)k};
    }
    if (vidw) { mp->vid_word = (int8_t)w0; pvs->vid = 1; pvs->vid_vec = (uint8_t)(w0 / 4); pvs->vid_comp = (uint8_t)(w0 % 4); }
    if (condw) {   // [3.6б-2]
        const uint32_t cw = w0 + vidw; mp->cond_word = (int8_t)cw;
        pvs->cond = 1; pvs->cond_vec = (uint8_t)(cw / 4); pvs->cond_comp = (uint8_t)(cw % 4); pvs->cond_set = in->cond_set;
    }
    for (uint32_t t = 0; t < ntex; t++) {   // [3.6б-2] the texture handles: FS after its deltas, VS after its deltas
        const int f = in->tex[t].stage == 4;
        const uint32_t word = f ? 8 + fi++ : w0 + vidw + condw + vi++;
        etr_mrg_plan *pp = f ? pfs : pvs;
        pp->tex[pp->ntex++] = (etr_mrg_blk){in->tex[t].set, in->tex[t].binding, (uint8_t)(word / 4), (uint8_t)(word % 4), (uint8_t)t};
        mp->tb[mp->ntex] = in->tex[t].b; mp->tword[mp->ntex] = (int8_t)word; mp->ntex++;
    }
    mp->vlocs = (uint16_t)vs->in_locs;   // [5.15д]
    if (pull) {   // [5.15д] the stream slots after the VS textures
        const uint32_t pw = w0 + vidw + condw + vi;
        mp->pull = 1; mp->pull_n = (uint8_t)pn; mp->pull_word = (int8_t)pw;
        pvs->pull = 1; pvs->pull_n = (uint8_t)pn; pvs->pull_vec = (uint8_t)(pw / 4); pvs->pull_comp = (uint8_t)(pw % 4); pvs->pull_spec = ETR_MRG_PULL_SPEC;
    }
    pvs->tex_set = pfs->tex_set = in ? in->tex_set : 0; pvs->samp_set = pfs->samp_set = in ? in->samp_set : 0;
    pvs->tex_cap = pfs->tex_cap = in ? in->tex_cap : 0; pvs->samp_cap = pfs->samp_cap = in ? in->samp_cap : 0;
    pvs->stage = 0; pvs->pc_vec = 0; pvs->in_first = 0; pvs->in_n = nvec; pvs->fwd_n = nf;
    for (uint32_t v = 0; v < nvec; v++) pvs->in_loc[v] = mp->loc[v];
    for (uint32_t v = 0; v < nf; v++) pvs->fwd_loc[v] = start + v;
    if (fs) { pfs->stage = 4; pfs->pc_vec = 1; pfs->in_first = 1; pfs->in_n = nf; for (uint32_t v = 0; v < nf; v++) pfs->in_loc[v] = start + v; }
    mp->nvec = (uint8_t)nvec; mp->nf = (uint8_t)nf; mp->fwd_loc = (uint8_t)start;
    if (bw == 2) { mp->bda = 1; pvs->bda = 1; pfs->bda = 1; }   // [5.15в]
    return ETR_MRG_P_OK;
}
void etr_vkn_merge_set_foot(etr_vkn_mprog *mp, const etr_mrg_plan *pv, const etr_mrg_res *rv, const etr_mrg_plan *pf, const etr_mrg_res *rf) {
    for (int q = 0; q < ETR_SORT_NDYN; q++) mp->foot[q] = mp->dword[q] >= 0 ? 0 : ETR_MRG_FOOT_ANY;
    for (int s = 0; s < 2; s++) {
        const etr_mrg_plan *p = s ? pf : pv; const etr_mrg_res *r = s ? rf : rv;
        if (!p || !r) continue;
        for (uint32_t k = 0; k < p->nblk && k < ETR_MRG_BLKS; k++) {
            uint16_t *f = &mp->foot[p->blk[k].q % ETR_SORT_NDYN]; const uint16_t v = r->foot[k];
            if (*f != ETR_MRG_FOOT_ANY && (v == ETR_MRG_FOOT_ANY || v > *f)) *f = v;
        }
    }
}
// [3.6б-2] what a draw's delta block needs of the window: its footprint, at most its own range (rows past it read 0 through the select)
static uint32_t need_rows(const etr_vkn_mprog *mp, uint32_t q, uint32_t rows) { const uint32_t f = mp->foot[q]; return f < rows ? f : rows; }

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
    if (x->tbad) return ETR_MRG_R_TEXHEAP;   // [3.6б-2]
    if (x->cw && x->mp->cond_word < 0 && !x->fold) return ETR_MRG_R_COND;   // [2.2 27.11] (the counter carries it)
    if (x->mp->cond_word >= 0 && !x->cset) return ETR_MRG_R_SET;
    if (x->mp->bda) for (uint32_t q = 0; q < p->ndyn; q++) if (x->mp->dword[q] >= 0 && !x->addr[q]) return ETR_MRG_R_NOADDR;   // [5.15в]
    if (x->mp->pull && x->vbad) return ETR_MRG_R_VTX;   // [5.15д]
    if (!x->mpipe) return ETR_MRG_R_NOPIPE;
    return ETR_MRG_R_OK;
}
int etr_vkn_merge_pair(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t *vo) { return etr_vkn_merge_pair2(a, ax, b, bx, vo, NULL); }
static int set_sub(const etr_vkn_mx *ax, const etr_vkn_mx *bx) {   // [3.6б-2] the first kind of binding whose descriptors differ
    for (int k = 0; k < ETR_MRG_SC_N; k++) if (ax->sh[k] != bx->sh[k]) return ETR_MRG_S_SET_TEX + k;
    return ETR_MRG_S_SET_TEX + ETR_MRG_SC_OTHER;
}
int etr_vkn_merge_pair2(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, int32_t *vo, int *sub) {
    *vo = 0; if (sub) *sub = 0;
    int why = etr_vkn_merge_alone(b, bx); if (why) return why;
    if (a->pipe != b->pipe || ax->mpipe != bx->mpipe) return ETR_MRG_R_PIPE;
    if (a->pl != b->pl || a->wpl != b->wpl || a->si != b->si || a->hs[0] != b->hs[0] || a->hs[1] != b->hs[1] || ax->mp != bx->mp || ax->cset != bx->cset || ax->cpl != bx->cpl) return ETR_MRG_R_LAYOUT;
    if (ax->wset != bx->wset || a->ndyn != b->ndyn) { if (sub && !ax->shno && !bx->shno) *sub = set_sub(ax, bx); return ETR_MRG_R_SET; }
    if (a->wset != b->wset) return ETR_MRG_R_WSET;
    if (memcmp(&a->dv, &b->dv, sizeof a->dv)) return ETR_MRG_R_DYNSTATE;
    if (a->ib != b->ib || a->itype != b->itype) return ETR_MRG_R_IB;
    int have = 0; int64_t k = 0;
    if (!bx->mp->pull) {   // [5.15д] (a pulled program binds no stream: its record carries their addresses; vertexOffset 0)
    if (ax->used != bx->used || a->nullb != b->nullb || a->nullo != b->nullo) return ETR_MRG_R_VB;
    for (uint32_t s = 0; s < ETR_SORT_NVB; s++) {
        if (!(bx->used >> s & 1)) continue;
        if (s >= a->nvb || s >= b->nvb || a->vb[s] != b->vb[s] || ax->stride[s] != bx->stride[s]) return ETR_MRG_R_VB;
        const int64_t dl = (int64_t)b->vbo[s] - (int64_t)a->vbo[s], st = bx->stride[s];
        if (!st) { if (dl) return ETR_MRG_R_VBOFF; continue; }
        if (dl % st) return ETR_MRG_R_VBOFF;
        if (!have) { k = dl / st; have = 1; } else if (dl / st != k) return ETR_MRG_R_VBOFF;
    }
    }
    if (k < -2147483647ll || k > 2147483647ll) return ETR_MRG_R_VBOFF;
    const etr_vkn_mprog *mp = bx->mp;
    for (uint32_t q = 0; q < b->ndyn; q++) {
        if (mp->dword[q] < 0) { if (a->dyn[q] != b->dyn[q]) { if (sub) *sub = bx->rows[q] ? ETR_MRG_S_DYN_UBO : ETR_MRG_S_DYN_SSBO; return ETR_MRG_R_DYN; } continue; }
        if (mp->bda) continue;   // [5.15в] (read through its address: any buffer, any offset)
        const int64_t dd = (int64_t)b->dyn[q] - (int64_t)a->dyn[q];
        if (dd < 0 || dd % 16 || bx->win[q] != ax->win[q] || dd / 16 > 0xffff || dd / 16 + need_rows(mp, q, bx->rows[q]) > ax->win[q]) {
            if (sub) *sub = bx->win[q] != ax->win[q] || ax->win[q] <= ax->rows[q] ? ETR_MRG_S_NOWIN : dd < 0 ? ETR_MRG_S_BELOW : dd % 16 ? ETR_MRG_S_ALIGN : ETR_MRG_S_ABOVE;
            return ETR_MRG_R_WIN;
        }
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
        if (mp->dword[q] >= 0) {
            if (mp->bda) etr_vkn_merge_bda_words(bx->addr[q], bx->rows[q], rec + mp->dword[q]);   // [5.15в]
            else rec[mp->dword[q]] = (uint32_t)((b->dyn[q] - a->dyn[q]) / 16) | (uint32_t)bx->rows[q] << 16;
        }
    if (mp->vid_word >= 0) rec[mp->vid_word] = (uint32_t)vo;
    if (mp->cond_word >= 0) rec[mp->cond_word] = bx->cw;   // [3.6б-2]
    if (mp->pull && bx->vn && bx->vn <= mp->pull_n && etr_vkn_vtx_words) (void)etr_vkn_vtx_words(bx->vaddr, bx->vn, rec + mp->pull_word);   // [5.15д] (the draw's check made them fit)
    for (uint32_t t = 0; t < mp->ntex && t < ETR_MRG_TEXN; t++) rec[mp->tword[t]] = bx->th[t];
    cmd[0] = b->count; cmd[1] = 1; cmd[2] = (uint32_t)(b->ibo / isz(b->itype)); cmd[3] = (uint32_t)vo; cmd[4] = j;
}
// [5.15д] a pulled draw's stream slots decoded from the record (the shader's arithmetic) against what its streams bind: slot k = its buffer's
// device address + the stream's bound offset; 0 = equal
int etr_vkn_merge_check_pull(const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec) {
    const etr_vkn_mprog *mp = bx->mp;
    if (!mp || !mp->pull || bx->vn > mp->pull_n || !etr_vkn_vtx_slot_addr) return 1;
    for (uint32_t k = 0; k < bx->vn; k++) {
        const uint32_t s = bx->vstr[k];
        if (s >= b->nvb || !b->vb[s] || !bx->vdev[k]) return 1;
        if (etr_vkn_vtx_slot_addr(rec + mp->pull_word, mp->pull_n, k) != bx->vdev[k] + b->vbo[s]) return 1;
    }
    return 0;
}
int etr_vkn_merge_check(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec, const uint32_t cmd[5], uint32_t j) {
    const etr_vkn_mprog *mp = bx->mp;
    if (cmd[0] != b->count) return 1;
    if (cmd[1] != 1) return 2;
    if ((uint64_t)cmd[2] * isz(a->itype) != b->ibo) return 3;
    if (cmd[4] != j) return 4;
    const int32_t vo = (int32_t)cmd[3];
    if (mp->pull) { if (vo || etr_vkn_merge_check_pull(b, bx, rec)) return 5; }   // [5.15д] the slots' addresses = what the streams bind
    else for (uint32_t s = 0; s < ETR_SORT_NVB; s++) if (bx->used >> s & 1) { if (a->vb[s] != b->vb[s] || (int64_t)a->vbo[s] + (int64_t)vo * ax->stride[s] != (int64_t)b->vbo[s]) return 5; }
    if (b->has_pc && memcmp(rec, b->pc, 16)) return 6;
    if (b->has_pc && !b->wpl && memcmp(rec + 4, b->pc + 16, 16)) return 7;
    if (b->wpl && rec[4] != bx->stamp) return 8;
    for (uint32_t q = 0; q < b->ndyn; q++) {
        if (mp->dword[q] < 0) { if (a->dyn[q] != b->dyn[q]) return 10; continue; }
        if (mp->bda) {   // [5.15в] the address and the range
            const uint64_t ad = rec[mp->dword[q]] | (uint64_t)(rec[mp->dword[q] + 1] & 0xffff) << 32;
            if (!bx->addr[q] || ad != bx->addr[q] || rec[mp->dword[q] + 1] >> 16 != bx->rows[q]) return 9;
            continue;
        }
        const uint32_t dw = rec[mp->dword[q]], dr = dw & 0xffff, nr = dw >> 16;
        if ((uint64_t)a->dyn[q] + 16ull * dr != b->dyn[q] || nr != bx->rows[q] || dr + need_rows(mp, q, nr) > ax->win[q]) return 9;
    }
    if (mp->vid_word >= 0 && (int32_t)rec[mp->vid_word] != vo) return 11;
    if (mp->cond_word >= 0 ? rec[mp->cond_word] != bx->cw : bx->cw != 0 && !bx->fold) return 12;   // [3.6б-2] ([5.4 30.11] the counter's entry carries a folded one)
    for (uint32_t t = 0; t < mp->ntex && t < ETR_MRG_TEXN; t++) if (!(mp->tunused >> t & 1) && (rec[mp->tword[t]] != bx->th[t] || bx->tbad)) return 13;
    return 0;
}

// ---------------------------------------------------------------- statistics
enum { S_OFFERED, S_TAKEN, S_RUNS, S_RUN_DRAWS, S_SINGLE, S_LONGEST, S_CHECKS, S_CHECK_BAD, S_BREQ, S_BUILT, S_BFAIL, S_RQFULL, S_NORING, S_EMITFAIL, S_LOST, S_NOSET, S_N };
static const char *const k_sname[S_N] = {"offered", "taken", "runs", "run_draws", "single", "longest", "checks", "check_bad", "breq", "built", "bfail", "rqfull", "noring", "emitfail", "lost", "noset"};
// [mrg3 27.11] every draw's counters live in its context's own lines (one writer: a context records on one thread at a time) and are
// added without a read-modify-write; the totals are summed at the census. A shared _Atomic total moved its cache line between the three
// recording threads at every draw (2 of the 4 adds a draw were on such lines). g_s keeps the worker's counters (builds) only.
typedef struct { _Atomic uint64_t s[S_N], why[ETR_MRG_R_N], sub[ETR_MRG_S_N], skip[ETR_MRG_K_N]; } __attribute__((aligned(64))) cstat;
static _Atomic uint64_t g_s[S_N]; static cstat g_c[CTX_N];
static inline void cinc(_Atomic uint64_t *p, uint64_t v) { atomic_store_explicit(p, atomic_load_explicit(p, RLX) + v, RLX); }
static uint64_t tot(int k) {   // a counter over the contexts (+ the worker's); S_LONGEST: the longest
    uint64_t v = atomic_load_explicit(&g_s[k], RLX);
    for (int c = 0; c < CTX_N; c++) { const uint64_t x = atomic_load_explicit(&g_c[c].s[k], RLX); if (k == S_LONGEST) { if (x > v) v = x; } else v += x; }
    return v;
}
static const char *const k_sub[ETR_MRG_S_N] = {"-", "window: the block has no window (no room after it)", "window: below the first draw's block", "window: past the window",
                                              "window: not a 16-byte step", "set: textures", "set: uniform blocks", "set: storage blocks", "set: other bindings",
                                              "dynamic offset: a uniform block", "dynamic offset: a storage block"};
static const char *const k_skip[ETR_MRG_K_N] = {"under a condition", "other visibility work", "program not merged", "indirect", "geometry stage back", "taken by the sort", "lone program [mrg3]"};
void etr_vkn_merge_note_skip(int ctx, int why) { if (ctx >= 0 && ctx < CTX_N && why >= 0 && why < ETR_MRG_K_N) cinc(&g_c[ctx].skip[why], 1); }
#define SADD(k, v) atomic_fetch_add_explicit(&g_s[k], (uint64_t)(v), RLX)
#define CADD(c, k, v) cinc(&g_c[c].s[k], (uint64_t)(v))
uint64_t etr_vkn_merge_stat(const char *n) {
    for (int k = 0; k < S_N; k++) if (!strcmp(n, k_sname[k])) return tot(k);
    if (!strncmp(n, "sub:", 4)) { const int w = atoi(n + 4); uint64_t s = 0; if (w >= 0 && w < ETR_MRG_S_N) for (int c = 0; c < CTX_N; c++) s += atomic_load(&g_c[c].sub[w]); return s; }
    if (!strncmp(n, "skip:", 5)) { const int w = atoi(n + 5); uint64_t s = 0; if (w >= 0 && w < ETR_MRG_K_N) for (int c = 0; c < CTX_N; c++) s += atomic_load(&g_c[c].skip[w]); return s; }
    if (!strncmp(n, "why:", 4)) { const int w = atoi(n + 4); uint64_t s = 0; if (w >= 0 && w < ETR_MRG_R_N) for (int c = 0; c < CTX_N; c++) s += atomic_load(&g_c[c].why[w]); return s; }
    return 0;
}

// ---------------------------------------------------------------- the runs
// [5.15з 2.12] a run's draw by reference: p / x point into the held list that hands the series over (hle_etr_vkn_pre2.c: alive until the
// series is recorded) or into the run's own store (st: etr_vkn_merge_take's copies - the draw path's packet is gone after the take)
typedef struct { const etr_vkn_pkt *p; const etr_vkn_mx *x; int32_t vo; const etr_vkn_hzd *hz; } mdraw;   // [5.4г] hz: a phase-2 draw (its box; NULL = none)
typedef struct { etr_vkn_pkt p; etr_vkn_mx x; } mcopy;
typedef struct { VkCommandBuffer cb; mdraw *d; mcopy *st; uint32_t n, cap; } __attribute__((aligned(64))) mrun;   // [mrg3] (a line of its own: r->n moves every draw)
static mrun g_r[CTX_N];
int etr_vkn_merge_held(int ctx) { return ctx >= 0 && ctx < CTX_N ? (int)g_r[ctx].n : 0; }
static void one_by_one(int ctx, mrun *r, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        // [2.2 27.11] a draw under a "в" condition the counter carries: from one of its records ({count, 1, 0, 0, 0}: the index buffer at the
        // draw's offset), else as before (drawn: never hidden by mistake)
        const mdraw *m = &r->d[k]; VkBuffer rb; VkDeviceSize ro; uint32_t *w, fi;
        if (m->x->cw && m->x->fold && etr_vkn_draw_emit_rec && etr_vkn_vis_fold_take && !etr_vkn_vis_fold_take(ctx, 1, &rb, &ro, &w, &fi)) {
            w[0] = m->p->count; w[1] = 1; w[2] = 0; w[3] = 0; w[4] = 0;   // (the draw path writes the command again with its vertexOffset)
            etr_vkn_vis_fold_cond(ctx, fi, m->x->cw, 0);
            if (m->x->tag && etr_vkn_vis_fold_tag) etr_vkn_vis_fold_tag(ctx, fi, m->x->tag);   // [5.4 30.11]
            etr_vkn_draw_emit_rec(ctx, r->cb, m->p, k == 0, rb, ro, w); fold_note(MRG_F_BACK, 1);
        } else if (!m->p->set) CADD(ctx, S_NOSET, 1);   // [5.4в 1.12] a held pre-pass draw without its full program set (its run could not be drawn)
        else if (etr_vkn_draw_emit) etr_vkn_draw_emit(ctx, r->cb, m->p, k == 0, 0);
    }
    if (etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ctx);
}
void etr_vkn_draw_mfate(int ctx, const etr_vkn_mprog *mp, uint32_t n) __attribute__((weak));
// verify: the records made and checked, the draws one by one (MERGE=2 / PRE2=2); fate: the lone-program note (the merge's own runs)
static int flush_run(int ctx, mrun *r, int verify, int fate) {   // 1 = verify found a record that differs
    const uint32_t n = r->n; if (!n) return 0;
    r->n = 0;
    if (fate && etr_vkn_draw_mfate) etr_vkn_draw_mfate(ctx, r->d[0].x->mp, n);   // [mrg3 27.11] lone programs
    // [5.4в 1.12] a draw without its full program set (PRE2_MIN: the set is not made for held draws, 5.15б) goes as a run of one (the window set)
    // [5.4г 1.12] a phase-2 single goes as a run too (its command is the box test's: the boundary's region)
    const int hz = r->d[0].hz != NULL && !verify;
    if (n == 1 && (r->d[0].p->set || verify) && !hz) { one_by_one(ctx, r, 1); CADD(ctx, S_SINGLE, 1); return 0; }
    const etr_vkn_mprog *mp = r->d[0].x->mp; const uint32_t rw = 4u * mp->nvec;
    if (n == 1) CADD(ctx, S_SINGLE, 1); else { CADD(ctx, S_RUNS, 1); CADD(ctx, S_RUN_DRAWS, n); }
    if (n > atomic_load_explicit(&g_c[ctx].s[S_LONGEST], RLX)) atomic_store_explicit(&g_c[ctx].s[S_LONGEST], n, RLX);
    if (verify) {   // verify: the records and commands made and decoded back, the draws recorded one by one
        uint32_t rec[4 * ETR_MRG_VECS], cmd[5]; int bad = 0;
        for (uint32_t j = 0; j < n; j++) {
            etr_vkn_merge_record(r->d[0].p, r->d[j].p, r->d[j].x, r->d[j].vo, j, rec, cmd);
            if (etr_vkn_merge_check(r->d[0].p, r->d[0].x, r->d[j].p, r->d[j].x, rec, cmd, j)) bad = 1;
        }
        CADD(ctx, S_CHECKS, 1); if (bad) { CADD(ctx, S_CHECK_BAD, 1); }
        one_by_one(ctx, r, n);
        return bad;
    }
    VkBuffer cbuf = VK_NULL_HANDLE, rbuf = VK_NULL_HANDLE; VkDeviceSize coff = 0, roff = 0; void *cc = NULL, *rc = NULL;
    // [2.2 27.11] a run with "в" conditions: its commands in records of the visibility counter (instanceCount from pred at the recording's
    // begin; mode 1: the records' condition word 0 - the merged VS no longer reads pred; 2 verify: it stays), else in the ring as before
    uint32_t ncw = 0, fi = 0; for (uint32_t j = 0; j < n; j++) ncw += r->d[j].x->cw != 0;
    const int fm = ncw && etr_vkn_vis_fold_mode && etr_vkn_vis_fold_take ? etr_vkn_vis_fold_mode(ctx) : 0;
    uint32_t *fw = NULL; int folded = 0;
    if (fm && etr_vkn_draw_emit_run && !etr_vkn_vis_fold_take(ctx, n, &cbuf, &coff, &fw, &fi)) { folded = 1; cc = fw; }
    uint32_t hfirst = 0; int hzon = 0;   // [5.4г 1.12] (no room in the region: the ring - drawn whole)
    if (hz && !folded && etr_vkn_hiz_cmd_take && !etr_vkn_hiz_cmd_take(ctx, n, &cbuf, &coff, &fw, &hfirst)) { hzon = folded = 1; cc = fw; }
    if (ncw) fold_note(folded ? MRG_F_RUN : MRG_F_RUNNO, 1);
    if (!etr_vkn_draw_ring || !etr_vkn_draw_emit_run || (!folded && etr_vkn_draw_ring(ctx, 20ull * n, &cbuf, &coff, &cc)) || etr_vkn_draw_ring(ctx, 4ull * rw * n, &rbuf, &roff, &rc)) {
        CADD(ctx, S_NORING, 1); one_by_one(ctx, r, n); return 0;   // (records taken stay {0}: no entry names them, nothing reads them)
    }
    uint32_t *cmd = cc, *rec = rc;
    // [1.4 27.11] the streams once per buffer: every command (and the VertexIndex record word) carries V0 + k - never below the binding
    // (3.6б bound the first draw's offsets: a later mesh lower in the buffer had a negative k, a fetch before the binding's start)
    int32_t kmin = 0, kmax = 0, v0 = 0; int fold = 0;
    if (etr_vkn_draw_run_v0 && etr_vkn_draw_emit_run2 && !mp->pull) {   // ([5.15д] a pulled program: no stream, vertexOffset 0)
        for (uint32_t j = 0; j < n; j++) { if (r->d[j].vo < kmin) kmin = r->d[j].vo; if (r->d[j].vo > kmax) kmax = r->d[j].vo; }
        fold = !etr_vkn_draw_run_v0(ctx, r->d[0].p, kmin, kmax, &v0);
    }
    for (uint32_t j = 0; j < n; j++) {
        uint32_t *rj = rec + (size_t)j * rw;
        etr_vkn_merge_record(r->d[0].p, r->d[j].p, r->d[j].x, (int32_t)((int64_t)r->d[j].vo + v0), j, rj, cmd + 5 * (size_t)j);
        if (folded && r->d[j].x->cw) {   // [2.2 27.11]
            etr_vkn_vis_fold_cond(ctx, fi + j, r->d[j].x->cw, 0); fold_note(MRG_F_RUNREC, 1);
            if (r->d[j].x->tag && etr_vkn_vis_fold_tag) etr_vkn_vis_fold_tag(ctx, fi + j, r->d[j].x->tag);   // [5.4 30.11]
            if (fm == 1 && mp->cond_word >= 0) rj[mp->cond_word] = 0;
        }
        if (hzon && etr_vkn_hiz_cmd_box) etr_vkn_hiz_cmd_box(ctx, hfirst + j, r->d[j].p, r->d[j].hz);   // [5.4г]
    }
    const int er = etr_vkn_draw_emit_run2 ? etr_vkn_draw_emit_run2(ctx, r->cb, r->d[0].p, r->d[0].x, n, cbuf, coff, rbuf, roff, kmin, kmax, fold ? v0 : -1)
                                          : etr_vkn_draw_emit_run(ctx, r->cb, r->d[0].p, r->d[0].x, n, cbuf, coff, rbuf, roff);
    if (er) { CADD(ctx, S_EMITFAIL, 1); one_by_one(ctx, r, n); return 0; }
    if (etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ctx);
    return 0;
}
void etr_vkn_merge_flush(int ctx) { if (ctx >= 0 && ctx < CTX_N && g_r[ctx].n) flush_run(ctx, &g_r[ctx], g_req == 2, 1); }
// [5.4 30.11] hle_etr_vkn_pre2.c: n held draws in the order they are to be recorded (grouped: runs are formed from neighbours by the rules of
// etr_vkn_merge_take, whatever MERGE is); verify: every run's records checked (etr_vkn_merge_check), the draws one by one in this order.
_Static_assert(ETR_MRG_R_N <= 24, "etr_vkn_series_st.why holds every run reason");
static mrun g_sr[CTX_N];   // (a context records on one thread at a time: its own scratch)
void etr_vkn_merge_series(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, int verify, etr_vkn_series_st *st) {
    etr_vkn_merge_series2(ctx, cb, p, x, n, verify, st, NULL);
}
void etr_vkn_merge_series2(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *const *p, const etr_vkn_mx *const *x, uint32_t n, int verify, etr_vkn_series_st *st,
                           const etr_vkn_hzd *const *hz) {
    if (ctx < 0 || ctx >= CTX_N || !cb || !n) return;
    mrun *r = &g_sr[ctx];   // [5.15з 2.12] the draws by reference (p / x live in the caller's held list until this returns): no copies
    // [5.5f.7 2.12] (review 10) no memory for the scratch: runs of up to 8 in one on the stack (the held draws are recorded all the same)
    mdraw tmp[8]; int on_stack = 0;
    if (!r->cap) { mdraw *d = malloc(sizeof *d * 256); if (d) { r->d = d; r->cap = 256; } else { r->d = tmp; r->cap = 8; on_stack = 1; } }
    r->n = 0; r->cb = cb;
    const uint32_t mx = r->cap < (uint32_t)g_max ? r->cap : (uint32_t)g_max;
    for (uint32_t k = 0; k < n; k++) {
        int32_t vo = 0; int why = 0;
        if (r->n) {
            why = r->n >= mx ? ETR_MRG_R_FULL : etr_vkn_merge_pair(r->d[0].p, r->d[0].x, p[k], x[k], &vo);
            if (why) {
                if (st) { if (r->n >= 2) { st->runs++; st->run_draws += r->n; } else st->single++; if (why > 0 && why < ETR_MRG_R_N) st->why[why]++; }
                if (st && verify && r->n >= 2) st->checks++;
                if (flush_run(ctx, r, verify, 0) && st) st->bad++;
                r->cb = cb;
            }
        }
        if (!r->n && etr_vkn_merge_alone(p[k], x[k])) {   // (cannot be in any run: drawn alone, as the draw path would)
            if (st) { st->single++; st->alone++; }
            r->d[0].p = p[k]; r->d[0].x = x[k]; r->d[0].vo = 0; r->d[0].hz = NULL; r->n = 1; flush_run(ctx, r, verify, 0); r->cb = cb;
            continue;
        }
        mdraw *m = &r->d[r->n++]; m->p = p[k]; m->x = x[k]; m->vo = r->n == 1 ? 0 : vo; m->hz = hz ? hz[k] : NULL;
    }
    if (r->n) { if (st) { if (r->n >= 2) { st->runs++; st->run_draws += r->n; if (verify) st->checks++; } else st->single++; } if (flush_run(ctx, r, verify, 0) && st) st->bad++; }
    if (on_stack) { r->d = NULL; r->cap = 0; }
}
static void take_one(mrun *r, uint32_t k, const etr_vkn_pkt *p, const etr_vkn_mx *x, int32_t vo) {   // [5.15з] the run's own copy (the used parts)
    mcopy *c = &r->st[k]; etr_vkn_pkt_copy(&c->p, p); etr_vkn_mx_copy(&c->x, x, p->ndyn);
    r->d[k].p = &c->p; r->d[k].x = &c->x; r->d[k].vo = vo; r->d[k].hz = NULL;
}
int etr_vkn_merge_take(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, const etr_vkn_mx *x) {
    if (!etr_vkn_merge_mode() || ctx < 0 || ctx >= CTX_N || !cb || !p || !x) return 0;
    mrun *r = &g_r[ctx];
    CADD(ctx, S_OFFERED, 1);
    if (r->n && r->cb != cb) { CADD(ctx, S_LOST, r->n); r->n = 0; }   // (a run of a recording that never ended: its pass ended through the hook)
    const int why = etr_vkn_merge_alone(p, x);
    if (why) { cinc(&g_c[ctx].why[why], 1); return 0; }
    if (r->n) {
        int32_t vo = 0; int sub = 0; int w2 = etr_vkn_merge_pair2(r->d[0].p, r->d[0].x, p, x, &vo, &sub);
        if (!w2 && r->n >= (uint32_t)g_max) w2 = ETR_MRG_R_FULL;
        if (!w2) { take_one(r, r->n, p, x, vo); r->n++; CADD(ctx, S_TAKEN, 1); return 1; }
        cinc(&g_c[ctx].why[w2], 1);
        if (sub > 0 && sub < ETR_MRG_S_N) cinc(&g_c[ctx].sub[sub], 1);
        flush_run(ctx, r, g_req == 2, 1);
    }
    if (!r->cap) {
        const uint32_t cap = (uint32_t)g_max;
        mdraw *d = malloc(sizeof *d * cap); mcopy *st = d ? malloc(sizeof *st * cap) : NULL; if (!st) { free(d); return 0; }
        r->d = d; r->st = st; r->cap = cap;
    }
    r->cb = cb; take_one(r, 0, p, x, 0); r->n = 1;
    CADD(ctx, S_TAKEN, 1);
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
void etr_vkn_warm_mark_bg(void) __attribute__((weak));   // [Р6 2.12] hle_etr_vkn_warm.c: this thread's builds are no frame's
static void *worker(void *u) {
    (void)u;
    if (etr_vkn_warm_mark_bg) etr_vkn_warm_mark_bg();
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
    g_req = env_int("DM_VK_NATIVE_MERGE", 0); if (g_req < 0 || g_req > 2) g_req = 0;   // [3.6б-2] default 0 until the phone proves the runs (wave 4 brief)
    g_tex = env_int("DM_VK_NATIVE_MERGE_TEX", 1) != 0; g_cond = env_int("DM_VK_NATIVE_MERGE_COND", 1) != 0;
    g_max = env_int("DM_VK_NATIVE_MERGE_MAX", 256); if (g_max < 2) g_max = 2; if (g_max > 4096) g_max = 4096;
    g_inst = 1;
    static const char *const k_m[3] = {"off (one draw a command, as before 3.6б)", "runs merged into indirect multi-draws", "verify (runs formed and checked, drawn one by one)"};
    LOG("[vkn] merge (3.6б): DM_VK_NATIVE_MERGE=%d = %s; longest run %d (DM_VK_NATIVE_MERGE_MAX); [3.6б-2] bindless textures %d (DM_VK_NATIVE_MERGE_TEX), "
        "the \"в\" condition in the record %d (DM_VK_NATIVE_MERGE_COND); census every 10 s", g_req, k_m[g_req], g_max, g_tex, g_cond);
}
void etr_vkn_merge_census(void) {
    if (!g_inst || !g_req) return;
    static uint64_t last[S_N], clast[CTX_N][S_N], wlast[CTX_N][ETR_MRG_R_N], slast[CTX_N][ETR_MRG_S_N], klast[CTX_N][ETR_MRG_K_N], pf;
    uint64_t d[S_N], sum = 0;
    for (int k = 0; k < S_N; k++) { const uint64_t v = tot(k); d[k] = v - last[k]; if (k != S_LONGEST) sum += d[k]; last[k] = v; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    const double fr = df ? (double)df : 1.0;
    if (!sum) return;
    char pw[400]; int pa = 0; pw[0] = '-'; pw[1] = 0;
    for (int k = 0; k < ETR_MRG_P_N && pa < (int)sizeof pw - 80; k++) { const uint64_t v = atomic_load(&g_pw[k]); if (v) pa += snprintf(pw + pa, sizeof pw - (size_t)pa, "%s%s %llu", pa ? ", " : "", k ? k_pwhy[k] : "merged", (unsigned long long)v); }
    LOG("%s[vkn] merge/10s [3.6б] (MERGE=%d, device %s): draws held %.1f a frame; runs of 2+ %.1f a frame (%.1f draws, longest since start %llu), alone %.1f; pipelines asked %llu, built %llu, "
        "failed %llu, table full %llu; ring failures %llu, record failures %llu, lost with an unended recording %llu; [=2] runs checked %llu, MISMATCHES %llu; programs since start: %s; "
        "[3.6б-2] merged programs with bindless textures %llu (%llu textures), with the condition %llu, merged without the textures %llu / without both %llu",
        d[S_CHECK_BAD] || d[S_BFAIL] ? RED : "", g_req, atomic_load(&g_dev) > 0 ? "ok" : "lacks multi-draw", (double)d[S_TAKEN] / fr, (double)d[S_RUNS] / fr, (double)d[S_RUN_DRAWS] / fr,
        (unsigned long long)tot(S_LONGEST), (double)d[S_SINGLE] / fr, (unsigned long long)d[S_BREQ], (unsigned long long)d[S_BUILT], (unsigned long long)d[S_BFAIL],
        (unsigned long long)d[S_RQFULL], (unsigned long long)d[S_NORING], (unsigned long long)d[S_EMITFAIL], (unsigned long long)d[S_LOST], (unsigned long long)d[S_CHECKS], (unsigned long long)d[S_CHECK_BAD], pw,
        (unsigned long long)atomic_load(&g_pf_tex), (unsigned long long)atomic_load(&g_pf_texn), (unsigned long long)atomic_load(&g_pf_cond), (unsigned long long)atomic_load(&g_pf_fell1),
        (unsigned long long)atomic_load(&g_pf_fell2));
    for (int c = 0; c < CTX_N; c++) {
        uint64_t x[S_N], w[ETR_MRG_R_N], nw = 0;
        for (int k = 0; k < S_N; k++) { const uint64_t v = atomic_load(&g_c[c].s[k]); x[k] = v - clast[c][k]; clast[c][k] = v; }
        for (int k = 0; k < ETR_MRG_R_N; k++) { const uint64_t v = atomic_load(&g_c[c].why[k]); w[k] = v - wlast[c][k]; wlast[c][k] = v; nw += w[k]; }
        uint64_t sb[ETR_MRG_S_N], kb[ETR_MRG_K_N], nk = 0, ns = 0;
        for (int k = 0; k < ETR_MRG_S_N; k++) { const uint64_t v = atomic_load(&g_c[c].sub[k]); sb[k] = v - slast[c][k]; slast[c][k] = v; ns += sb[k]; }
        for (int k = 0; k < ETR_MRG_K_N; k++) { const uint64_t v = atomic_load(&g_c[c].skip[k]); kb[k] = v - klast[c][k]; klast[c][k] = v; nk += kb[k]; }
        if (x[S_OFFERED] < 50 && nk < 50) continue;
        const double D = x[S_OFFERED] ? (double)x[S_OFFERED] : 1.0, cmds = (double)(x[S_OFFERED] - x[S_RUN_DRAWS] + x[S_RUNS]);
        char why[900]; int at = 0; why[0] = 0;
        for (int k = 1; k < ETR_MRG_R_N && at < (int)sizeof why - 80; k++) { if (w[k]) at += snprintf(why + at, sizeof why - (size_t)at, "%s%s %.1f %%", at ? ", " : "", k_rwhy[k], 100.0 * (double)w[k] / D); }
        char sw[700]; int sa = 0; sw[0] = 0;   // [3.6б-2] the finer reasons (of the offered draws), the draws never offered (a frame)
        for (int k = 1; k < ETR_MRG_S_N && sa < (int)sizeof sw - 90; k++) {   // [mrg3 27.11] the "set" kinds: of 1 draw in 8 (x 8 here)
            const double sk = k >= ETR_MRG_S_SET_TEX && k <= ETR_MRG_S_SET_OTHER ? 8.0 : 1.0;
            if (sb[k]) sa += snprintf(sw + sa, sizeof sw - (size_t)sa, "%s%s %.1f %%", sa ? ", " : "", k_sub[k], 100.0 * sk * (double)sb[k] / D);
        }
        char kw[500]; int ka = 0; kw[0] = 0;
        for (int k = 0; k < ETR_MRG_K_N && ka < (int)sizeof kw - 60; k++) { if (kb[k]) ka += snprintf(kw + ka, sizeof kw - (size_t)ka, "%s%s %.1f", ka ? ", " : "", k_skip[k], (double)kb[k] / fr); }
        LOG("[vkn] merge/10s [3.6б] %s: draws offered %.1f a frame, in runs of 2+ %.1f (%.1f runs, %.2f draws a run, longest %llu) -> draw commands %.1f instead of %.1f (-%.1f %%); "
            "why a draw ended a run / was not held: %s; finer [3.6б-2]: %s; not offered (a frame): %s",
            c < ETR_CTX_GAME ? k_ctx[c] : etr_ctx_name ? etr_ctx_name(c) : "chunk", (double)x[S_OFFERED] / fr, (double)x[S_RUN_DRAWS] / fr, (double)x[S_RUNS] / fr, x[S_RUNS] ? (double)x[S_RUN_DRAWS] / (double)x[S_RUNS] : 0.0, (unsigned long long)atomic_load(&g_c[c].s[S_LONGEST]),
            cmds / fr, (double)x[S_OFFERED] / fr, x[S_OFFERED] ? 100.0 * (D - cmds) / D : 0.0, nw ? why : "-", ns ? sw : "-", nk ? kw : "-");
    }
}
void etr_vkn_merge_test_series_free(void) { for (int c = 0; c < CTX_N; c++) { free(g_sr[c].d); g_sr[c].d = NULL; g_sr[c].cap = 0; g_sr[c].n = 0; } }   // [5.5f.7] (host tests)
void etr_vkn_merge_test_reset(int mode, int max_run) {
    for (int c = 0; c < CTX_N; c++) {
        g_r[c].n = 0; for (int k = 0; k < S_N; k++) atomic_store(&g_c[c].s[k], 0); for (int k = 0; k < ETR_MRG_R_N; k++) atomic_store(&g_c[c].why[k], 0);
        for (int k = 0; k < ETR_MRG_S_N; k++) { atomic_store(&g_c[c].sub[k], 0); }
        for (int k = 0; k < ETR_MRG_K_N; k++) { atomic_store(&g_c[c].skip[k], 0); }
    }
    for (int k = 0; k < S_N; k++) atomic_store(&g_s[k], 0);
    g_req = mode; g_max = max_run > 1 ? max_run : 256; g_inst = 1; g_sync = 1; g_tex = 1; g_cond = 1; atomic_store(&g_dev, mode ? 1 : 0); atomic_store(&g_max_locs, 32);
    for (int c = 0; c < CTX_N; c++) if (g_r[c].cap < (uint32_t)g_max) { free(g_r[c].d); free(g_r[c].st); g_r[c].d = NULL; g_r[c].st = NULL; g_r[c].cap = 0; }
    memset(g_rq, 0, sizeof g_rq); g_nrq = 0;
}
#endif
