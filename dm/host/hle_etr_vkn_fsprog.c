// [ETERNAL route B 5.20 V0 1.12] DM_VK_NATIVE_FSPROG: the census of the visibility-buffer study (hle_etr_vkn_fsprog.h has what and why).
// This file: the SPIR-V facts, the switch, the pipeline -> program map, the armed recordings with their query spans, the results by program
// and the census lines (with the gate of V0).
// [5.20 V0b 2.12] + the P3 chunk recorders and the split's tail armed with their parent, the draws seen (arrived / in spans), spans by draw
// size class, the deforming-vertex bit of the scan and the rule with motion vectors, the gate line V0b.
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
#include "hle_etr_vkn_ctx.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

int etr_vkn_ceil_pass(int ctx) __attribute__((weak));                       // hle_etr_vkn_ceil.c: 0 pre-pass, 1 OPAQUE (and their chunks), -1 other
int vkn_mprof_rec_detailed(uint32_t ctx) __attribute__((weak));             // vkn_mprof.c: the recording is the profiler's detailed one
int etr_vkn_vis_q_busy(int ctx) __attribute__((weak));                      // hle_etr_vkn_vis.c: a query of the visibility layer is active
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
void etr_vkn_draw_runs_close(int ctx, int why) __attribute__((weak));       // [5.20 V0b] hle_etr_vkn_draw.c: the open series of the record draws (5.16)
_Static_assert((int)ETR_CTX_REC <= (int)ETR_FSPROG_CTX, "a census slot for every recorder (the chunk recorders too)");

// ---------------------------------------------------------------- SPIR-V facts
enum { OP_ENTRY = 15, OP_FUNCTION = 54, OP_FUNCTION_END = 56, OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLED_IMAGE = 27, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62,
       OP_AC = 65, OP_IBAC = 66, OP_DECORATE = 71, OP_COPY_OBJECT = 83, OP_SAMPLED_IMAGE = 86, OP_IMAGE = 100, OP_KILL = 252, OP_TERMINATE = 4416,
       OP_DEMOTE = 5380, DIM_3D = 2, DEC_BUILTIN = 11, DEC_LOCATION = 30, SC_INPUT = 1, SC_UNIFORM = 2, SC_PUSH = 9, SC_SSBO = 12, BI_VERTEX_INDEX = 42 };
static int img_op(uint32_t op) { return (op >= 87 && op <= 98) || (op >= 305 && op <= 315 && op != 312 && op != 313); }   // sample / fetch / gather / read (+ sparse)
// [5.20 V0b] ops inside a function whose words carry no (type, result) pair in front: no taint flows through them as a result
static int no_result(uint32_t op) {
    return op == OP_STORE || op == 63 /* CopyMemory */ || (op >= 246 && op <= 255) /* merges, label, branches, kill, returns, unreachable */ || op == OP_FUNCTION_END ||
           op == 8 /* Line */ || op == 317 /* NoLine */ || op == 224 /* ControlBarrier */ || op == 225 /* MemoryBarrier */ || op == OP_TERMINATE || op == OP_DEMOTE ||
           op == 248 /* Label */ || op == 252;
}
// [5.20 V0b] bit 34: a buffer read indexed by a value that comes from a vertex attribute (by_vindex 0) / bit 35: from gl_VertexIndex
// (by_vindex 1: a geometry cache or GPU-skinned positions read per vertex) - forward taint to a fixed point, at most 8 passes, inside functions
static int deforming(const uint32_t *w, size_t n, uint32_t bound, int by_vindex) {
    uint32_t *root = calloc(bound, sizeof *root);   // pointer id -> its variable + 1
    uint8_t *fl = calloc(bound, 1);                 // 1 source variable, 2 buffer variable, 4 Location, 8 BuiltIn, 16 tainted value / pointer, 32 tainted variable (a store),
                                                    // 64 BuiltIn VertexIndex
    uint8_t *sc = calloc(bound, 1);                 // a variable's storage class + 1 (0 = not a variable)
    int hit = 0, vertex = 0;
    if (!root || !fl || !sc) { free(root); free(fl); free(sc); return 0; }
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        const uint32_t *a = w + i + 1;
        if (op == OP_ENTRY && wc >= 2 && a[0] == 0) vertex = 1;
        else if (op == OP_DECORATE && wc >= 3 && a[0] < bound) { if (a[1] == DEC_LOCATION) fl[a[0]] |= 4; else if (a[1] == DEC_BUILTIN) fl[a[0]] |= (uint8_t)(wc >= 4 && a[2] == BI_VERTEX_INDEX ? 8 | 64 : 8); }
        else if (op == OP_VARIABLE && wc >= 4 && a[1] < bound) { sc[a[1]] = (uint8_t)(a[2] + 1 > 255 ? 255 : a[2] + 1); root[a[1]] = a[1] + 1; }
        else if ((op == OP_AC || op == OP_IBAC) && wc >= 4 && a[1] < bound && a[2] < bound) root[a[1]] = root[a[2]];
        i += wc;
    }
    if (vertex) {
        for (uint32_t v = 0; v < bound; v++) {
            if (!sc[v]) continue;
            const uint32_t s = sc[v] - 1u;
            if (s == SC_INPUT && (by_vindex ? (fl[v] & 64) != 0 : (fl[v] & 4) && !(fl[v] & 8))) fl[v] |= 1;
            else if (s == SC_UNIFORM || s == SC_PUSH || s == SC_SSBO) fl[v] |= 2;
        }
        for (int pass = 0; pass < 8 && !hit; pass++) {
            int changed = 0, infn = 0;
            for (size_t i = 5; i < n && !hit;) {
                const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
                if (!wc || i + wc > n) break;
                const uint32_t *a = w + i + 1;
                if (op == OP_FUNCTION) infn = 1;
                else if (op == OP_FUNCTION_END) infn = 0;
                else if (infn && op == OP_STORE && wc >= 3) {
                    if (a[0] < bound && a[1] < bound && (fl[a[1]] & 16) && root[a[0]] && !(fl[root[a[0]] - 1] & 32)) { fl[root[a[0]] - 1] |= 32; changed = 1; }
                } else if (infn && op == OP_LOAD && wc >= 4) {
                    if (a[1] < bound && a[2] < bound && !(fl[a[1]] & 16)) {
                        const uint32_t r = root[a[2]];
                        if ((r && (fl[r - 1] & (1 | 32))) || (fl[a[2]] & 16)) { fl[a[1]] |= 16; changed = 1; }
                    }
                } else if (infn && (op == OP_AC || op == OP_IBAC) && wc >= 4) {
                    int t = 0; for (uint32_t k = 4; k < wc; k++) if (a[k - 1] < bound && (fl[a[k - 1]] & 16)) t = 1;
                    if (t) {
                        const uint32_t r = a[2] < bound ? root[a[2]] : 0;
                        if (r && (fl[r - 1] & 2)) hit = 1;
                        if (a[1] < bound && !(fl[a[1]] & 16)) { fl[a[1]] |= 16; changed = 1; }
                    }
                } else if (infn && !no_result(op) && wc >= 3 && a[1] < bound && !(fl[a[1]] & 16)) {
                    for (uint32_t k = 3; k < wc; k++) if (a[k - 1] < bound && (fl[a[k - 1]] & 16)) { fl[a[1]] |= 16; changed = 1; break; }
                }
                i += wc;
            }
            if (!changed) break;
        }
    }
    free(root); free(fl); free(sc);
    return hit;
}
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
    const uint64_t outs = etr_vkn_fsout_mask(w, n) & 0xff, def = (uint64_t)deforming(w, n, bound, 0), vix = (uint64_t)deforming(w, n, bound, 1);
    return (uint64_t)(instr > 65535 ? 65535 : instr) | (uint64_t)(img > 255 ? 255 : img) << 16 | (uint64_t)(i3 > 255 ? 255 : i3) << 24 | (uint64_t)kill << 32 | 1ull << 33 |
           def << 34 | vix << 35 | outs << 40;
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
int etr_vkn_fsprog_fit_mv(uint64_t vs, uint64_t fs, int has_fs, const char **why) {
    const char *y = NULL;
    const int mv = etr_vkn_fsprog_scanned(fs) && (etr_vkn_fsprog_outs(fs) & 2);
    if (!has_fs) y = "no fragment stage";
    else if (!etr_vkn_fsprog_scanned(fs) || !etr_vkn_fsprog_scanned(vs)) y = "not scanned";
    else if (mv && etr_vkn_fsprog_deform(vs)) y = "deforming vertex";
    else if (mv && etr_vkn_fsprog_vindex(vs)) y = "vertex by its index";   // (a geometry cache / skinned positions: the previous position is not one matrix away)
    else if (etr_vkn_fsprog_img(vs)) y = "vertex textures";
    else if (etr_vkn_fsprog_instr(vs) > (mv ? ETR_FSPROG_VS_MAX_MV : ETR_FSPROG_VS_MAX)) y = "long vertex";
    if (why) *why = y ? y : "fit";
    return !y;
}

// ---------------------------------------------------------------- switch, state
_Atomic int etr_vkn_fsprog_live;
_Atomic uint8_t etr_vkn_fsprog_arm[ETR_FSPROG_CTX];
#define ARMED(i) atomic_load_explicit(&etr_vkn_fsprog_arm[i], RLX)
#define ARM(i, v) atomic_store_explicit(&etr_vkn_fsprog_arm[i], (uint8_t)(v), RLX)
static uint32_t g_period; static int g_inst, g_explicit; static _Atomic int g_nohook;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_st[ETR_FSPROG_S_N];
#define ST(k, v) atomic_fetch_add_explicit(&g_st[k], (v), RLX)

enum { NSTAT = 5, RING = 4, PIPES = 8192, ROWS = 1024, NC = ETR_FSPROG_CLS_N };
// the pipeline statistics asked (result order = bit order): IA primitives, VS invocations, clipping invocations, clipping primitives, FS invocations
static const VkQueryPipelineStatisticFlags k_stats = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
    VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;

typedef struct span { VkPipeline pipe; uint32_t draws; uint8_t cls; } span;
typedef struct slotq { VkQueryPool occ, st; uint32_t n, reset, need, over; int pending; uint64_t arrived; span *s; } slotq;   // reset: queries reset for this recording;
                                                                                                          // need: the most asked by a recording of the slot; over: asked past reset;
                                                                                                          // [5.20 V0b] arrived: the recording's draws (draw_body)
// [5.20 V0b] cls: the size class of the open span; ncls: of the coming draw (etr_vkn_fsprog_draw); arrived: draws of the armed recording so far
typedef struct fctx { VkCommandBuffer cb; uint32_t slot; int open; uint32_t cur; VkPipeline pipe; int cls, ncls; uint64_t arrived; slotq q[RING]; } fctx;
static fctx g_c[ETR_FSPROG_CTX];
static int g_stats = -1, g_precise;   // the device has pipelineStatisticsQuery / occlusionQueryPrecise (decided at the first armed recording, under g_mu)
static uint64_t g_sampled[2];         // sampled frames read in the window, by pass (the parents' recordings)
static uint64_t g_arr[2], g_insp[2];  // [5.20 V0b] the draws of the recordings read in the window: arrived / in spans (read), by pass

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
    if (pi) {
        r->r.vs_scan = pi->vs_scan; r->r.fs_scan = pi->fs_scan; r->r.has_fs = pi->has_fs;
        r->r.fit = etr_vkn_fsprog_fit(pi->vs_scan, pi->fs_scan, pi->has_fs, NULL); r->r.fit_mv = etr_vkn_fsprog_fit_mv(pi->vs_scan, pi->fs_scan, pi->has_fs, NULL);
    }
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
        LOG("[vkn] fsprog [5.20 V0b]: DM_VK_NATIVE_FSPROG=%u%s: one frame in %u, the pre-pass and OPAQUE are measured by program (occlusion + pipeline statistics queries "
            "per pipeline and draw-size stretch, in every buffer of the pass: part A, the P3 chunks, the tail; never the profiler's detailed frame); the census every 10 s",
            g_period, g_explicit ? "" : " (default with DM_VK_NATIVE_PROF >= 1)", g_period);
}
int etr_vkn_fsprog_on(void) { return g_period != 0; }
void etr_vkn_fsprog_test_set(uint32_t period) {
    g_inst = 1; g_period = period;
    pthread_mutex_lock(&g_mu);
    g_stats = -1;
    memset(g_rows, 0, sizeof g_rows); memset(g_nrows, 0, sizeof g_nrows); memset(g_sampled, 0, sizeof g_sampled); memset(g_arr, 0, sizeof g_arr); memset(g_insp, 0, sizeof g_insp);
    for (int k = 0; k < ETR_FSPROG_S_N; k++) atomic_store(&g_st[k], 0);
    pthread_mutex_unlock(&g_mu);
}
uint64_t etr_vkn_fsprog_stat(int what) { return what >= 0 && what < ETR_FSPROG_S_N ? atomic_load_explicit(&g_st[what], RLX) : 0; }
void etr_vkn_fsprog_seen(int pass, uint64_t *arrived, uint64_t *in_spans, uint64_t *frames) {
    if (pass < 0 || pass > 1) return;
    pthread_mutex_lock(&g_mu);
    if (arrived) *arrived = g_arr[pass];
    if (in_spans) *in_spans = g_insp[pass];
    if (frames) *frames = g_sampled[pass];
    pthread_mutex_unlock(&g_mu);
}

static void live_update(void) {
    int any = 0; for (int i = 0; i < ETR_FSPROG_CTX; i++) any |= ARMED(i);
    atomic_store_explicit(&etr_vkn_fsprog_live, any, RLX);
}
static VkQueryPool mkqp(VkQueryType t, VkQueryPipelineStatisticFlags fl) {
    const vkn_dev *d = vkn_device(); VkQueryPool p = VK_NULL_HANDLE;
    const VkQueryPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = t, .queryCount = ETR_FSPROG_QMAX, .pipelineStatistics = fl};
    return d && vkCreateQueryPool(d->dev, &ci, NULL, &p) == VK_SUCCESS ? p : VK_NULL_HANDLE;
}
// the slot's results of its last armed recording (the GPU finished it): summed by program, without waiting. frame: a parent's (counts a
// sampled frame of its pass; its chunks' results come with it)
static void harvest(int ctx, slotq *q, int frame) {
    const vkn_dev *d = vkn_device();
    const int pass = pass_of(ctx);
    if (!q->pending || !d || pass < 0) { q->pending = 0; return; }
    const uint32_t n = q->n;
    uint64_t *o = n ? calloc((size_t)n * 2, 8) : NULL, *s = n && q->st ? calloc((size_t)n * (NSTAT + 1), 8) : NULL;
    if (n && (!o || (q->st && !s))) { free(o); free(s); q->pending = 0; return; }
    const VkQueryResultFlags fl = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const VkResult r0 = n ? vkGetQueryPoolResults(d->dev, q->occ, 0, n, (size_t)n * 16, o, 16, fl) : VK_SUCCESS;
    const VkResult r1 = s ? vkGetQueryPoolResults(d->dev, q->st, 0, n, (size_t)n * (NSTAT + 1) * 8, s, (NSTAT + 1) * 8, fl) : VK_SUCCESS;
    pthread_mutex_lock(&g_mu);
    if (frame) g_sampled[pass]++;
    g_arr[pass] += q->arrived;
    if ((r0 == VK_SUCCESS || r0 == VK_NOT_READY) && (r1 == VK_SUCCESS || r1 == VK_NOT_READY)) {
        for (uint32_t k = 0; k < n; k++) {
            const int ok0 = o[2 * k + 1] != 0, ok1 = !s || s[(size_t)k * (NSTAT + 1) + NSTAT] != 0;
            if (!ok0 || !ok1) { ST(ETR_FSPROG_S_UNREADY, 1); continue; }
            const pinfo *pi = pipe_find(q->s[k].pipe);
            if (!pi) ST(ETR_FSPROG_S_UNKNOWN_PIPE, 1);
            row *rw = row_of(pass, pi);
            const uint32_t c = q->s[k].cls < NC ? q->s[k].cls : NC - 1;
            rw->r.spans++; rw->r.draws += q->s[k].draws; rw->r.samples += o[2 * k];
            rw->r.samples_cls[c] += o[2 * k]; rw->r.draws_cls[c] += q->s[k].draws;
            g_insp[pass] += q->s[k].draws;
            if (s) { const uint64_t *v = s + (size_t)k * (NSTAT + 1); rw->r.ia_prims += v[0]; rw->r.vs_inv += v[1]; rw->r.clip_inv += v[2]; rw->r.clip_prims += v[3]; rw->r.fs_inv += v[4]; }
            ST(ETR_FSPROG_S_READ, 1);
        }
    } else ST(ETR_FSPROG_S_UNREADY, n);
    pthread_mutex_unlock(&g_mu);
    free(o); free(s);
    q->pending = 0; q->arrived = 0;
}
// arms recording ctx in cb (ring slot `slot`): pools made / reset (outside any pass), the state cleared. 0 = armed
static int arm(int ctx, VkCommandBuffer cb, uint32_t slot) {
    fctx *c = &g_c[ctx]; slotq *q = &c->q[slot % RING];
    pthread_mutex_lock(&g_mu);
    const vkn_dev *d = vkn_device();
    if (g_stats < 0 && d) { g_precise = d->feat.occlusionQueryPrecise != 0; g_stats = d->feat.pipelineStatisticsQuery != 0; }
    const int stats = g_stats;
    pthread_mutex_unlock(&g_mu);
    if (stats < 0) return -1;
    if (!q->occ) q->occ = mkqp(VK_QUERY_TYPE_OCCLUSION, 0);
    if (stats && !q->st) q->st = mkqp(VK_QUERY_TYPE_PIPELINE_STATISTICS, k_stats);
    if (!q->s) q->s = calloc(ETR_FSPROG_QMAX, sizeof *q->s);
    if (!q->occ || !q->s) return -1;
    if (!q->st) ST(ETR_FSPROG_S_NOSTATS, 1);
    // as many queries reset as the slot asked last time + a quarter (a reset is a command per query on Turnip), half of the pool the first
    // time; a recording that runs out counts "no room" and the next one of the slot resets more
    uint32_t want = q->need ? q->need + q->need / 4 + 64 : ETR_FSPROG_QMAX / 2; if (want > ETR_FSPROG_QMAX) want = ETR_FSPROG_QMAX;
    vkCmdResetQueryPool(cb, q->occ, 0, want);
    if (q->st) vkCmdResetQueryPool(cb, q->st, 0, want);
    q->n = 0; q->over = 0; q->pending = 0; q->reset = want; q->arrived = 0;
    c->cb = cb; c->slot = slot % RING; c->open = 0; c->pipe = VK_NULL_HANDLE; c->cls = c->ncls = 2; c->arrived = 0;
    ARM(ctx, 1); atomic_store_explicit(&etr_vkn_fsprog_live, 1, RLX);
    return 0;
}
void etr_vkn_fsprog_rec_begin(int ctx, VkCommandBuffer cb, uint32_t slot, uint64_t frame) {
    if (!g_period || ctx < 0 || ctx >= ETR_FSPROG_CTX) return;
    fctx *c = &g_c[ctx]; slotq *q = &c->q[slot % RING];
    if (ARMED(ctx)) { ARM(ctx, 0); live_update(); }   // (a recording that never ended: its spans are lost)
    c->open = 0; c->cb = VK_NULL_HANDLE;
    harvest(ctx, q, ctx < ETR_CTX_GAME);
    // [5.20 V0b] the P3 chunks of this context's split recorded on the same slot (GPU order: part A, the chunks, the tail - all done now)
    const int sp = ctx < ETR_CTX_GAME ? pass_of(ctx) : -1;
    if (sp >= 0) for (int k = 0; k < ETR_PR_KMAX; k++) { const int h = ETR_CTX_CHUNK0 + sp * ETR_PR_KMAX + k; harvest(h, &g_c[h].q[slot % RING], 0); }
    if (pass_of(ctx) < 0 || ctx >= ETR_CTX_GAME || !cb || !vkn_device() || atomic_load_explicit(&g_nohook, RLX)) return;   // (the engine contexts of the two passes only)
    if (frame % g_period != g_period - 1) return;
    if (vkn_mprof_rec_detailed && vkn_mprof_rec_detailed((uint32_t)ctx)) { ST(ETR_FSPROG_S_DETAIL_SKIP, 1); return; }
    if (!arm(ctx, cb, slot)) ST(ETR_FSPROG_S_ARMED, 1);
}
void etr_vkn_fsprog_chunk_begin(int ctx, VkCommandBuffer cb, uint32_t slot, int parent) {
    if (!g_period || ctx < ETR_CTX_CHUNK0 || ctx >= ETR_CTX_REC) return;
    fctx *c = &g_c[ctx]; slotq *q = &c->q[slot % RING];
    if (ARMED(ctx)) { ARM(ctx, 0); live_update(); }
    c->open = 0; c->cb = VK_NULL_HANDLE;
    if (q->pending) harvest(ctx, q, 0);   // (the parent reads it at its next begin of the slot; a split that came without it: here)
    if (parent < 0 || parent >= ETR_FSPROG_CTX || !ARMED(parent) || !cb || atomic_load_explicit(&g_nohook, RLX)) return;
    if (!arm(ctx, cb, slot)) ST(ETR_FSPROG_S_CHUNKS, 1);
}
void etr_vkn_fsprog_rec_switch(int ctx, VkCommandBuffer cb) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx)) return;
    fctx *c = &g_c[ctx];
    if (c->open) {   // (cannot happen: the split ends the pass and calls etr_vkn_fsprog_pass_end before its new buffer)
        if (!atomic_exchange_explicit(&g_nohook, 1, RLX)) LOG(RED "[vkn] fsprog [5.20]: a query span open across the split of context %d - the census stops", ctx);
        c->open = 0;
    }
    c->cb = cb; c->pipe = VK_NULL_HANDLE;
    ST(ETR_FSPROG_S_SWITCH, 1);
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
        if (!atomic_exchange_explicit(&g_nohook, 1, RLX)) LOG(RED "[vkn] fsprog [5.20]: a query span still open at the end of a recording of context %d (no pass end hook?) - the census stops", ctx);
    }
    q->pending = 1; q->arrived = c->arrived;   // ([5.20 V0b] a parent with no span of its own still counts its frame and its draws)
    ARM(ctx, 0); c->cb = VK_NULL_HANDLE; live_update();
}
static int pass_open(int ctx) {
    etr_vkn_rec *r = etr_vkn_rec_of(ctx);
    vkn_rp_rec *rp = r ? etr_vkn_rec_rp(r) : NULL;
    return rp && vkn_rp_is_open(rp);
}
void etr_vkn_fsprog_draw(int ctx, int count, int indirect) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx)) return;
    fctx *c = &g_c[ctx];
    c->arrived++; c->ncls = etr_vkn_fsprog_cls(count, indirect);
}
void etr_vkn_fsprog_more(int ctx, uint32_t n) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx) || !g_c[ctx].open) return;
    fctx *c = &g_c[ctx]; c->q[c->slot].s[c->cur].draws += n;
}
void etr_vkn_fsprog_bind(int ctx, VkCommandBuffer cb, VkPipeline p) {
    if (ctx < 0 || ctx >= ETR_FSPROG_CTX || !ARMED(ctx)) return;
    fctx *c = &g_c[ctx]; slotq *q = &c->q[c->slot];
    if (cb != c->cb) { ST(ETR_FSPROG_S_OTHER_CB, 1); return; }
    const int cls = c->ncls;
    if (c->open) {
        if (c->pipe == p && c->cls == cls) { q->s[c->cur].draws++; return; }
        if (c->pipe == p) {   // [5.20 V0b] the draw size class changed: the open series of the record draws (5.16) is drawn into the span that ends
            if (etr_vkn_draw_runs_close) etr_vkn_draw_runs_close(ctx, 7 /* ETR_RN_W_OUT */);
            ST(ETR_FSPROG_S_CLS_CUT, 1);
        }
        span_end(c);
    }
    if (!p) return;
    if (!pass_open(ctx)) { ST(ETR_FSPROG_S_OUTSIDE, 1); return; }
    if (etr_vkn_vis_q_busy && etr_vkn_vis_q_busy(ctx)) { ST(ETR_FSPROG_S_YIELD, 1); return; }
    if (q->n >= q->reset) { ST(ETR_FSPROG_S_NOROOM, 1); q->over++; if (q->need < q->n + q->over) q->need = q->n + q->over; return; }
    const uint32_t k = q->n++;
    if (q->n > q->need) q->need = q->n;
    q->s[k].pipe = p; q->s[k].draws = 1; q->s[k].cls = (uint8_t)cls;
    vkCmdBeginQuery(cb, q->occ, k, g_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    if (q->st) vkCmdBeginQuery(cb, q->st, k, 0);
    c->open = 1; c->cur = k; c->pipe = p; c->cls = cls;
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
static double pc(uint64_t a, uint64_t b) { return b ? 100.0 * (double)a / (double)b : 0.0; }
// [5.20 V0b] one rule's numbers over the sorted rows: programs for 60 % / 80 % of the px (and how many of them fit), the 4 biggest fit
// programs' px, of it in draws >= 1K indices (or indirect) and >= 256
typedef struct { uint32_t nfit, c60, f60, c80, f80; uint64_t fit4, fit4_1k, fit4_256; } rule_sum;
static rule_sum rule_of(const etr_fsprog_row *r, uint32_t n, uint64_t total, int mv) {
    rule_sum s; memset(&s, 0, sizeof s); uint64_t acc = 0; uint32_t k4 = 0;
    for (uint32_t i = 0; i < n; i++) {
        const int f = mv ? r[i].fit_mv : r[i].fit;
        s.nfit += (uint32_t)f;
        if (acc * 10 < total * 6) { s.c60++; s.f60 += (uint32_t)f; }
        if (acc * 10 < total * 8) { s.c80++; s.f80 += (uint32_t)f; }
        acc += r[i].samples;
        if (f && k4 < 4) {
            s.fit4 += r[i].samples; s.fit4_1k += r[i].samples_cls[2] + r[i].samples_cls[3]; s.fit4_256 += r[i].samples_cls[1] + r[i].samples_cls[2] + r[i].samples_cls[3]; k4++;
        }
    }
    return s;
}
void etr_vkn_fsprog_census(void) {
    if (!g_period) return;
    static etr_fsprog_row r[2][ROWS];
    uint32_t n[2]; uint64_t fr[2], arr[2], insp[2];
    pthread_mutex_lock(&g_mu);
    for (int p = 0; p < 2; p++) {
        n[p] = rows_copy(p, r[p], ROWS); fr[p] = g_sampled[p]; arr[p] = g_arr[p]; insp[p] = g_insp[p];
        g_nrows[p] = 0; g_sampled[p] = 0; g_arr[p] = 0; g_insp[p] = 0;
    }
    pthread_mutex_unlock(&g_mu);
    static uint64_t last[ETR_FSPROG_S_N]; uint64_t d[ETR_FSPROG_S_N];
    for (int k = 0; k < ETR_FSPROG_S_N; k++) { const uint64_t v = atomic_load_explicit(&g_st[k], RLX); d[k] = v - last[k]; last[k] = v; }
    if (!fr[0] && !fr[1] && !d[ETR_FSPROG_S_ARMED]) return;
    static const char *const kp[2] = {"pre-pass", "OPAQUE"};
    double seen[2] = {0, 0}, share_s = 0, share_m = 0, extra1 = 0;
    for (int p = 1; p >= 0; p--) {
        uint64_t t[8] = {0}, cl[NC] = {0}, cd[NC] = {0};   // samples, fs inv, ia prims, clip prims, spans, draws, vs inv; px / draws by size class
        for (uint32_t i = 0; i < n[p]; i++) {
            t[0] += r[p][i].samples; t[1] += r[p][i].fs_inv; t[2] += r[p][i].ia_prims; t[3] += r[p][i].clip_prims; t[4] += r[p][i].spans; t[5] += r[p][i].draws; t[6] += r[p][i].vs_inv;
            for (int c = 0; c < NC; c++) { cl[c] += r[p][i].samples_cls[c]; cd[c] += r[p][i].draws_cls[c]; }
        }
        const double f = fr[p] ? (double)fr[p] : 1.0;
        const rule_sum rs = rule_of(r[p], n[p], t[0], 0), rm = rule_of(r[p], n[p], t[0], 1);
        const double s4 = pc(rs.fit4, t[0]), m4 = pc(rm.fit4, t[0]), extra = dv(t[1], t[0]);
        seen[p] = pc(insp[p], arr[p]);
        if (p == 1) { share_s = s4; share_m = m4; extra1 = extra; }
        LOG("[vkn] fsprog [5.20]/10s %s (DM_VK_NATIVE_FSPROG=%u): sampled frames %llu; draws seen %.1f of %.1f a frame (%.1f %%); a sampled frame: visible px %.0f, fs invocations %.0f = %.2f a visible px, "
            "triangles in %.0f, out of clipping %.0f (%.1f px a triangle), vs invocations %.0f, spans %.1f; px by draw size (indices) <256 %.1f %%, <1K %.1f %%, >=1K %.1f %%, indirect %.1f %% "
            "(draws %.0f / %.0f / %.0f / %.0f); programs %u; strict (Fable): fit %u, 60 %% of the px by %u (fit %u), 80 %% by %u (fit %u), the 4 biggest fit programs draw %.1f %% "
            "(in draws >=1K %.1f %%, >=256 %.1f %%); with motion vectors: fit %u, 60 %% by %u (fit %u), 80 %% by %u (fit %u), the 4 biggest fit programs draw %.1f %% (in draws >=1K %.1f %%, >=256 %.1f %%)%s",
            kp[p], g_period, (unsigned long long)fr[p], (double)insp[p] / f, (double)arr[p] / f, seen[p], (double)t[0] / f, (double)t[1] / f, extra, (double)t[2] / f, (double)t[3] / f,
            dv(t[0], t[3]), (double)t[6] / f, (double)t[4] / f, pc(cl[0], t[0]), pc(cl[1], t[0]), pc(cl[2], t[0]), pc(cl[3], t[0]), (double)cd[0] / f, (double)cd[1] / f, (double)cd[2] / f,
            (double)cd[3] / f, n[p], rs.nfit, rs.c60, rs.f60, rs.c80, rs.f80, s4, pc(rs.fit4_1k, t[0]), pc(rs.fit4_256, t[0]), rm.nfit, rm.c60, rm.f60, rm.c80, rm.f80, m4, pc(rm.fit4_1k, t[0]),
            pc(rm.fit4_256, t[0]), d[ETR_FSPROG_S_NOSTATS] ? " (no pipeline statistics on this device: invocations / triangles are 0)" : "");
        const uint32_t top = p ? 12 : 4;
        for (uint32_t i = 0; i < n[p] && i < top; i++) {
            const etr_fsprog_row *x = &r[p][i]; const char *why, *whym;
            etr_vkn_fsprog_fit(x->vs_scan, x->fs_scan, x->has_fs, &why); etr_vkn_fsprog_fit_mv(x->vs_scan, x->fs_scan, x->has_fs, &whym);
            LOG("[vkn] fsprog %s %2u. fs %016llx vs %016llx: %5.1f %% px (>=1K %.1f %%), %.2f inv a px, %.1f px a tri, draws %.1f, tri %.0f, spans %.1f | %s | mv: %s | vs instr %u img %u (3D %u) deform %d "
                "| fs %s instr %u img %u outs %#x kill %d",
                kp[p], i + 1, (unsigned long long)x->fs, (unsigned long long)x->vs, pc(x->samples, t[0]), pc(x->samples_cls[2] + x->samples_cls[3], t[0]), dv(x->fs_inv, x->samples),
                dv(x->samples, x->clip_prims), (double)x->draws / f, (double)x->clip_prims / f, (double)x->spans / f, why, whym,
                etr_vkn_fsprog_instr(x->vs_scan), etr_vkn_fsprog_img(x->vs_scan), etr_vkn_fsprog_img3d(x->vs_scan), etr_vkn_fsprog_deform(x->vs_scan), x->has_fs ? "own" : "none",
                etr_vkn_fsprog_instr(x->fs_scan), etr_vkn_fsprog_img(x->fs_scan), etr_vkn_fsprog_outs(x->fs_scan), etr_vkn_fsprog_kill(x->fs_scan));
        }
    }
    if (fr[1]) {
        const int ok0 = seen[0] >= 90.0 && seen[1] >= 90.0, g1 = share_s >= 60.0 || share_m >= 60.0, g2 = extra1 >= 1.4;
        LOG("%s[vkn] fsprog gate V0b [5.20]: (0) draws seen OPAQUE %.1f %%, pre-pass %.1f %% (need >= 90): %s; (1) the 4 biggest fit programs draw %.1f %% strict / %.1f %% with motion vectors "
            "of OPAQUE's visible px (need >= 60): strict %s, with motion vectors %s; (2) extra px %.2f fs invocations a visible px (need >= 1.4): %s; "
            "(3) the id write: DEPTH_OCCLUSION ms of a DM_VK_NATIVE_VISBUF=4 run minus the base (need <= 0.8; tools/visbuf_gate.py)",
            ok0 && g1 && g2 ? "" : RED, seen[1], seen[0], ok0 ? "the census is complete" : "THE GATES ARE NOT RELIABLE", share_s, share_m, share_s >= 60.0 ? "passed" : "FAILED",
            share_m >= 60.0 ? "passed" : "FAILED", extra1, g2 ? "passed" : "FAILED");
    }
    LOG("%s[vkn] fsprog [5.20] (last 10 s): recordings armed %llu (+ chunks %llu, tails %llu; profiler's detailed ones skipped %llu), spans %llu (cut by draw size %llu), read %llu, not ready %llu, "
        "no room %llu, pipeline unknown %llu, binds outside a pass %llu, in another buffer %llu, yielded to the visibility layer %llu",
        d[ETR_FSPROG_S_NOROOM] || d[ETR_FSPROG_S_UNKNOWN_PIPE] || d[ETR_FSPROG_S_OTHER_CB] ? RED : "", (unsigned long long)d[ETR_FSPROG_S_ARMED], (unsigned long long)d[ETR_FSPROG_S_CHUNKS],
        (unsigned long long)d[ETR_FSPROG_S_SWITCH], (unsigned long long)d[ETR_FSPROG_S_DETAIL_SKIP], (unsigned long long)d[ETR_FSPROG_S_SPANS], (unsigned long long)d[ETR_FSPROG_S_CLS_CUT],
        (unsigned long long)d[ETR_FSPROG_S_READ], (unsigned long long)d[ETR_FSPROG_S_UNREADY], (unsigned long long)d[ETR_FSPROG_S_NOROOM], (unsigned long long)d[ETR_FSPROG_S_UNKNOWN_PIPE],
        (unsigned long long)d[ETR_FSPROG_S_OUTSIDE], (unsigned long long)d[ETR_FSPROG_S_OTHER_CB], (unsigned long long)d[ETR_FSPROG_S_YIELD]);
}
